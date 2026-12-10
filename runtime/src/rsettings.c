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

int g_rs_gen = 1;

static void env_set(const char *key, const char *val) {
#ifdef _WIN32
    _putenv_s(key, val);   /* "" removes it */
#else
    if (val[0]) setenv(key, val, 1); else unsetenv(key);
#endif
}

/* settings.ini: replace or add KEY=val in [settings]; val "" removes the line. The rest of the file is kept as is. */
static void ini_write(const char *key, const char *val) {
    FILE *f = fopen("settings.ini", "rb");
    char *old = NULL; size_t n = 0;
    if (f) {
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
        if (len > 0 && len < (1 << 20)) { old = malloc((size_t)len + 1); n = fread(old, 1, (size_t)len, f); old[n] = 0; }
        fclose(f);
    }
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
    LOG("[rs] %s=%s\n", key, val);
}

/* settings.ini value of `key` in [section] (the launcher's own keys, e.g. [launcher] HdFolder); "" when missing */
void rs_ini_get(const char *section, const char *key, char *out, size_t cap) {
    out[0] = 0;
    FILE *f = fopen("settings.ini", "rb");
    if (!f) return;
    char line[1024], want[64];
    snprintf(want, sizeof want, "[%s]", section);
    int in = 0; size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        char *q = line; while (*q == ' ' || *q == '\t') q++;
        if (*q == '[') { in = !strncmp(q, want, strlen(want)); continue; }
        if (in && !strncmp(q, key, klen) && q[klen] == '=') {
            char *v = q + klen + 1; size_t n = strcspn(v, "\r\n");
            if (n >= cap) n = cap - 1;
            memcpy(out, v, n); out[n] = 0;
            break;
        }
    }
    fclose(f);
}
