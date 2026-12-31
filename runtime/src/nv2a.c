/* NV2A register emulation for the recompiled XDK D3D library.
 * Only the D3D section's memory accesses reach here (lifter emits RD32X/WR32X there).
 * Registers default to RAM semantics (backed by the dummy HW range in guest memory);
 * the cases below override reads and writes where the driver waits on hardware.
 */
#include <stdlib.h>
#include <windows.h>
#include <string.h>
#include "rt.h"
#include "rb.h"
#include "kelvin.h"
#include "hdmesh.h"

#define NV_BASE         0xFD000000u
#define NV_SIZE         0x01000000u

#define NV_PMC_BOOT_0   0x000000u
#define NV_PTIMER_TIME0 0x009400u
#define NV_PTIMER_TIME1 0x009410u
#define NV_PFB_WBC      0x100410u     /* bit 16: write-back cache flush pending */
#define NV_USER_PUT     0x800040u     /* channel 0 DMA put (physical) */
#define NV_USER_GET     0x800044u     /* channel 0 DMA get (physical) */

static int nv_log = -1;
static uint8_t *seen;                 /* one bit per register dword, for first-touch logging */

static uint32_t *reg(uint32_t off) { return (uint32_t *)(g_mem + NV_BASE + (off & ~3u)); }

static void touch(uint32_t a, int write, uint32_t v) {
    if (nv_log < 0) {
        const char *e = getenv("GT_NVLOG");
        nv_log = e && *e && *e != '0';
        if (nv_log) seen = calloc(NV_SIZE / 32 + 1, 1);
    }
    if (!nv_log) return;
    uint32_t i = ((a - NV_BASE) & (NV_SIZE - 1)) >> 2;
    uint8_t bit = (uint8_t)(1u << (i & 7));
    if (nv_log > 1 || !(seen[i >> 3] & bit)) {
        if (nv_log == 1) seen[i >> 3] |= bit;
        LOG("[nv2a] %s %08X = %08X\n", write ? "W" : "R", a, v);
    }
}

/* ---- PGRAPH ---- */
static int pb_log = -1;
static uint32_t sub_class[8];          /* object handle bound to each subchannel */

#define NV_PRAMIN 0x700000u

/* Resolve an object handle through RAMHT (linear scan) to its PRAMIN instance offset; 0 if absent. */
static uint32_t ramht_lookup(uint32_t handle) {
    uint32_t ht = *reg(0x002210);
    uint32_t base = ((ht >> 4) & 0x1F) << 12, size = 0x1000u << ((ht >> 16) & 3);
    for (uint32_t e = base; e < base + size; e += 8)
        if (*reg(NV_PRAMIN + e) == handle && *reg(NV_PRAMIN + e + 4))
            return (*reg(NV_PRAMIN + e + 4) & 0xFFFF) << 4;
    return 0;
}

/* Base physical address of a DMA context object, by handle. */
static uint32_t dma_base(uint32_t handle) {
    uint32_t inst = ramht_lookup(handle);
    if (!inst) { LOG("[pb] DMA handle %X not in RAMHT\n", handle); return 0; }
    uint32_t w0 = *reg(NV_PRAMIN + inst), w2 = *reg(NV_PRAMIN + inst + 8);
    if (pb_log) LOG("[pb] DMA %X inst %X: %08X %08X %08X\n", handle, inst, w0, *reg(NV_PRAMIN + inst + 4), w2);
    static int dumped;
    if (pb_log && !dumped++) {
        for (uint32_t e = 0; e < 0x1000; e += 8)
            if (*reg(NV_PRAMIN + e + 4)) LOG("[pb] ramht %03X: %08X %08X\n", e, *reg(NV_PRAMIN + e), *reg(NV_PRAMIN + e + 4));
        for (uint32_t o = 0x1000; o < 0x20000; o += 16)
            if (*reg(NV_PRAMIN + o)) LOG("[pb] inst %05X: %08X %08X %08X %08X\n", o, *reg(NV_PRAMIN + o), *reg(NV_PRAMIN + o + 4),
                                         *reg(NV_PRAMIN + o + 8), *reg(NV_PRAMIN + o + 12));
    }
    return ((w2 & 0xFFFFF000u) | (w0 >> 20)) & 0x03FFFFFF;
}

/* Kelvin state the "GPU" acts on. */
static uint32_t k_dma_semaphore, k_semaphore_offset;
uint32_t g_kreg[0x800];
RB_KEEP uint32_t g_kreg_gen;                   /* counts changes of the drawing state (gpu_d3d11.c: again) */

uint32_t nv2a_dma_base(uint32_t handle) {
    static uint32_t cache_h[16], cache_b[16];
    static int n;
    for (int i = 0; i < n; i++) if (cache_h[i] == handle) return cache_b[i];
    uint32_t b = dma_base(handle);
    if (n < 16) { cache_h[n] = handle; cache_b[n] = b; n++; }
    LOG("[pb] DMA handle %X base %08X\n", handle, b);
    return b;
}

/* ---- vertex fetch and primitive assembly ---- */
static float k_cur[16][4];             /* current (inline) attribute values for disabled arrays */
static uint32_t k_prim;                /* NV097_SET_BEGIN_END op, 0 = outside begin/end */
static KVertex *kv; static uint32_t kv_n, kv_cap;
static uint32_t *ki; static uint32_t ki_n, ki_cap;
static uint32_t *kelem; static uint32_t kelem_n, kelem_cap;   /* ARRAY_ELEMENT indices */

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t sz) {
    if (need <= *cap) return p;
    uint32_t c = *cap ? *cap : 1024;
    while (c < need) c *= 2;
    if (g_rb) { void *q = malloc(c * sz); if (q && p) memcpy(q, p, *cap * sz); p = q; }   /* the old one may come back with a saved state */
    else p = realloc(p, c * sz);
    if (!p) rt_fatal("nv2a: out of memory");
    *cap = c;
    return p;
}

static float s16n(int16_t v) { float f = v / 32767.0f; return f < -1.f ? -1.f : f; }

/* What the vertices of one draw call share: the arrays in use, and a vertex with everything else filled in. */
static struct { int n; struct { uint32_t a, type, size, stride, base; } at[16]; KVertex v; } k_plan;

static void fetch_plan(void) {
    k_plan.n = 0;
    for (int a = 0; a < 16; a++) {
        uint32_t fmt = KREG(K_VTX_FORMAT + a * 4), size = (fmt >> 4) & 0xF;
        float *o = k_plan.v.a[a];
        if (!size) { memcpy(o, k_cur[a], 16); continue; }
        uint32_t off = KREG(0x1720 + a * 4);
        o[0] = o[1] = o[2] = 0; o[3] = 1;
        int i = k_plan.n++;
        k_plan.at[i].a = a; k_plan.at[i].type = fmt & 0xF; k_plan.at[i].size = size; k_plan.at[i].stride = fmt >> 8;
        k_plan.at[i].base = nv2a_dma_base(KREG((off & 0x80000000u) ? K_DMA_VERTEX_B : K_DMA_VERTEX_A)) + (off & 0x7FFFFFFF);
    }
}

static void fetch_vertex(uint32_t index, KVertex *out) {
    *out = k_plan.v;
    for (int k = 0; k < k_plan.n; k++) {
        uint32_t a = k_plan.at[k].a, type = k_plan.at[k].type, size = k_plan.at[k].size;
        float *o = out->a[a];
        uint32_t p = (k_plan.at[k].base + index * k_plan.at[k].stride) & 0x03FFFFFF;
        switch (type) {
        case 0:  /* UB_D3D: D3DCOLOR (B,G,R,A bytes) -> R,G,B,A */
            o[0] = RD8(p + 2) / 255.f; o[1] = RD8(p + 1) / 255.f; o[2] = RD8(p) / 255.f; o[3] = RD8(p + 3) / 255.f;
            if (size < 4) o[3] = 1;
            break;
        case 4:  /* UB_OGL */
            for (uint32_t i = 0; i < size && i < 4; i++) o[i] = RD8(p + i) / 255.f;
            break;
        case 1:  /* S1: signed normalized short */
            for (uint32_t i = 0; i < size && i < 4; i++) o[i] = s16n((int16_t)RD16(p + 2 * i));
            break;
        case 5:  /* S32K: short */
            for (uint32_t i = 0; i < size && i < 4; i++) o[i] = (float)(int16_t)RD16(p + 2 * i);
            break;
        case 2:  /* F */
            for (uint32_t i = 0; i < size && i < 4; i++) { uint32_t u = RD32(p + 4 * i); memcpy(&o[i], &u, 4); }
            break;
        case 6: { /* CMP: 11:11:10 signed normalized */
            uint32_t v = RD32(p);
            o[0] = ((int32_t)(v << 21) >> 21) / 1023.f;
            o[1] = ((int32_t)(v << 10) >> 21) / 1023.f;
            o[2] = ((int32_t)v >> 22) / 511.f;
            break;
        }
        default: {
            static int warned;
            if (!warned++) LOG("[pb] vertex attribute %d: unknown type %u\n", a, type);
            break;
        }
        }
    }
}

/* Append indices for a primitive segment of n vertices starting at vertex b. */
static void assemble(uint32_t prim, uint32_t b, uint32_t n) {
    ki = grow(ki, &ki_cap, ki_n + n * 6 + 8, 4);
    uint32_t *o = ki + ki_n;
    switch (prim) {
    case 1: case 2: case 5: for (uint32_t i = 0; i < n; i++) *o++ = b + i; break;          /* points, lines, tris */
    case 3: case 4:                                                                       /* line loop / strip */
        for (uint32_t i = 0; i + 1 < n; i++) { *o++ = b + i; *o++ = b + i + 1; }
        if (prim == 3 && n > 2) { *o++ = b + n - 1; *o++ = b; }
        break;
    case 6:                                                                               /* triangle strip */
        for (uint32_t i = 0; i + 2 < n; i++) {
            if (i & 1) { *o++ = b + i + 1; *o++ = b + i; } else { *o++ = b + i; *o++ = b + i + 1; }
            *o++ = b + i + 2;
        }
        break;
    case 7: case 10:                                                                      /* fan, polygon */
        for (uint32_t i = 1; i + 1 < n; i++) { *o++ = b; *o++ = b + i; *o++ = b + i + 1; }
        break;
    case 8:                                                                               /* quads */
        for (uint32_t i = 0; i + 3 < n; i += 4) {
            *o++ = b + i; *o++ = b + i + 1; *o++ = b + i + 2;
            *o++ = b + i; *o++ = b + i + 2; *o++ = b + i + 3;
        }
        break;
    case 9:                                                                               /* quad strip */
        for (uint32_t i = 0; i + 3 < n; i += 2) {
            *o++ = b + i; *o++ = b + i + 1; *o++ = b + i + 3;
            *o++ = b + i; *o++ = b + i + 3; *o++ = b + i + 2;
        }
        break;
    default: break;
    }
    ki_n = (uint32_t)(o - ki);
}

static void draw_arrays(uint32_t data) {
    if (g_rb_fast) return;
    uint32_t start = data & 0xFFFFFF, n = (data >> 24) + 1;
    kv = grow(kv, &kv_cap, kv_n + n, sizeof(KVertex));
    uint32_t b = kv_n;
    fetch_plan();
    for (uint32_t i = 0; i < n; i++) fetch_vertex(start + i, &kv[kv_n++]);
    assemble(k_prim, b, n);
}

/* The strips of one object (sDrawGeom, A5F30) differ in their vertices only, yet the game takes each through its driver: lock the vertex
 * buffer, fences, push buffer commands, then our pusher and vertex fetch. The first strip of an object goes that way (it applies the state);
 * the ones after it are made here from the game's own vertex records and drawn at once (gt_strip, called at the start of A5D40).
 * A record has 0x24 bytes: +0 colour RGBA, +4 UV, +C second UV, +14 position, +20 strip break, +21 shader number.
 * GT_STRIPS=0: off (to compare); 2: the game's way, and our vertices are compared with what came out of it. */
static int strip_mode = -1, strip_ok, strip_uv2, strip_nouv2;
static struct { KVertex *v; uint32_t cap, n; int on; uint32_t same, bad, first, shader, dirty, plan; } strip_chk;
static void pfifo_kick(uint32_t put);

static void strip_make(uint32_t rec, uint32_t n, KVertex *o) {
    static float f255[256];
    if (f255[255] == 0) for (int i = 0; i < 256; i++) f255[i] = i / 255.f;
    for (uint32_t i = 0; i < n; i++, o++, rec += 0x24) {
        *o = k_plan.v;
        uint32_t c = RD32(rec), u;
        for (int k = 0; k < 4; k++) o->a[3][k] = f255[c >> (8 * k) & 255];
        for (int k = 0; k < 2; k++) { u = RD32(rec + 4 + 4 * k); memcpy(&o->a[9][k], &u, 4); }
        if (strip_uv2) for (int k = 0; k < 2; k++) { u = RD32(rec + 0xC + 4 * k); memcpy(&o->a[10][k], &u, 4); }
        else if (strip_nouv2) { o->a[10][0] = o->a[10][1] = o->a[10][2] = 0; o->a[10][3] = 1; }
        for (int k = 0; k < 3; k++) { u = RD32(rec + 0x14 + 4 * k); memcpy(&o->a[0][k], &u, 4); }
    }
}

/* are the arrays in use the ones strip_make fills? */
static int strip_plan(void) {
    int have = 0;
    for (int i = 0; i < k_plan.n; i++) {
        uint32_t a = k_plan.at[i].a, t = k_plan.at[i].type, z = k_plan.at[i].size;
        if (a == 0 && t == 2 && z == 3) have |= 1;
        else if (a == 3 && t == 0 && z == 4) have |= 2;
        else if (a == 9 && t == 2 && z == 2) have |= 4;
        else if (a == 10 && t == 2 && z == 2) have |= 8;
        else return 0;
    }
    /* the second UV is in the format but the game did not write it ([150910] != 1: it left what the buffer held before, and its texture is one
     * plain colour then): 0 here */
    strip_uv2 = RD32(0x150910u) == 1; strip_nouv2 = (have & 8) && !strip_uv2;
    return (have & 7) == 7 && (!strip_uv2 || (have & 8));
}

static void end_primitive(void) {
    if (strip_chk.on) {
        strip_chk.on = 0;
        if (strip_nouv2) for (uint32_t i = 0; i < kv_n; i++) kv[i].a[10][0] = kv[i].a[10][1] = 0;
        if (kv_n == strip_chk.n && !memcmp(kv, strip_chk.v, kv_n * sizeof *kv)) strip_chk.same++;
        else if (strip_chk.bad++ < 10) LOG("[strip] differs: %u vertices, expected %u\n", kv_n, strip_chk.n);
    }
    if (g_rb_fast) { kv_n = ki_n = kelem_n = 0; return; }   /* rollback: frames played again are not shown */
    if (kelem_n) {
        kv = grow(kv, &kv_cap, kv_n + kelem_n, sizeof(KVertex));
        uint32_t b = kv_n;
        fetch_plan();
        for (uint32_t i = 0; i < kelem_n; i++) fetch_vertex(kelem[i], &kv[kv_n++]);
        assemble(k_prim, b, kelem_n);
        kelem_n = 0;
    }
    if (ki_n) {
        int topo = k_prim <= 1 ? KTOPO_POINTS : k_prim <= 4 ? KTOPO_LINES : KTOPO_TRIS;
        if (g_hdm_tag == 3) for (uint32_t i = 0; i < kv_n; i++) for (int k = 0; k < 3; k++) kv[i].a[3][k] *= g_hdm_tone;   /* hditems.h, tone */
        if (g_hdm_tag && g_hdm_tag != 3) hdm_pb_draw(topo, kv, kv_n);   /* a body part an HD model replaces (hdmesh.c) */
        else gpu_draw(topo, kv, kv_n, ki, ki_n);
    }
    kv_n = ki_n = 0;
}

void gt_strip_begin(void) { strip_ok = 0; }
int gt_strip(uint32_t rec, uint32_t n) {   /* 1 = drawn */
    static uint32_t calls;
    if (strip_mode == 2 && ++calls % 1000000 == 0)
        LOG("[strip] waiting %08X: %u strips the same, %u different; the long way: %u first of an object, %u another shader or long, %u state waiting, %u other arrays\n",
            RD32(0xD0190u), strip_chk.same, strip_chk.bad, strip_chk.first, strip_chk.shader, strip_chk.dirty, strip_chk.plan);
    if (strip_mode < 0) { const char *e = getenv("GT_STRIPS"); strip_mode = e && *e ? atoi(e) : 1; }
    if (!strip_mode || (int32_t)n < 3) return 0;
    uint32_t dev = RD32(0xD0170u);
    if (!strip_ok) { strip_ok = 1; strip_chk.first++; return 0; }             /* first of the object: the long way */
    if (RD8(rec + 0x21) + 1u != RD32(0x150914u) || n > 256) { strip_chk.shader++; return 0; }
    if (RD32(0xD0190u) & 0x7FFFFF8Fu) { strip_chk.dirty++; return 0; }
    pfifo_kick(RD32(dev));                                                   /* what the game wrote so far comes first */
    if (k_prim || !strip_plan()) { strip_chk.plan++; return 0; }
    if (strip_mode == 2) {
        strip_chk.v = grow(strip_chk.v, &strip_chk.cap, n, sizeof(KVertex));
        strip_make(rec, n, strip_chk.v); strip_chk.n = n; strip_chk.on = 1;
        return 0;
    }
    kv = grow(kv, &kv_cap, n, sizeof(KVertex));
    strip_make(rec, n, kv); kv_n = n; ki_n = 0;
    assemble(6, 0, n);
    k_prim = 6; end_primitive(); k_prim = 0;
    return 1;
}

static void add_element(uint32_t index) {
    kelem = grow(kelem, &kelem_cap, kelem_n + 1, 4);
    kelem[kelem_n++] = index;
}

static void set_cur(int a, float x, float y, float z, float w) {
    k_cur[a][0] = x; k_cur[a][1] = y; k_cur[a][2] = z; k_cur[a][3] = w;
}
static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* Inline vertex data methods that set "current" attribute values. */
static void inline_attr(uint32_t method, uint32_t data) {
    if (method >= 0x1A00 && method < 0x1B00) {                 /* SET_VERTEX_DATA4F_M[16][4] */
        uint32_t a = (method - 0x1A00) >> 4, c = (method >> 2) & 3;
        k_cur[a][c] = u2f(data);
    } else if (method >= 0x1880 && method < 0x1900) {          /* SET_VERTEX_DATA2F_M[16][2] */
        uint32_t a = (method - 0x1880) >> 3, c = (method >> 2) & 1;
        k_cur[a][c] = u2f(data);
        if (c == 1) { k_cur[a][2] = 0; k_cur[a][3] = 1; }
    } else if (method >= 0x1940 && method < 0x1980) {          /* SET_VERTEX_DATA4UB[16] */
        uint32_t a = (method - 0x1940) >> 2;
        set_cur(a, (data & 0xFF) / 255.f, ((data >> 8) & 0xFF) / 255.f, ((data >> 16) & 0xFF) / 255.f, (data >> 24) / 255.f);
    } else if (method >= 0x1900 && method < 0x1940) {          /* SET_VERTEX_DATA2S[16] */
        uint32_t a = (method - 0x1900) >> 2;
        set_cur(a, (float)(int16_t)data, (float)(int16_t)(data >> 16), 0, 1);
    } else if (method == 0x156C) {                             /* SET_DIFFUSE_COLOR4UB (D3DCOLOR) */
        set_cur(3, ((data >> 16) & 0xFF) / 255.f, ((data >> 8) & 0xFF) / 255.f, (data & 0xFF) / 255.f, (data >> 24) / 255.f);
    } else if (method == 0x158C) {                             /* SET_SPECULAR_COLOR4UB */
        set_cur(4, ((data >> 16) & 0xFF) / 255.f, ((data >> 8) & 0xFF) / 255.f, (data & 0xFF) / 255.f, (data >> 24) / 255.f);
    } else if (method >= 0x1550 && method < 0x1560) {          /* SET_DIFFUSE_COLOR4F */
        k_cur[3][(method >> 2) & 3] = u2f(data);
    } else if (method >= 0x1570 && method < 0x1580) {          /* SET_SPECULAR_COLOR4F */
        k_cur[4][(method >> 2) & 3] = u2f(data);
    }
}

static int pb_frame = -1, pb_clears;   /* GT_PBFRAME=N: log methods between clear N and N+1 */

static void pgraph_method(uint32_t subch, uint32_t method, uint32_t data) {
    if (pb_frame < 0) { const char *e = getenv("GT_PBFRAME"); pb_frame = e ? atoi(e) : 0; }
    if (subch == 0 && method == 0x1D94) pb_clears++;
    if (pb_log || (pb_frame && (pb_clears == pb_frame || subch != 0)))
        LOG("[pb] sub%u %04X = %08X\n", subch, method, data);
    if (method == 0) { sub_class[subch] = data; return; }
    if (subch != 0) return;   /* subchannel 0 = Kelvin (3D) */
    /* 1500..1AFF: vertex arrays, vertex values, begin / end: what a draw is made of, not how it is drawn */
    if (g_kreg[method >> 2] != data && (method < 0x1500 || method >= 0x1B00) && method != 0x1D6C && method != 0x1D70) g_kreg_gen++;
    g_kreg[method >> 2] = data;
    if (method >= 0x1500 && method < 0x1B00 && method != 0x17FC && method != 0x1800 && method != 0x1808 &&
        method != 0x1810 && method != 0x1818 && (method < 0x1720 || method >= 0x17A0))
        inline_attr(method, data);
    switch (method) {
    case 0x17FC:                                                        /* SET_BEGIN_END */
        if (data == 0) end_primitive();
        else { kv_n = ki_n = kelem_n = 0; }
        k_prim = data;
        break;
    case 0x1810: draw_arrays(data); break;                              /* DRAW_ARRAYS */
    case 0x1800: add_element(data & 0xFFFF); add_element(data >> 16); break;   /* ARRAY_ELEMENT16 pair */
    case 0x1808: add_element(data); break;                              /* ARRAY_ELEMENT32 */
    case 0x1818: {                                                      /* INLINE_ARRAY */
        static int warned;
        if (!warned++) LOG("[pb] INLINE_ARRAY not implemented\n");
        break;
    }
    case 0x1D94: if (!g_rb_fast) gpu_clear(data); break;                                /* CLEAR_SURFACE */
    case 0x012C:                                                        /* FLIP_INCREMENT_WRITE */
        if (g_rb_fast) break;
        hdm_pb_flip();
        /* XDK Swap: 1D8C (scratch) holds the surface offset just completed */
        gpu_flip((nv2a_dma_base(KREG(K_DMA_COLOR)) + KREG(K_ZSTENCIL_CLEAR)) & 0x03FFFFFF);
        break;
    case 0x01A4: k_dma_semaphore = data; break;                         /* SET_CONTEXT_DMA_SEMAPHORE */
    case 0x1D6C: k_semaphore_offset = data; break;                      /* SET_SEMAPHORE_OFFSET */
    case 0x1D70: {                                                      /* BACK_END_WRITE_SEMAPHORE_RELEASE */
        uint32_t a = dma_base(k_dma_semaphore) + k_semaphore_offset;
        WR32(a, data);
        if (pb_log) LOG("[pb] semaphore %08X <- %X (dev %08X [34] %08X)\n", a, data, RD32(0xD0170), RD32(RD32(0xD0170) + 0x34));
        break;
    }
    default: break;
    }
}

/* rollback: commands the game wrote but did not start yet, at the end of a frame (they would be drawn with the next frame) */
void nv2a_rb_check(void) {
    static RB_KEEP int said; uint32_t dev = RD32(0xD0170u), put = dev ? RD32(dev) & 0x03FFFFFCu : 0, get = *reg(NV_USER_GET) & 0x03FFFFFCu;
    if (put != get && said < 5) { said++; LOG("[rb] %d bytes of drawing commands left at a frame end (put %08X get %08X)\n", (int)(put - get), put, get); for (uint32_t q = get; q < put && q < get + 64; q += 4) LOG("[rb]   %08X\n", RD32(q)); }
}

/* ---- PVIDEO overlay ---- */
static int ov_buffer;
static uint32_t ov_frames;

/* ---- PFIFO pusher: run the push buffer from GET to PUT ("infinitely fast" GPU) ---- */
static uint32_t pb_get, pb_ret;

static void pfifo_kick(uint32_t put) {
    if (pb_log < 0) { const char *e = getenv("GT_PBLOG"); pb_log = e && *e && *e != '0'; }
    put &= 0x03FFFFFC;
    uint32_t get = pb_get;
    for (int guard = 0; get != put; guard++) {
        if (guard > 4000000) { LOG("[pb] runaway push buffer at %08X (put %08X)\n", get, put); break; }
        if (get == g_hdm_next && !g_rb_fast) hdm_pb_event(get);
        uint32_t cmd = RD32(get);
        get += 4;
        if ((cmd & 0xE0000003) == 0x20000000) { get = cmd & 0x03FFFFFC; continue; }     /* old jump */
        if ((cmd & 3) == 1) { get = cmd & 0x03FFFFFC; continue; }                      /* jump */
        if ((cmd & 3) == 2) { pb_ret = get; get = cmd & 0x03FFFFFC; continue; }         /* call */
        if (cmd == 0x00020000) { get = pb_ret; continue; }                             /* return */
        uint32_t kind = cmd & 0xE0030003;
        if (kind != 0 && kind != 0x40000000) {
            LOG("[pb] bad command %08X at %08X, skipping to put\n", cmd, get - 4);
            get = put;
            break;
        }
        uint32_t method = cmd & 0x1FFC, subch = (cmd >> 13) & 7, count = (cmd >> 18) & 0x7FF;
        for (uint32_t i = 0; i < count; i++) {
            pgraph_method(subch, method, RD32(get));
            get += 4;
            if (!kind) method += 4;
        }
    }
    pb_get = get;
    *reg(NV_USER_GET) = get;
}

uint32_t mmio_read(uint32_t a, int size) {
    uint32_t v;
    sched_maybe_yield();   /* register polling loops */
    if (a == 0xFE820010u) {
        /* APU: free-running sample counter (48 kHz), polled by DSOUND init */
        sched_time_read();
        v = (uint32_t)(sched_now_100ns() * 48 / 10000) & ~3u;
    } else if (a < NV_BASE || a >= NV_BASE + NV_SIZE) {
        v = RD32(a);
        if (a < 0xFE800000u || a >= 0xFE880000u) LOG("[mmio] R%d %08X (non-NV2A)\n", size * 8, a);
    } else {
        uint32_t off = a - NV_BASE;
        switch (off & ~3u) {
        case NV_PMC_BOOT_0: v = 0x02A000A3; break;
        case 0x000100:                                    /* PMC_INTR_0: pending sources */
            v = (*reg(0x2100) & *reg(0x2140) ? 1u << 8 : 0) | (*reg(0x400100) & *reg(0x400140) ? 1u << 12 : 0) |
                (*reg(0x600100) & *reg(0x600140) ? 1u << 24 : 0);
            break;
        case NV_PTIMER_TIME0: sched_time_read(); v = (uint32_t)(sched_now_100ns() * 100) << 5; break;
        case NV_PTIMER_TIME1: v = (uint32_t)((sched_now_100ns() * 100) >> 27); break;
        case NV_PFB_WBC: v = *reg(off) &= ~0x10000u; break;
        /* the GPU is always idle: FIFO caches empty, pusher not busy */
        case 0x002400: v = *reg(off) | 0x10; break;       /* PFIFO_RUNOUT_STATUS: empty */
        case 0x003214: v = *reg(off) | 0x10; break;       /* CACHE1_STATUS: empty */
        case 0x003220: v = *reg(off) & ~0x10u; break;     /* CACHE1_DMA_PUSH: status idle */
        /* PVIDEO overlay (WMV playback): every queued buffer is consumed at once. The overlay
         * registers (0x8900+) keep their values for the host renderer. */
        case 0x008700: v = 0; break;                      /* PVIDEO_BUFFER: none in use */
        default: v = *reg(off); break;
        }
        touch(a, 0, v);
        v >>= (a & 3) * 8;
    }
    if (size == 1) return v & 0xFF;
    if (size == 2) return v & 0xFFFF;
    return v;
}

void mmio_write(uint32_t a, uint32_t v, int size) {
    if (a < NV_BASE || a >= NV_BASE + NV_SIZE) {
        if (a < 0xFE800000u || a >= 0xFE880000u) LOG("[mmio] W%d %08X = %08X (non-NV2A)\n", size * 8, a, v);
        if (size == 4) WR32(a, v); else if (size == 2) WR16(a, (uint16_t)v); else WR8(a, (uint8_t)v);
        return;
    }
    touch(a, 1, v);
    rb_hw_touch(a - NV_BASE);
    switch ((a - NV_BASE) & ~3u) {
    /* interrupt status registers: write 1 to clear */
    case 0x000100: return;  /* PMC_INTR_0 is derived */
    case 0x002100: case 0x009100: case 0x400100: case 0x600100:
        *reg(a - NV_BASE) &= ~(v << (a & 3) * 8);
        return;
    default: break;
    }
    if (size == 4) WR32(a, v); else if (size == 2) WR16(a, (uint16_t)v); else WR8(a, (uint8_t)v);
    switch ((a - NV_BASE) & ~3u) {
    case 0x600800: if (pb_frame > 0) LOG("[crtc] start %08X tid %lu\n", v, GetCurrentThreadId()); break;
    case NV_USER_PUT: { RB_TIC; pfifo_kick(v); RB_TOC(0); break; }
    case NV_USER_GET: pb_get = v & 0x03FFFFFC; break;
    case 0x008700:                                        /* PVIDEO_BUFFER: buffer queued for display */
        if (v & 0x01) ov_buffer = 0;
        if (v & 0x10) ov_buffer = 1;
        if (v & 0x11) ov_frames++;
        break;
    default: break;
    }
}

/* Overlay pictures queued since boot (hdmovie.c: the count at the time a movie file opens is its picture 0). */
uint32_t nv2a_overlay_count(void) { return ov_frames; }

/* PVIDEO overlay state for the renderer (registers at 0x8900+, two buffers). */
int nv2a_overlay(NvOverlay *o) {
    if (!ov_frames || (*reg(0x008704) & 1)) return 0;     /* nothing queued yet, or PVIDEO_STOP */
    int b = ov_buffer;
    uint32_t size_in = *reg(0x008928 + b * 4), fmt = *reg(0x008958 + b * 4);
    uint32_t pt_out = *reg(0x008948 + b * 4), size_out = *reg(0x008950 + b * 4);
    o->addr = (*reg(0x008900 + b * 4) + *reg(0x008920 + b * 4)) & 0x03FFFFFF;
    o->w = size_in & 0x7FF; o->h = (size_in >> 16) & 0x7FF;
    o->pitch = fmt & 0x1FFF;
    o->ox = pt_out & 0xFFF; o->oy = (pt_out >> 16) & 0xFFF;
    o->ow = size_out & 0xFFF; o->oh = (size_out >> 16) & 0xFFF;
    o->frames = ov_frames;
    static int logged;
    if (!logged++) LOG("[ovl] buffer %d addr %08X %ux%u pitch %u fmt %08X out %u,%u %ux%u\n", b, o->addr, o->w, o->h,
                       o->pitch, fmt, o->ox, o->oy, o->ow, o->oh);
    return o->w && o->h && o->pitch;
}

/* ---- interrupts ---- */
#define NV_PMC_INTR     0x000100u
#define NV_PCRTC_INTR   0x600100u
#define NV_PCRTC_INTR_EN 0x600140u
#define NV_GPU_IRQ      3

void nv2a_vblank(void) {
    if (!g_rb_fast) gpu_vblank();
    *reg(NV_PCRTC_INTR) |= 1;
    if (*reg(NV_PCRTC_INTR_EN) & 1) kernel_raise_irq(NV_GPU_IRQ);
}
