/* A third, very light version of a world item, for far away: made from the light one while the file is loaded. Part of hdmesh.c.
 * A level like the Sky realm's ship deck shows 500 items at once, most of them 50 pixels high, with 2000 vertices each.
 * Edges are collapsed onto one of their ends, the ones that change the shape least first (Garland / Heckbert quadrics). A corner only
 * moves along a triangle that has both ends in its own piece of the picture, so the picture stays in place at its seams. */
typedef struct { double a[10]; } Quad;
typedef struct { float cost; uint32_t a, b; } FarEdge;
static int far_cmp(const void *x, const void *y) { const FarEdge *a = x, *b = y; return a->cost < b->cost ? -1 : a->cost > b->cost ? 1 : a->a != b->a ? (a->a < b->a ? -1 : 1) : a->b < b->b ? -1 : a->b > b->b; }
static const HVert *far_v;
static int far_pcmp(const void *x, const void *y) { uint32_t a = *(const uint32_t *)x, b = *(const uint32_t *)y; int c = memcmp(far_v[a].p, far_v[b].p, 12); return c ? c : a < b ? -1 : a > b; }
static void far_plane(Quad *q, const float *n, double d, double w) {
    const double v[4] = {n[0], n[1], n[2], d}; int k = 0;
    for (int i = 0; i < 4; i++) for (int j = i; j < 4; j++) q->a[k++] += w * v[i] * v[j];
}
static double far_err(const Quad *a, const Quad *b, const float *p) {
    const double v[4] = {p[0], p[1], p[2], 1}; double e = 0; int k = 0;
    for (int i = 0; i < 4; i++) for (int j = i; j < 4; j++, k++) e += (a->a[k] + b->a[k]) * v[i] * v[j] * (i == j ? 1 : 2);
    return e < 0 ? 0 : e;
}
static float far_normal(const float *a, const float *b, const float *c, float *n) {   /* returns twice the area; n has that length */
    float u[3], w[3]; for (int k = 0; k < 3; k++) { u[k] = b[k] - a[k]; w[k] = c[k] - a[k]; }
    n[0] = u[1] * w[2] - u[2] * w[1]; n[1] = u[2] * w[0] - u[0] * w[2]; n[2] = u[0] * w[1] - u[1] * w[0];
    return sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}
/* keep: the share of the triangles wanted; slack: how far the surface may move, as a share of the model's size. 0 = nothing gained. */
static int make_far(const HLod *S, HLod *D, float keep, float slack) {
    uint32_t nt = S->ni / 3, nv = S->nv, live = nt, want = (uint32_t)((float)nt * keep);
    if (nt < 60) return 0;
    uint32_t *t = malloc(nt * 12), *ts = malloc(nt * 4), *ord = malloc(nv * 4), *pos = malloc(nv * 4), *map = malloc(nv * 4), *head = malloc((nv + 1) * 4), *list = malloc(nt * 12);
    uint8_t *lock = malloc(nv); Quad *Q = calloc(nv, sizeof *Q); FarEdge *E = malloc(nt * 6 * sizeof *E);
    int ok = t && ts && ord && pos && map && head && list && lock && Q && E;
    if (!ok) goto out;
    for (uint32_t k = 0, n = 0; k < S->nsub; k++) for (uint32_t i = 0; i < S->sub[k].ni; i += 3, n++) { ts[n] = k; for (int c = 0; c < 3; c++) t[n * 3 + c] = S->sub[k].v0 + S->idx[S->sub[k].i0 + i + c]; if (n >= nt) break; }
    float lo[3], hi[3], size = 0;
    for (uint32_t i = 0; i < nv; i++) { ord[i] = i; for (int c = 0; c < 3; c++) { float x = S->v[i].p[c]; if (!i || x < lo[c]) lo[c] = x; if (!i || x > hi[c]) hi[c] = x; } }
    for (int c = 0; c < 3; c++) if (hi[c] - lo[c] > size) size = hi[c] - lo[c];
    static SRWLOCK one = SRWLOCK_INIT; AcquireSRWLockExclusive(&one); far_v = S->v; qsort(ord, nv, 4, far_pcmp); ReleaseSRWLockExclusive(&one);
    for (uint32_t i = 0; i < nv; i++) pos[ord[i]] = i && !memcmp(S->v[ord[i]].p, S->v[ord[i - 1]].p, 12) ? pos[ord[i - 1]] : ord[i];     /* one vertex stands for all at its place */
#define FP(x) S->v[x].p
    for (uint32_t i = 0; i < nt; i++) {
        float n[3]; const uint32_t *q = t + i * 3; float l = far_normal(FP(q[0]), FP(q[1]), FP(q[2]), n); if (!(l > 1e-12f)) continue;
        for (int c = 0; c < 3; c++) n[c] /= l;
        double d = -(n[0] * FP(q[0])[0] + n[1] * FP(q[0])[1] + n[2] * FP(q[0])[2]);
        for (int c = 0; c < 3; c++) far_plane(&Q[pos[q[c]]], n, d, 1);
    }
    const double limit = (double)(slack * size) * (double)(slack * size);
    for (int pass = 0; pass < 40 && live > want; pass++) {
        uint32_t ne = 0, before = live;
        memset(head, 0, (nv + 1) * 4);
        for (uint32_t i = 0; i < live * 3; i++) head[pos[t[i]] + 1]++;
        for (uint32_t i = 0; i < nv; i++) head[i + 1] += head[i];
        for (uint32_t i = live * 3; i-- > 0;) list[--head[pos[t[i]] + 1]] = i / 3;     /* the triangles at p: list[head[p + 1]] up to the next one's */
        for (uint32_t i = 0; i < live; i++) for (int c = 0; c < 3; c++) {
            uint32_t a = pos[t[i * 3 + c]], b = pos[t[i * 3 + (c + 1) % 3]];
            double ea = far_err(&Q[a], &Q[b], FP(b)), eb = far_err(&Q[a], &Q[b], FP(a));
            if (ea <= limit) E[ne++] = (FarEdge){(float)ea, a, b};
            if (eb <= limit) E[ne++] = (FarEdge){(float)eb, b, a};
        }
        qsort(E, ne, sizeof *E, far_cmp);
        memset(lock, 0, nv); for (uint32_t i = 0; i < nv; i++) map[i] = i;
        uint32_t gone = 0;
        for (uint32_t x = 0; x < ne && live - gone > want; x++) {
            uint32_t a = E[x].a, b = E[x].b; if (lock[a] || lock[b]) continue;
            uint32_t l0 = head[a + 1], l1 = a + 1 < nv ? head[a + 2] : live * 3, wn = 0, from[24], to[24]; int bad = 0, dies = 0;
            for (uint32_t i = l0; i < l1 && !bad; i++) {                                 /* where each corner at a goes: along a triangle that has both */
                const uint32_t *q = t + list[i] * 3; uint32_t w = 0, y = ~0u;
                for (int c = 0; c < 3; c++) { if (pos[q[c]] == a) w = q[c]; else if (pos[q[c]] == b) y = q[c]; }
                uint32_t k = 0; while (k < wn && from[k] != w) k++;
                if (k == wn) { if (wn == 24) { bad = 1; break; } from[wn] = w; to[wn++] = ~0u; }
                if (y != ~0u) { to[k] = y; dies++; continue; }
                float n0[3], n1[3], m[3][3];
                for (int c = 0; c < 3; c++) memcpy(m[c], FP(q[c]), 12);
                float s0 = far_normal(m[0], m[1], m[2], n0);
                for (int c = 0; c < 3; c++) if (pos[q[c]] == a) memcpy(m[c], FP(b), 12);
                float s1 = far_normal(m[0], m[1], m[2], n1);
                if (n0[0] * n1[0] + n0[1] * n1[1] + n0[2] * n1[2] < 0.3f * s0 * s1) bad = 1;      /* it would turn over */
            }
            for (uint32_t k = 0; k < wn; k++) if (to[k] == ~0u) {       /* split only for its normal: it goes where the other one of the same picture place goes */
                const float *u = S->v[from[k]].uv;
                for (uint32_t m = 0; m < wn && to[k] == ~0u; m++) { const float *o = S->v[from[m]].uv; if (to[m] != ~0u && fabsf(u[0] - o[0]) + fabsf(u[1] - o[1]) < 2e-3f) to[k] = to[m]; }
                if (to[k] == ~0u) bad = 1;
            }
            if (bad) continue;
            for (uint32_t k = 0; k < wn; k++) map[from[k]] = to[k];
            for (int k = 0; k < 10; k++) Q[b].a[k] += Q[a].a[k];
            for (uint32_t i = l0; i < l1; i++) for (int c = 0; c < 3; c++) lock[pos[t[list[i] * 3 + c]]] = 1;
            lock[a] = lock[b] = 1; gone += (uint32_t)dies;
        }
        uint32_t n = 0;
        for (uint32_t i = 0; i < live; i++) {
            uint32_t q[3] = {map[t[i * 3]], map[t[i * 3 + 1]], map[t[i * 3 + 2]]};
            if (pos[q[0]] == pos[q[1]] || pos[q[1]] == pos[q[2]] || pos[q[0]] == pos[q[2]]) continue;
            memcpy(t + n * 3, q, 12); ts[n++] = ts[i];
        }
        live = n; if (live == before) break;
    }
    ok = live >= 12 && live * 4 < nt * 3;      /* worth it from a quarter less on */
    if (!ok) goto out;
    D->v = malloc(nv * sizeof *D->v); D->idx = malloc(live * 12); D->nv = D->ni = D->nsub = 0;
    if (!D->v || !D->idx) { ok = 0; free(D->v); free(D->idx); goto out; }
    for (uint32_t k = 0; k < S->nsub; k++) {
        HSub s = {D->nv, 0, D->ni, 0, S->sub[k].tex};
        memset(map, 0xFF, nv * 4);
        for (uint32_t i = 0; i < live; i++) if (ts[i] == k) for (int c = 0; c < 3; c++) {
            uint32_t w = t[i * 3 + c];
            if (map[w] == ~0u) { map[w] = s.nv++; D->v[D->nv++] = S->v[w]; }
            D->idx[D->ni++] = map[w]; s.ni++;
        }
        if (s.ni) D->sub[D->nsub++] = s;
    }
    make_tangents(D);
out:
    free(t); free(ts); free(ord); free(pos); free(map); free(head); free(list); free(lock); free(Q); free(E);
    return ok;
}
#undef FP
