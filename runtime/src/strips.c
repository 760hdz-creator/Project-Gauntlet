/* The vertex loop of the game's model drawing (sDrawGeom A5F30, x86 at A6590..A6BE0) as native code: 70,000 vertices a frame in the
 * Tower with a wide view. Same operations in the same order as the original (x87 work in double, results stored as float), so every
 * record comes out the same to the bit. lift.py SOURCE_PATCHES calls gt_verts at L_000A658E, once per packet of vertices.
 * GT_VERTS=0: off (to compare); 2: the original runs and every record is compared with ours. */
#include "x86rt.h"
#include "rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma STDC FP_CONTRACT OFF

#define RECS 0x14ECE8u      /* +0 colour RGBA, +4 UV, +C UV 3 and 4, +14 position, +20 strip break, +21 winding */
static uint8_t chk_buf[0x24 * 4096];
static uint32_t chk_n, n_same, n_bad, n_long, n_calls;

static inline uint8_t low8(float f) {     /* B7CAC: toward zero, 64 bits */
    double v = f;
    if (v > -2147483648.0 && v < 2147483648.0) return (uint8_t)(int32_t)v;
    return (uint8_t)FISTT64(v);
}

/* e = the function's esp, n = vertices of this packet. 1 = done */
int gt_verts(uint32_t e, uint32_t n) {
    static int mode = -1;
    if (mode < 0) { const char *s = getenv("GT_VERTS"); mode = s && *s ? atoi(s) : 1; }
    chk_n = 0;
    if (!mode || !n) return 0;
    n_calls++;
    /* texture coordinates made from the normal (shiny things): the original */
    if (RD8(0x150921u) || n > 4096) { n_long++; return 0; }
    const uint8_t *uvp = g_mem + RD32(e + 0x68u) - 6, *nrm = g_mem + RD32(e + 0x5Cu), *pos = g_mem + RD32(e + 0x20u) - 2, *cp = RD32(e + 0x64u) ? g_mem + RD32(e + 0x64u) : NULL;
    const uint32_t uvt = RD32(e + 0x98u), post = RD32(e + 0x94u), uvs = RD32(e + 0x60u), poss = RD32(e + 0x54u);
    const uint32_t mark_lo = RD16(0x150940u), mark_hi = RD16(0x12F94Cu); const int marked = RD8(e + 0x1Cu) != 0, full = RD8(0x150920u) != 0;
    const double one = RDF32(0x114574u), zero = RDF32(0x114578u), uvk = one / 32768.0, posk = one / 128.0, nk = RDF32(0x114C04u);
    const double su = RDF32(0x12F73Cu), sv = RDF32(0x12F740u), ou = RDF32(0x12F74Cu), ov = RDF32(0x12F750u), zoff = (double)RDF32(0x14ECC8u) * (double)RDF32(0x115028u);
    const uint32_t lights = RD32(0x150924u); const int nl = (int)RD32(0x150928u);
    float M[12], lx = RDF32(0x150B10u), ly = RDF32(0x150B20u), lz = RDF32(0x150B30u), lc[4], amb[4], uv[4], vc[3];
    memcpy(M, g_mem + 0x150B50u, 48); memcpy(lc, g_mem + 0x150AD0u, 16); memcpy(amb, g_mem + 0x150B00u, 16);
    memcpy(uv, g_mem + e + 0x24u, 16); memcpy(vc, g_mem + e + 0xDCu, 12);          /* a packet may use what the one before left */
    uint8_t wind = RD8(e + 0x17u), *o = mode == 2 ? chk_buf : g_mem + RECS;
    for (uint32_t i = 0; i < n; i++, o += 0x24, uvp += uvs, pos += poss, nrm += 2) {
        if (uvt == 0x6D) { uint16_t t[4]; memcpy(t, uvp, 8); for (int k = 0; k < 4; k++) uv[k] = t[k]; }
        else if (uvt == 0x66) { uv[0] = uvp[0]; uv[1] = uvp[1]; }
        else { uint16_t t[2]; memcpy(t, uvp, 4); uv[0] = t[0]; uv[1] = t[1]; }
        for (int k = 0; k < 4; k++) uv[k] = (float)(uvk * uv[k]);
        uint16_t w; memcpy(&w, nrm, 2);
        float nn[3] = { (float)(((int)(w & 31) - 15) * nk), (float)(((int)(w >> 5 & 31) - 15) * nk), (float)(((int)(w >> 10 & 31) - 15) * nk) };
        if (cp) { uint16_t q; memcpy(&q, cp, 2); cp += 2; vc[0] = (float)((q & 31) << 3); vc[1] = (float)(q >> 2 & 0xF8); vc[2] = (float)(q >> 7 & 0xF8); }
        uv[1] = (float)(uv[1] * sv + ov); uv[0] = (float)(uv[0] * su + ou);
        float p[3], x[3], c[4];
        if (post == 0x69) { int16_t t[3]; memcpy(t, pos, 6); for (int k = 0; k < 3; k++) p[k] = t[k]; }
        else if (post == 0x6A) for (int k = 0; k < 3; k++) p[k] = (int8_t)pos[k];
        else { int32_t t[3]; memcpy(t, pos, 12); for (int k = 0; k < 3; k++) p[k] = (float)t[k]; }
        for (int k = 0; k < 3; k++) p[k] = (float)(posk * p[k]);
        for (int k = 0; k < 3; k++) x[k] = (float)((double)p[2] * M[k * 4 + 2] + (double)p[1] * M[k * 4 + 1] + (double)p[0] * M[k * 4] + M[k * 4 + 3]);
        x[2] = (float)(x[2] - zoff);
        if (full) { memcpy(c, amb, 16); for (int k = 0; k < 3; k++) c[k] = (float)((double)c[k] * vc[k]); }
        else {
            double d = (double)nn[2] * lz + (double)nn[1] * ly + (double)nn[0] * lx; float s = (float)d;
            if (d < zero) s = 0; else if (s > one) s = 1;
            for (int k = 0; k < 4; k++) { float t = (float)((double)s * lc[k]); c[k] = (float)((double)t + amb[k]); }
        }
        for (int k = 0; k < 3; k++) { if (c[k] < 0.0f) c[k] = 0; if (c[k] > 255.0f) c[k] = 255; }
        if (marked && i >= mark_lo && i < mark_hi) { c[0] = c[1] = c[2] = 0; c[3] = 255; }
        if (lights) {
            for (int j = 0; j < nl; j++) {
                float L[8], q[3]; memcpy(L, g_mem + lights + 32u * j, 32);
                for (int k = 0; k < 3; k++) q[k] = (float)((double)L[k] - p[k]);
                float s = (float)((double)q[2] * nn[2] + (double)q[1] * nn[1] + (double)q[0] * nn[0]);
                double dd = (double)q[2] * q[2] + (double)q[1] * q[1] + (double)q[0] * q[0]; float df = (float)dd;
                float a = (float)(one - dd * L[3]);
                if (!(s > zero) || !(a > zero)) continue;
                double t = (double)L[7] / df * a * s; s = (float)t;
                if (t > one) s = 1;
                for (int k = 0; k < 3; k++) { float g = (float)((double)s * L[4 + k]); c[k] = (float)((double)c[k] + g); }
            }
            for (int k = 0; k < 3; k++) { if (c[k] < 0.0f) c[k] = 0; if (c[k] > 255.0f) c[k] = 255; }
        }
        wind = wind == 0;
        for (int k = 0; k < 4; k++) o[k] = low8(c[k]);
        x[2] = -x[2];
        memcpy(o + 4, uv, 16); memcpy(o + 0x14, x, 12);
        o[0x20] = (uint8_t)(w >> 15); o[0x21] = wind;
    }
    if (mode == 2) { chk_n = n; return 0; }
    memcpy(g_mem + e + 0x24u, uv, 16); memcpy(g_mem + e + 0xDCu, vc, 12);
    gt_mark(RECS, n * 0x24u);
    return 1;
}

/* GT_VERTS=2: the original's records are done */
void gt_verts_done(void) {
    if (!chk_n) return;
    const uint8_t *g = g_mem + RECS, *h = chk_buf;
    for (uint32_t i = 0; i < chk_n; i++, g += 0x24, h += 0x24) {
        if (!memcmp(g, h, 0x22)) { n_same++; continue; }
        if (n_bad++ < 12) { char b[300]; int z = 0; for (int k = 0; k < 0x22; k++) z += snprintf(b + z, sizeof b - z, g[k] == h[k] ? "%02X " : "%02X/%02X ", g[k], h[k]);
            LOG("[verts] vertex %u of %u, original / ours: %s (full %u lights %u)\n", i, chk_n, b, RD8(0x150920u), RD32(0x150924u) ? RD32(0x150928u) : 0); }
    }
    chk_n = 0;
    static uint32_t said; if (n_same - said > 20000000u) { said = n_same; LOG("[verts] %u the same, %u different; %u of %u packets left to the original\n", n_same, n_bad, n_long, n_calls); }
}
