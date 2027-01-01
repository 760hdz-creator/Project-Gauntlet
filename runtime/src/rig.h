/* World items of one rigid piece (nearly all HD items), without working through their vertices on the game's thread.
 *
 * The picture: each version of a model is in the card's memory once, and a vertex shader (rig_vs_src, gpu_d3d11.c) does what
 * rigid_part (hdmesh.c) does on the processor. The ray tracer, the smooth shading and the motion vectors want the same
 * vertices in lists of their own: their places in those lists are taken at the draw, in order, and the lists are filled for
 * all items of the frame at once, on all helper threads (rig_drain), before the first of them is read. */
#pragma once
#include <stdint.h>
#include "kelvin.h"

typedef struct { float p[3], n[3], uv[2]; uint8_t b[4], w[4]; } HVert;
typedef struct {
    const HVert *v; const float (*tan)[4]; const uint32_t *idx; uint32_t nv, ni;     /* the whole model version; idx counts from a piece's first vertex */
    void **gpu;                     /* its buffers on the card, made at the first draw */
    uint32_t v0, i0;                /* the piece that is drawn */
    float m[3][4];                  /* model -> the game's view space, the third row turned round and with the bias */
    float col[4], den[3], A[3], C[3], l[3], top, tone; int lit;
    float rl[4];                    /* slot 12: the light as the normal map shader wants it */
    const float *mean;              /* middle of the piece's vertices, in the model */
    float edge;                     /* its longest edge, in the game's units */
    const KVertex *tmpl;
    void (*fill)(void *, int, int); void *fill_arg;      /* rigid_part, should something need the vertices after all */
} RigDraw;
extern const RigDraw *g_rig;        /* the item being drawn this way, or NULL */
int gpu_rig_ok(const uint32_t *kreg);   /* can an item with these registers be drawn this way in this frame? */
int gt_opt(int bit);                /* test aid, GT_OPT / GT_AB (gpu_d3d11.c): 1 = this speed-up is used */
enum { OPT_RIG = 1, OPT_MEAN = 2, OPT_SMOOTH = 4 };

/* What is left to do for one draw. */
typedef struct { float p[4], c[4], uv[4]; } RigV;
typedef struct { int on; float (*pt)[3]; float m[3][4]; uint32_t *d, vb, *co, emit; float bc[3]; void *cut; float T[8]; uint32_t mask, wrap; } RigRt;
typedef struct { int on; float (*q)[3], (*h)[4], (*uv)[2]; float m[4][4], T[8]; uint32_t *idx; } RigMv;
typedef struct {
    const HVert *v; const uint32_t *idx; uint32_t nv, ni;
    float m[3][4], col[4], den[3], A[3], C[3], l[3], top, tone; int lit;
    int sm; uint32_t sm_q, sm_t;    /* smooth shading: first vertex and first triangle */
    RigRt rt; RigMv mv;
} RigJob;
extern RigJob *g_rig_job;           /* the job of the item being drawn (with g_rig) */
#ifdef _WIN32
void rt_vk_rig(const RigRt *r, const RigV *v, uint32_t nv, const uint32_t *idx, uint32_t ni);
#endif
int mv_last(void); int mv_rig_prev(int rec, float m[3][4]);
void mv_rig(const RigMv *r, const RigV *v, uint32_t nv, const uint32_t *idx, uint32_t ni);
typedef struct { const float *col, *den, *A, *C; int lit; float top, tone; } RigLight;
void rig_light(const RigLight *r, int i, float out[4]);      /* an item's colour where the sine of its light is i / 256 */
