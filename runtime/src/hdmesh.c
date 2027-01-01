/* HD player models: a skinned host mesh drawn in place of a player's original rigid body parts.
 *
 * Files: <dir>/<load path>.gtm + .png, for example models/players/war/yel00.gtm (tools/hdchar/bl_gtm.py writes them).
 * GT_HDMODEL=<dir> picks the folder (default "models" next to the exe), GT_HDMODEL=0 turns it off.
 * GT_HDMODEL_LOD=0..2 picks the level of detail (default 1), GT_HDMLOG=1 logs.
 * Without a file for a player's model the game draws its own parts, as before.
 *
 * How it works. The game draws a player as one rigid object per skeleton node (pbDrawObject 0xA4AB0), transformed and
 * lit on the CPU, and the D3D library queues the draws in the push buffer, which runs later (nv2a.c). So there are
 * two sides:
 *
 *  guest side (called from the lifted code, lift.py patches):
 *   hdm_traverse(1/0)  around pbTreeTraverse 0xA9260: which model banks are players with an HD mesh; at the end a
 *                      FLUSH event with every bone's model-view matrix.
 *   hdm_node(node)     after the matrix push 0xA8D60 of every node: the node's matrix x view, kept per bone (also for
 *                      parts the game culls or hides).
 *   hdm_part_begin/end around pbDrawObject: BEGIN / END events for a body part that has a bone in the mesh.
 *   An event carries the push buffer address the D3D library will write next ([[0xD0170]] = the device's put pointer).
 *
 *  pusher side (nv2a.c, in push buffer order):
 *   hdm_pb_event       when the pusher reaches an event's address. Between BEGIN and END the game's draws are not
 *                      drawn (hdm_pb_draw): they give the render state (first draw: a copy of the Kelvin registers)
 *                      and each part's mean vertex colour = the game's light on that part.
 *   FLUSH              skins the mesh on the CPU into view space, the form in which the game sends all its 3D, and
 *                      draws it through the renderer's normal draw path with the saved state and the HD texture
 *                      (gpu_hdm_draw), so every effect of the renderer sees it like any other draw.
 *
 * Draw-only: no game state is written, the original parts are still animated, transformed and queued.
 *
 * Hair (GTM3 files). A vertex has a sway byte: how far it may move. Per player one damped spring: a point mass hangs
 * on a point of the head (world space, so the camera does not move it) and lags behind when the head moves or turns;
 * the lag, limited, x the vertex's sway is added to the skinned position. The build tool keeps every vertex's sway
 * under its gap to the body, so hair cannot be pushed into the clothes. GT_HDM_SWAY=<factor>, 0 = off.
 * The spring is a row of SW_N masses, each hanging on the one before it: a vertex takes the lag of the mass at its
 * place along the hair (swt: 0 at the head, 255 at the tips), so a long tail swings later and further at its end
 * than at its root (a wave runs down it) in place of moving as one piece. GT_HDM_CHAIN=0: the one mass for all.
 *
 * Walk (Medusa, Sorceress). The game's walk and run turn and tilt the chest against the hips by up to tens of degrees;
 * on the original's thin body it reads as a sway, on the fuller HD body as a broken waist (user: "torso is towards the
 * left while hips to the right"). FLUSH keeps only a share of the chest's turn (about the body's up axis) and side tilt
 * against the hips, and turns everything above the waist (chest, arms, head, what the hands hold) with it about the
 * waist joint. The forward lean stays whole. Draw-only, as all here. GT_HDM_TWIST=<percent kept>, default 50, 100 = off.
 */
#define WIN32_LEAN_AND_MEAN
#include "rb.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "kelvin.h"
#include "hdmesh.h"
#include "hdstatus.h"
unsigned gt_frame_no(void);

#define MAXB 64            /* bones in a mesh */
#define MAXOBJ 96          /* objects in a body bank */
#define MAXSUB 8            /* pieces and pictures of a mesh */
#define NPL 4
#define SW_N 4             /* masses of the hair spring row */
#define SW_LEN 2.5f        /* length of hair (model units; a figure is about 5 high) that reaches the last mass */
#define QN 8192            /* events */
#define PN 64              /* matrix blocks of FLUSH events; one more for the world item that is drawn */

#include "rig.h"           /* HVert */
typedef struct { char name[16], obj[24]; float t[3]; int32_t parent; } HBone;
typedef struct { uint32_t v0, nv, i0, ni, tex; } HSub;   /* a piece with its own picture: body, tunic, hair ... */
typedef struct { uint32_t nv, ni, nsub; HSub sub[MAXSUB]; HVert *v; uint32_t *idx; uint8_t *sway, *swt; float (*tan)[4]; void *gpu; float (*mid)[4]; struct { float l[3], k; } lm[64]; } HLod;   /* swt: place along the hair, made at load */   /* idx: counted from the piece's v0 */
typedef struct Mesh {
    char key[64]; const char *dir;   /* dir: the folder of its files */
    volatile LONG state;       /* 0 loading, 1 ready, -1 none */
    int shown;                 /* counted for the "last play" lines (hdstatus.c) */
    int nb, nl, nt; HBone *bones; HLod lod[3]; void *tex[MAXSUB], *nrm[MAXSUB], *orm[MAXSUB];   /* nrm / orm: <key>_<n>_n.png / _o.png, NULL = none */
    int sway_bone; float sway_c[3], sway_amp;   /* -1 = no hair */
    int tw_root, tw_up, tw_lat; uint8_t tw_sub[MAXB];   /* walk: hip bone, chest bone (-1 = none), the left-right axis, bones above the waist */
    struct Mesh *next;
} Mesh;

static int g_on = -1, g_log, g_ord, g_lod = 1;
static float g_sway = 1.0f;
static int g_chain = 1;
static float g_twist = 0.5f;  /* share of the chest's turn and side tilt against the hips that is kept */
static float g_gait = 1;
static int g_nmap = 1;      /* GT_HDM_NMAP=0: no normal / roughness maps (the game's vertex light only) */
static char g_dir[MAX_PATH];
static Mesh *g_meshes;

/* ---------------------------------------------------------------- files */

static int read_all(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

/* Per vertex the tangent (the direction of u on the surface, at right angles to the normal) and in [3] the handedness
 * (+1 / -1: on which side of normal x tangent v grows), for the normal map. */
static void make_tangents(HLod *L) {
    float (*T)[3] = calloc(L->nv, sizeof *T), (*B)[3] = calloc(L->nv, sizeof *B);
    L->tan = calloc(L->nv, sizeof *L->tan);
    for (uint32_t k = 0; k < L->nsub; k++) {
        const HSub *s = &L->sub[k];
        for (uint32_t i = s->i0; i + 2 < s->i0 + s->ni; i += 3) {
            uint32_t ix[3] = {s->v0 + L->idx[i], s->v0 + L->idx[i + 1], s->v0 + L->idx[i + 2]};
            const HVert *a = &L->v[ix[0]], *b = &L->v[ix[1]], *c = &L->v[ix[2]];
            float e1[3], e2[3], du1 = b->uv[0] - a->uv[0], dv1 = b->uv[1] - a->uv[1], du2 = c->uv[0] - a->uv[0], dv2 = c->uv[1] - a->uv[1];
            float det = du1 * dv2 - du2 * dv1;
            if (fabsf(det) < 1e-12f) continue;
            for (int j = 0; j < 3; j++) { e1[j] = b->p[j] - a->p[j]; e2[j] = c->p[j] - a->p[j]; }
            for (int n = 0; n < 3; n++) for (int j = 0; j < 3; j++) {
                T[ix[n]][j] += (e1[j] * dv2 - e2[j] * dv1) / det; B[ix[n]][j] += (e2[j] * du1 - e1[j] * du2) / det;
            }
        }
    }
    for (uint32_t i = 0; i < L->nv; i++) {
        const float *n = L->v[i].n; float d = n[0] * T[i][0] + n[1] * T[i][1] + n[2] * T[i][2], t[3], len;
        for (int j = 0; j < 3; j++) t[j] = T[i][j] - n[j] * d;
        len = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        if (len < 1e-12f) { L->tan[i][3] = 1; continue; }
        for (int j = 0; j < 3; j++) L->tan[i][j] = t[j] /= len;
        float c[3] = {n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2], n[0] * t[1] - n[1] * t[0]};
        L->tan[i][3] = c[0] * B[i][0] + c[1] * B[i][1] + c[2] * B[i][2] < 0 ? -1.0f : 1.0f;
    }
    free(T); free(B);
}

/* Walk: the hip bone, the chest bone, the bones above the waist and which rest axis runs left to right. */
static void twist_setup(Mesh *m) {
    m->tw_up = -1;
    if (!strstr(m->key, "/med/") && !strstr(m->key, "/sor/")) return;
    int root = -1, up = -1, head = -1;
    for (int b = 0; b < m->nb; b++) {
        if (!strcmp(m->bones[b].name, "ROOT")) root = b;
        else if (!strcmp(m->bones[b].name, "UPPERTOR")) up = b;
        else if (!strcmp(m->bones[b].name, "HEAD")) head = b;
    }
    if (root < 0 || up < 0 || head < 0) return;
    int q = up; while (q >= 0 && q != root) q = m->bones[q].parent;
    if (q != root) return;
    int ua = 0; float best = 0;                       /* up: the axis from the hips to the head */
    for (int j = 0; j < 3; j++) { float d = fabsf(m->bones[head].t[j] - m->bones[root].t[j]); if (d > best) { best = d; ua = j; } }
    float var[3] = {0, 0, 0}, mean[3] = {0, 0, 0};    /* left-right: of the other two, the one the bones spread along */
    for (int b = 0; b < m->nb; b++) for (int j = 0; j < 3; j++) mean[j] += m->bones[b].t[j] / m->nb;
    for (int b = 0; b < m->nb; b++) for (int j = 0; j < 3; j++) { float d = m->bones[b].t[j] - mean[j]; var[j] += d * d; }
    int la = -1;
    for (int j = 0; j < 3; j++) if (j != ua && (la < 0 || var[j] > var[la])) la = j;
    memset(m->tw_sub, 0, sizeof m->tw_sub);
    for (int b = 0; b < m->nb; b++) m->tw_sub[b] = b == up || (m->bones[b].parent >= 0 && m->tw_sub[m->bones[b].parent]);
    m->tw_root = root; m->tw_lat = la; m->tw_up = up;
}

#include "hdfar.h"

static DWORD WINAPI load_thread(LPVOID arg) {
    Mesh *m = arg;
    char path[MAX_PATH + 80];
    snprintf(path, sizeof path, "%s/%s.gtm", m->dir, m->key);
    FILE *f = fopen(path, "rb");
    if (!f) { InterlockedExchange(&m->state, -1); hds_model(HDS_MODEL_NONE, m->key); return 0; }
    uint32_t hd[4];
    int v3 = 0;
    m->sway_bone = -1;
    int ok = read_all(f, hd, 16) && (hd[0] == 0x324D5447u || hd[0] == 0x334D5447u) && hd[1] >= 1 && hd[1] <= MAXB && hd[2] >= 1 && hd[2] <= 3 && hd[3] >= 1 && hd[3] <= MAXSUB;
    if (ok) {
        v3 = hd[0] == 0x334D5447u;
        m->nb = (int)hd[1]; m->nl = (int)hd[2]; m->nt = (int)hd[3];
        m->bones = calloc(m->nb, sizeof *m->bones);
        ok = read_all(f, m->bones, sizeof *m->bones * m->nb);
        for (int i = 0; ok && i < m->nb; i++) {
            m->bones[i].name[15] = 0; m->bones[i].obj[23] = 0;
            if (m->bones[i].parent >= i) ok = 0;   /* parents come first */
        }
        if (ok) twist_setup(m);
        for (int l = 0; ok && l < m->nl; l++) {
            uint32_t c[3];
            HLod *L = &m->lod[l];
            ok = read_all(f, c, 12) && c[0] && c[0] < 400000 && c[1] && c[1] < 2400000 && c[1] % 3 == 0 && c[2] >= 1 && c[2] <= MAXSUB;
            if (!ok) break;
            L->nv = c[0]; L->ni = c[1]; L->nsub = c[2];
            ok = read_all(f, L->sub, sizeof(HSub) * L->nsub);
            if (!ok) break;
            L->v = malloc(sizeof *L->v * L->nv); L->idx = malloc(4 * (size_t)L->ni);
            ok = read_all(f, L->v, sizeof *L->v * L->nv) && read_all(f, L->idx, 4 * (size_t)L->ni);
            if (ok && v3) { L->sway = malloc(L->nv); ok = read_all(f, L->sway, L->nv); }
            for (uint32_t k = 0; ok && k < L->nsub; k++) {
                HSub *s = &L->sub[k];
                if ((uint64_t)s->v0 + s->nv > L->nv || (uint64_t)s->i0 + s->ni > L->ni || s->ni % 3 || s->tex >= (uint32_t)m->nt) { ok = 0; break; }
                for (uint32_t i = s->i0; i < s->i0 + s->ni; i++) {
                    if (L->idx[i] < s->v0 || L->idx[i] >= s->v0 + s->nv) { ok = 0; break; }
                    L->idx[i] -= s->v0;
                }
            }
            for (uint32_t i = 0; ok && i < L->nv; i++)
                for (int k = 0; k < 4; k++) if (L->v[i].b[k] >= m->nb) ok = 0;
            if (ok) make_tangents(L);
        }
        if (ok && v3) {
            struct { int32_t bone; float c[3], amp; } sw;
            if (read_all(f, &sw, sizeof sw) && sw.bone >= 0 && sw.bone < m->nb && sw.amp > 0) {
                m->sway_bone = sw.bone; memcpy(m->sway_c, sw.c, sizeof sw.c); m->sway_amp = sw.amp;
            }
        }
    }
    fclose(f);
    for (int t = 0; ok && t < m->nt; t++) {
        char key[80];
        snprintf(path, sizeof path, "%s/%s_%d.png", m->dir, m->key, t);
        snprintf(key, sizeof key, "%s_%d", m->key, t);
        m->tex[t] = gpu_hdm_texture(path, key);
        if (!m->tex[t]) ok = 0;
        if (ok && g_nmap) {
            snprintf(path, sizeof path, "%s/%s_%d_n.png", m->dir, m->key, t);
            if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) { snprintf(key, sizeof key, "%s_%d_n", m->key, t); m->nrm[t] = gpu_hdm_texture(path, key); }
            snprintf(path, sizeof path, "%s/%s_%d_o.png", m->dir, m->key, t);
            if (m->nrm[t] && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) { snprintf(key, sizeof key, "%s_%d_o", m->key, t); m->orm[t] = gpu_hdm_texture(path, key); }
            if (m->nrm[t]) LOG("[hdmodel] %s picture %d: normal map%s\n", m->key, t, m->orm[t] ? " and roughness / metal map" : "");
        }
    }
    if (ok && m->dir != g_dir && m->nb == 1 && m->nl == 2 && make_far(&m->lod[1], &m->lod[2], 0.25f, 0.05f)) m->nl = 3;     /* world items only */
    if (!ok) { LOG("[hdmodel] %s/%s: bad file or no picture, the game's own model is drawn\n", m->dir, m->key); InterlockedExchange(&m->state, -1); hds_model(HDS_MODEL_BAD, m->key); return 0; }
    LOG("[hdmodel] %s: %d bones, %d pictures, %u / %u / %u triangles\n", m->key, m->nb, m->nt, m->lod[0].ni / 3, m->nl > 1 ? m->lod[1].ni / 3 : 0,
        m->nl > 2 ? m->lod[2].ni / 3 : 0);
    if (m->sway_bone >= 0) for (int l = 0; l < m->nl; l++) {   /* place along the hair: distance from the head point, 0..255 */
        HLod *L = &m->lod[l];
        if (!L->sway) continue;
        /* 0 where the hair starts, 255 a full SW_LEN further out: short hair (Medusa's snakes, a beard) stays near the
         * first mass and moves as one piece, as before; only a long tail gets the wave */
        float dmin = 1e9f, *dist = malloc(sizeof *dist * L->nv);
        for (uint32_t i = 0; i < L->nv; i++) {
            const float *q = L->v[i].p, *c = m->sway_c;
            dist[i] = sqrtf((q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) + (q[2] - c[2]) * (q[2] - c[2]));
            if (L->sway[i] && dist[i] < dmin) dmin = dist[i];
        }
        L->swt = malloc(L->nv);
        for (uint32_t i = 0; i < L->nv; i++) { float t = (dist[i] - dmin) / SW_LEN; L->swt[i] = (uint8_t)(t >= 1 ? 255 : t <= 0 ? 0 : t * 255); }
        free(dist);
    }
    InterlockedExchange(&m->state, 1);
    return 0;
}

static Mesh *mesh_get(const char *key) {
    for (Mesh *m = g_meshes; m; m = m->next) if (!strcmp(m->key, key)) return m;
    Mesh *m = calloc(1, sizeof *m);
    snprintf(m->key, sizeof m->key, "%s", key); m->dir = g_dir;
    m->next = g_meshes; g_meshes = m;
    HANDLE h = CreateThread(NULL, 0, load_thread, m, 0, NULL);
    if (h) CloseHandle(h); else m->state = -1;
    return m;
}

static int enabled(void) {
    if (g_on >= 0) return g_on;
    const char *e = getenv("GT_HDMODEL");
    g_on = !(e && !strcmp(e, "0"));
    snprintf(g_dir, sizeof g_dir, "%s", e && *e && strcmp(e, "0") ? e : "models");
    g_log = getenv("GT_HDMLOG") != NULL; g_ord = g_log && atoi(getenv("GT_HDMLOG")) == 2;
    e = getenv("GT_HDMODEL_LOD");
    if (e) g_lod = atoi(e) < 0 ? 0 : atoi(e) > 2 ? 2 : atoi(e);
    e = getenv("GT_HDM_NMAP");
    if (e && !strcmp(e, "0")) g_nmap = 0;
e = getenv("GT_HDM_TWIST");
    if (e && *e) { g_twist = (float)atof(e) / 100.0f; if (g_twist < 0) g_twist = 0; if (g_twist > 1) g_twist = 1; }
    e = getenv("GT_HDM_GAIT");      /* percent of the softer walk (gait_bend), 0 = the game's */
    if (e && *e) g_gait = (float)atof(e) / 100.0f;
    e = getenv("GT_HDM_CHAIN");
    if (e && !strcmp(e, "0")) g_chain = 0;
    e = getenv("GT_HDM_SWAY");
    if (e) g_sway = (float)atof(e);
    if (g_on && GetFileAttributesA(g_dir) == INVALID_FILE_ATTRIBUTES) g_on = 0;   /* no folder: nothing to do, ever */
    hds_model(g_on ? HDS_MODEL_ON : HDS_MODEL_OFF, "");
    if (g_on) LOG("[hdmodel] models from %s, level of detail %d\n", g_dir, g_lod);
    return g_on;
}

/* ---------------------------------------------------------------- events */

enum { EV_BEGIN = 1, EV_END, EV_FLUSH, EV_IBEGIN, EV_IEND };   /* I: a world item (below) */
typedef struct {
    uint32_t addr; uint8_t type, pl, bone, blk; Mesh *m;
    float bias, L[3], A[3], C[3], gait, mv[12]; struct Item *it; uint32_t tag;
} Event;
static Event q[QN]; static unsigned q_head, q_tail;
static float blk[PN + 1][MAXB][12], blkv[PN + 1][12]; static unsigned blk_n;   /* blkv: the view matrix */
uint32_t g_hdm_next = 0xFFFFFFFFu;   /* push buffer address of the next event (nv2a.c tests it for every command) */
int g_hdm_tag;                       /* pusher side: inside a replaced part, the game's draws are taken, not drawn */
float g_hdm_tone = 1;                /* g_hdm_tag 3: the game's own draws, this bright */
static int q_broken;

static uint32_t put_addr(void) { return RD32(RD32(0xD0170u)) & 0x03FFFFFCu; }

static Event *post(int type) {
    if (q_tail - q_head >= QN) { q_broken = 1; return NULL; }
    Event *e = &q[q_tail++ % QN];
    memset(e, 0, sizeof *e);
    e->addr = put_addr(); e->type = (uint8_t)type;
    if (q_tail - q_head == 1) g_hdm_next = e->addr;
    return e;
}

/* ---------------------------------------------------------------- guest side */

typedef struct {
    uint32_t midx, hdr; char path[40];
    Mesh *m; int mapped; uint32_t root, tree;
    int other, nx; uint32_t xnode[32]; uint8_t xbone[32];   /* other: a higher level's costume with the first one's mesh; its pieces without a bone */
    uint32_t node[MAXB];            /* the game's node of each bone, 0 = none found */
    float mv[MAXB][12]; uint64_t seen; int sorted, done, parts, nparts, fade;   /* done: this traversal's FLUSH is posted; parts drawn in it, in the last one; fade: a part is see-through */
    float gait, walk; int seq;           /* the softer walk (gait_bend): how much of it now, wanted */
    int found, said, wait;          /* parts found, parts found at the last log line, frames to the next look at the tree */
    uint64_t ord;   /* bones whose node was found by its place in the tree (gp_map): they give a matrix, what is drawn on them is no body part */
} GP;
static GP gp[NPL];
static int g_trav, g_cur = -1, g_curx, g_any; static uint32_t g_travs;
#define NH 512
static struct { uint32_t node; uint8_t pl, bone, extra; } nh[NH];   /* node -> player, bone; extra: hangs on that bone, only not drawn */

/* a bank's load path as the file key: lower case, '/' */
static void bank_path(uint32_t hdr, char path[40]) {
    memcpy(path, g_mem + hdr + 0x20u, 32); path[32] = 0;
    for (char *s = path; *s; s++) { if (*s == '\\') *s = '/'; else if (*s >= 'A' && *s <= 'Z') *s += 32; }
    size_t n = strlen(path);
    while (n && path[n - 1] == '/') path[--n] = 0;
}

static void nh_build(void) {
    memset(nh, 0, sizeof nh);
    for (int n = 0; n < NPL; n++) {
        GP *p = &gp[n];
        if (!p->m || !p->mapped) continue;
        for (int b = 0; b < p->m->nb; b++) {
            if (!p->node[b]) continue;
            uint32_t h = (p->node[b] >> 4) * 0x9E3779B1u >> 23;
            while (nh[h].node) h = (h + 1) & (NH - 1);
            nh[h].node = p->node[b]; nh[h].pl = (uint8_t)n; nh[h].bone = (uint8_t)b; nh[h].extra = 0;
        }
        for (int i = 0; i < p->nx; i++) {
            uint32_t h = (p->xnode[i] >> 4) * 0x9E3779B1u >> 23;
            while (nh[h].node) h = (h + 1) & (NH - 1);
            nh[h].node = p->xnode[i]; nh[h].pl = (uint8_t)n; nh[h].bone = p->xbone[i]; nh[h].extra = 1;
        }
    }
}

static int find_bone(uint32_t node, int *pn, int *extra) {
    uint32_t h = (node >> 4) * 0x9E3779B1u >> 23;
    *extra = 0;
    for (; nh[h].node; h = (h + 1) & (NH - 1)) if (nh[h].node == node) { *pn = nh[h].pl; *extra = nh[h].extra; return nh[h].bone; }
    return -1;
}

static uint32_t bank_hdr(uint32_t midx) {
    uint32_t tab = RD32(RD32(0x14EAACu) + 0x30u);
    return tab && midx && midx <= 0x400 ? RD32(tab + midx * 0x10u + 4u) : 0;
}

/* The mesh file of a costume. A hero wears another bank every ten levels (players/wiz/blu00, blu10 .. blu90, and blu):
 * same bones, other clothes. Without a file of its own such a costume takes the first one's. 1 = that was done. */
static int mesh_key(const char *path, char key[40]) {
    char f[MAX_PATH + 48];
    snprintf(key, 40, "%s", path);
    snprintf(f, sizeof f, "%s/%s.gtm", g_dir, key);
    if (GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES) return 0;
    size_t n = strlen(key);
    while (n && key[n - 1] >= '0' && key[n - 1] <= '9') n--;
    if (n + 3 > 40) return 0;
    strcpy(key + n, "00");
    snprintf(f, sizeof f, "%s/%s.gtm", g_dir, key);
    if (strcmp(key, path) && GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES) return 1;
    snprintf(key, 40, "%s", path);
    return 0;
}

static void gp_bind(GP *p, uint32_t midx) {
    int had = p->mapped;
    p->midx = 0; p->m = NULL; p->mapped = 0; p->found = 0; p->said = -1; p->wait = 0; p->other = 0; p->nx = 0;
    if (had) nh_build();
    uint32_t hdr = bank_hdr(midx);
    if (hdr < 0x10000u || (hdr & 0x7FFFFFFFu) >= RAM_SIZE - 0x1000u || RD32(hdr + 0x40u) != 0xF00B000Du) return;
    char path[40];
    bank_path(hdr, path);
    if (g_log) LOG("[hdmodel] model %u is bank %s\n", midx, path);
    if (strncmp(path, "players/", 8)) return;
    p->midx = midx; p->hdr = hdr;
    snprintf(p->path, sizeof p->path, "%s", path);
    char key[40];
    p->other = mesh_key(path, key);
    if (p->other) LOG("[hdmodel] %s: no file of its own, %s is used\n", path, key);
    p->m = mesh_get(key);
}

/* The game's node of every bone. Bones whose node draws an object of the body bank are found by the object's name;
 * a bone without an object (the pelvis) is the tree parent of a child bone's node.
 * While a level loads the player has no tree (or half of one) for some frames, and the new tree can get the old
 * addresses: so "nothing found" is never final, hdm_traverse looks again every MAP_EVERY frames. */
#define MAP_EVERY 30
static void gp_map(GP *p, int n) {
    Mesh *m = p->m;
    static uint32_t nd[512]; static int16_t par[512]; static uint32_t st[512];
    char oname[MAXOBJ][17];
    memset(oname, 0, sizeof oname);
    uint32_t old[MAXB], oroot = p->root, otree = p->tree;
    memcpy(old, p->node, sizeof old);
    memset(p->node, 0, sizeof p->node);
    p->wait = MAP_EVERY;
    uint32_t names = RD32(p->hdr + 0x5Cu), nn = RD32(p->hdr + 0x4Cu), objtab = RD32(p->hdr + 0x54u);
    for (uint32_t i = 0; i < nn && i < 256; i++) {
        uint32_t oi = RD32(names + i * 0x18u + 0x14u);
        if (oi < MAXOBJ) memcpy(oname[oi], g_mem + names + i * 0x18u, 16);
    }
    /* the tree under the player's root node: child +0x78, sibling +0x7C */
    int cnt = 0, sp = 0, found = 0;
    p->root = RD32(0xBB4F60u + (uint32_t)n * 0x6140u + 0x74u); p->tree = RD32(0xBB4F60u + (uint32_t)n * 0x6140u + 0x7Cu);
    if (p->root) { nd[0] = p->root; par[0] = -1; cnt = 1; st[sp++] = 0; }
    while (sp) {
        int i = (int)st[--sp];
        for (uint32_t ch = RD32(nd[i] + 0x78u); ch && cnt < 512; ch = RD32(ch + 0x7Cu)) {
            if ((ch & 0x7FFFFFFFu) >= RAM_SIZE - 0x100u) break;
            nd[cnt] = ch; par[cnt] = (int16_t)i; st[sp++] = (uint32_t)cnt; cnt++;
        }
    }
    for (int i = 0; i < cnt; i++) {
        uint32_t ref = RD32(nd[i] + 0x6Cu);
        if (!ref || ref >> 16 != p->midx) continue;
        uint32_t oi = (RD32(nd[i] + 0x70u) - objtab) / 0x40u;
        if (oi >= MAXOBJ || !oname[oi][0]) continue;
        if (strlen(oname[oi]) >= 5 && !_stricmp(oname[oi] + strlen(oname[oi]) - 5, "DUMMY")) continue;   /* the empty object: many nodes have it (the green Archer's last hair bone took the node on the floor) */
        for (int b = 0; b < m->nb; b++)
            if (m->bones[b].obj[0] && !p->node[b] && !_stricmp(m->bones[b].obj, oname[oi])) { p->node[b] = nd[i]; found++; break; }
    }
    p->nx = 0;
    if (p->other) for (int i = 0; i < cnt && p->nx < 32; i++) {
        /* the higher costume's own pieces (shoulder plates, a feather): the mesh has none of them, they would float on it.
         * They are told by the bank's prefix (JES_YEL...); the hand's glow is no clothing. */
        uint32_t ref = RD32(nd[i] + 0x6Cu), oi = (RD32(nd[i] + 0x70u) - objtab) / 0x40u;
        if (!ref || ref >> 16 != p->midx || oi >= MAXOBJ || !oname[oi][0]) continue;
        const char *k = p->path + 8;                            /* cls/col.. */
        if (_strnicmp(oname[oi], k, 3) || oname[oi][3] != '_' || _strnicmp(oname[oi] + 4, k + 4, 3) || !_strnicmp(oname[oi] + 7, "CFXP", 4)) continue;
        int known = 0;
        for (int b = 0; b < m->nb; b++) if (p->node[b] == nd[i]) known = 1;
        for (int j = par[i]; j >= 0 && !known; j = par[j])
            for (int b = 0; b < m->nb; b++) if (p->node[b] == nd[j]) { p->xnode[p->nx] = nd[i]; p->xbone[p->nx++] = (uint8_t)b; known = 1; break; }
    }
    int extra = 0; uint64_t ord = 0;
    for (int again = 1; again; ) {
        again = 0;
        for (int b = 0; b < m->nb; b++) {
            int pb = m->bones[b].parent;
            if (pb < 0 || p->node[pb] || !p->node[b]) continue;
            for (int i = 0; i < cnt; i++) if (nd[i] == p->node[b] && par[i] > 0) { p->node[pb] = nd[par[i]]; extra++; again = 1; break; }
        }
    }
    /* Bones that draw nothing and have no drawing bone below them (hair, cape, coat and loin cloth bones of a costume without
     * those parts): by their place in the tree. The game's tree has the skeleton's nodes in the skeleton's order, plus what hangs
     * on it (weapon, effects). Under a known bone the free nodes are given to the free bones in order, when their number is the same. */
    for (int again = 1; again; ) {
        again = 0;
        for (int b = 0; b < m->nb; b++) {
            if (!p->node[b]) continue;
            int bi = -1, nb = 0, nn2 = 0, bl[MAXB], nl2[MAXB];
            for (int i = 0; i < cnt; i++) if (nd[i] == p->node[b]) { bi = i; break; }
            if (bi < 0) continue;
            for (int c = 0; c < m->nb; c++) if (m->bones[c].parent == b && !p->node[c]) bl[nb++] = c;
            if (!nb) continue;
            for (int i = 0; i < cnt && nn2 < MAXB; i++) {
                if (par[i] != bi) continue;
                int used = 0; for (int c = 0; c < m->nb; c++) if (p->node[c] == nd[i]) used = 1;
                if (!used) nl2[nn2++] = i;
            }
            if (nn2 != nb) continue;
            for (int c = 0; c < nb; c++) { p->node[bl[c]] = nd[nl2[c]]; ord |= 1ull << bl[c]; }
            extra += nb; again = 1;
        }
    }
    if (g_log) for (int b = 0; b < m->nb; b++) if (!p->node[b]) LOG("[hdmodel] %s: bone %s has no node of the game\n", p->path, m->bones[b].name);
    if (p->mapped && found && found < p->found && p->root == oroot && p->tree == otree) {
        /* the same tree, a part has no object at this moment (hidden by an animation): the bones stay as they were */
        int in = 1;
        for (int b = 0; b < m->nb && in; b++) if (old[b]) { in = 0; for (int i = 0; i < cnt; i++) if (nd[i] == old[b]) { in = 1; break; } }
        if (in) { memcpy(p->node, old, sizeof old); nh_build(); return; }
    }
    if (found != p->said) LOG("[hdmodel] %s: player %d, model %u, %d nodes in its tree, %d body parts replaced, %d more bones from the tree, %d pieces of the costume left out\n", p->path, n, p->midx, cnt, found, extra, p->nx);
    p->ord = ord;
    p->said = p->found = found;
    p->mapped = found > 0;
    if (p->mapped && !m->shown) { m->shown = 1; hds_model(HDS_MODEL_SHOWN, m->key); }
    nh_build();
}

/* FLUSH: every bone's matrix. A bone the traversal did not reach takes its parent's (rigid to it). */
static void post_flush(int n, int why) {
    GP *p = &gp[n];
    Event *e = post(EV_FLUSH);
    if (!e) return;
    e->tag = (uint32_t)why << 24 | (uint32_t)(p->parts & 255) << 8 | (uint32_t)(p->nparts & 255);
    e->pl = (uint8_t)n; e->m = p->m; e->blk = (uint8_t)(blk_n++ % PN); e->gait = p->gait * g_gait;
    for (int i = 0; i < 12; i++) blkv[e->blk][i] = RDF32(0xB885A0u + i * 4);
    for (int b = 0; b < p->m->nb; b++) {
        int s = b;
        while (s >= 0 && !(p->seen >> s & 1)) s = p->m->bones[s].parent;
        if (s < 0) for (s = 0; s < p->m->nb - 1 && !(p->seen >> s & 1); s++) ;
        float *o = blk[e->blk][b]; const float *a = p->mv[s], *tb = p->m->bones[b].t, *ts = p->m->bones[s].t;
        memcpy(o, a, sizeof p->mv[s]);
        if (s != b) for (int i = 0; i < 3; i++)   /* at its own place, not at the parent's joint (hair and capes were drawn out to there) */
            for (int j = 0; j < 3; j++) o[i * 4 + 3] += a[i * 4 + j] * (tb[j] - ts[j]);
    }
}

void hdm_traverse(int on) {
    if (g_rb_fast || !enabled()) return;
    if (on) {
        g_trav = 1; g_any = 0; g_travs++;
        { static int tt = -1; if (tt < 0) tt = getenv("GT_TRAILTEST") != NULL; if (tt && RD32(0xBB4F60u + 0xE8u)) WR32(0xBB4F60u + 0x968u, 1); }   /* test aid: the weapon's trail on every attack */
        for (int n = 0; n < NPL; n++) {
            GP *p = &gp[n];
            uint32_t midx = RD32(0xBB4F60u + (uint32_t)n * 0x6140u + 0x958u);
            int dup = 0;
            for (int k = 0; k < n; k++) if (gp[k].midx && gp[k].midx == midx) dup = 1;   /* a stale index of an empty slot */
            if (dup) midx = 0;
            if (midx != p->midx) gp_bind(p, midx);
            else if (p->midx) {   /* the same pool, another model loaded into it, or the same one at another place */
                char path[40];
                bank_path(p->hdr, path);
                if (bank_hdr(midx) != p->hdr || strcmp(path, p->path)) gp_bind(p, midx);
            }
            if (p->wait > 0) p->wait--;
            if (p->m && p->m->state == 1 &&
                (!p->wait || p->root != RD32(0xBB4F60u + (uint32_t)n * 0x6140u + 0x74u) || p->tree != RD32(0xBB4F60u + (uint32_t)n * 0x6140u + 0x7Cu)))
                gp_map(p, n);
            p->seen = 0; p->sorted = 0; p->done = 0; p->nparts = p->parts; p->parts = 0; p->fade = 0;
            { float d = p->walk - p->gait; p->gait += d > 0.11f ? 0.11f : d < -0.11f ? -0.11f : d; }   /* 9 frames */
            if (p->m && p->mapped) g_any = 1;
        }
        return;
    }
    g_trav = 0;
    if (!g_any) return;
    /* A mesh that went before the last part (a weapon's trail, a spell): the parts after it must not stay for the next frame, their state
     * names the other one of the game's two pictures and the body was drawn into that one, unseen. And had the first parts no draws (culled), it goes now. */
    for (int n = 0; n < NPL; n++) if (gp[n].m && gp[n].mapped && gp[n].seen && gp[n].done) post_flush(n, 'L');
    if (g_log) for (int n = 0; n < NPL; n++) if (gp[n].m && gp[n].mapped) { static int pw[NPL]; GP *p = &gp[n]; int k = (p->parts << 1) | !p->seen;
        if (k != pw[n] && (p->parts != p->nparts)) { static int said; if (said++ < 1500) LOG("[hdmparts] f%u p%d parts %d (before %d), bones placed %d, done %d\n", gt_frame_no(), n, p->parts, p->nparts, __builtin_popcountll(p->seen), p->done); } pw[n] = k; }
    for (int n = 0; n < NPL; n++) if (gp[n].m && gp[n].mapped && gp[n].seen && !gp[n].done) post_flush(n, 'e');
}

void hdm_node(uint32_t node) {
    if (g_rb_fast) return;
    if (!g_any) return;
    int n, x, b = find_bone(node, &n, &x);
    if (b < 0 || x) return;
    /* 0xA1690 + 0xA18D0 as sDrawGeom calls them: view (3 x 4 rows at 0xB885A0) x the node's matrix (row vectors,
     * translation in row 3) */
    uint32_t N = 0x150FB0u + RD32(0x151FB0u) * 0x40u, V = 0xB885A0u;
    float *o = gp[n].mv[b];
    for (int i = 0; i < 3; i++) {
        float v0 = RDF32(V + i * 16), v1 = RDF32(V + i * 16 + 4), v2 = RDF32(V + i * 16 + 8), v3 = RDF32(V + i * 16 + 12);
        for (int j = 0; j < 4; j++)
            o[i * 4 + j] = v0 * RDF32(N + j * 16) + v1 * RDF32(N + j * 16 + 4) + v2 * RDF32(N + j * 16 + 8) + (j == 3 ? v3 : 0);
    }
    gp[n].seen |= 1ull << b;
}

/* Is the node in the player's tree (weapon and effects included)? Walked fresh: things are hung on it at any time. */
static int in_tree(const GP *p, uint32_t node) {
    static uint32_t st[512];
    int sp = 0, cnt = 0;
    if (node == p->root) return 1;
    if (p->root) st[sp++] = p->root;
    while (sp)
        for (uint32_t ch = RD32(st[--sp] + 0x78u); ch && cnt < 512 && (ch & 0x7FFFFFFFu) < RAM_SIZE - 0x100u; ch = RD32(ch + 0x7Cu)) {
            if (ch == node) return 1;
            cnt++;
            if (sp < 512) st[sp++] = ch;
        }
    return 0;
}

/* DoAnimateTree: [atree] its first node (the player record's +0x7C points there too), atree + 4 the play state: [0] the sequence table (0x30 bytes
 * each, the name first), s16 [0xC] their number, s16 [0xE] the one playing (tools/hdchar/ANIM_FORMAT.md). */
void hdm_anim(uint32_t atree) {
    if (g_rb_fast) return;
    uint32_t nd = atree ? RD32(atree) : 0, tab = nd ? RD32(atree + 4u) : 0;
    if (!tab || g_gait <= 0) return;
    for (int n = 0; n < NPL; n++) {
        GP *p = &gp[n];
        if (!p->m || !p->mapped || nd != p->tree) continue;
        int16_t i = (int16_t)RD16(atree + 4u + 0xEu), cnt = (int16_t)RD16(atree + 4u + 0xCu);
        float w = 0;
        if (i >= 0 && i < cnt) {
            const char *q = (const char *)g_mem + tab + (uint32_t)i * 0x30u;
            /* at full stick the game goes over to RUN after the first step, so it counts most; milder there, it is still a run */
            if (!strcmp(q, "WALK1") || !strcmp(q, "WALK2")) w = 1; else if (!strcmp(q, "RUN1") || !strcmp(q, "RUN2")) w = 0.7f;
            if (g_log && i != p->seq) { LOG("[hdmodel] f%u p%d: sequence %.31s%s\n", gt_frame_no(), n, q, w > 0 ? ", softer legs" : ""); p->seq = i; }
        }
        p->walk = w;
        return;
    }
}

#include "hditems.h"

void hdm_part_begin(X86Context *c) {
    if (g_rb_fast || item_begin(RD32(c->esp + 8u)) || !g_any) return;
    uint32_t node = RD32(c->esp + 8u);
    int n, x, b = find_bone(node, &n, &x);
    /* The glow of a Wizard's hand hangs on such a bone's node: counted as a body part, the whole mesh was drawn with the glow's
     * additive state and was gone for as long as the hand glowed. */
    if (b >= 0 && !x && gp[n].ord >> b & 1) b = -1;
    if (g_ord) {   /* GT_HDMLOG=2: every 40th traversal, the draw order: B a body part, w another thing in the tree, o solid, s see-through; / = the sorted pass */
        static char o[4096]; static int on, was; static uint32_t f;
        if (f != g_travs) { if (on) { o[on] = 0; LOG("[hdmord] %u: %s\n", f, o); } on = 0; was = 0; f = g_travs; }
        if (g_travs % 40 == 0 && on < 4000) {
            if (!g_trav && !was) { o[on++] = '/'; was = 1; }
            if (b >= 0) o[on++] = 'B'; else if (gp[0].m && in_tree(&gp[0], node)) o[on++] = 'w';
            else { int al = RD8(node + 0x53u); if (al == 255 || !al) o[on++] = 'o'; else on += snprintf(o + on, 8, "s%02X", al); }
        }
    }
    uint8_t al = RD8(node + 0x53u);
    int see = al && al != 255;
    if (g_trav && b < 0)
        /* The game draws its objects sorted: the solid ones, the players' parts among them, then the see-through ones, such as
         * a tree it fades out in front of a player. Those write depth too: a mesh drawn after them is hidden (user: "a bug when
         * behind a tree", only the weapon was left). So the mesh comes when its last part is through (as many as in the last
         * traversal), at the latest before the first see-through object. A player who is fading himself waits for his parts. */
        for (int k = 0; k < NPL; k++) {
            GP *p = &gp[k];
            if (!p->m || !p->mapped || !p->parts || p->done || (p->parts < p->nparts && (!see || p->fade)) || in_tree(p, node)) continue;
            post_flush(k, p->parts < p->nparts ? 's' : 'p'); p->done = 1;
        }
    if (b < 0 || !(gp[n].seen >> b & 1)) {
        if (!g_trav)   /* the sorted pass: another object ends a player's run of see-through parts */
            for (int k = 0; k < NPL; k++) if (gp[k].sorted) { post_flush(k, 'S'); gp[k].sorted = 0; }
        return;
    }
    Event *e = post(EV_BEGIN);
    if (!e) return;
    e->pl = (uint8_t)n; e->bone = (uint8_t)b; e->m = gp[n].m;
    g_cur = n << 8 | b; g_curx = x;
    if (!g_trav) gp[n].sorted = 1; else { gp[n].parts++; gp[n].fade |= see; }
}

void hdm_part_end(X86Context *c) {
    (void)c;
    if (g_rb_fast || item_end() || g_cur < 0) return;
    int n = g_cur >> 8, b = g_cur & 255;
    g_cur = -1;
    Event *e = post(EV_END);
    if (!e) return;
    e->pl = (uint8_t)n; e->bone = (uint8_t)b; e->m = gp[n].m;
    e->bias = RDF32(0x14ECC8u) * RDF32(0x115028u);
    e->L[0] = RDF32(0x150B10u); e->L[1] = RDF32(0x150B20u); e->L[2] = RDF32(0x150B30u);
    for (int k = 0; k < 3; k++) { e->C[k] = RDF32(0x150AD0u + k * 4); e->A[k] = RDF32(0x150B00u + k * 4); }
    if (g_log) {   /* our matrix against the one sDrawGeom made for this part (0x150B50) */
        static int cnt; float d = 0;
        for (int k = 0; k < 12; k++) { float x = fabsf(gp[n].mv[b][k] - RDF32(0x150B50u + k * 4)); if (x > d) d = x; }
        if (!g_curx && (cnt < 40 || d > 1e-3f)) { if (cnt++ < 400) LOG("[hdmodel] p%d bone %d %s: matrix difference %.6f, bias %.4f\n", n, b, gp[n].m->bones[b].name, d, e->bias); }
    }
}

/* ---------------------------------------------------------------- pusher side */

typedef struct {
    float col[MAXB][4]; int cnt[MAXB]; float last[MAXB][4]; int has_last[MAXB];
    float L[MAXB][3], A[MAXB][3], C[MAXB][3]; int lit[MAXB];
    float bias; int pend, drawn;         /* drawn: this traversal's mesh is out (hdm_traverse, 'L') */
    int was_lit[MAXB];
    uint32_t snap[2][0x800]; int have[2]; KVertex tmpl;
    Mesh *sw_m; double sw_x[SW_N][3], sw_v[SW_N][3]; LONGLONG sw_t;   /* hair spring: the masses and their speeds, world space */
} HP;
static HP hp[NPL + 1];   /* the last: the world item that is drawn */
static int tag_pl, tag_bone;
static KVertex *out_v; static uint32_t out_cap;
static unsigned stale_flips;
static uint32_t it_nv;   /* world item: vertices of the game's own draws since its BEGIN */
static void item_pb_draw(int topo, const KVertex *v, uint32_t nv);

static int fl_src[NPL + 1][2], fl_nd[NPL + 1];   /* GT_HDMLOG: the bone whose draw gave the state, draws taken since the last FLUSH */
static void hp_reset(HP *h) { memset(h->col, 0, sizeof h->col); memset(h->cnt, 0, sizeof h->cnt); memset(h->lit, 0, sizeof h->lit); h->have[0] = h->have[1] = 0; h->pend = 0; }

void hdm_pb_draw(int topo, const KVertex *v, uint32_t nv) {
    if (g_hdm_tag == 2) { item_pb_draw(topo, v, nv); return; }
    HP *h = &hp[tag_pl];
    if (!nv) return;
    int pass = (KREG(K_COMB_CONTROL) & 0xFF) >= 2;   /* 1 = the overlay pass of a hit flash / skin effect */
    if (!h->have[pass]) { memcpy(h->snap[pass], g_kreg, sizeof h->snap[pass]); h->have[pass] = 1; if (!pass) h->tmpl = v[0]; fl_src[tag_pl][pass] = tag_bone; }
    fl_nd[tag_pl]++;
    if (!h->have[0] && pass) h->tmpl = v[0];
    {   /* GT_HFLOG=1 (debug): the coordinates the game's own parts give the second texture */
        static int hl = -1, said; if (hl < 0) hl = getenv("GT_HFLOG") != NULL;
        if (hl && pass && nv > 6 && said < 60) {
            said++;
            for (uint32_t i = 0; i < 6; i++) LOG("[hfuv] bone %d v%u uv0 %.3f %.3f %.3f %.3f uv1 %.3f %.3f %.3f %.3f mat %X pos %.2f %.2f %.2f fmt1 %08X addr1 %08X col %.2f %.2f a %.2f\n", tag_bone, i, v[i].a[9][0], v[i].a[9][1], v[i].a[9][2], v[i].a[9][3],
                v[i].a[10][0], v[i].a[10][1], v[i].a[10][2], v[i].a[10][3], KREG(K_TEXMAT_EN + 4), v[i].a[0][0], v[i].a[0][1], v[i].a[0][2], KREG(K_TEX_FORMAT(1)), KREG(K_TEX_ADDRESS(1)), v[i].a[3][0], v[i].a[3][1], v[i].a[3][3]);
        }
    }
    if (!pass) {
        float *c = h->col[tag_bone];
        for (uint32_t i = 0; i < nv; i++) { c[0] += v[i].a[3][0]; c[1] += v[i].a[3][1]; c[2] += v[i].a[3][2]; c[3] += v[i].a[3][3]; }
        h->cnt[tag_bone] += (int)nv;
    }
    h->pend = 1;
}

/* The hair spring of a player: steps it to now and returns per mass the offset (view space) of a vertex with sway 1. */
static int sway_step(HP *h, Mesh *m, const float *Mh, const float *V, float d[SW_N][3]) {
    if (m->sway_bone < 0 || g_sway <= 0) return 0;
    const float *c = m->sway_c;
    float pv[3], pw[3], s2 = V[0] * V[0] + V[1] * V[1] + V[2] * V[2];
    for (int i = 0; i < 3; i++) pv[i] = Mh[i * 4] * c[0] + Mh[i * 4 + 1] * c[1] + Mh[i * 4 + 2] * c[2] + Mh[i * 4 + 3] - V[i * 4 + 3];
    if (!(s2 > 1e-6f)) return 0;
    for (int j = 0; j < 3; j++) pw[j] = (V[j] * pv[0] + V[4 + j] * pv[1] + V[8 + j] * pv[2]) / s2;   /* view -> world */
    LARGE_INTEGER now, fq;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&fq);
    double dt = (double)(now.QuadPart - h->sw_t) / (double)fq.QuadPart;
    double far2 = 0;
    for (int j = 0; j < 3; j++) far2 += (h->sw_x[0][j] - pw[j]) * (h->sw_x[0][j] - pw[j]);
    if (h->sw_m != m || dt > 0.25 || dt < 0 || far2 > 9.0) {   /* new model, a pause, a jump to another place */
        for (int n = 0; n < SW_N; n++) for (int j = 0; j < 3; j++) { h->sw_x[n][j] = pw[j]; h->sw_v[n][j] = 0; }
        h->sw_m = m; dt = 0;
    }
    h->sw_t = now.QuadPart;
    /* the first mass: about 2 swings a second, one small overshoot. Each further one hangs on the mass before it,
     * softer and less damped: the end of a tail is slower and swings out more */
    static const double k[SW_N] = {150.0, 130.0, 110.0, 95.0}, cd[SW_N] = {8.0, 7.5, 7.0, 6.5};
    for (double left = dt; left > 1e-6; left -= 1.0 / 240) {
        double st = left < 1.0 / 240 ? left : 1.0 / 240;
        for (int n = 0; n < SW_N; n++) for (int j = 0; j < 3; j++) {
            double to = n ? h->sw_x[n - 1][j] : pw[j];
            h->sw_v[n][j] += (-k[n] * (h->sw_x[n][j] - to) - cd[n] * h->sw_v[n][j]) * st;
            h->sw_x[n][j] += h->sw_v[n][j] * st;
        }
    }
    for (int n = 0; n < SW_N; n++) {
        float D[3], len = 0;
        for (int j = 0; j < 3; j++) { D[j] = (float)(h->sw_x[g_chain ? n : 0][j] - pw[j]); len += D[j] * D[j]; }
        len = sqrtf(len);
        float g = g_sway * m->sway_amp / (0.3f + len);          /* the full sway is never quite reached */
        for (int i = 0; i < 3; i++) d[n][i] = (V[i * 4] * D[0] + V[i * 4 + 1] * D[1] + V[i * 4 + 2] * D[2]) * g;
        if (g_log && n == SW_N - 1) { static int cnt; if (len > 0.05f && cnt++ < 40) LOG("[hdmodel] hair lag %.3f at the tips (largest sway %.2f)\n", len, m->sway_amp); }
    }
    return 1;
}

/* The game's WALK is its RUN played slower: the shin kicks up behind to the horizontal and the thigh hardly comes forward
 * (knee bent up to 114 degrees, a walk needs 60). On the HD legs that looked odd (user, the Archer). Per leg, from the angle
 * between thigh and shin: what is over 40 degrees is kept by 40 percent, the thigh turns forward by 35 percent of it, the
 * foot up by 25. A leg that carries the body bends less than that and stays as it is, so the feet stay on the ground.
 * The other classes have a real walk; what they share is the shin that kicks up behind in the RUN. Theirs counts how far the
 * shin stands behind the vertical, over 50 degrees, and only as far as the foot is above the other foot (none at 5 percent of
 * the leg's length, all at 25), so a foot on the ground stays there and a high knee in front (Jester, Dwarf) is left alone.
 * Same rules as tools/hdchar/bl_gait.py. M: the bones' matrices with the bind translation in, s: without; w: how much. */
static void gait_bend(const Mesh *m, float M[][12], float s[][12], float w) {
    int arc = strstr(m->key, "/arc/") != NULL;
    float X[3][3];                                    /* the figure's up and forward axes in view space, from the root */
    for (int a = 1; a < 3; a++) {
        float l = 0; for (int j = 0; j < 3; j++) { X[a][j] = s[0][j * 4 + a]; l += X[a][j] * X[a][j]; }
        l = sqrtf(l); if (l < 1e-6f) return;
        for (int j = 0; j < 3; j++) X[a][j] /= l;
    }
    /* the two kinds of skeleton; the last bone of the second is ..HEEL / ..THEE or ..FOOT / ..TFOO */
    static const char *leg[2][2][4] = {{{"L_HIP", "L_KNEE", "L_ANKLE", ""}, {"R_HIP", "R_KNEE", "R_ANKLE", ""}},
        {{"LEFTU#1", "LEFTL#1", "LEFTHEEL", "LEFTFOOT"}, {"RIGHT#1", "RIGHT#3", "RIGHTHEE", "RIGHTFOO"}}};
    int B[2][3]; memset(B, -1, sizeof B);
    for (int i = 0; i < m->nb; i++) for (int y = 0; y < 2; y++) for (int g = 0; g < 2; g++) for (int k = 0; k < 4; k++)
        if (!strcmp(m->bones[i].name, leg[y][g][k])) B[g][k < 3 ? k : 2] = i;
    for (int g = 0; g < 2; g++) for (int k = 0; k < 3; k++) if (B[g][k] < 0) return;
    float rise = 0;                                   /* how far the left foot is above the right one */
    for (int j = 0; j < 3; j++) rise += (s[B[0][2]][j * 4 + 3] - s[B[1][2]][j * 4 + 3]) * X[1][j];
    for (int g = 0; g < 2; g++) {
        const int *b = B[g];
        float J[3][3], dy[2], df[2];
        for (int k = 0; k < 3; k++) for (int j = 0; j < 3; j++) J[k][j] = s[b[k]][j * 4 + 3];
        for (int k = 0; k < 2; k++) {
            dy[k] = df[k] = 0;
            for (int j = 0; j < 3; j++) { dy[k] -= (J[k + 1][j] - J[k][j]) * X[1][j]; df[k] += (J[k + 1][j] - J[k][j]) * X[2][j]; }
        }
        float over = (atan2f(df[0], dy[0]) - atan2f(df[1], dy[1])) * 57.29578f;
        if (over < 0) over += 360;
        over -= 40;
        if (!arc) {
            float len = 0;
            for (int k = 0; k < 2; k++) { float d = 0; for (int j = 0; j < 3; j++) d += (J[k + 1][j] - J[k][j]) * (J[k + 1][j] - J[k][j]); len += sqrtf(d); }
            float x = len > 1e-6f ? ((g ? -rise : rise) / len - 0.05f) / 0.2f : 0;
            x = x < 0 ? 0 : x > 1 ? 1 : x;
            over = (-atan2f(df[1], dy[1]) * 57.29578f - 50) * x * x * (3 - 2 * x);
        }
        if (over <= 0 || over > 140) continue;
        const float ang[3] = {0.35f * over * w, 0.6f * over * w, 0.25f * over * w};
        for (int k = 0; k < 3; k++) {                 /* hip, knee, ankle: each turns all that hangs on it */
            float a = ang[k] / 57.29578f, sn = sinf(a), c1 = cosf(a) - 1, R[3][3];
            for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++)
                R[i][j] = (i == j) + sn * (X[1][i] * X[2][j] - X[2][i] * X[1][j]) + c1 * (X[1][i] * X[1][j] + X[2][i] * X[2][j]);
            const float at[3] = {J[k][0], J[k][1], J[k][2]};
            for (int i = 0; i < m->nb; i++) {
                int q = i; while (q >= 0 && q != b[k]) q = m->bones[q].parent;
                if (q < 0) continue;
                float o[12];
                for (int r = 0; r < 3; r++) for (int j = 0; j < 4; j++) {
                    o[r * 4 + j] = j == 3 ? at[r] : 0;
                    for (int t = 0; t < 3; t++) o[r * 4 + j] += R[r][t] * (M[i][t * 4 + j] - (j == 3 ? at[t] : 0));
                }
                memcpy(M[i], o, sizeof o);
            }
            for (int n = k + 1; n < 3; n++) {
                float o[3];
                for (int r = 0; r < 3; r++) { o[r] = at[r]; for (int t = 0; t < 3; t++) o[r] += R[r][t] * (J[n][t] - at[t]); }
                memcpy(J[n], o, sizeof o);
            }
        }
    }
}

void gpu_par_locked(void (*fn)(void *, int, int), void *arg, int parts);
typedef struct { const Event *e; const HP *h; const HLod *L; float (*M)[12], (*col)[4], (*den)[3], (*sd)[3], (*out_n)[3]; float bias, top; int sway; } SkinJob;
/* A part of a model's vertices in view space, with their light: on the renderer's helper threads (a frame of the Sky realm has 300 models). */
static void skin_part(void *a, int part, int parts) {
    const SkinJob *j_ = a; const Event *e = j_->e; const HP *h = j_->h; const HLod *L = j_->L;
    float (*M)[12] = j_->M, (*col)[4] = j_->col, (*den)[3] = j_->den, (*sd)[3] = j_->sd, (*out_n)[3] = j_->out_n; const float bias = j_->bias, top = j_->top; const int sway = j_->sway;
    const uint32_t i0 = (uint32_t)((uint64_t)L->nv * part / parts), i1 = (uint32_t)((uint64_t)L->nv * (part + 1) / parts);
    for (uint32_t i = i0; i < i1; i++) {
        const HVert *v = &L->v[i];
        float p[3] = {0, 0, 0}, c[4] = {0, 0, 0, 0}, vn[3] = {0, 0, 0};
        for (int k = 0; k < 4; k++) {
            if (!v->w[k]) continue;
            int b = v->b[k]; float w = v->w[k] * (1.0f / 255.0f); const float *mm = M[b];
            p[0] += w * (mm[0] * v->p[0] + mm[1] * v->p[1] + mm[2] * v->p[2] + mm[3]);
            p[1] += w * (mm[4] * v->p[0] + mm[5] * v->p[1] + mm[6] * v->p[2] + mm[7]);
            p[2] += w * (mm[8] * v->p[0] + mm[9] * v->p[1] + mm[10] * v->p[2] + mm[11]);
            for (int j = 0; j < 3; j++) vn[j] += w * (mm[j * 4] * v->n[0] + mm[j * 4 + 1] * v->n[1] + mm[j * 4 + 2] * v->n[2]);
            if (h->lit[b]) {
                float d = v->n[0] * h->L[b][0] + v->n[1] * h->L[b][1] + v->n[2] * h->L[b][2];
                d = d < 0 ? 0 : d > 1 ? 1 : d;
                for (int ch = 0; ch < 3; ch++) c[ch] += w * col[b][ch] * (den[b][ch] ? (h->A[b][ch] + h->C[b][ch] * d) / den[b][ch] : 1.0f);
            } else for (int ch = 0; ch < 3; ch++) c[ch] += w * col[b][ch];
            c[3] += w * col[b][3];
        }
        if (e->pl == NPL) {      /* world items: in strong light the game's colour x 2 made gold and food glare; dark places stay as they are */
            float mx = c[0] > c[1] ? c[0] : c[1]; if (c[2] > mx) mx = c[2];
            float knee = top * 0.6f; if (mx > knee) { float g = (knee + (top - knee) * (1 - expf(-(mx - knee) / (top - knee)))) / mx; for (int ch = 0; ch < 3; ch++) c[ch] *= g; }
            for (int ch = 0; ch < 3; ch++) c[ch] *= e->it->tone;
        }
        if (sway && L->sway[i]) {
            float a = L->sway[i] * (1.0f / 255.0f), t = (L->swt ? L->swt[i] : 0) * ((SW_N - 1) / 255.0f);
            int n0 = (int)t; if (n0 > SW_N - 2) n0 = SW_N - 2;
            float f = t - n0;
            for (int j = 0; j < 3; j++) p[j] += a * (sd[n0][j] * (1 - f) + sd[n0 + 1][j] * f);
        }
        KVertex *o = &out_v[i];
        *o = h->tmpl;
        out_n[i][0] = vn[0]; out_n[i][1] = vn[1]; out_n[i][2] = -vn[2];
        o->a[0][0] = p[0]; o->a[0][1] = p[1]; o->a[0][2] = -(p[2] - bias); o->a[0][3] = 1;
        for (int ch = 0; ch < 4; ch++) o->a[3][ch] = c[ch] < 0 ? 0 : c[ch] > 1 ? 1 : c[ch];
        o->a[9][0] = v->uv[0]; o->a[9][1] = v->uv[1]; o->a[9][2] = 0; o->a[9][3] = 1;
        if (L->tan) {   /* for the normal map (gen_ps, hdm): normal, tangent and the part's light, all in the rest space */
            float l[3] = {0, 0, 0}, am = 0;
            for (int k = 0; k < 4; k++) {
                int bb = v->b[k]; if (!v->w[k] || !h->lit[bb]) continue;
                float w = v->w[k] * (1.0f / 255.0f), la = 0.299f * h->A[bb][0] + 0.587f * h->A[bb][1] + 0.114f * h->A[bb][2],
                      lc = 0.299f * h->C[bb][0] + 0.587f * h->C[bb][1] + 0.114f * h->C[bb][2];
                if (lc < 1e-3f) continue;
                l[0] += w * h->L[bb][0]; l[1] += w * h->L[bb][1]; l[2] += w * h->L[bb][2]; am += w * la / lc;
            }
            o->a[10][0] = v->n[0]; o->a[10][1] = v->n[1]; o->a[10][2] = v->n[2]; o->a[10][3] = 1;
            memcpy(o->a[11], L->tan[i], sizeof o->a[11]);
            o->a[12][0] = l[0]; o->a[12][1] = l[1]; o->a[12][2] = l[2]; o->a[12][3] = am < 0.05f ? 0.05f : am > 8 ? 8 : am;
        }
    }
}

/* The same as skin_part for a world item of one rigid piece (nearly all of them). */
static float rig_col[258][4]; static float rig_l[4];
void rig_light(const RigLight *r, int i, float out[4]) {
    const float top = r->top, knee = top * 0.6f, *col = r->col, *den = r->den, d = (float)i / 256; float c[3];
    for (int k = 0; k < 3; k++) c[k] = r->lit ? col[k] * (den[k] ? (r->A[k] + r->C[k] * d) / den[k] : 1.0f) : col[k];
    float mx = c[0] > c[1] ? c[0] : c[1]; if (c[2] > mx) mx = c[2];
    float g = mx > knee ? (knee + (top - knee) * (1 - expf(-(mx - knee) / (top - knee)))) / mx : 1;
    for (int k = 0; k < 3; k++) { float x = c[k] * g * r->tone; out[k] = x < 0 ? 0 : x > 1 ? 1 : x; }
    out[3] = col[3] < 0 ? 0 : col[3] > 1 ? 1 : col[3];
}
static void rigid_light(const SkinJob *j, int firsts) {      /* firsts: only what the first vertex of every piece needs */
    const HP *h = j->h; const float *A = h->A[0], *C = h->C[0];
    const RigLight r = { j->col[0], j->den[0], A, C, h->lit[0], j->top, j->e->it->tone };
    if (firsts) for (uint32_t k = 0; k < j->L->nsub; k++) {
        const float *n = j->L->v[j->L->sub[k].v0].n, *l = h->L[0]; float d = (n[0] * l[0] + n[1] * l[1] + n[2] * l[2]) * 256; int i = (int)(d > 0 ? d < 256 ? d : 256 : 0);
        rig_light(&r, i, rig_col[i]); rig_light(&r, i < 256 ? i + 1 : 256, rig_col[i + 1]);
    } else {
        for (int i = 0; i <= 256; i++) rig_light(&r, i, rig_col[i]);
        memcpy(rig_col[257], rig_col[256], sizeof rig_col[0]);
    }
    memset(rig_l, 0, sizeof rig_l);
    float am = 0, la = 0.299f * A[0] + 0.587f * A[1] + 0.114f * A[2], lc = 0.299f * C[0] + 0.587f * C[1] + 0.114f * C[2];
    if (h->lit[0] && lc >= 1e-3f) { memcpy(rig_l, h->L[0], 12); am = la / lc; }
    rig_l[3] = am < 0.05f ? 0.05f : am > 8 ? 8 : am;
}
static void rigid_part(void *a, int part, int parts) {
    const SkinJob *j = a; const HP *h = j->h; const HLod *L = j->L; const float *m = j->M[0], *l = h->L[0]; const float bias = j->bias; float (*out_n)[3] = j->out_n;
    const uint32_t i0 = (uint32_t)((uint64_t)L->nv * part / parts), i1 = (uint32_t)((uint64_t)L->nv * (part + 1) / parts);
    const KVertex t = h->tmpl;
    for (uint32_t i = i0; i < i1; i++) {
        const HVert *v = &L->v[i]; const float *p = v->p, *n = v->n; KVertex *o = &out_v[i];
        __builtin_memcpy_inline(o, &t, sizeof t);      /* not a call for each vertex */
        o->a[0][0] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
        o->a[0][1] = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
        o->a[0][2] = -(m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11] - bias); o->a[0][3] = 1;
        out_n[i][0] = m[0] * n[0] + m[1] * n[1] + m[2] * n[2]; out_n[i][1] = m[4] * n[0] + m[5] * n[1] + m[6] * n[2]; out_n[i][2] = -(m[8] * n[0] + m[9] * n[1] + m[10] * n[2]);
        float d = (n[0] * l[0] + n[1] * l[1] + n[2] * l[2]) * 256; d = d > 0 ? d < 256 ? d : 256 : 0;      /* not a number: 0 */
        int k = (int)d; float f = d - (float)k; const float *c = rig_col[k];
        for (int x = 0; x < 4; x++) o->a[3][x] = c[x] + (c[4 + x] - c[x]) * f;
        o->a[9][0] = v->uv[0]; o->a[9][1] = v->uv[1]; o->a[9][2] = 0; o->a[9][3] = 1;
        if (L->tan) {
            o->a[10][0] = n[0]; o->a[10][1] = n[1]; o->a[10][2] = n[2]; o->a[10][3] = 1;
            memcpy(o->a[11], L->tan[i], sizeof o->a[11]); memcpy(o->a[12], rig_l, sizeof rig_l);
        }
    }
}

const float (*g_hdm_vn)[3];
static void flush(Event *e) {
    HP *h = &hp[e->pl];
    Mesh *m = e->m;
    if (g_log && e->pl < NPL) {      /* every change of the state a player's mesh is drawn with */
        static uint32_t was[NPL][8]; static int said; uint32_t *S = h->snap[h->have[0] ? 0 : 1], now[8] = {0};
        now[0] = (uint32_t)(h->pend << 2 | h->have[1] << 1 | h->have[0]);
        if (now[0] & 3) { now[1] = S[K_BLEND_EN >> 2]; now[2] = S[K_BLEND_SFACTOR >> 2]; now[3] = S[K_BLEND_DFACTOR >> 2]; now[4] = S[K_DEPTH_MASK >> 2]; now[5] = S[K_DEPTH_TEST_EN >> 2]; }
        now[6] = (uint32_t)fl_src[e->pl][h->have[0] ? 0 : 1]; now[7] = e->tag;
        if (memcmp(was[e->pl], now, sizeof now) && said++ < 3000) {
            float al = 0; int c = 0; for (int b = 0; m && b < m->nb; b++) { al += h->col[b][3]; c += h->cnt[b]; }
            LOG("[hdmflush] f%u p%d pend/have %X blend %X %X/%X zmask %X ztest %X state from bone %d %s, %d draws, alpha %.2f, why %c parts %u of %u\n", gt_frame_no(), e->pl, now[0], now[1], now[2], now[3], now[4], now[5],
                (int)now[6], m && now[6] < (uint32_t)m->nb ? m->bones[now[6]].name : "-", fl_nd[e->pl], c ? al / (float)c : -1, (char)(e->tag >> 24 ? e->tag >> 24 : '?'), e->tag >> 8 & 255, e->tag & 255);
            memcpy(was[e->pl], now, sizeof now);
        }
        fl_nd[e->pl] = 0;
    }
    if (!h->pend || !m || m->state != 1 || (!h->have[0] && !h->have[1])) { hp_reset(h); return; }
    static float it_far = -1; if (it_far < 0) { const char *q = getenv("GT_ITEMLOD"); it_far = q && *q ? (float)atof(q) : 55.0f; }
    int lod = g_lod;   /* a world item: the light version from 55 units on (100 pixels at 1440 lines), the far one (hdfar.h) from 88. Both look the same as the full one there. Barrel tops
                        * once flickered between two versions at 45; that was a ring .01 over the boards in the model itself */
    if (e->pl == NPL) { float d = fabsf(e->mv[11]); lod = (d > it_far) + (d > it_far * 1.6f); }
    HLod *L = &m->lod[lod < m->nl ? lod : m->nl - 1];
    {   /* GT_HDMDUMP=<n>: every n-th FLUSH, out/hdmdump_<k>.bin: bones, names, rest places, matrices (view space), for tools/hdchar/gamepose.py */
        static int every = -1, cnt, no; if (every < 0) { const char *q = getenv("GT_HDMDUMP"); every = q ? atoi(q) : 0; }
        if (every && ++cnt % every == 0 && no < 200) {
            char fn[64]; snprintf(fn, sizeof fn, "%s_%03d.bin", getenv("GT_HDMDUMPTO") ? getenv("GT_HDMDUMPTO") : "out/hdmdump", no++);
            FILE *f = fopen(fn, "wb");
            if (f) { fwrite(&m->nb, 4, 1, f); fwrite(m->key, 1, sizeof m->key, f); for (int b = 0; b < m->nb; b++) { fwrite(m->bones[b].name, 1, 16, f); fwrite(m->bones[b].t, 4, 3, f); fwrite(blk[e->blk][b], 4, 12, f); } fclose(f); }
        }
    }
    if (e->pl == NPL) {   /* GT_FRAMELOG=1: how many world items, and how far away */
        static int lg = -1; if (lg < 0) lg = getenv("GT_FRAMELOG") != NULL;
        if (lg) {
            static unsigned f0; static uint32_t n, nv, far_[6]; unsigned f = gt_frame_no(); float d = fabsf(e->mv[11]);
            n++; nv += L->nv; far_[d < 30 ? 0 : d < 45 ? 1 : d < 60 ? 2 : d < 80 ? 3 : d < 110 ? 4 : 5]++;
            if (f - f0 >= 300) {
                double k = 1.0 / (f - f0);
                LOG("[items] %u frames: %.0f models a frame, %.0f vertices; by distance to 30/45/60/80/110/more: %.0f %.0f %.0f %.0f %.0f %.0f\n", f - f0, n * k, nv * k, far_[0] * k, far_[1] * k, far_[2] * k, far_[3] * k, far_[4] * k, far_[5] * k);
                f0 = f; n = nv = 0; memset(far_, 0, sizeof far_);
            }
        }
    }
    h->drawn = 1;
    LARGE_INTEGER ft0; QueryPerformanceCounter(&ft0);
    static float (*out_n)[3];
    if (L->nv > out_cap) { out_cap = L->nv; free(out_v); out_v = malloc(sizeof *out_v * out_cap); free(out_n); out_n = malloc(sizeof *out_n * out_cap); }
    /* per bone: matrix with the bind translation folded in, colour, light */
    static float M[MAXB][12], col[MAXB][4], den[MAXB][3], ksum[MAXB]; static int kn[MAXB];
    float mean[4] = {0}; int nm = 0;
    for (int b = 0; b < m->nb; b++) {
        const float *s = blk[e->blk][b], *t = m->bones[b].t;
        memcpy(M[b], s, sizeof M[b]);
        for (int i = 0; i < 3; i++) M[b][i * 4 + 3] = s[i * 4 + 3] - (s[i * 4] * t[0] + s[i * 4 + 1] * t[1] + s[i * 4 + 2] * t[2]);
        if (h->cnt[b]) {
            for (int k = 0; k < 4; k++) { col[b][k] = h->col[b][k] / h->cnt[b]; h->last[b][k] = col[b][k]; mean[k] += col[b][k]; }
            h->has_last[b] = 1; nm++;
        }
        ksum[b] = 0; kn[b] = 0;
    }
    if (m->tw_up >= 0 && g_twist < 0.999f) {
        const float *A = M[m->tw_root], *B = M[m->tw_up];
        float Ra[9], Rb[9], D[9], sa = sqrtf(A[0] * A[0] + A[4] * A[4] + A[8] * A[8]), sb = sqrtf(B[0] * B[0] + B[4] * B[4] + B[8] * B[8]);
        if (sa > 1e-6f && sb > 1e-6f) {
            for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { Ra[i * 3 + j] = A[i * 4 + j] / sa; Rb[i * 3 + j] = B[i * 4 + j] / sb; }
            for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) D[i * 3 + j] = Rb[i * 3] * Ra[j * 3] + Rb[i * 3 + 1] * Ra[j * 3 + 1] + Rb[i * 3 + 2] * Ra[j * 3 + 2];
            float cs = (D[0] + D[4] + D[8] - 1) * 0.5f; cs = cs < -1 ? -1 : cs > 1 ? 1 : cs;
            float ang = acosf(cs), sn = sinf(ang);
            if (ang > 1e-3f && ang < 2.6f && sn > 1e-4f) {
                float w[3] = {(D[7] - D[5]) / (2 * sn) * ang, (D[2] - D[6]) / (2 * sn) * ang, (D[3] - D[1]) / (2 * sn) * ang}, wl[3], w2[3];
                for (int j = 0; j < 3; j++) wl[j] = Ra[j] * w[0] + Ra[3 + j] * w[1] + Ra[6 + j] * w[2];      /* in the hips' own axes */
                static float acc[3]; static int n;
                for (int j = 0; j < 3; j++) { float d = fabsf(wl[j]) * 57.3f; if (d > acc[j]) acc[j] = d; }
                if (++n == 600) { LOG("[hdmodel] %s: chest against hips, largest in 600 frames: %.1f / %.1f / %.1f degrees about x / y / z (left-right axis %c), %d %% kept\n", m->key, acc[0], acc[1], acc[2], "xyz"[m->tw_lat], (int)(g_twist * 100 + 0.5f)); n = 0; acc[0] = acc[1] = acc[2] = 0; }
                for (int j = 0; j < 3; j++) if (j != m->tw_lat) wl[j] *= g_twist;
                for (int i = 0; i < 3; i++) w2[i] = Ra[i * 3] * wl[0] + Ra[i * 3 + 1] * wl[1] + Ra[i * 3 + 2] * wl[2];
                float a2 = sqrtf(w2[0] * w2[0] + w2[1] * w2[1] + w2[2] * w2[2]), N[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, Cm[9];
                if (a2 > 1e-6f) {   /* Rodrigues */
                    float x = w2[0] / a2, y = w2[1] / a2, z = w2[2] / a2, c = cosf(a2), sI = sinf(a2), t = 1 - c;
                    N[0] = t * x * x + c; N[1] = t * x * y - sI * z; N[2] = t * x * z + sI * y;
                    N[3] = t * x * y + sI * z; N[4] = t * y * y + c; N[5] = t * y * z - sI * x;
                    N[6] = t * x * z - sI * y; N[7] = t * y * z + sI * x; N[8] = t * z * z + c;
                }
                for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) Cm[i * 3 + j] = N[i * 3] * D[j * 3] + N[i * 3 + 1] * D[j * 3 + 1] + N[i * 3 + 2] * D[j * 3 + 2];
                const float *su = blk[e->blk][m->tw_up]; float pv[3] = {su[3], su[7], su[11]};   /* the waist joint, posed */
                for (int b = 0; b < m->nb; b++) {
                    if (!m->tw_sub[b]) continue;
                    float o[12];
                    for (int i = 0; i < 3; i++) {
                        for (int j = 0; j < 3; j++) o[i * 4 + j] = Cm[i * 3] * M[b][j] + Cm[i * 3 + 1] * M[b][4 + j] + Cm[i * 3 + 2] * M[b][8 + j];
                        o[i * 4 + 3] = Cm[i * 3] * (M[b][3] - pv[0]) + Cm[i * 3 + 1] * (M[b][7] - pv[1]) + Cm[i * 3 + 2] * (M[b][11] - pv[2]) + pv[i];
                    }
                    memcpy(M[b], o, sizeof o);
                }
            }
        }
    }
    if (e->gait > 0) gait_bend(m, M, blk[e->blk], e->gait);
    for (int b = 0; b < m->nb; b++) { if (h->lit[b]) h->was_lit[b] = 1; else if (h->was_lit[b]) h->lit[b] = 1; }   /* a part still to come: its last light, as its last colour */
    for (int k = 0; k < 4; k++) mean[k] = nm ? mean[k] / nm : 1.0f;
    for (int b = 0; b < m->nb; b++) if (!h->cnt[b]) memcpy(col[b], h->has_last[b] ? h->last[b] : mean, sizeof col[b]);
    /* the game's vertex light is ambient + colour x clamp(n . l) per part: the same rule on the mesh's normals, scaled
     * so that each part keeps the mean colour the game gave it (which also holds its point lights) */
    /* a model of one piece: the sum depends on the direction of its light only, and most items lie still */
    float *known = NULL; int have_k = 0;
    if (m->nb == 1 && h->lit[0] && gt_opt(OPT_MEAN)) {
        uint32_t b[3]; memcpy(b, h->L[0], 12);
        known = L->lm[(b[0] * 0x9E3779B1u ^ b[1] * 0x85EBCA77u ^ b[2] * 0xC2B2AE3Du) >> 26].l;      /* l[3], then k: nothing in it yet = no light = 0 */
        have_k = !memcmp(known, h->L[0], 12);
        static int lg = -1; static unsigned n, hit; if (lg < 0) lg = getenv("GT_FRAMELOG") != NULL;
        if (lg) { n++; hit += (unsigned)have_k; if (n == 60000) { LOG("[items] light sums known: %u of %u\n", hit, n); n = hit = 0; } }
    }
    if (!have_k) for (uint32_t i = 0; i < L->nv; i++) {
        const HVert *v = &L->v[i]; int b = v->b[0];
        if (!h->lit[b]) continue;
        float d = v->n[0] * h->L[b][0] + v->n[1] * h->L[b][1] + v->n[2] * h->L[b][2];
        ksum[b] += d < 0 ? 0 : d > 1 ? 1 : d; kn[b]++;
    }
    for (int b = 0; b < m->nb; b++) {
        float k = have_k ? known[3] : kn[b] ? ksum[b] / kn[b] : 0.5f;
        if (known && !have_k) { memcpy(known, h->L[0], 12); known[3] = k; }
        for (int c = 0; c < 3; c++) { den[b][c] = h->A[b][c] + h->C[b][c] * k; if (!(den[b][c] > 1e-3f)) den[b][c] = 0; }
    }
    float bias = h->bias, sd[SW_N][3];
    int sway = L->sway && sway_step(h, m, M[m->sway_bone < 0 ? 0 : m->sway_bone], blkv[e->blk], sd);
    RigDraw rig; float rig_size = 1; int rigged = 0; static SkinJob rig_arg;
    {
        static float top = -1; if (top < 0) { const char *q = getenv("GT_ITEMLIGHT"); top = q && *q ? (float)atof(q) / 100 : 0.40f; }
        SkinJob j = { e, h, L, M, col, den, sd, out_n, bias, top, sway };
        void (*fn)(void *, int, int) = skin_part;
        if (e->pl == NPL && m->nb == 1 && !sway) {        /* one rigid piece: its light only depends on n . l, so 257 steps of it are worked out first */
            static int chk = -1; if (chk < 0) { const char *q = getenv("GT_ITEMFAST"); chk = !(q && *q == '0'); }
            if (chk) {
                rigged = gt_opt(OPT_RIG) && h->have[0] && !h->have[1] && L->nv >= 64 && gpu_rig_ok(h->snap[0]);
                rigid_light(&j, rigged); fn = rigid_part;
            }
        }
        if (rigged) {      /* rig.h */
            const float *q = M[0];
            rig_arg = j;
            if (!L->mid) {
                L->mid = calloc(L->nsub, sizeof *L->mid);
                for (uint32_t k = 0; k < L->nsub; k++) {
                    double c[3] = {0, 0, 0}; const HSub *u = &L->sub[k];
                    for (uint32_t i = u->v0; i < u->v0 + u->nv; i++) for (int x = 0; x < 3; x++) c[x] += L->v[i].p[x];
                    for (int x = 0; x < 3; x++) L->mid[k][x] = u->nv ? (float)(c[x] / u->nv) : 0;
                    for (uint32_t i = 0; i < u->ni; i++) {      /* [3]: the longest edge */
                        const float *a = L->v[u->v0 + L->idx[u->i0 + i]].p, *b = L->v[u->v0 + L->idx[u->i0 + (i % 3 == 2 ? i - 2 : i + 1)]].p;
                        float d = (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]); if (d > L->mid[k][3]) L->mid[k][3] = d;
                    }
                    L->mid[k][3] = sqrtf(L->mid[k][3]);
                }
            }
            rig = (RigDraw){ .v = L->v, .tan = (const float (*)[4])L->tan, .idx = L->idx, .nv = L->nv, .ni = L->ni, .gpu = &L->gpu,
                             .m = { { q[0], q[1], q[2], q[3] }, { q[4], q[5], q[6], q[7] }, { -q[8], -q[9], -q[10], -(q[11] - bias) } },
                             .top = top, .tone = e->it->tone, .lit = h->lit[0], .tmpl = &h->tmpl, .fill = rigid_part, .fill_arg = &rig_arg };
            rig_size = 0; for (int x = 0; x < 3; x++) { float d = sqrtf(q[x] * q[x] + q[4 + x] * q[4 + x] + q[8 + x] * q[8 + x]); if (d > rig_size) rig_size = d; }
            memcpy(rig.col, col[0], 16); memcpy(rig.den, den[0], 12); memcpy(rig.A, h->A[0], 12); memcpy(rig.C, h->C[0], 12); memcpy(rig.l, h->L[0], 12); memcpy(rig.rl, rig_l, 16);
            for (uint32_t k = 0; k < L->nsub; k++) {      /* the draw looks at the first vertex of a piece */
                SkinJob one = j; HLod L1 = *L; L1.v += L->sub[k].v0; L1.nv = 1; if (L1.tan) L1.tan += L->sub[k].v0;
                KVertex *keep_v = out_v; out_v += L->sub[k].v0; one.L = &L1; one.out_n = out_n + L->sub[k].v0;
                rigid_part(&one, 0, 1); out_v = keep_v;
            }
        } else if (L->nv >= (fn == rigid_part ? 2500u : 400u)) gpu_par_locked(fn, &j, L->nv >= 4000 ? 16 : 8); else fn(&j, 0, 1);
    }
    if (g_log) {
        static int cnt;
        if (cnt++ < 8) {
            const KVertex *t = &h->tmpl;
            LOG("[hdmodel] flush p%d %s: %u vertices, state %d/%d, part vertex %.2f %.2f %.2f colour %.2f %.2f %.2f %.2f, ours %.2f %.2f %.2f colour %.2f %.2f %.2f, cull %X blend %X\n",
                e->pl, m->key, L->nv, h->have[0], h->have[1], t->a[0][0], t->a[0][1], t->a[0][2], t->a[3][0], t->a[3][1], t->a[3][2], t->a[3][3],
                out_v[0].a[0][0], out_v[0].a[0][1], out_v[0].a[0][2], out_v[0].a[3][0], out_v[0].a[3][1], out_v[0].a[3][2],
                h->snap[h->have[0] ? 0 : 1][K_CULL_EN >> 2], h->snap[h->have[0] ? 0 : 1][K_BLEND_EN >> 2]);
        }
    }
    {   /* GT_HFLOG=1 (debug): which registers differ between a model's own pass and the overlay pass of a hit flash */
        static int hl = -1, said; if (hl < 0) hl = getenv("GT_HFLOG") != NULL;
        if (hl && h->have[1] && said < 6) {
            said++; LOG("[hf] %s passes %d %d, overlay state against the model's:\n", m->key, h->have[0], h->have[1]);
            for (int i = 0; i < 0x800; i++) if (h->snap[0][i] != h->snap[1][i]) LOG("[hf]  %04X %08X -> %08X\n", i * 4, h->snap[0][i], h->snap[1][i]);
        }
    }
    if (g_log && e->pl < NPL) {      /* a body that would not be seen: where it is, how big, how solid */
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, am = 0, lm = 0; int bad = 0;
        for (uint32_t i = 0; i < L->nv; i++) { const float *a = out_v[i].a[0]; for (int j = 0; j < 3; j++) { if (!(fabsf(a[j]) < 1e6f)) bad = 1; if (a[j] < lo[j]) lo[j] = a[j]; if (a[j] > hi[j]) hi[j] = a[j]; } am += out_v[i].a[3][3]; lm += out_v[i].a[3][1]; }
        static uint32_t lastf; static int said; uint32_t f = gt_frame_no(); am /= (float)L->nv; lm /= (float)L->nv;
        int odd = bad || am < 0.9f || hi[1] - lo[1] < 2 || hi[1] - lo[1] > 20 || hi[0] - lo[0] > 20, gap = lastf && f > lastf + 1;
        if ((odd || gap || f % 200 == 0) && said++ < 2000) LOG("[hdmbody] f%u p%d %s%s alpha %.2f light %.2f box %.1f %.1f %.1f to %.1f %.1f %.1f, last drawn f%u\n", f, e->pl, odd ? "ODD " : "", gap ? "GAP " : "", am, lm, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], lastf);
        lastf = f;
    }
    LARGE_INTEGER ft1; QueryPerformanceCounter(&ft1);
    for (int pass = 0; pass < 2; pass++) {
        if (!h->have[pass]) continue;
        if (pass) for (uint32_t i = 0; i < L->nv; i++) { out_v[i].a[3][0] = out_v[i].a[3][1] = out_v[i].a[3][2] = 1; }   /* the overlay's own colour */
        if (pass) for (uint32_t i = 0; i < L->nv; i++) {   /* the effect's own picture (stage 1) goes where the game puts it, about once
                                                            * across a body part. Slot 10 held the normal of the light: that made speckle */
            const HVert *hv = &L->v[i]; float *q = out_v[i].a[10];
            q[0] = hv->p[0] + 0.5f * hv->p[1]; q[1] = hv->p[2] + 0.5f * hv->p[1]; q[2] = 0; q[3] = 1;
        }
        for (uint32_t k = 0; k < L->nsub; k++) {
            const HSub *s = &L->sub[k];
            g_hdm_vn = (const float (*)[3])out_n + s->v0;
            if (rigged) { rig.v0 = s->v0; rig.i0 = s->i0; rig.mean = L->mid[k]; rig.edge = L->mid[k][3] * rig_size; g_rig = &rig; }
            gpu_hdm_draw(h->snap[pass], m->tex[s->tex], pass ? NULL : m->nrm[s->tex], pass ? NULL : m->orm[s->tex], out_v + s->v0, s->nv, L->idx + s->i0, s->ni);
            g_hdm_vn = NULL; g_rig = NULL;
        }
    }
    {   /* time of the model per frame: skinning on the CPU, then its draws */
        static double acc[2]; static int n; LARGE_INTEGER ft2, fq; QueryPerformanceCounter(&ft2); QueryPerformanceFrequency(&fq);
        acc[0] += (double)(ft1.QuadPart - ft0.QuadPart) / (double)fq.QuadPart; acc[1] += (double)(ft2.QuadPart - ft1.QuadPart) / (double)fq.QuadPart;
        if (++n == 600) { LOG("[hdmodel] time per model and frame: skinning %.2f ms, draws %.2f ms (%u vertices)\n", acc[0] / n * 1000, acc[1] / n * 1000, L->nv); n = 0; acc[0] = acc[1] = 0; }
    }
    hp_reset(h);
}

#define HDITEMS_PUSHER
#include "hditems.h"

void hdm_pb_event(uint32_t get) {
    while (q_head != q_tail && q[q_head % QN].addr == get) {
        Event *e = &q[q_head++ % QN];
        stale_flips = 0;
        if (e->type == EV_BEGIN) { g_hdm_tag = 1; tag_pl = e->pl; tag_bone = e->bone; }
        else if (e->type == EV_END) {
            HP *h = &hp[e->pl];
            g_hdm_tag = 0;
            h->bias = e->bias;
            if (h->cnt[e->bone]) { memcpy(h->L[e->bone], e->L, 12); memcpy(h->A[e->bone], e->A, 12); memcpy(h->C[e->bone], e->C, 12); h->lit[e->bone] = 1; }
        }
        else if (e->type == EV_IBEGIN) { g_hdm_tag = e->it->kind == 6 ? 3 : 2; g_hdm_tone = e->it->tone; hp_reset(&hp[NPL]); it_nv = 0; }
        else if (e->type == EV_IEND) { g_hdm_tag = 0; item_pb_end(e); }
        else if (e->tag >> 24 == 'L') { HP *h = &hp[e->pl]; if (h->drawn) hp_reset(h); else flush(e); h->drawn = 0; }
        else { hp[e->pl].drawn = 0; flush(e); }
    }
    g_hdm_next = q_head != q_tail ? q[q_head % QN].addr : 0xFFFFFFFFu;
}

/* Once per shown frame. Events the pusher never reached (it should not happen) must not hold the queue or leave the
 * tag set: after three frames without progress everything is dropped and the game's own parts show. */
void hdm_pb_flip(void) {
    if (q_head == q_tail && !q_broken) { stale_flips = 0; return; }
    if (++stale_flips < 3 && !q_broken) return;
    LOG("[hdmodel] event queue reset (%u waiting%s)\n", q_tail - q_head, q_broken ? ", it was full" : "");
    q_head = q_tail = 0; q_broken = 0; stale_flips = 0; g_hdm_tag = 0; g_hdm_next = 0xFFFFFFFFu;
    for (int n = 0; n <= NPL; n++) hp_reset(&hp[n]);
}
