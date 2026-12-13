#pragma once
/* FSR 3 frame generation for the Vulkan swap chain (vk_fg.c): AMD's library shows one made-up frame between every two real
 * ones. vk_present.c drives it. Windows only; amd_fidelityfx_vk.dll lies next to the exe. */
#include "vk_dev.h"
#include "vk_present.h"

/* AMD's library, shared with the upscaler (vk_up.c). NULL = not there. */
#include "ffx/ffx_api.h"
typedef struct {
    int state;                                /* 0 not tried, 1 library loaded, -1 not available */
    PfnFfxCreateContext Create; PfnFfxDestroyContext Destroy; PfnFfxConfigure Configure; PfnFfxQuery Query; PfnFfxDispatch Dispatch;
} FfxLib;
const FfxLib *ffx_lib(void);
int fg_available(void);                     /* the library and the queues are there */
/* AMD's swap chain in place of the normal one. 0 = failed, nothing is left behind. */
int fg_make(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc);
void fg_free(void);
VkResult fg_images(VkSwapchainKHR sc, uint32_t *n, VkImage *img);
VkResult fg_acquire(VkSwapchainKHR sc, uint64_t timeout, VkSemaphore s, uint32_t *im);
VkResult fg_present(const VkPresentInfoKHR *pi);
/* Once per shown frame, while its command buffer is being recorded: hud-less picture, vectors and depth (shared textures,
 * already taken over from D3D11). sc->ok = 0: no scene, this frame is shown alone. */
int fg_frame(VkCommandBuffer cb, const Shared *hud, const Shared *mv, const Shared *z, const Shared *mid, const VkpScene *sc);   /* mid: our own in-between frame (GT_INTERP), or NULL */

/* GT_FGTEST=N: every second frame is held back and compared with the frame the library makes in its place. */
int fg_test_mid(void);                                                   /* this frame is one of those */
void fg_test_copy(VkCommandBuffer cb, VkImage img, VkImageLayout l, int mid);
void fg_test_done(int mid);                                              /* after the submit / the present */
