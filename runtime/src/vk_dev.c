/* The Vulkan device beside the D3D11 renderer: see vk_dev.h. vulkan-1.dll is loaded at run time, and the device must be
 * the GPU D3D11 runs on. Everything above a plain Vulkan 1.2 device with shared textures is optional: ray queries (g_vkd.rt)
 * and the queues of the FSR 3 swap chain (g_vkd.fg). GT_RTDEBUG=1 turns the validation layer on. */
#ifdef _WIN32
#include "vk_dev.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

#define X(n) PFN_vk##n p##n;
VKF_BASE(X)
VKF_RT(X)
#undef X
VkDev g_vkd;
static SRWLOCK queue_lock = SRWLOCK_INIT;

static int fail(const char *what, long code) {
    LOG("[vk] %s failed (%ld)\n", what, code);
    return 0;
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) return fail(#call, r_); } while (0)
#define HR(call) do { HRESULT h_ = (call); if (FAILED(h_)) return fail(#call, h_); } while (0)

static VKAPI_ATTR VkBool32 VKAPI_CALL dbg_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT t,
                                             const VkDebugUtilsMessengerCallbackDataEXT *d, void *u) {
    static volatile LONG n;
    (void)sev; (void)t; (void)u;
    if (InterlockedIncrement(&n) <= 40) LOG("[vk] validation: %s\n", d->pMessage);
    return VK_FALSE;
}

int vkd_mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_vkd.mp.memoryTypeCount; i++)
        if ((bits >> i & 1) && (g_vkd.mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

VkResult vkd_submit(uint32_t n, const VkSubmitInfo *si, VkFence f) {
    AcquireSRWLockExclusive(&queue_lock);
    VkResult r = pQueueSubmit(g_vkd.queue, n, si, f);
    ReleaseSRWLockExclusive(&queue_lock);
    return r;
}
VkResult vkd_present(const VkPresentInfoKHR *pi) {
    AcquireSRWLockExclusive(&queue_lock);
    VkResult r = pQueuePresentKHR(g_vkd.queue, pi);
    ReleaseSRWLockExclusive(&queue_lock);
    return r;
}

void vkd_queue_idle(void) {
    AcquireSRWLockExclusive(&queue_lock);
    if (g_vkd.queue) pQueueWaitIdle(g_vkd.queue);
    ReleaseSRWLockExclusive(&queue_lock);
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}

/* NVIDIA Streamline in Vulkan mode (GT_FG=4, sl_up.cpp): its own versions of a few functions, else NULL */
void *up_sl_vk_proc(void *instance, void *device, const char *name);
void up_sl_vk_ready(void *instance, void *physical_device, void *device);

static const char *const ext_base[] = { "VK_KHR_external_memory_win32", "VK_KHR_external_semaphore_win32", "VK_KHR_swapchain" };
static const char *const ext_rt[] = { "VK_KHR_acceleration_structure", "VK_KHR_ray_query", "VK_KHR_deferred_host_operations" };
#define N(a) (sizeof (a) / sizeof *(a))

static int init(ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    VkDev *D = &g_vkd;
    D->dev = dev; D->ctx = ctx;
    HMODULE dll = LoadLibraryExA("vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return fail("loading vulkan-1.dll", (long)GetLastError());
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(dll, "vkGetInstanceProcAddr");
    if (!gipa) return fail("vkGetInstanceProcAddr", 0);
    D->gipa = gipa;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    void *slf = up_sl_vk_proc(NULL, NULL, "vkCreateInstance");   /* Streamline adds what DLSS frame generation needs */
    if (slf) create = (PFN_vkCreateInstance)slf;
    PFN_vkEnumerateInstanceVersion iv = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    uint32_t ver = 0;
    if (iv) iv(&ver);
    if (!create || ver < VK_API_VERSION_1_2) return fail("Vulkan 1.2", (long)ver);

    int debug = getenv("GT_RTDEBUG") && *getenv("GT_RTDEBUG") == '1';
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Project Gauntlet"; app.apiVersion = VK_API_VERSION_1_2;
    const char *layer = "VK_LAYER_KHRONOS_validation", *ie[3] = { "VK_KHR_surface", "VK_KHR_win32_surface", "VK_EXT_debug_utils" };
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pApplicationInfo = &app; ii.enabledExtensionCount = 2; ii.ppEnabledExtensionNames = ie;
    if (debug) { ii.enabledLayerCount = 1; ii.ppEnabledLayerNames = &layer; ii.enabledExtensionCount = 3; }
    VkResult r = create(&ii, NULL, &D->inst);
    if (r != VK_SUCCESS && debug) {
        LOG("[vk] no validation layer (%d)\n", r);
        debug = 0; ii.enabledLayerCount = 0; ii.enabledExtensionCount = 2;
        r = create(&ii, NULL, &D->inst);
    }
    if (r != VK_SUCCESS) return fail("vkCreateInstance", r);
#define I(n) PFN_vk##n n = (PFN_vk##n)gipa(D->inst, "vk" #n); if (!n) return fail("vk" #n, 0)
    I(EnumeratePhysicalDevices); I(GetPhysicalDeviceProperties2); I(GetPhysicalDeviceFeatures2); I(GetPhysicalDeviceMemoryProperties);
    I(GetPhysicalDeviceQueueFamilyProperties); I(EnumerateDeviceExtensionProperties); I(CreateDevice); I(GetDeviceProcAddr);
    I(GetPhysicalDeviceWin32PresentationSupportKHR);
#undef I
    D->gdpa = GetDeviceProcAddr;
    if ((slf = up_sl_vk_proc(D->inst, NULL, "vkCreateDevice"))) CreateDevice = (PFN_vkCreateDevice)slf;
    if ((slf = up_sl_vk_proc(D->inst, NULL, "vkEnumeratePhysicalDevices"))) EnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)slf;
    if (debug) {
        PFN_vkCreateDebugUtilsMessengerEXT cm = (PFN_vkCreateDebugUtilsMessengerEXT)gipa(D->inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
        mi.pfnUserCallback = dbg_cb;
        VkDebugUtilsMessengerEXT m;
        if (cm) cm(D->inst, &mi, NULL, &m);
        LOG("[vk] validation layer on\n");
    }

    /* the GPU D3D11 runs on (a laptop, or a desktop with an integrated GPU, has several) */
    IDXGIDevice *xd = NULL; IDXGIAdapter *ad = NULL; DXGI_ADAPTER_DESC desc;
    HR(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd));
    HRESULT hr = IDXGIDevice_GetAdapter(xd, &ad);
    IDXGIDevice_Release(xd);
    if (FAILED(hr)) return fail("GetAdapter", hr);
    IDXGIAdapter_GetDesc(ad, &desc);
    IDXGIAdapter_Release(ad);
    VkPhysicalDevice pds[8]; uint32_t n = 8;
    r = EnumeratePhysicalDevices(D->inst, &n, pds);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return fail("vkEnumeratePhysicalDevices", r);
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    for (uint32_t i = 0; i < n && !D->pd; i++) {
        VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        GetPhysicalDeviceProperties2(pds[i], &p2);
        if (!id.deviceLUIDValid || memcmp(id.deviceLUID, &desc.AdapterLuid, 8)) continue;
        if (p2.properties.apiVersion < VK_API_VERSION_1_2) return fail("Vulkan 1.2 on this GPU", (long)p2.properties.apiVersion);
        snprintf(D->name, sizeof D->name, "%s", p2.properties.deviceName);
        D->ts_ns = p2.properties.limits.timestampPeriod;
        D->pd = pds[i];
    }
    if (!D->pd) return fail("finding the D3D11 GPU in Vulkan", 0);
    GetPhysicalDeviceMemoryProperties(D->pd, &D->mp);

    uint32_t ne = 0, nx = 0;
    const char *ext[16];
    EnumerateDeviceExtensionProperties(D->pd, NULL, &ne, NULL);
    VkExtensionProperties *e = (VkExtensionProperties *)calloc(ne + 1, sizeof *e);
    if (!e) return fail("memory", 0);
    EnumerateDeviceExtensionProperties(D->pd, NULL, &ne, e);
    const char *miss = NULL, *miss_rt = NULL;
    for (size_t k = 0; k < N(ext_base); k++) { ext[nx++] = ext_base[k]; if (!has_ext(e, ne, ext_base[k])) miss = ext_base[k]; }
    for (size_t k = 0; k < N(ext_rt); k++) if (!has_ext(e, ne, ext_rt[k])) miss_rt = ext_rt[k];
    /* what the FSR 3 library uses when the GPU has it: it looks at the GPU, not at what was turned on */
    int has_wave = has_ext(e, ne, "VK_EXT_subgroup_size_control"), has_s2 = has_ext(e, ne, "VK_KHR_synchronization2");
    int has_coh = has_ext(e, ne, "VK_AMD_device_coherent_memory"), has_mark = has_ext(e, ne, "VK_AMD_buffer_marker");
    /* part of Vulkan 1.2, but the library calls vkGetBufferMemoryRequirements2KHR, which is NULL without its extension */
    int has_req = has_ext(e, ne, "VK_KHR_get_memory_requirements2"), has_ded = has_req && has_ext(e, ne, "VK_KHR_dedicated_allocation");
    free(e);
    if (miss) { LOG("[vk] %s has no %s\n", D->name, miss); return 0; }

    /* ask for what is there; only the base features are a must */
    VkPhysicalDeviceRayQueryFeaturesKHR fq = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR fa = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &fq};
    VkPhysicalDeviceSubgroupSizeControlFeatures fw = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES};
    VkPhysicalDeviceSynchronization2Features fs = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    VkPhysicalDeviceCoherentMemoryFeaturesAMD fc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COHERENT_MEMORY_FEATURES_AMD};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    void **tail = &f12.pNext;
    if (!miss_rt) { *tail = &fa; tail = &fq.pNext; }
    if (has_wave) { *tail = &fw; tail = &fw.pNext; }
    if (has_s2) { *tail = &fs; tail = &fs.pNext; }
    if (has_coh) { *tail = &fc; tail = &fc.pNext; }
    GetPhysicalDeviceFeatures2(D->pd, &f2);
    if (!f12.bufferDeviceAddress || !f12.timelineSemaphore) return fail("timeline semaphore features", 0);
    D->rt = !miss_rt && fq.rayQuery && fa.accelerationStructure;
    if (miss_rt) LOG("[vk] %s has no %s: no ray tracing\n", D->name, miss_rt);
    {   /* keep only what is used */
        VkPhysicalDeviceVulkan12Features a = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, f12.pNext};
        a.bufferDeviceAddress = a.timelineSemaphore = VK_TRUE;
        a.shaderFloat16 = f12.shaderFloat16;
        a.descriptorIndexing = f12.descriptorIndexing;
        a.shaderStorageBufferArrayNonUniformIndexing = f12.shaderStorageBufferArrayNonUniformIndexing;
        a.descriptorBindingPartiallyBound = f12.descriptorBindingPartiallyBound;
        a.shaderSubgroupExtendedTypes = f12.shaderSubgroupExtendedTypes;
        f12 = a;
        VkPhysicalDeviceVulkan11Features b = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
        b.storageBuffer16BitAccess = f11.storageBuffer16BitAccess;
        f11 = b;
        VkPhysicalDeviceFeatures c = {0};
        c.shaderInt16 = f2.features.shaderInt16;
        c.shaderStorageImageExtendedFormats = f2.features.shaderStorageImageExtendedFormats;
        c.shaderStorageImageReadWithoutFormat = f2.features.shaderStorageImageReadWithoutFormat;
        c.shaderStorageImageWriteWithoutFormat = f2.features.shaderStorageImageWriteWithoutFormat;
        f2.features = c;
        fa.accelerationStructureCaptureReplay = fa.accelerationStructureIndirectBuild = fa.accelerationStructureHostCommands =
            fa.descriptorBindingAccelerationStructureUpdateAfterBind = VK_FALSE;
    }
    if (!miss_rt) for (size_t k = 0; k < N(ext_rt); k++) ext[nx++] = ext_rt[k];
    if (has_wave) ext[nx++] = "VK_EXT_subgroup_size_control";
    if (has_s2) ext[nx++] = "VK_KHR_synchronization2";
    if (has_coh) ext[nx++] = "VK_AMD_device_coherent_memory";
    if (has_mark) ext[nx++] = "VK_AMD_buffer_marker";
    if (has_req) ext[nx++] = "VK_KHR_get_memory_requirements2";
    if (has_ded) ext[nx++] = "VK_KHR_dedicated_allocation";
    if (D->rt) {
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ap};
        GetPhysicalDeviceProperties2(D->pd, &p2);
    }
    D->scratch_align = ap.minAccelerationStructureScratchOffsetAlignment ? ap.minAccelerationStructureScratchOffsetAlignment : 256;

    /* Queues: the main one, and for the FSR 3 swap chain three more that must all be different */
    VkQueueFamilyProperties qp[16]; uint32_t nq = 16, used[16] = {0}, pick[3], idx[3];
    GetPhysicalDeviceQueueFamilyProperties(D->pd, &nq, qp);
    D->qf = ~0u;
    for (uint32_t i = 0; i < nq && D->qf == ~0u; i++)
        if ((qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) D->qf = i;
    if (D->qf == ~0u) return fail("queue family", 0);
    used[D->qf] = 1;
    D->fg = D->ffx = has_req;
    for (int role = 0; role < 3; role++) {       /* 0 present, 1 async compute, 2 image acquire */
        int best = -1, score = -1;
        for (uint32_t i = 0; i < nq; i++) {
            if (used[i] >= qp[i].queueCount) continue;
            int comp = (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0, gfx = (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0, sc;
            if (role == 0) { if ((!comp && !gfx) || !GetPhysicalDeviceWin32PresentationSupportKHR(D->pd, i)) continue; sc = i == D->qf ? 2 : 1; }
            else if (role == 1) { if (!comp) continue; sc = gfx ? 1 : 2; }
            else sc = i == D->qf ? 2 : 1;
            if (sc > score) { score = sc; best = (int)i; }
        }
        if (best < 0) { D->fg = 0; break; }
        pick[role] = (uint32_t)best; idx[role] = used[best]++;
    }
    static const float prio[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    VkDeviceQueueCreateInfo qi[16]; uint32_t nqi = 0;
    memset(qi, 0, sizeof qi);
    for (uint32_t i = 0; i < nq; i++) if (used[i]) {
        qi[nqi].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi[nqi].queueFamilyIndex = i; qi[nqi].queueCount = used[i]; qi[nqi++].pQueuePriorities = prio;
    }
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    di.queueCreateInfoCount = nqi; di.pQueueCreateInfos = qi; di.enabledExtensionCount = nx; di.ppEnabledExtensionNames = ext;
    r = CreateDevice(D->pd, &di, NULL, &D->vk);
    if (r != VK_SUCCESS) return fail("vkCreateDevice", r);
#define X(n) if (!(p##n = (PFN_vk##n)GetDeviceProcAddr(D->vk, "vk" #n))) return fail("vk" #n, 0);
    VKF_BASE(X)
    if (D->rt) { VKF_RT(X) }
#undef X
#define X(n) if ((slf = up_sl_vk_proc(D->inst, D->vk, "vk" #n))) p##n = (PFN_vk##n)slf;
    X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(QueuePresentKHR)
#undef X
    pGetDeviceQueue(D->vk, D->qf, 0, &D->queue);
    if (D->fg) {
        VkdQueue *q[3] = { &D->present, &D->compute, &D->acquire };
        for (int i = 0; i < 3; i++) { q[i]->family = pick[i]; pGetDeviceQueue(D->vk, pick[i], idx[i], &q[i]->q); }
    }

    /* one fence for both APIs */
    HR(ID3D11Device_QueryInterface(dev, &IID_ID3D11Device5, (void **)&D->dev5));
    HR(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext4, (void **)&D->ctx4));
    HR(D->dev5->lpVtbl->CreateFence(D->dev5, 0, D3D11_FENCE_FLAG_SHARED, &IID_ID3D11Fence, (void **)&D->fence));
    HANDLE fh = NULL;
    HR(D->fence->lpVtbl->CreateSharedHandle(D->fence, NULL, GENERIC_ALL, NULL, &fh));
    VkSemaphoreTypeCreateInfo st = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo sc = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st};
    r = pCreateSemaphore(D->vk, &sc, NULL, &D->sem);
    if (r == VK_SUCCESS) {
        VkImportSemaphoreWin32HandleInfoKHR im = {VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        im.semaphore = D->sem; im.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT; im.handle = fh;
        r = pImportSemaphoreWin32HandleKHR(D->vk, &im);
    }
    CloseHandle(fh);
    if (r != VK_SUCCESS) return fail("sharing the fence", r);
    up_sl_vk_ready(D->inst, D->pd, D->vk);
    LOG("[vk] device ready on %s: ray queries %s, queue families main %u", D->name, D->rt ? "yes" : "no", D->qf);
    if (D->fg) LOG(", present %u, compute %u, acquire %u\n", pick[0], pick[1], pick[2]); else LOG(", too few queues for frame generation\n");
    return 1;
}

int vkd_available(ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    if (!g_vkd.state) { g_vkd.state = -1; if (init(dev, ctx)) g_vkd.state = 1; }
    return g_vkd.state > 0;
}

void vkd_shared_free(Shared *t) {
    if (t->view) pDestroyImageView(g_vkd.vk, t->view, NULL);
    if (t->img) pDestroyImage(g_vkd.vk, t->img, NULL);
    if (t->mem) pFreeMemory(g_vkd.vk, t->mem, NULL);
    if (t->tex) ID3D11Texture2D_Release(t->tex);
    memset(t, 0, sizeof *t);
}

int vkd_shared_make(Shared *t, int w, int h, DXGI_FORMAT df, UINT bind, VkFormat vf, VkImageUsageFlags usage) {
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = df; d.SampleDesc.Count = 1;
    d.BindFlags = bind;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    HR(ID3D11Device_CreateTexture2D(g_vkd.dev, &d, NULL, &t->tex));
    IDXGIResource1 *xr = NULL; HANDLE hnd = NULL;
    HR(ID3D11Texture2D_QueryInterface(t->tex, &IID_IDXGIResource1, (void **)&xr));
    HRESULT hr = IDXGIResource1_CreateSharedHandle(xr, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &hnd);
    IDXGIResource1_Release(xr);
    if (FAILED(hr)) return fail("CreateSharedHandle", hr);
    const VkExternalMemoryHandleTypeFlagBits ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkExternalMemoryImageCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, ht};
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei};
    ii.imageType = VK_IMAGE_TYPE_2D; ii.format = vf; ii.extent.width = w; ii.extent.height = h; ii.extent.depth = 1;
    ii.mipLevels = ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.usage = usage;
    VkResult r = pCreateImage(g_vkd.vk, &ii, NULL, &t->img);
    if (r == VK_SUCCESS) {
        VkMemoryWin32HandlePropertiesKHR hp = {VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        r = pGetMemoryWin32HandlePropertiesKHR(g_vkd.vk, ht, hnd, &hp);
        VkMemoryDedicatedAllocateInfo de = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, t->img};
        VkImportMemoryWin32HandleInfoKHR im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &de, ht, hnd};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im};
        VkMemoryRequirements mr;                      /* the size is ignored for this handle type, but must not be 0 */
        pGetImageMemoryRequirements(g_vkd.vk, t->img, &mr);
        int mt = vkd_mem_type(hp.memoryTypeBits & mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mt < 0) mt = vkd_mem_type(hp.memoryTypeBits & mr.memoryTypeBits, 0);
        ai.allocationSize = mr.size; ai.memoryTypeIndex = mt;
        if (r == VK_SUCCESS) r = mt >= 0 ? pAllocateMemory(g_vkd.vk, &ai, NULL, &t->mem) : VK_ERROR_INVALID_EXTERNAL_HANDLE;
        if (r == VK_SUCCESS) r = pBindImageMemory(g_vkd.vk, t->img, t->mem, 0);
    }
    CloseHandle(hnd);
    if (r != VK_SUCCESS) return fail("sharing a texture", r);
    t->ci = ii; t->ci.pNext = NULL; t->fresh = 1;
    if (usage & (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = t->img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = vf;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = vi.subresourceRange.layerCount = 1;
        VK(pCreateImageView(g_vkd.vk, &vi, NULL, &t->view));
    }
    return 1;
}
#endif
