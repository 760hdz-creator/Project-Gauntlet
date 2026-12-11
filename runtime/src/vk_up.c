/* FSR 3 temporal upscaling (AMD FidelityFX SDK 1.1.4): see vk_up.h. The renderer draws the 3D scene small and shifted by a
 * part of a pixel, a little different every frame. Colour, motion vectors and depth go over in shared textures, the
 * library's compute passes run on the main Vulkan queue between two steps of the shared fence, and D3D11 goes on with the result.
 * GT_UPVIEW=1: AMD's debug view. GT_UPLOG=1: GPU time. */
#ifdef _WIN32
#include "vk_fg.h"
#include "vk_up.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ffx/ffx_upscale.h"
#include "ffx/ffx_api_vk.h"
#include "rt.h"

#define SLOTS 3
typedef struct { VkCommandBuffer cb; VkFence fence; VkQueryPool q; int busy; } Slot;
static struct {
    int state, w, h, ow, oh, cur, log, view, phases, fresh; uint32_t n; double ms;
    ffxContext ctx; Shared t[UP_N]; Slot s[SLOTS]; VkCommandPool pool;
} U;

static int fail(const char *what, long code) {
    LOG("[up] %s failed (%ld)\n", what, code);
    U.state = -1;
    return 0;
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) return fail(#call, r_); } while (0)

static void message(uint32_t type, const wchar_t *m) {
    static volatile LONG n;
    if (InterlockedIncrement(&n) <= 40) LOG("[up] library %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", m);
}

static int init(void) {
    U.log = getenv("GT_UPLOG") && *getenv("GT_UPLOG") == '1';
    U.view = getenv("GT_UPVIEW") && *getenv("GT_UPVIEW") == '1';
    VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vkd.qf};
    VK(pCreateCommandPool(g_vkd.vk, &pc, NULL, &U.pool));
    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &U.s[i];
        VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, U.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK(pAllocateCommandBuffers(g_vkd.vk, &ca, &s->cb));
        VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(pCreateFence(g_vkd.vk, &fc, NULL, &s->fence));
        VkQueryPoolCreateInfo qc = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2};
        VK(pCreateQueryPool(g_vkd.vk, &qc, NULL, &s->q));
    }
    U.state = 1;
    return 1;
}

int up_vk_available(ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    if (!U.state) {
        U.state = -1;
        if (vkd_available(dev, ctx)) { if (ffx_lib()) init(); else fail("AMD's library", 0); }
    }
    return U.state > 0;
}

static int slot_ready(Slot *s) {
    if (!s->busy) return 1;
    VkResult r = pWaitForFences(g_vkd.vk, 1, &s->fence, VK_TRUE, 1000000000ull);
    if (r != VK_SUCCESS) return fail("waiting for the GPU", r);
    s->busy = 0;
    uint64_t t[2];
    if (U.log && pGetQueryPoolResults(g_vkd.vk, s->q, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        U.ms += (double)(t[1] - t[0]) * g_vkd.ts_ns / 1e6;
        if (++U.n % 300 == 0) { LOG("[up] %.2f ms GPU a frame, %dx%d to %dx%d\n", U.ms / 300, U.w, U.h, U.ow, U.oh); U.ms = 0; }
    }
    return 1;
}

int up_vk_size(int w, int h, int ow, int oh, ID3D11Texture2D *t[UP_N]) {
    if (U.state <= 0) return 0;
    if (U.w != w || U.h != h || U.ow != ow || U.oh != oh) {
        const FfxLib *L = ffx_lib();
        for (int i = 0; i < SLOTS; i++) if (!slot_ready(&U.s[i])) return 0;
        vkd_queue_idle();
        if (U.ctx) { L->Destroy(&U.ctx, NULL); U.ctx = NULL; }
        for (int i = 0; i < UP_N; i++) vkd_shared_free(&U.t[i]);
        U.w = U.h = 0;
        static const struct { DXGI_FORMAT d; VkFormat v; } f[UP_N] = {
            {DXGI_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}, {DXGI_FORMAT_R16G16_FLOAT, VK_FORMAT_R16G16_SFLOAT},
            {DXGI_FORMAT_R32_FLOAT, VK_FORMAT_R32_SFLOAT}, {DXGI_FORMAT_R8_UNORM, VK_FORMAT_R8_UNORM}, {DXGI_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}};
        for (int i = 0; i < UP_N; i++) {
            int o = i == UP_OUT;
            if (!vkd_shared_make(&U.t[i], o ? ow : w, o ? oh : h, f[i].d, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, f[i].v,
                                 VK_IMAGE_USAGE_SAMPLED_BIT | (o ? VK_IMAGE_USAGE_STORAGE_BIT : 0))) return fail("shared textures", i);
        }
        const char *e = getenv("GT_RTDEBUG");
        struct ffxCreateBackendVKDesc b;
        memset(&b, 0, sizeof b);
        b.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        b.vkDevice = g_vkd.vk; b.vkPhysicalDevice = g_vkd.pd; b.vkDeviceProcAddr = g_vkd.gdpa;
        struct ffxCreateContextDescUpscale c;
        memset(&c, 0, sizeof c);
        c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE; c.header.pNext = &b.header;
        c.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE | (e && *e == '1' ? FFX_UPSCALE_ENABLE_DEBUG_CHECKING : 0);
        c.maxRenderSize.width = w; c.maxRenderSize.height = h; c.maxUpscaleSize.width = ow; c.maxUpscaleSize.height = oh;
        c.fpMessage = message;
        ffxReturnCode_t r = L->Create(&U.ctx, &c.header, NULL);
        if (r != FFX_API_RETURN_OK) { U.ctx = NULL; return fail("ffxCreateContext", (long)r); }
        int32_t n = 0;
        struct ffxQueryDescUpscaleGetJitterPhaseCount q;
        memset(&q, 0, sizeof q);
        q.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT; q.renderWidth = w; q.displayWidth = ow; q.pOutPhaseCount = &n;
        if (L->Query(&U.ctx, &q.header) != FFX_API_RETURN_OK || n < 1) n = 8;
        U.phases = n; U.w = w; U.h = h; U.ow = ow; U.oh = oh; U.fresh = 1;
        LOG("[up] FSR 3 upscaling ready, %dx%d to %dx%d, %d shifts\n", w, h, ow, oh, n);
    }
    for (int i = 0; i < UP_N; i++) t[i] = U.t[i].tex;
    return 1;
}

static float halton(uint32_t i, uint32_t base) {
    float f = 1, r = 0;
    for (; i; i /= base) { f /= base; r += f * (i % base); }
    return r;
}
void up_vk_jitter(uint32_t i, float *x, float *y) {       /* the sequence AMD's library uses itself */
    i = i % (U.phases ? U.phases : 8) + 1;
    *x = halton(i, 2) - 0.5f; *y = halton(i, 3) - 0.5f;
}

static struct FfxApiResource res(int i, uint32_t fmt) {
    struct FfxApiResource r;
    int o = i == UP_OUT;
    memset(&r, 0, sizeof r);
    r.resource = (void *)U.t[i].img; r.state = o ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMMON;
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D; r.description.format = fmt;
    r.description.width = o ? U.ow : U.w; r.description.height = o ? U.oh : U.h; r.description.depth = 1; r.description.mipCount = 1;
    r.description.usage = o ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
    return r;
}

/* All textures over to Vulkan (take = 1) or back to D3D11. */
static void hand_over(VkCommandBuffer cb, int take) {
    VkImageMemoryBarrier m[UP_N];
    memset(m, 0, sizeof m);
    for (int i = 0; i < UP_N; i++) {
        int undef = take && U.fresh && i == UP_OUT;
        m[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        m[i].oldLayout = undef ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL; m[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        m[i].srcQueueFamilyIndex = undef ? VK_QUEUE_FAMILY_IGNORED : take ? VK_QUEUE_FAMILY_EXTERNAL : g_vkd.qf;
        m[i].dstQueueFamilyIndex = undef ? VK_QUEUE_FAMILY_IGNORED : take ? g_vkd.qf : VK_QUEUE_FAMILY_EXTERNAL;
        m[i].image = U.t[i].img;
        m[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; m[i].subresourceRange.levelCount = m[i].subresourceRange.layerCount = 1;
        VkAccessFlags a = i == UP_OUT ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
        if (take) m[i].dstAccessMask = a; else m[i].srcAccessMask = a;
    }
    pCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, UP_N, m);
}

int up_vk_run(const UpFrame *f) {
    if (U.state <= 0 || !U.ctx) return 0;
    Slot *s = &U.s[U.cur];
    if (!slot_ready(s)) return 0;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(pResetCommandBuffer(s->cb, 0));
    VK(pBeginCommandBuffer(s->cb, &bi));
    pCmdResetQueryPool(s->cb, s->q, 0, 2);
    hand_over(s->cb, 1);
    pCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s->q, 0);
    struct ffxDispatchDescUpscale d;
    memset(&d, 0, sizeof d);
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = s->cb;
    d.color = res(UP_COLOR, FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM);
    d.depth = res(UP_Z, FFX_API_SURFACE_FORMAT_R32_FLOAT);
    d.motionVectors = res(UP_MV, FFX_API_SURFACE_FORMAT_R16G16_FLOAT);
    d.reactive = res(UP_REACT, FFX_API_SURFACE_FORMAT_R8_UNORM);
    d.output = res(UP_OUT, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM);
    static float js = 0;                                              /* test: GT_UPJIT=-1 turns the sign round, 0.001 = none */
    if (js == 0) { js = getenv("GT_UPJIT") ? (float)atof(getenv("GT_UPJIT")) : 1; if (js == 0) js = 1; }
    d.jitterOffset.x = f->jx * js; d.jitterOffset.y = f->jy * js;
    d.motionVectorScale.x = d.motionVectorScale.y = 1;
    d.renderSize.width = U.w; d.renderSize.height = U.h; d.upscaleSize.width = U.ow; d.upscaleSize.height = U.oh;
    d.frameTimeDelta = f->ms; d.preExposure = 1; d.reset = f->reset != 0;
    d.cameraNear = f->znear; d.cameraFar = f->zfar; d.cameraFovAngleVertical = f->fov; d.viewSpaceToMetersFactor = 1;
    d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB | (U.view ? FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW : 0);
    ffxReturnCode_t r = ffx_lib()->Dispatch(&U.ctx, &d.header);
    pCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s->q, 1);
    hand_over(s->cb, 0);
    VK(pEndCommandBuffer(s->cb));
    if (r != FFX_API_RETURN_OK) return fail("upscaling", (long)r);

    /* D3D11 (small picture) -> Vulkan -> D3D11 (full picture), all on the GPU's timeline */
    uint64_t go = ++g_vkd.value, done = ++g_vkd.value;
    HRESULT h = g_vkd.ctx4->lpVtbl->Signal(g_vkd.ctx4, g_vkd.fence, go);
    if (FAILED(h)) return fail("D3D11 fence signal", h);
    ID3D11DeviceContext_Flush(g_vkd.ctx);
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1, &go, 1, &done};
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 1, &g_vkd.sem, &ws, 1, &s->cb, 1, &g_vkd.sem};
    pResetFences(g_vkd.vk, 1, &s->fence);
    VkResult q = vkd_submit(1, &si, s->fence);
    if (q != VK_SUCCESS) return fail("vkQueueSubmit", q);             /* D3D11 does not wait: nothing would signal */
    s->busy = 1; U.fresh = 0;
    h = g_vkd.ctx4->lpVtbl->Wait(g_vkd.ctx4, g_vkd.fence, done);
    if (FAILED(h)) return fail("D3D11 fence wait", h);
    U.cur = (U.cur + 1) % SLOTS;
    return 1;
}
#endif
