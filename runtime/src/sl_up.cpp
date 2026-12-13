/* NVIDIA DLSS upscaling / DLAA through NVIDIA Streamline (see vk_up.h: the same four calls as the FSR 3 upscaler, but
 * everything stays on the D3D11 device, no Vulkan). Streamline is loaded at run time from <game>\nvidia\sl.interposer.dll
 * (NVIDIA's signed files, fetched by the launcher from NVIDIA's own release: they are not part of this project); without
 * them, or on a card without DLSS, up_sl_start returns 0 and the renderer uses FSR 3.
 * The sl headers (runtime/src/sl, MIT) are C++, so is this one file: no exceptions, no RTTI, no C++ library calls, it
 * links with the C driver. GT_SLLOG=1: Streamline's own log lines too.
 * NVIDIA Reflex (GT_REFLEX=1, 2 = with boost) goes through the same library: up_sl_frame after every Present lets the
 * driver hold the next frame back until the card is ready for it, up_sl_mark tells it where the frame is. */
#ifdef _WIN32
#include <windows.h>
#include <d3d11_1.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "sl/sl.h"
#include "sl/sl_consts.h"
#include "sl/sl_dlss.h"
#include "sl/sl_reflex.h"
#include "sl/sl_pcl.h"
#include "sl/sl_dlss_g.h"
extern "C" {
#include "vk_up.h"
}
#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fflush(stderr); } while (0)

static struct {
    int state;                      /* 0 not tried, 1 Streamline loaded, 2 device set, -1 not available */
    int dlss, reflex;               /* what works: DLSS upscaling, Reflex (the wanted mode 1 / 2) */
    int vk, fg, fg_on, fg_scenes;   /* Vulkan mode (GT_FG=4); frame generation works; is on; scene frames in a row */
    uint32_t fg_w, fg_h, fg_frames; uint64_t fg_shown;
    void *(*gipa)(void *, const char *); void *(*gdpa)(void *, const char *);   /* Streamline's vkGet...ProcAddr */
    float prev_w2v[16], prev_proj[16]; int have_prev;
    sl::FrameToken *tok;            /* this frame's, from up_sl_frame (Reflex) or the DLSS run */
    HMODULE lib;
    decltype(&slInit) Init; decltype(&slShutdown) Shutdown; decltype(&slSetD3DDevice) SetD3DDevice;
    decltype(&slIsFeatureSupported) IsFeatureSupported; decltype(&slGetNewFrameToken) GetNewFrameToken;
    decltype(&slSetConstants) SetConstants; decltype(&slSetTagForFrame) SetTagForFrame;
    decltype(&slEvaluateFeature) EvaluateFeature; decltype(&slGetFeatureFunction) GetFeatureFunction;
    decltype(&slFreeResources) FreeResources; decltype(&slUpgradeInterface) UpgradeInterface;
    IDXGISwapChain *swap, *proxy;   /* the window's swap chain and Streamline's wrapper of it (see up_sl_present) */
    ID3D11Device *dev; ID3D11DeviceContext *ctx; ID3D11DeviceContext1 *ctx1; ID3DDeviceContextState *own;
    ID3D11Texture2D *t[UP_N];
    int w, h, ow, oh, mode, phases, log, fresh; uint32_t n;
} S;

/* sl_dlss.h's helpers call this one by name: sent on to the loaded library */
sl::Result slGetFeatureFunction(sl::Feature feature, const char *name, void *&function) {
    return S.GetFeatureFunction ? S.GetFeatureFunction(feature, name, function) : sl::Result::eErrorNotInitialized;
}

static int fail(const char *what, int code) {
    LOG("[dlss] %s failed (%d): %s\n", what, code, S.dlss || S.state < 2 ? "FSR 3 instead" : "off");
    if (S.state < 2) S.state = -1;
    S.dlss = 0;
    return 0;
}

static void on_log(sl::LogType type, const char *msg) {
    if (type == sl::LogType::eInfo && !S.log) return;
    size_t n = strlen(msg);
    LOG("[sl] %s%s", msg, n && msg[n - 1] == '\n' ? "" : "\n");
}

static int sl_path(wchar_t *dir, wchar_t *path) {       /* <game>\nvidia and its sl.interposer.dll; 0 = the file is not there */
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    while (n && dir[n - 1] != L'\\') n--;
    if (!n || n + 8 >= MAX_PATH) return 0;
    wcscpy(dir + n, L"nvidia");
    swprintf(path, MAX_PATH + 32, L"%ls\\sl.interposer.dll", dir);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}
extern "C" int up_sl_installed(void) {
    wchar_t dir[MAX_PATH], path[MAX_PATH + 32];
    return sl_path(dir, path);
}

/* Before the D3D11 device is made (Streamline wants to start first). mode: 1 DLAA, 2 Quality, 3 Balanced, 4 Performance,
 * 5 Ultra Performance. 0 = the files are not there or Streamline did not start. */
extern "C" int up_sl_load(int mode, int reflex, int vulkan) {
    if (S.state) return S.state > 0;
    if (vulkan) { mode = 0; if (!reflex) reflex = 1; }   /* frame generation needs Reflex; DLSS upscaling stays with D3D11 mode */
    S.state = -1; S.mode = mode; S.reflex = reflex;
    S.log = getenv("GT_SLLOG") && *getenv("GT_SLLOG") == '1';
    static wchar_t dir[MAX_PATH], path[MAX_PATH + 32];
    if (!sl_path(dir, path)) {
        LOG("[dlss] NVIDIA's files are not installed (the launcher downloads them when you pick DLSS or Reflex there)%s\n", mode ? ": FSR 3 instead" : "");
        return 0;
    }
    S.lib = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!S.lib) return fail("loading sl.interposer.dll", (int)GetLastError());
#define GET(f) S.f = (decltype(S.f))(void *)GetProcAddress(S.lib, "sl" #f); if (!S.f) return fail("sl" #f, 0)
    GET(Init); GET(Shutdown); GET(SetD3DDevice); GET(IsFeatureSupported); GET(GetNewFrameToken); GET(SetConstants);
    GET(SetTagForFrame); GET(EvaluateFeature); GET(GetFeatureFunction); GET(FreeResources); GET(UpgradeInterface);
#undef GET
    static sl::Feature features[4];
    int nf = 0;
    if (mode) features[nf++] = sl::kFeatureDLSS;
    if (vulkan) {
        features[nf++] = sl::kFeatureDLSS_G;
        S.gipa = (void *(*)(void *, const char *))(void *)GetProcAddress(S.lib, "vkGetInstanceProcAddr");
        S.gdpa = (void *(*)(void *, const char *))(void *)GetProcAddress(S.lib, "vkGetDeviceProcAddr");
        if (!S.gipa || !S.gdpa) return fail("Streamline's Vulkan entry points", 0);
    }
    if (reflex) { features[nf++] = sl::kFeatureReflex; features[nf++] = sl::kFeaturePCL; }
    static const wchar_t *plugins[1]; plugins[0] = dir;
    sl::Preferences p;
    p.showConsole = false;
    p.logLevel = S.log ? sl::LogLevel::eDefault : sl::LogLevel::eOff;
    p.logMessageCallback = on_log;
    p.pathsToPlugins = plugins; p.numPathsToPlugins = 1;
    p.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;   /* no hooks, no downloads by Streamline */
    p.featuresToLoad = features; p.numFeaturesToLoad = nf;
    p.engine = sl::EngineType::eCustom;
    p.engineVersion = "1";
    p.projectId = "6f0d7c1e-3a52-4b8e-9c41-27d5e8a4b913";      /* ours: a custom engine names itself with a GUID */
    p.renderAPI = vulkan ? sl::RenderAPI::eVulkan : sl::RenderAPI::eD3D11;
    sl::Result r = S.Init(p, sl::kSDKVersion);
    if (r != sl::Result::eOk) return fail("slInit", (int)r);
    S.state = 1; S.vk = vulkan;
    return 1;
}

/* ---- Vulkan mode: DLSS Frame Generation ---- */
static void identity(sl::float4x4 &m);
extern "C" void *up_sl_vk_proc(void *instance, void *device, const char *name) {
    /* vkEnumeratePhysicalDevices: the library notes there which instance a card belongs to; without it its vkCreateDevice
     * hands its plugins no instance and they call through empty function pointers */
    static const char *const inst_level[] = { "vkCreateInstance", "vkEnumeratePhysicalDevices", "vkCreateDevice", "vkCreateWin32SurfaceKHR", "vkDestroySurfaceKHR" };
    static const char *const dev_level[] = { "vkCreateSwapchainKHR", "vkDestroySwapchainKHR", "vkGetSwapchainImagesKHR", "vkAcquireNextImageKHR",
                                             "vkQueuePresentKHR", "vkDeviceWaitIdle" };
    if (S.state < 1 || !S.vk) return NULL;
    if (!device) { for (const char *n : inst_level) if (!strcmp(n, name)) return S.gipa(instance, name); }
    else for (const char *n : dev_level) if (!strcmp(n, name)) return S.gdpa(device, name);
    return NULL;
}
extern "C" void up_sl_vk_ready(void *instance, void *physical_device, void *device) {
    if (S.state != 1 || !S.vk) return;
    (void)instance; (void)physical_device; (void)device;   /* the library saw them in its vkCreateInstance / vkCreateDevice */
    S.state = 2;
    sl::ReflexOptions o;
    o.mode = S.reflex == 2 ? sl::ReflexMode::eLowLatencyWithBoost : sl::ReflexMode::eLowLatency;
    sl::Result r = slReflexSetOptions(o);
    if (r != sl::Result::eOk) { LOG("[reflex] not available on this card or driver (%d): off, and no DLSS frame generation\n", (int)r); S.reflex = 0; return; }
    sl::DLSSGState st; sl::DLSSGOptions go; sl::ViewportHandle vp(0);
    r = slDLSSGGetState(vp, st, &go);
    if (r != sl::Result::eOk) { LOG("[dlssg] DLSS frame generation is not available on this card or driver (%d): AMD FSR 3 instead\n", (int)r); return; }
    S.fg = 1;
    LOG("[dlssg] NVIDIA DLSS frame generation ready (Reflex on%s)\n", S.reflex == 2 ? " + boost" : "");
}
extern "C" int up_sl_fg(void) { return S.state == 2 && S.vk && S.fg; }

static void mul4(const float *a, const float *b, float *o) {   /* row vectors: first a, then b */
    float t[16];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float s = 0; for (int k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j]; t[i * 4 + j] = s; }
    memcpy(o, t, sizeof t);
}
static void to_sl(const float *m, sl::float4x4 &o) { for (int i = 0; i < 4; i++) { o[i].x = m[i * 4]; o[i].y = m[i * 4 + 1]; o[i].z = m[i * 4 + 2]; o[i].w = m[i * 4 + 3]; } }

extern "C" int up_sl_fg_frame(void *cb, void *const img[3], void *const view[3], const float *R, const float *eye, float znear, float zfar, float fov,
                              int ok, int reset, uint32_t w, uint32_t h, uint32_t images) {
    if (!up_sl_fg()) return 1;
    sl::ViewportHandle vp(0);
    sl::FrameToken *tok = S.tok;
    if (!tok) { uint32_t index = S.n++; if (S.GetNewFrameToken(tok, &index) != sl::Result::eOk || !tok) return 1; S.tok = tok; }
    if (!ok || reset) S.fg_scenes = 0;
    if (ok) S.fg_scenes++;
    int on = ok && (S.fg_on || S.fg_scenes >= 4);          /* as with AMD's: a few scene frames in a row before it starts */
    if (on != S.fg_on || w != S.fg_w || h != S.fg_h) {
        sl::DLSSGOptions o;
        o.mode = on ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
        o.numFramesToGenerate = 1;
        o.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
        o.numBackBuffers = images; o.colorWidth = w; o.colorHeight = h; o.mvecDepthWidth = w; o.mvecDepthHeight = h;
        o.colorBufferFormat = 44 /* VK_FORMAT_B8G8R8A8_UNORM */; o.hudLessBufferFormat = 44;
        o.mvecBufferFormat = 83 /* VK_FORMAT_R16G16_SFLOAT */; o.depthBufferFormat = 100 /* VK_FORMAT_R32_SFLOAT */;
        sl::Result r = slDLSSGSetOptions(vp, o);
        if (r != sl::Result::eOk) { LOG("[dlssg] options failed (%d): no frames in between\n", (int)r); S.fg = 0; return 1; }
        if (on != S.fg_on && S.log) LOG("[dlssg] %s\n", on ? "on" : "off (no 3D scene)");
        S.fg_on = on; S.fg_w = w; S.fg_h = h;
    }
    if (++S.fg_frames % 300 == 0) {
        sl::DLSSGState st;
        if (slDLSSGGetState(vp, st, NULL) == sl::Result::eOk)
            LOG("[dlssg] %s, %u pictures shown for the last real frame, status %u%s\n", S.fg_on ? "on" : "off", st.numFramesActuallyPresented, (unsigned)st.status,
                GetWindowThreadProcessId(GetForegroundWindow(), NULL) == GetCurrentThreadId() ? "" : " (the window is not the active one: NVIDIA makes no frames then)");
    }
    if (!ok) { S.have_prev = 0; return 1; }

    /* camera: x right, y up, z into the screen; depth 0 near to 1 far */
    float aspect = (float)w / (float)h, ys = 1.0f / tanf(fov * 0.5f), xs = ys / aspect, q = zfar / (zfar - znear);
    float proj[16] = { xs, 0, 0, 0,  0, ys, 0, 0,  0, 0, q, 1,  0, 0, -q * znear, 0 };
    float inv[16] = { 1 / xs, 0, 0, 0,  0, 1 / ys, 0, 0,  0, 0, 0, -1 / (q * znear),  0, 0, 1, 1 / znear };
    float right[3] = { R[0], R[1], R[2] }, up[3] = { R[3], R[4], R[5] }, fwd[3] = { -R[6], -R[7], -R[8] };
    float w2v[16] = { right[0], up[0], fwd[0], 0,  right[1], up[1], fwd[1], 0,  right[2], up[2], fwd[2], 0,
                      -(eye[0] * right[0] + eye[1] * right[1] + eye[2] * right[2]), -(eye[0] * up[0] + eye[1] * up[1] + eye[2] * up[2]),
                      -(eye[0] * fwd[0] + eye[1] * fwd[1] + eye[2] * fwd[2]), 1 };
    float v2w[16] = { right[0], right[1], right[2], 0,  up[0], up[1], up[2], 0,  fwd[0], fwd[1], fwd[2], 0,  eye[0], eye[1], eye[2], 1 };
    float c2p[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 }, p2c[16];
    memcpy(p2c, c2p, sizeof p2c);
    if (S.have_prev && !reset) {
        float t[16], pv2w[16], pinv[16];
        mul4(inv, v2w, t); mul4(t, S.prev_w2v, t); mul4(t, S.prev_proj, c2p);            /* clip -> view -> world -> last view -> last clip */
        /* and back: the last frame's inverses */
        const float *pw = S.prev_w2v, *pp = S.prev_proj;
        float pe[3];                                                                     /* the last eye: -t * R^T */
        for (int i = 0; i < 3; i++) pe[i] = -(pw[12] * pw[i * 4] + pw[13] * pw[i * 4 + 1] + pw[14] * pw[i * 4 + 2]);
        float m[16] = { pw[0], pw[4], pw[8], 0,  pw[1], pw[5], pw[9], 0,  pw[2], pw[6], pw[10], 0,  pe[0], pe[1], pe[2], 1 };
        memcpy(pv2w, m, sizeof m);
        float n[16] = { 1 / pp[0], 0, 0, 0,  0, 1 / pp[5], 0, 0,  0, 0, 0, 1 / pp[14],  0, 0, 1, -pp[10] / pp[14] };
        memcpy(pinv, n, sizeof n);
        mul4(pinv, pv2w, t); mul4(t, w2v, t); mul4(t, proj, p2c);
    }
    memcpy(S.prev_w2v, w2v, sizeof w2v); memcpy(S.prev_proj, proj, sizeof proj); S.have_prev = 1;

    sl::Constants c;
    to_sl(proj, c.cameraViewToClip); to_sl(inv, c.clipToCameraView); to_sl(c2p, c.clipToPrevClip); to_sl(p2c, c.prevClipToClip);
    identity(c.clipToLensClip);
    c.jitterOffset = { 0, 0 };
    c.mvecScale = { 1.0f / (float)w, 1.0f / (float)h };              /* ours are in window pixels, from here to the last frame's place */
    c.cameraPinholeOffset = { 0, 0 };
    c.cameraPos = { eye[0], eye[1], eye[2] }; c.cameraUp = { up[0], up[1], up[2] }; c.cameraRight = { right[0], right[1], right[2] };
    c.cameraFwd = { fwd[0], fwd[1], fwd[2] };
    c.cameraNear = znear; c.cameraFar = zfar; c.cameraFOV = fov; c.cameraAspectRatio = aspect;
    c.depthInverted = sl::Boolean::eFalse;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    sl::Result r = S.SetConstants(c, *tok, vp);
    if (r != sl::Result::eOk) { LOG("[dlssg] slSetConstants failed (%d)\n", (int)r); S.fg = 0; return 1; }

    /* D3D11 draws the next frame into these while the library still works on this one: it copies them now, in our command buffer */
    static const uint32_t fmt[3] = { 44, 83, 100 };
    static const sl::BufferType type[3] = { sl::kBufferTypeHUDLessColor, sl::kBufferTypeMotionVectors, sl::kBufferTypeDepth };
    sl::Resource res[3] = { sl::Resource(sl::ResourceType::eTex2d, img[0], NULL, view[0], 1 /* VK_IMAGE_LAYOUT_GENERAL */),
                            sl::Resource(sl::ResourceType::eTex2d, img[1], NULL, view[1], 1), sl::Resource(sl::ResourceType::eTex2d, img[2], NULL, view[2], 1) };
    sl::Extent ext; ext.left = 0; ext.top = 0; ext.width = w; ext.height = h;
    sl::ResourceTag tags[3];
    for (int i = 0; i < 3; i++) {
        res[i].width = w; res[i].height = h; res[i].nativeFormat = fmt[i]; res[i].mipLevels = 1; res[i].arrayLayers = 1; res[i].flags = 0;
        res[i].usage = 0x1 | 0x4 /* VK_IMAGE_USAGE_TRANSFER_SRC | SAMPLED */;
        tags[i] = sl::ResourceTag(&res[i], type[i], sl::ResourceLifecycle::eOnlyValidNow, &ext);
    }
    r = S.SetTagForFrame(*tok, vp, tags, 3, (sl::CommandBuffer *)cb);
    if (r != sl::Result::eOk) { LOG("[dlssg] slSetTagForFrame failed (%d): no frames in between\n", (int)r); S.fg = 0; }
    return 1;
}

/* After the device is made. 0 = no DLSS on this card or driver (Reflex is tried on its own: up_sl_reflex says). */
extern "C" int up_sl_start(ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    if (S.vk) return 0;                                   /* Vulkan mode: vk_dev.c reports its device (up_sl_vk_ready) */
    if (S.state != 1) return S.state == 2 && S.dlss;
    sl::Result r = S.SetD3DDevice(dev);
    if (r != sl::Result::eOk) return fail("slSetD3DDevice", (int)r);
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; DXGI_ADAPTER_DESC d;
    if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&xd)) || FAILED(xd->GetAdapter(&ad)) || FAILED(ad->GetDesc(&d))) {
        if (xd) xd->Release();
        return fail("the graphics card's name", 0);
    }
    sl::AdapterInfo ai;
    ai.deviceLUID = (uint8_t *)&d.AdapterLuid; ai.deviceLUIDSizeInBytes = sizeof(LUID);
    sl::Result rr = S.reflex ? S.IsFeatureSupported(sl::kFeatureReflex, ai) : sl::Result::eErrorFeatureMissing;
    r = S.mode ? S.IsFeatureSupported(sl::kFeatureDLSS, ai) : sl::Result::eErrorFeatureMissing;
    ad->Release(); xd->Release();
    S.dev = dev; S.ctx = ctx; S.state = 2;
    if (S.reflex) {
        sl::ReflexOptions o;
        o.mode = S.reflex == 2 ? sl::ReflexMode::eLowLatencyWithBoost : sl::ReflexMode::eLowLatency;
        sl::ReflexState st;
        if (rr == sl::Result::eOk) rr = slReflexSetOptions(o);
        if (rr == sl::Result::eOk) rr = slReflexGetState(st);
        if (rr != sl::Result::eOk || !st.lowLatencyAvailable) {
            LOG("[reflex] not available on this card or driver (%d): off\n", (int)rr);
            S.reflex = 0;
        } else LOG("[reflex] NVIDIA Reflex on%s\n", S.reflex == 2 ? " + boost" : "");
    }
    if (!S.mode) return 0;
    if (r != sl::Result::eOk) {
        LOG("[dlss] not available on this card or driver (%d%s): FSR 3 instead\n", (int)r,
            r == sl::Result::eErrorDriverOutOfDate ? ", the driver is too old" : r == sl::Result::eErrorNoSupportedAdapterFound ? ", needs an RTX card" : "");
        return 0;
    }
    /* DLSS sets what it likes on the context: it gets a state of its own, ours comes back after each run */
    ID3D11Device1 *d1 = NULL;
    if (FAILED(dev->QueryInterface(__uuidof(ID3D11Device1), (void **)&d1)) || FAILED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void **)&S.ctx1))) {
        if (d1) d1->Release();
        return fail("Direct3D 11.1", 0);
    }
    D3D_FEATURE_LEVEL fl = dev->GetFeatureLevel();
    HRESULT h = d1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), NULL, &S.own);
    d1->Release();
    if (FAILED(h)) return fail("a context state for DLSS", (int)h);
    S.dlss = 1;
    return 1;
}

/* Reflex. up_sl_frame: once a frame, right after Present and before the game waits and reads the pads. The driver
 * sleeps here as long as the card needs. up_sl_mark: 1 the game is done with the frame and our passes start,
 * 2 before Present, 3 after it. */
extern "C" int up_sl_reflex(void) { return S.state == 2 ? S.reflex : 0; }
extern "C" void up_sl_frame(void) {
    if (S.state != 2 || !S.reflex) return;
    uint32_t index = S.n++;
    S.tok = NULL;
    if (S.GetNewFrameToken(S.tok, &index) != sl::Result::eOk || !S.tok) { S.tok = NULL; return; }
    sl::Result r = slReflexSleep(*S.tok);
    if (r != sl::Result::eOk) { LOG("[reflex] sleep failed (%d): off\n", (int)r); S.reflex = 0; return; }
    slPCLSetMarker(sl::PCLMarker::eSimulationStart, *S.tok);
}
extern "C" void up_sl_mark(int what) {
    if (S.state != 2 || !S.reflex || !S.tok) return;
    if (what == 1) { slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *S.tok); slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *S.tok); }
    else if (what == 2) { slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *S.tok); slPCLSetMarker(sl::PCLMarker::ePresentStart, *S.tok); }
    else slPCLSetMarker(sl::PCLMarker::ePresentEnd, *S.tok);
}

extern "C" int up_sl_size(int w, int h, int ow, int oh, ID3D11Texture2D *t[UP_N]) {
    static const sl::DLSSMode modes[6] = { sl::DLSSMode::eOff, sl::DLSSMode::eDLAA, sl::DLSSMode::eMaxQuality, sl::DLSSMode::eBalanced,
                                           sl::DLSSMode::eMaxPerformance, sl::DLSSMode::eUltraPerformance };
    if (S.state != 2 || !S.dlss) return 0;
    if (S.w != w || S.h != h || S.ow != ow || S.oh != oh) {
        sl::ViewportHandle vp(0);
        if (S.w) S.FreeResources(sl::kFeatureDLSS, vp);
        for (int i = 0; i < UP_N; i++) if (S.t[i]) { S.t[i]->Release(); S.t[i] = NULL; }
        S.w = S.h = 0;
        static const DXGI_FORMAT f[UP_N] = { DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM };
        for (int i = 0; i < UP_N; i++) {
            int o = i == UP_OUT;
            D3D11_TEXTURE2D_DESC d;
            memset(&d, 0, sizeof d);
            d.Width = o ? ow : w; d.Height = o ? oh : h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f[i]; d.SampleDesc.Count = 1;
            d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | (o ? D3D11_BIND_UNORDERED_ACCESS : 0);
            HRESULT hr = S.dev->CreateTexture2D(&d, NULL, &S.t[i]);
            if (FAILED(hr)) return fail("a texture", (int)hr);
        }
        sl::DLSSOptions o;
        o.mode = modes[S.mode >= 1 && S.mode <= 5 ? S.mode : 2];
        o.outputWidth = ow; o.outputHeight = oh;
        o.colorBuffersHDR = sl::Boolean::eFalse;                     /* the scene is an 8-bit picture here */
        o.useAutoExposure = sl::Boolean::eFalse;
        sl::DLSSOptimalSettings best;
        if (slDLSSGetOptimalSettings(o, best) == sl::Result::eOk && S.log)
            LOG("[dlss] NVIDIA's own size for this mode: %ux%u (%ux%u to %ux%u)\n", best.optimalRenderWidth, best.optimalRenderHeight,
                best.renderWidthMin, best.renderHeightMin, best.renderWidthMax, best.renderHeightMax);
        sl::Result r = slDLSSSetOptions(vp, o);
        if (r != sl::Result::eOk) return fail("slDLSSSetOptions", (int)r);
        float k = (float)ow / (float)w;
        S.phases = (int)ceilf(8.0f * k * k); if (S.phases < 8) S.phases = 8;
        S.w = w; S.h = h; S.ow = ow; S.oh = oh; S.fresh = 1;
        LOG("[dlss] %s ready, %dx%d to %dx%d, %d shifts\n", S.mode == 1 ? "DLAA" : "DLSS", w, h, ow, oh, S.phases);
    }
    for (int i = 0; i < UP_N; i++) t[i] = S.t[i];
    return 1;
}

/* Present of the window's swap chain. Streamline does its housekeeping for every frame (memory budget, freeing what
 * a frame used) inside Present of ITS wrapper of the swap chain: without hooks it only gets there when we call that one. */
extern "C" HRESULT up_sl_present(IDXGISwapChain *sw, UINT sync, UINT flags) {
    if (S.state != 2 || S.vk) return sw->Present(sync, flags);
    if (S.swap != sw) {
        if (S.proxy) S.proxy->Release();
        void *p = sw;
        S.swap = sw;
        S.proxy = S.UpgradeInterface(&p) == sl::Result::eOk && p ? (IDXGISwapChain *)p : NULL;
        if (!S.proxy) LOG("[dlss] no Streamline wrapper for the swap chain: its housekeeping does not run\n");
    }
    return (S.proxy ? S.proxy : sw)->Present(sync, flags);
}

static float halton(uint32_t i, uint32_t base) {
    float f = 1, r = 0;
    for (; i; i /= base) { f /= base; r += f * (i % base); }
    return r;
}
extern "C" void up_sl_jitter(uint32_t i, float *x, float *y) {
    i = i % (S.phases ? S.phases : 8) + 1;
    *x = halton(i, 2) - 0.5f; *y = halton(i, 3) - 0.5f;
}

static void identity(sl::float4x4 &m) {
    memset(&m, 0, sizeof m);
    m[0].x = m[1].y = m[2].z = m[3].w = 1;
}

extern "C" int up_sl_run(const UpFrame *f) {
    if (S.state != 2 || !S.dlss || !S.w) return 0;
    sl::FrameToken *tok = S.reflex ? S.tok : NULL;                   /* with Reflex: the frame's one token */
    sl::Result r = sl::Result::eOk;
    if (!tok) { uint32_t index = S.n++; r = S.GetNewFrameToken(tok, &index); }
    if (r != sl::Result::eOk || !tok) return fail("slGetNewFrameToken", (int)r);
    sl::ViewportHandle vp(0);
    static float js = 0;                                              /* test: GT_UPJIT=-1 turns the sign round, 0.001 = none */
    if (js == 0) { js = getenv("GT_UPJIT") ? (float)atof(getenv("GT_UPJIT")) : 1; if (js == 0) js = 1; }

    sl::Constants c;
    float aspect = (float)S.w / (float)S.h, ys = 1.0f / tanf(f->fov * 0.5f), xs = ys / aspect, q = f->zfar / (f->zfar - f->znear);
    memset(&c.cameraViewToClip, 0, sizeof c.cameraViewToClip);       /* row-major, left-handed, depth 0 near to 1 far */
    c.cameraViewToClip[0].x = xs; c.cameraViewToClip[1].y = ys; c.cameraViewToClip[2].z = q; c.cameraViewToClip[2].w = 1; c.cameraViewToClip[3].z = -q * f->znear;
    memset(&c.clipToCameraView, 0, sizeof c.clipToCameraView);       /* its inverse */
    c.clipToCameraView[0].x = 1 / xs; c.clipToCameraView[1].y = 1 / ys; c.clipToCameraView[3].z = 1;
    c.clipToCameraView[2].w = -1 / (q * f->znear); c.clipToCameraView[3].w = 1 / f->znear;
    identity(c.clipToLensClip);
    identity(c.clipToPrevClip); identity(c.prevClipToClip);          /* not known here; DLSS upscaling reads the motion vectors */
    c.jitterOffset = { f->jx * js, f->jy * js };
    c.mvecScale = { 1.0f / (float)S.w, 1.0f / (float)S.h };          /* ours are in small pixels */
    c.cameraPinholeOffset = { 0, 0 };
    c.cameraPos = { 0, 0, 0 }; c.cameraUp = { 0, 1, 0 }; c.cameraRight = { 1, 0, 0 }; c.cameraFwd = { 0, 0, 1 };
    c.cameraNear = f->znear; c.cameraFar = f->zfar; c.cameraFOV = f->fov; c.cameraAspectRatio = aspect;
    c.depthInverted = sl::Boolean::eFalse;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = f->reset || S.fresh ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    r = S.SetConstants(c, *tok, vp);
    if (r != sl::Result::eOk) return fail("slSetConstants", (int)r);

    sl::Resource color(sl::ResourceType::eTex2d, S.t[UP_COLOR], 0), out(sl::ResourceType::eTex2d, S.t[UP_OUT], 0);
    sl::Resource depth(sl::ResourceType::eTex2d, S.t[UP_Z], 0), mv(sl::ResourceType::eTex2d, S.t[UP_MV], 0);
    sl::ResourceTag tags[4] = {
        sl::ResourceTag(&color, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eOnlyValidNow),
        sl::ResourceTag(&out, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eOnlyValidNow),
        sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow),
        sl::ResourceTag(&mv, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow) };
    ID3DDeviceContextState *ours = NULL;
    S.ctx1->SwapDeviceContextState(S.own, &ours);
    r = S.SetTagForFrame(*tok, vp, tags, 4, (sl::CommandBuffer *)S.ctx);
    if (r == sl::Result::eOk) {
        const sl::BaseStructure *in[1] = { &vp };
        r = S.EvaluateFeature(sl::kFeatureDLSS, *tok, in, 1, (sl::CommandBuffer *)S.ctx);
    }
    S.ctx1->SwapDeviceContextState(ours, NULL);
    if (ours) ours->Release();
    if (r != sl::Result::eOk) return fail("DLSS", (int)r);
    S.fresh = 0;
    return 1;
}
#endif
