/* French and German texts (GT_LANG=fr or de). tools/gt_lang.py makes them from the player's own European disc:
 *   lang/<fr|de>/TEXT/*.ROM       the game's three text files in that language; fs.c lang_path hands them over
 *   lang/<fr|de>/FONTS, STATIC    the big font with the European disc's accents and sharp s
 *   lang/<fr|de>/STRINGS.TXT      "American text <tab> translation" for the texts in the program itself (menus, save windows),
 *                                 the level names and the shop; "@address" as the first field: only the text at that address
 * The last ones are looked up as the game draws: lang_text() takes the text argument of the functions every text goes
 * through (MBFontStringWidth 95970, MBDrawText 95B00, and FixMLineText 1FEB0 / TextMLines 1FF20 / TextHeightMLines 1FFC0,
 * which split a text into lines). What the program does with a text otherwise (file names, comparisons) is not touched.
 * An accent is a character of its own after its letter, codes 4..7, as wide as nothing: lang_mark() puts it over the letter, the
 * way the European program does. Not online: every PC must have the same memory (g_det). */
#include <windows.h>   /* on Linux: its fopen takes backslashes */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

typedef struct { const char *key; uint32_t at, to, one; } LangText;   /* at: guest address or 0; to: the translation in guest memory; one: the same in one line */
static LangText *g_txt;
static uint32_t *g_slot, g_slots;
static int g_lang_on = -1;

const char *lang_code(void) {
    static const char *code; static int known;
    if (!known) { const char *e = getenv("GT_LANG"); code = !e ? NULL : !_stricmp(e, "fr") ? "fr" : !_stricmp(e, "de") ? "de" : NULL; known = 1; }
    return g_det ? NULL : code;
}

static uint32_t hash(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static uint32_t hash_at(uint32_t a) { return a * 2654435761u; }

static LangText *find(uint32_t h, const char *key, uint32_t at) {
    for (uint32_t i = h & (g_slots - 1); g_slot[i]; i = (i + 1) & (g_slots - 1)) {
        LangText *t = &g_txt[g_slot[i] - 1];
        if (key ? t->key && !strcmp(t->key, key) : t->at == at) return t;
    }
    return NULL;
}

static void unescape(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) { s++; *o++ = *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s == 't' ? '\t' : *s; }
        else *o++ = *s;
    }
    *o = 0;
}

static uint32_t guest_copy(const char *s, int one_line, uint32_t *next) {
    uint32_t a = *next;
    size_t n = strlen(s) + 1;
    memcpy(g_mem + a, s, n);
    if (one_line) for (uint8_t *p = g_mem + a; *p; p++) if (*p == '\n') *p = ' ';
    *next = a + (uint32_t)n;
    return a;
}

static uint32_t g_made; enum { MADE_N = 32, MADE_LEN = 128 };   /* texts with a number in them, made on the way: a ring in guest memory */

static void lang_init(void) {
    g_lang_on = 0;
    const char *code = lang_code();
    if (!code) return;
    char path[64];
    snprintf(path, sizeof path, "lang\\%s\\STRINGS.TXT", code);
    FILE *f = fopen(path, "rb");
    if (!f) { LOG("[lang] no %s: the texts stay English\n", path); return; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = len > 0 && len < 1 << 20 ? malloc((size_t)len + 1) : NULL;
    size_t got = buf ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (!buf) return;
    buf[got] = 0;
    int lines = 1;
    for (size_t i = 0; i < got; i++) lines += buf[i] == '\n';
    for (g_slots = 256; g_slots < (uint32_t)lines * 2; ) g_slots *= 2;
    g_txt = calloc((size_t)lines, sizeof *g_txt);
    g_slot = calloc(g_slots, sizeof *g_slot);
    uint32_t next = mem_alloc((uint32_t)got * 2 + MADE_N * MADE_LEN, 16);
    if (!g_txt || !g_slot || !next) { LOG("[lang] no memory for the texts\n"); return; }
    g_made = next;
    next += MADE_N * MADE_LEN;
    int n = 0;
    for (char *l = buf, *e; *l; l = e) {
        e = strchr(l, '\n');
        if (e) *e++ = 0; else e = l + strlen(l);
        char *to = strchr(l, '\t');
        if (!to) continue;
        *to++ = 0;
        unescape(l); unescape(to);
        LangText *t = &g_txt[n];
        if (*l == '@') t->at = (uint32_t)strtoul(l + 1, NULL, 16); else t->key = l;
        uint32_t h = t->key ? hash(l) : hash_at(t->at);
        if (find(h, t->key, t->at)) continue;
        t->to = guest_copy(to, 0, &next);
        t->one = strchr(to, '\n') ? guest_copy(to, 1, &next) : t->to;
        uint32_t i = h & (g_slots - 1);
        while (g_slot[i]) i = (i + 1) & (g_slots - 1);
        g_slot[i] = (uint32_t)++n;
    }
    g_lang_on = 1;
    LOG("[lang] %s: %d texts\n", code, n);
}

/* a: the text a drawing function was called with. Its translation, or a itself. lines: the function knows line ends. */
uint32_t lang_text(uint32_t a, int lines) {
    if (g_lang_on < 0) lang_init();
    if (!g_lang_on || g_det || a < 0x10000 || a >= 0x4000000) return a;
    const char *s = (const char *)g_mem + a;
    if (!*s) return a;
    LangText *t = find(hash_at(a), NULL, a);
    if (!t) t = find(hash(s), s, 0);
    if (t) return lines ? t->to : t->one;
    /* "Level 12" is "Level %d" in the list */
    const char *d = s;
    while (*d && !(*d >= '0' && *d <= '9')) d++;
    if (!*d) return a;
    size_t before = (size_t)(d - s), num = strspn(d, "0123456789"), after = strlen(d + num);
    char key[MADE_LEN];
    if (num > 9 || before + after + 3 > sizeof key) return a;
    memcpy(key, s, before); memcpy(key + before, "%d", 2); memcpy(key + before + 2, d + num, after + 1);
    t = find(hash(key), key, 0);
    if (!t) return a;
    const char *to = (const char *)g_mem + (lines ? t->to : t->one), *in = strstr(to, "%d");
    char out[MADE_LEN];
    if (!in || snprintf(out, sizeof out, "%.*s%.*s%s", (int)(in - to), to, (int)num, d, in + 2) >= (int)sizeof out) return a;
    static int ring;
    uint32_t p = g_made + (uint32_t)(ring++ % MADE_N) * MADE_LEN;
    strcpy((char *)g_mem + p, out);
    return p;
}

/* For our own HUD: a text of the game in the player's language, in one line, as Latin-1 (out). 0: no translation. */
int lang_latin1(const char *en, char *out, int size) {
    static const char kLow[4][6] = { "\xE4\xEB\xEF\xF6\xFC", "\xE1\xE9\xED\xF3\xFA", "\xE0\xE8\xEC\xF2\xF9", "\xE2\xEA\xEE\xF4\xFB" };   /* marks 4 to 7 over a e i o u */
    if (g_lang_on < 0) lang_init();
    if (!g_lang_on || g_det || !*en) return 0;
    LangText *t = find(hash(en), en, 0);
    if (!t) return 0;
    int n = 0;
    for (const uint8_t *s = g_mem + t->one; *s && n < size - 2; s++) {
        if (*s >= 4 && *s <= 7 && n) {
            static const char kV[] = "aeiou"; char c = out[n - 1]; const char *v = strchr(kV, c >= 'A' && c <= 'Z' ? c + 32 : c);
            if (v && *v) out[n - 1] = (char)(kLow[*s - 4][v - kV] - (c >= 'A' && c <= 'Z' ? 32 : 0));
        } else if (*s == 0x0E) { out[n++] = 's'; out[n++] = 's'; }
        else if (*s == 0x0F) out[n++] = (char)0xE7;
        else out[n++] = (char)*s;
    }
    out[n] = 0;
    return 1;
}

int lang_is_mark(uint32_t ch) { return g_lang_on > 0 && ch >= 4 && ch <= 7; }

/* In the drawing loop of MBDrawTexts (95450), at an accent: esp = its frame, line = the text's record (ebx), font (esi), at = the
 * accent in the text (edx). Moves x and y ([esp+14], [esp+2C]) over the letter before it. [esp+10] = how far x goes on after a
 * character: as far as it was moved back. The European program's own sums (951E2 there). */
void lang_mark(uint32_t esp, uint32_t line, uint32_t font, uint32_t at) {
    uint32_t glyphs = RD32(font + 4), before = RD8(at - 1);
    int letter = RD16(glyphs + before * 36 + 0x20), mark = RD16(glyphs + RD8(at) * 36 + 0x20);
    int back = letter - ((letter - mark) >> 1);
    float sx, sy; uint32_t v;
    v = RD32(line + 0x10); memcpy(&sx, &v, 4);
    v = RD32(line + 0x14); memcpy(&sy, &v, 4);
    int up = (int)((float)(int)RD32(font) * sy) >> 2, y = (int)RD32(esp + 0x2C);
    if (before >= 'A' && before <= 'Z') y -= up;
    else if (RD32(font) < 16) y -= up >> 1;   /* the small fonts' letters leave less room above them */
    WR32(esp + 0x2C, (uint32_t)(y - (up >> 1)));
    WR32(esp + 0x10, (uint32_t)back);
    WR32(esp + 0x14, RD32(esp + 0x14) - (uint32_t)(int)((float)back * sx));
}

/* MBDrawText (95B00), its record (rec) filled in: a centred text (x0 = -centre) wider than the screen (512) is made smaller to fit.
 * The level titles grow to a size made for one short word; "La Court du Chateau" ran out on both sides. */
void lang_fit(uint32_t rec, uint32_t str, uint32_t x0) {
    int mid = -(int)x0;
    if (g_lang_on <= 0 || mid <= 0 || mid >= 512) return;
    uint32_t v = RD32(0x141964), font = RD32(0xBA7E60 + (v < 13 ? v : 0) * 4), glyphs = RD32(font + 4);
    float sx, w = 0;
    v = RD32(rec + 0x18); memcpy(&sx, &v, 4);
    for (; RD8(str); str++) {
        uint32_t ch = RD8(str);
        if (lang_is_mark(ch) || ch > 127) continue;
        if (ch == '*' && RD8(str + 1) >= 'A' && RD8(str + 1) <= 'Z') { str++; w += (float)RD32(font); continue; }
        int g = RD16(glyphs + ch * 36 + 0x20);
        w += (float)(g || ch != ' ' ? g : (int)RD32(0x1418D0 + RD32(0x141964) * 4));
    }
    float room = (float)(2 * (mid < 256 ? mid : 512 - mid) - 16);
    w *= sx;
    if (w <= room || room < 32) return;
    for (uint32_t at = rec + 0x14; at <= rec + 0x1C; at += 4) {   /* a letter's width, the step to the next one, its height */
        float f;
        v = RD32(at); memcpy(&f, &v, 4); f *= room / w; memcpy(&v, &f, 4); WR32(at, v);
    }
    WR32(rec + 4, (uint32_t)(mid - (int)(room / 2)));
}
