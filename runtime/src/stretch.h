/* Netplay sound (dsound.c): the game makes 1/60 s of sound per frame, the speakers want 48000 samples a second. When the game runs a little
 * slower (or a frame comes late), the queue used to run dry again and again: gaps. Here the sound is stretched: when the queue gets short,
 * a piece of 10 to 30 ms is played again, when it gets long one is left out, each time at the place where the waves fit best, with a
 * crossfade. The pitch stays. Only when nothing new comes for 100 ms (a load) it fades out.
 * The ring keeps what was already played, so going back a little is always possible. out/stretchtest.c tests it. */
#include <stdint.h>
#include <string.h>
#include <math.h>
#ifndef RB_KEEP
#define RB_KEEP
#endif
#define RING_FRAMES 16384u   /* 340 ms */
#define ST_FADE  480         /* crossfade, 10 ms */
#define ST_PRIME 2880u       /* start with 60 ms queued */
#define ST_LOW   1920u       /* shorter: repeat a piece */
#define ST_HIGH  6240u       /* longer: leave a piece out */
static RB_KEEP int16_t g_ring[RING_FRAMES * 2];
static RB_KEEP volatile uint32_t g_ring_wr, g_ring_rd;   /* frames, wrap with uint32 */
static RB_KEEP struct { int primed, still; uint32_t wr, back, skipped, dry; } g_st;

static float st_mono(uint32_t j) { j %= RING_FRAMES; return (float)g_ring[2 * j] + (float)g_ring[2 * j + 1]; }
/* the start in lo..hi whose first 10 ms look most like those at p */
static uint32_t st_match(uint32_t p, uint32_t lo, int n, int len) {
    enum { STEP = 4 };
    float a[ST_FADE / STEP], best = -2; int m = len / STEP, at = 0;
    for (int i = 0; i < m; i++) a[i] = st_mono(p + (uint32_t)(i * STEP));
    for (int k = 0; k <= n; k += 2) {
        float ab = 0, bb = 1;
        for (int i = 0; i < m; i++) { float b = st_mono(lo + (uint32_t)(k + i * STEP)); ab += a[i] * b; bb += b * b; }
        float c = ab / sqrtf(bb);
        if (k == 0 || c > best) { best = c; at = k; }
    }
    return lo + (uint32_t)at;
}
static void ring_get(int16_t *dst, int n) {
    uint32_t wr = g_ring_wr, p = g_ring_rd, have = wr - p;
    if (have > RING_FRAMES - 4096u) { p = wr - ST_PRIME; have = ST_PRIME; }   /* far too much: start again near the end */
    if (wr != g_st.wr) { g_st.wr = wr; g_st.still = 0; } else g_st.still++;
    int fade_in = 0, fade_out = 0;
    if (!g_st.primed) {
        if (have < ST_PRIME) { memset(dst, 0, sizeof(int16_t) * 2 * (size_t)n); g_ring_rd = p; return; }
        g_st.primed = 1; fade_in = 1;
    }
    if (g_st.still >= 5 && have < (uint32_t)n + ST_FADE) fade_out = 1;
    uint32_t q = p; int x = 0;
    if (have < ST_LOW) {
        uint32_t end = have < ST_FADE ? wr - (uint32_t)n : p - ST_FADE;   /* the new place must have n frames */
        x = have < ST_FADE ? (int)have : ST_FADE;
        q = x >= 16 ? st_match(p, end - 960u, 960, x) : end;
        g_st.back++;
    } else if (have > ST_HIGH) { x = ST_FADE; q = st_match(p, p + ST_FADE, 960, x); g_st.skipped++; }
    for (int i = 0; i < n; i++) {
        uint32_t j = (q + (uint32_t)i) % RING_FRAMES;
        for (int c = 0; c < 2; c++) {
            float v = g_ring[2 * j + c];
            if (i < x) { float t = (i + .5f) / (float)x; v = v * t + g_ring[2 * ((p + (uint32_t)i) % RING_FRAMES) + c] * (1 - t); }
            if (fade_in && i < ST_FADE) v *= (float)i / ST_FADE;
            if (fade_out) v *= 1 - (float)(i + 1) / (float)n;
            dst[2 * i + c] = (int16_t)lrintf(v);
        }
    }
    g_ring_rd = q + (uint32_t)n;
    if (fade_out) { g_st.primed = 0; g_st.dry++; g_ring_rd = wr; }
}
