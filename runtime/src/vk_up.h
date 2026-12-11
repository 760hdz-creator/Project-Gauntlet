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
#endif
