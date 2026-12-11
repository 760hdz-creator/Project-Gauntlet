#pragma once
/* Ray tracing on Vulkan next to the D3D11 renderer (rt_vk.c). Windows only: elsewhere every call says "not available"
 * and the scene effects keep their screen-space shadows. All calls come from the renderer (under its lock). */
#include <stdint.h>

typedef struct {
    float cam[4];           /* focal x, y, centre x, y (guest pixels) */
    float sz[4];            /* guest width, height, depth buffer width, height */
    float step, k;          /* depth pixels per output pixel, horizontal widening */
    int nlights, rays;      /* shadowed lights (16 at most), rays per light */
    float ao_rad; int ao_rays;
    int check;              /* 1 = compare camera rays with the depth (alignment class in the result's w) */
    float sun[4];           /* direction to the level's own light (view space), darkness of its shadow (0 = none) */
    float sun_reach;        /* casters farther away than this do not count */
    float lp[16][4];        /* view-space position, radius of influence */
    float ls[16][4];        /* radius of the emitter, gap left before it */
} RtParams;

/* A see-through texture: which parts of it stop a ray. */
typedef struct {
    const uint32_t *mask;   /* 64x64 bits, 1 = solid (the caller keeps it alive until rt_vk_trace) */
    const float *uv;        /* texture coordinates (4 floats, same stride as the positions) */
    float T[8];             /* u and v rows of the texture matrix, texel scale included */
    int wrap;               /* per axis (bit 0 = u, bit 1 = v): 1 = clamp, 0 = repeat */
} RtCut;

#ifdef _WIN32
#include <d3d11.h>
int rt_vk_available(ID3D11Device *dev, ID3D11DeviceContext *ctx);      /* first call starts Vulkan; 0 = cannot */
/* One draw of the frame. M = composite matrix (rows), ox / oy = viewport offset. */
void rt_vk_add(const float *M, float ox, float oy, const float *pos, int stride, uint32_t nv, const uint32_t *idx, uint32_t ni, const RtCut *cut);
ID3D11RenderTargetView *rt_vk_gbuf(int w, int h);                      /* normal xyz + view depth go here */
ID3D11ShaderResourceView *rt_vk_trace(const RtParams *p);              /* the result texture (uint4), NULL = failed */
void rt_vk_frame(uint32_t frame_no);                                   /* at the flip: forget this frame's triangles */
#else
#define rt_vk_available(d, c) 0
#define rt_vk_add(M, ox, oy, pos, st, nv, idx, ni, cut) ((void)0)
#define rt_vk_gbuf(w, h) NULL
#define rt_vk_trace(p) NULL
#define rt_vk_frame(f) ((void)0)
#endif
