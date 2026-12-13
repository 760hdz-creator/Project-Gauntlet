/* FSR 3 frame generation (AMD FidelityFX SDK 1.1.4, the last one with Vulkan): see vk_fg.h.
 *
 * AMD's swap chain replaces the normal one. Each frame: configure, prepare (reads depth and motion vectors in our command
 * buffer), present. In the present call the library asks back (make_frame) for the in-between frame, and a thread of its
 * own shows it and then the real one, evenly spaced. The HUD is found by comparing the picture with the one without HUD, so it
 * is not smeared. Screens without a 3D scene (menus, movies, loading) go through as they are.
 * GT_FGVIEW=1: AMD's debug view instead of the made-up frames. */
#ifdef _WIN32
#include "vk_fg.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ffx/ffx_framegeneration.h"
#include "ffx/ffx_api_vk.h"
#include "rt.h"

static FfxLib L;
static struct {
    ffxContext sc_ctx, fg_ctx; VkSwapchainKHR sc; uint32_t w, h;
    struct ffxQueryDescSwapchainReplacementFunctionsVK fn;
    VkImage hud; VkDeviceMemory hud_m;        /* our own copy: D3D11 is already drawing the next frame when the library reads it */
    VkImage mid; VkDeviceMemory mid_m; int use_mid, was_mid;   /* GT_INTERP: our in-between frame, shown instead of AMD's; was_mid: the last one was ours */
    uint64_t id, shown; int scenes, reset, on, errors; LARGE_INTEGER last, t0; uint32_t frames, made, resets, ours;
    /* test */
    int test, odd, pairs, got_mid, got_gen, have_prev, n; VkBuffer b; VkDeviceMemory bm; uint8_t *p; uint8_t *prev; double e[4]; double worst;
} G;

static int fail(const char *what, long code) {
    LOG("[fg] %s failed (%ld)\n", what, code);
    return 0;
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) return fail(#call, r_); } while (0)
#define FX(call) do { ffxReturnCode_t r_ = (call); if (r_ != FFX_API_RETURN_OK) return fail(#call, (long)r_); } while (0)

static void message(uint32_t type, const wchar_t *m) {
    static volatile LONG n;
    if (InterlockedIncrement(&n) <= 40) LOG("[fg] library %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", m);
}

/* The library's threads wake each other through events it creates with plain names ("PresentEvent", "PacerEvent", ...).
 * Named events are shared by every program of the session: with a second one (another game with FSR 3, a second copy of
 * this one) they take each other's signals and both wait forever. So its CreateEvent import goes to these, without names. */
static HANDLE ev_present, ev_pacer;           /* of the newest swap chain */
static HANDLE WINAPI event_w(LPSECURITY_ATTRIBUTES a, BOOL manual, BOOL set, LPCWSTR name) {
    HANDLE h = CreateEventW(a, manual, set, NULL);
    if (name && !wcscmp(name, L"PresentEvent")) ev_present = h;
    if (name && !wcscmp(name, L"PacerEvent")) ev_pacer = h;
    return h;
}
/* Turned off, the library's two threads may leave without taking their last wake-up. It would wake the next pair once too
 * often: an empty frame then replaces a real one that is waiting to be shown, and the game waits for that one forever.
 * To be called while the threads do not exist (before frame generation is turned on). */
static void drop_old_wakeups(void) {
    if (ev_present) ResetEvent(ev_present);
    if (ev_pacer) ResetEvent(ev_pacer);
}
static int private_events(HMODULE m) {
    uint8_t *b = (uint8_t *)m;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    int n = 0;
    if (!dir->VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(b + dir->VirtualAddress); d->Name; d++) {
        if (!d->OriginalFirstThunk) continue;
        IMAGE_THUNK_DATA *name = (IMAGE_THUNK_DATA *)(b + d->OriginalFirstThunk), *at = (IMAGE_THUNK_DATA *)(b + d->FirstThunk);
        for (; name->u1.AddressOfData; name++, at++) {
            if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal)) continue;
            const char *f = (const char *)((IMAGE_IMPORT_BY_NAME *)(b + name->u1.AddressOfData))->Name;
            DWORD old;
            if (strcmp(f, "CreateEventW") || !VirtualProtect(&at->u1.Function, sizeof at->u1.Function, PAGE_READWRITE, &old)) continue;
            at->u1.Function = (ULONGLONG)(uintptr_t)event_w;
            VirtualProtect(&at->u1.Function, sizeof at->u1.Function, old, &old);
            n++;
        }
    }
    return n;
}

static int load(void) {
    if (!g_vkd.ffx) return fail("VK_KHR_get_memory_requirements2", 0);
    wchar_t path[MAX_PATH + 32];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    while (n && path[n - 1] != L'\\') n--;
    wcscpy(path + n, L"amd_fidelityfx_vk.dll");
    HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return fail("loading amd_fidelityfx_vk.dll", (long)GetLastError());
    if (!private_events(m)) return fail("making the library's events private", 0);
#define P(f) if (!(L.f = (PfnFfx##f)(void *)GetProcAddress(m, "ffx" #f))) return fail("ffx" #f, 0)
    L.Create = (PfnFfxCreateContext)(void *)GetProcAddress(m, "ffxCreateContext");
    L.Destroy = (PfnFfxDestroyContext)(void *)GetProcAddress(m, "ffxDestroyContext");
    P(Configure); P(Query); P(Dispatch);
#undef P
    if (!L.Create || !L.Destroy) return fail("ffxCreateContext", 0);
    return 1;
}
const FfxLib *ffx_lib(void) {
    if (!L.state) L.state = load() ? 1 : -1;
    return L.state > 0 ? &L : NULL;
}
int fg_available(void) {
    static int said;
    if (!g_vkd.fg) return said++ ? 0 : fail("finding four separate queues", 0);
    return ffx_lib() != NULL;
}

static struct FfxApiResource res(VkImage img, uint32_t fmt, uint32_t state) {
    struct FfxApiResource r;
    memset(&r, 0, sizeof r);
    r.resource = (void *)img; r.state = state;
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D; r.description.format = fmt;
    r.description.width = G.w; r.description.height = G.h; r.description.depth = 1; r.description.mipCount = 1;
    return r;
}

static int make_image1(VkImage *img, VkDeviceMemory *mem) {
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D; ii.format = VK_FORMAT_B8G8R8A8_UNORM; ii.extent.width = G.w; ii.extent.height = G.h; ii.extent.depth = 1;
    ii.mipLevels = ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VK(pCreateImage(g_vkd.vk, &ii, NULL, img));
    VkMemoryRequirements mr;
    pGetImageMemoryRequirements(g_vkd.vk, *img, &mr);
    int t = vkd_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)(t < 0 ? 0 : t)};
    VK(pAllocateMemory(g_vkd.vk, &ai, NULL, mem));
    VK(pBindImageMemory(g_vkd.vk, *img, *mem, 0));
    return 1;
}
static int make_image(void) { return make_image1(&G.hud, &G.hud_m) && make_image1(&G.mid, &G.mid_m); }

static int make_test(void) {       /* host memory for the held-back, the made-up and the real frame */
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = (VkDeviceSize)G.w * G.h * 12; ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK(pCreateBuffer(g_vkd.vk, &ci, NULL, &G.b));
    VkMemoryRequirements mr;
    pGetBufferMemoryRequirements(g_vkd.vk, G.b, &mr);
    int t = vkd_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0) return fail("host memory", 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)t};
    VK(pAllocateMemory(g_vkd.vk, &ai, NULL, &G.bm));
    VK(pBindBufferMemory(g_vkd.vk, G.b, G.bm, 0));
    VK(pMapMemory(g_vkd.vk, G.bm, 0, VK_WHOLE_SIZE, 0, (void **)&G.p));
    G.prev = malloc((size_t)G.w * G.h * 4);
    return G.prev != NULL;
}

static int make(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc) {
    G.w = ci->imageExtent.width; G.h = ci->imageExtent.height;
    struct ffxCreateContextDescFrameGenerationSwapChainVK d;
    memset(&d, 0, sizeof d);
    d.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    d.physicalDevice = g_vkd.pd; d.device = g_vkd.vk; d.swapchain = &G.sc; d.createInfo = *ci;
    d.gameQueue.queue = g_vkd.queue; d.gameQueue.familyIndex = g_vkd.qf; d.gameQueue.submitFunc = vkd_submit;
    d.asyncComputeQueue.queue = g_vkd.compute.q; d.asyncComputeQueue.familyIndex = g_vkd.compute.family;
    d.presentQueue.queue = g_vkd.present.q; d.presentQueue.familyIndex = g_vkd.present.family;
    d.imageAcquireQueue.queue = g_vkd.acquire.q; d.imageAcquireQueue.familyIndex = g_vkd.acquire.family;
    FX(L.Create(&G.sc_ctx, &d.header, NULL));
    G.fn.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
    FX(L.Query(&G.sc_ctx, &G.fn.header));
    if (!G.fn.pOutGetSwapchainImagesKHR || !G.fn.pOutAcquireNextImageKHR || !G.fn.pOutQueuePresentKHR) return fail("swap chain functions", 0);

    const char *e = getenv("GT_RTDEBUG");
    int debug = e && *e == '1';
    struct ffxCreateBackendVKDesc b;
    memset(&b, 0, sizeof b);
    b.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    b.vkDevice = g_vkd.vk; b.vkPhysicalDevice = g_vkd.pd; b.vkDeviceProcAddr = g_vkd.gdpa;
    struct ffxCreateContextDescFrameGeneration c;
    memset(&c, 0, sizeof c);
    c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION; c.header.pNext = &b.header;
    c.flags = FFX_FRAMEGENERATION_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS | (debug ? FFX_FRAMEGENERATION_ENABLE_DEBUG_CHECKING : 0);
    c.displaySize.width = c.maxRenderSize.width = G.w; c.displaySize.height = c.maxRenderSize.height = G.h;
    c.backBufferFormat = FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
    FX(L.Create(&G.fg_ctx, &c.header, NULL));
    if (debug) {
        struct ffxConfigureDescGlobalDebug1 g;
        memset(&g, 0, sizeof g);
        g.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG1; g.fpMessage = message; g.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS;
        L.Configure(&G.fg_ctx, &g.header);
    }
    if (!make_image()) return 0;
    G.test = getenv("GT_FGTEST") ? atoi(getenv("GT_FGTEST")) : 0;
    if (G.test && !make_test()) G.test = 0;
    *sc = G.sc;
    return 1;
}

int fg_make(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc) {
    if (!fg_available()) return 0;
    memset(&G, 0, sizeof G);
    if (!make(ci, sc)) { fg_free(); return 0; }
    LOG("[fg] frame generation ready, %ux%u%s\n", G.w, G.h, G.test ? ", test: every second frame is held back" : "");
    return 1;
}

static int configure(int on) {
    const char *v = getenv("GT_FGVIEW");
    struct ffxConfigureDescFrameGeneration c;
    memset(&c, 0, sizeof c);
    extern ffxReturnCode_t fg_make_frame(ffxDispatchDescFrameGeneration *d, void *u);
    c.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    c.swapChain = (void *)G.sc; c.frameGenerationCallback = fg_make_frame; c.frameGenerationEnabled = on;
    if (on) c.HUDLessColor = res(G.hud, FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    if (v && *v == '1') c.flags = FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_VIEW;
    c.generationRect.width = (int)G.w; c.generationRect.height = (int)G.h; c.frameID = G.id;
    FX(L.Configure(&G.fg_ctx, &c.header));
    return 1;
}

void fg_free(void) {
    if (G.fg_ctx && G.on) configure(0);         /* ends the library's present thread */
    if (G.sc_ctx) {
        struct ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK w;
        memset(&w, 0, sizeof w);
        w.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
        L.Dispatch(&G.sc_ctx, &w.header);
    }
    vkd_queue_idle();
    pQueueWaitIdle(g_vkd.compute.q); pQueueWaitIdle(g_vkd.present.q); pQueueWaitIdle(g_vkd.acquire.q);
    if (G.fg_ctx) L.Destroy(&G.fg_ctx, NULL);
    if (G.sc_ctx) L.Destroy(&G.sc_ctx, NULL);
    ev_present = ev_pacer = NULL;
    if (G.hud) pDestroyImage(g_vkd.vk, G.hud, NULL);
    if (G.hud_m) pFreeMemory(g_vkd.vk, G.hud_m, NULL);
    if (G.mid) pDestroyImage(g_vkd.vk, G.mid, NULL);
    if (G.mid_m) pFreeMemory(g_vkd.vk, G.mid_m, NULL);
    if (G.b) pDestroyBuffer(g_vkd.vk, G.b, NULL);
    if (G.bm) pFreeMemory(g_vkd.vk, G.bm, NULL);
    free(G.prev);
    memset(&G, 0, sizeof G);
}

VkResult fg_images(VkSwapchainKHR sc, uint32_t *n, VkImage *img) { return G.fn.pOutGetSwapchainImagesKHR(g_vkd.vk, sc, n, img); }
VkResult fg_acquire(VkSwapchainKHR sc, uint64_t timeout, VkSemaphore s, uint32_t *im) {
    return G.fn.pOutAcquireNextImageKHR(g_vkd.vk, sc, timeout, s, VK_NULL_HANDLE, im);
}

VkResult fg_present(const VkPresentInfoKHR *pi) {
    VkResult r = G.fn.pOutQueuePresentKHR(g_vkd.queue, pi);          /* not under the queue lock: it submits through vkd_submit */
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    if (++G.frames % 300 == 0 && G.fn.pOutGetLastPresentCountFFXAPI) {
        uint64_t n = G.fn.pOutGetLastPresentCountFFXAPI(G.sc);
        double s = (double)(t.QuadPart - G.t0.QuadPart) / f.QuadPart;
        if (G.t0.QuadPart) LOG("[fg] %.1f drawn, %.1f shown per second; of the last 300 frames %u got one made in between (%u of them ours), %u resets, %d errors\n", 300 / s,
            (double)(n - G.shown) / s, G.made, G.ours, G.resets, G.errors);
        G.shown = n; G.t0 = t; G.made = G.resets = G.ours = 0;
    }
    return r;
}

static VkImageMemoryBarrier barrier(VkImage img, VkAccessFlags sa, VkAccessFlags da, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, sa, da, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                              {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    return b;
}

/* The library wants the in-between frame (inside fg_present, on our thread). */
ffxReturnCode_t fg_make_frame(ffxDispatchDescFrameGeneration *d, void *u) {
    (void)u;
    if (G.reset) d->reset = true;
    ffxReturnCode_t r = FFX_API_RETURN_OK;
    /* GT_INTERP: our own frame (copied in fg_frame) instead of AMD's. Without async workloads the library records this on the
     * game queue, where G.mid was filled, and runs it before the next frame's copy into G.mid. */
    if (!G.use_mid && G.was_mid) d->reset = true;          /* AMD's history is as old as our run of frames */
    G.was_mid = G.use_mid;
    if (G.use_mid) {
        VkImage img = (VkImage)d->outputs[0].resource;
        VkImageMemoryBarrier b = barrier(img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        pCmdPipelineBarrier(d->commandList, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkImageCopy rc = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {G.w, G.h, 1}};
        pCmdCopyImage(d->commandList, G.mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
        b = barrier(img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        pCmdPipelineBarrier(d->commandList, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        d->reset = false; G.ours++;
    } else r = L.Dispatch(&G.fg_ctx, &d->header);
    if (r != FFX_API_RETURN_OK) { if (G.errors++ < 5) LOG("[fg] making a frame failed (%u)\n", r); return r; }
    G.made++; G.resets += d->reset;
    if (G.test && !d->reset) {
        VkImage img = (VkImage)d->outputs[0].resource;
        VkImageMemoryBarrier b = barrier(img, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        pCmdPipelineBarrier(d->commandList, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy c = {(VkDeviceSize)G.w * G.h * 4, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {G.w, G.h, 1}};
        pCmdCopyImageToBuffer(d->commandList, img, VK_IMAGE_LAYOUT_GENERAL, G.b, 1, &c);
        G.got_gen = 1;
    }
    return r;
}

int fg_frame(VkCommandBuffer cb, const Shared *hud, const Shared *mv, const Shared *z, const Shared *mid, const VkpScene *s) {
    G.id++;
    G.use_mid = 0;
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    float ms = G.last.QuadPart ? (float)(1000.0 * (t.QuadPart - G.last.QuadPart) / f.QuadPart) : 16.7f;
    G.last = t;
    if (!s->ok || s->reset) G.scenes = 0;
    if (s->ok) G.scenes++;
    /* a few scene frames in a row before it starts: turning it on and off waits for the GPU */
    int on = s->ok && (G.on || G.scenes >= 4);
    G.reset = !G.on || s->reset;
    if (on && !G.on) drop_old_wakeups();
    G.on = on;
    if (!on) return configure(0);

    const VkImageLayout gen = VK_IMAGE_LAYOUT_GENERAL, dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, rd = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkImageMemoryBarrier b = barrier(G.hud, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, dst);
    pCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkImageCopy rc = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {G.w, G.h, 1}};
    pCmdCopyImage(cb, hud->img, gen, G.hud, dst, 1, &rc);
    b = barrier(G.hud, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, dst, rd);
    pCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    if (mid) {   /* GT_INTERP: keep our in-between frame for make_frame, which runs after this command buffer */
        const VkImageLayout src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b = barrier(G.mid, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        pCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        pCmdCopyImage(cb, mid->img, gen, G.mid, dst, 1, &rc);
        b = barrier(G.mid, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, dst, src);
        pCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        G.use_mid = 1;
    }

    if (!configure(1)) return 0;
    struct ffxDispatchDescFrameGenerationPrepareCameraInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO;
    for (int i = 0; i < 3; i++) { ci.cameraPosition[i] = s->eye[i]; ci.cameraRight[i] = s->R[i]; ci.cameraUp[i] = s->R[3 + i]; ci.cameraForward[i] = -s->R[6 + i]; }
    struct ffxDispatchDescFrameGenerationPrepare p;
    memset(&p, 0, sizeof p);
    p.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE; p.header.pNext = &ci.header;
    p.frameID = G.id; p.commandList = cb; p.renderSize.width = G.w; p.renderSize.height = G.h;
    static float sc = -9;
    if (sc == -9) sc = getenv("GT_FGMVS") ? (float)atof(getenv("GT_FGMVS")) : 1;       /* test */
    p.motionVectorScale.x = p.motionVectorScale.y = sc;                /* they are in pixels, from here to the last frame's place */
    p.frameTimeDelta = ms; p.cameraNear = s->znear; p.cameraFar = s->zfar; p.cameraFovAngleVertical = s->fov; p.viewSpaceToMetersFactor = 1;
    p.depth = res(z->img, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_STATE_COMMON);
    p.motionVectors = res(mv->img, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_STATE_COMMON);
    FX(L.Dispatch(&G.fg_ctx, &p.header));
    return 1;
}

/* ---------------- test ---------------- */
int fg_test_mid(void) { return G.test && (G.odd & 1); }

void fg_test_copy(VkCommandBuffer cb, VkImage img, VkImageLayout l, int mid) {
    if (!G.test) return;
    VkBufferImageCopy c = {(VkDeviceSize)G.w * G.h * (mid ? 0 : 8), 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {G.w, G.h, 1}};
    pCmdCopyImageToBuffer(cb, img, l, G.b, 1, &c);
}

static double diff(const uint8_t *a, const uint8_t *b) {
    uint64_t s = 0; size_t n = (size_t)G.w * G.h;
    for (size_t i = 0; i < n; i++, a += 4, b += 4) s += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2]);
    return 100.0 * (double)s / (765.0 * (double)n);
}
static void save(const char *what, const uint8_t *p) {
    char path[128];
    snprintf(path, sizeof path, "out/fgtest/p%05d_%s.bmp", G.pairs, what);
    CreateDirectoryA("out/fgtest", NULL);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    BITMAPFILEHEADER h = {0x4D42, (DWORD)(54 + G.w * G.h * 4), 0, 0, 54};
    BITMAPINFOHEADER i = {40, (LONG)G.w, -(LONG)G.h, 1, 32, 0, 0, 0, 0, 0, 0};
    fwrite(&h, 14, 1, f); fwrite(&i, 40, 1, f); fwrite(p, 4, (size_t)G.w * G.h, f);
    fclose(f);
}

void fg_test_done(int mid) {
    if (!G.test) return;
    G.odd++;
    vkd_queue_idle();
    if (mid) { G.got_mid = 1; return; }
    const uint8_t *m = G.p, *g = m + (size_t)G.w * G.h * 4, *c = g + (size_t)G.w * G.h * 4;
    if (G.got_mid && G.got_gen && G.have_prev) {
        double e = diff(m, G.prev);
        if (e > 1.5 && e < 6) {                                     /* only where something moves */
            double a = diff(m, g), b = diff(m, c);
            G.e[0] += a; G.e[1] += e; G.e[2] += b; G.n++;
            if (G.test > 1 && (G.n % G.test == 1 || a > G.worst)) {   /* every Nth pair and each new worst one */ save("a_before", G.prev); save("b_made", g); save("c_true", m); save("d_after", c); }
            if (a > G.worst) { G.worst = a; LOG("[fg] test: worst so far %.3f%% at pair %d, fg frame %llu (%s)\n", a, G.pairs, (unsigned long long)G.id, G.was_mid ? "ours" : "AMD's"); }
            if (G.n % 20 == 0) {
                LOG("[fg] test, %d moving pairs so far: difference to the true frame in between %.3f%% made by FSR (worst %.3f%%), %.3f%% frame before, %.3f%% frame after\n",
                    G.n, G.e[0] / G.n, G.worst, G.e[1] / G.n, G.e[2] / G.n);
            }
        }
        G.pairs++;
    }
    memcpy(G.prev, c, (size_t)G.w * G.h * 4);
    G.have_prev = 1; G.got_mid = G.got_gen = 0;
}
#endif
