/* Rollback for netplay, step 1 (GT_RB=1, needs GT_DET=1): keep the state of past frames, go back to one, play on from it.
 *
 * What a state is: guest RAM, the kernel area and the GPU registers (pages); the guest threads (their fiber stacks, saved registers
 * and X86Context); the runtime modules the guest can feel (kernel, sched, memory, nv2a, dsound, hle, fs). tools/build.py moves
 * the static variables of those modules into .data$rb / .bss$rb, between the marks of rb_a.c and rb_z.c, so all of them are copied at
 * once and none can be forgotten. Heap memory those modules point to is handled where it is made (RB_NOFREE, rb_file_*).
 *
 * When: between scheduler rounds, after the round in which a frame ended. No guest thread runs then, and gt_frame_end gives up
 * its slice in this mode, so the next frame begins in the next round.
 *
 * Pages: g_shadow holds RAM as it was at the last save. A save compares RAM with it and keeps the OLD contents of each page that
 * changed (undo). Going back: undo what changed since the last save, then the undo lists of the saves after the wanted one.
 *
 * GT_RBTEST=<start>,<depth>,<every>,<mode>: from frame <start>, every <every> frames, play <depth> frames, go back, play them
 *   again and compare every hash. mode 0: same input. mode 1: the first time with wrong buttons (a missed prediction); then compare
 *   the GT_DETHASH lines with those of a run without GT_RBTEST. Lines of frames that were taken back are not logged.
 * GT_RBVERIFY=1: compare all of RAM with a full copy after each return. GT_RBTHREADS=<n>: threads that look for changed pages. */
#include "rb.h"
uint64_t g_rb_t[6];
int g_rb, g_rb_wrong, g_rb_taken_back, g_rb_fast, g_rb_skip; uint32_t rb_saves;
#ifndef _WIN32   /* Windows only so far: fibers are saved in sched.c, and only tools/build.py groups the variables */
void rb_init(void) {}
void rb_stack(uint32_t va, uint32_t size) { (void)va; (void)size; }
int rb_can(void) { return 0; }
void rb_need_confirmed(void) {}
void rb_frame_over(void) {}
void rb_round(void) {}
void rb_hw_touch(uint32_t off) { (void)off; }
void rb_put(RbBuf *b, const void *p, size_t n) { (void)b; (void)p; (void)n; }
void rb_get(RbBuf *b, void *p, size_t n) { (void)b; (void)p; (void)n; }
void rb_close_later(void *file) { rb_close_file(file); }
void rb_var(void *p, size_t n) { (void)p; (void)n; }
#else
#include <windows.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

static uint64_t c_run, c_mark; static uint32_t missed;
static int t_skip;
extern uint32_t g_det_frame;
void nv2a_rb_check(void);   /* nv2a.c */
extern char rb_mark_da[], rb_mark_dz[], rb_mark_ba[], rb_mark_bz[];
void rb_sched_save(RbBuf *b); void rb_sched_load(RbBuf *b);   /* sched.c */

#define PG 4096u
#define RAM_PG (RAM_SIZE / PG)
#define KA_PG (KAREA_SIZE / PG)
#define HW_PG (0x01000000u / PG)              /* the NV2A registers, FD000000 */
#define ALL_PG (RAM_PG + KA_PG + HW_PG)
#define KEEP 16
typedef struct { uint32_t frame; int valid; uint32_t n, cap, *page; uint8_t *old; RbBuf host; } State;
static State st[KEEP];
static uint8_t *g_shadow, *g_verify;
static uint32_t g_last;                       /* frame of the newest save */
static uint8_t g_hw_used[HW_PG];              /* registers: only pages that were ever written */

static uint8_t *page_at(uint32_t p) {
    if (p < RAM_PG) return g_mem + p * PG;
    p -= RAM_PG; if (p < KA_PG) return g_mem + KAREA_BASE + p * PG;
    return g_mem + HW_BASE + (p - KA_PG) * PG;
}
void rb_hw_touch(uint32_t off) { if (off < 0x01000000u) g_hw_used[off / PG] = 1; }

static double ms_now(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1000.0 / f.QuadPart; }

/* ---- which pages changed ---- */
static uint8_t g_diff[ALL_PG];
static int g_nthr = 4; static HANDLE g_go[16], g_done[16];
static void scan_part(int k) {
    uint32_t a = (uint32_t)((uint64_t)ALL_PG * k / g_nthr), b = (uint32_t)((uint64_t)ALL_PG * (k + 1) / g_nthr);
    for (uint32_t p = a; p < b; p++) g_diff[p] = !(p >= RAM_PG + KA_PG && !g_hw_used[p - RAM_PG - KA_PG]) && memcmp(page_at(p), g_shadow + (size_t)p * PG, PG) != 0;
}
static DWORD WINAPI scan_thread(void *a) { int k = (int)(intptr_t)a; for (;;) { WaitForSingleObject(g_go[k], INFINITE); scan_part(k); SetEvent(g_done[k]); } }
static int g_scan_all, g_check = 4; static uint32_t g_missed;   /* no marks in this build: search; the first saves check the marks (GT_RBCHECK=1: all) */
static void scan_all(void) {
    for (int k = 1; k < g_nthr; k++) SetEvent(g_go[k]);
    scan_part(0);
    for (int k = 1; k < g_nthr; k++) WaitForSingleObject(g_done[k], INFINITE);
}

static struct { uint32_t va, size; } stk[64]; static int nstk;   /* stacks, also of threads that ended: their writes carry no marks */
void rb_stack(uint32_t va, uint32_t size) {
    for (int i = 0; i < nstk; i++) if (stk[i].va == va) { if (size > stk[i].size) stk[i].size = size; return; }
    if (nstk < 64) { stk[nstk].va = va; stk[nstk++].size = size; } else g_scan_all = 1;
}

/* the pages the marks name (x86rt.h PMARK) that really changed */
static void scan(void) {
    if (g_scan_all) { scan_all(); memset(g_page_w, 0, sizeof g_page_w); return; }
    static uint8_t was[ALL_PG];
    if (g_check) { scan_all(); memcpy(was, g_diff, sizeof was); }
    memset(g_diff, 0, sizeof g_diff);
    const uint8_t *lo = g_page_w, *hi = g_page_w + (RAM_ALIAS >> 12), *ka = g_page_w + (KAREA_BASE >> 12);
    for (int i = 0; i < nstk; i++) for (uint32_t a = stk[i].va & (RAM_SIZE - 1), e = a + stk[i].size; a < e; a += PG) g_page_w[a >> 12] = 1;
    for (uint32_t p = 0; p < RAM_PG; p += 8) {
        uint64_t a, b; memcpy(&a, lo + p, 8); memcpy(&b, hi + p, 8); if (!(a | b)) continue;
        for (uint32_t q = p; q < p + 8; q++) if (lo[q] | hi[q]) g_diff[q] = memcmp(g_mem + q * PG, g_shadow + (size_t)q * PG, PG) != 0;
    }
    for (uint32_t p = 0; p < KA_PG; p++) if (ka[p]) g_diff[RAM_PG + p] = memcmp(page_at(RAM_PG + p), g_shadow + (size_t)(RAM_PG + p) * PG, PG) != 0;
    for (uint32_t p = 0; p < HW_PG; p++) if (g_hw_used[p]) g_diff[RAM_PG + KA_PG + p] = memcmp(page_at(RAM_PG + KA_PG + p), g_shadow + (size_t)(RAM_PG + KA_PG + p) * PG, PG) != 0;
    memset(g_page_w, 0, RAM_PG); memset(g_page_w + (RAM_ALIAS >> 12), 0, RAM_PG); memset(g_page_w + (KAREA_BASE >> 12), 0, KA_PG);
    if (g_check) {
        int bad_pages = 0;
        for (uint32_t p = 0; p < ALL_PG; p++) if (was[p] && !g_diff[p]) { bad_pages++; if (g_missed++ < 20) LOG("[rb] f=%u: page %u (%08X) changed without a mark\n", g_det_frame, p, p < RAM_PG ? p * PG : p < RAM_PG + KA_PG ? KAREA_BASE + (p - RAM_PG) * PG : HW_BASE + (p - RAM_PG - KA_PG) * PG); }
        if (bad_pages > 50) { LOG("[rb] this build does not mark its writes: searching all of RAM\n"); g_scan_all = 1; }
        if (bad_pages) memcpy(g_diff, was, sizeof was);
        if (g_check > 0) g_check--;
    }
}

/* ---- host side ---- */
static struct { void *f; uint32_t frame; } *later; static int nlater, caplater;   /* here, not in fs.c: this list must not go back */
void rb_close_later(void *f) {
    int n = 0;
    for (int i = 0; i < nlater; i++) {
        if (later[i].f == f) continue;                 /* closed again while playing again */
        if (g_det_frame > later[i].frame + 2 * KEEP) rb_close_file(later[i].f); else later[n++] = later[i];
    }
    nlater = n;
    if (nlater == caplater) { caplater = caplater ? caplater * 2 : 256; later = realloc(later, (size_t)caplater * sizeof *later); if (!later) rt_fatal("rollback: out of memory"); }
    later[nlater].f = f; later[nlater++].frame = g_det_frame;
}
void rb_put(RbBuf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2; b->p = realloc(b->p, b->cap); if (!b->p) rt_fatal("rollback: out of memory"); }
    memcpy(b->p + b->n, p, n); b->n += n;
}
void rb_get(RbBuf *b, void *p, size_t n) { if (b->at + n > b->n) rt_fatal("rollback: short state"); memcpy(p, b->p + b->at, n); b->at += n; }
static struct { void *p; size_t n; } var[32]; static int nvar;
void rb_var(void *p, size_t n) { if (nvar == 32) rt_fatal("rollback: too many variables"); var[nvar].p = p; var[nvar++].n = n; }
static void host_save(RbBuf *b) {
    b->n = 0;
    rb_put(b, rb_mark_da, (size_t)(rb_mark_dz - rb_mark_da)); rb_put(b, rb_mark_ba, (size_t)(rb_mark_bz - rb_mark_ba));
    rb_put(b, &g_det_frame, 4);
    for (int i = 0; i < nvar; i++) rb_put(b, var[i].p, var[i].n);
    rb_sched_save(b); rb_files_save(b);
}
static void host_load(RbBuf *b) {
    b->at = 0;
    rb_get(b, rb_mark_da, (size_t)(rb_mark_dz - rb_mark_da)); rb_get(b, rb_mark_ba, (size_t)(rb_mark_bz - rb_mark_ba));
    rb_get(b, &g_det_frame, 4);
    for (int i = 0; i < nvar; i++) rb_get(b, var[i].p, var[i].n);
    rb_sched_load(b); rb_files_load(b);
}

static double t_scan, t_copy, t_host; static uint32_t n_pages, host_bytes;
static void rb_save(uint32_t frame) {
    double t0 = ms_now();
    scan();
    double t1 = ms_now();
    State *s = &st[frame % KEEP];
    uint32_t n = 0; for (uint32_t p = 0; p < ALL_PG; p++) n += g_diff[p];
    if (n > s->cap) { s->cap = n + n / 2; free(s->page); free(s->old); s->page = malloc(s->cap * 4); s->old = malloc((size_t)s->cap * PG); if (!s->page || !s->old) rt_fatal("rollback: out of memory"); }
    n = 0;
    for (uint32_t p = 0; p < ALL_PG; p++) if (g_diff[p]) {
        uint8_t *sh = g_shadow + (size_t)p * PG;
        s->page[n] = p; memcpy(s->old + (size_t)n * PG, sh, PG); memcpy(sh, page_at(p), PG); n++;
    }
    s->n = n; s->frame = frame; s->valid = 1; g_last = frame; rb_saves++;
    double t2 = ms_now();
    host_save(&s->host);
    double t3 = ms_now();
    t_scan = t1 - t0; t_copy = t2 - t1; t_host = t3 - t2; n_pages = n; host_bytes = (uint32_t)s->host.n;
}
static int rb_load(uint32_t frame) { { extern uint32_t g_kreg_gen; g_kreg_gen++; }   /* the drawing registers go back too: gpu_d3d11.c must look at them again */
    if (!st[frame % KEEP].valid || st[frame % KEEP].frame != frame || g_last - frame >= KEEP) return 0;
    scan();
    for (uint32_t p = 0; p < ALL_PG; p++) if (g_diff[p]) memcpy(page_at(p), g_shadow + (size_t)p * PG, PG);
    for (uint32_t f = g_last; f > frame; f--) {
        State *s = &st[f % KEEP]; if (!s->valid || s->frame != f) return 0;
        for (uint32_t i = 0; i < s->n; i++) { memcpy(page_at(s->page[i]), s->old + (size_t)i * PG, PG); memcpy(g_shadow + (size_t)s->page[i] * PG, s->old + (size_t)i * PG, PG); }
        s->valid = 0;
    }
    g_last = frame;
    host_load(&st[frame % KEEP].host);
    return 1;
}

/* ---- in netplay (net.c has the inputs) ---- */
extern int g_net_rb; void det_rb_keep(uint32_t f); void det_rb_say(uint32_t confirmed); uint64_t det_game_hash(void);
void net_rb_frame(uint32_t f); uint32_t net_rb_wait(uint32_t f); uint32_t net_rb_confirm(void); void net_rb_inputs(uint32_t f);
uint32_t net_rb_confirmed(void); void net_rb_hash(uint32_t f, uint64_t h); void net_rb_count(uint32_t frames, double ms); int net_active(void);
static int g_frame_over; static uint32_t g_bad, again_from, again_to, g_sampled; static double again_t0;   /* a frame to correct, found in the middle of one; play again up to this frame */

int rb_can(void) { return rb_mark_dz - rb_mark_da >= 100 && rb_mark_bz - rb_mark_ba >= 1000; }
void rb_need_confirmed(void) {
    if (!g_net_rb || !g_rb || !net_active() || !g_shadow) return;
    while ((g_bad = net_rb_confirm())) gt_sched_yield();   /* rb_round goes back; this call never returns, the thread's stack is the old one again */
}
static void shadow_init(void) {
    if (g_shadow) return;
    g_shadow = VirtualAlloc(NULL, (size_t)ALL_PG * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (!g_shadow) rt_fatal("rollback: out of memory");
    for (uint32_t p = 0; p < HW_PG; p++) { static const uint8_t zero[PG]; if (memcmp(page_at(RAM_PG + KA_PG + p), zero, PG)) g_hw_used[p] = 1; }
    for (uint32_t p = 0; p < ALL_PG; p++) memcpy(g_shadow + (size_t)p * PG, page_at(p), PG);
    memset(g_page_w, 0, sizeof g_page_w);
}
static void net_part(void) {
    uint32_t f = g_det_frame, bad = g_bad; int middle = bad != 0;
    g_bad = 0; g_frame_over = 0;
    if (!net_active()) { g_rb_fast = g_rb_skip = g_net_rb = g_rb = 0; hle_rumble_sync(); return; }   /* the others are gone: nothing to go back for */
    if (!middle) {
        shadow_init();
        rb_save(f); det_rb_keep(f);
        if (f % 60 == 0) net_rb_hash(f, det_game_hash());
        if (g_rb_fast) {
            if (f < again_to) { net_rb_inputs(f + 1); return; }
            g_rb_fast = g_rb_skip = 0; hle_rumble_sync();
            net_rb_count(again_to + 1 - again_from, ms_now() - again_t0);
        }
        if (f > g_sampled) { g_sampled = f; net_rb_frame(f); }   /* once per frame, also when its end was first reached while going back */
        bad = net_rb_wait(f);
        det_rb_say(net_rb_confirmed() < f ? net_rb_confirmed() : f);
    }
    if (!bad) { net_rb_inputs(f + 1); return; }
    uint32_t to = middle && g_rb_fast ? again_to : f;
    if (!g_rb_fast) again_t0 = ms_now();
    if (!rb_load(bad - 1)) rt_fatal("rollback: state %u is gone (at %u)", bad - 1, f);
    again_from = bad; again_to = to; g_rb_fast = g_rb_skip = bad - 1 < to;
    if (!g_rb_fast) hle_rumble_sync();
    net_rb_inputs(bad);
}

/* ---- test ---- */
static int t_start, t_depth = 8, t_every = 60, t_mode, t_verify;
static uint32_t back_to, runs, bad, n_save; static uint64_t want[KEEP + 1][2]; static double s_scan, s_copy, s_hst, s_load, s_tick, m_save, m_load, m_tick, replay_t0; static uint64_t s_pages;
static void hash_now(uint64_t h[2]) { h[0] = XXH3_64bits(g_mem, RAM_SIZE); h[1] = XXH3_64bits(g_mem + KAREA_BASE, KAREA_SIZE); }

/* GT_RBFIND=1 (test, with mode 0 and GT_RBSKIP=1): which game data (116320..BF271C) is not the same when frames are played again without
 * drawing: "[rb] find" lines, 16-byte blocks joined to ranges, with how many frames differed there. */
#define FD_LO 0x116320u
#define FD_HI 0xBF2720u
static uint8_t *fd[KEEP + 1]; static uint32_t *fd_n; static int t_find;
static void find_keep(uint32_t i) { if (!fd[i]) fd[i] = malloc(FD_HI - FD_LO); memcpy(fd[i], g_mem + FD_LO, FD_HI - FD_LO); }
static void find_cmp(uint32_t i) {
    if (!fd_n) fd_n = calloc((FD_HI - FD_LO) / 16, 4);
    for (uint32_t a = 0; a < FD_HI - FD_LO; a += 16) if (memcmp(fd[i] + a, g_mem + FD_LO + a, 16)) fd_n[a / 16]++;
}
static void find_say(void) {
    uint32_t n = (FD_HI - FD_LO) / 16;
    for (uint32_t i = 0; i < n; i++) if (fd_n[i]) { uint32_t j = i, m = 0; while (j < n && fd_n[j]) { if (fd_n[j] > m) m = fd_n[j]; j++; } LOG("[rb] find %06X..%06X in %u frames (after %u returns)\n", FD_LO + i * 16, FD_LO + j * 16, m, runs); i = j; }
}

/* GT_RBPROF=1 (test, Windows): where the time goes while frames are played again; addresses to out/rbprof_<pid>.txt */
#ifdef _WIN32
static HANDLE prof_main; static uint64_t prof_ip[200000];
static DWORD WINAPI prof_thread(void *a) {
    (void)a; int n = 0; timeBeginPeriod(1);
    while (n < 60000) {
        for (volatile int i = 0; i < 60000; i++) {}
        if (!g_rb_fast) { Sleep(0); continue; }
        CONTEXT c; c.ContextFlags = CONTEXT_CONTROL;
        if (SuspendThread(prof_main) == (DWORD)-1) break;
        if (GetThreadContext(prof_main, &c)) prof_ip[n++] = c.Rip;
        ResumeThread(prof_main);
        if (n % 5000 == 0) {
            char fn[64]; snprintf(fn, sizeof fn, "out/rbprof_%lu.txt", (unsigned long)GetCurrentProcessId());
            FILE *o = fopen(fn, "w"); if (o) { uint64_t base = (uint64_t)GetModuleHandleW(NULL); for (int i = 0; i < n; i++) fprintf(o, "%llx\n", (unsigned long long)(prof_ip[i] - base + 0x140000000ull)); fclose(o); LOG("[rb] profile %s: %d samples\n", fn, n); }
        }
    }
    return 0;
}
#endif

void rb_init(void) {
    const char *e = getenv("GT_RB"); if (!(e && *e == '1') && !g_net_rb) return;
    if (!g_det) return;
    if (rb_mark_dz - rb_mark_da < 100 || rb_mark_bz - rb_mark_ba < 1000) { LOG("[rb] this build cannot do it (variables not grouped)\n"); return; }
    g_rb = 1;
    { void invui_rb_vars(void); void fam_rb_vars(void); void f30_rb_vars(void); invui_rb_vars(); fam_rb_vars(); f30_rb_vars(); }
    if ((e = getenv("GT_RBCHECK")) && *e == '1') g_check = -1;
    if ((e = getenv("GT_RBSCAN")) && *e == '1') g_scan_all = 1;
    if ((e = getenv("GT_RBTHREADS"))) g_nthr = atoi(e); if (g_nthr < 1) g_nthr = 1; if (g_nthr > 16) g_nthr = 16;
    if ((e = getenv("GT_RBTEST"))) sscanf(e, "%d,%d,%d,%d", &t_start, &t_depth, &t_every, &t_mode);
    if (t_depth > KEEP - 2) t_depth = KEEP - 2;
    e = getenv("GT_RBSKIP"); t_skip = e && *e == '1';   /* RAM of the drawing code then differs, the game itself must not */
    e = getenv("GT_RBFIND"); t_find = e && *e == '1';
    e = getenv("GT_RBVERIFY"); t_verify = e && *e == '1';
    for (int k = 1; k < g_nthr; k++) { g_go[k] = CreateEventW(NULL, FALSE, FALSE, NULL); g_done[k] = CreateEventW(NULL, FALSE, FALSE, NULL); CreateThread(NULL, 0, scan_thread, (void *)(intptr_t)k, 0, NULL); }
#ifdef _WIN32
    if ((e = getenv("GT_RBPROF")) && *e == '1') { DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &prof_main, 0, FALSE, DUPLICATE_SAME_ACCESS); CreateThread(NULL, 0, prof_thread, NULL, 0, NULL); }
#endif
    LOG("[rb] on: %u + %u bytes of module state, %d threads, test %d,%d,%d,%d\n", (unsigned)(rb_mark_dz - rb_mark_da), (unsigned)(rb_mark_bz - rb_mark_ba), g_nthr, t_start, t_depth, t_every, t_mode);
}
void rb_frame_over(void) { g_frame_over = 1; gt_sched_yield(); }

void rb_round(void) {   /* sched_run, after each round */
    if (g_net_rb) { if (g_frame_over || g_bad) net_part(); return; }
    if (!g_frame_over) return;
    g_frame_over = 0;
    uint32_t f = g_det_frame;
    if (!t_start || f < (uint32_t)t_start) return;
    if (!g_shadow) {
        shadow_init();
        if (t_verify) g_verify = malloc((size_t)ALL_PG * PG);
    }
    if (g_rb_fast) {   /* playing again */
        c_run += __builtin_ia32_rdtsc() - c_mark;
        double d = ms_now() - replay_t0; s_tick += d; if (d > m_tick) m_tick = d;
        uint64_t h[2]; hash_now(h);
        if (t_find) { find_cmp(f - back_to); if (f == back_to + (uint32_t)t_depth && (runs + 1) % 20 == 0) find_say(); }
        if (t_mode == 1 && h[0] != want[f - back_to][0]) missed++;
        if (t_mode == 0 && (h[0] != want[f - back_to][0] || h[1] != want[f - back_to][1])) { bad++; if (bad < 40) LOG("[rb] f=%u differs %u after going back to %u (ram %d kernel area %d)\n", f, f - back_to, back_to, h[0] != want[f - back_to][0], h[1] != want[f - back_to][1]);
            static int dumped; if (!dumped && getenv("GT_RBDUMP")) { dumped = 1; FILE *o = fopen("out/rb_b.bin", "wb"); fwrite(g_mem, 1, RAM_SIZE, o); fclose(o); LOG("[rb] dumped f=%u\n", f); } }
        if (f == back_to + (uint32_t)t_depth) {
            g_rb_fast = 0; g_rb_skip = 0; hle_rumble_sync(); nv2a_rb_check(); runs++; back_to = 0;
            if (runs % 5 == 1) LOG("[rb] %u returns, %u bad frames; save %.2f ms (scan %.2f copy %.2f host %.2f, max %.2f; %u pages, %u KB host) load %.2f (max %.2f) tick %.2f (max %.2f)\n", runs, bad,
                (s_scan + s_copy + s_hst) / n_save, s_scan / n_save, s_copy / n_save, s_hst / n_save, m_save, (unsigned)(s_pages / n_save), host_bytes >> 10, s_load / runs, m_load, s_tick / (runs * t_depth), m_tick);
            if (runs % 5 == 1) { double k = s_tick / (double)c_run / (runs * t_depth); LOG("[rb]   of a tick: push buffer %.2f, sound %.2f, guest threads %.2f (with the push buffer), polling %.2f, files %.2f ms; %u frames differed from the wrong guess\n", g_rb_t[0] * k, g_rb_t[1] * k, g_rb_t[2] * k, g_rb_t[3] * k, g_rb_t[5] * k, missed); }
        }
    } else if (back_to) {
        if (f - back_to <= KEEP) { hash_now(want[f - back_to]); if (t_find) find_keep(f - back_to); }
    }
    if (back_to && !g_rb_fast && f == back_to + (uint32_t)t_depth) {   /* go back */
        if (getenv("GT_RBDUMP")) { static int once; if (!once) { once = 1; FILE *o = fopen("out/rb_a.bin", "wb"); fwrite(g_mem, 1, RAM_SIZE, o); fclose(o); } }
        g_rb_wrong = 0;
        double a = ms_now(); int ok = rb_load(back_to); a = ms_now() - a; s_load += a; if (a > m_load) m_load = a;
        if (!ok) rt_fatal("rollback: state %u is gone", back_to);
        if (t_verify) for (uint32_t p = 0; p < ALL_PG; p++) if (memcmp(page_at(p), g_verify + (size_t)p * PG, PG)) { LOG("[rb] page %u is not as it was\n", p); break; }
        g_rb_fast = 1; g_rb_skip = t_skip; g_rb_taken_back = 0; replay_t0 = ms_now(); c_mark = __builtin_ia32_rdtsc();
        return;
    }
    rb_save(f); n_save++; s_scan += t_scan; s_copy += t_copy; s_hst += t_host; s_pages += n_pages; if (n_save > 1 && t_scan + t_copy + t_host > m_save) m_save = t_scan + t_copy + t_host;
    if (!back_to && (f - (uint32_t)t_start) % (uint32_t)t_every == 0) {
        back_to = f; g_rb_taken_back = 1; g_rb_wrong = t_mode == 1;
        if (t_verify) for (uint32_t p = 0; p < ALL_PG; p++) memcpy(g_verify + (size_t)p * PG, page_at(p), PG);
    }
    replay_t0 = ms_now(); c_mark = __builtin_ia32_rdtsc();
}
#endif
