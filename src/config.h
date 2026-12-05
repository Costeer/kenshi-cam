// kenshicam.ini settings.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include "keys.h"

enum {
    A_PAN_FWD, A_PAN_BACK, A_PAN_LEFT, A_PAN_RIGHT, A_PAN_FAST,
    A_ROT_LEFT, A_ROT_RIGHT, A_ORBIT, A_ZOOM_IN, A_ZOOM_OUT,
    A_FREE_TOGGLE, A_FREE_UP, A_FREE_DOWN, A_ROLL_LEFT, A_ROLL_RIGHT,
    A_MENU, A_FOLLOW_LOCK, A_COUNT
};
#define BINDS_PER_ACTION 2

static const struct { const char *name; const char *def[BINDS_PER_ACTION]; } g_action_defs[A_COUNT] = {
    [A_PAN_FWD]     = {"pan_forward",       {"W", "UP"}},
    [A_PAN_BACK]    = {"pan_back",          {"S", "DOWN"}},
    [A_PAN_LEFT]    = {"pan_left",          {"A", "LEFT"}},
    [A_PAN_RIGHT]   = {"pan_right",         {"D", "RIGHT"}},
    [A_PAN_FAST]    = {"pan_fast",          {"LSHIFT", "NONE"}},
    [A_ROT_LEFT]    = {"rotate_left",       {"NONE", "NONE"}},
    [A_ROT_RIGHT]   = {"rotate_right",      {"NONE", "NONE"}},
    [A_ORBIT]       = {"orbit_hold",        {"MOUSE_MIDDLE", "NONE"}},
    [A_ZOOM_IN]     = {"zoom_in",           {"HOME", "NONE"}},
    [A_ZOOM_OUT]    = {"zoom_out",          {"END", "NONE"}},
    [A_FREE_TOGGLE] = {"freeflight_toggle", {"F8", "NONE"}},
    [A_FREE_UP]     = {"freeflight_up",     {"R", "NONE"}},
    [A_FREE_DOWN]   = {"freeflight_down",   {"F", "NONE"}},
    [A_ROLL_LEFT]   = {"freeflight_roll_left",  {"Z", "NONE"}},
    [A_ROLL_RIGHT]  = {"freeflight_roll_right", {"C", "NONE"}},
    [A_MENU]        = {"settings_menu",     {"F10", "NONE"}},
    [A_FOLLOW_LOCK] = {"follow_lock",       {"L", "NONE"}},
};

enum { WHEEL_OFF, WHEEL_AUTO, WHEEL_ALWAYS };

enum { RD_OFF, RD_ORBIT, RD_PAN,
       RD_WAIT, RD_GAME };   // internal: deciding between orbit and the game's hold; the hold went to the game
enum { MC_SHOW, MC_DIM, MC_HIDE };

typedef struct {
    int bind[A_COUNT][BINDS_PER_ACTION];
    float move_sens, rotate_sens, zoom_sens, mouse_orbit_sens, mouse_pan_sens;
    int invert_yaw, invert_pitch, invert_zoom;
    int edge_scroll; int edge_margin;
    int rotate_steps; float rotate_step_deg;
    float pitch_min_deg, pitch_max_deg, orbit_floor_deg;
    float dist_min, dist_max, dist_min_free;
    float pan_speed, fast_mult;
    float pan_zoom_exp;          // keyboard pan speed ~ distance^this (1 = proportional)
    int ground_level;            // let the camera come right down to the ground
    float ground_height;         // ...this close (metres above the terrain)
    float follow_min;            // with ground_level: closest zoom of the game's vehicle-follow camera
    int show_pivot;
    int wheel_zoom;
    int lock_cursor_while_orbiting;
    int right_drag;     // RD_OFF / RD_ORBIT / RD_PAN
    int look_up;                 // the view may tilt above the horizon
    int build_orbit;             // right drag orbits while a build tool / building is selected
    int orbit_wheel_zoom;        // the wheel zooms while a mouse button orbits
    int building_no_zoom;        // no wheel zoom while something is selected in the build menu
    float marker_scale;
    unsigned marker_color;       // 0xRRGGBB
    int marker_covered;          // MC_SHOW / MC_DIM / MC_HIDE: parts behind the scene
    int block_game_camera_keys;
    int enabled;
} kc_config;

static void cfg_defaults(kc_config *c) {
    for (int a = 0; a < A_COUNT; a++)
        for (int b = 0; b < BINDS_PER_ACTION; b++) c->bind[a][b] = key_from_name(g_action_defs[a].def[b]);
    c->move_sens = c->rotate_sens = c->zoom_sens = 1.0f; c->mouse_orbit_sens = 1.0f; c->mouse_pan_sens = 1.0f;
    c->invert_yaw = c->invert_pitch = c->invert_zoom = 0;
    c->edge_scroll = 0; c->edge_margin = 3;
    c->rotate_steps = 0; c->rotate_step_deg = 45.0f;
    c->pitch_min_deg = -45.0f; c->pitch_max_deg = 89.0f; c->orbit_floor_deg = 3.0f;
    c->dist_min = 15.0f; c->dist_max = 1500.0f; c->dist_min_free = 0.5f;
    c->pan_speed = 1.0f; c->fast_mult = 4.0f; c->pan_zoom_exp = 1.3f;
    c->ground_level = 0; c->ground_height = 1.5f; c->follow_min = 6.0f;
    c->show_pivot = 1;
    c->wheel_zoom = WHEEL_AUTO;
    c->lock_cursor_while_orbiting = 1;
    c->right_drag = RD_PAN;
    c->look_up = 1; c->build_orbit = 1; c->orbit_wheel_zoom = 1; c->building_no_zoom = 1;
    c->marker_scale = 1.0f; c->marker_color = 0xA70505; c->marker_covered = MC_DIM;
    c->block_game_camera_keys = 1;
    c->enabled = 1;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static const char k_default_ini[] =
"; Kenshi Cam - free-roaming orbit camera for Workers & Resources: Soviet Republic\n"
"; Lines starting with ; are comments. Delete this file to get the defaults back.\n"
"; Key names: A-Z, 0-9, F1-F12, UP DOWN LEFT RIGHT, HOME END PAGEUP PAGEDOWN INSERT DELETE,\n"
";            LSHIFT RSHIFT LCTRL RCTRL LALT RALT SPACE TAB ENTER, NUMPAD0-9,\n"
";            MOUSE_LEFT MOUSE_RIGHT MOUSE_MIDDLE MOUSE_X1 MOUSE_X2, NONE.\n"
"; Each action takes up to two keys, separated by a comma.\n"
"\n"
"[general]\n"
"enabled = 1\n"
"; 1 = hide the keys this mod uses from the game's own camera, so both don't move at once\n"
"block_game_camera_keys = 1\n"
"\n"
"[keys]\n"
"pan_forward = W, UP\n"
"pan_back = S, DOWN\n"
"pan_left = A, LEFT\n"
"pan_right = D, RIGHT\n"
"pan_fast = LSHIFT\n"
"; keyboard turning is off by default: Q/E raise and lower bridges in the game\n"
"rotate_left = NONE\n"
"rotate_right = NONE\n"
"; hold and move the mouse: sideways = turn, up/down = tilt\n"
"orbit_hold = MOUSE_MIDDLE\n"
"zoom_in = HOME\n"
"zoom_out = END\n"
"freeflight_toggle = F8\n"
"freeflight_up = R\n"
"freeflight_down = F\n"
"freeflight_roll_left = Z\n"
"freeflight_roll_right = C\n"
"settings_menu = F10\n"
"; with ground_level_camera, while following a vehicle: turn with it (stay behind it) on/off\n"
"follow_lock = L\n"
"\n"
"[sensitivity]\n"
"move = 1.0\n"
"rotate = 1.0\n"
"zoom = 1.0\n"
"mouse_orbit = 1.0\n"
"mouse_pan = 1.0\n"
"\n"
"[invert]\n"
"yaw = 0\n"
"pitch = 0\n"
"zoom = 0\n"
"\n"
"[camera]\n"
"edge_scroll = 0\n"
"edge_margin_px = 3\n"
"; auto   = the wheel zooms only when the game would zoom too (not over menus, not while turning a building)\n"
"; always = the wheel always zooms the camera and is hidden from the game\n"
"; off    = only zoom_in / zoom_out keys zoom\n"
"wheel_zoom = auto\n"
"; keep the cursor in place while orbiting\n"
"lock_cursor_while_orbiting = 1\n"
"; what holding the right mouse button and moving the mouse does:\n"
";   pan   = drag the map, like the game; while a build tool that uses the right button is\n"
";           active (roads, rails, ...) it orbits around the focus point instead\n"
";   orbit = always orbit around the focus point\n"
";   off   = leave the right button to the game\n"
"right_drag = pan\n"
"; with right_drag = pan: orbit instead while a build tool or a building is selected\n"
"build_right_drag_orbits = 1\n"
"; the mouse wheel zooms while the middle or right button orbits\n"
"wheel_zoom_while_orbiting = 1\n"
"; never zoom with the wheel while something is selected in the build menu (it turns the building)\n"
"building_blocks_wheel_zoom = 1\n"
"; holding Shift multiplies the keyboard pan speed by this\n"
"fast_multiplier = 4\n"
"; how strongly the keyboard pan speed follows the zoom: 1 = in proportion to the distance,\n"
"; higher = slower close up and faster far out\n"
"pan_zoom_scaling = 1.3\n"
"; 1 = the camera may come down to street level: zoom in to about 1 m and fly as low as\n"
";     lowest_camera_height above the terrain (below about 1 it can clip into slopes)\n"
"ground_level_camera = 0\n"
"lowest_camera_height = 1.5\n"
"; with ground_level_camera: how close the follow camera (eye button in a vehicle's window) can\n"
";     zoom in on the vehicle, in metres (the game's own limit is 25); zoomed in, it also comes\n"
";     down level with the vehicle\n"
"closest_follow_zoom = 6\n"
"; 0 = Q/E turn smoothly while held, 1 = Q/E turn in fixed steps\n"
"rotate_in_steps = 0\n"
"rotate_step_degrees = 45\n"
"; camera angle limits (positive looks down, negative looks up)\n"
"pitch_min_degrees = -45\n"
"; 0 = never look above the horizon\n"
"allow_look_up = 1\n"
"pitch_max_degrees = 89\n"
"; the camera orbits down to this angle; tilting further keeps it there and looks up\n"
"orbit_floor_degrees = 3\n"
"zoom_min = 15\n"
"zoom_max = 1500\n"
"freeflight_zoom_min = 0.5\n"
"\n"
"[overlay]\n"
"; marker on the point the camera turns around: 0 = off, 1 = while turning, always = all the time\n"
"show_pivot = 1\n"
"; marker size multiplier and colour (RRGGBB; a70505 = krasnyy, 9cb187 = classic, the colour of\n"
";     Kenshi's own camera marker)\n"
"marker_size = 1.0\n"
"marker_color = a70505\n"
"; parts of the marker behind buildings or terrain: show, dim or hide\n"
"marker_covered = dim\n";

static int cfg_flag(const char *v) { return atoi(v) != 0 || !_stricmp(v, "true") || !_stricmp(v, "yes") || !_stricmp(v, "on"); }

// Returns 1 if the file existed, 0 if defaults were written.
static int cfg_load(kc_config *c, const char *path, char *err, size_t errsz) {
    cfg_defaults(c);
    err[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) {
        f = fopen(path, "w");
        if (f) { fputs(k_default_ini, f); fclose(f); }
        return 0;
    }
    char line[512], sect[64] = "";
    int ln = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *s = trim(line);
        if (!*s || *s == ';' || *s == '#') continue;
        if (*s == '[') { char *e = strchr(s, ']'); if (e) *e = 0; snprintf(sect, sizeof sect, "%s", trim(s + 1)); continue; }
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim(s), *v = trim(eq + 1);
        char *sc = strchr(v, ';'); if (sc) { *sc = 0; v = trim(v); }
        if (!_stricmp(sect, "keys")) {
            if (!_stricmp(k, "grid_toggle")) continue;   // removed feature; older files still have it
            int a;
            for (a = 0; a < A_COUNT; a++) if (!_stricmp(k, g_action_defs[a].name)) break;
            if (a == A_COUNT) { snprintf(err, errsz, "line %d: unknown action '%s'", ln, k); continue; }
            for (int b = 0; b < BINDS_PER_ACTION; b++) c->bind[a][b] = KC_NONE;
            int b = 0; char *tok = strtok(v, ",");
            while (tok && b < BINDS_PER_ACTION) {
                int code = key_from_name(trim(tok));
                if (code < 0) snprintf(err, errsz, "line %d: unknown key '%s'", ln, trim(tok));
                else c->bind[a][b++] = code;
                tok = strtok(NULL, ",");
            }
        } else if (!_stricmp(sect, "general")) {
            if (!_stricmp(k, "enabled")) c->enabled = cfg_flag(v);
            else if (!_stricmp(k, "block_game_camera_keys")) c->block_game_camera_keys = cfg_flag(v);
        } else if (!_stricmp(sect, "sensitivity")) {
            float x = (float)atof(v);
            if (!_stricmp(k, "move")) c->move_sens = x;
            else if (!_stricmp(k, "rotate")) c->rotate_sens = x;
            else if (!_stricmp(k, "zoom")) c->zoom_sens = x;
            else if (!_stricmp(k, "mouse_orbit")) c->mouse_orbit_sens = x;
            else if (!_stricmp(k, "mouse_pan")) c->mouse_pan_sens = x;
        } else if (!_stricmp(sect, "invert")) {
            if (!_stricmp(k, "yaw")) c->invert_yaw = cfg_flag(v);
            else if (!_stricmp(k, "pitch")) c->invert_pitch = cfg_flag(v);
            else if (!_stricmp(k, "zoom")) c->invert_zoom = cfg_flag(v);
        } else if (!_stricmp(sect, "camera")) {
            if (!_stricmp(k, "edge_scroll")) c->edge_scroll = cfg_flag(v);
            else if (!_stricmp(k, "edge_margin_px")) c->edge_margin = atoi(v);
            else if (!_stricmp(k, "wheel_zoom")) c->wheel_zoom = !_stricmp(v, "always") ? WHEEL_ALWAYS : !_stricmp(v, "off") || !strcmp(v, "0") ? WHEEL_OFF : WHEEL_AUTO;
            else if (!_stricmp(k, "lock_cursor_while_orbiting")) c->lock_cursor_while_orbiting = cfg_flag(v);
            else if (!_stricmp(k, "right_drag")) c->right_drag = !_stricmp(v, "orbit") ? RD_ORBIT : !_stricmp(v, "off") || !strcmp(v, "0") ? RD_OFF : RD_PAN;
            else if (!_stricmp(k, "right_drag_orbits")) { if (!cfg_flag(v)) c->right_drag = RD_OFF; }   // older setting
            else if (!_stricmp(k, "rotate_in_steps")) c->rotate_steps = cfg_flag(v);
            else if (!_stricmp(k, "rotate_step_degrees")) c->rotate_step_deg = (float)atof(v);
            else if (!_stricmp(k, "pitch_min_degrees")) c->pitch_min_deg = (float)atof(v);
            else if (!_stricmp(k, "pitch_max_degrees")) c->pitch_max_deg = (float)atof(v);
            else if (!_stricmp(k, "orbit_floor_degrees")) c->orbit_floor_deg = (float)atof(v);
            else if (!_stricmp(k, "zoom_min")) c->dist_min = (float)atof(v);
            else if (!_stricmp(k, "zoom_max")) c->dist_max = (float)atof(v);
            else if (!_stricmp(k, "freeflight_zoom_min")) c->dist_min_free = (float)atof(v);
            else if (!_stricmp(k, "allow_look_up")) c->look_up = cfg_flag(v);
            else if (!_stricmp(k, "build_right_drag_orbits")) c->build_orbit = cfg_flag(v);
            else if (!_stricmp(k, "wheel_zoom_while_orbiting")) c->orbit_wheel_zoom = cfg_flag(v);
            else if (!_stricmp(k, "building_blocks_wheel_zoom")) c->building_no_zoom = cfg_flag(v);
            else if (!_stricmp(k, "fast_multiplier")) c->fast_mult = (float)atof(v);
            else if (!_stricmp(k, "pan_zoom_scaling")) c->pan_zoom_exp = (float)atof(v);
            else if (!_stricmp(k, "ground_level_camera")) c->ground_level = cfg_flag(v);
            else if (!_stricmp(k, "lowest_camera_height")) c->ground_height = (float)atof(v);
            else if (!_stricmp(k, "closest_follow_zoom")) c->follow_min = (float)atof(v);
        } else if (!_stricmp(sect, "overlay")) {
            if (!_stricmp(k, "show_pivot")) c->show_pivot = !_stricmp(v, "always") || !strcmp(v, "2") ? 2 : cfg_flag(v);
            else if (!_stricmp(k, "marker_size")) c->marker_scale = (float)atof(v);
            else if (!_stricmp(k, "marker_color")) c->marker_color = (unsigned)strtoul(v[0] == '#' ? v + 1 : v, NULL, 16) & 0xFFFFFF;
            else if (!_stricmp(k, "marker_covered")) c->marker_covered = !_stricmp(v, "show") ? MC_SHOW : !_stricmp(v, "hide") ? MC_HIDE : MC_DIM;
        }
    }
    fclose(f);
    if (c->pitch_min_deg < -85) c->pitch_min_deg = -85;
    if (c->orbit_floor_deg < 0) c->orbit_floor_deg = 0;
    if (c->orbit_floor_deg > 60) c->orbit_floor_deg = 60;
    if (c->pitch_max_deg > 89.5f) c->pitch_max_deg = 89.5f;
    if (c->pitch_min_deg > c->pitch_max_deg) c->pitch_min_deg = c->pitch_max_deg;
    if (c->dist_min < 0.1f) c->dist_min = 0.1f;
    if (c->marker_scale < 0.1f) c->marker_scale = 0.1f;
    if (c->marker_scale > 5.0f) c->marker_scale = 5.0f;
    if (c->fast_mult < 1.0f) c->fast_mult = 1.0f;
    if (c->pan_zoom_exp < 0.3f) c->pan_zoom_exp = 0.3f;
    if (c->ground_height < 0.5f) c->ground_height = 0.5f;
    if (c->ground_height > 20.0f) c->ground_height = 20.0f;
    if (!(c->follow_min >= 2.0f)) c->follow_min = 2.0f;
    if (c->follow_min > 25.0f) c->follow_min = 25.0f;
    if (c->pan_zoom_exp > 2.5f) c->pan_zoom_exp = 2.5f;
    if (c->dist_max < c->dist_min) c->dist_max = c->dist_min;
    return 1;
}
