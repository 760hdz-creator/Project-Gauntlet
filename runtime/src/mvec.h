#pragma once
/* Motion vectors and a single-sample depth of the 3D scene, in window pixels (mvec.c). For frame generation. */
#include <d3d11.h>
#include <stdint.h>

typedef struct {
    const float *M;                 /* composite matrix (rows) */
    float ox, oy;                   /* viewport offset */
    const float *pos, *uv;          /* 4 floats each, same stride */
    int stride; uint32_t nv, ni; const uint32_t *idx;
    uint32_t tex;                   /* texture address: part of the draw's identity */
    int zwrite;                     /* 0 = drawn behind everything (sky) */
    ID3D11ShaderResourceView *cut;  /* see-through texture to test, or NULL */
    float T[8];                     /* u and v rows of the texture matrix, texel scale included */
} MvDraw;
typedef struct {
    float R[9], eye[3];             /* world -> view of the game's vertices: q = R (p - eye) */
    float x, y, w, h;               /* where the whole 480-line surface lands in the window (pixels) */
    float k, zs;                    /* widening, depth scale */
    int W, H;                       /* window size */
} MvView;
typedef struct {
    int ok;                         /* the textures hold this frame's scene */
    int reset;                      /* first scene after a pause or a camera cut: no valid history */
    uint32_t draws, matched, agree, verts, reorder;   /* agree = matched draws that moved as the camera says (standing still in the world) */
    float znear, zfar, fov;         /* of the camera; fov: top to bottom of the window, radians */
    float cam_move, cam_turn;       /* since the last scene: world units, degrees */
} MvStats;

int mv_add(const MvDraw *d);        /* the strip's first vertex in this frame (for mv_interp), or -1 if it was not kept */
/* End of the 3D scene, once a frame: find every strip's place in the last frame. */
int mv_match(ID3D11Device *dev, ID3D11DeviceContext *ctx, const MvView *v, ID3DBlob *(*compile)(const char *, const char *), MvStats *st);
/* Then, for every view wanted (the window; the small picture of the upscaler, shifted by its jitter: x and y move both places, so the
 * vectors do not contain it): draw the vectors (RG16F, pixels from here to last frame's place) and the depth (R32F, 0 near, 1 far). */
int mv_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx, const MvView *v, ID3D11RenderTargetView *mv, ID3D11RenderTargetView *z, MvStats *st);
/* After mv_match, for our own in-between frames (GT_INTERP): pq[v] (v from mv_add) is where vertex v was in the last frame, in
 * the last frame's view: its partner's place (w = 1) or, for a strip with no partner, where the camera move puts it (w = 2).
 * The in-between frame at time t (0 last frame, 1 this one) puts it at pq + t (here - pq): exact for a camera that moves, near enough
 * for one that turns a few degrees. A, b: this frame's view -> the last frame's (A q + b), for points mvec.c did not keep.
 * Returns 0 without a last frame (a cut). */
int mv_interp(float A[9], float b[3], const float (**pq)[4]);
void mv_light(int on);              /* 1: only mv_interp is wanted, no vectors (mv_draw returns 0); forgets the last frame when it changes */
void mv_skip(void);                 /* instead of mv_flip: forget this frame, the next one moves from the one before it */
void mv_flip(void);                 /* once per shown frame, after mv_match */
