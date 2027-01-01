/* Differential test DLL: lifted code + minimal runtime, driven from Python.
 * Exports oracle_init() -> g_mem, oracle_run(va, ctx, err) -> 0 ok / -1 trap / -2 no func / -3 host fault.
 */
#include <windows.h>
#include <setjmp.h>
#include <stdio.h>
#include "x86rt.h"

uint8_t *g_mem;
uint32_t g_frame_ms = 34;
uint32_t gt_frame_need(void) { return g_frame_ms; }
void gt_fncount(uint32_t va) { (void)va; }
void gt_quit_game(void) {}
void gt_frame_end(void) {}
int gt_net_skip_movie(void) { return 0; }
void gt_prefs_restore(void) {}
int gt_options_action(uint32_t action) { (void)action; return 0; }
void gt_floor_step(int phase, uint32_t esp) { (void)phase; (void)esp; }
void gt_item_step(int phase, uint32_t esp) { (void)phase; (void)esp; }
void gt_floor_dbg(int phase, uint32_t esp, uint32_t ret) { (void)phase; (void)esp; (void)ret; }
void gt_walls_dbg(int phase, uint32_t mv, uint32_t pos, uint32_t player, uint32_t ret) { (void)phase; (void)mv; (void)pos; (void)player; (void)ret; }
uint8_t g_page_w[(1u << 20) + 8]; int g_rb_skip;
float g_cull_x = 1, g_cull_far = 1, g_cull_zoom = 1, g_cull_pad = 4;
int g_item_boss_x1;
int invui_enabled(void) { return 0; }
int invui_hud_hide_blit(uint32_t blit) { (void)blit; return 0; }
int invui_hud_hide_temp(uint32_t b) { (void)b; return 0; }
int invui_hud_hide_quad(uint32_t q) { (void)q; return 0; }
int invui_hud_hide_text(uint32_t x, uint32_t y, uint32_t str) { (void)x; (void)y; (void)str; return 0; }
void invui_panel_hook(uint32_t x0, uint32_t alpha) { (void)x0; (void)alpha; }
void invui_shop_tick(X86Context *c, uint32_t port, uint32_t esp) { (void)c; (void)port; (void)esp; }
void hdm_traverse(int on) { (void)on; }
void hdm_node(uint32_t node) { (void)node; }
void hdm_anim(uint32_t atree) { (void)atree; }
void hdm_part_begin(X86Context *c) { (void)c; }
void hdm_part_end(X86Context *c) { (void)c; }
void gt_fam_data(uint32_t pl) { (void)pl; }
void gt_fam_init(X86Context *c, uint32_t e, uint32_t p) { (void)c; (void)e; (void)p; }
void gt_fam_menu(uint32_t p) { (void)p; }
int gt_fam_pick(uint32_t id, uint32_t p) { (void)id; (void)p; return 0; }
void gt_fam_setup(X86Context *c, uint32_t e) { (void)c; (void)e; }
void gt_fam_texmods(X86Context *c, uint32_t e, uint32_t p, int on) { (void)c; (void)e; (void)p; (void)on; }
uint32_t gt_item_players(uint32_t n, uint32_t item) { (void)item; return n; }
uint32_t gt_shop_rows(uint32_t table) { return table; }
void gt_speed_merge(uint32_t p) { (void)p; }
void gt_crystals(void) { }
void gt_spell(uint32_t a, uint32_t b) { (void)a; (void)b; }
int gt_verts(uint32_t e, uint32_t n) { (void)e; (void)n; return 0; }   /* the oracle runs the original drawing code */
void gt_verts_done(void) {}
void gt_strip_begin(void) {}
int gt_strip(uint32_t r, uint32_t n) { (void)r; (void)n; return 0; }
void gt_tex_repair(X86Context *c, uint32_t id) { (void)c; (void)id; }

typedef struct { uint32_t va; GuestFunc fn; } FuncEntry;
extern const FuncEntry g_functable[];
extern const uint32_t g_functable_count;

static jmp_buf g_jb;
static char g_err[512];

static GuestFunc lookup(uint32_t va) {
    uint32_t lo = 0, hi = g_functable_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_functable[mid].va < va) lo = mid + 1;
        else hi = mid;
    }
    return (lo < g_functable_count && g_functable[lo].va == va) ? g_functable[lo].fn : NULL;
}

void x86_unimpl(X86Context *c, uint32_t va, const char *what) {
    (void)c;
    snprintf(g_err, sizeof g_err, "%08X: %s", va, what);
    longjmp(g_jb, 1);
}

void x86_call_indirect(X86Context *c, uint32_t va) {
    GuestFunc f = lookup(va);
    if (!f) x86_unimpl(c, va, "indirect target not lifted");
    f(c);
}

void x86_int(X86Context *c, uint32_t va, uint32_t vector) { (void)vector; x86_unimpl(c, va, "int"); }
uint32_t x86_in(X86Context *c, uint32_t port, int size) { (void)size; x86_unimpl(c, port, "in"); return 0; }
void x86_out(X86Context *c, uint32_t port, uint32_t v, int size) { (void)v; (void)size; x86_unimpl(c, port, "out"); }
uint64_t x86_rdtsc(X86Context *c) { (void)c; return 0; }
void x86_hle(X86Context *c, uint32_t va) { x86_unimpl(c, va, "hle"); }
void x86_hook(X86Context *c, uint32_t va) { (void)c; (void)va; }
uint32_t mmio_read(uint32_t a, int size) { (void)size; return RD32(a); }
void mmio_write(uint32_t a, uint32_t v, int size) { (void)size; WR32(a, v); }

double x87_load80(uint32_t a) {
    uint64_t mant = RD64(a);
    uint16_t se = RD16(a + 8);
    int exp = se & 0x7FFF;
    double sign = (se & 0x8000) ? -1.0 : 1.0;
    if (exp == 0 && mant == 0) return sign * 0.0;
    if (exp == 0x7FFF) return (mant << 1) ? NAN : sign * INFINITY;
    return sign * ldexp((double)mant, exp - 16383 - 63);
}

void x87_store80(uint32_t a, double v) {
    uint16_t se = signbit(v) ? 0x8000 : 0;
    uint64_t mant = 0;
    if (isnan(v)) { se |= 0x7FFF; mant = 0xC000000000000000ull; }
    else if (isinf(v)) { se |= 0x7FFF; mant = 0x8000000000000000ull; }
    else if (v != 0) {
        int e;
        double m = frexp(fabs(v), &e); /* v = m * 2^e, m in [0.5,1) */
        mant = (uint64_t)ldexp(m, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    WR64(a, mant);
    WR16(a + 8, se);
}

__declspec(dllexport) uint8_t *oracle_init(void) {
    if (!g_mem) {
        g_mem = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
        VirtualAlloc(g_mem, 0x04000000, MEM_COMMIT, PAGE_READWRITE);
    }
    return g_mem;
}

__declspec(dllexport) uint32_t oracle_ctx_size(void) { return (uint32_t)sizeof(X86Context); }

/* Host faults inside lifted code: mingw clang has no __try/__except in C. run_guarded captures the full
 * CPU context (incl. the Win64 callee-saved xmm6-15, which __builtin_longjmp would not restore); a
 * vectored handler that sees a fault inside the guest call resumes that context with g_faulted set,
 * so RtlCaptureContext "returns" a second time with identical registers. */
static CONTEXT g_saved;
static volatile LONG g_in_guest, g_faulted;

static LONG CALLBACK fault_veh(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *r = ep->ExceptionRecord;
    if (!g_in_guest || r->ExceptionCode == 0x406D1388 /* thread name */ || r->ExceptionCode == DBG_PRINTEXCEPTION_C)
        return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t addr = r->NumberParameters >= 2 ? (uintptr_t)r->ExceptionInformation[1] : 0;
    snprintf(g_err, sizeof g_err, "host exception 0x%08lX at %p, data %p (guest 0x%llX)", r->ExceptionCode,
             r->ExceptionAddress, (void *)addr, (unsigned long long)(addr - (uintptr_t)g_mem));
    g_in_guest = 0;
    g_faulted = 1;
    *ep->ContextRecord = g_saved;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static __attribute__((noinline)) int run_guarded(GuestFunc f, X86Context *c) {
    static int veh;
    if (!veh) { AddVectoredExceptionHandler(1, fault_veh); veh = 1; }
    g_faulted = 0;
    RtlCaptureContext(&g_saved);
    if (g_faulted) return -3;
    g_in_guest = 1;
    f(c);
    g_in_guest = 0;
    return 0;
}

__declspec(dllexport) int oracle_run(uint32_t va, X86Context *c, char *err) {
    GuestFunc f = lookup(va);
    if (!f) return -2;
    g_err[0] = 0;
    int rc;
    if (setjmp(g_jb)) { g_in_guest = 0; rc = -1; }   /* a trap skipped the end of run_guarded */
    else rc = run_guarded(f, c);
    memcpy(err, g_err, sizeof g_err);
    return rc;
}
/* lang.c: the tests run in English */
uint32_t lang_text(uint32_t a, int lines) { (void)lines; return a; }
int lang_is_mark(uint32_t ch) { (void)ch; return 0; }
void lang_mark(uint32_t esp, uint32_t line, uint32_t font, uint32_t at) { (void)esp; (void)line; (void)font; (void)at; }
void lang_fit(uint32_t rec, uint32_t str, uint32_t x0) { (void)rec; (void)str; (void)x0; }
