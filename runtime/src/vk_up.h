#pragma once
/* FSR 3 temporal upscaling (vk_up.c): AMD's library builds the full-size picture of the 3D scene from a smaller one and the
 * frames before it, and smooths its edges. Vulkan beside D3D11; amd_fidelityfx_vk.dll lies next to the exe. Windows only. */
#ifdef _WIN32
#include <d3d11.h>
typedef struct {
    float jx, jy;                  /* how far the scene was shifted, in small pixels (right, down) */
    float znear, zfar, fov, ms;    /* camera, time since the last frame */
    int reset;                     /* the last frames say nothing about this one */
} UpFrame;
enum { UP_COLOR, UP_MV, UP_Z, UP_REACT, UP_OUT, UP_N };   /* BGRA8, RG16F (small pixels, to last frame's place), R32F, R8; RGBA8 at full size */
int up_vk_available(ID3D11Device *dev, ID3D11DeviceContext *ctx);       /* first call starts Vulkan; 0 = cannot */
int up_vk_size(int w, int h, int out_w, int out_h, ID3D11Texture2D *t[UP_N]);   /* every frame; new textures only when a size changed. 0 = failed */
void up_vk_jitter(uint32_t i, float *x, float *y);                      /* the shift for the i-th frame: -0.5 to 0.5 */
int up_vk_run(const UpFrame *f);                                        /* fills UP_OUT; 0 = failed */
/* NVIDIA DLSS / DLAA (sl_up.cpp, through NVIDIA Streamline, all on D3D11): the same job with the same textures.
 * up_sl_load before the D3D11 device is made (mode 1 DLAA, 2 Quality, 3 Balanced, 4 Performance, 5 Ultra Performance),
 * up_sl_start after it; 0 = NVIDIA's files are not installed, or the card or driver has no DLSS. */
int up_sl_installed(void);                                               /* NVIDIA's files are in <game>\nvidia */
int up_sl_load(int mode, int reflex, int vulkan);                        /* reflex: GT_REFLEX 1 / 2, see below; mode 0 = no DLSS upscaling */
/* NVIDIA DLSS Frame Generation (GT_FG=4). NVIDIA's library does it only on Vulkan, and it is started for ONE of the two
 * APIs: with vulkan = 1 it runs on the Vulkan device of vk_dev.c (no DLSS upscaling on D3D11 then: FSR 3 does that).
 * vk_dev.c asks up_sl_vk_proc for the few Vulkan functions the library must see (instance and device creation, the
 * swap chain calls; NULL = not in that mode, or not one of them) and reports the device with up_sl_vk_ready.
 * vk_present.c calls up_sl_fg_frame once per shown frame while its command buffer is recorded (the shared textures
 * already taken over): the library copies what it needs and makes the frame in between inside the present call. */
void *up_sl_vk_proc(void *instance, void *device, const char *name);
void up_sl_vk_ready(void *instance, void *physical_device, void *device);
int up_sl_fg(void);                                                      /* frame generation can run */
struct VkpScene;
int up_sl_fg_frame(void *cb, void *const img[3], void *const view[3], const float *R, const float *eye, float znear, float zfar, float fov,
                   int ok, int reset, uint32_t w, uint32_t h, uint32_t images);   /* img / view: hud-less picture, vectors, depth. 0 = broken */
int up_sl_start(ID3D11Device *dev, ID3D11DeviceContext *ctx);
int up_sl_size(int w, int h, int out_w, int out_h, ID3D11Texture2D *t[UP_N]);
void up_sl_jitter(uint32_t i, float *x, float *y);
int up_sl_run(const UpFrame *f);
HRESULT up_sl_present(IDXGISwapChain *sw, UINT sync, UINT flags);        /* Present; with Streamline on, through its wrapper */
/* NVIDIA Reflex (low input delay when the card is the limit): on = it works; frame = after Present, before the game
 * waits and reads the pads (the driver holds the frame back here); mark 1 = the game's frame is done, 2 / 3 = around Present */
int up_sl_reflex(void);
void up_sl_frame(void);
void up_sl_mark(int what);
#endif
