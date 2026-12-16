/* Bug report key: F12 saves bug_<date>_<time>.zip on the player's Desktop (easy to find and to drag into an issue;
 * out/bugreports when there is no Desktop folder, as on Android) with
 *   screenshot.png  the picture on screen (at most 1920 wide)
 *   report.txt      version, level, every player's position, settings
 *   gauntlet.log    the game's log of this run (the installed game writes one)
 * The player attaches that one file to an issue. The PC's user name is replaced by "user" in the texts.
 * The renderer (gpu_d3d11.c) asks bugrep_key() once per frame and hands the back buffer to bugrep_save().
 * The PNG and the zip are stored (not compressed): no library needed, the same code on every OS. */
#include <windows.h>
#ifdef _WIN32
#include <shlobj.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt.h"

#ifndef GT_VERSION
#define GT_VERSION "dev build"
#endif
#ifdef _WIN32
#define ENVIRON _environ
#else
extern char **environ;
#define ENVIRON environ
#endif

uint64_t sched_now_100ns(void);
int net_active(void);
extern char g_gpu_names[4][96];
extern char g_level_file[16];

char g_bugrep_toast[96];          /* shown by invui.c until g_bugrep_toast_until (sched_now_100ns time) */
uint64_t g_bugrep_toast_until;

/* 1 on the frame F12 goes down while our window has focus */
int bugrep_key(void) {
    static int prev;
    int down = (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
    if (down) {
        DWORD pid = 0;
        HWND f = GetForegroundWindow();
        if (f) GetWindowThreadProcessId(f, &pid);
        if (!f || pid != GetCurrentProcessId()) down = 0;
    }
    int hit = down && !prev;
    prev = down;
    static int at = -1, calls;   /* GT_BUGREP=N (test): a report at frame N without the key */
    if (at < 0) { const char *e = getenv("GT_BUGREP"); at = e ? atoi(e) : 0; }
    if (at > 0 && ++calls == at) hit = 1;
    return hit;
}

typedef struct { uint8_t *p; size_t n, cap; } Buf;
static void put(Buf *b, const void *d, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = (b->n + n) * 2 + 4096;
        uint8_t *q = realloc(b->p, cap);
        if (!q) return;
        b->p = q; b->cap = cap;
    }
    memcpy(b->p + b->n, d, n); b->n += n;
}
static void put16(Buf *b, uint32_t v) { uint8_t d[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; put(b, d, 2); }
static void put32(Buf *b, uint32_t v) { uint8_t d[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; put(b, d, 4); }
static void put32be(Buf *b, uint32_t v) { uint8_t d[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; put(b, d, 4); }

static uint32_t crc32_of(uint32_t crc, const uint8_t *d, size_t n) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; }
    crc = ~crc;
    while (n--) crc = t[(crc ^ *d++) & 255] ^ (crc >> 8);
    return ~crc;
}

static void png_chunk(Buf *o, const char *type, const uint8_t *d, size_t n) {
    put32be(o, (uint32_t)n);
    size_t at = o->n;
    put(o, type, 4);
    if (n) put(o, d, n);
    if (o->n == at + 4 + n) put32be(o, crc32_of(0, o->p + at, 4 + n));
}

/* 8-bit RGB PNG of a BGRA / RGBA picture, made smaller by a whole factor until it is at most 1920 wide */
static void png_make(Buf *o, const uint8_t *px, int w, int h, int pitch, int rgba) {
    int k = (w + 1919) / 1920;
    if (k < 1) k = 1;
    int ow = w / k, oh = h / k;
    if (ow < 1 || oh < 1) return;
    size_t row = 1 + (size_t)ow * 3, raw_n = row * oh;
    uint8_t *raw = malloc(raw_n);
    if (!raw) return;
    for (int y = 0; y < oh; y++) {
        uint8_t *r = raw + row * y;
        *r++ = 0;   /* filter: none */
        for (int x = 0; x < ow; x++) {
            uint32_t s[3] = {0, 0, 0};
            for (int j = 0; j < k; j++) {
                const uint8_t *q = px + (size_t)(y * k + j) * pitch + (size_t)x * k * 4;
                for (int i = 0; i < k; i++, q += 4) { s[0] += q[0]; s[1] += q[1]; s[2] += q[2]; }
            }
            uint32_t n = (uint32_t)(k * k);
            r[rgba ? 0 : 2] = (uint8_t)(s[0] / n); r[1] = (uint8_t)(s[1] / n); r[rgba ? 2 : 0] = (uint8_t)(s[2] / n);
            r += 3;
        }
    }
    Buf z = {0};   /* zlib stream of stored blocks */
    put(&z, "\x78\x01", 2);
    uint32_t a = 1, b = 0;
    for (size_t at = 0; at < raw_n; ) {
        size_t n = raw_n - at > 65535 ? 65535 : raw_n - at;
        uint8_t last = at + n == raw_n;
        put(&z, &last, 1); put16(&z, (uint32_t)n); put16(&z, ~(uint32_t)n);
        put(&z, raw + at, n);
        for (size_t i = 0; i < n; ) {   /* adler32, 5552 bytes between the modulo steps */
            size_t e = i + 5552 < n ? i + 5552 : n;
            for (; i < e; i++) { a += raw[at + i]; b += a; }
            a %= 65521; b %= 65521;
        }
        at += n;
    }
    put32be(&z, b << 16 | a);
    free(raw);
    Buf ih = {0};
    put32be(&ih, (uint32_t)ow); put32be(&ih, (uint32_t)oh);
    put(&ih, "\x08\x02\x00\x00\x00", 5);   /* 8 bits, RGB */
    put(o, "\x89PNG\r\n\x1a\n", 8);
    png_chunk(o, "IHDR", ih.p, ih.n);
    png_chunk(o, "IDAT", z.p, z.n);
    png_chunk(o, "IEND", NULL, 0);
    free(ih.p); free(z.p);
}

/* the PC's user name (in paths) does not leave the PC: replaced by "user", same length not needed */
static void scrub(Buf *b) {
    const char *u = getenv("USERNAME");
    if (!u || !*u) u = getenv("USER");
    size_t ul = u ? strlen(u) : 0;
    if (ul < 3 || b->n < ul) return;
    Buf o = {0};
    size_t i = 0, from = 0;
    while (i + ul <= b->n) {
        size_t j = 0;
        while (j < ul && (b->p[i + j] | 0x20) == ((uint8_t)u[j] | 0x20)) j++;
        if (j == ul) { put(&o, b->p + from, i - from); put(&o, "user", 4); i += ul; from = i; }
        else i++;
    }
    if (!from) { free(o.p); return; }
    put(&o, b->p + from, b->n - from);
    free(b->p);
    *b = o;
}

static float rdf(uint32_t va) { uint32_t w = RD32(va); float f; memcpy(&f, &w, 4); return f; }
static void addf(Buf *b, const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 1) n = sizeof line - 1;
    if (n > 0) put(b, line, (size_t)n);
}

static void report_make(Buf *b, const char *stamp, unsigned frame, int w, int h) {
#ifdef __ANDROID__
    const char *os = "Android";
#elif defined(_WIN32)
    const char *os = "Windows";
#else
    const char *os = "Linux";
#endif
    addf(b, "Project Gauntlet bug report\r\n");
    addf(b, "version   %s (%s)\r\n", GT_VERSION, os);
    addf(b, "saved     %s\r\n", stamp);
    addf(b, "frame     %u, %.1f s after start, window picture %dx%d\r\n", frame, sched_now_100ns() / 1e7, w, h);
    for (int i = 0; i < 4; i++) if (g_gpu_names[i][0]) addf(b, "gpu %d     %s\r\n", i + 1, g_gpu_names[i]);
    addf(b, "online    %s\r\n", net_active() ? "yes (netplay)" : "no");
    addf(b, "\r\nlevel     %s, game mode %04X%s\r\n", g_level_file[0] ? g_level_file : "none loaded",
         RD32(0xBD4D60u), RD32(0x1343A8u) ? ", paused" : "");
    /* players 0xBB4F60, stride 0x6140: joined +0xE8, position +0x44 (x, y up, z; relative to the object at +0xA28,
     * a moving floor), floor height +0xA18, health +0x3658, character level +0x6108 */
    for (int i = 0; i < 4; i++) {
        uint32_t p = 0xBB4F60u + (uint32_t)i * 0x6140u;
        if (!RD32(p + 0xE8)) continue;
        addf(b, "player %d  x %.2f  y %.2f  z %.2f  floor %.2f  on object %08X  health %.0f  level %u\r\n", i + 1,
             rdf(p + 0x44), rdf(p + 0x48), rdf(p + 0x4C), rdf(p + 0xA18), RD32(p + 0xA28), rdf(p + 0x3658), RD32(p + 0x6108));
    }
    int ne = 0;   /* enemy slots (0xBD4D80, stride 0x394): non-zero state */
    for (int k = 0; k < 64; k++) ne += RD32(0xBD4D80u + (uint32_t)k * 0x394u) != 0;
    addf(b, "enemies   %d\r\n", ne);
    addf(b, "\r\nsettings (GT_ variables; none = all defaults)\r\n");
    for (char **e = ENVIRON; e && *e; e++)
        if (!strncmp(*e, "GT_", 3)) addf(b, "  %s\r\n", *e);
}

/* the last 4 MB of the log file, if this run writes one */
static void log_read(Buf *b) {
    fflush(stderr);
    FILE *f = fopen("out/gauntlet.log", "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f), from = n > (4 << 20) ? n - (4 << 20) : 0;
    fseek(f, from, SEEK_SET);
    if (n > from) {
        uint8_t *d = malloc((size_t)(n - from));
        if (d) { put(b, d, fread(d, 1, (size_t)(n - from), f)); free(d); }
    }
    fclose(f);
}

typedef struct { const char *name; Buf *d; uint32_t crc, at; } Entry;
static void zip_write(FILE *f, Entry *e, int n, uint32_t dos_time, uint32_t dos_date) {
    Buf dir = {0};
    uint32_t at = 0;
    int kept = 0;
    for (int i = 0; i < n; i++) {
        if (!e[i].d->n) continue;
        Buf h = {0};
        uint32_t nl = (uint32_t)strlen(e[i].name), sz = (uint32_t)e[i].d->n;
        e[i].crc = crc32_of(0, e[i].d->p, sz); e[i].at = at;
        put32(&h, 0x04034B50u); put16(&h, 20); put16(&h, 0); put16(&h, 0); put16(&h, dos_time); put16(&h, dos_date);
        put32(&h, e[i].crc); put32(&h, sz); put32(&h, sz); put16(&h, nl); put16(&h, 0); put(&h, e[i].name, nl);
        fwrite(h.p, 1, h.n, f); fwrite(e[i].d->p, 1, sz, f);
        at += (uint32_t)h.n + sz;
        free(h.p);
        put32(&dir, 0x02014B50u); put16(&dir, 20); put16(&dir, 20); put16(&dir, 0); put16(&dir, 0);
        put16(&dir, dos_time); put16(&dir, dos_date); put32(&dir, e[i].crc); put32(&dir, sz); put32(&dir, sz);
        put16(&dir, nl); put16(&dir, 0); put16(&dir, 0); put16(&dir, 0); put16(&dir, 0); put32(&dir, 0); put32(&dir, e[i].at);
        put(&dir, e[i].name, nl);
        kept++;
    }
    Buf end = {0};
    put32(&end, 0x06054B50u); put16(&end, 0); put16(&end, 0); put16(&end, (uint32_t)kept); put16(&end, (uint32_t)kept);
    put32(&end, (uint32_t)dir.n); put32(&end, at); put16(&end, 0);
    fwrite(dir.p, 1, dir.n, f); fwrite(end.p, 1, end.n, f);
    free(dir.p); free(end.p);
}

/* The zip's file: on the Desktop (Windows: the real folder, also when OneDrive moved it; Linux: ~/Desktop if it is
 * there), else out/bugreports. where = how the on-screen note names the place: no full path, it holds the user name
 * and the note can be in the next screenshot. */
static FILE *report_open(const char *name, const char **where) {
    FILE *f = NULL;
    *where = "on your Desktop";
#ifdef _WIN32
    wchar_t d[MAX_PATH], w[MAX_PATH + 64];
    if (SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, d) == S_OK) {
        swprintf(w, MAX_PATH + 64, L"%ls\\%hs", d, name);
        f = _wfopen(w, L"wb");
    }
#elif !defined(__ANDROID__)
    const char *home = getenv("HOME");
    char p[512];
    if (home && snprintf(p, sizeof p, "%s/Desktop/%s", home, name) < (int)sizeof p) f = fopen(p, "wb");
#endif
    if (f) return f;
    char p2[96];
    CreateDirectoryA("out", NULL);
    CreateDirectoryA("out/bugreports", NULL);
    snprintf(p2, sizeof p2, "out/bugreports/%s", name);
    *where = "in out/bugreports";
    return fopen(p2, "wb");
}

/* px: the picture on screen, 4 bytes per pixel (BGRA, or RGBA with rgba = 1); NULL = no picture in the report */
void bugrep_save(const uint8_t *px, int w, int h, int pitch, int rgba, unsigned frame) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char stamp[32] = "00000000_000000", path[64];
    const char *where = "";
    if (tm) strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", tm);
    snprintf(path, sizeof path, "bug_%s.zip", stamp);
    Buf png = {0}, rep = {0}, lg = {0};
    if (px) png_make(&png, px, w, h, pitch, rgba);
    report_make(&rep, stamp, frame, w, h);
    scrub(&rep);
    LOG("[bug] F12: report %s (level %s, frame %u)\n", path, g_level_file, frame);
    log_read(&lg);
    scrub(&lg);
    FILE *f = report_open(path, &where);
    if (f) {
        Entry e[3] = {{"screenshot.png", &png, 0, 0}, {"report.txt", &rep, 0, 0}, {"gauntlet.log", &lg, 0, 0}};
        uint32_t dt = 0, dd = 33;   /* 1980-01-01 when the clock is unknown */
        if (tm) { dt = (uint32_t)(tm->tm_hour << 11 | tm->tm_min << 5 | tm->tm_sec / 2);
                  dd = (uint32_t)((tm->tm_year - 80) << 9 | (tm->tm_mon + 1) << 5 | tm->tm_mday); }
        zip_write(f, e, 3, dt, dd);
        fclose(f);
        snprintf(g_bugrep_toast, sizeof g_bugrep_toast, "Bug report saved %s: %s", where, path);
        LOG("[bug] saved %s\n", where);
    } else {
        LOG("[bug] cannot write %s\n", path);
        snprintf(g_bugrep_toast, sizeof g_bugrep_toast, "Bug report: cannot write %s", path);
    }
    g_bugrep_toast_until = sched_now_100ns() + 50000000;   /* 5 s */
    free(png.p); free(rep.p); free(lg.p);
}
