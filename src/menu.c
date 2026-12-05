// In-game settings menu (F10 by default). Drawn with the game's own window art
// (media_soviet/editor/*.png) and bitmap fonts (media_soviet/fontsbitmap). Every change is
// written to kenshicam.ini straight away.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "kenshicam.h"
#include "config.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_ASSERT(x) ((void)0)
#include "third_party/stb_image.h"

extern kc_config g_cfg;

static ID3D11Device *D;
static ID3D11DeviceContext *C;
static float W, H;

// ---------------------------------------------------------------- files and textures
static char g_dir[MAX_PATH];   // game folder, with a trailing backslash

static unsigned char *read_file(const char *rel, long *n) {
    char p[MAX_PATH * 2]; snprintf(p, sizeof p, "%s%s", g_dir, rel);
    FILE *f = fopen(p, "rb");
    if (!f) { kc_log("menu: cannot open %s", p); return NULL; }
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc(*n > 0 ? *n : 1);
    if (b) *n = (long)fread(b, 1, *n, f);
    fclose(f);
    return b;
}

typedef struct { ID3D11ShaderResourceView *srv; int w, h, tried; } tex;

// PNG -> RGBA texture with a mip chain built on the CPU from premultiplied colour, so
// transparent edges don't turn dark when the art is drawn smaller than it is stored.
static int tex_png(tex *t, const char *rel) {
    if (t->tried) return t->srv != NULL;
    t->tried = 1;
    long n; unsigned char *buf = read_file(rel, &n);
    if (!buf) return 0;
    int w, h, ch;
    unsigned char *px = stbi_load_from_memory(buf, (int)n, &w, &h, &ch, 4);
    free(buf);
    if (!px) { kc_log("menu: %s is not a readable PNG", rel); return 0; }
    int levels = 1; for (int s = w > h ? w : h; s > 1; s >>= 1) levels++;
    if (levels > 12) levels = 12;
    D3D11_SUBRESOURCE_DATA sd[12]; unsigned char *lv[12];
    lv[0] = px; sd[0].pSysMem = px; sd[0].SysMemPitch = w * 4; sd[0].SysMemSlicePitch = 0;
    int cw = w, chh = h;
    for (int l = 1; l < levels; l++) {
        int nw = cw > 1 ? cw / 2 : 1, nh = chh > 1 ? chh / 2 : 1;
        unsigned char *src = lv[l - 1], *dst = malloc((size_t)nw * nh * 4);
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                float acc[4] = {0};
                for (int dy = 0; dy < 2; dy++)
                    for (int dx = 0; dx < 2; dx++) {
                        int sx = x * 2 + dx, sy = y * 2 + dy;
                        if (sx >= cw) sx = cw - 1;
                        if (sy >= chh) sy = chh - 1;
                        const unsigned char *s = src + ((size_t)sy * cw + sx) * 4;
                        float a = s[3] / 255.0f;
                        acc[0] += s[0] * a; acc[1] += s[1] * a; acc[2] += s[2] * a; acc[3] += s[3];
                    }
                unsigned char *d = dst + ((size_t)y * nw + x) * 4;
                float a = acc[3] / 4.0f;
                for (int i = 0; i < 3; i++) { float c = a > 0.5f ? acc[i] / (a / 255.0f) / 4.0f : 0; d[i] = (unsigned char)(c > 255 ? 255 : c); }
                d[3] = (unsigned char)(a + 0.5f);
            }
        lv[l] = dst; sd[l].pSysMem = dst; sd[l].SysMemPitch = nw * 4; sd[l].SysMemSlicePitch = 0;
        cw = nw; chh = nh;
    }
    D3D11_TEXTURE2D_DESC td = {(UINT)w, (UINT)h, (UINT)levels, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *tx = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(D, &td, sd, &tx)) && tx) {
        ID3D11Device_CreateShaderResourceView(D, (ID3D11Resource *)tx, NULL, &t->srv);
        ID3D11Texture2D_Release(tx);
    }
    for (int l = 1; l < levels; l++) free(lv[l]);
    stbi_image_free(px);
    t->w = w; t->h = h;
    return t->srv != NULL;
}

// DXT5 .dds (the font pages) with all stored mip levels
static int tex_dds(tex *t, const char *rel) {
    if (t->tried) return t->srv != NULL;
    t->tried = 1;
    long n; unsigned char *b = read_file(rel, &n);
    if (!b) return 0;
    if (n < 128 || memcmp(b, "DDS ", 4) || memcmp(b + 84, "DXT5", 4)) { kc_log("menu: %s is not a DXT5 dds", rel); free(b); return 0; }
    uint32_t h = *(uint32_t *)(b + 12), w = *(uint32_t *)(b + 16), mips = *(uint32_t *)(b + 28);
    if (mips < 1) mips = 1;
    if (mips > 14) mips = 14;
    D3D11_SUBRESOURCE_DATA sd[14]; long off = 128; uint32_t lw = w, lh = h, got = 0;
    for (; got < mips; got++) {
        uint32_t bw = (lw + 3) / 4, bh = (lh + 3) / 4; long sz = (long)bw * bh * 16;
        if (off + sz > n) break;
        sd[got].pSysMem = b + off; sd[got].SysMemPitch = bw * 16; sd[got].SysMemSlicePitch = 0;
        off += sz; lw = lw > 1 ? lw / 2 : 1; lh = lh > 1 ? lh / 2 : 1;
    }
    if (got) {
        D3D11_TEXTURE2D_DESC td = {w, h, got, 1, DXGI_FORMAT_BC3_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ID3D11Texture2D *tx = NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(D, &td, sd, &tx)) && tx) {
            ID3D11Device_CreateShaderResourceView(D, (ID3D11Resource *)tx, NULL, &t->srv);
            ID3D11Texture2D_Release(tx);
        }
    }
    free(b);
    t->w = w; t->h = h;
    return t->srv != NULL;
}

// ---------------------------------------------------------------- bitmap fonts (BMFont binary)
typedef struct { uint16_t x, y, w, h; int16_t xo, yo, xa; uint8_t pg, ok; } glyph;
typedef struct {
    int ok, lh, base, sw, sh, np;
    glyph g[256];
    char page[8][64]; tex pg[8];
} font;
static font F_arial, F_sans, F_square;

static void font_load(font *f, const char *name) {
    char rel[128]; snprintf(rel, sizeof rel, "media_soviet\\fontsbitmap\\data\\%s.fnt", name);
    long n; unsigned char *d = read_file(rel, &n);
    if (!d) return;
    if (n < 4 || memcmp(d, "BMF\3", 4)) { kc_log("menu: %s is not a binary BMFont", rel); free(d); return; }
    long p = 4;
    while (p + 5 <= n) {
        int t = d[p]; uint32_t len = *(uint32_t *)(d + p + 1); unsigned char *b = d + p + 5;
        if (p + 5 + (long)len > n) break;
        if (t == 2 && len >= 10) {
            f->lh = *(uint16_t *)b; f->base = *(uint16_t *)(b + 2); f->sw = *(uint16_t *)(b + 4); f->sh = *(uint16_t *)(b + 6);
        } else if (t == 3) {
            uint32_t q = 0;
            while (q < len && f->np < 8) {
                size_t l = strnlen((char *)b + q, len - q);
                if (l) snprintf(f->page[f->np++], sizeof f->page[0], "%.*s", (int)l, b + q);
                q += (uint32_t)l + 1;
            }
        } else if (t == 4) {
            for (uint32_t q = 0; q + 20 <= len; q += 20) {
                uint32_t id = *(uint32_t *)(b + q);
                if (id > 255) continue;
                glyph *g = &f->g[id];
                g->x = *(uint16_t *)(b + q + 4); g->y = *(uint16_t *)(b + q + 6);
                g->w = *(uint16_t *)(b + q + 8); g->h = *(uint16_t *)(b + q + 10);
                g->xo = *(int16_t *)(b + q + 12); g->yo = *(int16_t *)(b + q + 14); g->xa = *(int16_t *)(b + q + 16);
                g->pg = b[q + 18]; g->ok = 1;
            }
        }
        p += 5 + len;
    }
    free(d);
    f->ok = f->lh > 0 && f->sw > 0 && f->np > 0;
    if (!f->ok) kc_log("menu: font %s unusable", name);
}

// ---------------------------------------------------------------- draw list
typedef struct { float x, y, u, v, r, g, b, a; } mv;
#define MV_MAX 24000
static mv V[MV_MAX]; static int NV;
typedef struct { ID3D11ShaderResourceView *srv; int start, n; } mbatch;
static mbatch B[1024]; static int NB;
static tex T_white;

static void quad_uv(ID3D11ShaderResourceView *srv, float x0, float y0, float x1, float y1,
                    float u0, float v0, float u1, float v1, const float c[4]) {
    if (!srv || NV + 6 > MV_MAX) return;
    if (!NB || B[NB - 1].srv != srv) {
        if (NB >= 1024) return;
        B[NB].srv = srv; B[NB].start = NV; B[NB].n = 0; NB++;
    }
    float X0 = x0 / W * 2 - 1, X1 = x1 / W * 2 - 1, Y0 = 1 - y0 / H * 2, Y1 = 1 - y1 / H * 2;
    mv q[4] = {{X0, Y0, u0, v0, c[0], c[1], c[2], c[3]}, {X1, Y0, u1, v0, c[0], c[1], c[2], c[3]},
               {X1, Y1, u1, v1, c[0], c[1], c[2], c[3]}, {X0, Y1, u0, v1, c[0], c[1], c[2], c[3]}};
    static const int ix[6] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < 6; i++) V[NV++] = q[ix[i]];
    B[NB - 1].n += 6;
}
static void tri(float x0, float y0, float x1, float y1, float x2, float y2, const float c[4]) {
    ID3D11ShaderResourceView *srv = T_white.srv;
    if (!srv || NV + 3 > MV_MAX) return;
    if (!NB || B[NB - 1].srv != srv) {
        if (NB >= 1024) return;
        B[NB].srv = srv; B[NB].start = NV; B[NB].n = 0; NB++;
    }
    float px[3] = {x0, x1, x2}, py[3] = {y0, y1, y2};
    for (int i = 0; i < 3; i++) { mv v = {px[i] / W * 2 - 1, 1 - py[i] / H * 2, 0.5f, 0.5f, c[0], c[1], c[2], c[3]}; V[NV++] = v; }
    B[NB - 1].n += 3;
}
// five-pointed star, point up
static void star(float cx, float cy, float ro, float ri, const float c[4]) {
    float ox[5], oy[5], ix[5], iy[5];
    for (int i = 0; i < 5; i++) {
        float a = -1.5707963f + i * 1.2566371f, b = a + 0.6283185f;
        ox[i] = cx + ro * cosf(a); oy[i] = cy + ro * sinf(a);
        ix[i] = cx + ri * cosf(b); iy[i] = cy + ri * sinf(b);
    }
    for (int i = 0; i < 5; i++) {
        tri(cx, cy, ox[i], oy[i], ix[i], iy[i], c);
        tri(cx, cy, ix[i], iy[i], ox[(i + 1) % 5], oy[(i + 1) % 5], c);
    }
}
static void rect(float x0, float y0, float x1, float y1, const float c[4]) { quad_uv(T_white.srv, x0, y0, x1, y1, 0, 0, 1, 1, c); }
static void image(tex *t, float x0, float y0, float x1, float y1, const float c[4]) { if (t->srv) quad_uv(t->srv, x0, y0, x1, y1, 0, 0, 1, 1, c); }
// part of an image: rows sy0..sy1 of the source, drawn into the given box
static void image_rows(tex *t, float x0, float y0, float x1, float y1, float sy0, float sy1, const float c[4]) {
    if (t->srv) quad_uv(t->srv, x0, y0, x1, y1, 0, sy0 / t->h, 1, sy1 / t->h, c);
}

static float text_w(font *f, const char *s, float px) {
    if (!f->ok) return 0;
    float sc = px / f->lh, w = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) if (f->g[*p].ok) w += f->g[*p].xa * sc;
    return w;
}
// y is the top of the line; px is the line height on screen
static float text(font *f, const char *s, float x, float y, float px, const float c[4]) {
    if (!f->ok) return x;
    float sc = px / f->lh;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        glyph *g = &f->g[*p];
        if (!g->ok) continue;
        if (g->w && g->h && g->pg < f->np) {
            tex *pt = &f->pg[g->pg];
            if (!pt->tried) {
                char rel[160]; snprintf(rel, sizeof rel, "media_soviet\\fontsbitmap\\data\\%s", f->page[g->pg]);
                tex_dds(pt, rel);
            }
            if (pt->srv) {
                float gx = x + g->xo * sc, gy = y + g->yo * sc;
                quad_uv(pt->srv, gx, gy, gx + g->w * sc, gy + g->h * sc,
                        (float)g->x / f->sw, (float)g->y / f->sh, (float)(g->x + g->w) / f->sw, (float)(g->y + g->h) / f->sh, c);
            }
        }
        x += g->xa * sc;
    }
    return x;
}

// Text sized by its capital height and centred on a point vertically (and horizontally when
// align = 0; align = -1 puts the left edge at x), the way the game sets titles in its bars.
static float caps_w(font *f, const char *s, float cap) {
    glyph *H = &f->g['H'];
    float hh = H->ok && H->h ? H->h : f->base * 0.7f;
    return f->ok ? text_w(f, s, cap * f->lh / hh) : 0;
}
static void text_caps(font *f, const char *s, float x, float cy, float cap, int align, const float c[4]) {
    if (!f->ok) return;
    glyph *H = &f->g['H'];
    float hh = H->ok && H->h ? H->h : f->base * 0.7f, top = H->ok ? H->yo : f->base * 0.3f;
    float px = cap * f->lh / hh, sc = px / f->lh;
    float y = cy - (top + hh / 2) * sc;
    if (align == 0) x -= text_w(f, s, px) / 2;
    text(f, s, x, y, px, c);
}

// ---------------------------------------------------------------- pipeline
static const char k_menu_shader[] =
"Texture2D T : register(t0);\n"
"SamplerState S : register(s0);\n"
"struct VI { float2 p : POSITION; float2 uv : TEXCOORD0; float4 c : COLOR; };\n"
"struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 c : COLOR; };\n"
"VO vs(VI i) { VO o; o.p = float4(i.p, 0, 1); o.uv = i.uv; o.c = i.c; return o; }\n"
"float4 ps(VO i) : SV_Target { return T.Sample(S, i.uv) * i.c; }\n";

static ID3D11VertexShader *g_vs; static ID3D11PixelShader *g_ps; static ID3D11InputLayout *g_il;
static ID3D11Buffer *g_vb; static ID3D11SamplerState *g_smp; static ID3D11BlendState *g_bl;
static int g_state;   // 0 not tried, 1 ready, -1 failed

static tex T_win, T_close, T_cb_on, T_cb_off, T_plus, T_minus, T_left, T_right, T_cursor;

static int menu_init(pD3DCompile compile) {
    GetModuleFileNameA(NULL, g_dir, sizeof g_dir);
    char *bs = strrchr(g_dir, '\\'); if (bs) bs[1] = 0; else g_dir[0] = 0;
    ID3DBlob *vb = NULL, *pb = NULL, *err = NULL;
    if (FAILED(compile(k_menu_shader, sizeof k_menu_shader - 1, "kcmenu", NULL, NULL, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
        FAILED(compile(k_menu_shader, sizeof k_menu_shader - 1, "kcmenu", NULL, NULL, "ps", "ps_4_0", 0, 0, &pb, &err))) {
        kc_log("menu: shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
        return 0;
    }
    ID3D11Device_CreateVertexShader(D, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_vs);
    ID3D11Device_CreatePixelShader(D, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_ps);
    D3D11_INPUT_ELEMENT_DESC el[3] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11Device_CreateInputLayout(D, el, 3, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &g_il);
    ID3D10Blob_Release(vb); ID3D10Blob_Release(pb);
    D3D11_BUFFER_DESC bd = {sizeof V, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Device_CreateBuffer(D, &bd, NULL, &g_vb);
    D3D11_SAMPLER_DESC sm = {0};
    sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sm.MipLODBias = -0.4f; sm.MaxLOD = D3D11_FLOAT32_MAX; sm.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ID3D11Device_CreateSamplerState(D, &sm, &g_smp);
    D3D11_BLEND_DESC bl = {0};
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(D, &bl, &g_bl);
    if (!g_vs || !g_ps || !g_il || !g_vb || !g_smp || !g_bl) { kc_log("menu: resource creation failed"); return 0; }

    static const uint32_t white = 0xFFFFFFFF;
    D3D11_TEXTURE2D_DESC td = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA sd = {&white, 4, 0};
    ID3D11Texture2D *tx = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(D, &td, &sd, &tx)) && tx) {
        ID3D11Device_CreateShaderResourceView(D, (ID3D11Resource *)tx, NULL, &T_white.srv);
        ID3D11Texture2D_Release(tx);
    }
    T_white.w = T_white.h = 1; T_white.tried = 1;

    double t0 = kc_now();
    tex_png(&T_win, "media_soviet\\editor\\window_medium.png");
    tex_png(&T_close, "media_soviet\\editor\\window_close.png");
    tex_png(&T_cb_on, "media_soviet\\editor\\checkbox_onblack.png");   // the dark red tick the game's settings use
    tex_png(&T_cb_off, "media_soviet\\editor\\checkbox_off.png");
    tex_png(&T_plus, "media_soviet\\editor\\button_plus.png");
    tex_png(&T_minus, "media_soviet\\editor\\button_minus.png");
    tex_png(&T_left, "media_soviet\\editor\\button_left.png");
    tex_png(&T_right, "media_soviet\\editor\\button_right.png");
    tex_png(&T_cursor, "media_soviet\\editor\\cursor.png");
    font_load(&F_arial, "arial"); font_load(&F_sans, "sans"); font_load(&F_square, "square");
    if (!T_win.srv || !F_arial.ok) { kc_log("menu: game art missing; menu disabled"); return 0; }
    kc_log("menu ready (assets loaded in %.0f ms)", (kc_now() - t0) * 1000);
    return 1;
}

// ---------------------------------------------------------------- settings
enum { IT_HEAD, IT_NUM, IT_BOOL, IT_CHOICE, IT_COLOR };
typedef struct {
    int type; const char *label; const char *sect, *key;
    float *f; int *i;
    float step, lo, hi; const char *fmt; int neg;          // numbers (neg: shown and stepped as -value)
    const char *const *names; const char *const *vals; int n;   // choices
    int (*active)(void);                                    // greyed out when this returns 0
} item;

static const char *const k_rd_names[] = {"Off", "Orbit", "Drag map"}, *const k_rd_vals[] = {"off", "orbit", "pan"};
static const char *const k_wz_names[] = {"Off", "Like the game", "Always"}, *const k_wz_vals[] = {"off", "auto", "always"};
static const char *const k_sp_names[] = {"Off", "While turning", "Always"}, *const k_sp_vals[] = {"0", "1", "always"};
static const char *const k_mc_names[] = {"Show", "Dim", "Hide"}, *const k_mc_vals[] = {"show", "dim", "hide"};
static const struct { unsigned rgb; const char *name; } k_colors[] = {
    {0xA70505, "Krasnyy"}, {0x9CB187, "Classic"}, {0xD8A010, "Yellow"}, {0x2E9A3A, "Green"}, {0x2468C8, "Blue"}, {0xE8E8E8, "White"}, {0x222222, "Black"},
};
#define NCOLORS (int)(sizeof k_colors / sizeof k_colors[0])

static int act_look_up(void) { return g_cfg.look_up; }
static int act_ground(void) { return g_cfg.ground_level; }
static int act_rd_pan(void) { return g_cfg.right_drag == RD_PAN; }
static int act_marker(void) { return g_cfg.show_pivot != 0; }
static int act_wheel(void) { return g_cfg.wheel_zoom != WHEEL_OFF; }

#define NUM(lbl, s, k, fld, st, l, h, fm) {IT_NUM, lbl, s, k, &g_cfg.fld, NULL, st, l, h, fm, 0, NULL, NULL, 0, NULL}
#define NUMA(lbl, s, k, fld, st, l, h, fm, ac) {IT_NUM, lbl, s, k, &g_cfg.fld, NULL, st, l, h, fm, 0, NULL, NULL, 0, ac}
#define BOOL(lbl, s, k, fld) {IT_BOOL, lbl, s, k, NULL, &g_cfg.fld, 0, 0, 0, NULL, 0, NULL, NULL, 0, NULL}
#define BOOLA(lbl, s, k, fld, ac) {IT_BOOL, lbl, s, k, NULL, &g_cfg.fld, 0, 0, 0, NULL, 0, NULL, NULL, 0, ac}
#define CHOICE(lbl, s, k, fld, nm, vl, ac) {IT_CHOICE, lbl, s, k, NULL, &g_cfg.fld, 0, 0, 0, NULL, 0, nm, vl, 3, ac}
#define HEAD(lbl) {IT_HEAD, lbl, NULL, NULL, NULL, NULL, 0, 0, 0, NULL, 0, NULL, NULL, 0, NULL}

static const item k_tab_camera[] = {
    HEAD("Movement"),
    NUM("Keyboard pan speed", "sensitivity", "move", move_sens, 0.1f, 0.1f, 5, "%.1f"),
    NUM("Fast pan multiplier (Shift)", "camera", "fast_multiplier", fast_mult, 0.5f, 1, 10, "%.1fx"),
    NUM("Speed change with zoom", "camera", "pan_zoom_scaling", pan_zoom_exp, 0.1f, 0.5f, 2, "%.1f"),
    NUM("Zoom speed", "sensitivity", "zoom", zoom_sens, 0.1f, 0.1f, 5, "%.1f"),
    BOOL("Invert zoom", "invert", "zoom", invert_zoom),
    BOOL("Edge scrolling", "camera", "edge_scroll", edge_scroll),
    HEAD("Distance and angle"),
    NUM("Closest zoom", "camera", "zoom_min", dist_min, 5, 1, 200, "%.0f"),
    NUM("Farthest zoom", "camera", "zoom_max", dist_max, 100, 200, 5000, "%.0f"),
    NUM("Steepest angle", "camera", "pitch_max_degrees", pitch_max_deg, 1, 30, 89, "%.0f\xB0"),
    NUM("Lowest orbit angle", "camera", "orbit_floor_degrees", orbit_floor_deg, 1, 0, 60, "%.0f\xB0"),
    BOOL("Allow looking up", "camera", "allow_look_up", look_up),
    {IT_NUM, "Look up by at most", "camera", "pitch_min_degrees", &g_cfg.pitch_min_deg, NULL, 5, 0, 85, "%.0f\xB0", 1, NULL, NULL, 0, act_look_up},
    BOOL("Ground-level camera", "camera", "ground_level_camera", ground_level),
    NUMA("Lowest camera height", "camera", "lowest_camera_height", ground_height, 0.5f, 0.5f, 20, "%.1f m", act_ground),
    NUMA("Closest follow zoom", "camera", "closest_follow_zoom", follow_min, 1, 2, 25, "%.0f m", act_ground),
};
static const item k_tab_mouse[] = {
    HEAD("Orbiting"),
    NUM("Mouse orbit sensitivity", "sensitivity", "mouse_orbit", mouse_orbit_sens, 0.1f, 0.1f, 5, "%.1f"),
    BOOL("Invert left/right", "invert", "yaw", invert_yaw),
    BOOL("Invert up/down", "invert", "pitch", invert_pitch),
    BOOL("Keep cursor still while dragging", "camera", "lock_cursor_while_orbiting", lock_cursor_while_orbiting),
    BOOLA("Wheel zooms while orbiting", "camera", "wheel_zoom_while_orbiting", orbit_wheel_zoom, act_wheel),
    HEAD("Right mouse button and wheel"),
    CHOICE("Right drag", "camera", "right_drag", right_drag, k_rd_names, k_rd_vals, NULL),
    NUMA("Drag speed", "sensitivity", "mouse_pan", mouse_pan_sens, 0.1f, 0.1f, 5, "%.1f", act_rd_pan),
    BOOLA("Orbit with right drag while building", "camera", "build_right_drag_orbits", build_orbit, act_rd_pan),
    CHOICE("Wheel zoom", "camera", "wheel_zoom", wheel_zoom, k_wz_names, k_wz_vals, NULL),
    BOOLA("No wheel zoom while a building is selected", "camera", "building_blocks_wheel_zoom", building_no_zoom, act_wheel),
};
static const item k_tab_marker[] = {
    HEAD("Pivot marker"),
    CHOICE("Show marker", "overlay", "show_pivot", show_pivot, k_sp_names, k_sp_vals, NULL),
    NUMA("Marker size", "overlay", "marker_size", marker_scale, 0.1f, 0.3f, 3, "%.1fx", act_marker),
    {IT_COLOR, "Colour", "overlay", "marker_color", NULL, NULL, 0, 0, 0, NULL, 0, NULL, NULL, 0, act_marker},
    CHOICE("Parts behind buildings", "overlay", "marker_covered", marker_covered, k_mc_names, k_mc_vals, act_marker),
    HEAD("Other"),
    BOOL("Kenshi Cam enabled", "general", "enabled", enabled),
};
static const struct { const char *name; const item *it; int n; } k_tabs[] = {
    {"Camera", k_tab_camera, sizeof k_tab_camera / sizeof(item)},
    {"Mouse & build", k_tab_mouse, sizeof k_tab_mouse / sizeof(item)},
    {"Marker", k_tab_marker, sizeof k_tab_marker / sizeof(item)},
};
#define NTABS 3

static void save_num(const item *it) {
    char v[32]; snprintf(v, sizeof v, "%g", *it->f);
    kc_ini_set(it->sect, it->key, v);
}
static void step_num(const item *it, int dir) {
    float shown = it->neg ? -*it->f : *it->f;
    shown = roundf(shown / it->step) * it->step + dir * it->step;
    if (shown < it->lo) shown = it->lo;
    if (shown > it->hi) shown = it->hi;
    shown = roundf(shown * 100) / 100;
    *it->f = it->neg ? -shown : shown;
    save_num(it);
}

// ---------------------------------------------------------------- menu state and input
static int g_tab;
static float g_wx = -1, g_wy = -1;                    // window position (backbuffer px); -1 = centre
static float g_rx, g_ry, g_rw, g_rh;                  // window rect last drawn
static HWND g_hwnd; static float g_sx = 1, g_sy = 1;  // client px -> backbuffer px
static int g_drag; static float g_dx, g_dy;
static float g_mx, g_my; static int g_down, g_pressed, g_was_down;
static int g_active_id = -1; static double g_active_t, g_repeat_t;
static double g_reset_armed;

static void cursor_bb(float *x, float *y) {
    POINT p; GetCursorPos(&p);
    if (g_hwnd) ScreenToClient(g_hwnd, &p);
    *x = p.x * g_sx; *y = p.y * g_sy;
}

int menu_cursor_over(void) {
    if (!g_shared.menu_open || g_state != 1 || g_rw <= 0) return 0;
    if (g_drag || g_active_id >= 0) return 1;
    float x, y; cursor_bb(&x, &y);
    // the window art has a transparent margin; count only the paper
    float k = g_rw / 800.0f;
    return x >= g_rx + 17 * k && x <= g_rx + g_rw - 17 * k && y >= g_ry + 26 * k && y <= g_ry + g_rh - 26 * k;
}

static int hit(float x0, float y0, float x1, float y1) { return g_mx >= x0 && g_mx < x1 && g_my >= y0 && g_my < y1; }

// a button that fires on press, then repeats while held
static int button_fire(int id, int hov) {
    double t = kc_now();
    if (hov && g_pressed) { g_active_id = id; g_active_t = t; g_repeat_t = t + 0.40; return 1; }
    if (g_active_id == id && g_down && hov && t >= g_repeat_t) { g_repeat_t = t + 0.07; return 1; }
    return 0;
}

static const float k_ink[4] = {45 / 255.f, 35 / 255.f, 30 / 255.f, 1}, k_muted[4] = {120 / 255.f, 100 / 255.f, 90 / 255.f, 1},
                   k_red[4] = {150 / 255.f, 40 / 255.f, 35 / 255.f, 1}, k_grey[4] = {150 / 255.f, 140 / 255.f, 130 / 255.f, 1},
                   k_white[4] = {1, 1, 1, 1};

static void btn_img(tex *t, float x, float y, float s, int hov, int on) {
    // the game draws its buttons half see-through so they sink into the paper
    float a = !on ? 0.22f : g_active_id >= 0 && hov && g_down ? 0.95f : hov ? 0.75f : 0.5f;
    float c[4] = {1, 1, 1, a};
    image(t, x, y, x + s, y + s, c);
}

// ---- the Ko-fi button: a red plaque with a gold rim and the red-and-gold star of the game's logo
#define KOFI_URL "https://ko-fi.com/costeer"
static DWORD WINAPI open_url(LPVOID p) { ShellExecuteA(NULL, "open", (const char *)p, NULL, NULL, SW_SHOWNORMAL); return 0; }
static void kofi_button(font *sq, float right, float cy, float s) {
    const char *label = "SUPPORT ME ON KO-FI";
    float cap = 14 * s, ph = 34 * s, sr = 13 * s, padl = 10 * s, padr = 14 * s;
    float tw = caps_w(sq, label, cap), pw = padl + sr * 2 + 8 * s + tw + padr;
    float x0 = right - pw, y0 = cy - ph / 2, x1 = right, y1 = cy + ph / 2;
    int hov = hit(x0, y0, x1, y1), down = hov && g_down && g_active_id == 900;
    if (hov && g_pressed) {
        g_active_id = 900;
        HANDLE th = CreateThread(NULL, 0, open_url, (LPVOID)KOFI_URL, 0, NULL);
        if (th) CloseHandle(th);
        kc_log("menu: opened " KOFI_URL);
    }
    float o = down ? 1.5f * s : 0;   // pressed: the plaque sinks into its shadow
    x0 += o; x1 += o; y0 += o; y1 += o;
    static const float shadow[4] = {0.10f, 0.07f, 0.05f, 0.45f}, gold[4] = {0.87f, 0.66f, 0.18f, 1}, gold_dk[4] = {0.55f, 0.36f, 0.06f, 1},
                       rim[4] = {0.32f, 0.02f, 0.03f, 1}, shine[4] = {1, 1, 1, 0.16f}, cream[4] = {1, 0.93f, 0.72f, 1},
                       txt_sh[4] = {0.22f, 0.02f, 0.02f, 0.85f}, star_red[4] = {0.78f, 0.07f, 0.06f, 1};
    float lift = hov && !down ? 0.06f : 0;
    float red_hi[4] = {0.80f + lift, 0.11f + lift * 0.5f, 0.10f + lift * 0.5f, 1}, red_lo[4] = {0.63f + lift, 0.04f, 0.06f, 1};
    if (!down) rect(x0 + 3 * s, y0 + 3 * s, x1 + 3 * s, y1 + 3 * s, shadow);
    rect(x0, y0, x1, y1, gold_dk);                                   // gold rim with a darker lower edge
    rect(x0, y0, x1, y1 - 1.5f * s, gold);
    rect(x0 + 2 * s, y0 + 2 * s, x1 - 2 * s, y1 - 2 * s, rim);
    float bx0 = x0 + 3 * s, by0 = y0 + 3 * s, bx1 = x1 - 3 * s, by1 = y1 - 3 * s, bm = (by0 + by1) / 2;
    rect(bx0, by0, bx1, bm, red_hi);                                 // bevelled red face
    rect(bx0, bm, bx1, by1, red_lo);
    rect(bx0, by0, bx1, by0 + fmaxf(1, s), shine);
    float scx = x0 + padl + sr, scy = (y0 + y1) / 2;                  // the logo's star: dark edge, gold rim, red face
    star(scx + 1.5f * s, scy + 1.5f * s, sr + 1.5f * s, (sr + 1.5f * s) * 0.42f, txt_sh);
    star(scx, scy, sr, sr * 0.42f, gold);
    star(scx, scy + 0.5f * s, sr * 0.66f, sr * 0.66f * 0.42f, star_red);
    float tx = scx + sr + 8 * s;
    text_caps(sq, label, tx + 1.5f * s, scy + 1.5f * s, cap, -1, txt_sh);
    text_caps(sq, label, tx, scy, cap, -1, hov ? k_white : cream);
}

static void build_menu(void) {
    NV = 0; NB = 0;
    float s = H / 1080.0f;
    float ww = 720 * s, k = ww / 800.0f, rowh = 38 * s;
    int maxrows = 0;
    for (int t = 0; t < NTABS; t++) if (k_tabs[t].n > maxrows) maxrows = k_tabs[t].n;
    float top = 150 * k, wh = top + maxrows * rowh + 128 * k;
    if (g_wx < 0) { g_wx = (W - ww) / 2; g_wy = (H - wh) / 2; }
    // dragging by the title bar
    float bar_y = g_wy + 47 * k, bh = 41 * k;
    float cs = bh * 0.7f, cx = g_wx + 771 * k - 14 * k - cs, cy = bar_y + bh * 0.15f;
    int on_close = hit(cx, cy, cx + cs, cy + cs);
    if (g_pressed && !on_close && hit(g_wx + 23 * k, bar_y, g_wx + 771 * k, bar_y + bh)) { g_drag = 1; g_dx = g_mx - g_wx; g_dy = g_my - g_wy; }
    if (g_drag) {
        if (!g_down) g_drag = 0;
        else { g_wx = g_mx - g_dx; g_wy = g_my - g_dy; }
    }
    if (g_wx < -ww * 0.8f) g_wx = -ww * 0.8f;
    if (g_wx > W - ww * 0.2f) g_wx = W - ww * 0.2f;
    if (g_wy < -47 * k) g_wy = -47 * k;
    if (g_wy > H - 90 * k) g_wy = H - 90 * k;
    // The game's windows land at fractional positions, so the ribbon's edges come out with a
    // soft, half-covered pixel row. Put the ribbon edges half a pixel off the grid to match.
    float x = floorf(g_wx + 28 * k) + 0.5f - 28 * k, y = floorf(g_wy + 47 * k) + 0.5f - 47 * k;
    bar_y = y + 47 * k; cx = x + 771 * k - 14 * k - cs; cy = bar_y + bh * 0.15f;
    g_rx = x; g_ry = y; g_rw = ww; g_rh = wh;

    // window: three slices so the red title bar keeps its proportions
    // with a drop shadow down and to the right like the game's windows (a hard core and a soft rim)
    float t_h = 100 * k, b_h = 100 * k;
    static const float sh_soft[4] = {0.10f, 0.09f, 0.07f, 0.22f}, sh_core[4] = {0.10f, 0.09f, 0.07f, 0.55f};
    for (int pass = 0; pass < 3; pass++) {
        float o = pass == 0 ? 8 * s : pass == 1 ? 6.5f * s : 0;
        const float *c = pass == 0 ? sh_soft : pass == 1 ? sh_core : k_white;
        float sx = x + o, sy = y + o;
        image_rows(&T_win, sx, sy, sx + ww, sy + t_h, 0, 100, c);
        image_rows(&T_win, sx, sy + t_h, sx + ww, sy + wh - b_h, 100, 650, c);
        image_rows(&T_win, sx, sy + wh - b_h, sx + ww, sy + wh, 650, 750, c);
    }

    font *sq = F_square.ok ? &F_square : &F_arial;
    text_caps(sq, "KENSHI CAM SETTINGS", x + 397 * k, bar_y + bh * 0.57f, bh * 0.58f, 0, k_white);
    on_close = hit(cx, cy, cx + cs, cy + cs);
    if (T_close.srv) {   // dark and see-through, as if stamped into the ribbon
        float a = on_close ? (g_down ? 0.95f : 0.8f) : 0.55f;
        float c[4] = {45 / 255.f, 12 / 255.f, 10 / 255.f, a};
        image(&T_close, cx, cy, cx + cs, cy + cs, c);
    }
    else text(&F_arial, "X", cx, cy, cs, k_white);
    if (on_close && g_pressed && !g_drag) { g_shared.menu_open = 0; g_active_id = 999; }

    // tabs, styled like the game's main menu: red capitals, the chosen one white on a dark bar
    font *tf = F_sans.ok ? &F_sans : &F_arial;
    {
        static const float bar[4] = {60 / 255.f, 57 / 255.f, 54 / 255.f, 1}, bar_hov[4] = {60 / 255.f, 57 / 255.f, 54 / 255.f, 0.18f},
                           menu_red[4] = {171 / 255.f, 3 / 255.f, 29 / 255.f, 1};
        static const char *const up[NTABS] = {"CAMERA", "MOUSE & BUILD", "MARKER"};
        float cap = 15 * s, pad = 14 * s, gap = 20 * s, tw[NTABS], total = 0;
        for (int t = 0; t < NTABS; t++) { tw[t] = caps_w(sq, up[t], cap) + 2 * pad; total += tw[t] + (t ? gap : 0); }
        float c1 = x + 397 * k - total / 2 - gap;        // the row of tabs is centred under the title
        float ty0 = y + 97 * k, ty1 = ty0 + 24 * s, tcy = (ty0 + ty1) / 2;
        for (int t = 0; t < NTABS; t++) {
            float c0 = c1 + gap; c1 = c0 + tw[t];
            int hov = hit(c0, ty0, c1, ty1);
            if (hov && g_pressed) g_tab = t;
            if (t == g_tab) rect(c0, ty0, c1, ty1, bar);
            else if (hov) rect(c0, ty0, c1, ty1, bar_hov);
            text_caps(sq, up[t], (c0 + c1) / 2, tcy, cap, 0, t == g_tab ? k_white : menu_red);
        }
    }

    // rows
    float ry = y + top, lx = x + 55 * k, rx = x + 745 * k, bs = 28 * s, fpx = 26 * s;
    const item *items = k_tabs[g_tab].it;
    for (int i = 0; i < k_tabs[g_tab].n; i++, ry += rowh) {
        const item *it = &items[i];
        int id = g_tab * 100 + i;
        if (it->type == IT_HEAD) { text(tf, it->label, lx - 6 * s, ry + 6 * s, fpx, k_red); continue; }
        int on = !it->active || it->active();
        int rowhov = hit(lx, ry, rx, ry + rowh);
        if (rowhov) { static const float hl[4] = {0.45f, 0.30f, 0.20f, 0.08f}; rect(lx, ry + 1 * s, rx + 4 * s, ry + rowh - 1 * s, hl); }
        text(&F_arial, it->label, lx + 8 * s, ry + 6 * s, fpx, on ? k_ink : k_grey);
        float by = ry + (rowh - bs) / 2;
        if (it->type == IT_BOOL) {
            float bx = rx - bs;
            int hov = hit(bx - 4 * s, by - 4 * s, rx + 4 * s, by + bs + 4 * s) || rowhov;
            btn_img(*it->i ? &T_cb_on : &T_cb_off, bx, by, bs, hov, on);
            if (on && hov && g_pressed) { *it->i = !*it->i; kc_ini_set(it->sect, it->key, *it->i ? "1" : "0"); }
        } else if (it->type == IT_NUM || it->type == IT_CHOICE || it->type == IT_COLOR) {
            float vw = it->type == IT_NUM ? 90 * s : 190 * s;
            tex *tm = it->type == IT_NUM ? &T_minus : &T_left, *tp = it->type == IT_NUM ? &T_plus : &T_right;
            float px_ = rx - bs, mx_ = rx - bs - vw - bs;
            int hm = hit(mx_, by, mx_ + bs, by + bs), hp = hit(px_, by, px_ + bs, by + bs);
            // a number at its limit can't go further that way: that button stays faded and dead
            int on_m = on, on_p = on;
            if (it->type == IT_NUM) {
                float shown = it->neg ? -*it->f : *it->f, eps = it->step * 0.01f;
                if (shown <= it->lo + eps) on_m = 0;
                if (shown >= it->hi - eps) on_p = 0;
            }
            btn_img(tm, mx_, by, bs, hm && on_m, on_m); btn_img(tp, px_, by, bs, hp && on_p, on_p);
            int dir = 0;
            if (on_m && button_fire(id * 2, hm)) dir = -1;
            if (on_p && button_fire(id * 2 + 1, hp)) dir = 1;
            char buf[48]; const char *val = buf; float vpx = 28 * s; float swatch = 0;
            if (it->type == IT_NUM) {
                if (dir) step_num(it, dir);
                snprintf(buf, sizeof buf, it->fmt, it->neg ? -*it->f : *it->f);
            } else if (it->type == IT_CHOICE) {
                if (dir) {
                    *it->i = ((*it->i + dir) % it->n + it->n) % it->n;
                    kc_ini_set(it->sect, it->key, it->vals[*it->i]);
                }
                int v = *it->i; if (v < 0 || v >= it->n) v = 0;
                val = it->names[v]; vpx = 26 * s;
            } else {
                int cur = -1;
                for (int c = 0; c < NCOLORS; c++) if (k_colors[c].rgb == g_cfg.marker_color) cur = c;
                if (dir) {
                    cur = cur < 0 ? 0 : ((cur + dir) % NCOLORS + NCOLORS) % NCOLORS;
                    g_cfg.marker_color = k_colors[cur].rgb;
                    snprintf(buf, sizeof buf, "%06x", g_cfg.marker_color);
                    kc_ini_set(it->sect, it->key, buf);
                }
                val = cur < 0 ? "Custom" : k_colors[cur].name; vpx = 26 * s; swatch = 18 * s;
            }
            float tw = text_w(&F_arial, val, vpx) + (swatch ? swatch + 8 * s : 0);
            float vx = mx_ + bs + vw / 2 - tw / 2;
            if (swatch) {
                unsigned c = g_cfg.marker_color;
                float col[4] = {((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, on ? 1.0f : 0.5f};
                float sy0 = ry + (rowh - swatch) / 2;
                rect(vx - 1 * s, sy0 - 1 * s, vx + swatch + 1 * s, sy0 + swatch + 1 * s, k_ink);
                rect(vx, sy0, vx + swatch, sy0 + swatch, col);
                vx += swatch + 8 * s;
            }
            text(&F_arial, val, vx, ry + (rowh - vpx) / 2 + 1 * s, vpx, on ? k_ink : k_grey);
        }
    }

    // footer
    float fy = y + top + maxrows * rowh + 18 * k;
    double t = kc_now();
    int armed = t < g_reset_armed;
    const char *rs = armed ? "Click again to reset everything" : "Reset to defaults";
    float rsw = text_w(&F_arial, rs, fpx);
    int rhov = hit(lx, fy, lx + rsw, fy + fpx * 1.2f);
    text(&F_arial, rs, lx, fy, fpx, k_red);
    if (rhov) rect(lx, fy + fpx * 0.95f, lx + rsw, fy + fpx * 0.95f + fmaxf(1, 1.5f * s), k_red);
    if (rhov && g_pressed) {
        if (armed) { kc_reset_config(); g_reset_armed = 0; }
        else g_reset_armed = t + 3.0;
    }
    kofi_button(sq, rx, fy + fpx * 0.55f, s);
    char hint[96]; const char *kn = "F10";
    for (size_t q = 0; q < sizeof g_keynames / sizeof g_keynames[0]; q++)
        if (g_keynames[q].code == g_cfg.bind[A_MENU][0] && g_cfg.bind[A_MENU][0]) kn = g_keynames[q].name;
    snprintf(hint, sizeof hint, "%s or Esc closes this menu   \xB7   Kenshi Cam v%s", kn, KC_VERSION);
    float hpx = 20 * s;
    text(&F_arial, hint, x + 397 * k - text_w(&F_arial, hint, hpx) / 2, fy + 44 * s, hpx, k_muted);

    // the game draws its own cursor before this overlay, so draw it again on top of the menu
    if (T_cursor.srv && menu_cursor_over()) {
        float cz = 32 * s, hx = 7.0f / 128 * cz, hy = 5.0f / 128 * cz;
        image(&T_cursor, g_mx - hx, g_my - hy, g_mx - hx + cz, g_my - hy + cz, k_white);
    }
}

// Called by the overlay inside its saved render state, with the back buffer bound.
void menu_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx, pD3DCompile compile, float w, float h, HWND hwnd) {
    if (!g_shared.menu_open) { g_drag = 0; g_active_id = -1; g_was_down = 1; return; }
    if (g_state == 0) { D = dev; C = ctx; g_state = menu_init(compile) ? 1 : -1; }
    if (g_state != 1) return;
    W = w; H = h; g_hwnd = hwnd;
    RECT cr;
    if (hwnd && GetClientRect(hwnd, &cr) && cr.right > 0 && cr.bottom > 0) { g_sx = w / cr.right; g_sy = h / cr.bottom; }
    cursor_bb(&g_mx, &g_my);
    HWND fg = GetForegroundWindow();
    int focused = hwnd && (fg == hwnd || fg == GetAncestor(hwnd, GA_ROOT));
    g_down = focused && ((GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) || (g_mbtn[0] & 0x80));
    g_pressed = g_down && !g_was_down;
    g_was_down = g_down;
    if (!g_down) g_active_id = -1;
    // a press that started outside the menu (in the game) is not a menu click
    if (g_pressed && !menu_cursor_over()) g_pressed = 0;
    g_shared.menu_wheel = 0;
    build_menu();
    if (!NV) return;

    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(C, (ID3D11Resource *)g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, V, NV * sizeof(mv));
    ID3D11DeviceContext_Unmap(C, (ID3D11Resource *)g_vb, 0);
    UINT stride = sizeof(mv), off = 0; FLOAT bf[4] = {0};
    ID3D11DeviceContext_OMSetBlendState(C, g_bl, bf, 0xffffffff);
    ID3D11DeviceContext_IASetInputLayout(C, g_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(C, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(C, 0, 1, &g_vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(C, g_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(C, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(C, 0, 1, &g_smp);
    for (int i = 0; i < NB; i++) {
        ID3D11DeviceContext_PSSetShaderResources(C, 0, 1, &B[i].srv);
        ID3D11DeviceContext_Draw(C, B[i].n, B[i].start);
    }
}
