/* The final picture through a Vulkan swap chain, D3D11 still draws everything.
 *
 * D3D11 draws the frame into a shared texture (vkp_backbuffer) instead of a DXGI back buffer. vkp_present: D3D11 signals the
 * shared fence, Vulkan copies the texture into a swap chain image and presents it, D3D11 waits for the copy on the GPU
 * before it draws the next frame into the same texture. Any error returns 0 and the caller goes back to DXGI.
 * Present mode: MAILBOX (no tearing, no waiting, as the DXGI flip model without a sync interval), else IMMEDIATE, else FIFO.
 * GT_VKCHECK=N: every N frames read the swap chain image back and compare it with the D3D11 picture, byte by byte.
 * GT_VKMODE=fifo / immediate / mailbox forces a mode (if the GPU has it). */
#ifdef _WIN32
#include "vk_dev.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "vk_present.h"
#include "vk_fg.h"
#include "vk_up.h"

#define SLOTS 3
#define MAX_IMG 8
typedef struct {
    VkCommandBuffer cb; VkFence fence; int busy;
    VkSemaphore acquired;
    VkBuffer chk; VkDeviceMemory chk_m; uint8_t *chk_p; VkDeviceSize chk_size; int chk_on; uint32_t chk_w, chk_h, chk_frame;
} PSlot;
static struct {
    int open;
    HWND wnd; VkSurfaceKHR surf; VkSwapchainKHR sc; VkExtent2D ext; VkPresentModeKHR mode;
    uint32_t nimg; VkImage img[MAX_IMG]; VkSemaphore done[MAX_IMG];
    VkCommandPool pool; PSlot s[SLOTS]; int cur;
    Shared bb; UINT w, h;
    uint32_t frame; int check, stale;
    uint32_t checked, bad;
    int sl;                                      /* GT_FG=4: NVIDIA's DLSS frame generation makes the frames (sl_up.cpp), in the normal swap chain's present */
    int fg; Shared fgt[4]; VkpScene scene;       /* frame generation: hud-less picture, motion vectors, depth; [3] our own in-between frame (GT_INTERP) */
    int ip, ip_ready;                            /* GT_INTERP=1: the in-between frames are ours (gpu_d3d11.c ip_*), ip_ready: one is waiting in fgt[3] */
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR caps; PFN_vkGetPhysicalDeviceSurfaceFormatsKHR formats;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR modes; PFN_vkGetPhysicalDeviceSurfaceSupportKHR support;
    PFN_vkDestroySurfaceKHR destroy_surface; PFN_vkCreateWin32SurfaceKHR create_surface;
} P;

static int fail(const char *what, long code) {
    LOG("[vkp] %s failed (%ld)\n", what, code);
    return 0;
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) return fail(#call, r_); } while (0)

static void check_result(PSlot *s) {
    if (!s->chk_on) return;
    s->chk_on = 0;
    const uint8_t *a = s->chk_p, *b = a + s->chk_size / 2;
    uint32_t n = s->chk_w * s->chk_h, diff = 0, lit = 0, sum = 0;
    for (uint32_t i = 0; i < n; i++, a += 4, b += 4) { diff += a[0] != b[0] || a[1] != b[1] || a[2] != b[2]; lit += (b[0] | b[1] | b[2]) > 8; sum = sum * 31 + b[1]; }
    P.checked++; P.bad += diff != 0;
    LOG("[vkp] check f%u: %ux%u, %u of %u pixels differ from the D3D11 picture, %.1f%% not black, sum %08X (%u checks, %u bad)\n", s->chk_frame, s->chk_w, s->chk_h,
        diff, n, 100.0 * lit / n, sum, P.checked, P.bad);
}

static int slot_wait(PSlot *s) {
    if (!s->busy) return 1;
    VkResult r = pWaitForFences(g_vkd.vk, 1, &s->fence, VK_TRUE, 2000000000ull);
    if (r != VK_SUCCESS) return fail("waiting for the GPU", r);
    s->busy = 0;
    check_result(s);
    return 1;
}
static int all_done(void) {
    int ok = 1;
    for (int i = 0; i < SLOTS; i++) ok &= slot_wait(&P.s[i]);
    return ok;
}

static void chain_free(void) {
    vkd_queue_idle();        /* also done with the presents, whose semaphores are about to go */
    for (uint32_t i = 0; i < P.nimg; i++) if (P.done[i]) pDestroySemaphore(g_vkd.vk, P.done[i], NULL);
    memset(P.done, 0, sizeof P.done);
    if (P.fg && !P.sl) { if (P.sc) fg_free(); }
    else if (P.sc) pDestroySwapchainKHR(g_vkd.vk, P.sc, NULL);
    P.sc = VK_NULL_HANDLE; P.nimg = 0;
}

/* 1 = there is a swap chain, 2 = the window has no area now (minimized), 0 = error */
static int chain_make(void) {
    if (!all_done()) return 0;
    chain_free();
    VkSurfaceCapabilitiesKHR c;
    VK(P.caps(g_vkd.pd, P.surf, &c));
    VkExtent2D e = c.currentExtent;
    if (e.width == ~0u) { e.width = P.w; e.height = P.h; }
    if (!e.width || !e.height) { P.stale = 1; return 2; }
    VkSurfaceFormatKHR f[64]; uint32_t nf = 64, nm = 16, k;
    VkResult r = P.formats(g_vkd.pd, P.surf, &nf, f);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return fail("surface formats", r);
    for (k = 0; k < nf && !(f[k].format == VK_FORMAT_B8G8R8A8_UNORM && f[k].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR); k++) {}
    if (k == nf) return fail("a BGRA8 surface", 0);
    VkPresentModeKHR m[16];
    r = P.modes(g_vkd.pd, P.surf, &nm, m);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return fail("present modes", r);
    VkPresentModeKHR want[4] = { VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_KHR };
    const char *o = getenv("GT_VKMODE");
    if (o && *o) want[0] = *o == 'f' ? VK_PRESENT_MODE_FIFO_KHR : *o == 'i' ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
    P.mode = VK_PRESENT_MODE_FIFO_KHR;
    for (int i = 3; i >= 0; i--) for (k = 0; k < nm; k++) if (m[k] == want[i]) P.mode = want[i];
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = P.surf; ci.minImageCount = c.minImageCount < 3 ? 3 : c.minImageCount;
    if (c.maxImageCount && ci.minImageCount > c.maxImageCount) ci.minImageCount = c.maxImageCount;
    ci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM; ci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR; ci.imageExtent = e;
    ci.imageArrayLayers = 1; ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!(c.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return fail("copying into the swap chain", 0);
    if (P.check) { if (c.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT; else P.check = 0; }
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.preTransform = c.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; ci.presentMode = P.mode; ci.clipped = VK_TRUE;
    if (P.fg && !P.sl && !fg_make(&ci, &P.sc)) { P.fg = 0; LOG("[vkp] no frame generation here\n"); }
    int amd = P.fg && !P.sl;
    if (!amd) VK(pCreateSwapchainKHR(g_vkd.vk, &ci, NULL, &P.sc));
    uint32_t n = 0;
    VK(amd ? fg_images(P.sc, &n, NULL) : pGetSwapchainImagesKHR(g_vkd.vk, P.sc, &n, NULL));
    if (n > MAX_IMG) return fail("swap chain image count", (long)n);
    VK(amd ? fg_images(P.sc, &n, P.img) : pGetSwapchainImagesKHR(g_vkd.vk, P.sc, &n, P.img));
    P.nimg = n;
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < n; i++) VK(pCreateSemaphore(g_vkd.vk, &si, NULL, &P.done[i]));
    P.ext = e; P.stale = 0;
    LOG("[vkp] swap chain %ux%u, %u images, %s\n", e.width, e.height, n, P.mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" :
        P.mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo");
    return 1;
}

static int bb_make(UINT w, UINT h) {
    if (!all_done()) return 0;
    vkd_shared_free(&P.bb);
    P.w = w; P.h = h;
    for (int i = 0; i < 4; i++) vkd_shared_free(&P.fgt[i]);
    memset(&P.scene, 0, sizeof P.scene);
    if (P.fg) {
        static const DXGI_FORMAT df[3] = { DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT };
        static const VkFormat vf[3] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R32_SFLOAT };
        for (int i = 0; i < 3; i++)
            if (!vkd_shared_make(&P.fgt[i], (int)w, (int)h, df[i], D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, vf[i],
                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
        if (P.ip && !vkd_shared_make(&P.fgt[3], (int)w, (int)h, df[0], D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, vf[0],
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return 0;
    }
    return vkd_shared_make(&P.bb, (int)w, (int)h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                           VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

static int open_impl(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND wnd, UINT w, UINT h) {
    if (!vkd_available(dev, ctx)) return 0;
#define I(m, n) P.m = (PFN_vk##n)g_vkd.gipa(g_vkd.inst, "vk" #n); if (!P.m) return fail("vk" #n, 0)
    I(caps, GetPhysicalDeviceSurfaceCapabilitiesKHR); I(formats, GetPhysicalDeviceSurfaceFormatsKHR);
    I(modes, GetPhysicalDeviceSurfacePresentModesKHR); I(support, GetPhysicalDeviceSurfaceSupportKHR);
    I(destroy_surface, DestroySurfaceKHR); I(create_surface, CreateWin32SurfaceKHR);
#undef I
    void *slf;
    if ((slf = up_sl_vk_proc(g_vkd.inst, NULL, "vkCreateWin32SurfaceKHR"))) P.create_surface = (PFN_vkCreateWin32SurfaceKHR)slf;
    if ((slf = up_sl_vk_proc(g_vkd.inst, NULL, "vkDestroySurfaceKHR"))) P.destroy_surface = (PFN_vkDestroySurfaceKHR)slf;
    P.wnd = wnd;
    P.check = getenv("GT_VKCHECK") ? atoi(getenv("GT_VKCHECK")) : 0;
    VkWin32SurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    si.hinstance = GetModuleHandleW(NULL); si.hwnd = wnd;
    VK(P.create_surface(g_vkd.inst, &si, NULL, &P.surf));
    VkBool32 ok = VK_FALSE;
    VK(P.support(g_vkd.pd, g_vkd.qf, P.surf, &ok));
    if (!ok) return fail("presenting on this window", 0);
    VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vkd.qf};
    VK(pCreateCommandPool(g_vkd.vk, &pc, NULL, &P.pool));
    for (int i = 0; i < SLOTS; i++) {
        VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, P.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSemaphoreCreateInfo sc = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VK(pAllocateCommandBuffers(g_vkd.vk, &ca, &P.s[i].cb));
        VK(pCreateFence(g_vkd.vk, &fc, NULL, &P.s[i].fence));
        VK(pCreateSemaphore(g_vkd.vk, &sc, NULL, &P.s[i].acquired));
    }
    const char *e = getenv("GT_FG");
    P.fg = e && (*e == '1' || *e == '2') && fg_available();
    if (e && *e == '4') {        /* NVIDIA DLSS frame generation; where it cannot run (the card, or the game was started with another setting), AMD's */
        P.sl = up_sl_fg();
        P.fg = P.sl || fg_available();
        if (!P.sl) LOG("[vkp] DLSS frame generation is not running (it starts with the game, on an RTX 40 or newer card): AMD FSR 3 makes the frames\n");
    }
    P.ip = P.fg && e && *e == '2';    /* GT_FG=2: our own in-between frames (gpu_d3d11.c ip_on_flip), shown by the frame generation swap chain */
    e = getenv("GT_INTERP");     /* the same, for tests */
    if (e && *e == '1' && fg_available()) P.fg = P.ip = 1;
    return bb_make(w, h) && chain_make();
}

int vkp_open(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND wnd, UINT w, UINT h) {
    if (P.open) return 1;
    memset(&P, 0, sizeof P);
    if (!w) w = 1;
    if (!h) h = 1;
    if (!open_impl(dev, ctx, wnd, w, h)) { vkp_close(); return 0; }
    P.open = 1;
    LOG("[vkp] showing the picture through Vulkan\n");
    return 1;
}

void vkp_close(void) {
    if (g_vkd.state > 0) {
        all_done();
        chain_free();
        for (int i = 0; i < SLOTS; i++) {
            PSlot *s = &P.s[i];
            if (s->fence) pDestroyFence(g_vkd.vk, s->fence, NULL);
            if (s->acquired) pDestroySemaphore(g_vkd.vk, s->acquired, NULL);
            if (s->chk) pDestroyBuffer(g_vkd.vk, s->chk, NULL);
            if (s->chk_m) pFreeMemory(g_vkd.vk, s->chk_m, NULL);
        }
        if (P.pool) pDestroyCommandPool(g_vkd.vk, P.pool, NULL);
        vkd_shared_free(&P.bb);
        for (int i = 0; i < 4; i++) vkd_shared_free(&P.fgt[i]);
        if (P.surf) P.destroy_surface(g_vkd.inst, P.surf, NULL);
    }
    memset(&P, 0, sizeof P);
}

int vkp_resize(UINT w, UINT h) {
    if (!P.open || !bb_make(w, h)) return 0;
    P.stale = 1;
    return 1;
}

ID3D11Texture2D *vkp_backbuffer(void) { return P.open ? P.bb.tex : NULL; }
int vkp_fg_targets(ID3D11Texture2D *t[3]) {
    if (!P.open || !P.fg) return 0;
    for (int i = 0; i < 3; i++) t[i] = P.fgt[i].tex;
    return 1;
}
void vkp_fg_scene(const VkpScene *s) { P.scene = *s; }
int vkp_fg_mid(void) { return P.open && P.fg && !P.sl && fg_test_mid(); }
ID3D11Texture2D *vkp_ip_target(void) { return P.open && P.ip ? P.fgt[3].tex : NULL; }
void vkp_ip_ready(void) { P.ip_ready = 1; }

static VkImageMemoryBarrier barrier(VkImage img, VkAccessFlags sa, VkAccessFlags da, VkImageLayout from, VkImageLayout to, uint32_t sq, uint32_t dq) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, sa, da, from, to, sq, dq, img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    return b;
}

static int check_buffer(PSlot *s, VkDeviceSize need) {
    if (s->chk_size >= need) return 1;
    if (s->chk) pDestroyBuffer(g_vkd.vk, s->chk, NULL);
    if (s->chk_m) pFreeMemory(g_vkd.vk, s->chk_m, NULL);
    s->chk = VK_NULL_HANDLE; s->chk_m = VK_NULL_HANDLE; s->chk_size = 0;
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = need; ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK(pCreateBuffer(g_vkd.vk, &ci, NULL, &s->chk));
    VkMemoryRequirements mr;
    pGetBufferMemoryRequirements(g_vkd.vk, s->chk, &mr);
    const VkMemoryPropertyFlags hc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int t = vkd_mem_type(mr.memoryTypeBits, hc | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0) t = vkd_mem_type(mr.memoryTypeBits, hc);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)t};
    VK(pAllocateMemory(g_vkd.vk, &ai, NULL, &s->chk_m));
    VK(pBindBufferMemory(g_vkd.vk, s->chk, s->chk_m, 0));
    VK(pMapMemory(g_vkd.vk, s->chk_m, 0, VK_WHOLE_SIZE, 0, (void **)&s->chk_p));
    s->chk_size = need;
    return 1;
}

/* test only: the frame is copied for the comparison and not shown */
static int hold_back(PSlot *s) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(pResetCommandBuffer(s->cb, 0));
    VK(pBeginCommandBuffer(s->cb, &bi));
    const VkImageLayout gen = VK_IMAGE_LAYOUT_GENERAL;
    VkImageMemoryBarrier b = barrier(P.bb.img, 0, VK_ACCESS_TRANSFER_READ_BIT, gen, gen, VK_QUEUE_FAMILY_EXTERNAL, g_vkd.qf);
    pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    fg_test_copy(s->cb, P.bb.img, gen, 1);
    b = barrier(P.bb.img, 0, 0, gen, gen, g_vkd.qf, VK_QUEUE_FAMILY_EXTERNAL);
    pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VK(pEndCommandBuffer(s->cb));
    uint64_t go = ++g_vkd.value, done = ++g_vkd.value;
    if (FAILED(g_vkd.ctx4->lpVtbl->Signal(g_vkd.ctx4, g_vkd.fence, go))) return fail("D3D11 fence signal", 0);
    ID3D11DeviceContext_Flush(g_vkd.ctx);
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1, &go, 1, &done};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 1, &g_vkd.sem, &st, 1, &s->cb, 1, &g_vkd.sem};
    VK(vkd_submit(1, &si, VK_NULL_HANDLE));
    g_vkd.ctx4->lpVtbl->Wait(g_vkd.ctx4, g_vkd.fence, done);
    fg_test_done(1);
    return 1;
}

int vkp_present(void) {
    if (!P.open) return 0;
    VkpScene scene = P.scene;
    P.scene.ok = 0;
    int ip_ready = P.ip_ready;                   /* for this frame only, shown or not */
    P.ip_ready = 0;
    P.frame++;
    PSlot *s = &P.s[P.cur];
    if (!slot_wait(s)) return 0;
    if (P.sc && !P.stale && vkp_fg_mid()) return hold_back(s);
    uint32_t im = 0;
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    for (int tries = 0; tries < 2 && r == VK_ERROR_OUT_OF_DATE_KHR; tries++) {
        if (P.stale || !P.sc || tries) {
            int k = chain_make();
            if (k != 1) return k;                        /* minimized: nothing to show, try again next frame */
        }
        r = P.fg && !P.sl ? fg_acquire(P.sc, 1000000000ull, s->acquired, &im)
                 : pAcquireNextImageKHR(g_vkd.vk, P.sc, 1000000000ull, s->acquired, VK_NULL_HANDLE, &im);
    }
    if (r == VK_TIMEOUT || r == VK_NOT_READY || r == VK_ERROR_OUT_OF_DATE_KHR) { P.stale = r == VK_ERROR_OUT_OF_DATE_KHR; return 1; }   /* this frame is not shown */
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return fail("vkAcquireNextImageKHR", r);
    if (r == VK_SUBOPTIMAL_KHR) P.stale = 1;

    uint32_t cw = P.w < P.ext.width ? P.w : P.ext.width, ch = P.h < P.ext.height ? P.h : P.ext.height;
    int chk = P.check > 0 && P.frame % P.check == 0 && check_buffer(s, (VkDeviceSize)cw * ch * 8);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(pResetCommandBuffer(s->cb, 0));
    VK(pBeginCommandBuffer(s->cb, &bi));
    const uint32_t ign = VK_QUEUE_FAMILY_IGNORED, ex = VK_QUEUE_FAMILY_EXTERNAL;
    const VkImageLayout gen = VK_IMAGE_LAYOUT_GENERAL, dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkImageMemoryBarrier b[2] = {
        barrier(P.bb.img, 0, VK_ACCESS_TRANSFER_READ_BIT, gen, gen, ex, g_vkd.qf),
        barrier(P.img[im], 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, dst, ign, ign) };
    pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, b);
    VkImageCopy rc = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {cw, ch, 1}};
    pCmdCopyImage(s->cb, P.bb.img, gen, P.img[im], dst, 1, &rc);
    VkImageLayout last = dst; VkAccessFlags la = VK_ACCESS_TRANSFER_WRITE_BIT;
    if (chk) {
        const VkImageLayout src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkImageMemoryBarrier q = barrier(P.img[im], la, VK_ACCESS_TRANSFER_READ_BIT, dst, src, ign, ign);
        pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &q);
        VkBufferImageCopy bc = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {cw, ch, 1}};
        pCmdCopyImageToBuffer(s->cb, P.img[im], src, s->chk, 1, &bc);
        bc.bufferOffset = s->chk_size / 2;
        pCmdCopyImageToBuffer(s->cb, P.bb.img, gen, s->chk, 1, &bc);
        VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
        s->chk_on = 1; s->chk_w = cw; s->chk_h = ch; s->chk_frame = P.frame;
        last = src; la = 0;
    }
    if (P.fg) {
        VkImageMemoryBarrier t[4]; int nt = P.ip ? 4 : 3;
        for (int i = 0; i < nt; i++) t[i] = barrier(P.fgt[i].img, 0, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, gen, gen, ex, g_vkd.qf);
        pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, (uint32_t)nt, t);
        if (P.w != P.ext.width || P.h != P.ext.height) scene.ok = 0;       /* the window is being resized */
        else fg_test_copy(s->cb, P.bb.img, gen, 0);
        if (P.sl) {
            void *img[3] = { (void *)P.fgt[0].img, (void *)P.fgt[1].img, (void *)P.fgt[2].img };
            void *view[3] = { (void *)P.fgt[0].view, (void *)P.fgt[1].view, (void *)P.fgt[2].view };
            if (!up_sl_fg_frame((void *)s->cb, img, view, scene.R, scene.eye, scene.znear, scene.zfar, scene.fov, scene.ok, scene.reset,
                                P.ext.width, P.ext.height, P.nimg)) return 0;
        } else
        if (!fg_frame(s->cb, &P.fgt[0], &P.fgt[1], &P.fgt[2], P.ip && ip_ready ? &P.fgt[3] : NULL, &scene)) return 0;
        for (int i = 0; i < nt; i++) t[i] = barrier(P.fgt[i].img, 0, 0, gen, gen, g_vkd.qf, ex);
        pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, (uint32_t)nt, t);
    }
    b[0] = barrier(P.bb.img, 0, 0, gen, gen, g_vkd.qf, ex);
    /* AMD's swap chain hands out plain images and wants them readable by shaders */
    int amd = P.fg && !P.sl;
    b[1] = barrier(P.img[im], la, amd ? VK_ACCESS_SHADER_READ_BIT : 0, last, amd ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, ign, ign);
    pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, b);
    VK(pEndCommandBuffer(s->cb));

    uint64_t go = ++g_vkd.value, done = ++g_vkd.value;
    if (FAILED(g_vkd.ctx4->lpVtbl->Signal(g_vkd.ctx4, g_vkd.fence, go))) return fail("D3D11 fence signal", 0);
    ID3D11DeviceContext_Flush(g_vkd.ctx);
    uint64_t wv[2] = {go, 0}, sv[2] = {done, 0};
    VkSemaphore ws[2] = {g_vkd.sem, s->acquired}, ss[2] = {g_vkd.sem, P.done[im]};
    VkPipelineStageFlags st[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 2, wv, 2, sv};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 2, ws, st, 1, &s->cb, 2, ss};
    pResetFences(g_vkd.vk, 1, &s->fence);
    r = vkd_submit(1, &si, s->fence);
    if (r != VK_SUCCESS) return fail("vkQueueSubmit", r);      /* D3D11 does not wait: nothing would signal */
    s->busy = 1;
    if (FAILED(g_vkd.ctx4->lpVtbl->Wait(g_vkd.ctx4, g_vkd.fence, done))) return fail("D3D11 fence wait", 0);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &P.done[im], 1, &P.sc, &im, NULL};
    r = amd ? fg_present(&pi) : vkd_present(&pi);
    if (amd) fg_test_done(0);
    P.cur = (P.cur + 1) % SLOTS;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) P.stale = 1;
    else if (r != VK_SUCCESS) return fail("vkQueuePresentKHR", r);
    return 1;
}
#endif
