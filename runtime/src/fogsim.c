/* Living fog (GT_FOG with GT_FOGLIVE, default on): what moves in the level pushes the mist around.
 * A grid seen from above around the players (FS_N x FS_N cells of one world unit) holds the wind the heroes, monsters and
 * shots make (vx, vz), how far that wind has carried the air from its place (dx, dz) and how much mist is there (rho,
 * 1 = as always). Everything is carried along by the wind and goes back to rest in a few seconds, so a path closes again.
 * gpu_d3d11.c (fx_fog, pass 7) looks the grid up for every step of its rays. Only reads the game's memory: nothing here
 * can change a game or a netplay session. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "x86rt.h"
#include "fogsim.h"

#define CELL(x, z) ((z) * FS_N + (x))
enum { VX, VZ, DX, DZ, RHO, NF };
static float g_f[NF][FS_N * FS_N], g_t[NF][FS_N * FS_N];
static int g_ox, g_oz, g_have;                      /* world cell of the grid's corner */
static float g_gust;                                /* seconds, for the eddies */
typedef struct { float p[3]; uint32_t id; int seen; float hp; int dying; } Src;
static Src g_src[4 + 64 + 1 + 32];

static float rf(uint32_t a) { uint32_t w = RD32(a); float f; memcpy(&f, &w, 4); return f; }
static int sane(const float p[3]) { return p[0] == p[0] && p[1] == p[1] && p[2] == p[2] && fabsf(p[0]) < 1e5f && fabsf(p[1]) < 1e5f && fabsf(p[2]) < 1e5f; }

static void rest(void) {
    memset(g_f, 0, sizeof g_f);
    for (int i = 0; i < FS_N * FS_N; i++) g_f[RHO][i] = 1;
}

/* the grid follows the players by whole cells: the air keeps its place in the world */
static void scroll(int ox, int oz) {
    int sx = ox - g_ox, sz = oz - g_oz;
    if (!g_have || abs(sx) > FS_N / 2 || abs(sz) > FS_N / 2) { rest(); g_ox = ox; g_oz = oz; g_have = 1; return; }
    if (!sx && !sz) return;
    for (int f = 0; f < NF; f++) {
        float e = f == RHO ? 1.0f : 0.0f;
        for (int z = 0; z < FS_N; z++) for (int x = 0; x < FS_N; x++) {
            int a = x + sx, b = z + sz;
            g_t[f][CELL(x, z)] = a >= 0 && b >= 0 && a < FS_N && b < FS_N ? g_f[f][CELL(a, b)] : e;
        }
    }
    memcpy(g_f, g_t, sizeof g_f);
    g_ox = ox; g_oz = oz;
}

/* A thing of radius r at p with velocity v: the air goes along with it, makes way to the sides (push, units / s) and
 * swirls behind it, to the left and to the right in turn. */
static void stir(const float p[3], float vx, float vz, float r, float push, float dt, int phase) {
    float cx = p[0] - g_ox - 0.5f, cz = p[2] - g_oz - 0.5f, R = r * 2.2f, sp = sqrtf(vx * vx + vz * vz);
    int x0 = (int)floorf(cx - R), x1 = (int)ceilf(cx + R), z0 = (int)floorf(cz - R), z1 = (int)ceilf(cz + R);
    float k = 1 - expf(-dt * 9), spin = sp * 0.55f * sinf(g_gust * 5.0f + phase * 1.7f);
    if (x0 < 1) x0 = 1; if (z0 < 1) z0 = 1; if (x1 > FS_N - 2) x1 = FS_N - 2; if (z1 > FS_N - 2) z1 = FS_N - 2;
    for (int z = z0; z <= z1; z++) for (int x = x0; x <= x1; x++) {
        float ex = x - cx, ez = z - cz, d2 = (ex * ex + ez * ez) / (r * r), g = expf(-d2 * 1.1f), d = sqrtf(ex * ex + ez * ez) + 0.3f;
        if (g < 0.01f) continue;
        int c = CELL(x, z);
        float tx = vx * 0.8f + ex / d * push - ez / d * spin, tz = vz * 0.8f + ez / d * push + ex / d * spin;
        g_f[VX][c] += (tx - g_f[VX][c]) * g * k; g_f[VZ][c] += (tz - g_f[VZ][c]) * g * k;
    }
}

static void burst(const float p[3], float r, float v) {
    float cx = p[0] - g_ox - 0.5f, cz = p[2] - g_oz - 0.5f;
    int R = (int)(r * 2) + 1;
    for (int z = (int)cz - R; z <= (int)cz + R; z++) for (int x = (int)cx - R; x <= (int)cx + R; x++) {
        if (x < 1 || z < 1 || x > FS_N - 2 || z > FS_N - 2) continue;
        float ex = x - cx, ez = z - cz, d = sqrtf(ex * ex + ez * ez) + 0.2f, g = expf(-d * d / (r * r)) * v;
        g_f[VX][CELL(x, z)] += (ex - ez * 0.5f) / d * g; g_f[VZ][CELL(x, z)] += (ez + ex * 0.5f) / d * g;
    }
}

static float at(const float *f, float x, float z) {
    if (x < 0) x = 0; if (z < 0) z = 0; if (x > FS_N - 1.001f) x = FS_N - 1.001f; if (z > FS_N - 1.001f) z = FS_N - 1.001f;
    int i = (int)x, j = (int)z; float a = x - i, b = z - j; const float *q = f + CELL(i, j);
    return (q[0] * (1 - a) + q[1] * a) * (1 - b) + (q[FS_N] * (1 - a) + q[FS_N + 1] * a) * b;
}

static void flow(float dt) {
    float kv = expf(-dt / 0.9f), kd = expf(-dt / 2.6f), kr = expf(-dt / 2.2f);
    for (int z = 0; z < FS_N; z++) for (int x = 0; x < FS_N; x++) {
        int c = CELL(x, z);
        float u = g_f[VX][c], w = g_f[VZ][c];
        /* most of the grid is at rest */
        if (fabsf(u) + fabsf(w) < 0.004f) {
            g_t[VX][c] = u * kv; g_t[VZ][c] = w * kv; g_t[DX][c] = g_f[DX][c] * kd; g_t[DZ][c] = g_f[DZ][c] * kd; g_t[RHO][c] = 1 + (g_f[RHO][c] - 1) * kr;
            continue;
        }
        float bx = x - u * dt, bz = z - w * dt;
        g_t[VX][c] = at(g_f[VX], bx, bz) * kv; g_t[VZ][c] = at(g_f[VZ], bx, bz) * kv;
        g_t[DX][c] = (at(g_f[DX], bx, bz) + u * dt) * kd; g_t[DZ][c] = (at(g_f[DZ], bx, bz) + w * dt) * kd;
        int l = x ? c - 1 : c, r = x < FS_N - 1 ? c + 1 : c, a = z ? c - FS_N : c, b = z < FS_N - 1 ? c + FS_N : c;
        float div = 0.5f * (g_f[VX][r] - g_f[VX][l] + g_f[VZ][b] - g_f[VZ][a]), m = at(g_f[RHO], bx, bz) * (1 - div * dt);   /* pushed apart: thinner, together: thicker */
        m = 1 + (m - 1) * kr;
        g_t[RHO][c] = m < 0.05f ? 0.05f : m > 1.6f ? 1.6f : m;
    }
    memcpy(g_f, g_t, sizeof g_f);
    float q = 1 - expf(-dt * 6);                            /* soft banks: a sharp one shows as a line on the floor */
    for (int z = 1; z < FS_N - 1; z++) for (int x = 1; x < FS_N - 1; x++) {
        int c = CELL(x, z); const float *r = g_t[RHO] + c;
        g_f[RHO][c] = r[0] + ((r[-1] + r[1] + r[-FS_N] + r[FS_N]) * 0.25f - r[0]) * q;
    }
}

/* where src i is now; gives its speed. A new one or one that jumped (slot used again, teleport) stands still at first. */
static int track(int i, uint32_t id, const float p[3], float dt, float v[2]) {
    Src *s = &g_src[i];
    int ok = s->seen && s->id == id;
    v[0] = v[1] = 0;
    if (ok) { v[0] = (p[0] - s->p[0]) / dt; v[1] = (p[2] - s->p[2]) / dt; if (v[0] * v[0] + v[1] * v[1] > 70.0f * 70.0f) v[0] = v[1] = 0; }
    memcpy(s->p, p, 12); s->id = id; s->seen = 1;
    return ok;
}

int fogsim_step(FogSim *o, double now, float floor_y, int level) {
    extern int gt_spell_pos(int i, float p[3]); extern unsigned gt_spell_born(int i);
    extern uint32_t g_boss_critter; extern double g_boss_seen;
    static double last; static int lv = -1;
    double el = now - last;
    int play = RD32(0xBD4D60u) == 0x4010u;
    memset(o, 0, sizeof *o);
    if (lv != level || el < 0 || el > 1.0) { lv = level; last = now; g_have = 0; memset(g_src, 0, sizeof g_src); el = 0; }
    if (!play) { g_have = 0; memset(g_src, 0, sizeof g_src); last = now; return 0; }
    float c[2] = {0, 0}, p[3], v[2]; int n = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t pl = 0xBB4F60u + (uint32_t)i * 0x6140u;
        if (!RD32(pl + 0xE8)) continue;
        c[0] += rf(pl + 0x44); c[1] += rf(pl + 0x4C); n++;
    }
    if (!n || !(fabsf(c[0]) < 1e5f && fabsf(c[1]) < 1e5f)) return 0;
    c[0] /= n; c[1] /= n;
    scroll((int)floorf(c[0]) - FS_N / 2, (int)floorf(c[1]) - FS_N / 2);
    if (el >= 1.0 / 130 && !RD32(0x1343A8u)) {              /* not faster than the game moves things; stands still while paused */
        float dt = el > 0.05 ? 0.05f : (float)el, mv = (float)el;
        last = now; g_gust += dt;
        for (int i = 0; i < 4; i++) {
            uint32_t pl = 0xBB4F60u + (uint32_t)i * 0x6140u;
            for (int k = 0; k < 3; k++) p[k] = rf(pl + 0x44 + 4 * k);
            if (!RD32(pl + 0xE8) || !sane(p)) { g_src[i].seen = 0; continue; }
            track(i, 1, p, mv, v);
            float sp = sqrtf(v[0] * v[0] + v[1] * v[1]);
            stir(p, v[0], v[1], 2.0f, 0.8f + 0.28f * sp, dt, i); o->n_src++;
        }
        for (int i = 0; i < 64; i++) {
            uint32_t en = 0xBD4D80u + (uint32_t)i * 0x394u, ty = RD32(en), st = RD32(en + 0xB4u);
            Src *s = &g_src[4 + i];
            for (int k = 0; k < 3; k++) p[k] = rf(en + 0x34 + 4 * k);
            if (ty == 0xFFFFFFFFu || st < 1 || st > 8 || !sane(p) || fabsf(p[1] - floor_y) > 9) { s->seen = 0; continue; }
            float hp = rf(en + 0x200u), sc = rf(en + 0x23Cu);
            if (!(sc > 0.2f && sc < 6)) sc = 1;
            int was = s->seen && s->id == ty, dy = st == 8;
            if (was && dy && !s->dying) { burst(p, 2.6f * sc, 15); o->n_burst++; }
            else if (was && !dy && hp < s->hp) burst(p, 1.6f * sc, 5);
            track(4 + i, ty, p, mv, v); s->hp = hp; s->dying = dy;
            if (dy) continue;
            float sp = sqrtf(v[0] * v[0] + v[1] * v[1]);
            stir(p, v[0], v[1], 1.5f * sc, 0.4f + 0.25f * sp, dt, 4 + i); o->n_src++;
        }
        uint32_t cr = g_boss_critter;
        Src *b = &g_src[68];
        if (cr >= 0x10000 && cr < 0x3F00000u && now - g_boss_seen < 0.5 && RD32(cr + 8)) {
            for (int k = 0; k < 3; k++) p[k] = rf(cr + 0x44 + 4 * k);
            if (sane(p)) { track(68, cr, p, mv, v); stir(p, v[0], v[1], 6, 1.5f + 0.3f * sqrtf(v[0] * v[0] + v[1] * v[1]), dt, 68); o->n_src++; } else b->seen = 0;
        } else b->seen = 0;
        for (int i = 0; i < 32; i++) {                      /* shots and spells: a narrow, fast wake */
            Src *s = &g_src[69 + i];
            if (gt_spell_pos(i, p) != 1 || !sane(p) || fabsf(p[1] - floor_y) > 12) {
                if (s->seen) burst(s->p, 2.5f, 9);          /* it hit something */
                s->seen = 0; continue;
            }
            track(69 + i, gt_spell_born(i), p, mv, v);
            stir(p, v[0], v[1], 1.4f, 2.0f, dt, i); o->n_src++;
        }
        flow(dt);
    }
    static int16_t px[FS_N * FS_N * 4];
    for (int i = 0; i < FS_N * FS_N; i++) {
        float q[3] = { g_f[DX][i] / FS_DMAX, g_f[DZ][i] / FS_DMAX, (g_f[RHO][i] - 1) / 2 };
        for (int k = 0; k < 3; k++) px[i * 4 + k] = (int16_t)((q[k] < -1 ? -1 : q[k] > 1 ? 1 : q[k]) * 32767);
    }
    o->px = px; o->x = (float)g_ox; o->z = (float)g_oz;
    return 1;
}
