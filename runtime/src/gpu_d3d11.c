/* Host renderer for NV2A Kelvin state: Direct3D 11 backend.
 *
 * - Guest color/zeta surfaces map to host render targets keyed by physical address (scaled by GPU_SCALE).
 * - Vertices arrive decoded (KVertex, 16 x float4) with a triangle/line/point index list.
 * - Fixed-function transform: composite matrix -> screen space -> clip space (perspective-correct).
 * - Register combiners are translated to HLSL per combiner state and cached.
 * - Textures are decoded on the CPU (unswizzle, palette expansion) and cached by address, format and content hash.
 * - gpu_flip() presents a surface in a 4:3 letterbox.
 * All gpu_* calls come from the push-buffer thread.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <stddef.h>
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "kelvin.h"
#include "hdtex.h"
#include "rt_vk.h"
#include "vk_present.h"
#include "mvec.h"
#include "invui.h"
#include "hdmovie.h"
#ifdef _WIN32
#include "vk_up.h"
#endif

static float g_scale = 0; /* GT_SCALE=1..8: host render-target scale over the guest resolution; 0 = from the monitor */
static float g_fsr = 0;   /* GT_FSR=1 Quality, 2 Balanced, 3 Performance: the window has this many times the lines drawn; 0 = off */
static float g_mipbias = 0;
static int g_msaa = 4;    /* GT_MSAA=1/2/4/8: samples per pixel on host render targets */
#define GPU_SCALE g_scale
static float g_comp[16];   /* this draw's composite matrix, camera zoom applied (comp_load) */
static float g_zoom = 1.0f;   /* this frame's zoom: GT_ZOOM / 100 while a level with joined players is on screen, else 1 */
static float g_wide = 1;  /* widescreen: main 640x480 targets are this much wider (GT_WIDESCREEN=0 off, GT_ASPECT=w:h) */
static int g_aniso = 16;  /* GT_ANISO=0/1..16: anisotropic filtering on minifying linear samplers */

static HWND g_hwnd;
static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static IDXGISwapChain *swap;
static ID3D11RenderTargetView *bb_rtv;
static UINT bb_w, bb_h;
static DWORD gpu_tid;
static int gpu_ok;
static uint32_t frame_no;

/* ---------------- window ---------------- */
#ifdef _WIN32   /* Linux: linux/sdl_plat.c (SDL3 window, events on the main thread) */

/* Borderless fullscreen on the window's monitor; F11 or Alt+Enter toggles, GT_FULLSCREEN=1 starts in it. */
static void toggle_fullscreen(HWND h) {
    static WINDOWPLACEMENT saved = {sizeof saved};
    LONG st = GetWindowLongW(h, GWL_STYLE);
    if (st & WS_OVERLAPPEDWINDOW) {
        MONITORINFO mi = {sizeof mi};
        GetWindowPlacement(h, &saved);
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(h, GWL_STYLE, (st & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(h, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(h, &saved);
        SetWindowPos(h, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE: LOG("[gpu] window closed\n"); ExitProcess(0);
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { LOG("[gpu] escape\n"); ExitProcess(0); }
        if (w == VK_F11) { toggle_fullscreen(h); return 0; }
        break;
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN && (l & (1 << 29))) { toggle_fullscreen(h); return 0; }
        break;
    case WM_SYSCHAR: if (w == VK_RETURN) return 0; break;   /* no beep on Alt+Enter */
    default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

/* Window placement: GT_MONITOR=N picks monitor N (EnumDisplayMonitors order, as the launcher lists them).
 * Default: the installed game (no console) opens on the primary monitor and takes focus; console/test runs open
 * on the first non-primary monitor without taking focus, so they stay off the primary desktop. */
typedef struct { int want, idx; RECT pick; int found; } MonPick;
static BOOL CALLBACK mon_enum(HMONITOR m, HDC dc, LPRECT rc, LPARAM lp) {
    MonPick *mp = (MonPick *)lp;
    MONITORINFO mi = {sizeof mi};
    (void)dc; (void)rc;
    GetMonitorInfoW(m, &mi);
    int hit = mp->want >= 0 ? mp->idx == mp->want : !(mi.dwFlags & MONITORINFOF_PRIMARY);
    if (hit && !mp->found) { mp->pick = mi.rcWork; mp->found = 1; }
    mp->idx++;
    return TRUE;
}

typedef struct { HMONITOR pm; int i, found; } PrimFindT;
static BOOL CALLBACK prim_enum(HMONITOR m, HDC dc, LPRECT rc, LPARAM lp) {
    PrimFindT *pf = (PrimFindT *)lp;
    (void)dc; (void)rc;
    if (m == pf->pm && pf->found < 0) pf->found = pf->i;
    pf->i++;
    return TRUE;
}

static DWORD WINAPI window_thread(LPVOID ev) {
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"GauntletRecomp";
    RegisterClassW(&wc);
    const char *me = getenv("GT_MONITOR");
    int dev_run = GetConsoleWindow() != NULL;
    MonPick mp = {me && *me ? atoi(me) : -1, 0, {0}, 0};
    if (mp.want < 0 && !dev_run) {   /* installed: primary monitor */
        PrimFindT pf = {MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY), 0, -1};
        EnumDisplayMonitors(NULL, NULL, prim_enum, (LPARAM)&pf);
        mp.want = pf.found >= 0 ? pf.found : 0;
    }
    EnumDisplayMonitors(NULL, NULL, mon_enum, (LPARAM)&mp);
    /* window: 2/3 of the monitor height, monitor aspect (4:3 with GT_WIDESCREEN=0) */
    int wh = 960, ww = 1280;
    {
        POINT origin = {0, 0};
        HMONITOR hm = mp.found ? MonitorFromRect(&mp.pick, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(hm, &mi);
        int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
        const char *ws = getenv("GT_WIDESCREEN");
        wh = mh * 2 / 3;
        ww = ws && *ws == '0' ? wh * 4 / 3 : (int)((double)wh * mw / mh);
    }
    RECT r = {0, 0, ww, wh};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (mp.found) { x = mp.pick.left + 32; y = mp.pick.top + 32; }
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Gauntlet Dark Legacy (recomp)", WS_OVERLAPPEDWINDOW,
                             x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (dev_run) ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    else { ShowWindow(g_hwnd, SW_SHOW); SetForegroundWindow(g_hwnd); }
    if (getenv("GT_FULLSCREEN") && *getenv("GT_FULLSCREEN") == '1') toggle_fullscreen(g_hwnd);
    SetEvent((HANDLE)ev);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
#endif

/* ---------------- shaders ---------------- */

static ID3DBlob *compile(const char *src, const char *target) {
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(src, strlen(src), NULL, NULL, NULL, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        LOG("[gpu] shader compile failed (%s):\n%s\n---\n%s\n", target, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?", src);
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static const char *vs_src =
    "cbuffer V : register(b0) { float4 M[4]; float4 vp; float4 zs; float4 T[16]; float4 ten; };\n"
    "struct VI { float4 a0:A0; float4 a3:A3; float4 a4:A4; float4 a5:A5; float4 a9:A9; float4 a10:A10; float4 a11:A11; float4 a12:A12; };\n"
    "struct VO { float4 pos:SV_Position; float4 d:COLOR0; float4 s:COLOR1; float4 t0:TEXCOORD0; float4 t1:TEXCOORD1;\n"
    "            float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; float fog:FOG; };\n"
    "float4 tm(int s, float4 t) { return ten[s] > 0 ? float4(dot(T[s*4+0],t), dot(T[s*4+1],t), dot(T[s*4+2],t), dot(T[s*4+3],t)) : t; }\n"
    "VO main(VI i) {\n"
    "  float4 p = i.a0;\n"
    "  float4 c = float4(dot(M[0], p), dot(M[1], p), dot(M[2], p), dot(M[3], p));\n"
    "  VO o;\n"
    "  float sx = c.x + vp.x * c.w, sy = c.y + vp.y * c.w;\n"
    "  o.pos = float4((sx * vp.z - c.w) * zs.y, c.w - sy * vp.w, c.z * zs.x, c.w);\n"
    "  o.d = i.a3; o.s = i.a4;\n"
    "  o.t0 = tm(0, i.a9); o.t1 = tm(1, i.a10); o.t2 = tm(2, i.a11); o.t3 = tm(3, i.a12);\n"
    "  o.fog = 1;\n"
    "  return o;\n"
    "}\n";

static const char *blit_vs_src =
    "struct VO { float4 pos:SV_Position; float2 uv:TEXCOORD0; };\n"
    "VO main(uint id : SV_VertexID) { VO o; float2 t = float2((id << 1) & 2, id & 2);\n"
    "  o.uv = t; o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
/* Present pass with optional post-processing (pp: x sharpen 0..1, y FXAA on, z CRT on, w source lines).
 * FXAA: a small FXAA 3.11-style edge blend. Sharpen: contrast-adaptive (CAS-like), strength x. CRT: scanlines on the
 * game's 480 lines, a faint RGB mask and a soft vignette. */
/* Brightness, contrast, colour and mood (GT_BRIGHT, GT_CONTRAST, GT_COLOR: -50 to 50; GT_MOOD 1 warm, 2 cold, 3 gothic, 4 vivid). cc: all 0 = untouched. */
#define GRADE_SRC \
    "float3 grade(float3 c) { if (!any(cc)) return c;\n" \
    "  c = pow(max(c, 0), exp2(-cc.x * 1.2)); float g = dot(c, float3(0.299, 0.587, 0.114));\n" \
    "  float sat = 1 + cc.z * (cc.z > 0 ? 1.6 : 2), con = 1 + cc.y; float3 sh = 1, hi = 1; float m = cc.w;\n" \
    "  if (m == 1) { hi = float3(1.06, 1.0, 0.88); sh = float3(1.04, 0.99, 0.92); sat *= 1.06; }\n" \
    "  if (m == 2) { hi = float3(0.93, 1.0, 1.08); sh = float3(0.86, 0.98, 1.14); sat *= 0.92; }\n" \
    "  if (m == 3) { hi = float3(1.04, 1.0, 0.94); sh = float3(0.84, 0.98, 1.06); sat *= 0.68; con *= 1.14; }\n" \
    "  if (m == 4) { sat *= 1.28; con *= 1.06; }\n" \
    "  c = lerp(g.xxx, c, sat) * lerp(sh, hi, smoothstep(0, 0.6, g));\n" \
    "  c = saturate(c); if (con != 1) { float3 k = 2 * c - 1; c = con > 1 ? lerp(c, c * c * (3 - 2 * c), min((con - 1) * 1.6, 1)) : 0.5 + 0.5 * k * con; }\n" \
    "  return saturate(c); }\n"
static const char *blit_ps_src =
    "Texture2D tx : register(t0); SamplerState sm : register(s0);\n"
    "cbuffer P : register(b0) { float4 pp; float4 cc; };\n" GRADE_SRC
    "float L(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
    "float3 S(float2 uv) { return tx.SampleLevel(sm, uv, 0).rgb; }\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "  uint W, H; tx.GetDimensions(W, H); float2 t = 1.0 / float2(W, H);\n"
    "  float3 c = S(uv);\n"
    "  if (pp.y > 0 || pp.x > 0) {\n"
    "    float3 n = S(uv + float2(0, -t.y)), s = S(uv + float2(0, t.y)), e = S(uv + float2(t.x, 0)), w = S(uv - float2(t.x, 0));\n"
    "    if (pp.y > 0) {\n"
    "      float lc = L(c), ln = L(n), ls = L(s), le = L(e), lw = L(w);\n"
    "      float mn = min(lc, min(min(ln, ls), min(le, lw))), mx = max(lc, max(max(ln, ls), max(le, lw)));\n"
    "      if (mx - mn > max(0.0312, mx * 0.125)) {\n"
    "        float a = L(S(uv - t)), b = L(S(uv + float2(t.x, -t.y))), d = L(S(uv + float2(-t.x, t.y))), f = L(S(uv + t));\n"
    "        float2 dir = float2(-((a + b) - (d + f)), (a + d) - (b + f));\n"
    "        float red = max((a + b + d + f) * 0.03125, 1.0 / 128);\n"
    "        dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + red), -8, 8) * t;\n"
    "        float3 r1 = 0.5 * (S(uv - dir / 6) + S(uv + dir / 6));\n"
    "        float3 r2 = r1 * 0.5 + 0.25 * (S(uv - dir * 0.5) + S(uv + dir * 0.5));\n"
    "        float l2 = L(r2); c = (l2 < mn || l2 > mx) ? r1 : r2;\n"
    "      }\n"
    "    }\n"
    "    if (pp.x > 0) {\n"
    "      float3 mn3 = min(c, min(min(n, s), min(e, w))), mx3 = max(c, max(max(n, s), max(e, w)));\n"
    "      float3 amp = sqrt(saturate(min(mn3, 1 - mx3) / max(mx3, 1e-4)));\n"
    "      float3 wt = -amp * lerp(0.125, 0.2, pp.x);\n"
    "      c = saturate((c + (n + s + e + w) * wt) / (1 + 4 * wt));\n"
    "    }\n"
    "  }\n"
    "  if (pp.z > 0) {\n"
    "    float sl = sin(uv.y * pp.w * 3.14159265); sl = 0.62 + 0.38 * sl * sl;\n"
    "    uint m = (uint)pos.x % 3; float3 mask = float3(m == 0 ? 1.0 : 0.9, m == 1 ? 1.0 : 0.9, m == 2 ? 1.0 : 0.9);\n"
    "    float2 v = uv * (1 - uv); float vig = saturate(pow(v.x * v.y * 16, 0.15));\n"
    "    c = saturate(c * sl * mask * vig * 1.22);\n"
    "  }\n"
    "  return float4(grade(c), 1); }\n";
/* FSR 1 (AMD FidelityFX Super Resolution 1.0, MIT, see ffx/LICENSE.txt; written again here for pixel shaders): EASU makes the
 * picture larger along its edges, RCAS sharpens it. EASU draws into fsr_big (window size), the last pass into the window. */
static const char *easu_ps_src =
    "Texture2D tx : register(t0); SamplerState sm : register(s0);\n"          /* no static variables: vkd3d (Linux, Android) loses them */
    "float Y(float3 c) { return c.g + 0.5 * (c.r + c.b); }\n"
    "float E(float a, float b, float c, float d) { float m = max(abs(c - b), abs(b - a)); float e = saturate(abs(d) / max(m, 1e-5)); return e * e; }\n"
    "float3 S(float w, float a, float b, float c, float d, float e) {\n"        /* a above, b left, c here, d right, e below: direction, length */
    "  return float3(d - b, e - a, E(b, c, d, d - b) + E(a, c, e, e - a)) * w; }\n"
    "float4 tap(float2 o, float3 c, float2 dir, float2 l2, float lob) { float2 v = float2(dot(o, dir), dot(o, float2(-dir.y, dir.x))) * l2;\n"
    "  float d = min(dot(v, v), 1 / lob), b = 0.4 * d - 1, a = lob * d - 1; b = 1.5625 * b * b - 0.5625; a = a * a * b; return float4(c * a, a); }\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "  uint W, H; tx.GetDimensions(W, H); float2 t = 1.0 / float2(W, H), q = uv * float2(W, H) - 0.5, f0 = floor(q), p = q - f0;\n"
    "#define T(x, y) tx.SampleLevel(sm, (f0 + float2(x, y) + 0.5) * t, 0).rgb\n"
    "  float3 b = T(0, -1), c = T(1, -1), e = T(-1, 0), f = T(0, 0), g = T(1, 0), h = T(2, 0);\n"
    "  float3 i = T(-1, 1), j = T(0, 1), k = T(1, 1), l = T(2, 1), n = T(0, 2), o = T(1, 2);\n"
    "  float fY = Y(f), gY = Y(g), jY = Y(j), kY = Y(k);\n"
    "  float3 s = S((1 - p.x) * (1 - p.y), Y(b), Y(e), fY, gY, jY) + S(p.x * (1 - p.y), Y(c), fY, gY, Y(h), kY)\n"
    "           + S((1 - p.x) * p.y, fY, Y(i), jY, kY, Y(n)) + S(p.x * p.y, gY, jY, kY, Y(l), Y(o));\n"
    "  float d2 = dot(s.xy, s.xy); float2 dir = d2 < 1.0 / 32768 ? float2(1, 0) : s.xy / sqrt(max(d2, 1e-9));\n"
    "  float len = s.z * 0.5; len *= len; float st = 1 / max(abs(dir.x), abs(dir.y));\n"
    "  float2 l2 = float2(1 + (st - 1) * len, 1 - 0.5 * len); float lob = 0.5 - 0.29 * len;\n"
    "#define A(x, y, c) tap(float2(x, y) - p, c, dir, l2, lob)\n"
    "  float4 a = A(0, -1, b) + A(1, -1, c) + A(-1, 0, e) + A(0, 0, f) + A(1, 0, g) + A(2, 0, h)\n"
    "           + A(-1, 1, i) + A(0, 1, j) + A(1, 1, k) + A(2, 1, l) + A(0, 2, n) + A(1, 2, o);\n"
    "  return float4(clamp(a.rgb / a.a, min(min(f, g), min(j, k)), max(max(f, g), max(j, k))), 1); }\n";
/* The last pass reads fsr_big pixel for pixel. Sharpening: 0.6 with the setting off, 1 at its highest. Then the CRT look. */
static const char *rcas_ps_src =
    "Texture2D tx : register(t0); SamplerState sm : register(s0); cbuffer P : register(b0) { float4 pp; float4 cc; };\n" GRADE_SRC
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "  uint W, H; tx.GetDimensions(W, H); float2 t = 1.0 / float2(W, H);\n"
    "#define T(x, y) tx.SampleLevel(sm, (pos.xy + float2(x, y)) * t, 0).rgb\n"
    "  float3 b = T(0, -1), d = T(-1, 0), e = T(0, 0), f = T(1, 0), h = T(0, 1);\n"
    "  float3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));\n"
    "  float3 lo = -mn / max(4 * mx, 1e-5), hi = (1 - mx) / min(4 * mn - 4, -1e-5), w3 = max(lo, hi);\n"
    "  float w = max(-0.1875, min(max(w3.r, max(w3.g, w3.b)), 0)) * lerp(0.6, 1, pp.x);\n"
    "  float3 c = saturate((w * (b + d + f + h) + e) / (4 * w + 1));\n"
    "  if (pp.z > 0) {\n"
    "    float sl = sin(uv.y * pp.w * 3.14159265); sl = 0.62 + 0.38 * sl * sl;\n"
    "    uint m = (uint)pos.x % 3; float3 mask = float3(m == 0 ? 1.0 : 0.9, m == 1 ? 1.0 : 0.9, m == 2 ? 1.0 : 0.9);\n"
    "    float2 v = uv * (1 - uv); float vig = saturate(pow(v.x * v.y * 16, 0.15));\n"
    "    c = saturate(c * sl * mask * vig * 1.22);\n"
    "  }\n"
    "  return float4(grade(c), 1); }\n";
static ID3D11Buffer *post_cb;
static float post_pp[8];   /* GT_SHARPEN=0..100, GT_FXAA=1, GT_CRT=1; then the picture settings (grade) */
static float env_pct(const char *name, float lim) {
    const char *e = getenv(name); float v = e ? (float)atof(e) / 100 : 0;
    return v < -lim ? -lim : v > lim ? lim : v;
}
static void post_read(void) {
    const char *e;
    post_pp[0] = (e = getenv("GT_SHARPEN")) ? (float)atoi(e) / 100.f : 0.f;
    if (post_pp[0] > 1) post_pp[0] = 1;
    post_pp[1] = (e = getenv("GT_FXAA")) && *e == '1';
    post_pp[2] = (e = getenv("GT_CRT")) && *e == '1';
    post_pp[3] = 480;
    post_pp[4] = env_pct("GT_BRIGHT", 0.5f); post_pp[5] = env_pct("GT_CONTRAST", 0.5f); post_pp[6] = env_pct("GT_COLOR", 0.5f);
    int m = (e = getenv("GT_MOOD")) ? atoi(e) : 0;
    post_pp[7] = m > 0 && m < 5 ? (float)m : 0;
}

static ID3D11VertexShader *vs, *blit_vs;
static ID3D11PixelShader *blit_ps;
static ID3D11InputLayout *layout;
static ID3D11Buffer *vs_cb, *ps_cb, *vbuf;   /* vbuf: vertices and indices of the game's draws, one ring */
static ID3D11SamplerState *blit_sampler;
#define VBUF_SIZE (20u << 20)
static UINT vbuf_pos = VBUF_SIZE;

typedef struct { float M[16]; float vp[4]; float zs[4]; float T[64]; float ten[4]; } VSConst;
typedef struct { float C0[8][4]; float C1[8][4]; float fogc[4]; float at[4]; float tsz[4][4]; float rea[4]; float fog[4]; } PSConst;

/* The busiest scenes have over 9000 draws a frame, nearly all with the state of the draw before them. draw_impl keeps
 * what it set last (dc) and sets only what changed. Every other change of the context's state has to bump dc_gen:
 * the macros below do it for this file; code outside it runs from the flip or from a draw hook, which bump it too. */
static uint32_t dc_gen = 1;
static struct {
    uint32_t gen;
    int topo, vc_ok, pc_ok;
    ID3D11PixelShader *ps; ID3D11ShaderResourceView *srv[4]; ID3D11SamplerState *smp[4];
    void *bs, *ds, *rs; uint32_t blend_color; UINT sref;
    ID3D11RenderTargetView *rt[3]; ID3D11DepthStencilView *dsv; int vw, vh;
    VSConst vc; PSConst pc;      /* contents of vs_cb / ps_cb (valid with vc_ok / pc_ok, whatever gen says) */
} dc;
static void dc_check(void) {     /* somebody else changed the state: forget everything that is bound */
    if (dc.gen == dc_gen) return;
    memset(&dc, 0, offsetof(__typeof__(dc), vc_ok));
    memset(&dc.ps, 0, offsetof(__typeof__(dc), vc) - offsetof(__typeof__(dc), ps));
    dc.gen = dc_gen; dc.topo = -1;
}
#define DC_RAW(f, ...) ((ctx)->lpVtbl->f((ctx), __VA_ARGS__))   /* a state call that does not bump dc_gen */
#undef ID3D11DeviceContext_ClearState
#define ID3D11DeviceContext_ClearState(c) (dc_gen++, (c)->lpVtbl->ClearState(c))
#undef ID3D11DeviceContext_IASetIndexBuffer
#define ID3D11DeviceContext_IASetIndexBuffer(c, ...) (dc_gen++, (c)->lpVtbl->IASetIndexBuffer((c), __VA_ARGS__))
#undef ID3D11DeviceContext_IASetInputLayout
#define ID3D11DeviceContext_IASetInputLayout(c, ...) (dc_gen++, (c)->lpVtbl->IASetInputLayout((c), __VA_ARGS__))
#undef ID3D11DeviceContext_IASetPrimitiveTopology
#define ID3D11DeviceContext_IASetPrimitiveTopology(c, ...) (dc_gen++, (c)->lpVtbl->IASetPrimitiveTopology((c), __VA_ARGS__))
#undef ID3D11DeviceContext_IASetVertexBuffers
#define ID3D11DeviceContext_IASetVertexBuffers(c, ...) (dc_gen++, (c)->lpVtbl->IASetVertexBuffers((c), __VA_ARGS__))
#undef ID3D11DeviceContext_OMSetBlendState
#define ID3D11DeviceContext_OMSetBlendState(c, ...) (dc_gen++, (c)->lpVtbl->OMSetBlendState((c), __VA_ARGS__))
#undef ID3D11DeviceContext_OMSetDepthStencilState
#define ID3D11DeviceContext_OMSetDepthStencilState(c, ...) (dc_gen++, (c)->lpVtbl->OMSetDepthStencilState((c), __VA_ARGS__))
#undef ID3D11DeviceContext_OMSetRenderTargets
#define ID3D11DeviceContext_OMSetRenderTargets(c, ...) (dc_gen++, (c)->lpVtbl->OMSetRenderTargets((c), __VA_ARGS__))
#undef ID3D11DeviceContext_PSSetConstantBuffers
#define ID3D11DeviceContext_PSSetConstantBuffers(c, ...) (dc_gen++, (c)->lpVtbl->PSSetConstantBuffers((c), __VA_ARGS__))
#undef ID3D11DeviceContext_PSSetSamplers
#define ID3D11DeviceContext_PSSetSamplers(c, ...) (dc_gen++, (c)->lpVtbl->PSSetSamplers((c), __VA_ARGS__))
#undef ID3D11DeviceContext_PSSetShader
#define ID3D11DeviceContext_PSSetShader(c, ...) (dc_gen++, (c)->lpVtbl->PSSetShader((c), __VA_ARGS__))
#undef ID3D11DeviceContext_PSSetShaderResources
#define ID3D11DeviceContext_PSSetShaderResources(c, ...) (dc_gen++, (c)->lpVtbl->PSSetShaderResources((c), __VA_ARGS__))
#undef ID3D11DeviceContext_RSSetState
#define ID3D11DeviceContext_RSSetState(c, ...) (dc_gen++, (c)->lpVtbl->RSSetState((c), __VA_ARGS__))
#undef ID3D11DeviceContext_RSSetViewports
#define ID3D11DeviceContext_RSSetViewports(c, ...) (dc_gen++, (c)->lpVtbl->RSSetViewports((c), __VA_ARGS__))
#undef ID3D11DeviceContext_VSSetConstantBuffers
#define ID3D11DeviceContext_VSSetConstantBuffers(c, ...) (dc_gen++, (c)->lpVtbl->VSSetConstantBuffers((c), __VA_ARGS__))
#undef ID3D11DeviceContext_VSSetShader
#define ID3D11DeviceContext_VSSetShader(c, ...) (dc_gen++, (c)->lpVtbl->VSSetShader((c), __VA_ARGS__))

/* ---------------- surfaces ---------------- */

typedef struct {
    uint32_t addr; int w, h;
    ID3D11Texture2D *tex; ID3D11RenderTargetView *rtv; ID3D11ShaderResourceView *srv;
    ID3D11Texture2D *ms;   /* multisampled color (rtv points here when g_msaa > 1); resolved into tex on read */
    int dirty;
    float k;               /* horizontal widening (g_wide for the main 640x480 targets, else 1) */
    int hw, hh;            /* host size */
    uint32_t last_frame;
} Surface;
typedef struct { uint32_t addr; int w, h; ID3D11Texture2D *tex; ID3D11DepthStencilView *dsv; ID3D11ShaderResourceView *srv; } ZSurface;
static Surface rts[16]; static int n_rts;
static ZSurface zss[8]; static int n_zss;

static void surface_resolve(Surface *s) {
    if (s->ms && s->dirty) {
        ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource *)s->tex, 0, (ID3D11Resource *)s->ms, 0,
                                               DXGI_FORMAT_B8G8R8A8_UNORM);
        s->dirty = 0;
    }
}

static Surface *find_rt(uint32_t addr) {
    for (int i = 0; i < n_rts; i++) if (rts[i].addr == addr) return &rts[i];
    return NULL;
}

static float wide_k(int w, int h) { return w == 640 && h == 480 ? g_wide : 1.0f; }
static int host_w(int w, int h) { return (int)(w * GPU_SCALE * wide_k(w, h) + 0.5f) & ~1; }
static int host_px(float v) { return (int)(v * GPU_SCALE + 0.5f); }

static Surface *get_rt(uint32_t addr, int w, int h) {
    Surface *s = find_rt(addr);
    if (s && s->w == w && s->h == h) return s;
    if (!s) {
        if (n_rts == 16) { /* recycle the oldest */
            int o = 0;
            for (int i = 1; i < n_rts; i++) if (rts[i].last_frame < rts[o].last_frame) o = i;
            s = &rts[o];
        } else s = &rts[n_rts++];
    }
    if (s->tex) { ID3D11Texture2D_Release(s->tex); ID3D11RenderTargetView_Release(s->rtv); ID3D11ShaderResourceView_Release(s->srv); }
    if (s->ms) { ID3D11Texture2D_Release(s->ms); s->ms = NULL; }
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = host_w(w, h); d.Height = host_px((float)h); d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->tex);
    if (g_msaa > 1) {
        d.SampleDesc.Count = g_msaa; d.BindFlags = D3D11_BIND_RENDER_TARGET;
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->ms);
    }
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)(s->ms ? s->ms : s->tex), NULL, &s->rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)s->tex, NULL, &s->srv);
    float black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, s->rtv, black);
    s->addr = addr; s->w = w; s->h = h; s->dirty = 1;
    s->k = wide_k(w, h); s->hw = host_w(w, h); s->hh = host_px((float)h);
    LOG("[gpu] render target %08X %dx%d\n", addr, w, h);
    return s;
}

static void zs_make(ZSurface *z, int hw, int hh) {
    if (z->tex) { ID3D11Texture2D_Release(z->tex); ID3D11DepthStencilView_Release(z->dsv); if (z->srv) ID3D11ShaderResourceView_Release(z->srv); z->srv = NULL; }
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = hw; d.Height = hh; d.MipLevels = 1; d.ArraySize = 1;
    /* typeless so the scene effects (fx_apply) can read the depth */
    d.Format = DXGI_FORMAT_R24G8_TYPELESS; d.SampleDesc.Count = g_msaa; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &d, NULL, &z->tex);
    D3D11_DEPTH_STENCIL_VIEW_DESC dd = {0};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = g_msaa > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)z->tex, &dd, &z->dsv);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
    sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    sd.ViewDimension = g_msaa > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    if (g_msaa <= 1) sd.Texture2D.MipLevels = 1;
    z->srv = NULL;
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)z->tex, &sd, &z->srv);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, z->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
}

static ZSurface *get_zs(uint32_t addr, int w, int h) {
    for (int i = 0; i < n_zss; i++) if (zss[i].addr == addr && zss[i].w == w && zss[i].h == h) return &zss[i];
    ZSurface *z = NULL;
    for (int i = 0; i < n_zss; i++) if (zss[i].addr == addr) z = &zss[i];
    if (!z) z = n_zss < 8 ? &zss[n_zss++] : &zss[0];
    zs_make(z, host_w(w, h), host_px((float)h));
    z->addr = addr; z->w = w; z->h = h;
    LOG("[gpu] depth surface %08X %dx%d\n", addr, w, h);
    return z;
}

static Surface *cur_rt;
static ZSurface *cur_zs;

static void surface_size(int *w, int *h) {
    uint32_t ch = KREG(K_CLIP_H), cv = KREG(K_CLIP_V);
    *w = (int)((ch & 0xFFFF) + (ch >> 16));
    *h = (int)((cv & 0xFFFF) + (cv >> 16));
    if (*w <= 0 || *w > 4096) *w = 640;
    if (*h <= 0 || *h > 4096) *h = 480;
}

/* FSR 3 upscaling (GT_FSR=4 to 7, see up_start): while it is on, the 3D scene goes to lo / lz instead of full / fz. */
static struct {
    int want, on, done, persp, flat, had;     /* this frame: 3D draws, 2D draws; had: the last frame began with a 3D scene */
    float ratio, jx, jy, clear[4], clear_z; uint32_t n, last;
    Surface lo, *full; ZSurface lz, *fz; LARGE_INTEGER t;
    ID3D11RenderTargetView *react;            /* how much of a pixel is see-through: no motion vector fits it, so old frames count less there */
} g_up;

static ID3D11RenderTargetView *fx_mat_rtv(Surface *s);
/* The scene's shift of this frame in guest pixels. Only the vertex shader gets it: everything that reads the viewport
 * offset itself (motion vectors, effects, rays) sees the scene unshifted. */
static void up_shift(float o[2]) {
    o[0] = g_up.on ? g_up.jx * g_up.lo.w * g_up.lo.k / g_up.lo.hw : 0;
    o[1] = g_up.on ? g_up.jy * g_up.lo.h / g_up.lo.hh : 0;
}
static void bind_targets(void) {
    int w, h;
    surface_size(&w, &h);
    uint32_t caddr = (nv2a_dma_base(KREG(K_DMA_COLOR)) + KREG(K_COLOR_OFFSET)) & 0x03FFFFFF;
    cur_rt = get_rt(caddr, w, h);
    cur_rt->last_frame = frame_no;
    cur_rt->dirty = 1;
    uint32_t zfmt = (KREG(K_SURF_FORMAT) >> 4) & 0xF;
    cur_zs = NULL;
    if (zfmt) {
        uint32_t zaddr = (nv2a_dma_base(KREG(K_DMA_ZETA)) + KREG(K_ZETA_OFFSET)) & 0x03FFFFFF;
        cur_zs = get_zs(zaddr, w, h);
    }
    if (g_up.on && cur_rt == g_up.full) { cur_rt = &g_up.lo; cur_rt->dirty = 1; if (cur_zs) cur_zs = &g_up.lz; }
    ID3D11RenderTargetView *rt2[3] = {cur_rt->rtv, fx_mat_rtv(cur_rt), cur_rt == &g_up.lo ? g_up.react : NULL};
    ID3D11DepthStencilView *dsv = cur_zs ? cur_zs->dsv : NULL;
    if (dc.gen == dc_gen && dc.rt[0] == rt2[0] && dc.rt[1] == rt2[1] && dc.rt[2] == rt2[2] && dc.dsv == dsv && dc.vw == cur_rt->hw && dc.vh == cur_rt->hh) return;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, rt2[2] ? 3 : rt2[1] ? 2 : 1, rt2, dsv);   /* also unbinds textures that are targets now */
    D3D11_VIEWPORT vp = {0, 0, (float)cur_rt->hw, (float)cur_rt->hh, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    dc_check();
    dc.rt[0] = rt2[0]; dc.rt[1] = rt2[1]; dc.rt[2] = rt2[2]; dc.dsv = dsv; dc.vw = cur_rt->hw; dc.vh = cur_rt->hh;
}

/* ---------------- scene effects (GT_FX=1): ambient occlusion and bloom on the 3D scene ----------------
 * The game sends positions and one composite matrix (object -> screen pixels * w, z-buffer units * w), no normals
 * and no lights. From that matrix the camera is recovered per frame: focal lengths and centre in guest pixels
 * (row x = fx * Vx + bx * Vz, row y likewise, Vz = the w row) and the depth mapping (row z = A * Vz, so
 * zbuffer = zs * (A + B / w)). With those, every pixel's view-space position comes back from the depth buffer and
 * normals from its neighbours. The pass runs once per frame, when the first 2D draw follows the 3D draws (so
 * menus, text and the HUD stay untouched), or at the flip.
 * GT_FXAO / GT_FXBLOOM = strength in percent (default 100), GT_FXLOG=1 logs the camera and the draw order. */
static const char *fx_ps_src =
    "Texture2D tx : register(t0); Texture2D t2 : register(t2); Texture2D t3 : register(t3); Texture2D t4 : register(t4); Texture2D<uint4> rq : register(t5); SamplerState sm : register(s0);\n"
    "#ifdef MS\n"
    "Texture2DMS<float, MS> dz : register(t1);\n"
    "float D(int2 p) { return dz.Load(p, 0); }\n"
    "#else\n"
    "Texture2D<float> dz : register(t1);\n"
    "float D(int2 p) { return dz.Load(int3(p, 0)); }\n"
    "#endif\n"
    "cbuffer F : register(b0) { float4 cam; float4 zp; float4 sz; float4 par; float4 dir; };\n"
    "cbuffer L : register(b1) { float4 lp[32]; float4 lc[32]; float4 ln; };\n"
    "float Wd(int2 p) { float d = D(clamp(p, int2(0, 0), int2(sz.zw) - 1)); return d >= 0.99999 ? 1e9 : zp.y / (d - zp.x); }\n"
    "float3 P(int2 p) { float w = Wd(p); float2 uv = (p + 0.5) / sz.zw;\n"
    "  float sx = ((uv.x * 2 - 1) * zp.z + 1) * sz.x * 0.5, sy = uv.y * sz.y;\n"
    "  return float3((sx - cam.z) / cam.x, (sy - cam.w) / cam.y, 1) * w; }\n"
    "float3 N(int2 p, float3 c) {\n"
    "  float3 l = P(p - int2(1, 0)), r = P(p + int2(1, 0)), u = P(p - int2(0, 1)), d = P(p + int2(0, 1));\n"
    "  float3 dx = abs(l.z - c.z) < abs(r.z - c.z) ? c - l : r - c, dy = abs(u.z - c.z) < abs(d.z - c.z) ? c - u : d - c;\n"
    "  float3 n = normalize(cross(dy, dx)); return dot(n, c) > 0 ? -n : n; }\n"
    /* height for the bump: the material buffer averaged over 2x2 (the light pass runs at half size; single texels
     * of an HD texture alias into stripes) */
    "float H(int2 p, int2 e) { return (t2.Load(int3(p, 0)).r + t2.Load(int3(min(p + int2(1, 0), e), 0)).r +\n"
    "  t2.Load(int3(min(p + int2(0, 1), e), 0)).r + t2.Load(int3(min(p + int2(1, 1), e), 0)).r) * 0.25; }\n"
    "Texture2D t6 : register(t6); cbuffer G : register(b2) { float4 wx; float4 wy; float4 wz; float4 fd; float4 fs; float4 ft; float4 bu; float4 bv; };\n"
    "float Hs(float3 p) { p = frac(p * 0.1031); p += dot(p, p.zyx + 31.32); return frac((p.x + p.y) * p.z); }\n"
    "float Ns(float3 x) { float3 i = floor(x), f = frac(x); f = f * f * (3 - 2 * f); float2 o = float2(0, 1);\n"
    "  return lerp(lerp(lerp(Hs(i), Hs(i + o.yxx), f.x), lerp(Hs(i + o.xyx), Hs(i + o.yyx), f.x), f.y),\n"
    "              lerp(lerp(Hs(i + o.xxy), Hs(i + o.yxy), f.x), lerp(Hs(i + o.xyy), Hs(i + o.yyy), f.x), f.y), f.z); }\n"
    /* does q see the point at q + e? Six looks at the depth picture on the way */
    "float See(float3 q, float3 e, float end, float jit) { [loop] for (int k = 0; k < 6; k++) { float3 o = q + e * (end * (k + 0.3 + 0.7 * jit) / 6); if (o.z < 0.5) break;\n"
    "    float2 g = float2(o.x / o.z * cam.x + cam.z, o.y / o.z * cam.y + cam.w), u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "    if (u.x < 0 || u.y < 0 || u.x > 1 || u.y > 1) break; float dz = o.z - Wd(int2(u * sz.zw)); if (dz > 0.012 * o.z + 0.3 && dz < 9) return 0.0; } return 1.0; }\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "#if PASS == 6\n"                                    /* normal + view depth for the ray tracing (rt_vk.c) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); return c.z > 1e8 ? float4(0, 0, -1, 1e9) : float4(N(p, c), c.z);\n"
    "#elif PASS == 0\n"                                  /* ambient occlusion (par.w = depth pixels per output pixel) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); if (c.z > 1e8) return 1;\n"
    "  if (ln.w > 0.5) return rq.Load(int3(pos.xy, 0)).z / 255.0;\n"   /* ray-traced */
    "  float3 n = N(p, c);\n"
    "  float R = zp.w, fpx = cam.x * sz.z / (sz.x * zp.z), rp = clamp(R * fpx / c.z, 3, 120);\n"
    "  float a0 = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715)))) * 6.2831853, occ = 0;\n"
    "  for (int i = 0; i < 16; i++) {\n"
    "    float t = (i + 0.5) / 16, a = a0 + i * 2.3999632;\n"
    "    float3 q = P(p + int2(float2(cos(a), sin(a)) * rp * t)) - c;\n"
    "    float d2 = dot(q, q);\n"
    "    occ += max(0, dot(n, q) * rsqrt(d2 + 1e-6) - 0.15) * saturate(1 - d2 / (R * R));\n"
    "  }\n"
    "  return 1 - saturate(occ / 16 * dir.w);\n"
    "#elif PASS == 1\n"                                  /* depth-aware blur of the occlusion */
    "  int2 p = int2(pos.xy); float w0 = Wd(int2(pos.xy * par.w)), ws = 0; float4 s = 0;\n"
    "  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {\n"
    "    float w = Wd(int2((pos.xy + float2(x, y)) * par.w)), k = saturate(1 - abs(w - w0) / (0.03 * w0 + 0.05));\n"
    "    s += tx.Load(int3(p + int2(x, y), 0)) * k; ws += k; }\n"
    "  return s / max(ws, 1e-4);\n"
    "#elif PASS == 2\n"                                  /* bright parts, quarter size */
    "  float2 t = 1 / sz.zw; float3 c = 0;\n"
    "  for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) c += tx.SampleLevel(sm, uv + (float2(x, y) * 2 - 1) * t, 0).rgb;\n"
    "  c *= 0.25; float m = max(c.r, max(c.g, c.b));\n"
    "  return float4(c * smoothstep(par.z, par.z + 0.3, m), 1);\n"
    "#elif PASS == 3\n"                                  /* gaussian, dir = one texel step */
    "  float3 c = 0; float ws = 0;\n"
    "  for (int i = -7; i <= 7; i++) { float w = exp(-i * i / 24.0); c += tx.SampleLevel(sm, uv + dir.xy * i * 1.5, 0).rgb * w; ws += w; }\n"
    "  return float4(c / ws, 1);\n"
    "#elif PASS == 5\n"                                  /* point lights (view space: xyz + radius, colour) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); if (c.z > 1e8) return 0;\n"
    "  float3 n = N(p, c), s = 0; float jit = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715))));\n"
    "  float3 nb = n, vd = -normalize(c); float gl = 0;\n"
    "  if (dir.z == 5) return float4(t2.Load(int3(p, 0)).rg, 0, 1);\n"
    "  if (dir.z == 6) { uint a = ln.w > 0.5 ? rq.Load(int3(pos.xy, 0)).w : 0; return float4(a == 3, a == 1, a == 2 || a == 4, 1); }\n"
    "  if (dir.z == 7) { uint3 q = ln.w > 0.5 ? rq.Load(int3(pos.xy, 0)).xyz : 0; float m = 1; [loop] for (int j = 0; j < (int)ln.y; j++)\n"
    "    if (length(lp[j].xyz - c) < lp[j].w) m = min(m, ((j < 8 ? q.x : q.y) >> ((uint)(j & 7) * 4) & 15) / 15.0); return float4(m, m, q.z / 255.0, 1); }\n"
    "  if (dir.x != 0 || dir.y != 0) {\n"
    "    int2 e = int2(sz.zw) - 1; float2 m0 = t2.Load(int3(p, 0)).rg;\n"
    "    float3 px = P(p + int2(2, 0)) - c, py = P(p + int2(0, 2)) - c;\n"
    "    if (m0.g > 0.5 && abs(px.z) + abs(py.z) < 0.05 * c.z) {\n"
    "      float h0 = H(p, e), hx = H(min(p + int2(2, 0), e), e) - h0, hy = H(min(p + int2(0, 2), e), e) - h0;\n"
    "      float3 r1 = cross(py, n), r2 = cross(n, px); float det = dot(px, r1);\n"
    "      nb = normalize(abs(det) * n - dir.x * sign(det) * (hx * r1 + hy * r2));\n"
    "      gl = m0.r * m0.r * dir.y;\n"
    "    }\n"
    "  }\n"
    "  uint2 vis = ln.w > 0.5 ? rq.Load(int3(pos.xy, 0)).xy : 0;\n"
    "  [loop] for (int i = 0; i < (int)ln.x; i++) {\n"
    "    float3 d = lp[i].xyz - c; float d2 = dot(d, d), a = saturate(1 - d2 / (lp[i].w * lp[i].w));\n"
    "    float3 ld = d * rsqrt(d2 + 1e-4); float nl = saturate(dot(nb, ld)) * 0.8 + 0.2, sh = 1;\n"
    "    nl += pow(saturate(dot(nb, normalize(ld + vd))), 28) * gl * 2.5;\n"
    "    if (ln.w > 0.5) { if (i < (int)ln.y) sh = lerp(1 - ln.z, 1, ((i < 8 ? vis.x : vis.y) >> ((uint)(i & 7) * 4) & 15) / 15.0); }\n"
    "    else if (i < (int)ln.y && a > 0.004) {\n"
    "      float dl = sqrt(d2), len = min(dl * 0.96, 48.0); float3 rd = d / dl, o = c + n * 0.35;\n"
    "      [loop] for (int k = 0; k < 14; k++) {\n"
    "        float3 q = o + rd * (len * (k + jit) / 14);\n"
    "        float2 g = float2(q.x / q.z * cam.x + cam.z, q.y / q.z * cam.y + cam.w);\n"
    "        float2 u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "        if (u.x < 0 || u.y < 0 || u.x > 1 || u.y > 1) break;\n"
    "        float dz = q.z - Wd(int2(u * sz.zw));\n"
    "        if (dz > 0.012 * q.z + 0.3 && dz < 7) { sh = 1 - ln.z; break; }\n"
    "      }\n"
    "    }\n"
    "    s += lc[i].rgb * (a * a * nl * sh);\n"
    "  }\n"
    "  return float4(s, 1);\n"
    /* [loop]: vkd3d on Linux unrolls every loop without it, three inside each other never end */
    "#elif PASS == 7\n"                                  /* haze, ground mist, beams: what the air between here and the surface adds (rgb) and lets through (a) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); float jit = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715))));\n"
    "  float far = min(length(c), ft.y), tr = 1; float3 rd = normalize(c), amb = t2.SampleLevel(sm, uv, 0).rgb, s = 0;\n"
    "  amb = lerp(dot(amb, float3(0.299, 0.587, 0.114)).xxx, amb, 0.75) * ft.w + float3(0.030, 0.034, 0.042) * ft.w;\n"   /* the air takes the colour of the place */
    "  [loop] for (int i = 0; i < 24; i++) {\n"                /* steps get shorter toward the surface, where the mist lies */
    "    float a0 = 1 - (float)i / 24, a1 = 1 - (float)(i + 1) / 24, am = 1 - (i + jit) / 24;\n"
    "    float dt = far * (a0 * a0 - a1 * a1); float3 q = rd * (far * (1 - am * am)), w = float3(dot(wx.xyz, q) + wx.w, dot(wy.xyz, q) + wy.w, dot(wz.xyz, q) + wz.w);\n"
    "    float h = w.y - fd.z, d = fd.x, m = fd.y * exp(-max(h, 0) / fd.w - max(-h - 2, 0) / 4) * saturate((90 - length(q)) / 50);\n"
    "    if (m > 0.0005) d += m * saturate(Ns(w * float3(0.11, 0.2, 0.11) + float3(ft.x, 0, ft.x * 0.6)) * 1.5 + Ns(w * float3(0.31, 0.4, 0.31) - float3(ft.x * 1.7, 0, 0)) * 0.7 - 0.55);\n"
    "    float3 l = amb;\n"
    "    [loop] for (int j = 0; j < min((int)ln.x, 12); j++) {\n"
    "      float3 e = lp[j].xyz - q; float g = saturate(1 - dot(e, e) / (lp[j].w * lp[j].w)); g *= g;\n"
    "      if (g > 0.02) l += lc[j].rgb * (g * g * ft.z * (j < 4 ? See(q, e, 0.9, jit) : 1)); }\n"
    "    d *= saturate((ft.y - length(q)) / 60);\n"             /* painted skies keep their colours */
    "    if (fs.w > 0) { float2 k = float2(dot(w, bu.xyz), dot(w, bv.xyz)); float b = smoothstep(0.58, 0.82, Ns(float3(k * float2(0.2, 0.3), 3.7)));\n"
    "      b *= saturate(h * 0.5 + 1) * saturate((ft.y - length(q)) / 60); if (b > 0) s += float3(1, 0.92, 0.78) * (tr * dt * b * fs.w * See(q, fs.xyz * 14, 1, jit)); }\n"
    "    float a = exp(-d * dt); s += l * (tr * (1 - a)); tr *= a; }\n"
    "  float o = 1 - tr, o2 = 0.6 * (1 - exp(-o / 0.6)); return float4(s * (o > 1e-4 ? o2 / o : 1), 1 - o2);\n"     /* never more than about half covered: the fight must stay readable */
    "#else\n"                                            /* scene * occlusion * (1 + lights) + bloom */
    "  int2 p = int2(pos.xy); float3 c = tx.Load(int3(p, 0)).rgb;\n"
    "  float ao = lerp(1, t2.SampleLevel(sm, uv, 0).r * (ln.w > 0.5 ? 1.5 : 1), par.x);\n"   /* ray traced: 1.5 = full scale (sunlit parts go above 1) */
    "  float3 b = t3.SampleLevel(sm, uv, 0).rgb;\n"
    "  float bm = max(b.r, max(b.g, b.b)); if (bm > 1e-4) b *= 0.4 * (1 - exp(-bm / 0.4)) / bm;\n"   /* a halo, never a white-out (boss lightning) */
    "  float3 lt = t4.SampleLevel(sm, uv, 0).rgb * dir.x; float lm = max(lt.r, max(lt.g, lt.b)); if (lm > 1.5) lt *= (1.5 + (lm - 1.5) / (1 + (lm - 1.5) * 0.6)) / lm;\n"
    "  if (dir.z >= 4) return float4(lt, 1);\n"
    "  if (dir.z == 1) return float4(ao, ao, ao, 1);\n"            /* GT_FXVIEW: 1 occlusion, 2 normals, 3 depth bands, 4 light, 5 material,
                                                                 * 6 ray alignment (green = same surface, red = missing from the ray scene), 7 ray shadows + occlusion */
    "  if (dir.z == 2) { float3 q = P(p); return q.z > 1e8 ? float4(0, 0, 0, 1) : float4(N(p, q) * 0.5 + 0.5, 1); }\n"
    "  if (dir.z == 3) { float w = Wd(p); return w > 1e8 ? float4(0, 0, 0, 1) : float4(frac(w / zp.w), frac(w / (zp.w * 10)), frac(w / (zp.w * 100)), 1); }\n"
    /* the light a pixel gets is soft-capped by its headroom: luminance goes toward 0.92, never past it, so bright
     * ice and snow (albedo ~0.85, lit x4) keep their texture instead of turning white (yeti realm: 22% of the
     * frame above 240 with the plain sum, 0.6% without effects) */
    "  float3 bs = c * ao, ad = bs * lt + lt * 0.03; float lb = dot(bs, float3(0.299, 0.587, 0.114)), la = dot(ad, float3(0.299, 0.587, 0.114));\n"
    "  float hr = max(0.92 - lb, 0); if (la > 1e-4) ad *= hr > 1e-4 ? hr * (1 - exp(-la / hr)) / la : 0;\n"
    "  float4 fg = float4(0, 0, 0, 1);\n"
    "  if (dir.w > 0) { float w0 = Wd(p), ws = 0; uint2 fz; t6.GetDimensions(fz.x, fz.y); float2 q = uv * fz - 0.5, f = frac(q); int2 b0 = int2(floor(q)); fg = 0;\n"
    "    for (int k = 0; k < 4; k++) { int2 o = int2(k & 1, k >> 1), t = clamp(b0 + o, 0, int2(fz) - 1); float2 l = lerp(1 - f, f, o);\n"   /* enlarged along the depth edges */
    "      float g = (l.x * l.y + 0.001) / (0.02 + abs(Wd(int2((t + 0.5) * dir.w)) - w0) / w0); fg += t6.Load(int3(t, 0)) * g; ws += g; }\n"
    "    fg /= ws; if (dir.z == -1) return float4(fg.rgb, 1); }\n"
    "  return float4((bs + ad) * fg.a + fg.rgb + b * par.y, 1);\n"
    "#endif\n"
    "}\n";

static ID3D11Buffer *make_buffer(UINT size, UINT bind);
typedef struct { ID3D11Texture2D *tex; ID3D11RenderTargetView *rtv; ID3D11ShaderResourceView *srv; } FxTex;
static struct {
    int on, log, ready, failed, env, view, aw, ah;
    float ao, bloom, rad, gain, wmin, wmax;
    int late_n, add_n;
    int persp, ortho, applied, best_nv, have_cam;
    float cam[4], zA, zB;
    Surface *scene; ZSurface *zs;
    char order[160]; int order_n, last_kind, run;
    ID3D11PixelShader *ps[8];
    int lit, fog;                      /* lit: GT_FX is on (occlusion, lights, bloom). fog: GT_FOG=1 light, 2 strong; works without lit too */
    float haze, mist, beams, base, fog_t;  /* percent / 100 (GT_FOGHAZE, GT_FOGMIST, GT_FOGBEAMS); height of the players' floor; drift */
    int late_fog;                      /* this frame's fog is bound for the draws that follow */
    FxTex f0, f1, a0, a1; ID3D11Buffer *fcb; ID3D11ShaderResourceView *t6;
    ID3D11Buffer *cb, *lcb;
    float light, lmax;                 /* GT_FXLIGHT percent, GT_FXLMAX = biggest emitter in world units */
    struct { float p[3], e, c[3], ext; } lights[96], prev[32];   /* 64 emitters of this frame + 32 fading ones */
    int nl, nprev;
    ID3D11ShaderResourceView *t4, *t5;
    /* ray tracing (rt_vk.c): GT_FX=2. GT_RTLIGHTS (1..16), GT_RTRAYS per
     * light, GT_RTAO rays per pixel, GT_RTAORAD world units */
    int rt, rt_lights, rt_rays, rt_ao; float rt_rad;
    float sun, sun_reach;   /* GT_RTSUN percent (darkness of the level light's shadows), GT_RTSUNREACH world units */
    float M[16], vpo[2];    /* composite matrix and viewport offset of the camera draw */
    ID3D11SamplerState *smp;
    int w, h;
    FxTex ao0, ao1, col, b0, b1, lt, lt1;
    /* material buffer: every opaque draw writes the brightness of its texture here (second render target); the
     * light pass reads it as a height field (bump) and as gloss. GT_FXBUMP = percent (0 = off, negative = inverted) */
    ID3D11Texture2D *mat_ms, *mat; ID3D11RenderTargetView *mat_rtv; ID3D11ShaderResourceView *mat_srv;
    int mat_w, mat_h; float bump, spec;
    float shadow;                      /* GT_FXSHADOW percent: screen-space ray-marched shadows of the 8 strongest lights */
} g_fx;

static ID3D11RenderTargetView *fx_mat_rtv(Surface *s) {
    if (!g_fx.lit || g_fx.bump == 0 || s->w != 640 || s->h != 480) return NULL;
    if (g_up.want && s != &g_up.lo && (g_up.had || g_up.done)) return NULL;      /* the scene is drawn small: no full-size one */
    if (g_fx.mat_w != s->hw || g_fx.mat_h != s->hh) {
        if (g_fx.mat_rtv) { ID3D11RenderTargetView_Release(g_fx.mat_rtv); ID3D11ShaderResourceView_Release(g_fx.mat_srv); ID3D11Texture2D_Release(g_fx.mat); }
        if (g_fx.mat_ms) { ID3D11Texture2D_Release(g_fx.mat_ms); g_fx.mat_ms = NULL; }
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = s->hw; d.Height = s->hh; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8_UNORM; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_fx.mat);
        if (g_msaa > 1) { d.SampleDesc.Count = g_msaa; d.BindFlags = D3D11_BIND_RENDER_TARGET; ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_fx.mat_ms); }
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)(g_fx.mat_ms ? g_fx.mat_ms : g_fx.mat), NULL, &g_fx.mat_rtv);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_fx.mat, NULL, &g_fx.mat_srv);
        g_fx.mat_w = s->hw; g_fx.mat_h = s->hh;
    }
    return g_fx.mat_rtv;
}

static void fx_tex(FxTex *t, int w, int h, DXGI_FORMAT f) {
    if (t->tex) { ID3D11Texture2D_Release(t->tex); ID3D11RenderTargetView_Release(t->rtv); ID3D11ShaderResourceView_Release(t->srv); }
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &d, NULL, &t->tex);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)t->tex, NULL, &t->rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t->tex, NULL, &t->srv);
}

static int fx_init(void) {
    if (g_fx.ready || g_fx.failed) return g_fx.ready;
    for (int i = 0; i < 8; i++) {
        size_t n = strlen(fx_ps_src) + 256;
        char *src = (char *)malloc(n);
        char ms[24] = "";
        if (g_msaa > 1) snprintf(ms, sizeof ms, "#define MS %d\n", g_msaa);   /* sample count of the depth surface */
        snprintf(src, n, "#define PASS %d\n%s%s", i, ms, fx_ps_src);
        ID3DBlob *b = compile(src, "ps_4_0");
        free(src);
        if (!b || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_fx.ps[i]))) {
            LOG("[fx] shader %d failed: effects off\n", i);
            g_fx.failed = 1;
            return 0;
        }
        ID3D10Blob_Release(b);
    }
    g_fx.cb = make_buffer(80, D3D11_BIND_CONSTANT_BUFFER);
    g_fx.lcb = make_buffer(1040, D3D11_BIND_CONSTANT_BUFFER);
    g_fx.fcb = make_buffer(128, D3D11_BIND_CONSTANT_BUFFER);
    D3D11_SAMPLER_DESC sd = {0};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ID3D11Device_CreateSamplerState(dev, &sd, &g_fx.smp);
    g_fx.ready = 1;
    LOG("[fx] scene effects on (ao %.0f%%, bloom %.0f%%)\n", g_fx.ao * 100, g_fx.bloom * 100);
    return 1;
}

static void fx_pass(int pass, FxTex *dst, ID3D11RenderTargetView *rtv, int w, int h, ID3D11ShaderResourceView *t0,
                    ID3D11ShaderResourceView *t1, ID3D11ShaderResourceView *t2, ID3D11ShaderResourceView *t3, const float *c) {
    ID3D11ShaderResourceView *none[7] = {0}, *srvs[7] = {t0, t1, t2, t3, g_fx.t4, g_fx.t5, g_fx.t6};
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, c, 80);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.cb, 0);
    }
    if (dst) rtv = dst->rtv;
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_PSSetShader(ctx, g_fx.ps[pass], NULL, 0);
    ID3D11Buffer *cbs[3] = {g_fx.cb, g_fx.lcb, g_fx.fcb};
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 3, cbs);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 7, srvs);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &g_fx.smp);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 7, none);
}

/* Lights. The game has none: torches, fires, crystals and spells are additive sprites over vertex-coloured
 * geometry. Every additive 3D draw before the effects pass is taken as an emitter: position = the centre of its
 * vertices in view space, colour = the mean colour of its texture * the vertex colour, energy = colour brightness *
 * its size squared. Emitters closer than 9 units merge (a flame is several sprites); the 32 strongest light the
 * scene per pixel (pass 5). Energy is smoothed against last frame's nearest light so particle flames do not strobe.
 * In the composite the light is compressed above 1.5 (limit 3.2): an effect on the floor must not bleach it.
 * GT_FXLIGHT = strength in percent (default 100, 0 = off). */
static void fx_light_draw(const KVertex *v, uint32_t nv, const float *mean) {
    if (!g_fx.on || g_fx.light <= 0 || g_fx.applied || !g_fx.have_cam || !nv) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return;
    if (!(KREG(K_BLEND_EN) & 1) || KREG(K_BLEND_DFACTOR) != 1 || !(KREG(K_DEPTH_TEST_EN) & 1)) return;
    float M[16];
    memcpy(M, g_comp, sizeof M);
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] < 1e-12f) return;
    float ox = kf(K_VIEWPORT_OFFSET) - g_fx.cam[2], oy = kf(K_VIEWPORT_OFFSET + 4) - g_fx.cam[3];
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, col[3] = {0, 0, 0};
    uint32_t step = nv > 48 ? nv / 48 : 1, n = 0;
    for (uint32_t i = 0; i < nv; i += step, n++) {
        const float *q = v[i].a[0];
        float w = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15];
        float P[3] = { (M[0] * q[0] + M[1] * q[1] + M[2] * q[2] + M[3] + ox * w) / g_fx.cam[0],
                       (M[4] * q[0] + M[5] * q[1] + M[6] * q[2] + M[7] + oy * w) / g_fx.cam[1], w };
        for (int k = 0; k < 3; k++) { if (P[k] < lo[k]) lo[k] = P[k]; if (P[k] > hi[k]) hi[k] = P[k]; col[k] += v[i].a[3][k] * v[i].a[3][3]; }
    }
    if (lo[2] < 1.0f) return;                              /* behind or through the camera */
    float ext = sqrtf((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2]));
    if (ext < 0.2f || ext > g_fx.lmax) return;            /* big additive shapes are decals and light shafts, not lamps */
    float c[3], lum = 0;
    for (int k = 0; k < 3; k++) { c[k] = col[k] / n * 2 * (mean ? mean[k] : 0.3f); lum += c[k]; }
    if (lum < 0.02f) return;
    float e = lum * lum * ext * ext, pos[3] = { (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2 };
    int best = -1; float bd = 81.0f;
    for (int i = 0; i < g_fx.nl; i++) {
        float dx = g_fx.lights[i].p[0] - pos[0], dy = g_fx.lights[i].p[1] - pos[1], dz = g_fx.lights[i].p[2] - pos[2];
        float d = dx * dx + dy * dy + dz * dz;
        if (d < bd) { bd = d; best = i; }
    }
    if (best < 0) {
        if (g_fx.nl == 64) return;
        best = g_fx.nl++;
        memset(&g_fx.lights[best], 0, sizeof g_fx.lights[best]);
    }
    float e0 = g_fx.lights[best].e, t = e / (e0 + e);
    for (int k = 0; k < 3; k++) {
        g_fx.lights[best].p[k] += (pos[k] - g_fx.lights[best].p[k]) * t;
        g_fx.lights[best].c[k] = (g_fx.lights[best].c[k] * e0 + c[k] / lum * e) / (e0 + e);   /* hue, energy-weighted */
    }
    g_fx.lights[best].e = e0 + e;
    if (ext > g_fx.lights[best].ext) g_fx.lights[best].ext = ext;
}

/* Hand the triangles of a solid 3D draw to the ray tracer. Left out: glows (additive), decals and everything else
 * that writes no depth. mask = the solid parts of a see-through texture (fences, leaves), NULL = all solid;
 * tw, th = size to divide the coordinates by (1 for normalized ones). */
static void fx_rt_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, const uint32_t *mask, int tw, int th) {
    if (!g_fx.on || !g_fx.rt || g_fx.applied || topo != KTOPO_TRIS) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || !cur_zs) return;
    if (!(KREG(K_DEPTH_TEST_EN) & 1) || !(KREG(K_DEPTH_MASK) & 1) || !(KREG(K_COLOR_MASK) & 0x010101)) return;
    if ((KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1) return;
    float M[16];
    memcpy(M, g_comp, sizeof M);
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] < 1e-12f) return;
    if (!rt_vk_available(dev, ctx)) { g_fx.rt = 0; return; }
    if (!(KREG(K_ALPHA_TEST_EN) & 1) && !(KREG(K_BLEND_EN) & 1)) mask = NULL;      /* drawn solid, whatever its alpha */
    RtCut c = { mask, v[0].a[9] };
    c.T[0] = 1.0f / tw; c.T[5] = 1.0f / th;
    if (KREG(K_TEXMAT_EN) & 1)
        for (int i = 0; i < 4; i++) { c.T[i] = kf(K_TEXTURE_MATRIX + i * 4) / tw; c.T[4 + i] = kf(K_TEXTURE_MATRIX + 16 + i * 4) / th; }
    c.wrap = ((KREG(K_TEX_ADDRESS(0)) & 0xF) >= 3) | ((KREG(K_TEX_ADDRESS(0)) >> 8 & 0xF) >= 3) << 1;
    rt_vk_add(M, kf(K_VIEWPORT_OFFSET), kf(K_VIEWPORT_OFFSET + 4), v[0].a[0], sizeof *v, nv, idx, ni, mask ? &c : NULL);
}

static float stain_f32(uint32_t a);
/* A world direction -> the view space of the game's vertices (see gore_draw_stains) -> ours, through the camera draw's matrix. */
static void fx_dir(const float d[3], float s[3]) {
    static const float sg[3] = { 1, 1, -1 };
    float R[3], q[3];
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) R[k] = sg[i] * stain_f32(0xBEB5E4u + i * 16 + k * 4);
        q[i] = R[0] * d[0] + R[1] * d[1] + R[2] * d[2];
    }
    const float *M = g_fx.M;
    float X = M[0] * q[0] + M[1] * q[1] + M[2] * q[2], Y = M[4] * q[0] + M[5] * q[1] + M[6] * q[2], w = M[12] * q[0] + M[13] * q[1] + M[14] * q[2];
    s[0] = (X + (g_fx.vpo[0] - g_fx.cam[2]) * w) / g_fx.cam[0]; s[1] = (Y + (g_fx.vpo[1] - g_fx.cam[3]) * w) / g_fx.cam[1]; s[2] = w;
}

/* The level's own directional light (InitLighting 56500: level data at [13563C], +F0 the way the light travels, +108
 * strength) as a view-space direction toward it, sun[3] = darkness of its shadows. Kept between 35 and 50 degrees above
 * the ground: lower ones stretch the shadows over everything, and the stored one (1 6 -2, 70 degrees: the same in the hub and the 7 worlds checked) hides
 * them under the feet. */
static void fx_sun(float sun[4]) {
    uint32_t lv = RD32(0x13563C);
    memset(sun, 0, 16);
    if (g_fx.sun <= 0 || lv < 0x10000 || lv > RAM_SIZE - 0x200) return;
    float d[3];
    for (int i = 0; i < 3; i++) d[i] = -stain_f32(lv + 0xF0 + i * 4);
    float h = sqrtf(d[0] * d[0] + d[2] * d[2]), len = sqrtf(h * h + d[1] * d[1]);
    static uint32_t seen;
    if (seen != lv) {
        seen = lv;
        LOG("[fx] level light: toward %.2f %.2f %.2f, strength %.2f, colour %.2f %.2f %.2f, ambient %.2f\n", d[0], d[1], d[2], stain_f32(lv + 0x108),
            stain_f32(lv + 0xFC), stain_f32(lv + 0x100), stain_f32(lv + 0x104), stain_f32(lv + 0xEC));
    }
    if (!(len > 1e-3f && len < 1e3f)) { d[0] = 0.4f; d[1] = 1; d[2] = 0.3f; h = 0.5f; }
    if (d[1] < h * 0.7f) d[1] = h * 0.7f;
    if (d[1] > h * 1.2f) d[1] = h * 1.2f;
    float s[3];
    fx_dir(d, s);
    len = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    if (!(len > 1e-6f)) return;
    for (int i = 0; i < 3; i++) sun[i] = s[i] / len;
    sun[3] = g_fx.sun > 1 ? 1 : g_fx.sun;
}

/* Trace this frame's rays: 1 = the result is in g_fx.t5. c = the constants of fx_pass. */
static int fx_rt_trace(ZSurface *z, const float *c, const float lp[32][4], int n) {
    g_fx.t5 = NULL;
    if (!g_fx.rt) return 0;
    ID3D11RenderTargetView *g = rt_vk_gbuf(g_fx.aw, g_fx.ah);
    if (!g) return 0;
    fx_pass(6, NULL, g, g_fx.aw, g_fx.ah, NULL, z->srv, NULL, NULL, c);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    RtParams p;
    memset(&p, 0, sizeof p);
    memcpy(p.cam, c, 16); memcpy(p.sz, c + 8, 16);
    p.step = c[15]; p.k = c[6];
    p.nlights = n < g_fx.rt_lights ? n : g_fx.rt_lights; p.rays = g_fx.rt_rays;
    p.check = g_fx.view == 6;
    p.ao_rad = g_fx.rt_rad; p.ao_rays = g_fx.ao > 0 ? g_fx.rt_ao : 0;
    for (int i = 0; i < p.nlights; i++) {
        float e = g_fx.lights[i].ext, r = e * 0.3f;
        memcpy(p.lp[i], lp[i], 16);
        p.ls[i][0] = r < 0.4f ? 0.4f : r > 3 ? 3 : r;
        p.ls[i][1] = 1 + e * 0.6f;               /* a flame sits in its brazier: the bowl must not block it */
    }
    fx_sun(p.sun); p.sun_reach = g_fx.sun_reach;
    g_fx.t5 = rt_vk_trace(&p);
    return g_fx.t5 != NULL;
}

/* The frame's lights -> the 32 strongest, smoothed, into the constant buffer (and to the ray tracer). */
static void fx_lights_upload(ZSurface *z, const float *c20) {
    struct { float lp[32][4], lc[32][4], ln[4]; } L;
    memset(&L, 0, sizeof L);
    int n = 0;
    if (g_fx.light > 0) {
        for (int i = 0; i < g_fx.nl - 1; i++)                 /* strongest first (64 at most) */
            for (int j = i + 1; j < g_fx.nl; j++)
                if (g_fx.lights[j].e > g_fx.lights[i].e) { __typeof__(g_fx.lights[0]) t = g_fx.lights[i]; g_fx.lights[i] = g_fx.lights[j]; g_fx.lights[j] = t; }
        /* Steady in time: each light takes a quarter step from its light of the last frame (nearest within 12 units,
         * each old light claimed once). A light with no old light fades in, an old light with no new light stays as
         * a fading ghost, so a flame whose sprites regroup, or an effect that ends, does not pop. When most lights
         * have no partner the camera cut to another view (positions are in view space): then nothing is smoothed. */
        int np = g_fx.nprev, used[32] = {0}, match[96], hits = 0;
        for (int i = 0; i < g_fx.nl; i++) {
            float bd = 144.0f;
            match[i] = -1;
            for (int j = 0; j < np; j++) {
                if (used[j]) continue;
                float dx = g_fx.prev[j].p[0] - g_fx.lights[i].p[0], dy = g_fx.prev[j].p[1] - g_fx.lights[i].p[1], dz = g_fx.prev[j].p[2] - g_fx.lights[i].p[2];
                float d = dx * dx + dy * dy + dz * dz;
                if (d < bd) { bd = d; match[i] = j; }
            }
            if (match[i] >= 0) { used[match[i]] = 1; hits++; }
        }
        int small = g_fx.nl < np ? g_fx.nl : np, cut = np == 0 || (np + g_fx.nl >= 4 && hits * 2 < small) || (small == 0 && np + g_fx.nl >= 3);
        if (!cut) {
            int n0 = g_fx.nl;
            for (int i = 0; i < n0; i++) {
                int j = match[i];
                if (j < 0) { g_fx.lights[i].e *= 0.25f; continue; }
                g_fx.lights[i].e = g_fx.prev[j].e + (g_fx.lights[i].e - g_fx.prev[j].e) * 0.25f;
                for (int c = 0; c < 3; c++) {
                    g_fx.lights[i].p[c] = g_fx.prev[j].p[c] + (g_fx.lights[i].p[c] - g_fx.prev[j].p[c]) * 0.6f;
                    g_fx.lights[i].c[c] = g_fx.prev[j].c[c] + (g_fx.lights[i].c[c] - g_fx.prev[j].c[c]) * 0.25f;
                }
            }
            for (int j = 0; j < np && g_fx.nl < 96; j++)
                if (!used[j] && g_fx.prev[j].e > 0.5f) {
                    g_fx.lights[g_fx.nl] = g_fx.prev[j];
                    g_fx.lights[g_fx.nl++].e *= 0.75f;
                }
        }
        if (g_fx.log) {                                      /* GT_FXLOG=1: every frame whose light set changed */
            static float last_sum; float sum = 0;
            for (int i = 0; i < g_fx.nl; i++) sum += g_fx.lights[i].e;
            if ((np || g_fx.nl) && (cut || hits != np || fabsf(sum - last_sum) > 0.1f * last_sum))
                LOG("[fx] f%u lights: %d old, %d now with ghosts, %d matched%s, energy %.0f -> %.0f\n", frame_no, np, g_fx.nl, hits,
                    cut ? ", CUT" : "", last_sum, sum);
            last_sum = sum;
        }
        for (int i = 0; i < g_fx.nl - 1; i++)                 /* strongest first again, after the smoothing */
            for (int j = i + 1; j < g_fx.nl; j++)
                if (g_fx.lights[j].e > g_fx.lights[i].e) { __typeof__(g_fx.lights[0]) t = g_fx.lights[i]; g_fx.lights[i] = g_fx.lights[j]; g_fx.lights[j] = t; }
        n = g_fx.nl < 32 ? g_fx.nl : 32;
        for (int i = 0; i < n; i++) {
            float e = g_fx.lights[i].e;
            float r = 10.0f * powf(e, 0.25f), k = 0.35f * powf(e, 0.25f);
            if (r < 12) r = 12; if (r > 110) r = 110;
            if (k > 1.6f) k = 1.6f;
            for (int c = 0; c < 3; c++) { L.lp[i][c] = g_fx.lights[i].p[c]; L.lc[i][c] = g_fx.lights[i].c[c] * 3 * k; }
            L.lp[i][3] = r;
        }
        if (g_fx.log && frame_no % 300 == 149)
            for (int i = 0; i < n; i++)
                LOG("[fx] light %d: view %.1f %.1f %.1f radius %.1f colour %.2f %.2f %.2f energy %.1f size %.1f\n", i, L.lp[i][0], L.lp[i][1],
                    L.lp[i][2], L.lp[i][3], L.lc[i][0], L.lc[i][1], L.lc[i][2], g_fx.lights[i].e, g_fx.lights[i].ext);
        memcpy(g_fx.prev, g_fx.lights, sizeof g_fx.prev);
        g_fx.nprev = n;
    }
    L.ln[0] = (float)n; L.ln[1] = g_fx.shadow > 0 ? 8.0f : 0.0f; L.ln[2] = g_fx.shadow > 1 ? 1.0f : g_fx.shadow;
    if (fx_rt_trace(z, c20, L.lp, g_fx.shadow > 0 ? n : 0)) { L.ln[3] = 1; if (L.ln[1] > 0) L.ln[1] = (float)g_fx.rt_lights; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.lcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &L, sizeof L);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.lcb, 0);
    }
}

/* Fog (GT_FOG): the air lights up where torches, crystals and spells are, and lies as mist on the floor the players stand on.
 * Its colour is the scene's own, blurred very wide. Runs at half the size of the light pass. Result in g_fx.t6. */
int hud_players_floor(float *y);
static void fx_fog(Surface *s, ZSurface *z, ID3D11ShaderResourceView *color, const float *c20) {
    float c[20], T[3][3], y;
    memcpy(c, c20, sizeof c);
    int w = g_fx.aw / 2, h = g_fx.ah / 2, fw = s->hw / 16, fh = s->hh / 16;
    if (!g_fx.a0.tex) {
        fx_tex(&g_fx.a0, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT); fx_tex(&g_fx.a1, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
        fx_tex(&g_fx.f0, fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT); fx_tex(&g_fx.f1, fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    c[14] = -1;                                           /* all of the picture, not only what is bright */
    fx_pass(2, &g_fx.b1, NULL, s->hw / 4, s->hh / 4, color, NULL, NULL, NULL, c);
    c[10] = (float)(s->hw / 4); c[11] = (float)(s->hh / 4);
    fx_pass(2, &g_fx.f0, NULL, fw, fh, g_fx.b1.srv, NULL, NULL, NULL, c);
    c[16] = 1.0f / fw; c[17] = 0;
    fx_pass(3, &g_fx.f1, NULL, fw, fh, g_fx.f0.srv, NULL, NULL, NULL, c);
    c[16] = 0; c[17] = 1.0f / fh;
    fx_pass(3, &g_fx.f0, NULL, fw, fh, g_fx.f1.srv, NULL, NULL, NULL, c);

    struct { float wx[4], wy[4], wz[4], fd[4], fs[4], ft[4], bu[4], bv[4]; } G;
    memset(&G, 0, sizeof G);
    float *row[3] = { G.wx, G.wy, G.wz };
    for (int i = 0; i < 3; i++) {
        float e[3] = { i == 0, i == 1, i == 2 };
        fx_dir(e, T[i]);
        float l2 = T[i][0] * T[i][0] + T[i][1] * T[i][1] + T[i][2] * T[i][2];
        for (int k = 0; k < 3; k++) row[i][k] = l2 > 1e-9f ? T[i][k] / l2 : 0;
        row[i][3] = stain_f32(0xBEB614u + i * 4);
        if (g_fx.log && frame_no % 300 == 149) LOG("[fog] axis %d view %.3f %.3f %.3f length %.3f eye %.1f\n", i, T[i][0], T[i][1], T[i][2], sqrtf(l2), row[i][3]);
    }
    int floor = hud_players_floor(&y);
    if (floor) g_fx.base = fabsf(y - g_fx.base) > 25 ? y : g_fx.base + (y - g_fx.base) * 0.03f;     /* stairs: the mist follows slowly */
    if (g_fx.log && frame_no % 300 == 149) LOG("[fog] floor %d at %.2f, mist from %.2f\n", floor, y, g_fx.base);
    float k = g_fx.fog == 2 ? 1.6f : 0.9f;
    g_fx.fog_t += 0.0022f;
    G.fd[0] = 0.0022f * k * g_fx.haze; G.fd[1] = floor ? 0.095f * k * g_fx.mist : 0; G.fd[2] = g_fx.base; G.fd[3] = 1.8f + 0.5f * k;
    float sun[4];
    fx_sun(sun);
    memcpy(G.fs, sun, 12); G.fs[3] = sun[3] > 0 ? 0.011f * k * g_fx.beams : 0;
    G.ft[0] = g_fx.fog_t; G.ft[1] = 130; G.ft[2] = 0.35f; G.ft[3] = 1.15f;
    float n[3] = { 0, 0, 0 };                                /* beams: two world axes across the sun's direction */
    for (int i = 0; i < 3; i++) n[i] = row[i][0] * sun[0] + row[i][1] * sun[1] + row[i][2] * sun[2];
    float u[3] = { n[1], -n[0], 0 }, ul = sqrtf(u[0] * u[0] + u[1] * u[1]);
    if (ul > 1e-4f) {
        for (int i = 0; i < 3; i++) G.bu[i] = u[i] / ul;
        G.bv[0] = n[1] * G.bu[2] - n[2] * G.bu[1]; G.bv[1] = n[2] * G.bu[0] - n[0] * G.bu[2]; G.bv[2] = n[0] * G.bu[1] - n[1] * G.bu[0];
    } else { G.bu[0] = 1; G.bv[2] = 1; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.fcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &G, sizeof G);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.fcb, 0);
    }
    memcpy(c, c20, sizeof c);
    c[15] = (float)s->hw / w;
    fx_pass(7, &g_fx.a0, NULL, w, h, NULL, z->srv, g_fx.f0.srv, NULL, c);
    fx_pass(1, &g_fx.a1, NULL, w, h, g_fx.a0.srv, z->srv, NULL, NULL, c);
    g_fx.t6 = g_fx.a1.srv;
}

/* Run the effects on the scene in s (depth in z). Leaves the pipeline state for the next draw to set again. */
static void fx_apply(Surface *s, ZSurface *z) {
    g_fx.applied = 1;
    if (!s || !z || !z->srv || !g_fx.have_cam || !fx_init()) return;
    if (g_fx.w != s->hw || g_fx.h != s->hh) {
        g_fx.w = s->hw; g_fx.h = s->hh;
        /* occlusion at 2x the guest size at most: it is blurred anyway, and the full target costs 4x the taps */
        int sc = s->hh / s->h, div = sc >= 4 && !getenv("GT_FXAOFULL") ? sc / 2 : 1;
        if (s == &g_up.lo) { div = (int)((float)s->hh / (2 * s->h) + 0.5f); if (div < 1) div = 1; }
        g_fx.aw = s->hw / div; g_fx.ah = s->hh / div;
        fx_tex(&g_fx.ao0, g_fx.aw, g_fx.ah, DXGI_FORMAT_R8_UNORM);
        fx_tex(&g_fx.ao1, g_fx.aw, g_fx.ah, DXGI_FORMAT_R8_UNORM);
        fx_tex(&g_fx.lt, g_fx.aw, g_fx.ah, DXGI_FORMAT_R11G11B10_FLOAT);
        fx_tex(&g_fx.lt1, g_fx.aw, g_fx.ah, DXGI_FORMAT_R11G11B10_FLOAT);
        fx_tex(&g_fx.col, s->hw, s->hh, DXGI_FORMAT_B8G8R8A8_UNORM);
        fx_tex(&g_fx.b0, s->hw / 4, s->hh / 4, DXGI_FORMAT_B8G8R8A8_UNORM);
        fx_tex(&g_fx.b1, s->hw / 4, s->hh / 4, DXGI_FORMAT_B8G8R8A8_UNORM);
        FxTex *fog[4] = { &g_fx.a0, &g_fx.a1, &g_fx.f0, &g_fx.f1 };         /* fx_fog makes them new */
        for (int i = 0; i < 4; i++) if (fog[i]->tex) {
            ID3D11Texture2D_Release(fog[i]->tex); ID3D11RenderTargetView_Release(fog[i]->rtv); ID3D11ShaderResourceView_Release(fog[i]->srv);
            memset(fog[i], 0, sizeof *fog[i]);
        }
    }
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11ShaderResourceView *color = s->srv;
    if (s->ms) { s->dirty = 1; surface_resolve(s); }
    else { ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_fx.col.tex, (ID3D11Resource *)s->tex); color = g_fx.col.srv; }
    uint32_t zfmt = (KREG(K_SURF_FORMAT) >> 4) & 0xF;
    float zs = 1.0f / (zfmt == 1 ? 65535.0f : 16777215.0f);
    float c[20] = { g_fx.cam[0], g_fx.cam[1], g_fx.cam[2], g_fx.cam[3],
                    zs * g_fx.zA, zs * g_fx.zB, s->k, g_fx.rad,
                    (float)s->w, (float)s->h, (float)s->hw, (float)s->hh,
                    g_fx.ao, g_fx.bloom, 0.62f, (float)s->hw / g_fx.aw, 0, 0, (float)g_fx.view, g_fx.gain };
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    fx_lights_upload(z, c);
    if (g_fx.fog) fx_fog(s, z, color, c);
    if (!g_fx.lit) { c[12] = c[13] = c[16] = 0; goto compose; }
    fx_pass(0, &g_fx.ao0, NULL, g_fx.aw, g_fx.ah, NULL, z->srv, NULL, NULL, c);
    fx_pass(1, &g_fx.ao1, NULL, g_fx.aw, g_fx.ah, g_fx.ao0.srv, z->srv, NULL, NULL, c);
    int qw = s->hw / 4, qh = s->hh / 4;
    c[10] = (float)s->hw; c[11] = (float)s->hh;
    fx_pass(2, &g_fx.b0, NULL, qw, qh, color, NULL, NULL, NULL, c);
    c[16] = 1.0f / qw; c[17] = 0;
    fx_pass(3, &g_fx.b1, NULL, qw, qh, g_fx.b0.srv, NULL, NULL, NULL, c);
    c[16] = 0; c[17] = 1.0f / qh;
    fx_pass(3, &g_fx.b0, NULL, qw, qh, g_fx.b1.srv, NULL, NULL, NULL, c);
    if (g_fx.mat_ms) ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource *)g_fx.mat, 0, (ID3D11Resource *)g_fx.mat_ms, 0, DXGI_FORMAT_R8G8_UNORM);
    c[16] = g_fx.mat_srv && g_fx.bump != 0 ? g_fx.bump * 0.9f : 0; c[17] = g_fx.mat_srv ? g_fx.spec : 0;
    fx_pass(5, &g_fx.lt, NULL, g_fx.aw, g_fx.ah, NULL, z->srv, g_fx.mat_srv, NULL, c);
    c[16] = g_fx.light; c[17] = 0;
    fx_pass(1, &g_fx.lt1, NULL, g_fx.aw, g_fx.ah, g_fx.lt.srv, z->srv, NULL, NULL, c);
compose:
    c[19] = g_fx.t6 ? (float)s->hw / (g_fx.aw / 2) : 0;
    g_fx.t4 = g_fx.lt1.srv;
    fx_pass(4, NULL, s->rtv, s->hw, s->hh, color, z->srv, g_fx.ao1.srv, g_fx.b0.srv, c);
    if ((g_fx.late_fog = g_fx.t6 != NULL)) ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &g_fx.t6);
    g_fx.t4 = g_fx.t5 = g_fx.t6 = NULL;
    s->dirty = 1;
}

/* Called for every draw (after bind_targets): tracks the camera and runs the effects before the first 2D draw
 * that follows the 3D scene. Returns 1 when it ran (targets must be bound again). */

/* ---------------- blood stains on the floor (GT_GORE, hle.c gt_gore_poll) ----------------
 * The game sends its 3D vertices already in view space (the composite is only the projection); its world -> view
 * camera is render camera 0 at 0xBEB5E0 (below). A stain is a flat quad on the floor at the dead enemy's feet, taken to view space with that matrix and
 * drawn through the game's own vertex shader with the projection of the frame's biggest 3D draw, before the first 2D draw (and so
 * before the effects pass: the stains are lit and shaded like the floor). The splat itself is drawn in code (our
 * art): a ragged blob with a darker core and a few drops, seeded per stain. Depth-tested, no depth write,
 * alpha-blended; full for 20 s, then it fades over 6 s. */
#define STAIN_MAX 64
static int geom_push(const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, float gain, UINT *first, INT *base);
static float stain_f32(uint32_t a) { uint32_t w = RD32(a); float f; memcpy(&f, &w, 4); return f; }
static struct { float p[3], size, seed; double t0; } g_stain[STAIN_MAX];
static int g_stain_n, g_stain_next;
static struct { float M[16], vp[4], zs[4]; Surface *rt; ZSurface *zs_s; int persp, done, best_nv; uint32_t frame; } g_st;
static ID3D11PixelShader *stain_ps; static ID3D11BlendState *stain_bs; static ID3D11DepthStencilState *stain_ds;
static ID3D11RasterizerState *stain_rs; static int stain_failed;

void gpu_gore_stain(float x, float y, float z, float size) {
    int i = g_stain_n < STAIN_MAX ? g_stain_n++ : (g_stain_next++ % STAIN_MAX);
    g_stain[i].p[0] = x; g_stain[i].p[1] = y; g_stain[i].p[2] = z; g_stain[i].size = size;
    g_stain[i].seed = (float)((i * 7919 + (int)(x * 13.0f) + (int)(z * 7.0f)) & 1023) / 37.0f;
    g_stain[i].t0 = sched_now_100ns() / 1e7;
}

static const char *stain_ps_src =
    "struct VO { float4 pos:SV_Position; float4 d:COLOR0; float4 s:COLOR1; float4 t0:TEXCOORD0; float4 t1:TEXCOORD1;\n"
    "            float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; float fog:FOG; };\n"
    "float h(float n) { return frac(sin(n) * 43758.5453); }\n"
    "float4 main(VO i) : SV_Target {\n"
    "  float2 u = i.t0.xy * 2 - 1; float sd = i.t0.z, r = length(u), a = atan2(u.y, u.x);\n"
    "  float edge = 0.52 + 0.13 * sin(a * 3 + sd) + 0.08 * sin(a * 7 + sd * 2.3) + 0.05 * sin(a * 13 + sd * 4.1);\n"
    "  float m = smoothstep(edge, edge - 0.06, r);\n"
    "  for (int k = 0; k < 7; k++) {\n"                                  /* drops thrown out of the pool */
    "    float an = h(sd + k * 3.1) * 6.2832, dr = 0.55 + 0.35 * h(sd + k * 5.7), rad = 0.035 + 0.06 * h(sd + k * 9.3);\n"
    "    m = max(m, smoothstep(rad, rad * 0.6, length(u - float2(cos(an), sin(an)) * dr))); }\n"
    "  float core = smoothstep(edge * 0.9, 0, r);\n"
    "  float3 c = lerp(float3(0.34, 0.015, 0.02), float3(0.16, 0.0, 0.01), core);\n"
    "  c *= 0.85 + 0.3 * h(floor(u.x * 23) + floor(u.y * 23) * 57 + sd);\n"   /* a little grain */
    "  return float4(c, m * i.d.a * 0.88);\n"
    "}\n";

static void gore_draw_stains(void) {
    if (!g_stain_n || !g_st.rt || !g_st.zs_s || stain_failed) return;
    if (!stain_ps) {
        ID3DBlob *b = compile(stain_ps_src, "ps_5_0");
        if (!b || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &stain_ps))) {
            stain_failed = 1; LOG("[gore] stain shader failed\n"); return;
        }
        ID3D10Blob_Release(b);
        D3D11_BLEND_DESC bd = {0};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11Device_CreateBlendState(dev, &bd, &stain_bs);
        D3D11_DEPTH_STENCIL_DESC dd = {0};
        dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ID3D11Device_CreateDepthStencilState(dev, &dd, &stain_ds);
        D3D11_RASTERIZER_DESC rd = {0};
        rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
        rd.DepthBias = -64; rd.SlopeScaledDepthBias = -2.0f;   /* sit on the floor without fighting it */
        ID3D11Device_CreateRasterizerState(dev, &rd, &stain_rs);
    }
    /* render camera 0 (camera structs at 0xBEB5E0 + i * 0x18C, get_cam_wpos 247E0): rows right' +0x04, up +0x14,
     * forward +0x24, eye +0x34. View space (the vertices the game sends) = (right', up, -forward) . (p - eye) (the
     * world is left-handed): checked on a whole frame's on-screen vertices: the floor peak lands at the players' y,
     * and the enemies' world positions land on their meshes (448 vertices within 1.5 units; 34 with x mirrored).
     * (0xBED020.. is another camera with a far eye: wrong depth.) */
    float R[12], T[3];
    static const float sg[3] = { 1, 1, -1 };
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) R[i * 4 + k] = sg[i] * stain_f32(0xBEB5E4u + i * 16 + k * 4); T[i] = stain_f32(0xBEB614u + i * 4); }
    double now = sched_now_100ns() / 1e7;
    KVertex v[STAIN_MAX * 4];
    uint32_t idx[STAIN_MAX * 6], nv = 0, ni = 0;
    memset(v, 0, sizeof v);
    for (int i = 0; i < g_stain_n; i++) {
        double age = now - g_stain[i].t0;
        if (age < 0 || age > 26) continue;
        float fade = age < 0.4 ? (float)(age / 0.4) : age > 20 ? (float)(1 - (age - 20) / 6) : 1.0f;
        float sz = g_stain[i].size * (age < 0.4 ? 0.5f + 0.5f * (float)(age / 0.4) : 1.0f);   /* spreads as it lands */
        float rot = g_stain[i].seed, cs = cosf(rot) * sz, sn = sinf(rot) * sz;
        static const float cu[4] = {0, 1, 1, 0}, cv[4] = {0, 0, 1, 1};
        for (int k = 0; k < 4; k++) {
            float lx = cu[k] * 2 - 1, lz = cv[k] * 2 - 1;
            float w[3] = { g_stain[i].p[0] + lx * cs - lz * sn - T[0], g_stain[i].p[1] + 0.05f - T[1], g_stain[i].p[2] + lx * sn + lz * cs - T[2] };
            KVertex *q = &v[nv + k];
            for (int r = 0; r < 3; r++) q->a[0][r] = R[r * 4] * w[0] + R[r * 4 + 1] * w[1] + R[r * 4 + 2] * w[2];
            q->a[0][3] = 1;
            q->a[3][0] = q->a[3][1] = q->a[3][2] = 1; q->a[3][3] = fade;
            q->a[9][0] = cu[k]; q->a[9][1] = cv[k]; q->a[9][2] = g_stain[i].seed; q->a[9][3] = 1;
        }
        uint32_t b = nv;
        idx[ni++] = b; idx[ni++] = b + 1; idx[ni++] = b + 2; idx[ni++] = b; idx[ni++] = b + 2; idx[ni++] = b + 3;
        nv += 4;
    }
    if (!ni) return;
    VSConst vc; memset(&vc, 0, sizeof vc);
    memcpy(vc.M, g_st.M, sizeof vc.M); memcpy(vc.vp, g_st.vp, sizeof vc.vp); memcpy(vc.zs, g_st.zs, sizeof vc.zs);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)vs_cb, 0, NULL, &vc, 0, 0);
    dc.vc_ok = 0;
    UINT first; INT base;
    if (!geom_push(v, nv, idx, ni, 1.0f, &first, &base)) return;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g_st.rt->rtv, g_st.zs_s->dsv);
    D3D11_VIEWPORT vpt = {0, 0, (float)g_st.rt->hw, (float)g_st.rt->hh, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vpt);
    float bf[4] = {0};
    ID3D11DeviceContext_OMSetBlendState(ctx, stain_bs, bf, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, stain_ds, 0);
    ID3D11DeviceContext_RSSetState(ctx, stain_rs);
    UINT stride = sizeof(KVertex), voff = 0;
    ID3D11DeviceContext_IASetInputLayout(ctx, layout);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vbuf, &stride, &voff);
    ID3D11DeviceContext_IASetIndexBuffer(ctx, vbuf, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &vs_cb);
    ID3D11DeviceContext_PSSetShader(ctx, stain_ps, NULL, 0);
    ID3D11DeviceContext_DrawIndexed(ctx, ni, first, base);
    g_st.rt->dirty = 1;
    static int logged;
    if (getenv("GT_GORELOG") && logged++ < 3)
        LOG("[gore] f%u %u stains drawn, first view %.1f %.1f %.1f\n", frame_no, ni / 6, v[0].a[0][0], v[0].a[0][1], v[0].a[0][2]);
}

/* per draw (before the effects pass hook): keep the projection of the frame's biggest depth-writing 3D draw; at the first 2D draw after the 3D
 * scene, draw the stains. Returns 1 when the render targets were changed (the caller binds its own again). */
static int gore_on_draw(uint32_t nv) {
    if (!g_stain_n) return 0;
    if (g_st.frame != frame_no) { g_st.frame = frame_no; g_st.persp = 0; g_st.done = 0; g_st.best_nv = 0; }
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return 0;
    float M[16];
    memcpy(M, g_comp, sizeof M);
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] > 1e-12f) {
        if (cur_zs) g_st.persp++;
        /* the projection of the biggest depth-writing draw (world geometry): effects drawn late can use their own */
        if (cur_zs && (KREG(K_DEPTH_TEST_EN) & 1) && (KREG(K_DEPTH_MASK) & 1) && (int)nv > g_st.best_nv) {
            g_st.best_nv = (int)nv;
            memcpy(g_st.M, M, sizeof M);
            float j[2];
            up_shift(j);
            g_st.vp[0] = kf(K_VIEWPORT_OFFSET) + j[0]; g_st.vp[1] = kf(K_VIEWPORT_OFFSET + 4) + j[1];
            g_st.vp[2] = 2.0f / cur_rt->w; g_st.vp[3] = 2.0f / cur_rt->h;
            uint32_t zfmt = (KREG(K_SURF_FORMAT) >> 4) & 0xF;
            g_st.zs[0] = 1.0f / (zfmt == 1 ? 65535.0f : 16777215.0f); g_st.zs[1] = 1.0f / cur_rt->k; g_st.zs[2] = g_st.zs[3] = 0;
            g_st.rt = cur_rt; g_st.zs_s = cur_zs;
        }
        return 0;
    }
    if (g_st.done || g_st.persp < 8 || !g_st.best_nv || cur_rt != g_st.rt) return 0;
    g_st.done = 1;
    gore_draw_stains();
    return 1;
}

/* GT_FX (Lighting: launcher, RECOMP SETTINGS): 0 off, 1 screen-space shadows and occlusion, 2 ray traced (falls back to 1) */
static void fx_mode(void) {
    const char *e = getenv("GT_FX");
    g_fx.lit = e && (*e == '1' || *e == '2');
    const char *f = getenv("GT_FOG");
    g_fx.fog = f && (*f == '1' || *f == '2') ? *f - '0' : 0;
    g_fx.on = g_fx.lit || g_fx.fog;
    g_fx.rt = e && *e == '2';
}

static int fx_on_draw(const KVertex *v, uint32_t nv) {
    if (!g_fx.env) {
        g_fx.env = 1;
        fx_mode();
        g_fx.log = getenv("GT_FXLOG") != NULL;
        g_fx.ao = getenv("GT_FXAO") ? (float)atof(getenv("GT_FXAO")) / 100 : 1.0f;
        g_fx.haze = getenv("GT_FOGHAZE") ? (float)atof(getenv("GT_FOGHAZE")) / 100 : 1.0f;
        g_fx.mist = getenv("GT_FOGMIST") ? (float)atof(getenv("GT_FOGMIST")) / 100 : 1.0f;
        g_fx.beams = getenv("GT_FOGBEAMS") ? (float)atof(getenv("GT_FOGBEAMS")) / 100 : 1.0f;
        g_fx.bloom = getenv("GT_FXBLOOM") ? (float)atof(getenv("GT_FXBLOOM")) / 100 : 1.0f;
        g_fx.rad = getenv("GT_FXRAD") ? (float)atof(getenv("GT_FXRAD")) : 7.0f;      /* occlusion radius, world units */
        g_fx.gain = getenv("GT_FXGAIN") ? (float)atof(getenv("GT_FXGAIN")) : 4.0f;   /* occlusion contrast */
        g_fx.view = getenv("GT_FXVIEW") ? atoi(getenv("GT_FXVIEW")) : 0;
        g_fx.light = getenv("GT_FXLIGHT") ? (float)atof(getenv("GT_FXLIGHT")) / 100 : 1.0f;
        g_fx.shadow = getenv("GT_FXSHADOW") ? (float)atof(getenv("GT_FXSHADOW")) / 100 : 0.85f;
        g_fx.bump = getenv("GT_FXBUMP") ? (float)atof(getenv("GT_FXBUMP")) / 100 : 1.0f;
        g_fx.spec = getenv("GT_FXSPEC") ? (float)atof(getenv("GT_FXSPEC")) / 100 : 1.0f;   /* highlights */
        g_fx.rt_lights = getenv("GT_RTLIGHTS") ? atoi(getenv("GT_RTLIGHTS")) : 16;
        if (g_fx.rt_lights < 1) g_fx.rt_lights = 1; if (g_fx.rt_lights > 16) g_fx.rt_lights = 16;
        g_fx.rt_rays = getenv("GT_RTRAYS") ? atoi(getenv("GT_RTRAYS")) : 2;
        if (g_fx.rt_rays < 1) g_fx.rt_rays = 1; if (g_fx.rt_rays > 16) g_fx.rt_rays = 16;
        g_fx.rt_ao = getenv("GT_RTAO") ? atoi(getenv("GT_RTAO")) : 4;
        if (g_fx.rt_ao < 0) g_fx.rt_ao = 0; if (g_fx.rt_ao > 64) g_fx.rt_ao = 64;
        g_fx.rt_rad = getenv("GT_RTAORAD") ? (float)atof(getenv("GT_RTAORAD")) : 12.0f;
        g_fx.sun = getenv("GT_RTSUN") ? (float)atof(getenv("GT_RTSUN")) / 100 : 0.45f;
        g_fx.sun_reach = getenv("GT_RTSUNREACH") ? (float)atof(getenv("GT_RTSUNREACH")) : 30.0f;
        g_fx.lmax = getenv("GT_FXLMAX") ? (float)atof(getenv("GT_FXLMAX")) : 16.0f;
    }
    if (!g_fx.on || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return 0;
    float M[16];
    memcpy(M, g_comp, sizeof M);
    float s2 = M[12] * M[12] + M[13] * M[13] + M[14] * M[14];
    int persp = s2 > 1e-12f;
    if (g_fx.log) {
        if (persp != g_fx.last_kind || !g_fx.run) {
            if (g_fx.run && g_fx.order_n < (int)sizeof g_fx.order - 12)
                g_fx.order_n += snprintf(g_fx.order + g_fx.order_n, 12, "%c%d ", g_fx.last_kind ? 'P' : 'O', g_fx.run);
            g_fx.last_kind = persp; g_fx.run = 0;
        }
        g_fx.run++;
    }
    if (persp) {
        g_fx.persp++;
        g_fx.scene = cur_rt; g_fx.zs = cur_zs;
        if ((int)nv > g_fx.best_nv && cur_zs) {   /* camera from the biggest draw so far (world geometry) */
            float bx = (M[0] * M[12] + M[1] * M[13] + M[2] * M[14]) / s2, by = (M[4] * M[12] + M[5] * M[13] + M[6] * M[14]) / s2;
            float ax[3] = { M[0] - bx * M[12], M[1] - bx * M[13], M[2] - bx * M[14] };
            float ay[3] = { M[4] - by * M[12], M[5] - by * M[13], M[6] - by * M[14] };
            float fx = sqrtf((ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]) / s2), fy = sqrtf((ay[0] * ay[0] + ay[1] * ay[1] + ay[2] * ay[2]) / s2);
            float A = (M[8] * M[12] + M[9] * M[13] + M[10] * M[14]) / s2, B = M[11] - A * M[15];
            if (fx > 1 && fy > 1 && fabsf(B) > 1e-6f) {
                g_fx.best_nv = (int)nv; memcpy(g_fx.M, M, sizeof M); g_fx.vpo[0] = kf(K_VIEWPORT_OFFSET); g_fx.vpo[1] = kf(K_VIEWPORT_OFFSET + 4);
                g_fx.cam[0] = fx; g_fx.cam[1] = fy;
                g_fx.cam[2] = bx + kf(K_VIEWPORT_OFFSET); g_fx.cam[3] = by + kf(K_VIEWPORT_OFFSET + 4);
                g_fx.zA = A; g_fx.zB = B; g_fx.have_cam = 1;
            }
        }
        if (g_fx.log && frame_no % 300 == 149 && g_fx.have_cam) {
            /* view-space centre of the draw (first, middle and last vertex) */
            float c[3] = {0, 0, 0}; uint32_t pick[3] = {0, nv / 2, nv - 1};
            for (int i = 0; i < 3; i++) {
                const float *q = v[pick[i]].a[0];
                float w = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15];
                float sx = M[0] * q[0] + M[1] * q[1] + M[2] * q[2] + M[3], sy = M[4] * q[0] + M[5] * q[1] + M[6] * q[2] + M[7];
                c[0] += (sx + (kf(K_VIEWPORT_OFFSET) - g_fx.cam[2]) * w) / g_fx.cam[0] / 3;
                c[1] += (sy + (kf(K_VIEWPORT_OFFSET + 4) - g_fx.cam[3]) * w) / g_fx.cam[1] / 3; c[2] += w / 3;
                if (w > 0) { if (w < g_fx.wmin || g_fx.wmin == 0) g_fx.wmin = w; if (w > g_fx.wmax) g_fx.wmax = w; }
            }
            int add = (KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1;
            if ((g_fx.applied && g_fx.late_n++ < 24) || (add && !g_fx.applied && g_fx.add_n++ < 80))
                LOG("[fx] %s nv %u tex0 %08X fmt %08X %dx%d blend %X %X/%X ztest %X zmask %X view %.2f %.2f %.2f diffuse %.2f %.2f %.2f %.2f\n",
                    g_fx.applied ? "late" : "add", nv, KREG(K_TEX_OFFSET(0)), KREG(K_TEX_FORMAT(0)),
                    1 << ((KREG(K_TEX_FORMAT(0)) >> 20) & 0xF), 1 << ((KREG(K_TEX_FORMAT(0)) >> 24) & 0xF), KREG(K_BLEND_EN) & 1,
                    KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), KREG(K_DEPTH_TEST_EN) & 1, KREG(K_DEPTH_MASK) & 1, c[0], c[1], c[2],
                    v[0].a[3][0], v[0].a[3][1], v[0].a[3][2], v[0].a[3][3]);
        }
        return 0;
    }
    g_fx.ortho++;
    if (g_fx.applied || g_fx.persp < 8 || cur_rt != g_fx.scene) return 0;
    fx_apply(g_fx.scene, g_fx.zs);
    return 1;
}

static void fx_on_flip(Surface *s) {
    static int gen = -1; extern int g_rs_gen;
    if (gen != g_rs_gen) {      /* changed in game: from the next frame on */
        if (gen >= 0 && g_fx.env) {
            fx_mode();
            g_fx.applied = g_fx.persp = g_fx.ortho = g_fx.late_fog = 0; g_fx.scene = NULL; g_fx.zs = NULL;
            rt_vk_frame(frame_no + 1);
            gen = g_rs_gen;
            return;
        }
        gen = g_rs_gen;
    }
    if (!g_fx.on) return;
    if (!g_fx.applied && g_fx.persp >= 8 && s == g_fx.scene) fx_apply(g_fx.scene, g_fx.zs);
    rt_vk_frame(frame_no + 1);
    if (g_fx.log && frame_no % 300 == 150) {
        LOG("[fx] f%u: %d 3D draws, %d 2D draws, order %s%c%d; camera f %.1f %.1f centre %.1f %.1f zA %.4g zB %.4g\n", frame_no,
            g_fx.persp, g_fx.ortho, g_fx.order, g_fx.last_kind ? 'P' : 'O', g_fx.run, g_fx.cam[0], g_fx.cam[1], g_fx.cam[2],
            g_fx.cam[3], g_fx.zA, g_fx.zB);
        LOG("[fx] f%u: w of the sampled vertices %.2f to %.2f\n", frame_no, g_fx.wmin, g_fx.wmax);
    }
    g_fx.late_n = g_fx.add_n = 0; g_fx.wmin = g_fx.wmax = 0; g_fx.nl = 0;
    if (g_fx.late_fog) { ID3D11ShaderResourceView *none = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &none); g_fx.late_fog = 0; }
    g_fx.persp = g_fx.ortho = g_fx.applied = g_fx.best_nv = g_fx.have_cam = 0;
    g_fx.order_n = 0; g_fx.order[0] = 0; g_fx.run = 0;
    g_fx.scene = NULL; g_fx.zs = NULL;
}

/* ---------------- init ---------------- */

/* The window shows either a DXGI swap chain (swap) or, with swap == NULL, the Vulkan one of vk_present.c. */
static ID3D11Texture2D *bb_texture(void) {     /* release it after use */
    ID3D11Texture2D *bb = NULL;
    if (swap) IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
    else if ((bb = vkp_backbuffer()) != NULL) ID3D11Texture2D_AddRef(bb);
    return bb;
}

static void make_bb_rtv(void) {
    ID3D11Texture2D *bb = bb_texture();
    if (!bb) return;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &bb_rtv);
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(bb, &d);
    bb_w = d.Width; bb_h = d.Height;
    ID3D11Texture2D_Release(bb);
}

static DXGI_SWAP_CHAIN_DESC swap_desc(void) {
    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = g_hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    return sd;
}

static void swap_no_alt_enter(void) {   /* Alt+Enter is ours (borderless), not DXGI's exclusive mode */
    IDXGIFactory *fac = NULL;
    if (SUCCEEDED(IDXGISwapChain_GetParent(swap, &IID_IDXGIFactory, (void **)&fac))) {
        IDXGIFactory_MakeWindowAssociation(fac, g_hwnd, DXGI_MWA_NO_ALT_ENTER);
        IDXGIFactory_Release(fac);
    }
}

#ifdef _WIN32
/* A window holds one swap chain at a time: before the other API takes over, everything of the old one must be gone. */
static void bb_drop(void) {
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    if (bb_rtv) { ID3D11RenderTargetView_Release(bb_rtv); bb_rtv = NULL; }
    if (swap) { IDXGISwapChain_Release(swap); swap = NULL; }
    ID3D11DeviceContext_ClearState(ctx);
    ID3D11DeviceContext_Flush(ctx);
}

static int dxgi_open(void) {
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; IDXGIFactory *fac = NULL;
    DXGI_SWAP_CHAIN_DESC sd = swap_desc();
    HRESULT hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd);
    if (SUCCEEDED(hr)) { hr = IDXGIDevice_GetAdapter(xd, &ad); IDXGIDevice_Release(xd); }
    if (SUCCEEDED(hr)) { hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&fac); IDXGIAdapter_Release(ad); }
    if (SUCCEEDED(hr)) { hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)dev, &sd, &swap); IDXGIFactory_Release(fac); }
    if (FAILED(hr)) { swap = NULL; LOG("[gpu] DXGI swap chain failed %08lX\n", hr); return 0; }
    swap_no_alt_enter();
    make_bb_rtv();
    return 1;
}

/* GT_PRESENT=vulkan: the picture goes out through Vulkan. Checked once a frame, so it can change in game; when Vulkan
 * cannot do it or breaks, DXGI takes over until the setting changes again. */
static void present_path(void) {
    static int gen = -1, want, fg, broken; extern int g_rs_gen;
    if (gen != g_rs_gen) {
        const char *e = getenv("GT_PRESENT"), *f = getenv("GT_FG");
        int nf = f && *f == '1', w = nf || (e && (*e == 'v' || *e == 'V'));
        if (w != want || nf != fg) {
            broken = 0;
            if (!swap && want && w) { bb_drop(); vkp_close(); dxgi_open(); }       /* frame generation on or off: open it anew */
        }
        want = w; fg = nf; gen = g_rs_gen;
    }
    if (swap && want && !broken) {
        UINT w = bb_w, h = bb_h;
        bb_drop();
        if (vkp_open(dev, ctx, g_hwnd, w, h)) { make_bb_rtv(); return; }
        broken = 1;
        LOG("[gpu] no Vulkan picture here: D3D11 shows it\n");
        dxgi_open();
    } else if (!swap && !want) { bb_drop(); vkp_close(); dxgi_open(); }
    else if (!swap && !vkp_backbuffer()) { broken = 1; dxgi_open(); }
}
#else
static void present_path(void) {}
#endif

static void bb_resize(UINT w, UINT h) {
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    if (bb_rtv) ID3D11RenderTargetView_Release(bb_rtv);
    bb_rtv = NULL;
    if (swap) IDXGISwapChain_ResizeBuffers(swap, 0, w, h, DXGI_FORMAT_UNKNOWN, 0);
#ifdef _WIN32
    else if (!vkp_resize(w, h)) { vkp_close(); dxgi_open(); }
#endif
    if (!bb_rtv) make_bb_rtv();
}

static void bb_present(void) {
    if (swap) { IDXGISwapChain_Present(swap, 0, 0); return; }
#ifdef _WIN32
    if (vkp_present()) return;
    LOG("[gpu] the Vulkan picture broke: back to D3D11\n");
    bb_drop(); vkp_close();                    /* present_path opens DXGI before the next frame */
#endif
}

static ID3D11Buffer *make_buffer(UINT size, UINT bind) {
    D3D11_BUFFER_DESC d = {0};
    d.ByteWidth = size; d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = bind; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Buffer *b = NULL;
    ID3D11Device_CreateBuffer(dev, &d, NULL, &b);
    return b;
}

void gpu_init(void) {
    if (getenv("GT_SCALE")) { g_scale = (float)atoi(getenv("GT_SCALE")); if (g_scale < 0) g_scale = 0; if (g_scale > 8) g_scale = 8; }
    if (getenv("GT_MSAA")) { g_msaa = atoi(getenv("GT_MSAA")); if (g_msaa != 2 && g_msaa != 4 && g_msaa != 8) g_msaa = 1; }
    if (getenv("GT_ANISO")) { g_aniso = atoi(getenv("GT_ANISO")); if (g_aniso < 0) g_aniso = 0; if (g_aniso > 16) g_aniso = 16; }
    if (getenv("GT_FSR")) {     /* 1 to 3: FSR 1. 4 to 7: FSR 3 at full size (anti-aliasing only), Quality, Balanced, Performance */
        static const float k[8] = {0, 1.5f, 1.7f, 2.0f, 1.0f, 1.5f, 1.7f, 2.0f};
        int m = atoi(getenv("GT_FSR"));
        if (m > 0 && m < 4) g_fsr = k[m];
        if (m > 3 && m < 8) {
#ifdef _WIN32
            g_up.ratio = k[m];
#else
            g_fsr = m > 4 ? k[m] : 0;
#endif
        }
    }
    if (gpu_ok) return;
    gpu_ok = -1;
    gpu_tid = GetCurrentThreadId();
#ifdef _WIN32
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    CreateThread(NULL, 0, window_thread, ev, 0, NULL);
    WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
#else
    g_hwnd = linux_create_window();
    if (!g_hwnd) return;
#endif

    DXGI_SWAP_CHAIN_DESC sd = swap_desc();
    UINT flags = 0;
    if (getenv("GT_D3DDEBUG")) flags |= D3D11_CREATE_DEVICE_DEBUG;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, NULL, 0, D3D11_SDK_VERSION,
                                               &sd, &swap, &dev, NULL, &ctx);
    if (FAILED(hr)) { LOG("[gpu] D3D11CreateDeviceAndSwapChain failed %08lX\n", hr); return; }
#ifdef _WIN32
    if (g_up.ratio > 0) {     /* FSR 3: the scene has its own smaller surface, everything else the monitor's size */
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        if (up_vk_available(dev, ctx)) {
            g_up.want = 1; g_up.clear_z = 1; g_msaa = 1;
            g_scale = (mi.rcMonitor.bottom - mi.rcMonitor.top) / 448.0f;
            if (g_scale < 1) g_scale = 1;
            if (g_scale > 6) g_scale = 6;
            g_mipbias = -log2f(g_up.ratio) - 1;
            LOG("[gpu] FSR 3: drawing %d lines for a monitor of %d\n", (int)(host_px(448) / g_up.ratio), (int)(mi.rcMonitor.bottom - mi.rcMonitor.top));
        } else {
            g_fsr = g_up.ratio > 1 ? g_up.ratio : 0;
            LOG("[gpu] FSR 3 is not available here: %s\n", g_fsr ? "FSR 1 instead" : "MSAA as set");
        }
    }
#endif
    if (g_fsr) {      /* FSR decides the resolution: the 448 visible lines are this much smaller than the monitor */
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        g_scale = (mi.rcMonitor.bottom - mi.rcMonitor.top) / 448.0f / g_fsr;
        if (g_scale < 1) g_scale = 1;
        if (g_scale > 6) g_scale = 6;
        g_mipbias = -log2f(g_fsr);      /* the detail of the size the window shows */
        LOG("[gpu] FSR 1: drawing %d lines for a monitor of %d\n", host_px(448), (int)(mi.rcMonitor.bottom - mi.rcMonitor.top));
    }
    if (!g_scale) {   /* auto: enough to cover the monitor's height (the 448-line safe area fills it) */
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        int mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
        g_scale = (float)((mh + 447) / 448);
        if (g_scale < 2) g_scale = 2;
        if (g_scale > 6) g_scale = 6;
    }
    {   /* widescreen (default; GT_WIDESCREEN=0 = original 4:3): hor+ to the monitor aspect (GT_ASPECT=w:h overrides). The visible area is the
         * 448-line title-safe height, so the target covers 448 * aspect guest columns. */
        const char *ws = getenv("GT_WIDESCREEN"), *as = getenv("GT_ASPECT");
        if (!(ws && *ws == '0')) {
            MONITORINFO mi = {sizeof mi};
            GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            float aspect = (float)(mi.rcMonitor.right - mi.rcMonitor.left) / (float)(mi.rcMonitor.bottom - mi.rcMonitor.top);
            float aw, ah;
            if (as && sscanf(as, "%f:%f", &aw, &ah) == 2 && aw > 0 && ah > 0) aspect = aw / ah;
            g_wide = 448.0f * aspect / 640.0f;
            if (g_wide < 1) g_wide = 1;
            if (g_wide > 3) g_wide = 3;
            { extern float g_cull_x; g_cull_x = 1.0f / g_wide; }   /* game culling matches the wider view */
        }
    }
    if (g_msaa > 1) {
        UINT q1 = 0, q2 = 0;
        ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_B8G8R8A8_UNORM, g_msaa, &q1);
        ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_D24_UNORM_S8_UINT, g_msaa, &q2);
        if (!q1 || !q2) { LOG("[gpu] %dx MSAA not supported, off\n", g_msaa); g_msaa = 1; }
    }
    make_bb_rtv();
    swap_no_alt_enter();

    ID3DBlob *b = compile(vs_src, "vs_5_0");
    if (!b) return;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs);
    static const int attrs[] = {0, 3, 4, 5, 9, 10, 11, 12};
    D3D11_INPUT_ELEMENT_DESC el[8];
    for (int i = 0; i < 8; i++) {
        el[i].SemanticName = "A"; el[i].SemanticIndex = attrs[i]; el[i].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        el[i].InputSlot = 0; el[i].AlignedByteOffset = attrs[i] * 16; el[i].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
        el[i].InstanceDataStepRate = 0;
    }
    ID3D11Device_CreateInputLayout(dev, el, 8, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &layout);
    ID3D10Blob_Release(b);
    b = compile(blit_vs_src, "vs_5_0");
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &blit_vs);
    ID3D10Blob_Release(b);
    b = compile(blit_ps_src, "ps_5_0");
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &blit_ps);
    ID3D10Blob_Release(b);

    D3D11_BUFFER_DESC cd = {0};
    cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.ByteWidth = (sizeof(VSConst) + 15) & ~15u;
    ID3D11Device_CreateBuffer(dev, &cd, NULL, &vs_cb);
    cd.ByteWidth = (sizeof(PSConst) + 15) & ~15u;
    ID3D11Device_CreateBuffer(dev, &cd, NULL, &ps_cb);
    vbuf = make_buffer(VBUF_SIZE, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER);

    D3D11_SAMPLER_DESC smp = {0};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(dev, &smp, &blit_sampler);
    {
        post_read();
        D3D11_BUFFER_DESC bd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA sd = {post_pp, 0, 0};
        ID3D11Device_CreateBuffer(dev, &bd, &sd, &post_cb);
        if (post_pp[0] > 0 || post_pp[1] > 0 || post_pp[2] > 0)
            LOG("[gpu] post: sharpen %.2f fxaa %d crt %d\n", post_pp[0], (int)post_pp[1], (int)post_pp[2]);
    }
    gpu_ok = 1;
    LOG("[gpu] D3D11 ready, scale %.2f, msaa %d, aniso %d, widescreen %.3f, back buffer %ux%u\n", GPU_SCALE, g_msaa, g_aniso, g_wide, bb_w, bb_h);
}

static int ready(void) {
    if (!gpu_ok) gpu_init();
    if (gpu_ok != 1) return 0;
    return 1;
}

/* ---------------- hashing ---------------- */

#define XXH_INLINE_ALL
#include "xxhash.h"
static uint64_t hash_mem(uint32_t a, uint32_t n, uint64_t h) {
    a &= 0x03FFFFFF;
    if (a + n > RAM_SIZE) n = a < RAM_SIZE ? RAM_SIZE - a : 0;
    /* every bound texture is hashed once per frame: XXH3 (SSE2 / NEON) instead of a serial multiply chain, which
     * took half the frame on a phone */
    return XXH3_64bits_withSeed(g_mem + a, n, h);
}

/* ---------------- textures ---------------- */

typedef struct {
    uint32_t addr, fmt, pitch, rect, pal_addr, pal_len;
    uint64_t hash;
    uint32_t last_frame;
    int w, h;
    int hd;   /* HD replacement entry still loading (hdtex.c), or -1 */
    int hd_id;
    char key[48];   /* pack key (logs) */   /* HD replacement entry (kept after the swap-in), or -1 */
    uint32_t made_frame;   /* frame the entry was created (GT_HDLAT: HD swap-in latency) */
    int cut;               /* 1 = a good part of it is see-through (fences, leaves) */
    uint32_t mask[128];    /* then: 64x64 bits, 1 = solid (ray tracing) */
    float mean[3]; int has_mean;   /* mean colour * alpha (palettized textures): the colour of the light it emits */
    ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv;
} TexEntry;

/* Swap in the HD replacement once its loader is done. */
static ID3D11ShaderResourceView *tex_srv(TexEntry *e) {
    if (e->hd >= 0) {
        ID3D11ShaderResourceView *s = hdtex_get(dev, e->hd);
        if (s) {
            if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
            if (e->tex) { ID3D11Texture2D_Release(e->tex); e->tex = NULL; }
            e->srv = s; e->hd = -1;
            static int lat = -1;
            if (lat < 0) lat = getenv("GT_HDLAT") != NULL;
            if (lat) LOG("[hdlat] %08X %dx%d ready after %u frames\n", e->addr, e->w, e->h, frame_no - e->made_frame);
        }
    }
    return e->srv;
}
#define TEX_CACHE 4096
static TexEntry tcache[TEX_CACHE];
#define TEX_MEMO 16384   /* per-frame memo: 1024 direct-mapped slots collided so often that ~150 MB were rehashed per frame */
typedef struct { uint32_t frame, addr, fmt, pal_addr, pitch; TexEntry *e; } TexMemo;
static TexMemo tmemo[TEX_MEMO];
static uint32_t st_memo, st_hash, st_hashkb, st_miss, st_draws, st_verts;   /* texture lookups per stats period (fps log line) */

/* swizzle offsets: interleave x and y bits (x first) while both dimensions have bits left */
static void swizzle_tables(int w, int h, uint32_t *xs, uint32_t *ys) {
    for (int x = 0; x < w; x++) {
        uint32_t o = 0, bit = 1;
        for (int i = 0; (1 << i) < w || (1 << i) < h; i++) {
            if ((1 << i) < w) { if (x & (1 << i)) o |= bit; bit <<= 1; }
            if ((1 << i) < h) bit <<= 1;
        }
        xs[x] = o;
    }
    for (int y = 0; y < h; y++) {
        uint32_t o = 0, bit = 1;
        for (int i = 0; (1 << i) < w || (1 << i) < h; i++) {
            if ((1 << i) < w) bit <<= 1;
            if ((1 << i) < h) { if (y & (1 << i)) o |= bit; bit <<= 1; }
        }
        ys[y] = o;
    }
}

enum { TF_NONE, TF_Y8, TF_AY8, TF_A8, TF_A8Y8, TF_1555, TF_X555, TF_4444, TF_565, TF_8888, TF_X888, TF_I8,
       TF_ABGR, TF_BGRA, TF_RGBA, TF_DXT1, TF_DXT3, TF_DXT5 };
typedef struct { int kind, bpp, swizzled; } TexFmt;

static TexFmt tex_format(uint32_t c) {
    TexFmt f = {TF_NONE, 0, 1};
    switch (c) {
    case 0x00: f.kind = TF_Y8; f.bpp = 1; break;
    case 0x01: f.kind = TF_AY8; f.bpp = 1; break;
    case 0x02: f.kind = TF_1555; f.bpp = 2; break;
    case 0x03: f.kind = TF_X555; f.bpp = 2; break;
    case 0x04: f.kind = TF_4444; f.bpp = 2; break;
    case 0x05: f.kind = TF_565; f.bpp = 2; break;
    case 0x06: f.kind = TF_8888; f.bpp = 4; break;
    case 0x07: f.kind = TF_X888; f.bpp = 4; break;
    case 0x0B: f.kind = TF_I8; f.bpp = 1; break;
    case 0x0C: f.kind = TF_DXT1; f.swizzled = 0; break;
    case 0x0E: f.kind = TF_DXT3; f.swizzled = 0; break;
    case 0x0F: f.kind = TF_DXT5; f.swizzled = 0; break;
    case 0x10: f.kind = TF_1555; f.bpp = 2; f.swizzled = 0; break;
    case 0x11: f.kind = TF_565; f.bpp = 2; f.swizzled = 0; break;
    case 0x12: f.kind = TF_8888; f.bpp = 4; f.swizzled = 0; break;
    case 0x13: f.kind = TF_Y8; f.bpp = 1; f.swizzled = 0; break;
    case 0x19: f.kind = TF_A8; f.bpp = 1; break;
    case 0x1A: f.kind = TF_A8Y8; f.bpp = 2; break;
    case 0x1B: f.kind = TF_AY8; f.bpp = 1; f.swizzled = 0; break;
    case 0x1C: f.kind = TF_X555; f.bpp = 2; f.swizzled = 0; break;
    case 0x1D: f.kind = TF_4444; f.bpp = 2; f.swizzled = 0; break;
    case 0x1E: f.kind = TF_X888; f.bpp = 4; f.swizzled = 0; break;
    case 0x1F: f.kind = TF_A8; f.bpp = 1; f.swizzled = 0; break;
    case 0x20: f.kind = TF_A8Y8; f.bpp = 2; f.swizzled = 0; break;
    case 0x3A: f.kind = TF_ABGR; f.bpp = 4; break;
    case 0x3B: f.kind = TF_BGRA; f.bpp = 4; break;
    case 0x3C: f.kind = TF_RGBA; f.bpp = 4; break;
    case 0x3F: f.kind = TF_ABGR; f.bpp = 4; f.swizzled = 0; break;
    case 0x40: f.kind = TF_BGRA; f.bpp = 4; f.swizzled = 0; break;
    case 0x41: f.kind = TF_RGBA; f.bpp = 4; f.swizzled = 0; break;
    default: break;
    }
    return f;
}

static uint32_t c5(uint32_t v) { return (v << 3) | (v >> 2); }
static uint32_t c6(uint32_t v) { return (v << 2) | (v >> 4); }

/* One texel -> RGBA8 (R in the low byte). */
static uint32_t texel(int kind, const uint8_t *p, const uint32_t *pal) {
    uint32_t v, r, g, b, a;
    switch (kind) {
    case TF_Y8: v = p[0]; return v | v << 8 | v << 16 | 0xFF000000u;
    case TF_AY8: v = p[0]; return v | v << 8 | v << 16 | v << 24;
    case TF_A8: return (uint32_t)p[0] << 24;
    case TF_A8Y8: v = p[0]; return v | v << 8 | v << 16 | (uint32_t)p[1] << 24;
    case TF_1555: case TF_X555:
        v = p[0] | p[1] << 8;
        r = c5((v >> 10) & 31); g = c5((v >> 5) & 31); b = c5(v & 31);
        a = kind == TF_X555 ? 255 : (v & 0x8000) ? 255 : 0;
        return r | g << 8 | b << 16 | a << 24;
    case TF_4444:
        v = p[0] | p[1] << 8;
        r = ((v >> 8) & 15) * 17; g = ((v >> 4) & 15) * 17; b = (v & 15) * 17; a = (v >> 12) * 17;
        return r | g << 8 | b << 16 | a << 24;
    case TF_565:
        v = p[0] | p[1] << 8;
        return c5(v >> 11) | c6((v >> 5) & 63) << 8 | c5(v & 31) << 16 | 0xFF000000u;
    case TF_8888: return p[2] | p[1] << 8 | p[0] << 16 | (uint32_t)p[3] << 24;
    case TF_X888: return p[2] | p[1] << 8 | p[0] << 16 | 0xFF000000u;
    case TF_ABGR: return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    case TF_BGRA: return p[1] | p[2] << 8 | p[3] << 16 | (uint32_t)p[0] << 24;
    case TF_RGBA: return p[3] | p[2] << 8 | p[1] << 16 | (uint32_t)p[0] << 24;
    case TF_I8: return pal[p[0]];
    default: return 0;
    }
}

static ID3D11ShaderResourceView *create_texture(TexEntry *e, TexFmt f, int levels, const uint32_t *pal) {
    int w = e->w, h = e->h;
    uint32_t src = e->addr;
    D3D11_SUBRESOURCE_DATA init[16];
    void *bufs[16] = {0};
    int dxt = f.kind >= TF_DXT1;
    if (dxt && ((w & 3) || (h & 3))) return NULL;
    int nl = 0;
    for (int l = 0; l < levels && l < 16; l++) {
        int lw = w >> l, lh = h >> l;
        if (lw < 1) lw = 1;
        if (lh < 1) lh = 1;
        if (dxt) {
            if (l > 0 && (lw < 4 || lh < 4)) break;
            uint32_t bsz = f.kind == TF_DXT1 ? 8 : 16, bw = (lw + 3) / 4, bh = (lh + 3) / 4;
            uint32_t sz = bw * bh * bsz;
            bufs[l] = malloc(sz);
            memcpy(bufs[l], g_mem + (src & 0x03FFFFFF), sz);
            init[l].pSysMem = bufs[l]; init[l].SysMemPitch = bw * bsz; init[l].SysMemSlicePitch = 0;
            src += sz;
        } else {
            uint32_t *out = malloc((size_t)lw * lh * 4);
            const uint8_t *base = g_mem + (src & 0x03FFFFFF);
            if (f.swizzled) {
                uint32_t *xs = malloc(lw * 4), *ys = malloc(lh * 4);
                swizzle_tables(lw, lh, xs, ys);
                for (int y = 0; y < lh; y++)
                    for (int x = 0; x < lw; x++) out[y * lw + x] = texel(f.kind, base + (xs[x] | ys[y]) * f.bpp, pal);
                free(xs); free(ys);
                src += (uint32_t)lw * lh * f.bpp;
            } else {
                uint32_t pitch = e->pitch ? e->pitch : (uint32_t)lw * f.bpp;
                for (int y = 0; y < lh; y++)
                    for (int x = 0; x < lw; x++) out[y * lw + x] = texel(f.kind, base + y * pitch + x * f.bpp, pal);
            }
            if (l == 0) {
                int c = 0;
                for (int k = 0; k < lw * lh; k++) c += (out[k] >> 24) < 0x20;
                e->cut = c * 16 > lw * lh;
                for (int k = 0; e->cut && k < 64 * 64; k++)
                    if ((out[((k >> 6) * 2 + 1) * lh / 128 * lw + ((k & 63) * 2 + 1) * lw / 128] >> 24) >= 0x40) e->mask[k >> 5] |= 1u << (k & 31);
            }
            if (l == 0) {   /* GT_TEXDUMP=addr,addr,...: write those textures (level 0) to out/tex_<addr>.ppm (RGB + alpha) */
                static const char *td = (const char *)-1;
                if (td == (const char *)-1) td = getenv("GT_TEXDUMP");
                char key[16];
                snprintf(key, sizeof key, "%08X", e->addr);
                if (td && strstr(td, key)) {
                    char path[64];
                    snprintf(path, sizeof path, "out/tex_%s.ppm", key);
                    FILE *fp = fopen(path, "wb");
                    if (fp) {
                        fprintf(fp, "P6 %d %d 255\n", lw * 2, lh);
                        for (int y = 0; y < lh; y++)
                            for (int x = 0; x < lw * 2; x++) {
                                uint32_t px = out[y * lw + (x % lw)];
                                uint8_t a = px >> 24, rgb[3] = {px & 0xFF, (px >> 8) & 0xFF, (px >> 16) & 0xFF};
                                if (x >= lw) rgb[0] = rgb[1] = rgb[2] = a;
                                fwrite(rgb, 1, 3, fp);
                            }
                        fclose(fp);
                        LOG("[gpu] texdump %s %dx%d kind %d\n", key, lw, lh, f.kind);
                    }
                }
            }
            bufs[l] = out;
            init[l].pSysMem = out; init[l].SysMemPitch = lw * 4; init[l].SysMemSlicePitch = 0;
        }
        nl++;
        if (!f.swizzled) break;   /* linear textures: one level */
    }
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = w; d.Height = h; d.MipLevels = nl; d.ArraySize = 1;
    d.Format = f.kind == TF_DXT1 ? DXGI_FORMAT_BC1_UNORM : f.kind == TF_DXT3 ? DXGI_FORMAT_BC2_UNORM :
               f.kind == TF_DXT5 ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11ShaderResourceView *srv = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, init, &e->tex)))
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)e->tex, NULL, &srv);
    for (int l = 0; l < 16; l++) free(bufs[l]);
    return srv;
}

static uint32_t tex_bytes(TexFmt f, int w, int h, int levels, uint32_t pitch) {
    if (!f.swizzled && f.kind < TF_DXT1) return (pitch ? pitch : (uint32_t)w * f.bpp) * h;
    uint32_t n = 0;
    for (int l = 0; l < levels; l++) {
        int lw = w >> l, lh = h >> l;
        if (lw < 1) lw = 1;
        if (lh < 1) lh = 1;
        if (f.kind >= TF_DXT1) n += ((lw + 3) / 4) * ((lh + 3) / 4) * (f.kind == TF_DXT1 ? 8 : 16);
        else n += (uint32_t)lw * lh * f.bpp;
    }
    return n;
}

/* Resolve stage i to an SRV. *rect gets 1 for linear (unnormalized-coordinate) textures, tw/th the size. */
static TexEntry *tex_last[4];   /* cache entry of the last get_texture(i), NULL for render targets and failures */
static ID3D11ShaderResourceView *get_texture(int i, int *rect, int *tw, int *th) {
    tex_last[i] = NULL;
    uint32_t fmtw = KREG(K_TEX_FORMAT(i));
    uint32_t dma = KREG((fmtw & 3) == 2 ? K_DMA_B : K_DMA_A);
    uint32_t addr = (nv2a_dma_base(dma) + KREG(K_TEX_OFFSET(i))) & 0x03FFFFFF;
    uint32_t color = (fmtw >> 8) & 0xFF;
    TexFmt f = tex_format(color);
    *rect = 0;
    if (fmtw & 4) {
        static int warned;
        if (!warned++) LOG("[gpu] cube map textures not supported (format %08X)\n", fmtw);
        return NULL;
    }
    if (f.kind == TF_NONE) {
        static uint32_t warned[8]; static int nw;
        int seen = 0;
        for (int k = 0; k < nw; k++) seen |= warned[k] == color;
        if (!seen && nw < 8) { warned[nw++] = color; LOG("[gpu] unsupported texture format %02X\n", color); }
        return NULL;
    }
    int w, h, levels;
    uint32_t pitch = 0;
    if (f.swizzled || f.kind >= TF_DXT1) {
        w = 1 << ((fmtw >> 20) & 15); h = 1 << ((fmtw >> 24) & 15);
        levels = (fmtw >> 16) & 15;
        if (levels < 1) levels = 1;
    } else {
        uint32_t r = KREG(K_TEX_RECT(i));
        w = r >> 16; h = r & 0xFFFF; levels = 1;
        pitch = KREG(K_TEX_CONTROL1(i)) >> 16;
        *rect = 1;
    }
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return NULL;
    *tw = w; *th = h;
    /* render-to-texture: sample the host surface */
    Surface *s = find_rt(addr);
    if (s) { surface_resolve(s); return s->srv; }

    uint32_t pal_addr = 0, pal_len = 0;
    uint32_t palette[256];
    if (f.kind == TF_I8) {
        uint32_t pw = KREG(K_TEX_PALETTE(i));
        pal_len = 256u >> ((pw >> 2) & 3);
        pal_addr = (nv2a_dma_base(KREG((pw & 1) ? K_DMA_B : K_DMA_A)) + (pw & ~0x3Fu)) & 0x03FFFFFF;
    }
    /* per-frame memo: the same binding within one frame reuses the entry without rehashing */
    uint32_t mslot = ((addr * 0x9E3779B1u) ^ (fmtw * 0x85EBCA77u) ^ (pal_addr * 0xC2B2AE3Du) ^ pitch) >> 18 & (TEX_MEMO - 1);
    TexMemo *mm = &tmemo[mslot];
    if (mm->frame == frame_no && mm->addr == addr && mm->fmt == fmtw && mm->pal_addr == pal_addr && mm->pitch == pitch &&
        mm->e && mm->e->srv && mm->e->addr == addr && mm->e->fmt == fmtw) {
        st_memo++;
        tex_last[i] = mm->e;
        return tex_srv(mm->e);
    }
    uint32_t nbytes = tex_bytes(f, w, h, levels, pitch);
    st_hash++; st_hashkb += nbytes >> 10;
    uint64_t hsh = hash_mem(addr, nbytes, 0xCBF29CE484222325ull);
    if (pal_len) hsh = hash_mem(pal_addr, pal_len * 4, hsh);
    uint32_t slot = (uint32_t)((hsh ^ addr * 0x9E3779B1u ^ fmtw) % TEX_CACHE);
    for (int probe = 0; probe < 8; probe++) {
        TexEntry *e = &tcache[(slot + probe) % TEX_CACHE];
        if (e->srv && e->hash == hsh && e->addr == addr && e->fmt == fmtw && e->pitch == pitch && e->w == w && e->h == h &&
            e->pal_addr == pal_addr && e->pal_len == pal_len) {
            e->last_frame = frame_no;
            mm->frame = frame_no; mm->addr = addr; mm->fmt = fmtw; mm->pal_addr = pal_addr; mm->pitch = pitch; mm->e = e;
            tex_last[i] = e;
            return tex_srv(e);
        }
    }
    st_miss++;
    /* miss: take an empty slot or the least recently used one in the probe window */
    TexEntry *v = &tcache[slot];
    for (int probe = 0; probe < 8; probe++) {
        TexEntry *e = &tcache[(slot + probe) % TEX_CACHE];
        if (!e->srv) { v = e; break; }
        if (e->last_frame < v->last_frame) v = e;
    }
    if (v->srv) { ID3D11ShaderResourceView_Release(v->srv); v->srv = NULL; }
    if (v->tex) { ID3D11Texture2D_Release(v->tex); v->tex = NULL; }
    if (pal_len) {
        for (uint32_t k = 0; k < 256; k++) {
            uint32_t c = k < pal_len ? RD32(pal_addr + k * 4) : 0;   /* A8R8G8B8 */
            palette[k] = ((c >> 16) & 0xFF) | (c & 0xFF00) | ((c & 0xFF) << 16) | (c & 0xFF000000u);
        }
    }
    v->addr = addr; v->fmt = fmtw; v->pitch = pitch; v->w = w; v->h = h; v->pal_addr = pal_addr; v->pal_len = pal_len;
    v->hash = hsh; v->last_frame = frame_no; v->hd = -1; v->hd_id = -1; v->key[0] = 0; v->made_frame = frame_no;
    v->has_mean = 0; v->cut = 0; memset(v->mask, 0, sizeof v->mask);
    if (f.kind == TF_I8 && pal_len && addr + (uint32_t)w * h <= RAM_SIZE) {   /* texel order does not matter for a mean */
        uint32_t hist[256] = {0};
        for (uint32_t k = 0; k < (uint32_t)w * h; k++) hist[g_mem[addr + k]]++;
        double sum[3] = {0, 0, 0};
        for (int k = 0; k < 256; k++) {
            double a = (palette[k] >> 24) / 255.0 * hist[k];
            sum[0] += (palette[k] & 0xFF) * a; sum[1] += ((palette[k] >> 8) & 0xFF) * a; sum[2] += ((palette[k] >> 16) & 0xFF) * a;
        }
        for (int k = 0; k < 3; k++) v->mean[k] = (float)(sum[k] / (255.0 * w * h));
        v->has_mean = 1;
    } else if (color == 0x06 && addr + (uint32_t)w * h * 4 <= RAM_SIZE) {      /* swizzled A8R8G8B8 */
        double sum[3] = {0, 0, 0};
        for (uint32_t k = 0; k < (uint32_t)w * h; k++) {
            uint32_t c = RD32(addr + k * 4); double a = (c >> 24) / 255.0;
            sum[0] += ((c >> 16) & 0xFF) * a; sum[1] += ((c >> 8) & 0xFF) * a; sum[2] += (c & 0xFF) * a;
        }
        for (int k = 0; k < 3; k++) v->mean[k] = (float)(sum[k] / (255.0 * w * h));
        v->has_mean = 1;
    }
    if (f.kind == TF_I8 && f.swizzled && pal_len && hdtex_enabled() && (addr & 0x03FFFFFF) + (uint32_t)w * h <= RAM_SIZE &&
        pal_addr + pal_len * 4 <= RAM_SIZE) {
        uint8_t *lin = malloc((size_t)w * h);
        uint32_t *xs = malloc(w * 4), *ys = malloc(h * 4);
        swizzle_tables(w, h, xs, ys);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) lin[y * w + x] = g_mem[addr + (xs[x] | ys[y])];
        v->hd = hdtex_find(lin, w, h, (const uint32_t *)(g_mem + pal_addr), pal_len);
        v->hd_id = v->hd;
        { extern char hdtex_last_key[48]; snprintf(v->key, sizeof v->key, "%s", hdtex_last_key); }
        free(lin); free(xs); free(ys);
    }
    if (f.kind == TF_I8 && f.swizzled) {   /* GT_TEXRAW=1: dump palettized textures (texture-pack research) */
        static int raw = -1, nraw;
        if (raw < 0) { const char *e = getenv("GT_TEXRAW"); raw = e && *e == '1'; }
        if (raw && nraw < 600) {
            char path[64];
            CreateDirectoryA("out\\texraw", NULL);
            snprintf(path, sizeof path, "out\\texraw\\%03d_%08X.bin", nraw++, addr);
            FILE *fp = fopen(path, "wb");
            if (fp) {   /* w, h, pal_len, then linear (unswizzled) indices, then the raw A8R8G8B8 palette */
                uint32_t hdr[3] = {(uint32_t)w, (uint32_t)h, pal_len};
                fwrite(hdr, 4, 3, fp);
                uint32_t *xs = malloc(w * 4), *ys = malloc(h * 4);
                swizzle_tables(w, h, xs, ys);
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++) fputc(g_mem[(addr & 0x03FFFFFF) + (xs[x] | ys[y])], fp);
                free(xs); free(ys);
                fwrite(g_mem + pal_addr, 4, pal_len, fp);
                fclose(fp);
            }
        }
    }
    v->srv = create_texture(v, f, levels, palette);
    tex_last[i] = v;
    mm->frame = frame_no; mm->addr = addr; mm->fmt = fmtw; mm->pal_addr = pal_addr; mm->pitch = pitch; mm->e = v;
    return tex_srv(v);
}

static D3D11_TEXTURE_ADDRESS_MODE addr_mode(uint32_t m) {
    switch (m) {
    case 1: return D3D11_TEXTURE_ADDRESS_WRAP;
    case 2: return D3D11_TEXTURE_ADDRESS_MIRROR;
    case 4: return D3D11_TEXTURE_ADDRESS_BORDER;
    default: return D3D11_TEXTURE_ADDRESS_CLAMP;
    }
}

typedef struct { uint32_t address, filter, border; ID3D11SamplerState *s; } SamplerEntry;
static SamplerEntry samplers[64]; static int n_samplers;

static ID3D11SamplerState *get_sampler(int i, int clamp) {
    uint32_t a = clamp ? 0x030303 : KREG(K_TEX_ADDRESS(i)), f = KREG(K_TEX_FILTER(i)) & 0x0FFF0000u, b = KREG(K_TEX_BORDER(i));
    for (int k = 0; k < n_samplers; k++)
        if (samplers[k].address == a && samplers[k].filter == f && samplers[k].border == b) return samplers[k].s;
    uint32_t mn = (f >> 16) & 0xFF, mg = (f >> 24) & 0xF;
    int min_lin = mn == 2 || mn == 4 || mn == 6 || mn == 7, mag_lin = mg != 1, mip_lin = mn == 5 || mn == 6, mips = mn >= 3 && mn <= 6;
    D3D11_SAMPLER_DESC d = {0};
    d.Filter = (D3D11_FILTER)((min_lin ? 0x10 : 0) | (mag_lin ? 0x4 : 0) | (mip_lin ? 0x1 : 0));
    d.AddressU = addr_mode(a & 0xF); d.AddressV = addr_mode((a >> 8) & 0xF); d.AddressW = addr_mode((a >> 16) & 0xF);
    d.MaxAnisotropy = 1;
    if (g_aniso > 1 && min_lin && mag_lin && mips) { d.Filter = D3D11_FILTER_ANISOTROPIC; d.MaxAnisotropy = g_aniso; }
    if (mips) d.MipLODBias = g_mipbias;
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    d.BorderColor[0] = ((b >> 16) & 0xFF) / 255.f; d.BorderColor[1] = ((b >> 8) & 0xFF) / 255.f;
    d.BorderColor[2] = (b & 0xFF) / 255.f; d.BorderColor[3] = (b >> 24) / 255.f;
    d.MinLOD = 0; d.MaxLOD = mips ? D3D11_FLOAT32_MAX : 0;
    ID3D11SamplerState *s = NULL;
    ID3D11Device_CreateSamplerState(dev, &d, &s);
    if (n_samplers < 64) { samplers[n_samplers].address = a; samplers[n_samplers].filter = f; samplers[n_samplers].border = b; samplers[n_samplers++].s = s; }
    return s;
}

/* ---------------- register combiners -> HLSL ---------------- */

typedef struct {
    uint32_t ctl, cicw[8], cocw[8], aicw[8], aocw[8], fcw0, fcw1;
    uint8_t stage[4];   /* 0 none, 1 2D, 2 2D rect (unnormalized), 3 pass-through */
} PsKey;

typedef struct { PsKey key; ID3D11PixelShader *ps; } PsEntry;
static PsEntry *ps_cache; static int n_ps, cap_ps;

static const char *reg_name(int r) {
    static const char *n[16] = {"zero", "c0", "c1", "fg", "v0", "v1", "zero", "zero",
                                "t0", "t1", "t2", "t3", "r0", "r1", "sum", "ef"};
    return n[r & 15];
}

/* Combiner input expression. alpha_portion selects .b/.a reads instead of .rgb/.aaa. */
static void input_expr(char *o, size_t n, uint32_t b, int alpha_portion) {
    const char *r = reg_name(b & 15);
    char src[32];
    if (alpha_portion) snprintf(src, sizeof src, "%s.%s", r, (b & 0x10) ? "a" : "b");
    else snprintf(src, sizeof src, "%s.%s", r, (b & 0x10) ? "aaa" : "rgb");
    switch ((b >> 5) & 7) {
    case 0: snprintf(o, n, "saturate(%s)", src); break;
    case 1: snprintf(o, n, "(1 - saturate(%s))", src); break;
    case 2: snprintf(o, n, "(2 * saturate(%s) - 1)", src); break;
    case 3: snprintf(o, n, "(1 - 2 * saturate(%s))", src); break;
    case 4: snprintf(o, n, "(saturate(%s) - 0.5)", src); break;
    case 5: snprintf(o, n, "(0.5 - saturate(%s))", src); break;
    case 6: snprintf(o, n, "(%s)", src); break;
    default: snprintf(o, n, "(-%s)", src); break;
    }
}

static const char *out_op(uint32_t ocw) {
    /* bit 15 bias, bits 17:16 scale (0 x1, 1 x2, 2 x4, 3 x0.5) */
    static const char *ops[8] = {"(x)", "(x*2)", "(x*4)", "(x*0.5)", "(x-0.5)", "((x-0.5)*2)", "((x-0.5)*4)", "((x-0.5)*0.5)"};
    return ops[((ocw >> 16) & 3) | ((ocw >> 13) & 4)];
}

typedef struct { char *p; size_t n, cap; } Str;
static void sp(Str *s, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int k = vsnprintf(s->p + s->n, s->cap - s->n, fmt, ap);
        va_end(ap);
        if (k >= 0 && s->n + (size_t)k < s->cap) { s->n += k; return; }
        s->cap = s->cap ? s->cap * 2 : 8192;
        s->p = realloc(s->p, s->cap);
    }
}

static void emit_op(Str *s, const char *dst, const char *x, uint32_t ocw) {
    char buf[256];
    const char *op = out_op(ocw);
    /* substitute x in op */
    size_t k = 0;
    for (const char *q = op; *q && k < sizeof buf - 64; q++) {
        if (*q == 'x') k += snprintf(buf + k, sizeof buf - k, "%s", x);
        else buf[k++] = *q;
    }
    buf[k] = 0;
    sp(s, "  %s = clamp(%s, -1, 1);\n", dst, buf);
}

static char *gen_ps(const PsKey *k) {
    Str s = {0};
    sp(&s, "Texture2D tx0:register(t0); Texture2D tx1:register(t1); Texture2D tx2:register(t2); Texture2D tx3:register(t3);\n"
           "SamplerState sm0:register(s0); SamplerState sm1:register(s1); SamplerState sm2:register(s2); SamplerState sm3:register(s3);\n"
           "cbuffer P:register(b0) { float4 C0[8]; float4 C1[8]; float4 fogc; float4 at; float4 tsz[4]; float4 rea; float4 fgz; }; Texture2D fgt:register(t7);\n"
           "struct PI { float4 pos:SV_Position; float4 d:COLOR0; float4 s:COLOR1; float4 t0:TEXCOORD0; float4 t1:TEXCOORD1;\n"
           "            float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; float fog:FOG; };\n"
           "struct PO { float4 c:SV_Target0; float4 m:SV_Target1; float4 r:SV_Target2; };\n"
           "PO main(PI i) {\n"
           "  float4 zero = 0, fg = float4(fogc.rgb, i.fog), v0 = i.d, v1 = i.s;\n"
           "  float4 c0 = C0[0], c1 = C1[0];\n");
    for (int t = 0; t < 4; t++) {
        switch (k->stage[t]) {
        case 1: sp(&s, "  float4 t%d = tx%d.Sample(sm%d, i.t%d.xy / (i.t%d.w != 0 ? i.t%d.w : 1));\n", t, t, t, t, t, t); break;
        case 2: sp(&s, "  float4 t%d = tx%d.Sample(sm%d, i.t%d.xy / (i.t%d.w != 0 ? i.t%d.w : 1) * tsz[%d].xy);\n", t, t, t, t, t, t, t); break;
        case 3: sp(&s, "  float4 t%d = saturate(i.t%d);\n", t, t); break;
        default: sp(&s, "  float4 t%d = 0;\n", t); break;
        }
    }
    sp(&s, "  float4 r0 = float4(0, 0, 0, t0.a), r1 = 0, sum = 0, ef = 0;\n");
    int count = k->ctl & 0xFF;
    if (count > 8) count = 8;
    for (int st = 0; st < count; st++) {
        uint32_t ci = k->cicw[st], co = k->cocw[st], ai = k->aicw[st], ao = k->aocw[st];
        char A[96], B[96], C[96], D[96];
        sp(&s, "  {\n");
        if (k->ctl & 0x1000) sp(&s, "  c0 = C0[%d];\n", st);
        if (k->ctl & 0x10000) sp(&s, "  c1 = C1[%d];\n", st);
        /* color portion */
        input_expr(A, sizeof A, ci >> 24, 0); input_expr(B, sizeof B, (ci >> 16) & 0xFF, 0);
        input_expr(C, sizeof C, (ci >> 8) & 0xFF, 0); input_expr(D, sizeof D, ci & 0xFF, 0);
        sp(&s, "  float3 cab = %s, ccd = %s, csum;\n", (co & 0x2000) ? "0" : "0", "0");
        if (co & 0x2000) sp(&s, "  cab = dot(%s, %s).xxx;\n", A, B); else sp(&s, "  cab = %s * %s;\n", A, B);
        if (co & 0x1000) sp(&s, "  ccd = dot(%s, %s).xxx;\n", C, D); else sp(&s, "  ccd = %s * %s;\n", C, D);
        if (co & 0x4000) sp(&s, "  csum = r0.a >= 0.5 ? ccd : cab;\n"); else sp(&s, "  csum = cab + ccd;\n");
        emit_op(&s, "cab", "cab", co); emit_op(&s, "ccd", "ccd", co); emit_op(&s, "csum", "csum", co);
        /* alpha portion */
        input_expr(A, sizeof A, ai >> 24, 1); input_expr(B, sizeof B, (ai >> 16) & 0xFF, 1);
        input_expr(C, sizeof C, (ai >> 8) & 0xFF, 1); input_expr(D, sizeof D, ai & 0xFF, 1);
        sp(&s, "  float aab = %s * %s, acd = %s * %s, asum;\n", A, B, C, D);
        if (ao & 0x4000) sp(&s, "  asum = r0.a >= 0.5 ? acd : aab;\n"); else sp(&s, "  asum = aab + acd;\n");
        emit_op(&s, "aab", "aab", ao); emit_op(&s, "acd", "acd", ao); emit_op(&s, "asum", "asum", ao);
        /* writes (outputs computed first, then stored) */
        uint32_t cd_dst = co & 15, ab_dst = (co >> 4) & 15, sum_dst = (co >> 8) & 15;
        if (cd_dst) sp(&s, "  %s.rgb = ccd;\n", reg_name(cd_dst));
        if (ab_dst) sp(&s, "  %s.rgb = cab;\n", reg_name(ab_dst));
        if (sum_dst) sp(&s, "  %s.rgb = csum;\n", reg_name(sum_dst));
        uint32_t acd_dst = ao & 15, aab_dst = (ao >> 4) & 15, asum_dst = (ao >> 8) & 15;
        if (acd_dst) sp(&s, "  %s.a = acd;\n", reg_name(acd_dst));
        if (aab_dst) sp(&s, "  %s.a = aab;\n", reg_name(aab_dst));
        if (asum_dst) sp(&s, "  %s.a = asum;\n", reg_name(asum_dst));
        if ((co & 0x80000) && ab_dst) sp(&s, "  %s.a = cab.b;\n", reg_name(ab_dst));    /* AB blue to alpha */
        if ((co & 0x40000) && cd_dst) sp(&s, "  %s.a = ccd.b;\n", reg_name(cd_dst));    /* CD blue to alpha */
        sp(&s, "  }\n");
    }
    /* final combiner: rgb = A*B + (1-A)*C + D, alpha = G; sum = r0 + v1, ef = E*F */
    uint32_t f0 = k->fcw0, f1 = k->fcw1;
    char A[96], B[96], C[96], D[96], E[96], F[96], G[96];
    sp(&s, "  sum.rgb = %s;\n", (f1 & 0x80) ? "saturate(r0.rgb + v1.rgb)" : "r0.rgb + v1.rgb");
    input_expr(E, sizeof E, f1 >> 24, 0); input_expr(F, sizeof F, (f1 >> 16) & 0xFF, 0);
    sp(&s, "  ef.rgb = %s * %s;\n", E, F);
    input_expr(A, sizeof A, f0 >> 24, 0); input_expr(B, sizeof B, (f0 >> 16) & 0xFF, 0);
    input_expr(C, sizeof C, (f0 >> 8) & 0xFF, 0); input_expr(D, sizeof D, f0 & 0xFF, 0);
    input_expr(G, sizeof G, (f1 >> 8) & 0xFF, 1);
    sp(&s, "  float4 o;\n  o.rgb = saturate(%s * %s + (1 - %s) * %s + %s);\n  o.a = saturate(%s);\n", A, B, A, C, D, G);
    sp(&s, "  if (at.z > 0) {\n"
           "    float a = round(o.a * 255), r = at.x; int f = (int)at.y; bool p = true;\n"
           "    if (f == 0) p = false; else if (f == 1) p = a < r; else if (f == 2) p = a == r; else if (f == 3) p = a <= r;\n"
           "    else if (f == 4) p = a > r; else if (f == 5) p = a != r; else if (f == 6) p = a >= r;\n"
           "    if (!p) discard;\n"
           "  }\n"
           "  o.a *= at.w;\n"
           "  if (fgz.z > 0) { float2 q = i.pos.xy * fgz.xy - 0.5, f = frac(q); int3 b = int3(int2(floor(q)), 0);\n"      /* drawn after the fog pass */
           "    float4 fg = lerp(lerp(fgt.Load(b), fgt.Load(b + int3(1, 0, 0)), f.x), lerp(fgt.Load(b + int3(0, 1, 0)), fgt.Load(b + int3(1, 1, 0)), f.x), f.y);\n"
           "    o.rgb = o.rgb * fg.a + (fgz.z > 1 ? 0 : fg.rgb); }\n"
           "  PO po; po.c = o; po.m = float4(dot(t0.rgb, float3(0.299, 0.587, 0.114)), 1, 0, o.a);\n"
           "  float ra = rea.x == 0 ? 1 : rea.x == 2 ? max(o.r, max(o.g, o.b)) * (rea.y ? o.a : 1) : o.a; po.r = float4(rea.zzz * ra, ra);\n"
           "  return po;\n}\n");
    return s.p;
}

static ID3D11PixelShader *get_ps(const PsKey *k) {
    for (int i = 0; i < n_ps; i++) if (!memcmp(&ps_cache[i].key, k, sizeof *k)) return ps_cache[i].ps;
    char *src = gen_ps(k);
    ID3DBlob *b = compile(src, "ps_5_0");
    ID3D11PixelShader *ps = NULL;
    if (b) {
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps);
        ID3D10Blob_Release(b);
    }
    if (getenv("GT_PSDUMP")) LOG("[gpu] pixel shader %d:\n%s\n", n_ps, src);
    free(src);
    if (n_ps == cap_ps) { cap_ps = cap_ps ? cap_ps * 2 : 64; ps_cache = realloc(ps_cache, cap_ps * sizeof *ps_cache); }
    ps_cache[n_ps].key = *k; ps_cache[n_ps].ps = ps;
    n_ps++;
    LOG("[gpu] pixel shader %d (combiner stages %u)\n", n_ps, k->ctl & 0xFF);
    return ps;
}

/* ---------------- fixed-function state ---------------- */

static D3D11_BLEND blend_factor(uint32_t v, int alpha) {
    switch (v) {
    case 0x0000: return D3D11_BLEND_ZERO;
    case 0x0001: return D3D11_BLEND_ONE;
    case 0x0300: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x0301: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x0302: return D3D11_BLEND_SRC_ALPHA;
    case 0x0303: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x0304: return D3D11_BLEND_DEST_ALPHA;
    case 0x0305: return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x0306: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x0307: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x0308: return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default: return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND_OP blend_op(uint32_t v) {
    switch (v) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    default: return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_COMPARISON_FUNC cmp_func(uint32_t v) { return (D3D11_COMPARISON_FUNC)(((v - 0x200) & 7) + 1); }

static D3D11_STENCIL_OP stencil_op(uint32_t v) {
    switch (v) {
    case 0x0000: return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default: return D3D11_STENCIL_OP_KEEP;
    }
}

typedef struct { uint32_t key[8]; void *obj; } StateEntry;
static StateEntry blend_states[256], depth_states[256], rast_states[64];
static int n_blend, n_depth, n_rast;

static void *find_state(StateEntry *t, int n, const uint32_t *key) {
    for (int i = 0; i < n; i++) if (!memcmp(t[i].key, key, 32)) return t[i].obj;
    return NULL;
}
static void add_state(StateEntry *t, int *n, int cap, const uint32_t *key, void *obj) {
    if (*n < cap) { memcpy(t[*n].key, key, 32); t[*n].obj = obj; (*n)++; }
}

static void apply_states(void) {
    /* blend */
    uint32_t bk[8] = {KREG(K_BLEND_EN) & 1, KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), KREG(K_BLEND_EQUATION), KREG(K_COLOR_MASK)};
    ID3D11BlendState *bs = find_state(blend_states, n_blend, bk);
    if (!bs) {
        D3D11_BLEND_DESC d = {0};
        D3D11_RENDER_TARGET_BLEND_DESC *r = &d.RenderTarget[0];
        r->BlendEnable = bk[0];
        r->SrcBlend = blend_factor(bk[1], 0); r->DestBlend = blend_factor(bk[2], 0);
        r->SrcBlendAlpha = blend_factor(bk[1], 1); r->DestBlendAlpha = blend_factor(bk[2], 1);
        r->BlendOp = r->BlendOpAlpha = blend_op(bk[3]);
        uint32_t m = bk[4];
        /* B8G8R8A8 target: write mask bits are R=1 G=2 B=4 A=8 */
        r->RenderTargetWriteMask = ((m >> 16) & 1 ? 1 : 0) | ((m >> 8) & 1 ? 2 : 0) | (m & 1 ? 4 : 0) | ((m >> 24) & 1 ? 8 : 0);
        /* target 1 = material buffer (scene effects): blended like the colour (the game keeps blending on for the
         * world, PS2 style), but additive draws (glows, flames) and masked-colour draws leave it alone */
        d.IndependentBlendEnable = TRUE;
        d.RenderTarget[1] = *r;
        d.RenderTarget[1].RenderTargetWriteMask = (bk[0] && bk[2] == 1) || (r->RenderTargetWriteMask & 7) != 7 ? 0 : D3D11_COLOR_WRITE_ENABLE_ALL;
        /* target 2 = see-through amount (FSR 3): r over what is there, weighted with its own alpha */
        D3D11_RENDER_TARGET_BLEND_DESC *q = &d.RenderTarget[2];
        q->BlendEnable = TRUE; q->SrcBlend = q->SrcBlendAlpha = D3D11_BLEND_ONE; q->DestBlend = q->DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        q->BlendOp = q->BlendOpAlpha = D3D11_BLEND_OP_ADD;
        q->RenderTargetWriteMask = (r->RenderTargetWriteMask & 7) ? D3D11_COLOR_WRITE_ENABLE_ALL : 0;
        ID3D11Device_CreateBlendState(dev, &d, &bs);
        add_state(blend_states, &n_blend, 256, bk, bs);
    }
    uint32_t bc = KREG(K_BLEND_COLOR);
    float bf[4] = {((bc >> 16) & 0xFF) / 255.f, ((bc >> 8) & 0xFF) / 255.f, (bc & 0xFF) / 255.f, (bc >> 24) / 255.f};
    if (dc.bs != bs || dc.blend_color != bc) { DC_RAW(OMSetBlendState, bs, bf, 0xFFFFFFFF); dc.bs = bs; dc.blend_color = bc; }

    /* depth / stencil */
    int has_z = cur_zs != NULL;
    uint32_t dk[8] = {has_z && (KREG(K_DEPTH_TEST_EN) & 1), KREG(K_DEPTH_FUNC), KREG(K_DEPTH_MASK) & 1,
                      has_z && (KREG(K_STENCIL_TEST_EN) & 1), KREG(K_STENCIL_FUNC) | KREG(K_STENCIL_FMASK) << 16,
                      KREG(K_STENCIL_MASK), KREG(K_STENCIL_OP_FAIL) | KREG(K_STENCIL_OP_ZFAIL) << 16, KREG(K_STENCIL_OP_ZPASS)};
    ID3D11DepthStencilState *ds = find_state(depth_states, n_depth, dk);
    if (!ds) {
        D3D11_DEPTH_STENCIL_DESC d = {0};
        d.DepthEnable = dk[0];
        d.DepthWriteMask = dk[2] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = cmp_func(dk[1]);
        d.StencilEnable = dk[3];
        d.StencilReadMask = (UINT8)(dk[4] >> 16);
        d.StencilWriteMask = (UINT8)dk[5];
        d.FrontFace.StencilFunc = cmp_func(dk[4] & 0xFFFF);
        d.FrontFace.StencilFailOp = stencil_op(dk[6] & 0xFFFF);
        d.FrontFace.StencilDepthFailOp = stencil_op(dk[6] >> 16);
        d.FrontFace.StencilPassOp = stencil_op(dk[7]);
        d.BackFace = d.FrontFace;
        ID3D11Device_CreateDepthStencilState(dev, &d, &ds);
        add_state(depth_states, &n_depth, 256, dk, ds);
    }
    UINT sref = KREG(K_STENCIL_REF) & 0xFF;
    if (dc.ds != ds || dc.sref != sref) { DC_RAW(OMSetDepthStencilState, ds, sref); dc.ds = ds; dc.sref = sref; }

    /* rasterizer. GT_CULL=0 disables culling, GT_CULLFLIP=1 inverts the winding convention (debug). */
    static int cull_on = -1, cull_flip;
    if (cull_on < 0) {
        const char *e = getenv("GT_CULL"); cull_on = !(e && *e == '0');
        e = getenv("GT_CULLFLIP"); cull_flip = e && *e == '1';
    }
    uint32_t ff = KREG(K_FRONT_FACE) ? KREG(K_FRONT_FACE) : 0x900;
    uint32_t rk[8] = {cull_on && (KREG(K_CULL_EN) & 1), KREG(K_CULL_FACE), ff, g_zoom > 1.0f};
    ID3D11RasterizerState *rs = find_state(rast_states, n_rast, rk);
    if (!rs) {
        D3D11_RASTERIZER_DESC d = {0};
        d.FillMode = D3D11_FILL_SOLID; { extern float g_cull_far; d.DepthClipEnable = g_cull_far <= 1.0f && !rk[3]; }   /* longer draw distance or camera zoom: no far clip */ d.ScissorEnable = FALSE;
        d.CullMode = !rk[0] ? D3D11_CULL_NONE : rk[1] == 0x404 ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
        d.FrontCounterClockwise = (ff == 0x901) ^ cull_flip;
        ID3D11Device_CreateRasterizerState(dev, &d, &rs);
        add_state(rast_states, &n_rast, 64, rk, rs);
    }
    if (dc.rs != rs) { DC_RAW(RSSetState, rs); dc.rs = rs; }
}

static void argb_to_f4(uint32_t c, float *o) {
    o[0] = ((c >> 16) & 0xFF) / 255.f; o[1] = ((c >> 8) & 0xFF) / 255.f; o[2] = (c & 0xFF) / 255.f; o[3] = (c >> 24) / 255.f;
}

/* ---------------- draw ---------------- */

/* Vertices and indices into the ring: first index and base vertex for DrawIndexed (both buffers bound at offset 0). */
static int geom_push(const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, float gain, UINT *first, INT *base) {
    UINT vbytes = nv * sizeof(KVertex), need = vbytes + ((ni * 4 + (UINT)sizeof(KVertex) - 1) & ~((UINT)sizeof(KVertex) - 1));
    D3D11_MAPPED_SUBRESOURCE m;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (vbuf_pos + need > VBUF_SIZE) { vbuf_pos = 0; mode = D3D11_MAP_WRITE_DISCARD; }
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vbuf, 0, mode, 0, &m))) return 0;
    KVertex *o = (KVertex *)((uint8_t *)m.pData + vbuf_pos);
    if (gain == 1.0f) memcpy(o, v, vbytes);
    else for (uint32_t i = 0; i < nv; i++) {
        KVertex t = v[i];
        for (int k = 0; k < 3; k++) t.a[3][k] *= gain;
        o[i] = t;
    }
    memcpy(o + nv, idx, ni * 4);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vbuf, 0);
    *base = (INT)(vbuf_pos / sizeof(KVertex)); *first = (vbuf_pos + vbytes) / 4;
    vbuf_pos += need;
    return 1;
}

/* Camera zoom out (GT_ZOOM = percent, 100..150): in a level, the perspective draws of the main 640x480 target get a
 * shorter focal length around the projection centre, like a wider field of view. comp_load() makes the matrix of each
 * draw once (g_comp); every reader of the composite matrix uses it, so lights, fog, ray tracing, motion vectors and
 * stains see the same camera. The game's culling is widened to match (g_cull_zoom, lift.py patch on 94A80). */
extern int gpu_scene_draws, g_rs_gen;
static void zoom_frame(void) {
    static int pct = -1, gen;
    if (pct < 0 || gen != g_rs_gen) { gen = g_rs_gen; const char *e = getenv("GT_ZOOM"); pct = e ? atoi(e) : 100; if (pct < 100) pct = 100; if (pct > 200) pct = 200; }
    float y;
    float z = pct > 100 && gpu_scene_draws >= 300 && hud_players_floor(&y) ? pct / 100.0f : 1.0f;
    if (z != g_zoom) LOG("[gpu] camera zoom %.2f\n", z);
    g_zoom = z;
    static int cull = -1; if (cull < 0) { const char *e = getenv("GT_ZOOMCULL"); cull = !(e && *e == '0'); }   /* GT_ZOOMCULL=0: debug, culling not widened */
    extern float g_cull_zoom; g_cull_zoom = cull ? 1.0f / z : 1.0f;
}
static void comp_load(void) {
    float *M = g_comp;
    for (int i = 0; i < 16; i++) M[i] = kf(K_COMPOSITE + i * 4);
    if (g_zoom == 1.0f || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return;
    float s2 = M[12] * M[12] + M[13] * M[13] + M[14] * M[14];
    if (s2 < 1e-12f) return;
    float bx = (M[0] * M[12] + M[1] * M[13] + M[2] * M[14]) / s2, by = (M[4] * M[12] + M[5] * M[13] + M[6] * M[14]) / s2;
    float k = 1.0f / g_zoom;
    for (int j = 0; j < 4; j++) {   /* screen x' = centre + (x - centre) / zoom */
        M[j] = M[j] * k + bx * (1 - k) * M[12 + j];
        M[4 + j] = M[4 + j] * k + by * (1 - k) * M[12 + j];
    }
}
static int mv_on_draw(void);
static int up_before(int effects_done);
static void mv_draw_again(uint32_t ni, UINT first, INT base);
static void mv_rec_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, TexEntry *t, ID3D11ShaderResourceView *srv, int tw, int th);
int gpu_scene_draws;   /* 3D draws of the frame being shown: menus and the character select have few, a level thousands */
static int scene_cnt;
/* A 2D draw that shows its texture once (coordinates within 0..1) is clamped, also when the game asks for wrap: the title
 * pictures are made of tiles, and at their borders the filter and MSAA would read the opposite side (dark lines). */
static int one_tile(int t, const KVertex *v, uint32_t nv) {
    if (kf(K_COMPOSITE + 48) != 0.0f || kf(K_COMPOSITE + 52) != 0.0f || kf(K_COMPOSITE + 56) != 0.0f || (KREG(K_TEXMAT_EN + t * 4) & 1)) return 0;
    for (uint32_t i = 0; i < nv; i++) {
        const float *c = v[i].a[9 + t];
        if (!(c[0] >= 0 && c[0] <= 1 && c[1] >= 0 && c[1] <= 1 && (c[3] == 1 || c[3] == 0))) return 0;
    }
    return 1;
}

static void draw_impl(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    st_draws++; st_verts += nv;
    static int nodraw = -1;
    if (nodraw < 0) { const char *e = getenv("GT_NODRAW"); nodraw = e && *e && *e != '0'; }
    if (nodraw || !ready() || !ni) return;
    {   /* Cinematic letterbox: the game frames some moments (Sumner speaking in the Tower, the crystals at the start)
         * with full-width black bars, an 8x8 black texture blitted over the top / bottom of the 4:3 screen; nothing
         * is drawn in them. On a wide screen they are boxes floating over the picture: dropped. Matched: a 2D (ortho)
         * textured quad, all four vertices black (<= 0.02), spanning the full width and touching exactly one of the top or
         * bottom edges (a full-screen black fade touches both and stays), and only after a 3D scene (300+ 3D draws
         * so far this frame): 2D screens such as name entry keep their black boxes. GT_LETTERBOX=1 keeps them all. */
        static int keep = -1, keep_gen; extern int g_rs_gen;
        if (keep < 0 || keep_gen != g_rs_gen) { keep_gen = g_rs_gen; const char *e = getenv("GT_LETTERBOX"); keep = e && atoi(e) ? 1 : 0; }
        if (!keep && scene_cnt >= 300 && nv == 4 && kf(K_COMPOSITE + 56) == 0.0f && kf(K_COMPOSITE + 48) == 0.0f && kf(K_COMPOSITE + 52) == 0.0f) {
            float x0 = 9, x1 = -9, y0 = 9, y1 = -9; int black = 1;
            for (int k = 0; k < 4; k++) {
                float x = v[k].a[0][0], y = v[k].a[0][1];
                x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1; y0 = y < y0 ? y : y0; y1 = y > y1 ? y : y1;
                if (v[k].a[3][0] > 0.02f || v[k].a[3][1] > 0.02f || v[k].a[3][2] > 0.02f) black = 0;   /* the game sends 1/255 */
            }
            if (black && x0 <= -0.99f && x1 >= 0.99f && ((y1 >= 0.99f) != (y0 <= -0.99f)) && y1 - y0 < 0.5f) {
                static int logged;
                if (!logged++) LOG("[gpu] letterbox bar dropped (y %.3f..%.3f); GT_LETTERBOX=1 keeps them\n", y0, y1);
                return;
            }
        }
    }
    {   /* GT_SKIPCOMB2=1 (debug): skip draws with 2+ combiner stages whose stage-1 palette is at GT_SKIPPAL (hex) */
        static int sk = -1; static uint32_t skpal;
        if (sk < 0) { const char *e = getenv("GT_SKIPPAL"); sk = e != NULL; skpal = e ? (uint32_t)strtoul(e, NULL, 16) : 0; }
        if (sk && (KREG(K_COMB_CONTROL) & 0xFF) >= 2) {
            uint32_t pw = KREG(K_TEX_PALETTE(1));
            uint32_t pa = (nv2a_dma_base(KREG((pw & 1) ? K_DMA_B : K_DMA_A)) + (pw & ~0x3Fu)) & 0x03FFFFFF;
            if (pa == skpal) return;
        }
    }
    if ((KREG(K_TRANSFORM_MODE) & 3) == 2) {
        static int warned;
        if (!warned++) LOG("[gpu] vertex programs not implemented; skipping draws\n");
        return;
    }
    if (KREG(K_LIGHTING_EN) & 1) {
        static int warned;
        if (!warned++) LOG("[gpu] fixed-function lighting not implemented (using vertex diffuse)\n");
    }
    if (KREG(K_FOG_ENABLE) & 1) {
        static int warned;
        if (!warned++) LOG("[gpu] fog not implemented (mode %X gen %X color %08X)\n", KREG(K_FOG_MODE),
                           KREG(K_FOG_GEN_MODE), KREG(K_FOG_COLOR));
    }
    if ((size_t)nv * sizeof(KVertex) + (size_t)ni * 4 + sizeof(KVertex) > VBUF_SIZE) return;
    bind_targets();
    comp_load();
    {   /* perspective draws of this frame (the w row of the composite matrix is not constant) */
        float a = kf(K_COMPOSITE + 48), b = kf(K_COMPOSITE + 52), c = kf(K_COMPOSITE + 56);
        if (a * a + b * b + c * c > 1e-12f) scene_cnt++;
    }
    if (up_before(0)) { dc_gen++; bind_targets(); }
    if (gore_on_draw(nv)) { dc_gen++; bind_targets(); }
    if (fx_on_draw(v, nv)) { dc_gen++; bind_targets(); }
    if (up_before(1)) { dc_gen++; bind_targets(); }
    if (mv_on_draw()) { dc_gen++; bind_targets(); }
    {   /* GT_DRAWSTACK=texaddr: for draws with that stage-0 texture, log (every 2 s) the guest stack's likely return
         * addresses (.text values from the current guest thread's esp upward; X86Context is GThread's first member) */
        static uint32_t ds = 1;
        static double last;
        if (ds == 1) { const char *e = getenv("GT_DRAWSTACK"); ds = e ? (uint32_t)strtoul(e, NULL, 16) : 0; }
        if (ds && KREG(K_TEX_OFFSET(0)) == ds && sched_current()) {
            double now = sched_now_100ns() / 1e7;
            if (now - last > 2.0) {
                last = now;
                X86Context *gc = (X86Context *)sched_current();
                char buf[512];
                int n = 0, k = 0;
                for (uint32_t a = gc->esp; a < gc->esp + 0x800 && k < 20; a += 4) {
                    uint32_t v = RD32(a);
                    if (v >= 0x11000 && v < 0xB0000 && g_mem[v - 5] == 0xE8) { n += snprintf(buf + n, sizeof buf - n, " %X", v); k++; }
                }
                LOG("[drawstack] t=%.1f esp %08X:%s\n", now, gc->esp, buf);
            }
        }
    }
    {   /* GT_DRAWLOG=N: log every draw of frame N (state + first vertex) */
        static int dl = -1;
        if (dl < 0) { const char *e = getenv("GT_DRAWLOG"); dl = e ? atoi(e) : 0; }
        static int dln = -1;
        if (dln < 0) { const char *e = getenv("GT_DRAWLOGN"); dln = e && atoi(e) > 0 ? atoi(e) : 1; }   /* frames logged */
        if (dl && (int)frame_no >= dl && (int)frame_no < dl + dln)
            LOG("[draw] f%u t%d nv %u ni %u v0 %.1f %.1f %.4f %.3f d %.2f %.2f %.2f %.2f uv %.3f %.3f | blend %X %X/%X ztest %X zf %X zm %X cmask %08X atest %X/%X/%X stencil %X prog %08X tex0 %08X fmt %08X comb %X c0 %08X cicw %08X cocw %08X\n",
                frame_no, topo, nv, ni, v[0].a[0][0], v[0].a[0][1], v[0].a[0][2], v[0].a[0][3], v[0].a[3][0], v[0].a[3][1],
                v[0].a[3][2], v[0].a[3][3], v[0].a[9][0], v[0].a[9][1], KREG(K_BLEND_EN), KREG(K_BLEND_SFACTOR),
                KREG(K_BLEND_DFACTOR), KREG(K_DEPTH_TEST_EN), KREG(K_DEPTH_FUNC), KREG(K_DEPTH_MASK), KREG(K_COLOR_MASK),
                KREG(K_ALPHA_TEST_EN), KREG(K_ALPHA_FUNC), KREG(K_ALPHA_REF), KREG(K_STENCIL_TEST_EN),
                KREG(K_SHADER_STAGE_PROG), KREG(K_TEX_OFFSET(0)), KREG(K_TEX_FORMAT(0)), KREG(K_COMB_CONTROL),
                KREG(K_COMB_FACTOR0), KREG(K_COMB_COLOR_ICW), KREG(K_COMB_COLOR_OCW));
        if (dl && (int)frame_no >= dl && (int)frame_no < dl + dln) {   /* every combiner stage, the final combiner and stage 1 texture */
            for (int st = 0; st < (int)(KREG(K_COMB_CONTROL) & 0xFF) && st < 8; st++)
                LOG("[draw] f%u   st%d f0 %08X f1 %08X cicw %08X cocw %08X aicw %08X aocw %08X\n", frame_no, st,
                    KREG(K_COMB_FACTOR0 + st * 4), KREG(K_COMB_FACTOR1 + st * 4), KREG(K_COMB_COLOR_ICW + st * 4),
                    KREG(K_COMB_COLOR_OCW + st * 4), KREG(K_COMB_ALPHA_ICW + st * 4), KREG(K_COMB_ALPHA_OCW + st * 4));
            {   float M[16], c[4]; for (int i = 0; i < 16; i++) M[i] = kf(K_COMPOSITE + i * 4);
                for (int r = 0; r < 4; r++) c[r] = M[r*4] * v[0].a[0][0] + M[r*4+1] * v[0].a[0][1] + M[r*4+2] * v[0].a[0][2] + M[r*4+3] * v[0].a[0][3];
                LOG("[draw] f%u   M %.3g %.3g %.3g %.3g / %.3g %.3g %.3g %.3g / %.3g %.3g %.3g %.3g / %.3g %.3g %.3g %.3g vp %.1f %.1f -> v0 px %.1f %.1f z %.4g w %.4g\n",
                    frame_no, M[0], M[1], M[2], M[3], M[4], M[5], M[6], M[7], M[8], M[9], M[10], M[11], M[12], M[13], M[14], M[15],
                    kf(K_VIEWPORT_OFFSET), kf(K_VIEWPORT_OFFSET + 4), c[3] ? c[0] / c[3] : 0, c[3] ? c[1] / c[3] : 0, c[2], c[3]); }
            if (nv <= 4) for (uint32_t k = 0; k < nv; k++)
                LOG("[draw] f%u   vtx%u %.7f %.7f %.6f %.3f uv %.5f %.5f d %.2f %.2f %.2f %.2f\n", frame_no, k, v[k].a[0][0], v[k].a[0][1], v[k].a[0][2], v[k].a[0][3],
                    v[k].a[9][0], v[k].a[9][1], v[k].a[3][0], v[k].a[3][1], v[k].a[3][2], v[k].a[3][3]);
            if (ni <= 6) LOG("[draw] f%u   idx %u %u %u %u %u %u\n", frame_no, idx ? idx[0] : 0, idx ? idx[1] : 0, idx ? idx[2] : 0, idx && ni > 3 ? idx[3] : 0, idx && ni > 4 ? idx[4] : 0, idx && ni > 5 ? idx[5] : 0);
            LOG("[draw] f%u   fcw0 %08X fcw1 %08X addr0 %08X filt0 %08X tex1 %08X fmt1 %08X spec %.2f %.2f %.2f %.2f\n", frame_no, KREG(K_COMB_SPECFOG_CW0),
                KREG(K_COMB_SPECFOG_CW1), KREG(K_TEX_ADDRESS(0)), KREG(K_TEX_FILTER(0)), KREG(K_TEX_OFFSET(1)), KREG(K_TEX_FORMAT(1)), v[0].a[4][0], v[0].a[4][1],
                v[0].a[4][2], v[0].a[4][3]);
            LOG("[draw] f%u   texgen1 %X %X %X %X vfmt10 %08X uv1 %.3f %.3f %.3f %.3f texmat1 %X normal-fmt %08X\n",
                frame_no, KREG(0x03D0), KREG(0x03D4), KREG(0x03D8), KREG(0x03DC), KREG(0x1760 + 10 * 4),
                v[0].a[10][0], v[0].a[10][1], v[0].a[10][2], v[0].a[10][3], KREG(K_TEXMAT_EN + 4), KREG(0x1760 + 2 * 4));
            for (int t = 0; t < 2; t++) {   /* palette of stages 0/1: first entries */
                uint32_t pw = KREG(K_TEX_PALETTE(t));
                uint32_t pa = (nv2a_dma_base(KREG((pw & 1) ? K_DMA_B : K_DMA_A)) + (pw & ~0x3Fu)) & 0x03FFFFFF;
                LOG("[draw] f%u   pal%d %08X: %08X %08X %08X %08X %08X %08X\n", frame_no, t, pa, RD32(pa), RD32(pa + 4),
                    RD32(pa + 8), RD32(pa + 12), RD32(pa + 64), RD32(pa + 128));
            }
        }
    }

    /* vertex constants */
    VSConst vc;
    memcpy(vc.M, g_comp, sizeof vc.M);
    float shift[2];
    up_shift(shift);
    vc.vp[0] = kf(K_VIEWPORT_OFFSET) + shift[0]; vc.vp[1] = kf(K_VIEWPORT_OFFSET + 4) + shift[1];
    vc.vp[2] = 2.0f / cur_rt->w; vc.vp[3] = 2.0f / cur_rt->h;
    uint32_t zfmt = (KREG(K_SURF_FORMAT) >> 4) & 0xF;
    vc.zs[0] = 1.0f / (zfmt == 1 ? 65535.0f : 16777215.0f); vc.zs[1] = 1.0f / cur_rt->k; vc.zs[2] = vc.zs[3] = 0;
    for (int s = 0; s < 4; s++) {
        vc.ten[s] = (KREG(K_TEXMAT_EN + s * 4) & 1) ? 1.f : 0.f;
        for (int j = 0; j < 16; j++) vc.T[s * 16 + j] = kf(K_TEXTURE_MATRIX + s * 64 + j * 4);
    }
    if (!dc.vc_ok || memcmp(&dc.vc, &vc, sizeof vc)) {
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)vs_cb, 0, NULL, &vc, 0, 0);
        dc.vc = vc; dc.vc_ok = 1;
    }

    /* textures + pixel shader key */
    PsKey key;
    memset(&key, 0, sizeof key);
    key.ctl = KREG(K_COMB_CONTROL);
    int count = key.ctl & 0xFF;
    if (count > 8) count = 8;
    for (int st = 0; st < count; st++) {
        key.cicw[st] = KREG(K_COMB_COLOR_ICW + st * 4); key.cocw[st] = KREG(K_COMB_COLOR_OCW + st * 4);
        key.aicw[st] = KREG(K_COMB_ALPHA_ICW + st * 4); key.aocw[st] = KREG(K_COMB_ALPHA_OCW + st * 4);
    }
    key.fcw0 = KREG(K_COMB_SPECFOG_CW0); key.fcw1 = KREG(K_COMB_SPECFOG_CW1);
    PSConst pc;
    memset(&pc, 0, sizeof pc);
    ID3D11ShaderResourceView *srvs[4] = {0};
    ID3D11SamplerState *smps[4] = {0};
    uint32_t prog = KREG(K_SHADER_STAGE_PROG);
    for (int t = 0; t < 4; t++) {
        uint32_t mode = (prog >> (t * 5)) & 31;
        if (!(KREG(K_TEX_CONTROL0(t)) & 0x40000000u) || mode == 0) continue;
        if (mode == 4) { key.stage[t] = 3; continue; }
        if (mode != 1) {
            static uint32_t warned;
            if (!(warned & (1u << mode))) { warned |= 1u << mode; LOG("[gpu] shader stage mode %u not implemented\n", mode); }
            continue;
        }
        int rect = 0, tw = 1, th = 1;
        srvs[t] = get_texture(t, &rect, &tw, &th);
        if (!srvs[t]) continue;
        smps[t] = get_sampler(t, !rect && one_tile(t, v, nv));
        key.stage[t] = rect ? 2 : 1;
        pc.tsz[t][0] = 1.0f / tw; pc.tsz[t][1] = 1.0f / th;
    }
    fx_rt_draw(topo, v, nv, idx, ni, srvs[0] && tex_last[0] && tex_last[0]->cut ? tex_last[0]->mask : NULL,
               key.stage[0] == 2 ? (int)(1 / pc.tsz[0][0] + 0.5f) : 1, key.stage[0] == 2 ? (int)(1 / pc.tsz[0][1] + 0.5f) : 1);
    mv_rec_draw(topo, v, nv, idx, ni, srvs[0] ? tex_last[0] : NULL, srvs[0], key.stage[0] == 2 ? (int)(1 / pc.tsz[0][0] + 0.5f) : 1,
                key.stage[0] == 2 ? (int)(1 / pc.tsz[0][1] + 0.5f) : 1);
    fx_light_draw(v, nv, srvs[0] && tex_last[0] && tex_last[0]->has_mean ? tex_last[0]->mean : NULL);
    {   /* GT_SKIPTEX=prefix,prefix (debug): skip draws whose pack key starts with one of them */
        static char list[256]; static int init;
        if (!init) { init = 1; const char *e = getenv("GT_SKIPTEX"); if (e) snprintf(list, sizeof list, "%s", e); }
        TexEntry *t = srvs[0] ? tex_last[0] : NULL;
        if (list[0] && t && t->key[0]) {
            const char *b = t->key;
            for (const char *q = list; *q; ) {
                const char *c = strchr(q, ','); size_t L = c ? (size_t)(c - q) : strlen(q);
                if (L && !strncmp(b, q, L)) return;
                q += L + (c ? 1 : 0);
            }
        }
    }
    float fire_k = 1.0f;
    {   /* Flames: braziers and torches stack several additive layers (an animated fire sprite, a scrolled fire mesh, a
         * glow) and clip to a flat yellow-white blob (44% of a hub flame's lit pixels at 255). Warm additive 3D draws
         * (texture mean red >= 1.3 x green >= 1.5 x blue) get their vertex colour scaled so the layers keep an
         * orange-to-yellow gradient and the fire texture shows. GT_FIREGAIN percent (100 = original look). */
        static float gain = -1;
        if (gain < 0) { const char *e = getenv("GT_FIREGAIN"); gain = (e ? (float)atof(e) : 100.0f) / 100.0f; }
        TexEntry *t = srvs[0] ? tex_last[0] : NULL;
        if (gain != 1.0f && t && t->has_mean && (KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1 && kf(K_COMPOSITE + 56) != 0.0f &&
            t->mean[0] > 0.04f && t->mean[0] >= 1.3f * t->mean[1] && t->mean[1] >= 1.5f * t->mean[2])
            fire_k = gain;
    }
    {   /* GT_FIRELOG=1 (debug): each texture drawn additively in 3D, once: its HD file, size and mean colour */
        static int on = -1, n; static uint64_t seen[256];
        if (on < 0) { const char *e = getenv("GT_FIRELOG"); on = e ? atoi(e) : 0; }   /* 2: any blend mode */
        if (on && n < 256 && tex_last[0] && (on == 4 || (KREG(K_BLEND_EN) & 1)) && (on >= 2 || KREG(K_BLEND_DFACTOR) == 1) && (on == 3 || kf(K_COMPOSITE + 56) != 0.0f)) {   /* 3: 2D too */
            TexEntry *t = tex_last[0]; int dup = 0;
            static int ff = -2; if (ff == -2) { const char *e = getenv("GT_FIREFRAME"); ff = e ? atoi(e) : -1; }
            if (on == 4) dup = (int)frame_no != ff; else
            for (int i = 0; i < n; i++) if (seen[i] == t->hash) { dup = 1; break; }
            if (!dup) {
                if (on != 4) seen[n++] = t->hash;
                float sx = 0, sy = 0; int m = 0;   /* screen centre of the draw (NDC) */
                for (uint32_t i = 0; i < nv; i++) {
                    const float *q = v[i].a[0];
                    float w = kf(K_COMPOSITE + 48) * q[0] + kf(K_COMPOSITE + 52) * q[1] + kf(K_COMPOSITE + 56) * q[2] + kf(K_COMPOSITE + 60);
                    if (w <= 0) continue;
                    sx += (g_comp[0] * q[0] + g_comp[1] * q[1] + g_comp[2] * q[2] + g_comp[3]) / w;
                    sy += (g_comp[4] * q[0] + g_comp[5] * q[1] + g_comp[6] * q[2] + g_comp[7]) / w;
                    m++;
                }
                LOG("[fire] f%u tex %08X %dx%d fmt %X mean %.2f %.2f %.2f nv %u %s at %.0f %.0f blend %u %X/%X key %s file %s\n", frame_no, t->addr, t->w, t->h, t->fmt,
                    t->mean[0], t->mean[1], t->mean[2], nv, kf(K_COMPOSITE + 56) != 0.0f ? "3d" : "2d", m ? sx / m : -1, m ? sy / m : -1, KREG(K_BLEND_EN) & 1, KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), t->key[0] ? t->key : "-", t->hd_id >= 0 ? hdtex_path(t->hd_id) : "-");
            }
        }
    }
    for (int i = 0; i < 8; i++) { argb_to_f4(KREG(K_COMB_FACTOR0 + i * 4), pc.C0[i]); argb_to_f4(KREG(K_COMB_FACTOR1 + i * 4), pc.C1[i]); }
    argb_to_f4(KREG(K_FOG_COLOR), pc.fogc);
    /* fog color is stored as ABGR (R in the low byte) */
    { uint32_t fc = KREG(K_FOG_COLOR); pc.fogc[0] = (fc & 0xFF) / 255.f; pc.fogc[1] = ((fc >> 8) & 0xFF) / 255.f; pc.fogc[2] = ((fc >> 16) & 0xFF) / 255.f; }
    pc.at[0] = (float)(KREG(K_ALPHA_REF) & 0xFF);
    pc.at[1] = (float)((KREG(K_ALPHA_FUNC) - 0x200) & 7);
    pc.at[2] = (KREG(K_ALPHA_TEST_EN) & 1) ? 1.f : 0.f;
    pc.at[3] = 1.f;   /* output alpha scale */
    {   /* x: 0 solid, 1 blended, 2 added; y: alpha scales what is added; z: the draws mv_rec_draw leaves out are see-through */
        int bl = KREG(K_BLEND_EN) & 1, add = bl && KREG(K_BLEND_DFACTOR) == 1, zw = (KREG(K_DEPTH_TEST_EN) & 1) && (KREG(K_DEPTH_MASK) & 1);
        pc.rea[0] = add ? 2.f : bl ? 1.f : 0.f; pc.rea[1] = KREG(K_BLEND_SFACTOR) == 0x302; pc.rea[2] = bl && (add || !zw) ? 1.f : 0.f; pc.rea[3] = 0;
        /* 3D after the fog pass (late walls, particles): the fog of the place behind it. z: 1 = blended, 2 = added light */
        int late = g_fx.applied && g_fx.late_fog && cur_rt->w == 640 && cur_rt->h == 480 &&
                   (kf(K_COMPOSITE + 48) != 0.0f || kf(K_COMPOSITE + 52) != 0.0f || kf(K_COMPOSITE + 56) != 0.0f);
        pc.fog[0] = late ? (float)(g_fx.aw / 2) / cur_rt->hw : 0; pc.fog[1] = late ? (float)(g_fx.ah / 2) / cur_rt->hh : 0;
        pc.fog[2] = late ? (add ? 2.f : 1.f) : 0; pc.fog[3] = 0;
    }
    {   /* Hit flash: the game overlays a hit model with a second pass, stage 1 = solid texture * full-white diffuse
         * (x2), which clamps to flat white and stays up to ~1 s on knockback/death. GT_HITFLASH=0..100 scales that
         * overlay's opacity (default 35; 100 = as the game draws it, 0 = no flash). The flash texture is a solid 8x8;
         * the death dissolve and spawn effects use the same combiner with 16x16+ noise textures and are left alone. */
        static int hf = -1, hf_gen; extern int g_rs_gen;
        if (hf < 0 || hf_gen != g_rs_gen) { hf_gen = g_rs_gen; const char *e = getenv("GT_HITFLASH"); hf = e ? atoi(e) : 35; if (hf < 0) hf = 0; if (hf > 100) hf = 100; }
        if (hf < 100 && (KREG(K_COMB_CONTROL) & 0xFF) >= 2 && KREG(K_COMB_COLOR_ICW + 4) == 0x09040000 &&
            KREG(K_COMB_ALPHA_ICW + 4) == 0x191C0000 && v[0].a[3][0] > 0.99f && v[0].a[3][1] > 0.99f && v[0].a[3][2] > 0.99f &&
            ((KREG(K_TEX_FORMAT(1)) >> 20) & 0xF) <= 3 && ((KREG(K_TEX_FORMAT(1)) >> 24) & 0xF) <= 3) {
            if (!hf) return;
            pc.at[3] = hf / 100.f;
        }
    }
    if (!dc.pc_ok || memcmp(&dc.pc, &pc, sizeof pc)) {
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)ps_cb, 0, NULL, &pc, 0, 0);
        dc.pc = pc; dc.pc_ok = 1;
    }
    ID3D11PixelShader *ps = get_ps(&key);
    if (!ps) return;

    if (dc.gen != dc_gen) bind_targets();   /* making a texture changed the state */
    apply_states();

    /* geometry */
    UINT first; INT base;
    if (!geom_push(v, nv, idx, ni, fire_k, &first, &base)) return;
    if (dc.topo < 0) {   /* the same for every draw */
        UINT stride = sizeof(KVertex), zero = 0;
        DC_RAW(IASetInputLayout, layout);
        DC_RAW(IASetVertexBuffers, 0, 1, &vbuf, &stride, &zero);
        DC_RAW(IASetIndexBuffer, vbuf, DXGI_FORMAT_R32_UINT, 0);
        DC_RAW(VSSetShader, vs, NULL, 0);
        DC_RAW(VSSetConstantBuffers, 0, 1, &vs_cb);
        DC_RAW(PSSetConstantBuffers, 0, 1, &ps_cb);
        DC_RAW(PSSetShaderResources, 0, 4, srvs);
        DC_RAW(PSSetSamplers, 0, 4, smps);
        memcpy(dc.srv, srvs, sizeof srvs); memcpy(dc.smp, smps, sizeof smps);
    }
    if (dc.topo != topo) {
        DC_RAW(IASetPrimitiveTopology, topo == KTOPO_TRIS ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST :
                                       topo == KTOPO_LINES ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST :
                                                             D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        dc.topo = topo;
    }
    if (dc.ps != ps) { DC_RAW(PSSetShader, ps, NULL, 0); dc.ps = ps; }
    if (memcmp(dc.srv, srvs, sizeof srvs)) { DC_RAW(PSSetShaderResources, 0, 4, srvs); memcpy(dc.srv, srvs, sizeof srvs); }
    if (memcmp(dc.smp, smps, sizeof smps)) { DC_RAW(PSSetSamplers, 0, 4, smps); memcpy(dc.smp, smps, sizeof smps); }
    ID3D11DeviceContext_DrawIndexed(ctx, ni, first, base);
    mv_draw_again(ni, first, base);
    {   /* GT_FLASHLOG=1 (debug): per frame, the stage-0 textures drawn with the hit-flash setup (stage 1 = t1 * v0) */
        static int fl = -1; static uint32_t fl_frame, fl_tex[64]; static int fl_n;
        if (fl < 0) fl = getenv("GT_FLASHLOG") != NULL;
        if (fl) {
            if (frame_no != fl_frame) {
                if (fl_n) {
                    char buf[1024]; int n = 0;
                    for (int i = 0; i < fl_n && n < 960; i++) n += snprintf(buf + n, sizeof buf - n, " %X", fl_tex[i]);
                    LOG("[flash] f%u t=%.2f%s\n", fl_frame, sched_now_100ns() / 1e7, buf);
                }
                fl_frame = frame_no; fl_n = 0;
            }
            if ((KREG(K_COMB_CONTROL) & 0xFF) >= 2 && KREG(K_COMB_COLOR_ICW + 4) == 0x09040000 && v[0].a[3][0] > 0.99f) {
                uint32_t t0 = getenv("GT_FLASHTEX1") ? KREG(K_TEX_OFFSET(1)) : KREG(K_TEX_OFFSET(0));   /* GT_FLASHTEX1: log stage-1 textures */
                int k = 0;
                while (k < fl_n && fl_tex[k] != t0) k++;
                if (k == fl_n && fl_n < 64) fl_tex[fl_n++] = t0;
            }
        }
    }
    {   /* GT_WHITEPROBE=N (debug, needs GT_MSAA=1): in frame N, log every draw that adds near-white pixels */
        static int wp = -1; static uint32_t last_white, ndraw;
        if (wp < 0) { const char *e = getenv("GT_WHITEPROBE"); wp = e ? atoi(e) : 0; }
        if (wp && (int)frame_no == wp && !cur_rt->ms) {
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc(cur_rt->tex, &d);
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            ID3D11Texture2D *st = NULL;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) {
                ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)cur_rt->tex);
                D3D11_MAPPED_SUBRESOURCE m;
                uint32_t white = 0;
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
                    for (uint32_t y = 0; y < d.Height; y++) {
                        const uint8_t *p = (const uint8_t *)m.pData + y * m.RowPitch;
                        for (uint32_t x = 0; x < d.Width; x++, p += 4) white += p[0] > 245 && p[1] > 245 && p[2] > 245;
                    }
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
                }
                ID3D11Texture2D_Release(st);
                if (white > last_white + 20) {
                    uint32_t pw = KREG(K_TEX_PALETTE(1));
                    uint32_t pa = (nv2a_dma_base(KREG((pw & 1) ? K_DMA_B : K_DMA_A)) + (pw & ~0x3Fu)) & 0x03FFFFFF;
                    LOG("[white] draw %u +%u px: d %.2f %.2f %.2f %.2f s %.2f %.2f %.2f %.2f comb %X tex0 %08X tex1 %08X pal1 %08X "
                        "st0 %08X/%08X st1 %08X/%08X a0 %08X a1 %08X fcw %08X/%08X blend %X %X/%X c0 %08X c1 %08X\n",
                        ndraw, white - last_white, v[0].a[3][0], v[0].a[3][1], v[0].a[3][2], v[0].a[3][3], v[0].a[4][0],
                        v[0].a[4][1], v[0].a[4][2], v[0].a[4][3], KREG(K_COMB_CONTROL), KREG(K_TEX_OFFSET(0)),
                        KREG(K_TEX_OFFSET(1)), pa, KREG(K_COMB_COLOR_ICW), KREG(K_COMB_COLOR_OCW),
                        KREG(K_COMB_COLOR_ICW + 4), KREG(K_COMB_COLOR_OCW + 4), KREG(K_COMB_ALPHA_ICW),
                        KREG(K_COMB_ALPHA_ICW + 4), KREG(K_COMB_SPECFOG_CW0), KREG(K_COMB_SPECFOG_CW1), KREG(K_BLEND_EN),
                        KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), KREG(K_COMB_FACTOR0), KREG(K_COMB_FACTOR1));
                }
                last_white = white;
            }
            ndraw++;
        }
    }
}

/* ---------------- clear / flip ---------------- */

static void clear_impl(uint32_t flags) {
    if (!ready()) return;
    {   /* GT_CLEARLOG=1: log clears (flags, rect, color, target) */
        static int cl = -1;
        if (cl < 0) { const char *e = getenv("GT_CLEARLOG"); cl = e && *e == '1'; }
        if (cl) LOG("[clear] frame %u flags %X rect %08X %08X color %08X rt %08X%c", frame_no, flags, KREG(K_CLEAR_RECT_H),
                    KREG(K_CLEAR_RECT_V), KREG(K_COLOR_CLEAR), KREG(K_COLOR_OFFSET), 10);
    }
    bind_targets();
    if (flags & 0xF0) {
        float c[4];
        argb_to_f4(KREG(K_COLOR_CLEAR), c);
        uint32_t h = KREG(K_CLEAR_RECT_H), v = KREG(K_CLEAR_RECT_V);
        int x0 = h & 0xFFF, x1 = (h >> 16) & 0xFFF, y0 = v & 0xFFF, y1 = (v >> 16) & 0xFFF;
        if (cur_rt->w == 640 && cur_rt->h == 480) memcpy(g_up.clear, c, sizeof c);
        if (x1 >= cur_rt->w - 1 && y1 >= cur_rt->h - 1 && x0 == 0 && y0 == 0) {
            ID3D11DeviceContext_ClearRenderTargetView(ctx, cur_rt->rtv, c);
        } else {
            ID3D11DeviceContext1 *c1 = NULL;
            if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&c1))) {
                float sc = (float)cur_rt->hh / cur_rt->h;
#define PX(v) (int)((v) * sc + 0.5f)
                int off = (cur_rt->hw - PX(cur_rt->w)) / 2;   /* widescreen: the 4:3 area is centered */
                D3D11_RECT r = {off + PX(x0), PX(y0), off + PX(x1 + 1), PX(y1 + 1)};
#undef PX
                if (cur_rt->k > 1 && x0 <= 32 && x1 >= cur_rt->w - 33) { r.left = 0; r.right = cur_rt->hw; }
                ID3D11DeviceContext1_ClearView(c1, (ID3D11View *)cur_rt->rtv, c, &r, 1);
                ID3D11DeviceContext1_Release(c1);
            } else ID3D11DeviceContext_ClearRenderTargetView(ctx, cur_rt->rtv, c);
        }
    }
    if ((flags & 3) && cur_zs) {
        uint32_t zv = KREG(K_ZSTENCIL_CLEAR);
        uint32_t zfmt = (KREG(K_SURF_FORMAT) >> 4) & 0xF;
        float z = zfmt == 1 ? (zv & 0xFFFF) / 65535.f : (zv >> 8) / 16777215.f;
        UINT f = ((flags & 1) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 2) ? D3D11_CLEAR_STENCIL : 0);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, cur_zs->dsv, f, z, (UINT8)(zv & 0xFF));
        if (flags & 1) g_up.clear_z = z;
    }
}

static DWORD last_flip_tick;

static int bb_fixed;      /* the scene is being drawn into another texture of the same size (mv_scene_end): no resize now */
static void bb_prepare(void) {
    if (bb_fixed) return;
    present_path();
    RECT cr;
    GetClientRect(g_hwnd, &cr);
    UINT cw = cr.right - cr.left, ch = cr.bottom - cr.top;
    if (cw && ch && (cw != bb_w || ch != bb_h)) {
        bb_resize(cw, ch);
        LOG("[gpu] back buffer %ux%u\n", bb_w, bb_h);
    }
}
/* The game's picture into the viewport vp of the bound target (all other state is set by present_srv). With GT_FSR and a
 * viewport larger than the picture: FXAA at the picture's size, EASU, RCAS. */
static void present_game(ID3D11ShaderResourceView *srv, const D3D11_VIEWPORT *vp) {
    static ID3D11PixelShader *easu, *rcas; static FxTex big, aa; static int bw, bh, aw, ah, failed; static ID3D11Buffer *fxaa_cb;
    ID3D11ShaderResourceView *none = NULL;
    ID3D11Texture2D *t = NULL; D3D11_TEXTURE2D_DESC d;
    ID3D11ShaderResourceView_GetResource(srv, (ID3D11Resource **)&t);
    ID3D11Texture2D_GetDesc(t, &d);
    ID3D11Texture2D_Release(t);
    if (g_fsr && !failed && vp->Height > d.Height * 1.02f) {
        if (!rcas) {
            ID3DBlob *a = compile(easu_ps_src, "ps_5_0"), *b = compile(rcas_ps_src, "ps_5_0");
            if (a) { ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(a), ID3D10Blob_GetBufferSize(a), NULL, &easu); ID3D10Blob_Release(a); }
            if (b) { ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &rcas); ID3D10Blob_Release(b); }
            const float c[8] = {0, 1, 0, 480};
            D3D11_BUFFER_DESC bd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
            D3D11_SUBRESOURCE_DATA sd = {c, 0, 0};
            ID3D11Device_CreateBuffer(dev, &bd, &sd, &fxaa_cb);
            if (!easu || !rcas || !fxaa_cb) { failed = 1; LOG("[gpu] FSR 1 shaders failed: plain scaling\n"); }
        }
        if (!failed && (bw != (int)bb_w || bh != (int)bb_h)) { fx_tex(&big, bb_w, bb_h, DXGI_FORMAT_B8G8R8A8_UNORM); bw = bb_w; bh = bb_h; }
        if (!failed) {
            if (post_pp[1] > 0) {
                if (aw != (int)d.Width || ah != (int)d.Height) { fx_tex(&aa, d.Width, d.Height, DXGI_FORMAT_B8G8R8A8_UNORM); aw = d.Width; ah = d.Height; }
                D3D11_VIEWPORT full = {0, 0, (float)d.Width, (float)d.Height, 0, 1};
                D3D11_RECT all = {0, 0, (LONG)d.Width, (LONG)d.Height}, sr; UINT n = 1;
                ID3D11DeviceContext_RSGetScissorRects(ctx, &n, &sr);
                ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &aa.rtv, NULL);
                ID3D11DeviceContext_RSSetViewports(ctx, 1, &full);
                ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &all);
                ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &fxaa_cb);
                ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
                ID3D11DeviceContext_Draw(ctx, 3, 0);
                ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &post_cb);
                ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr);
                srv = aa.srv;
            }
            const float black[4] = {0, 0, 0, 1};
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &big.rtv, NULL);
            ID3D11DeviceContext_ClearRenderTargetView(ctx, big.rtv, black);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, vp);
            ID3D11DeviceContext_PSSetShader(ctx, easu, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bb_rtv, NULL);
            ID3D11DeviceContext_PSSetShader(ctx, rcas, NULL, 0);
            srv = big.srv;
        }
    }
    ID3D11DeviceContext_RSSetViewports(ctx, 1, vp);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
}

/* Clear the back buffer and draw srv into the 4:3 letterboxed screen area; (x,y,dw,dh) is the destination
 * in 640x480 screen space. */
static void present_srv(ID3D11ShaderResourceView *srv, float x, float y, float dw, float dh) {
    bb_prepare();
    float black[4] = {0, 0, 0, 1};
    if (!bb_rtv) return;
    ID3D11DeviceContext_ClearRenderTargetView(ctx, bb_rtv, black);
    float w = (float)bb_w, h = (float)bb_h, vw = w, vh = w * 3 / 4;
    if (vh > h) { vh = h; vw = h * 4 / 3; }
    float sx = vw / 640, sy = vh / 480;
    D3D11_VIEWPORT vp = {(w - vw) / 2 + x * sx, (h - vh) / 2 + y * sy, dw * sx, dh * sy, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bb_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    {   /* scissor to the 4:3 screen area: a cropped (overscan) destination extends past it */
        static ID3D11RasterizerState *rs_scissor;
        if (!rs_scissor) {
            D3D11_RASTERIZER_DESC d = {0};
            d.FillMode = D3D11_FILL_SOLID; d.CullMode = D3D11_CULL_NONE; d.DepthClipEnable = TRUE; d.ScissorEnable = TRUE;
            ID3D11Device_CreateRasterizerState(dev, &d, &rs_scissor);
        }
        D3D11_RECT sr = {(LONG)((w - vw) / 2), (LONG)((h - vh) / 2), (LONG)((w + vw) / 2), (LONG)((h + vh) / 2)};
        ID3D11DeviceContext_RSSetState(ctx, rs_scissor);
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr);
    }
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, blit_ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_sampler);
    {   /* Sharpening / FXAA / CRT can change in game (RECOMP SETTINGS, rsettings.c) */
        static int pp_gen = -1; extern int g_rs_gen;
        if (pp_gen != g_rs_gen) {
            if (pp_gen >= 0) {
                post_read();
                ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)post_cb, 0, NULL, post_pp, 0, 0);
            }
            pp_gen = g_rs_gen;
        }
    }
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &post_cb);
    if (srv) present_game(srv, &vp);
}

/* Widescreen present: the target's 480 lines (or the 448-line safe area with overscan) fill the window height,
 * square pixels, centered horizontally. */
static void present_wide(ID3D11ShaderResourceView *srv, float k, int overscan) {
    present_srv(NULL, 0, 0, 0, 0);   /* resize + clear + bind the back buffer */
    float w = (float)bb_w, h = (float)bb_h;
    float dh = overscan ? h * 480.f / 448.f : h, dy = overscan ? -h * 16.f / 448.f : 0, dw = dh * 640.f * k / 480.f;
    D3D11_VIEWPORT vp = {(w - dw) / 2, dy, dw, dh, 0, 1};
    D3D11_RECT sr = {0, 0, (LONG)bb_w, (LONG)bb_h};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr);
    present_game(srv, &vp);
}

static void present_surface(Surface *s) {
    /* TV overscan: the game draws 2D (HUD, loading screens, cutscene bars) inside the title-safe viewport
     * x 32..611, y 16..463 and its clears cover only that rect, so the border keeps stale frames that a TV hides.
     * Show the safe area scaled to the window; GT_OVERSCAN=0 shows the whole 640x480 surface. */
    static int overscan = -1;
    if (overscan < 0) { const char *e = getenv("GT_OVERSCAN"); overscan = !(e && *e == '0'); }
    if (s->k > 1)
        present_wide(s->srv, s->k, overscan);
    else if (overscan && s->w == 640 && s->h == 480)
        present_srv(s->srv, -32.f * 640 / 580, -16.f * 480 / 448, 640.f * 640 / 580, 480.f * 480 / 448);
    else
        present_srv(s->srv, 0, 0, 640, 480);
}

static int overscan_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("GT_OVERSCAN"); on = !(e && *e == '0'); }
    return on;
}
/* Where present_surface puts the whole surface in the window: x, y, width, height in pixels. */
static void present_rect(const Surface *s, float r[4]) {
    float w = (float)bb_w, h = (float)bb_h;
    if (s->k > 1) {
        int o = overscan_on();
        r[3] = o ? h * 480.f / 448.f : h; r[1] = o ? -h * 16.f / 448.f : 0; r[2] = r[3] * 640.f * s->k / 480.f; r[0] = (w - r[2]) / 2;
        return;
    }
    float vw = w, vh = w * 3 / 4, q[4] = {0, 0, 640, 480};
    if (vh > h) { vh = h; vw = h * 4 / 3; }
    if (overscan_on() && s->w == 640 && s->h == 480) { q[0] = -32.f * 640 / 580; q[1] = -16.f * 480 / 448; q[2] = 640.f * 640 / 580; q[3] = 480.f * 480 / 448; }
    r[0] = (w - vw) / 2 + q[0] * vw / 640; r[1] = (h - vh) / 2 + q[1] * vh / 480; r[2] = q[2] * vw / 640; r[3] = q[3] * vh / 480;
}

/* ---------------- motion vectors (mvec.c), for frame generation ----------------
 * At the flip three textures of the window's size are filled: the scene as the window will show it but without the HUD, the
 * motion vectors and the depth. The game draws the world, then the HUD, then particles (fire, blood, sparks): when the HUD
 * starts the picture is copied, and the 3D draws after it go into the copy as well.
 * GT_MVLOG=1: every 60 frames, how well last frame's picture moved along the vectors matches this one, against not moving
 * it at all. GT_MVVIEW=1 shows the vectors (grey = still), 2 the difference after moving (x4), 3 without moving (x4). */
static struct {
    int env, want, win, log, view, persp, hud_on, found;      /* win: wanted at the window's size; found: mv_match has run */
    Surface *scene; Surface copy; MvView v;
    FxTex mv, z, hud, prev, err; int w, h;
    ID3D11PixelShader *ps_err, *ps_view; ID3D11Buffer *cb; ID3D11Texture2D *rd; int failed;
    MvStats st; int have_prev; ID3D11Texture2D *shared;      /* the textures belong to vk_present.c: this is the first of them */
    double e_warp, e_still, e_move, e_warp_m, e_still_m; int n; float mmax, tmax; uint32_t draws, matched, agree, resets;
} g_mv;

static void mv_rec_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, TexEntry *t, ID3D11ShaderResourceView *srv, int tw, int th) {
    if (!g_mv.want || g_mv.hud_on || topo != KTOPO_TRIS || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || !cur_zs) return;
    if (!(KREG(K_COLOR_MASK) & 0x010101)) return;
    int zw = (KREG(K_DEPTH_TEST_EN) & 1) && (KREG(K_DEPTH_MASK) & 1), blend = KREG(K_BLEND_EN) & 1;
    if (blend && (!zw || KREG(K_BLEND_DFACTOR) == 1)) return;       /* glows, smoke, decals: they move with what is behind them */
    float M[16];
    memcpy(M, g_comp, sizeof M);
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] < 1e-12f) return;
    MvDraw d = { M, kf(K_VIEWPORT_OFFSET), kf(K_VIEWPORT_OFFSET + 4), v[0].a[0], v[0].a[9], sizeof *v, nv, ni, idx, t ? t->addr : 0, zw };
    if (t && t->cut && srv && ((KREG(K_ALPHA_TEST_EN) & 1) || blend)) d.cut = srv;
    d.T[0] = 1.0f / tw; d.T[5] = 1.0f / th;
    if (KREG(K_TEXMAT_EN) & 1)
        for (int i = 0; i < 4; i++) { d.T[i] = kf(K_TEXTURE_MATRIX + i * 4) / tw; d.T[4 + i] = kf(K_TEXTURE_MATRIX + 16 + i * 4) / th; }
    mv_add(&d);
}

static const char *mv_ps_src =
    "Texture2D now : register(t0); Texture2D old : register(t1); Texture2D mv : register(t2); Texture2D zt : register(t3);\n"
    "SamplerState sm : register(s0); cbuffer C : register(b0) { float4 c; };\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "  int3 p = int3(pos.xy, 0); float2 W; now.GetDimensions(W.x, W.y); float2 m = mv.Load(p).xy; float3 n = now.Load(p).rgb;\n"
    "  float2 q = (pos.xy + m) / W;\n"
    "  float a = dot(abs(n - old.SampleLevel(sm, q, 0).rgb), 1.0 / 3), b = dot(abs(n - old.Load(p).rgb), 1.0 / 3);\n"
    "#if VIEW\n"
    "  if (c.x == 1) return float4(0.5 + m / 40, zt.Load(p).x < 1 ? 0.5 : 0, 1);\n"
    "  return float4((c.x == 2 ? a : b).xxx * 4, 1);\n"
    "#else\n"
    "  float in_ = all(q > 0) && all(q < 1) && zt.Load(p).x < 1; float mo = in_ * (length(m) > 0.5);\n"
    "  return float4(a * in_, b * in_, mo, (a - b) * mo);\n"
    "#endif\n"
    "}\n";

/* Full-screen pass with the four textures. */
static void mv_pass(ID3D11PixelShader *ps, ID3D11RenderTargetView *rtv, int w, int h) {
    ID3D11ShaderResourceView *t[4] = { g_mv.hud.srv, g_mv.prev.srv, g_mv.mv.srv, g_mv.z.srv }, *none[4] = {0};
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    const float c[4] = { (float)g_mv.view, 0, 0, 0 };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_mv.cb, 0, NULL, c, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_sampler);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_mv.cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, t);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
}

/* Mean over the picture, read back at once (test aid only). */
static void mv_measure(void) {
    if (!g_mv.err.tex || g_mv.st.reset || !g_mv.have_prev) return;
    mv_pass(g_mv.ps_err, g_mv.err.rtv, g_mv.w, g_mv.h);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_mv.rd, (ID3D11Resource *)g_mv.err.tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_mv.rd, 0, D3D11_MAP_READ, 0, &m))) return;
    double s[4] = {0};
    for (int y = 0; y < g_mv.h; y += 2) {
        const float *p = (const float *)((const char *)m.pData + (size_t)y * m.RowPitch);
        for (int x = 0; x < g_mv.w; x += 2) for (int k = 0; k < 4; k++) s[k] += p[x * 4 + k];
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_mv.rd, 0);
    double n = (double)((g_mv.h + 1) / 2) * ((g_mv.w + 1) / 2);
    g_mv.e_warp += s[0] / n; g_mv.e_still += s[1] / n; g_mv.e_move += s[2] / n; g_mv.n++;
}

static void mv_wrap(FxTex *t, ID3D11Texture2D *tex) {     /* views on a texture made elsewhere */
    if (t->tex) ID3D11Texture2D_Release(t->tex);
    if (t->rtv) ID3D11RenderTargetView_Release(t->rtv);
    if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
    memset(t, 0, sizeof *t);
    t->tex = tex;
    ID3D11Texture2D_AddRef(tex);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tex, NULL, &t->rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &t->srv);
}

/* The camera of this frame: read it while the game still draws. */
static void mv_camera(void) {
    MvView *v = &g_mv.v;
    v->zs = 1.0f / (((KREG(K_SURF_FORMAT) >> 4) & 0xF) == 1 ? 65535.0f : 16777215.0f);
    static const float sg[3] = { 1, 1, -1 };              /* camera 0: see gore_draw_stains */
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) v->R[i * 3 + k] = sg[i] * stain_f32(0xBEB5E4u + i * 16 + k * 4); v->eye[i] = stain_f32(0xBEB614u + i * 4); }
}

/* The HUD starts: keep the picture without it. */
static void mv_hud_starts(Surface *s) {
    Surface *c = &g_mv.copy;
    g_mv.hud_on = 1;
    mv_camera();
    if (!c->tex || c->hw != s->hw || c->hh != s->hh || !c->ms != !s->ms) {
        if (c->tex) { ID3D11Texture2D_Release(c->tex); ID3D11RenderTargetView_Release(c->rtv); ID3D11ShaderResourceView_Release(c->srv); }
        if (c->ms) ID3D11Texture2D_Release(c->ms);
        *c = *s;
        c->tex = c->ms = NULL; c->rtv = NULL; c->srv = NULL;
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(s->tex, &d);
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &c->tex);
        if (s->ms) { ID3D11Texture2D_GetDesc(s->ms, &d); ID3D11Device_CreateTexture2D(dev, &d, NULL, &c->ms); }
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)(c->ms ? c->ms : c->tex), NULL, &c->rtv);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)c->tex, NULL, &c->srv);
        if (!c->rtv || !c->srv) { g_mv.failed = 1; return; }
    }
    c->k = s->k; c->w = s->w; c->h = s->h; c->dirty = 1;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)(c->ms ? c->ms : c->tex), (ID3D11Resource *)(s->ms ? s->ms : s->tex));
}

/* The draw just done, again without the HUD under it: every state is still set. */
static void mv_draw_again(uint32_t ni, UINT first, INT base) {
    if (!g_mv.win || !g_mv.hud_on || g_mv.failed || cur_rt != g_mv.scene || !cur_zs) return;
    float a = kf(K_COMPOSITE + 48), b = kf(K_COMPOSITE + 52), c = kf(K_COMPOSITE + 56);
    if (a * a + b * b + c * c <= 1e-12f) return;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g_mv.copy.rtv, cur_zs->dsv);
    ID3D11DeviceContext_DrawIndexed(ctx, ni, first, base);
    ID3D11RenderTargetView *rt2[2] = {cur_rt->rtv, fx_mat_rtv(cur_rt)};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, rt2[1] ? 2 : 1, rt2, cur_zs->dsv);
}

static void mv_scene_end(Surface *s) {
    if (!g_mv.hud_on) mv_camera(); else s = &g_mv.copy;
    if (g_mv.failed || !s || !g_mv.win) return;
    bb_prepare();
    if (!bb_rtv || !bb_w || !bb_h) return;
    ID3D11Texture2D *sh[3] = {0};
    int fg = vkp_fg_targets(sh);
    if (g_mv.w != (int)bb_w || g_mv.h != (int)bb_h || g_mv.shared != sh[0]) {
        g_mv.w = bb_w; g_mv.h = bb_h; g_mv.have_prev = 0; g_mv.shared = sh[0];
        if (fg) { mv_wrap(&g_mv.hud, sh[0]); mv_wrap(&g_mv.mv, sh[1]); mv_wrap(&g_mv.z, sh[2]); }
        else {
            fx_tex(&g_mv.mv, bb_w, bb_h, DXGI_FORMAT_R16G16_FLOAT);
            fx_tex(&g_mv.z, bb_w, bb_h, DXGI_FORMAT_R32_FLOAT);
            fx_tex(&g_mv.hud, bb_w, bb_h, DXGI_FORMAT_B8G8R8A8_UNORM);
        }
        if (g_mv.log || g_mv.view) {
            fx_tex(&g_mv.prev, bb_w, bb_h, DXGI_FORMAT_B8G8R8A8_UNORM);
            fx_tex(&g_mv.err, bb_w, bb_h, DXGI_FORMAT_R32G32B32A32_FLOAT);
            if (g_mv.rd) ID3D11Texture2D_Release(g_mv.rd);
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc(g_mv.err.tex, &d);
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            g_mv.rd = NULL;
            ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_mv.rd);
            if (!g_mv.ps_err) {
                char src[4096];
                for (int i = 0; i < 2; i++) {
                    snprintf(src, sizeof src, "#define VIEW %d\n%s", i, mv_ps_src);
                    ID3DBlob *b = compile(src, "ps_5_0");
                    if (!b) { g_mv.failed = 1; return; }
                    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, i ? &g_mv.ps_view : &g_mv.ps_err);
                    ID3D10Blob_Release(b);
                }
                D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
                ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_mv.cb);
            }
        }
    }
    if (!g_mv.mv.rtv || !g_mv.z.rtv || !g_mv.hud.rtv) { g_mv.failed = 1; return; }
    /* the scene as the window shows it */
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    if (s->ms) s->dirty = 1;
    surface_resolve(s);
    ID3D11RenderTargetView *keep = bb_rtv;
    bb_rtv = g_mv.hud.rtv; bb_fixed = 1;
    present_surface(s);
    bb_rtv = keep; bb_fixed = 0;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);

    MvView v = g_mv.v;
    float r[4];
    present_rect(s, r);
    v.x = r[0]; v.y = r[1]; v.w = r[2]; v.h = r[3]; v.k = s->k; v.W = bb_w; v.H = bb_h;
    if (!g_mv.found) g_mv.found = mv_match(dev, ctx, &v, compile, &g_mv.st);
    mv_draw(dev, ctx, &v, g_mv.mv.rtv, g_mv.z.rtv, &g_mv.st);
#ifdef _WIN32
    if (fg) {
        VkpScene q;
        q.ok = g_mv.st.ok; q.reset = g_mv.st.reset; q.znear = g_mv.st.znear; q.zfar = g_mv.st.zfar; q.fov = g_mv.st.fov;
        memcpy(q.R, v.R, sizeof q.R); memcpy(q.eye, v.eye, sizeof q.eye);
        static int said;
        if (q.ok && !said++) LOG("[mv] camera near %.3f far %.1f, %.1f degrees top to bottom\n", q.znear, q.zfar, q.fov * 57.29578f);
        vkp_fg_scene(&q);
    }
#endif
    if (g_mv.log && g_mv.st.ok) {
        const MvStats *t = &g_mv.st;
        mv_measure();
        g_mv.draws += t->draws; g_mv.matched += t->matched; g_mv.agree += t->agree; g_mv.resets += t->reset;
        if (t->cam_move > g_mv.mmax) g_mv.mmax = t->cam_move;
        if (t->cam_turn > g_mv.tmax) g_mv.tmax = t->cam_turn;
        if (frame_no % 60 == 59 && g_mv.n && g_mv.draws) {
            LOG("[mv] f%u: %u draws, %.1f%% found again, %.1f%% of those still in the world; difference to the last picture %.3f%% moved along the vectors, "
                "%.3f%% not moved; %.0f%% of the window moving; camera %.2f units %.2f deg at most, %u resets, %u strips kept in order\n", frame_no, g_mv.draws / 60,
                100.0 * g_mv.matched / g_mv.draws, 100.0 * g_mv.agree / (g_mv.matched ? g_mv.matched : 1), 100 * g_mv.e_warp / g_mv.n,
                100 * g_mv.e_still / g_mv.n, 100 * g_mv.e_move / g_mv.n, g_mv.mmax, g_mv.tmax, g_mv.resets, g_mv.st.reorder);
            g_mv.draws = g_mv.matched = g_mv.agree = g_mv.resets = 0; g_mv.n = 0; g_mv.mmax = g_mv.tmax = 0; g_mv.e_warp = g_mv.e_still = g_mv.e_move = 0;
        }
    }
}

/* Every draw: returns 1 when the scene just ended (targets must be bound again). */
#ifdef _WIN32
static struct { FxTex t[UP_N]; ID3D11PixelShader *ps; ID3D11DepthStencilState *ds; ID3D11Buffer *cb; } g_upt;
#endif
/* ---------------- motion blur (GT_BLUR=1 light, 2 strong) ----------------
 * When the HUD starts, the finished scene is smeared along the motion vectors (mvec.c): the fastest vector of every 20 pixel tile,
 * then of the 3x3 tiles around it, gives the direction; what is nearer or moves covers what is behind. The hero stands still on the
 * screen when the camera follows, so it stays sharp. */
static const char *blur_ps_src =
    "Texture2D tx : register(t0); Texture2D<float2> mv : register(t1); Texture2D<float> dz : register(t2); Texture2D<float2> tl : register(t3); SamplerState sm : register(s0);\n"
    "cbuffer C : register(b0) { float4 a; float4 b; };\n"     /* a: picture size, vector texture size; b: picture pixels per vector pixel * shutter, longest, near / far */
    "float2 V(float2 p) { float2 v = mv.Load(int3(clamp(int2(p * a.zw / a.xy), 0, int2(a.zw) - 1), 0)) * b.x; float l = length(v); return l > b.y ? v * (b.y / l) : v; }\n"
    "float Z(float2 p) { return b.z / max(1 - dz.Load(int3(clamp(int2(p * a.zw / a.xy), 0, int2(a.zw) - 1), 0)) * (1 - b.z), 1e-5); }\n"
    "float soft(float n, float f) { return saturate(1 - (n - f) / (0.04 * min(n, f))); }\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "#if PASS == 0\n"
    "  float2 m = 0; float l = 0; for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {\n"
    "    float2 v = V((floor(pos.xy) + (float2(x, y) + 0.5) / 8) * 20); float d = dot(v, v); if (d > l) { l = d; m = v; } }\n"
    "  return float4(m, 0, 1);\n"
    "#elif PASS == 1\n"
    "  float2 m = 0; float l = 0; uint2 s; tl.GetDimensions(s.x, s.y); for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) {\n"
    "    float2 v = tl.Load(int3(clamp(int2(pos.xy) + int2(x, y), 0, int2(s) - 1), 0)); float d = dot(v, v); if (d > l) { l = d; m = v; } }\n"
    "  return float4(m, 0, 1);\n"
    "#else\n"
    "  float3 c = tx.Load(int3(pos.xy, 0)).rgb; float2 vn = tl.SampleLevel(sm, uv, 0); if (dot(vn, vn) < 1) return float4(c, 1);\n"
    "  float2 v0 = V(pos.xy); float z0 = Z(pos.xy), l0 = max(length(v0), 0.5), w = 1 / l0, jit = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715)))) - 0.5;\n"
    "  float3 s = c * w; [loop] for (int i = 0; i < 15; i++) { if (i == 7) continue;\n"
    "    float t = (i + jit - 7) / 15; float2 q = pos.xy + vn * t; if (any(q < 0) || any(q >= a.xy)) continue;\n"
    "    float d = length(vn * t), z = Z(q), lq = max(length(V(q)), 0.5);\n"
    "    float k = soft(z, z0) * saturate(1 - d / lq * 2 + 1) + soft(z0, z) * saturate(1 - d / l0 * 2 + 1);\n"       /* q in front, smeared over here; q behind, seen through our own smear */
    "    k *= 1 / max(lq, 1) ; s += tx.SampleLevel(sm, q / a.xy, 0).rgb * k; w += k; }\n"
    "  return float4(s / w, 1);\n"
    "#endif\n"
    "}\n";
static struct { int on, gen, failed, w, h, tw, th; ID3D11PixelShader *ps[3]; ID3D11Buffer *cb; FxTex mv, z, t0, t1, col; } g_blur = { .gen = -1 };

static int blur_on(void) {
    extern int g_rs_gen;
    if (g_blur.gen != g_rs_gen) { const char *e = getenv("GT_BLUR"); g_blur.gen = g_rs_gen; g_blur.on = e && (*e == '1' || *e == '2') ? *e - '0' : 0; }
    return g_blur.failed ? 0 : g_blur.on;
}

static void blur_pass(int i, ID3D11RenderTargetView *rtv, int w, int h, ID3D11ShaderResourceView *c, ID3D11ShaderResourceView *m, ID3D11ShaderResourceView *z, ID3D11ShaderResourceView *t) {
    ID3D11ShaderResourceView *in[4] = { c, m, z, t }, *none[4] = {0};
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_PSSetShader(ctx, g_blur.ps[i], NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, in);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, none);
}

static void blur_run(Surface *s) {
    if (!g_blur.ps[0]) {
        for (int i = 0; i < 3; i++) {
            char src[6144];
            snprintf(src, sizeof src, "#define PASS %d\n%s", i, blur_ps_src);
            ID3DBlob *b = compile(src, "ps_5_0");
            if (!b) { g_blur.failed = 1; LOG("[blur] shader %d failed: off\n", i); return; }
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_blur.ps[i]);
            ID3D10Blob_Release(b);
        }
        D3D11_BUFFER_DESC bd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_blur.cb);
    }
    if (g_blur.w != s->hw || g_blur.h != s->hh) {
        g_blur.w = s->hw; g_blur.h = s->hh; g_blur.tw = (s->hw + 19) / 20; g_blur.th = (s->hh + 19) / 20;
        fx_tex(&g_blur.t0, g_blur.tw, g_blur.th, DXGI_FORMAT_R16G16_FLOAT); fx_tex(&g_blur.t1, g_blur.tw, g_blur.th, DXGI_FORMAT_R16G16_FLOAT);
        fx_tex(&g_blur.col, s->hw, s->hh, DXGI_FORMAT_B8G8R8A8_UNORM);
        fx_tex(&g_blur.mv, s->hw / 2, s->hh / 2, DXGI_FORMAT_R16G16_FLOAT); fx_tex(&g_blur.z, s->hw / 2, s->hh / 2, DXGI_FORMAT_R32_FLOAT);
    }
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11ShaderResourceView *mv = g_blur.mv.srv, *z = g_blur.z.srv; int vw = s->hw / 2, vh = s->hh / 2;
#ifdef _WIN32
    if (g_up.done && g_up.last == frame_no) { mv = g_upt.t[UP_MV].srv; z = g_upt.t[UP_Z].srv; vw = g_up.lo.hw; vh = g_up.lo.hh; }      /* the upscaler has them already */
    else
#endif
    {
        mv_camera();
        MvView v = g_mv.v;
        v.x = v.y = 0; v.w = (float)vw; v.h = (float)vh; v.k = s->k; v.W = vw; v.H = vh;
        if (!g_mv.found) g_mv.found = mv_match(dev, ctx, &v, compile, &g_mv.st);
        if (!g_mv.found || !mv_draw(dev, ctx, &v, g_blur.mv.rtv, g_blur.z.rtv, &g_mv.st)) return;
    }
    dc_gen++;
    if (!g_mv.st.ok || g_mv.st.reset) return;                 /* camera cut: nothing to smear */
    ID3D11ShaderResourceView *color = s->srv;
    if (s->ms) { s->dirty = 1; surface_resolve(s); }
    else { ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_blur.col.tex, (ID3D11Resource *)s->tex); color = g_blur.col.srv; }
    const float c[8] = { (float)s->hw, (float)s->hh, (float)vw, (float)vh, (float)s->hw / vw * (g_blur.on == 2 ? 1.0f : 0.5f), s->hh * 0.04f,
                         g_mv.st.zfar > g_mv.st.znear && g_mv.st.znear > 0 ? g_mv.st.znear / g_mv.st.zfar : 1e-4f, 0 };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_blur.cb, 0, NULL, c, 0, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_sampler);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_blur.cb);
    blur_pass(0, g_blur.t0.rtv, g_blur.tw, g_blur.th, NULL, mv, NULL, NULL);
    blur_pass(1, g_blur.t1.rtv, g_blur.tw, g_blur.th, NULL, NULL, NULL, g_blur.t0.srv);
    blur_pass(2, s->rtv, s->hw, s->hh, color, mv, z, g_blur.t1.srv);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    s->dirty = 1;
}

static int mv_on_draw(void) {
    if (!g_mv.env) {
        g_mv.env = 1;
        g_mv.log = getenv("GT_MVLOG") && *getenv("GT_MVLOG") == '1';
        g_mv.view = getenv("GT_MVVIEW") ? atoi(getenv("GT_MVVIEW")) : 0;
        g_mv.win = g_mv.log || g_mv.view;
        g_mv.want = g_mv.win || g_up.want || blur_on();
    }
    if (!g_mv.want || g_mv.hud_on || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return 0;
    float a = kf(K_COMPOSITE + 48), b = kf(K_COMPOSITE + 52), c = kf(K_COMPOSITE + 56);
    if (a * a + b * b + c * c > 1e-12f) { g_mv.persp++; g_mv.scene = cur_rt; return 0; }
    if (g_mv.persp < 8 || cur_rt != g_mv.scene) return 0;
    int blur = blur_on();
    if (blur) blur_run(cur_rt);
    if (!g_mv.win) { g_mv.hud_on = 1; return blur; }
    mv_hud_starts(cur_rt);
    return 1;
}
/* At the flip, before the surface goes to the window / after everything is drawn on the window. */
static void mv_on_flip(Surface *s) {
    if (g_mv.want && g_mv.persp >= 8 && s && s == g_mv.scene) mv_scene_end(s);
}
static void mv_after_flip(void) {
    ID3D11Texture2D *sh[3];
    int win = g_mv.log || g_mv.view || vkp_fg_targets(sh), want = win || g_up.want || blur_on();
    g_mv.win = win; g_mv.found = 0;
    if (!g_mv.want) { g_mv.want = want; return; }
    g_mv.want = want;
    if (vkp_fg_mid()) { mv_skip(); g_mv.st.ok = 0; g_mv.hud_on = g_mv.persp = 0; g_mv.scene = NULL; return; }
    if (g_mv.st.ok) {
        if (g_mv.view && g_mv.ps_view && g_mv.have_prev && bb_rtv) mv_pass(g_mv.ps_view, bb_rtv, bb_w, bb_h);
        if (g_mv.prev.tex) { ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_mv.prev.tex, (ID3D11Resource *)g_mv.hud.tex); g_mv.have_prev = 1; }
    } else g_mv.have_prev = 0;
    mv_flip();
    g_mv.st.ok = 0; g_mv.hud_on = g_mv.persp = 0; g_mv.scene = NULL;
}

/* ---------------- FSR 3 upscaling (GT_FSR=4 to 7, vk_up.c) ----------------
 * A frame of the game: clear, the 3D scene (thousands of draws), the HUD, a few late particles. The scene goes into a small
 * surface (up_start, at the first 3D draw), shifted by a part of a pixel that changes every frame. When the HUD starts, the stains and
 * effects run on the small picture, AMD's library makes the full-size one from it, and depth is enlarged for the late
 * particles (up_finish). Frames that begin with 2D (menus, movies) are drawn at full size as always.
 * Without Vulkan or the library the same setting gives FSR 1 (gpu_init). */
#ifdef _WIN32
static const char *up_ps_src =
    "Texture2D tx : register(t0); Texture2D<float> dz : register(t1); SamplerState sm : register(s0); cbuffer C : register(b0) { float4 c; };\n"
    "struct O { float4 c : SV_Target; float z : SV_Depth; };\n"               /* c: shift of the small picture, 1 = it is enlarged here */
    "O main(float4 pos:SV_Position, float2 uv:TEXCOORD0) { O o; uint2 s; dz.GetDimensions(s.x, s.y);\n"
    "  float2 q = uv * s + c.xy; o.c = float4(tx.SampleLevel(sm, c.z > 0 ? q / s : uv, 0).rgb, 1);\n"
    "  o.z = dz.Load(int3(clamp(int2(q), 0, int2(s) - 1), 0)); return o; }\n";

static int up_init(void) {
    if (g_upt.ps) return 1;
    ID3DBlob *b = compile(up_ps_src, "ps_5_0");
    if (!b) return 0;
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_upt.ps);
    ID3D10Blob_Release(b);
    D3D11_DEPTH_STENCIL_DESC d = {0};
    d.DepthEnable = TRUE; d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ID3D11Device_CreateDepthStencilState(dev, &d, &g_upt.ds);
    D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_upt.cb);
    return g_upt.ps && g_upt.ds && g_upt.cb;
}

static void up_off(void) {
    g_up.want = 0;
    LOG("[gpu] FSR 3 upscaling stopped: full size from now on\n");
}

static int up_start(void) {
    Surface *s = cur_rt, *l = &g_up.lo;
    int w = (int)(s->hw / g_up.ratio + 0.5f), h = (int)(s->hh / g_up.ratio + 0.5f);
    ID3D11Texture2D *t[UP_N];
    if (!up_init() || !up_vk_size(w, h, s->hw, s->hh, t)) { up_off(); return 0; }
    for (int i = 0; i < UP_N; i++) if (g_upt.t[i].tex != t[i]) { mv_wrap(&g_upt.t[i], t[i]); g_up.last = 0; }
    if (l->hw != w || l->hh != h) {
        FxTex x = { l->tex, l->rtv, l->srv };
        fx_tex(&x, w, h, DXGI_FORMAT_B8G8R8A8_UNORM);
        l->tex = x.tex; l->rtv = x.rtv; l->srv = x.srv; l->hw = w; l->hh = h;
        zs_make(&g_up.lz, w, h);
    }
    if (!l->rtv || !g_up.lz.dsv || !g_up.lz.srv) { up_off(); return 0; }
    l->addr = s->addr; l->w = s->w; l->h = s->h; l->k = s->k; l->last_frame = frame_no;
    g_up.lz.w = s->w; g_up.lz.h = s->h;
    g_up.full = s; g_up.fz = cur_zs;
    up_vk_jitter(g_up.n++, &g_up.jx, &g_up.jy);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, l->rtv, g_up.clear);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, g_up.lz.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, g_up.clear_z, 0);
    const float zero[4] = {0};
    g_up.react = getenv("GT_UPNOREACT") ? NULL : g_upt.t[UP_REACT].rtv;      /* test: without the see-through map */
    ID3D11DeviceContext_ClearRenderTargetView(ctx, g_upt.t[UP_REACT].rtv, zero);
    g_up.on = 1;
    return 1;
}

static void up_finish(void) {
    Surface *l = &g_up.lo, *s = g_up.full;
    g_up.on = 0; g_up.done = 1;
    if (g_mv.scene == l) g_mv.scene = s;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    mv_camera();
    MvView v = g_mv.v;
    v.x = g_up.jx; v.y = g_up.jy; v.w = (float)l->hw; v.h = (float)l->hh; v.k = l->k; v.W = l->hw; v.H = l->hh;
    MvStats *st = &g_mv.st;
    g_mv.found = mv_match(dev, ctx, &v, compile, st);
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    float ms = (float)(1000.0 * (t.QuadPart - g_up.t.QuadPart) / f.QuadPart);
    g_up.t = t;
    int ok = g_mv.found && mv_draw(dev, ctx, &v, g_upt.t[UP_MV].rtv, g_upt.t[UP_Z].rtv, st);
    if (ok) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_upt.t[UP_COLOR].tex, (ID3D11Resource *)l->tex);
        UpFrame u = { g_up.jx, g_up.jy, st->znear, st->zfar, st->fov, ms < 100 ? ms : 100, st->reset || g_up.last + 1 != frame_no };
        ok = up_vk_run(&u);
        if (ok) g_up.last = frame_no; else up_off();
    }
    /* into the full surface, with its depth */
    const float c[4] = { g_up.jx, g_up.jy, ok ? 0.0f : 1.0f, 0 };
    ID3D11ShaderResourceView *in[2] = { ok ? g_upt.t[UP_OUT].srv : l->srv, g_up.lz.srv }, *none[2] = {0};
    D3D11_VIEWPORT vp = {0, 0, (float)s->hw, (float)s->hh, 0, 1};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_upt.cb, 0, NULL, c, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &s->rtv, g_up.fz ? g_up.fz->dsv : NULL);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, g_upt.ds, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, g_upt.ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &blit_sampler);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_upt.cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 2, in);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 2, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    s->dirty = 1; s->last_frame = frame_no;
    dc_gen++;
}

/* Every draw, before and after the stains and effects had their turn. 1 = the targets changed. */
static int up_before(int effects_done) {
    if (!g_up.want && !g_up.on) return 0;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return 0;
    float a = kf(K_COMPOSITE + 48), b = kf(K_COMPOSITE + 52), c = kf(K_COMPOSITE + 56);
    int persp = a * a + b * b + c * c > 1e-12f;
    if (effects_done) {
        if (!g_up.on || persp) return 0;
        up_finish();
        return 1;
    }
    if (!persp) { g_up.flat++; return 0; }
    if (!g_up.flat) g_up.persp++;
    return g_up.persp == 1 && !g_up.flat && g_up.had && !g_up.on && !g_up.done && cur_zs && up_start();
}

static void up_on_flip(void) {
    if (g_up.on) up_finish();
    static int log = -1; static uint32_t n, up;      /* GT_UPLOG=1: how many frames with a 3D scene were upscaled */
    if (log < 0) log = getenv("GT_UPLOG") != NULL;
    if (log && g_up.want && g_mv.persp >= 8) { up += g_up.done; if (++n % 300 == 0) LOG("[up] f%u: %u of %u frames with 3D upscaled\n", frame_no, up, n); }
    g_up.had = g_up.persp >= 8;
    g_up.done = g_up.persp = g_up.flat = 0;
}
#else
static int up_before(int effects_done) { (void)effects_done; return 0; }
static void up_on_flip(void) {}
#endif

/* GT_SHOT=N: write out/shots/fNNNNN.bmp every N frames (the flipped surface, guest resolution x GPU_SCALE). */
static void screenshot_tex(ID3D11Texture2D *src);
static void screenshot(Surface *s) { screenshot_tex(s->tex); }
/* GT_SHOTBB=1: GT_SHOT saves the presented back buffer (window size, after post-processing) instead. */
static void screenshot_tex(ID3D11Texture2D *src) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(src, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)src);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        char path[MAX_PATH];
        const char *dir = getenv("GT_SHOTDIR") ? getenv("GT_SHOTDIR") : "out\\shots";   /* GT_SHOTDIR=<dir> */
        CreateDirectoryA(dir, NULL);
        snprintf(path, sizeof path, "%s\\f%05u_t%05.1f.bmp", dir, frame_no, sched_now_100ns() / 1e7);
        FILE *f = fopen(path, "wb");
        if (f) {
            uint32_t w = d.Width, h = d.Height, sz = w * h * 4;
            uint8_t hdr[54] = {'B', 'M'};
            uint32_t v;
            v = 54 + sz; memcpy(hdr + 2, &v, 4);
            v = 54; memcpy(hdr + 10, &v, 4);
            v = 40; memcpy(hdr + 14, &v, 4);
            memcpy(hdr + 18, &w, 4);
            int32_t nh = -(int32_t)h; memcpy(hdr + 22, &nh, 4);
            hdr[26] = 1; hdr[28] = 32;
            memcpy(hdr + 34, &sz, 4);
            fwrite(hdr, 1, 54, f);
            for (uint32_t y = 0; y < h; y++) fwrite((uint8_t *)m.pData + y * m.RowPitch, 1, w * 4, f);
            fclose(f);
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
}

#ifdef __ANDROID__
/* on-screen controls (linux/touch.c): discs and rings, one full-screen pass blended over the frame */
static const char *touch_ps_src =
    "cbuffer T : register(b0) { float4 c[24]; float4 col[24]; float4 n; };\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "  float4 o = 0;\n"
    "  float2 px = uv * n.zw;\n"   /* SV_Position read back wrong here on DXVK/Adreno; uv spans the back buffer */
    "  for (int i = 0; i < (int)n.x; i++) {\n"
    "    float d = length(px - c[i].xy);\n"
    "    float a = c[i].w > 0 ? saturate(1 - abs(d - c[i].z) / c[i].w) : saturate(c[i].z - d);\n"
    "    float k = col[i].a * a;\n"
    "    o = float4(col[i].rgb * k, k) + o * (1 - k);\n"
    "  }\n"
    "  return o; }\n";
static void touch_draw(void) {
    static ID3D11PixelShader *ps;
    static ID3D11Buffer *cb;
    static ID3D11BlendState *blend;
    static int failed;
    if (failed) return;
    float sh[24][8];
    int n = touch_shapes(sh, 24, (int)bb_w, (int)bb_h);
    static int logged;
    if (!logged++) LOG("[touch] overlay: %d shapes on %ux%u\n", n, bb_w, bb_h);
    if (!n) return;
    if (!ps) {
        ID3DBlob *b = compile(touch_ps_src, "ps_5_0");
        if (!b || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps))) {
            failed = 1;
            LOG("[touch] overlay shader failed\n");
            return;
        }
        ID3D10Blob_Release(b);
        D3D11_BUFFER_DESC bd = {sizeof(float) * 4 * 49, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb);
        D3D11_BLEND_DESC bl = {0};
        bl.RenderTarget[0].BlendEnable = TRUE;
        bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11Device_CreateBlendState(dev, &bl, &blend);
    }
    float k[49][4];
    memset(k, 0, sizeof k);
    for (int i = 0; i < n; i++) {
        memcpy(k[i], sh[i], 4 * sizeof(float));
        memcpy(k[24 + i], sh[i] + 4, 4 * sizeof(float));
    }
    k[48][0] = (float)n;
    k[48][2] = (float)bb_w;
    k[48][3] = (float)bb_h;
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, k, 0, 0);
    D3D11_VIEWPORT vp = {0, 0, (float)bb_w, (float)bb_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bb_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    D3D11_RECT all = {0, 0, (LONG)bb_w, (LONG)bb_h};   /* the present pass scissors to the 4:3 area */
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &all);
    ID3D11DeviceContext_OMSetBlendState(ctx, blend, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
}
#else
static void touch_draw(void) {}
#endif

static void flip_impl(uint32_t addr) {
    if (!ready()) return;
    frame_no++;
    if (frame_no % 30 == 0 && hdtex_over_budget()) {
        /* HD textures past the VRAM budget: drop cache entries idle for 3 s so their HD views can be freed */
        for (int i = 0; i < TEX_CACHE; i++) {
            TexEntry *e = &tcache[i];
            if (!e->srv || frame_no - e->last_frame < 90) continue;
            ID3D11ShaderResourceView_Release(e->srv); e->srv = NULL;
            if (e->tex) { ID3D11Texture2D_Release(e->tex); e->tex = NULL; }
            e->hd = -1;
        }
        hdtex_trim(dev);
    }
    Surface *s = find_rt(addr);
    gpu_scene_draws = scene_cnt; scene_cnt = 0;
    zoom_frame();
    Surface *scene = g_up.on && s == g_up.full ? &g_up.lo : s;
    if (g_stain_n && !g_st.done && g_st.frame == frame_no && g_st.persp >= 8 && g_st.best_nv && scene == g_st.rt) { g_st.done = 1; gore_draw_stains(); }
    fx_on_flip(scene);
    up_on_flip();
    mv_on_flip(s);
    if (s) surface_resolve(s);
    static int shot_every = -1;
    if (shot_every < 0) { const char *e = getenv("GT_SHOT"); shot_every = e ? atoi(e) : 0; }
    static int shot_bb = -1;
    if (shot_bb < 0) { const char *e = getenv("GT_SHOTBB"); shot_bb = e && *e == '1'; }
    static int shot_from = -1;
    if (shot_from < 0) { const char *e = getenv("GT_SHOTFROM"); shot_from = e ? atoi(e) : 0; }   /* GT_SHOTFROM=N: no shots before frame N */
    if (s && shot_every > 0 && frame_no % shot_every == 0 && (int)frame_no >= shot_from && !shot_bb) screenshot(s);
    if (s) {
        present_surface(s);
    } else {
        static int warned;
        if (warned++ < 4) LOG("[gpu] flip: no surface at %08X\n", addr);
    }
#ifdef _WIN32   /* Linux: the SDL window keeps its F11 */
    {   /* RECOMP SETTINGS > Display > Fullscreen: switch now when the setting changes (F11 stays free in between) */
        static int fgen = -1, fwant = -1; extern int g_rs_gen;
        if (fgen != g_rs_gen) {
            fgen = g_rs_gen;
            const char *e = getenv("GT_FULLSCREEN");
            int want = e && *e == '1';
            if (fwant >= 0 && want != fwant && g_hwnd) {
                int is = !(GetWindowLongW(g_hwnd, GWL_STYLE) & WS_OVERLAPPEDWINDOW);
                if (want != is) PostMessageW(g_hwnd, WM_KEYDOWN, VK_F11, 0);
            }
            fwant = want;
        }
    }
#endif
    if (s) invui_draw(dev, ctx, bb_rtv, bb_w, bb_h, s->k, 1, compile);   /* GT_INVUI=1: HD inventory (invui.c) */
    mv_after_flip();
    if (s && shot_bb && shot_every > 0 && frame_no % shot_every == 0 && (int)frame_no >= shot_from) {
        ID3D11Texture2D *bb = bb_texture();
        if (bb) {
            screenshot_tex(bb);
            ID3D11Texture2D_Release(bb);
        }
    }
    touch_draw();
    bb_present();
    last_flip_tick = GetTickCount();
    if (frame_no % 300 == 0) {
        static DWORD t0;
        DWORD t = GetTickCount();
        int ne = 0;   /* live enemy slots (0xBD4D80, stride 0x394) */
        for (int k = 0; k < 64; k++) ne += RD32(0xBD4D80u + k * 0x394u) != 0;
        LOG("[gpu] per frame: draws %u verts %u, tex memo %u hashed %u (%u KB) new %u, enemies %d\n", st_draws / 300,
            st_verts / 300, st_memo / 300, st_hash / 300, st_hashkb / 300, st_miss / 300, ne);
        st_memo = st_hash = st_hashkb = st_miss = st_draws = st_verts = 0;
        LOG("[gpu] frame %u: %.1f fps (%d pixel shaders, %d render targets)\n", frame_no,
            t0 ? 300000.0 / (double)(t - t0) : 0.0, n_ps, n_rts);
        t0 = t;
    }
}

/* ---------------- overlay (WMV video plane) ---------------- */

static ID3D11Texture2D *ov_tex;
static ID3D11ShaderResourceView *ov_srv;
static uint32_t ov_w, ov_h, ov_last_frames;

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void vblank_impl(void) {
    NvOverlay o;
    if (!nv2a_overlay(&o)) return;
    if (GetTickCount() - last_flip_tick < 250) {             /* 3D frames own the screen */
        /* A movie frame queued while 3D frames were shown is used up: without this the last frame of a skipped
         * movie came back at the next pause in flips (the load after the character select), and its buffer,
         * freed by then, is zero YUV = a green screen. */
        static int keep = -1;                                /* GT_OVLKEEP=1: the old behaviour, for comparison */
        if (keep < 0) keep = getenv("GT_OVLKEEP") != NULL;
        if (!keep && o.frames != ov_last_frames) {
            static int logged;
            if (logged++ < 4) LOG("[ovl] frame %u queued under 3D frames: dropped\n", o.frames);
            ov_last_frames = o.frames;
        }
        return;
    }
    if (o.frames == ov_last_frames) return;
    ov_last_frames = o.frames;
    {   /* GT_OVLLOG=1: a movie frame shown after a pause of a second or more (start of a movie, or a stale one) */
        static int on = -1; static DWORD last;
        DWORD now = GetTickCount();
        if (on < 0) on = getenv("GT_OVLLOG") != NULL;
        if (on && now - last > 1000 && (uint64_t)o.addr + 8 <= RAM_SIZE)
            LOG("[ovl] frame %u shown %u ms after the last flip, first bytes %02X %02X %02X %02X\n", o.frames,
                (unsigned)(now - last_flip_tick), g_mem[o.addr], g_mem[o.addr + 1], g_mem[o.addr + 2], g_mem[o.addr + 3]);
        last = now;
    }
    if (!ready()) return;
    if (o.w > 2048 || o.h > 2048 || (uint64_t)o.addr + (uint64_t)o.pitch * o.h > RAM_SIZE) return;
    /* HD movie (hdmovie.c): picture N of the upscaled file in place of the game's picture N */
    uint32_t hd_w = 0, hd_h = 0, hd_i = 0;
    const uint8_t *hd = hdmovie_frame(o.frames, &hd_w, &hd_h, &hd_i);
    uint32_t tw = hd ? hd_w : o.w, th = hd ? hd_h : o.h;
    if (hd) hdmovie_check(hd_i, g_mem + o.addr, o.w, o.h, o.pitch);
    if (!ov_tex || ov_w != tw || ov_h != th) {
        if (ov_tex) { ID3D11ShaderResourceView_Release(ov_srv); ID3D11Texture2D_Release(ov_tex); }
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = tw; d.Height = th; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &ov_tex);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)ov_tex, NULL, &ov_srv);
        ov_w = tw; ov_h = th;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ov_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (uint32_t y = 0; hd && y < th; y++) memcpy((uint8_t *)m.pData + y * m.RowPitch, hd + (size_t)y * tw * 4, tw * 4);
    for (uint32_t y = 0; !hd && y < o.h; y++) {
        const uint8_t *src = g_mem + o.addr + y * o.pitch;     /* YUY2: Y0 U Y1 V */
        uint8_t *dst = (uint8_t *)m.pData + y * m.RowPitch;
        for (uint32_t x = 0; x + 1 < o.w; x += 2, src += 4, dst += 8) {
            int u = src[1] - 128, v = src[3] - 128;
            for (int k = 0; k < 2; k++) {
                int c = (src[k * 2] - 16) * 298;
                dst[k * 4 + 0] = clamp8((c + 409 * v + 128) >> 8);
                dst[k * 4 + 1] = clamp8((c - 100 * u - 208 * v + 128) >> 8);
                dst[k * 4 + 2] = clamp8((c + 516 * u + 128) >> 8);
                dst[k * 4 + 3] = 255;
            }
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ov_tex, 0);
    float ow = (float)(o.ow ? o.ow : 640), oh = (float)(o.oh ? o.oh : 480);
    present_srv(ov_srv, (float)o.ox, (float)o.oy, ow, oh);
    touch_draw();
    bb_present();
    static int shot_every = -1;
    if (shot_every < 0) { const char *e = getenv("GT_SHOT"); shot_every = e ? atoi(e) : 0; }
    if (shot_every > 0 && o.frames % shot_every == 0) {
        /* dump the decoded overlay frame */
        char path[64];
        CreateDirectoryA("out\\shots", NULL);
        snprintf(path, sizeof path, "out\\shots\\ov%05u.ppm", o.frames);
        FILE *f = fopen(path, "wb");
        if (f && hd) {                                       /* the HD picture as shown; the game's own one follows */
            fprintf(f, "P6\n%u %u\n255\n", tw, th);
            for (uint32_t i = 0; i < tw * th; i++) fwrite(hd + (size_t)i * 4, 1, 3, f);
            fclose(f);
            snprintf(path, sizeof path, "out\\shots\\ov%05u_game.ppm", o.frames);
            f = fopen(path, "wb");
        }
        if (f) {
            fprintf(f, "P6\n%u %u\n255\n", o.w, o.h);
            for (uint32_t y = 0; y < o.h; y++) {
                const uint8_t *src = g_mem + o.addr + y * o.pitch;
                for (uint32_t x = 0; x + 1 < o.w; x += 2, src += 4) {
                    int u = src[1] - 128, v = src[3] - 128;
                    for (int k = 0; k < 2; k++) {
                        int c = (src[k * 2] - 16) * 298;
                        uint8_t px[3] = {clamp8((c + 409 * v + 128) >> 8), clamp8((c - 100 * u - 208 * v + 128) >> 8),
                                         clamp8((c + 516 * u + 128) >> 8)};
                        fwrite(px, 1, 3, f);
                    }
                }
            }
            fclose(f);
        }
    }
}

/* ---------------- public entry points (serialized: pusher thread and DPC thread) ---------------- */

static SRWLOCK gpu_lock = SRWLOCK_INIT;

void gpu_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    AcquireSRWLockExclusive(&gpu_lock); draw_impl(topo, v, nv, idx, ni); ReleaseSRWLockExclusive(&gpu_lock);
}
void gpu_clear(uint32_t flags) {
    AcquireSRWLockExclusive(&gpu_lock); clear_impl(flags); ReleaseSRWLockExclusive(&gpu_lock);
}
void gpu_flip(uint32_t addr) {
    AcquireSRWLockExclusive(&gpu_lock); flip_impl(addr); dc_gen++; ReleaseSRWLockExclusive(&gpu_lock);
}
void gpu_vblank(void) {
    AcquireSRWLockExclusive(&gpu_lock); vblank_impl(); dc_gen++; ReleaseSRWLockExclusive(&gpu_lock);
}
