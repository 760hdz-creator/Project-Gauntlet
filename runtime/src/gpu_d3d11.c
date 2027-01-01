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
#include "rb.h"
#include <stddef.h>
#include "fogsim.h"
#include "weather.h"
#include <windows.h>
#include <d3d11_1.h>
#ifdef _WIN32
#include <dxgi1_6.h>
#endif
#include <d3dcompiler.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "kelvin.h"
#include "hdtex.h"
#include "rt_vk.h"
#include "rig.h"
#include "vk_present.h"
#include "mvec.h"
#include "invui.h"
#include "hdmovie.h"
#include "hdstatus.h"
#ifdef _WIN32
#include "vk_up.h"
#endif

static float g_scale = 0; /* GT_SCALE=1..8: host render-target scale over the guest resolution; 0 = from the monitor */
#include "nis.h"
static int g_nis;       /* GT_FSR=8 to 10: NVIDIA Image Scaling does the enlarging (same sizes as FSR 1; g_fsr holds the ratio) */
static float g_fsr = 0;   /* GT_FSR=1 Quality, 2 Balanced, 3 Performance: the window has this many times the lines drawn; 0 = off */
static float g_mipbias = 0;
static int g_msaa = 4;    /* GT_MSAA=1/2/4/8: samples per pixel on host render targets */
#define GPU_SCALE g_scale
static float g_comp[16];   /* this draw's composite matrix, camera zoom applied (comp_load) */
static float g_pan[2];        /* this frame's picture shift in half screens (live camera, hle.c fill_state), 0 outside a level */
static float g_zoom = 1.0f;   /* this frame's zoom: GT_ZOOM / 100 while a level with joined players is on screen, else 1 */
static float g_wide = 1;  /* widescreen: main 640x480 targets are this much wider (GT_WIDESCREEN=0 off, GT_ASPECT=w:h) */
static int g_aniso = 16;  /* GT_ANISO=0/1..16: anisotropic filtering on minifying linear samplers */

static HWND g_hwnd;
static HWND g_vk_wnd;   /* the child window Vulkan shows its picture in (vk_open) */
char g_gpu_names[4][96];   /* the PC's graphics cards in DXGI order (GT_GPU=1..4), "" = none; shown by RECOMP SETTINGS */
void *gpu_window(void) { return (void *)g_hwnd; }   /* invui.c: the mouse in RECOMP SETTINGS */
static ID3D11Device *dev;
/* The game sends about 10000 draws a frame, most of them a few triangles with the state of the one before. draw_impl holds such draws
 * (batch: their indices follow each other in the index ring) and sends them as one. So everything else that touches the context has to
 * send them first: "ctx" does that by itself, wherever it is used on the game's side. The pacer thread (pc_thread) uses ctx_raw: it only
 * asks a query and copies finished pictures, and must never send the game's draws. GT_MERGE=0: every draw on its own. */
static ID3D11DeviceContext *ctx_raw;
static struct { UINT n, first; void *vmap, *imap; } batch;      /* n indices from first; vmap, imap: the rings are open for writing */
static void batch_send(void);
static inline ID3D11DeviceContext *ctx_now(void) { if (batch.n || batch.vmap) batch_send(); return ctx_raw; }
#define ctx ctx_now()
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

/* The mouse pointer goes away after two seconds without a move and comes back with the next one. */
static int g_cur_off; static POINT g_cur_at;
/* A pad is no input for Windows: without this the screens go to sleep and the PC after them while somebody plays. Not while the
 * window is minimised. The request ends with this thread. */
static void keep_awake(int on) { SetThreadExecutionState(on ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS); }

/* Esc = START of player 1 (hle.c fill_state). A short tap counts for at least 60 ms, so that the game cannot miss it. */
static volatile LONG g_esc_down; static volatile DWORD g_esc_t;
int gpu_esc(void) { return g_esc_down || (g_esc_t && GetTickCount() - g_esc_t < 60); }

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: keep_awake(1); SetTimer(h, 1, 2000, NULL); GetCursorPos(&g_cur_at); break;
    case WM_SIZE:
        keep_awake(w != SIZE_MINIMIZED);
        if (g_vk_wnd && w != SIZE_MINIMIZED) SetWindowPos(g_vk_wnd, NULL, 0, 0, LOWORD(l), HIWORD(l), SWP_NOZORDER | SWP_NOACTIVATE);
        break;
    case WM_MOUSEMOVE: {   /* Windows also sends one when nothing moved */
        POINT p; GetCursorPos(&p);
        if (p.x == g_cur_at.x && p.y == g_cur_at.y) break;
        g_cur_at = p; SetTimer(h, 1, 2000, NULL);
        if (g_cur_off) { g_cur_off = 0; SetCursor(LoadCursor(NULL, IDC_ARROW)); }
        break;
    }
    case WM_TIMER:
        if (w == 1 && !g_cur_off) {
            POINT p; RECT r; GetCursorPos(&p); GetClientRect(h, &r); MapWindowPoints(h, NULL, (POINT *)&r, 2);
            HWND u = WindowFromPoint(p);
            if (PtInRect(&r, p) && (u == h || IsChild(h, u))) { g_cur_off = 1; g_cur_at = p; SetCursor(NULL); }
        }
        break;
    case WM_SETCURSOR: if (g_cur_off && LOWORD(l) == HTCLIENT) { SetCursor(NULL); return TRUE; } break;
    case WM_CLOSE: LOG("[gpu] window closed\n"); ExitProcess(0);
    case WM_APP + 77: {   /* a child window for a picture, made on this (the window's) thread: p2_open's (w 0), vk_open's (w 1: layered) */
        RECT r; GetClientRect(h, &r);
        HWND c = CreateWindowExW(WS_EX_NOPARENTNOTIFY | (w ? WS_EX_LAYERED : 0), L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_DISABLED | 0x4 /* SS_BLACKRECT */, 0, 0,
                                 r.right, r.bottom, h, NULL, GetModuleHandleW(NULL), NULL);
        if (!c) LOG("[gpu] child window: error %lu\n", GetLastError());
        if (c && w) SetLayeredWindowAttributes(c, 0, 255, LWA_ALPHA);
        return (LRESULT)c;
    }
    case WM_APP + 78: if (w) DestroyWindow((HWND)w); return 0;   /* p2_close */
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { if (!g_esc_down) g_esc_t = GetTickCount(); g_esc_down = 1; return 0; }   /* pauses; Alt+F4 and the X close the game */
        if (w == VK_F11) { toggle_fullscreen(h); return 0; }
        break;
    case WM_KEYUP: if (w == VK_ESCAPE) { g_esc_down = 0; return 0; } break;
    case WM_KILLFOCUS: g_esc_down = 0; break;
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
    /* the window's icon (title bar, taskbar, Alt+Tab): resource 1 of the exe (tools/gt_build.py icon_res); an exe built
       without it reads gauntlet.ico, which the installer writes next to the exe. Neither: Windows' plain icon. */
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) {
        WCHAR ip[MAX_PATH + 16]; DWORD n = GetModuleFileNameW(NULL, ip, MAX_PATH);
        while (n && ip[n - 1] != L'\\' && ip[n - 1] != L'/') n--;
        lstrcpyW(ip + n, L"gauntlet.ico");
        wc.hIcon = (HICON)LoadImageW(NULL, ip, IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
    }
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
        { const char *as = getenv("GT_ASPECT"); int aw = 0, ah = 0;   /* a chosen aspect ratio: the window has that shape */
          if (!(ws && *ws == '0') && as && sscanf(as, "%d:%d", &aw, &ah) == 2 && aw > 0 && ah > 0) { ww = (int)((double)wh * aw / ah); if (ww > mw - 64) { ww = mw - 64; wh = (int)((double)ww * ah / aw); } } }
    }
    RECT r = {0, 0, ww, wh};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (mp.found) { x = mp.pick.left + 32; y = mp.pick.top + 32; }
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Gauntlet Dark Legacy (recomp)", WS_OVERLAPPEDWINDOW,
                             x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    { RECT w, c; GetWindowRect(g_hwnd, &w); GetClientRect(g_hwnd, &c);   /* the frame is as thick as this monitor's scaling makes it */
      if (c.right != ww || c.bottom != wh) SetWindowPos(g_hwnd, NULL, 0, 0, w.right - w.left + ww - c.right, w.bottom - w.top + wh - c.bottom, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); }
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

/* Compiled shaders are kept in out/shaders (GT_SHADERCACHE=0: not), named after two hashes of their source: building them all
 * took most of the 1.1 s the picture stood still on entering the Tower. A damaged file is refused by the device's own checksum
 * only when the shader is made, so the size and a hash of the code are checked here. */
static uint64_t sc_hash(const char *p, size_t n, uint64_t h) {
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)p[i]) * 1099511628211ull;
    return h ^ h >> 29;
}
static double g_sc_ms; static int g_sc_built, g_sc_read;
#ifdef _WIN32
static int sc_path(char *o, size_t cap, const char *src, const char *target) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("GT_SHADERCACHE"); on = !(e && *e == '0') && (CreateDirectoryA("out\\shaders", NULL) || GetLastError() == ERROR_ALREADY_EXISTS); }
    size_t n = strlen(src);
    snprintf(o, cap, "out\\shaders\\%s_%016llx%016llx.bin", target, (unsigned long long)sc_hash(src, n, 14695981039346656037ull), (unsigned long long)sc_hash(src, n, 0x9E3779B97F4A7C15ull));
    return on;
}
static ID3DBlob *sc_load(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    uint64_t hd[2]; ID3DBlob *b = NULL;
    if (fread(hd, 8, 2, f) == 2 && hd[0] > 32 && hd[0] < (16u << 20) && SUCCEEDED(D3DCreateBlob((SIZE_T)hd[0], &b))) {
        char *d = (char *)ID3D10Blob_GetBufferPointer(b);
        if (fread(d, 1, (size_t)hd[0], f) != hd[0] || sc_hash(d, (size_t)hd[0], 1) != hd[1]) { ID3D10Blob_Release(b); b = NULL; }
    }
    fclose(f);
    return b;
}
static void sc_save(const char *path, ID3DBlob *b) {
    char tmp[300]; snprintf(tmp, sizeof tmp, "%s.%lu", path, GetCurrentThreadId());   /* two games at once: each writes its own, then renames */
    FILE *f = fopen(tmp, "wb"); if (!f) return;
    const char *d = (const char *)ID3D10Blob_GetBufferPointer(b); uint64_t hd[2] = {ID3D10Blob_GetBufferSize(b), 0};
    hd[1] = sc_hash(d, (size_t)hd[0], 1);
    int ok = fwrite(hd, 8, 2, f) == 2 && fwrite(d, 1, (size_t)hd[0], f) == hd[0];
    if (fclose(f) || !ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp);
}
#endif

static ID3DBlob *compile_now(const char *src, const char *target);
static ID3DBlob *compile(const char *src, const char *target) {
    LARGE_INTEGER t0, t1, fq; QueryPerformanceCounter(&t0); QueryPerformanceFrequency(&fq);
#ifdef _WIN32
    char path[260]; int on = sc_path(path, sizeof path, src, target);
    ID3DBlob *b = on ? sc_load(path) : NULL;
    if (b) g_sc_read++;
    else { b = compile_now(src, target); g_sc_built++; if (b && on) sc_save(path, b); }
#else
    ID3DBlob *b = compile_now(src, target); g_sc_built++;
#endif
    QueryPerformanceCounter(&t1); g_sc_ms += (double)(t1.QuadPart - t0.QuadPart) * 1000 / fq.QuadPart;
    return b;
}
static ID3DBlob *compile_now(const char *src, const char *target) {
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
    "#ifdef NO_SHARPEN\n  w = 0;\n#endif\n"                                 /* after NIS, which sharpens while it scales */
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
static ID3D11Buffer *vs_cb, *ps_cb, *vbuf, *ibuf;   /* rings: the vertices and the indices of the game's draws */
static ID3D11SamplerState *blit_sampler;
#define VBUF_SIZE (20u << 20)
#define IBUF_SIZE (4u << 20)
static UINT vbuf_pos = VBUF_SIZE, ibuf_pos;

typedef struct { float M[16]; float vp[4]; float zs[4]; float T[64]; float ten[4]; } VSConst;
typedef struct { float C0[8][4]; float C1[8][4]; float fogc[4]; float at[4]; float tsz[4][4]; float rea[4]; float fog[4]; float mtl[4]; float mid[4]; } PSConst;

/* The busiest scenes have over 9000 draws a frame, nearly all with the state of the draw before them. draw_impl keeps
 * what it set last (dc) and sets only what changed. Every other change of the context's state has to bump dc_gen:
 * the macros below do it for this file; code outside it runs from the flip or from a draw hook, which bump it too. */
static uint32_t dc_gen = 1;
static struct {
    uint32_t gen;
    int topo, vc_ok, pc_ok, rig;      /* rig: the item shader and its buffers are bound (rig.h) */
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
static char g_shot_sfx[24];   /* GT_PCDUMP: added to the name of a saved picture */
/* our own in-between frames (GT_INTERP, see ip_on_flip) */
static void ip_wrap(void); static void ip_rec_clear(uint32_t flags); static void ip_rec_fx(void); static int ip_mv0 = -1;
/* GT_FG=3, our in-between frames at the screen's rate: a thread of its own (the pacer) owns the swap chain. It waits for each
 * refresh of the screen the window is on and shows the next picture of its queue. The game draws its real frame into
 * g_pc.real instead of the swap chain; at the flip ours (and the real one) go into slots and their numbers into the queue. */
#ifdef _WIN32
#define PC_SLOTS 8
#define PC_Q 24
static struct {
    int on, want, run, cs_ok, built, nb;
    CRITICAL_SECTION cs; HANDLE th;
    ID3D11Texture2D *real;
    struct { ID3D11Texture2D *tex; ID3D11RenderTargetView *rtv; int busy; UINT w, h; DXGI_FORMAT fmt; HANDLE sh; ID3D11Query *q; } slot[PC_SLOTS];   /* sh, q: for the second device (g_p2) */
    int next, q[PC_Q], qh, qn, keep;      /* keep: the pacer throws away above this many waiting */
    IDXGIOutput *out;
    double period;                         /* ms between two refreshes of the screen, measured by the pacer */
    double ph, fdt; LARGE_INTEGER last, f; /* the next picture's time (0 the last real frame, 1 this one); ms between real frames */
    int batch[8];                          /* this frame's pictures: a slot, or -1 for the real frame */
    uint32_t shown, repeat, drop, late;    /* per refresh: a new picture, nothing new, a picture thrown away, a refresh missed */
    float tlog[16]; int tn;
    int div, good, wait;                   /* load limit (pc_load): a picture every div refreshes; windows since the last change, and how many to wait before trying more */
    uint32_t w_n, w_bad;                   /* its window: refreshes and those without their picture, in level frames */
    uint32_t notready;                     /* refreshes at which the next picture was not drawn yet (second device) */
    double t_wait, t_lock, t_work, m_wait, m_lock, m_work, t_copy, t_pres; uint32_t t_n, n_slow;   /* ms per refresh: the vblank wait, the wait for the lock, copy + present (sums and worst) */
} g_pc;
#endif
/* HDR (GT_HDR=1, see "HDR" below): the game still draws SDR, into g_pc.real; one pass makes the scRGB picture (16-bit float, 1.0 =
 * 80 nits) of the swap chain from it: SDR white at the paper white, the brightest parts of 3D frames up toward the screen's peak. */
static struct {
    int on, d3, gen, want, force, hl, test, tick;   /* on: the swap chain is FP16 now; d3: this frame is a 3D level frame */
    float paper, peak, knee;                         /* nits; knee: where the highlights start (linear SDR light) */
    float disp_white, disp_peak; int disp_hdr;       /* the screen the window is on */
    ID3D11PixelShader *ps; ID3D11Buffer *cb; int failed;
    ID3D11RenderTargetView *rtv;                     /* the swap chain's back buffer (FP16) */
    ID3D11Texture2D *srv_of; ID3D11ShaderResourceView *real_srv;   /* g_pc.real as a texture to read */
    ID3D11Texture2D *tmp; ID3D11RenderTargetView *tmp_rtv; ID3D11ShaderResourceView *tmp_srv; UINT tw, th;   /* SDR, back buffer size */
} g_hdr;
static void hdr_convert(ID3D11ShaderResourceView *src, ID3D11RenderTargetView *dst, int expand);
int bugrep_key(void); void bugrep_save(const uint8_t *px, int w, int h, int pitch, int rgba, unsigned frame);
static int hdr_tmp(void); static ID3D11Texture2D *bb_texture(void); extern int gpu_scene_draws;
static int ip_multi_want(void) {   /* GT_FG=3: our in-between frames at the screen's rate, through DXGI */
    static int gen = -1, on; extern int g_rs_gen;
#ifdef _WIN32
    if (gen != g_rs_gen) { const char *e = getenv("GT_FG"); on = e && *e == '3'; gen = g_rs_gen; }
#endif
    return on;
}
static void ip_rec_draw(int topo, const KVertex *v, uint32_t nv, uint32_t ni, UINT first, INT base, int mv0);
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
static void ip_rec_stain(Surface *rt, const KVertex *v, uint32_t nv, uint32_t ni, UINT first, INT base, const VSConst *vc,
                         ID3D11PixelShader *ps, void *bs, void *ds, void *rs);
typedef struct { uint32_t addr; int w, h; ID3D11Texture2D *tex; ID3D11DepthStencilView *dsv, *dsv_ro; ID3D11ShaderResourceView *srv; } ZSurface;   /* dsv_ro: test against it while a shader reads it */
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
    if (z->tex) { ID3D11Texture2D_Release(z->tex); ID3D11DepthStencilView_Release(z->dsv); if (z->srv) ID3D11ShaderResourceView_Release(z->srv); z->srv = NULL;
                  if (z->dsv_ro) ID3D11DepthStencilView_Release(z->dsv_ro); z->dsv_ro = NULL; }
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
    dd.Flags = D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL;
    z->dsv_ro = NULL;
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)z->tex, &dd, &z->dsv_ro);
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
    int dlss;                                 /* GT_FSR=11 to 15: NVIDIA DLSS does it (sl_up.cpp; 1 DLAA, 2 Quality, 3 Balanced, 4 Performance, 5 Ultra Performance) */
} g_up;
#ifdef _WIN32   /* the two upscalers do the same job with the same textures (vk_up.h) */
#define up_size(w, h, ow, oh, t) (g_up.dlss ? up_sl_size(w, h, ow, oh, t) : up_vk_size(w, h, ow, oh, t))
#define up_jitter(i, x, y) (g_up.dlss ? up_sl_jitter(i, x, y) : up_vk_jitter(i, x, y))
#define up_run(f) (g_up.dlss ? up_sl_run(f) : up_vk_run(f))
#define UP_NAME (g_up.dlss == 1 ? "DLAA" : g_up.dlss ? "DLSS" : "FSR 3")
static int g_sl;                              /* NVIDIA Streamline is in use (DLSS or Reflex): Present goes through it */
static int g_slvk;                            /* ... on the Vulkan device, for DLSS frame generation (GT_FG=4) */
#define SWAP_PRESENT(sw) (g_sl ? up_sl_present(sw, 0, 0) : IDXGISwapChain_Present(sw, 0, 0))
#else
#define SWAP_PRESENT(sw) IDXGISwapChain_Present(sw, 0, 0)
#endif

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
    "cbuffer F : register(b0) { float4 cam; float4 zp; float4 sz; float4 par; float4 dir; float4 ra; float4 rb; float4 rc; };\n"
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
    "Texture2D t8 : register(t8); Texture2D t9 : register(t9); Texture2D t10 : register(t10); Texture2D t11 : register(t11); Texture2D t12 : register(t12);\n"
    "Texture2D t6 : register(t6); cbuffer G : register(b2) { float4 wx; float4 wy; float4 wz; float4 fd; float4 fs; float4 ft; float4 bu; float4 bv; float4 fv; float4 fw; };\n"
    "float Hs(float3 p) { p = frac(p * 0.1031); p += dot(p, p.zyx + 31.32); return frac((p.x + p.y) * p.z); }\n"
    "float Ns(float3 x) { float3 i = floor(x), f = frac(x); f = f * f * (3 - 2 * f); float2 o = float2(0, 1);\n"
    "  return lerp(lerp(lerp(Hs(i), Hs(i + o.yxx), f.x), lerp(Hs(i + o.xyx), Hs(i + o.yyx), f.x), f.y),\n"
    "              lerp(lerp(Hs(i + o.xxy), Hs(i + o.yxy), f.x), lerp(Hs(i + o.xyy), Hs(i + o.yyy), f.x), f.y), f.z); }\n"
    /* does q see the point at q + e? Six looks at the depth picture on the way */
    "float See(float3 q, float3 e, float end, float jit) { [loop] for (int k = 0; k < 6; k++) { float3 o = q + e * (end * (k + 0.3 + 0.7 * jit) / 6); if (o.z < 0.5) break;\n"
    "    float2 g = float2(o.x / o.z * cam.x + cam.z, o.y / o.z * cam.y + cam.w), u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "    if (u.x < 0 || u.y < 0 || u.x > 1 || u.y > 1) break; float dz = o.z - Wd(int2(u * sz.zw)); if (dz > 0.012 * o.z + 0.3 && dz < 9) return 0.0; } return 1.0; }\n"
    "#if PASS == 5\n"                                    /* lights and their highlights */
    "struct O5 { float4 a:SV_Target0; float4 b:SV_Target1; };\n"
    "#define R5(x, y) { O5 o_; o_.a = (x); o_.b = (y); return o_; }\n"
    "O5 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) {\n"
    "#else\n"
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "#endif\n"
    "#if PASS == 6\n"                                    /* normal + view depth for the ray tracing (rt_vk.c) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); return c.z > 1e8 ? float4(0, 0, -1, 1e9) : float4(N(p, c), c.z);\n"
    "#elif PASS == 0\n"                                  /* ambient occlusion (par.w = depth pixels per output pixel) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); if (c.z > 1e8) return 1;\n"
    "  if (ln.w > 0.5) return (rq.Load(int3(pos.xy, 0)).z & 255) / 255.0;\n"   /* ray-traced */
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
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); if (c.z > 1e8) R5(0, 0);\n"
    "  float3 n = N(p, c), s = 0; float jit = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715))));\n"
    "  float3 vd = -normalize(c); float gl = 0; float4 sn = t9.Load(int3(pos.xy, 0));\n"
    "  float3 n2 = sn.a > 0.5 ? normalize(sn.xyz * 2 - 1) : n, nb = n2;\n"                 /* smooth shading (fx_smooth): the normal of the mesh, not of the triangle */
    "  if (dir.z == 10) R5(float4(nb * 0.5 + 0.5, 1), 0);\n"
    "  if (dir.z == 5) R5(float4(t2.Load(int3(p, 0)).rg, 0, 1), 0);\n"
    /* PBR (dir.y < 0, strength -dir.y): smoothness and metal of the material buffer, the base colour of the scene */
    "  float4 m1 = t2.Load(int3(p, 0)); bool pb = dir.y < 0 && m1.g > 0.5, ch = m1.g > 0.5 && m1.g < 0.7 && sn.a > 0.9; float ro = pb ? clamp(1 - m1.b, 0.3, 1) : 1, mt = pb ? saturate((m1.g - 0.8) / 0.2) : 0;\n"
    "  float a2 = ro * ro * ro * ro, kv = (ro + 1) * (ro + 1) / 8; float3 f0 = pb ? lerp(0.04, tx.Load(int3(p, 0)).rgb, mt) : 0, sp = 0;\n"
    "  if (dir.z == 8) R5(float4(mt, pb ? m1.b : 0, m1.g > 0.5 ? 0.25 : 0, 1), 0);\n"
    "  if (dir.z == 6) { uint a = ln.w > 0.5 ? (rq.Load(int3(pos.xy, 0)).w & 255) : 0; R5(float4(a == 3, a == 1, a == 2 || a == 4, 1), 0); }\n"
    "  if (dir.z == 7) { uint3 q = ln.w > 0.5 ? rq.Load(int3(pos.xy, 0)).xyz : 0; float m = 1; [loop] for (int j = 0; j < (int)ln.y; j++)\n"
    "    if (length(lp[j].xyz - c) < lp[j].w) m = min(m, ((j < 8 ? q.x : q.y) >> ((uint)(j & 7) * 4) & 15) / 15.0); R5(float4(m, m, q.z / 255.0, 1), 0); }\n"
    "  if (dir.x != 0 || dir.y != 0) {\n"
    "    int2 e = int2(sz.zw) - 1; float2 m0 = t2.Load(int3(p, 0)).rg;\n"
    "    float3 px = P(p + int2(2, 0)) - c, py = P(p + int2(0, 2)) - c;\n"
    "    if (m0.g > 0.5 && abs(px.z) + abs(py.z) < 0.05 * c.z) {\n"
    "      float h0 = H(p, e), hx = H(min(p + int2(2, 0), e), e) - h0, hy = H(min(p + int2(0, 2), e), e) - h0;\n"
    "      float3 r1 = cross(py, n), r2 = cross(n, px); float det = dot(px, r1);\n"
    "      nb = normalize(abs(det) * n2 - dir.x * sign(det) * (hx * r1 + hy * r2));\n"
    "      gl = m0.r * m0.r * max(dir.y, 0);\n"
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
    /* characters: the light wraps further and catches their edges */
    "    if (ch) { float fr = 1 - saturate(dot(nb, vd)); s += lc[i].rgb * (a * a * sh) * (0.6 * saturate(dot(nb, ld)) + 0.9 * fr * fr * fr * saturate(dot(nb, ld) * 0.5 + 0.5)); }\n"
    "    if (pb) { float3 h = normalize(ld + vd); float nh = saturate(dot(nb, h)), nv = saturate(dot(nb, vd)) + 1e-3, l0 = saturate(dot(nb, ld)), fv = 1 - saturate(dot(vd, h));\n"
    "      float dd = nh * nh * (a2 - 1) + 1, f5 = fv * fv; f5 = f5 * f5 * fv;\n"
    "      float g = a2 / (3.14159 * dd * dd) * 0.25 / ((l0 * (1 - kv) + kv) * (nv * (1 - kv) + kv));\n"
    "      sp += lc[i].rgb * (a * a * sh * l0 * g) * (f0 + (1 - f0) * f5); }\n"
    "  }\n"
    /* and their shape: darker where they face away from a light at the upper left in front, a little lighter toward it (a = factor - 1) */
    "  float fm = ch ? dir.w * (0.55 * saturate(dot(n2, normalize(float3(-0.45, -0.7, -0.55))) * 0.5 + 0.5) - 0.38) : 0;\n"
    /* and a cool light from behind at the upper right on their edges (the moon; ra.w = GT_RIM, below 0: in the right half of the picture only, to compare) */
    "  if (ch && ra.w != 0 && (ra.w > 0 || pos.x * par.w * 2 > sz.z)) { float fr = 1 - saturate(dot(n2, vd));\n"
    "    s += float3(0.30, 0.42, 0.75) * (abs(ra.w) * fr * fr * saturate(dot(n2, normalize(float3(0.55, -0.6, 0.35))) * 0.6 + 0.4)); }\n"
    "  if (dir.z == 12) R5(float4(ch, m1.g > 0.5 && !ch, 0, 1), 0);\n"
    /* bounced light from the ray tracer (rt_light.comp) through its history (pass 10), par.z = its strength (below 0: in the right half of the picture only, to compare); GT_FXVIEW=19 shows it alone */
    "  if (par.z != 0 && (par.z > 0 || pos.x * par.w * 2 > sz.z)) { float3 gi = t3.Load(int3(pos.xy, 0)).rgb * abs(par.z);\n"       /* t3: pass 10 */
    "    if (dir.z == 19 || dir.z == 20) R5(float4(gi, 1), 0); s += gi; }\n"
    "  R5(float4(s * (1 - 0.6 * mt), 1), float4(sp * (-dir.y * 2.5), fm));\n"
    /* [loop]: vkd3d on Linux unrolls every loop without it, three inside each other never end */
    /* reflections on water (fx_water): t2 = its surface (normal * strength, view depth), dir = time, ripples, reach, amount.
     * Pass 9 (fx_water_surface) is its first half: the mirrored view ray of each water pixel, for the ray tracer; pass 8 then
     * finds in rq what that ray hit (par.y = 1: rays were traced, par.x = how much an unseen surface darkens the water) */
    /* The bounced light over time (fx_gi_history). The rays give a few samples at one pixel of every 2 x 2, another one each
     * frame (dir.yz), with other directions: one frame alone is grainy. Each pixel finds where its point was in the last frame
     * (ra, rb, rc: this view -> that view) and, if the picture kept there is of the same depth, takes dir.x of the new
     * sample and the rest of the old. Out: rgb, a = view depth. dir.x below 0: show kept (green) / new (red) instead
     * (GT_FXVIEW=20). dir.w: where the history counts (1 = right half, 2 = every second band of 64 pixels).
     * Without rays (ln.w 0, GT_RTGITEST on Linux): the normal as a stand-in for the samples. */
    "#elif PASS == 10\n"
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); if (c.z > 1e8) return float4(0, 0, 0, 1e9);\n"
    "  float3 gi; if (ln.w > 0.5) { uint gz = rq.Load(int3((int2(pos.xy) & ~1) + int2(dir.yz), 0)).z >> 8; gi = float3(gz & 255, gz >> 8 & 255, gz >> 16 & 255) / 255.0; gi *= gi * 4; }\n"
    "  else gi = (N(p, c) * 0.5 + 0.5) * 0.3;\n"
    "  float a = abs(dir.x); bool on = dir.w < 0.5 || (dir.w < 1.5 ? pos.x * par.w * 2 > sz.z : (int(pos.x) >> 6 & 1) == 1), kept = false;\n"
    "  if (a < 1 && on) { float3 q = float3(dot(ra.xyz, c) + ra.w, dot(rb.xyz, c) + rb.w, dot(rc.xyz, c) + rc.w);\n"
    "    if (q.z > 0.5) { float2 g = float2(q.x / q.z * cam.x + cam.z, q.y / q.z * cam.y + cam.w), u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "      if (u.x >= 0 && u.y >= 0 && u.x <= 1 && u.y <= 1) { float4 h = tx.SampleLevel(sm, u, 0); if (abs(h.a - q.z) < 0.03 * q.z + 0.2) { gi = lerp(h.rgb, gi, a); kept = true; } } } }\n"
    "  if (dir.x < 0) return float4(kept ? float3(0, 0.4, 0) : float3(0.4, 0, 0), c.z);\n"
    "  return float4(gi, c.z);\n"
    /* Our in-between frames take the traced light of the real frame (fx_compose_again), where a character stands up to a
     * frame further on: his light stayed behind as a pale outline beside him and the floor's fell on him ("motion blur" when
     * walking). Pass 11 keeps the real frame's view depth; pass 12 gives, for each pixel of ours, where the nearest pixel of
     * the same surface was in it, in pixels of the light picture (0 almost everywhere: the depth agrees at once). Once it has to
     * search, a neighbour within 1.5% will do: with the tight limit a sloped wall found one far along its line of equal depth, and
     * lit surfaces got hatched lines, dark bands and dots whenever the camera moved. dir.x 0: the tight limit (GT_IPT, to compare). */
    "#elif PASS == 11\n"
    "  return Wd(int2(pos.xy * par.w));\n"
    "#elif PASS == 12\n"
    "  float w = Wd(int2(pos.xy * par.w)); if (w > 1e8) return 0; int2 p = int2(pos.xy), e = int2(sz.zw / par.w) - 1; float2 o = 0; float tol = 0.005 * w + 0.03, bd = abs(tx.Load(int3(p, 0)).r - w); if (bd > tol && dir.x > 0) tol = 0.015 * w + 0.1;\n"
    "  [loop] for (int i = 1; i <= 80 && bd > tol; i++) { float a = i * 2.3999632, d; float2 q = float2(cos(a), sin(a)) * (4.2 * sqrt(i) / par.w); int2 t = p + int2(round(q));\n"
    "    if (any(t < 0) || any(t > e)) continue; d = abs(tx.Load(int3(t, 0)).r - w); if (d < bd * 0.7) { bd = d; o = t - p; } }\n"
    "  return float4(o, 0, 0);\n"
    "#elif PASS == 8 || PASS == 9\n"
    "  float4 ws = t2.Load(int3(pos.xy, 0)); float st = length(ws.xyz); if (st < 0.01) return float4(0, 0, 0, 0);\n"
    "#if PASS == 8\n"
    "  if (dir.w < 0 && dir.w > -1.5) return float4(ws.xyz / st * 0.5 + 0.5, 1);\n"                /* GT_FXVIEW=16: the water surface alone */
    "#endif\n"
    "  float3 n0 = ws.xyz / st, n = n0; float2 u0 = pos.xy * par.w / sz.zw; float sx0 = ((u0.x * 2 - 1) * zp.z + 1) * sz.x * 0.5;\n"
    "  float3 q = float3((sx0 - cam.z) / cam.x, (u0.y * sz.y - cam.w) / cam.y, 1) * ws.a, v = normalize(q);\n"
    "  float3 w = float3(dot(wx.xyz, q) + wx.w, dot(wy.xyz, q) + wy.w, dot(wz.xyz, q) + wz.w), ax = normalize(wx.xyz), az = normalize(wz.xyz);\n"
    /* ripples: the slope of two layers of noise that drift over the world's ground plane */
    "  float3 k1 = float3(w.x * 0.55 + dir.x * 0.5, dir.x * 0.35, w.z * 0.55), k2 = float3(w.x * 1.7 - dir.x * 0.8, dir.x * 0.6 + 7, w.z * 1.7 + dir.x * 0.4);\n"
    "  float h0 = Ns(k1) + 0.4 * Ns(k2), hx = Ns(k1 + float3(0.15, 0, 0)) + 0.4 * Ns(k2 + float3(0.45, 0, 0)), hz = Ns(k1 + float3(0, 0, 0.15)) + 0.4 * Ns(k2 + float3(0, 0, 0.45));\n"
    "  n = normalize(n - (ax * (hx - h0) + az * (hz - h0)) * (dir.y * 6.7));\n"
    /* the lights' glints on the ripples */
    "  float3 gl = 0; [loop] for (int li = 0; li < (int)ln.x; li++) { float3 e = lp[li].xyz - q; float g = saturate(1 - dot(e, e) / (lp[li].w * lp[li].w)); if (g < 0.02) continue;\n"
    "    float3 hv = normalize(normalize(e) - v); gl += lc[li].rgb * (g * g * pow(saturate(dot(n, hv)), 56)); }\n"
    "  gl *= 0.5 * st * abs(dir.w);\n"
    "  float nv = saturate(-dot(v, n)); float3 r = reflect(v, n); if (dot(r, n0) < 0.02) r = normalize(r + n0 * (0.02 - dot(r, n0)));\n"
    "#if PASS == 9\n"
    "  return float4(r, ws.a);\n"
    "#else\n"
    "  float jit = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715)))), t0 = 0, t1 = 0, hit = 0; float2 hu = 0;\n"
    "  [loop] for (int i = 0; i < 28; i++) { float a = (i + jit) / 28; t1 = 0.4 + dir.z * a * (0.25 + 0.75 * a); float3 o = q + r * t1; if (o.z < 0.5) break;\n"
    "    float2 g = float2(o.x / o.z * cam.x + cam.z, o.y / o.z * cam.y + cam.w), u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "    if (u.x < 0 || u.y < 0 || u.x > 1 || u.y > 1) break; float dd = o.z - Wd(int2(u * sz.zw));\n"
    "    if (dd > 0) { if (dd < (t1 - t0) * 1.5 + 0.02 * o.z + 0.6) { hit = 1; hu = u; } break; } t0 = t1; }\n"
    "  float fr = lerp(0.55, 1, pow(1 - nv, 3));\n"            /* seen from above, real water mirrors 2 to 4 percent: far more here, to be seen at all */
    "  float s0 = saturate(st * fr * dir.w);\n"
    "  bool ry = par.y > 0.5 && (par.y < 1.5 || pos.x * par.w * 2 > sz.z); float dk = ry ? par.x : 0;\n"       /* par.y = 2 (GT_REFLECTRT=2): traced rays in the right half only, to compare */
    "  if (hit < 0.5) {\n"                                    /* the depth picture has no answer: what did the traced ray hit? */
    "    uint rr = ry ? rq.Load(int3(pos.xy, 0)).w >> 8 : 0; float3 hc = ry ? t3.Load(int3(pos.xy, 0)).rgb : 0;\n"
    /* GT_FXVIEW=17, who answered: grey the depth picture, blue a traced ray that hit nothing, green one whose hit the picture shows, red one whose hit it does not, black nobody */
    "    if (dir.w < -2.5) return float4(hc, 1);\n"                 /* GT_FXVIEW=18: the colour every traced ray brought back */
    "    if (dir.w < -1.5 && rr < 2) return float4(0, 0, rr, 1);\n"
    "    if (rr < 2) return float4(gl, 0);\n"      /* nothing: open sky, the water as it is */
    "    float tr = (rr - 2) / 65533.0 * dir.z, fd = saturate(2 - 2 * tr / dir.z), ef = 0; float3 o = q + r * tr; float2 u = 0;\n"
    "    if (o.z > 0.5) { float2 g = float2(o.x / o.z * cam.x + cam.z, o.y / o.z * cam.y + cam.w); u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "      if (u.x > 0 && u.y > 0 && u.x < 1 && u.y < 1 && abs(o.z - Wd(int2(u * sz.zw))) < 0.02 * o.z + 0.6) { float2 ed = min(u, 1 - u); ef = saturate(min(ed.x, ed.y) * 12); } }\n"
    "    if (dir.w < -1.5) return float4(ef <= 0, ef > 0, 0, 1);\n"
    /* in the picture and not hidden: its colour. Else something is there that the picture does not show: the colour of the triangle the ray hit */
    "    float sh = s0 * fd * ef, sx = s0 * fd * dk * (1 - ef); return float4(tx.SampleLevel(sm, u, 0).rgb * sh + hc * sx + gl, sh + sx); }\n"
    "  [loop] for (int j = 0; j < 4; j++) { float tm = (t0 + t1) * 0.5; float3 o = q + r * tm;\n"       /* closer to where the ray goes in */
    "    float2 g = float2(o.x / o.z * cam.x + cam.z, o.y / o.z * cam.y + cam.w), u = float2(((g.x / (sz.x * 0.5) - 1) / zp.z + 1) * 0.5, g.y / sz.y);\n"
    "    if (o.z - Wd(int2(u * sz.zw)) > 0) { t1 = tm; hu = u; } else t0 = tm; }\n"
    "  if (dir.w < -2.5) return float4(ry ? t3.Load(int3(pos.xy, 0)).rgb : 0, 1);\n"
    "  if (dir.w < -1.5) return float4(0.5, 0.5, 0.5, 1);\n"
    "  float2 ed = min(hu, 1 - hu); float ef = saturate(min(ed.x, ed.y) * 12), fd = saturate(2 - 2 * t1 / dir.z), fade = ef * fd;\n"
    /* toward the picture's edge the colour fades out; with traced rays it fades into the colour of what the ray hit */
    "  float4 he = ry ? t3.Load(int3(pos.xy, 0)) : 0; float sh = s0 * fade, sx = s0 * fd * dk * (1 - ef) * he.a; return float4(tx.SampleLevel(sm, hu, 0).rgb * sh + he.rgb * sx + gl, sh + sx);\n"
    "#endif\n"
    "#elif PASS == 7\n"                                  /* haze, ground mist, beams: what the air between here and the surface adds (rgb) and lets through (a) */
    "  int2 p = int2(pos.xy * par.w); float3 c = P(p); float jit = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715))));\n"
    "  float far = min(length(c), ft.y), tr = 1; float3 rd = normalize(c), amb = t2.SampleLevel(sm, uv, 0).rgb, s = 0;\n"
    "  amb = lerp(dot(amb, float3(0.299, 0.587, 0.114)).xxx, amb, 0.75) * ft.w + float3(0.030, 0.034, 0.042) * ft.w;\n"   /* the air takes the colour of the place */
    /* living fog: its mist has a pale, cool colour of its own (mc); in the colour of the floor nobody would see it move */
    "  float al = dot(amb, float3(0.299, 0.587, 0.114)); float3 mc = lerp(amb, al * float3(0.88, 1.0, 1.14), 0.7) * 2.0 + float3(0.17, 0.19, 0.22); mc /= max(1, dot(mc, 0.3333) / 0.72);\n"
    "  [loop] for (int i = 0; i < 24; i++) {\n"                /* steps get shorter toward the surface, where the mist lies */
    "    float a0 = 1 - (float)i / 24, a1 = 1 - (float)(i + 1) / 24, am = 1 - (i + jit) / 24;\n"
    "    float dt = far * (a0 * a0 - a1 * a1); float3 q = rd * (far * (1 - am * am)), w = float3(dot(wx.xyz, q) + wx.w, dot(wy.xyz, q) + wy.w, dot(wz.xyz, q) + wz.w);\n"
    /* living fog (fv.w > 0): t3 = the grid of fogsim.c (how far the air was carried, how much mist is left); up to about a
     * hero's height. The mist swells and sinks, each place at its own time, and the haze drifts in patches. */
    "    float3 wn = w; float rho = 1, br = 1, hz = 1;\n"
    "    if (fv.w > 0) { float2 gu = (w.xz - fv.xy) * fv.z, ge = saturate(min(gu, 1 - gu) * 10); float4 fl = t3.SampleLevel(sm, gu, 0) * (ge.x * ge.y * saturate((11 - (w.y - fd.z)) / 7) * fv.w);\n"
    "      wn.xz -= fl.xy * 16; rho = max(0, 1 + fl.z * 3.6); float ph = Ns(float3(w.xz * 0.028, 1.7)) * 12.6;\n"
    "      br = 1 + fw.y * (0.6 * sin(fw.x * 0.95 + ph) + 0.4 * sin(fw.x * 0.57 + ph * 1.7));\n"
    "      wn.xz = float2(wn.x * 0.83 - wn.z * 0.56, wn.x * 0.56 + wn.z * 0.83) + 9 * float2(Ns(float3(wn.xz * 0.07, 5.3)), Ns(float3(wn.zx * 0.07, 11.9))); wn.xz *= 1.7;\n"   /* turned and bent: the noise's square cells must not show */
    "      hz = 0.25 + 1.5 * Ns(wn * float3(0.045, 0.09, 0.045) + float3(fw.x * 0.06, -fw.x * 0.02, fw.x * 0.035)); hz = lerp(hz, hz * rho, 0.7) * fw.z; }\n"
    "    float h = w.y - fd.z, d = fd.x * hz, m = fd.y * exp(-max(h, 0) / (fd.w * br * fw.w) - max(-h - 2, 0) / 4) * saturate((90 - length(q)) / 50) * rho * br;\n"
    "    if (m > 0.0005) { float mn = Ns(wn * float3(0.11, 0.2, 0.11) + float3(ft.x, 0, ft.x * 0.6)) * 1.5 + Ns(wn * float3(0.31, 0.4, 0.31) - float3(ft.x * 1.7, 0, 0)) * 0.7 - 0.55;\n"
    "      if (fv.w > 0) { mn += 0.5 * Ns(wn * float3(0.85, 0.7, 0.85) + float3(ft.x * 2.3, -ft.x, ft.x)) - 0.25; mn = mn * 4.2 - 2.35; }\n"   /* living: torn into wisps */
    "      d += m * saturate(mn); }\n"
    "    float3 l = fv.w > 0 ? lerp(amb, mc, saturate((d - fd.x * hz) / max(d, 1e-5) + 0.35)) : amb;\n"
    "    [loop] for (int j = 0; j < min((int)ln.x, 12); j++) {\n"
    "      float3 e = lp[j].xyz - q; float g = saturate(1 - dot(e, e) / (lp[j].w * lp[j].w)); g *= g;\n"
    "      if (g > 0.02) l += lc[j].rgb * (g * g * ft.z * (j < 4 ? See(q, e, 0.9, jit) : 1)); }\n"
    "    d *= saturate((ft.y - length(q)) / 60);\n"             /* painted skies keep their colours */
    "    if (fs.w > 0) { float2 k = float2(dot(w, bu.xyz), dot(w, bv.xyz)); float b = smoothstep(0.58, 0.82, Ns(float3(k * float2(0.2, 0.3), 3.7)));\n"
    "      b *= saturate(h * 0.5 + 1) * saturate((ft.y - length(q)) / 60); if (b > 0) s += float3(1, 0.92, 0.78) * (tr * dt * b * fs.w * See(q, fs.xyz * 14, 1, jit)); }\n"
    "    float a = exp(-d * dt); s += l * (tr * (1 - a)); tr *= a; }\n"
    /* The lamps' light adds up in the mist without a limit: near fires and crystals it bleached the picture. A soft limit on its colour
     * (bu.w: from here on, never more than twice that); how thick it is and how it moves stay as they are. */
    "  if (bu.w > 0 && tr < 0.9999) { float mx = max(s.r, max(s.g, s.b)) / (1 - tr); if (mx > bu.w) s *= (bu.w + (mx - bu.w) / (1 + (mx - bu.w) / bu.w)) / mx; }\n"
    "  float o = 1 - tr, cv = fv.w > 0 ? 0.75 : 0.6, o2 = cv * (1 - exp(-o / cv)); return float4(s * (o > 1e-4 ? o2 / o : 1), 1 - o2);\n"     /* never more than about half covered: the fight must stay readable */
    "#else\n"                                            /* scene * occlusion * (1 + lights) + bloom */
    "  int2 p = int2(pos.xy); float3 c = tx.Load(int3(p, 0)).rgb;\n"
    "  uint2 oz; t11.GetDimensions(oz.x, oz.y); float2 uo = uv; if (oz.x) uo += t11.Load(int3(pos.xy / par.w, 0)).xy / float2(oz);\n"   /* pass 12; nothing bound = none */
    "  { float4 rf = t10.SampleLevel(sm, uv, 0); if (dir.z == 14 || dir.z >= 16 && dir.z <= 18) return float4(rf.rgb, 1); if (dir.z == 15) return float4(rf.aaa, 1); c = c * (1 - rf.a) + rf.rgb; }\n"   /* reflections on water (nothing bound = 0 = no change) */
    "  float ao = lerp(1, t2.SampleLevel(sm, ln.w > 0.5 ? uo : uv, 0).r * (ln.w > 0.5 ? 1.5 : 1), par.x);\n"   /* ray traced: 1.5 = full scale (sunlit parts go above 1) */
    "  float3 b = t3.SampleLevel(sm, uv, 0).rgb;\n"
    "  float bm = max(b.r, max(b.g, b.b)); if (bm > 1e-4) b *= 0.4 * (1 - exp(-bm / 0.4)) / bm;\n"   /* a halo, never a white-out (boss lightning) */
    "  float3 lt = t4.SampleLevel(sm, uo, 0).rgb * dir.x; float lm = max(lt.r, max(lt.g, lt.b)); if (lm > 1.5) lt *= (1.5 + (lm - 1.5) / (1 + (lm - 1.5) * 0.6)) / lm;\n"
    /* glowing lava (gen_ps: brightness 1, G 0.3; t9 = material buffer): no occlusion (its triangles showed as hard edges), no
     * light from others, and no halo on itself, only around it (the lava falls of the Cliff were bleached).
     * Smoke (mg.a = what shows through it): no halo either, and not shaded by the occlusion of the wall behind it.
     * The fog, lit by the same lava, bleached both as well: they shine through it. Nothing bound = no lava, no smoke;
     * dark = the shadow under a character, not smoke */
    "  uint2 mz; t9.GetDimensions(mz.x, mz.y); float4 mg = mz.x ? t9.Load(int3(p, 0)) : float4(0, 0, 0, 1); float gw = saturate(2 - abs(mg.g - 0.3) * 12) * smoothstep(0.8, 0.95, mg.r);\n"
    "  float sk = saturate(1 - mg.a) * smoothstep(0.1, 0.35, max(c.r, max(c.g, c.b))); ao = lerp(ao, 1, max(gw, sk)); lt *= 1 - gw; b *= 1 - max(gw, sk);\n"
    "  if (dir.z == 21) return float4(gw, mg.g, sk, 1);\n"
    "  if (dir.z == 9) return float4(t8.SampleLevel(sm, uv, 0).rgb * dir.x, 1);\n"
    "  if (dir.z == 13) return float4((1 + t8.SampleLevel(sm, uv, 0).a).xxx * 0.7, 1);\n"   /* PBR highlights alone */
    "  if (dir.z >= 4) return float4(lt, 1);\n"
    "  if (dir.z == 1) return float4(ao, ao, ao, 1);\n"            /* GT_FXVIEW: 1 occlusion, 2 normals, 3 depth bands, 4 light, 5 material, 8 metal (red) smoothness (green), 9 highlights (PBR), 10 the normals the lights use (smooth shading), 11 light before its blur, 12 characters (red) and the level (green), 13 the shading of characters,
                                                                 * 6 ray alignment (green = same surface, red = missing from the ray scene), 7 ray shadows + occlusion */
    "  if (dir.z == 2) { float3 q = P(p); return q.z > 1e8 ? float4(0, 0, 0, 1) : float4(N(p, q) * 0.5 + 0.5, 1); }\n"
    "  if (dir.z == 3) { float w = Wd(p); return w > 1e8 ? float4(0, 0, 0, 1) : float4(frac(w / zp.w), frac(w / (zp.w * 10)), frac(w / (zp.w * 100)), 1); }\n"
    /* the light a pixel gets is soft-capped by its headroom: luminance goes toward 0.92, never past it, so bright
     * ice and snow (albedo ~0.85, lit x4) keep their texture instead of turning white (yeti realm: 22% of the
     * frame above 240 with the plain sum, 0.6% without effects) */
    "  float4 h4 = t8.SampleLevel(sm, uo, 0);\n"
    "  float3 bs = c * (ao * (1 + h4.a)), ad = bs * lt + lt * 0.03; float lb = dot(bs, float3(0.299, 0.587, 0.114)), la = dot(ad, float3(0.299, 0.587, 0.114));\n"
    "  float hr = max(0.92 - lb, 0); if (la > 1e-4) ad *= hr > 1e-4 ? hr * (1 - exp(-la / hr)) / la : 0;\n"
    "  float4 fg = float4(0, 0, 0, 1);\n"
    "  if (dir.w > 0) { float w0 = Wd(p), ws = 0; uint2 fz, kz; t6.GetDimensions(fz.x, fz.y); t12.GetDimensions(kz.x, kz.y); float2 q = (kz.x ? uo : uv) * fz - 0.5, f = frac(q); int2 b0 = int2(floor(q)); fg = 0;\n"
    "    for (int k = 0; k < 4; k++) { int2 o = int2(k & 1, k >> 1), t = clamp(b0 + o, 0, int2(fz) - 1); float2 l = lerp(1 - f, f, o);\n"   /* enlarged along the depth edges; t12: ours, the depth the fog was made with */
    "      float2 tp = (t + 0.5) * dir.w; float wt = kz.x ? t12.Load(int3(min(int2(tp / par.w), int2(kz) - 1), 0)).r : Wd(int2(tp)); float g = (l.x * l.y + 0.001) / (0.02 + abs(wt - w0) / w0); fg += t6.Load(int3(t, 0)) * g; ws += g; }\n"
    "    fg /= ws; if (dir.z == -1) return float4(fg.rgb, 1); fg = lerp(fg, float4(0, 0, 0, 1), max(gw, sk)); }\n"
    "  float3 hs = h4.rgb * dir.x; float hm = max(hs.r, max(hs.g, hs.b)); if (hm > 1e-4) hs *= 0.7 * (1 - exp(-hm / 0.7)) / hm;\n"
    /* Lights, fog, bloom and highlights together get one limit. Each had its own, but on white ice they added up: with lights and living
     * fog 16% of the Tower's ice wing was pure white (2% in the game itself). ru = how much of the room up to 0.96 the added light
     * takes, in the channel with the least room; the first half stays as it is, the rest bends and never gets past it.
     * On ice only (dir.y, fx_ice): elsewhere it took the fog and the lamps' glow away (the user, 2026-12-27). */
    "  float3 b0 = bs * fg.a, a0 = ad * fg.a + fg.rgb + b * par.y + hs * (ao * fg.a), rm = a0 / max(0.96 - b0, 0.02); float ru = max(rm.r, max(rm.g, rm.b));\n"
    "  if (ru > 0.5) a0 *= lerp(1, (1 - 0.5 * exp(1 - 2 * ru)) / ru, dir.y);\n"
    "  return float4(b0 + a0, 1);\n"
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
    ID3D11PixelShader *ps[13];
    int lit, fog;                      /* lit: GT_FX is on (occlusion, lights, bloom). fog: GT_FOG=1 light, 2 strong, 3 living (fogsim.c); works without lit too */
    float haze, mist, beams, base, fog_t;  /* percent / 100 (GT_FOGHAZE, GT_FOGMIST, GT_FOGBEAMS); height of the players' floor; drift */
    int late_fog;                      /* this frame's fog is bound for the draws that follow */
    FxTex f0, f1, a0, a1; ID3D11Buffer *fcb; ID3D11ShaderResourceView *t6;
    float live; ID3D11Texture2D *simt; ID3D11ShaderResourceView *sims;   /* living fog (GT_FOG=3, fogsim.c): how much things push it, GT_FOGLIVE percent (100) */
    ID3D11Buffer *cb, *lcb;
    float light, lmax;                 /* GT_FXLIGHT percent, GT_FXLMAX = biggest emitter in world units */
    struct { float p[3], e, c[3], ext; } lights[96], prev[32];   /* 64 emitters of this frame + 32 fading ones */
    int nl, nprev;
    ID3D11ShaderResourceView *t4, *t5;
    int traced;   /* this frame's occlusion and light came from the rays (t5 was set in fx_apply) */
    /* ray tracing (rt_vk.c): GT_FX=2. GT_RTLIGHTS (1..16), GT_RTRAYS per
     * light, GT_RTAO rays per pixel, GT_RTAORAD world units */
    int rt, rt_lights, rt_rays, rt_ao; float rt_rad;
    float gi, gi_reach; int gi_rays;   /* bounced light (path tracing, slice 2): strength, how far its rays look, rays per pixel */
    /* slice 4: surfaces a ray visits (GT_RTGIBOUNCES, 2), the history of the bounced light (fx_gi_history): share of the new
     * frame (GT_RTGIACC percent, 12; 100 = no history), gia = the two pictures (rgb, a = view depth), gi_rp = this frame's
     * view -> the last frame's (3 rows), gi_T / gi_eye = the last frame's camera */
    int gi_bounces, gi_bsplit, gi_asplit, gi_cur, gi_test, gi_have; float gi_acc, gi_rp[12], gi_T[3][3], gi_eye[3]; uint32_t gi_frame; FxTex gia[2];
    float gi_emit, gi_lamps; int gi_split;   /* slice 3: light from lava and the like, the lamps on what a bounce ray hits, 1 = both in the right half only, 2 = in bands */
    float sun, sun_reach;   /* GT_RTSUN percent (darkness of the level light's shadows), GT_RTSUNREACH world units */
    float M[16], vpo[2];    /* composite matrix and viewport offset of the camera draw */
    ID3D11SamplerState *smp;
    int w, h;
    FxTex ao0, ao1, col, b0, b1, lt, lt1;
    /* materials (GT_PBR=1): the draws also write roughness and metal (gen_ps), the light pass gives the highlights of
     * every light from them (GGX) into sp, the composite adds them. pbn: this frame's light pass did. mat_fmt: format of mat */
    int pbr, pbn, mat_fmt; FxTex sp, sp1; ID3D11RenderTargetView *rt2; ID3D11ShaderResourceView *t8, *t9;
    float form;                        /* GT_SMOOTHFORM percent: how strong the shading of characters is */
    int spn;                           /* this frame's light pass wrote sp (highlights in rgb, a = the shading of characters - 1) */
    int smooth;                        /* GT_SMOOTH: smooth shading and shaping light on characters (fx_smooth) */
    ID3D11ShaderResourceView *t10;     /* reflections on water (fx_water), for the last pass */
    /* material buffer: every opaque draw writes the brightness of its texture here (second render target); the
     * light pass reads it as a height field (bump) and as gloss. GT_FXBUMP = percent (0 = off, negative = inverted) */
    ID3D11Texture2D *mat_ms, *mat; ID3D11RenderTargetView *mat_rtv; ID3D11ShaderResourceView *mat_srv;
    int mat_w, mat_h; float bump, spec;
    float shadow;                      /* GT_FXSHADOW percent: screen-space ray-marched shadows of the 8 strongest lights */
} g_fx;
static struct { FxTex z, o; int w, h, have, old; ID3D11ShaderResourceView *use, *usez; } g_fxk;   /* the real frame's view depth and the way back to it, for our in-between frames (passes 11, 12) */

static ID3D11RenderTargetView *fx_mat_rtv(Surface *s) {
    if (!g_fx.lit || (g_fx.bump == 0 && !g_fx.pbr && !g_fx.smooth) || s->w != 640 || s->h != 480) return NULL;
    int fmt = g_fx.pbr ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8_UNORM;   /* height, has a material (G > 0.5; with PBR or smooth shading: 0.6 a character, 0.8 to 1 the level, the part above 0.8 = metal), smoothness */
    if (g_up.want && s != &g_up.lo && (g_up.had || g_up.done)) return NULL;      /* the scene is drawn small: no full-size one */
    if (g_fx.mat_w != s->hw || g_fx.mat_h != s->hh || g_fx.mat_fmt != fmt) {
        if (g_fx.mat_rtv) { ID3D11RenderTargetView_Release(g_fx.mat_rtv); ID3D11ShaderResourceView_Release(g_fx.mat_srv); ID3D11Texture2D_Release(g_fx.mat); }
        if (g_fx.mat_ms) { ID3D11Texture2D_Release(g_fx.mat_ms); g_fx.mat_ms = NULL; }
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = s->hw; d.Height = s->hh; d.MipLevels = 1; d.ArraySize = 1; d.Format = (DXGI_FORMAT)fmt; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_fx.mat);
        if (g_msaa > 1) { d.SampleDesc.Count = g_msaa; d.BindFlags = D3D11_BIND_RENDER_TARGET; ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_fx.mat_ms); }
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)(g_fx.mat_ms ? g_fx.mat_ms : g_fx.mat), NULL, &g_fx.mat_rtv);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_fx.mat, NULL, &g_fx.mat_srv);
        g_fx.mat_w = s->hw; g_fx.mat_h = s->hh; g_fx.mat_fmt = fmt;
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
    for (int i = 0; i < 13; i++) {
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
    g_fx.cb = make_buffer(128, D3D11_BIND_CONSTANT_BUFFER);      /* 80 bytes of the pass + gi_rp */
    g_fx.lcb = make_buffer(1040, D3D11_BIND_CONSTANT_BUFFER);
    g_fx.fcb = make_buffer(160, D3D11_BIND_CONSTANT_BUFFER);
    D3D11_SAMPLER_DESC sd = {0};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ID3D11Device_CreateSamplerState(dev, &sd, &g_fx.smp);
    g_fx.ready = 1;
    LOG("[gpu] shaders so far: %d built, %d from out/shaders, %.0f ms\n", g_sc_built, g_sc_read, g_sc_ms);
    LOG("[fx] scene effects on (ao %.0f%%, bloom %.0f%%)\n", g_fx.ao * 100, g_fx.bloom * 100);
    return 1;
}

static void fx_pass(int pass, FxTex *dst, ID3D11RenderTargetView *rtv, int w, int h, ID3D11ShaderResourceView *t0,
                    ID3D11ShaderResourceView *t1, ID3D11ShaderResourceView *t2, ID3D11ShaderResourceView *t3, const float *c) {
    ID3D11ShaderResourceView *none[7] = {0}, *srvs[7] = {t0, t1, t2, t3, g_fx.t4, g_fx.t5, g_fx.t6};
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, c, 80); memcpy((char *)m.pData + 80, g_fx.gi_rp, 48);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.cb, 0);
    }
    if (dst) rtv = dst->rtv;
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11RenderTargetView *rts[2] = {rtv, g_fx.rt2};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, g_fx.rt2 ? 2 : 1, rts, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_PSSetShader(ctx, g_fx.ps[pass], NULL, 0);
    ID3D11Buffer *cbs[3] = {g_fx.cb, g_fx.lcb, g_fx.fcb};
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 3, cbs);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 7, srvs);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &g_fx.smp);
    if (g_fx.t8) ID3D11DeviceContext_PSSetShaderResources(ctx, 8, 1, &g_fx.t8);
    if (g_fx.t9) ID3D11DeviceContext_PSSetShaderResources(ctx, 9, 1, &g_fx.t9);
    if (pass == 4) ID3D11DeviceContext_PSSetShaderResources(ctx, 10, 1, &g_fx.t10);
    if (pass == 4) { ID3D11ShaderResourceView *k2[2] = {g_fxk.use, g_fxk.usez}; ID3D11DeviceContext_PSSetShaderResources(ctx, 11, 2, k2); }
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    if (pass == 4 && g_fx.t10) ID3D11DeviceContext_PSSetShaderResources(ctx, 10, 1, none);
    if (pass == 4 && g_fxk.use) ID3D11DeviceContext_PSSetShaderResources(ctx, 11, 2, none);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 7, none);
    if (g_fx.t8) ID3D11DeviceContext_PSSetShaderResources(ctx, 8, 1, none);
    if (g_fx.t9) ID3D11DeviceContext_PSSetShaderResources(ctx, 9, 1, none);
}

/* Smooth shading (GT_SMOOTH=1). The game sends no normals, so the lights use the normal of each triangle (N() from the
 * depth picture) and every low-poly hero and monster shows its facets. The whole 3D scene comes in view space with one
 * matrix, as strips of a few triangles: fx_sm_draw keeps the opaque triangles of the frame, fx_smooth joins vertices at
 * the same place, gives every corner the mean normal of the triangles around it that are less than the crease angle
 * away from its own (GT_SMOOTHANGLE degrees, default 62: a barrel gets round, a wall corner stays a corner), and draws
 * them again at the size of the light pass into sm.n: normal * 0.5 + 0.5, alpha 1. Only where the depth is the visible
 * surface's. The light pass (5) takes that normal where alpha is 1. GT_SMOOTHLOG=1 logs the counts. */
/* Helper threads for loops over vertices: fn(arg, part, parts) once for every part, on them and the caller, which returns when all
 * are done. Only for the thread that holds gpu_lock; fn must not touch the device. GT_PAR=n helpers (default 7, fewer on a smaller
 * processor; 0 = everything on the caller).
 * A helper without work looks for some for a fifth of a millisecond before it sleeps: a frame can have 300 HD models, each with a few
 * short loops, and waking a thread takes as long as one of those. Whoever is still busy or asleep is left out of a short job (a
 * sleeper is woken for the next one), so the caller only ever waits for helpers that are at work on this job. */
typedef struct { volatile LONG st; int nap; HANDLE ev; } ParHelper;      /* st: 0 at work, 1 looking for work, 2 asleep; nap: woken without a job */
static struct { int init, n; ParHelper h[15]; void (*fn)(void *, int, int); void *arg; int parts; volatile LONG next, left; } g_par;
static void par_parts(void) {
    for (;;) { int k = (int)InterlockedIncrement(&g_par.next) - 1; if (k >= g_par.parts) return; g_par.fn(g_par.arg, k, g_par.parts); }
}
static DWORD WINAPI par_thread(void *u) {
    ParHelper *h = u;
    LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); f.QuadPart /= 5000;
    for (;;) {
        InterlockedExchange(&h->st, 1);
        QueryPerformanceCounter(&t0);
        for (;;) {
            int k = 0; while (k < 64 && h->st == 1) { YieldProcessor(); k++; }
            if (h->st != 1) break;
            QueryPerformanceCounter(&t);
            if (t.QuadPart - t0.QuadPart > f.QuadPart && InterlockedCompareExchange(&h->st, 2, 1) == 1) { WaitForSingleObject(h->ev, INFINITE); break; }
        }
        MemoryBarrier();
        if (h->nap) { h->nap = 0; continue; }
        par_parts();
        InterlockedDecrement(&g_par.left);
    }
}
static void par_job(void (*fn)(void *, int, int), void *arg, int parts, int small_) {
    if (!g_par.init) {
        g_par.init = 1;
        const char *e = getenv("GT_PAR"); SYSTEM_INFO si; GetSystemInfo(&si);
        int c = (int)si.dwNumberOfProcessors, n = e && *e ? atoi(e) : c >= 16 ? 7 : c >= 12 ? 5 : c >= 8 ? 3 : c >= 4 ? 1 : 0;
        if (n > 15) n = 15;
        for (int i = 0; i < n; i++) {
            ParHelper *h = &g_par.h[i]; h->ev = CreateEventW(NULL, FALSE, FALSE, NULL);
            HANDLE t = h->ev ? CreateThread(NULL, 0, par_thread, h, 0, NULL) : NULL; if (!t) break;
            CloseHandle(t); g_par.n++;
        }
        LOG("[gpu] %d helper threads\n", g_par.n);
    }
    g_par.fn = fn; g_par.arg = arg; g_par.parts = parts; g_par.next = 0;
    int out = 1; g_par.left = g_par.n + 1;            /* one for the caller, so it cannot reach 0 before the ones left out are known */
    MemoryBarrier();
    for (int i = 0; i < g_par.n; i++) {
        ParHelper *h = &g_par.h[i];
        if (InterlockedCompareExchange(&h->st, 0, 1) == 1) continue;
        if (h->st == 2) {                              /* only this thread wakes one: it stays 2 until here */
            if (small_) { h->nap = 1; out++; }
            InterlockedExchange(&h->st, 0); SetEvent(h->ev);
        } else out++;
    }
    par_parts();
    InterlockedExchangeAdd(&g_par.left, -out);
    for (int k = 0; g_par.left > 0; k++) { if (k < 20000) YieldProcessor(); else SwitchToThread(); }
    MemoryBarrier();
}
static void par_run(void (*fn)(void *, int, int), void *arg, int parts) { par_job(fn, arg, parts, 0); }
void gpu_par_small(void (*fn)(void *, int, int), void *arg, int parts) { par_job(fn, arg, parts, 1); }   /* under gpu_lock */
extern const float (*g_hdm_vn)[3];   /* hdmesh.c: the normals of the HD model being drawn */
static struct {
    int on, log, failed; float cosc, tri2;   /* tri2: (GT_SMOOTHTRI, longest edge of a character's triangle in world units) squared */
    float (*q)[4], (*vn)[3]; int nq, capq;   /* vn: the normals an HD model brings along ([0] > 1e9: none, joined here) */
    uint32_t *tri; int nt, capt; int have, skipped; float M[16], vp[4], zs[4];
    ID3D11Buffer *vb, *vbs[4], *cb; int vbcap[4], vbi; ID3D11VertexShader *vs; ID3D11PixelShader *ps; ID3D11InputLayout *il;
    ID3D11DepthStencilState *ds; ID3D11RasterizerState *rs; ID3D11Texture2D *ztex; ID3D11DepthStencilView *dsv; int zw, zh;
    FxTex n;
    uint32_t *grp, *tab, *start, *list; float (*P)[3], (*fn)[4]; int capw, capf, ntab;
    struct { int q0, q1, t0, t1; } run[2048]; int nrun;   /* HD models: vertices q0..q1 and triangles t0..t1 need no joining; a run that did not fit is found by its vn */
} g_sm;

static int rig_smooth_add(uint32_t ni);
typedef struct { const KVertex *v; const uint32_t *idx; uint32_t nv, nt; } SmAdd;
static void sm_add_part(void *a, int k, int m) {
    const SmAdd *j = a; const uint32_t b = (uint32_t)g_sm.nq;
    uint32_t i0 = (uint32_t)((uint64_t)j->nv * k / m), i1 = (uint32_t)((uint64_t)j->nv * (k + 1) / m);
    for (uint32_t i = i0; i < i1; i++) memcpy(g_sm.q[b + i], j->v[i].a[0], 16);
    memcpy(g_sm.vn[b + i0], g_hdm_vn[i0], (size_t)(i1 - i0) * 12);
    uint32_t t1 = (uint32_t)((uint64_t)j->nt * (k + 1) / m) * 3; uint32_t *t = &g_sm.tri[g_sm.nt * 3];
    for (uint32_t i = (uint32_t)((uint64_t)j->nt * k / m) * 3; i < t1; i++) t[i] = b + j->idx[i];
}
static void fx_sm_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, const VSConst *vc) {
    if (!g_sm.on || !g_fx.lit || g_fx.applied || topo != KTOPO_TRIS || !idx || ni < 3) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || !cur_zs) return;
    if (!(KREG(K_DEPTH_TEST_EN) & 1) || !(KREG(K_DEPTH_MASK) & 1) || !(KREG(K_COLOR_MASK) & 0x010101)) return;
    if ((KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1) return;
    const float *M = vc->M;
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] < 1e-12f) return;
    if (!g_sm.have) { memcpy(g_sm.M, M, sizeof g_sm.M); memcpy(g_sm.vp, vc->vp, 16); memcpy(g_sm.zs, vc->zs, 16); g_sm.have = 1; }
    else if (memcmp(g_sm.M, M, sizeof g_sm.M)) { g_sm.skipped++; return; }      /* another camera: keeps its facets */
    if (g_sm.nq + (int)nv > g_sm.capq) { g_sm.capq = (g_sm.nq + (int)nv) * 2 + 4096; g_sm.q = realloc(g_sm.q, (size_t)g_sm.capq * sizeof *g_sm.q); g_sm.vn = realloc(g_sm.vn, (size_t)g_sm.capq * sizeof *g_sm.vn); }
    if (g_sm.nt + (int)(ni / 3) > g_sm.capt) { g_sm.capt = (g_sm.nt + (int)(ni / 3)) * 2 + 4096; g_sm.tri = realloc(g_sm.tri, (size_t)g_sm.capt * 12); }
    if (!g_sm.nq) g_sm.nrun = 0;
    if (g_rig_job && rig_smooth_add(ni)) return;
    if (g_hdm_vn && nv >= 64) {     /* an HD model: its indices were checked when it was loaded */
        SmAdd j = { v, idx, nv, ni / 3 };
        if (g_rig_job) { g_rig_job->sm = 1; g_rig_job->sm_q = (uint32_t)g_sm.nq; g_rig_job->sm_t = (uint32_t)g_sm.nt; }
        else if (nv >= 1000) gpu_par_small(sm_add_part, &j, 8); else sm_add_part(&j, 0, 1);
        int q0 = g_sm.nq, t0 = g_sm.nt, n = g_sm.nrun;
        if (n && g_sm.run[n - 1].q1 == q0 && g_sm.run[n - 1].t1 == t0) { g_sm.run[n - 1].q1 += (int)nv; g_sm.run[n - 1].t1 += (int)(ni / 3); }
        else if (n < 2048) { g_sm.run[n].q0 = q0; g_sm.run[n].q1 = q0 + (int)nv; g_sm.run[n].t0 = t0; g_sm.run[n].t1 = t0 + (int)(ni / 3); g_sm.nrun++; }
        g_sm.nq += (int)nv; g_sm.nt += (int)(ni / 3);
        return;
    }
    for (uint32_t i = 0; i < nv; i++) memcpy(g_sm.q[g_sm.nq + i], v[i].a[0], 16);
    /* joining an HD model's 19000 vertices in every frame took a third of the game's time (Tower with two: 44 instead of 60 fps) */
    if (g_hdm_vn) memcpy(g_sm.vn[g_sm.nq], g_hdm_vn, (size_t)nv * 12);
    else for (uint32_t i = 0; i < nv; i++) g_sm.vn[g_sm.nq + i][0] = 2e9f;
    for (uint32_t i = 0; i + 2 < ni; i += 3) {
        if (idx[i] >= nv || idx[i + 1] >= nv || idx[i + 2] >= nv) continue;
        uint32_t *t = &g_sm.tri[g_sm.nt++ * 3];
        t[0] = g_sm.nq + idx[i]; t[1] = g_sm.nq + idx[i + 1]; t[2] = g_sm.nq + idx[i + 2];
    }
    g_sm.nq += (int)nv;
}

/* World items of one rigid piece (rig.h). */
const RigDraw *g_rig; RigJob *g_rig_job;
static struct { int state; ID3D11VertexShader *vs; ID3D11InputLayout *il; ID3D11Buffer *cb; RigJob *job; int n; } g_rg;      /* state: 1 ready, -1 not possible */
#define RIG_JOBS 1024
typedef struct { ID3D11Buffer *vb, *ib; } RigGpu;
typedef struct { float M[3][4], col[4], A[4], C[4], den[4], l[4], s4[4], t10[4], t11[4], t12[4]; } RigConst;      /* A.w: lit, C.w: top, den.w: tone, l.w: has tangents */
static const char *rig_vs_src =
    "cbuffer V : register(b0) { float4 M[4]; float4 vp; float4 zs; float4 T[16]; float4 ten; };\n"
    "cbuffer R : register(b1) { float4 R0, R1, R2, col, A, C, den, L, s4, t10, t11, t12; };\n"
    "struct VO { float4 pos:SV_Position; float4 d:COLOR0; float4 s:COLOR1; float4 t0:TEXCOORD0; float4 t1:TEXCOORD1;\n"
    "            float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; float fog:FOG; };\n"
    "float4 tm(int s, float4 t) { return ten[s] > 0 ? float4(dot(T[s*4+0],t), dot(T[s*4+1],t), dot(T[s*4+2],t), dot(T[s*4+3],t)) : t; }\n"
    "VO main(float3 q:P, float3 n:N, float2 uv:U, float4 tan:T) {\n"
    "  float4 m = float4(q, 1), p = float4(dot(R0, m), dot(R1, m), dot(R2, m), 1);\n"
    "  float4 c = float4(dot(M[0], p), dot(M[1], p), dot(M[2], p), dot(M[3], p));\n"                /* from here as vs_src */
    "  VO o;\n"
    "  float sx = c.x + vp.x * c.w, sy = c.y + vp.y * c.w;\n"
    "  o.pos = float4((sx * vp.z - c.w) * zs.y, c.w - sy * vp.w, c.z * zs.x, c.w);\n"
    "  float d = saturate(dot(n, L.xyz)), top = C.w, knee = top * 0.6;\n"                          /* rig_light (hdmesh.c) */
    "  float3 k = A.w > 0 ? col.rgb * (den.rgb != 0 ? (A.rgb + C.rgb * d) / (den.rgb != 0 ? den.rgb : 1) : 1) : col.rgb;\n"
    "  float mx = max(k.r, max(k.g, k.b));\n"
    "  if (mx > knee) k *= (knee + (top - knee) * (1 - exp(-(mx - knee) / (top - knee)))) / mx;\n"
    "  o.d = float4(saturate(k * den.w), saturate(col.a)); o.s = s4;\n"
    "  o.t0 = tm(0, float4(uv, 0, 1)); o.t1 = tm(1, L.w > 0 ? float4(n, 1) : t10); o.t2 = tm(2, L.w > 0 ? tan : t11); o.t3 = tm(3, t12);\n"
    "  o.fog = 1;\n"
    "  return o;\n"
    "}\n";
static int rig_init(void) {
    if (g_rg.state) return g_rg.state > 0;
    g_rg.state = -1;
    ID3DBlob *b = compile(rig_vs_src, "vs_5_0");
    static const D3D11_INPUT_ELEMENT_DESC el[4] = {
        { "P", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "N", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "U", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "T", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    g_rg.job = calloc(RIG_JOBS, sizeof *g_rg.job); g_rg.cb = make_buffer(sizeof(RigConst), D3D11_BIND_CONSTANT_BUFFER);
    if (!b || !g_rg.job || !g_rg.cb || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_rg.vs)) ||
        FAILED(ID3D11Device_CreateInputLayout(dev, el, 4, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &g_rg.il))) {
        LOG("[gpu] items on the card: not possible, they stay on the processor\n"); return 0;
    }
    ID3D10Blob_Release(b);
    return g_rg.state = 1;
}
/* One item for the lists of the ray tracer, the smooth shading and the motion vectors. */
static void rig_part(void *a, int part, int parts) {
    (void)a; (void)parts;
    static __thread struct { RigV *v; float (*n)[3]; uint32_t cap; } t;
    const RigJob *j = &g_rg.job[part]; const float *l = j->l; float col[258][4];
    if (!j->sm && !j->rt.on && !j->mv.on) return;
    if (j->nv > t.cap) { free(t.v); free(t.n); t.cap = j->nv + 4096; t.v = malloc(t.cap * sizeof *t.v); t.n = malloc(t.cap * sizeof *t.n); }
    const RigLight rl = { j->col, j->den, j->A, j->C, j->lit, j->top, j->tone }; uint8_t have[258] = {0};      /* worked out where a vertex needs it */
    for (uint32_t i = 0; i < j->nv; i++) {      /* as rigid_part (hdmesh.c) */
        const float *p = j->v[i].p, *n = j->v[i].n; RigV *o = &t.v[i];
        for (int k = 0; k < 3; k++) {
            const float *m = j->m[k];
            o->p[k] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3]; t.n[i][k] = m[0] * n[0] + m[1] * n[1] + m[2] * n[2];
        }
        o->p[3] = 1;
        float d = (n[0] * l[0] + n[1] * l[1] + n[2] * l[2]) * 256; d = d > 0 ? d < 256 ? d : 256 : 0;
        int k = (int)d; float f = d - (float)k; const float *c = col[k];
        if (!have[k]) { have[k] = 1; rig_light(&rl, k, col[k]); }
        if (!have[k + 1]) { have[k + 1] = 1; rig_light(&rl, k < 256 ? k + 1 : 256, col[k + 1]); }
        for (int x = 0; x < 4; x++) o->c[x] = c[x] + (c[4 + x] - c[x]) * f;
        o->uv[0] = j->v[i].uv[0]; o->uv[1] = j->v[i].uv[1]; o->uv[2] = 0; o->uv[3] = 1;
    }
    if (j->sm) {
        for (uint32_t i = 0; i < j->nv; i++) memcpy(g_sm.q[j->sm_q + i], t.v[i].p, 16);
        memcpy(g_sm.vn[j->sm_q], t.n, (size_t)j->nv * 12);
        uint32_t *x = &g_sm.tri[j->sm_t * 3], n = j->ni / 3 * 3;
        for (uint32_t i = 0; i < n; i++) x[i] = j->sm_q + j->idx[i];
    }
    if (j->rt.on) rt_vk_rig(&j->rt, t.v, j->nv, j->idx, j->ni);
    if (j->mv.on) mv_rig(&j->mv, t.v, j->nv, j->idx, j->ni);
}
static void rig_drain(void) {
    if (!g_rg.n) return;
    par_run(rig_part, NULL, g_rg.n); g_rg.n = 0;
}
static void rig_begin(uint32_t nv, const uint32_t *idx, uint32_t ni) {
    if (g_rg.n == RIG_JOBS) rig_drain();
    const RigDraw *r = g_rig; RigJob *j = g_rig_job = &g_rg.job[g_rg.n++];
    memset(j, 0, sizeof *j);
    j->v = r->v + r->v0; j->idx = idx; j->nv = nv; j->ni = ni; j->top = r->top; j->tone = r->tone; j->lit = r->lit;
    memcpy(j->m, r->m, sizeof j->m); memcpy(j->col, r->col, 16); memcpy(j->den, r->den, 12); memcpy(j->A, r->A, 12); memcpy(j->C, r->C, 12); memcpy(j->l, r->l, 12);
}
static void rig_end(void) {
    if (!g_rig_job->sm && !g_rig_job->rt.on && !g_rig_job->mv.on) g_rg.n--;
    g_rig_job = NULL;
}
static void ip_rec_rig(const RigDraw *r, const RigConst *c, uint32_t ni);
static void rig_draw(uint32_t ni) {
    const RigDraw *r = g_rig; RigGpu *g = *r->gpu;
    if (!g) {
        if (!(g = *r->gpu = calloc(1, sizeof *g))) return;
        float *b = malloc((size_t)r->nv * 48);
        for (uint32_t i = 0; b && i < r->nv; i++) { memcpy(b + i * 12, &r->v[i], 32); if (r->tan) memcpy(b + i * 12 + 8, r->tan[i], 16); else memset(b + i * 12 + 8, 0, 16); }
        D3D11_BUFFER_DESC d = { .ByteWidth = r->nv * 48, .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_VERTEX_BUFFER };
        D3D11_SUBRESOURCE_DATA s = { .pSysMem = b };
        if (!b || FAILED(ID3D11Device_CreateBuffer(dev, &d, &s, &g->vb))) { g->vb = NULL; g_rg.state = -1; }      /* the next frame draws it as before */
        d.ByteWidth = r->ni * 4; d.BindFlags = D3D11_BIND_INDEX_BUFFER; s.pSysMem = r->idx;
        if (FAILED(ID3D11Device_CreateBuffer(dev, &d, &s, &g->ib))) { g->ib = NULL; g_rg.state = -1; }
        free(b);
    }
    if (!g->vb || !g->ib) return;
    RigConst c; memcpy(c.M, r->m, sizeof c.M); memcpy(c.col, r->col, 16);
    for (int k = 0; k < 3; k++) { c.A[k] = r->A[k]; c.C[k] = r->C[k]; c.den[k] = r->den[k]; c.l[k] = r->l[k]; }
    c.A[3] = (float)r->lit; c.C[3] = r->top; c.den[3] = r->tone; c.l[3] = r->tan != NULL;
    memcpy(c.s4, r->tmpl->a[4], 16); memcpy(c.t10, r->tmpl->a[10], 16); memcpy(c.t11, r->tmpl->a[11], 16); memcpy(c.t12, r->tan ? r->rl : r->tmpl->a[12], 16);
    D3D11_MAPPED_SUBRESOURCE mp;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_rg.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) return;
    memcpy(mp.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_rg.cb, 0);
    UINT stride = 48, zero = 0;
    if (!dc.rig) { DC_RAW(IASetInputLayout, g_rg.il); DC_RAW(VSSetShader, g_rg.vs, NULL, 0); DC_RAW(VSSetConstantBuffers, 1, 1, &g_rg.cb); dc.rig = 1; }
    DC_RAW(IASetVertexBuffers, 0, 1, &g->vb, &stride, &zero);
    DC_RAW(IASetIndexBuffer, g->ib, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_DrawIndexed(ctx, ni, r->i0, (INT)r->v0);
    ip_rec_rig(r, &c, ni);
}

static const char *sm_vs_src =
    "cbuffer V : register(b0) { float4 M[4]; float4 vp; float4 zs; };\n"
    "struct VO { float4 pos:SV_Position; float4 n:NORMAL; float w:DEPTH; };\n"
    "VO main(float4 p:POSITION, float4 n:NORMAL) {\n"                 /* the position as vs_src makes it */
    "  float4 c = float4(dot(M[0], p), dot(M[1], p), dot(M[2], p), dot(M[3], p));\n"
    "  float sx = c.x + vp.x * c.w, sy = c.y + vp.y * c.w; VO o;\n"
    "  o.pos = float4((sx * vp.z - c.w) * zs.y, c.w - sy * vp.w, c.z * zs.x, c.w); o.n = n; o.w = c.w; return o; }\n";
static const char *sm_ps_src =
    "#ifdef MS\n"
    "Texture2DMS<float, MS> dz : register(t1);\n"
    "float D(int2 p) { return dz.Load(p, 0); }\n"
    "#else\n"
    "Texture2D<float> dz : register(t1);\n"
    "float D(int2 p) { return dz.Load(int3(p, 0)); }\n"
    "#endif\n"
    "cbuffer F : register(b0) { float4 cam; float4 zp; float4 sz; float4 par; float4 dir; };\n"
    "float4 main(float4 pos:SV_Position, float4 n:NORMAL, float w:DEPTH) : SV_Target {\n"
    "  float d = D(clamp(int2(pos.xy * par.w), int2(0, 0), int2(sz.zw) - 1)); if (d >= 0.99999) discard;\n"
    "  float wd = zp.y / (d - zp.x); if (abs(wd - w) > 0.02 * w + 0.15) discard;\n"      /* not the surface the light pass sees here */
    "  return float4(normalize(n.xyz) * 0.5 + 0.5, n.w); }\n";

static int fx_sm_init(void) {
    if (g_sm.vs || g_sm.failed) return !g_sm.failed;
    char ms[24] = "", src[2048];
    if (g_msaa > 1) snprintf(ms, sizeof ms, "#define MS %d\n", g_msaa);
    snprintf(src, sizeof src, "%s%s", ms, sm_ps_src);
    ID3DBlob *vb = compile(sm_vs_src, "vs_4_0"), *pb = compile(src, "ps_4_0");
    D3D11_INPUT_ELEMENT_DESC el[2] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    if (!vb || !pb || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_sm.vs)) ||
        FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_sm.ps)) ||
        FAILED(ID3D11Device_CreateInputLayout(dev, el, 2, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &g_sm.il))) {
        LOG("[fx] smooth shading: shader failed, off\n"); g_sm.failed = 1; return 0;
    }
    ID3D10Blob_Release(vb); ID3D10Blob_Release(pb);
    g_sm.cb = make_buffer(96, D3D11_BIND_CONSTANT_BUFFER);
    D3D11_DEPTH_STENCIL_DESC dd = {0}; dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
    ID3D11Device_CreateDepthStencilState(dev, &dd, &g_sm.ds);
    D3D11_RASTERIZER_DESC rd = {0}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(dev, &rd, &g_sm.rs);
    return 1;
}

/* Smooth shading for the items the card places (rig.h): equal ones in one draw. The normal comes with the model; the side of it
 * that faces the camera is taken, as sm_corners does. Only models whose triangles are all small (not "the level", alpha 1). */
typedef struct { void **gpu; uint32_t v0, i0, ni; float m[3][4]; } RigSm;
static struct { int state, n, cap; ID3D11VertexShader *vs; ID3D11PixelShader *ps; ID3D11InputLayout *il; ID3D11Buffer *cb, *vb; RigSm d[4096]; } g_rs_sm;
static int rig_smooth_init(void) {
    if (g_rs_sm.state) return g_rs_sm.state > 0;
    g_rs_sm.state = -1;
    static const char *v =
        "cbuffer V : register(b0) { float4 M[4]; float4 vp; float4 zs; float4 D[3]; };\n"
        "struct VO { float4 pos:SV_Position; float4 n:NORMAL; float w:DEPTH; float3 P:VIEW; };\n"
        "VO main(float3 q:P, float3 n:N, float4 R0:R0, float4 R1:R1, float4 R2:R2) {\n"
        "  float4 m = float4(q, 1), p = float4(dot(R0, m), dot(R1, m), dot(R2, m), 1);\n"
        "  float4 c = float4(dot(M[0], p), dot(M[1], p), dot(M[2], p), dot(M[3], p));\n"
        "  float sx = c.x + vp.x * c.w, sy = c.y + vp.y * c.w; VO o;\n"
        "  float3 k = float3(dot(R0.xyz, n), dot(R1.xyz, n), dot(R2.xyz, n));\n"
        "  o.pos = float4((sx * vp.z - c.w) * zs.y, c.w - sy * vp.w, c.z * zs.x, c.w); o.w = c.w;\n"
        "  o.n = float4(dot(D[0].xyz, k), dot(D[1].xyz, k), dot(D[2].xyz, k), 1); o.P = float3(dot(D[0], p), dot(D[1], p), dot(D[2], p)); return o; }\n";
    char ms[24] = "", src[2600]; const char *cut = "  return float4(normalize(n.xyz)", *a = strstr(sm_ps_src, "float w:DEPTH)"), *b = strstr(sm_ps_src, cut);
    if (!a || !b) return 0;
    a += strlen("float w:DEPTH"); if (g_msaa > 1) snprintf(ms, sizeof ms, "#define MS %d\n", g_msaa);
    snprintf(src, sizeof src, "%s%.*s, float3 P:VIEW%.*s  float3 f = cross(ddx(P), ddy(P)); if (dot(f, P) > 0) f = -f; if (dot(n.xyz, f) < 0) n.xyz = -n.xyz;\n%s",
             ms, (int)(a - sm_ps_src), sm_ps_src, (int)(b - a), a, b);
    ID3DBlob *vb = compile(v, "vs_5_0"), *pb = compile(src, "ps_5_0");
    static const D3D11_INPUT_ELEMENT_DESC el[5] = {
        { "P", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "N", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "R", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 }, { "R", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "R", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 } };
    g_rs_sm.cb = make_buffer(144, D3D11_BIND_CONSTANT_BUFFER); g_rs_sm.vb = make_buffer(4096 * 48, D3D11_BIND_VERTEX_BUFFER);
    if (!vb || !pb || !g_rs_sm.cb || !g_rs_sm.vb || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_rs_sm.vs)) ||
        FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_rs_sm.ps)) ||
        FAILED(ID3D11Device_CreateInputLayout(dev, el, 5, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &g_rs_sm.il))) {
        LOG("[fx] smooth shading of items on the card: not possible\n"); return 0;
    }
    ID3D10Blob_Release(vb); ID3D10Blob_Release(pb);
    return g_rs_sm.state = 1;
}
static int rig_smooth_add(uint32_t ni) {
    if (!gt_opt(OPT_SMOOTH) || g_rs_sm.n == 4096 || g_rig->edge * g_rig->edge >= g_sm.tri2 * 0.98f || !rig_smooth_init()) return 0;
    RigSm *d = &g_rs_sm.d[g_rs_sm.n++];
    d->gpu = g_rig->gpu; d->v0 = g_rig->v0; d->i0 = g_rig->i0; d->ni = ni; memcpy(d->m, g_rig->m, sizeof d->m);
    return 1;
}
static int rig_sm_cmp(const void *a, const void *b) {
    const RigSm *x = a, *y = b;
    if (x->gpu != y->gpu) return x->gpu < y->gpu ? -1 : 1;
    return x->i0 < y->i0 ? -1 : x->i0 > y->i0;
}
/* Into the targets fx_smooth has set. vc: M, vp and zs of its vertices; D: a direction of the vertices' space to that of P. */
static void rig_smooth_draw(const float *vc, const float *D, float ox, float oy) {
    if (!g_rs_sm.n) return;
    qsort(g_rs_sm.d, (size_t)g_rs_sm.n, sizeof g_rs_sm.d[0], rig_sm_cmp);
    D3D11_MAPPED_SUBRESOURCE m; const float *M = vc;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_rs_sm.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    float c[36]; memcpy(c, vc, 96);
    for (int k = 0; k < 3; k++) memcpy(c + 24 + k * 4, D + k * 3, 12);
    c[27] = (M[3] + ox * M[15]) / g_fx.cam[0]; c[31] = (M[7] + oy * M[15]) / g_fx.cam[1]; c[35] = M[15];
    memcpy(m.pData, c, sizeof c); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_rs_sm.cb, 0);
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_rs_sm.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (int i = 0; i < g_rs_sm.n; i++) memcpy((char *)m.pData + i * 48, g_rs_sm.d[i].m, 48);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_rs_sm.vb, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, g_rs_sm.il);
    ID3D11DeviceContext_VSSetShader(ctx, g_rs_sm.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &g_rs_sm.cb);
    ID3D11DeviceContext_PSSetShader(ctx, g_rs_sm.ps, NULL, 0);
    for (int i = 0, e; i < g_rs_sm.n; i = e) {
        for (e = i + 1; e < g_rs_sm.n && !rig_sm_cmp(&g_rs_sm.d[i], &g_rs_sm.d[e]); e++) {}
        const RigSm *d = &g_rs_sm.d[i]; const RigGpu *g = *d->gpu;
        if (!g || !g->vb || !g->ib) continue;
        ID3D11Buffer *b[2] = { g->vb, g_rs_sm.vb }; UINT st[2] = { 48, 48 }, off[2] = { 0, 0 };
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, b, st, off);
        ID3D11DeviceContext_IASetIndexBuffer(ctx, g->ib, DXGI_FORMAT_R32_UINT, 0);
        ID3D11DeviceContext_DrawIndexedInstanced(ctx, d->ni, (UINT)(e - i), d->i0, (INT)d->v0, (UINT)i);
    }
}

/* The parts of fx_smooth. All read and write g_sm's arrays; the caller has made them large enough. */
typedef struct { int nq, nt, ng, nl; float ox, oy, D[9]; float *o; volatile LONG joined; } SmJob;
static void sm_group(SmJob *j) {                     /* the groups of vertices at one place */
    int nq = j->nq, ng = 0;
    memset(g_sm.tab, 0xFF, (size_t)g_sm.ntab * 4);
    for (int i = 0, u = 0; i < nq; i++) {
        if (u < g_sm.nrun && i == g_sm.run[u].q0) { i = g_sm.run[u++].q1 - 1; continue; }     /* sm_places marks them */
        const float *q = g_sm.q[i];
        if (g_sm.vn[i][0] < 1e9f) { g_sm.grp[i] = 0xFFFFFFFFu; continue; }
        uint32_t b[3]; memcpy(b, q, 12);
        uint32_t h = (b[0] * 0x9E3779B1u ^ b[1] * 0x85EBCA77u ^ b[2] * 0xC2B2AE3Du) & (uint32_t)(g_sm.ntab - 1);
        for (;;) {
            uint32_t k = g_sm.tab[h];
            if (k == 0xFFFFFFFFu) { g_sm.tab[h] = (uint32_t)i; g_sm.grp[i] = (uint32_t)ng++; break; }
            if (!memcmp(g_sm.q[k], q, 12)) { g_sm.grp[i] = g_sm.grp[k]; break; }
            h = (h + 1) & (uint32_t)(g_sm.ntab - 1);
        }
    }
    j->ng = ng;
}
static void sm_places(const SmJob *j, int i0, int i1) {   /* view space as P() of the passes gives it */
    const float *M = g_sm.M; float ox = j->ox, oy = j->oy;
    for (int i = i0; i < i1; i++) {
        const float *q = g_sm.q[i];
        float w = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15] * q[3];
        g_sm.P[i][0] = (M[0] * q[0] + M[1] * q[1] + M[2] * q[2] + M[3] * q[3] + ox * w) / g_fx.cam[0];
        g_sm.P[i][1] = (M[4] * q[0] + M[5] * q[1] + M[6] * q[2] + M[7] * q[3] + oy * w) / g_fx.cam[1];
        g_sm.P[i][2] = w;
        if (g_sm.vn[i][0] < 1e9f) g_sm.grp[i] = 0xFFFFFFFFu;
    }
}
static void sm_faces(int t0, int t1) {               /* triangle normals toward the camera, length = area */
    for (int t = t0; t < t1; t++) {
        const uint32_t *ti = &g_sm.tri[t * 3]; const float *a = g_sm.P[ti[0]], *b = g_sm.P[ti[1]], *d = g_sm.P[ti[2]];
        float u[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e[3] = { d[0] - a[0], d[1] - a[1], d[2] - a[2] };
        float *n = g_sm.fn[t];
        n[0] = u[1] * e[2] - u[2] * e[1]; n[1] = u[2] * e[0] - u[0] * e[2]; n[2] = u[0] * e[1] - u[1] * e[0];
        if (n[0] * a[0] + n[1] * a[1] + n[2] * a[2] > 0) { n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2]; }
        n[3] = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);   /* its length, for every corner around it */
    }
}
static void sm_corners(SmJob *j, int t0, int t1) {   /* the corners as they are drawn */
    const float *D = j->D; int ng = j->ng, nl = j->nl, joined = 0;
    float *o = j->o + (size_t)t0 * 24;
    for (int t = t0; t < t1; t++) {
        const float *f0 = g_sm.fn[t]; float l0 = f0[3], cl0 = g_sm.cosc * l0;
        /* a big triangle is the level, whatever its vertex colours say: alpha 2/3 = not a character */
        const float *pa = g_sm.P[g_sm.tri[t * 3]], *pb = g_sm.P[g_sm.tri[t * 3 + 1]], *pc = g_sm.P[g_sm.tri[t * 3 + 2]];
        float el[3] = {0, 0, 0}, big;
        for (int k = 0; k < 3; k++) { float e0 = pa[k] - pb[k], e1 = pb[k] - pc[k], e2 = pc[k] - pa[k]; el[0] += e0 * e0; el[1] += e1 * e1; el[2] += e2 * e2; }
        big = el[0] > el[1] ? el[0] : el[1]; if (el[2] > big) big = el[2];
        /* nor is a flat piece by itself: the shadow lying under a key, food or a potion, a shard of shine on the ice. They got the
         * characters' edge light, a pale square on the floor around every item. A character's triangles meet others at an angle. */
        int lone = big < g_sm.tri2 && g_sm.grp[g_sm.tri[t * 3]] != 0xFFFFFFFFu;
        for (int k = 0; k < 3 && lone; k++) {
            uint32_t g = g_sm.grp[g_sm.tri[t * 3 + k]], a = g_sm.start[g + 1], b = g + 1 < (uint32_t)ng ? g_sm.start[g + 2] : (uint32_t)nl;
            for (uint32_t j = a; j < b && lone; j++) {
                const float *f = g_sm.fn[g_sm.list[j]]; float c = f[0] * f0[0] + f[1] * f0[1] + f[2] * f0[2];
                if (f[3] > 1e-12f && fabsf(c) < 0.995f * f[3] * l0) lone = 0;
            }
        }
        float fa = big < g_sm.tri2 && !lone ? 1.0f : 0.667f;
        for (int k = 0; k < 3; k++, o += 8) {
            uint32_t vi = g_sm.tri[t * 3 + k], g = g_sm.grp[vi];
            if (g == 0xFFFFFFFFu) {
                const float *w = g_sm.vn[vi]; float n[3];
                for (int j = 0; j < 3; j++) n[j] = D[j * 3] * w[0] + D[j * 3 + 1] * w[1] + D[j * 3 + 2] * w[2];
                float sg = n[0] * f0[0] + n[1] * f0[1] + n[2] * f0[2] < 0 ? -1.0f : 1.0f;
                memcpy(o, g_sm.q[vi], 16); o[4] = n[0] * sg; o[5] = n[1] * sg; o[6] = n[2] * sg; o[7] = fa;
                continue;
            }
            uint32_t a = g_sm.start[g + 1], b = g + 1 < (uint32_t)ng ? g_sm.start[g + 2] : (uint32_t)nl;
            float n[3] = { f0[0], f0[1], f0[2] };
            if (l0 > 1e-12f && b - a <= 48) for (uint32_t j = a; j < b; j++) {
                uint32_t t2 = g_sm.list[j]; if ((int)t2 == t) continue;
                const float *f = g_sm.fn[t2]; float l = f[3];
                if (l > 1e-12f && f[0] * f0[0] + f[1] * f0[1] + f[2] * f0[2] > cl0 * l) { n[0] += f[0]; n[1] += f[1]; n[2] += f[2]; joined++; }
            }
            memcpy(o, g_sm.q[vi], 16); o[4] = n[0]; o[5] = n[1]; o[6] = n[2]; o[7] = fa;
        }
    }
    __atomic_add_fetch(&j->joined, joined, __ATOMIC_RELAXED);
}
#define SM_CUT(n, k, m) (int)((int64_t)(n) * (k) / (m))
static void sm_part1(void *a, int k, int m) { SmJob *j = a; if (!k) sm_group(j); else sm_places(j, SM_CUT(j->nq, k - 1, m - 1), SM_CUT(j->nq, k, m - 1)); }
static void sm_part2(void *a, int k, int m) { SmJob *j = a; sm_faces(SM_CUT(j->nt, k, m), SM_CUT(j->nt, k + 1, m)); }
static void sm_part3(void *a, int k, int m) { SmJob *j = a; sm_corners(j, SM_CUT(j->nt, k, m), SM_CUT(j->nt, k + 1, m)); }

/* Returns the normals' view, or NULL (nothing to smooth). c: the constants of the effect passes. */
static ID3D11ShaderResourceView *fx_smooth(ZSurface *z, const float *c) {
    int nq = g_sm.nq, nt = g_sm.nt;
    if (!g_sm.on || !nt || !g_fx.have_cam || !fx_sm_init()) return NULL;
    if (nq > g_sm.capw) {
        g_sm.capw = nq * 2;
        g_sm.grp = realloc(g_sm.grp, (size_t)g_sm.capw * 4); g_sm.P = realloc(g_sm.P, (size_t)g_sm.capw * 12);
        g_sm.start = realloc(g_sm.start, ((size_t)g_sm.capw + 1) * 4);
        int nt2 = 1024; while (nt2 < g_sm.capw * 2) nt2 <<= 1;
        g_sm.tab = realloc(g_sm.tab, (size_t)nt2 * 4);
    }
    if (nt > g_sm.capf) { g_sm.capf = nt * 2; g_sm.fn = realloc(g_sm.fn, (size_t)g_sm.capf * 16); g_sm.list = realloc(g_sm.list, (size_t)g_sm.capf * 12); }
    SmJob j = { nq, nt }; j.ox = g_fx.vpo[0] - g_fx.cam[2]; j.oy = g_fx.vpo[1] - g_fx.cam[3];
    {   /* the table only holds what is joined here; HD models bring their normals. Cleared for all of them it was 16 MB in every frame */
        int nj = nq; for (int u = 0; u < g_sm.nrun; u++) nj -= g_sm.run[u].q1 - g_sm.run[u].q0;
        g_sm.ntab = 1024; while (g_sm.ntab < nj * 2) g_sm.ntab <<= 1;
    }
    par_run(sm_part1, &j, 17);
    par_run(sm_part2, &j, 16);
    /* the triangles of every group */
    int ng = j.ng;
    memset(g_sm.start, 0, ((size_t)ng + 1) * 4);
    for (int t = 0, u = 0; t < nt; t++) { if (u < g_sm.nrun && t == g_sm.run[u].t0) { t = g_sm.run[u++].t1 - 1; continue; } const uint32_t *ti = &g_sm.tri[t * 3]; if (g_sm.grp[ti[0]] != 0xFFFFFFFFu) for (int k = 0; k < 3; k++) g_sm.start[g_sm.grp[ti[k]] + 1]++; }
    for (int g = 0; g < ng; g++) g_sm.start[g + 1] += g_sm.start[g];
    j.nl = (int)g_sm.start[ng];
    for (int t = nt - 1, u = g_sm.nrun - 1; t >= 0; t--) if (u >= 0 && t == g_sm.run[u].t1 - 1) t = g_sm.run[u--].t0; else if (g_sm.grp[g_sm.tri[t * 3]] != 0xFFFFFFFFu) for (int k = 0; k < 3; k++) { uint32_t g = g_sm.grp[g_sm.tri[t * 3 + k]]; g_sm.list[g_sm.start[g + 1] - 1] = (uint32_t)t; g_sm.start[g + 1]--; }
    /* start[g + 1] is now the first entry of g; the last group ends at j.nl */
    const float *M = g_sm.M;     /* D: a direction of the vertices' space to that of P */
    for (int k = 0; k < 3; k++) { j.D[k] = (M[k] + j.ox * M[12 + k]) / g_fx.cam[0]; j.D[3 + k] = (M[4 + k] + j.oy * M[12 + k]) / g_fx.cam[1]; j.D[6 + k] = M[12 + k]; }
    int need = nt * 3 * 32;
    /* four in turn, without DISCARD: for a buffer this large (50 MB with 500 HD models in view) the driver waited 6 ms for a fresh one in every frame */
    g_sm.vbi = (g_sm.vbi + 1) & 3; g_sm.vb = g_sm.vbs[g_sm.vbi];
    D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (need > g_sm.vbcap[g_sm.vbi]) {
        if (g_sm.vb) ID3D11Buffer_Release(g_sm.vb);
        g_sm.vbcap[g_sm.vbi] = need + need / 2; g_sm.vb = g_sm.vbs[g_sm.vbi] = make_buffer((UINT)g_sm.vbcap[g_sm.vbi], D3D11_BIND_VERTEX_BUFFER); how = D3D11_MAP_WRITE_DISCARD;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (!g_sm.vb || FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_sm.vb, 0, how, 0, &m))) { g_sm.vbcap[g_sm.vbi] = 0; return NULL; }
    j.o = (float *)m.pData;
    par_run(sm_part3, &j, 32);
    int joined = (int)j.joined;
    {   /* GT_SMOOTHCHK=1 (debug): the same again on this thread alone, compared byte for byte */
        static int chk = -1; static uint32_t nc, bad; if (chk < 0) chk = getenv("GT_SMOOTHCHK") != NULL;
        if (chk) {
            size_t sz = (size_t)nt * 96; float *a = malloc(sz), *b = malloc(sz);
            if (a && b) {
                j.o = a; par_run(sm_part3, &j, 32);
                sm_places(&j, 0, nq); sm_faces(0, nt); j.o = b; sm_corners(&j, 0, nt);
                nc++; bad += memcmp(a, b, sz) != 0;
                if (nc % 300 == 0) LOG("[fx] smooth check: %u frames, %u differ\n", nc, bad);
            }
            free(a); free(b);
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_sm.vb, 0);
    if (g_sm.zw != g_fx.aw || g_sm.zh != g_fx.ah) {
        if (g_sm.ztex) { ID3D11DepthStencilView_Release(g_sm.dsv); ID3D11Texture2D_Release(g_sm.ztex); }
        g_sm.zw = g_fx.aw; g_sm.zh = g_fx.ah;
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = g_sm.zw; d.Height = g_sm.zh; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_D32_FLOAT; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_sm.ztex);
        ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)g_sm.ztex, NULL, &g_sm.dsv);
        fx_tex(&g_sm.n, g_sm.zw, g_sm.zh, DXGI_FORMAT_R10G10B10A2_UNORM);
    }
    if (g_sm.log && frame_no % 300 == 150) LOG("[fx] smooth: %d triangles, %d vertices at %d places, %d neighbours joined, %d draws of another camera left out\n", nt, nq, ng, joined, g_sm.skipped);
    float vc[24]; memcpy(vc, g_sm.M, 64); memcpy(vc + 16, g_sm.vp, 16); memcpy(vc + 20, g_sm.zs, 16);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_sm.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, vc, 96); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_sm.cb, 0); }
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, c, 80); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.cb, 0); }
    static const float zero[4] = {0, 0, 0, 0};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, g_sm.n.rtv, zero);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, g_sm.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g_sm.n.rtv, g_sm.dsv);
    D3D11_VIEWPORT vp = {0, 0, (float)g_sm.zw, (float)g_sm.zh, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    UINT stride = 32, off = 0;
    ID3D11DeviceContext_IASetInputLayout(ctx, g_sm.il);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &g_sm.vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(ctx, g_sm.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &g_sm.cb);
    ID3D11DeviceContext_PSSetShader(ctx, g_sm.ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_fx.cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &z->srv);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, g_sm.ds, 0);
    ID3D11DeviceContext_RSSetState(ctx, g_sm.rs);
    ID3D11DeviceContext_Draw(ctx, (UINT)nt * 3, 0);
    rig_smooth_draw(vc, j.D, j.ox, j.oy);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);                      /* as the passes need it */
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &vs_cb);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    return g_sm.n.srv;
}

/* Shots and strong attacks of the Wizard and the Sorceress (hle.c gt_spell): small and quick, their sprites had a tenth of a
 * torch's energy and no light of them was seen on the floor. Each gives one light of its own at its place, never merged with the
 * torches it flies past. Its colour is that of the texture that was near it in the most frames (a torch is near it only shortly).
 * GT_SPELLLIGHT = energy (default 70, 0 = none; a torch near by has 20 to 60). */
static void fx_dir(const float d[3], float s[3]);
static float stain_f32(uint32_t a);
/* The camera the game draws the world with: rows right', up, forward (16 bytes apart), the eye at +0x30. In the levels it is a copy
 * of render camera 0 (0xBEB5E4); in the boss arenas the game moves only this one, and camera 0 stays where the level began. */
static uint32_t view_cam(void) {
    float r = stain_f32(0xBA7F20u) * stain_f32(0xBA7F20u) + stain_f32(0xBA7F24u) * stain_f32(0xBA7F24u) + stain_f32(0xBA7F28u) * stain_f32(0xBA7F28u);
    return r > 0.99f && r < 1.01f ? 0xBA7F20u : 0xBEB5E4u;
}
static struct { unsigned born; int live, nk; float at[3]; struct { char key[72]; uint32_t fr; int votes; float c[3]; } k[16]; } g_spl[32];
static void fx_spell_frame(void) {
    extern int gt_spell_pos(int i, float p[3]); extern unsigned gt_spell_born(int i);
    static uint32_t fr = ~0u;
    if (fr == frame_no) return;
    fr = frame_no;
    for (int i = 0; i < 32; i++) {
        float w[3];
        if (gt_spell_born(i) != g_spl[i].born) { g_spl[i].born = gt_spell_born(i); g_spl[i].nk = 0; }
        if (!(g_spl[i].live = gt_spell_pos(i, w) == 1)) continue;
        for (int k = 0; k < 3; k++) w[k] -= stain_f32(view_cam() + 0x30 + k * 4);
        fx_dir(w, g_spl[i].at);
    }
}
static void fx_spell_sprite(const float pos[3], const float c[3], float lum, const char *key) {
    fx_spell_frame();
    for (int i = 0; i < 32; i++) {
        if (!g_spl[i].live) continue;
        float d = 0; for (int k = 0; k < 3; k++) d += (g_spl[i].at[k] - pos[k]) * (g_spl[i].at[k] - pos[k]);
        if (d > 25.0f) continue;                           /* the Sorceress's ball: sprites 4 units around its centre */
        int k = 0; while (k < g_spl[i].nk && strncmp(g_spl[i].k[k].key, key, sizeof g_spl[i].k[k].key - 1)) k++;
        if (k == g_spl[i].nk) {
            if (k == 16) continue;
            memset(&g_spl[i].k[k], 0, sizeof g_spl[i].k[k]); snprintf(g_spl[i].k[k].key, sizeof g_spl[i].k[k].key, "%s", key); g_spl[i].nk++;
        }
        if (g_spl[i].k[k].fr != frame_no || !g_spl[i].k[k].votes) { g_spl[i].k[k].fr = frame_no; g_spl[i].k[k].votes++; }
        for (int q = 0; q < 3; q++) g_spl[i].k[k].c[q] = c[q] / lum;
    }
}
static void fx_spell_lights(void) {
    static float want = -1; if (want < 0) { const char *q = getenv("GT_SPELLLIGHT"); want = q && *q ? (float)atof(q) : 70.0f; }
    if (want <= 0) return;
    fx_spell_frame();
    for (int i = 0; i < 32; i++) {
        if (!g_spl[i].live || !g_spl[i].nk || g_spl[i].at[2] < 1.0f || g_fx.nl >= 64) continue;
        int b = 0; for (int k = 1; k < g_spl[i].nk; k++) if (g_spl[i].k[k].votes > g_spl[i].k[b].votes) b = k;
        memset(&g_fx.lights[g_fx.nl], 0, sizeof g_fx.lights[0]);
        memcpy(g_fx.lights[g_fx.nl].p, g_spl[i].at, 12); for (int k = 0; k < 3; k++) g_fx.lights[g_fx.nl].c[k] = 0.8f * g_spl[i].k[b].c[k] + 0.2f / 3;   /* a little white: pure green looked like paint */
        g_fx.lights[g_fx.nl].ext = 4; g_fx.lights[g_fx.nl++].e = want;
        if (g_fx.log == 2) LOG("[fx] f%u shot %d gives light at view %.1f %.1f %.1f, colour %.2f %.2f %.2f of %s (%d frames, %d textures)\n", frame_no, i, g_spl[i].at[0], g_spl[i].at[1], g_spl[i].at[2],
                               g_spl[i].k[b].c[0], g_spl[i].k[b].c[1], g_spl[i].k[b].c[2], g_spl[i].k[b].key, g_spl[i].k[b].votes, g_spl[i].nk);
    }
}

/* Lights. The game has none: torches, fires, crystals and spells are additive sprites over vertex-coloured
 * geometry. Every additive 3D draw before the effects pass is taken as an emitter: position = the centre of its
 * vertices in view space, colour = the mean colour of its texture * the vertex colour, energy = colour brightness *
 * its size squared. Emitters closer than 9 units merge (a flame is several sprites); the 32 strongest light the
 * scene per pixel (pass 5). Energy is smoothed against last frame's nearest light so particle flames do not strobe.
 * In the composite the light is compressed above 1.5 (limit 3.2): an effect on the floor must not bleach it.
 * GT_FXLIGHT = strength in percent (default 100, 0 = off). */
static void fx_light_draw(const KVertex *v, uint32_t nv, const float *mean, const char *tkey, int *layer) {
    if (!g_fx.on || g_fx.light <= 0 || g_fx.applied || !g_fx.have_cam || !nv) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return;
    extern int gt_spell_live(void);
    int additive = KREG(K_BLEND_DFACTOR) == 1;             /* shots can be alpha-blended sprites: looked at too while there is one, for its colour only (they write no depth, the level does) */
    if (!(KREG(K_BLEND_EN) & 1) || !(KREG(K_DEPTH_TEST_EN) & 1) || (!additive && ((KREG(K_DEPTH_MASK) & 1) || !gt_spell_live()))) return;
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
    /* A texture that makes many big additive shapes in one frame is a layer of the level, not a lamp. The ice realm lays
     * a shine over its ice: 37 additive quads of one texture in a Docks frame, 33 of them over 8 units, energy 70 to 220
     * each (a lantern has 4). As lamps they lit Docks 30 percent (Enhanced) to 65 percent (Ray traced) brighter than the
     * game. Counted per texture and frame; 12 or more big ones in the last frame = none of its draws is a lamp.
     * GT_FXFLATLIGHT=1: lamps again (to compare).
     * GITHUB #14: the count is of what is on screen. Docks has an ice crystal of 10 additive faces of that same texture
     * beside a floe: with fewer than 12 big faces in view they were lamps again, one light of energy 1000 (the lanterns
     * there have 5) that bleached the water and the ice around it, and it came and went as the camera moved. A texture
     * found to be a layer once stays one (*layer, in its cache entry). */
    static int flat_ok = -1; if (flat_ok < 0) flat_ok = getenv("GT_FXFLATLIGHT") != NULL;
    if (!flat_ok && layer && *layer) return;
    /* the same shine in the Tower's ice wing: only 6 big shapes, too few for the count, and two lamps of 350 (its lanterns have 29) */
    if (!flat_ok && additive && tkey && !strncmp(tkey, "df2c30b59c0d281c", 16)) { if (layer) *layer = 1; return; }
    if (!flat_ok && mean && additive) {
        static struct { const float *key; int now, prev; } lay[24]; static int nlay; static uint32_t lay_frame;
        if (lay_frame != frame_no) {
            lay_frame = frame_no;
            int k = 0;
            for (int i = 0; i < nlay; i++) if (lay[i].now) { lay[k].key = lay[i].key; lay[k].prev = lay[i].now; lay[k++].now = 0; }
            nlay = k;
        }
        int li = 0;
        while (li < nlay && lay[li].key != mean) li++;
        if (li == nlay && ext > 8.0f && nlay < 24) { lay[nlay].key = mean; lay[nlay].now = lay[nlay].prev = 0; nlay++; }
        if (li < nlay) {
            if (ext > 8.0f) lay[li].now++;
            if (lay[li].prev >= 12) {
                if (layer) *layer = 1;
                static uint32_t lf; if (g_fx.log && lf != frame_no && frame_no % 300 == 149) { lf = frame_no; LOG("[fx] f%u: a texture with %d big additive shapes a frame is no lamp\n", frame_no, lay[li].prev); }
                return;
            }
        }
    }
    float c[3], lum = 0;
    for (int k = 0; k < 3; k++) { c[k] = col[k] / n * 2 * (mean ? mean[k] : 0.3f); lum += c[k]; }
    if (lum < 0.02f) return;
    float e = lum * lum * ext * ext, pos[3] = { (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2 };
    if (gt_spell_live()) fx_spell_sprite(pos, c, lum, tkey);
    if (!additive) return;
    if (g_fx.log == 2 && e > 50) LOG("[fx] lamp f%u %s energy %.0f size %.1f verts %u view %.1f %.1f %.1f box %.1f %.1f %.1f\n", frame_no, tkey, e, ext, nv, pos[0], pos[1], pos[2], hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]);   /* GT_FXLOG=2 */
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
 * tw, th = size to divide the coordinates by (1 for normalized ones). base = the texture's mean colour (TexEntry.base; 0 =
 * none: a middle grey), which with the vertices' baked light is the colour a ray brings back from the triangle.
 * anim = the texture is one frame of an animation: with a strong and bright colour it is lava (Gates: BB5C00) or the like and
 * sends light by itself, GT_RTGIEMIT percent of its colour (300; 0 = none). Water is paler or darker (Docks 3E806F), the
 * Swamp's writes no depth and is not here at all. */
static void fx_rt_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, const uint32_t *mask, int tw, int th, uint32_t base, int anim) {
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
    uint32_t emit = 0;
    if (anim && base && g_fx.gi_emit > 0) {
        int r = base >> 16 & 255, g = base >> 8 & 255, b = base & 255, mx = r > g ? r : g, mn = r < g ? r : g;
        if (b > mx) mx = b; if (b < mn) mn = b;
        if (mx >= 150 && (mx - mn) * 10 >= mx * 6) { emit = (uint32_t)(g_fx.gi_emit * 32 + 0.5f); if (emit > 255) emit = 255; }
        if (emit && g_fx.log) {                              /* GT_FXLOG=1: each colour that sends light, once */
            static uint32_t seen[32]; static int ns; int k = 0;
            while (k < ns && seen[k] != (base & 0xF0F0F0)) k++;
            if (k == ns && ns < 32) { seen[ns++] = base & 0xF0F0F0; LOG("[fx] f%u: a surface of colour %06X sends light (%u triangles in this draw, vertex colour %.2f %.2f %.2f)\n", frame_no, base & 0xFFFFFF, ni / 3, v[0].a[3][0], v[0].a[3][1], v[0].a[3][2]); }
        }
    }
    rt_vk_add(M, kf(K_VIEWPORT_OFFSET), kf(K_VIEWPORT_OFFSET + 4), v[0].a[0], sizeof *v, nv, idx, ni, mask ? &c : NULL, v[0].a[3], base ? base & 0xFFFFFF : 0x707070, emit);
}

static float stain_f32(uint32_t a);
/* A world direction -> the view space of the game's vertices (see gore_draw_stains) -> ours, through the camera draw's matrix. */
static void fx_dir(const float d[3], float s[3]) {
    static const float sg[3] = { 1, 1, -1 };
    float R[3], q[3];
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) R[k] = sg[i] * stain_f32(view_cam() + i * 16 + k * 4);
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

static float g_rt_refl;      /* fx_water_surface: the reach of this frame's reflection rays, 0 = none */
/* Trace this frame's rays: 1 = the result is in g_fx.t5. c = the constants of fx_pass. */
static int fx_rt_trace(ZSurface *z, const float *c, const float lp[32][4], const float lc[32][4], int n) {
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
    p.gi_rays = g_fx.gi != 0 ? g_fx.gi_rays : 0; p.gi_reach = g_fx.gi_reach; p.gi_lamps = g_fx.gi_lamps; p.gi_split = g_fx.gi_split;
    p.gi_bounces = g_fx.gi_bounces; p.gi_bsplit = g_fx.gi_bsplit;
    if (g_fx.gi_acc < 1) {          /* with a history: another pixel of every 2 x 2 and other directions each frame */
        static const int px[4] = {0, 1, 1, 0}, py[4] = {0, 1, 0, 1};
        p.gi_px = px[frame_no & 3]; p.gi_py = py[frame_no & 3]; p.gi_seed = frame_no;
        p.gi_shift = (float)fmod(frame_no * 0.6180339887, 1.0);
    }
    for (int i = 0; i < p.nlights; i++) {
        float e = g_fx.lights[i].ext, r = e * 0.3f;
        memcpy(p.lp[i], lp[i], 16); memcpy(p.lc[i], lc[i], 16);
        p.ls[i][0] = r < 0.4f ? 0.4f : r > 3 ? 3 : r;
        p.ls[i][1] = 1 + e * 0.6f;               /* a flame sits in its brazier: the bowl must not block it */
    }
    fx_sun(p.sun); p.sun_reach = g_fx.sun_reach; p.refl_reach = g_rt_refl;
    g_fx.t5 = rt_vk_trace(&p);
    return g_fx.t5 != NULL;
}

/* The bounced light of this frame joins its history (pass 10): the picture for the light pass, or NULL. c = the constants
 * of fx_pass (16-19 are set here and put back). The last frame's place of a point comes from the game's camera, as the fog's
 * world axes do: view = sum of T[i] * (world[i] - eye[i]). A camera that jumped (a point 30 units ahead lands more than 15
 * away), no last frame or a new size: no history in this frame. */
static ID3D11ShaderResourceView *fx_gi_history(ZSurface *z, float *c) {
    if (g_fx.gi == 0 || (!g_fx.t5 && !g_fx.gi_test)) { g_fx.gi_have = 0; return NULL; }
    if (!g_fx.gia[0].tex) { fx_tex(&g_fx.gia[0], g_fx.aw, g_fx.ah, DXGI_FORMAT_R16G16B16A16_FLOAT); fx_tex(&g_fx.gia[1], g_fx.aw, g_fx.ah, DXGI_FORMAT_R16G16B16A16_FLOAT); g_fx.gi_have = 0; }
    float T[3][3], eye[3], *rp = g_fx.gi_rp;
    int hist = g_fx.gi_have && g_fx.gi_acc < 1 && frame_no - g_fx.gi_frame <= 2;
    for (int i = 0; i < 3; i++) { float e[3] = { i == 0, i == 1, i == 2 }; fx_dir(e, T[i]); eye[i] = stain_f32(view_cam() + 0x30 + i * 4); }
    memset(rp, 0, 48);
    for (int i = 0; i < 3 && hist; i++) {
        float l2 = T[i][0] * T[i][0] + T[i][1] * T[i][1] + T[i][2] * T[i][2];
        if (!(l2 > 1e-9f)) { hist = 0; break; }
        for (int r = 0; r < 3; r++) {
            for (int k = 0; k < 3; k++) rp[r * 4 + k] += g_fx.gi_T[i][r] * T[i][k] / l2;
            rp[r * 4 + 3] += g_fx.gi_T[i][r] * (eye[i] - g_fx.gi_eye[i]);
        }
    }
    if (hist) {
        float dx = rp[2] * 30 + rp[3], dy = rp[6] * 30 + rp[7], dz = rp[10] * 30 + rp[11] - 30;
        if (!(dx * dx + dy * dy + dz * dz < 225)) hist = 0;
    }
    memcpy(g_fx.gi_T, T, sizeof T); memcpy(g_fx.gi_eye, eye, sizeof eye);
    float k[4]; memcpy(k, c + 16, 16);
    c[16] = (hist ? g_fx.gi_acc : 1) * (g_fx.view == 20 ? -1 : 1);
    c[17] = c[18] = 0;
    if (g_fx.gi_acc < 1) { static const float px[4] = {0, 1, 1, 0}, py[4] = {0, 1, 0, 1}; c[17] = px[frame_no & 3]; c[18] = py[frame_no & 3]; }      /* as fx_rt_trace */
    c[19] = (float)g_fx.gi_asplit;
    int cur = g_fx.gi_cur ^= 1;
    fx_pass(10, &g_fx.gia[cur], NULL, g_fx.aw, g_fx.ah, g_fx.gia[cur ^ 1].srv, z->srv, NULL, NULL, c);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    memcpy(c + 16, k, 16);
    if (g_fx.log && frame_no % 300 == 149) LOG("[fx] f%u bounced light: history %s, camera moved %.2f\n", frame_no, hist ? "kept" : "none", sqrtf(rp[3] * rp[3] + rp[7] * rp[7] + rp[11] * rp[11]));
    g_fx.gi_have = 1; g_fx.gi_frame = frame_no;
    return g_fx.gia[cur].srv;
}

/* The frame's lights -> the 32 strongest, smoothed, into the constant buffer (and to the ray tracer). */
static void fx_lights_upload(ZSurface *z, const float *c20) {
    struct { float lp[32][4], lc[32][4], ln[4]; } L;
    memset(&L, 0, sizeof L);
    int n = 0;
    if (g_fx.light > 0) {
        fx_spell_lights();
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
    if (fx_rt_trace(z, c20, L.lp, L.lc, g_fx.shadow > 0 ? n : 0)) { L.ln[3] = 1; if (L.ln[1] > 0) L.ln[1] = (float)g_fx.rt_lights; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.lcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &L, sizeof L);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.lcb, 0);
    }
}

/* The grid of the living fog for this frame -> a texture; fv = its corner, 1 / size, strength; fw = seconds, breath, haze, height. */
static void fx_fog_live(float fv[4], float fw[4], double now, float base, float breath) {
    extern int g_level_epoch; FogSim fs; LARGE_INTEGER q0, q1, qf; static double ms; static int src, bur;
    fw[0] = breath; fw[1] = 0.5f; fw[2] = 0.8f; fw[3] = 1.25f;
    fv[2] = 1.0f / FS_N; fv[3] = 1e-4f;                  /* no level: it still breathes, nothing pushes it */
    if (!g_fx.simt) {
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = d.Height = FS_N; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R16G16B16A16_SNORM; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_fx.simt))) { LOG("[fog] no grid texture: the fog stays still\n"); g_fx.live = 0; fv[3] = 0; return; }
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_fx.simt, NULL, &g_fx.sims);
    }
    QueryPerformanceCounter(&q0);
    int ok = fogsim_step(&fs, now, base, g_level_epoch);
    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
    ms += (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart; src += fs.n_src; bur += fs.n_burst;
    if (frame_no % 300 == 149) { if (g_fx.log) LOG("[fog] living: %.2f ms a frame, %.1f things a frame, %d bursts\n", ms / 300, src / 300.0, bur); ms = 0; src = bur = 0; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (!ok || FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.simt, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (int y = 0; y < FS_N; y++) memcpy((char *)m.pData + y * m.RowPitch, fs.px + y * FS_N * 4, FS_N * 8);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.simt, 0);
    fv[0] = fs.x; fv[1] = fs.z; fv[3] = g_fx.live;
}

/* Fog (GT_FOG): the air lights up where torches, crystals and spells are, and lies as mist on the floor the players stand on.
 * Its colour is the scene's own, blurred very wide. Runs at half the size of the light pass. Result in g_fx.t6. */
int hud_players_floor(float *y);
/* 1 = on ice: no fog there, and one limit for all added light (white ice turned pure white). The ice realm (levelI*) and the Tower's
 * ice wing (its pads 900..904 lie around -168, 20); between the wing and the hall it goes over in 14 units and about a second. */
static float fx_ice(void) {
    extern char g_level_file[16]; static float v; static uint32_t at; static char was[16];
    if (at == frame_no) return v;
    at = frame_no;
    float want = 0;
    if (!_strnicmp(g_level_file, "levelI", 6)) want = 1;
    else if (!_stricmp(g_level_file, "levelL1")) {
        float x = 0, z = 0; int n = 0;
        for (int i = 0; i < 4; i++) { uint32_t p = 0xBB4F60u + i * 0x6140u; if (RD32(p + 0xE8)) { x += stain_f32(p + 0x44); z += stain_f32(p + 0x4C); n++; } }
        if (n) {
            x /= n; z /= n;
            float dx = fmaxf(x + 72, 0), dz = fmaxf(fmaxf(-30 - z, z - 70), 0); want = 1 - sqrtf(dx * dx + dz * dz) / 14;
            if (!(want > 0)) want = 0;
        }
    }
    if (strcmp(was, g_level_file)) { snprintf(was, sizeof was, "%s", g_level_file); v = want; }
    else v += fabsf(want - v) < 0.004f ? want - v : (want - v) * 0.05f;
    return v;
}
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

    struct { float wx[4], wy[4], wz[4], fd[4], fs[4], ft[4], bu[4], bv[4], fv[4], fw[4]; } G;
    memset(&G, 0, sizeof G);
    float *row[3] = { G.wx, G.wy, G.wz };
    for (int i = 0; i < 3; i++) {
        float e[3] = { i == 0, i == 1, i == 2 };
        fx_dir(e, T[i]);
        float l2 = T[i][0] * T[i][0] + T[i][1] * T[i][1] + T[i][2] * T[i][2];
        for (int k = 0; k < 3; k++) row[i][k] = l2 > 1e-9f ? T[i][k] / l2 : 0;
        row[i][3] = stain_f32(view_cam() + 0x30 + i * 4);
        if (g_fx.log && frame_no % 300 == 149) LOG("[fog] axis %d view %.3f %.3f %.3f length %.3f eye %.1f\n", i, T[i][0], T[i][1], T[i][2], sqrtf(l2), row[i][3]);
    }
    int floor = hud_players_floor(&y);
    if (floor) g_fx.base = fabsf(y - g_fx.base) > 25 ? y : g_fx.base + (y - g_fx.base) * 0.03f;     /* stairs: the mist follows slowly */
    if (g_fx.log && frame_no % 300 == 149) LOG("[fog] floor %d at %.2f, mist from %.2f\n", floor, y, g_fx.base);
    float k = g_fx.fog >= 2 ? 1.6f : 0.9f, air = 1 - fx_ice();
    static double was; static float breath;
    double now = sched_now_100ns() / 1e7; float dt = now > was && now - was < 0.1 ? (float)(now - was) : 0.0167f;
    was = now;
    if (g_fx.live > 0) { g_fx.fog_t += dt * 0.5f; breath += dt; if (breath > 4000) breath = 0; } else g_fx.fog_t += 0.0022f;
    G.fw[3] = 1;
    if (g_fx.live > 0) fx_fog_live(G.fv, G.fw, now, g_fx.base, breath);
    G.fd[0] = 0.0022f * k * g_fx.haze * air; G.fd[1] = floor ? 0.095f * k * g_fx.mist * air * (g_fx.live > 0 ? 2.6f : 1) : 0; G.fd[2] = g_fx.base; G.fd[3] = 1.8f + 0.5f * k;
    float sun[4];
    fx_sun(sun);
    memcpy(G.fs, sun, 12); G.fs[3] = sun[3] > 0 ? 0.011f * k * g_fx.beams * air : 0;
    G.ft[0] = g_fx.fog_t; G.ft[1] = 130; G.ft[2] = 0.35f; G.ft[3] = 1.15f;
    float n[3] = { 0, 0, 0 };                                /* beams: two world axes across the sun's direction */
    for (int i = 0; i < 3; i++) n[i] = row[i][0] * sun[0] + row[i][1] * sun[1] + row[i][2] * sun[2];
    float u[3] = { n[1], -n[0], 0 }, ul = sqrtf(u[0] * u[0] + u[1] * u[1]);
    if (ul > 1e-4f) {
        for (int i = 0; i < 3; i++) G.bu[i] = u[i] / ul;
        G.bv[0] = n[1] * G.bu[2] - n[2] * G.bu[1]; G.bv[1] = n[2] * G.bu[0] - n[0] * G.bu[2]; G.bv[2] = n[0] * G.bu[1] - n[1] * G.bu[0];
    } else { G.bu[0] = 1; G.bv[2] = 1; }
    { extern int g_rs_gen; static int gen = -1; static float soft; if (gen != g_rs_gen) { gen = g_rs_gen; const char *e = getenv("GT_FOGSOFT"); soft = e ? (float)atof(e) / 100 : 0.4f; } G.bu[3] = soft; }   /* percent; 0: no limit, as before */
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.fcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &G, sizeof G);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.fcb, 0);
    }
    memcpy(c, c20, sizeof c);
    c[15] = (float)s->hw / w;
    fx_pass(7, &g_fx.a0, NULL, w, h, NULL, z->srv, g_fx.f0.srv, g_fx.live > 0 ? g_fx.sims : NULL, c);
    fx_pass(1, &g_fx.a1, NULL, w, h, g_fx.a0.srv, z->srv, NULL, NULL, c);
    g_fx.t6 = g_fx.a1.srv;
}

/* Reflections on water (GT_REFLECT=1, with Enhanced or Ray traced lighting). The game draws water as big level
 * triangles that lie flat, are blended (source alpha, 1 - source alpha) and write no depth; their texture is one of some
 * 30 frames of an animation, so a list of textures cannot name it. Other water (the ice realm's) is drawn solid, also
 * with an animation. fx_wat_draw keeps the blended triangles without depth write and those with an animated texture
 * (tex_anim_note), fx_water takes of them the flat ones with an edge of GT_REFLECTTRI world units (10) or more (smoke, shadows and
 * blood stains are smaller). The materials list (pbr_mat_find) can give a texture a "reflect" value of its own: more
 * than 0 = always, 0 = never. fx_water draws them at the size of the light pass into wt.s (normal * the
 * value, view depth; not where the scene is nearer), and pass 8 follows the mirrored view ray through the depth picture
 * and takes the scene's colour where it goes in, plus the glints of the lights on the ripples (wt.r: colour * share + glints, share). The last pass mixes that into the scene.
 * GT_REFLECTAMT percent (100), GT_REFLECTRIPPLE percent (100), GT_REFLECTREACH world units (70), GT_REFLECTLOG=1.
 * With Ray traced lighting (GT_REFLECTRT=0: not, 2: right half only; GT_FXVIEW=17: who answered) the depth picture is not alone: where the mirrored ray leaves the picture
 * or goes behind something, a traced ray (rt_vk.c; the scene there has shapes, no colours) says what is there. Nothing: the
 * water stays as it is. A surface the picture shows after all: its colour. A surface outside the picture or hidden in it:
 * the colour of the triangle the ray hit (its texture's mean colour * its baked vertex light; GT_FXVIEW=18 shows it)
 * at GT_REFLECTDARK percent (80) of the mirror's share. fx_water_surface runs before the rays (wt.s
 * and the mirrored rays, pass 9), fx_water after them (pass 8). */
static struct {
    int on, log, failed, rt, rays, surf, need_anim; const char **tk; float amt, ripple, reach, t, tri2, dark;
    float (*q)[4]; int nq, capq; uint32_t *tri; float *str; int nt, capt; int have; float M[16], vp[4], zs[4];
    ID3D11Buffer *vb; int vbcap; ID3D11PixelShader *ps; ID3D11Texture2D *ztex; ID3D11DepthStencilView *dsv; int zw, zh;
    FxTex s, r; int drawn;
} g_wt;

static void fx_wat_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, const VSConst *vc, float refl, int anim, const void *tid, const char *tkey, int looping) {
    if (!g_wt.on || !g_fx.lit || g_fx.applied || topo != KTOPO_TRIS || !idx || ni < 3) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || !cur_zs || !(KREG(K_DEPTH_TEST_EN) & 1)) return;
    if (refl < 0 && (KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1) return;                   /* additive: light, not a surface */
    if (refl < 0 && !(g_wt.need_anim ? looping : anim) && (!(KREG(K_BLEND_EN) & 1) || KREG(K_BLEND_SFACTOR) != 0x302 || KREG(K_BLEND_DFACTOR) != 0x303 || (KREG(K_DEPTH_MASK) & 1))) return;
    /* GITHUB #14: Ghost Town's fur rug and a wooden gate lie flat and big like water and were taken for it. Water's
     * texture is always a looping animation: each of its pictures is shown for a frame or two and comes back when
     * the loop wraps. tex_anim_note cannot tell: textures made one by one as a level scrolls into view look like an
     * animation to it, and an animation loaded with the level in one frame (the ice realm's water) does not; two
     * frames of the ice loop were never marked, so the ice water lost its reflection 4 frames in every 28 (flicker).
     * By use instead: looping = never shown more than 8 frames in a row, and shown in 3 or more separate runs.
     * GT_REFLECTANIM=0: the shape alone, as before. */
    if (refl < 0 && !looping && g_wt.need_anim) return;
    if (g_wt.log && tid) {   /* GT_REFLECTLOG: each texture whose draws are taken as water candidates, once */
        static const void *seen[256]; static int ns;
        int k = 0; while (k < ns && seen[k] != tid) k++;
        if (k == ns && ns < 256) { seen[ns++] = tid; LOG("[fx] water draw %s anim %d refl %.2f loop %d frame %u\n", tkey, anim, refl, looping, frame_no); }
    }
    const float *M = vc->M;
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] < 1e-12f) return;
    if (!g_wt.have) { memcpy(g_wt.M, M, sizeof g_wt.M); memcpy(g_wt.vp, vc->vp, 16); memcpy(g_wt.zs, vc->zs, 16); g_wt.have = 1; }
    else if (memcmp(g_wt.M, M, sizeof g_wt.M)) return;
    if (g_wt.nq + (int)nv > g_wt.capq) { g_wt.capq = (g_wt.nq + (int)nv) * 2 + 1024; g_wt.q = realloc(g_wt.q, (size_t)g_wt.capq * sizeof *g_wt.q); }
    if (g_wt.nt + (int)(ni / 3) > g_wt.capt) {
        g_wt.capt = (g_wt.nt + (int)(ni / 3)) * 2 + 1024;
        g_wt.tri = realloc(g_wt.tri, (size_t)g_wt.capt * 12); g_wt.str = realloc(g_wt.str, (size_t)g_wt.capt * 4);
        g_wt.tk = realloc(g_wt.tk, (size_t)g_wt.capt * sizeof *g_wt.tk);
    }
    for (uint32_t i = 0; i < nv; i++) memcpy(g_wt.q[g_wt.nq + i], v[i].a[0], 16);
    for (uint32_t i = 0; i + 2 < ni; i += 3) {
        if (idx[i] >= nv || idx[i + 1] >= nv || idx[i + 2] >= nv) continue;
        g_wt.str[g_wt.nt] = refl; g_wt.tk[g_wt.nt] = tkey ? tkey : "?";
        uint32_t *t = &g_wt.tri[g_wt.nt++ * 3];
        t[0] = g_wt.nq + idx[i]; t[1] = g_wt.nq + idx[i + 1]; t[2] = g_wt.nq + idx[i + 2];
    }
    g_wt.nq += (int)nv;
}

static const char *wt_ps_src =
    "#ifdef MS\n"
    "Texture2DMS<float, MS> dz : register(t1);\n"
    "float D(int2 p) { return dz.Load(p, 0); }\n"
    "#else\n"
    "Texture2D<float> dz : register(t1);\n"
    "float D(int2 p) { return dz.Load(int3(p, 0)); }\n"
    "#endif\n"
    "cbuffer F : register(b0) { float4 cam; float4 zp; float4 sz; float4 par; float4 dir; };\n"
    "float4 main(float4 pos:SV_Position, float4 n:NORMAL, float w:DEPTH) : SV_Target {\n"
    "  float d = D(clamp(int2(pos.xy * par.w), int2(0, 0), int2(sz.zw) - 1));\n"
    /* GITHUB #14: the slack was 0.02 * w + 0.15: over a unit of depth at the camera's distance. A floe of the ice realm
     * (Docks) lies 0.97 above the water, about 1.3 along the view ray: as it bobbed it fell in and out of the slack, and
     * the water's mirror showed on the ice under the player and went again (worse with the camera zoomed out). The slack
     * now follows how much the water's own depth changes from one pixel to the next. */
    "  if (d < 0.99999 && w > zp.y / (d - zp.x) + 2 * fwidth(w) + 0.003 * w + 0.03) discard;\n"      /* something stands in front of the water */
    "  return float4(normalize(n.xyz) * n.w, w); }\n";

/* The water of this frame into wt.s, and its mirrored rays to the ray tracer. c: the constants of the effect passes. */
static void fx_water_surface(ZSurface *z, const float *c20) {
    int nt = g_wt.nt;
    g_wt.drawn = g_wt.surf = g_wt.rays = 0; g_rt_refl = 0;
    if (!g_wt.on || !nt || !g_fx.lit || !g_fx.have_cam || g_wt.failed || !fx_sm_init()) return;
    if (!g_wt.ps) {
        char ms[24] = "", src[2048];
        if (g_msaa > 1) snprintf(ms, sizeof ms, "#define MS %d\n", g_msaa);
        snprintf(src, sizeof src, "%s%s", ms, wt_ps_src);
        ID3DBlob *pb = compile(src, "ps_4_0");
        if (!pb || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_wt.ps))) {
            LOG("[fx] reflections: shader failed, off\n"); g_wt.failed = 1; return;
        }
        ID3D10Blob_Release(pb);
    }
    int need = nt * 3 * 32;
    if (need > g_wt.vbcap) {
        if (g_wt.vb) ID3D11Buffer_Release(g_wt.vb);
        g_wt.vbcap = need * 2; g_wt.vb = make_buffer((UINT)g_wt.vbcap, D3D11_BIND_VERTEX_BUFFER);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (!g_wt.vb || FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_wt.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    const float *M = g_wt.M; float ox = g_fx.vpo[0] - g_fx.cam[2], oy = g_fx.vpo[1] - g_fx.cam[3];
    float *o = (float *)m.pData, mn[3] = {0, 0, 0}, up[3], ey[3] = {0, 1, 0};
    fx_dir(ey, up);
    { float l = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]); if (l > 1e-9f) { up[0] /= l; up[1] /= l; up[2] /= l; } }
    int kept = 0;
    for (int t = 0; t < nt; t++) {
        float P[3][3];
        for (int k = 0; k < 3; k++) {
            const float *q = g_wt.q[g_wt.tri[t * 3 + k]];
            float w = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15] * q[3];
            P[k][0] = (M[0] * q[0] + M[1] * q[1] + M[2] * q[2] + M[3] * q[3] + ox * w) / g_fx.cam[0];
            P[k][1] = (M[4] * q[0] + M[5] * q[1] + M[6] * q[2] + M[7] * q[3] + oy * w) / g_fx.cam[1];
            P[k][2] = w;
        }
        float u[3] = { P[1][0] - P[0][0], P[1][1] - P[0][1], P[1][2] - P[0][2] }, e[3] = { P[2][0] - P[0][0], P[2][1] - P[0][1], P[2][2] - P[0][2] };
        float n[3] = { u[1] * e[2] - u[2] * e[1], u[2] * e[0] - u[0] * e[2], u[0] * e[1] - u[1] * e[0] };
        if (n[0] * P[0][0] + n[1] * P[0][1] + n[2] * P[0][2] > 0) { n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2]; }
        float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), st = g_wt.str[t];
        if (l < 1e-12f) continue;
        for (int k = 0; k < 3; k++) n[k] /= l;
        if (st < 0) {                                        /* not in the list: water by its shape */
            float f[3] = { P[2][0] - P[1][0], P[2][1] - P[1][1], P[2][2] - P[1][2] };
            float e0 = u[0] * u[0] + u[1] * u[1] + u[2] * u[2], e1 = e[0] * e[0] + e[1] * e[1] + e[2] * e[2], e2 = f[0] * f[0] + f[1] * f[1] + f[2] * f[2];
            if (e1 > e0) e0 = e1; if (e2 > e0) e0 = e2;
            if (e0 < g_wt.tri2 || fabsf(n[0] * up[0] + n[1] * up[1] + n[2] * up[2]) < 0.97f) continue;
            st = -st;                                        /* -1 = full; a weaker one for lava (see the call of fx_wat_draw) */
        }
        kept++;
        if (g_wt.log && (frame_no % 60 == 0 || g_wt.log == 2)) {   /* GT_REFLECTLOG: which textures give the kept water, every 60 frames */
            static const char *lk[32]; static int lc[32], ln; static uint32_t lf;
            if (lf != frame_no) { lf = frame_no; ln = 0; }
            int k = 0; while (k < ln && lk[k] != g_wt.tk[t]) k++;
            if (k == ln && ln < 32) { lk[ln] = g_wt.tk[t]; lc[ln++] = 0; }
            if (k < 32) lc[k]++;
            if (k < ln && lc[k] == 1) LOG("[fx] water kept f%u %s\n", frame_no, g_wt.tk[t]);
        }
        for (int k = 0; k < 3; k++) mn[k] += n[k];
        for (int k = 0; k < 3; k++, o += 8) { memcpy(o, g_wt.q[g_wt.tri[t * 3 + k]], 16); o[4] = n[0]; o[5] = n[1]; o[6] = n[2]; o[7] = st; }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_wt.vb, 0);
    if (g_wt.log && (frame_no % 300 == 150 || g_wt.log == 2)) LOG("[fx] reflections: %d of %d blended triangles are water, mean normal (view) %.2f %.2f %.2f, up %.2f %.2f %.2f\n", kept, nt, kept ? mn[0] / kept : 0, kept ? mn[1] / kept : 0, kept ? mn[2] / kept : 0, up[0], up[1], up[2]);
    if (!kept) return;
    nt = kept;
    if (g_wt.zw != g_fx.aw || g_wt.zh != g_fx.ah) {
        if (g_wt.ztex) { ID3D11DepthStencilView_Release(g_wt.dsv); ID3D11Texture2D_Release(g_wt.ztex); }
        g_wt.zw = g_fx.aw; g_wt.zh = g_fx.ah;
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = g_wt.zw; d.Height = g_wt.zh; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_D32_FLOAT; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_wt.ztex);
        ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)g_wt.ztex, NULL, &g_wt.dsv);
        fx_tex(&g_wt.s, g_wt.zw, g_wt.zh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        fx_tex(&g_wt.r, g_wt.zw, g_wt.zh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    float vc[24], c[20]; memcpy(vc, g_wt.M, 64); memcpy(vc + 16, g_wt.vp, 16); memcpy(vc + 20, g_wt.zs, 16); memcpy(c, c20, sizeof c);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_sm.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, vc, 96); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_sm.cb, 0); }
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, c, 80); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.cb, 0); }
    static const float zero[4] = {0, 0, 0, 0};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, g_wt.s.rtv, zero);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, g_wt.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g_wt.s.rtv, g_wt.dsv);
    D3D11_VIEWPORT vp = {0, 0, (float)g_wt.zw, (float)g_wt.zh, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    UINT stride = 32, off = 0;
    ID3D11DeviceContext_IASetInputLayout(ctx, g_sm.il);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &g_wt.vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(ctx, g_sm.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &g_sm.cb);
    ID3D11DeviceContext_PSSetShader(ctx, g_wt.ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_fx.cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &z->srv);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, g_sm.ds, 0);
    ID3D11DeviceContext_RSSetState(ctx, g_sm.rs);
    ID3D11DeviceContext_Draw(ctx, (UINT)nt * 3, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);                      /* as the passes need it */
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &vs_cb);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    if (!g_fx.fog) {                                                       /* the world's axes for the ripples (fx_fog fills them too) */
        struct { float wx[4], wy[4], wz[4], rest[20]; } G; memset(&G, 0, sizeof G);
        float *row[3] = { G.wx, G.wy, G.wz };
        for (int i = 0; i < 3; i++) {
            float e[3] = { i == 0, i == 1, i == 2 }, T[3];
            fx_dir(e, T);
            float l2 = T[0] * T[0] + T[1] * T[1] + T[2] * T[2];
            for (int k = 0; k < 3; k++) row[i][k] = l2 > 1e-9f ? T[k] / l2 : 0;
            row[i][3] = stain_f32(view_cam() + 0x30 + i * 4);
        }
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fx.fcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, &G, sizeof G); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fx.fcb, 0); }
    }
    g_wt.t += 1.0f / 60;
    g_wt.surf = 1;
    ID3D11RenderTargetView *rays = g_fx.rt && g_wt.rt ? rt_vk_water(g_wt.zw, g_wt.zh) : NULL;
    if (!rays) return;
    c[16] = g_wt.t; c[17] = 0.06f * g_wt.ripple; c[18] = g_wt.reach; c[19] = g_wt.amt;
    fx_pass(9, NULL, rays, g_wt.zw, g_wt.zh, NULL, z->srv, g_wt.s.srv, NULL, c);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    g_wt.rays = 1; g_rt_refl = g_wt.reach;
}

/* Returns the reflections' view, or NULL (no water in this frame). After fx_water_surface and the rays. */
static ID3D11ShaderResourceView *fx_water(ZSurface *z, ID3D11ShaderResourceView *color, const float *c20) {
    if (!g_wt.surf) return NULL;
    float c[20]; memcpy(c, c20, sizeof c);
    int rays = g_wt.rays && g_fx.t5;                                       /* t5: the rays' result of this frame */
    c[12] = rays ? g_wt.dark : 0; c[13] = rays ? (float)g_wt.rt : 0;
    c[16] = g_wt.t; c[17] = 0.06f * g_wt.ripple; c[18] = g_wt.reach; c[19] = g_fx.view == 16 ? -1 : g_fx.view == 17 ? -2 : g_fx.view == 18 ? -3 : g_wt.amt;
    fx_pass(8, &g_wt.r, NULL, g_wt.zw, g_wt.zh, color, z->srv, g_wt.s.srv, rays ? rt_vk_water_srv() : NULL, c);
    if (g_wt.log && frame_no % 300 == 150) LOG("[fx] reflections: traced rays %s\n", rays ? "on" : "off");
    g_wt.drawn = 1;
    return g_wt.r.srv;
}

/* Run the effects on the scene in s (depth in z). Leaves the pipeline state for the next draw to set again. */
static void fx_apply(Surface *s, ZSurface *z) {
    rig_drain();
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
        for (int i = 0; i < 2; i++) if (g_fx.gia[i].tex) {                   /* fx_gi_history makes them new */
            ID3D11Texture2D_Release(g_fx.gia[i].tex); ID3D11RenderTargetView_Release(g_fx.gia[i].rtv); ID3D11ShaderResourceView_Release(g_fx.gia[i].srv);
            memset(&g_fx.gia[i], 0, sizeof g_fx.gia[i]);
        }
        fx_tex(&g_fx.sp, g_fx.aw, g_fx.ah, DXGI_FORMAT_R16G16B16A16_FLOAT);
        fx_tex(&g_fx.sp1, g_fx.aw, g_fx.ah, DXGI_FORMAT_R16G16B16A16_FLOAT);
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
    fx_water_surface(z, c);                                                /* before the rays: they follow the water's mirrored ones */
    fx_lights_upload(z, c);
    if (g_fx.fog) fx_fog(s, z, color, c);
    g_fx.t10 = NULL;
    if (!g_fx.lit) { c[12] = c[13] = c[16] = 0; g_fx.pbn = g_fx.spn = 0; goto compose; }
    fx_pass(0, &g_fx.ao0, NULL, g_fx.aw, g_fx.ah, NULL, z->srv, NULL, NULL, c);
    fx_pass(1, &g_fx.ao1, NULL, g_fx.aw, g_fx.ah, g_fx.ao0.srv, z->srv, NULL, NULL, c);
    int qw = s->hw / 4, qh = s->hh / 4;
    c[10] = (float)s->hw; c[11] = (float)s->hh;
    fx_pass(2, &g_fx.b0, NULL, qw, qh, color, NULL, NULL, NULL, c);
    c[16] = 1.0f / qw; c[17] = 0;
    fx_pass(3, &g_fx.b1, NULL, qw, qh, g_fx.b0.srv, NULL, NULL, NULL, c);
    c[16] = 0; c[17] = 1.0f / qh;
    fx_pass(3, &g_fx.b0, NULL, qw, qh, g_fx.b1.srv, NULL, NULL, NULL, c);
    if (g_fx.mat_ms) ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource *)g_fx.mat, 0, (ID3D11Resource *)g_fx.mat_ms, 0, (DXGI_FORMAT)g_fx.mat_fmt);
    g_fx.pbn = g_fx.pbr && g_fx.mat_srv && g_fx.mat_fmt == DXGI_FORMAT_R8G8B8A8_UNORM && g_fx.spec > 0;
    c[16] = g_fx.mat_srv && g_fx.bump != 0 ? g_fx.bump * 0.9f : 0; c[17] = g_fx.mat_srv ? (g_fx.pbn ? -g_fx.spec : g_fx.spec) : 0;
    { float k16 = c[16], k17 = c[17]; g_fx.t10 = fx_water(z, color, c); c[16] = k16; c[17] = k17; }
    g_fx.t9 = fx_smooth(z, c);
    g_fx.spn = g_fx.pbn || (g_fx.smooth && g_fx.mat_srv);
    g_fx.rt2 = g_fx.spn ? g_fx.sp.rtv : NULL;
    ID3D11ShaderResourceView *gih = fx_gi_history(z, c);
    c[19] = g_fx.smooth ? g_fx.form : 0; c[14] = gih ? g_fx.gi : 0;
    static float rim = -9; static int rim_gen; extern int g_rs_gen; if (rim < -8 || rim_gen != g_rs_gen) { rim_gen = g_rs_gen; const char *e = getenv("GT_RIM"); rim = e ? (float)atof(e) / 100 : 1.0f; }   /* GT_RIM percent: the moon light on the edges of characters */
    float k23 = g_fx.gi_rp[3]; g_fx.gi_rp[3] = g_fx.smooth ? rim * 3.0f : 0;   /* ra.w: only pass 10 reads ra as a matrix row */
    fx_pass(5, &g_fx.lt, NULL, g_fx.aw, g_fx.ah, g_fx.pbn ? color : NULL, z->srv, g_fx.mat_srv, gih, c);
    g_fx.gi_rp[3] = k23;
    g_fx.rt2 = NULL; g_fx.t9 = NULL; c[19] = g_fx.gain; c[14] = 0.62f;
    c[16] = g_fx.light; c[17] = 0;
    fx_pass(1, &g_fx.lt1, NULL, g_fx.aw, g_fx.ah, g_fx.lt.srv, z->srv, NULL, NULL, c);
    if (g_fx.spn) fx_pass(1, &g_fx.sp1, NULL, g_fx.aw, g_fx.ah, g_fx.sp.srv, z->srv, NULL, NULL, c);   /* the bump makes single-pixel glints */
compose:
    c[19] = g_fx.t6 ? (float)s->hw / (g_fx.aw / 2) : 0; c[17] = fx_ice();
    g_fx.t4 = g_fx.view >= 10 ? g_fx.lt.srv : g_fx.lt1.srv; g_fx.t8 = g_fx.spn ? g_fx.sp1.srv : NULL;   /* 10, 11: not blurred */
    g_fx.t9 = g_fx.lit && g_fx.mat_w == s->hw && g_fx.mat_h == s->hh ? g_fx.mat_srv : NULL;      /* where lava glows */
    fx_pass(4, NULL, s->rtv, s->hw, s->hh, color, z->srv, g_fx.ao1.srv, g_fx.b0.srv, c);
    g_fx.t9 = NULL;
    g_fx.traced = g_fx.t5 != NULL;
    static int kon, kgen = -1;
    if (kgen != g_rs_gen) { kgen = g_rs_gen; const char *e = getenv("GT_FG"), *f = getenv("GT_IPWARP"); kon = e && atoi(e) == 3 && !(f && *f == '0'); }   /* GT_IPWARP=0: the light as it is (test) */
    g_fxk.have = 0;
    if ((g_fx.lit || g_fx.t6) && kon) {   /* the light, and the fog: both stay the real frame's in ours */
        if (g_fxk.w != g_fx.aw || g_fxk.h != g_fx.ah) { g_fxk.w = g_fx.aw; g_fxk.h = g_fx.ah; fx_tex(&g_fxk.z, g_fx.aw, g_fx.ah, DXGI_FORMAT_R32_FLOAT); fx_tex(&g_fxk.o, g_fx.aw, g_fx.ah, DXGI_FORMAT_R16G16_FLOAT); }
        ID3D11ShaderResourceView *k8 = g_fx.t8; g_fx.t8 = NULL;
        fx_pass(11, &g_fxk.z, NULL, g_fx.aw, g_fx.ah, NULL, z->srv, NULL, NULL, c);
        g_fx.t8 = k8; g_fxk.have = 1;
    }
    if ((g_fx.late_fog = g_fx.t6 != NULL)) ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &g_fx.t6);
    g_fx.t4 = g_fx.t5 = g_fx.t6 = NULL; g_fx.t8 = NULL; g_fx.t10 = NULL;
    s->dirty = 1;
}

/* Our own in-between frame (ip_draw_frame): only the last pass, with the occlusion, light, bloom and fog this frame made a moment
 * ago (they are soft and at most half a frame off). The whole fx_apply again would double the effects' cost. */
static void fx_compose_again(Surface *s, ZSurface *z) {
    if (!s || !z || !z->srv || !g_fx.have_cam || !g_fx.ready || g_fx.w != s->hw || g_fx.h != s->hh || !g_fx.col.tex) return;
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
    static int redo = -1;
    if (redo < 0) { const char *e = getenv("GT_IPFXREDO"); redo = e ? atoi(e) : 2; }   /* 2: occlusion again (its edges show most; 0.91% off the true frame vs 1.35% without, +30 W), 1 occlusion and light, 3 light only, 0 none */
    /* Not with ray traced lighting: its occlusion and light passes read the rays' result, which exists for the real
     * frame only. Running them again without it gave occlusion 0: every picture of ours came out nearly black, the
     * real frames between them right (the "flicker" of Recomp frame generation with Ray traced lighting). Ours then
     * take the real frame's occlusion and light as they are. */
    if (g_fx.lit && redo && !g_fx.traced) {   /* as fx_apply, without fog and bloom */
        if (redo != 3) {
            fx_pass(0, &g_fx.ao0, NULL, g_fx.aw, g_fx.ah, NULL, z->srv, NULL, NULL, c);
            fx_pass(1, &g_fx.ao1, NULL, g_fx.aw, g_fx.ah, g_fx.ao0.srv, z->srv, NULL, NULL, c);
        }
        if (redo != 2) {
        if (g_fx.mat_ms) ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource *)g_fx.mat, 0, (ID3D11Resource *)g_fx.mat_ms, 0, (DXGI_FORMAT)g_fx.mat_fmt);
        c[16] = g_fx.mat_srv && g_fx.bump != 0 ? g_fx.bump * 0.9f : 0; c[17] = g_fx.mat_srv ? (g_fx.pbn ? -g_fx.spec : g_fx.spec) : 0;
        g_fx.rt2 = g_fx.pbn && !g_fx.smooth ? g_fx.sp.rtv : NULL;      /* with smooth shading sp stays the real frame's (its normals are that frame's) */
        c[19] = 0; c[14] = 0;
        fx_pass(5, &g_fx.lt, NULL, g_fx.aw, g_fx.ah, g_fx.pbn ? color : NULL, z->srv, g_fx.mat_srv, NULL, c);
        g_fx.rt2 = NULL; c[19] = g_fx.gain; c[14] = 0.62f;
        c[16] = g_fx.light; c[17] = 0;
        fx_pass(1, &g_fx.lt1, NULL, g_fx.aw, g_fx.ah, g_fx.lt.srv, z->srv, NULL, NULL, c);
        if (g_fx.pbn && !g_fx.smooth) fx_pass(1, &g_fx.sp1, NULL, g_fx.aw, g_fx.ah, g_fx.sp.srv, z->srv, NULL, NULL, c);
        }
    }
    if (g_fxk.have && g_fxk.w == g_fx.aw && g_fxk.h == g_fx.ah) {
        c[16] = !g_fxk.old;
        fx_pass(12, &g_fxk.o, NULL, g_fx.aw, g_fx.ah, g_fxk.z.srv, z->srv, NULL, NULL, c);
        g_fxk.use = g_fxk.o.srv; g_fxk.usez = g_fxk.z.srv;
    }
    if (g_fx.lit) { c[16] = g_fx.light; c[17] = 0; } else c[12] = c[13] = c[16] = 0;
    ID3D11ShaderResourceView *t6 = g_fx.fog ? g_fx.a1.srv : NULL;
    g_fx.t6 = t6;
    c[19] = t6 ? (float)s->hw / (g_fx.aw / 2) : 0; c[17] = fx_ice();
    g_fx.t4 = g_fx.lt1.srv; g_fx.t8 = g_fx.lit && g_fx.spn ? g_fx.sp1.srv : NULL;
    g_fx.t10 = g_fx.lit && g_wt.on && g_wt.drawn ? g_wt.r.srv : NULL;      /* the real frame's reflections */
    g_fx.t9 = g_fx.lit && g_fx.mat_w == s->hw && g_fx.mat_h == s->hh ? g_fx.mat_srv : NULL;      /* where lava glows */
    fx_pass(4, NULL, s->rtv, s->hw, s->hh, color, z->srv, g_fx.ao1.srv, g_fx.b0.srv, c);
    g_fxk.use = g_fxk.usez = NULL;
    g_fx.t9 = NULL;
    if (t6) ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &t6);
    g_fx.t4 = g_fx.t5 = g_fx.t6 = NULL; g_fx.t8 = NULL; g_fx.t10 = NULL;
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
 * alpha-blended. A pool stays until the level changes (Gore promises pools that stay; user 2026-12-14: "blood isn't
 * showing up on the floor as much anymore": they faded after 20 s); past STAIN_MAX the oldest is replaced.
 * Drops fly out of a hit or a kill on a closed-form arc, land at the enemy's floor height and leave a small spot there,
 * which fades after SPOT_LIFE. Spots have their own list, so they never push out a pool. Everything ages on the gore
 * clock, which stands still while the game is paused. All of this only reads the game's memory.
 * A mark is not flat: the level's own triangles under it are taken once from the frame's draws (gore_cap_draw), cut to the
 * mark's square and kept (gore_fit), so it follows slopes and runs down steps. Drops land on the same triangles. */
#define STAIN_MAX 128
static int geom_push(const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, float gain, UINT *first, INT *at);
static float stain_f32(uint32_t a) { uint32_t w = RD32(a); float f; memcpy(&f, &w, 4); return f; }
#define DROP_MAX 160
#define SPOT_MAX 224
#define SPOT_LIFE 45.0
#define GORE_G 34.0f        /* fall of a drop, units / s^2 (a troll is about 6 units tall) */
#define GORE_DRY 18.0f      /* seconds until blood is dry */
typedef struct { float p[3], size, seed, dx, dz, len; int fluid; double t0, next; int tries, n; float cover; } GoreMark;   /* dx, dz, len: a spot's direction and stretch */
static GoreMark g_stain[STAIN_MAX], g_spot[SPOT_MAX];
static int g_stain_n, g_stain_next, g_spot_n, g_spot_next;
#define FIT_P 128           /* triangles kept for a pool and for a spot */
#define FIT_S 12
static float g_fit_p[STAIN_MAX][FIT_P][10], g_fit_s[SPOT_MAX][FIT_S][10];   /* 3 corners, then the top of a step's front (-1e9: a floor) */
static struct { float p[3], v[3], floor, size, seed; int fluid, fresh, gone; double t0, land; } g_drop[DROP_MAX];   /* land 0: free */
static int g_drop_next, g_drop_live;
static double g_gore_t;   /* the gore clock, seconds */
void gpu_gore_stain(float x, float y, float z, float size, int fluid);
static uint32_t g_gore_rnd = 0x9E3779B9u;   /* ours alone: the game's random numbers stay as they are */
/* fresh and dry colour: 0 blood, 1 green (insects, plague, acid), 2 old dark blood (undead) */
static const float gore_col[3][2][3] = {
    { {0.36f, 0.012f, 0.016f}, {0.13f, 0.012f, 0.012f} },
    { {0.20f, 0.34f, 0.03f},   {0.09f, 0.12f, 0.03f} },
    { {0.19f, 0.018f, 0.022f}, {0.08f, 0.018f, 0.016f} } };
static int gore_any(void) { return g_stain_n || g_spot_n || g_drop_live; }
static float gore_rnd(void) { uint32_t x = g_gore_rnd; x ^= x << 13; x ^= x >> 17; x ^= x << 5; g_gore_rnd = x; return (float)(x >> 8) / 16777216.0f; }
static struct { float M[16], vp[4], zs[4]; Surface *rt; ZSurface *zs_s; int persp, done, best_nv, at, no_early; uint32_t nv2d; uint32_t frame; } g_st;
static ID3D11PixelShader *stain_ps; static ID3D11BlendState *stain_bs; static ID3D11DepthStencilState *stain_ds;
static ID3D11RasterizerState *stain_rs; static int stain_failed;

/* a new level: the old level's pools are gone (checked when one is added and when they are drawn: one epoch for both) */
static void stain_epoch_check(void) {
    extern int g_level_epoch; static int epoch = -1;
    if (epoch != g_level_epoch) {
        g_stain_n = g_stain_next = g_spot_n = g_spot_next = g_drop_live = 0; memset(g_drop, 0, sizeof g_drop);
        epoch = g_level_epoch;
    }
}
/* ---- the floor under the marks ---- */
#define CAP_BOX 48
#define CAP_AGAIN 8         /* marks that ask again in one frame: the others wait a frame, so they do not all come at once every second */
#define CAP_TRI 20000
typedef struct { float c[3], r; } CapBox;
static struct { uint32_t frame; int nb, nt, full, nd; CapBox b[CAP_BOX]; float lo[CAP_BOX], (*t)[9]; short dr[CAP_TRI]; } g_cap;   /* t: level triangles in the world */
static int gore_seek;   /* 1 slope, 2 step: look in this frame */
static int g_caplog;     /* GT_CAPLOG=1 (debug): why the floor under a mark kept or dropped each triangle */
static void gore_want(const float *p, float r) {
    if (g_cap.nb == CAP_BOX) { g_cap.full = 1; return; }
    memcpy(g_cap.b[g_cap.nb].c, p, 12); g_cap.b[g_cap.nb++].r = r;
}
/* Start of a frame: what still needs its floor. A mark that found only part of it (the game leaves out what is off the
 * screen) asks again, once a second for a while. */
static int gore_fit_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("GT_GOREFIT"); on = !e || atoi(e) != 0; } return on; }   /* GT_GOREFIT=0: flat marks (before 2026-12-20) */
static int gore_asks(const GoreMark *m) { return gore_fit_on() && m->cover < 0.97f && m->tries < 40 && g_gore_t >= m->next; }
static void gore_cap_begin(void) {
    g_cap.nb = g_cap.nt = g_cap.full = g_cap.nd = 0; g_cap.frame = frame_no;
    for (int i = 0; i < DROP_MAX; i++) if (g_drop[i].land && g_drop[i].fresh) {
        int k = 0; while (k < g_cap.nb && memcmp(g_cap.b[k].c, g_drop[i].p, 12)) k++;   /* the drops of one wound share a box */
        if (k == g_cap.nb) gore_want(g_drop[i].p, 9.0f);
        g_drop[i].fresh = k < CAP_BOX ? 2 : 1;
    }
    int again = 0;
    for (int i = 0; i < g_stain_n + g_spot_n; i++) {
        GoreMark *m = i < g_stain_n ? &g_stain[i] : &g_spot[i - g_stain_n];
        if (m->tries < 0) m->tries = -m->tries - 1;                       /* asked, but the frame drew no blood */
        if (g_cap.nb < CAP_BOX && gore_asks(m) && (m->tries < 4 || again++ < CAP_AGAIN)) { gore_want(m->p, m->size * m->len * 1.5f + 1.0f); m->tries = -m->tries - 1; }   /* < 0: asked in this frame */
    }
}
/* render camera 0: the world -> the view space of the game's vertices (gore_draw_stains) */
static void gore_camera(float R[12], float T[3]) {
    static const float sg[3] = { 1, 1, -1 };
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) R[i * 4 + k] = sg[i] * stain_f32(view_cam() + i * 16 + k * 4); T[i] = stain_f32(view_cam() + 0x30 + i * 4); }
}
/* Every solid draw of such a frame: keep the level's triangles near a box. Heroes, monsters and corpses come in small pieces
 * (one draw a body part, under 3 units) with grey vertex light; the level has coloured (baked) light or big pieces. */
static void gore_cap_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    if (g_hdm_vn) return;                                     /* an HD hero: one draw of 22000 triangles over 3 units, taken for floor (the stutters after kills) */
    if (!g_cap.nb || g_cap.frame != frame_no || topo != KTOPO_TRIS || !idx || g_cap.nt >= CAP_TRI) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || !cur_zs) return;
    if (!(KREG(K_DEPTH_TEST_EN) & 1) || !(KREG(K_DEPTH_MASK) & 1) || !(KREG(K_COLOR_MASK) & 0x010101)) return;
    {   static int lg = -1; if (lg < 0) lg = (g_caplog = getenv("GT_CAPLOG") != NULL) && atoi(getenv("GT_CAPLOG")) > 1;
        if (lg && gore_seek) { float lo[3] = {1e9f,1e9f,1e9f}, hi[3] = {-1e9f,-1e9f,-1e9f}; for (uint32_t i = 0; i < nv; i++) for (int k = 0; k < 3; k++) { lo[k] = fminf(lo[k], v[i].a[0][k]); hi[k] = fmaxf(hi[k], v[i].a[0][k]); }
            LOG("[cap] f%u d%d nv %u blend %d %X/%X atest %d func %X ref %X col %.2f %.2f %.2f a %.2f size %.1f %.1f %.1f\n", frame_no, g_cap.nd, nv, (int)(KREG(K_BLEND_EN) & 1), KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), (int)(KREG(K_ALPHA_TEST_EN) & 1), KREG(K_ALPHA_FUNC), KREG(K_ALPHA_REF), v[0].a[3][0], v[0].a[3][1], v[0].a[3][2], v[0].a[3][3], hi[0]-lo[0], hi[1]-lo[1], hi[2]-lo[2]); } }
    if ((KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1) return;
    if (g_comp[12] * g_comp[12] + g_comp[13] * g_comp[13] + g_comp[14] * g_comp[14] < 1e-12f) return;
    if (!g_cap.t && !(g_cap.t = malloc(CAP_TRI * sizeof *g_cap.t))) return;
    float R[12], T[3], c[CAP_BOX][3], lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (uint32_t i = 0; i < nv; i++) for (int k = 0; k < 3; k++) { float x = v[i].a[0][k]; if (x < lo[k]) lo[k] = x; if (x > hi[k]) hi[k] = x; }
    gore_camera(R, T);
    int any = 0, bx[CAP_BOX];                                 /* the boxes this draw touches */
    for (int b = 0; b < g_cap.nb; b++) {
        const CapBox *q = &g_cap.b[b]; int in = 1;
        for (int r = 0; r < 3; r++) {
            c[b][r] = R[r * 4] * (q->c[0] - T[0]) + R[r * 4 + 1] * (q->c[1] - T[1]) + R[r * 4 + 2] * (q->c[2] - T[2]);
            if (c[b][r] + q->r < lo[r] || c[b][r] - q->r > hi[r]) in = 0;
        }
        if (in) bx[any++] = b;
    }
    g_cap.nd++;
    if (!any) return;
    int big = hi[0] - lo[0] >= 3 || hi[1] - lo[1] >= 3 || hi[2] - lo[2] >= 3;
    for (uint32_t i = 0; i + 2 < ni && g_cap.nt < CAP_TRI; i += 3) {
        if (idx[i] >= nv || idx[i + 1] >= nv || idx[i + 2] >= nv) continue;
        const KVertex *a[3] = { &v[idx[i]], &v[idx[i + 1]], &v[idx[i + 2]] };
        int close = 0, level = big;
        float l[3], h[3];
        for (int r = 0; r < 3; r++) { l[r] = fminf(a[0]->a[0][r], fminf(a[1]->a[0][r], a[2]->a[0][r])); h[r] = fmaxf(a[0]->a[0][r], fmaxf(a[1]->a[0][r], a[2]->a[0][r])); }
        for (int e = 0; e < any && !close; e++) {
            int b = bx[e]; close = 1;
            for (int r = 0; r < 3 && close; r++) if (c[b][r] + g_cap.b[b].r < l[r] || c[b][r] - g_cap.b[b].r > h[r]) close = 0;
        }
        if (!close) continue;
        for (int k = 0; k < 3; k++) {
            const float *d = a[k]->a[3], *p0 = a[k]->a[0], *p1 = a[(k + 1) % 3]->a[0]; float e = 0;
            for (int r = 0; r < 3; r++) e += (p0[r] - p1[r]) * (p0[r] - p1[r]);
            if (fmaxf(fabsf(d[0] - d[1]), fabsf(d[1] - d[2])) >= 0.02f || e > 36.0f) level = 1;   /* or an edge longer than 6 units */
        }
        if (!level) continue;
        g_cap.dr[g_cap.nt] = (short)g_cap.nd;
        float *t = g_cap.t[g_cap.nt++];
        for (int k = 0; k < 3; k++) for (int r = 0; r < 3; r++)      /* R is a rotation (one axis mirrored): its inverse is its transpose */
            t[k * 3 + r] = R[r] * a[k]->a[0][0] + R[4 + r] * a[k]->a[0][1] + R[8 + r] * a[k]->a[0][2] + T[r];
    }
}
/* The same for the weather's roofs (weather.c): the level's triangles, an eighth of the draws each frame. */
static void wx_cap_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    static uint32_t scan = ~0u, at = ~0u, nd; static double ms, worst; static int tris;
    if (!weather_kind() || g_hdm_vn || topo != KTOPO_TRIS || !idx) return;
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || !cur_zs) return;
    if (!(KREG(K_DEPTH_TEST_EN) & 1) || !(KREG(K_DEPTH_MASK) & 1) || !(KREG(K_COLOR_MASK) & 0x010101)) return;
    if ((KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1) return;
    if (g_comp[12] * g_comp[12] + g_comp[13] * g_comp[13] + g_comp[14] * g_comp[14] < 1e-12f) return;
    if (at != frame_no) { at = frame_no; nd = 0; if (ms > worst) worst = ms; ms = 0; }
    if ((nd++ & 7) != (frame_no & 7)) return;
    LARGE_INTEGER a, b, fq; QueryPerformanceCounter(&a);
    if (scan != frame_no >> 3) {
        static int lg = -1; static uint32_t said; if (lg < 0) lg = getenv("GT_WEATHERLOG") != NULL;
        if (lg && frame_no - said >= 300) { said = frame_no; LOG("[weather] roofs: %d triangles in 8 frames, longest frame %.2f ms\n", tris, worst); worst = 0; }
        float f[3]; for (int k = 0; k < 3; k++) f[k] = stain_f32(0xBB4F60u + 0x44 + 4 * k);
        scan = frame_no >> 3; tris = 0; weather_roof_begin(f);
    }
    float R[12], T[3], lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (uint32_t i = 0; i < nv; i++) for (int k = 0; k < 3; k++) { float x = v[i].a[0][k]; if (x < lo[k]) lo[k] = x; if (x > hi[k]) hi[k] = x; }
    int big = hi[0] - lo[0] >= 3 || hi[1] - lo[1] >= 3 || hi[2] - lo[2] >= 3;
    gore_camera(R, T);
    for (uint32_t i = 0; i + 2 < ni; i += 3) {
        if (idx[i] >= nv || idx[i + 1] >= nv || idx[i + 2] >= nv) continue;
        float t[9]; int level = big;
        for (int k = 0; k < 3; k++) {
            const float *p = v[idx[i + k]].a[0], *d = v[idx[i + k]].a[3];
            if (fmaxf(fabsf(d[0] - d[1]), fabsf(d[1] - d[2])) >= 0.02f) level = 1;
            for (int r = 0; r < 3; r++) t[k * 3 + r] = R[r] * p[0] + R[4 + r] * p[1] + R[8 + r] * p[2] + T[r];
        }
        if (level) { weather_roof_tri(t); tris++; }
    }
    QueryPerformanceCounter(&b); QueryPerformanceFrequency(&fq); ms += (double)(b.QuadPart - a.QuadPart) * 1000 / fq.QuadPart;
}
/* how far from the enemy's floor a surface may be and still get its blood: down a 45 degree slope or a step, up only a
 * gentle slope (blood does not climb onto a ledge or the next step) */
static int gore_reach(float dy, float dist) { return dy <= 0.3f + dist * 0.6f && -dy <= 1.0f + dist * 1.1f; }
/* The frame's triangles by place (seen from above), so that a look at one place does not go through all of them: marks x
 * triangles x triangles was 160 ms a frame after a long fight, once a second. */
#define CELL_N 64
static struct { float x0, z0, w; int from[CELL_N * CELL_N + 1], *ids, cap, ok; float (*box)[4]; } g_cell;   /* box: least x, z, most x, z (a little wider) */
static int cell_at(float d) { return !(d > 0) ? 0 :    /* a drop without a place (NaN) too: it read 8 GB before the table and crashed */
    d >= CELL_N * g_cell.w ? CELL_N - 1 : (int)(d / g_cell.w); }
static void gore_cells(void) {
    g_cell.ok = 0;
    if (!g_cap.nt || (!g_cell.box && !(g_cell.box = malloc(CAP_TRI * sizeof *g_cell.box)))) return;
    /* The grid covers the places that asked, not the triangles: one ground piece hundreds of units long put everything
     * into a few cells, and each mark went through all of it (100 to 300 ms after a kill, level G2). What lies outside
     * counts into the cells at the edge, on both sides of the look-up. */
    float x1 = -1e9f, z1 = -1e9f; g_cell.x0 = g_cell.z0 = 1e9f;
    for (int i = 0; i < g_cap.nb; i++) {
        const CapBox *q = &g_cap.b[i];
        g_cell.x0 = fminf(g_cell.x0, q->c[0] - q->r); g_cell.z0 = fminf(g_cell.z0, q->c[2] - q->r); x1 = fmaxf(x1, q->c[0] + q->r); z1 = fmaxf(z1, q->c[2] + q->r);
    }
    for (int i = 0; i < g_cap.nt; i++) {
        const float *t = g_cap.t[i]; float *b = g_cell.box[i];
        b[0] = fminf(t[0], fminf(t[3], t[6])); b[1] = fminf(t[2], fminf(t[5], t[8])); b[2] = fmaxf(t[0], fmaxf(t[3], t[6])); b[3] = fmaxf(t[2], fmaxf(t[5], t[8]));
        float pad = 0.01f + 0.004f * fmaxf(b[2] - b[0], b[3] - b[1]);       /* gore_floor's own tolerance reaches a little over the edges */
        b[0] -= pad; b[1] -= pad; b[2] += pad; b[3] += pad;
    }
    g_cell.w = fmaxf(fmaxf(x1 - g_cell.x0, z1 - g_cell.z0) / CELL_N, 0.01f);
    memset(g_cell.from, 0, sizeof g_cell.from);
    for (int pass = 0; pass < 2; pass++) {                                    /* count, then fill */
        for (int i = 0; i < g_cap.nt; i++) {
            const float *b = g_cell.box[i];
            int xa = cell_at(b[0] - g_cell.x0), xb = cell_at(b[2] - g_cell.x0), za = cell_at(b[1] - g_cell.z0), zb = cell_at(b[3] - g_cell.z0);
            for (int z = za; z <= zb; z++) for (int x = xa; x <= xb; x++) if (pass) g_cell.ids[--g_cell.from[z * CELL_N + x]] = i; else g_cell.from[z * CELL_N + x]++;
        }
        if (pass) break;
        for (int c = 1; c <= CELL_N * CELL_N; c++) g_cell.from[c] += g_cell.from[c - 1];   /* each cell's end; the fill walks it back to its start */
        int all = g_cell.from[CELL_N * CELL_N];
        if (all > g_cell.cap) { int *n = realloc(g_cell.ids, (size_t)(all + all / 2) * sizeof *n); if (!n) return; g_cell.ids = n; g_cell.cap = all + all / 2; }
    }
    g_cell.ok = 1;
}
/* The floor at x, z near height y (as seen from a wound cx, cz): the highest level surface there. 0 = none. */
static int gore_floor(float x, float z, float cx, float cz, float y, float *out) {
    float dist = sqrtf((x - cx) * (x - cx) + (z - cz) * (z - cz)),  best = -1e9f;
    if (!g_cell.ok) return 0;
    int at = cell_at(z - g_cell.z0) * CELL_N + cell_at(x - g_cell.x0);
    for (int j = g_cell.from[at]; j < g_cell.from[at + 1]; j++) {
        const float *t = g_cap.t[g_cell.ids[j]], *bx = g_cell.box[g_cell.ids[j]];
        if (x < bx[0] || x > bx[2] || z < bx[1] || z > bx[3]) continue;
        float d = (t[5] - t[8]) * (t[0] - t[6]) + (t[6] - t[3]) * (t[2] - t[8]);
        if (fabsf(d) < 1e-5f) continue;
        float a = ((t[5] - t[8]) * (x - t[6]) + (t[6] - t[3]) * (z - t[8])) / d, b = ((t[8] - t[2]) * (x - t[6]) + (t[0] - t[6]) * (z - t[8])) / d, g = 1 - a - b;
        if (a < -1e-3f || b < -1e-3f || g < -1e-3f) continue;
        float h = a * t[1] + b * t[4] + g * t[7];
        if (h > best && gore_reach(h - y, dist)) best = h;
    }
    if (best < -1e8f) return 0;
    *out = best;
    return 1;
}
/* Cut the level's triangles to the mark's square. Steep ones count up to the height of a step: the fronts of stairs, not walls. */
static void gore_fit(GoreMark *m, float (*out)[10], int max) {
    float sx = m->size * m->len, sz = m->size, cover = 0, rr = sx + sz;
    static float got[FIT_P][10]; static int src[FIT_P]; int n = 0, over = 0;
    for (int i = 0; i < g_cap.nt && g_cell.ok; i++) {
        const float *t = g_cap.t[i], *bx = g_cell.box[i];
        if (bx[0] > m->p[0] + rr || bx[2] < m->p[0] - rr || bx[1] > m->p[2] + rr || bx[3] < m->p[2] - rr) continue;
        float lo = fminf(t[1], fminf(t[4], t[7])), hi = fmaxf(t[1], fmaxf(t[4], t[7]));
        if (fminf(t[0], fminf(t[3], t[6])) > m->p[0] + rr || fmaxf(t[0], fmaxf(t[3], t[6])) < m->p[0] - rr ||
            fminf(t[2], fminf(t[5], t[8])) > m->p[2] + rr || fmaxf(t[2], fmaxf(t[5], t[8])) < m->p[2] - rr) continue;
        float u[3] = { t[3] - t[0], t[4] - t[1], t[5] - t[2] }, w[3] = { t[6] - t[0], t[7] - t[1], t[8] - t[2] };
        float nx = u[1] * w[2] - u[2] * w[1], ny = u[2] * w[0] - u[0] * w[2], nz = u[0] * w[1] - u[1] * w[0], nl = sqrtf(nx * nx + ny * ny + nz * nz);
        if (nl < 1e-6f) continue;
        int steep = fabsf(ny) < 0.5f * nl;
        if (steep && hi - lo > 1.6f) { if (g_caplog && m->tries <= 1 && fabsf(t[0]-m->p[0]) + fabsf(t[2]-m->p[2]) < 3) LOG("[cap] fit %.1f %.1f %.1f: wall %.2f..%.2f\n", m->p[0], m->p[1], m->p[2], lo, hi); continue; }
        int dup = 0;                                        /* the same triangle drawn twice (a second layer of texture) */
        for (int k = 0; k < n && !dup; k++) {
            const float *q = g_cap.t[src[k]], *qb = g_cell.box[src[k]]; int eq = 1;
            if (fabsf(qb[0] - bx[0]) + fabsf(qb[1] - bx[1]) + fabsf(qb[2] - bx[2]) + fabsf(qb[3] - bx[3]) > 0.1f) continue;
            for (int a = 0; a < 3 && eq; a++) { int f = 0; for (int b = 0; b < 3; b++) if (fabsf(q[b * 3] - t[a * 3]) + fabsf(q[b * 3 + 1] - t[a * 3 + 1]) + fabsf(q[b * 3 + 2] - t[a * 3 + 2]) < 0.02f) f = 1; eq = f; }
            dup = eq && src[k] != i;
        }
        if (dup) continue;
        if (!steep) {                                       /* a floor under another one (below stairs, a bridge, a ledge): never seen */
            float cx = (t[0] + t[3] + t[6]) / 3, cy = (t[1] + t[4] + t[7]) / 3, cz = (t[2] + t[5] + t[8]) / 3, top;
            if (gore_floor(cx, cz, m->p[0], m->p[2], m->p[1], &top) && top > cy + 0.3f) { if (g_caplog && m->tries <= 1) LOG("[cap] fit %.1f %.1f %.1f: under, y %.2f top %.2f at %.1f %.1f\n", m->p[0], m->p[1], m->p[2], cy, top, cx, cz); continue; }
        }
        float pl[2][10][3]; int np = 3, c = 0;              /* across, height, along: the mark's own axes, 1 = its edge */
        for (int k = 0; k < 3; k++) {
            float x = t[k * 3] - m->p[0], z = t[k * 3 + 2] - m->p[2];
            pl[0][k][0] = (x * m->dx + z * m->dz) / sx; pl[0][k][1] = t[k * 3 + 1]; pl[0][k][2] = (z * m->dx - x * m->dz) / sz;
        }
        for (int e = 0; e < 4 && np; e++) {
            int ax = e < 2 ? 0 : 2, o = 0; float sg = e & 1 ? -1.0f : 1.0f;
            for (int k = 0; k < np; k++) {
                const float *a = pl[c][k], *b = pl[c][(k + 1) % np]; float da = 1 - sg * a[ax], db = 1 - sg * b[ax];
                if (da >= 0) memcpy(pl[!c][o++], a, 12);
                if ((da >= 0) != (db >= 0)) { float f = da / (da - db); for (int r = 0; r < 3; r++) pl[!c][o][r] = a[r] + (b[r] - a[r]) * f; o++; }
            }
            np = o; c = !c;
        }
        if (np < 3) continue;
        float mid[3] = {0, 0, 0};
        for (int k = 0; k < np; k++) for (int r = 0; r < 3; r++) mid[r] += pl[c][k][r] / np;
        if (!gore_reach(mid[1] - m->p[1], sqrtf(mid[0] * mid[0] * sx * sx + mid[2] * mid[2] * sz * sz))) { if (g_caplog && m->tries <= 1) LOG("[cap] fit %.1f %.1f %.1f: out of reach y %.2f\n", m->p[0], m->p[1], m->p[2], mid[1]); continue; }
        for (int k = 1; k + 1 < np; k++) {
            if (n == max) { over = 1; break; }
            const float *q[3] = { pl[c][0], pl[c][k], pl[c][k + 1] };
            for (int a = 0; a < 3; a++) {
                float x = q[a][0] * sx, z = q[a][2] * sz;
                got[n][a * 3] = m->p[0] + x * m->dx - z * m->dz; got[n][a * 3 + 1] = q[a][1]; got[n][a * 3 + 2] = m->p[2] + x * m->dz + z * m->dx;
            }
            got[n][9] = steep ? hi : -1e9f;
            if (!steep) cover += fabsf((q[1][0] - q[0][0]) * (q[2][2] - q[0][2]) - (q[2][0] - q[0][0]) * (q[1][2] - q[0][2])) / 8;   /* of the square's 4 */
            if (g_caplog && m->tries <= 1) LOG("[cap] fit %.1f %.1f %.1f: d%d y %.2f..%.2f steep %d\n", m->p[0], m->p[1], m->p[2], g_cap.dr[i], lo, hi, steep);
            src[n++] = i;
        }
    }
    if (n && cover > m->cover) { memcpy(out, got, (size_t)n * sizeof *got); m->n = n; m->cover = cover; }
    static int lg = -1; if (lg < 0) lg = getenv("GT_GORELOG") != NULL;
    if (lg && m->tries <= 1) {
        float lo = 1e9f, hi = -1e9f; for (int i = 0; i < n; i++) for (int k = 0; k < 3; k++) { lo = fminf(lo, got[i][k * 3 + 1]); hi = fmaxf(hi, got[i][k * 3 + 1]); }
        LOG("[gore] %s at %.1f %.1f %.1f size %.2f: %d of %d triangles, covered %.2f, heights %.2f to %.2f%s\n", max == FIT_P ? "pool" : "spot", m->p[0], m->p[1], m->p[2], m->size, n, g_cap.nt, cover, n ? lo - m->p[1] : 0, n ? hi - m->p[1] : 0, over ? ", TOO MANY" : "");
    }
}
/* GT_STAINTEST=slope or =step (test aid): every 8 s pools on the nearest slopes / stair fronts around player 1. */
static void gore_seek_end(void) {
    float me[3], at[6][3]; int n = 0; memcpy(me, g_mem + 0xBB4F60u + 0x44, 12);
    int want = gore_seek; gore_seek = 0;
    while (n < 6) {
        float best = 1e9f, b[3];
        for (int i = 0; i < g_cap.nt; i++) {
            const float *t = g_cap.t[i];
            float u[3] = { t[3] - t[0], t[4] - t[1], t[5] - t[2] }, w[3] = { t[6] - t[0], t[7] - t[1], t[8] - t[2] };
            float nx = u[1] * w[2] - u[2] * w[1], ny = u[2] * w[0] - u[0] * w[2], nz = u[0] * w[1] - u[1] * w[0], nl = sqrtf(nx * nx + ny * ny + nz * nz), c = fabsf(ny) / (nl + 1e-9f);
            float lo = fminf(t[1], fminf(t[4], t[7])), hi = fmaxf(t[1], fmaxf(t[4], t[7]));
            if (want == 1 ? !(c > 0.6f && c < 0.96f && nl > 8 && hi - lo > 1) : !(c < 0.1f && hi - lo > 0.3f && hi - lo < 1.6f && nl > 1.5f)) continue;
            float m[3] = { (t[0] + t[3] + t[6]) / 3, (t[1] + t[4] + t[7]) / 3, (t[2] + t[5] + t[8]) / 3 }, d = 0; int old = 0;
            for (int k = 0; k < 3; k++) d += (m[k] - me[k]) * (m[k] - me[k]);
            for (int k = 0; k < n; k++) if (fabsf(m[0] - at[k][0]) + fabsf(m[2] - at[k][2]) < 5) old = 1;
            if (!old && d < best) { best = d; memcpy(b, m, 12); if (want == 2) b[1] = hi; }
        }
        if (best > 1e8f) break;
        memcpy(at[n++], b, 12);
        LOG("[gore] f%u test %s at %.1f %.1f %.1f, %.1f from player 1 (%.1f %.1f %.1f)\n", frame_no, want == 1 ? "slope" : "step", b[0], b[1], b[2], sqrtf(best), me[0], me[1], me[2]);
        gpu_gore_stain(b[0], b[1], b[2], 2.5f, n % 3);
    }
    if (!n) LOG("[gore] f%u no %s near %.1f %.1f %.1f among %d triangles\n", frame_no, want == 1 ? "slope" : "step", me[0], me[1], me[2], g_cap.nt);
}
/* All solid draws of the frame are seen: the new drops learn where they land, the marks get their shape. */
static void gore_cap_end(void) {
    if (!g_cap.nb || g_cap.frame != frame_no) return;
    LARGE_INTEGER q0, q1, qf; QueryPerformanceCounter(&q0); QueryPerformanceFrequency(&qf); int late = 0;
    if (gore_seek) gore_seek_end();
    gore_cells();
    for (int i = 0; i < DROP_MAX; i++) {
        if (!g_drop[i].land || g_drop[i].fresh != 2) continue;
        g_drop[i].fresh = 0;
        const float *p = g_drop[i].p, *u = g_drop[i].v; float y0 = g_drop[i].floor, y = y0; int hit = 1;
        if (!gore_floor(p[0], p[2], p[0], p[2], y0, &y)) continue;       /* no level under the wound: the enemy's height must do */
        for (int k = 0; k < 4 && hit; k++) {
            float h = p[1] - y, t = (u[1] + sqrtf(fmaxf(0, u[1] * u[1] + 2 * GORE_G * h))) / GORE_G;
            hit = gore_floor(p[0] + u[0] * t, p[2] + u[2] * t, p[0], p[2], y0, &y);
        }
        if (!hit) { y = y0 - 12; g_drop[i].gone = 1; }                  /* over an edge: it falls on and leaves nothing */
        g_drop[i].floor = y;
        g_drop[i].land = g_drop[i].t0 + (u[1] + sqrtf(fmaxf(0, u[1] * u[1] + 2 * GORE_G * (p[1] - y)))) / GORE_G;
    }
    for (int i = 0; i < g_stain_n + g_spot_n; i++) {
        int pool = i < g_stain_n, k = pool ? i : i - g_stain_n; GoreMark *m = pool ? &g_stain[k] : &g_spot[k];
        if (m->tries >= 0) continue;
        if (late) { m->tries = -m->tries - 1; continue; }                 /* no time left: it asks again in the next frame */
        m->tries = -m->tries;                                             /* asked as -(tries + 1) */
        m->next = g_gore_t + (m->tries < 4 ? 0.0 : 1.0);
        gore_fit(m, pool ? g_fit_p[k] : g_fit_s[k], pool ? FIT_P : FIT_S);
        QueryPerformanceCounter(&q1); late = (q1.QuadPart - q0.QuadPart) * 1000 > 2 * qf.QuadPart;   /* 2 ms a frame, but always one mark */
    }
    int nb = g_cap.nb; g_cap.nb = 0;
    {   static int lg = -1; static double worst; if (lg < 0) lg = getenv("GT_GORELOG") != NULL;   /* the floor work's cost */
        QueryPerformanceCounter(&q1); double ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
        if (lg && (ms > worst || ms > 8)) { if (ms > worst) worst = ms; LOG("[gore] f%u floor work %.2f ms (%d marks, %d triangles), worst %.2f\n", frame_no, ms, nb, g_cap.nt, worst); } }
}

/* once per frame: the clock, and the drops that reached the floor */
static void gore_tick(void) {
    static uint64_t last;
    uint64_t now = sched_now_100ns();
    double dt = last ? (double)(now - last) / 1e7 : 0;
    last = now;
    if (RD32(0xBD4D60u) != 0x4010u || RD32(0x1343A8u)) return;   /* not in a level, or paused */
    g_gore_t += dt < 0 ? 0 : dt > 0.1 ? 0.1 : dt;
    stain_epoch_check();
    if (gore_any()) gore_cap_begin();
    {   static int sk = -1; static double nx; if (sk < 0) { const char *e = getenv("GT_STAINTEST"); sk = e && !strcmp(e, "slope") ? 1 : e && !strcmp(e, "step") ? 2 : 0; }
        if (sk && g_gore_t > nx) { float me[3]; memcpy(me, g_mem + 0xBB4F60u + 0x44, 12); if (!gore_any()) gpu_gore_stain(me[0], me[1], me[2], 1, 0); gore_cap_begin(); gore_want(me, 35); gore_seek = sk; nx = g_gore_t + 8; } }
    if (!g_drop_live) return;
    g_drop_live = 0;
    for (int i = 0; i < DROP_MAX; i++) {
        if (!g_drop[i].land) continue;
        if (g_gore_t < g_drop[i].land) { g_drop_live++; continue; }
        if (g_drop[i].gone) { g_drop[i].land = 0; continue; }
        int k = g_spot_n < SPOT_MAX ? g_spot_n++ : (g_spot_next++ % SPOT_MAX);
        GoreMark *m = &g_spot[k];
        m->tries = m->n = 0; m->cover = 0; m->next = 0;
        float t = (float)(g_drop[i].land - g_drop[i].t0), vx = g_drop[i].v[0], vz = g_drop[i].v[2], h = sqrtf(vx * vx + vz * vz);
        m->p[0] = g_drop[i].p[0] + vx * t; m->p[1] = g_drop[i].floor; m->p[2] = g_drop[i].p[2] + vz * t;
        m->size = g_drop[i].size * 2.6f; m->seed = g_drop[i].seed; m->fluid = g_drop[i].fluid; m->t0 = g_drop[i].land;
        m->dx = h > 0.01f ? vx / h : 1; m->dz = h > 0.01f ? vz / h : 0; m->len = 1 + (h > 8 ? 8 : h) * 0.11f;   /* stretched the way it flew */
        g_drop[i].land = 0;
    }
}
void gpu_gore_stain(float x, float y, float z, float size, int fluid) {
    if (g_rb_fast) return;   /* rollback: this frame was already shown */
    stain_epoch_check();
    int i = g_stain_n < STAIN_MAX ? g_stain_n++ : (g_stain_next++ % STAIN_MAX);
    GoreMark *m = &g_stain[i];
    m->p[0] = x; m->p[1] = y; m->p[2] = z; m->size = size;
    m->seed = (float)((i * 7919 + (int)(x * 13.0f) + (int)(z * 7.0f)) & 1023) / 37.0f;
    m->dx = cosf(m->seed); m->dz = sinf(m->seed); m->len = 1; m->fluid = fluid;
    m->t0 = g_gore_t; m->tries = m->n = 0; m->cover = 0; m->next = 0;
}
/* n drops out of a wound at p (floor: the height they land on), mostly along dir (x, z, unit length or 0); s = the enemy's size */
void gpu_gore_drops(const float p[3], float floor_y, const float dir[2], float s, int n, int fluid) {
    if (g_rb_fast) return;
    stain_epoch_check();
    for (int i = 0; i < n; i++) {
        int k = g_drop_next++ % DROP_MAX;
        float a = gore_rnd() * 6.2832f, out = (0.5f + 1.3f * gore_rnd()) * s, push = (0.4f + 1.5f * gore_rnd()) * s, up = (1.0f + 2.2f * gore_rnd()) * s;
        for (int c = 0; c < 3; c++) g_drop[k].p[c] = p[c];
        g_drop[k].v[0] = cosf(a) * out + dir[0] * push; g_drop[k].v[1] = up; g_drop[k].v[2] = sinf(a) * out + dir[1] * push;
        g_drop[k].floor = floor_y; g_drop[k].fresh = 1; g_drop[k].gone = 0; g_drop[k].fluid = fluid; g_drop[k].seed = floorf(gore_rnd() * 1728.0f) / 64.0f;   /* whole 64ths: stain_ps_src rounds to them */
        g_drop[k].size = (0.022f + 0.04f * gore_rnd() * gore_rnd()) * s;
        float h = p[1] - floor_y; if (h < 0.05f) h = 0.05f;
        g_drop[k].t0 = g_gore_t; g_drop[k].land = g_gore_t + (up + sqrtf(up * up + 2 * GORE_G * h)) / GORE_G;
    }
    if (n > 0) g_drop_live += n;
}

/* d = fresh colour + fade, s = dry colour + wetness, t0 = place in the quad, seed, kind (0 pool, 1 spot, 2 drop in the air),
 * t1 = from the eye to the point, in the world (for the wet shine), t2.xy = the quad's direction on the floor */
static const char *stain_ps_src =
    "#ifdef MS\n"
    "Texture2DMS<float, MS> dz : register(t1);\n"
    "#else\n"
    "Texture2D<float> dz : register(t1);\n"
    "#define MS 1\n"
    "#define ONE\n"
    "#endif\n"
    "struct VO { float4 pos:SV_Position; float4 d:COLOR0; float4 s:COLOR1; float4 t0:TEXCOORD0; float4 t1:TEXCOORD1;\n"
    "            float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; float fog:FOG; };\n"
    "float h(float n) { return frac(sin(n) * 43758.5453); }\n"
    "float vn(float2 p) { float2 i = floor(p), f = p - i; f = f * f * (3 - 2 * f); float n = i.x + i.y * 57;\n"
    "  return lerp(lerp(h(n), h(n + 1), f.x), lerp(h(n + 57), h(n + 58), f.x), f.y); }\n"
    /* distance to the middle of the puddle, bent by two sizes of soft noise: 1 at its edge */
    "float puddle(float2 u, float sd, float k) { float2 q = u * 1.7 + sd * 3.7;\n"
    "  float2 b = float2(vn(q), vn(q + 31.3)) - 0.5, d = float2(vn(q * 3.1 + 7.7), vn(q * 3.1 + 53.1)) - 0.5;\n"
    "  return max(length(u + (b * 0.62 + d * 0.16) * k) / 0.56, smoothstep(0.80, 1.0, length(u)) * 1.1); }\n"
    "float thick(float2 u, float sd) { return smoothstep(1, 0.72, puddle(u, sd, 1)) + 0.10 * vn(u * 5 + sd); }\n"
    /* smoke: 0 at the surface behind it, 1 from t2.y units in front of it. t3 = its distance and the projection (wx_draw).
     * Only the samples it is in front of count: the others the depth test takes away */
    "float soft(VO i) { if (i.t2.y <= 0) return 1; float a = 0, n = 0;\n"
    "  [unroll] for (int k = 0; k < MS; k++) {\n"
    "#ifdef ONE\n"
    "    float z = dz.Load(int3(i.pos.xy, 0));\n"
    "#else\n"
    "    float z = dz.Load(int2(i.pos.xy), k);\n"
    "#endif\n"
    "    float d = z >= 0.99999 ? 1e6 : (z * i.t2.x - i.t3.y) / (z * i.t3.w - i.t3.z) - i.t3.x; if (d > 0) { a += smoothstep(0, 1, d / i.t2.y); n++; } }\n"
    "  return n > 0 ? a / n : 0; }\n"
    "float4 main(VO i) : SV_Target {\n"
    "  float2 u = i.t0.xy * 2 - 1; float sd = i.t0.z, wet = i.s.a;\n"
    /* weather (weather.c): 3 a streak, bright at its lower end, 4 a flake, 5 sheet lightning over the whole picture, 6 a cloud of smoke */
    "  if (i.t0.w > 5.5) { float2 q = u * 1.6 + sd; float n = vn(q) * 0.6 + vn(q * 2.3 + 9.1) * 0.4;\n"
    "    return float4(i.d.rgb * (0.8 + 0.4 * n), i.d.a * smoothstep(1, 0.1, length(u) + (n - 0.5) * 0.7) * smoothstep(1, 0.75, length(u)) * soft(i)); }\n"
    "  if (i.t0.w > 4.5) return i.d;\n"
    "  if (i.t0.w > 3.5) return float4(i.d.rgb, i.d.a * smoothstep(1, 0.15, length(u)));\n"
    "  if (i.t0.w > 2.5) return float4(i.d.rgb, i.d.a * smoothstep(1, 0.2, abs(u.y)) * smoothstep(-1, 0.6, u.x) * smoothstep(1, 0.8, u.x));\n"
    "  if (i.t0.w > 1.5) {\n"                                               /* in the air: round in front, thin behind */
    "    float w = u.x > 0.35 ? sqrt(saturate(1 - pow((u.x - 0.35) / 0.65, 2))) : smoothstep(-1, 0.35, u.x);\n"
    "    float m = smoothstep(w, w * 0.55, abs(u.y)) * step(0.02, w);\n"
    "    float g = smoothstep(0.22, 0, length(u - float2(0.40, -0.30)));\n"
    "    return float4(i.d.rgb * (0.75 + 0.5 * w) + 0.22 * g, m * i.d.a * 0.95); }\n"
    /* the seed comes interpolated: its rounding error, times 43758 in h(), tore the small drops apart and made them flicker when the camera moved */
    "  sd = round(sd * 64) / 64;\n"
    "  bool spot = i.t0.w > 0.5; float r = puddle(u, sd, spot ? 0.7 : 1), m = smoothstep(1, spot ? 0.75 : 0.92, r);\n"
    "  int nd = spot ? 1 : 6;\n"
    "  for (int k = 0; k < nd; k++) {\n"                                     /* drops thrown out of the pool */
    "    float an = h(sd + k * 3.1) * 6.2832, dr = 0.72 + 0.18 * h(sd + k * 5.7), rad = 0.025 + 0.05 * h(sd + k * 9.3);\n"
    "    m = max(m, smoothstep(rad, rad * 0.6, length(u - float2(cos(an), sin(an)) * dr))); }\n"
    "  float core = smoothstep(0.95, 0.1, r);\n"
    "  float3 fresh = i.d.rgb * lerp(1, 0.55, core), dry = i.s.rgb * lerp(0.75, 1.1, core);\n"   /* dries darkest at the rim */
    "  float3 c = lerp(dry, fresh, wet) * (0.85 + 0.3 * h(floor(u.x * 23) + floor(u.y * 23) * 57 + sd) * (1 - 0.7 * wet));\n"
    "  if (wet > 0.02 && i.t0.w < 0.5) {\n"                                  /* the shine of a wet pool */
    "    float t = thick(u, sd); float2 g = float2(thick(u + float2(0.02, 0), sd) - t, thick(u + float2(0, 0.02), sd) - t) * 3.0;\n"
    "    float2 d = normalize(i.t2.xy); float3 n = normalize(float3(-(g.x * d.x - g.y * d.y), 1, -(g.x * d.y + g.y * d.x)));\n"
    "    float3 hv = normalize(normalize(float3(0.30, 1, 0.20)) - normalize(i.t1.xyz));\n"
    "    c += pow(saturate(dot(n, hv)), 70) * 0.20 * wet * saturate(t); }\n"
    "  if (i.t2.z > 0.001) {\n"                                          /* the front of a step: a thin lip at the top and a few drips */
    "    float x = (u.x + u.y) * 9 + sd, id = floor(x), w = 0.12 + 0.22 * h(id * 1.7 + sd), dl = 0.12 + 0.55 * h(id + sd);\n"
    "    float drip = step(0.45, h(id * 3.1 + sd)) * smoothstep(w, w * 0.5, abs(frac(x) - 0.5)) * smoothstep(dl, dl * 0.6, i.t2.z);\n"
    "    m *= max(smoothstep(0.09, 0.03, i.t2.z), drip); c *= 0.85; }\n"
    "  return float4(c, m * i.d.a * 0.88);\n"
    "}\n";

/* a mark on the floor: four corners in the world -> view space */
typedef struct { KVertex *v; uint32_t *idx; uint32_t nv, ni; const float *R, *T; } GoreBatch;
static void gore_quad(GoreBatch *b, int fluid, float fade, float wet, float seed, float kind, const float w[4][3], const float view[4][3], float dx, float dz) {
    static const float cu[4] = {0, 1, 1, 0}, cv[4] = {0, 0, 1, 1};
    for (int k = 0; k < 4; k++) {
        KVertex *q = &b->v[b->nv + k];
        memset(q, 0, sizeof *q);
        for (int r = 0; r < 3; r++) q->a[0][r] = view ? view[k][r] : b->R[r * 4] * w[k][0] + b->R[r * 4 + 1] * w[k][1] + b->R[r * 4 + 2] * w[k][2];
        q->a[0][3] = 1;
        for (int c = 0; c < 3; c++) { q->a[3][c] = gore_col[fluid][0][c]; q->a[4][c] = gore_col[fluid][1][c]; if (w) q->a[10][c] = w[k][c]; }
        q->a[3][3] = fade; q->a[4][3] = wet;
        q->a[9][0] = cu[k]; q->a[9][1] = cv[k]; q->a[9][2] = seed; q->a[9][3] = kind;
        q->a[11][0] = dx; q->a[11][1] = dz;
    }
    uint32_t n = b->nv, *x = b->idx + b->ni;
    x[0] = n; x[1] = n + 1; x[2] = n + 2; x[3] = n; x[4] = n + 2; x[5] = n + 3;
    b->nv += 4; b->ni += 6;
}
#define GORE_MAXV 12000
static void gore_mark(GoreBatch *b, const GoreMark *m, const float (*fit)[10], float size, float fade, float kind, float lift) {
    float age = (float)(g_gore_t - m->t0), wet = 1 - age / GORE_DRY, c[4][3];
    wet = wet < 0 ? 0 : wet * wet * (3 - 2 * wet);
    float e[3] = { m->p[0] - b->T[0], m->p[1] - b->T[1], m->p[2] - b->T[2] };
    if (b->R[8] * e[0] + b->R[9] * e[1] + b->R[10] * e[2] > m->size * m->len * 2 + 2) return;   /* behind the camera (it looks along -z) */
    if (b->nv + (m->n ? (uint32_t)m->n * 3 : 4) > GORE_MAXV) return;
    if (m->n) {                                             /* on the level's own triangles */
        for (int i = 0; i < m->n; i++) {
          const float *f = fit[i];   /* lifted off its surface, toward the camera (a step's front too, not only up) */
          float u1[3] = { f[3] - f[0], f[4] - f[1], f[5] - f[2] }, u2[3] = { f[6] - f[0], f[7] - f[1], f[8] - f[2] };
          float nn[3] = { u1[1] * u2[2] - u1[2] * u2[1], u1[2] * u2[0] - u1[0] * u2[2], u1[0] * u2[1] - u1[1] * u2[0] };
          float nl = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]) + 1e-9f, lf = (kind ? 0.07f : 0.05f) / nl;
          if (nn[0] * (b->T[0] - f[0]) + nn[1] * (b->T[1] - f[1]) + nn[2] * (b->T[2] - f[2]) < 0) lf = -lf;
          for (int k = 0; k < 3; k++) {
            KVertex *q = &b->v[b->nv];
            memset(q, 0, sizeof *q);
            float x = f[k * 3] - m->p[0], z = f[k * 3 + 2] - m->p[2];
            float w[3] = { e[0] + x + nn[0] * lf, f[k * 3 + 1] + nn[1] * lf - b->T[1], e[2] + z + nn[2] * lf };
            for (int r = 0; r < 3; r++) { q->a[0][r] = b->R[r * 4] * w[0] + b->R[r * 4 + 1] * w[1] + b->R[r * 4 + 2] * w[2]; q->a[3][r] = gore_col[m->fluid][0][r]; q->a[4][r] = gore_col[m->fluid][1][r]; q->a[10][r] = w[r]; }
            q->a[0][3] = 1; q->a[3][3] = fade; q->a[4][3] = wet;
            q->a[9][0] = 0.5f + 0.5f * (x * m->dx + z * m->dz) / (size * m->len); q->a[9][1] = 0.5f + 0.5f * (z * m->dx - x * m->dz) / size;
            q->a[9][2] = m->seed; q->a[9][3] = kind; q->a[11][0] = m->dx; q->a[11][1] = m->dz; q->a[11][2] = fit[i][9] > -1e8f ? fit[i][9] - fit[i][k * 3 + 1] : 0;
            b->idx[b->ni++] = b->nv++;
          }
        }
        return;
    }
    if (m->tries < 6 && gore_fit_on()) return;              /* its floor is still being looked for (6 asks: up to 2 s off screen) */
    static const float cu[4] = {-1, 1, 1, -1}, cv[4] = {-1, -1, 1, 1};
    for (int k = 0; k < 4; k++) {
        float lx = cu[k] * size * m->len, lz = cv[k] * size;
        c[k][0] = m->p[0] + lx * m->dx - lz * m->dz - b->T[0];
        c[k][1] = m->p[1] + lift - b->T[1];
        c[k][2] = m->p[2] + lx * m->dz + lz * m->dx - b->T[2];
    }
    gore_quad(b, m->fluid, fade, wet, m->seed, kind, c, NULL, m->dx, m->dz);
}

/* rain, snow, dust and lightning (weather.c), after the blood in the same draw */
static void wx_quad(GoreBatch *b, const float q[4][3], const float c[3], float a, float seed, float kind) {
    static const float cu[4] = {0, 1, 1, 0}, cv[4] = {0, 0, 1, 1};
    for (int k = 0; k < 4; k++) {
        KVertex *v = &b->v[b->nv + k];
        memset(v, 0, sizeof *v);
        for (int j = 0; j < 3; j++) { v->a[0][j] = q[k][j]; v->a[3][j] = c[j]; }
        v->a[0][3] = 1; v->a[3][3] = a; v->a[9][0] = cu[k]; v->a[9][1] = cv[k]; v->a[9][2] = seed; v->a[9][3] = kind;
    }
    uint32_t n = b->nv, *x = b->idx + b->ni;
    x[0] = n; x[1] = n + 1; x[2] = n + 2; x[3] = n; x[4] = n + 2; x[5] = n + 3;
    b->nv += 4; b->ni += 6;
}
static void wx_draw(GoreBatch *b) {
    static WxP w[WX_MAX]; float hero[4][3], f[3] = {0, 0, 0}, q[4][3]; int nh = 0;
    if (!weather_kind()) return;
    for (int i = 0; i < 4; i++) {
        uint32_t pl = 0xBB4F60u + (uint32_t)i * 0x6140u;
        if (!RD32(pl + 0xE8)) continue;
        for (int k = 0; k < 3; k++) { hero[nh][k] = stain_f32(pl + 0x44 + 4 * k); f[k] += hero[nh][k]; }
        nh++;
    }
    if (!nh) return;
    for (int k = 0; k < 3; k++) { f[k] /= nh; if (!(fabsf(f[k]) < 1e5f)) return; }
    static int soft = -1; if (soft < 0) { const char *e = getenv("GT_SMOKESOFT"); soft = !e || *e != '0'; }   /* test: 0 = as before */
    int n = weather_make(w, g_gore_t, f, b->T, (const float (*)[3])hero, nh);
    for (int i = 0; i < n; i++) {
        float c[3], d[3], e[3];
        for (int k = 0; k < 3; k++) e[k] = w[i].p[k] - b->T[k];
        for (int r = 0; r < 3; r++) {
            c[r] = b->R[r * 4] * e[0] + b->R[r * 4 + 1] * e[1] + b->R[r * 4 + 2] * e[2];
            d[r] = b->R[r * 4] * w[i].ax[0] + b->R[r * 4 + 1] * w[i].ax[1] + b->R[r * 4 + 2] * w[i].ax[2];
        }
        if (c[2] > -2) continue;                            /* it looks along -z */
        float sp = sqrtf(d[0] * d[0] + d[1] * d[1]), rd = w[i].r, nx = sp > 1e-4f ? -d[1] / sp : 0, ny = sp > 1e-4f ? d[0] / sp : 1;
        if (w[i].kind != 3) { d[0] = rd; d[1] = d[2] = 0; nx = 0; ny = 1; }
        for (int k = 0; k < 4; k++) {
            float lu = k == 1 || k == 2 ? 1.0f : -1.0f, lv = k >= 2 ? rd : -rd;
            q[k][0] = c[0] + d[0] * lu + nx * lv; q[k][1] = c[1] + d[1] * lu + ny * lv; q[k][2] = c[2] + d[2] * lu;
        }
        wx_quad(b, (const float (*)[3])q, w[i].c, w[i].a, w[i].seed, (float)w[i].kind);
        if (w[i].kind == 6 && soft) for (int k = 0; k < 4; k++) {   /* a flat card: without this the rock it goes into cuts it off in a line */
            KVertex *v = &b->v[b->nv - 4 + k]; const float *M = g_st.M, zx = g_st.zs[0];
            v->a[11][0] = M[15]; v->a[11][1] = rd * 0.9f;
            v->a[12][0] = -c[2]; v->a[12][1] = zx * M[11]; v->a[12][2] = zx * M[10]; v->a[12][3] = M[14];
        }
    }
    float fl = weather_flash(g_gore_t);
    if (fl > 0.01f) {
        static const float lc[3] = { 0.72f, 0.80f, 1.0f };
        for (int k = 0; k < 4; k++) { q[k][0] = k == 1 || k == 2 ? 30.0f : -30.0f; q[k][1] = k >= 2 ? 30.0f : -30.0f; q[k][2] = -3; }
        wx_quad(b, (const float (*)[3])q, lc, fl * 0.16f, 0, 5);
    }
    static int lg = -1; if (lg < 0) lg = getenv("GT_WEATHERLOG") != NULL;
    if (lg && frame_no % 300 == 11) LOG("[weather] f%u: %d drawn of kind %d, flash %.2f\n", frame_no, n, weather_kind(), fl);
}

/* what: 1 = the blood on the floor, 2 = what is in the air (drops, weather), 3 = both. The floor goes in before the first flame,
 * the air after the last 3D draw: monsters drawn after the flame would cover the rain in front of them. */
static void gore_draw_stains(int what) {
    stain_epoch_check();
    gore_cap_end();
    if ((!gore_any() && !weather_kind()) || !g_st.rt || !g_st.zs_s || stain_failed) return;
    if (!stain_ps) {
        static char src[12000]; char ms[24] = "";
        if (g_msaa > 1) snprintf(ms, sizeof ms, "#define MS %d\n", g_msaa);
        snprintf(src, sizeof src, "%s%s", ms, stain_ps_src);
        ID3DBlob *b = compile(src, "ps_5_0");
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
        rd.DepthBias = -32; rd.SlopeScaledDepthBias = -0.5f;   /* sit on the floor without fighting it (more pulls the fronts of steps over the heroes) */
        ID3D11Device_CreateRasterizerState(dev, &rd, &stain_rs);
    }
    /* render camera 0 (camera structs at 0xBEB5E0 + i * 0x18C, get_cam_wpos 247E0): rows right' +0x04, up +0x14,
     * forward +0x24, eye +0x34. View space (the vertices the game sends) = (right', up, -forward) . (p - eye) (the
     * world is left-handed): checked on a whole frame's on-screen vertices: the floor peak lands at the players' y,
     * and the enemies' world positions land on their meshes (448 vertices within 1.5 units; 34 with x mirrored).
     * (0xBED020.. is another camera with a far eye: wrong depth.) */
    float R[12], T[3];
    gore_camera(R, T);
    static KVertex v[GORE_MAXV + (DROP_MAX + WX_MAX + 1) * 4]; static uint32_t idx[(GORE_MAXV + (DROP_MAX + WX_MAX + 1) * 4) * 3 / 2];
    GoreBatch gb = { v, idx, 0, 0, R, T };
    if (what & 1) for (int i = 0; i < g_stain_n; i++) {   /* a pool: there at once, then it spreads slowly */
        float age = (float)(g_gore_t - g_stain[i].t0), k = age < 0.25f ? age / 0.25f : 1, g = age < 4 ? 1 - age / 4 : 0;
        gore_mark(&gb, &g_stain[i], g_fit_p[i], g_stain[i].size * (0.35f + 0.65f * (1 - g * g * g)), k, 0, 0.11f);
    }
    if (what & 1) for (int i = 0; i < g_spot_n; i++) {
        double left = SPOT_LIFE - (g_gore_t - g_spot[i].t0);
        if (left > 0) gore_mark(&gb, &g_spot[i], g_fit_s[i], g_spot[i].size, left < 6 ? (float)(left / 6) : 1, 1, 0.14f);
    }
    if (what & 2) for (int i = 0; i < DROP_MAX; i++) {    /* in the air: a quad that faces the camera, stretched along the flight */
        if (!g_drop[i].land) continue;
        float t = (float)(g_gore_t - g_drop[i].t0), w[3], u[3], c[3], d[3], q[4][3];
        for (int k = 0; k < 3; k++) { w[k] = g_drop[i].p[k] + g_drop[i].v[k] * t - T[k]; u[k] = g_drop[i].v[k]; }
        w[1] -= 0.5f * GORE_G * t * t; u[1] -= GORE_G * t;
        for (int r = 0; r < 3; r++) { c[r] = R[r * 4] * w[0] + R[r * 4 + 1] * w[1] + R[r * 4 + 2] * w[2]; d[r] = R[r * 4] * u[0] + R[r * 4 + 1] * u[1] + R[r * 4 + 2] * u[2]; }
        float sp = sqrtf(d[0] * d[0] + d[1] * d[1]), rd = g_drop[i].size, ln = rd * (1.2f + (sp > 12 ? 12 : sp) * 0.10f);
        float ax = sp > 0.01f ? d[0] / sp : 0, ay = sp > 0.01f ? d[1] / sp : 1;
        for (int k = 0; k < 4; k++) {
            float lu = (k == 1 || k == 2) ? ln : -ln, lv = k >= 2 ? rd : -rd;
            q[k][0] = c[0] + ax * lu - ay * lv; q[k][1] = c[1] + ay * lu + ax * lv; q[k][2] = c[2];
        }
        gore_quad(&gb, g_drop[i].fluid, 1, 1, g_drop[i].seed, 2, NULL, q, 1, 0);
    }
    if (what & 2) wx_draw(&gb);
    uint32_t nv = gb.nv, ni = gb.ni;
    if (!ni) return;
    VSConst vc; memset(&vc, 0, sizeof vc);
    memcpy(vc.M, g_st.M, sizeof vc.M); memcpy(vc.vp, g_st.vp, sizeof vc.vp); memcpy(vc.zs, g_st.zs, sizeof vc.zs);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)vs_cb, 0, NULL, &vc, 0, 0);
    dc.vc_ok = 0;
    UINT first; INT base;
    if (!geom_push(v, nv, idx, ni, 1.0f, &first, &base)) return;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g_st.rt->rtv, g_st.zs_s->dsv_ro);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &g_st.zs_s->srv);
    D3D11_VIEWPORT vpt = {0, 0, (float)g_st.rt->hw, (float)g_st.rt->hh, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vpt);
    float bf[4] = {0};
    ID3D11DeviceContext_OMSetBlendState(ctx, stain_bs, bf, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, stain_ds, 0);
    ID3D11DeviceContext_RSSetState(ctx, stain_rs);
    UINT stride = sizeof(KVertex), voff = 0;
    ID3D11DeviceContext_IASetInputLayout(ctx, layout);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vbuf, &stride, &voff);
    ID3D11DeviceContext_IASetIndexBuffer(ctx, ibuf, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &vs_cb);
    ID3D11DeviceContext_PSSetShader(ctx, stain_ps, NULL, 0);
    ID3D11DeviceContext_DrawIndexed(ctx, ni, first, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &none);
    ip_rec_stain(g_st.rt, v, nv, ni, first, base, &vc, stain_ps, stain_bs, stain_ds, stain_rs);
    g_st.rt->dirty = 1;
    static int logged;
    if (getenv("GT_GORELOG") && logged++ < 3)
        LOG("[gore] f%u %u stains drawn, first view %.1f %.1f %.1f\n", frame_no, ni / 6, v[0].a[0][0], v[0].a[0][1], v[0].a[0][2]);
}

/* GT_STAINTEST=x,y,z (test aid): 5 x 5 pools, 6 units apart, around that point, once per level; GT_GORELOG then logs every
 * frame whose stains were drawn another way than the frame before (place in the frame, projection). */
static void stain_test(void) {
    extern int g_level_epoch; static int epoch = -1, on = -1; static float p[3];
    if (on < 0) { const char *e = getenv("GT_STAINTEST"); on = e && sscanf(e, "%f,%f,%f", &p[0], &p[1], &p[2]) == 3; }
    if (!on || epoch == g_level_epoch || RD32(0xBD4D60u) != 0x4010u) return;
    epoch = g_level_epoch;
    for (int i = 0; i < 25; i++) gpu_gore_stain(p[0] + (i % 5 - 2) * 6.0f, p[1], p[2] + (i / 5 - 2) * 6.0f, 2.5f, i % 3);
    LOG("[gore] test stains around %.1f %.1f %.1f, frame %u\n", p[0], p[1], p[2], frame_no);
}

/* per draw (before the effects pass hook): keep the projection of the frame's biggest depth-writing 3D draw; at the first 2D draw after the 3D
 * scene, draw the stains. Returns 1 when the render targets were changed (the caller binds its own again). */
/* Is this draw a piece of the level? Heroes, monsters, things and sprites are small; 12 units is twice a troll. */
static float g_gore_ext[3];      /* its size, for the log */
static int gore_level_draw(const KVertex *v, uint32_t nv) {
    if (g_hdm_vn) return 0;
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (uint32_t i = 0; i < nv; i++) for (int k = 0; k < 3; k++) { float x = v[i].a[0][k]; if (x < lo[k]) lo[k] = x; if (x > hi[k]) hi[k] = x; }
    for (int k = 0; k < 3; k++) g_gore_ext[k] = hi[k] - lo[k];
    { static int lg = -1; static float big; if (lg < 0) lg = getenv("GT_GORELOG") != NULL;   /* how near the small things come to the limit */
      float m = fmaxf(g_gore_ext[0], fmaxf(g_gore_ext[1], g_gore_ext[2]));
      if (lg && m <= 12 && m > big + 0.25f) { big = m; LOG("[gore] f%u biggest small draw after the flames: %.1f %.1f %.1f, %u vertices\n", frame_no, g_gore_ext[0], g_gore_ext[1], g_gore_ext[2], nv); } }
    return hi[0] - lo[0] > 12 || hi[1] - lo[1] > 12 || hi[2] - lo[2] > 12;
}
static int gore_on_draw(const KVertex *v, uint32_t nv) {
    if (!gore_any() && !weather_kind()) return 0;
    if (g_st.frame != frame_no) { g_st.frame = frame_no; g_st.persp = 0; g_st.done = 0; g_st.best_nv = 0; }
    if (!cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return 0;
    float M[16];
    memcpy(M, g_comp, sizeof M);
    if (M[12] * M[12] + M[13] * M[13] + M[14] * M[14] > 1e-12f) {
        /* Flames, sparks and glows (added light, no depth) come last: the stains go in before the first of them, or they would
         * cover the fire that stands in a pool. Should the world go on after it (seen in no level yet), the stains would be
         * painted over: from then on that level gets them at the end of the frame (flip_impl). */
        extern int g_item_draw;      /* hditems.h: a world item and its glint come anywhere among the solid things: they say nothing about the order */
        if (!g_item_draw) {   extern int g_level_epoch; int zw = (KREG(K_DEPTH_TEST_EN) & 1) && (KREG(K_DEPTH_MASK) & 1);
            /* Only the level itself paints over the stains. Monsters and sprites come after the first flame in every level: any of them
             * used to put the blood at the end for the rest of the level, over the fire (GitHub #23). GT_STAINLATE=1: as it was. */
            static int old = -1; if (old < 0) old = getenv("GT_STAINLATE") != NULL;
            if (zw && g_st.done == 2 && g_st.no_early != g_level_epoch + 1 && !old && !gore_level_draw(v, nv)) zw = 0;
            if (g_st.done == 2 && zw && getenv("GT_GORELOG") && g_st.no_early != g_level_epoch + 1)
                LOG("[gore] f%u LATE from now on: draw %d after the stains (at %d) writes depth, size %.1f %.1f %.1f, %u vertices, blend %X %X/%X, picture %08X\n", frame_no, g_st.persp, g_st.at, g_gore_ext[0], g_gore_ext[1], g_gore_ext[2], nv, KREG(K_BLEND_EN), KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), KREG(K_TEX_OFFSET(0)));
            if (g_st.done == 2 && zw) g_st.no_early = g_level_epoch + 1;
            if (!g_st.done && cur_zs && !zw && (KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_DFACTOR) == 1 && g_st.no_early != g_level_epoch + 1 &&
                g_st.persp >= 8 && g_st.best_nv && cur_rt == g_st.rt) {
                g_st.done = 2; g_st.at = g_st.persp; g_st.nv2d = 0;
                gore_draw_stains(1);
                g_st.persp++;
                return 1;
            }
        }
        if (cur_zs) g_st.persp++;
        {   static int lo = -1; static char b[900]; static int bn, run, kind; static uint32_t bf;   /* GT_GORELOG: O solid, W blended + depth write, B blended, A added light */
            if (lo < 0) lo = getenv("GT_GORELOG") != NULL;
            if (lo && frame_no % 120 == 0) {
                int k = !(KREG(K_BLEND_EN) & 1) ? 'O' : KREG(K_BLEND_DFACTOR) == 1 ? 'A' : (KREG(K_DEPTH_MASK) & 1) ? 'W' : 'B';
                if (bf != frame_no) { bf = frame_no; bn = run = 0; kind = k; }
                if (k != kind) { if (bn < 860) bn += snprintf(b + bn, sizeof b - bn, "%c%d ", kind, run); kind = k; run = 0; }
                run++;
            } else if (lo && bn && bf + 1 == frame_no) { LOG("[gore] f%u order %s%c%d\n", bf, b, kind, run); bn = 0; }
        }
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
    { static int lg = -1; if (lg < 0) lg = getenv("GT_GORELOG") != NULL;
      if (lg && frame_no % 300 == 7 && !g_st.done) LOG("[gore] f%u 2D draw: persp %d best %d rt %p/%p %dx%d lit %d applied %d\n", frame_no, g_st.persp, g_st.best_nv,
                                                     (void *)cur_rt, (void *)g_st.rt, cur_rt ? cur_rt->w : 0, cur_rt ? cur_rt->h : 0, g_fx.lit, g_fx.applied); }
    if (g_st.done == 1 || g_st.persp < 8 || !g_st.best_nv || cur_rt != g_st.rt) return 0;
    int what = g_st.done == 2 ? 2 : 3;       /* 2: the floor's blood is in already */
    g_st.done = 1; g_st.at = g_st.persp; g_st.nv2d = nv;
    { static int lg2 = -1; static float lm[4]; static uint32_t nl; if (lg2 < 0) lg2 = getenv("GT_GORELOG") != NULL;
      float m4[4] = { g_st.M[0], g_st.M[5], g_st.M[10], g_st.M[11] };
      if (lg2 && nl < 4000 && memcmp(lm, m4, sizeof m4)) { nl++; memcpy(lm, m4, sizeof m4);
          LOG("[gore] f%u stains drawn after %d 3D draws, biggest %d, M %.4g %.4g %.6g %.6g / %.4g %.4g, z first row %.4g %.4g\n", frame_no, g_st.persp, g_st.best_nv,
              m4[0], m4[1], m4[2], m4[3], g_st.M[14], g_st.M[15], g_st.M[8], g_st.M[9]); } }
    gore_draw_stains(what);
    return 1;
}

/* GT_FX (Lighting: launcher, RECOMP SETTINGS): 0 off, 1 screen-space shadows and occlusion, 2 ray traced (falls back to 1),
 * 3 path traced = 2 with the bounced light (GT_RTGI percent, then 100 unless it is set; with 2 it is 0 unless set) */
static void fx_mode(void) {
    const char *e = getenv("GT_FX");
    g_fx.lit = e && (*e == '1' || *e == '2' || *e == '3');
    const char *f = getenv("GT_FOG");
    g_fx.fog = f && *f >= '1' && *f <= '3' ? *f - '0' : 0;
    { const char *lv = getenv("GT_FOGLIVE"); g_fx.live = g_fx.fog == 3 ? lv ? (float)atof(lv) / 100 : 1.0f : 0; if (!(g_fx.live >= 0)) g_fx.live = 0; if (g_fx.live > 1.5f) g_fx.live = 1.5f; }
    g_fx.on = g_fx.lit || g_fx.fog;
    g_fx.rt = e && (*e == '2' || *e == '3');
    const char *gi = getenv("GT_RTGI");     /* bounced light: percent, below 0 = in the right half of the picture only */
    g_fx.gi = gi ? (float)atof(gi) / 100 : e && *e == '3' ? 1.0f : 0;
    const char *pb = getenv("GT_PBR");      /* materials: 1 on (Enhanced or Ray traced lighting) */
    g_fx.pbr = pb && *pb == '1';
    const char *rf = getenv("GT_REFLECT");  /* reflections on water: 1 on (the same) */
    g_wt.on = rf && *rf == '1'; g_wt.log = getenv("GT_REFLECTLOG") ? (atoi(getenv("GT_REFLECTLOG")) > 1 ? 2 : 1) : 0;   /* 2: the counts every frame */
    { const char *ra = getenv("GT_REFLECTANIM"); g_wt.need_anim = !(ra && *ra == '0'); }
    g_wt.amt = getenv("GT_REFLECTAMT") ? (float)atof(getenv("GT_REFLECTAMT")) / 100 : 1;
    g_wt.ripple = getenv("GT_REFLECTRIPPLE") ? (float)atof(getenv("GT_REFLECTRIPPLE")) / 100 : 1;
    g_wt.reach = getenv("GT_REFLECTREACH") ? (float)atof(getenv("GT_REFLECTREACH")) : 70;
    g_wt.rt = getenv("GT_REFLECTRT") ? atoi(getenv("GT_REFLECTRT")) : 1;        /* 2: in the right half of the picture only */
    g_wt.dark = getenv("GT_REFLECTDARK") ? (float)atof(getenv("GT_REFLECTDARK")) / 100 : 0.8f;
    { float e = getenv("GT_REFLECTTRI") ? (float)atof(getenv("GT_REFLECTTRI")) : 10; g_wt.tri2 = e * e; }
    const char *sm = getenv("GT_SMOOTH");   /* smooth shading: 1 on (the same) */
    g_fx.smooth = g_sm.on = sm && *sm == '1'; g_sm.log = getenv("GT_SMOOTHLOG") != NULL;
    float ang = getenv("GT_SMOOTHANGLE") ? (float)atof(getenv("GT_SMOOTHANGLE")) : 62.0f;
    g_fx.view = getenv("GT_FXVIEW") ? atoi(getenv("GT_FXVIEW")) : 0;   /* here too: GT_CYCLE can change it */
    g_fx.form = getenv("GT_SMOOTHFORM") ? (float)atof(getenv("GT_SMOOTHFORM")) / 100 : 1.0f;
    { float t = getenv("GT_SMOOTHTRI") ? (float)atof(getenv("GT_SMOOTHTRI")) : 6.0f; g_sm.tri2 = t * t; }
    g_sm.cosc = cosf((ang < 1 ? 1 : ang > 179 ? 179 : ang) * 0.0174532925f);
}

/* The title screen and its menus (game mode 8009) are flat pictures put together from 3D pieces close to the camera: the beams and
 * haze of the fog lay over them as grey streaks, and bloom and lights washed the logo out. No scene effects there. */
static int fx_menu(void) { return RD32(0xBD4D60u) == 0x8009u; }

static int fx_on_draw(const KVertex *v, uint32_t nv) {
    if (!g_fx.env) {
        g_fx.env = 1;
        fx_mode();
        g_fx.log = getenv("GT_FXLOG") ? (atoi(getenv("GT_FXLOG")) == 2 ? 2 : 1) : 0;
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
        /* bounced light (its strength: fx_mode): GT_RTGIRAYS (4), GT_RTGIREACH world units (25) */
        g_fx.gi_rays = getenv("GT_RTGIRAYS") ? atoi(getenv("GT_RTGIRAYS")) : 4;
        g_fx.gi_reach = getenv("GT_RTGIREACH") ? (float)atof(getenv("GT_RTGIREACH")) : 25.0f;
        /* what sends light into it: lava and the like GT_RTGIEMIT percent of their colour (300), the lamps on what a bounce ray
         * hits GT_RTGILAMPS percent (100); 0 = not. GT_RTGISRC=2: both in the right half of the picture only, 3: in every second band of 64 pixels (to compare) */
        g_fx.gi_emit = getenv("GT_RTGIEMIT") ? (float)atof(getenv("GT_RTGIEMIT")) / 100 : 3.0f;
        g_fx.gi_lamps = getenv("GT_RTGILAMPS") ? (float)atof(getenv("GT_RTGILAMPS")) / 100 : 1.0f;
        g_fx.gi_split = getenv("GT_RTGISRC") ? atoi(getenv("GT_RTGISRC")) - 1 : 0;
        if (g_fx.gi_split < 0 || g_fx.gi_split > 2) g_fx.gi_split = 0;
        /* GT_RTGIBOUNCES: surfaces a ray visits (2; 1 = as before; -2: only what comes after the first, to look at), GT_RTGIACC: share of the new frame in the history, percent
         * (12; 100 = no history). GT_RTGIBNC / GT_RTGIACCS = 2 / 3: the second bounce / the history in the right half / in bands
         * only. GT_FXVIEW=20: where the history was kept (green) or not (red). GT_RTGITEST=1: the history pass without rays (Linux) */
        g_fx.gi_bounces = getenv("GT_RTGIBOUNCES") ? atoi(getenv("GT_RTGIBOUNCES")) : 2;
        if (!g_fx.gi_bounces) g_fx.gi_bounces = 1; if (g_fx.gi_bounces > 4) g_fx.gi_bounces = 4; if (g_fx.gi_bounces < -4) g_fx.gi_bounces = -4;
        g_fx.gi_acc = getenv("GT_RTGIACC") ? (float)atof(getenv("GT_RTGIACC")) / 100 : 0.12f;
        if (!(g_fx.gi_acc >= 0.02f)) g_fx.gi_acc = 0.02f; if (g_fx.gi_acc > 1) g_fx.gi_acc = 1;
        g_fx.gi_bsplit = getenv("GT_RTGIBNC") ? atoi(getenv("GT_RTGIBNC")) - 1 : 0; if (g_fx.gi_bsplit < 0 || g_fx.gi_bsplit > 2) g_fx.gi_bsplit = 0;
        g_fx.gi_asplit = getenv("GT_RTGIACCS") ? atoi(getenv("GT_RTGIACCS")) - 1 : 0; if (g_fx.gi_asplit < 0 || g_fx.gi_asplit > 2) g_fx.gi_asplit = 0;
        g_fx.gi_test = getenv("GT_RTGITEST") != NULL;
        g_fx.sun = getenv("GT_RTSUN") ? (float)atof(getenv("GT_RTSUN")) / 100 : 0.45f;
        g_fx.sun_reach = getenv("GT_RTSUNREACH") ? (float)atof(getenv("GT_RTSUNREACH")) : 30.0f;
        g_fx.lmax = getenv("GT_FXLMAX") ? (float)atof(getenv("GT_FXLMAX")) : 16.0f;
    }
    if (!g_fx.on || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480 || fx_menu()) return 0;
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
    ip_rec_fx();
    return 1;
}

static int g_cycling;   /* GT_CYCLE (debug) is on: the effect settings are read again at each change */
static void fx_on_flip(Surface *s) {
    static int gen = -1; extern int g_rs_gen;
    {   /* GT_PBRFLIP=N (test): materials on and off every N frames, as the menu does */
        static int fl = -1; if (fl < 0) { const char *e = getenv("GT_PBRFLIP"); fl = e ? atoi(e) : 0; }
        if (fl > 0 && g_fx.env && frame_no % fl == 0) { g_fx.pbr = !g_fx.pbr; LOG("[pbr] %s at frame %u\n", g_fx.pbr ? "on" : "off", frame_no); }
        static int rfl = -1; if (rfl < 0) { const char *e = getenv("GT_REFLECTFLIP"); rfl = e ? atoi(e) : 0; }   /* the same for reflections */
        static int rtf = -1; if (rtf < 0) { const char *e = getenv("GT_REFLECTRTFLIP"); rtf = e ? atoi(e) : 0; }   /* and for their traced rays */
        if (rtf > 0 && frame_no % rtf == 0) g_wt.rt = !g_wt.rt;
        if (rfl > 0 && g_fx.env && frame_no % rfl == 0) { g_wt.on = !g_wt.on; LOG("[fx] reflections %s at frame %u\n", g_wt.on ? "on" : "off", frame_no); }
        static int sf = -1; if (sf < 0) { const char *e = getenv("GT_SMOOTHFLIP"); sf = e ? atoi(e) : 0; }   /* the same for smooth shading */
        if (sf > 0 && g_fx.env && frame_no % sf == 0) { g_fx.smooth = g_sm.on = !g_sm.on; LOG("[fx] smooth %s at frame %u\n", g_sm.on ? "on" : "off", frame_no); }
    }
    if (gen != g_rs_gen) {      /* changed in game: from the next frame on */
        if (gen >= 0 && g_fx.env) {
            fx_mode();
            g_fx.applied = g_fx.persp = g_fx.ortho = g_fx.late_fog = 0; g_fx.scene = NULL; g_fx.zs = NULL;
            rt_vk_frame(frame_no + 1);
            if (g_cycling) g_fx.env = 0;
            gen = g_rs_gen;
            return;
        }
        gen = g_rs_gen;
    }
    if (!g_fx.on) return;
    if (!g_fx.applied && g_fx.persp >= 8 && s == g_fx.scene) { fx_apply(g_fx.scene, g_fx.zs); ip_rec_fx(); }
    rt_vk_frame(frame_no + 1);
    if (g_fx.log && frame_no % 300 == 150) {
        LOG("[fx] f%u: %d 3D draws, %d 2D draws, order %s%c%d; camera f %.1f %.1f centre %.1f %.1f zA %.4g zB %.4g\n", frame_no,
            g_fx.persp, g_fx.ortho, g_fx.order, g_fx.last_kind ? 'P' : 'O', g_fx.run, g_fx.cam[0], g_fx.cam[1], g_fx.cam[2],
            g_fx.cam[3], g_fx.zA, g_fx.zB);
        LOG("[fx] f%u: w of the sampled vertices %.2f to %.2f\n", frame_no, g_fx.wmin, g_fx.wmax);
    }
    g_fx.late_n = g_fx.add_n = 0; g_fx.wmin = g_fx.wmax = 0; g_fx.nl = 0;
    g_sm.nq = g_sm.nt = g_sm.have = g_sm.skipped = g_rs_sm.n = 0;
    g_wt.nq = g_wt.nt = g_wt.have = 0;
    if (g_fx.late_fog) { ID3D11ShaderResourceView *none = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &none); g_fx.late_fog = 0; }
    g_fx.persp = g_fx.ortho = g_fx.applied = g_fx.best_nv = g_fx.have_cam = 0;
    g_fx.order_n = 0; g_fx.order[0] = 0; g_fx.run = 0;
    g_fx.scene = NULL; g_fx.zs = NULL;
}

/* ---------------- init ---------------- */

#ifdef _WIN32
static int display_hz(void); static int blur_on(void);
static void pc_lock(void) { if (g_pc.cs_ok) EnterCriticalSection(&g_pc.cs); }
static void pc_unlock(void) { if (g_pc.cs_ok) LeaveCriticalSection(&g_pc.cs); }
static void pc_clear_queue(void) {   /* under the lock */
    for (; g_pc.qn; g_pc.qn--, g_pc.qh = (g_pc.qh + 1) % PC_Q) g_pc.slot[g_pc.q[g_pc.qh]].busy--;
}
/* The pacer's own device, swap chain and window. With one device the pictures' copies wait in the same command queue
 * as the game's drawing: with Ray traced lighting the graphics card works through a frame for 10 ms and more, and the
 * pictures of those refreshes came out together afterwards (240 Hz screen: about 200 of 1,200 refreshes without a
 * picture, Present blocked over 2 ms hundreds of times; with lighting effects off 0). A second device has a queue of
 * its own, which Windows runs between the game's work. Its swap chain needs a window of its own: a disabled child
 * (mouse and keys go to the game's window) over the whole client area while the pacer runs. The slots are shared
 * textures; a slot is shown only when the game's device has finished drawing it (an event query). GT_PC2=0: the old
 * way, on the game's swap chain. */
static struct {
    int ok; ID3D11Device *dev; ID3D11DeviceContext *dctx; IDXGISwapChain *swap; HWND wnd;
    ID3D11Texture2D *tex[PC_SLOTS]; HANDLE from[PC_SLOTS]; UINT w, h, cw, ch; DXGI_FORMAT fmt;
} g_p2;
static void pc_slot_free(int i) {
    if (g_pc.slot[i].q) ID3D11Query_Release(g_pc.slot[i].q);
    if (g_pc.slot[i].rtv) ID3D11RenderTargetView_Release(g_pc.slot[i].rtv);
    if (g_pc.slot[i].tex) ID3D11Texture2D_Release(g_pc.slot[i].tex);
    memset(&g_pc.slot[i], 0, sizeof g_pc.slot[i]);
}
static void p2_open(void) {   /* on the game's thread (pc_start) */
    memset(&g_p2, 0, sizeof g_p2);
    const char *e = getenv("GT_PC2");
    if (e && *e == '0') return;
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL;
    if (FAILED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd))) return;
    HRESULT hr = IDXGIDevice_GetAdapter(xd, &ad);
    IDXGIDevice_Release(xd);
    if (FAILED(hr)) return;
    hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &g_p2.dev, NULL, &g_p2.dctx);
    IDXGIAdapter_Release(ad);
    if (FAILED(hr)) { LOG("[ip] second device failed %08lX, one device\n", hr); return; }
    RECT r; GetClientRect(g_hwnd, &r);
    g_p2.cw = (UINT)r.right; g_p2.ch = (UINT)r.bottom;
    DWORD_PTR res = 0;   /* the window lives on another thread: it makes the child (wndproc), half a second at most */
    if (SendMessageTimeoutW(g_hwnd, WM_APP + 77, 0, 0, SMTO_ABORTIFHUNG, 500, &res)) g_p2.wnd = (HWND)res;
    if (!g_p2.wnd) { ID3D11DeviceContext_Release(g_p2.dctx); ID3D11Device_Release(g_p2.dev); memset(&g_p2, 0, sizeof g_p2); LOG("[ip] second device: no window, one device\n"); return; }
    g_p2.ok = 1;
    LOG("[ip] pictures shown by a second device (own queue)\n");
}
static void p2_close(void) {   /* on the game's thread, the pacer thread has ended */
    for (int i = 0; i < PC_SLOTS; i++) if (g_p2.tex[i]) ID3D11Texture2D_Release(g_p2.tex[i]);
    if (g_p2.swap) IDXGISwapChain_Release(g_p2.swap);
    if (g_p2.dctx) { ID3D11DeviceContext_ClearState(g_p2.dctx); ID3D11DeviceContext_Release(g_p2.dctx); }
    if (g_p2.dev) ID3D11Device_Release(g_p2.dev);
    DWORD_PTR res;   /* waited for: whoever takes over the picture finds the window free */
    if (g_p2.wnd) SendMessageTimeoutW(g_hwnd, WM_APP + 78, (WPARAM)g_p2.wnd, 0, SMTO_ABORTIFHUNG, 500, &res);
    memset(&g_p2, 0, sizeof g_p2);
}
/* Pacer thread, under the lock: slot k onto the second device's swap chain. 1 = presented. */
static int p2_show(int k) {
    RECT r;
    if (GetClientRect(g_hwnd, &r) && ((UINT)r.right != g_p2.cw || (UINT)r.bottom != g_p2.ch) && r.right > 0 && r.bottom > 0) {   /* the window changed size */
        g_p2.cw = (UINT)r.right; g_p2.ch = (UINT)r.bottom;
        SetWindowPos(g_p2.wnd, NULL, 0, 0, r.right, r.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }
    UINT w = g_pc.slot[k].w, h = g_pc.slot[k].h; DXGI_FORMAT fmt = g_pc.slot[k].fmt;
    if (!g_pc.slot[k].sh) return 0;
    if (g_p2.from[k] != g_pc.slot[k].sh) {
        if (g_p2.tex[k]) { ID3D11Texture2D_Release(g_p2.tex[k]); g_p2.tex[k] = NULL; }
        g_p2.from[k] = NULL;
        if (FAILED(ID3D11Device_OpenSharedResource(g_p2.dev, g_pc.slot[k].sh, &IID_ID3D11Texture2D, (void **)&g_p2.tex[k]))) return 0;
        g_p2.from[k] = g_pc.slot[k].sh;
    }
    if (!g_p2.swap || g_p2.w != w || g_p2.h != h || g_p2.fmt != fmt) {
        HRESULT hr = E_FAIL;
        if (g_p2.swap && g_p2.fmt == fmt) hr = IDXGISwapChain_ResizeBuffers(g_p2.swap, 0, w, h, fmt, 0);
        else {
            if (g_p2.swap) { IDXGISwapChain_Release(g_p2.swap); g_p2.swap = NULL; }
            IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; IDXGIFactory *fac = NULL;
            if (SUCCEEDED(ID3D11Device_QueryInterface(g_p2.dev, &IID_IDXGIDevice, (void **)&xd))) {
                if (SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad))) {
                    if (SUCCEEDED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&fac))) {
                        DXGI_SWAP_CHAIN_DESC sd = {0};
                        sd.BufferCount = 3; sd.BufferDesc.Width = w; sd.BufferDesc.Height = h; sd.BufferDesc.Format = fmt;
                        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = g_p2.wnd; sd.SampleDesc.Count = 1;
                        sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                        hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)g_p2.dev, &sd, &g_p2.swap);
                        if (SUCCEEDED(hr)) IDXGIFactory_MakeWindowAssociation(fac, g_p2.wnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
                        IDXGIFactory_Release(fac);
                    }
                    IDXGIAdapter_Release(ad);
                }
                IDXGIDevice_Release(xd);
            }
            IDXGISwapChain3 *s3 = NULL;
            if (SUCCEEDED(hr) && fmt == DXGI_FORMAT_R16G16B16A16_FLOAT && SUCCEEDED(IDXGISwapChain_QueryInterface(g_p2.swap, &IID_IDXGISwapChain3, (void **)&s3))) {
                IDXGISwapChain3_SetColorSpace1(s3, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);   /* scRGB, as the game's HDR swap chain */
                IDXGISwapChain3_Release(s3);
            }
        }
        if (FAILED(hr)) { static int once; if (!once++) LOG("[ip] second device: swap chain %ux%u failed %08lX\n", w, h, hr); return 0; }
        g_p2.w = w; g_p2.h = h; g_p2.fmt = fmt;
    }
    ID3D11Texture2D *bb = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(g_p2.swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 0;
    ID3D11DeviceContext_CopyResource(g_p2.dctx, (ID3D11Resource *)bb, (ID3D11Resource *)g_p2.tex[k]);
    ID3D11Texture2D_Release(bb);
    IDXGISwapChain_Present(g_p2.swap, 0, 0);
    return 1;
}
static DWORD WINAPI pc_thread(void *arg) {
    (void)arg;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    int tick = 0, every = getenv("GT_PCVB") ? atoi(getenv("GT_PCVB")) : 1;   /* test: a picture every N refreshes (2: 72 Hz on a 144 Hz screen) */
    if (every < 1 || every > 4) every = 1;
    int every0 = every;
    while (g_pc.run) {
        every = every0 * (g_pc.div > 1 ? g_pc.div : 1);
        IDXGIOutput *o = NULL;
        pc_lock();
        if (swap && (!g_pc.out || tick % 300 == 0)) {   /* the screen the window is on now */
            IDXGIOutput *n = NULL;
            if (SUCCEEDED(IDXGISwapChain_GetContainingOutput(swap, &n))) { if (g_pc.out) IDXGIOutput_Release(g_pc.out); g_pc.out = n; }
        }
        if ((o = g_pc.out) != NULL) IDXGIOutput_AddRef(o);
        pc_unlock();
        tick++;
        static int test_hz = -1;   /* GT_PCHZ=N (test): a clock of N Hz instead of the screen's refreshes (240 on a slower screen) */
        if (test_hz < 0) test_hz = getenv("GT_PCHZ") ? atoi(getenv("GT_PCHZ")) : 0;
        if (test_hz > 0) {
            static LONGLONG next;
            LARGE_INTEGER n; QueryPerformanceCounter(&n);
            LONGLONG step = f.QuadPart * every / test_hz;
            if (!next || n.QuadPart > next + 8 * step) next = n.QuadPart;
            next += step;
            while (n.QuadPart < next) { if ((next - n.QuadPart) * 1000 / f.QuadPart >= 2) Sleep(1); else YieldProcessor(); QueryPerformanceCounter(&n); }
        } else
        for (int v = 0; v < every; v++)
            if (!o || FAILED(IDXGIOutput_WaitForVBlank(o))) { Sleep(g_pc.period > 1 ? (DWORD)(g_pc.period / every) : 7); }
        if (o) IDXGIOutput_Release(o);
        LARGE_INTEGER tw0 = t0;
        QueryPerformanceCounter(&t1);
        double dt = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
        t0 = t1;
        (void)tw0;
        {   /* the refresh period: the median of the last 15 waits (a late wake-up does not count; a new screen does within 8) */
            static double h[15]; static int hn, init;
            if (!init) { for (int i = 0; i < 15; i++) h[i] = g_pc.period; init = 1; }
            if (dt > g_pc.period * 1.5 && dt < g_pc.period * 4) g_pc.late += (uint32_t)(dt / g_pc.period + 0.5) - 1;
            if (dt > 1 && dt < 50) h[hn++ % 15] = dt;
            double c[15]; memcpy(c, h, sizeof c);
            for (int i = 1; i < 15; i++) for (int j = i; j > 0 && c[j - 1] > c[j]; j--) { double x = c[j]; c[j] = c[j - 1]; c[j - 1] = x; }
            g_pc.period = c[7];
        }
        LARGE_INTEGER tl0, tl1, tl2; QueryPerformanceCounter(&tl0);
        pc_lock();
        QueryPerformanceCounter(&tl1);
        while (g_pc.qn > (g_pc.keep ? g_pc.keep : 5)) { g_pc.slot[g_pc.q[g_pc.qh]].busy--; g_pc.qh = (g_pc.qh + 1) % PC_Q; g_pc.qn--; g_pc.drop++; }   /* behind: catch up */
        if (swap && g_pc.qn && g_p2.ok) {
            int k = g_pc.q[g_pc.qh];
            /* drawn yet? (the game's device; asking does not flush) Not: the picture on the screen stays one more refresh */
            if (g_pc.slot[k].q && ID3D11DeviceContext_GetData(ctx_raw, (ID3D11Asynchronous *)g_pc.slot[k].q, NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) { g_pc.notready++; g_pc.w_bad++; }
            else {
                g_pc.qh = (g_pc.qh + 1) % PC_Q; g_pc.qn--;
                LARGE_INTEGER c1, c2; QueryPerformanceCounter(&c1);
                if (p2_show(k)) g_pc.shown++;
                QueryPerformanceCounter(&c2);
                { double pr = (double)(c2.QuadPart - c1.QuadPart) * 1000.0 / f.QuadPart; g_pc.t_pres += pr; if (pr > 2.0) g_pc.n_slow++; }
                g_pc.slot[k].busy--;
            }
        } else if (swap && g_pc.qn) {
            int k = g_pc.q[g_pc.qh];
            g_pc.qh = (g_pc.qh + 1) % PC_Q; g_pc.qn--;
            ID3D11Texture2D *bb = NULL;
            if (SUCCEEDED(IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) {
                D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
                if (d.Width == g_pc.slot[k].w && d.Height == g_pc.slot[k].h && d.Format == g_pc.slot[k].fmt) {
                    LARGE_INTEGER c0, c1, c2; QueryPerformanceCounter(&c0);
                    ID3D11DeviceContext_CopyResource(ctx_raw, (ID3D11Resource *)bb, (ID3D11Resource *)g_pc.slot[k].tex);
                    ID3D11Texture2D_Release(bb);
                    QueryPerformanceCounter(&c1);
                    SWAP_PRESENT(swap);
                    QueryPerformanceCounter(&c2);
                    g_pc.t_copy += (double)(c1.QuadPart - c0.QuadPart) * 1000.0 / f.QuadPart;
                    { double pr = (double)(c2.QuadPart - c1.QuadPart) * 1000.0 / f.QuadPart; g_pc.t_pres += pr; if (pr > 2.0) g_pc.n_slow++; }
                    g_pc.shown++;
                } else ID3D11Texture2D_Release(bb);
            }
            g_pc.slot[k].busy--;
        } else g_pc.repeat++;
        QueryPerformanceCounter(&tl2);
        {
            double a = (double)(tl1.QuadPart - tl0.QuadPart) * 1000.0 / f.QuadPart, b = (double)(tl2.QuadPart - tl1.QuadPart) * 1000.0 / f.QuadPart;
            g_pc.t_lock += a; g_pc.t_work += b; g_pc.t_n++; g_pc.w_n++;
            if (a > g_pc.m_lock) g_pc.m_lock = a;
            if (b > g_pc.m_work) g_pc.m_work = b;
        }
        pc_unlock();
    }
    return 0;
}
static void pc_start(void) {
    if (!g_pc.cs_ok) { InitializeCriticalSection(&g_pc.cs); g_pc.cs_ok = 1; }
    ID3D10Multithread *mt = NULL;   /* the pacer copies and presents on the same context: every call one at a time */
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&mt))) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE); ID3D10Multithread_Release(mt);
    } else LOG("[ip] no multithread protection\n");
    if (g_pc.period < 1) g_pc.period = 1000.0 / display_hz();
    g_pc.ph = 0; g_pc.fdt = 0; g_pc.last.QuadPart = 0;
    g_pc.div = 1; g_pc.good = 0; g_pc.w_n = g_pc.w_bad = 0;
    p2_open();
    g_pc.run = 1;
    g_pc.th = CreateThread(NULL, 0, pc_thread, NULL, 0, NULL);
    if (g_pc.th) SetThreadPriority(g_pc.th, THREAD_PRIORITY_TIME_CRITICAL);
    LOG("[ip] pacer on: screen %.2f Hz\n", 1000.0 / g_pc.period);
}
static void pc_stop(void) {
    g_pc.run = 0;
    if (g_pc.th) { WaitForSingleObject(g_pc.th, 1000); CloseHandle(g_pc.th); g_pc.th = NULL; }
    pc_clear_queue();
    if (g_pc.out) { IDXGIOutput_Release(g_pc.out); g_pc.out = NULL; }
    p2_close();
    for (int i = 0; i < PC_SLOTS; i++) pc_slot_free(i);
    if (g_pc.real && !g_hdr.on) {
        if (g_hdr.real_srv) { ID3D11ShaderResourceView_Release(g_hdr.real_srv); g_hdr.real_srv = NULL; g_hdr.srv_of = NULL; }
        ID3D11Texture2D_Release(g_pc.real); g_pc.real = NULL;
    }
    LOG("[ip] pacer off\n");
}
/* A free slot of the back buffer's size, reserved (busy 1). Without one the oldest waiting pictures go. */
static int pc_take(void) {
    pc_lock();
    for (;;) {
        for (int n = 0; n < PC_SLOTS; n++) {
            int i = (g_pc.next + n) % PC_SLOTS;
            if (g_pc.slot[i].busy) continue;
            DXGI_FORMAT fmt = g_hdr.on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
            if (!g_pc.slot[i].tex || g_pc.slot[i].w != bb_w || g_pc.slot[i].h != bb_h || g_pc.slot[i].fmt != fmt) {
                pc_slot_free(i);
                D3D11_TEXTURE2D_DESC d = {bb_w, bb_h, 1, 1, fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, g_p2.ok ? D3D11_RESOURCE_MISC_SHARED : 0};
                if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_pc.slot[i].tex)) ||
                    FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g_pc.slot[i].tex, NULL, &g_pc.slot[i].rtv))) { pc_unlock(); return -1; }
                g_pc.slot[i].w = bb_w; g_pc.slot[i].h = bb_h; g_pc.slot[i].fmt = fmt;
                if (g_p2.ok) {   /* the handle the second device opens it with, and the "drawn" signal */
                    IDXGIResource *res = NULL; D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
                    if (SUCCEEDED(ID3D11Texture2D_QueryInterface(g_pc.slot[i].tex, &IID_IDXGIResource, (void **)&res))) {
                        IDXGIResource_GetSharedHandle(res, &g_pc.slot[i].sh); IDXGIResource_Release(res);
                    }
                    ID3D11Device_CreateQuery(dev, &qd, &g_pc.slot[i].q);
                }
            }
            g_pc.slot[i].busy = 1; g_pc.next = (i + 1) % PC_SLOTS;
            pc_unlock();
            return i;
        }
        if (!g_pc.qn) { pc_unlock(); return -1; }
        g_pc.slot[g_pc.q[g_pc.qh]].busy--; g_pc.qh = (g_pc.qh + 1) % PC_Q; g_pc.qn--; g_pc.drop++;
    }
}
/* The times of this frame's pictures: one every refresh, a running phase so the steps stay even. */
static int pc_times(float *ts) {
    LARGE_INTEGER now;
    if (!g_pc.f.QuadPart) QueryPerformanceFrequency(&g_pc.f);
    QueryPerformanceCounter(&now);
    double dt = g_pc.last.QuadPart ? (double)(now.QuadPart - g_pc.last.QuadPart) * 1000.0 / g_pc.f.QuadPart : 1000.0 / 60;
    g_pc.last = now;
    if (dt < 8) dt = 8;
    if (dt > 50) dt = 50;
    {   /* the median of the last 9: follows a new rate within a few frames, not one slow frame */
        static double h[9]; static int hn;
        if (g_pc.fdt <= 0) for (int i = 0; i < 9; i++) h[i] = dt;
        h[hn++ % 9] = dt;
        double c[9]; memcpy(c, h, sizeof c);
        for (int i = 1; i < 9; i++) for (int j = i; j > 0 && c[j - 1] > c[j]; j--) { double x = c[j]; c[j] = c[j - 1]; c[j - 1] = x; }
        g_pc.fdt = c[4];
    }
    double st = g_pc.period / g_pc.fdt;
    if (st < 0.125) st = 0.125;
    if (st > 1) st = 1;
    if (g_pc.ph <= 0 || g_pc.ph > 1) g_pc.ph = st;
    int n = 0;
    while (g_pc.ph <= 1.0001 && n < 8) {
        ts[n++] = (float)g_pc.ph;
        if (g_pc.tn < 16) g_pc.tlog[g_pc.tn++] = (float)g_pc.ph;
        g_pc.ph += st;
    }
    g_pc.ph -= 1;
    return n;
}
static void screenshot_tex(ID3D11Texture2D *src);
/* A graphics card that cannot draw all pictures in time: most were drawn, came too late and were thrown away, and the game itself got
 * slower (two games on one card: 726 of 986 refreshes without their picture, 260 of 960 shown). Then a picture for every second or
 * third refresh, evenly spaced, never under 72 a second. More again is tried after a while, each time later when it fails.
 * Called once a frame; level frames only (loading is no measure). GT_PCLOAD=0: off (test). */
static void pc_load(void) {
    static int off = -1, skip; static double full; if (off < 0) { const char *e = getenv("GT_PCLOAD"); off = e && *e == '0'; }
    if (off) return;
    if (gpu_scene_draws < GT_SCENE_3D_MIN) { skip = 120; g_pc.w_n = g_pc.w_bad = 0; return; }
    if (skip > 0) { skip--; g_pc.w_n = g_pc.w_bad = 0; return; }   /* a level's first two seconds, and after a change */
    int d = g_pc.div > 1 ? g_pc.div : 1;
    if (d == 1) full = g_pc.period;
    if (g_pc.w_n * g_pc.period < 1500) return;
    uint32_t n = g_pc.w_n, bad = g_pc.w_bad; int to = d;
    g_pc.w_n = g_pc.w_bad = 0; g_pc.good++;
    if (g_pc.wait < 13) g_pc.wait = 13;                              /* 20 seconds */
    if (bad * 8 > n && full * (d + 1) < 1000.0 / 71) {
        if (g_pc.good <= 4 && g_pc.wait < 200) g_pc.wait *= 2;       /* the last try did not hold */
        to = d + 1;
    } else if (d > 1 && bad * 50 < n && g_pc.good >= g_pc.wait) to = d - 1;
    if (to == d) return;
    LOG("[ip] pacer: %u of %u refreshes without their picture: a picture every %d refreshes\n", bad, n, to);
    g_pc.div = to; g_pc.good = 0; skip = 60;
}
/* GT_FG=3 at bb_present: the real frame into a slot, this frame's pictures into the queue. */
static void pc_present(void) {
    pc_load();
    if (!g_pc.built) {   /* no pictures of ours this frame (movies, menus before the first flip): the real one at each time */
        float ts[8];
        g_pc.nb = pc_times(ts);
        for (int i = 0; i < g_pc.nb; i++) g_pc.batch[i] = -1;
    }
    int rs = -1, need = 0;
    for (int i = 0; i < g_pc.nb; i++) need |= g_pc.batch[i] < 0;
    if (need && g_pc.real && (rs = pc_take()) >= 0) {
        if (g_hdr.on) hdr_convert(g_hdr.real_srv, g_pc.slot[rs].rtv, g_hdr.d3);
        else ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_pc.slot[rs].tex, (ID3D11Resource *)g_pc.real);
    }
    {   /* GT_PCDUMP=F: saves every picture of frames F..F+3 as shown (GT_SHOTDIR), named ..._<n>o (ours) / r (the real one) */
        static int df = -2;
        if (df == -2) df = getenv("GT_PCDUMP") ? atoi(getenv("GT_PCDUMP")) : -1;
        static int dn = -1; if (dn < 0) dn = getenv("GT_PCDUMPN") ? atoi(getenv("GT_PCDUMPN")) : 0;   /* GT_PCDUMPN=N: and again every 40 frames, two at a time, N times */
        if (df >= 0 && (int)frame_no >= df && ((int)frame_no < df + 4 || (((int)frame_no - df) % 40 < 2 && ((int)frame_no - df) / 40 < dn)))
            for (int i = 0; i < g_pc.nb; i++) {
                int k = g_pc.batch[i] < 0 ? rs : g_pc.batch[i];
                if (k < 0) continue;
                snprintf(g_shot_sfx, sizeof g_shot_sfx, "_%d%c", i, g_pc.batch[i] < 0 ? 'r' : 'o');
                screenshot_tex(g_pc.slot[k].tex);
                g_shot_sfx[0] = 0;
            }
    }
    for (int i = 0; i < g_pc.nb; i++) {   /* "drawn" signals: after everything sent so far */
        int k = g_pc.batch[i] < 0 ? rs : g_pc.batch[i], dup = 0;
        for (int j = 0; j < i; j++) dup |= (g_pc.batch[j] < 0 ? rs : g_pc.batch[j]) == k;
        if (k >= 0 && !dup && g_pc.slot[k].q) ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)g_pc.slot[k].q);
    }
    ID3D11DeviceContext_Flush(ctx);
    pc_lock();
    for (int i = 0; i < g_pc.nb; i++) {
        int k = g_pc.batch[i] < 0 ? rs : g_pc.batch[i];
        if (k < 0) continue;
        if (g_pc.qn == PC_Q) { g_pc.slot[g_pc.q[g_pc.qh]].busy--; g_pc.qh = (g_pc.qh + 1) % PC_Q; g_pc.qn--; g_pc.drop++; }
        g_pc.q[(g_pc.qh + g_pc.qn++) % PC_Q] = k; g_pc.slot[k].busy++;
    }
    for (int i = 0; i < g_pc.nb; i++) if (g_pc.batch[i] >= 0) g_pc.slot[g_pc.batch[i]].busy--;   /* the reservations */
    if (rs >= 0) g_pc.slot[rs].busy--;
    int qn = g_pc.qn;
    pc_unlock();
    /* About one frame's pictures should wait: more, and the next frame gets a little fewer; less, a little more. Small
     * enough (a 30th of a frame) not to be seen, large enough that the pacer neither throws pictures away nor runs dry.
     * Checked in an offline model (75 to 240 Hz, game frames +-4 ms): under 1% refreshes without a new picture. */
    {   /* the targets follow the pictures per frame (k: 2.4 at 144 Hz, 4 at 240) */
        int c = (int)ceil(g_pc.fdt / g_pc.period);
        if (qn > c + 1) g_pc.ph += 0.03;
        else if (qn < c - 1 && g_pc.ph > 0.04) g_pc.ph -= 0.03;
        g_pc.keep = c + 3;
    }
    g_pc.built = 0; g_pc.nb = 0;
}
#endif

/* ---------------- HDR (GT_HDR=1; 2 = also on a screen without HDR, for tests) ----------------
 * Settings: GT_HDRWHITE paper white in nits (0 or unset: Windows' own SDR white level for that screen), GT_HDRHL highlights 0 off,
 * 1 medium (default), 2 strong, GT_HDRPEAK the screen's peak in nits (0 or unset: what it reports). Only on the DXGI picture: AMD's frame generation and FSR 3 upscaling show through Vulkan, SDR there. */
static const char *hdr_ps_src =
    "Texture2D tx : register(t0); cbuffer H : register(b0) { float4 h; };\n"   /* x paper / 80, y peak / paper - 1 (0: none), z knee */
    "float4 main(float4 pos:SV_Position, float2 uv:TEXCOORD0) : SV_Target {\n"
    "  float3 c = tx.Load(int3(pos.xy, 0)).rgb;\n"
    "  float3 l = pow(max(c, 1e-5), 2.2);\n"                                    /* a 2.2 curve: blacks stay black (not the sRGB toe) */
    "  float y = max(l.r, max(l.g, l.b));\n"                                   /* the brightest channel: orange fire and coloured magic count, not only white */
    "  float e = max(y - h.z, 0) / (1 - h.z);\n"                                /* 0 below the knee, 1 at full SDR level */
    "  float k = 1 + h.y * e * e / max(y, 1e-4);\n"                             /* level y + (peak/paper - 1) e^2: smooth at the knee, peak at full */
    "  return float4(l * k * h.x, 1); }\n";
/* SDR picture src -> scRGB into dst (back buffer size). expand: the highlights of a 3D frame; menus and movies stay at paper white. */
static void hdr_convert(ID3D11ShaderResourceView *src, ID3D11RenderTargetView *dst, int expand) {
    if (!src || !dst || g_hdr.failed) return;
    if (!g_hdr.ps) {
        ID3DBlob *b = compile(hdr_ps_src, "ps_5_0");
        if (b) { ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_hdr.ps); ID3D10Blob_Release(b); }
        D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_hdr.cb);
        if (!g_hdr.ps || !g_hdr.cb) { g_hdr.failed = 1; LOG("[hdr] shader failed\n"); return; }
    }
    float c[4] = { g_hdr.paper / 80.0f, expand && g_hdr.peak > g_hdr.paper ? g_hdr.peak / g_hdr.paper - 1 : 0, g_hdr.knee, 0 };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_hdr.cb, 0, NULL, c, 0, 0);
    D3D11_VIEWPORT vp = {0, 0, (float)bb_w, (float)bb_h, 0, 1};
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &dst, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, g_hdr.ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_hdr.cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &src);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    dc_gen++;
}
/* An SDR texture of the back buffer's size to draw into and read from (ours before conversion, the test). */
static int hdr_tmp(void) {
    if (g_hdr.tmp && g_hdr.tw == bb_w && g_hdr.th == bb_h) return 1;
    if (g_hdr.tmp_rtv) ID3D11RenderTargetView_Release(g_hdr.tmp_rtv);
    if (g_hdr.tmp_srv) ID3D11ShaderResourceView_Release(g_hdr.tmp_srv);
    if (g_hdr.tmp) ID3D11Texture2D_Release(g_hdr.tmp);
    g_hdr.tmp = NULL; g_hdr.tmp_rtv = NULL; g_hdr.tmp_srv = NULL;
    D3D11_TEXTURE2D_DESC d = {bb_w, bb_h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_hdr.tmp))) return 0;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g_hdr.tmp, NULL, &g_hdr.tmp_rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_hdr.tmp, NULL, &g_hdr.tmp_srv);
    g_hdr.tw = bb_w; g_hdr.th = bb_h;
    return g_hdr.tmp_rtv && g_hdr.tmp_srv;
}
/* The levels from the settings and the screen. */
static void hdr_levels(void) {
    extern int g_rs_gen;
    static float set_white, set_peak;
    if (g_hdr.gen != g_rs_gen) {
        const char *e = getenv("GT_HDR"), *w = getenv("GT_HDRWHITE"), *h = getenv("GT_HDRHL"), *t = getenv("GT_HDRTEST"), *pk = getenv("GT_HDRPEAK");
        g_hdr.want = e && (*e == '1' || *e == '2'); g_hdr.force = (e && *e == '2') || getenv("GT_HDRFORCE");   /* GT_HDRFORCE: tests, the menu's On on an SDR screen */
        set_white = w ? (float)atof(w) : 0; set_peak = pk ? (float)atof(pk) : 0;
        g_hdr.hl = h && *h ? atoi(h) : 1;
        g_hdr.test = t ? atoi(t) : 0;
        g_hdr.gen = g_rs_gen; g_hdr.tick = 0;
    }
    float white = set_white >= 40 ? set_white : g_hdr.disp_hdr && g_hdr.disp_white >= 40 ? g_hdr.disp_white : 200;
    float peak = set_peak >= 80 ? set_peak : g_hdr.disp_hdr && g_hdr.disp_peak >= 80 ? g_hdr.disp_peak : 400;
    if (peak < white) peak = white;
    g_hdr.paper = white;
    g_hdr.peak = g_hdr.hl <= 0 ? white : g_hdr.hl == 1 ? white + 0.5f * (peak - white) : peak;
    g_hdr.knee = g_hdr.hl >= 2 ? 0.55f : 0.65f;
}
int gpu_hdr_white(void) { return (int)(g_hdr.paper + 0.5f); }   /* invui.c: the paper white now, where the row starts from Auto */
#ifdef _WIN32
static void make_bb_rtv(void);
/* Windows' SDR white level for the screen named gdi (\\.\DISPLAYn), in nits; 0 if unknown. */
static float hdr_sdr_white(const WCHAR *gdi) {
    UINT32 np = 0, nm = 0; float w = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return 0;
    DISPLAYCONFIG_PATH_INFO *p = calloc(np, sizeof *p); DISPLAYCONFIG_MODE_INFO *m = calloc(nm ? nm : 1, sizeof *m);
    if (p && m && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, p, &nm, m, NULL) == ERROR_SUCCESS)
        for (UINT32 i = 0; i < np; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME sn; memset(&sn, 0, sizeof sn);
            sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof sn;
            sn.header.adapterId = p[i].sourceInfo.adapterId; sn.header.id = p[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || wcscmp(sn.viewGdiDeviceName, gdi)) continue;
            DISPLAYCONFIG_SDR_WHITE_LEVEL wl; memset(&wl, 0, sizeof wl);
            wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL; wl.header.size = sizeof wl;
            wl.header.adapterId = p[i].targetInfo.adapterId; wl.header.id = p[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&wl.header) == ERROR_SUCCESS) w = wl.SDRWhiteLevel / 1000.0f * 80;
            break;
        }
    free(p); free(m);
    return w;
}
/* Is the screen the window is on in HDR mode now (Windows HDR on)? Its peak and SDR white too. */
static void hdr_display(void) {
    IDXGIOutput *o = NULL; IDXGIOutput6 *o6 = NULL;
    g_hdr.disp_hdr = 0;
    if (!swap || !g_hwnd) return;
    {   /* the monitor Windows puts the window on, found among the outputs of every adapter (the screen may hang on another GPU) */
        HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
        IDXGIFactory1 *fac = NULL;
        if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac))) return;
        IDXGIAdapter1 *a = NULL;
        for (UINT i = 0; !o && IDXGIFactory1_EnumAdapters1(fac, i, &a) == S_OK; i++) {
            IDXGIOutput *t = NULL;
            for (UINT j = 0; !o && IDXGIAdapter1_EnumOutputs(a, j, &t) == S_OK; j++) {
                DXGI_OUTPUT_DESC od;
                if (SUCCEEDED(IDXGIOutput_GetDesc(t, &od)) && od.Monitor == mon) o = t; else IDXGIOutput_Release(t);
            }
            IDXGIAdapter1_Release(a);
        }
        IDXGIFactory1_Release(fac);
        if (!o) return;
    }
    if (SUCCEEDED(IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput6, (void **)&o6))) {
        DXGI_OUTPUT_DESC1 d;
        if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &d))) {
            g_hdr.disp_hdr = d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            g_hdr.disp_peak = d.MaxLuminance;
            g_hdr.disp_white = g_hdr.disp_hdr ? hdr_sdr_white(d.DeviceName) : 0;
        }
        IDXGIOutput6_Release(o6);
    }
    IDXGIOutput_Release(o);
}
/* Once a frame, after the present: HDR on or off as the setting and the screen say (moving the window to another screen counts). */
static void hdr_check(void) {
    int was_gen = g_hdr.gen;
    hdr_levels();
    if (!g_hdr.want && !g_hdr.on) return;   /* off (the default): no screen checks */
    if (g_hdr.tick++ % 120 == 0 || was_gen != g_hdr.gen) { int dh = g_hdr.disp_hdr; LARGE_INTEGER q0, q1, qf; QueryPerformanceCounter(&q0); hdr_display(); QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
        { static int lg; if (lg++ < 3) LOG("[hdr] screen check %.2f ms\n", (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart); } hdr_levels(); if (dh != g_hdr.disp_hdr) { RECT wr = {0}; GetWindowRect(g_hwnd, &wr);
        LOG("[hdr] screen: HDR %d, peak %.0f, SDR white %.0f nits (window %ld,%ld to %ld,%ld)\n", g_hdr.disp_hdr, g_hdr.disp_peak, g_hdr.disp_white, wr.left, wr.top, wr.right, wr.bottom); } }
    int on = g_hdr.want && swap && (g_hdr.disp_hdr || g_hdr.force);
    if (on == g_hdr.on) return;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    if (bb_rtv) { ID3D11RenderTargetView_Release(bb_rtv); bb_rtv = NULL; }
    if (g_hdr.rtv) { ID3D11RenderTargetView_Release(g_hdr.rtv); g_hdr.rtv = NULL; }
    pc_lock();
    pc_clear_queue();
    HRESULT hr = IDXGISwapChain_ResizeBuffers(swap, 0, 0, 0, on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    IDXGISwapChain3 *s3 = NULL;
    if (SUCCEEDED(hr) && SUCCEEDED(IDXGISwapChain_QueryInterface(swap, &IID_IDXGISwapChain3, (void **)&s3))) {
        DXGI_COLOR_SPACE_TYPE cs = on ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        UINT sup = 0;
        if (SUCCEEDED(IDXGISwapChain3_CheckColorSpaceSupport(s3, cs, &sup)) && (sup & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
            hr = IDXGISwapChain3_SetColorSpace1(s3, cs);
        else if (on) hr = E_FAIL;
        IDXGISwapChain3_Release(s3);
    } else if (on) hr = E_FAIL;
    if (FAILED(hr) && on) {
        LOG("[hdr] this screen or driver takes no scRGB picture (%08lX): SDR\n", hr);
        IDXGISwapChain_ResizeBuffers(swap, 0, 0, 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        g_hdr.want = 0; on = 0;   /* until the settings change */
    }
    pc_unlock();
    g_hdr.on = on;
    make_bb_rtv();
    dc_gen++;
    LOG("[hdr] %s: paper white %.0f nits, highlights up to %.0f (screen: HDR %d, peak %.0f, SDR white %.0f)\n", on ? "on" : "off",
        g_hdr.paper, g_hdr.peak, g_hdr.disp_hdr, g_hdr.disp_peak, g_hdr.disp_white);
}
#endif
static float hdr_half(uint16_t h) {
    int e = (h >> 10) & 31; float m = (float)(h & 1023), v;
    v = e == 0 ? ldexpf(m, -24) : e == 31 ? 65504.0f : ldexpf(m + 1024, e - 25);
    return h & 0x8000 ? -v : v;
}
/* GT_HDRTEST=N (with GT_SHOTFROM): every N frames the shown SDR picture converted into an FP16 texture and read back: the brightest
 * pixel and the share above paper white in the log, and out\shots\hdr_fNNNNN.bmp = the FP16 picture made SDR again (x 80 / paper, 2.2),
 * next to the SDR one (sdr_fNNNNN.bmp). With GT_HDRWHITE=80 GT_HDRHL=0 the two must be the same. Runs on any screen, also on Linux. */
static void hdr_test(void) {
    static ID3D11Texture2D *tt; static ID3D11RenderTargetView *trtv; static UINT w, h;
    hdr_levels();
    ID3D11Texture2D *src = bb_texture();
    if (!src || !hdr_tmp()) { if (src) ID3D11Texture2D_Release(src); return; }
    D3D11_TEXTURE2D_DESC sd; ID3D11Texture2D_GetDesc(src, &sd);
    if (sd.Format != DXGI_FORMAT_B8G8R8A8_UNORM || sd.Width != bb_w || sd.Height != bb_h) { ID3D11Texture2D_Release(src); return; }
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_hdr.tmp, (ID3D11Resource *)src);
    ID3D11Texture2D_Release(src);
    if (!tt || w != bb_w || h != bb_h) {
        if (trtv) ID3D11RenderTargetView_Release(trtv);
        if (tt) ID3D11Texture2D_Release(tt);
        tt = NULL; trtv = NULL;
        D3D11_TEXTURE2D_DESC d = {bb_w, bb_h, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &tt))) return;
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tt, NULL, &trtv);
        w = bb_w; h = bb_h;
    }
    int d3 = gpu_scene_draws >= GT_SCENE_3D_MIN;
    hdr_convert(g_hdr.tmp_srv, trtv, d3);
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(tt, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)tt);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        uint8_t *out = malloc((size_t)w * h * 4), *mask = malloc((size_t)w * h * 4);
        double over = 0; float top = 0;
        for (UINT y = 0; out && y < h; y++) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch);
            for (UINT x = 0; x < w; x++) {
                float c[3] = { hdr_half(row[x * 4]), hdr_half(row[x * 4 + 1]), hdr_half(row[x * 4 + 2]) };
                float nits = 80 * (0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]);
                if (nits > top) top = nits;
                if (nits > g_hdr.paper * 1.02f) over++;
                if (mask) {   /* boosted pixels in red over a grey picture: the light against the same pixel at paper white (max channel) */
                    float mx = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
                    float sd = mx * 80 / g_hdr.paper;
                    uint8_t *q = mask + ((size_t)y * w + x) * 4;
                    uint8_t g = (uint8_t)(powf(sd > 1 ? 1 : sd, 1 / 2.2f) * 120);
                    q[0] = q[1] = q[2] = g; q[3] = 255;
                    if (sd > 1.01f) { q[2] = 255; q[1] = q[0] = (uint8_t)(g / 3); }
                }
                uint8_t *o = out + ((size_t)y * w + x) * 4;
                for (int k = 0; k < 3; k++) {
                    float v = c[k] * 80 / g_hdr.paper; v = v < 0 ? 0 : v > 1 ? 1 : v;
                    o[2 - k] = (uint8_t)(powf(v, 1 / 2.2f) * 255 + 0.5f);   /* BGR */
                }
                o[3] = 255;
            }
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        LOG("[hdr] test f%u (%s frame): brightest %.0f nits, %.2f%% above paper white %.0f (highlights up to %.0f)\n", frame_no, d3 ? "3D" : "2D",
            top, 100.0 * over / ((double)w * h), g_hdr.paper, g_hdr.peak);
        const char *dir = getenv("GT_SHOTDIR") ? getenv("GT_SHOTDIR") : "out\\shots";
        CreateDirectoryA(dir, NULL);
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\hdr_f%05u.bmp", dir, frame_no);
        FILE *f = out ? fopen(path, "wb") : NULL;
        if (f) {
            uint32_t sz = w * h * 4, v; uint8_t hd[54] = {'B', 'M'};
            v = 54 + sz; memcpy(hd + 2, &v, 4); v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
            memcpy(hd + 18, &w, 4); int32_t nh = -(int32_t)h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 32; memcpy(hd + 34, &sz, 4);
            fwrite(hd, 1, 54, f); fwrite(out, 1, sz, f); fclose(f);
        }
        free(out);
        snprintf(path, sizeof path, "%s\\mask_f%05u.bmp", dir, frame_no);
        if (mask && (f = fopen(path, "wb")) != NULL) {
            uint32_t sz = w * h * 4, v; uint8_t hd[54] = {'B', 'M'};
            v = 54 + sz; memcpy(hd + 2, &v, 4); v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
            memcpy(hd + 18, &w, 4); int32_t nh = -(int32_t)h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 32; memcpy(hd + 34, &sz, 4);
            fwrite(hd, 1, 54, f); fwrite(mask, 1, sz, f); fclose(f);
        }
        free(mask);
        /* the SDR picture it came from */
        ID3D11Texture2D_GetDesc(g_hdr.tmp, &d);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D *s2 = NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &s2))) {
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)s2, (ID3D11Resource *)g_hdr.tmp);
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)s2, 0, D3D11_MAP_READ, 0, &m))) {
                snprintf(path, sizeof path, "%s\\sdr_f%05u.bmp", dir, frame_no);
                if ((f = fopen(path, "wb")) != NULL) {
                    uint32_t sz = w * h * 4, v; uint8_t hd[54] = {'B', 'M'};
                    v = 54 + sz; memcpy(hd + 2, &v, 4); v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
                    memcpy(hd + 18, &w, 4); int32_t nh = -(int32_t)h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 32; memcpy(hd + 34, &sz, 4);
                    fwrite(hd, 1, 54, f);
                    for (UINT y = 0; y < h; y++) fwrite((uint8_t *)m.pData + (size_t)y * m.RowPitch, 1, w * 4, f);
                    fclose(f);
                }
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)s2, 0);
            }
            ID3D11Texture2D_Release(s2);
        }
    }
    ID3D11Texture2D_Release(st);
}

/* The window shows either a DXGI swap chain (swap) or, with swap == NULL, the Vulkan one of vk_present.c. With the pacer
 * (GT_FG=3) the game draws into g_pc.real instead. */
static ID3D11Texture2D *bb_texture(void) {     /* release it after use */
    ID3D11Texture2D *bb = NULL;
#ifdef _WIN32
    if ((g_pc.on || g_hdr.on) && swap) {
        ID3D11Texture2D *sb = NULL; D3D11_TEXTURE2D_DESC d, r;
        if (FAILED(IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&sb))) return NULL;
        ID3D11Texture2D_GetDesc(sb, &d);
        ID3D11Texture2D_Release(sb);
        if (g_pc.real) { ID3D11Texture2D_GetDesc(g_pc.real, &r); if (r.Width != d.Width || r.Height != d.Height) { ID3D11Texture2D_Release(g_pc.real); g_pc.real = NULL; } }
        if (!g_pc.real) {
            d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE; d.Usage = D3D11_USAGE_DEFAULT; d.CPUAccessFlags = 0; d.MiscFlags = 0;
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;   /* the game's picture stays SDR (an FP16 swap chain with HDR) */
            if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &g_pc.real))) return NULL;
        }
        if (g_hdr.srv_of != g_pc.real) {
            if (g_hdr.real_srv) ID3D11ShaderResourceView_Release(g_hdr.real_srv);
            g_hdr.real_srv = NULL;
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_pc.real, NULL, &g_hdr.real_srv);
            g_hdr.srv_of = g_pc.real;
        }
        ID3D11Texture2D_AddRef(g_pc.real);
        return g_pc.real;
    }
#endif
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
    if (g_hdr.rtv) { ID3D11RenderTargetView_Release(g_hdr.rtv); g_hdr.rtv = NULL; }
    g_hdr.on = 0;   /* a new swap chain starts SDR */
    pc_lock();
    pc_clear_queue();
    if (g_pc.out) { IDXGIOutput_Release(g_pc.out); g_pc.out = NULL; }
    if (swap) { IDXGISwapChain_Release(swap); swap = NULL; }
    pc_unlock();
    ID3D11DeviceContext_ClearState(ctx);
    ID3D11DeviceContext_Flush(ctx);
}

/* Vulkan's picture. The driver may copy it into the window's own surface, and Windows does not show that surface any more once a DXGI
 * flip-model picture was on the window, also when that swap chain is gone: every present succeeded, the last DXGI picture stayed
 * (motion blur or frame generation switched on in game "froze" it, the game ran on). A child window shares its parent's surface: no
 * help. A layered child has a surface of its own. It needs the Windows 10 line in gauntlet.exe's manifest (tools/gt_build.py). */
static int g_dxgi_was_open;   /* a DXGI picture was shown on the window (bb_present) */
static void vk_close(void) {
    vkp_close();
    DWORD_PTR res; HWND c = g_vk_wnd;
    g_vk_wnd = NULL;
    if (c) SendMessageTimeoutW(g_hwnd, WM_APP + 78, (WPARAM)c, 0, SMTO_ABORTIFHUNG, 500, &res);
}
static int vk_open(UINT w, UINT h) {
    DWORD_PTR res = 0;
    if (g_dxgi_was_open && SendMessageTimeoutW(g_hwnd, WM_APP + 77, 1, 0, SMTO_ABORTIFHUNG, 500, &res)) g_vk_wnd = (HWND)res;
    if (g_dxgi_was_open) LOG("[vkp] a window of its own: %s\n", g_vk_wnd ? "yes" : "no, the picture may stand still");
    if (vkp_open(dev, ctx, g_vk_wnd ? g_vk_wnd : g_hwnd, w, h)) return 1;
    vk_close();
    return 0;
}

static int g_vk_was_open;   /* the window has shown a Vulkan picture: on some drivers DXGI cannot have it back (see present_path) */
static int dxgi_open(void) {
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; IDXGIFactory *fac = NULL;
    DXGI_SWAP_CHAIN_DESC sd = swap_desc();
    HRESULT hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd);
    { static int tf = -1; if (tf < 0) { const char *e = getenv("GT_DXGIFAIL"); tf = e && *e == '1'; }   /* test: behave like those drivers */
      if (tf && g_vk_was_open) { if (SUCCEEDED(hr)) IDXGIDevice_Release(xd); hr = E_ACCESSDENIED; } }
    if (SUCCEEDED(hr)) { hr = IDXGIDevice_GetAdapter(xd, &ad); IDXGIDevice_Release(xd); }
    if (SUCCEEDED(hr)) { hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&fac); IDXGIAdapter_Release(ad); }
    if (SUCCEEDED(hr)) { hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)dev, &sd, &swap); IDXGIFactory_Release(fac); }
    if (FAILED(hr)) { swap = NULL; LOG("[gpu] DXGI swap chain failed %08lX\n", hr); return 0; }
    swap_no_alt_enter();
    make_bb_rtv();
    return 1;
}

/* GT_PRESENT=vulkan: the picture goes out through Vulkan. Checked once a frame, so it can change in game; when Vulkan
 * cannot do it or breaks, DXGI takes over until the setting changes again.
 * The way back can fail: where the driver presents Vulkan itself (not through DXGI), a window that has shown a Vulkan
 * picture refuses a new DXGI swap chain (access denied). Then no picture was shown any more while the game ran on
 * (GitHub issue 9: the settings page "froze" after frame generation was switched off). vk_stay: from then on the
 * window keeps the Vulkan picture, without made-up frames when frame generation is off. */
static int vk_plain_open(UINT w, UINT h) {
    if (!vk_open(w, h)) return 0;
    make_bb_rtv();
    return 1;
}
static void present_path(void) {
    static int gen = -1, want, fg, broken, vk_stay; extern int g_rs_gen;
    if (gen != g_rs_gen) {
        const char *e = getenv("GT_PRESENT"), *f = getenv("GT_FG"), *ip = getenv("GT_INTERP");
        int nf = ip && *ip == '1' ? 2 : f && (*f == '1' || *f == '2' || *f == '4') ? *f - '0' : 0, w = nf || (e && (*e == 'v' || *e == 'V'));   /* 4: NVIDIA DLSS (vk_present.c) */
        if (f && *f == '3') {   /* Recomp at the screen's rate needs DXGI (its pacer); with FSR 3 upscaling AMD's makes the frames */
            nf = g_up.want ? 1 : 0;
            w = nf;
        }
        if (vk_stay) w = 1;
        if (w != want || nf != fg) {
            broken = 0;
            if (!swap && want && w) {                                               /* frame generation on or off: open it anew */
                UINT bw = bb_w, bh = bb_h;
                bb_drop(); vk_close();
                if (vk_stay) { if (!vk_plain_open(bw, bh)) LOG("[gpu] the Vulkan picture did not reopen\n"); }
                else if (!dxgi_open()) { vk_stay = 1; LOG("[gpu] DXGI does not come back on this window: the picture stays on Vulkan\n"); if (!vk_plain_open(bw, bh)) LOG("[gpu] the Vulkan picture did not reopen\n"); }
            }
        }
        want = w; fg = nf; gen = g_rs_gen;
    }
    if (swap && want && !broken) {
        UINT w = bb_w, h = bb_h;
        if (g_pc.on) { pc_stop(); g_pc.on = 0; }   /* its window must not lie over Vulkan's */
        bb_drop();
        if (vk_open(w, h)) { g_vk_was_open |= !g_vk_wnd; make_bb_rtv(); return; }
        broken = 1;
        LOG("[gpu] no Vulkan picture here: D3D11 shows it\n");
        dxgi_open();
    } else if (!swap && !want) {
        UINT bw = bb_w, bh = bb_h;
        bb_drop(); vk_close();
        if (!dxgi_open()) {   /* see above: keep the Vulkan picture, the settings now mean "no made-up frames" */
            vk_stay = 1; want = 1;
            LOG("[gpu] DXGI does not come back on this window: the picture stays on Vulkan\n");
            if (!vk_plain_open(bw, bh)) LOG("[gpu] the Vulkan picture did not reopen\n");
        }
    }
    else if (!swap && !vkp_backbuffer() && !vk_stay) { broken = 1; dxgi_open(); }
}
#else
static void present_path(void) {}
#endif

static void bb_resize(UINT w, UINT h) {
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    if (bb_rtv) ID3D11RenderTargetView_Release(bb_rtv);
    bb_rtv = NULL;
#ifdef _WIN32
    if (g_hdr.rtv) { ID3D11RenderTargetView_Release(g_hdr.rtv); g_hdr.rtv = NULL; }
    if (swap) { pc_lock(); pc_clear_queue(); IDXGISwapChain_ResizeBuffers(swap, 0, w, h, DXGI_FORMAT_UNKNOWN, 0); pc_unlock(); }
    else if (!vkp_resize(w, h)) { vk_close(); dxgi_open(); }
#else
    if (swap) IDXGISwapChain_ResizeBuffers(swap, 0, w, h, DXGI_FORMAT_UNKNOWN, 0);
#endif
    if (!bb_rtv) make_bb_rtv();
}

static void bb_present(void) {
#ifndef _WIN32
    if (swap) { SWAP_PRESENT(swap); return; }
#else
    if (swap) g_dxgi_was_open = 1;
    if (g_pc.on && swap) pc_present();
    else if (swap) {
        if (g_hdr.on && g_hdr.real_srv) {
            if (!g_hdr.rtv) {
                ID3D11Texture2D *sb = NULL;
                if (SUCCEEDED(IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&sb))) {
                    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)sb, NULL, &g_hdr.rtv);
                    ID3D11Texture2D_Release(sb);
                }
            }
            if (g_hdr.rtv) hdr_convert(g_hdr.real_srv, g_hdr.rtv, g_hdr.d3);
        }
        SWAP_PRESENT(swap);
    }
    g_hdr.d3 = 0;
    hdr_check();
    if (g_pc.on != g_pc.want || (g_pc.on && !swap)) {   /* GT_FG=3 on or off: the game draws into the swap chain or g_pc.real from now on */
        if (g_pc.on) pc_stop();
        g_pc.on = g_pc.want && swap;
        if (g_pc.on) pc_start();
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
        if (bb_rtv) { ID3D11RenderTargetView_Release(bb_rtv); bb_rtv = NULL; }
        make_bb_rtv();
        dc_gen++;
    }
    if (swap) return;
    if (vkp_present()) return;
    LOG("[gpu] the Vulkan picture broke: back to D3D11\n");
    bb_drop(); vk_close();                    /* present_path opens DXGI before the next frame */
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
        if (m >= 8 && m <= 10) { g_fsr = k[m - 7]; g_nis = 1; }   /* NIS Quality, Balanced, Performance */
        if (m >= 11 && m <= 15) {                                 /* NVIDIA DLSS: DLAA, Quality, Balanced, Performance, Ultra Performance */
            static const float kd[5] = {1.0f, 1.5f, 1.724f, 2.0f, 3.0f};
#ifdef _WIN32
            g_up.ratio = kd[m - 11]; g_up.dlss = m - 10;          /* without DLSS (card, driver, files): FSR 3 at that size */
#else
            g_fsr = m > 11 ? (kd[m - 11] > 2 ? 2 : kd[m - 11]) : 0;
#endif
        }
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
    /* GT_GPU=N (RECOMP SETTINGS > DISPLAY > Graphics card): the Nth graphics card of the PC (1..4, as logged below)
     * instead of the one Windows picks. The Vulkan side (vk_dev.c) follows it: it opens the card with the same LUID. */
    IDXGIAdapter *card = NULL;
#ifdef _WIN32
    {
        const char *e = getenv("GT_GPU");
        int want = e ? atoi(e) : 0, k = 0;
        IDXGIFactory1 *f1 = NULL;
        if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f1))) {
            IDXGIAdapter1 *a1 = NULL;
            for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f1, i, &a1) == S_OK; i++) {
                DXGI_ADAPTER_DESC1 d1;
                if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a1, &d1)) && !(d1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && k < 4) {
                    WideCharToMultiByte(CP_UTF8, 0, d1.Description, -1, g_gpu_names[k], sizeof g_gpu_names[k], NULL, NULL);
                    g_gpu_names[k][sizeof g_gpu_names[k] - 1] = 0;
                    k++;
                    LOG("[gpu] graphics card %d: %s (%u MB)%s\n", k, g_gpu_names[k - 1], (unsigned)(d1.DedicatedVideoMemory >> 20), k == want ? "  <- chosen" : "");
                    if (k == want && !card) { card = (IDXGIAdapter *)a1; continue; }   /* kept until the device exists */
                }
                IDXGIAdapter1_Release(a1);
            }
            /* Auto: ask for the fast card. A laptop has two, and Windows may hand out the slow one, not the same in every run (an
             * RTX 4070 laptop: 57 fps in one, 34 in the next). */
            IDXGIFactory6 *f6 = NULL;
            if (!want && k > 1 && SUCCEEDED(IDXGIFactory1_QueryInterface(f1, &IID_IDXGIFactory6, (void **)&f6))) {
                if (FAILED(IDXGIFactory6_EnumAdapterByGpuPreference(f6, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, &IID_IDXGIAdapter, (void **)&card))) card = NULL;
                IDXGIFactory6_Release(f6);
            }
            IDXGIFactory1_Release(f1);
        }
        if (want > 0 && !card) LOG("[gpu] GT_GPU=%d: no such graphics card, Windows picks\n", want);
    }
#endif
#ifdef _WIN32
    {   /* NVIDIA Streamline (DLSS, Reflex) starts before the device */
        const char *e = getenv("GT_REFLEX"), *f = getenv("GT_FG");
        int reflex = e ? atoi(e) : 0, slvk = f && *f == '4';   /* GT_FG=4, DLSS frame generation: Streamline on the Vulkan device (see vk_up.h) */
        if (slvk && g_up.dlss) { g_up.dlss = 0; LOG("[gpu] DLSS upscaling does not run together with DLSS frame generation yet: FSR 3 upscaling\n"); }
        int ok = (g_up.dlss || reflex > 0 || slvk) && up_sl_load(g_up.dlss, reflex > 2 ? 2 : reflex > 0 ? reflex : 0, slvk);
        if (!ok) g_up.dlss = 0;
        g_slvk = ok && slvk; g_sl = ok;
    }
#endif
    HRESULT hr = D3D11CreateDeviceAndSwapChain(card, card ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL, flags, NULL, 0,
                                               D3D11_SDK_VERSION, &sd, &swap, &dev, NULL, &ctx_raw);
    if (FAILED(hr) && card) {
        LOG("[gpu] the chosen graphics card failed (%08lX), Windows picks\n", hr);
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, NULL, 0, D3D11_SDK_VERSION,
                                           &sd, &swap, &dev, NULL, &ctx_raw);
    }
    if (card) IDXGIAdapter_Release(card);
    if (FAILED(hr)) { LOG("[gpu] D3D11CreateDeviceAndSwapChain failed %08lX\n", hr); return; }
#ifdef _WIN32
    {
        IDXGIDevice *xd = NULL; IDXGIAdapter *xa = NULL; DXGI_ADAPTER_DESC ad; char nm[96] = "?";
        if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd))) {
            if (SUCCEEDED(IDXGIDevice_GetAdapter(xd, &xa))) {
                if (SUCCEEDED(IDXGIAdapter_GetDesc(xa, &ad))) { WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, nm, sizeof nm, NULL, NULL); nm[sizeof nm - 1] = 0; }
                IDXGIAdapter_Release(xa);
            }
            IDXGIDevice_Release(xd);
        }
        LOG("[gpu] running on %s\n", nm);
    }
    if (g_sl && !up_sl_start(dev, ctx)) g_up.dlss = 0;
    g_sl = g_up.dlss || up_sl_reflex() || g_slvk;
    if (g_up.ratio > 0) {     /* FSR 3: the scene has its own smaller surface, everything else the monitor's size */
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        if (g_up.dlss || up_vk_available(dev, ctx)) {
            g_up.want = 1; g_up.clear_z = 1; g_msaa = 1;
            g_scale = (mi.rcMonitor.bottom - mi.rcMonitor.top) / 448.0f;
            if (g_scale < 1) g_scale = 1;
            if (g_scale > 6) g_scale = 6;
            g_mipbias = -log2f(g_up.ratio) - 1;
            LOG("[gpu] %s: drawing %d lines for a monitor of %d\n", UP_NAME, (int)(host_px(448) / g_up.ratio), (int)(mi.rcMonitor.bottom - mi.rcMonitor.top));
        } else {
            g_fsr = g_up.ratio > 2 ? 2 : g_up.ratio > 1 ? g_up.ratio : 0;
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
        LOG("[gpu] %s: drawing %d lines for a monitor of %d\n", g_nis ? "NIS" : "FSR 1", host_px(448), (int)(mi.rcMonitor.bottom - mi.rcMonitor.top));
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
            { extern float g_cull_x; if (!g_det) g_cull_x = 1.0f / g_wide; }   /* game culling matches the wider view (det.c: fixed in netplay) */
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
    vbuf = make_buffer(VBUF_SIZE, D3D11_BIND_VERTEX_BUFFER); ibuf = make_buffer(IBUF_SIZE, D3D11_BIND_INDEX_BUFFER);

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
    uint32_t base;         /* mean colour of its solid texels, 0xRRGGBB | 1 << 24 (ray tracing: what a hit looks like); 0 = not known */
    float mean[3]; int has_mean;   /* mean colour * alpha (palettized textures): the colour of the light it emits */
    int add_layer;         /* 1 = drawn as an additive layer of the level (fx_light_draw): none of its draws is a lamp */
    uint64_t kh[4];        /* hashes of its pack keys (hdtex_keys), 0 = none: the built-in materials table is keyed by them */
    int mat_i;             /* line of the materials file for it (pbr_mat_find), -1 none, -2 not looked up yet */
    int anim; void *an_prev;   /* 3 = one frame of a texture animation (water, lava): see tex_anim_note */
    uint32_t run0; int runs, steady, shorts, loop;   /* tex_use: first frame of the current run of frames in a row it was
                                        * used, how many runs, 1 = used more than 8 frames in a row (not a frame of an
                                        * animation: those show for 2 frames, then come back when the loop wraps), runs
                                        * of 3 frames or fewer in a row since (2 clear steady: an animation that stood
                                        * still, as under a hint scroll); loop = 1 once 3 runs began within 120
                                        * frames of the one before (GitHub #14: the pictures of an explosion come
                                        * back with every explosion, seconds apart, and were taken for a water loop:
                                        * for a moment the floor under a bomber mirrored) */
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

/* Materials file (GT_PBRFILE, default pbr_materials.txt): one texture a line, "<content hash, 16 hex digits, or the pack
 * key of the texture: the name of its PNG> <metal 0-1>
 * <smoothness 0-1> [<reflect 0-1>: for GT_REFLECT, more than 0 = mirrors like water, 0 = never]", '#' starts a comment; its lines come before the built-in ones. GT_PBRPICK=1 draws every lit texture in
 * a colour of its own and logs it with its hash: tools/pbr_pick.py tells the texture at a point of a shot. */
static const struct { uint64_t h; float metal, smooth, refl; } pbr_builtin[] = {   /* refl: -1 = not said */
    { 0xA92461C7A9FE16E1ull, 1.0f, 0.55f, -1 },   /* Courtyard: the gold chain of the gate */
};
static const struct { uint64_t h; float metal, smooth; } pbr_table[] = {   /* by pack key hash, sorted (tools/hdtex/materials.py) */
    { 0, 0, 0 },
#include "pbr_builtin.h"
};
static struct { uint64_t h; float metal, smooth, refl; } *pbr_mat; static int pbr_nmat = -1, pbr_cap, pbr_use_table;
/* The lava falls: one picture whose coordinates scroll (not an animation, so no rule finds them), by pack key hash. */
static int lava_fall(const TexEntry *e) {
    static const uint64_t kh[] = { 0x512F875E64B5551Bull /* levelB3 (Cliff) */, 0x4CFC194C80E7E3AEull /* levelB5 */ };
    for (int i = 0; i < 2; i++) for (int k = 0; k < 4; k++) if (e->kh[k] == kh[i]) return 1;
    return 0;
}
static int pbr_mat_find(TexEntry *e) {
    if (pbr_nmat < 0) {
        pbr_nmat = 0;
        const char *fn = getenv("GT_PBRFILE"); FILE *fp = fopen(fn ? fn : "pbr_materials.txt", "r");
        char ln[256];
        pbr_use_table = !(getenv("GT_PBRTABLE") && *getenv("GT_PBRTABLE") == '0');   /* GT_PBRTABLE=0: only the file and the old list */
        while (fp && fgets(ln, sizeof ln, fp)) {
            char *c = strchr(ln, '#'); if (c) *c = 0;
            unsigned long long h; float m, sm, rf = -1; char k[64];
            if (sscanf(ln, "%63s %f %f %f", k, &m, &sm, &rf) < 3) continue;
            if (strchr(k, '-')) { h = 0xCBF29CE484222325ull; for (char *q = k; *q; q++) h = (h ^ (uint8_t)*q) * 0x100000001B3ull; }
            else h = strtoull(k, NULL, 16);
            if (pbr_nmat == pbr_cap) { pbr_cap = pbr_cap ? pbr_cap * 2 : 64; pbr_mat = realloc(pbr_mat, pbr_cap * sizeof *pbr_mat); }
            pbr_mat[pbr_nmat].h = h; pbr_mat[pbr_nmat].metal = m < 0 ? 0 : m > 1 ? 1 : m; pbr_mat[pbr_nmat].smooth = sm < 0 ? 0 : sm > 1 ? 1 : sm;
            pbr_mat[pbr_nmat].refl = rf < 0 ? -1 : rf > 1 ? 1 : rf;
            pbr_nmat++;
        }
        if (fp) { fclose(fp); LOG("[pbr] %d materials from the file\n", pbr_nmat); }
        for (size_t i = 0; i < sizeof pbr_builtin / sizeof *pbr_builtin; i++) {
            if (pbr_nmat == pbr_cap) { pbr_cap = pbr_cap ? pbr_cap * 2 : 64; pbr_mat = realloc(pbr_mat, pbr_cap * sizeof *pbr_mat); }
            pbr_mat[pbr_nmat].h = pbr_builtin[i].h; pbr_mat[pbr_nmat].metal = pbr_builtin[i].metal; pbr_mat[pbr_nmat].smooth = pbr_builtin[i].smooth; pbr_mat[pbr_nmat].refl = pbr_builtin[i].refl;
            pbr_nmat++;
        }
    }
    if (e->mat_i == -2) {
        e->mat_i = -1;
        for (int i = 0; i < pbr_nmat && e->mat_i < 0; i++) {
            uint64_t h = pbr_mat[i].h;
            if (h == e->hash || (h && (h == e->kh[0] || h == e->kh[1] || h == e->kh[2] || h == e->kh[3]))) e->mat_i = i;
        }
        for (int k = 0; k < 4 && e->mat_i < 0 && pbr_use_table; k++) {   /* the built-in table: binary search */
            int lo = 1, hi = (int)(sizeof pbr_table / sizeof *pbr_table) - 1;
            while (e->kh[k] && lo <= hi) {
                int mid = (lo + hi) / 2;
                if (pbr_table[mid].h == e->kh[k]) {
                    if (pbr_nmat == pbr_cap) { pbr_cap = pbr_cap ? pbr_cap * 2 : 64; pbr_mat = realloc(pbr_mat, pbr_cap * sizeof *pbr_mat); }
                    pbr_mat[pbr_nmat].h = pbr_table[mid].h; pbr_mat[pbr_nmat].metal = pbr_table[mid].metal;
                    pbr_mat[pbr_nmat].smooth = pbr_table[mid].smooth; pbr_mat[pbr_nmat].refl = -1;
                    e->mat_i = pbr_nmat++;
                    { static int said; if (said < 400) { said++; LOG("[pbr] table: %dx%d metal %.2f smooth %.2f (%d found)\n", e->w, e->h, pbr_table[mid].metal, pbr_table[mid].smooth, said); } }
                    break;
                }
                if (pbr_table[mid].h < e->kh[k]) lo = mid + 1; else hi = mid - 1;
            }
        }
    }
    return e->mat_i;
}
/* Texture animations (water, lava) are some 30 textures of one size at rising addresses, a new one every other frame.
 * A new texture that follows another new one of its size within 8 frames, at a higher address near it, continues its
 * chain; from three in a row all of the chain count as animated. (Textures of a level all come in one frame.) */
static void tex_anim_note(TexEntry *v) {
    static TexEntry *ring[16]; static int rn;
    v->anim = 0; v->an_prev = NULL;
    for (int i = 0; i < 16; i++) {
        TexEntry *p = ring[i];
        if (!p || p == v || !p->srv || p->w != v->w || p->h != v->h || p->fmt != v->fmt) continue;
        uint32_t df = v->made_frame - p->made_frame;
        if (df < 1 || df > 8 || v->addr <= p->addr || v->addr - p->addr > 0x40000) continue;
        v->an_prev = p; v->anim = p->anim < 3 ? p->anim + 1 : 3;
        if (v->anim == 3) { TexEntry *q = p; for (int k = 0; k < 64 && q && q->anim && q->anim < 3; k++) { q->anim = 3; q = (TexEntry *)q->an_prev; } }
        break;
    }
    if (!v->anim) v->anim = 1;
    ring[rn++ & 15] = v;
}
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
            if (l == 0 && bw * bh) {                          /* base colour: the mean of every block's two end colours (RGB 565) */
                uint64_t sm[3] = {0, 0, 0};
                for (uint32_t k = 0; k < bw * bh; k++) {
                    const uint8_t *q = (const uint8_t *)bufs[l] + k * bsz + bsz - 8;
                    for (int j = 0; j < 2; j++) { uint32_t c = q[j * 2] | q[j * 2 + 1] << 8; sm[0] += (c >> 11) * 255 / 31; sm[1] += (c >> 5 & 63) * 255 / 63; sm[2] += (c & 31) * 255 / 31; }
                }
                e->base = 1u << 24 | (uint32_t)(sm[0] / (bw * bh * 2)) << 16 | (uint32_t)(sm[1] / (bw * bh * 2)) << 8 | (uint32_t)(sm[2] / (bw * bh * 2));
            }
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
                uint64_t sm[3] = {0, 0, 0}; int ns = lw * lh - c;      /* base colour: the mean of what is not see-through */
                for (int k = 0; ns && k < lw * lh; k++) if ((out[k] >> 24) >= 0x20) { sm[0] += out[k] & 255; sm[1] += out[k] >> 8 & 255; sm[2] += out[k] >> 16 & 255; }      /* texels are A B G R */
                if (ns) e->base = 1u << 24 | (uint32_t)(sm[0] / ns) << 16 | (uint32_t)(sm[1] / ns) << 8 | (uint32_t)(sm[2] / ns);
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
static int bug_rec;             /* F12 was pressed: this frame's draws are written to the log (wrong bow texture in the Tower) */
static TexEntry *tex_last[4];   /* cache entry of the last get_texture(i), NULL for render targets and failures */
static TexEntry *hdm_tex;       /* gpu_hdm_draw: the picture of an HD model, in place of stage 0's game texture */
static TexEntry *hdm_nrm, *hdm_orm;   /* its normal map and its occlusion / roughness / metal map (NULL = none) */
static ID3D11ShaderResourceView *get_texture(int i, int *rect, int *tw, int *th) {
    tex_last[i] = NULL;
    if (i == 0 && hdm_tex) { tex_last[0] = hdm_tex; *rect = 0; *tw = hdm_tex->w; *th = hdm_tex->h; return hdm_tex->srv; }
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
        static int chk = -1;   /* GT_TEXCHK=1: is the memory still what this entry was made from? (bow flicker) */
        if (chk < 0) chk = getenv("GT_TEXCHK") != NULL;
        if (chk) {
            uint64_t now = hash_mem(addr, tex_bytes(f, w, h, levels, pitch), 0xCBF29CE484222325ull);
            if (pal_len) now = hash_mem(pal_addr, pal_len * 4, now);
            static int said; static uint32_t last_a, last_f;
            if (now != mm->e->hash && said < 400 && (last_a != addr || last_f != frame_no)) {
                said++; last_a = addr; last_f = frame_no;
                LOG("[texchk] frame %u stage %d %08X %dx%d changed within the frame, key %s\n", frame_no, i, addr, w, h, mm->e->key);
            }
        }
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
            if (e->last_frame != frame_no) {   /* tex_use */
                if (e->last_frame + 1 != frame_no) {
                    e->shorts = e->last_frame - e->run0 < 3 ? e->shorts + 1 : 0;
                    if (e->shorts >= 2) e->steady = 0;
                    e->runs = frame_no - e->run0 <= 120 ? e->runs + 1 : 1;
                    if (e->runs >= 3) e->loop = 1;
                    e->run0 = frame_no;
                }
                if (frame_no - e->run0 > 8 && !RD32(0x1343A8u)) e->steady = 1;   /* not while paused (VA_PAUSED) */
            }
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
    v->hash = hsh; v->last_frame = frame_no; v->hd = -1; v->hd_id = -1; v->key[0] = 0; v->made_frame = frame_no; v->mat_i = -2; v->run0 = frame_no; v->runs = 1; v->steady = 0; v->shorts = 0; v->loop = 0;
    memset(v->kh, 0, sizeof v->kh);
    v->has_mean = 0; v->add_layer = 0; v->cut = 0; v->base = 0; memset(v->mask, 0, sizeof v->mask);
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
    if (f.kind == TF_I8 && f.swizzled && pal_len && (addr & 0x03FFFFFF) + (uint32_t)w * h <= RAM_SIZE &&
        pal_addr + pal_len * 4 <= RAM_SIZE) {
        uint8_t *lin = malloc((size_t)w * h);
        uint32_t *xs = malloc(w * 4), *ys = malloc(h * 4);
        swizzle_tables(w, h, xs, ys);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) lin[y * w + x] = g_mem[addr + (xs[x] | ys[y])];
        hdtex_keys(lin, w, h, (const uint32_t *)(g_mem + pal_addr), pal_len, v->kh);
        if (hdtex_enabled()) {
            v->hd = hdtex_find(lin, w, h, (const uint32_t *)(g_mem + pal_addr), pal_len);
            v->hd_id = v->hd;
            { extern char hdtex_last_key[48]; snprintf(v->key, sizeof v->key, "%s", hdtex_last_key); }
        }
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
    tex_anim_note(v);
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
    uint8_t pbr;        /* 1: write roughness and metal of texture 0 to the material buffer (GT_PBR) */
    uint8_t hdm;        /* HD model with a normal map (1) and a roughness / metal map (3): light per pixel (gpu_hdm_draw) */
    uint8_t chr;        /* 1: mark what has grey vertex colours (characters, monsters, things that move) in it (GT_SMOOTH) */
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
           "cbuffer P:register(b0) { float4 C0[8]; float4 C1[8]; float4 fogc; float4 at; float4 tsz[4]; float4 rea; float4 fgz; float4 mtl; float4 mid; }; Texture2D fgt:register(t7);\n"
           "Texture2D hdn:register(t11); Texture2D hdo:register(t12);\n"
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
    /* HD model (hdmesh.c): t1 = the vertex normal, t2 = tangent (w: handedness), t3 = the game's light direction of the
     * part (all in the mesh's rest space; w: ambient / directional). The vertex colour holds the game's light on the
     * smooth normal: the normal map changes it by the ratio of the two, and the roughness / metal map adds a highlight.
     * GT_HDM_NMAP / GT_HDM_SPEC = percent (100), 0 = off. */
    if (k->hdm) {
        const char *e1 = getenv("GT_HDM_NMAP"), *e2 = getenv("GT_HDM_SPEC");
        float kn = e1 ? (float)atof(e1) / 100 : 1.0f, ks = e2 ? (float)atof(e2) / 100 : 1.0f;
        sp(&s, "  { float2 hu = i.t0.xy; float3 hn = normalize(i.t1.xyz), ht = i.t2.xyz - hn * dot(hn, i.t2.xyz);\n"
               "    ht = dot(ht, ht) > 1e-8 ? normalize(ht) : float3(0, 0, 0); float3 hb = cross(hn, ht) * i.t2.w;\n"
               "    float3 hm = hdn.Sample(sm0, hu).xyz * 2 - 1; hm.xy *= %.3f;\n"
               "    float3 hN = normalize(ht * hm.x - hb * hm.y + hn * max(hm.z, 0.05));\n"
               "    float3 hL = i.t3.xyz; float hl = length(hL);\n"
               "    if (hl > 0.01) { hL /= hl; float am = i.t3.w, d0 = saturate(dot(hn, hL)), d1 = saturate(dot(hN, hL));\n"
               "      o.rgb *= clamp((am + d1) / (am + d0), 0.5, 1.8);\n", kn);
        if (k->hdm & 2) sp(&s,
               "      float3 hq = hdo.Sample(sm0, hu).rgb; float hr = hq.g, hme = hq.b;\n"
               "      float hs = pow(saturate(dot(hN, normalize(hL + hn * 0.6))), lerp(10, 70, 1 - hr)) * (1 - hr) * lerp(0.10, 0.9, hme) * hq.r;\n"
               "      o.rgb = saturate(o.rgb + hs * %.3f * lerp(float3(1, 1, 1), t0.rgb * 1.6, hme) * saturate(i.d.rgb * 1.5));\n", ks);
        sp(&s, "    } }\n");
    }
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
           /* a shadow is no smoke: on snow the last effects pass cannot tell by the brightness and took fog and shade away from it */
           "  if (rea.z > 0 && rea.x == 1) po.m.a *= smoothstep(0.04, 0.2, max(o.r, max(o.g, o.b)));\n");
    /* materials: smoothness from the texture (bright blue-white = ice is smooth; flat areas, close to the texture's mean
     * three mips up, a little smoother than busy ones; the rest is rough stone, wood and cloth), metal 0. Colour alone
     * cannot tell metal: gold trims here are grey textures tinted by the vertex colour, as torch-lit stone is, and wood
     * has the hue of gold. The materials file (pbr_mat_load) sets metal and smoothness per texture: mtl = (listed, metal, smoothness) */
    if (k->pbr) sp(&s,
           "  { float2 u0 = i.t0.xy / (i.t0.w != 0 ? i.t0.w : 1)%s; float3 tb = tx0.SampleBias(sm0, u0, 3).rgb, al = t0.rgb;\n"
           "    float mx = max(al.r, max(al.g, al.b)), mn = min(al.r, min(al.g, al.b)), st = mx > 0.02 ? (mx - mn) / mx : 0;\n"
           "    float ice = smoothstep(0.45, 0.7, mx) * smoothstep(0.1, 0.25, st) * saturate((al.b - al.r) * 4);\n"
           "    float fl = 1 - saturate(abs(po.m.r - dot(tb, float3(0.299, 0.587, 0.114))) * 6);\n"
           "    po.m.g = 0.8 + 0.2 * (mtl.x > 0 ? mtl.y : 0); po.m.b = mtl.x > 0 ? mtl.z : saturate(0.3 + 0.25 * fl + 0.4 * ice);\n"
           "    if (rea.x == 2) po.m.b = 0;\n"          /* additive (fire, spells): adds nothing to the smoothness under it */
           "    if (mid.w > 0) po.c = float4(mid.rgb, 1); }\n",
           k->stage[0] == 2 ? " * tsz[0].xy" : "");
    if (getenv("GT_VCOLVIEW")) sp(&s, "  po.c.rgb = i.d.rgb;\n");   /* debug: the vertex colours alone */
    /* the level's vertices carry its baked, coloured light; what the game lights itself (heroes, monsters, things that
     * move) has grey ones */
    if (k->chr) sp(&s, "  %sif (max(abs(i.d.r - i.d.g), abs(i.d.g - i.d.b)) < 0.02) po.m.g = 0.6;\n", k->pbr ? "" : "po.m.g = 0.8; ");
    /* glowing lava falls (mtl.w 1): brightness 1 with G 0.3, read by the last effects pass */
    sp(&s, "  if (mtl.w == 1) po.m.rg = float2(1, 0.3);\n");
    sp(&s,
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
    static int last[3]; int *l = &last[t == blend_states ? 0 : t == depth_states ? 1 : 2];   /* mostly the one of the draw before */
    if (*l < n && !memcmp(t[*l].key, key, 32)) return t[*l].obj;
    for (int i = 0; i < n; i++) if (!memcmp(t[i].key, key, 32)) { *l = i; return t[i].obj; }
    return NULL;
}
static void add_state(StateEntry *t, int *n, int cap, const uint32_t *key, void *obj) {
    if (*n < cap) { memcpy(t[*n].key, key, 32); t[*n].obj = obj; (*n)++; }
}

static void apply_states(void) {
    /* blend */
    uint32_t bk[8] = {KREG(K_BLEND_EN) & 1, KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), KREG(K_BLEND_EQUATION), KREG(K_COLOR_MASK),
                      (KREG(K_BLEND_EN) & 1) && KREG(K_BLEND_SFACTOR) == 0x302 && KREG(K_BLEND_DFACTOR) == 0x303 && !(KREG(K_DEPTH_MASK) & 1)};   /* smoke and the like */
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
        /* its alpha = how much of the surface still shows through the smoke in front of it: solid draws set 1, what is
         * drawn over the scene without depth takes its share away and leaves the surface's material alone */
        d.RenderTarget[1].SrcBlendAlpha = bk[5] ? D3D11_BLEND_ZERO : D3D11_BLEND_ONE; d.RenderTarget[1].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        d.RenderTarget[1].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        if (bk[5] && d.RenderTarget[1].RenderTargetWriteMask) d.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALPHA;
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
    uint32_t rk[8] = {cull_on && (KREG(K_CULL_EN) & 1), KREG(K_CULL_FACE), ff, g_zoom != 1.0f || g_pan[0] != 0 || g_pan[1] != 0};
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

/* Vertices and indices into the rings: first index for DrawIndexed (base vertex 0: the indices count from the start of the ring), and at, the
 * first vertex. The rings stay open until the held draws are sent (batch_send). */
typedef struct { char *to; const char *from; size_t n; } CopyJob;
static void copy_part(void *a, int k, int m) { CopyJob *j = a; size_t x = (j->n * (size_t)k / (size_t)m) & ~(size_t)63, y = k + 1 == m ? j->n : (j->n * (size_t)(k + 1) / (size_t)m) & ~(size_t)63; memcpy(j->to + x, j->from + x, y - x); }
static int geom_push(const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, float gain, UINT *first, INT *at) {
    UINT vbytes = nv * sizeof(KVertex);
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (vbuf_pos + vbytes > VBUF_SIZE || ibuf_pos + ni * 4 > IBUF_SIZE) { (void)ctx; ip_wrap(); vbuf_pos = ibuf_pos = 0; mode = D3D11_MAP_WRITE_DISCARD; }
    if (!batch.vmap) {
        D3D11_MAPPED_SUBRESOURCE m, i;
        if (FAILED(ID3D11DeviceContext_Map(ctx_raw, (ID3D11Resource *)vbuf, 0, mode, 0, &m))) return 0;
        if (FAILED(ID3D11DeviceContext_Map(ctx_raw, (ID3D11Resource *)ibuf, 0, mode, 0, &i))) { ID3D11DeviceContext_Unmap(ctx_raw, (ID3D11Resource *)vbuf, 0); return 0; }
        batch.vmap = m.pData; batch.imap = i.pData;
    }
    KVertex *o = (KVertex *)((uint8_t *)batch.vmap + vbuf_pos);
    if (gain == 1.0f && nv >= 500) { CopyJob j = { (char *)o, (const char *)v, vbytes }; gpu_par_small(copy_part, &j, 8); }
    else if (gain == 1.0f) memcpy(o, v, vbytes);
    else for (uint32_t i = 0; i < nv; i++) {
        KVertex t = v[i];
        for (int k = 0; k < 3; k++) t.a[3][k] *= gain;
        o[i] = t;
    }
    uint32_t v0 = vbuf_pos / (UINT)sizeof(KVertex), *x = (uint32_t *)((uint8_t *)batch.imap + ibuf_pos);
    for (uint32_t i = 0; i < ni; i++) x[i] = idx[i] + v0;
    *at = (INT)v0; *first = ibuf_pos / 4;
    vbuf_pos += vbytes; ibuf_pos += ni * 4;
    return 1;
}
static uint32_t st_sent;         /* draws that went to the card, per stats period */
static void batch_send(void) {
    if (batch.vmap) { ID3D11DeviceContext_Unmap(ctx_raw, (ID3D11Resource *)vbuf, 0); ID3D11DeviceContext_Unmap(ctx_raw, (ID3D11Resource *)ibuf, 0); batch.vmap = batch.imap = NULL; }
    if (batch.n) { st_sent++; ID3D11DeviceContext_DrawIndexed(ctx_raw, batch.n, batch.first, 0); batch.n = 0; }
}
/* A draw whose state is set and whose geometry is pushed: with the held ones when nothing was sent since (a change of state sends them). */
static void batch_add(UINT first, UINT ni) {
    static int on = -1; if (on < 0) { const char *e = getenv("GT_MERGE"); on = !(e && *e == '0'); }
    if (batch.n && batch.first + batch.n != first) (void)ctx;
    if (!batch.n) batch.first = first;
    batch.n += ni;
    if (!on) (void)ctx;
}

/* Camera zoom out (GT_ZOOM = percent, 100..150): in a level, the perspective draws of the main 640x480 target get a
 * shorter focal length around the projection centre, like a wider field of view. comp_load() makes the matrix of each
 * draw once (g_comp); every reader of the composite matrix uses it, so lights, fog, ray tracing, motion vectors and
 * stains see the same camera. The game's culling is widened to match (g_cull_zoom, lift.py patch on 94A80). */
static float g_zoom_was[2] = {1, 1};   /* the zoom of the frame at this flip, and of the one before (ip_prev) */
static float g_view_zoom = 1.0f;   /* zoom and picture shift the culling must cover */
extern int gpu_scene_draws, g_rs_gen;
static void zoom_frame(void) {
    static int pct = -1, gen;
    if (pct < 0 || gen != g_rs_gen) { gen = g_rs_gen; const char *e = getenv("GT_ZOOM"); pct = e ? atoi(e) : 100; if (pct < 100) pct = 100; if (pct > 200) pct = 200; }
    float y;
    extern float g_cam_live[3];   /* live camera: zoom factor and picture shift from the pad (hle.c fill_state); GT_CAMLIVE=zoom,x,y sets a start value (tests) */
    static int live0; if (!live0) { live0 = 1; const char *e = getenv("GT_CAMLIVE"); if (e) sscanf(e, "%f,%f,%f", &g_cam_live[0], &g_cam_live[1], &g_cam_live[2]); }
    int lvl = gpu_scene_draws >= GT_SCENE_3D_MIN && hud_players_floor(&y);
    float z = lvl ? pct / 100.0f * g_cam_live[0] : 1.0f;
    if (z < 0.6f) z = 0.6f; if (z > 2.0f) z = 2.0f;
    g_pan[0] = lvl ? g_cam_live[1] : 0; g_pan[1] = lvl ? g_cam_live[2] : 0;
    if (z != g_zoom && g_cam_live[0] == 1.0f) LOG("[gpu] camera zoom %.2f\n", z);
    g_zoom_was[1] = g_zoom_was[0]; g_zoom_was[0] = g_zoom;
    g_zoom = z;
    z *= 1 + (fabsf(g_pan[0]) > fabsf(g_pan[1]) ? fabsf(g_pan[0]) : fabsf(g_pan[1])); if (z < 1.0f) z = 1.0f;   /* what the culling must cover */
    static int cull = -1; if (cull < 0) { const char *e = getenv("GT_ZOOMCULL"); cull = !(e && *e == '0'); }   /* GT_ZOOMCULL=0: debug, culling not widened */
    extern float g_cull_zoom; if (!g_det) g_cull_zoom = cull ? 1.0f / z : 1.0f;   /* netplay: net.c view_apply */
    g_view_zoom = cull ? z : 1.0f;
}
/* Netplay: the view this PC's picture needs, sent with the pad. High four bits: width, low four: zoom, each the first step of its table
 * that is wide enough. The usual screen shapes and zoom settings have a step of their own: every bit too much costs draws on all PCs. */
const float g_view_wide[16] = { 1.0f, 1.0667f, 1.125f, 1.2f, 1.25f, 1.3334f, 1.42f, 1.5f, 1.6f, 1.7778f, 1.7917f, 1.8f, 2.0f, 2.3f, 2.6667f, 3.15f };
const float g_view_zooms[16] = { 1.0f, 1.05f, 1.1f, 1.15f, 1.2f, 1.25f, 1.3f, 1.35f, 1.4f, 1.5f, 1.6f, 1.7f, 1.85f, 2.0f, 2.5f, 3.15f };
uint8_t gpu_view_need(void) {
    int w = 0, z = 0;
    while (w < 15 && g_view_wide[w] < g_wide - 0.0005f) w++;
    while (z < 15 && g_view_zooms[z] < g_view_zoom - 0.0005f) z++;
    return (uint8_t)(w << 4 | z);
}
/* The blade that points at a menu's line (show_optmenu 5E830) is a 3D object about 0.67 in front of the camera, sent in camera space. It
 * belongs to the page, so it is not zoomed: at zoom 130 it slid to the right, under the line's first letters. */
static int g_page_draw;
static int page_draw(const KVertex *v, uint32_t nv) {
    if ((g_zoom == 1.0f && g_pan[0] == 0 && g_pan[1] == 0) || !nv || !RD32(0x136978u)) return 0;   /* 136978: a menu of the game is open */
    if (kf(K_COMPOSITE + 48) != 0.0f || kf(K_COMPOSITE + 52) != 0.0f || kf(K_COMPOSITE + 60) != 0.0f) return 0;
    float w = v[0].a[0][2] * kf(K_COMPOSITE + 56);
    return w > 0.3f && w < 1.2f;
}
static void comp_load(void) {
    float *M = g_comp;
    for (int i = 0; i < 16; i++) M[i] = kf(K_COMPOSITE + i * 4);
    if ((g_zoom == 1.0f && g_pan[0] == 0 && g_pan[1] == 0) || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return;
    float s2 = M[12] * M[12] + M[13] * M[13] + M[14] * M[14];
    if (s2 < 1e-12f) return;
    if (g_page_draw) return;
    float bx = (M[0] * M[12] + M[1] * M[13] + M[2] * M[14]) / s2, by = (M[4] * M[12] + M[5] * M[13] + M[6] * M[14]) / s2;
    float k = 1.0f / g_zoom;
    for (int j = 0; j < 4; j++) {   /* screen x' = centre + (x - centre) / zoom */
        M[j] = M[j] * k + bx * (1 - k) * M[12 + j];
        M[4 + j] = M[4 + j] * k + by * (1 - k) * M[12 + j];
        M[j] += g_pan[0] * bx * M[12 + j]; M[4 + j] += g_pan[1] * by * M[12 + j];   /* live camera: the picture moves by this part of half a screen */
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

/* The world comes in thousands of strips of 3 to 6 corners, most of them with the state of the strip before (registers the same, nothing else drawn
 * or cleared in between). What draw_impl works out from the state is kept here and used again; what looks at the vertices runs for each strip.
 * dc_gen moves with everything else that changes the state. GT_AGAIN=0: off (to compare). */
extern uint32_t g_kreg_gen;
static struct { int ok; uint32_t gen, frame, dgen; int rs; TexEntry *t; ID3D11ShaderResourceView *srv; int rw, rh, wat; float rf, fire; } again;
static uint32_t st_again;
static void draw_state(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, int hooks);
static int again_on(void) {   /* the test settings that look at single draws need the long way */
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("GT_AGAIN"); on = !(e && *e == '0');
        static const char *const k[] = { "GT_DRAWLOG", "GT_DRAWSTACK", "GT_TEXCOUNT", "GT_SKIPTEX", "GT_FIRELOG", "GT_FLASHLOG", "GT_WHITEPROBE", "GT_SKIPPAL", "GT_PBRPICK", "GT_TEXCHK" };
        for (int i = 0; i < (int)(sizeof k / sizeof *k); i++) if (getenv(k[i])) on = 0;
    }
    return on;
}

static void draw_impl(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    st_draws++; st_verts += nv;
    int pg = page_draw(v, nv); if (pg != g_page_draw) { g_page_draw = pg; dc_gen++; }
    if (again.ok && again.gen == g_kreg_gen && again.frame == frame_no && again.dgen == dc_gen && dc.gen == dc_gen && again.rs == g_rs_gen && topo == KTOPO_TRIS && ni && !bug_rec) {
        ip_mv0 = -1;
        scene_cnt++;
        int ch = up_before(0) | gore_on_draw(v, nv) | fx_on_draw(v, nv) | up_before(1) | mv_on_draw();
        if (!ch && again.dgen == dc_gen) {
            TexEntry *t = again.t; UINT first; INT base;
            st_again++;
            fx_sm_draw(topo, v, nv, idx, ni, &dc.vc);
            if (again.wat) fx_wat_draw(topo, v, nv, idx, ni, &dc.vc, again.rf, t->anim >= 3, t, t->key, !t->steady && t->loop);
            gore_cap_draw(topo, v, nv, idx, ni);
            wx_cap_draw(topo, v, nv, idx, ni);
            fx_rt_draw(topo, v, nv, idx, ni, t && t->cut ? t->mask : NULL, again.rw, again.rh, t ? t->base : again.srv ? 0 : 0xFFFFFF, t && t->anim >= 3);
            mv_rec_draw(topo, v, nv, idx, ni, t, again.srv, again.rw, again.rh);
            fx_light_draw(v, nv, t && t->has_mean ? t->mean : NULL, t ? t->key : "-", t ? &t->add_layer : NULL);
            if (!geom_push(v, nv, idx, ni, again.fire, &first, &base)) return;
            batch_add(first, ni);
            ip_rec_draw(topo, v, nv, ni, first, base, ip_mv0);
            mv_draw_again(ni, first, 0);
            return;
        }
        again.ok = 0; draw_state(topo, v, nv, idx, ni, 1 + ch);
        return;
    }
    again.ok = 0; draw_state(topo, v, nv, idx, ni, 0);
}
/* hooks: 0 = not run for this draw yet, 1 = run, 2 = run and they changed the state */
static void draw_state(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, int hooks) {
    static int nodraw = -1;
    if (nodraw < 0) { const char *e = getenv("GT_NODRAW"); nodraw = e && *e && *e != '0'; }
    if (nodraw || !ready() || !ni) return;
    ip_mv0 = -1;
    {   /* Cinematic letterbox: the game frames some moments (Sumner speaking in the Tower, the crystals at the start)
         * with full-width black bars, an 8x8 black texture blitted over the top / bottom of the 4:3 screen; nothing
         * is drawn in them. On a wide screen they are boxes floating over the picture: dropped. Matched: a 2D (ortho)
         * textured quad, all four vertices black (<= 0.02), spanning the full width and touching exactly one of the top or
         * bottom edges (a full-screen black fade touches both and stays), and only after a 3D scene (300+ 3D draws
         * so far this frame): 2D screens such as name entry keep their black boxes. GT_LETTERBOX=1 keeps them all. */
        static int keep = -1, keep_gen; extern int g_rs_gen;
        if (keep < 0 || keep_gen != g_rs_gen) { keep_gen = g_rs_gen; const char *e = getenv("GT_LETTERBOX"); keep = e && atoi(e) ? 1 : 0; }
        if (!keep && scene_cnt >= GT_SCENE_3D_MIN && nv == 4 && kf(K_COMPOSITE + 56) == 0.0f && kf(K_COMPOSITE + 48) == 0.0f && kf(K_COMPOSITE + 52) == 0.0f) {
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
    if ((size_t)nv * sizeof(KVertex) > VBUF_SIZE || (size_t)ni * 4 > IBUF_SIZE) return;
    bind_targets();
    comp_load();
    {   /* Wide picture: a blended 2D picture that covers the whole 4:3 screen over a 3D scene (the weapon splash that fades in
         * before a level's map, a fade to black, a flash) reached only the middle, so the level stayed visible left and right
         * of it. The same draw is repeated over both sides: black with the picture's alpha when it is textured, its own colour
         * when it is not. GT_WIDESIDES=0: off (test). */
        static int in_side, on = -1;
        if (on < 0) { const char *e = getenv("GT_WIDESIDES"); on = !(e && *e == '0'); }
        if (on && !in_side && cur_rt && cur_rt->k > 1 && scene_cnt >= GT_SCENE_3D_MIN && nv == 4 && (KREG(K_BLEND_EN) & 1) &&
            kf(K_COMPOSITE + 56) == 0.0f && kf(K_COMPOSITE + 48) == 0.0f && kf(K_COMPOSITE + 52) == 0.0f) {
            float x0 = 9, x1 = -9, y0 = 9, y1 = -9;
            for (int k = 0; k < 4; k++) {
                float x = v[k].a[0][0], y = v[k].a[0][1];
                x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1; y0 = y < y0 ? y : y0; y1 = y > y1 ? y : y1;
            }
            /* the picture comes as one quad or as 2 x 2 tiles: each piece that touches the left or right edge of the 4:3 screen
             * and is a big part of it gets its side */
            int tl = x0 <= -0.99f && x0 >= -1.05f, tr = x1 >= 0.99f;
            if ((tl || tr) && x1 - x0 >= 0.9f && y1 - y0 >= 0.6f) {
                int tex = (KREG(K_SHADER_STAGE_PROG) & 0x1F) != 0;
                float kk = cur_rt->k, mid = (x0 + x1) * 0.5f;
                in_side = 1;
                for (int side = 0; side < 2; side++) {
                    if (side == 0 ? !tl : !tr) continue;
                    KVertex q[4];
                    memcpy(q, v, sizeof q);
                    for (int k = 0; k < 4; k++) {
                        int left = v[k].a[0][0] < mid;
                        q[k].a[0][0] = side == 0 ? (left ? -kk : -1.0f) : (left ? 1.0f : kk);
                        if (tex) { q[k].a[3][0] = q[k].a[3][1] = q[k].a[3][2] = 0; q[k].a[9][0] = v[0].a[9][0]; q[k].a[9][1] = v[0].a[9][1]; }
                    }
                    draw_impl(topo, q, 4, idx, ni);
                }
                in_side = 0;
                bind_targets();
                comp_load();
            }
        }
    }
    {   /* perspective draws of this frame (the w row of the composite matrix is not constant) */
        float a = kf(K_COMPOSITE + 48), b = kf(K_COMPOSITE + 52), c = kf(K_COMPOSITE + 56);
        if (a * a + b * b + c * c > 1e-12f && !hooks) scene_cnt++;
    }
    if (hooks > 1) { dc_gen++; bind_targets(); }
    if (!hooks) {
        if (up_before(0)) { dc_gen++; bind_targets(); }
        if (gore_on_draw(v, nv)) { dc_gen++; bind_targets(); }
        if (fx_on_draw(v, nv)) { dc_gen++; bind_targets(); }
        if (up_before(1)) { dc_gen++; bind_targets(); }
        if (mv_on_draw()) { dc_gen++; bind_targets(); }
    }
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
    fx_sm_draw(topo, v, nv, idx, ni, &vc);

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
    again.wat = 0;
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
    key.pbr = g_fx.pbr && g_fx.lit && (key.stage[0] == 1 || key.stage[0] == 2);
    key.chr = g_fx.smooth && g_fx.lit;
    key.hdm = hdm_tex && hdm_nrm && key.stage[0] == 1 ? (hdm_orm ? 3 : 1) : 0;
    if (g_wt.on && g_fx.lit && tex_last[0] && key.stage[0]) {
        int mi = pbr_mat_find(tex_last[0]); float rf = mi >= 0 ? pbr_mat[mi].refl : -1;
        /* GITHUB #14: the lava floors of the mountain realm (Cliff) looked "under glass": lava is a looping animation
         * like water and got water's full mirror. A warm mean colour (red well over blue and over green) = lava, hot
         * rock, blood: a weak mirror, GT_REFLECTLAVA percent of water's (15). Water is green or blue in every realm. */
        if (rf < 0 && (tex_last[0]->base >> 24)) {
            static float lava = -1; static int lgen = -1;
            if (lgen != g_rs_gen) { lgen = g_rs_gen; const char *e = getenv("GT_REFLECTLAVA"); lava = (e ? (float)atof(e) : 15.0f) / 100.0f; if (lava < 0.01f) lava = 0.01f; if (lava > 1) lava = 1; }
            uint32_t b = tex_last[0]->base; float cr = (float)(b >> 16 & 255), cg = (float)(b >> 8 & 255), cb = (float)(b & 255);
            if (cr > cb * 1.4f + 8 && cr > cg * 1.1f) rf = -lava;
        }
        if (rf != 0) { again.wat = 1; again.rf = rf; }
        if (rf > 0 && g_rig) g_rig->fill(g_rig->fill_arg, 0, 1);
        if (rf != 0) fx_wat_draw(topo, v, nv, idx, ni, &vc, rf, tex_last[0]->anim >= 3, tex_last[0], tex_last[0]->key,
                               !tex_last[0]->steady && tex_last[0]->loop);
    }
    if (g_fx.lit && srvs[0] && tex_last[0] && lava_fall(tex_last[0])) pc.mtl[3] = 1;   /* it gives light, so it takes no shade and no light */
    if (key.pbr && tex_last[0]) {
        TexEntry *t = tex_last[0];
        int mi = pbr_mat_find(t);
        if (mi >= 0) { pc.mtl[0] = 1; pc.mtl[1] = pbr_mat[mi].metal; pc.mtl[2] = pbr_mat[mi].smooth; }
        static int pick = -1; if (pick < 0) pick = getenv("GT_PBRPICK") != NULL;
        if (pick) {   /* GT_PBRPICK=1: every lit texture in a colour of its own, logged once with its hash (for the materials file) */
            uint32_t q = (uint32_t)(t->hash ^ t->hash >> 32) * 0x9E3779B1u;
            pc.mid[0] = (q >> 24 & 0xFF) / 255.0f; pc.mid[1] = (q >> 16 & 0xFF) / 255.0f; pc.mid[2] = (q >> 8 & 0xFF) / 255.0f; pc.mid[3] = 1;
            { static uint64_t seen[2048]; static int ns; int dup = 0;
                for (int j = 0; j < ns; j++) if (seen[j] == t->hash) { dup = 1; break; }
                if (!dup && ns < 2048) { seen[ns++] = t->hash; LOG("[pbr] pick a%07X f%u %016llX colour %02X%02X%02X %dx%d texmat %d blend %d %X/%X zmask %d atest %d nv %u key %s\n", t->addr, frame_no, (unsigned long long)t->hash, q >> 24 & 0xFF, q >> 16 & 0xFF, q >> 8 & 0xFF, t->w, t->h,
                    (int)(KREG(K_TEXMAT_EN) & 1), (int)(KREG(K_BLEND_EN) & 1), KREG(K_BLEND_SFACTOR), KREG(K_BLEND_DFACTOR), (int)(KREG(K_DEPTH_MASK) & 1), (int)(KREG(K_ALPHA_TEST_EN) & 1), nv, t->key); } }
        }
    }
    gore_cap_draw(topo, v, nv, idx, ni);
    wx_cap_draw(topo, v, nv, idx, ni);
    fx_rt_draw(topo, v, nv, idx, ni, srvs[0] && tex_last[0] && tex_last[0]->cut ? tex_last[0]->mask : NULL,
               key.stage[0] == 2 ? (int)(1 / pc.tsz[0][0] + 0.5f) : 1, key.stage[0] == 2 ? (int)(1 / pc.tsz[0][1] + 0.5f) : 1,
               srvs[0] && tex_last[0] ? tex_last[0]->base : srvs[0] ? 0 : 0xFFFFFF, srvs[0] && tex_last[0] && tex_last[0]->anim >= 3);
    mv_rec_draw(topo, v, nv, idx, ni, srvs[0] ? tex_last[0] : NULL, srvs[0], key.stage[0] == 2 ? (int)(1 / pc.tsz[0][0] + 0.5f) : 1,
                key.stage[0] == 2 ? (int)(1 / pc.tsz[0][1] + 0.5f) : 1);
    fx_light_draw(v, nv, srvs[0] && tex_last[0] && tex_last[0]->has_mean ? tex_last[0]->mean : NULL, srvs[0] && tex_last[0] ? tex_last[0]->key : "-", srvs[0] && tex_last[0] ? &tex_last[0]->add_layer : NULL);
    {   /* GT_TEXCOUNT=prefix (debug): how many draws a frame use that texture, mean over 60 frames, with the sum of their opacity */
        static const char *pf; static int init, cnt; static float sum; static uint32_t f0;
        if (!init) { init = 1; pf = getenv("GT_TEXCOUNT"); f0 = frame_no; }
        if (pf && frame_no >= f0 + 60) { if (cnt) LOG("[texcount] f%u t=%.1f: %.1f draws a frame, opacity %.2f\n", frame_no, sched_now_100ns() / 1e7, cnt / (float)(frame_no - f0), sum / (frame_no - f0)); f0 = frame_no; cnt = 0; sum = 0; }
        if (pf && srvs[0] && tex_last[0] && !strncmp(tex_last[0]->key, pf, strlen(pf))) { cnt++; sum += v[0].a[3][3]; }
    }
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
    if (bug_rec && tex_last[0] && kf(K_COMPOSITE + 56) != 0.0f) {   /* F12: the textured draws near the middle of the picture, where the hero is */
        TexEntry *t = tex_last[0]; float sx = 0, sy = 0; int m = 0;
        for (uint32_t i = 0; i < nv; i++) {
            const float *q = v[i].a[0];
            float w = kf(K_COMPOSITE + 48) * q[0] + kf(K_COMPOSITE + 52) * q[1] + kf(K_COMPOSITE + 56) * q[2] + kf(K_COMPOSITE + 60);
            if (w <= 0) continue;
            sx += (g_comp[0] * q[0] + g_comp[1] * q[1] + g_comp[2] * q[2] + g_comp[3]) / w;
            sy += (g_comp[4] * q[0] + g_comp[5] * q[1] + g_comp[6] * q[2] + g_comp[7]) / w;
            m++;
        }
        if (m && fabsf(sx / m - 320) < 110 && fabsf(sy / m - 240) < 110) {
            int own = t == hdm_tex, same = 1;   /* same: is the game's memory still what the texture was made from? */
            if (!own) {
                TexFmt f = tex_format((t->fmt >> 8) & 0xFF); int lv = (t->fmt >> 16) & 15;
                uint64_t now = hash_mem(t->addr, tex_bytes(f, t->w, t->h, lv < 1 || (!f.swizzled && f.kind < TF_DXT1) ? 1 : lv, t->pitch), 0xCBF29CE484222325ull);
                if (t->pal_len) now = hash_mem(t->pal_addr, t->pal_len * 4, now);
                same = now == t->hash;
            }
            LOG("[draw] %.0f %.0f nv %u tex %08X %dx%d fmt %X made f%u memory %s blend %u key %s hd %s\n", sx / m, sy / m, nv, own ? 0 : t->addr, t->w, t->h, t->fmt,
                t->made_frame, own ? "hero" : same ? "same" : "CHANGED", KREG(K_BLEND_EN) & 1, t->key[0] ? t->key : "-", t->hd_id >= 0 ? (t->hd >= 0 ? "loading" : "yes") : "no");
        }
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
    UINT first = 0; INT base = 0;
    if (!g_rig && !geom_push(v, nv, idx, ni, fire_k, &first, &base)) return;
    if (dc.topo < 0 || (dc.rig && !g_rig)) {   /* the same for every draw */
        UINT stride = sizeof(KVertex), zero = 0;
        DC_RAW(IASetInputLayout, layout);
        DC_RAW(IASetVertexBuffers, 0, 1, &vbuf, &stride, &zero);
        DC_RAW(IASetIndexBuffer, ibuf, DXGI_FORMAT_R32_UINT, 0);
        DC_RAW(VSSetShader, vs, NULL, 0);
        DC_RAW(VSSetConstantBuffers, 0, 1, &vs_cb);
        DC_RAW(PSSetConstantBuffers, 0, 1, &ps_cb);
        DC_RAW(PSSetShaderResources, 0, 4, srvs);
        DC_RAW(PSSetSamplers, 0, 4, smps);
        memcpy(dc.srv, srvs, sizeof srvs); memcpy(dc.smp, smps, sizeof smps);
        dc.rig = 0;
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
    if (key.hdm) { ID3D11ShaderResourceView *x[2] = {hdm_nrm->srv, hdm_orm ? hdm_orm->srv : NULL}; DC_RAW(PSSetShaderResources, 11, 2, x); }
    if (g_rig) { rig_draw(ni); return; }
    batch_add(first, ni);
    ip_rec_draw(topo, v, nv, ni, first, base, ip_mv0);
    mv_draw_again(ni, first, 0);
    /* 3D into the game's picture, no hero model; not the overlay of a hit (it looks at the vertices) */
    if (topo == KTOPO_TRIS && !hdm_tex && cur_rt->w == 640 && cur_rt->h == 480 && !((key.ctl & 0xFF) >= 2 && KREG(K_COMB_COLOR_ICW + 4) == 0x09040000 && KREG(K_COMB_ALPHA_ICW + 4) == 0x191C0000) && again_on() &&
        kf(K_COMPOSITE + 48) * kf(K_COMPOSITE + 48) + kf(K_COMPOSITE + 52) * kf(K_COMPOSITE + 52) + kf(K_COMPOSITE + 56) * kf(K_COMPOSITE + 56) > 1e-12f) {
        again.ok = 1; again.gen = g_kreg_gen; again.frame = frame_no; again.dgen = dc_gen; again.rs = g_rs_gen; again.fire = fire_k;
        again.srv = srvs[0]; again.t = srvs[0] ? tex_last[0] : NULL;
        again.rw = key.stage[0] == 2 ? (int)(1 / pc.tsz[0][0] + 0.5f) : 1; again.rh = key.stage[0] == 2 ? (int)(1 / pc.tsz[0][1] + 0.5f) : 1;
    }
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
    ip_rec_clear(flags);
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
    static ID3D11PixelShader *nis, *nis_last; static ID3D11Texture2D *nis_t[2]; static ID3D11ShaderResourceView *nis_srv[2]; static ID3D11Buffer *nis_cb; static int nis_failed;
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
            if (g_nis && !nis && !nis_failed) {   /* NIS (nis.h): its shader, the two filter tables, the last pass without RCAS */
                size_t n = strlen(rcas_ps_src) + 32; char *last = malloc(n);
                snprintf(last, n, "#define NO_SHARPEN 1\n%s", rcas_ps_src);
                ID3DBlob *a = compile(nis_ps_src, "ps_5_0"), *b = compile(last, "ps_5_0");
                free(last);
                if (a) { ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(a), ID3D10Blob_GetBufferSize(a), NULL, &nis); ID3D10Blob_Release(a); }
                if (b) { ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &nis_last); ID3D10Blob_Release(b); }
                for (int i = 0; i < 2; i++) {
                    D3D11_TEXTURE2D_DESC td = {2, 64, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
                    D3D11_SUBRESOURCE_DATA sd = {i ? kNisCoefUsm : kNisCoefScale, 8 * sizeof(float), 0};
                    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, &sd, &nis_t[i])))
                        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)nis_t[i], NULL, &nis_srv[i]);
                }
                D3D11_BUFFER_DESC bd = {48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
                ID3D11Device_CreateBuffer(dev, &bd, NULL, &nis_cb);
                if (!nis || !nis_last || !nis_srv[0] || !nis_srv[1] || !nis_cb) { nis_failed = 1; LOG("[gpu] NIS failed: FSR 1 instead\n"); }
                else LOG("[gpu] NIS ready\n");
            }
            int use_nis = g_nis && !nis_failed;
            if (use_nis) {   /* sharpness: 0.4 with the Sharpen setting off, up to 0.8 (NVIDIA's own default is 0.5) */
                float k[12]; nis_config(0.4f + 0.4f * post_pp[0], k);
                ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)nis_cb, 0, NULL, k, 0, 0);
                ID3D11DeviceContext_PSSetConstantBuffers(ctx, 1, 1, &nis_cb);
                ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 2, nis_srv);
            }
            ID3D11DeviceContext_PSSetShader(ctx, use_nis ? nis : easu, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
            ID3D11DeviceContext_Draw(ctx, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
            if (use_nis) { ID3D11ShaderResourceView *no2[2] = {NULL, NULL}; ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 2, no2); }
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bb_rtv, NULL);
            ID3D11DeviceContext_PSSetShader(ctx, use_nis ? nis_last : rcas, NULL, 0);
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
    ip_mv0 = mv_add(&d);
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
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) v->R[i * 3 + k] = sg[i] * stain_f32(view_cam() + i * 16 + k * 4); v->eye[i] = stain_f32(view_cam() + 0x30 + i * 4); }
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
    if (!g_mv.found) g_mv.found = (rig_drain(), mv_match)(dev, ctx, &v, compile, &g_mv.st);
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

static void ip_rec_blur(Surface *rt);
static void blur_paint(Surface *s, ID3D11ShaderResourceView *mv, ID3D11ShaderResourceView *z, int vw, int vh);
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
        if (!g_mv.found) g_mv.found = (rig_drain(), mv_match)(dev, ctx, &v, compile, &g_mv.st);
        if (!g_mv.found || !mv_draw(dev, ctx, &v, g_blur.mv.rtv, g_blur.z.rtv, &g_mv.st)) return;
    }
    dc_gen++;
    if (!g_mv.st.ok || g_mv.st.reset) return;                 /* camera cut: nothing to smear */
    blur_paint(s, mv, z, vw, vh);
    ip_rec_blur(s);
}
/* The three passes over a picture. GT_FG=3 runs them again on each of its in-between pictures (ip_draw_frame), with the real frame's vectors. */
static void blur_paint(Surface *s, ID3D11ShaderResourceView *mv, ID3D11ShaderResourceView *z, int vw, int vh) {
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
        g_mv.want = g_mv.win || g_up.want || blur_on() || ip_multi_want();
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
    int win = g_mv.log || g_mv.view || vkp_fg_targets(sh), want = win || g_up.want || blur_on() || ip_multi_want();
    g_mv.win = win; g_mv.found = 0;
    if (!g_mv.want) { g_mv.want = want; return; }
    g_mv.want = want;
    if (!vkp_fg_mid()) mv_light(!win && !g_up.want && !blur_on());   /* GT_FG=3 alone: nobody draws the vectors */
    if (vkp_fg_mid()) { mv_skip(); g_mv.st.ok = 0; g_mv.hud_on = g_mv.persp = 0; g_mv.scene = NULL; return; }
    if (g_mv.st.ok) {
        if (g_mv.view && g_mv.ps_view && g_mv.have_prev && bb_rtv) mv_pass(g_mv.ps_view, bb_rtv, bb_w, bb_h);
        if (g_mv.prev.tex) { ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_mv.prev.tex, (ID3D11Resource *)g_mv.hud.tex); g_mv.have_prev = 1; }
    } else g_mv.have_prev = 0;
    mv_flip();
    g_mv.st.ok = 0; g_mv.hud_on = g_mv.persp = 0; g_mv.scene = NULL;
}

/* ---------------- our own in-between frames (GT_INTERP=1, with the Vulkan picture) ----------------
 * Every clear and draw of the 640x480 surfaces is kept: its state, its constants and a copy of its vertices (ip_buf takes the
 * ring's bytes as they are, one copy per stretch of the ring). At the flip the ones of the shown surface are drawn once more
 * into a surface of our own, with every 3D vertex moved half a frame back: strips that mvec.c found in the last frame to half
 * way between there and here, the rest (particles, the HUD's 3D bits) with the camera only, and the view half way too. 2D
 * draws stay where they are. The picture is then shown like the real one, HUD and all, and AMD's frame generation swap chain
 * shows it between the last frame and this one instead of the frame it would make (vk_fg.c). The scene effects run on it as on
 * the real one (ip_rec_fx). Not yet with motion blur or FSR 3 upscaling: those frames go to AMD's own. */
#define IP_BYTES (96u << 20)
#define IP_MAX_V (IP_BYTES / sizeof(KVertex))
#define IP_IBYTES (16u << 20)
#define IP_MAX_OP 32768
typedef struct {
    Surface *rt; int clear, has_z, has_mat, topo;   /* clear: 1 a clear, 2 the scene effects (fx_apply) */
    UINT first; INT base; uint32_t ni, nv;
    ID3D11PixelShader *ps; ID3D11ShaderResourceView *srv[4]; ID3D11SamplerState *smp[4];
    void *bs, *ds, *rs; uint32_t blend_color; UINT sref; int vc, pc;
    ID3D11ShaderResourceView *x[2]; int rig;                   /* normal and roughness map of an HD model; rig: an item (g_ip.rig) + 1 */
    uint32_t own;                                              /* srv[k] this draw holds a reference of (bits) */
    uint32_t flags, ccol, ch, cv, cz, zfmt;                    /* a clear: the registers it read */
} IpOp;                                                        /* draws of one state in a row are one */
typedef struct { Surface *rt; int persp, mv0; INT base; uint32_t nv; } IpStrip;   /* the vertices of each of the game's draws, for ip_prev */
typedef struct { RigConst c; float pm[3][4]; void **gpu; uint32_t v0, i0; int rec; Surface *rt; } IpRig;   /* an item: its matrix here (c.M) and in the last frame */
#define IP_MAX_RIG 4096
static struct {
    IpRig rig[IP_MAX_RIG]; uint32_t nrig;
    int rec, over, failed, frames, made, skipped, cuts, multi, same, shown;
    ID3D11Buffer *vb, *ib, *pb; IpStrip *st; uint32_t nst; ID3D11VertexShader *vs; ID3D11InputLayout *il;
    UINT src0, dst0, isrc0, idst0;                             /* the ring from src0 to vbuf_pos goes to dst0; the same for the indices */
    IpOp *op; uint32_t n; VSConst *vc; PSConst *pc; uint32_t nvc, npc;
    float (*pos)[4]; ID3D11Buffer *tb; int ready, nref; uint32_t top;   /* ready: pb holds this frame's old places (ip_prev); tb: the time t */
    Surface s; ZSurface z; FxTex out; ID3D11Texture2D *shared;
    uint64_t moved, still;
    __typeof__(g_fx) fx, keep;                                /* the effects' state as the real frame ran them; ours meanwhile */
} g_ip;

static void ip_flush(void) {   /* the rings' bytes since src0 into ours, before the rings start again */
    if (!g_ip.rec || g_ip.over) { g_ip.src0 = vbuf_pos; g_ip.isrc0 = ibuf_pos; return; }
    UINT len = vbuf_pos > g_ip.src0 ? vbuf_pos - g_ip.src0 : 0, il = ibuf_pos > g_ip.isrc0 ? ibuf_pos - g_ip.isrc0 : 0;
    if (g_ip.dst0 + len > IP_BYTES || g_ip.idst0 + il > IP_IBYTES) { g_ip.over = 1; return; }
    D3D11_BOX b = {g_ip.src0, 0, 0, g_ip.src0 + len, 1, 1}, ib = {g_ip.isrc0, 0, 0, g_ip.isrc0 + il, 1, 1};
    if (len) ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)g_ip.vb, 0, g_ip.dst0, 0, 0, (ID3D11Resource *)vbuf, 0, &b);
    if (il) ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)g_ip.ib, 0, g_ip.idst0, 0, 0, (ID3D11Resource *)ibuf, 0, &ib);
    g_ip.dst0 += len; g_ip.src0 = vbuf_pos; g_ip.idst0 += il; g_ip.isrc0 = ibuf_pos;
}
static void ip_wrap(void) { ip_flush(); g_ip.src0 = g_ip.isrc0 = 0; }

static int ip_init(void) {
    if (g_ip.vb) return 1;
    if (g_ip.failed) return 0;
    g_ip.failed = 1;
    g_ip.op = malloc(IP_MAX_OP * sizeof *g_ip.op); g_ip.st = malloc(IP_MAX_OP * sizeof *g_ip.st); g_ip.vc = malloc(IP_MAX_OP * sizeof *g_ip.vc); g_ip.pc = malloc(IP_MAX_OP * sizeof *g_ip.pc);
    g_ip.pos = malloc(IP_MAX_V * sizeof *g_ip.pos);
    if (!g_ip.op || !g_ip.st || !g_ip.vc || !g_ip.pc || !g_ip.pos) return 0;
    D3D11_BUFFER_DESC bd = {IP_BYTES, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_ip.vb))) return 0;
    bd.ByteWidth = IP_IBYTES; bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_ip.ib))) return 0;
    bd.ByteWidth = (UINT)(IP_MAX_V * 16); bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_ip.pb))) return 0;
    bd.ByteWidth = 16; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.Usage = D3D11_USAGE_DEFAULT; bd.CPUAccessFlags = 0;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_ip.tb))) return 0;
    /* the game's vertex shader with the position between the last frame's (a second stream) and this one's */
    char src[4096];
    const char *a = strstr(vs_src, "float4 a0:A0;"), *p = strstr(vs_src, "float4 p = i.a0;");
    if (!a || !p) return 0;
    snprintf(src, sizeof src, "cbuffer IpT : register(b1) { float4 ipt; };\n%.*sfloat4 mp:P; %.*sfloat4 p = float4(i.mp.xyz + ipt.x * (i.a0.xyz - i.mp.xyz), i.a0.w);%s", (int)(a - vs_src), vs_src, (int)(p - a), a,
             p + strlen("float4 p = i.a0;"));
    ID3DBlob *b = compile(src, "vs_5_0");
    if (!b) return 0;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_ip.vs);
    static const int attrs[] = {0, 3, 4, 5, 9, 10, 11, 12};
    D3D11_INPUT_ELEMENT_DESC el[9];
    for (int i = 0; i < 8; i++) {
        el[i].SemanticName = "A"; el[i].SemanticIndex = attrs[i]; el[i].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        el[i].InputSlot = 0; el[i].AlignedByteOffset = attrs[i] * 16; el[i].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
        el[i].InstanceDataStepRate = 0;
    }
    el[8] = el[0]; el[8].SemanticName = "P"; el[8].SemanticIndex = 0; el[8].InputSlot = 1; el[8].AlignedByteOffset = 0;
    HRESULT hr = ID3D11Device_CreateInputLayout(dev, el, 9, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &g_ip.il);
    ID3D10Blob_Release(b);
    if (FAILED(hr) || !g_ip.vs) return 0;
    g_ip.failed = 0;
    LOG("[ip] our own in-between frames: on\n");
    return 1;
}

static void ip_rec_clear(uint32_t flags) {
    if (!g_ip.rec || g_ip.over || !cur_rt || cur_rt->w != 640 || cur_rt->h != 480) return;
    if (g_ip.n == IP_MAX_OP) { g_ip.over = 1; return; }
    IpOp *o = &g_ip.op[g_ip.n++];
    memset(o, 0, sizeof *o);
    o->rt = cur_rt; o->clear = 1; o->has_z = cur_zs != NULL; o->flags = flags;
    o->ccol = KREG(K_COLOR_CLEAR); o->ch = KREG(K_CLEAR_RECT_H); o->cv = KREG(K_CLEAR_RECT_V);
    o->cz = KREG(K_ZSTENCIL_CLEAR); o->zfmt = (KREG(K_SURF_FORMAT) >> 4) & 0xF;
}

static void ip_rec_fx(void) {   /* the scene effects ran on the real frame: run them on ours at the same place */
    if (!g_ip.rec || g_ip.over || !g_fx.scene) return;
    if (g_ip.n == IP_MAX_OP) { g_ip.over = 1; return; }
    IpOp *o = &g_ip.op[g_ip.n++];
    memset(o, 0, sizeof *o);
    o->rt = g_fx.scene; o->clear = 2;
    g_ip.fx = g_fx;
}

static void ip_rec_blur(Surface *rt) {   /* motion blur ran on the real frame, before the HUD: the same on ours */
    if (!g_ip.rec || g_ip.over) return;
    if (g_ip.n == IP_MAX_OP) { g_ip.over = 1; return; }
    IpOp *o = &g_ip.op[g_ip.n++];
    memset(o, 0, sizeof *o);
    o->rt = rt; o->clear = 3;
}

/* One draw as it was set: the game's (ip_rec_draw, from dc) or a stain's (gore_draw_stains). */
static void ip_rec_core(Surface *rt, int topo, const KVertex *v, uint32_t nv, uint32_t ni, UINT first, INT base, int mv0, int has_z, int has_mat,
                        ID3D11PixelShader *ps, ID3D11ShaderResourceView *const srv[4], ID3D11SamplerState *const smp[4], void *bs, uint32_t blend_color,
                        void *ds, UINT sref, void *rs, const VSConst *vc, const PSConst *pc) {
    if (!g_ip.rec || g_ip.over || !rt || rt->w != 640 || rt->h != 480) return;
    if (g_ip.n == IP_MAX_OP || g_ip.nst == IP_MAX_OP) { g_ip.over = 1; return; }
    INT delta = ((INT)g_ip.dst0 - (INT)g_ip.src0) / (INT)sizeof(KVertex), id = ((INT)g_ip.idst0 - (INT)g_ip.isrc0) / 4;   /* from the rings to ours */
    INT b = base + delta;
    if (b < 0 || (UINT)b + nv > IP_MAX_V || (INT)ibuf_pos / 4 + id > (INT)(IP_IBYTES / 4)) { g_ip.over = 1; return; }
    IpStrip *q = &g_ip.st[g_ip.nst++];
    q->rt = rt; q->mv0 = mv0; q->base = b; q->nv = nv;
    q->persp = vc->M[12] * vc->M[12] + vc->M[13] * vc->M[13] + vc->M[14] * vc->M[14] > 1e-12f;
    for (uint32_t i = 0; i < nv; i++) memcpy(g_ip.pos[b + i], v[i].a[0], 16);
    if (!g_ip.nvc || memcmp(&g_ip.vc[g_ip.nvc - 1], vc, sizeof *vc)) g_ip.vc[g_ip.nvc++] = *vc;
    if (!g_ip.npc || memcmp(&g_ip.pc[g_ip.npc - 1], pc, sizeof *pc)) g_ip.pc[g_ip.npc++] = *pc;
    IpOp *o = g_ip.n ? &g_ip.op[g_ip.n - 1] : NULL;
    ID3D11ShaderResourceView *x[2] = { hdm_tex && hdm_nrm ? hdm_nrm->srv : NULL, hdm_tex && hdm_orm ? hdm_orm->srv : NULL };
    if (o && !o->clear && !o->rig && o->x[0] == x[0] && o->x[1] == x[1] && o->rt == rt && o->has_z == has_z && o->has_mat == has_mat && o->topo == topo && o->ps == ps && o->bs == bs && o->ds == ds && o->rs == rs &&
        o->blend_color == blend_color && o->sref == sref && o->vc == (int)g_ip.nvc - 1 && o->pc == (int)g_ip.npc - 1 && o->base == delta && o->first + o->ni == first + (UINT)id &&
        !memcmp(o->srv, srv, sizeof o->srv) && !memcmp(o->smp, smp, sizeof o->smp)) { o->ni += ni; o->nv += nv; return; }
    o = &g_ip.op[g_ip.n++];
    o->rt = rt; o->clear = 0; o->has_z = has_z; o->has_mat = has_mat; o->topo = topo;
    o->first = first + (UINT)id; o->base = delta; o->ni = ni; o->nv = nv;
    o->ps = ps; o->bs = bs; o->ds = ds; o->rs = rs; o->blend_color = blend_color; o->sref = sref;
    o->x[0] = x[0]; o->x[1] = x[1]; o->rig = 0;
    static ID3D11ShaderResourceView *held[4];                 /* a reference for each run of draws with the same texture, not for each draw */
    if (g_ip.n == 1 || !g_ip.nref) { memset(held, 0, sizeof held); g_ip.nref = 1; }
    o->own = 0;
    for (int i = 0; i < 4; i++) {
        o->srv[i] = srv[i]; o->smp[i] = smp[i];
        if (srv[i] && srv[i] != held[i]) { ID3D11ShaderResourceView_AddRef(srv[i]); held[i] = srv[i]; o->own |= 1u << i; }
    }
    o->vc = (int)g_ip.nvc - 1; o->pc = (int)g_ip.npc - 1;
}
static void ip_rec_draw(int topo, const KVertex *v, uint32_t nv, uint32_t ni, UINT first, INT base, int mv0) {
    if (!g_ip.rec) return;
    ip_rec_core(cur_rt, topo, v, nv, ni, first, base, mv0, dc.dsv != NULL, dc.rt[1] != NULL, dc.ps, dc.srv, dc.smp, dc.bs, dc.blend_color,
                dc.ds, dc.sref, dc.rs, &dc.vc, &dc.pc);
}
static void ip_rec_rig(const RigDraw *r, const RigConst *c, uint32_t ni) {
    if (!g_ip.rec || g_ip.over || cur_rt->w != 640 || cur_rt->h != 480) return;
    if (g_ip.nrig == IP_MAX_RIG) { g_ip.over = 1; return; }
    uint32_t n = g_ip.n; if (n) g_ip.op[n - 1].rig |= 1 << 30;      /* ip_rec_core: never with the draw before it */
    ip_rec_core(cur_rt, KTOPO_TRIS, NULL, 0, ni, 0, (INT)(vbuf_pos / sizeof(KVertex)), -1, dc.dsv != NULL, dc.rt[1] != NULL, dc.ps, dc.srv, dc.smp, dc.bs, dc.blend_color, dc.ds, dc.sref, dc.rs, &dc.vc, &dc.pc);
    if (n) g_ip.op[n - 1].rig &= ~(1 << 30);
    if (g_ip.over || g_ip.n == n) return;
    IpRig *q = &g_ip.rig[g_ip.nrig++];
    q->c = *c; q->gpu = r->gpu; q->v0 = r->v0; q->i0 = r->i0; q->rec = ip_mv0 >= 0 ? mv_last() : -1; q->rt = cur_rt;
    g_ip.op[g_ip.n - 1].rig = (int)g_ip.nrig;
}
static void ip_rec_stain(Surface *rt, const KVertex *v, uint32_t nv, uint32_t ni, UINT first, INT base, const VSConst *vc,
                         ID3D11PixelShader *ps, void *bs, void *ds, void *rs) {
    static ID3D11ShaderResourceView *const no_srv[4]; static ID3D11SamplerState *const no_smp[4];
    if (!g_ip.rec) return;
    ip_rec_core(rt, KTOPO_TRIS, v, nv, ni, first, base, -1, 1, 0, ps, no_srv, no_smp, bs, 0, ds, 0, rs, vc, &dc.pc);
}

static void ip_clear(const IpOp *o, Surface *s) {
    if (o->flags & 0xF0) {
        float c[4];
        argb_to_f4(o->ccol, c);
        int x0 = o->ch & 0xFFF, x1 = (o->ch >> 16) & 0xFFF, y0 = o->cv & 0xFFF, y1 = (o->cv >> 16) & 0xFFF;
        if (x1 >= s->w - 1 && y1 >= s->h - 1 && x0 == 0 && y0 == 0) ID3D11DeviceContext_ClearRenderTargetView(ctx, s->rtv, c);
        else {
            ID3D11DeviceContext1 *c1 = NULL;
            if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&c1))) {
                float sc = (float)s->hh / s->h;
#define PX(v) (int)((v) * sc + 0.5f)
                int off = (s->hw - PX(s->w)) / 2;
                D3D11_RECT r = {off + PX(x0), PX(y0), off + PX(x1 + 1), PX(y1 + 1)};
#undef PX
                if (s->k > 1 && x0 <= 32 && x1 >= s->w - 33) { r.left = 0; r.right = s->hw; }
                ID3D11DeviceContext1_ClearView(c1, (ID3D11View *)s->rtv, c, &r, 1);
                ID3D11DeviceContext1_Release(c1);
            } else ID3D11DeviceContext_ClearRenderTargetView(ctx, s->rtv, c);
        }
    }
    if ((o->flags & 3) && o->has_z) {
        float z = o->zfmt == 1 ? (o->cz & 0xFFFF) / 65535.f : (o->cz >> 8) / 16777215.f;
        UINT f = ((o->flags & 1) ? D3D11_CLEAR_DEPTH : 0) | ((o->flags & 2) ? D3D11_CLEAR_STENCIL : 0);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, g_ip.z.dsv, f, z, (UINT8)(o->cz & 0xFF));
    }
}

static void screenshot_tex(ID3D11Texture2D *src);
static void ip_targets(const Surface *src) {   /* a surface and a depth like the game's, ours */
    Surface *s = &g_ip.s;
    if (s->tex && s->hw == src->hw && s->hh == src->hh && !s->ms == !src->ms) return;
    if (s->tex) { ID3D11Texture2D_Release(s->tex); ID3D11RenderTargetView_Release(s->rtv); ID3D11ShaderResourceView_Release(s->srv); }
    if (s->ms) ID3D11Texture2D_Release(s->ms);
    memset(s, 0, sizeof *s);
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = src->hw; d.Height = src->hh; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->tex);
    if (src->ms) { d.SampleDesc.Count = g_msaa; d.BindFlags = D3D11_BIND_RENDER_TARGET; ID3D11Device_CreateTexture2D(dev, &d, NULL, &s->ms); }
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)(s->ms ? s->ms : s->tex), NULL, &s->rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)s->tex, NULL, &s->srv);
    zs_make(&g_ip.z, src->hw, src->hh);
}

/* Once a frame, for all pictures made from it: where every vertex was in the last frame, into g_ip.pb. The shader puts it between there and
 * here. A cut (no last frame, or a camera that jumped so that hardly a strip found its partner): its own place, g_ip.same. */
static void ip_prev_part(void *arg, int part, int parts);
typedef struct { Surface *s; float A[9], b[3]; const float (*pq)[4]; float (*out)[4]; int same; volatile LONG moved, still; } IpPrev;
static int ip_prev(Surface *s) {
    IpPrev j = { s };
    int hist = mv_interp(j.A, j.b, &j.pq); const float (*pq)[4] = j.pq;
    static int same_env = -1;
    if (same_env < 0) { const char *e = getenv("GT_IPSAME"); same_env = e && *e == '1'; }   /* debug: nothing moves, ours must equal the real frame */
    uint32_t nm = 0, nv = 0, top = 0;
    for (uint32_t i = 0; i < g_ip.nst; i++) {
        const IpStrip *o = &g_ip.st[i];
        if (o->rt != s) continue;
        if ((uint32_t)o->base + o->nv > top) top = (uint32_t)o->base + o->nv;
        if (!hist || !o->persp || o->mv0 < 0) continue;
        nv += o->nv; if (pq[o->mv0][3] == 1) nm += o->nv;      /* a strip has its partner as a whole */
    }
    float zj = g_zoom_was[0] / g_zoom_was[1];                  /* a level starts: the zoom jumps from 1 to GT_ZOOM, ours has this frame's only */
    int same = same_env || !hist || nm * 4 < nv || zj > 1.05f || zj < 0.95f;
    g_ip.same = same; g_ip.top = top;
    if (same) g_ip.cuts++;
    {
        static int lg = -1;
        if (lg < 0) lg = getenv("GT_IPLOG") != NULL;
        if (lg && same) LOG("[ip] f%u: the real frame again (last frame %d, %u of %u vertices matched, camera move %.2f turn %.2f)\n", frame_no, hist, nm, nv,
                            g_mv.st.cam_move, g_mv.st.cam_turn);
    }
    for (uint32_t i = 0; i < g_ip.nrig; i++) {
        IpRig *q = &g_ip.rig[i]; const float *A = j.A;
        if (same) memcpy(q->pm, q->c.M, sizeof q->pm);
        else if (!mv_rig_prev(q->rec, q->pm)) for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++)
            q->pm[k][c] = A[k * 3] * q->c.M[0][c] + A[k * 3 + 1] * q->c.M[1][c] + A[k * 3 + 2] * q->c.M[2][c] + (c == 3 ? j.b[k] : 0);
    }
    if (!top) return 0;
    if (same && g_ip.multi && !same_env) return 1;             /* ip_on_flip shows the real frame itself */
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_ip.pb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
    j.out = m.pData; j.same = same;
    par_run(ip_prev_part, &j, 8);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_ip.pb, 0);
    g_ip.moved += j.moved; g_ip.still += j.still;
    {   /* GT_IPLOG=3: large meshes (HD models): how each found its place in the last frame (debug) */
        static int lg3 = -1; static uint32_t c3[4]; static uint32_t last3;
        if (lg3 < 0) { const char *e = getenv("GT_IPLOG"); lg3 = e && atoi(e) == 3; }
        if (lg3 && hist && !same && last3 != frame_no) {
            last3 = frame_no;
            for (uint32_t i = 0; i < g_ip.nst; i++) {
                const IpStrip *o = &g_ip.st[i];
                if (o->rt != s || o->nv < 8000) continue;
                int how = o->mv0 < 0 ? 0 : (int)pq[o->mv0][3];
                c3[how & 3]++;
                if (how != 1) LOG("[ip3] f%u op %u nv %u: %s, persp %d\n", frame_no, i, o->nv, how == 0 ? "not in mvec" : "no partner, camera only", o->persp);
            }
            if (frame_no % 300 == 0) { LOG("[ip3] f%u large meshes: %u with their partner, %u camera only, %u not in mvec\n", frame_no, c3[1], c3[2], c3[0]); memset(c3, 0, sizeof c3); }
        }
    }
    {   /* GT_IPLOG=2: draws whose in-between vertices sit far from both of their places (debug, every 30th frame) */
        static int lg2 = -1;
        if (lg2 < 0) { const char *e = getenv("GT_IPLOG"); lg2 = e && atoi(e) == 2; }
        if (lg2 && hist && !same && frame_no % 30 == 0) {
            int shown = 0;
            for (uint32_t i = 0; i < g_ip.nst && shown < 40; i++) {
                const IpStrip *o = &g_ip.st[i];
                if (o->rt != s || !o->persp || o->mv0 < 0) continue;
                float big = 0; int n1 = 0, n2 = 0;
                for (uint32_t k = 0; k < o->nv; k++) {
                    const float *p = g_ip.pos[o->base + k], *e = pq[o->mv0 + k];
                    n1 += e[3] == 1; n2 += e[3] == 2;
                    float d = sqrtf((p[0] - e[0]) * (p[0] - e[0]) + (p[1] - e[1]) * (p[1] - e[1]) + (p[2] - e[2]) * (p[2] - e[2]));
                    if (d > big) big = d;
                }
                if (big > 1.5f) { shown++; LOG("[ip2] f%u op %u nv %u matched %d camera %d: biggest move %.2f, view %.1f %.1f %.1f\n", frame_no, i, o->nv, n1, n2, big,
                                             g_ip.pos[o->base][0], g_ip.pos[o->base][1], g_ip.pos[o->base][2]); }
            }
        }
    }
    {   /* GT_IPLOG=1: every frame, how far the vertices moved */
        static int lg = -1;
        if (lg < 0) lg = getenv("GT_IPLOG") != NULL;
        if (lg && hist && !same) {
            double dm = 0; uint32_t nm = 0, nmax = 0; float big = 0;
            for (uint32_t i = 0; i < g_ip.nst; i++) {
                const IpStrip *o = &g_ip.st[i];
                if (o->rt != s || !o->persp || o->mv0 < 0) continue;
                for (uint32_t k = 0; k < o->nv; k++) {
                    const float *p = g_ip.pos[o->base + k], *e = pq[o->mv0 + k];
                    if (e[3] != 1) continue;
                    float d = sqrtf((p[0] - e[0]) * (p[0] - e[0]) + (p[1] - e[1]) * (p[1] - e[1]) + (p[2] - e[2]) * (p[2] - e[2]));
                    dm += d; nm++; if (d > big) big = d; if (d > 8) nmax++;
                }
            }
            LOG("[ip] f%u vkp %u: %u ops, %u matched vertices, mean move %.3f, biggest %.2f, %u over 8; camera move %.2f turn %.2f\n", frame_no,
                g_ip.frames, g_ip.nst, nm, nm ? dm / nm : 0.0, big, nmax, g_mv.st.cam_move, g_mv.st.cam_turn);
        }
    }
    return 1;
}
static void ip_prev_part(void *arg, int part, int parts) {
    IpPrev *j = arg; LONG moved = 0, still = 0; const float *A = j->A, *b = j->b;
    uint32_t i0 = (uint32_t)((uint64_t)g_ip.nst * part / parts), i1 = (uint32_t)((uint64_t)g_ip.nst * (part + 1) / parts);
    for (uint32_t i = i0; i < i1; i++) {
        const IpStrip *o = &g_ip.st[i];
        if (o->rt != j->s) continue;
        const float (*p)[4] = (const float (*)[4])&g_ip.pos[o->base]; float (*m)[4] = &j->out[o->base];
        if (!o->persp || j->same) { memcpy(m, p, (size_t)o->nv * 16); continue; }
        if (o->mv0 >= 0 && j->pq[o->mv0][3] > 0) {            /* its place in the last frame's view space */
            memcpy(m, &j->pq[o->mv0], (size_t)o->nv * 16);
            if (j->pq[o->mv0][3] == 1) moved += (LONG)o->nv; else still += (LONG)o->nv;
            continue;
        }
        still += (LONG)o->nv;                                 /* not in mvec.c (glows, smoke, late particles): the camera only */
        for (uint32_t k = 0; k < o->nv; k++) {
            float e[4];
            for (int c = 0; c < 3; c++) e[c] = A[c * 3] * p[k][0] + A[c * 3 + 1] * p[k][1] + A[c * 3 + 2] * p[k][2] + b[c];
            e[3] = 2; memcpy(m[k], e, 16);
        }
    }
    __atomic_add_fetch(&j->moved, moved, __ATOMIC_RELAXED); __atomic_add_fetch(&j->still, still, __ATOMIC_RELAXED);
}

/* Our frame at time t (0 the last frame, 1 this one) into out, or into vk_present.c's picture when out is NULL. 0: not made;
 * g_ip.same: a cut, the real frame was drawn (GT_FG=3: not drawn, the caller shows the real one). */
static int ip_draw_frame(Surface *s, float t, ID3D11RenderTargetView *out) {
    if (!g_ip.ready) { g_ip.ready = 1; g_ip.top = 0; if (!ip_prev(s)) g_ip.top = 0; }
    if (!g_ip.top || (g_ip.same && g_ip.multi && !getenv("GT_IPSAME"))) return 0;
    ip_targets(s);
    if (!g_ip.s.rtv || !g_ip.z.dsv) return 0;
    g_ip.s.w = s->w; g_ip.s.h = s->h; g_ip.s.k = s->k; g_ip.s.hw = s->hw; g_ip.s.hh = s->hh;
    const float tc[4] = { t == 0.97999f ? 1 : t, 0, 0, 0 };   /* 0.97999: GT_IPT=1 */
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_ip.tb, 0, NULL, tc, 0, 0);

    dc_gen++;
    int has_z = -1, has_mat = -1, vc = -1, pc = -1, topo = -1, bound = 0;
    const IpOp *last = NULL;
    for (uint32_t i = 0; i < g_ip.n; i++) {
        const IpOp *o = &g_ip.op[i];
        if (o->rt != s) continue;
        if (o->clear == 1) { ip_clear(o, &g_ip.s); continue; }
        if (o->clear == 2) {   /* the scene effects, with the state the real frame had for them */
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
            static int full = -1;
            if (full < 0) { const char *e = getenv("GT_IPFX"); full = e && *e == '1'; }   /* test: all of the effects again */
            g_ip.keep = g_fx; g_fx = g_ip.fx; g_fx.applied = 0;
            if (full) fx_apply(&g_ip.s, &g_ip.z); else fx_compose_again(&g_ip.s, &g_ip.z);
            { static int nlog; if (nlog++ < 3) LOG("[ip] effects on ours: camera %d, depth view %p, lights %d, fog %d lit %d\n", g_fx.have_cam, (void *)g_ip.z.srv, g_fx.nl, g_fx.fog, g_fx.lit); }
            g_fx = g_ip.keep;
            bound = 0; has_z = has_mat = vc = pc = topo = -1; last = NULL;
            continue;
        }
        if (o->clear == 3) {
            blur_paint(&g_ip.s, g_blur.mv.srv, g_blur.z.srv, s->hw / 2, s->hh / 2);
            bound = 0; has_z = has_mat = vc = pc = topo = -1; last = NULL;
            continue;
        }
        if (!bound) {
            UINT strides[2] = {sizeof(KVertex), 16}, offs[2] = {0, 0};
            ID3D11Buffer *vbs[2] = {g_ip.vb, g_ip.pb};
            ID3D11DeviceContext_IASetInputLayout(ctx, g_ip.il);
            ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, vbs, strides, offs);
            ID3D11DeviceContext_IASetIndexBuffer(ctx, g_ip.ib, DXGI_FORMAT_R32_UINT, 0);
            ID3D11DeviceContext_VSSetShader(ctx, g_ip.vs, NULL, 0);
            ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &vs_cb);
            ID3D11DeviceContext_VSSetConstantBuffers(ctx, 1, 1, &g_ip.tb);
            ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &ps_cb);
            D3D11_VIEWPORT vp = {0, 0, (float)s->hw, (float)s->hh, 0, 1};
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
            bound = 1;
        }
        if (has_z != o->has_z || has_mat != o->has_mat) {
            has_z = o->has_z; has_mat = o->has_mat;
            ID3D11RenderTargetView *rt2[2] = {g_ip.s.rtv, has_mat ? fx_mat_rtv(&g_ip.s) : NULL};
            ID3D11DeviceContext_OMSetRenderTargets(ctx, rt2[1] ? 2 : 1, rt2, has_z ? g_ip.z.dsv : NULL);
            last = NULL;
        }
        if (vc != o->vc) { vc = o->vc; ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)vs_cb, 0, NULL, &g_ip.vc[vc], 0, 0); }
        if (pc != o->pc) { pc = o->pc; ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)ps_cb, 0, NULL, &g_ip.pc[pc], 0, 0); }
        if (topo != o->topo) {
            topo = o->topo;
            ID3D11DeviceContext_IASetPrimitiveTopology(ctx, topo == KTOPO_TRIS ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST :
                                                       topo == KTOPO_LINES ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST : D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        }
        if (!last || last->ps != o->ps) ID3D11DeviceContext_PSSetShader(ctx, o->ps, NULL, 0);
        if (!last || memcmp(last->srv, o->srv, sizeof o->srv)) ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, (ID3D11ShaderResourceView *const *)o->srv);
        if (!last || memcmp(last->smp, o->smp, sizeof o->smp)) ID3D11DeviceContext_PSSetSamplers(ctx, 0, 4, (ID3D11SamplerState *const *)o->smp);
        if (!last || last->bs != o->bs || last->blend_color != o->blend_color) {
            uint32_t bc = o->blend_color;
            float bf[4] = {((bc >> 16) & 0xFF) / 255.f, ((bc >> 8) & 0xFF) / 255.f, (bc & 0xFF) / 255.f, (bc >> 24) / 255.f};
            ID3D11DeviceContext_OMSetBlendState(ctx, (ID3D11BlendState *)o->bs, bf, 0xFFFFFFFF);
        }
        if (!last || last->ds != o->ds || last->sref != o->sref) ID3D11DeviceContext_OMSetDepthStencilState(ctx, (ID3D11DepthStencilState *)o->ds, o->sref);
        if (!last || last->rs != o->rs) ID3D11DeviceContext_RSSetState(ctx, (ID3D11RasterizerState *)o->rs);
        if (o->x[0]) ID3D11DeviceContext_PSSetShaderResources(ctx, 11, 2, (ID3D11ShaderResourceView *const *)o->x);
        if (o->rig) {
            const IpRig *q = &g_ip.rig[o->rig - 1]; const RigGpu *g = *q->gpu; RigConst c = q->c; D3D11_MAPPED_SUBRESOURCE m; UINT stride = 48, zero = 0;
            last = o; bound = 0;
            for (int k = 0; k < 3; k++) for (int e = 0; e < 4; e++) c.M[k][e] = q->pm[k][e] + tc[0] * (q->c.M[k][e] - q->pm[k][e]);
            if (!g || !g->vb || !g->ib || FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_rg.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
            memcpy(m.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_rg.cb, 0);
            ID3D11DeviceContext_IASetInputLayout(ctx, g_rg.il);
            ID3D11DeviceContext_VSSetShader(ctx, g_rg.vs, NULL, 0);
            ID3D11DeviceContext_VSSetConstantBuffers(ctx, 1, 1, &g_rg.cb);
            ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &g->vb, &stride, &zero);
            ID3D11DeviceContext_IASetIndexBuffer(ctx, g->ib, DXGI_FORMAT_R32_UINT, 0);
            ID3D11DeviceContext_DrawIndexed(ctx, o->ni, q->i0, (INT)q->v0);
            continue;
        }
        int st = o->ps == stain_ps && has_z;                  /* smoke reads the depth: ours, not the real frame's */
        if (st) { ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g_ip.s.rtv, g_ip.z.dsv_ro); ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &g_ip.z.srv); }
        ID3D11DeviceContext_DrawIndexed(ctx, o->ni, o->first, o->base);
        last = o;
        if (st) { ID3D11ShaderResourceView *no = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &no); has_z = has_mat = -1; last = NULL; }
    }
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &none);   /* the late fog of our effects pass */
    dc.vc_ok = dc.pc_ok = 0;
    dc_gen++;
    g_ip.s.dirty = 1;
    surface_resolve(&g_ip.s);
    {   static int every = -1; if (every < 0) { const char *e = getenv("GT_IPSHOT"); every = e ? atoi(e) : 0; }   /* test: save ours every N frames as f..._ip.bmp */
        if (every > 0 && frame_no % every == 0 && RD32(0xBD4D60u) == 0x4010u) { strcpy(g_shot_sfx, "_ip"); screenshot_tex(g_ip.s.tex); g_shot_sfx[0] = 0; }
    }
    /* shown like the real frame: into the window, or into the picture vk_present.c hands to the frame generation */
    if (!out) {
        ID3D11Texture2D *tx = vkp_ip_target();
        if (!tx) return 0;
        if (tx != g_ip.shared) { mv_wrap(&g_ip.out, tx); g_ip.shared = tx; }
        out = g_ip.out.rtv;
    }
    if (!out) return 0;
    ID3D11RenderTargetView *keep = bb_rtv;
    bb_rtv = out; bb_fixed = 1;
    present_surface(&g_ip.s);
    invui_draw_again(dev, ctx, bb_rtv, bb_w, bb_h, s->k, compile);
    bb_rtv = keep; bb_fixed = 0;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    dc_gen++;
    return 1;
}

/* The screen's refresh rate (GT_IPHZ overrides it, for tests). */
static int display_hz(void) {
    const char *e = getenv("GT_IPHZ");
    if (e && atoi(e) > 0) return atoi(e);
    int hz = 60;
#ifdef _WIN32
    MONITORINFOEXW mi; mi.cbSize = sizeof mi;
    DEVMODEW dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    if (g_hwnd && GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) hz = (int)dm.dmDisplayFrequency;
#endif
    return hz;
}
/* At the flip, after the real frame is drawn and before mvec.c forgets it. */
static void ip_on_flip(Surface *s) {
    if (g_ip.rec) {
        ip_flush();
        if (g_ip.multi) {   /* GT_FG=3: one picture of ours for each refresh until the next real frame (pc_present queues them) */
#ifdef _WIN32
            if (!g_mv.found && s && g_mv.persp >= 8 && g_mv.scene == s) { mv_camera(); g_mv.found = (rig_drain(), mv_match)(dev, ctx, &g_mv.v, compile, &g_mv.st); }
            float ts[8];
            int n = pc_times(ts), ok = s && g_pc.on && !g_ip.over && g_mv.found;
            {   /* GT_IPT=T (test, with GT_PCDUMP): two pictures at time T, the first with pass 12's tight limit, then the real frame. T=1 must equal it, T=0 the one before */
                static float it = -2; if (it == -2) { const char *e = getenv("GT_IPT"); it = e ? (float)atof(e) : -1; }
                if (it >= 0) { n = 3; ts[0] = ts[1] = it > 0.97f ? 0.97999f : it; ts[2] = 1; }
            }
            for (int i = 0; i < n; i++) {
                g_pc.batch[i] = -1;
                if (!ok || ts[i] > 0.98f) continue;   /* at the real frame's time: the real one */
                int k = pc_take();
                ID3D11RenderTargetView *dst = k < 0 ? NULL : !g_hdr.on ? g_pc.slot[k].rtv : hdr_tmp() ? g_hdr.tmp_rtv : NULL;
                g_fxk.old = n == 3 && ts[0] == ts[1] && i == 0;   /* only with GT_IPT */
                if (dst && ip_draw_frame(s, ts[i], dst) && !g_ip.same) {
                    if (g_hdr.on) hdr_convert(g_hdr.tmp_srv, g_pc.slot[k].rtv, g_hdr.d3);
                    g_pc.batch[i] = k; g_ip.made++; continue;
                }
                if (k >= 0) { pc_lock(); g_pc.slot[k].busy--; pc_unlock(); }
                ok = 0;   /* a cut: the real frame at every time */
            }
            if (!ok) g_ip.skipped++;
            g_pc.nb = n; g_pc.built = 1; g_ip.shown += n;
#endif
        } else {
            int ok = s && !g_ip.over && !vkp_fg_mid() && ip_draw_frame(s, 0.5f, NULL);
            if (ok) { vkp_ip_ready(); g_ip.made++; } else g_ip.skipped++;
        }
        for (uint32_t i = 0; i < g_ip.n; i++) for (int k = 0; k < 4; k++) if (g_ip.op[i].own >> k & 1) ID3D11ShaderResourceView_Release(g_ip.op[i].srv[k]);
        if (++g_ip.frames % 300 == 0) {
            LOG("[ip] of the last 300 frames %d made (%d after a cut: the real one again), %d not; %u draws of %u, vertices moved with their strip %.0f%%%s\n",
                g_ip.made, g_ip.cuts, g_ip.skipped, g_ip.n, g_ip.nst, g_ip.moved + g_ip.still ? 100.0 * g_ip.moved / (double)(g_ip.moved + g_ip.still) : 0.0,
                g_ip.multi ? "; screen rate" : "");
#ifdef _WIN32
            if (g_ip.multi) {
                char tl[200]; int o = 0;
                for (int k = 0; k < g_pc.tn && o < 180; k++) o += snprintf(tl + o, sizeof tl - o, " %.3f", g_pc.tlog[k]);
                tl[o] = 0;
                LOG("[ip] pacer: %d pictures for 300 frames, screen %.2f Hz; refreshes: %u a new picture, %u nothing new, %u missed; %u thrown away; times%s\n",
                    g_ip.shown, 1000.0 / g_pc.period, g_pc.shown, g_pc.repeat, g_pc.late, g_pc.drop, tl);
                if (g_pc.t_n) LOG("[ip] pacer ms per refresh: lock wait %.2f (worst %.1f), copy + present %.2f (worst %.1f; copy %.2f, present %.2f, %u presents over 2 ms), %u refreshes, %u picture not drawn yet\n",
                                  g_pc.t_lock / g_pc.t_n, g_pc.m_lock, g_pc.t_work / g_pc.t_n, g_pc.m_work, g_pc.t_copy / g_pc.t_n, g_pc.t_pres / g_pc.t_n, g_pc.n_slow, g_pc.t_n, g_pc.notready);
                g_pc.notready = 0;
                g_pc.t_lock = g_pc.t_work = g_pc.m_lock = g_pc.m_work = g_pc.t_copy = g_pc.t_pres = 0; g_pc.t_n = g_pc.n_slow = 0;
                g_pc.shown = g_pc.repeat = g_pc.late = g_pc.drop = 0; g_pc.tn = 0;
            }
#endif
            g_ip.made = g_ip.skipped = g_ip.cuts = 0; g_ip.moved = g_ip.still = 0; g_ip.shown = 0;
        }
    }
    /* the next frame */
    g_ip.n = g_ip.nvc = g_ip.npc = 0; g_ip.over = 0; g_ip.ready = g_ip.nref = 0; g_ip.nrig = 0, g_ip.nst = 0; g_ip.dst0 = g_ip.idst0 = 0; g_ip.src0 = vbuf_pos; g_ip.isrc0 = ibuf_pos;
    {   /* GT_FG=3 needs a screen faster than 72 Hz: at 60 every picture would be ours, a frame late */
        static int hz, tick;
        if (tick++ % 120 == 0) hz = display_hz();
        g_ip.multi = ip_multi_want() && swap && !g_up.want && hz >= 72;
    }
#ifdef _WIN32
    g_pc.want = g_ip.multi;
#endif
    g_ip.rec = (g_ip.multi || (vkp_ip_target() && !blur_on())) && !g_up.want && ip_init();   /* FSR 3 upscaling draws the scene into g_up.lo: not replayed (yet) */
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
    LOG("[gpu] %s upscaling stopped: full size from now on\n", UP_NAME);
}

static int up_start(void) {
    Surface *s = cur_rt, *l = &g_up.lo;
    int w = (int)(s->hw / g_up.ratio + 0.5f), h = (int)(s->hh / g_up.ratio + 0.5f);
    ID3D11Texture2D *t[UP_N];
    if (!up_init() || !up_size(w, h, s->hw, s->hh, t)) { up_off(); return 0; }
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
    up_jitter(g_up.n++, &g_up.jx, &g_up.jy);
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
    g_mv.found = (rig_drain(), mv_match)(dev, ctx, &v, compile, st);
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    float ms = (float)(1000.0 * (t.QuadPart - g_up.t.QuadPart) / f.QuadPart);
    g_up.t = t;
    int ok = g_mv.found && mv_draw(dev, ctx, &v, g_upt.t[UP_MV].rtv, g_upt.t[UP_Z].rtv, st);
    if (ok) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_upt.t[UP_COLOR].tex, (ID3D11Resource *)l->tex);
        UpFrame u = { g_up.jx, g_up.jy, st->znear, st->zfar, st->fov, ms < 100 ? ms : 100, st->reset || g_up.last + 1 != frame_no };
        ok = up_run(&u);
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
        snprintf(path, sizeof path, "%s\\f%05u_t%05.1f%s.bmp", dir, frame_no, sched_now_100ns() / 1e7, g_shot_sfx);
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

/* GT_CYCLE=N:KEY=val,KEY=val|KEY=val|... (test aid): another set of settings every N frames, in turn, the keys of the set before
 * back to what they were: one run compares them at one place (with GT_SHOT=N each picture is the last frame of its set).
 * Only settings the menu can change in game follow. An empty set = as started. */
static void cycle_env(const char *key, const char *val) {
#ifdef _WIN32
    _putenv_s(key, val);   /* "" removes it */
#else
    if (val[0]) setenv(key, val, 1); else unsetenv(key);
#endif
}
static void cycle_tick(void) {
    extern int g_rs_gen;
    static int n = -1, k = -1; static char spec[1024]; static struct { char key[40], old[64]; int had; } was[16]; static int nw;
    if (n < 0) { const char *e = getenv("GT_CYCLE"); n = e ? atoi(e) : 0; e = e ? strchr(e, ':') : NULL; if (e) snprintf(spec, sizeof spec, "%s", e + 1); else n = 0; }
    if (n <= 0 || frame_no % n != 1) return;
    while (nw > 0) { nw--; cycle_env(was[nw].key, was[nw].had ? was[nw].old : ""); }
    int sets = 1; for (const char *q = spec; *q; q++) sets += *q == '|';
    k = (k + 1) % sets;
    const char *q = spec; for (int i = 0; i < k; i++) q = strchr(q, '|') + 1;
    char one[256]; size_t L = strcspn(q, "|"); if (L >= sizeof one) L = sizeof one - 1; memcpy(one, q, L); one[L] = 0;
    for (char *t = strtok(one, ","); t && nw < 16; t = strtok(NULL, ",")) {
        char *v = strchr(t, '='); if (!v) continue; *v++ = 0;
        const char *o = getenv(t); was[nw].had = o != NULL; snprintf(was[nw].old, sizeof was[nw].old, "%s", o ? o : ""); snprintf(was[nw].key, sizeof was[nw].key, "%s", t); nw++;
        cycle_env(t, v);
    }
    g_cycling = 1;
    g_rs_gen++;
    LOG("[cycle] f%u set %d: %.*s\n", frame_no, k, (int)L, q);
}

static void flip_impl(uint32_t addr) {
    rig_drain();
    (void)ctx;                                                 /* the held draws */
    if (!ready()) return;
    frame_no++;
    cycle_tick();
    hds_tick();
    gore_tick();
    stain_test();
    {   /* GT_MEMLOG=<frames> (debug): free game memory and the largest users, every so many frames */
        static int ml = -1; if (ml < 0) { const char *e = getenv("GT_MEMLOG"); ml = e ? atoi(e) : 0; }
        if (ml > 0 && frame_no % (uint32_t)ml == 0) { mem_report("frame", frame_no); mem_sizes(); }
    }
    {   /* GT_EATMEM=<KB>@<frame> (debug): leave only this much game memory free, to see what the game does without it */
        static int em = -1; static uint32_t at; if (em < 0) { const char *e = getenv("GT_EATMEM"); em = 0; if (e && sscanf(e, "%d@%u", &em, &at) != 2) em = 0; }
        if (em && frame_no >= at) { mem_eat((uint32_t)em << 10); em = 0; mem_report("eaten, frame", frame_no); }
    }
    { static uint32_t md; uint32_t m = RD32(0xBD4D60u); if (m != md) { md = m; LOG("[mode] f%u game mode %04X\n", frame_no, m); mem_report("frame", frame_no); } }
#ifdef _WIN32
    if (g_sl) up_sl_mark(1);
#endif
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
    {   /* Wide picture, a frame without 3D (loading screen, splash, a 2D menu): the game draws and clears only the 4:3 middle, so
         * the sides kept the last level frame. They are made black. GT_WIDESIDES=0: off (test). */
        static int ws = -1; if (ws < 0) { const char *e = getenv("GT_WIDESIDES"); ws = !(e && *e == '0'); }
        ID3D11DeviceContext1 *c1 = NULL;
        if (ws && s && s->k > 1 && s->rtv && gpu_scene_draws == 0 && SUCCEEDED(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&c1))) {
            static const float black[4] = {0, 0, 0, 1};
            int off = (s->hw - (int)((float)s->hh / s->h * s->w + 0.5f)) / 2;
            if (off > 0) {
                D3D11_RECT r[2] = {{0, 0, off, s->hh}, {s->hw - off, 0, s->hw, s->hh}};
                ID3D11DeviceContext1_ClearView(c1, (ID3D11View *)s->rtv, black, r, 2);
                s->dirty = 1;
            }
            ID3D11DeviceContext1_Release(c1);
        }
    }
    g_hdr.d3 = gpu_scene_draws >= GT_SCENE_3D_MIN;   /* HDR: highlights only in level frames */
    zoom_frame();
    Surface *scene = g_up.on && s == g_up.full ? &g_up.lo : s;
    { static int lg3 = -1; if (lg3 < 0) lg3 = getenv("GT_GORELOG") != NULL;
      if (lg3 && frame_no % 10 == 0 && gore_any()) LOG("[gore] f%u: %d stains, %d spots, %d drops, done %d after %d of %d 3D draws (2D draw of %u vertices), biggest %d, same target %d, eye %.1f %.1f %.1f\n", frame_no, g_stain_n, g_spot_n, g_drop_live,
          g_st.done, g_st.at, g_st.persp, g_st.nv2d, g_st.best_nv, scene == g_st.rt, stain_f32(0xBEB614u), stain_f32(0xBEB618u), stain_f32(0xBEB61Cu)); }
    if ((gore_any() || weather_kind()) && g_st.done != 1 && g_st.frame + 1 == frame_no && g_st.persp >= 8 && g_st.best_nv && scene == g_st.rt) { int what = g_st.done == 2 ? 2 : 3; g_st.done = 1; gore_draw_stains(what); }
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
    static int shot_to = -1;   /* GT_SHOTTO=N: none after frame N (a burst of every-frame shots) */
    if (shot_to < 0) { const char *e = getenv("GT_SHOTTO"); shot_to = e ? atoi(e) : 0x7FFFFFFF; }
    if ((int)frame_no > shot_to) shot_every = 0;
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
    ip_on_flip(s);
    mv_after_flip();
    if (s && shot_bb && shot_every > 0 && frame_no % shot_every == 0 && (int)frame_no >= shot_from) {
        ID3D11Texture2D *bb = bb_texture();
        if (bb) {
            screenshot_tex(bb);
            ID3D11Texture2D_Release(bb);
        }
    }
    int bug_now = bug_rec; bug_rec = 0;
    if (bugrep_key() && !bug_now) bug_rec = 1;   /* F12: the next frame's draws go into the log, then the report is made */
    static int bug_at = -1; if (bug_at < 0) { const char *e = getenv("GT_BUGAT"); bug_at = e ? atoi(e) : 0; }   /* test: the draw lines of the frame after this one, no report */
    if (bug_at && (int)frame_no == bug_at) bug_rec = 1;
    if (bug_now && !(bug_at && (int)frame_no == bug_at + 1)) {   /* bug report (bugrep.c) with the picture as shown, before the touch controls */
        ID3D11Texture2D *bb = bb_texture(), *st = NULL;
        D3D11_TEXTURE2D_DESC d = {0};
        D3D11_MAPPED_SUBRESOURCE m;
        int done = 0;
        if (bb) {
            ID3D11Texture2D_GetDesc(bb, &d);
            int rgba = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            int ok = rgba || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                     d.Format == DXGI_FORMAT_B8G8R8X8_UNORM;
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            if (ok && d.SampleDesc.Count == 1 && SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) {
                ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
                    bugrep_save(m.pData, (int)d.Width, (int)d.Height, (int)m.RowPitch, rgba, frame_no);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
                    done = 1;
                }
                ID3D11Texture2D_Release(st);
            }
            ID3D11Texture2D_Release(bb);
        }
        if (!done) bugrep_save(NULL, 0, 0, 0, 0, frame_no);   /* no picture: the report and the log still help */
    }
    touch_draw();
    hdr_levels();
    if (s && g_hdr.test > 0 && frame_no % g_hdr.test == 0 && (int)frame_no >= shot_from) hdr_test();
#ifdef _WIN32
    if (g_sl) up_sl_mark(2);
    bb_present();
    if (g_sl) { up_sl_mark(3); up_sl_frame(); }   /* Reflex: the driver holds the next frame back here */
#else
    bb_present();
#endif
    last_flip_tick = GetTickCount();
    if (frame_no % 300 == 0) {
        static DWORD t0;
        DWORD t = GetTickCount();
        int ne = 0;   /* live enemy slots (0xBD4D80, stride 0x394) */
        for (int k = 0; k < 64; k++) ne += RD32(0xBD4D80u + k * 0x394u) != 0;
        LOG("[gpu] per frame: draws %u in %u again %u verts %u, tex memo %u hashed %u (%u KB) new %u, enemies %d\n", st_draws / 300, st_sent / 300, st_again / 300,
            st_verts / 300, st_memo / 300, st_hash / 300, st_hashkb / 300, st_miss / 300, ne);
        st_memo = st_hash = st_hashkb = st_miss = st_again = st_sent = st_draws = st_verts = 0;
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
    (void)ctx;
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
    hds_tick();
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

/* GT_FRAMELOG=1: where a frame's time goes, for the [frame] long frame lines (main.c): microseconds spent waiting for this lock
 * and inside the draws / clears and the flip, summed since the last flip; gpu_frame_times hands out the last full frame's. */
static int ft_on = -1; static LARGE_INTEGER ft_f; static int64_t ft_acc[3], ft_last[3];   /* lock wait, draws + clears, flip */
static int64_t ft_now(void) { LARGE_INTEGER n; QueryPerformanceCounter(&n); return n.QuadPart * 1000000 / ft_f.QuadPart; }
static int ft_enabled(void) { if (ft_on < 0) { ft_on = getenv("GT_FRAMELOG") != NULL; QueryPerformanceFrequency(&ft_f); } return ft_on; }
void gpu_frame_times(int us[3]) { for (int i = 0; i < 3; i++) us[i] = (int)ft_last[i]; }
#define FT_LOCKED(slot, body) do { if (!ft_enabled()) { AcquireSRWLockExclusive(&gpu_lock); body; ReleaseSRWLockExclusive(&gpu_lock); break; } \
    int64_t t0 = ft_now(); AcquireSRWLockExclusive(&gpu_lock); int64_t t1 = ft_now(); body; int64_t t2 = ft_now(); \
    ft_acc[0] += t1 - t0; ft_acc[slot] += t2 - t1; ReleaseSRWLockExclusive(&gpu_lock); } while (0)

void gpu_draw(int topo, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    FT_LOCKED(1, draw_impl(topo, v, nv, idx, ni));
}
void gpu_clear(uint32_t flags) {
    FT_LOCKED(1, (again.ok = 0, clear_impl(flags)));
}

/* ---- HD player models (hdmesh.c) ---- */
#include "hdmesh.h"
void *gpu_hdm_texture(const char *png, const char *key) {
    int w = 0, h = 0; uint32_t mean = 0;
    for (int i = 0; i < 200 && !dev; i++) Sleep(10);
    if (!dev) return NULL;
    ID3D11ShaderResourceView *srv = hdtex_load_file(dev, png, &w, &h, &mean);
    if (!srv) return NULL;
    TexEntry *e = calloc(1, sizeof *e);
    e->w = w; e->h = h; e->hd = -1; e->hd_id = -1; e->mat_i = -1; e->srv = srv;
    e->base = mean | 1u << 24;
    snprintf(e->key, sizeof e->key, "hdm:%s", key);
    e->hash = XXH3_64bits(e->key, strlen(e->key));
    return e;
}

/* One HD model: the mesh in view space, drawn like a draw of the game with the Kelvin state `kreg` (a copy taken at
 * one of the body part draws it replaces) and its own picture on stage 0. */
static void hdm_draw_impl(const uint32_t *kreg, void *tex, void *nrm, void *orm, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    static uint32_t save[0x800];
    memcpy(save, g_kreg, sizeof save);
    memcpy(g_kreg, kreg, sizeof save); g_kreg_gen++;
    KREG(K_CULL_EN) = 0;                 /* the mesh is closed; the winding of the mirrored export is not the game's */
    KREG(K_TEXMAT_EN) = 0;               /* its UVs are final */
    hdm_tex = tex; hdm_nrm = nrm; hdm_orm = orm;
    if (g_rig) rig_begin(nv, idx, ni);
    draw_impl(KTOPO_TRIS, v, nv, idx, ni);
    if (g_rig) rig_end();
    hdm_tex = hdm_nrm = hdm_orm = NULL;
    memcpy(g_kreg, save, sizeof save); g_kreg_gen++;
}
int gpu_rig_ok(const uint32_t *k) {
    const float *c = (const float *)&k[K_COMPOSITE >> 2];
    return !bug_rec && !g_mv.hud_on && !g_fx.applied && !g_fx.log && rig_init() && (k[K_DEPTH_TEST_EN >> 2] & 1) && (k[K_DEPTH_MASK >> 2] & 1) &&
           (k[K_COLOR_MASK >> 2] & 0x010101) == 0x010101 && !((k[K_BLEND_EN >> 2] & 1) && k[K_BLEND_DFACTOR >> 2] == 1) && c[12] * c[12] + c[13] * c[13] + c[14] * c[14] > 1e-12f;
}
void gpu_par_locked(void (*fn)(void *, int, int), void *arg, int parts) {     /* for hdmesh.c */
    AcquireSRWLockExclusive(&gpu_lock); gpu_par_small(fn, arg, parts); ReleaseSRWLockExclusive(&gpu_lock);
}
void gpu_hdm_draw(const uint32_t *kreg, void *tex, void *nrm, void *orm, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    FT_LOCKED(1, hdm_draw_impl(kreg, tex, nrm, orm, v, nv, idx, ni));
}
/* GT_OPT=<mask>: which speed-ups are used (rig.h; all). GT_AB=<mask>: those change every 60 frames, and the log gets the mean time of
 * a frame with and without them: both halves come from the same minute and the same place. */
static int opt_mask = -1, opt_ab;
int gt_opt(int bit) {
    if (opt_mask < 0) { const char *e = getenv("GT_OPT"); opt_mask = e && *e ? atoi(e) & 0xFFFF : 0xFFFF; e = getenv("GT_AB"); opt_ab = e ? atoi(e) & 0xFFFF : 0; }
    return opt_mask & bit;
}
static void opt_flip(void) {
    static uint32_t n; static LARGE_INTEGER t0; static double sum[2]; static int cnt[2], rounds; LARGE_INTEGER t, f;
    gt_opt(0);
    if (!opt_ab) return;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    int on = (opt_mask & opt_ab) != 0;
    if (n % 60 >= 10) { sum[on] += (double)(t.QuadPart - t0.QuadPart) * 1000 / f.QuadPart; cnt[on]++; }      /* not the first frames after a change */
    t0 = t;
    if (++n % 60) return;
    opt_mask ^= opt_ab;
    if (++rounds % 4) return;
    LOG("[ab] f%u: %.2f ms a frame without, %.2f ms with %X\n", frame_no, sum[0] / (cnt[0] ? cnt[0] : 1), sum[1] / (cnt[1] ? cnt[1] : 1), opt_ab);
    sum[0] = sum[1] = 0; cnt[0] = cnt[1] = 0;
}
void gpu_flip(uint32_t addr) {
    opt_flip();
    FT_LOCKED(2, (flip_impl(addr), dc_gen++));
    if (ft_on > 0) { memcpy(ft_last, ft_acc, sizeof ft_last); memset(ft_acc, 0, sizeof ft_acc); }
}
void gpu_vblank(void) {
    AcquireSRWLockExclusive(&gpu_lock); vblank_impl(); dc_gen++; ReleaseSRWLockExclusive(&gpu_lock);
}
unsigned gt_frame_no(void) { return frame_no; }   /* for hle.c */
