/* Motion vectors of the 3D scene.
 *
 * The game sends every vertex already in view space, skinned and culled, as thousands of small strips. Each strip is
 * kept for one frame. The next frame looks it up again (texture, size, texture coordinates; of several equal ones the one
 * nearest to where the camera move puts it), so each vertex knows where it was, characters included. Strips with no
 * partner (new on screen) get the camera's own move. Then all of them are drawn once more, without multisampling, into a
 * motion vector and a depth texture. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "mvec.h"
#include "rig.h"

#define MAX_V (1u << 18)
#define MAX_I (1u << 20)
#define MAX_D (1u << 15)
#define HASH (1u << 15)
typedef struct { uint64_t key; uint32_t v0, nv, i0, ni; float mean[3]; int next, used, zwrite; ID3D11ShaderResourceView *cut;
    int rig; float m[3][4], pm[3][4]; } Rec;      /* rig: an item of rig.h, its matrix here and in the last frame (1 its partner's, 2 the camera move only) */
typedef struct { float h[4], p[3], uv[2]; } Vtx;           /* position (x * w, y * w, z, w) in guest pixels, last frame's (x * w, y * w, w) */
typedef struct {
    Rec *r; float (*q)[3]; float (*h)[4]; float (*uv)[2]; float (*pq)[4]; uint32_t *idx;
    uint32_t n, nv, ni, dropped; int *head;
    float R[9], eye[3], M[16], ox, oy; uint32_t best; int valid;
    float A[9], b[3]; int hist;            /* mv_interp: this view -> the last frame's */
} Frame;
static Frame F[2]; static int cur, idle;
static int light;                      /* only the places in view space (our in-between frames): no vectors are drawn, mv_draw has nothing */
static ID3D11VertexShader *vs; static ID3D11PixelShader *ps, *ps_cut; static ID3D11InputLayout *il;
static ID3D11Buffer *vb, *ib, *cb; static ID3D11SamplerState *smp;
static ID3D11DepthStencilState *ds_on, *ds_off; static ID3D11RasterizerState *rs;
static int failed;

static int frame_init(Frame *f) {
    if (f->r) return 1;
    f->r = malloc(MAX_D * sizeof *f->r); f->q = malloc(MAX_V * sizeof *f->q); f->h = malloc(MAX_V * sizeof *f->h);
    f->uv = malloc(MAX_V * sizeof *f->uv); f->idx = malloc(MAX_I * 4); f->head = malloc(HASH * sizeof *f->head); f->pq = malloc(MAX_V * sizeof *f->pq);
    if (!f->r || !f->q || !f->h || !f->uv || !f->idx || !f->head || !f->pq) { failed = 1; return 0; }
    memset(f->head, 0xFF, HASH * sizeof *f->head);
    return 1;
}
static void frame_clear(Frame *f) {
    for (uint32_t i = 0; i < f->n; i++) if (f->r[i].cut) ID3D11ShaderResourceView_Release(f->r[i].cut);
    if (f->head && f->n) memset(f->head, 0xFF, HASH * sizeof *f->head);
    f->n = f->nv = f->ni = f->dropped = f->best = 0; f->valid = 0; f->hist = 0;
}

static uint64_t mix(uint64_t h, uint32_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }

int mv_add(const MvDraw *d) {
    Frame *f = &F[cur];
    if (failed || !frame_init(f)) return -1;
    /* for our in-between frames an item is its matrix; of its vertices only the first is kept, for the search */
    const int few = g_rig_job && light; const uint32_t keep = few ? 1 : d->nv, keep_i = few ? 0 : d->ni;
    if (f->n == MAX_D || f->nv + keep > MAX_V || f->ni + keep_i > MAX_I || !d->nv) { f->dropped++; return -1; }
    Rec *r = &f->r[f->n];
    const float *M = d->M;
    const float x0 = M[0] + d->ox * M[12], x1 = M[1] + d->ox * M[13], x2 = M[2] + d->ox * M[14], x3 = M[3] + d->ox * M[15];
    const float y0 = M[4] + d->oy * M[12], y1 = M[5] + d->oy * M[13], y2 = M[6] + d->oy * M[14], y3 = M[7] + d->oy * M[15];
    float m[3] = {0, 0, 0};
    uint64_t key = mix(mix(mix(0x1234567, d->tex), d->nv), d->ni * 2 + (d->zwrite != 0));
    uint32_t step = d->nv > 16 ? d->nv / 16 : 1;
    RigMv *rig = g_rig_job ? &g_rig_job->mv : NULL;      /* an item whose vertices are made later (rig.h): only what the search needs */
    if (rig) {
        const HVert *hv = g_rig->v + g_rig->v0; const float *c = g_rig->mean;
        for (uint32_t i = 0; i < d->nv; i += step) { uint32_t a, b; memcpy(&a, &hv[i].uv[0], 4); memcpy(&b, &hv[i].uv[1], 4); key = mix(mix(key, a), b); }
        for (int k = 0; k < 3; k++) { const float *t = g_rig->m[k]; m[k] = (t[0] * c[0] + t[1] * c[1] + t[2] * c[2] + t[3]) * (float)d->nv; }
        if (few) { rig = NULL; memcpy(f->q[f->nv], d->pos, 12); }
        else {
        rig->on = 1; rig->q = f->q + f->nv; rig->h = light ? NULL : f->h + f->nv; rig->uv = f->uv + f->nv; rig->idx = f->idx + f->ni; memcpy(rig->T, d->T, sizeof rig->T);
        const float mm[4][4] = { { x0, x1, x2, x3 }, { y0, y1, y2, y3 }, { M[8], M[9], M[10], M[11] }, { M[12], M[13], M[14], M[15] } }; memcpy(rig->m, mm, sizeof mm);
        }
    } else for (uint32_t i = 0; i < d->nv; i++) {
        const float *q = (const float *)((const char *)d->pos + (size_t)i * d->stride), *t = (const float *)((const char *)d->uv + (size_t)i * d->stride);
        float *h = f->h[f->nv + i], *o = f->q[f->nv + i], *u = f->uv[f->nv + i];
        for (int k = 0; k < 3; k++) { o[k] = q[k]; m[k] += q[k]; }
        if (i % step == 0) { uint32_t a, b; memcpy(&a, &t[0], 4); memcpy(&b, &t[1], 4); key = mix(mix(key, a), b); }
        if (light) continue;
        h[0] = x0 * q[0] + x1 * q[1] + x2 * q[2] + x3;
        h[1] = y0 * q[0] + y1 * q[1] + y2 * q[2] + y3;
        h[2] = M[8] * q[0] + M[9] * q[1] + M[10] * q[2] + M[11];
        h[3] = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15];
        u[0] = d->T[0] * t[0] + d->T[1] * t[1] + d->T[2] * t[2] + d->T[3] * t[3];
        u[1] = d->T[4] * t[0] + d->T[5] * t[1] + d->T[6] * t[2] + d->T[7] * t[3];
    }
    for (int k = 0; k < 3; k++) r->mean[k] = m[k] / d->nv;
    r->rig = g_rig_job != NULL; if (r->rig) memcpy(r->m, g_rig->m, sizeof r->m);
    if (!light && !rig) memcpy(f->idx + f->ni, d->idx, (size_t)d->ni * 4);
    r->key = key; r->v0 = f->nv; r->nv = keep; r->i0 = f->ni; r->ni = keep_i; r->used = 0; r->zwrite = d->zwrite;
    r->cut = light ? NULL : d->cut;
    if (r->cut) ID3D11ShaderResourceView_AddRef(r->cut);
    uint32_t b = (uint32_t)(key & (HASH - 1));
    r->next = f->head[b]; f->head[b] = (int)f->n;
    if (d->zwrite && d->nv > f->best) { f->best = d->nv; memcpy(f->M, M, sizeof f->M); f->ox = d->ox; f->oy = d->oy; }
    f->n++; f->nv += keep; f->ni += keep_i;
    return (int)r->v0;
}

/* rig_part: the vertices of one item, in the place mv_add took for them */
void mv_rig(const RigMv *r, const RigV *v, uint32_t nv, const uint32_t *idx, uint32_t ni) {
    for (uint32_t i = 0; i < nv; i++) {
        const float *q = v[i].p, *t = v[i].uv;
        for (int k = 0; k < 3; k++) r->q[i][k] = q[k];
        if (!r->h) continue;
        for (int k = 0; k < 4; k++) r->h[i][k] = r->m[k][0] * q[0] + r->m[k][1] * q[1] + r->m[k][2] * q[2] + r->m[k][3];
        for (int k = 0; k < 2; k++) r->uv[i][k] = r->T[k * 4] * t[0] + r->T[k * 4 + 1] * t[1] + r->T[k * 4 + 2] * t[2] + r->T[k * 4 + 3] * t[3];
    }
    if (r->h) memcpy(r->idx, idx, (size_t)ni * 4);
}

int mv_last(void) { return (int)F[cur].n - 1; }
/* After mv_match: the item's matrix in the last frame. rec: mv_last after its mv_add. */
int mv_rig_prev(int rec, float m[3][4]) {
    const Frame *f = &F[cur];
    if (!f->hist || rec < 0 || (uint32_t)rec >= f->n || !f->r[rec].rig) return 0;
    memcpy(m, f->r[rec].pm, 48); return 1;
}

static const char *vs_src =
    "cbuffer C : register(b0) { float4 map; float4 sz; };\n"           /* map: x, y, w, h of the surface in the window; sz: window, k, depth scale */
    "struct VO { float4 pos:SV_Position; float3 prev:TEXCOORD0; float2 uv:TEXCOORD1; };\n"
    "float2 win(float2 h, float w) { return float2(map.x * w + map.z * ((2 * h.x / 640 - w) / sz.z + w) * 0.5, map.y * w + map.w * h.y / 480); }\n"
    "VO main(float4 h:A0, float3 p:A1, float2 uv:A2) { VO o; float2 c = win(h.xy, h.w);\n"
    "  o.pos = float4(2 * c.x / sz.x - h.w, h.w - 2 * c.y / sz.y, h.z * sz.w, h.w);\n"
    "  o.prev = float3(win(p.xy, p.z), p.z); o.uv = uv; return o; }\n";
static const char *ps_src =
    "struct VO { float4 pos:SV_Position; float3 prev:TEXCOORD0; float2 uv:TEXCOORD1; };\n"
    "Texture2D tx : register(t0); SamplerState sm : register(s0);\n"
    "struct O { float2 mv:SV_Target0; float z:SV_Target1; };\n"
    "O main(VO i) {\n"
    "#ifdef CUT\n"
    "  clip(tx.Sample(sm, i.uv).a - 0.5);\n"
    "#endif\n"
    "  O o; o.mv = i.prev.z > 0.01 ? i.prev.xy / i.prev.z - i.pos.xy : 0; o.z = i.pos.z; return o; }\n";

static int init(ID3D11Device *dev, ID3DBlob *(*compile)(const char *, const char *)) {
    if (failed) return 0;
    if (vs) return 1;
    failed = 1;
    char cut[2048];
    snprintf(cut, sizeof cut, "#define CUT 1\n%s", ps_src);
    ID3DBlob *b = compile(vs_src, "vs_5_0"), *p = compile(ps_src, "ps_5_0"), *c = compile(cut, "ps_5_0");
    if (!b || !p || !c) return 0;
    static const D3D11_INPUT_ELEMENT_DESC el[3] = {
        {"A", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"A", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"A", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    ID3D11Device_CreateInputLayout(dev, el, 3, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &il);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), NULL, &ps);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &ps_cut);
    D3D11_BUFFER_DESC bd = {MAX_V * sizeof(Vtx), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &vb);
    bd.ByteWidth = MAX_I * 4; bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &ib);
    D3D11_BUFFER_DESC cd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Device_CreateBuffer(dev, &cd, NULL, &cb);
    D3D11_DEPTH_STENCIL_DESC dd = {0};
    dd.DepthEnable = TRUE; dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ID3D11Device_CreateDepthStencilState(dev, &dd, &ds_on);
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ID3D11Device_CreateDepthStencilState(dev, &dd, &ds_off);
    D3D11_RASTERIZER_DESC rd = {0};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(dev, &rd, &rs);
    D3D11_SAMPLER_DESC sd = {0};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ID3D11Device_CreateSamplerState(dev, &sd, &smp);
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs);
    ID3D10Blob_Release(b); ID3D10Blob_Release(p); ID3D10Blob_Release(c);
    if (!vs || !ps || !ps_cut || !il || !vb || !ib || !cb) { LOG("[mv] setup failed: no motion vectors\n"); return 0; }
    failed = 0;
    return 1;
}

static uint32_t group_end[2], cuts;      /* of the index buffer mv_match filled */
int mv_match(ID3D11Device *dev, ID3D11DeviceContext *ctx, const MvView *v, ID3DBlob *(*compile)(const char *, const char *), MvStats *st) {
    Frame *f = &F[cur], *o = &F[cur ^ 1];
    memset(st, 0, sizeof *st);
    if (!f->n || !init(dev, compile)) return 0;
    memcpy(f->R, v->R, sizeof f->R); memcpy(f->eye, v->eye, sizeof f->eye);
    f->valid = 1;
    /* this view -> last frame's view: A q + b */
    float A[9], b[3], dv[3];
    int hist = o->valid;
    if (hist) {
        float tr = 0, mv2 = 0;
        for (int i = 0; i < 3; i++) { dv[i] = f->eye[i] - o->eye[i]; mv2 += dv[i] * dv[i]; }
        for (int i = 0; i < 3; i++) {
            b[i] = o->R[i * 3] * dv[0] + o->R[i * 3 + 1] * dv[1] + o->R[i * 3 + 2] * dv[2];
            for (int j = 0; j < 3; j++) A[i * 3 + j] = o->R[i * 3] * f->R[j * 3] + o->R[i * 3 + 1] * f->R[j * 3 + 1] + o->R[i * 3 + 2] * f->R[j * 3 + 2];
            tr += A[i * 4];
        }
        float c = (tr - 1) / 2;
        st->cam_move = sqrtf(mv2); st->cam_turn = acosf(c > 1 ? 1 : c < -1 ? -1 : c) * 57.29578f;
        if (!(st->cam_move < 12) || !(st->cam_turn < 15)) hist = 0;       /* a cut */
    }
    f->hist = hist;
    if (hist) { memcpy(f->A, A, sizeof A); memcpy(f->b, b, sizeof b); }
    D3D11_MAPPED_SUBRESOURCE m = {0};
    if (!light && FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
    Vtx *out = m.pData;
    const float *M = f->M;
    const float px[4] = { M[0] + f->ox * M[12], M[1] + f->ox * M[13], M[2] + f->ox * M[14], M[3] + f->ox * M[15] };
    const float py[4] = { M[4] + f->oy * M[12], M[5] + f->oy * M[13], M[6] + f->oy * M[14], M[7] + f->oy * M[15] };
    /* A character's two legs, or two equal enemies, are equal strips close together: the nearest one can be the wrong one in the
     * middle of a step. The game draws in the same order every frame, so the strip after the last match is tried first. */
    uint32_t follow = 0; static int seq = -1;
    if (seq < 0) { const char *e = getenv("GT_MVSEQ"); seq = !(e && *e == '0'); }
    static int chk = -1; if (chk < 0) chk = getenv("GT_MVCHK") != NULL;
    for (uint32_t i = 0; i < f->n; i++) {
        Rec *r = &f->r[i], *best = NULL;
        if (hist) {
            float e[3], e0[3], bd = 16;                                   /* at most 4 units from where the camera move puts it */
            const float *v0 = f->q[r->v0];
            for (int k = 0; k < 3; k++) e[k] = A[k * 3] * r->mean[0] + A[k * 3 + 1] * r->mean[1] + A[k * 3 + 2] * r->mean[2] + b[k];
            for (int k = 0; k < 3; k++) e0[k] = A[k * 3] * v0[0] + A[k * 3 + 1] * v0[1] + A[k * 3 + 2] * v0[2] + b[k];
            /* The distance of the middles, or of the first vertices if that is more: two equal quads crossed in an X (the
             * Dungeon gate's bars and their gold tips, A6) share their middle, so each found the other one; half way between
             * two crossed quads is a sliver, and the bars vanished from every in-between frame (user: "the gates seem to be
             * flickering"; GT_IPLOG=2 showed them moving 8.3 units with the camera standing still). */
            #define MV_DIST(q) ({ const float *w0 = o->q[(q)->v0]; \
                float dx = (q)->mean[0] - e[0], dy = (q)->mean[1] - e[1], dz = (q)->mean[2] - e[2], dm = dx * dx + dy * dy + dz * dz; \
                float ax = w0[0] - e0[0], ay = w0[1] - e0[1], az = w0[2] - e0[2], d0 = ax * ax + ay * ay + az * az; dm > d0 ? dm : d0; })
            /* Most strips stand still in the world and come in the same order: the next one at its place needs no search
             * (GT_MVCHK=1 searches too and counts where another strip was nearer by more than a hundredth of a unit). */
            int quick = 0;
            if (seq && follow && follow < o->n) {
                Rec *q = &o->r[follow];
                if (q->key == r->key && !q->used && q->nv == r->nv) { float d = MV_DIST(q); if (d < 1e-4f) { best = q; bd = d; quick = 1; } }
            }
            if (chk) {
                static uint32_t nq, nd, nc; Rec *b2 = NULL; float d2 = 16;
                for (int j = o->head[r->key & (HASH - 1)]; j >= 0; j = o->r[j].next) {
                    Rec *q = &o->r[j];
                    if (q->key != r->key || q->used || q->nv != r->nv) continue;
                    float d = MV_DIST(q); if (d < d2) { d2 = d; b2 = q; }
                }
                if (quick) { nq++; if (b2 != best) { float w = 0; for (uint32_t k = 0; k < r->nv; k++) for (int c = 0; c < 3; c++) { float g = fabsf(o->q[best->v0 + k][c] - o->q[b2->v0 + k][c]); if (g > w) w = g; } nd++; if (w > 0.02f) nc++; } }
                if (i == f->n - 1 && ++chk % 300 == 0) LOG("[mvchk] %u found at once, %u of them another strip than the search, %u with a vertex over 0.02 units away\n", nq, nd, nc);
            }
            if (!quick) for (int j = o->head[r->key & (HASH - 1)]; j >= 0; j = o->r[j].next) {
                Rec *q = &o->r[j];
                if (q->key != r->key || q->used || q->nv != r->nv) continue;
                float d = MV_DIST(q);
                if (d < bd) { bd = d; best = q; }
            }
            if (best && bd >= 1e-4f && seq && follow && follow < o->n && &o->r[follow] != best) {
                Rec *q = &o->r[follow];
                float d = MV_DIST(q);
                if (q->key == r->key && !q->used && q->nv == r->nv && d < 16) { best = q; bd = d; st->reorder++; }
            }
            {   /* A far partner is trusted only when it is the next strip in draw order. Measured in a crowd of equal enemies (the
                 * Armory's knights, GT_MVHIST=1): real moves fall off steadily up to about 1.5 units a frame, then a second group
                 * sits at 3 to 4 units, the same part of the NEIGHBOUR enemy. Those gave single limbs and pike pieces a wild
                 * motion vector, and frame generation drew them beside the body (GitHub issue 9). GT_MVFAR = the distance in
                 * units (default 1, 0 = no check). */
                static float far2 = -1;
                if (far2 < 0) { const char *e = getenv("GT_MVFAR"); float d = e ? (float)atof(e) : 1.0f; far2 = d > 0 ? d * d : 1e9f; }
                if (best && bd > far2 && !(follow < o->n && best == &o->r[follow])) best = NULL;
            }
            follow = best ? (uint32_t)(best - o->r) + 1 : follow + 1;
            if (r->rig) {
                if (best && best->rig) { memcpy(r->pm, best->m, sizeof r->pm); r->rig = 1; }
                else { r->rig = 2; for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++) r->pm[k][c] = A[k * 3] * r->m[0][c] + A[k * 3 + 1] * r->m[1][c] + A[k * 3 + 2] * r->m[2][c] + (c == 3 ? b[k] : 0); }
            }
            if (best) { best->used = 1; st->matched++; if (bd < 1e-4f) st->agree++; }
            {   /* GT_MVHIST=1: how far the partners of moving strips are from where the camera move puts them (world units), every 600 frames */
                static int on = -1; static uint32_t hb[9], calls; static const float lim[8] = {0.05f, 0.1f, 0.25f, 0.5f, 1, 1.5f, 2, 3};
                if (on < 0) { const char *e = getenv("GT_MVHIST"); on = e && *e == '1'; }
                if (on && best && bd >= 1e-4f) { float d = sqrtf(bd); int k = 0; while (k < 8 && d > lim[k]) k++; hb[k]++; }
                if (on && i == f->n - 1 && ++calls % 600 == 0) {
                    fprintf(stderr, "[mvhist] moving partners by distance: <0.05 %u, <0.1 %u, <0.25 %u, <0.5 %u, <1 %u, <1.5 %u, <2 %u, <3 %u, <4 %u\n", hb[0], hb[1], hb[2], hb[3], hb[4], hb[5], hb[6], hb[7], hb[8]);
                    memset(hb, 0, sizeof hb);
                }
            }
        }
        if (light) {   /* the places only */
            if (best) for (uint32_t k = 0; k < r->nv; k++) { float *pq = f->pq[r->v0 + k]; memcpy(pq, o->q[best->v0 + k], 12); pq[3] = 1; }
            else for (uint32_t k = r->v0; k < r->v0 + r->nv; k++) {
                const float *q = f->q[k]; float *pq = f->pq[k];
                pq[3] = hist ? 2 : 0;
                if (hist) for (int c = 0; c < 3; c++) pq[c] = A[c * 3] * q[0] + A[c * 3 + 1] * q[1] + A[c * 3 + 2] * q[2] + b[c];
            }
            continue;
        }
        for (uint32_t k = r->v0; k < r->v0 + r->nv; k++) {
            Vtx t;
            memcpy(t.h, f->h[k], 16); memcpy(t.uv, f->uv[k], 8);
            float *pq = f->pq[k];                 /* where it was, in the last frame's view: its partner, or the camera move */
            pq[3] = 0;
            if (best) { memcpy(pq, o->q[best->v0 + k - r->v0], 12); pq[3] = 1; }
            else if (hist) { const float *q = f->q[k]; for (int c = 0; c < 3; c++) pq[c] = A[c * 3] * q[0] + A[c * 3 + 1] * q[1] + A[c * 3 + 2] * q[2] + b[c]; pq[3] = 2; }
            if (best) { const float *h = o->h[best->v0 + k - r->v0]; t.p[0] = h[0]; t.p[1] = h[1]; t.p[2] = h[3]; }
            else if (hist) {
                const float *q = f->q[k]; float e[3];
                for (int c = 0; c < 3; c++) e[c] = A[c * 3] * q[0] + A[c * 3 + 1] * q[1] + A[c * 3 + 2] * q[2] + b[c];
                t.p[0] = px[0] * e[0] + px[1] * e[1] + px[2] * e[2] + px[3];
                t.p[1] = py[0] * e[0] + py[1] * e[1] + py[2] * e[2] + py[3];
                t.p[2] = M[12] * e[0] + M[13] * e[1] + M[14] * e[2] + M[15];
            } else { t.p[0] = t.h[0]; t.p[1] = t.h[1]; t.p[2] = t.h[3]; }
            out[k] = t;
        }
    }
    if (light) { st->ok = 1; st->reset = !hist; st->draws = f->n; st->verts = f->nv; return 1; }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vb, 0);
    /* groups: sky, solid, then each see-through draw on its own */
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
    uint32_t *d = m.pData, n = 0;
    cuts = 0;
    for (int g = 0; g < 3; g++) {
        for (uint32_t i = 0; i < f->n; i++) {
            const Rec *r = &f->r[i];
            if ((r->cut ? 2 : r->zwrite ? 1 : 0) != g) continue;
            for (uint32_t k = 0; k < r->ni; k++) d[n + k] = f->idx[r->i0 + k] + r->v0;
            n += r->ni; cuts += g == 2;
        }
        if (g < 2) group_end[g] = n;
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ib, 0);
    st->ok = 1; st->reset = !hist; st->draws = f->n; st->verts = f->nv;
    return 1;
}

int mv_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx, const MvView *v, ID3D11RenderTargetView *mv, ID3D11RenderTargetView *z, MvStats *st) {
    const Frame *f = &F[cur];
    const float *M = f->M;
    const uint32_t *end = group_end;
    if (!st->ok || failed || light) return 0;
    static struct { ID3D11Texture2D *t; ID3D11DepthStencilView *v; int w, h; } zs[2]; static int last;   /* two views at most */
    int k = zs[last].w == v->W && zs[last].h == v->H ? last : last ^ 1;
    last = k;
    if (zs[k].w != v->W || zs[k].h != v->H) {
        if (zs[k].v) ID3D11DepthStencilView_Release(zs[k].v);
        if (zs[k].t) ID3D11Texture2D_Release(zs[k].t);
        memset(&zs[k], 0, sizeof zs[k]);
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = v->W; td.Height = v->H; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_D32_FLOAT; td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &zs[k].t)) ||
            FAILED(ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)zs[k].t, NULL, &zs[k].v))) { failed = 1; return 0; }
        zs[k].w = v->W; zs[k].h = v->H;
    }
    ID3D11DepthStencilView *zdsv = zs[k].v;
    const float c[8] = { v->x, v->y, v->w, v->h, (float)v->W, (float)v->H, v->k, v->zs };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, c, 0, 0);
    const float zero[4] = {0}, one[4] = {1, 1, 1, 1};
    ID3D11RenderTargetView *rt[2] = { mv, z };
    ID3D11DeviceContext_ClearRenderTargetView(ctx, mv, zero);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, z, one);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, zdsv, D3D11_CLEAR_DEPTH, 1, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 2, rt, zdsv);
    D3D11_VIEWPORT vp = {0, 0, (float)v->W, (float)v->H, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, rs);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    UINT stride = sizeof(Vtx), off = 0;
    ID3D11DeviceContext_IASetInputLayout(ctx, il);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
    ID3D11DeviceContext_IASetIndexBuffer(ctx, ib, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
    if (end[0]) ID3D11DeviceContext_DrawIndexed(ctx, end[0], 0, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_on, 0);
    if (end[1] > end[0]) ID3D11DeviceContext_DrawIndexed(ctx, end[1] - end[0], end[0], 0);
    if (cuts) {
        ID3D11DeviceContext_PSSetShader(ctx, ps_cut, NULL, 0);
        uint32_t at = end[1], run = 0; ID3D11ShaderResourceView *t = NULL;
        for (uint32_t i = 0; i < f->n; i++) {
            const Rec *r = &f->r[i];
            if (!r->cut) continue;
            if (r->cut != t) {
                if (run) ID3D11DeviceContext_DrawIndexed(ctx, run, at, 0);
                at += run; run = 0; t = r->cut;
                ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &t);
            }
            run += r->ni;
        }
        if (run) ID3D11DeviceContext_DrawIndexed(ctx, run, at, 0);
    }
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    /* depth = (A * distance - B) / (s * distance), with the distance along the view axis */
    float za = -M[10] * v->zs, zb = -M[11] * v->zs, s = -M[14];
    st->znear = za != 0 ? zb / za : 0; st->zfar = za != s ? zb / (za - s) : 0;
    st->fov = M[5] != 0 ? 2 * atanf(fabsf(240 * s / M[5]) * v->H / v->h) : 1;
    return 1;
}

int mv_interp(float A[9], float b[3], const float (**pq)[4]) {
    const Frame *f = &F[cur];
    if (failed || !f->valid || !f->hist) return 0;
    memcpy(A, f->A, sizeof f->A); memcpy(b, f->b, sizeof f->b);
    *pq = (const float (*)[4])f->pq;
    return 1;
}

void mv_light(int on) {   /* between two frames */
    if (on == light) return;
    light = on; frame_clear(&F[0]); frame_clear(&F[1]);      /* what the other kind did not keep must not be read */
}

void mv_skip(void) {
    Frame *o = &F[cur ^ 1];
    for (uint32_t i = 0; i < o->n; i++) o->r[i].used = 0;
    frame_clear(&F[cur]);
}

void mv_flip(void) {
    if (!F[cur].valid) {        /* a frame without a scene: after a few of them last frame's places mean nothing */
        frame_clear(&F[cur]);
        if (++idle >= 2) frame_clear(&F[cur ^ 1]);
        return;
    }
    idle = 0;
    cur ^= 1;
    frame_clear(&F[cur]);
}
