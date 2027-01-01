/* Ray-traced shadows and ambient occlusion with Vulkan ray queries, beside the D3D11 renderer.
 *
 * D3D11 draws the game. Per frame:
 *   1. gpu_d3d11.c hands over the triangles of every solid 3D draw (rt_vk_add): positions go straight into a
 *      host-visible buffer as (screen x * w, screen y * w, w), and one instance matrix takes them to view space.
 *   2. D3D11 writes normal + view depth into a shared texture (rt_vk_gbuf) and signals a shared fence.
 *   3. Vulkan builds the acceleration structures, casts the rays and writes a second shared texture (rt_vk_trace);
 *      D3D11 waits for it on the GPU and reads it in the same frame.
 * Reflections on water: D3D11 writes the mirrored view ray of every water pixel into a third shared texture
 *   (rt_vk_water) before step 3; the result says whether that ray hits the scene, and how far away.
 * vulkan-1.dll is loaded at run time. No Vulkan, no ray query, or another GPU than D3D11's: rt_vk_available() = 0.
 * GT_RTDEBUG=1 validation layer, GT_RTLOG=1 numbers every 300 frames (with the alignment check). */
#ifdef _WIN32
#include "vk_dev.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "rt_vk.h"
#include "rig.h"
#include "rt_light_spv.h"

typedef struct { VkBuffer b; VkDeviceMemory m; VkDeviceSize size; VkDeviceAddress a; void *p; } Buf;
typedef struct {
    VkCommandBuffer cb; VkFence fence; int busy;
    Buf vtx, idx, cidx, ctri, cmask, col, inst, ubo, stats, blas_b, tlas_b, scratch;
    VkAccelerationStructureKHR blas, tlas;
    VkDescriptorSet set; VkQueryPool q;
    uint32_t tris;
} Slot;

#define SLOTS 3
#define RT_BIND (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)
#define MAX_VERTS (1u << 20)
#define MAX_IDX (3u << 20)
#define MAX_CUT (1u << 16)         /* triangles with a see-through texture */
#define MAX_MASKS 512u
typedef struct { float uv[6]; uint32_t mask, wrap; } CutTri;      /* rt_light.comp: struct CutTri */
static struct {
    int state;                     /* 0 not tried, 1 ready, -1 not available */
    int log;
    VkCommandPool pool;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe;
    Slot s[SLOTS]; int cur;
    int level, slow;               /* quality steps taken back on a slower GPU (pace) */
    uint32_t nc, nmask; const uint32_t *mask_of[MAX_MASKS];
    uint32_t nv, ni, draws, dropped, frame, glow;
    float (*vtx)[3]; uint32_t *idx, *cidx, *col; CutTri *ctri;   /* the frame's triangles in plain memory; rt_vk_trace copies them to its slot */
    Shared g, r, wt; int w, h;
    ID3D11RenderTargetView *g_rtv, *w_rtv; ID3D11ShaderResourceView *r_srv, *w_srv;
    int fresh;                     /* the result image is still in the UNDEFINED layout */
} R;

static int fail(const char *what, long code) {
    LOG("[rt] %s failed (%ld): ray tracing off, screen-space shadows stay\n", what, code);
    R.state = -1;
    return 0;
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) return fail(#call, r_); } while (0)
#define HR(call) do { HRESULT h_ = (call); if (FAILED(h_)) return fail(#call, h_); } while (0)

static void buf_free(Buf *b) {
    if (b->b) pDestroyBuffer(g_vkd.vk, b->b, NULL);
    if (b->m) pFreeMemory(g_vkd.vk, b->m, NULL);
    memset(b, 0, sizeof *b);
}

static int buf_make(Buf *b, VkDeviceSize size, VkBufferUsageFlags usage, int host) {
    buf_free(b);
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size; ci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VK(pCreateBuffer(g_vkd.vk, &ci, NULL, &b->b));
    VkMemoryRequirements mr;
    pGetBufferMemoryRequirements(g_vkd.vk, b->b, &mr);
    const VkMemoryPropertyFlags hc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fi};
    ai.allocationSize = mr.size;
    /* host buffers: video memory the CPU can write (resizable BAR) first, else system memory */
    int t = vkd_mem_type(mr.memoryTypeBits, host ? hc | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkResult r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (t >= 0) { ai.memoryTypeIndex = t; r = pAllocateMemory(g_vkd.vk, &ai, NULL, &b->m); }
    if (r != VK_SUCCESS && host && (t = vkd_mem_type(mr.memoryTypeBits, hc)) >= 0) { ai.memoryTypeIndex = t; r = pAllocateMemory(g_vkd.vk, &ai, NULL, &b->m); }
    if (r != VK_SUCCESS) { b->m = VK_NULL_HANDLE; return fail("buffer memory", r); }
    VK(pBindBufferMemory(g_vkd.vk, b->b, b->m, 0));
    if (host) VK(pMapMemory(g_vkd.vk, b->m, 0, VK_WHOLE_SIZE, 0, &b->p));
    VkBufferDeviceAddressInfo di = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b->b};
    b->a = pGetBufferDeviceAddress(g_vkd.vk, &di);
    b->size = size;
    return 1;
}

static int init(void) {
    R.log = getenv("GT_RTLOG") && *getenv("GT_RTLOG") == '1';
    /* pipeline */
    VkDescriptorSetLayoutBinding b[9] = {
        {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 9, b};
    VK(pCreateDescriptorSetLayout(g_vkd.vk, &dl, NULL, &R.dsl));
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &R.dsl};
    VK(pCreatePipelineLayout(g_vkd.vk, &pi, NULL, &R.pl));
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rt_light_spv, rt_light_spv};
    VkShaderModule mod;
    VK(pCreateShaderModule(g_vkd.vk, &si, NULL, &mod));
    VkComputePipelineCreateInfo cp = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = mod; cp.stage.pName = "main"; cp.layout = R.pl;
    VK(pCreateComputePipelines(g_vkd.vk, VK_NULL_HANDLE, 1, &cp, NULL, &R.pipe));
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, SLOTS}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SLOTS * 3},
                                  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SLOTS}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SLOTS * 4}};
    VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, SLOTS, 4, ps};
    VkDescriptorPool pool;
    VK(pCreateDescriptorPool(g_vkd.vk, &dp, NULL, &pool));
    VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vkd.qf};
    VK(pCreateCommandPool(g_vkd.vk, &pc, NULL, &R.pool));
    const VkBufferUsageFlags geo = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &R.s[i];
        VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, R.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK(pAllocateCommandBuffers(g_vkd.vk, &ca, &s->cb));
        VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(pCreateFence(g_vkd.vk, &fc, NULL, &s->fence));
        VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, pool, 1, &R.dsl};
        VK(pAllocateDescriptorSets(g_vkd.vk, &da, &s->set));
        VkQueryPoolCreateInfo qc = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 3};
        VK(pCreateQueryPool(g_vkd.vk, &qc, NULL, &s->q));
        if (!buf_make(&s->vtx, MAX_VERTS * 12ull, geo, 1) || !buf_make(&s->idx, MAX_IDX * 4ull, geo, 1) ||
            !buf_make(&s->cidx, MAX_CUT * 12ull, geo, 1) || !buf_make(&s->ctri, MAX_CUT * sizeof(CutTri), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1) ||
            !buf_make(&s->cmask, MAX_MASKS * 512ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1) ||
            !buf_make(&s->col, (MAX_IDX / 3 + MAX_CUT) * 8ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1) ||     /* solid triangles, then cut-out ones; colour + normal each */
            !buf_make(&s->inst, sizeof(VkAccelerationStructureInstanceKHR), geo, 1) ||
            !buf_make(&s->ubo, 1024, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 1) ||
            !buf_make(&s->stats, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1)) return 0;
    }
    R.vtx = malloc(MAX_VERTS * 12ull); R.idx = malloc(MAX_IDX * 4ull); R.cidx = malloc(MAX_CUT * 12ull); R.ctri = malloc(MAX_CUT * sizeof(CutTri)); R.col = malloc((MAX_IDX / 3 + MAX_CUT) * 8ull);
    if (!R.vtx || !R.idx || !R.cidx || !R.ctri || !R.col) return fail("memory for the triangles", 0);
    R.state = 1;
    LOG("[rt] Vulkan ray tracing ready on %s\n", g_vkd.name);
    return 1;
}

int rt_vk_available(ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    if (!R.state) { R.state = -1; if (vkd_available(dev, ctx)) { if (g_vkd.rt) init(); else fail("ray queries on this GPU", 0); } }
    return R.state > 0;
}

/* Keep the rays inside a budget: over the budget (GT_RTBUDGET ms, default 8) for 60 frames in a row = one
 * quality step down (fewer lights and rays), never back up in this session. */
static void pace(Slot *s) {
    uint64_t t[3];
    if (pGetQueryPoolResults(g_vkd.vk, s->q, 0, 3, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    double ms = (double)(t[2] - t[0]) * g_vkd.ts_ns / 1e6;
    static double budget;
    if (budget <= 0) budget = getenv("GT_RTBUDGET") && atof(getenv("GT_RTBUDGET")) > 0 ? atof(getenv("GT_RTBUDGET")) : 8.0;
    R.slow = ms > budget ? R.slow + 1 : 0;
    if (R.slow < 60 || R.level == 2) return;
    R.level++; R.slow = 0;
    LOG("[rt] %.1f ms a frame: ray quality lowered to step %d\n", ms, R.level);
}

/* Wait until the GPU is done with a slot's buffers. */
static int slot_ready(Slot *s) {
    if (!s->busy) return 1;
    VkResult r = pWaitForFences(g_vkd.vk, 1, &s->fence, VK_TRUE, 1000000000ull);
    if (r != VK_SUCCESS) return fail("waiting for the GPU", r);
    s->busy = 0;
    pace(s);
    return 1;
}

void gpu_par_small(void (*fn)(void *, int, int), void *arg, int parts);   /* gpu_d3d11.c: on the helper threads too */
typedef struct { float (*pt)[3]; const uint32_t *idx; uint32_t *co; const float *dif; int stride; uint32_t nt, emit; float bc[3]; } RtJob;
typedef struct { float (*pt)[3]; const float *pos; int stride; uint32_t nv; float m[3][4]; } RtVtx;
static void vtx_part(void *a, int part, int parts) {
    const RtVtx *j = a; const uint32_t i1 = (uint32_t)((uint64_t)j->nv * (part + 1) / parts);
    for (uint32_t i = (uint32_t)((uint64_t)j->nv * part / parts); i < i1; i++) {
        const float *q = (const float *)((const char *)j->pos + (size_t)i * j->stride); float *o = j->pt[i];
        for (int k = 0; k < 3; k++) o[k] = j->m[k][0] * q[0] + j->m[k][1] * q[1] + j->m[k][2] * q[2] + j->m[k][3];
    }
}
/* The frame's triangles to the slot's buffers (video memory if the card lets the CPU write it), in pieces of a whole number of cache lines. */
typedef struct { struct { char *to; const char *from; size_t n; } c[6]; } RtCopy;
static void slot_part(void *a, int part, int parts) {
    const RtCopy *j = a;
    for (int i = 0; i < 6; i++) {
        size_t n = j->c[i].n, x = (n * part / parts) & ~(size_t)63, y = part + 1 == parts ? n : (n * (part + 1) / parts) & ~(size_t)63;
        if (y > x) memcpy(j->c[i].to + x, j->c[i].from + x, y - x);
    }
}
/* rt_vk_add: the colour and the normal of each triangle */
static void add_part(void *a, int part, int parts) {
    const RtJob *j = a; float (*pt)[3] = j->pt; const uint32_t *idx = j->idx; const float *dif = j->dif, *bc = j->bc; const int stride = j->stride;
    const uint32_t t0 = (uint32_t)((uint64_t)j->nt * part / parts), t1 = (uint32_t)((uint64_t)j->nt * (part + 1) / parts);
    uint32_t *co = j->co + (size_t)t0 * 2;
    for (uint32_t i = t0 * 3; i < t1 * 3; i += 3) {
        uint32_t c = 0;
        for (int k = 0; k < 3; k++) {
            float m = 1;
            if (dif) { m = 0; for (int n = 0; n < 3; n++) m += ((const float *)((const char *)dif + (size_t)idx[i + n] * stride))[k]; m *= 2.0f / 3; }      /* the game's baked light: 0.5 = the texture as it is */
            float x = bc[k] * (m < 0 ? 0 : m);
            c |= (uint32_t)(x > 255 ? 255 : x) << (k * 8);
        }
        *co++ = c | j->emit << 24;
        /* the triangle's normal, in the space of the stored vertices with x and y * 512 (they are in pixels * w, so about
         * that much smaller than z), as an octahedron: 16 bits each */
        float P[3][3], n[3];
        for (int j = 0; j < 3; j++) memcpy(P[j], pt[idx[i + j]], sizeof P[j]);
        for (int j = 0; j < 3; j++) { P[1][j] -= P[0][j]; P[2][j] -= P[0][j]; }
        n[0] = 512 * (P[1][1] * P[2][2] - P[1][2] * P[2][1]); n[1] = 512 * (P[1][2] * P[2][0] - P[1][0] * P[2][2]); n[2] = P[1][0] * P[2][1] - P[1][1] * P[2][0];
        float l1 = (n[0] < 0 ? -n[0] : n[0]) + (n[1] < 0 ? -n[1] : n[1]) + (n[2] < 0 ? -n[2] : n[2]);
        if (!(l1 > 1e-30f)) { n[0] = n[1] = 0; n[2] = 1; l1 = 1; }
        float ex = n[0] / l1, ey = n[1] / l1;
        if (n[2] < 0) { float ax = ex < 0 ? -ex : ex, ay = ey < 0 ? -ey : ey; ex = (1 - ay) * (ex < 0 ? -1 : 1); ey = (1 - ax) * (ey < 0 ? -1 : 1); }
        *co++ = (uint32_t)((ex * 0.5f + 0.5f) * 65535 + 0.5f) | (uint32_t)((ey * 0.5f + 0.5f) * 65535 + 0.5f) << 16;
    }
}

static void cut_tris(CutTri *c, const float *uv, int stride, const float *T, const uint32_t *idx, uint32_t ni, uint32_t mask, uint32_t wrap) {
    for (uint32_t i = 0; i < ni; i += 3, c++) {
        CutTri t;
        for (int k = 0; k < 3; k++) {
            const float *q = (const float *)((const char *)uv + (size_t)idx[i + k] * stride);
            t.uv[k * 2] = T[0] * q[0] + T[1] * q[1] + T[2] * q[2] + T[3] * q[3];
            t.uv[k * 2 + 1] = T[4] * q[0] + T[5] * q[1] + T[6] * q[2] + T[7] * q[3];
        }
        t.mask = mask; t.wrap = wrap;
        *c = t;
    }
}
void rt_vk_add(const float *M, float ox, float oy, const float *pos, int stride, uint32_t nv, const uint32_t *idx, uint32_t ni, const RtCut *cut,
               const float *dif, uint32_t base, uint32_t emit) {
    if (R.state <= 0) return;
    Slot *s = &R.s[R.cur];
    if (!R.nv && !slot_ready(s)) return;
    uint32_t mi = 0;
    if (cut) {
        for (mi = R.nmask; mi > 0 && R.mask_of[mi - 1] != cut->mask; mi--) {}
        if (!mi) {
            if (R.nmask == MAX_MASKS) { R.dropped++; return; }
            memcpy((char *)s->cmask.p + R.nmask * 512, cut->mask, 512);
            R.mask_of[R.nmask++] = cut->mask; mi = R.nmask;
        }
        mi--;
        if (R.nc + ni / 3 > MAX_CUT) { R.dropped++; return; }
    }
    if (R.nv + nv > MAX_VERTS || R.ni + ni > MAX_IDX) { R.dropped++; return; }
    const float x0 = M[0] + ox * M[12], x1 = M[1] + ox * M[13], x2 = M[2] + ox * M[14], x3 = M[3] + ox * M[15];
    const float y0 = M[4] + oy * M[12], y1 = M[5] + oy * M[13], y2 = M[6] + oy * M[14], y3 = M[7] + oy * M[15];
    float (*pt)[3] = R.vtx + R.nv;
    RtVtx vj = { pt, pos, stride, nv, { { x0, x1, x2, x3 }, { y0, y1, y2, y3 }, { M[12], M[13], M[14], M[15] } } };
    RigRt *rig = g_rig_job ? &g_rig_job->rt : NULL;      /* an item whose vertices are made later (rig.h) */
    if (rig) { rig->on = 1; rig->pt = pt; memcpy(rig->m, vj.m, sizeof vj.m); }
    else if (nv >= 1000) gpu_par_small(vtx_part, &vj, 8); else vtx_part(&vj, 0, 1);
    uint32_t *d = cut ? R.cidx + R.nc * 3 : R.idx + R.ni, vb = R.nv;
    R.nv += nv; R.draws++;
    if (cut) ni -= ni % 3;
    if (!rig) for (uint32_t i = 0; i < ni; i++) d[i] = idx[i] + vb;
    uint32_t *co = R.col + (cut ? MAX_IDX / 3 + R.nc : R.ni / 3) * 2;  /* rt_light.comp: 0xBBGGRR | light it sends << 24, then its normal */
    if (emit) R.glow += ni / 3;
    const float bc[3] = { (float)(base >> 16 & 255), (float)(base >> 8 & 255), (float)(base & 255) };
    RtJob j = { pt, idx, co, dif, stride, ni / 3, emit, { bc[0], bc[1], bc[2] } };
    if (rig) {
        rig->d = d; rig->vb = vb; rig->co = co; rig->emit = emit; memcpy(rig->bc, bc, sizeof bc);
        if (cut) { rig->cut = R.ctri + R.nc; memcpy(rig->T, cut->T, sizeof cut->T); rig->mask = mi; rig->wrap = (uint32_t)cut->wrap; R.nc += ni / 3; }
        else R.ni += ni;
        return;
    }
    if (ni >= 1500) gpu_par_small(add_part, &j, 8); else add_part(&j, 0, 1);
    if (!cut) { R.ni += ni; return; }
    cut_tris(R.ctri + R.nc, cut->uv, stride, cut->T, idx, ni, mi, (uint32_t)cut->wrap);
    R.nc += ni / 3;
}
/* rig_part: the triangles of one item, in the place rt_vk_add took for them */
void rt_vk_rig(const RigRt *r, const RigV *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    RtVtx vj = { r->pt, v->p, sizeof *v, nv, {{0}} }; memcpy(vj.m, r->m, sizeof vj.m);
    vtx_part(&vj, 0, 1);
    if (r->cut) ni -= ni % 3;
    for (uint32_t i = 0; i < ni; i++) r->d[i] = idx[i] + r->vb;
    RtJob j = { r->pt, idx, r->co, v->c, sizeof *v, ni / 3, r->emit, { r->bc[0], r->bc[1], r->bc[2] } };
    add_part(&j, 0, 1);
    if (r->cut) cut_tris(r->cut, v->uv, sizeof *v, r->T, idx, ni, r->mask, r->wrap);
}

ID3D11RenderTargetView *rt_vk_gbuf(int w, int h) {
    if (R.state <= 0) return NULL;
    if (R.w != w || R.h != h) {
        for (int i = 0; i < SLOTS; i++) if (!slot_ready(&R.s[i])) return NULL;
        if (R.g_rtv) ID3D11RenderTargetView_Release(R.g_rtv);
        if (R.r_srv) ID3D11ShaderResourceView_Release(R.r_srv);
        if (R.w_rtv) ID3D11RenderTargetView_Release(R.w_rtv);
        if (R.w_srv) ID3D11ShaderResourceView_Release(R.w_srv);
        R.g_rtv = R.w_rtv = NULL; R.r_srv = R.w_srv = NULL; R.w = R.h = 0;
        vkd_shared_free(&R.g); vkd_shared_free(&R.r); vkd_shared_free(&R.wt);
        if (!vkd_shared_make(&R.g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, RT_BIND, VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT) ||
            !vkd_shared_make(&R.wt, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, RT_BIND, VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT) ||
            !vkd_shared_make(&R.r, w, h, DXGI_FORMAT_R32G32B32A32_UINT, RT_BIND, VK_FORMAT_R32G32B32A32_UINT, VK_IMAGE_USAGE_STORAGE_BIT)) {
            fail("shared textures", 0);
            return NULL;
        }
        ID3D11Device_CreateRenderTargetView(g_vkd.dev, (ID3D11Resource *)R.g.tex, NULL, &R.g_rtv);
        ID3D11Device_CreateShaderResourceView(g_vkd.dev, (ID3D11Resource *)R.r.tex, NULL, &R.r_srv);
        ID3D11Device_CreateRenderTargetView(g_vkd.dev, (ID3D11Resource *)R.wt.tex, NULL, &R.w_rtv);
        ID3D11Device_CreateShaderResourceView(g_vkd.dev, (ID3D11Resource *)R.wt.tex, NULL, &R.w_srv);
        static const float zero[4] = {0, 0, 0, 0};            /* no water until rt_vk_water's caller draws some */
        if (R.w_rtv) ID3D11DeviceContext_ClearRenderTargetView(g_vkd.ctx, R.w_rtv, zero);
        R.w = w; R.h = h; R.fresh = 1;
        LOG("[rt] shared textures %dx%d\n", w, h);
    }
    return R.g_rtv;
}

ID3D11RenderTargetView *rt_vk_water(int w, int h) { return rt_vk_gbuf(w, h) ? R.w_rtv : NULL; }
ID3D11ShaderResourceView *rt_vk_water_srv(void) { return R.state > 0 ? R.w_srv : NULL; }

/* Grow an acceleration structure and its buffer when this frame needs more. */
static int as_fit(Buf *b, VkAccelerationStructureKHR *as, VkAccelerationStructureTypeKHR type, VkDeviceSize need) {
    if (*as && b->size >= need) return 1;
    if (*as) { pDestroyAccelerationStructureKHR(g_vkd.vk, *as, NULL); *as = VK_NULL_HANDLE; }
    if (!buf_make(b, need + need / 2, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0)) return 0;
    VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = b->b; ci.size = b->size; ci.type = type;
    VK(pCreateAccelerationStructureKHR(g_vkd.vk, &ci, NULL, as));
    return 1;
}

static void image_barriers(VkCommandBuffer cb, int acquire) {
    VkImageMemoryBarrier m[3];
    for (int i = 0; i < 3; i++) {          /* 0 = normals + depth (read), 1 = result (written), 2 = water rays (read, then the hits' colours written) */
        int undef = acquire && R.fresh && i == 1;
        memset(&m[i], 0, sizeof m[i]);
        m[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        m[i].oldLayout = undef ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
        m[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        m[i].srcQueueFamilyIndex = undef ? VK_QUEUE_FAMILY_IGNORED : acquire ? VK_QUEUE_FAMILY_EXTERNAL : g_vkd.qf;
        m[i].dstQueueFamilyIndex = undef ? VK_QUEUE_FAMILY_IGNORED : acquire ? g_vkd.qf : VK_QUEUE_FAMILY_EXTERNAL;
        m[i].image = i == 1 ? R.r.img : i ? R.wt.img : R.g.img;
        m[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        m[i].subresourceRange.levelCount = m[i].subresourceRange.layerCount = 1;
        VkAccessFlags a = i == 1 ? VK_ACCESS_SHADER_WRITE_BIT : i ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
        if (acquire) m[i].dstAccessMask = a; else m[i].srcAccessMask = a;
    }
    /* acquire: the same stage as the semaphore wait, so the barrier cannot run before D3D11's signal */
    pCmdPipelineBarrier(cb, acquire ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        acquire ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 3, m);
    if (acquire) R.fresh = 0;
}

static void log_slot(Slot *s) {   /* the numbers of the slot's last trace (its fence is done) */
    uint64_t t[3];
    if (pGetQueryPoolResults(g_vkd.vk, s->q, 0, 3, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    const uint32_t *c = (const uint32_t *)s->stats.p;
    double k = c[0] ? 100.0 / c[0] : 0;
    LOG("[rt] f%u: %u triangles (cut-outs included), build %.2f ms, rays %.2f ms; camera rays: %.1f%% hit, %.1f%% within 1%% of the depth, "
        "%.1f%% within 5%%, %.1f%% nearer, %.1f%% farther\n", R.frame, s->tris, (double)(t[1] - t[0]) * g_vkd.ts_ns / 1e6,
        (double)(t[2] - t[1]) * g_vkd.ts_ns / 1e6, c[1] * k, c[2] * k, c[3] * k, c[4] * k, c[5] * k);
}

ID3D11ShaderResourceView *rt_vk_trace(const RtParams *p) {
    if (R.state <= 0 || !R.r_srv || R.ni < 3) return NULL;
    Slot *s = &R.s[R.cur];
    struct { float cam[4], sz[4], par[4], ao[4], lp[16][4], ls[16][4], sun[4], sun2[4], gi2[4], gi3[4], lc[16][4]; } *u = s->ubo.p;
    int log = R.log && R.frame % 300 == 299, check = log || p->check;       /* every 300 frames: alignment check and timings */
    memcpy(u->cam, p->cam, 16); memcpy(u->sz, p->sz, 16);
    static const struct { int lights, rays, ao, gi; } q_max[3] = {{16, 16, 64, 16}, {8, 2, 3, 2}, {4, 1, 2, 1}};
#define CAP(v, m) (float)((v) < (m) ? (v) : (m))
    u->par[0] = p->step; u->par[1] = p->k; u->par[2] = CAP(p->nlights, q_max[R.level].lights); u->par[3] = CAP(p->rays, q_max[R.level].rays);
    u->ao[0] = p->ao_rad; u->ao[1] = CAP(p->ao_rays, q_max[R.level].ao); u->ao[2] = (float)check; u->ao[3] = 0;
    memcpy(u->sun, p->sun, 16); u->sun2[0] = p->sun_reach; u->sun2[1] = p->refl_reach;
    u->sun2[2] = CAP(p->gi_rays, q_max[R.level].gi); u->sun2[3] = p->gi_reach;
    memcpy(u->lp, p->lp, sizeof u->lp); memcpy(u->ls, p->ls, sizeof u->ls); memcpy(u->lc, p->lc, sizeof u->lc);
    u->gi2[0] = p->gi_lamps; u->gi2[1] = (float)p->gi_split; u->gi2[2] = (float)(R.level && p->gi_bounces > 0 ? 1 : p->gi_bounces); u->gi2[3] = (float)p->gi_bsplit;
    u->gi3[0] = (float)p->gi_px; u->gi3[1] = (float)p->gi_py; u->gi3[2] = p->gi_shift; u->gi3[3] = (float)(p->gi_seed & 0xFFFF);
    memset(s->stats.p, 0, 64);
    s->tris = R.ni / 3 + R.nc;
    {
        const size_t c0 = MAX_IDX / 3 * 8ull;
        RtCopy j = {{ { s->vtx.p, (char *)R.vtx, R.nv * 12ull }, { s->idx.p, (char *)R.idx, R.ni * 4ull }, { s->cidx.p, (char *)R.cidx, R.nc * 12ull }, { s->ctri.p, (char *)R.ctri, R.nc * sizeof(CutTri) },
                      { s->col.p, (char *)R.col, R.ni / 3 * 8ull }, { (char *)s->col.p + c0, (char *)R.col + c0, R.nc * 8ull } }};
        gpu_par_small(slot_part, &j, 16);
    }

    /* the vertices are (x * w, y * w, w) in guest pixels: the instance matrix is the inverse projection */
    VkAccelerationStructureInstanceKHR in;
    memset(&in, 0, sizeof in);
    in.transform.matrix[0][0] = 1 / p->cam[0]; in.transform.matrix[0][2] = -p->cam[2] / p->cam[0];
    in.transform.matrix[1][1] = 1 / p->cam[1]; in.transform.matrix[1][2] = -p->cam[3] / p->cam[1];
    in.transform.matrix[2][2] = 1;
    in.mask = 0xFF; in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;

    VkAccelerationStructureGeometryKHR g[3];         /* solid triangles, cut-out triangles, the instance */
    VkAccelerationStructureBuildGeometryInfoKHR bi[2];
    VkAccelerationStructureBuildSizesInfoKHR bs[2];
    VkAccelerationStructureBuildRangeInfoKHR br[3] = {{R.ni / 3}, {R.nc}, {1}};
    const uint32_t counts[3] = {R.ni / 3, R.nc, 1};
    memset(g, 0, sizeof g); memset(bi, 0, sizeof bi); memset(bs, 0, sizeof bs);
    for (int i = 0; i < 2; i++) {
        bi[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        bi[i].type = i ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        bi[i].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
        bi[i].geometryCount = i ? 1 : 2; bi[i].pGeometries = &g[i * 2];
        bs[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    }
    for (int i = 0; i < 3; i++) g[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    g[0].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; g[0].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    VkAccelerationStructureGeometryTrianglesDataKHR *t = &g[0].geometry.triangles;
    t->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t->vertexFormat = VK_FORMAT_R32G32B32_SFLOAT; t->vertexData.deviceAddress = s->vtx.a; t->vertexStride = 12; t->maxVertex = R.nv - 1;
    t->indexType = VK_INDEX_TYPE_UINT32; t->indexData.deviceAddress = s->idx.a;
    g[1] = g[0]; g[1].flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
    g[1].geometry.triangles.indexData.deviceAddress = s->cidx.a;
    g[2].geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    g[2].geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    g[2].geometry.instances.data.deviceAddress = s->inst.a;
    for (int i = 0; i < 2; i++)
        pGetAccelerationStructureBuildSizesKHR(g_vkd.vk, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi[i], &counts[i * 2], &bs[i]);
    if (!as_fit(&s->blas_b, &s->blas, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, bs[0].accelerationStructureSize) ||
        !as_fit(&s->tlas_b, &s->tlas, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, bs[1].accelerationStructureSize)) return NULL;
    VkDeviceSize sc = bs[0].buildScratchSize > bs[1].buildScratchSize ? bs[0].buildScratchSize : bs[1].buildScratchSize;
    if (s->scratch.size < sc + g_vkd.scratch_align &&
        !buf_make(&s->scratch, sc + sc / 2 + g_vkd.scratch_align, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0)) return NULL;
    VkAccelerationStructureDeviceAddressInfoKHR ad = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, s->blas};
    in.accelerationStructureReference = pGetAccelerationStructureDeviceAddressKHR(g_vkd.vk, &ad);
    memcpy(s->inst.p, &in, sizeof in);
    for (int i = 0; i < 2; i++) {
        bi[i].dstAccelerationStructure = i ? s->tlas : s->blas;
        bi[i].scratchData.deviceAddress = (s->scratch.a + g_vkd.scratch_align - 1) & ~(g_vkd.scratch_align - 1);
    }

    VkWriteDescriptorSetAccelerationStructureKHR wa = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, NULL, 1, &s->tlas};
    VkDescriptorImageInfo im[3] = {{VK_NULL_HANDLE, R.g.view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, R.r.view, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, R.wt.view, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bf[5] = {{s->ubo.b, 0, VK_WHOLE_SIZE}, {s->stats.b, 0, VK_WHOLE_SIZE}, {s->ctri.b, 0, VK_WHOLE_SIZE}, {s->cmask.b, 0, VK_WHOLE_SIZE},
                                    {s->col.b, 0, VK_WHOLE_SIZE}};
    static const VkDescriptorType dt[9] = {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    VkWriteDescriptorSet wd[9];
    memset(wd, 0, sizeof wd);
    for (int i = 0; i < 9; i++) {
        wd[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wd[i].dstSet = s->set; wd[i].dstBinding = i;
        wd[i].descriptorCount = 1; wd[i].descriptorType = dt[i];
        if (i == 0) wd[i].pNext = &wa; else if (i < 3) wd[i].pImageInfo = &im[i - 1]; else if (i == 7) wd[i].pImageInfo = &im[2]; else wd[i].pBufferInfo = &bf[i == 8 ? 4 : i - 3];
    }
    pUpdateDescriptorSets(g_vkd.vk, 9, wd, 0, NULL);

    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (pResetCommandBuffer(s->cb, 0) != VK_SUCCESS || pBeginCommandBuffer(s->cb, &cbi) != VK_SUCCESS) { fail("command buffer", 0); return NULL; }
    pCmdResetQueryPool(s->cb, s->q, 0, 3);
    pCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s->q, 0);
    for (int i = 0; i < 2; i++) {
        const VkAccelerationStructureBuildRangeInfoKHR *rp = &br[i * 2];
        pCmdBuildAccelerationStructuresKHR(s->cb, 1, &bi[i], &rp);
        const VkAccessFlags rw = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, rw, i ? VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR : rw};
        pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                            i ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    pCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s->q, 1);
    image_barriers(s->cb, 1);
    pCmdBindPipeline(s->cb, VK_PIPELINE_BIND_POINT_COMPUTE, R.pipe);
    pCmdBindDescriptorSets(s->cb, VK_PIPELINE_BIND_POINT_COMPUTE, R.pl, 0, 1, &s->set, 0, NULL);
    pCmdDispatch(s->cb, (R.w + 7) / 8, (R.h + 7) / 8, 1);
    image_barriers(s->cb, 0);
    VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    pCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
    pCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s->q, 2);
    if (pEndCommandBuffer(s->cb) != VK_SUCCESS) { fail("command buffer", 1); return NULL; }

    /* D3D11 (normals) -> Vulkan (rays) -> D3D11 (light pass), all on the GPU timeline */
    uint64_t go = ++g_vkd.value, done = ++g_vkd.value;
    if (FAILED(g_vkd.ctx4->lpVtbl->Signal(g_vkd.ctx4, g_vkd.fence, go))) { fail("D3D11 fence signal", 0); return NULL; }
    ID3D11DeviceContext_Flush(g_vkd.ctx);
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1, &go, 1, &done};
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 1, &g_vkd.sem, &ws, 1, &s->cb, 1, &g_vkd.sem};
    pResetFences(g_vkd.vk, 1, &s->fence);
    VkResult r = vkd_submit(1, &si, s->fence);
    if (r != VK_SUCCESS) { fail("vkQueueSubmit", r); return NULL; }   /* D3D11 does not wait: nothing would signal */
    s->busy = 1;
    if (FAILED(g_vkd.ctx4->lpVtbl->Wait(g_vkd.ctx4, g_vkd.fence, done))) { fail("D3D11 fence wait", 0); return NULL; }
    if (log && slot_ready(s)) {
        log_slot(s);
        LOG("[rt] f%u: %u draws, %u vertices, %u draws dropped, %u triangles send light\n", R.frame, R.draws, R.nv, R.dropped, R.glow);
    }
    R.cur = (R.cur + 1) % SLOTS;
    R.nv = R.ni = R.nc = R.nmask = R.draws = R.glow = 0;
    return R.state > 0 ? R.r_srv : NULL;
}

void rt_vk_frame(uint32_t frame_no) { R.frame = frame_no; R.nv = R.ni = R.nc = R.nmask = R.draws = R.dropped = R.glow = 0; }
#endif
