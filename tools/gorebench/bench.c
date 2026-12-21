/* Offline bench of the blood marks' floor work (gpu_d3d11.c, "the floor under the marks"): the real code, cut out by
 * run.py into gore_cut.h, over a made-up level. No window, no game. Prints times and a hash of every mark's fit. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
typedef struct { float a[16][4]; } KVertex;
enum { KTOPO_POINTS, KTOPO_LINES, KTOPO_TRIS };
typedef struct { int w, h; } Surface; typedef struct { int w; } ZSurface;
#define LOG(...) printf(__VA_ARGS__)
enum { K_DEPTH_TEST_EN, K_DEPTH_MASK, K_COLOR_MASK, K_BLEND_EN, K_BLEND_SFACTOR, K_BLEND_DFACTOR, K_ALPHA_TEST_EN, K_ALPHA_FUNC, K_ALPHA_REF };
static uint32_t kreg[] = { 1, 1, 0x010101, 0, 0, 0, 0, 0, 0 };
#define KREG(x) kreg[x]
static uint8_t *g_mem; static uint32_t RD32(uint32_t a) { uint32_t w; memcpy(&w, g_mem + a, 4); return w; }
static uint32_t frame_no; static Surface rt0 = { 640, 480 }, *cur_rt = &rt0; static ZSurface zs0, *cur_zs = &zs0;
static float g_comp[16] = { [14] = 1 };
int g_level_epoch;
#include "gore_cut.h"

static uint32_t rs = 7; static float rf(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return (float)(rs >> 8) / 16777216.0f; }
static double now(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1000.0 / f.QuadPart; }
static void wf(uint32_t a, float f) { memcpy(g_mem + a, &f, 4); }
int main(int argc, char **argv) {
    float cell = argc > 1 ? (float)atof(argv[1]) : 1.0f; int pools = argc > 2 ? atoi(argv[2]) : 48, spots = argc > 3 ? atoi(argv[3]) : 200, frames = argc > 4 ? atoi(argv[4]) : 600;
    float spread = argc > 5 ? (float)atof(argv[5]) : 20;
    g_mem = calloc(1, 0xC00000 + 0x100000);
    wf(0xBEB5E4u, 1); wf(0xBEB5E4u + 20, 1); wf(0xBEB5E4u + 40, -1);
    enum { P = 6 }; int dn = 0, side = (int)(96 / cell / P);   /* level 96 x 96 in pieces of P x P squares, two layers here and there */
    KVertex *v = calloc((size_t)side * side * 2 * (P + 1) * (P + 1), sizeof *v); uint32_t idx[P * P * 6]; int *skip = calloc(side * side * 2, 4);
    for (int i = 0; i < P * P; i++) { int x = i % P, z = i / P, a = z * (P + 1) + x; uint32_t q[6] = { a, a + 1, a + P + 1, a + 1, a + P + 2, a + P + 1 }; memcpy(idx + i * 6, q, 24); }
    for (int l = 0; l < 2; l++) for (int d = 0; d < side * side; d++) {
        if (l && rf() > 0.15f) continue;
        KVertex *o = v + dn * (P + 1) * (P + 1); skip[dn++] = rf() < 0.12f;   /* off the screen */
        for (int k = 0; k < (P + 1) * (P + 1); k++) {
            float x = -48 + (d % side * P + k % (P + 1)) * cell, z = -48 + (d / side * P + k / (P + 1)) * cell;
            o[k].a[0][0] = x; o[k].a[0][1] = 0.4f * sinf(x * 0.3f) + 0.3f * cosf(z * 0.4f) + l * (d % 3 ? 0.9f : 0.0f); o[k].a[0][2] = z;
            o[k].a[3][0] = 0.5f; o[k].a[3][1] = 0.4f; o[k].a[3][2] = 0.3f;
        }
    }
    for (int i = 0; i < pools; i++) { GoreMark *m = &g_stain[g_stain_n++]; m->p[0] = (rf() - 0.5f) * 2 * spread; m->p[2] = (rf() - 0.5f) * 2 * spread; m->size = 2.5f; m->seed = i; m->dx = cosf(i); m->dz = sinf(i); m->len = 1; }
    for (int i = 0; i < spots; i++) { GoreMark *m = &g_spot[g_spot_n++]; m->p[0] = (rf() - 0.5f) * 2 * spread; m->p[2] = (rf() - 0.5f) * 2 * spread; m->size = 0.15f; m->dx = 1; m->len = 1.4f; }
    double sum = 0, worst = 0, wc = 0, wf2 = 0; int over = 0, asked = 0;
    for (frame_no = 1; (int)frame_no <= frames; frame_no++) {
        g_gore_t += 1 / 60.0;
        double t0 = now(); gore_cap_begin();
        int nb = g_cap.nb; asked += nb;
        for (int d = 0; d < dn; d++) if (!skip[d]) gore_cap_draw(KTOPO_TRIS, v + d * (P + 1) * (P + 1), (P + 1) * (P + 1), idx, P * P * 6);
        double t1 = now(); gore_cap_end(); double t2 = now();
        if ((int)frame_no <= 6 || t2 - t0 > 20) if (over < 14) printf("f%u: %d marks, %d triangles, taking %.2f ms, fitting %.2f ms\n", frame_no, nb, g_cap.nt, t1 - t0, t2 - t1);
        over += t2 - t0 > 20; sum += t2 - t0; if (t2 - t0 > worst) worst = t2 - t0; if (t1 - t0 > wc) wc = t1 - t0; if (t2 - t1 > wf2) wf2 = t2 - t1;
    }
    uint64_t h = 1469598103934665603ull; int fitted = 0;
    for (int i = 0; i < g_stain_n + g_spot_n; i++) {
        GoreMark *m = i < g_stain_n ? &g_stain[i] : &g_spot[i - g_stain_n]; const unsigned char *p = i < g_stain_n ? (void *)g_fit_p[i] : (void *)g_fit_s[i - g_stain_n];
        fitted += m->n > 0; for (int k = 0; k < m->n * 40; k++) h = (h ^ p[k]) * 1099511628211ull; h = (h ^ (uint64_t)m->n) * 1099511628211ull;
    }
    printf("%d level triangles a frame, %d marks (%d with a floor), %d asks; worst frame %.2f ms (taking %.2f, fitting %.2f), mean %.3f, over 20 ms: %d frames; fits %016llx\n",
           dn * P * P * 2, g_stain_n + g_spot_n, fitted, asked, worst, wc, wf2, sum / frames, over, (unsigned long long)h);
    return 0;
}
