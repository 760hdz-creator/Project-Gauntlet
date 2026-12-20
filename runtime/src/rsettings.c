/* Live settings for the in-game RECOMP SETTINGS page (invui.c).
 *
 * The launcher writes settings.ini [settings]; at start main.c turns its GT_* keys into environment variables, and
 * each feature reads its variable with getenv. rs_set() changes a variable while the game runs: it updates the
 * environment, writes the key to settings.ini (same format as the launcher's IniSet: KEY=value in [settings], the
 * key removed for the default) and bumps g_rs_gen. A feature that may change live keeps the generation it read
 * and reads again when g_rs_gen differs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "rsettings.h"
#ifdef _WIN32
#include <windows.h>
#endif

void dsound_volumes(void);   /* dsound.c: reads the volume mixer settings again */

int g_rs_gen = 1;

static void env_set(const char *key, const char *val) {
#ifdef _WIN32
    _putenv_s(key, val);   /* "" removes it */
#else
    if (val[0]) setenv(key, val, 1); else unsetenv(key);
#endif
}

/* settings.ini as 8-bit text (malloc, 0-terminated; NULL when missing or empty). A file saved as UTF-16 (Windows
 * keeps that format once a file has its byte order mark: Notepad "Unicode", PowerShell Out-File) is converted: read
 * as bytes it ended at its first 0 byte, and the first setting changed in game wiped every other line. The game
 * writes it back as 8-bit text, which the launcher (WritePrivateProfileString) and the game both read. */
static char *ini_text(size_t *n_out) {
    FILE *f = fopen("settings.ini", "rb");
    char *old = NULL; size_t n = 0;
    if (f) {
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
        if (len > 0 && len < (1 << 20)) { old = malloc((size_t)len + 2); n = fread(old, 1, (size_t)len, f); old[n] = old[n + 1] = 0; }
        fclose(f);
    }
    if (old && n >= 2 && (uint8_t)old[0] == 0xFF && (uint8_t)old[1] == 0xFE) {
        size_t units = (n - 2) / 2;
        char *t = malloc(units * 3 + 1); size_t o = 0;
#ifdef _WIN32
        if (units) o = (size_t)WideCharToMultiByte(CP_ACP, 0, (const wchar_t *)(old + 2), (int)units, t, (int)(units * 3), NULL, NULL);
#else
        for (size_t i = 0; i < units; i++) {   /* UTF-8 (surrogate pairs are not expected in a settings file) */
            unsigned u = (uint8_t)old[2 + 2 * i] | ((unsigned)(uint8_t)old[3 + 2 * i] << 8);
            if (u < 0x80) t[o++] = (char)u;
            else if (u < 0x800) { t[o++] = (char)(0xC0 | (u >> 6)); t[o++] = (char)(0x80 | (u & 63)); }
            else { t[o++] = (char)(0xE0 | (u >> 12)); t[o++] = (char)(0x80 | ((u >> 6) & 63)); t[o++] = (char)(0x80 | (u & 63)); }
        }
#endif
        t[o] = 0; free(old); old = t; n = o;
    } else if (old && n >= 3 && (uint8_t)old[0] == 0xEF && (uint8_t)old[1] == 0xBB && (uint8_t)old[2] == 0xBF) {
        memmove(old, old + 3, n - 3 + 1); n -= 3;   /* UTF-8 mark: "[settings]" must start its line */
    }
    if (n_out) *n_out = n;
    return old;
}

/* settings.ini: replace or add KEY=val in [settings]; val "" removes the line. The rest of the file is kept as is. */
static void ini_write(const char *key, const char *val) {
    size_t n = 0;
    char *old = ini_text(&n);
    FILE *f;
    size_t cap = n + strlen(key) + strlen(val) + 64;
    char *out = malloc(cap); size_t o = 0;
    int in_settings = 0, done = 0, saw_section = 0;
    const char *eol = (old && strstr(old, "\r\n")) ? "\r\n" : "\n";
    size_t klen = strlen(key);
    const char *p = old ? old : "";
    while (*p) {
        const char *e = strchr(p, '\n'); size_t L = e ? (size_t)(e - p + 1) : strlen(p);
        const char *q = p; while (*q == ' ' || *q == '\t') q++;
        if (*q == '[') {
            if (in_settings && !done && val[0]) { o += (size_t)snprintf(out + o, cap - o, "%s=%s%s", key, val, eol); done = 1; }
            in_settings = !strncmp(q, "[settings]", 10); saw_section |= in_settings;
        } else if (in_settings && !strncmp(q, key, klen) && (q[klen] == '=' || q[klen] == ' ')) {
            if (!done && val[0]) o += (size_t)snprintf(out + o, cap - o, "%s=%s%s", key, val, eol);
            done = 1; p += L; continue;
        }
        memcpy(out + o, p, L); o += L; p += L;
    }
    if (!done && val[0]) {
        if (o && out[o - 1] != '\n') o += (size_t)snprintf(out + o, cap - o, "%s", eol);
        if (!saw_section) o += (size_t)snprintf(out + o, cap - o, "[settings]%s", eol);
        else if (!in_settings) o += (size_t)snprintf(out + o, cap - o, "[settings]%s", eol);   /* section ended earlier */
        o += (size_t)snprintf(out + o, cap - o, "%s=%s%s", key, val, eol);
    }
    f = fopen("settings.ini", "wb");
    if (f) { fwrite(out, 1, o, f); fclose(f); }
    else LOG("[rs] cannot write settings.ini\n");
    free(out); free(old);
}

const char *rs_get(const char *key) {
    const char *v = getenv(key);
    return v ? v : "";
}

void rs_set(const char *key, const char *val) {
    env_set(key, val);
    ini_write(key, val);
    g_rs_gen++;
    if (!strncmp(key, "GT_VOL", 6) || !strncmp(key, "GT_HDA", 6)) dsound_volumes();   /* volumes, HD audio */
    LOG("[rs] %s=%s\n", key, val);
}

/* settings.ini value of `key` in [section] (the launcher's own keys, e.g. [launcher] HdFolder); "" when missing */
void rs_ini_get(const char *section, const char *key, char *out, size_t cap) {
    out[0] = 0;
    char *text = ini_text(NULL);
    if (!text) return;
    char want[64];
    snprintf(want, sizeof want, "[%s]", section);
    int in = 0; size_t klen = strlen(key);
    for (char *line = text; *line; ) {
        char *e = strchr(line, '\n'), *next = e ? e + 1 : line + strlen(line);
        char *q = line; while (*q == ' ' || *q == '\t') q++;
        if (*q == '[') in = !strncmp(q, want, strlen(want));
        else if (in && !strncmp(q, key, klen) && q[klen] == '=') {
            char *v = q + klen + 1; size_t n = strcspn(v, "\r\n");
            if (n >= cap) n = cap - 1;
            memcpy(out, v, n); out[n] = 0;
            break;
        }
        line = next;
    }
    free(text);
}
