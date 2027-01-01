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
    int gi_rays; float gi_reach;   /* bounced light: rays per pixel (0 = none) and how far they look */
    float gi_lamps; int gi_split;  /* bounced light: how much the lamps light what a bounce ray hits (0 = not), 1 = the lamps and the
                                      surfaces that send light count in the right half of the picture only, 2 = in every
                                      second band of 64 pixels (to compare) */
    float lc[16][4];        /* the lights' colours (as the light pass has them) */
    int gi_bounces, gi_bsplit;     /* how many surfaces a ray of the bounced light visits (1 or more; below 0: the first one is not shown, to look at the rest); where the ones after the first count (as gi_split) */
    int gi_px, gi_py; float gi_shift; uint32_t gi_seed;   /* which pixel of every 2 x 2 casts the rays, shift of their directions (0-1), seed */
    float refl_reach;       /* length of the water's reflection rays (the texture of rt_vk_water); 0 = none in this frame */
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
/* dif = the vertices' colours (rgb floats, same stride; NULL = white), base = the texture's mean colour 0xRRGGBB: each
 * triangle keeps base * its mean vertex colour, the colour a ray that hits it brings back. emit = the light it sends by
 * itself in 32nds of that colour (lava; 0 = none, 255 at most). */
void rt_vk_add(const float *M, float ox, float oy, const float *pos, int stride, uint32_t nv, const uint32_t *idx, uint32_t ni, const RtCut *cut,
               const float *dif, uint32_t base, uint32_t emit);
ID3D11RenderTargetView *rt_vk_gbuf(int w, int h);                      /* normal xyz + view depth go here */
/* Water: the mirrored view ray of each water pixel (direction xyz, view depth of the water; 0 = no water) goes here
 * before rt_vk_trace. The result's w then holds in its bits 8 and up: 0 no water, 1 the ray hits nothing within
 * refl_reach, else 2 + 65533 * distance / refl_reach. After the trace the texture itself holds the colour of what each
 * ray hit (rgb; a = 1 hit, 0 not): rt_vk_water_srv. */
ID3D11RenderTargetView *rt_vk_water(int w, int h);
ID3D11ShaderResourceView *rt_vk_water_srv(void);
ID3D11ShaderResourceView *rt_vk_trace(const RtParams *p);              /* the result texture (uint4), NULL = failed */
void rt_vk_frame(uint32_t frame_no);                                   /* at the flip: forget this frame's triangles */
#else
#define rt_vk_available(d, c) 0
#define rt_vk_add(M, ox, oy, pos, st, nv, idx, ni, cut, dif, base, emit) ((void)0)
#define rt_vk_gbuf(w, h) NULL
#define rt_vk_water(w, h) NULL
#define rt_vk_water_srv() NULL
#define rt_vk_trace(p) NULL
#define rt_vk_frame(f) ((void)0)
#define rt_vk_rig(r, v, nv, idx, ni) ((void)0)
#endif
