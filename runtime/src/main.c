/* Project Gauntlet runtime entry: map memory, load Default.xbe, start the entry thread. */
#include <windows.h>
#include <setjmp.h>
#include <stdlib.h>
#include "rt.h"
#ifdef __ANDROID__
#include <SDL3/SDL_main.h>   /* SDLActivity calls SDL_main in libmain.so */
#endif

typedef struct { uint32_t va; GuestFunc fn; } FuncEntry;
extern const FuncEntry g_functable[];
extern const uint32_t g_functable_count;

static FILE *g_missed;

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
    rt_fatal("unimplemented at %08X: %s (esp %08X, [esp] %08X)", va, what, c->esp, RD32(c->esp));
}

void x86_call_indirect(X86Context *c, uint32_t va) {
    if (kernel_call(c, va)) return;
    if (dsound_vcall(c, va)) return;
    GuestFunc f = lookup(va);
    if (!f) {
        if (g_missed) { fprintf(g_missed, "%X\n", va); fflush(g_missed); }
        rt_fatal("indirect call to unlifted %08X (return %08X); added to out/missed_targets.txt", va, RD32(c->esp));
    }
    f(c);
}

void x86_int(X86Context *c, uint32_t va, uint32_t vector) {
    if (vector == 3) { LOG("[rt] int3 at %08X ignored\n", va); c->esp += 0; return; }
    rt_fatal("int %u at %08X", vector, va);
}
uint32_t x86_in(X86Context *c, uint32_t port, int size) {
    static uint32_t logged[16];
    static int nlogged;
    (void)c;
    for (int i = 0; i < nlogged; i++) if (logged[i] == port) return 0;
    if (nlogged < 16) logged[nlogged++] = port;
    LOG("[rt] in port %X size %d (logged once)\n", port, size);
    return 0;
}
void x86_out(X86Context *c, uint32_t port, uint32_t v, int size) { (void)c; LOG("[rt] out port %X = %X size %d\n", port, v, size); }
uint64_t x86_rdtsc(X86Context *c) { (void)c; sched_time_read(); return sched_now_100ns() * 733 / 10; /* 733 MHz */ }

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
        double m = frexp(fabs(v), &e);
        mant = (uint64_t)ldexp(m, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    WR64(a, mant);
    WR16(a + 8, se);
}

#ifdef _WIN32
static LONG WINAPI crash_handler(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *r = ep->ExceptionRecord;
    uintptr_t addr = r->NumberParameters >= 2 ? (uintptr_t)r->ExceptionInformation[1] : 0;
    if (r->ExceptionCode < 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH; /* debug prints etc. */
    /* Software-raised codes (customer bit 29: C++ throw 0xE06D7363, CLR, ...) are first-chance exceptions that
     * their raiser usually catches; graphics drivers throw and catch C++ exceptions during D3D11 setup
     * (RTX 5080 startup crash, GitHub issue #1). Only hardware faults are fatal here. */
    if (r->ExceptionCode & 0x20000000u) return EXCEPTION_CONTINUE_SEARCH;
    HMODULE base = GetModuleHandleA(NULL);
    LOG("FATAL: host exception %08lX at +%llX, data %p (guest %08llX)\n", r->ExceptionCode,
        (unsigned long long)((uintptr_t)r->ExceptionAddress - (uintptr_t)base), (void *)addr,
        (unsigned long long)(addr - (uintptr_t)g_mem));
    uintptr_t *sp = (uintptr_t *)ep->ContextRecord->Rsp;
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(sp, &mbi, sizeof mbi);
    uintptr_t *end = (uintptr_t *)((uint8_t *)mbi.BaseAddress + mbi.RegionSize);
    LOG("FATAL: stack:");
    for (int i = 0, n = 0; sp + i < end && n < 24; i++) {
        uintptr_t v = sp[i];
        if (v > (uintptr_t)base && v < (uintptr_t)base + 0x2000000) { LOG(" +%llX", (unsigned long long)(v - (uintptr_t)base)); n++; }
    }
    LOG("\n");
    LOG("FATAL: in other modules:");   /* a crash inside a library (driver, NVIDIA / AMD DLL): who was on the stack there */
    for (int i = 0, n = 0; sp + i < end && n < 12; i++) {
        HMODULE m = NULL; char name[MAX_PATH];
        if (sp[i] < 0x10000 || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)sp[i], &m) || !m || m == base) continue;
        if (!GetModuleFileNameA(m, name, sizeof name)) continue;
        const char *b = strrchr(name, '\\');
        LOG(" %s+%llX", b ? b + 1 : name, (unsigned long long)(sp[i] - (uintptr_t)m)); n++;
    }
    LOG("\n");
    ExitProcess(3);
}

static HANDLE g_main_thread;

/* GT_PROF=<s1>,<s2> (seconds since the start): where the game's thread is, every 2 ms, to out/prof.txt: one line per sample,
 * the return addresses in the exe found on its stack, innermost first (tools/symbolize.py's map names them). */
static DWORD WINAPI prof_thread(void *p) {
    double a = 0, b = 0; (void)p;
    static uintptr_t st[1024];
    if (sscanf(getenv("GT_PROF"), "%lf,%lf", &a, &b) != 2) return 0;
    Sleep((DWORD)(a * 1000));
    FILE *f = fopen("out/prof.txt", "w"); if (!f) return 0;
    uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    ULONGLONG end = GetTickCount64() + (ULONGLONG)((b - a) * 1000);
    while (GetTickCount64() < end) {
        Sleep(2);
        if (SuspendThread(g_main_thread) == (DWORD)-1) continue;
        CONTEXT cx = {.ContextFlags = CONTEXT_CONTROL}; int got = 0;
        if (GetThreadContext(g_main_thread, &cx)) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQuery((void *)cx.Rsp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
                size_t left = ((uintptr_t)mbi.BaseAddress + mbi.RegionSize - cx.Rsp) / sizeof *st;
                got = (int)(left < 1024 ? left : 1024); memcpy(st, (void *)cx.Rsp, got * sizeof *st);
            }
        }
        ResumeThread(g_main_thread);
        for (int i = -1, m = 0; i < got && m < (getenv("GT_PROFDEEP") ? 40 : 10); i++) {
            uintptr_t v = i < 0 ? cx.Rip : st[i];
            if (v > base + 0x1000 && v < base + 0x5000000) { fprintf(f, "%llX ", (unsigned long long)(v - base)); m++; } else if (i < 0) {
                HMODULE h = NULL; char nm[MAX_PATH] = "", *q;      /* outside the exe: which module */
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)v, &h) && h) GetModuleFileNameA(h, nm, sizeof nm);
                q = strrchr(nm, '\\'); fprintf(f, "ext:%.24s ", q ? q + 1 : "?");
            }
        }
        fputc('\n', f);
    }
    fclose(f); LOG("[prof] out/prof.txt written\n");
    return 0;
}

/* GT_FRAMELOG=1: what the game's thread does in a frame that takes over 100 ms ([stall] lines before its [frame] long frame
 * line; tools/symbolize.py names the addresses). gt_frame_need sets g_frame_beat. The stack is only copied while the thread
 * stands still: it may hold the log's or the loader's lock. */
static volatile ULONGLONG g_frame_beat;
static DWORD WINAPI stall_thread(void *p) {
    (void)p;
    static uintptr_t st[2048];
    ULONGLONG seen = 0; int n = 0;
    for (;;) {
        Sleep(25);
        ULONGLONG b = g_frame_beat, now = GetTickCount64();
        if (b != seen) { seen = b; n = 0; }
        if (!b || n >= 3 || now < b + (100u << n)) continue;
        n++;
        if (SuspendThread(g_main_thread) == (DWORD)-1) continue;
        CONTEXT cx = {.ContextFlags = CONTEXT_CONTROL};
        int got = 0;
        if (GetThreadContext(g_main_thread, &cx)) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQuery((void *)cx.Rsp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
                size_t left = ((uintptr_t)mbi.BaseAddress + mbi.RegionSize - cx.Rsp) / sizeof *st;
                got = (int)(left < 2048 ? left : 2048);
                memcpy(st, (void *)cx.Rsp, got * sizeof *st);
            }
        }
        ResumeThread(g_main_thread);
        char o[900]; int k = snprintf(o, sizeof o, "[stall] %llu ms into a frame:", now - b);
        uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
        for (int i = -1, m = 0; i < got && m < 18 && k < 820; i++) {
            uintptr_t v = i < 0 ? cx.Rip : st[i];
            HMODULE h = NULL; char name[MAX_PATH];
            if (v < 0x10000 || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)v, &h) || !h) continue;
            if ((uintptr_t)h == base) k += snprintf(o + k, sizeof o - k, " +%llX", (unsigned long long)(v - base));
            else if (m < 9 && GetModuleFileNameA(h, name, sizeof name)) { const char *f = strrchr(name, '\\'); k += snprintf(o + k, sizeof o - k, " %.40s+%llX", f ? f + 1 : name, (unsigned long long)(v - (uintptr_t)h)); }
            else continue;
            m++;
        }
        LOG("%s\n", o);
    }
}

static DWORD WINAPI watchdog(void *p) {
    DWORD secs = (DWORD)(uintptr_t)p;
    for (int sample = 0; sample < 3; sample++) {
        Sleep(sample ? 300 : secs * 1000);
        SuspendThread(g_main_thread);
        CONTEXT ctx = {.ContextFlags = CONTEXT_FULL};
        GetThreadContext(g_main_thread, &ctx);
        HMODULE base = GetModuleHandleA(NULL);
        LOG("[watchdog] sample %d rip +%llX stack:", sample, (unsigned long long)(ctx.Rip - (uintptr_t)base));
        uintptr_t *sp = (uintptr_t *)ctx.Rsp;
        MEMORY_BASIC_INFORMATION mbi; VirtualQuery(sp, &mbi, sizeof mbi);
        uintptr_t *end = (uintptr_t *)((uint8_t *)mbi.BaseAddress + mbi.RegionSize);
        for (int i = 0, n = 0; sp + i < end && n < 20; i++) {
            uintptr_t v = sp[i];
            if (v > (uintptr_t)base && v < (uintptr_t)base + 0x2000000) { LOG(" +%llX", (unsigned long long)(v - (uintptr_t)base)); n++; }
        }
        LOG("\n");
        ResumeThread(g_main_thread);
    }
    ExitProcess(4);
}

void updater_start(void);

/* settings.ini [settings] (written by the launcher): GT_* keys become environment variables unless already set,
 * so the env still overrides for tests. */
static void load_settings(void) {
    wchar_t ini[MAX_PATH], buf[8192];
    if (!GetFullPathNameW(L"settings.ini", MAX_PATH, ini, NULL)) return;
    DWORD n = GetPrivateProfileSectionW(L"settings", buf, 8192, ini);
    for (wchar_t *p = buf; p < buf + n && *p; p += wcslen(p) + 1) {
        wchar_t *eq = wcschr(p, L'=');
        if (!eq || wcsncmp(p, L"GT_", 3)) continue;
        *eq = 0;
        if (!_wgetenv(p)) _wputenv_s(p, eq + 1);
        *eq = L'=';
    }
}
#else
/* Linux: SIGSEGV/SIGBUS/SIGILL/SIGFPE report the faulting guest address (on an alternate stack: a fiber's stack
 * may be the thing that overflowed), the same FATAL line as Windows. */
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <execinfo.h>
static void crash_handler(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    uintptr_t addr = (uintptr_t)si->si_addr;
#ifdef __aarch64__
    void *pc = (void *)uc->uc_mcontext.pc;
#else
    void *pc = (void *)uc->uc_mcontext.gregs[REG_RIP];
#endif
    LOG("FATAL: host signal %d at %p, data %p (guest %08llX)\n", sig, pc,
        (void *)addr, (unsigned long long)(addr - (uintptr_t)g_mem));
    void *bt[24];
    int n = backtrace(bt, 24);
    backtrace_symbols_fd(bt, n, 2);
    _exit(3);
}
static void crash_handler_install(void) {
    static uint8_t alt[256 * 1024];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&ss, NULL);
    struct sigaction sa = {0};
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

void updater_start(void);

/* settings.ini [settings]: GT_* keys become environment variables unless already set (as on Windows). */
static void load_settings(void) {
    FILE *f = fopen("settings.ini", "r");
    if (!f) return;
    char line[1024];
    int in_settings = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line, *e = line + strlen(line);
        while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '[') { in_settings = !strncasecmp(s, "[settings]", 10); continue; }
        char *eq = strchr(s, '=');
        if (!in_settings || !eq || strncmp(s, "GT_", 3)) continue;
        *eq = 0;
        if (!getenv(s)) setenv(s, eq + 1, 0);
    }
    fclose(f);
}
#endif

/* Frame-end wait (lifted 95FB0, see recomp/lift.py SOURCE_PATCHES): 60 fps by default, GT_FPS=30 = the original cap.
 * g_frame_ms is only the fallback while the game clock is not running. */
uint32_t g_frame_ms = 17;
/* Debug lifts (lift.py with GT_LIFT_FNCOUNT=1) call this at every function entry. GT_FNCOUNT=<t1>,<t2> (guest
 * seconds) counts the calls in that window and writes out/fncount.txt (va count, most called first). */
void gt_fncount(uint32_t va) {
    {   /* GT_FNTRACE=<t1>,<t2>: every function entry in that guest-time window, in order, to out/fntrace.bin (uint32
         * VAs, at most 64 M). Two machines' traces show where their code paths split (deterministic-mode debugging). */
        static double a1 = -1, a2; static FILE *tf; static uint32_t tn;
        if (a1 < 0) { const char *e = getenv("GT_FNTRACE"); if (!e || sscanf(e, "%lf,%lf", &a1, &a2) != 2) { a1 = 1e30; a2 = 0; } }
        if (a1 < 1e29) {
            double t = sched_now_100ns() / 1e7;
            if (t >= a1 && t < a2 && tn < (64u << 20)) {
                if (!tf) tf = fopen("out/fntrace.bin", "wb");
                if (tf) { fwrite(&va, 4, 1, tf); tn++; }
            } else if (tf && t >= a2) { fclose(tf); tf = NULL; a1 = 1e30; LOG("[fntrace] %u calls written\n", tn); }
        }
    }
    static uint32_t keys[1 << 16], vals[1 << 16];
    static double t1 = -1, t2;
    static int done;
    if (t1 < 0) {
        const char *e = getenv("GT_FNCOUNT");
        if (!e || sscanf(e, "%lf,%lf", &t1, &t2) != 2) { t1 = 1e30; t2 = 0; }
    }
    if (done) return;
    double now = sched_now_100ns() / 1e7;
    if (now < t1) return;
    if (now >= t2) {
        done = 1;
        FILE *f = fopen("out/fncount.txt", "w");
        if (!f) return;
        for (int i = 0; i < (1 << 16); i++) if (keys[i]) fprintf(f, "%X %u\n", keys[i], vals[i]);
        fclose(f);
        LOG("[fncount] written (%.1f..%.1f s)\n", t1, t2);
        return;
    }
    uint32_t h = (va * 2654435761u) >> 16;
    while (keys[h] && keys[h] != va) h = (h + 1) & 0xFFFF;
    keys[h] = va;
    vals[h]++;
}
uint32_t g_frame_ticks = 1;   /* 60 Hz game ticks per frame: 1 = 60 fps (default), 2 = 30 fps (GT_FPS=30, the original) */
/* The step of the frame counter [BEB24C] (ClockOncePerFrame, lift.py); by BonfireOfDreams (Project Gauntlet VR). Only the texture
 * animations read it, and at 60 fps they ran twice as fast. It counts the 30 Hz ticks of the game's 60 Hz clock [13439C]: 0 or 1 a
 * frame at 60 fps, 1 at 30. Not [BEB238], which is 0 in the pause: the animations kept running there on the Xbox. At most 2, so a
 * long frame (a load) does not jump them. Fires step at every call, so they also skip a frame without a tick (g_tex_step). */
uint32_t g_tex_step = 1;
static struct { uint32_t prev; int init; } f30;
void f30_rb_vars(void) { void rb_var(void *p, size_t n); rb_var(&f30, sizeof f30); rb_var(&g_tex_step, sizeof g_tex_step); }   /* rollback (rb.c) */
uint32_t gt_frames30(void) {
    if (g_frame_ticks >= 2) return g_tex_step = 1;   /* 30 fps: the original +1 a frame */
    uint32_t now = RD32(0x13439Cu), k = f30.init ? (now >> 1) - (f30.prev >> 1) : 1;
    f30.init = 1; f30.prev = now;
    return g_tex_step = k > 2 ? 2 : k;
}
/* The game's clock (A9310): [14E5AC] = 60 Hz ticks = (GetTickCount - [1526EC]) * 3 / 50 while [1526E8] is set.
 * The frame end waits until GetTickCount - [148218] (the last frame's time) >= this: the next boundary of
 * g_frame_ticks ticks, so each frame advances the game by exactly that many ticks (unless it ran long). */
static int getenv_noidle(void) {
    static int v = -1;
    if (v < 0) v = getenv("GT_NOIDLE") && *getenv("GT_NOIDLE") == '1';
    return v;
}
uint32_t gt_frame_need(void) {
    uint32_t last = RD32(0x148218), t0 = RD32(0x1526EC);
    if (!RD8(0x1526E8) || !t0 || (int32_t)(last - t0) < 0) return g_frame_ms;   /* clock (re)started after the last frame */
    uint32_t k = (uint32_t)((uint64_t)(uint32_t)(last - t0) * 3 / 50);
    uint32_t due = t0 + (uint32_t)(((uint64_t)(k + g_frame_ticks) * 50 + 2) / 3);   /* first ms of tick k + n */
    {   /* GT_FRAMELOG=1: frame intervals (ms between frame ends) and the wait, every 120 frames */
        static int on = -1; static uint32_t prev_last, n, hist[8], maxw;
        if (on < 0) on = getenv("GT_FRAMELOG") != NULL;
#ifdef _WIN32
        if (on) g_frame_beat = GetTickCount64();
#endif
        if (on && last != prev_last) {
            uint32_t iv = last - prev_last, b8 = iv / 10 > 7 ? 7 : iv / 10;
            hist[b8]++; prev_last = last;
            if (iv >= 70 && iv < 100000) {
                void gpu_frame_times(int us[3]); int ft[3]; gpu_frame_times(ft);   /* the frame before this one's end: its flip came first */
                LOG("[frame] long frame %u ms (wait %u, t0 %u last %u); renderer: lock wait %d ms, draws %d ms, flip %d ms\n", iv, due - last, t0, last,
                    ft[0] / 1000, ft[1] / 1000, ft[2] / 1000);
            }
            uint32_t now = (uint32_t)(sched_now_100ns() / 10000);
            if (due > now && due - now > maxw) maxw = due - now;
            if (++n == 120) {
                LOG("[frame] intervals 0-9ms %u 10-19 %u 20-29 %u 30-39 %u 40-49 %u 50-59 %u 60-69 %u 70+ %u, max wait %u ms\n",
                    hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7], maxw);
                n = 0; maxw = 0; memset(hist, 0, sizeof hist);
            }
        }
    }
    /* the game polls GetTickCount in a loop until then: sleep this guest thread instead (others run, and the
     * scheduler idles the host thread when nothing else is busy). GetTickCount = sched_now_100ns / 10000. */
    if (due - last > 100) return g_frame_ms;   /* never wait long on a clock that jumped */
    if (!getenv_noidle()) sched_sleep_until((uint64_t)due * 10000);
    return due - last;
}
/* Culling (lift.py SOURCE_PATCHES on 94A80): g_cull_x widens the game's 4:3 side planes to the widescreen view
 * (set by gpu_d3d11.c), g_cull_far scales its far distance (GT_DRAWDIST = percent, 100..400). */
float g_cull_x = 1.0f, g_cull_far = 1.0f;
int g_item_boss_x1;   /* cheat GT_BOSSTIMER (hle.c, lift.py SOURCE_PATCHES_ANY) */
float g_cam_live[3] = {1.0f, 0.0f, 0.0f};   /* live camera (hle.c fill_state): zoom factor on top of GT_ZOOM, picture shift x and y in half screens */
float g_cull_pad = 4.0f;   /* world units added to an object's radius at the top and bottom planes (GitHub #17: slabs of the Tower's
                             * runestone circle vanished half on screen; 3 was enough there). A constant: netplay needs the same value on all sides. */
float g_cull_zoom = 1.0f;   /* 1 / camera zoom (GT_ZOOM, set each frame by gpu_d3d11.c): wider side, top and bottom planes, longer far distance */

/* The in-game "Quit Game?" confirmation: exit the program (the original returns to the title screen, GT_QUIT=title). */
void gt_quit_game(void) {
    const char *q = getenv("GT_QUIT");
    if (q && !_stricmp(q, "title")) return;
    LOG("[rt] Quit Game: exiting\n");
    ExitProcess(0);
}

#ifdef _WIN32
/* The screen's real pixels. Without this a 3840 x 2160 screen at 150 % is 2560 x 1440 for the game and Windows stretches the
 * picture. Before the first window. Looked up by name: Windows before 10 1703 has only the older call. GT_DPI=0: as it was. */
static void dpi_real_pixels(void) {
    const char *e = getenv("GT_DPI");
    if (e && *e == '0') return;
    HMODULE u = GetModuleHandleA("user32.dll");
    BOOL (WINAPI *ctx)(HANDLE) = (BOOL (WINAPI *)(HANDLE))(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    BOOL (WINAPI *old)(void) = (BOOL (WINAPI *)(void))(void *)GetProcAddress(u, "SetProcessDPIAware");
    if (!(ctx && ctx((HANDLE)(LONG_PTR)-4)) && old) old();   /* -4: per monitor, version 2 */
}
#endif

int main(int argc, char **argv) {
    const char *xbe = argc > 1 ? argv[1] : "game/Default.xbe";
#ifdef _WIN32
    if (argc <= 1 && GetFileAttributesA(xbe) == INVALID_FILE_ATTRIBUTES) {   /* installed: run from the exe's folder */
        char dir[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, dir, MAX_PATH);
        while (n && dir[n - 1] != '\\') n--;
        if (n) { dir[n - 1] = 0; SetCurrentDirectoryA(dir); }
    }
#elif defined(__ANDROID__)
    android_start();   /* sdl_plat.c: the app's files folder, log to out/gauntlet.log, window (on the main stack) */
    linux_set_argv(argv);
#else
    if (argc <= 1 && GetFileAttributesA(xbe) == INVALID_FILE_ATTRIBUTES) {   /* installed: run from the exe's folder */
        char dir[MAX_PATH];
        ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 1);
        while (n > 0 && dir[n - 1] != '/') n--;
        if (n > 1) { dir[n - 1] = 0; if (chdir(dir)) {} }
    }
    linux_set_argv(argv);
#endif
    load_settings();
#ifdef _WIN32
    dpi_real_pixels();
#endif
    { void det_init(void); void net_init(void); net_init(); det_init(); }   /* netplay turns deterministic mode on */
#ifdef __ANDROID__
    setenv("GT_SCALE", "3", 0);   /* phone defaults (settings.ini in the files folder overrides) */
    setenv("GT_MSAA", "2", 0);
#endif
    if (getenv("GT_FPS") && atoi(getenv("GT_FPS")) == 30) { g_frame_ms = 34; g_frame_ticks = 2; }
    if (getenv("GT_DRAWDIST")) {
        int d = atoi(getenv("GT_DRAWDIST"));
        if (d >= 100 && d <= 400) g_cull_far = d / 100.0f;
    }
    CreateDirectoryA("out", NULL);
#ifndef _WIN32
    /* installed: gauntlet.sh sends stderr to out/gauntlet.log */
    updater_start();
    crash_handler_install();
    g_missed = fopen("out/missed_targets.txt", "a");
#else
    if (!GetConsoleWindow() && (GetStdHandle(STD_ERROR_HANDLE) == NULL ||
                                GetStdHandle(STD_ERROR_HANDLE) == INVALID_HANDLE_VALUE)) {
        /* installed build (windows subsystem): log to a file; the last run's log stays as gauntlet-previous.log */
        MoveFileExA("out\\gauntlet.log", "out\\gauntlet-previous.log", MOVEFILE_REPLACE_EXISTING);
        freopen("out\\gauntlet.log", "w", stderr);
    }
    updater_start();
    ULONG guarantee = 0x10000;
    SetThreadStackGuarantee(&guarantee);
    AddVectoredExceptionHandler(1, crash_handler);
    g_missed = fopen("out/missed_targets.txt", "a");
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);
    if (getenv("GT_FRAMELOG")) CreateThread(NULL, 0, stall_thread, NULL, 0, NULL);
    if (getenv("GT_PROF")) CreateThread(NULL, 0, prof_thread, NULL, 0, NULL);
    if (getenv("GT_WATCHDOG")) CreateThread(NULL, 0, watchdog, (void *)(uintptr_t)atoi(getenv("GT_WATCHDOG")), 0, NULL);
#endif
    fs_log_saves();
    mem_init();
    kernel_init();
    uint32_t entry = xbe_load(xbe);
    LOG("[rt] g_mem %p, entry %08X, kernel thunk %08X\n", g_mem, entry, g_kernel_thunk);
    /* The kernel calls the XBE entry point with no arguments on the initial thread. */
    sched_create_thread(entry, 0, 0, 0, 0x40000, 0, 0);
    sched_run();
    LOG("[rt] all guest threads exited\n");
    return 0;
}
