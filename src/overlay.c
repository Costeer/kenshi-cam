// Overlay: the rotation-pivot marker (drawn when the 3D scene is finished, under the game's
// interface) and the settings menu (drawn just before the game presents).
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include "kenshicam.h"

static vec3 v3l(float x, float y, float z) { vec3 r = {x, y, z}; return r; }

typedef HRESULT (STDMETHODCALLTYPE *fn_present)(IDXGISwapChain *, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *fn_present1)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
static fn_present o_present;
static fn_present1 o_present1;

static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static ID3D11VertexShader *g_vs;
static ID3D11PixelShader *g_ps;
static ID3D11InputLayout *g_il;
static ID3D11Buffer *g_vb;
static ID3D11BlendState *g_blend;
static ID3D11RasterizerState *g_rs;
static ID3D11DepthStencilState *g_ds;
static int g_failed;

// clip-space position, colour, and whether the scene depth test applies (1) or not (0)
typedef struct { float x, y, z, w; float r, g, b, a; float test; } vtx;
#define MAXV 16384
static vtx g_v[MAXV];
static int g_nv;
static float g_w, g_h;

// The marker is placed in the world: parts of it behind scene geometry are drawn dimmer. The
// scene's depth buffer is found by watching which depth-stencil views the game binds (see the
// "scene depth" section below), copied at present time and read in the pixel shader.
static const char k_shader[] =
"cbuffer C : register(b0) {\n"
"  float4 lin;    // x,y: depth px per screen px; z,w: view depth = w / (zbuf - z)\n"
"  float4 misc;   // x: depth test on, y: bias (world units), z: probe px x, w: probe px y\n"
"  float4 dimp;   // x: colour and y: alpha multiplier for covered parts\n"
"};\n"
"#if MS\n"
"Texture2DMS<float> D : register(t0);\n"
"float zbuf(int2 q) { return D.Load(q, 0); }\n"
"#else\n"
"Texture2D<float> D : register(t0);\n"
"float zbuf(int2 q) { return D.Load(int3(q, 0)); }\n"
"#endif\n"
"float scene_depth(int2 q) { float z = zbuf(q); return z >= 1.0 ? 1e30 : lin.w / (z - lin.z); }\n"
"struct VI { float4 p : POSITION; float4 c : COLOR; float t : TEXCOORD0; };\n"
"struct VO { float4 p : SV_Position; float4 c : COLOR; float2 t : TEXCOORD0; };\n"
"VO vs(VI i) { VO o; o.p = i.p; o.c = i.c; o.t = float2(i.t, i.p.w); return o; }\n"
"float4 ps(VO i) : SV_Target {\n"
"  float4 c = i.c;\n"
"  if (i.t.x > 0.5 && misc.x > 0.5) {\n"
"    float sd = scene_depth(int2(i.p.xy * lin.xy));\n"
"    if (i.t.y > sd + misc.y) { c.rgb *= dimp.x; c.a *= dimp.y; }   // covered: dimmer (or hidden)\n"
"  }\n"
"  return c;\n"
"}\n"
"float4 vs_probe(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\n"
"float ps_probe(float4 p : SV_Position) : SV_Target { return scene_depth(int2(misc.zw)); }\n";

static ID3D11PixelShader *g_ps_ms, *g_ps_probe[2];
static ID3D11VertexShader *g_vs_probe;
static ID3D11Buffer *g_cb;
static ID3D11Texture2D *g_probe_rt_tex, *g_probe_stage;
static ID3D11RenderTargetView *g_probe_rtv;
static void ctx_hooks_install(void);
void menu_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx, pD3DCompile compile, float w, float h, HWND hwnd);

static pD3DCompile g_compile;
static ID3DBlob *compile_one(const char *entry, const char *target, int ms) {
    D3D_SHADER_MACRO mac[2] = {{"MS", ms ? "1" : "0"}, {NULL, NULL}};
    ID3DBlob *b = NULL, *err = NULL;
    if (FAILED(g_compile(k_shader, sizeof k_shader - 1, "kc", mac, NULL, entry, target, 0, 0, &b, &err))) {
        kc_log("overlay: shader %s compile failed: %s", entry, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
        return NULL;
    }
    return b;
}
static ID3D11PixelShader *make_ps(const char *entry, int ms) {
    ID3DBlob *b = compile_one(entry, "ps_4_1", ms); ID3D11PixelShader *ps = NULL;
    if (b) { ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps); ID3D10Blob_Release(b); }
    return ps;
}

static int init_pipeline(IDXGISwapChain *sc) {
    if (FAILED(IDXGISwapChain_GetDevice(sc, &IID_ID3D11Device, (void **)&g_dev))) return 0;
    ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    g_compile = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!g_compile) { kc_log("overlay: no D3DCompile"); return 0; }
    ID3DBlob *vsb = compile_one("vs", "vs_4_1", 0), *vpb = compile_one("vs_probe", "vs_4_1", 0);
    if (!vsb || !vpb) return 0;
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_vs);
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vpb), ID3D10Blob_GetBufferSize(vpb), NULL, &g_vs_probe);
    g_ps = make_ps("ps", 0); g_ps_ms = make_ps("ps", 1);
    g_ps_probe[0] = make_ps("ps_probe", 0); g_ps_probe[1] = make_ps("ps_probe", 1);
    D3D11_INPUT_ELEMENT_DESC el[3] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11Device_CreateInputLayout(g_dev, el, 3, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &g_il);
    ID3D10Blob_Release(vsb); ID3D10Blob_Release(vpb);
    D3D11_BUFFER_DESC bd = {sizeof g_v, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_vb);
    D3D11_BUFFER_DESC cbd = {48, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Device_CreateBuffer(g_dev, &cbd, NULL, &g_cb);
    D3D11_TEXTURE2D_DESC pt = {1, 1, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Device_CreateTexture2D(g_dev, &pt, NULL, &g_probe_rt_tex);
    if (g_probe_rt_tex) ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_probe_rt_tex, NULL, &g_probe_rtv);
    pt.Usage = D3D11_USAGE_STAGING; pt.BindFlags = 0; pt.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(g_dev, &pt, NULL, &g_probe_stage);
    D3D11_BLEND_DESC bl = {0};
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(g_dev, &bl, &g_blend);
    D3D11_RASTERIZER_DESC rs = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, FALSE, FALSE, FALSE, FALSE};
    ID3D11Device_CreateRasterizerState(g_dev, &rs, &g_rs);
    D3D11_DEPTH_STENCIL_DESC ds = {0};
    ds.DepthEnable = FALSE; ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ID3D11Device_CreateDepthStencilState(g_dev, &ds, &g_ds);
    if (!g_vs || !g_ps || !g_il || !g_vb || !g_blend || !g_rs || !g_ds) { kc_log("overlay: resource creation failed"); return 0; }
    if (!g_vs_probe || !g_ps_ms || !g_ps_probe[0] || !g_ps_probe[1] || !g_cb || !g_probe_rtv || !g_probe_stage)
        kc_log("overlay: depth-test resources missing; the marker will draw on top of everything");
    else ctx_hooks_install();
    kc_log("overlay ready");
    return 1;
}

// ---- scene depth
// Every depth-stencil view the game binds whose size matches the screen's aspect ratio is a
// candidate. A probe compares each candidate's depth under the focus point (which lies on the
// ground) with the camera's distance to it; the candidate that agrees is used for the test.
typedef struct {
    ID3D11DepthStencilView *dsv; ID3D11Texture2D *tex; D3D11_TEXTURE2D_DESC td;
    DXGI_FORMAT copy_fmt, srv_fmt; int ms;
    int binds, binds_last, clears, clears_last;
    ID3D11Texture2D *copy; ID3D11ShaderResourceView *srv; int copied_frame;
    int matches, bad_streak, checks, broken;
} dcand;
#define NCAND 6
static dcand g_cand[NCAND];
static void *g_reject[32]; static int g_nreject;
static int g_in_draw, g_frame, g_active = -1;
static int g_probe_pending = -1, g_probe_rr; static float g_probe_expect; static double g_probe_t; static int g_probe_logs;

typedef void (STDMETHODCALLTYPE *fn_omsrt)(ID3D11DeviceContext *, UINT, ID3D11RenderTargetView *const *, ID3D11DepthStencilView *);
typedef void (STDMETHODCALLTYPE *fn_omsrtuav)(ID3D11DeviceContext *, UINT, ID3D11RenderTargetView *const *, ID3D11DepthStencilView *,
                                              UINT, UINT, ID3D11UnorderedAccessView *const *, const UINT *);
typedef void (STDMETHODCALLTYPE *fn_cleards)(ID3D11DeviceContext *, ID3D11DepthStencilView *, UINT, FLOAT, UINT8);
static fn_omsrt o_omsrt; static fn_omsrtuav o_omsrtuav; static fn_cleards o_cleards;

static int depth_formats(DXGI_FORMAT f, DXGI_FORMAT *copy, DXGI_FORMAT *srv) {
    switch (f) {
    case DXGI_FORMAT_D24_UNORM_S8_UINT: *copy = DXGI_FORMAT_R24G8_TYPELESS; *srv = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; return 1;
    case DXGI_FORMAT_D32_FLOAT: *copy = DXGI_FORMAT_R32_TYPELESS; *srv = DXGI_FORMAT_R32_FLOAT; return 1;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: *copy = DXGI_FORMAT_R32G8X24_TYPELESS; *srv = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; return 1;
    case DXGI_FORMAT_D16_UNORM: *copy = DXGI_FORMAT_R16_TYPELESS; *srv = DXGI_FORMAT_R16_UNORM; return 1;
    default: return 0;
    }
}

static void note_dsv(ID3D11DepthStencilView *dsv) {
    if (!dsv || g_in_draw || g_h <= 0) return;
    for (int i = 0; i < NCAND; i++) if (g_cand[i].dsv == dsv) { g_cand[i].binds++; return; }
    for (int i = 0; i < g_nreject; i++) if (g_reject[i] == dsv) return;
    int ok = 0; D3D11_DEPTH_STENCIL_VIEW_DESC dd; ID3D11Resource *res = NULL; D3D11_TEXTURE2D_DESC td = {0};
    DXGI_FORMAT cf = 0, sf = 0;
    ID3D11DepthStencilView_GetDesc(dsv, &dd);
    ID3D11View_GetResource((ID3D11View *)dsv, &res);
    D3D11_RESOURCE_DIMENSION dim = 0;
    if (res) ID3D11Resource_GetType(res, &dim);
    if (res && dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D &&
        (dd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D || dd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DMS)) {
        ID3D11Texture2D_GetDesc((ID3D11Texture2D *)res, &td);
        float aspect = (float)td.Width / (float)td.Height, want = g_w / g_h;
        ok = td.ArraySize == 1 && td.Width >= 320 && td.Height >= 200 && fabsf(aspect - want) < 0.02f * want &&
             depth_formats(dd.Format, &cf, &sf);
    }
    if (!ok) {
        if (res) ID3D11Resource_Release(res);
        if (g_nreject < 32) g_reject[g_nreject++] = dsv;
        return;
    }
    int slot = -1;
    for (int i = 0; i < NCAND; i++) if (!g_cand[i].dsv) { slot = i; break; }
    if (slot < 0)                                        // replace the least used candidate
        for (int i = 0; i < NCAND; i++)
            if (i != g_active && (slot < 0 || g_cand[i].binds_last < g_cand[slot].binds_last)) slot = i;
    dcand *c = &g_cand[slot];
    if (c->dsv) {
        ID3D11DepthStencilView_Release(c->dsv); ID3D11Texture2D_Release(c->tex);
        if (c->srv) ID3D11ShaderResourceView_Release(c->srv);
        if (c->copy) ID3D11Texture2D_Release(c->copy);
    }
    memset(c, 0, sizeof *c);
    ID3D11DepthStencilView_AddRef(dsv);
    c->dsv = dsv; c->tex = (ID3D11Texture2D *)res; c->td = td; c->copy_fmt = cf; c->srv_fmt = sf;
    c->ms = dd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DMS; c->binds = 1; c->copied_frame = -1;
    kc_log("depth candidate %d: %ux%u format %d, %u samples", slot, td.Width, td.Height, (int)dd.Format, td.SampleDesc.Count);
}

static void STDMETHODCALLTYPE h_omsrt(ID3D11DeviceContext *ctx, UINT n, ID3D11RenderTargetView *const *rtv, ID3D11DepthStencilView *dsv) {
    note_dsv(dsv);
    o_omsrt(ctx, n, rtv, dsv);
}
static void STDMETHODCALLTYPE h_omsrtuav(ID3D11DeviceContext *ctx, UINT n, ID3D11RenderTargetView *const *rtv, ID3D11DepthStencilView *dsv,
                                         UINT us, UINT un, ID3D11UnorderedAccessView *const *uav, const UINT *cnt) {
    if (n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) note_dsv(dsv);
    o_omsrtuav(ctx, n, rtv, dsv, us, un, uav, cnt);
}
static void STDMETHODCALLTYPE h_cleards(ID3D11DeviceContext *ctx, ID3D11DepthStencilView *dsv, UINT fl, FLOAT d, UINT8 st) {
    if (!g_in_draw && (fl & D3D11_CLEAR_DEPTH))
        for (int i = 0; i < NCAND; i++) if (g_cand[i].dsv == dsv) g_cand[i].clears++;
    o_cleards(ctx, dsv, fl, d, st);
}

static void patch(void **vt, int idx, void *repl, void **orig);
static void ctx_hooks_install(void) {
    void **vt = *(void ***)g_ctx;
    patch(vt, offsetof(ID3D11DeviceContextVtbl, OMSetRenderTargets) / sizeof(void *), (void *)h_omsrt, (void **)&o_omsrt);
    patch(vt, offsetof(ID3D11DeviceContextVtbl, OMSetRenderTargetsAndUnorderedAccessViews) / sizeof(void *), (void *)h_omsrtuav, (void **)&o_omsrtuav);
    patch(vt, offsetof(ID3D11DeviceContextVtbl, ClearDepthStencilView) / sizeof(void *), (void *)h_cleards, (void **)&o_cleards);
    kc_log("depth tracking hooked");
}

// once per presented frame
static void depth_frame_end(void) {
    for (int i = 0; i < NCAND; i++) {
        dcand *c = &g_cand[i];
        c->binds_last = c->binds; c->binds = 0; c->clears_last = c->clears; c->clears = 0;
    }
    g_frame++;
}

// copy a candidate's current depth into a texture the shader can read
static int depth_copy(dcand *c) {
    if (c->copied_frame == g_frame) return 1;
    if (!c->copy) {
        D3D11_TEXTURE2D_DESC td = c->td;
        td.Format = c->copy_fmt; td.Usage = D3D11_USAGE_DEFAULT; td.CPUAccessFlags = 0; td.MiscFlags = 0;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &c->copy)) || !c->copy) { kc_log("depth: copy texture failed"); c->broken = 1; return 0; }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
        sd.Format = c->srv_fmt;
        if (c->ms) sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        else { sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)c->copy, &sd, &c->srv)) || !c->srv) { kc_log("depth: view failed"); c->broken = 1; return 0; }
    }
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)c->copy, (ID3D11Resource *)c->tex);
    c->copied_frame = g_frame;
    return 1;
}

// view depth from a depth-buffer value: the render camera's view-projection (row vectors) has
// clip w = view depth and clip z = A*w + B, so the z column's rotation part is A times the w column's.
static int depth_linear(const float *m, float *A, float *B) {
    float wl = sqrtf(m[3] * m[3] + m[7] * m[7] + m[11] * m[11]);
    if (wl < 1e-6f) return 0;
    float a = (m[2] * m[3] + m[6] * m[7] + m[10] * m[11]) / (wl * wl);
    *A = a; *B = m[14] - a * m[15];
    return 1;
}

static void write_cb(float sx, float sy, float A, float B, float on, float bias, float px, float py) {
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    float dr = 0.75f, da = 0.55f;
    if (g_shared.marker_covered == 2) { dr = 1; da = 0; }   // hide
    float d[12] = {sx, sy, A, B, on, bias, px, py, dr, da, 0, 0};
    memcpy(ms.pData, d, sizeof d);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb, 0);
}

static int pick_active(void) {
    int best = -1;
    for (int i = 0; i < NCAND; i++)
        if (g_cand[i].dsv && !g_cand[i].broken && g_cand[i].binds_last > 0 && g_cand[i].matches > 0 && g_cand[i].bad_streak < 12 &&
            (best < 0 || g_cand[i].matches > g_cand[best].matches)) best = i;
    return best;
}

// ---- geometry in pixels
static void push_clip(float x, float y, float z, float w, const float c[4], float test) {
    if (g_nv >= MAXV) return;
    vtx *v = &g_v[g_nv++];
    v->x = x; v->y = y; v->z = z; v->w = w; v->test = test;
    v->r = c[0]; v->g = c[1]; v->b = c[2]; v->a = c[3];
}
static void push(float px, float py, const float c[4]) {
    push_clip(px / g_w * 2.0f - 1.0f, 1.0f - py / g_h * 2.0f, 0.0f, 1.0f, c, 0.0f);
}
static void disc(float cx, float cy, float r, const float c[4]) {
    for (int i = 0; i < 16; i++) {
        float a0 = i * 6.2831853f / 16, a1 = (i + 1) * 6.2831853f / 16;
        push(cx, cy, c); push(cx + cosf(a0) * r, cy + sinf(a0) * r, c); push(cx + cosf(a1) * r, cy + sinf(a1) * r, c);
    }
}

// world -> pixels through the render camera's view-projection (row vectors, at +0x1F0)
static int project(const float *m, float x, float y, float z, float *sx, float *sy) {
    float cx = x * m[0] + y * m[4] + z * m[8] + m[12];
    float cy = x * m[1] + y * m[5] + z * m[9] + m[13];
    float cw = x * m[3] + y * m[7] + z * m[11] + m[15];
    if (cw < 0.01f) return 0;
    *sx = (cx / cw * 0.5f + 0.5f) * g_w; *sy = (0.5f - cy / cw * 0.5f) * g_h;
    return 1;
}


// ---- pivot marker: a small lit 3D model sitting on the ground at the focus point.
// The flat ring-and-arrows shape extruded into solid bands: an inner ring, and an outer ring of
// two curved arrows. Built in world space, lit per vertex, transformed on the CPU and drawn back
// to front so the near side covers the far side. Parts behind the scene are dimmed in the shader.
static float g_pivot_alpha;

typedef struct { float x, y, z; } v3f;
static v3f V(float x, float y, float z) { v3f r = {x, y, z}; return r; }
static v3f vadd3(v3f a, v3f b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
static v3f vscale(v3f a, float s) { return V(a.x * s, a.y * s, a.z * s); }
static float vdot3(v3f a, v3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3f vnorm(v3f a) { float l = sqrtf(vdot3(a, a)); return l > 1e-9f ? vscale(a, 1.0f / l) : a; }

typedef struct { float cx, cy, cz, w; float c[4]; int ok; } pv;    // clip-space, lit vertex
typedef struct { pv v[3]; float depth; } mtri;
#define MAXTRI 3072
static mtri g_mt[MAXTRI];
static int g_nmt;
static const float *g_M; static v3f g_eye; static float g_alpha;

static pv shade(v3f p, v3f n) {
    pv o; const float *m = g_M;
    float cx = p.x * m[0] + p.y * m[4] + p.z * m[8] + m[12];
    float cy = p.x * m[1] + p.y * m[5] + p.z * m[9] + m[13];
    float cz = p.x * m[2] + p.y * m[6] + p.z * m[10] + m[14];
    float cw = p.x * m[3] + p.y * m[7] + p.z * m[11] + m[15];
    o.ok = cw > 0.01f; o.w = cw; o.cx = cx; o.cy = cy; o.cz = cz;
    // light from the game's sun; the engine's vector may point either way, so use the end above
    // the horizon (the side the scene is lit from)
    v3f L = vnorm(V(0.35f, 0.85f, -0.40f));
    if (g_shared.have_sun) {
        vec3 s = g_shared.sun;
        L = s.y < 0 ? V(-s.x, -s.y, -s.z) : V(s.x, s.y, s.z);
    }
    v3f E = vnorm(V(g_eye.x - p.x, g_eye.y - p.y, g_eye.z - p.z));
    v3f H = vnorm(vadd3(L, E));
    float nd = vdot3(n, L); if (nd < 0) nd = 0;
    float sp = vdot3(n, H); sp = sp > 0 ? powf(sp, 16.0f) : 0;
    float rim = 1.0f - fabsf(vdot3(n, E)); rim = rim * rim * 0.35f;     // soft glow on the silhouette
    float base[3] = {167 / 255.0f, 5 / 255.0f, 5 / 255.0f};   // #a70505 unless set in the menu / ini
    if (g_shared.marker_scale > 0) for (int i = 0; i < 3; i++) base[i] = g_shared.marker_rgb[i];
    for (int i = 0; i < 3; i++) {
        float c = base[i] * (0.30f + 0.75f * nd) + 0.20f * sp + rim * (0.6f + 0.4f * base[i]);
        o.c[i] = c > 1 ? 1 : c;
    }
    o.c[3] = 0.88f * g_alpha;
    return o;
}
static void tri(pv a, pv b, pv c) {
    if (g_nmt >= MAXTRI || !a.ok || !b.ok || !c.ok) return;
    mtri *t = &g_mt[g_nmt++]; t->v[0] = a; t->v[1] = b; t->v[2] = c; t->depth = a.w + b.w + c.w;
}
static void quad(pv a, pv b, pv c, pv d) { tri(a, b, c); tri(a, c, d); }

// flat band (width w, height h) following a circle of radius R around c, from angle a0 to a1:
// top, bottom, outer and inner walls, plus end caps
static void band_arc(v3f c, float R, float w, float h, float a0, float a1, int caps) {
    enum { NA = 64 };
    int na = (int)(fabsf(a1 - a0) / 6.2831853f * NA) + 2; if (na > NA) na = NA;
    float ri = R - w * 0.5f, ro = R + w * 0.5f, y0 = c.y, y1 = c.y + h;
    v3f up = V(0, 1, 0), dn = V(0, -1, 0);
    for (int i = 0; i < na; i++) {
        float aa = a0 + (a1 - a0) * i / na, ab = a0 + (a1 - a0) * (i + 1) / na;
        v3f ra = V(cosf(aa), 0, sinf(aa)), rb = V(cosf(ab), 0, sinf(ab));
        v3f ia0 = V(c.x + ra.x * ri, y0, c.z + ra.z * ri), oa0 = V(c.x + ra.x * ro, y0, c.z + ra.z * ro);
        v3f ib0 = V(c.x + rb.x * ri, y0, c.z + rb.z * ri), ob0 = V(c.x + rb.x * ro, y0, c.z + rb.z * ro);
        v3f ia1 = V(ia0.x, y1, ia0.z), oa1 = V(oa0.x, y1, oa0.z), ib1 = V(ib0.x, y1, ib0.z), ob1 = V(ob0.x, y1, ob0.z);
        quad(shade(ia1, up), shade(oa1, up), shade(ob1, up), shade(ib1, up));                      // top
        quad(shade(ia0, dn), shade(ib0, dn), shade(ob0, dn), shade(oa0, dn));                      // bottom
        quad(shade(oa0, ra), shade(ob0, rb), shade(ob1, rb), shade(oa1, ra));                      // outer wall
        v3f na_ = vscale(ra, -1), nb_ = vscale(rb, -1);
        quad(shade(ia0, na_), shade(ia1, na_), shade(ib1, nb_), shade(ib0, nb_));                  // inner wall
    }
    if (caps) {
        float ends[2] = {a0, a1};
        for (int e = 0; e < 2; e++) {
            float ae = ends[e]; v3f r = V(cosf(ae), 0, sinf(ae));
            v3f tn = vscale(V(-sinf(ae), 0, cosf(ae)), (e ? 1.0f : -1.0f) * (a1 > a0 ? 1.0f : -1.0f));
            v3f i0 = V(c.x + r.x * ri, y0, c.z + r.z * ri), o0 = V(c.x + r.x * ro, y0, c.z + r.z * ro);
            quad(shade(i0, tn), shade(o0, tn), shade(V(o0.x, y1, o0.z), tn), shade(V(i0.x, y1, i0.z), tn));
        }
    }
}
// flat triangular arrowhead (extruded to height h) at angle a, pointing along the circle in direction dir
static void band_head(v3f c, float R, float w, float h, float a, float dir) {
    v3f r = V(cosf(a), 0, sinf(a)), T = vscale(V(-sinf(a), 0, cosf(a)), dir);
    float half = w * 1.45f, len = w * 2.8f;
    v3f P = V(c.x + r.x * R, c.y, c.z + r.z * R);
    v3f b0 = vadd3(P, vscale(r, -half)), b1 = vadd3(P, vscale(r, half)), tp = vadd3(P, vscale(T, len));
    v3f up = V(0, 1, 0), dn = V(0, -1, 0), H = V(0, h, 0);
    tri(shade(vadd3(b0, H), up), shade(vadd3(b1, H), up), shade(vadd3(tp, H), up));
    tri(shade(b0, dn), shade(tp, dn), shade(b1, dn));
    v3f pts[3] = {b0, b1, tp};
    for (int i = 0; i < 3; i++) {
        v3f p0 = pts[i], p1 = pts[(i + 1) % 3];
        v3f e = V(p1.x - p0.x, 0, p1.z - p0.z);
        v3f n = vnorm(V(e.z, 0, -e.x));
        v3f mid = V((p0.x + p1.x) * 0.5f - P.x, 0, (p0.z + p1.z) * 0.5f - P.z);
        if (vdot3(n, mid) < 0) n = vscale(n, -1);                         // face outward
        quad(shade(p0, n), shade(p1, n), shade(vadd3(p1, H), n), shade(vadd3(p0, H), n));
    }
}
static int cmp_mtri(const void *a, const void *b) {
    float da = ((const mtri *)a)->depth, db = ((const mtri *)b)->depth;
    return da < db ? 1 : da > db ? -1 : 0;   // far first
}

static void pivot_marker(const float *m, vec3 f, const float *eye, float k, float alpha) {
    if (alpha <= 0.01f) return;
    g_M = m; g_eye = V(eye[0], eye[1], eye[2]); g_alpha = alpha; g_nmt = 0;
    float R = 1.55f * k, w = 0.21f * k, h = 0.21f * k, dir = -1.0f;
    // The marker floats 0.3 units above the ground. When the view tilts up past the orbit floor
    // (the eye stays put), it sinks on screen until just below the centre, then eases into holding
    // that screen position by rising.
    float lift = 0.3f;
    {
        // screen height (clip y / w) of the marker centre is (cy0 + L*m5) / (cw0 + L*m7) for lift L
        const float target = -0.075f, wdt = 0.08f;                    // just below the screen centre
        float cy0 = f.x * m[1] + f.y * m[5] + f.z * m[9] + m[13];
        float cw0 = f.x * m[3] + f.y * m[7] + f.z * m[11] + m[15];
        float wl = cw0 + lift * m[7];
        if (wl > 1e-3f) {
            float ny = (cy0 + lift * m[5]) / wl, d = ny - target;
            if (d < wdt) {                                             // smooth (C1) clamp from below
                float want = d <= -wdt ? target : target + (d + wdt) * (d + wdt) / (4.0f * wdt);
                float den = m[5] - want * m[7];
                if (den > 1e-4f) {
                    float L = (want * cw0 - cy0) / den;
                    if (L > lift) lift = L < 2000.0f ? L : 2000.0f;
                }
            }
        }
    }
    v3f c = V(f.x, f.y + lift, f.z);
    band_arc(c, 0.5f * R, w, h, 0, 6.2831853f, 0);                       // inner ring
    const float phase = 0.0f;                                             // fixed in the world
    float span = 2.35f - (w * 2.8f) / R;
    for (int i = 0; i < 2; i++) {                                         // two curved arrows
        float a0 = phase + i * 3.14159265f;
        float a1 = a0 + dir * span;
        band_arc(c, R, w, h, a0, a1, 1);
        band_head(c, R, w, h, a1, dir);
    }
    qsort(g_mt, g_nmt, sizeof(mtri), cmp_mtri);
    for (int i = 0; i < g_nmt; i++)
        for (int j = 0; j < 3; j++) { pv *q = &g_mt[i].v[j]; push_clip(q->cx, q->cy, q->cz, q->w, q->c, 1.0f); }
}

static int g_mk_on; static vec3 g_mk_f; static float g_mk_k, g_mk_fw; static const float *g_mk_m;
static void build(void) {
    g_nv = 0; g_mk_on = 0;
    {
        g_pivot_alpha = g_shared.show_pivot ? 1.0f : 0.0f;              // appears and disappears instantly
    }
    if (g_pivot_alpha > 0.0f && g_shared.render_cam && !g_shared.free) {
        const float *m = (const float *)((const uint8_t *)g_shared.render_cam + 0x1F0);
        // use the focus point that belongs to the camera pose being rendered
        vec3 f = g_shared.focus;
        const vec3 *rpos = (const vec3 *)((const uint8_t *)g_shared.render_cam + 0x80);
        for (int i = 0; i < KC_POSE_HIST; i++) {
            kc_pose_rec *r = &g_pose_hist[i];
            long sq = r->seq; if (sq <= 0) continue;
            MemoryBarrier();
            vec3 p = r->pos, fo = r->focus;
            MemoryBarrier();
            if (r->seq != sq) continue;
            if (!memcmp(&p, rpos, sizeof p)) { f = fo; break; }
        }
        const float *cp = (const float *)((const uint8_t *)g_shared.render_cam + 0x80);
        float dx = cp[0] - f.x, dy = cp[1] - f.y, dz = cp[2] - f.z;
        float k = sqrtf(dx * dx + dy * dy + dz * dz) * 0.017f;   // keeps a similar on-screen size
        if (k < 0.25f) k = 0.25f;
        if (g_shared.marker_scale > 0) k *= g_shared.marker_scale;
        pivot_marker(m, f, cp, k, g_pivot_alpha);
        g_mk_on = 1; g_mk_f = f; g_mk_k = k; g_mk_m = m;
        g_mk_fw = f.x * m[3] + f.y * m[7] + f.z * m[11] + m[15];
    }
}

// read back the last probe, if the GPU has finished it
static void probe_result(void) {
    if (g_probe_pending < 0) return;
    D3D11_MAPPED_SUBRESOURCE ms;
    HRESULT hr = ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_probe_stage, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &ms);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
    int i = g_probe_pending; g_probe_pending = -1;
    if (FAILED(hr)) return;
    float sd = *(const float *)ms.pData;
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_probe_stage, 0);
    dcand *c = &g_cand[i];
    if (!c->dsv || c->broken) return;
    float e = g_probe_expect;
    // The focus lies on the ground, so the right buffer reads either about its distance, or less
    // when something stands in front of it. Only a reading behind the ground (or an empty buffer)
    // speaks against a candidate.
    // Once a candidate has matched it stays in use; only a long run of readings behind the ground
    // or of an empty buffer drops it.
    float tol = 0.06f * e + 2.0f;
    int match = fabsf(sd - e) < tol, covered = sd < e - tol;
    c->checks++;
    if (match) { c->matches++; c->bad_streak = 0; }
    else if (!covered) c->bad_streak++;
    if (g_probe_logs < 24) {
        g_probe_logs++;
        kc_log("depth probe, candidate %d: buffer %.1f, expected %.1f (%s; clears/frame %d)",
               i, sd > 1e29f ? -1.0f : sd, e, match ? "match" : covered ? "something in front" : "no match", c->clears_last);
    }
    int act = pick_active();
    if (act != g_active) {
        if (act >= 0) kc_log("depth test on: candidate %d (%ux%u)", act, g_cand[act].td.Width, g_cand[act].td.Height);
        else kc_log("depth test off: no depth buffer agrees with the camera");
        g_active = act;
    }
}

// start a probe of one candidate: its depth under the focus point, as view distance
static void probe_start(void) {
    if (g_probe_pending >= 0 || !g_mk_on || !g_probe_stage || !g_vs_probe) return;
    double t = kc_now();
    if (t - g_probe_t < 0.15) return;
    int idx = -1;
    for (int n = 0; n < NCAND; n++) {
        int i = (g_probe_rr + n) % NCAND;
        if (g_cand[i].dsv && g_cand[i].binds_last > 0 && !g_cand[i].broken) { idx = i; break; }
    }
    if (idx < 0) return;
    g_probe_rr = idx + 1; g_probe_t = t;
    dcand *c = &g_cand[idx];
    const float *m = g_mk_m; vec3 f = g_mk_f; float A, B;
    float cx = f.x * m[0] + f.y * m[4] + f.z * m[8] + m[12];
    float cy = f.x * m[1] + f.y * m[5] + f.z * m[9] + m[13];
    float cw = g_mk_fw;
    if (cw < 0.1f || !depth_linear(m, &A, &B)) return;
    float nx = cx / cw, ny = cy / cw;
    if (fabsf(nx) > 0.95f || fabsf(ny) > 0.95f) return;
    if (!depth_copy(c)) return;
    float px = (nx * 0.5f + 0.5f) * c->td.Width, py = (0.5f - ny * 0.5f) * c->td.Height;
    write_cb(0, 0, A, B, 0, 0, px, py);
    D3D11_VIEWPORT vp = {0, 0, 1, 1, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_probe_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs_probe, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_probe[c->ms], NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &c->srv);
    ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_probe_stage, (ID3D11Resource *)g_probe_rt_tex);
    g_probe_pending = idx; g_probe_expect = cw;
}

// what: 1 = pivot marker, 2 = settings menu
static int g_scene_drawn;          // the marker was drawn after the scene this frame
static IDXGISwapChain *g_sc;       // the game's swap chain, from the last present
static void draw(IDXGISwapChain *sc, int what, int need_bb_bound) {
    if (g_failed) return;
    if (!g_dev && !init_pipeline(sc)) { g_failed = 1; return; }
    probe_result();
    DXGI_SWAP_CHAIN_DESC scd = {0};
    if (SUCCEEDED(IDXGISwapChain_GetDesc(sc, &scd)) && scd.BufferDesc.Width && scd.BufferDesc.Height) {
        if (g_w != (float)scd.BufferDesc.Width || g_h != (float)scd.BufferDesc.Height) g_nreject = 0;   // new size: look at every depth buffer again
        g_w = (float)scd.BufferDesc.Width; g_h = (float)scd.BufferDesc.Height;
    }
    int menu = (what & 2) && g_shared.menu_open;
    if (what & 2) { if (!menu) menu_draw(NULL, NULL, NULL, 0, 0, NULL); }
    if (!((what & 1) && g_shared.show_pivot) && !menu) return;

    ID3D11Texture2D *bb = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb)) || !bb) return;
    if (need_bb_bound) {
        // only draw here if the game is drawing to the screen right now; otherwise the
        // present-time fallback draws the marker
        ID3D11RenderTargetView *cur = NULL; ID3D11Resource *res = NULL;
        ID3D11DeviceContext_OMGetRenderTargets(g_ctx, 1, &cur, NULL);
        if (cur) { ID3D11RenderTargetView_GetResource(cur, &res); ID3D11RenderTargetView_Release(cur); }
        int ok = res == (ID3D11Resource *)bb;
        if (res) ID3D11Resource_Release(res);
        static int logged;
        if (logged < 2 && (logged == 0 || !ok)) { logged++; kc_log("overlay: marker drawn %s", ok ? "under the game's interface" : "at present (scene end not on the back buffer)"); }
        if (!ok) { ID3D11Texture2D_Release(bb); return; }
    }
    D3D11_TEXTURE2D_DESC td; ID3D11Texture2D_GetDesc(bb, &td);
    g_w = (float)td.Width; g_h = (float)td.Height;
    if (what & 1) { build(); if (g_nv || g_mk_on) g_scene_drawn = 1; }
    else { g_nv = 0; g_mk_on = 0; }
    if (!g_nv && !menu) { ID3D11Texture2D_Release(bb); return; }
    ID3D11RenderTargetView *rtv = NULL;
    HRESULT hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)bb, NULL, &rtv);
    ID3D11Texture2D_Release(bb);
    if (FAILED(hr) || !rtv) return;

    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { ID3D11RenderTargetView_Release(rtv); return; }
    if (g_nv) memcpy(ms.pData, g_v, g_nv * sizeof(vtx));
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_vb, 0);
    g_in_draw = 1;

    // ---- save state
    ID3D11RenderTargetView *o_rtv[8] = {0}; ID3D11DepthStencilView *o_dsv = NULL;
    ID3D11BlendState *o_bs = NULL; FLOAT o_bf[4]; UINT o_mask;
    ID3D11DepthStencilState *o_dss = NULL; UINT o_sref;
    ID3D11RasterizerState *o_rs = NULL;
    D3D11_VIEWPORT o_vp[16]; UINT o_nvp = 16;
    ID3D11InputLayout *o_il = NULL; D3D11_PRIMITIVE_TOPOLOGY o_top;
    ID3D11Buffer *o_vb = NULL; UINT o_stride, o_off;
    ID3D11VertexShader *o_vs = NULL; ID3D11PixelShader *o_ps = NULL; ID3D11GeometryShader *o_gs = NULL;
    ID3D11HullShader *o_hs = NULL; ID3D11DomainShader *o_ds = NULL;
    ID3D11ShaderResourceView *o_srv = NULL; ID3D11Buffer *o_cb = NULL; ID3D11SamplerState *o_smp = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(g_ctx, 8, o_rtv, &o_dsv);
    ID3D11DeviceContext_OMGetBlendState(g_ctx, &o_bs, o_bf, &o_mask);
    ID3D11DeviceContext_OMGetDepthStencilState(g_ctx, &o_dss, &o_sref);
    ID3D11DeviceContext_RSGetState(g_ctx, &o_rs);
    ID3D11DeviceContext_RSGetViewports(g_ctx, &o_nvp, o_vp);
    ID3D11DeviceContext_IAGetInputLayout(g_ctx, &o_il);
    ID3D11DeviceContext_IAGetPrimitiveTopology(g_ctx, &o_top);
    ID3D11DeviceContext_IAGetVertexBuffers(g_ctx, 0, 1, &o_vb, &o_stride, &o_off);
    ID3D11DeviceContext_VSGetShader(g_ctx, &o_vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(g_ctx, &o_ps, NULL, NULL);
    ID3D11DeviceContext_GSGetShader(g_ctx, &o_gs, NULL, NULL);
    ID3D11DeviceContext_HSGetShader(g_ctx, &o_hs, NULL, NULL);
    ID3D11DeviceContext_DSGetShader(g_ctx, &o_ds, NULL, NULL);
    ID3D11DeviceContext_PSGetShaderResources(g_ctx, 0, 1, &o_srv);
    ID3D11DeviceContext_PSGetConstantBuffers(g_ctx, 0, 1, &o_cb);
    ID3D11DeviceContext_PSGetSamplers(g_ctx, 0, 1, &o_smp);

    // ---- depth probe, then the overlay itself
    UINT stride = sizeof(vtx), off = 0;
    FLOAT bf[4] = {0};
    ID3D11DeviceContext_OMSetBlendState(g_ctx, NULL, bf, 0xffffffff);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds, 0);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rs);
    ID3D11DeviceContext_GSSetShader(g_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(g_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_ctx, NULL, NULL, 0);
    probe_start();

    D3D11_VIEWPORT vp = {0, 0, g_w, g_h, 0, 1};
    int act = g_active >= 0 && g_cand[g_active].dsv && g_cand[g_active].binds_last > 0 ? g_active : -1;
    ID3D11ShaderResourceView *srv = NULL; ID3D11PixelShader *ps = g_ps;
    if (g_cb) {
        float A = 0, B = 0;
        if (act >= 0 && g_mk_on && depth_linear(g_mk_m, &A, &B) && depth_copy(&g_cand[act])) {
            dcand *c = &g_cand[act];
            srv = c->srv; ps = c->ms ? g_ps_ms : g_ps;
            write_cb(c->td.Width / g_w, c->td.Height / g_h, A, B, g_shared.marker_covered == 0 ? 0 : 1, 0.03f * g_mk_k + 0.05f, 0, 0);
        } else write_cb(1, 1, 0, 1, 0, 0, 0, 0);
    }
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend, bf, 0xffffffff);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, ps, NULL, 0);
    if (g_cb) ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &srv);
    if (g_nv) ID3D11DeviceContext_Draw(g_ctx, g_nv, 0);
    if (menu) menu_draw(g_dev, g_ctx, g_compile, g_w, g_h, scd.OutputWindow);

    // ---- restore state
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &o_srv);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &o_cb);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &o_smp);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 8, o_rtv, o_dsv);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, o_bs, o_bf, o_mask);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, o_dss, o_sref);
    ID3D11DeviceContext_RSSetState(g_ctx, o_rs);
    ID3D11DeviceContext_RSSetViewports(g_ctx, o_nvp, o_vp);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, o_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, o_top);
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &o_vb, &o_stride, &o_off);
    ID3D11DeviceContext_VSSetShader(g_ctx, o_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, o_ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(g_ctx, o_gs, NULL, 0);
    ID3D11DeviceContext_HSSetShader(g_ctx, o_hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_ctx, o_ds, NULL, 0);
    for (int i = 0; i < 8; i++) if (o_rtv[i]) ID3D11RenderTargetView_Release(o_rtv[i]);
    if (o_dsv) ID3D11DepthStencilView_Release(o_dsv);
    if (o_bs) ID3D11BlendState_Release(o_bs);
    if (o_dss) ID3D11DepthStencilState_Release(o_dss);
    if (o_rs) ID3D11RasterizerState_Release(o_rs);
    if (o_il) ID3D11InputLayout_Release(o_il);
    if (o_vb) ID3D11Buffer_Release(o_vb);
    if (o_vs) ID3D11VertexShader_Release(o_vs);
    if (o_ps) ID3D11PixelShader_Release(o_ps);
    if (o_gs) ID3D11GeometryShader_Release(o_gs);
    if (o_hs) ID3D11HullShader_Release(o_hs);
    if (o_ds) ID3D11DomainShader_Release(o_ds);
    if (o_srv) ID3D11ShaderResourceView_Release(o_srv);
    if (o_cb) ID3D11Buffer_Release(o_cb);
    if (o_smp) ID3D11SamplerState_Release(o_smp);
    ID3D11RenderTargetView_Release(rtv);
    g_in_draw = 0;
}

void overlay_after_scene(void) {
    if (g_sc && g_dev && !g_in_draw && !g_scene_drawn) draw(g_sc, 1, 1);   // once per frame
}
static void at_present(IDXGISwapChain *sc) {
    g_sc = sc;
    draw(sc, g_scene_drawn ? 2 : 3, 0);   // marker here too if the scene-end hook didn't draw it
    g_scene_drawn = 0;
    depth_frame_end();
}
static HRESULT STDMETHODCALLTYPE h_present(IDXGISwapChain *sc, UINT sync, UINT flags) {
    if (!(flags & DXGI_PRESENT_TEST)) at_present(sc);
    return o_present(sc, sync, flags);
}
static HRESULT STDMETHODCALLTYPE h_present1(IDXGISwapChain1 *sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *pp) {
    if (!(flags & DXGI_PRESENT_TEST)) at_present((IDXGISwapChain *)sc);
    return o_present1(sc, sync, flags, pp);
}

static void patch(void **vt, int idx, void *repl, void **orig) {
    if (vt[idx] == repl) return;
    DWORD old; VirtualProtect(&vt[idx], sizeof(void *), PAGE_READWRITE, &old);
    *orig = vt[idx]; vt[idx] = repl;
    VirtualProtect(&vt[idx], sizeof(void *), old, &old);
}

// Swap chains of one implementation share a vtable, so patching a throwaway swap chain's
// vtable also hooks the game's.
void overlay_install(void) {
    WNDCLASSA wc = {0}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "KenshiCamDummy";
    RegisterClassA(&wc);
    HWND w = CreateWindowA("KenshiCamDummy", "", WS_OVERLAPPED, 0, 0, 8, 8, NULL, NULL, wc.hInstance, NULL);
    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferDesc.Width = 8; sd.BufferDesc.Height = 8; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
    sd.OutputWindow = w; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    typedef HRESULT (WINAPI *fn_create)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
                                        const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
    HMODULE d3d = GetModuleHandleA("d3d11.dll"); if (!d3d) d3d = LoadLibraryA("d3d11.dll");
    fn_create create = d3d ? (fn_create)GetProcAddress(d3d, "D3D11CreateDeviceAndSwapChain") : NULL;
    IDXGISwapChain *sc = NULL; ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (!create || FAILED(create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &sd, &sc, &dev, NULL, &ctx))) {
        kc_log("overlay: could not create a probe swap chain; overlay disabled");
        if (w) DestroyWindow(w);
        return;
    }
    void **vt = *(void ***)sc;
    patch(vt, 8, (void *)h_present, (void **)&o_present);
    IDXGISwapChain1 *sc1 = NULL;
    if (SUCCEEDED(IDXGISwapChain_QueryInterface(sc, &IID_IDXGISwapChain1, (void **)&sc1)) && sc1) {
        void **vt1 = *(void ***)sc1;
        patch(vt1, 22, (void *)h_present1, (void **)&o_present1);
        IDXGISwapChain1_Release(sc1);
    }
    IDXGISwapChain_Release(sc); ID3D11DeviceContext_Release(ctx); ID3D11Device_Release(dev);
    DestroyWindow(w);
    kc_log("overlay hooked");
}
