// Probe build: a dinput8.dll proxy that logs how Workers & Resources drives
// its cameras, terrain and DirectInput, without changing anything.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

typedef struct { float x, y, z; } vec3;

static FILE *g_log;
static HMODULE g_real;
static LARGE_INTEGER g_freq, g_t0;

static double now_s(void) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) / (double)g_freq.QuadPart;
}
#define LOG(...) do { if (g_log) { fprintf(g_log, "[%8.3f] ", now_s()); fprintf(g_log, __VA_ARGS__); fputc('\n', g_log); fflush(g_log); } } while (0)

// ---------------------------------------------------------------- IAT hook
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

// ---------------------------------------------------------------- camera probes
#define MAXCAM 16
typedef struct { void *p; long setpos, setlook, setup, setrot, final, view, rset; vec3 pos, look, up, rot; } camstat;
static camstat cams[MAXCAM];
static camstat *cam_for(void *p) {
    for (int i = 0; i < MAXCAM; i++) if (cams[i].p == p) return &cams[i];
    for (int i = 0; i < MAXCAM; i++) if (!cams[i].p) { cams[i].p = p; LOG("new camera %p", p); return &cams[i]; }
    return &cams[MAXCAM - 1];
}
static long g_frame;          // counts CalculateFinal on the rendering camera
static void *g_render_cam, *g_terrain, *g_middle;
static int g_trace;           // >0: trace every call for a few frames

typedef void (*fn_setv)(void *, const vec3 *);
typedef void (*fn_void)(void *);
typedef void (*fn_view)(void *, void *, void *);
typedef void (*fn_rset)(void *, void *);
typedef void (*fn_terr_render)(void *, int, void *, void *, int, int);
typedef float (*fn_sample)(void *, float, float);
typedef float (*fn_collide)(void *, const vec3 *);
static fn_setv o_setpos, o_setlook, o_setup, o_setrot;
static fn_void o_final; static fn_view o_view; static fn_rset o_rset; static fn_terr_render o_terr;
static fn_sample p_sample; static fn_collide p_collide;

static void h_setpos(void *c, const vec3 *v) { camstat *s = cam_for(c); s->setpos++; s->pos = *v; if (g_trace) LOG("  setpos  %p (%.2f %.2f %.2f)", c, v->x, v->y, v->z); o_setpos(c, v); }
static void h_setlook(void *c, const vec3 *v) { camstat *s = cam_for(c); s->setlook++; s->look = *v; if (g_trace) LOG("  setlook %p (%.2f %.2f %.2f)", c, v->x, v->y, v->z); o_setlook(c, v); }
static void h_setup(void *c, const vec3 *v) { camstat *s = cam_for(c); s->setup++; s->up = *v; if (g_trace) LOG("  setup   %p (%.2f %.2f %.2f)", c, v->x, v->y, v->z); o_setup(c, v); }
static void h_setrot(void *c, const vec3 *v) { camstat *s = cam_for(c); s->setrot++; s->rot = *v; if (g_trace) LOG("  setrot  %p (%.2f %.2f %.2f)", c, v->x, v->y, v->z); o_setrot(c, v); }
static void h_view(void *c, void *a, void *b) { cam_for(c)->view++; if (g_trace) LOG("  calcview %p %p %p", c, a, b); o_view(c, a, b); }
static void h_rset(void *m, void *c) { cam_for(c)->rset++; if (g_render_cam != c) LOG("RenderingSetCamera middle=%p cam=%p", m, c); g_middle = m; g_render_cam = c; o_rset(m, c); }
static void h_terr(void *t, int b, void *c1, void *c2, int i, int j) {
    if (g_terrain != t) LOG("terrain %p render b=%d cam1=%p cam2=%p %d %d", t, b, c1, c2, i, j);
    g_terrain = t; o_terr(t, b, c1, c2, i, j);
}

static double g_last_dump;
static void dump(void) {
    LOG("--- frame %ld  render_cam=%p terrain=%p", g_frame, g_render_cam, g_terrain);
    for (int i = 0; i < MAXCAM; i++) if (cams[i].p) {
        camstat *s = &cams[i];
        LOG("cam %p: setpos %ld setlook %ld setup %ld setrot %ld final %ld view %ld rset %ld | pos(%.2f %.2f %.2f) look(%.2f %.2f %.2f) up(%.2f %.2f %.2f) rot(%.3f %.3f %.3f)",
            s->p, s->setpos, s->setlook, s->setup, s->setrot, s->final, s->view, s->rset,
            s->pos.x, s->pos.y, s->pos.z, s->look.x, s->look.y, s->look.z, s->up.x, s->up.y, s->up.z, s->rot.x, s->rot.y, s->rot.z);
    }
    camstat *r = g_render_cam ? cam_for(g_render_cam) : NULL;
    if (r && g_terrain) {
        float hs = -1;
        float hc = p_collide ? p_collide(g_terrain, &r->look) : -1;
        float hcp = p_collide ? p_collide(g_terrain, &r->pos) : -1;
        LOG("terrain @look: sample=%.3f collide=%.3f  look.y=%.3f | collide@pos=%.3f pos.y=%.3f", hs, hc, r->look.y, hcp, r->pos.y);
    }
}
static void h_final(void *c) {
    camstat *s = cam_for(c); s->final++;
    if (g_trace) LOG("  final   %p", c);
    o_final(c);
    if (c == g_render_cam) {
        g_frame++;
        if (g_trace) g_trace--;
        double t = now_s();
        if (t - g_last_dump > 5.0) { g_last_dump = t; dump(); g_trace = 3; LOG("trace next frames:"); }
    }
}


// ---------------------------------------------------------------- write-trap on the render camera
#define MAXW 96
typedef struct { uint64_t rip, c1, c2, c3; int off; long n; } wrec;
static wrec g_w[MAXW]; static int g_nw;
static volatile int g_armed; static uint8_t *g_page; static uint8_t *g_cam; static double g_arm_t;
static DWORD g_tls_pending;
static const char *modname(uint64_t a, uint64_t *rel) {
    static char buf[64]; HMODULE m = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (char *)a, &m) && m) {
        char path[MAX_PATH]; GetModuleFileNameA(m, path, MAX_PATH); char *b = strrchr(path, '\\');
        snprintf(buf, sizeof buf, "%s", b ? b + 1 : path); *rel = a - (uint64_t)m; return buf;
    }
    *rel = a; return "?";
}
static LONG CALLBACK veh(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord; CONTEXT *ctx = ep->ContextRecord;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && g_armed && er->NumberParameters >= 2 && er->ExceptionInformation[0] == 1) {
        uint8_t *a = (uint8_t *)er->ExceptionInformation[1];
        if (a >= g_page && a < g_page + 4096) {
            if (a >= g_cam && a < g_cam + 0x100) {
                CONTEXT c = *ctx; uint64_t fr[4] = {c.Rip, 0, 0, 0};
                for (int i = 1; i < 4; i++) {
                    DWORD64 ib; PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &ib, NULL);
                    if (!rf) { c.Rip = *(DWORD64 *)c.Rsp; c.Rsp += 8; }
                    else { void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, ib, c.Rip, rf, &c, &hd, &est, NULL); }
                    fr[i] = c.Rip;
                }
                int off = (int)(a - g_cam), k;
                for (k = 0; k < g_nw; k++) if (g_w[k].rip == fr[0] && g_w[k].off == off && g_w[k].c1 == fr[1]) break;
                if (k == g_nw && g_nw < MAXW) { g_w[k].rip = fr[0]; g_w[k].c1 = fr[1]; g_w[k].c2 = fr[2]; g_w[k].c3 = fr[3]; g_w[k].off = off; g_nw++; }
                if (k < MAXW) g_w[k].n++;
            }
            DWORD old; VirtualProtect(g_page, 4096, PAGE_READWRITE, &old);
            TlsSetValue(g_tls_pending, (void *)1);
            ctx->EFlags |= 0x100;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (er->ExceptionCode == EXCEPTION_SINGLE_STEP && TlsGetValue(g_tls_pending)) {
        TlsSetValue(g_tls_pending, NULL);
        ctx->EFlags &= ~0x100u;
        if (g_armed) { DWORD old; VirtualProtect(g_page, 4096, PAGE_READONLY, &old); }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void trap_arm(void *cam) {
    g_cam = cam; g_page = (uint8_t *)((uintptr_t)cam & ~(uintptr_t)4095);
    g_tls_pending = TlsAlloc();
    AddVectoredExceptionHandler(1, veh);
    g_arm_t = now_s(); g_armed = 1;
    DWORD old; VirtualProtect(g_page, 4096, PAGE_READONLY, &old);
    LOG("write-trap armed on cam %p page %p", cam, g_page);
}
static void trap_report(void) {
    g_armed = 0; DWORD old; VirtualProtect(g_page, 4096, PAGE_READWRITE, &old);
    LOG("write-trap results (%d sites):", g_nw);
    for (int k = 0; k < g_nw; k++) {
        uint64_t r0, r1, r2, r3; const char *m0 = modname(g_w[k].rip, &r0);
        char a[64], b[64], c[64];
        snprintf(a, 64, "%s+%llx", modname(g_w[k].c1, &r1), (unsigned long long)r1);
        snprintf(b, 64, "%s+%llx", modname(g_w[k].c2, &r2), (unsigned long long)r2);
        snprintf(c, 64, "%s+%llx", modname(g_w[k].c3, &r3), (unsigned long long)r3);
        LOG("  off +0x%02x  n=%-7ld rip %s+%llx  <- %s <- %s <- %s", g_w[k].off, g_w[k].n, m0, (unsigned long long)r0, a, b, c);
    }
}
static void dump_cam_raw(void) {
    if (!g_render_cam) return; float *f = (float *)g_render_cam;
    LOG("rendercam raw: pos(%.2f %.2f %.2f) rot(%.3f %.3f %.3f) look(%.2f %.2f %.2f) up(%.3f %.3f %.3f) flag=%d",
        f[32], f[33], f[34], f[35], f[36], f[37], f[38], f[39], f[40], f[41], f[42], f[43], *(int *)((char *)g_render_cam + 0xbc));
    if (g_terrain && p_sample && p_collide) {
        vec3 lk = {f[38], f[39], f[40]}, ps = {f[32], f[33], f[34]};
        LOG("  terrain: collide@look=%.3f collide@pos=%.3f", p_collide(g_terrain, &lk), p_collide(g_terrain, &ps));
    }
}

// ---------------------------------------------------------------- DirectInput probes
static const GUID kMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static void *g_mouse_dev, *g_kbd_dev;
static long n_state_m, n_state_k, n_data_m, n_data_k;
typedef HRESULT (WINAPI *fn_create_dev)(void *, const GUID *, void **, void *);
typedef HRESULT (WINAPI *fn_getstate)(void *, DWORD, void *);
typedef HRESULT (WINAPI *fn_getdata)(void *, DWORD, void *, DWORD *, DWORD);
typedef HRESULT (WINAPI *fn_setprop)(void *, const GUID *, const void *);
static fn_create_dev o_create_dev; static fn_getstate o_getstate; static fn_getdata o_getdata; static fn_setprop o_setprop;

static double g_last_raw; static int g_trap_state;
static HRESULT WINAPI h_getstate(void *d, DWORD n, void *buf) {
    HRESULT r = o_getstate(d, n, buf);
    if (d == g_mouse_dev && g_render_cam && g_terrain) {
        double t = now_s();
        if (t - g_last_raw > 2.0) { g_last_raw = t; dump_cam_raw(); }
        if (g_trap_state == 0 && t > 0) { static double first; if (!first) first = t; if (t - first > 8.0) { g_trap_state = 1; trap_arm(g_render_cam); } }
        else if (g_trap_state == 1 && t - g_arm_t > 20.0) { g_trap_state = 2; trap_report(); }
    }
    if (d == g_mouse_dev) { if (n_state_m++ % 300 == 0) LOG("mouse GetDeviceState size=%lu hr=%lx", n, r); }
    else if (d == g_kbd_dev) { if (n_state_k++ % 300 == 0) LOG("kbd GetDeviceState size=%lu hr=%lx", n, r); }
    return r;
}
static HRESULT WINAPI h_getdata(void *d, DWORD sz, void *buf, DWORD *cnt, DWORD fl) {
    HRESULT r = o_getdata(d, sz, buf, cnt, fl);
    if (d == g_mouse_dev) { if (n_data_m++ % 300 == 0) LOG("mouse GetDeviceData sz=%lu cnt=%lu", sz, cnt ? *cnt : 0); }
    else if (d == g_kbd_dev) { if (n_data_k++ % 300 == 0) LOG("kbd GetDeviceData sz=%lu cnt=%lu", sz, cnt ? *cnt : 0); }
    return r;
}
static HRESULT WINAPI h_setprop(void *d, const GUID *g, const void *ph) {
    LOG("SetProperty dev=%p prop=%p", d, (void *)g);
    return o_setprop(d, g, ph);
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
        int m = !memcmp(g, &kMouse, sizeof(GUID)), k = !memcmp(g, &kKeyboard, sizeof(GUID));
        LOG("CreateDevice %s -> %p", m ? "mouse" : k ? "keyboard" : "other", *out);
        if (m) g_mouse_dev = *out; if (k) g_kbd_dev = *out;
        void **vt = *(void ***)*out;
        patch_vtbl(vt, 6, h_setprop, (void **)&o_setprop);
        patch_vtbl(vt, 9, h_getstate, (void **)&o_getstate);
        patch_vtbl(vt, 10, h_getdata, (void **)&o_getdata);
    }
    return r;
}

// ---------------------------------------------------------------- setup
#define CAM "C3D_CAMERA@@QEAAXVC3DVECTOR3@@@Z"
static int g_hooked;
static void install_hooks(void) {
    if (g_hooked) return; g_hooked = 1;
    HMODULE exe = GetModuleHandleA(NULL), c3d = GetModuleHandleA("C3DDLL64.dll");
    LOG("exe=%p c3d=%p", exe, c3d);
    o_setpos = iat_hook(exe, "C3DDLL64.dll", "?ViewSetPosition@" CAM, h_setpos);
    o_setlook = iat_hook(exe, "C3DDLL64.dll", "?ViewSetLookAt@" CAM, h_setlook);
    o_setup = iat_hook(exe, "C3DDLL64.dll", "?ViewSetUpVector@" CAM, h_setup);
    o_setrot = iat_hook(exe, "C3DDLL64.dll", "?ViewSetRotation@" CAM, h_setrot);
    o_final = iat_hook(exe, "C3DDLL64.dll", "?CalculateFinal@C3D_CAMERA@@QEAAXXZ", h_final);
    o_view = iat_hook(exe, "C3DDLL64.dll", "?CalculateView@C3D_CAMERA@@QEAAXPEAVC3DMATRIX@@0@Z", h_view);
    o_rset = iat_hook(exe, "C3DDLL64.dll", "?RenderingSetCamera@C3D_MIDDLEPOINT@@QEAAXPEAVC3D_CAMERA@@@Z", h_rset);
    o_terr = iat_hook(exe, "C3DDLL64.dll", "?Render@C3D_TERRAIN@@QEAAX_NPEAVC3D_CAMERA@@0HH@Z", h_terr);
    p_sample = (fn_sample)GetProcAddress(c3d, "?SampleHeightmap@C3D_TERRAIN@@QEAAMMM@Z");
    p_collide = (fn_collide)GetProcAddress(c3d, "?CollisionTerrainHeightOverPoint@C3D_TERRAIN@@QEAAMVC3DVECTOR3@@@Z");
    LOG("hooks: setpos=%p setlook=%p setup=%p setrot=%p final=%p view=%p rset=%p terr=%p sample=%p collide=%p",
        o_setpos, o_setlook, o_setup, o_setrot, o_final, o_view, o_rset, o_terr, p_sample, p_collide);
}

typedef HRESULT (WINAPI *fn_di8create)(HINSTANCE, DWORD, REFIID, void **, void *);
__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE h, DWORD ver, REFIID riid, void **out, void *outer) {
    fn_di8create real = (fn_di8create)GetProcAddress(g_real, "DirectInput8Create");
    HRESULT r = real(h, ver, riid, out, outer);
    LOG("DirectInput8Create ver=%lx hr=%lx obj=%p", ver, r, out ? *out : NULL);
    if (SUCCEEDED(r) && out && *out) patch_vtbl(*(void ***)*out, 3, h_create_dev, (void **)&o_create_dev);
    install_hooks();
    return r;
}
__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
__declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID i, void **o) {
    typedef HRESULT (WINAPI *fn)(REFCLSID, REFIID, void **);
    return ((fn)GetProcAddress(g_real, "DllGetClassObject"))(c, i, o);
}
__declspec(dllexport) HRESULT WINAPI DllRegisterServer(void) { return S_OK; }
__declspec(dllexport) HRESULT WINAPI DllUnregisterServer(void) { return S_OK; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *res) {
    (void)res;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        QueryPerformanceFrequency(&g_freq); QueryPerformanceCounter(&g_t0);
        char path[MAX_PATH]; GetModuleFileNameA(inst, path, MAX_PATH);
        char *slash = strrchr(path, '\\'); if (slash) strcpy(slash + 1, "kenshicam_probe.log");
        g_log = fopen(path, "w");
        char sys[MAX_PATH]; GetSystemDirectoryA(sys, MAX_PATH); strcat(sys, "\\dinput8.dll");
        g_real = LoadLibraryA(sys);
        LOG("probe loaded, real dinput8 = %p (%s)", g_real, sys);
    }
    return TRUE;
}
