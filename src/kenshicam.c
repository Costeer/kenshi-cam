// Kenshi Cam: a free-roaming, ground-anchored orbit camera for
// Workers & Resources: Soviet Republic, loaded as a dinput8.dll proxy.
//
// How it hooks in:
//   * The engine (C3DDLL64.dll) loads dinput8.dll, so this proxy is loaded into the game.
//   * SOVIET64.exe calls the engine's C3D_CAMERA::ViewSet* methods through its import table.
//     Those calls are redirected here. When they target the game's main camera, the pose
//     from this mod's rig is written instead, so every later user of that camera (rendering,
//     picking, culling, sound) sees the same pose.
//   * The game's camera controller integrates its own movement on top of whatever is in the
//     camera. The difference between what it asks for and what we last wrote is therefore
//     exactly the game's own move, and it is folded into the rig (jump-to, follow, wheel zoom).
//   * DirectInput keyboard/mouse state is read here for the rig, and the keys the rig uses
//     are hidden from the game so its own camera does not also react.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include "config.h"
#include "kenshicam.h"

// ---------------------------------------------------------------- logging
static FILE *g_log;
static LARGE_INTEGER g_freq, g_t0;
static char g_dir[MAX_PATH];
double kc_now(void) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) / (double)g_freq.QuadPart;
}
void kc_log(const char *fmt, ...) {
    if (!g_log) return;
    va_list ap; va_start(ap, fmt);
    fprintf(g_log, "[%9.3f] ", kc_now()); vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log);
    va_end(ap);
}
#define LOG kc_log

// ---------------------------------------------------------------- small math
#define PI_F 3.14159265f
#define DEG(x) ((x) * (PI_F / 180.0f))
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float wrap_pi(float a) { while (a > PI_F) a -= 2 * PI_F; while (a < -PI_F) a += 2 * PI_F; return a; }
static vec3 v3(float x, float y, float z) { vec3 r = {x, y, z}; return r; }
static vec3 vadd(vec3 a, vec3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static vec3 vsub(vec3 a, vec3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static vec3 vmul(vec3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
static float vdot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float vlen(vec3 a) { return sqrtf(vdot(a, a)); }
// Engine convention (D3DX, left-handed, +Y up): rot = (pitch, yaw, roll); positive pitch looks down.
static vec3 forward_of(float yaw, float pitch) { return v3(sinf(yaw) * cosf(pitch), -sinf(pitch), cosf(yaw) * cosf(pitch)); }

// ---------------------------------------------------------------- engine bindings
typedef void (*fn_setv)(void *, const vec3 *);
typedef void (*fn_terr_render)(void *, int, void *, void *, int, int);
typedef float (*fn_collide)(void *, const vec3 *);
static fn_setv o_setpos, o_setlook, o_setup, o_setrot;
static fn_terr_render o_terr;
static fn_collide p_collide;
static uint8_t *g_game_cam, *g_render_cam;
static void *g_terrain;

// C3D_CAMERA layout (from the engine's setters): +0x80 position, +0x8C rotation, +0x98 look-at,
// +0xA4 up, +0xBC mode (1 = position+rotation, 0 = position+look-at).
#define CAM_POS(c) ((vec3 *)((c) + 0x80))
#define CAM_ROT(c) ((vec3 *)((c) + 0x8C))

static float ground_at(float x, float z) {
    if (!g_terrain || !p_collide) return 0.0f;
    vec3 p = v3(x, 0, z);
    return p_collide(g_terrain, &p);
}

// ---------------------------------------------------------------- rig state
kc_config g_cfg;
static char g_cfg_path[MAX_PATH];
static FILETIME g_cfg_mtime;

typedef struct {
    int valid;
    vec3 focus;          // ground point the camera orbits (y follows terrain)
    float focus_y_smooth;
    float yaw, pitch;    // radians
    float dist, dist_target;
    int free;            // free-flight
    vec3 fpos; float fyaw, fpitch, froll;
    vec3 out_pos, out_rot;     // pose written last
    int written;               // out_* valid
} rig_t;
static rig_t R;
kc_shared g_shared;            // read by the overlay

// input gathered this frame
static uint8_t g_keys[256];
uint8_t g_mbtn[8];   // real mouse button state (also read by the settings menu)
static long g_mdx, g_mdy, g_mdz;
static int g_prev_down[A_COUNT];
static double g_last_tick;
static double g_wheel_t; static float g_wheel_notches;   // last wheel input, for game-zoom gating
static POINT g_orbit_anchor; static int g_orbiting;   // g_orbiting: the mouse drives the camera (orbit or drag)
static int g_rmb_prev, g_rmb_mode, g_rmb_orbit;   // g_rmb_orbit: a mouse button is orbiting (the wheel zooms then)                    // right-drag mode chosen when the button went down
static int build_tool_active(void);
static int wheel_to_camera(void);
static int game_following(void);
static void apply_follow_zoom(void);
static void follow_level(int following);
static void follow_lock_tick(int following);
static double g_lock_pend_pos, g_lock_pend_rot; static vec3 g_lock_veh;   // heading turn still to apply
static int g_following;      // the game's vehicle-follow camera is on: the game drives the camera
static vec3 g_fol_pos, g_fol_rot; static int g_fol_have;   // the last pose the follow camera set
static double g_follow_end_t; // when it last ended (panning ramps up from there)
static long g_rmb_travel;    // mouse travel since the right button went down
static double g_rmb_t0;      // when it went down
static int g_esc_swallow;   // Escape closed the settings menu: hide it from the game until released
static int tool_flags_set(void);
static const char *selected_tool(void);

static int is_down_code(int code) {
    if (code == KC_NONE || code < 0) return 0;
    if (code >= 0x100) { int b = code - 0x100; return b < 8 && (g_mbtn[b] & 0x80); }
    return (g_keys[code & 0xFF] & 0x80) != 0;
}
static int act_down(int a) { for (int b = 0; b < BINDS_PER_ACTION; b++) if (is_down_code(g_cfg.bind[a][b])) return 1; return 0; }

static HWND game_window(void) {
    HWND h = GetForegroundWindow(); DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId() ? h : NULL;
}

// Point where a ray from p along d first meets the terrain, or the point above (p.x, p.z) on the ground.
static vec3 ground_hit(vec3 p, vec3 d) {
    if (d.y < -0.02f) {
        float step = 8.0f, t = 0; vec3 prev = p;
        for (int i = 0; i < 1200; i++) {
            t += step; vec3 q = vadd(p, vmul(d, t));
            if (q.y <= ground_at(q.x, q.z)) {
                float lo = t - step, hi = t;      // refine
                for (int k = 0; k < 10; k++) {
                    float m = 0.5f * (lo + hi); vec3 r = vadd(p, vmul(d, m));
                    if (r.y <= ground_at(r.x, r.z)) hi = m; else lo = m;
                }
                vec3 h = vadd(p, vmul(d, hi)); h.y = ground_at(h.x, h.z); return h;
            }
            prev = q; if (t > 400) step = 24.0f;
        }
        (void)prev;
    }
    vec3 h = vadd(p, vmul(v3(d.x, 0, d.z), 200.0f)); h.y = ground_at(h.x, h.z); return h;
}

// Ground-level camera: zoom in to about a metre and keep the eye only ground_height above the
// terrain, instead of the usual 2 m and the configured closest zoom.
static float dist_min_eff(void) { return g_cfg.ground_level ? fminf(g_cfg.dist_min, 1.0f) : g_cfg.dist_min; }
static float eye_clearance(void) { return g_cfg.ground_level ? g_cfg.ground_height : 2.0f; }

static void reset_game_baseline(void);
static void rig_from_pose_at(vec3 pos, vec3 rot, float focus_dist);
static void rig_from_pose_at(vec3 pos, vec3 rot, float focus_dist) {
    R.yaw = rot.y; R.pitch = clampf(rot.x, DEG(g_cfg.pitch_min_deg), DEG(g_cfg.pitch_max_deg));
    vec3 f = forward_of(rot.y, rot.x);
    // the point looked at: given (the vehicle the game followed), or where the view meets the ground
    R.focus = focus_dist > 0 ? vadd(pos, vmul(f, focus_dist)) : ground_hit(pos, f);
    R.focus_y_smooth = R.focus.y;
    R.dist = R.dist_target = clampf(vlen(vsub(pos, R.focus)), dist_min_eff(), g_cfg.dist_max);
    R.valid = 1;
    reset_game_baseline();
    LOG("rig synced: focus(%.1f %.1f %.1f) yaw %.1f pitch %.1f dist %.1f", R.focus.x, R.focus.y, R.focus.z,
        R.yaw * 180 / PI_F, R.pitch * 180 / PI_F, R.dist);
}

static void rig_from_pose(vec3 pos, vec3 rot) { rig_from_pose_at(pos, rot, 0); }

static void compute_pose(vec3 *pos, vec3 *rot) {
    if (R.free) { *pos = R.fpos; *rot = v3(R.fpitch, R.fyaw, R.froll); return; }
    // Below the orbit floor the eye stops descending and only the view tilts further up.
    float po = R.pitch, floor_p = DEG(g_cfg.orbit_floor_deg);
    if (po < floor_p) po = floor_p;
    vec3 f = forward_of(R.yaw, po);
    vec3 focus = v3(R.focus.x, R.focus_y_smooth, R.focus.z);
    vec3 p = vsub(focus, vmul(f, R.dist));
    float g = ground_at(p.x, p.z) + eye_clearance();   // keep the eye above the ground
    if (p.y < g) p.y = g;
    *pos = p; *rot = v3(R.pitch, R.yaw, 0.0f);
}

static void reload_config_if_changed(void) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(g_cfg_path, GetFileExInfoStandard, &fa)) return;
    if (CompareFileTime(&fa.ftLastWriteTime, &g_cfg_mtime) == 0) return;
    g_cfg_mtime = fa.ftLastWriteTime;
    char err[160]; cfg_load(&g_cfg, g_cfg_path, err, sizeof err);
    LOG("config reloaded%s%s", err[0] ? ": " : "", err);
}

// ---- settings written from the in-game menu: change one "key = value" line in kenshicam.ini,
// keeping everything else (comments, key bindings) as it is.
void kc_ini_set(const char *sect, const char *key, const char *val) {
    FILE *f = fopen(g_cfg_path, "rb");
    char *buf = NULL; long n = 0;
    if (f) { fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET); buf = malloc(n + 1); n = (long)fread(buf, 1, n, f); buf[n] = 0; fclose(f); }
    if (!buf) { buf = malloc(1); buf[0] = 0; n = 0; }
    const char *nl = strstr(buf, "\r\n") || !n ? "\r\n" : "\n";
    size_t cap = n + 512; char *out = malloc(cap); size_t on = 0;
    #define PUT(s, l) do { size_t _l = (l); if (on + _l + 1 > cap) { cap = (on + _l) * 2 + 64; out = realloc(out, cap); } memcpy(out + on, (s), _l); on += _l; } while (0)
    char line[600]; snprintf(line, sizeof line, "%s = %s%s", key, val, nl);
    int in_sect = 0, done = 0; const char *p = buf, *last_in_sect = NULL;
    while (*p) {
        const char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p + 1) : strlen(p);
        const char *q = p; while (q < p + l && (*q == ' ' || *q == '\t')) q++;
        if (*q == '[') {
            if (in_sect && !done) {                    // leaving the section without the key: add it
                PUT(line, strlen(line)); done = 1;
            }
            const char *ce = memchr(q, ']', p + l - q);
            in_sect = ce && (size_t)(ce - q - 1) == strlen(sect) && !_strnicmp(q + 1, sect, strlen(sect));
        } else if (in_sect && !done && *q != ';' && *q != '#') {
            const char *eq = memchr(q, '=', p + l - q);
            if (eq) {
                const char *ke = eq; while (ke > q && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                if ((size_t)(ke - q) == strlen(key) && !_strnicmp(q, key, strlen(key))) {
                    PUT(line, strlen(line)); done = 1; p += l; continue;
                }
            }
        }
        (void)last_in_sect;
        PUT(p, l); p += l;
    }
    if (!done) {
        if (in_sect) { if (on && out[on - 1] != '\n') PUT(nl, strlen(nl)); PUT(line, strlen(line)); }
        else { char hdr[80]; snprintf(hdr, sizeof hdr, "%s[%s]%s", nl, sect, nl); PUT(hdr, strlen(hdr)); PUT(line, strlen(line)); }
    }
    #undef PUT
    f = fopen(g_cfg_path, "wb");
    if (f) { fwrite(out, 1, on, f); fclose(f); }
    free(buf); free(out);
    WIN32_FILE_ATTRIBUTE_DATA fa;                     // our own write: no reload needed
    if (GetFileAttributesExA(g_cfg_path, GetFileExInfoStandard, &fa)) g_cfg_mtime = fa.ftLastWriteTime;
}
void kc_reset_config(void) {
    FILE *f = fopen(g_cfg_path, "w");
    if (f) { fputs(k_default_ini, f); fclose(f); }
    char err[160]; cfg_load(&g_cfg, g_cfg_path, err, sizeof err);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExA(g_cfg_path, GetFileExInfoStandard, &fa)) g_cfg_mtime = fa.ftLastWriteTime;
    LOG("settings reset to defaults");
}

static void absorb_requests(void);

// While the game follows a vehicle it drives the camera and sees the input (its own keys and drags
// end the follow); afterwards the rig takes over from the last pose the follow camera set. Checked
// every frame and again whenever the game sets the camera: in the frame the follow ends, the game's
// map camera runs at once and puts back the angle it had before the follow.
static void follow_sync(double t) {
    int fol = g_cfg.enabled && R.valid && game_following();
    if (fol == g_following) return;
    g_following = fol;
    if (fol) { LOG("game follows a vehicle: the game drives the camera"); R.free = 0; g_fol_have = 0; }
    else if (g_game_cam) {
        vec3 cp = g_fol_have == 3 ? g_fol_pos : *CAM_POS((uint8_t *)g_game_cam);
        vec3 cr = g_fol_have == 3 ? g_fol_rot : *CAM_ROT((uint8_t *)g_game_cam);
        LOG("game stopped following");
        g_follow_end_t = t;
        rig_from_pose(cp, cr);
    }
    g_orbiting = 0; g_rmb_orbit = 0; g_rmb_mode = RD_OFF;
}

// Per-frame rig update. Driven by the game's keyboard poll, which happens once per frame.
static void rig_tick(void) {
    double t = kc_now();
    float dt = g_last_tick ? (float)(t - g_last_tick) : 0.016f;
    g_last_tick = t;
    dt = clampf(dt, 0.0f, 0.1f);
    static double last_cfg_check;
    if (t - last_cfg_check > 1.0) { last_cfg_check = t; reload_config_if_changed(); }
    {   // settings menu: its key toggles it, Escape closes it
        static int prev_menu, prev_esc;
        int focused_now = game_window() != NULL;
        int m = focused_now && act_down(A_MENU), esc = focused_now && (g_keys[0x01] & 0x80);
        if (m && !prev_menu) g_shared.menu_open = !g_shared.menu_open;
        if (esc && !prev_esc && g_shared.menu_open) { g_shared.menu_open = 0; g_esc_swallow = 1; }
        if (!esc) g_esc_swallow = 0;
        prev_menu = m; prev_esc = esc;
    }
    g_shared.marker_scale = g_cfg.marker_scale;
    g_shared.marker_rgb[0] = ((g_cfg.marker_color >> 16) & 255) / 255.0f;
    g_shared.marker_rgb[1] = ((g_cfg.marker_color >> 8) & 255) / 255.0f;
    g_shared.marker_rgb[2] = (g_cfg.marker_color & 255) / 255.0f;
    g_shared.marker_covered = g_cfg.marker_covered;
    // Switched off: drop the rig, so switching back on starts from wherever the game's camera is by
    // then (the next time the game sets it) instead of jumping back to the old pose.
    if (!g_cfg.enabled && R.valid) {
        R.valid = 0; R.written = 0; R.free = 0;
        g_orbiting = 0; g_rmb_orbit = 0; g_rmb_mode = RD_OFF;
        LOG("Kenshi Cam off: the game drives the camera");
    }
    if (!g_cfg.enabled || !R.valid) { g_shared.show_pivot = 0; g_following = 0; return; }
    apply_follow_zoom();
    follow_sync(t);
    follow_level(g_following);
    follow_lock_tick(g_following);
    if (g_following) { g_shared.show_pivot = 0; g_shared.orbiting = 0; g_shared.free = 0; return; }
    absorb_requests();
    if (!R.valid) return;

    HWND wnd = game_window();
    int focused = wnd != NULL;
    int pressed[A_COUNT];
    for (int a = 0; a < A_COUNT; a++) { int d = focused && act_down(a); pressed[a] = d && !g_prev_down[a]; g_prev_down[a] = d; }
    #define DOWN(a) (focused && g_prev_down[a])

    if (pressed[A_FREE_TOGGLE]) {
        vec3 pos, rot; compute_pose(&pos, &rot);
        if (!R.free) { R.free = 1; reset_game_baseline(); R.fpos = pos; R.fyaw = rot.y; R.fpitch = rot.x; R.froll = 0; LOG("free-flight on"); }
        else { R.free = 0; rig_from_pose(R.fpos, v3(R.fpitch, R.fyaw, 0)); LOG("free-flight off"); }
    }

    float ysign = g_cfg.invert_yaw ? -1.0f : 1.0f, psign = g_cfg.invert_pitch ? -1.0f : 1.0f;
    float zsign = g_cfg.invert_zoom ? -1.0f : 1.0f;

    // ---- mouse orbit / look
    // Right drag: pans like the game's own drag, except while a build tool that takes the right
    // button is active, where it orbits. The mode is chosen when the button goes down.
    int over_menu = g_shared.menu_open && menu_cursor_over();
    int rmb = focused && (g_mbtn[1] & 0x80);
    { static int last_tool = -1; int tool = build_tool_active();
      if (tool != last_tool) { if (last_tool >= 0) LOG("build tool %s", tool ? "active: right drag orbits" : "closed: right drag pans"); last_tool = tool; } }
    if (rmb && !g_rmb_prev) {
        g_rmb_mode = over_menu ? RD_OFF
                   : g_cfg.right_drag == RD_PAN ? (g_cfg.build_orbit && build_tool_active() ? RD_ORBIT : RD_PAN) : g_cfg.right_drag;
        // Build tools use a held right button themselves (roads: hold to flatten terrain). So with
        // any of them, wait: moving the mouse orbits, holding still hands the button to the game.
        if (g_rmb_mode == RD_ORBIT && !R.free && build_tool_active()) { g_rmb_mode = RD_WAIT; g_rmb_t0 = t; }
        static int nlog;
        if (nlog < 40) {
            nlog++;
            const char *sel = selected_tool(); char nm[48] = "-";
            if (sel) { int i = 0; for (; i < 47 && sel[i] >= 0x20 && sel[i] < 0x7f; i++) nm[i] = sel[i]; nm[i] = 0; }
            LOG("right button: %s (tool flags %d, selected '%s')",
                g_rmb_mode == RD_ORBIT ? "orbit" : g_rmb_mode == RD_PAN ? "pan" : g_rmb_mode == RD_WAIT ? "orbit if moved, else the game's hold" : "off",
                tool_flags_set(), nm);
        }
    }
    if (rmb && g_rmb_mode == RD_WAIT) {
        if (g_rmb_travel >= 8) g_rmb_mode = RD_ORBIT;
        else if (t - g_rmb_t0 >= 0.25) { g_rmb_mode = RD_GAME; LOG("right button held still: passed to the game"); }
    }
    g_rmb_prev = rmb;
    int rdrag = rmb && !R.free ? g_rmb_mode : RD_OFF;
    if (rmb && R.free && g_cfg.right_drag != RD_OFF) rdrag = RD_ORBIT;
    static int mmb_over_menu;                 // a middle press that started over the menu does not orbit
    if (DOWN(A_ORBIT) && pressed[A_ORBIT]) mmb_over_menu = over_menu;
    int orbit = (DOWN(A_ORBIT) && !mmb_over_menu) || rdrag == RD_ORBIT;
    int drag = !orbit && rdrag == RD_PAN;
    if ((orbit || drag) && !g_orbiting) { GetCursorPos(&g_orbit_anchor); }
    g_orbiting = orbit || drag;
    float dyaw = 0, dpitch = 0, drag_x = 0, drag_y = 0;
    g_rmb_orbit = orbit && g_cfg.orbit_wheel_zoom;   // a button orbiting: the wheel zooms the camera directly
    if (orbit) {
        float k = 0.0040f * g_cfg.mouse_orbit_sens * g_cfg.rotate_sens;
        dyaw += (float)g_mdx * k * ysign;
        dpitch += (float)g_mdy * k * psign;
    }
    if (drag) { drag_x = (float)g_mdx; drag_y = (float)g_mdy; }
    if ((orbit || drag) && g_cfg.lock_cursor_while_orbiting) SetCursorPos(g_orbit_anchor.x, g_orbit_anchor.y);
    // ---- keyboard rotate
    float rot_rate = DEG(100.0f) * g_cfg.rotate_sens;
    if (g_cfg.rotate_steps) {
        if (pressed[A_ROT_LEFT]) dyaw -= DEG(g_cfg.rotate_step_deg) * ysign;
        if (pressed[A_ROT_RIGHT]) dyaw += DEG(g_cfg.rotate_step_deg) * ysign;
    } else {
        if (DOWN(A_ROT_LEFT)) dyaw -= rot_rate * dt * ysign;
        if (DOWN(A_ROT_RIGHT)) dyaw += rot_rate * dt * ysign;
    }

    // ---- pan input (screen-relative)
    float fwd = 0, side = 0;
    if (DOWN(A_PAN_FWD)) fwd += 1; if (DOWN(A_PAN_BACK)) fwd -= 1;
    if (DOWN(A_PAN_RIGHT)) side += 1; if (DOWN(A_PAN_LEFT)) side -= 1;
    if (g_cfg.edge_scroll && wnd && !orbit && !g_shared.menu_open) {
        POINT cp; RECT rc;
        if (GetCursorPos(&cp) && ScreenToClient(wnd, &cp) && GetClientRect(wnd, &rc)) {
            int m = g_cfg.edge_margin;
            if (cp.x >= 0 && cp.y >= 0 && cp.x < rc.right && cp.y < rc.bottom) {
                if (cp.x < m) side -= 1; else if (cp.x >= rc.right - m) side += 1;
                if (cp.y < m) fwd += 1; else if (cp.y >= rc.bottom - m) fwd -= 1;
            }
        }
    }
    float fast = DOWN(A_PAN_FAST) ? g_cfg.fast_mult : 1.0f;
    if (g_follow_end_t > 0 && t - g_follow_end_t < 0.6) {
        // right after the follow camera ends (usually by a pan key) start a little slower and ease
        // up to full speed, so the camera doesn't lurch away from the vehicle
        float s = (float)(t - g_follow_end_t) / 0.6f;
        fast *= 0.4f + 0.6f * s * s * (3.0f - 2.0f * s);
    }

    // ---- zoom input
    float zoom_steps = 0;   // >0 = closer
    if (DOWN(A_ZOOM_IN)) zoom_steps += 4.0f * dt * zsign;
    if (DOWN(A_ZOOM_OUT)) zoom_steps -= 4.0f * dt * zsign;
    // the wheel zooms the camera directly when it is hidden from the game: always-mode, free-flight,
    // and while right-drag orbits (in build tools the game would turn the building with it)
    if ((wheel_to_camera() || (R.free && g_cfg.wheel_zoom != WHEEL_OFF)) && g_wheel_notches != 0) { zoom_steps += g_wheel_notches * zsign; g_wheel_notches = 0; }
    if (t - g_wheel_t > 0.25) g_wheel_notches = 0;   // game did not take it as a zoom

    if (R.free) {
        R.fyaw = wrap_pi(R.fyaw + dyaw);
        R.fpitch = clampf(R.fpitch + dpitch, DEG(-89), DEG(89));
        float rr = DEG(60.0f) * g_cfg.rotate_sens * dt;
        if (DOWN(A_ROLL_LEFT)) R.froll += rr; if (DOWN(A_ROLL_RIGHT)) R.froll -= rr;
        float h = R.fpos.y - ground_at(R.fpos.x, R.fpos.z);
        float speed = clampf(h, 2.0f, 2000.0f) * 1.0f * g_cfg.move_sens * fast;
        vec3 f = forward_of(R.fyaw, R.fpitch), r = v3(cosf(R.fyaw), 0, -sinf(R.fyaw));
        R.fpos = vadd(R.fpos, vmul(f, fwd * speed * dt));
        R.fpos = vadd(R.fpos, vmul(r, side * speed * dt));
        float up = (DOWN(A_FREE_UP) ? 1.0f : 0.0f) - (DOWN(A_FREE_DOWN) ? 1.0f : 0.0f);
        R.fpos.y += up * speed * dt;
        R.fpos = vadd(R.fpos, vmul(f, zoom_steps * 0.15f * clampf(h, 2.0f, 2000.0f) * g_cfg.zoom_sens));
        float floor_y = ground_at(R.fpos.x, R.fpos.z) + g_cfg.dist_min_free;
        if (R.fpos.y < floor_y) R.fpos.y = floor_y;
    } else {
        R.yaw = wrap_pi(R.yaw + dyaw);
        float pmin = g_cfg.look_up ? g_cfg.pitch_min_deg : fmaxf(g_cfg.pitch_min_deg, g_cfg.orbit_floor_deg);
        R.pitch = clampf(R.pitch + dpitch, DEG(pmin), DEG(g_cfg.pitch_max_deg));
        // same speed as before at a medium zoom (150), much slower close up and faster far out
        float speed = fmaxf(205.0f * powf(fmaxf(R.dist, 1.0f) / 150.0f, g_cfg.pan_zoom_exp), 4.0f) * g_cfg.pan_speed * g_cfg.move_sens * fast;
        vec3 fh = v3(sinf(R.yaw), 0, cosf(R.yaw)), rh = v3(cosf(R.yaw), 0, -sinf(R.yaw));
        R.focus = vadd(R.focus, vmul(fh, fwd * speed * dt));
        R.focus = vadd(R.focus, vmul(rh, side * speed * dt));
        if (drag_x != 0 || drag_y != 0) {
            // grab the ground: world units per pixel at the focus distance, from the vertical
            // field of view of the render camera's projection (+0xC8, row 2 col 2 = 1/tan(fov/2))
            float p5 = g_render_cam ? *(float *)(g_render_cam + 0xC8 + 5 * 4) : 0.0f;
            if (!(p5 > 0.3f && p5 < 6.0f)) p5 = 1.73f;
            RECT rc; float hpx = wnd && GetClientRect(wnd, &rc) && rc.bottom > 0 ? (float)rc.bottom : 1080.0f;
            float upp = 2.0f * R.dist / (p5 * hpx) * g_cfg.mouse_pan_sens;
            float sp = sinf(R.pitch > DEG(g_cfg.orbit_floor_deg) ? R.pitch : DEG(g_cfg.orbit_floor_deg));
            if (sp < 0.25f) sp = 0.25f;
            R.focus = vsub(R.focus, vmul(rh, drag_x * upp));
            R.focus = vadd(R.focus, vmul(fh, drag_y * upp / sp));
        }
        if (zoom_steps != 0) R.dist_target *= powf(0.82f, zoom_steps * g_cfg.zoom_sens);
        R.dist_target = clampf(R.dist_target, dist_min_eff(), g_cfg.dist_max);
        float k = 1.0f - expf(-dt * 14.0f);
        R.dist += (R.dist_target - R.dist) * k;
        R.focus.y = ground_at(R.focus.x, R.focus.z);
        // follow the ground quickly when it rises (so the view climbs hills without lag), a bit
        // more gently when it falls
        float ky = 1.0f - expf(-dt * (R.focus.y > R.focus_y_smooth ? 30.0f : 12.0f));
        R.focus_y_smooth += (R.focus.y - R.focus_y_smooth) * ky;
    }
    #undef DOWN

    vec3 pos, rot; compute_pose(&pos, &rot);
    g_shared.focus = v3(R.focus.x, R.focus_y_smooth, R.focus.z);
    g_shared.orbit_floor_deg = g_cfg.orbit_floor_deg;
    g_shared.show_pivot = g_cfg.show_pivot && !R.free && (g_cfg.show_pivot == 2 || orbit || g_prev_down[A_ROT_LEFT] || g_prev_down[A_ROT_RIGHT]);
    if (dyaw > 1e-6f) g_shared.yaw_dir = 1; else if (dyaw < -1e-6f) g_shared.yaw_dir = -1;
    g_shared.orbiting = orbit;
    g_shared.free = R.free;
    g_shared.render_cam = g_render_cam;
}

// ---------------------------------------------------------------- camera hooks
// Fold the game's own camera moves into the rig.
// At each ViewSet* call, (requested - what the camera holds) is the game's move for that frame.
// The game eases the camera toward its own target every frame, so that move is mostly a
// steady pull, which is ignored. Only sudden changes in it count: a jump-to (follow the game
// there, then re-anchor) or a world zoom right after a wheel notch.
static struct { long zoom, jump, pull; double t; } g_stat;
static vec3 g_prev_d; static int g_have_prev_d;
static double g_follow_until;
static void reset_game_baseline(void) { g_have_prev_d = 0; }
static void absorb_game_move(vec3 d, vec3 gpos, vec3 grot) {
    vec3 e = g_have_prev_d ? vsub(d, g_prev_d) : v3(0, 0, 0);
    int have = g_have_prev_d;
    g_prev_d = d; g_have_prev_d = 1;
    if (!R.written || R.free || !have) return;
    double t = kc_now();
    if (t < g_follow_until) { rig_from_pose(gpos, grot); return; }   // riding along with a jump-to
    float el = vlen(e);
    if (el > fmaxf(120.0f, R.dist * 0.5f)) {
        g_stat.jump++;
        LOG("game jumped the camera (%.0f m): following it", el);
        g_follow_until = t + 1.2;
        rig_from_pose(gpos, grot);
        return;
    }
    // With something picked in the build menu the wheel turns the building; never zoom then, even
    // if the game moves the camera (its Shift toggle) - zooming there goes through a held orbit button.
    if (g_cfg.wheel_zoom == WHEEL_AUTO && (t - g_wheel_t) < 0.25 && g_wheel_notches != 0 && el > 1e-3f && !(g_cfg.building_no_zoom && build_tool_active())) {
        vec3 f = forward_of(R.out_rot.y, R.out_rot.x);
        if (fabsf(vdot(e, f)) > 0.8f * el) {
            // The game turned the wheel into a zoom, so this is a world zoom (not a UI scroll or building turn).
            g_stat.zoom++;
            float zs = g_wheel_notches * (g_cfg.invert_zoom ? -1.0f : 1.0f);
            R.dist_target = clampf(R.dist_target * powf(0.82f, zs * g_cfg.zoom_sens), dist_min_eff(), g_cfg.dist_max);
            g_wheel_notches = 0;
            return;
        }
    }
    if (vlen(d) > 1e-3f) g_stat.pull++;
}

static int active_for(void *cam) {
    if (cam == g_game_cam && g_following) follow_sync(kc_now());
    return g_cfg.enabled && cam == g_game_cam && g_terrain && R.valid && !g_following;
}

kc_pose_rec g_pose_hist[KC_POSE_HIST];
volatile long g_pose_head;
static void remember_pose(vec3 pos) {
    long h = g_pose_head;
    kc_pose_rec *last = &g_pose_hist[h % KC_POSE_HIST];
    if (h && !memcmp(&last->pos, &pos, sizeof pos)) return;
    kc_pose_rec *r = &g_pose_hist[(h + 1) % KC_POSE_HIST];
    r->seq = -1; MemoryBarrier();
    r->pos = pos; r->focus = v3(R.focus.x, R.focus_y_smooth, R.focus.z);
    MemoryBarrier(); r->seq = h + 1;
    g_pose_head = h + 1;
}

static void write_ours(void *cam) {
    vec3 pos, rot; compute_pose(&pos, &rot);
    remember_pose(pos);
    o_setpos(cam, &pos); o_setrot(cam, &rot);
    R.out_pos = pos; R.out_rot = rot; R.written = 1;
}

// Diagnostics: which places in the game set the main camera. Each new one is logged once with its
// offset in SOVIET64.exe (the vehicle-follow camera shows up here when it runs).
static struct { void *ra; char kind; long n; } g_sites[32]; static int g_nsites;
static void note_site(void *ra, char kind) {
    for (int i = 0; i < g_nsites; i++) if (g_sites[i].ra == ra && g_sites[i].kind == kind) { g_sites[i].n++; return; }
    if (g_nsites >= 32) return;
    g_sites[g_nsites].ra = ra; g_sites[g_nsites].kind = kind; g_sites[g_nsites].n = 1; g_nsites++;
    LOG("main camera set from exe+%llx (%s)", (unsigned long long)((uint8_t *)ra - (uint8_t *)GetModuleHandleA(NULL)),
        kind == 'p' ? "position" : kind == 'l' ? "look-at" : "rotation");
}

// The game's moves this frame (absorbed at the next tick).
static vec3 g_acc_dpos; static int g_acc_set;
static vec3 g_req_pos, g_req_rot;
static void h_setpos(void *c, const vec3 *v) {
    if (c == g_game_cam) note_site(__builtin_return_address(0), 'p');
    if (c == g_game_cam && g_terrain && !R.valid && g_cfg.enabled) rig_from_pose(*v, *CAM_ROT((uint8_t *)c));
    if (!active_for(c)) {
        if (c == g_game_cam && g_following) {
            vec3 p = *v;
            if (g_lock_pend_pos != 0) {   // follow lock: turn the camera around the vehicle with it
                float s = sinf((float)g_lock_pend_pos), k = cosf((float)g_lock_pend_pos);
                float x = p.x - g_lock_veh.x, z = p.z - g_lock_veh.z;
                p.x = g_lock_veh.x + x * k + z * s; p.z = g_lock_veh.z - x * s + z * k;
                g_lock_pend_pos = 0;
            }
            g_fol_pos = p; g_fol_have |= 1;
            o_setpos(c, &p); return;
        }
        o_setpos(c, v); return;
    }
    g_acc_dpos = vadd(g_acc_dpos, vsub(*v, *CAM_POS((uint8_t *)c)));
    g_req_pos = *v; g_acc_set = 1;
    write_ours(c);
}
static void h_setrot(void *c, const vec3 *v) {
    if (!active_for(c)) {
        if (c == g_game_cam && g_following) {
            vec3 r = *v;
            if (g_lock_pend_rot != 0) { r.y = wrap_pi(r.y + (float)g_lock_pend_rot); g_lock_pend_rot = 0; }
            g_fol_rot = r; g_fol_have |= 2;
            o_setrot(c, &r); return;
        }
        o_setrot(c, v); return;
    }
    g_req_rot = *v;   // the game's rotation is only used when following one of its jumps
    write_ours(c);
}
static void h_setlook(void *c, const vec3 *v) {
    if (c == g_game_cam) note_site(__builtin_return_address(0), 'l');
    if (!active_for(c)) { o_setlook(c, v); return; }
    write_ours(c);   // keep the camera in position+rotation mode
}
static void h_setup(void *c, const vec3 *v) {
    if (!active_for(c)) { o_setup(c, v); return; }
}
static void absorb_requests(void) {
    if (R.valid && g_acc_set) absorb_game_move(g_acc_dpos, vadd(R.out_pos, g_acc_dpos), g_req_rot);
    g_acc_dpos = v3(0, 0, 0); g_acc_set = 0;
    double t = kc_now();
    if (t - g_stat.t > 10.0) {
        if (g_stat.zoom || g_stat.jump)
            LOG("game moves (10 s): wheel zooms %ld, jumps %ld (ignored pull frames %ld)", g_stat.zoom, g_stat.jump, g_stat.pull);
        memset(&g_stat, 0, sizeof g_stat); g_stat.t = t;
    }
}

static void h_terr(void *t, int b, void *c1, void *c2, int i, int j) {
    if (g_terrain != t) { LOG("terrain %p", t); g_terrain = t; R.valid = 0; R.written = 0; R.free = 0; }
    o_terr(t, b, c1, c2, i, j);
}

// ---------------------------------------------------------------- DirectInput hooks
static const GUID kMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static void *g_mouse_dev, *g_kbd_dev;
typedef HRESULT (WINAPI *fn_create_dev)(void *, const GUID *, void **, void *);
typedef HRESULT (WINAPI *fn_getstate)(void *, DWORD, void *);
static fn_create_dev o_create_dev; static fn_getstate o_getstate;

static int is_modifier(int code) {
    return code == 0x1D || code == 0x9D || code == 0x2A || code == 0x36 || code == 0x38 || code == 0xB8;
}
static int blockable(int a) {
    // pan_fast stays visible to the game; free-flight keys are only taken while free-flight is on.
    if (a == A_PAN_FAST || a == A_FOLLOW_LOCK) return 0;
    if (a == A_FREE_UP || a == A_FREE_DOWN || a == A_ROLL_LEFT || a == A_ROLL_RIGHT) return R.free;
    return 1;
}

// The wheel goes straight to the camera (and not to the game) while a button orbits, or always
// in "always" mode -- except while a building is selected, where the wheel turns the building.
static int wheel_to_camera(void) {
    if (g_cfg.wheel_zoom == WHEEL_OFF) return 0;
    if (g_rmb_orbit) return 1;
    return g_cfg.wheel_zoom == WHEEL_ALWAYS && !(g_cfg.building_no_zoom && build_tool_active());
}

static HRESULT WINAPI h_getstate(void *d, DWORD n, void *buf) {
    HRESULT r = o_getstate(d, n, buf);
    if (FAILED(r) || !buf) return r;
    if (d == g_kbd_dev && n >= 256) {
        memcpy(g_keys, buf, 256);
        rig_tick();
        g_mdx = g_mdy = g_mdz = 0;
        if ((g_shared.menu_open || g_esc_swallow) && game_window()) ((uint8_t *)buf)[0x01] = 0;
        if (g_following && g_cfg.ground_level && game_window())   // the follow lock key is ours while following
            for (int b = 0; b < BINDS_PER_ACTION; b++) {
                int c = g_cfg.bind[A_FOLLOW_LOCK][b];
                if (c > 0 && c < 0x100 && !is_modifier(c)) ((uint8_t *)buf)[c] = 0;
            }
        if (g_cfg.enabled && g_cfg.block_game_camera_keys && R.valid && !g_following && game_window()) {
            uint8_t *k = buf;
            for (int a = 0; a < A_COUNT; a++) {
                if (!blockable(a)) continue;
                for (int b = 0; b < BINDS_PER_ACTION; b++) {
                    int c = g_cfg.bind[a][b];
                    if (c > 0 && c < 0x100 && !is_modifier(c)) k[c] = 0;
                }
            }
        }
    } else if (d == g_mouse_dev && n >= 16) {
        LONG *ax = buf; uint8_t *btn = (uint8_t *)buf + 12;
        int nb = n >= 20 ? 8 : 4;
        g_mdx += ax[0]; g_mdy += ax[1]; g_mdz += ax[2];
        if (ax[2] && game_window()) { g_wheel_t = kc_now(); g_wheel_notches += (float)ax[2] / 120.0f; }
        memcpy(g_mbtn, btn, nb);
        {   // clicks over the menu are the menu's; a button pressed there stays hidden from the
            // game until it is released, even if the menu closes meanwhile (the close button)
            static uint8_t menu_held[8];
            int over = g_shared.menu_open && game_window() && menu_cursor_over();
            for (int i = 0; i < nb; i++) {
                if (over && (btn[i] & 0x80)) menu_held[i] = 1;
                if (!(btn[i] & 0x80)) menu_held[i] = 0;
                if (menu_held[i] || over) btn[i] = 0;
            }
            if (over) { if (ax[2]) g_shared.menu_wheel += ax[2]; ax[2] = 0; g_wheel_notches = 0; }
        }
        if (g_cfg.enabled && R.valid && !g_following && game_window()) {
            for (int a = 0; a < A_COUNT; a++)
                for (int bb = 0; bb < BINDS_PER_ACTION; bb++) {
                    int c = g_cfg.bind[a][bb];
                    if (c >= 0x100 && c - 0x100 < nb && c != KC_MOUSE(0)) btn[c - 0x100] = 0;
                }
            // The right button belongs to the camera while it is held: the game does not see it, so
            // nothing else turns or moves with it (in build tools the game turns the piece being
            // placed with it). A click without dragging is handed to the game afterwards, so
            // right-click to cancel or deselect still works.
            if (g_cfg.right_drag != RD_OFF) {
                static int held, replay;
                if (btn[1] & 0x80) {
                    if (!held) {
                        held = 1; g_rmb_travel = 0;
                        if (g_rmb_mode == RD_GAME) g_rmb_mode = RD_OFF;   // left over from the last press
                    }
                    g_rmb_travel += labs(ax[0]) + labs(ax[1]);
                    if (g_rmb_mode != RD_GAME) btn[1] = 0;   // RD_GAME: a hold the game uses (flatten terrain)
                } else if (held) {
                    held = 0;
                    if (g_rmb_travel < 8 && g_rmb_mode != RD_GAME) replay = 2;   // a click: show it to the game for two polls
                }
                if (replay > 0 && !held) { btn[1] = 0x80; replay--; }
            }
            if (g_orbiting) { ax[0] = 0; ax[1] = 0; }
            if (wheel_to_camera()) ax[2] = 0;
        }
    }
    return r;
}

static void patch_vtbl(void **vtbl, int idx, void *repl, void **orig) {
    if (vtbl[idx] == repl) return;
    DWORD old; VirtualProtect(&vtbl[idx], sizeof(void *), PAGE_READWRITE, &old);
    *orig = vtbl[idx]; vtbl[idx] = repl;
    VirtualProtect(&vtbl[idx], sizeof(void *), old, &old);
}
static HRESULT WINAPI h_create_dev(void *di, const GUID *g, void **out, void *outer) {
    HRESULT r = o_create_dev(di, g, out, outer);
    if (SUCCEEDED(r) && out && *out) {
        if (!memcmp(g, &kMouse, sizeof(GUID))) g_mouse_dev = *out;
        if (!memcmp(g, &kKeyboard, sizeof(GUID))) g_kbd_dev = *out;
        patch_vtbl(*(void ***)*out, 9, h_getstate, (void **)&o_getstate);
    }
    return r;
}

// ---------------------------------------------------------------- hook install
static void *iat_hook(HMODULE mod, const char *dll, const char *name, void *repl) {
    uint8_t *base = (uint8_t *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR *d = (void *)(base + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp((char *)(base + d->Name), dll)) continue;
        IMAGE_THUNK_DATA *orig = (void *)(base + d->OriginalFirstThunk);
        IMAGE_THUNK_DATA *thunk = (void *)(base + d->FirstThunk);
        for (; orig->u1.AddressOfData; orig++, thunk++) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (void *)(base + orig->u1.AddressOfData);
            if (strcmp((char *)ibn->Name, name)) continue;
            DWORD old; void *prev = (void *)thunk->u1.Function;
            VirtualProtect(&thunk->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
            thunk->u1.Function = (ULONG_PTR)repl;
            VirtualProtect(&thunk->u1.Function, sizeof(void *), old, &old);
            return prev;
        }
    }
    return NULL;
}

// Find the routine that copies the game camera into the render camera:
//   lea rdx,[rip+render_cam] ; mov ecx,7 ; lea rax,[rip+game_cam]
static int find_cameras(HMODULE exe) {
    uint8_t *base = (uint8_t *)exe;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t *p = base + s->VirtualAddress, *end = p + s->Misc.VirtualSize - 20;
        for (; p < end; p++) {
            if (p[0] == 0x48 && p[1] == 0x8D && p[2] == 0x15 && p[7] == 0xB9 && p[8] == 0x07 && p[9] == 0 && p[10] == 0 &&
                p[11] == 0 && p[12] == 0x48 && p[13] == 0x8D && p[14] == 0x05) {
                int32_t r1, r2; memcpy(&r1, p + 3, 4); memcpy(&r2, p + 15, 4);
                g_render_cam = p + 7 + r1; g_game_cam = p + 19 + r2;
                LOG("camera copy at exe+%llx: game cam %p, render cam %p", (unsigned long long)(p - base), g_game_cam, g_render_cam);
                return 1;
            }
        }
    }
    return 0;
}

// ---- build tools that take the right mouse button
// In the game's camera routine, the right-drag pan is skipped while one of four flags in a global
// game-state object is set (road, rail and similar tools):
//   cmp [rdi+A],r14b ; jne ; cmp [rdi+B],r14b ; jne ; cmp [rdi+C],r14b ; je ... ; cmp [rdi+D],r14b
// The object is what the routine is called with: lea rcx,[rip+obj] ; call routine.
static uint8_t *g_tool_obj; static uint32_t g_tool_off[4];
static int tool_flags_set(void) {
    if (!g_tool_obj) return 0;
    for (int i = 0; i < 4; i++) if (g_tool_obj[g_tool_off[i]]) return 1;
    return 0;
}
// The construction type selected in the build menu (a building, road, pipe, terrain tool, ...),
// or NULL. It starts with its name.
static uint32_t g_sel_off;
static const char *selected_tool(void) {
    if (!g_tool_obj || !g_sel_off) return NULL;
    return *(const char **)(g_tool_obj + g_sel_off);
}
static int build_tool_active(void) { return tool_flags_set() || selected_tool() != NULL; }
static void find_tool_flags(HMODULE exe) {
    uint8_t *base = (uint8_t *)exe;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t *lo = base + s->VirtualAddress, *hi = lo + s->Misc.VirtualSize - 80;
        for (uint8_t *p = lo; p < hi; p++) {
            if (!(p[0] == 0x44 && p[1] == 0x38 && p[2] == 0xB7 && p[7] == 0x75 &&
                  p[9] == 0x44 && p[10] == 0x38 && p[11] == 0xB7 && p[16] == 0x75 &&
                  p[18] == 0x44 && p[19] == 0x38 && p[20] == 0xB7 && p[25] == 0x74 &&
                  p[58] == 0x44 && p[59] == 0x38 && p[60] == 0xB7)) continue;
            uint32_t o[4]; memcpy(&o[0], p + 3, 4); memcpy(&o[1], p + 12, 4); memcpy(&o[2], p + 21, 4); memcpy(&o[3], p + 61, 4);
            if (o[0] > 0x10000 || o[1] > 0x10000 || o[2] > 0x10000 || o[3] > 0x10000) continue;
            // the routine containing the check is the nearest "lea rcx,[rip+obj] ; call routine"
            // target at or before it; obj is the game-state object
            uint8_t *f = NULL, *obj = NULL; int nobj = 0;
            for (uint8_t *q = lo; q < hi; q++) {
                if (!(q[0] == 0x48 && q[1] == 0x8D && q[2] == 0x0D && q[7] == 0xE8)) continue;
                int32_t r1, r2; memcpy(&r1, q + 3, 4); memcpy(&r2, q + 8, 4);
                uint8_t *tg = q + 12 + r2, *ob = q + 7 + r1;
                if (tg > p || tg < p - 0x20000) continue;
                if (!f || tg > f) { f = tg; obj = ob; nobj = 1; }
                else if (tg == f && ob != obj) nobj++;
            }
            if (!f || nobj != 1) { LOG("build-tool flags: no single caller of the camera routine; right drag always pans"); return; }
            g_tool_obj = obj; memcpy(g_tool_off, o, sizeof o);
            // the selected construction type: the nearest "mov rbx,[rdi+X] ; ... ; test rbx,rbx" before it
            for (uint8_t *q = p - 7; q > p - 0x1000 && q > lo; q--) {
                if (!(q[0] == 0x48 && q[1] == 0x8B && q[2] == 0x9F)) continue;
                uint32_t off; memcpy(&off, q + 3, 4);
                if (off < 0x100 || off > 0x40000) continue;
                int ok = 0;
                for (int k = 7; k < 32; k++) if (q[k] == 0x48 && q[k + 1] == 0x85 && q[k + 2] == 0xDB) { ok = 1; break; }
                if (ok) { g_sel_off = off; break; }
            }
            LOG("build-tool flags at exe+%llx +%x +%x +%x +%x, selection +%x", (unsigned long long)(obj - base), o[0], o[1], o[2], o[3], g_sel_off);
            return;
        }
    }
    LOG("build-tool flags not found; right drag always pans");
}

// ---- the game's vehicle-follow camera
// The camera routine first lets a follow controller (a pointer in the game-state object) run:
//   mov rcx,[rdi+C] ; call update ; test al,al ; jne <skip the map camera>
// and update returns the controller's "active" byte: movzx r14d,byte [rcx+A] near its start.
static uint32_t g_follow_ctrl_off, g_follow_active_off;
static uint8_t *follow_ctrl(void) {
    if (!g_tool_obj || !g_follow_ctrl_off) return NULL;
    uint8_t *c = *(uint8_t **)(g_tool_obj + g_follow_ctrl_off);
    if (!c) return NULL;
    static uint8_t *checked;
    if (c != checked) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(c, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            (uint8_t *)mbi.BaseAddress + mbi.RegionSize < c + 0x80) return NULL;
        checked = c;
    }
    return c;
}
static int game_following(void) { uint8_t *c = follow_ctrl(); return c && c[g_follow_active_off] != 0; }
// A page of floats within rip-relative reach of SOVIET64.exe's code, for repointed constants:
// [0] follow zoom limit, [1] follow terrain clearance, [2] wheel zoom-in height check.
static float *near_floats(void) {
    static float *page;
    if (page) return page;
    uintptr_t img = (uintptr_t)GetModuleHandleA(NULL);
    for (uintptr_t a = (img & ~(uintptr_t)0xFFFF) - 0x10000; a > img - 0x70000000u; a -= 0x10000) {
        void *m = VirtualAlloc((void *)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (m) { page = m; break; }
    }
    return page;
}

// ---- wheel zoom close to the ground
// The game takes a wheel notch as a zoom in only while the camera is more than 20 m above the
// terrain (the camera is ours, often lower), and Kenshi Cam notices a wheel zoom by the game's
// move: so near the ground one wheel direction did nothing (zoom in, or zoom out when inverted).
//   movaps xmm0,xmm9 ; addss xmm0,[rip+20.0] ; comiss xmm1,xmm0      (xmm9 = terrain height)
// The check's 20 is pointed at a very low value. The game still keeps its own camera 20 m up.
static void patch_zoom_in_check(HMODULE exe) {
    uint8_t *base = (uint8_t *)exe;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    uint8_t *hit = NULL; int n = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t *lo = base + s->VirtualAddress, *hi = lo + s->Misc.VirtualSize - 16;
        for (uint8_t *p = lo; p < hi; p++) {
            if (!(p[0] == 0x41 && p[1] == 0x0F && p[2] == 0x28 && p[3] == 0xC1 && p[4] == 0xF3 && p[5] == 0x0F && p[6] == 0x58 &&
                  p[7] == 0x05 && p[12] == 0x0F && p[13] == 0x2F && p[14] == 0xC8)) continue;
            int32_t d; memcpy(&d, p + 8, 4); float v; memcpy(&v, p + 12 + d, 4);
            if (v == 20.0f) { hit = p + 4; n++; }
        }
    }
    float *f = near_floats();
    if (n != 1 || !f) { LOG("wheel zoom height check: %d candidates; zooming in by wheel needs 20 m of height", n); return; }
    f[2] = -1e9f;
    int32_t d = (int32_t)((uint8_t *)&f[2] - (hit + 8));
    DWORD old;
    if (!VirtualProtect(hit + 4, 4, PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy(hit + 4, &d, 4);
    VirtualProtect(hit + 4, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    LOG("wheel zoom height check at exe+%llx removed", (unsigned long long)(hit - base));
}

// ---- closer follow camera (ground-level option)
// The follow controller clamps its zoom with a shared constant 25.0 at two places:
//   movss xmm3,[rip+25.0] ; ... ; call zoom_clamp
// Those two loads are pointed at a float of ours, placed within 2 GB of the code.
static uint8_t *g_fz_site[3]; static int32_t g_fz_orig[3]; static float *g_fz_val; static int g_fz_n;
// The follow pose: the camera sits a horizontal distance (+D) from the vehicle and a height (+H)
// above it, and at least 5 m above the terrain (one more shared constant, g_fz_site[2]):
//   movss xmm3,[rbx+H] ; movss xmm2,[rbx+D] ; ... ; call place      (right after the zoom clamp)
//   place: ... movss xmm2,[rip+5.0] ; ... ; call keep_above_terrain
static uint32_t g_fol_h_off, g_fol_d_off;
static void find_follow_zoom(uint8_t *update) {
    uint8_t *hits[4]; int n = 0; uint8_t *callee = NULL;
    for (uint8_t *p = update - 0x4000; p < update && n < 4; p++) {
        if (!(p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x10 && p[3] == 0x1D)) continue;
        int32_t d; memcpy(&d, p + 4, 4);
        float v; memcpy(&v, p + 8 + d, 4);
        if (v != 25.0f) continue;
        for (int k = 8; k < 0x40; k++) if (p[k] == 0xE8) {
            int32_t r; memcpy(&r, p + k + 1, 4);
            uint8_t *tg = p + k + 5 + r;
            if (!callee) callee = tg;
            if (tg == callee) hits[n++] = p;
            break;
        }
    }
    if (n != 2) { LOG("follow zoom limit: %d candidates; the follow camera keeps its own limit", n); return; }
    g_fz_val = near_floats();
    if (!g_fz_val) { LOG("follow zoom limit: no memory near the code"); return; }
    g_fz_val[0] = 25.0f; g_fz_val[1] = 5.0f;
    for (int i = 0; i < 2; i++) { g_fz_site[i] = hits[i]; memcpy(&g_fz_orig[i], hits[i] + 4, 4); }
    g_fz_n = 2;
    // level with the vehicle: the height/distance fields and the terrain clearance
    {
        uint8_t *p = hits[0] + 8, *place = NULL; uint32_t h = 0, dd = 0; int calls = 0;
        for (; p < hits[0] + 0x80; p++) {
            if (p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x10 && p[3] == 0x9B) memcpy(&h, p + 4, 4);
            if (p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x10 && p[3] == 0x93) memcpy(&dd, p + 4, 4);
            if (p[0] == 0xE8 && ++calls == 2) { int32_t r; memcpy(&r, p + 1, 4); place = p + 5 + r; break; }
        }
        uint8_t *clr = NULL;
        if (place && h && dd && h < 0x1000 && dd < 0x1000)
            for (uint8_t *q = place; q < place + 0x120; q++) {
                if (!(q[0] == 0xF3 && q[1] == 0x0F && q[2] == 0x10 && q[3] == 0x15)) continue;
                int32_t d; memcpy(&d, q + 4, 4); float v; memcpy(&v, q + 8 + d, 4);
                if (v == 5.0f) { clr = q; break; }
            }
        if (clr) {
            g_fol_h_off = h; g_fol_d_off = dd;
            g_fz_site[2] = clr; memcpy(&g_fz_orig[2], clr + 4, 4); g_fz_n = 3;
            LOG("follow pose: height +%x, distance +%x, terrain clearance at exe+%llx", h, dd,
                (unsigned long long)(clr - (uint8_t *)GetModuleHandleA(NULL)));
        } else LOG("follow pose fields not found; the follow camera keeps its height");
    }
    LOG("follow zoom limit at exe+%llx, exe+%llx", (unsigned long long)(hits[0] - (uint8_t *)GetModuleHandleA(NULL)),
        (unsigned long long)(hits[1] - (uint8_t *)GetModuleHandleA(NULL)));
}
// Point the two loads at our value (ground-level camera on) or back at the game's 25.
static void apply_follow_zoom(void) {
    static int applied = -1; static float applied_v;
    if (!g_fz_n) return;
    int on = g_cfg.enabled && g_cfg.ground_level;
    if (on == applied && (!on || (applied_v == g_cfg.follow_min && g_fz_val[1] == g_cfg.ground_height))) return;
    g_fz_val[0] = g_cfg.follow_min; g_fz_val[1] = g_cfg.ground_height;
    if (on != applied) {
        for (int i = 0; i < g_fz_n; i++) {
            int32_t d = on ? (int32_t)((uint8_t *)&g_fz_val[i < 2 ? 0 : 1] - (g_fz_site[i] + 8)) : g_fz_orig[i];
            DWORD old;
            if (!VirtualProtect(g_fz_site[i] + 4, 4, PAGE_EXECUTE_READWRITE, &old)) continue;
            memcpy(g_fz_site[i] + 4, &d, 4);
            VirtualProtect(g_fz_site[i] + 4, 4, old, &old);
        }
        FlushInstructionCache(GetCurrentProcess(), NULL, 0);
        LOG("follow camera limits: %s", on ? "ours" : "the game's (25 m zoom, 5 m above the terrain)");
    }
    applied = on; applied_v = g_cfg.follow_min;
}

// Level with the vehicle: zoomed in, lower the follow camera's height above the vehicle toward eye
// level (ground-level option). The height the player sets (the game's zoom/rotate toggle) is kept:
// changes to the field that aren't ours are added to it.
static void follow_level(int following) {
    static float user_h, written; static int active;
    uint8_t *c = follow_ctrl();
    int on = following && c && g_fol_h_off && g_cfg.enabled && g_cfg.ground_level;
    if (!on) {
        if (active && c && *(float *)(c + g_fol_h_off) == written) *(float *)(c + g_fol_h_off) = user_h;
        active = 0; return;
    }
    float *hp = (float *)(c + g_fol_h_off), d = *(float *)(c + g_fol_d_off);
    if (!active) { user_h = *hp; written = *hp; active = 1; }
    user_h = fmaxf(user_h + (*hp - written), 0.0f);
    float lo = g_cfg.follow_min, hi = fmaxf(lo + 1.0f, 30.0f);
    float s = clampf((d - lo) / (hi - lo), 0.0f, 1.0f);
    s = s * s * (3.0f - 2.0f * s);
    float eye = fminf(g_cfg.ground_height + 0.5f, user_h);
    written = eye + (user_h - eye) * s;
    *hp = written;
}

// Follow lock (ground-level option, L): the follow camera keeps its place relative to the vehicle
// and turns with it. The game places the camera in the direction it already is from the vehicle,
// and reads the camera back each frame, so turning the pose it sets by the vehicle's heading change
// is enough. The vehicle's node: mov rcx,[rbx+V] ; lea rdx,[rbp+x] ; add rcx,N ; ... ; call GetMatrix.
typedef void *(*fn_getmatrix)(void *node, float *out16);
static fn_getmatrix p_getmatrix; static uint32_t g_veh_off, g_veh_node_off;
static int g_follow_lock;
static int follow_vehicle(vec3 *pos, float *heading) {
    uint8_t *c = follow_ctrl();
    if (!c || !p_getmatrix || !g_veh_node_off) return 0;
    uint8_t *veh = *(uint8_t **)(c + g_veh_off);
    if (!veh) return 0;
    static uint8_t *checked;
    if (veh != checked) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(veh + g_veh_node_off, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
        checked = veh;
    }
    float m[16];
    p_getmatrix(veh + g_veh_node_off, m);
    vec3 t = v3(m[12], m[13], m[14]);
    if (!(isfinite(t.x) && isfinite(t.z)) || (g_game_cam && vlen(vsub(t, *CAM_POS((uint8_t *)g_game_cam))) > 2000.0f)) return 0;
    float hx = m[8], hz = m[10];
    if (hx * hx + hz * hz < 0.1f) { hx = m[0]; hz = m[2]; }
    if (hx * hx + hz * hz < 0.1f) return 0;
    *pos = t; *heading = atan2f(hx, hz);
    return 1;
}
static void follow_lock_tick(int following) {
    static int prev_key, have; static float prev_h;
    int key = game_window() && act_down(A_FOLLOW_LOCK);
    int usable = following && g_cfg.enabled && g_cfg.ground_level && p_getmatrix && g_veh_node_off;
    if (key && !prev_key && usable) {
        g_follow_lock = !g_follow_lock;
        LOG("follow lock %s", g_follow_lock ? "on: the camera turns with the vehicle" : "off");
    }
    prev_key = key;
    vec3 p; float h;
    if (!usable || !g_follow_lock || !follow_vehicle(&p, &h)) { have = 0; g_lock_pend_pos = g_lock_pend_rot = 0; return; }
    if (have) {
        float dh = wrap_pi(h - prev_h);
        if (fabsf(dh) < 0.5f) { g_lock_pend_pos += dh; g_lock_pend_rot += dh; }   // ignore glitches
    }
    prev_h = h; have = 1; g_lock_veh = p;
}
static void find_follow_vehicle(HMODULE exe, HMODULE c3d, uint8_t *update) {
    void *gm = GetProcAddress(c3d, "?GetMatrix@C3D_NODE@@QEAA?AVC3DMATRIX@@XZ");
    if (!gm) { LOG("follow lock: GetMatrix not found"); return; }
    (void)exe;
    int n = 0;
    for (uint8_t *p = update - 0x6000; p < update; p++) {
        if (!(p[0] == 0x48 && p[1] == 0x8B && p[2] == 0x4B && p[4] == 0x48 && p[5] == 0x8D && p[6] == 0x55 &&
              p[8] == 0x48 && p[9] == 0x81 && p[10] == 0xC1)) continue;
        for (int k = 15; k < 0x30; k++) if (p[k] == 0xFF && p[k + 1] == 0x15) {
            int32_t r; memcpy(&r, p + k + 2, 4);
            void **slot = (void **)(p + k + 6 + r);
            if (*slot == gm) { g_veh_off = p[3]; memcpy(&g_veh_node_off, p + 11, 4); n++; }
            break;
        }
    }
    if (n != 1 || g_veh_node_off > 0x100000) { g_veh_node_off = 0; LOG("follow lock: vehicle node not found (%d)", n); return; }
    p_getmatrix = (fn_getmatrix)gm;
    LOG("follow lock: vehicle at controller +%x, node +%x", g_veh_off, g_veh_node_off);
}

static void find_follow(HMODULE exe) {
    if (!g_tool_obj) { LOG("vehicle follow: needs the game-state object; not detected"); return; }
    uint8_t *base = (uint8_t *)exe;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    int n = 0; uint32_t co = 0, ao = 0; uint8_t *upd = NULL;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t *lo = base + s->VirtualAddress, *hi = lo + s->Misc.VirtualSize - 16;
        for (uint8_t *p = lo; p < hi; p++) {
            if (!(p[0] == 0x48 && p[1] == 0x8B && p[2] == 0x4F && p[4] == 0xE8 && p[9] == 0x84 && p[10] == 0xC0 && p[11] == 0x0F && p[12] == 0x85)) continue;
            int32_t r; memcpy(&r, p + 5, 4);
            uint8_t *f = p + 9 + r;
            if (f < lo || f > hi - 0x40) continue;
            for (int k = 0; k < 0x38; k++)
                if (f[k] == 0x44 && f[k + 1] == 0x0F && f[k + 2] == 0xB6 && f[k + 3] == 0x71) { co = p[3]; ao = f[k + 4]; upd = f; n++; break; }
        }
    }
    if (n != 1) { LOG("vehicle follow: controller not found (%d candidates); following a vehicle may not work", n); return; }
    g_follow_ctrl_off = co; g_follow_active_off = ao;
    find_follow_zoom(upd);
    find_follow_vehicle(exe, GetModuleHandleA("C3DDLL64.dll"), upd);
    LOG("vehicle follow: controller at game state +%x, active flag +%x", co, ao);
}

// ---- sun direction: the lighting the game renders with, read back each time it is applied
typedef void (*fn_setlighting)(void *mp, void *lighting);
typedef void (*fn_setlighting2)(void *mp, void *lighting, float f);
typedef vec3 *(*fn_getsun)(void *lighting, vec3 *ret);
static fn_setlighting o_setlighting; static fn_setlighting2 o_setlighting2; static fn_getsun p_getsun;
static void note_sun(void *lighting) {
    static int logged; static double last_log;
    if (!lighting || !p_getsun) return;
    vec3 d; p_getsun(lighting, &d);
    float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (!(l > 1e-4f && l < 1e4f)) return;
    g_shared.sun = v3(d.x / l, d.y / l, d.z / l); g_shared.have_sun = 1;
    double t = kc_now();
    if (logged < 1 || t - last_log > 120.0) { logged++; last_log = t; LOG("sun direction (%.3f %.3f %.3f)", d.x / l, d.y / l, d.z / l); }
}
static void h_setlighting(void *mp, void *lighting) { o_setlighting(mp, lighting); note_sun(lighting); }
static void h_setlighting2(void *mp, void *lighting, float f) { o_setlighting2(mp, lighting, f); note_sun(lighting); }

// ---- end of the 3D frame: the post-processed scene has just been written to the back buffer and
// the game's windows and cursor are drawn after this, so the marker goes here (under them)
typedef void (*fn_renderfinal)(void *pe, float f);
static fn_renderfinal o_renderfinal;
static void h_renderfinal(void *pe, float f) { o_renderfinal(pe, f); overlay_after_scene(); }

// ---- the cursor position the game sees: while the pointer is over the settings menu the game is
// told it is far off-screen, so its buttons don't light up or react under the menu and it doesn't
// draw its own cursor there (the menu draws one). The engine reads it with GetCursorPos.
static BOOL WINAPI h_getcursorpos(POINT *p) {
    BOOL r = GetCursorPos(p);
    if (r && p && g_shared.menu_open && menu_cursor_over()) { p->x = -10000; p->y = -10000; }
    return r;
}

static int g_hooked;
static void install_hooks(void) {
    if (g_hooked) return; g_hooked = 1;
    HMODULE exe = GetModuleHandleA(NULL), c3d = GetModuleHandleA("C3DDLL64.dll");
    {
        int n = 0;
        if (c3d && iat_hook(c3d, "USER32.dll", "GetCursorPos", (void *)h_getcursorpos)) n++;
        if (iat_hook(exe, "USER32.dll", "GetCursorPos", (void *)h_getcursorpos)) n++;
        LOG("cursor position hooks: %d", n);
    }
    if (!c3d || !find_cameras(exe)) { LOG("could not find the game camera; Kenshi Cam disabled"); return; }
#define CAMV "C3D_CAMERA@@QEAAXVC3DVECTOR3@@@Z"
    o_setpos = iat_hook(exe, "C3DDLL64.dll", "?ViewSetPosition@" CAMV, h_setpos);
    o_setrot = iat_hook(exe, "C3DDLL64.dll", "?ViewSetRotation@" CAMV, h_setrot);
    o_setlook = iat_hook(exe, "C3DDLL64.dll", "?ViewSetLookAt@" CAMV, h_setlook);
    o_setup = iat_hook(exe, "C3DDLL64.dll", "?ViewSetUpVector@" CAMV, h_setup);
    o_terr = iat_hook(exe, "C3DDLL64.dll", "?Render@C3D_TERRAIN@@QEAAX_NPEAVC3D_CAMERA@@0HH@Z", h_terr);
    p_collide = (fn_collide)GetProcAddress(c3d, "?CollisionTerrainHeightOverPoint@C3D_TERRAIN@@QEAAMVC3DVECTOR3@@@Z");
    if (!o_setpos || !o_setrot || !o_setlook || !o_setup || !o_terr || !p_collide) {
        LOG("missing engine functions (%p %p %p %p %p %p); Kenshi Cam disabled", o_setpos, o_setrot, o_setlook, o_setup, o_terr, p_collide);
        if (o_setpos) iat_hook(exe, "C3DDLL64.dll", "?ViewSetPosition@" CAMV, o_setpos);
        if (o_setrot) iat_hook(exe, "C3DDLL64.dll", "?ViewSetRotation@" CAMV, o_setrot);
        if (o_setlook) iat_hook(exe, "C3DDLL64.dll", "?ViewSetLookAt@" CAMV, o_setlook);
        if (o_setup) iat_hook(exe, "C3DDLL64.dll", "?ViewSetUpVector@" CAMV, o_setup);
        if (o_terr) iat_hook(exe, "C3DDLL64.dll", "?Render@C3D_TERRAIN@@QEAAX_NPEAVC3D_CAMERA@@0HH@Z", o_terr);
        g_game_cam = NULL;
        return;
    }
    find_tool_flags(exe);
    find_follow(exe);
    patch_zoom_in_check(exe);
    p_getsun = (fn_getsun)GetProcAddress(c3d, "?GetSunDirection@C3D_LIGHTING@@QEAA?AVC3DVECTOR3@@XZ");
    if (p_getsun) {
        o_setlighting = iat_hook(exe, "C3DDLL64.dll", "?RenderingSetLighting@C3D_MIDDLEPOINT@@QEAAXPEAVC3D_LIGHTING@@@Z", h_setlighting);
        o_setlighting2 = iat_hook(exe, "C3DDLL64.dll", "?RenderingSetLighting2@C3D_MIDDLEPOINT@@QEAAXPEAVC3D_LIGHTING@@M@Z", h_setlighting2);
    }
    if (!o_setlighting && !o_setlighting2) LOG("sun direction not available; the marker uses a fixed light");
    o_renderfinal = iat_hook(exe, "C3DDLL64.dll", "?RenderFinal@C3D_POSTEFFECT@@QEAAXM@Z", h_renderfinal);
    if (!o_renderfinal) LOG("RenderFinal not found; the marker is drawn over the game's windows");
    overlay_install();
    LOG("hooks installed");
}

// ---------------------------------------------------------------- dinput8 exports
static HMODULE g_real;
typedef HRESULT (WINAPI *fn_di8create)(HINSTANCE, DWORD, REFIID, void **, void *);
__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE h, DWORD ver, REFIID riid, void **out, void *outer) {
    fn_di8create real = (fn_di8create)GetProcAddress(g_real, "DirectInput8Create");
    if (!real) return E_FAIL;
    HRESULT r = real(h, ver, riid, out, outer);
    if (SUCCEEDED(r) && out && *out && GetModuleHandleA("C3DDLL64.dll")) {
        patch_vtbl(*(void ***)*out, 3, h_create_dev, (void **)&o_create_dev);
        install_hooks();
    }
    return r;
}
__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
__declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID i, void **o) {
    typedef HRESULT (WINAPI *fn)(REFCLSID, REFIID, void **);
    fn f = (fn)GetProcAddress(g_real, "DllGetClassObject");
    return f ? f(c, i, o) : CLASS_E_CLASSNOTAVAILABLE;
}
__declspec(dllexport) HRESULT WINAPI DllRegisterServer(void) { return S_OK; }
__declspec(dllexport) HRESULT WINAPI DllUnregisterServer(void) { return S_OK; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *res) {
    (void)res;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        QueryPerformanceFrequency(&g_freq); QueryPerformanceCounter(&g_t0);
        GetModuleFileNameA(inst, g_dir, MAX_PATH);
        char *slash = strrchr(g_dir, '\\'); if (slash) slash[1] = 0;
        char exe[MAX_PATH]; GetModuleFileNameA(NULL, exe, MAX_PATH);
        int is_game = strstr(exe, "SOVIET64") || strstr(exe, "soviet64");
        if (is_game) {
            char p[MAX_PATH];
            snprintf(p, MAX_PATH, "%skenshicam.log", g_dir); g_log = fopen(p, "w");
            snprintf(g_cfg_path, MAX_PATH, "%skenshicam.ini", g_dir);
            char err[160]; int existed = cfg_load(&g_cfg, g_cfg_path, err, sizeof err);
            WIN32_FILE_ATTRIBUTE_DATA fa;
            if (GetFileAttributesExA(g_cfg_path, GetFileExInfoStandard, &fa)) g_cfg_mtime = fa.ftLastWriteTime;
            LOG("Kenshi Cam %s loaded; config %s%s%s", KC_VERSION, existed ? "read" : "created with defaults", err[0] ? ": " : "", err);
        } else {
            cfg_defaults(&g_cfg); g_cfg.enabled = 0;
        }
        char sys[MAX_PATH]; GetSystemDirectoryA(sys, MAX_PATH); strcat(sys, "\\dinput8.dll");
        g_real = LoadLibraryA(sys);
        if (!g_real) LOG("could not load the system dinput8.dll");
    }
    return TRUE;
}
