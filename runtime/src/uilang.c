/* The language of the RECOMP SETTINGS page: GT_UILANG=fr or de, which the launcher's language button writes to settings.ini.
 * Separate from GT_LANG (the game's own voices and texts, which need the European disc). Texts: uilang_tab.h. */
#include <stdlib.h>
#include <string.h>
#include "uilang.h"
#include "uilang_tab.h"

#define N ((int)(sizeof kUiTab / sizeof kUiTab[0]))
static struct { const char *en; char *to; } g_ui_txt[sizeof kUiTab / sizeof kUiTab[0]];

int ui_lang(void) {
    static int lang = -1;
    if (lang < 0) {
        const char *e = getenv("GT_UILANG");
        lang = e && !strcmp(e, "fr") ? 1 : e && !strcmp(e, "de") ? 2 : 0;
    }
    return lang;
}

/* UTF-8 to one byte a letter: the page's code cuts and measures by bytes. Sharp s becomes ss (no glyph for it). */
static char *latin1(const char *s) {
    char *o = (char *)malloc(strlen(s) + 1), *p = o;
    if (!o) return NULL;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 0x80 && *s) {
            c = (unsigned char)((c & 3) << 6 | (*s++ & 0x3F));
            if (c == 0xDF) { *p++ = 's'; c = 's'; }
        }
        *p++ = (char)c;
    }
    *p = 0;
    return o;
}

static int by_en(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

const char *ui_t(const char *en) {
    static int ready;
    int lang = ui_lang();
    if (!lang || !en || !*en) return en;
    if (!ready) {   /* the renderer thread is the only caller */
        for (int i = 0; i < N; i++) { g_ui_txt[i].en = kUiTab[i][0]; g_ui_txt[i].to = latin1(kUiTab[i][lang]); }
        qsort(g_ui_txt, N, sizeof g_ui_txt[0], by_en);
        ready = 1;
    }
    int lo = 0, hi = N - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2, c = strcmp(en, g_ui_txt[m].en);
        if (!c) return g_ui_txt[m].to ? g_ui_txt[m].to : en;
        if (c < 0) hi = m - 1; else lo = m + 1;
    }
    return en;
}
