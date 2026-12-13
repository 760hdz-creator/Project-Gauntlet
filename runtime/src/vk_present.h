#pragma once
/* The final picture through a Vulkan swap chain (vk_present.c). D3D11 draws into vkp_backbuffer(); vkp_present() shows it.
 * The window must have no DXGI swap chain while this one is open. Windows only. */
#ifdef _WIN32
#include <d3d11.h>
int vkp_open(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND wnd, UINT w, UINT h);   /* 0 = cannot: use DXGI */
void vkp_close(void);
int vkp_resize(UINT w, UINT h);
ID3D11Texture2D *vkp_backbuffer(void);      /* owned by vk_present.c, valid until resize / close */
/* Frame generation (GT_FG=1, vk_fg.c): draw the scene without HUD, the motion vectors (RG16F) and the depth (R32F) into these
 * textures of the back buffer's size before every vkp_present, and say what they hold. */
typedef struct { int ok, reset; float R[9], eye[3], znear, zfar, fov; } VkpScene;
int vkp_fg_targets(ID3D11Texture2D *t[3]);  /* 0 = no frame generation now */
void vkp_fg_scene(const VkpScene *s);       /* for the next vkp_present only */
int vkp_fg_mid(void);                       /* test: the next frame is held back, the one after it moves from the one before it */
ID3D11Texture2D *vkp_ip_target(void);       /* GT_INTERP=1: where the in-between frame is drawn (window size), else NULL */
void vkp_ip_ready(void);                    /* an in-between frame is in it, for the next vkp_present */
int vkp_present(void);                      /* 0 = broken: close it and go back to DXGI */
#else
#define vkp_backbuffer() NULL
#define vkp_fg_targets(t) 0
#define vkp_fg_mid() 0
#define vkp_ip_target() NULL
#define vkp_ip_ready() ((void)0)
#endif
