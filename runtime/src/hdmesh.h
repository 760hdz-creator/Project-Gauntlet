/* HD player models (hdmesh.c). */
#pragma once
#include <stdint.h>
#include "x86rt.h"
#include "kelvin.h"

/* guest side: called from the lifted code (recomp/lift.py patches) */
void hdm_traverse(int on);              /* around pbTreeTraverse 0xA9260 */
void hdm_anim(uint32_t atree);          /* DoAnimateTree 0x16BF0: which sequence a tree plays */
void hdm_node(uint32_t node);           /* after the matrix push of a node (0xA8D60) */
void hdm_part_begin(X86Context *c);     /* around pbDrawObject 0xA4AB0 */
void hdm_part_end(X86Context *c);

/* pusher side (nv2a.c) */
extern uint32_t g_hdm_next;             /* push buffer address of the next event, 0xFFFFFFFF = none */
extern float g_hdm_tone;
extern int g_hdm_tag;                   /* 1 = the draws belong to a replaced part: hdm_pb_draw takes them */
void hdm_pb_event(uint32_t get);
void hdm_pb_draw(int topo, const KVertex *v, uint32_t nv);
void hdm_pb_flip(void);

/* renderer (gpu_d3d11.c) */
void *gpu_hdm_texture(const char *png, const char *key);   /* NULL on failure; any thread */
extern const float (*g_hdm_vn)[3];   /* the mesh's normals beside v, in the space of v (smooth shading, fx_sm_draw); NULL: none */
void gpu_hdm_draw(const uint32_t *kreg, void *tex, void *nrm, void *orm, const KVertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni);
