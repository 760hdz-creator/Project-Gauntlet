#pragma once
/* The Vulkan device beside the D3D11 renderer (vk_dev.c): same GPU, shared textures, one shared fence. Used by the ray
 * tracing (rt_vk.c) and by the Vulkan swap chain (vk_present.c). Windows only. */
#ifdef _WIN32
#define COBJMACROS
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <stdint.h>
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_win32.h"

#define VKF_BASE(X) \
    X(GetDeviceQueue) X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(ResetCommandBuffer) X(QueueSubmit) X(QueueWaitIdle) X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) \
    X(GetBufferDeviceAddress) X(CreateImage) X(GetImageMemoryRequirements) X(DestroyImage) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) \
    X(GetMemoryWin32HandlePropertiesKHR) X(CreateSemaphore) X(DestroySemaphore) X(ImportSemaphoreWin32HandleKHR) X(CreateShaderModule) \
    X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateComputePipelines) X(CreateDescriptorPool) \
    X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdDispatch) \
    X(CmdPipelineBarrier) X(CmdCopyImage) X(CmdCopyImageToBuffer) X(CreateQueryPool) X(CmdResetQueryPool) X(CmdWriteTimestamp) \
    X(GetQueryPoolResults) X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(QueuePresentKHR)
#define VKF_RT(X) \
    X(CreateAccelerationStructureKHR) X(DestroyAccelerationStructureKHR) X(GetAccelerationStructureBuildSizesKHR) \
    X(CmdBuildAccelerationStructuresKHR) X(GetAccelerationStructureDeviceAddressKHR)
#define X(n) extern PFN_vk##n p##n;
VKF_BASE(X)
VKF_RT(X)
#undef X

typedef struct { VkQueue q; uint32_t family; } VkdQueue;
typedef struct {
    int state;                     /* 0 not tried, 1 ready, -1 not available */
    int rt;                        /* ray queries work on this GPU */
    int ffx;                       /* what AMD's FSR 3 library calls is turned on */
    int fg;                        /* four separate queues: the FSR 3 swap chain can run */
    char name[256];
    ID3D11Device *dev; ID3D11Device5 *dev5; ID3D11DeviceContext *ctx; ID3D11DeviceContext4 *ctx4;
    ID3D11Fence *fence; VkSemaphore sem; uint64_t value;      /* one fence for both APIs */
    VkInstance inst; VkPhysicalDevice pd; VkDevice vk;
    PFN_vkGetInstanceProcAddr gipa; PFN_vkGetDeviceProcAddr gdpa;
    VkQueue queue; uint32_t qf;    /* the main queue: submit with vkd_submit only (other threads use it too) */
    VkdQueue compute, present, acquire;
    VkPhysicalDeviceMemoryProperties mp; float ts_ns; VkDeviceSize scratch_align;
} VkDev;
extern VkDev g_vkd;

int vkd_available(ID3D11Device *dev, ID3D11DeviceContext *ctx);       /* first call starts Vulkan; 0 = cannot */
VkResult vkd_submit(uint32_t n, const VkSubmitInfo *si, VkFence f);    /* main queue, under its lock */
VkResult vkd_present(const VkPresentInfoKHR *pi);
void vkd_queue_idle(void);
int vkd_mem_type(uint32_t bits, VkMemoryPropertyFlags want);           /* -1 = none */

/* A texture both APIs use. On failure the caller frees what is there with vkd_shared_free. */
typedef struct { ID3D11Texture2D *tex; VkImage img; VkDeviceMemory mem; VkImageView view; VkImageCreateInfo ci; int fresh; } Shared;
int vkd_shared_make(Shared *t, int w, int h, DXGI_FORMAT df, UINT bind, VkFormat vf, VkImageUsageFlags usage);
void vkd_shared_free(Shared *t);       /* the GPU must be done with it */
#endif
