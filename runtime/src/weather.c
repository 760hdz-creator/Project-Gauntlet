/* Weather (GT_WEATHER=1 subtle, 2 strong; default off): rain, storms, snow and dust in the levels that lie under the open
 * sky, ash with embers and smoke in the volcanic ones. Halls, caves and boss dens have none: the table says what each level gets (made from the levels' own pictures).
 * Particles are a function of the time alone, in a box around the players that wraps, so they stay in place in the world when
 * the camera moves. gpu_d3d11.c draws them with the blood drops: depth-tested, no depth written, stopped while the game is
 * paused. They are thin and thinner still around the heroes: the fight must stay readable.
 * GT_WEATHERKIND=1..6 (test): rain, snow, storm, blizzard, dust, ash in every level. GT_WEATHERROOF=0: it rains through roofs, 2: what the roofs keep off is drawn in magenta. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "weather.h"

static const struct { const char *lv; int kind; float scale; int cavern; } kLevels[] = {   /* scale: 2 where the camera stands far away (0: 1). cavern: it falls in there, whatever is above */
    /* Rain is rare on purpose: a swamp, a graveyard and an airship in a thunderstorm. The castle, the green valley, the tree tops, the
     * province's fields and town and the other sky levels are dry (the user, 2026-12-27: no rain in the castle, not everywhere). */
    { "levelB4", WX_ASH }, { "levelB5", WX_ASH }, { "levelB6", WX_ASH, 2 },        /* mountain: lava caves, the volcano, the dragon */
    { "levelC1", WX_DUST }, { "levelC2", WX_DUST },                                /* desert */
    { "levelD1", WX_RAIN },                                                        /* forest: the swamp */
    { "levelF1", WX_ASH }, { "levelF2", WX_ASH },                                  /* underworld */
    { "levelG3", WX_STORM },                                                       /* province: the cemetery */
    { "levelH1", WX_ASH },                                                         /* battlefield: smoke over the trenches */
    { "levelI1", WX_SNOW }, { "levelI2", WX_BLIZZARD }, { "levelI3", WX_SNOW }, { "levelI4", WX_SNOW }, { "levelI5", WX_SNOW, 1.5f, 1 },   /* ice */
    { "levelK4", WX_STORM },                                                       /* sky: the airship */
};
static int g_set, g_force; static float g_scale = 1; static int g_cavern;

int weather_kind(void) {
    extern char g_level_file[16]; extern int g_rs_gen, g_level_epoch;
    static int gen = -1, epoch = -1, kind;
    if (gen != g_rs_gen) {
        gen = g_rs_gen; epoch = -1;
        const char *e = getenv("GT_WEATHER"); g_set = e ? atoi(e) : 0; if (g_set < 0 || g_set > 2) g_set = 0;
        e = getenv("GT_WEATHERKIND"); g_force = e ? atoi(e) : 0; if (g_force < 0 || g_force > WX_ASH) g_force = 0;
    }
    if (!g_set || RD32(0xBD4D60u) != 0x4010u) return WX_NONE;
    if (epoch != g_level_epoch) {
        epoch = g_level_epoch; kind = g_force; g_scale = 1; g_cavern = 0;
        for (int i = 0; i < (int)(sizeof kLevels / sizeof *kLevels); i++) if (!_stricmp(g_level_file, kLevels[i].lv)) { if (!kind) kind = kLevels[i].kind; if (kLevels[i].scale) g_scale = kLevels[i].scale; g_cavern = kLevels[i].cavern; }
        LOG("[weather] %s: kind %d, setting %d\n", g_level_file, kind, g_set);
    }
    return kind;
}

static float h1(uint32_t n) { n = (n ^ 61) ^ (n >> 16); n *= 9; n ^= n >> 4; n *= 0x27D4EB2Du; n ^= n >> 15; return (n >> 8) / 16777216.0f; }
static float wrap(double v, float c, float L) { double d = v - (c - L * 0.5); return (float)(c - L * 0.5 + (d - floor(d / L) * L)); }

float weather_flash(double t) {
    int k = weather_kind();
    if (k != WX_STORM) return 0;
    double s = floor(t / 17), u = t - s * 17 - 3 - 9 * h1((uint32_t)s * 7 + 3);       /* one in 17 seconds at most, some are left out */
    if (u < 0 || u > 1.6 || h1((uint32_t)s * 13 + 5) < 0.25f) return 0;
    float a = u < 0.09 ? (float)(u / 0.09) : expf(-(float)(u - 0.09) * 5), b = u > 0.30 ? expf(-(float)(u - 0.30) * 4) * 0.6f * (float)(u < 0.42 ? (u - 0.30) / 0.12 : 1) : 0;
    return (a > b ? a : b) * (g_set == 2 ? 1.0f : 0.65f);
}

/* ---- roofs: the highest solid level surface over each half unit of ground, as the renderer has drawn it so far ----
 * A place counts after it was found at the same height in two scans, so a dragon that walks by leaves no dry trail. */
#define RF_N 256
#define RF_CELL 0.5f
static struct { int x, z; float h, cand; int scan; } g_rf[RF_N * RF_N];
static int g_rf_scan, g_rf_epoch = -1; static float g_rf_top, g_rf_c[2];
void weather_roof_begin(const float focus[3]) {
    extern int g_level_epoch;
    if (g_rf_epoch != g_level_epoch) { memset(g_rf, 0, sizeof g_rf); g_rf_scan = 0; g_rf_epoch = g_level_epoch; }
    g_rf_scan++; g_rf_top = focus[1] + 40; g_rf_c[0] = focus[0]; g_rf_c[1] = focus[2];                /* higher up: the sky's own picture */
}
void weather_roof_tri(const float t[9]) {
    float x0 = fminf(t[0], fminf(t[3], t[6])), x1 = fmaxf(t[0], fmaxf(t[3], t[6])), z0 = fminf(t[2], fminf(t[5], t[8])), z1 = fmaxf(t[2], fmaxf(t[5], t[8]));
    float det = (t[3] - t[0]) * (t[8] - t[2]) - (t[6] - t[0]) * (t[5] - t[2]);
    if (fabsf(det) < 0.02f || !(x1 - x0 < 200) || !(z1 - z0 < 200)) return;               /* a wall, or the backdrop */
    x0 = fmaxf(x0, g_rf_c[0] - 50); x1 = fminf(x1, g_rf_c[0] + 50); z0 = fmaxf(z0, g_rf_c[1] - 50); z1 = fminf(z1, g_rf_c[1] + 50);
    for (int iz = (int)ceilf(z0 / RF_CELL - 0.5f); (iz + 0.5f) * RF_CELL <= z1; iz++) for (int ix = (int)ceilf(x0 / RF_CELL - 0.5f); (ix + 0.5f) * RF_CELL <= x1; ix++) {
        float x = (ix + 0.5f) * RF_CELL - t[0], z = (iz + 0.5f) * RF_CELL - t[2];
        float u = (x * (t[8] - t[2]) - (t[6] - t[0]) * z) / det, v = ((t[3] - t[0]) * z - x * (t[5] - t[2])) / det;
        if (u < -0.001f || v < -0.001f || u + v > 1.001f) continue;
        float y = t[1] + u * (t[4] - t[1]) + v * (t[7] - t[1]);
        if (y > g_rf_top) continue;
        int k = (iz & (RF_N - 1)) * RF_N + (ix & (RF_N - 1));
        if (!g_rf[k].scan || g_rf[k].x != ix || g_rf[k].z != iz) { g_rf[k].x = ix; g_rf[k].z = iz; g_rf[k].h = -1e9f; g_rf[k].cand = -1e9f; g_rf[k].scan = g_rf_scan; }
        if (y <= g_rf[k].h + 0.1f) continue;
        if (g_rf[k].scan < g_rf_scan && fabsf(y - g_rf[k].cand) < 0.1f) { g_rf[k].h = y; continue; }
        if (g_rf[k].scan < g_rf_scan || y > g_rf[k].cand) { g_rf[k].cand = y; g_rf[k].scan = g_rf_scan; }
    }
}
static int roof_at(float x, float y, float z) {
    int ix = (int)floorf(x / RF_CELL), iz = (int)floorf(z / RF_CELL), k = (iz & (RF_N - 1)) * RF_N + (ix & (RF_N - 1));
    return g_rf[k].scan && g_rf[k].x == ix && g_rf[k].z == iz && g_rf[k].h > y + 0.3f;
}
/* under a roof, or behind one on the way the drop came (dx, dz: how far the wind takes it a unit of fall) */
static int roofed(const float p[3], float dx, float dz) {
    float l = sqrtf(dx * dx + dz * dz); if (l > 0.5f) { dx *= 0.5f / l; dz *= 0.5f / l; }
    for (int s = 0; s < 4; s++) if (roof_at(p[0] - dx * s * 2.5f, p[1] + s * 2.5f, p[2] - dz * s * 2.5f)) return 1;
    return 0;
}

int weather_make(WxP *o, double t, const float focus[3], const float eye[3], const float (*hero)[3], int nh) {
    static const struct { int n; float vx, vy, vz, len, r, a, c[3]; float L, H; } K[] = {
        { 0 },
        { 700, 2.5f, -46, 1.2f, 0.024f, 0.018f, 0.42f, {0.74f, 0.82f, 0.94f}, 40, 22 },    /* rain */
        { 900, 1.1f, -3.1f, 0.6f, 0, 0.085f, 0.80f, {0.92f, 0.96f, 1.00f}, 40, 20 },       /* snow */
        { 1000, 13, -52, 6, 0.026f, 0.019f, 0.44f, {0.72f, 0.81f, 0.96f}, 40, 22 },        /* storm */
        { 1100, 12, -5.5f, 5, 0.008f, 0.080f, 0.75f, {0.90f, 0.95f, 1.00f}, 40, 18 },      /* blizzard */
        { 800, 9, -0.5f, 3.5f, 0.024f, 0.050f, 0.55f, {1.00f, 0.94f, 0.78f}, 40, 11 },     /* dust */
        { 850, 1.5f, -2.2f, 1.0f, 0, 0.075f, 0.75f, {0.62f, 0.59f, 0.57f}, 40, 20 },       /* ash */
    };
    static int roof = -1; if (roof < 0) { const char *e = getenv("GT_WEATHERROOF"); roof = e ? atoi(e) : 1; }
    int k = weather_kind();
    if (!k) return 0;
    int n = g_set == 2 ? K[k].n * 3 / 2 : K[k].n; float al = K[k].a * (g_set == 2 ? 1.3f : 1.0f);
    if (n > WX_MAX) n = WX_MAX;
    if (al > 0.95f) al = 0.95f;
    /* gusts: the way the wind carried things so far, the integral of 1 + g * sin, so nothing jumps */
    double g = 0.45, w = 0.37, ti = t - g / w * cos(t * w) * 0.8, gust = 1 + g * 0.8 * sin(t * w);
    float S = g_scale;                                    /* seen from far away: the same weather, everything bigger */
    float fo[3] = { focus[0] / S, focus[1] / S, focus[2] / S };
    int m = 0;
    for (int i = 0; k == WX_ASH && i < (g_set == 2 ? 44 : 30); i++) {        /* smoke: clouds that rise, grow and thin out, each in its own time */
        double T = 9 + 5 * h1((uint32_t)i * 11 + 7001), u = t / T + h1((uint32_t)i * 11 + 7002), n0 = floor(u); float g = (float)(u - n0);
        uint32_t s = (uint32_t)i * 977 + (uint32_t)((long long)n0 % 100003) * 31 + 90001;
        WxP *q = &o[m];
        q->p[0] = S * (wrap(h1(s) * 46, fo[0], 46) + g * 5); q->p[2] = S * (wrap(h1(s + 1) * 46, fo[2], 46) + g * 3);
        q->p[1] = S * (fo[1] - 3 + 9 * h1(s + 2) + g * 8);
        q->r = S * (2.2f + 2.0f * h1(s + 3) + 3.2f * g); q->ax[0] = q->ax[1] = q->ax[2] = 0;
        float a = 4 * g * (1 - g) * (g_set == 2 ? 0.75f : 0.55f), sh = 0.8f + 0.4f * h1(s + 4);
        for (int j = 0; j < nh; j++) { float dx = q->p[0] - hero[j][0], dz = q->p[2] - hero[j][2], d = sqrtf(dx * dx + dz * dz); if (d < 9 * S) a *= 0.25f + 0.75f * d / (9 * S); }
        float dx = q->p[0] - eye[0], dy = q->p[1] - eye[1], dz = q->p[2] - eye[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
        a *= d < 8 ? 0 : d < 16 ? (d - 8) / 8 : 1;
        if (a < 0.01f) continue;
        q->a = a; q->c[0] = 0.33f * sh; q->c[1] = 0.275f * sh; q->c[2] = 0.25f * sh; q->seed = h1(s + 5) * 40; q->kind = 6; m++;
    }
    for (int i = 0; i < n; i++) {
        uint32_t s = (uint32_t)i * 5;
        float sp = 0.8f + 0.4f * h1(s + 3), L = K[k].L, H = K[k].H, vy = K[k].vy;
        int ember = k == WX_ASH && i % 7 == 0;               /* glowing, on its way up */
        int hid = 0;
        if (ember) vy = 3.2f;
        double sway = K[k].r > 0.05f ? 0.8 * sin(t * (0.7 + h1(s + 4)) + i) : 0;
        WxP *q = &o[m];
        q->p[0] = wrap(h1(s) * L + K[k].vx * sp * ti + sway, fo[0], L);
        q->p[2] = wrap(h1(s + 1) * L + K[k].vz * sp * ti + sway * 0.6, fo[2], L);
        q->p[1] = wrap(h1(s + 2) * H + vy * sp * t, fo[1] + H * 0.5f - 6, H);
        float v[3] = { K[k].vx * sp * (float)gust, vy * sp, K[k].vz * sp * (float)gust };
        for (int j = 0; j < 3; j++) { q->ax[j] = v[j] * K[k].len * S; q->c[j] = K[k].c[j]; }
        /* soft at the box's sides and ends, thin around the heroes, gone right in front of the camera */
        float ex = fabsf(q->p[0] - fo[0]) / (L * 0.5f), ez = fabsf(q->p[2] - fo[2]) / (L * 0.5f), e = ex > ez ? ex : ez, a = al;
        float yy = (q->p[1] - (fo[1] - 6)) / H, ye = yy < 0.5f ? yy : 1 - yy;
        a *= e > 0.8f ? (1 - e) * 5 : 1; a *= ye < 0.1f ? ye * 10 : 1;
        for (int j = 0; j < 3; j++) q->p[j] *= S;
        if (roof && !g_cavern && k != WX_ASH && k != WX_DUST && roofed(q->p, v[0] / -v[1], v[2] / -v[1])) { if (roof != 2) continue; hid = 1; }
        if (hid) { q->c[0] = q->c[2] = 1; q->c[1] = 0; }
        else if (ember) { q->c[0] = 1.0f; q->c[1] = 0.42f + 0.25f * h1(s + 7); q->c[2] = 0.10f; a *= 0.75f + 0.25f * sinf((float)fmod(t * 9 + i, 6.2831853)); }
        else if (k == WX_ASH) for (int j = 0; j < 3; j++) q->c[j] *= 0.55f + 0.6f * h1(s + 7);
        for (int j = 0; j < nh; j++) {
            float dx = q->p[0] - hero[j][0], dz = q->p[2] - hero[j][2], d = sqrtf(dx * dx + dz * dz);
            if (d < 7 && q->p[1] < hero[j][1] + 10) a *= 0.5f + 0.5f * d / 7;
        }
        float dx = q->p[0] - eye[0], dy = q->p[1] - eye[1], dz = q->p[2] - eye[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
        a *= d < 3 ? 0 : d < 8 ? (d - 3) / 5 : 1;
        float px = d * 0.00075f; q->r = S * K[k].r * (0.7f + 0.6f * h1(s + 5));                 /* never thinner than a pixel or so: it would flicker */
        if (q->r < px) { a *= q->r / px * 0.5f + 0.5f; q->r = px; }
        if (a < 0.015f) continue;
        q->a = a; q->seed = h1(s + 6); q->kind = K[k].len > 0.01f ? 3 : 4; m++;
    }
    return m;
}
