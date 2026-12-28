/* Achievements: the recomp's own set, with a pop-up (drawn by invui.c) and a sound (mixed by dsound.c).
 *
 * Everything is read from the game's memory once per shown frame; nothing is written to it, so the game, its saves
 * and netplay (same state on every machine) are untouched. What is unlocked is kept in achievements.ini next to
 * settings.ini: one "id=unix time" line per achievement and "kills=N" for the lifetime kill count.
 *
 * Read from the game (addresses as in invui.c / hle.c):
 *   players at BB4F60, stride 6140: joined +E8, character slot +C, level +6108, gold +3668
 *   shards: word at +F38 + slot * 254, OR'd with +366C; bits 1..8 = the eight realm shards, 9 and 10 = the last two
 *   runestones: word at +F3A + slot * 254, OR'd with +366E; bits 0..12
 *   finished levels: one byte per world (0..13) at +3474 + slot * E, one bit per level (PlayersSetWaveFinished 86840)
 *   kills: enemy table BD4D80, stride 394, 64 entries; state +B4 going from 1..7 to 8 (dying)
 *   game mode [BD4D60] = 4010 in a level or the Tower; only then are the values above trusted
 *
 * Cheats: once a cheat or a scripted-input test setting is on in a run, nothing unlocks until the game is started
 * again (a level 99 from "Max level" would otherwise unlock the moment the cheat is switched off).
 *
 * Settings: GT_ACHV=0 no achievements at all, GT_ACHVSND=0 no sound. Test: GT_ACHVTEST=<n>[,<seconds>] shows achievement n's
 * pop-up (with sound) at that time after start (default 5 s) without saving it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "rt.h"
#include "rsettings.h"
#include "achv.h"

uint64_t sched_now_100ns(void);

enum {
    A_CLEAR1, A_CLEAR10, A_CLEAR25,
    A_LV10, A_LV25, A_LV50, A_LV75, A_LV99,
    A_GOLD10K, A_GOLDMAX,
    A_KILL100, A_KILL1000, A_KILL5000,
    A_SHARD1, A_SHARD4, A_SHARD8, A_SHARDALL,
    A_RUNE1, A_RUNE7, A_RUNE13,
    A_COOP2, A_COOP4,
    A_VICTORY,
};
const AchvDef kAchv[ACHV_COUNT] = {
    [A_CLEAR1]    = { "clear1",    "First Steps",          "Finish a level" },
    [A_CLEAR10]   = { "clear10",   "Wayfarer",             "Finish 10 levels with one hero" },
    [A_CLEAR25]   = { "clear25",   "Realm Walker",         "Finish 25 levels with one hero" },
    [A_LV10]      = { "lv10",      "Seasoned",             "Reach level 10" },
    [A_LV25]      = { "lv25",      "Veteran",              "Reach level 25" },
    [A_LV50]      = { "lv50",      "Champion",             "Reach level 50" },
    [A_LV75]      = { "lv75",      "Warlord",              "Reach level 75" },
    [A_LV99]      = { "lv99",      "Living Legend",        "Reach level 99" },
    [A_GOLD10K]   = { "gold10k",   "Heavy Purse",          "Carry 10,000 gold" },
    [A_GOLDMAX]   = { "goldmax",   "Dragon's Hoard",       "Carry 99,999 gold" },
    [A_KILL100]   = { "kill100",   "Monster Hunter",       "Defeat 100 enemies" },
    [A_KILL1000]  = { "kill1000",  "Slayer",               "Defeat 1,000 enemies" },
    [A_KILL5000]  = { "kill5000",  "Bane of the Horde",    "Defeat 5,000 enemies" },
    [A_SHARD1]    = { "shard1",    "Shard Bearer",         "Win a shard from a realm's guardian" },
    [A_SHARD4]    = { "shard4",    "Shard Collector",      "Hold four shards" },
    [A_SHARD8]    = { "shard8",    "Eight Realms Freed",   "Hold the shards of all eight realms" },
    [A_SHARDALL]  = { "shardall",  "The Window Restored",  "Hold every shard" },
    [A_RUNE1]     = { "rune1",     "Rune Finder",          "Find a runestone" },
    [A_RUNE7]     = { "rune7",     "Rune Seeker",          "Find seven runestones" },
    [A_RUNE13]    = { "rune13",    "Thirteen Stones",      "Find all thirteen runestones" },
    [A_COOP2]     = { "coop2",     "Shoulder to Shoulder", "Play a level with another hero" },
    [A_COOP4]     = { "coop4",     "Full Party",           "Play a level with four heroes" },
    [A_VICTORY]   = { "victory",   "Dark Legacy",          "See the victory ending" },
};

#define ACHV_FILE "achievements.ini"
#define POP_SECS 5.5f
#define POP_SECS_QUEUED 3.5f   /* shorter while more are waiting */

static struct {
    int loaded;
    int64_t when[ACHV_COUNT];   /* unix time of the unlock, 0 = locked */
    unsigned kills, kills_saved;
    int queue[ACHV_COUNT + 4], qn;   /* pop-ups waiting; queue[0] is on screen */
    uint64_t pop_t0;                 /* sched time queue[0] came up, 0 = not started */
    int tainted;                     /* a cheat was on in this run */
    uint64_t save_due;
} g;

static volatile int g_snd_gen;   /* counted up to start the unlock sound (read by the mixer thread) */

static int on_setting(const char *key) {   /* default on; "0" = off */
    const char *e = getenv(key);
    return !(e && e[0] == '0');
}

static void load(void) {
    g.loaded = 1;
    FILE *f = fopen(ACHV_FILE, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        long long v = atoll(eq + 1);
        if (!strcmp(line, "kills")) { g.kills = g.kills_saved = (unsigned)(v < 0 ? 0 : v); continue; }
        for (int i = 0; i < ACHV_COUNT; i++)
            if (!strcmp(line, kAchv[i].id)) g.when[i] = v > 0 ? v : 1;
    }
    fclose(f);
    LOG("[achv] %d of %d unlocked, %u kills\n", achv_unlocked_count(), ACHV_COUNT, g.kills);
}

static void save(void) {
    FILE *f = fopen(ACHV_FILE ".tmp", "w");
    if (!f) { LOG("[achv] cannot write %s\n", ACHV_FILE); return; }
    fprintf(f, "[achievements]\n");
    for (int i = 0; i < ACHV_COUNT; i++)
        if (g.when[i]) fprintf(f, "%s=%lld\n", kAchv[i].id, (long long)g.when[i]);
    fprintf(f, "kills=%u\n", g.kills);
    fclose(f);
    remove(ACHV_FILE);
    if (rename(ACHV_FILE ".tmp", ACHV_FILE)) LOG("[achv] cannot replace %s\n", ACHV_FILE);
    g.kills_saved = g.kills;
}

int achv_unlocked(int i) {
    if (!g.loaded) load();
    return i >= 0 && i < ACHV_COUNT && g.when[i] != 0;
}
int achv_unlocked_count(void) {
    int n = 0;
    for (int i = 0; i < ACHV_COUNT; i++) n += achv_unlocked(i);
    return n;
}

static void enqueue(int i) {
    if (g.qn < (int)(sizeof g.queue / sizeof g.queue[0])) g.queue[g.qn++] = i;
}
void achv_preview(int i) {
    if (i < 0 || i >= ACHV_COUNT) return;
    if (g.qn && g.queue[g.qn - 1] == i) return;   /* a held button does not stack the same one */
    if (g.qn >= 3) return;
    enqueue(i);
}

static void unlock(int i) {
    if (g.when[i]) return;
    g.when[i] = (int64_t)time(NULL);
    if (g.when[i] <= 0) g.when[i] = 1;
    LOG("[achv] unlocked %s (%s)\n", kAchv[i].id, kAchv[i].name);
    save();
    enqueue(i);
}

/* A cheat or test setting that changes what the conditions read. Not GT_FULLLEVELS (levels as for 4 players): it only makes the game harder. */
static int cheats_on(void) {
    static const char *const keys[] = { "GT_GOD", "GT_MAXLEVEL", "GT_GOLD", "GT_CRYSTALS", "GT_SHARDS", "GT_RUNES",
                                        "GT_UNLOCK", "GT_BOSSHP", "GT_POWERUPS", "GT_SKIPCLOUD9", "GT_INPUT" };
    static int gen, on;
    if (gen != g_rs_gen) {
        gen = g_rs_gen; on = 0;
        for (int k = 0; k < (int)(sizeof keys / sizeof keys[0]); k++) {
            const char *e = getenv(keys[k]);
            if (e && e[0] && strcmp(e, "0")) on = 1;
        }
    }
    return on;
}

static int bits16(uint32_t v) { int n = 0; for (v &= 0xFFFFu; v; v &= v - 1) n++; return n; }

void achv_movie(uint32_t id) {
    if (!g.loaded) load();
    if (id != 0x2C || !on_setting("GT_ACHV") || g.tainted || cheats_on()) return;
    unlock(A_VICTORY);
}

void achv_tick(void) {
    if (!g.loaded) load();
    uint64_t now = sched_now_100ns();
    {   /* GT_ACHVTEST=<n>[,<seconds>] (test): that achievement's pop-up once, at that game time (5 s) */
        static int test = -2; static uint64_t at;
        if (test == -2) {
            const char *e = getenv("GT_ACHVTEST"), *c = e ? strchr(e, ',') : NULL;
            test = e && *e ? atoi(e) : -1;
            at = (uint64_t)((c ? atof(c + 1) : 5.0) * 1e7);
        }
        if (test >= 0 && now > at) { achv_preview(test); test = -1; }
    }
    if (!on_setting("GT_ACHV")) return;
    if (cheats_on()) {
        if (!g.tainted) LOG("[achv] a cheat is on: no unlocks until the game is started again\n");
        g.tainted = 1;
    }
    static uint8_t prev[64];   /* enemy states of the last frame (kills) */
    if (g.tainted || RD32(0xBD4D60u) != 0x4010u) { memset(prev, 0, sizeof prev); return; }

    int joined = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t p = 0xBB4F60u + (uint32_t)i * 0x6140u;
        if (!RD32(p + 0xE8)) continue;
        uint32_t slot = RD32(p + 0xC);
        int lv = (int32_t)RD32(p + 0x6108);
        if (slot > 15 || lv < 1 || lv > 99) continue;   /* not a loaded hero */
        joined++;
        if (lv >= 10) unlock(A_LV10);
        if (lv >= 25) unlock(A_LV25);
        if (lv >= 50) unlock(A_LV50);
        if (lv >= 75) unlock(A_LV75);
        if (lv >= 99) unlock(A_LV99);
        uint32_t gold = RD32(p + 0x3668);
        if (gold <= 99999) {
            if (gold >= 10000) unlock(A_GOLD10K);
            if (gold >= 99999) unlock(A_GOLDMAX);
        }
        uint32_t sh = (RD16(p + 0xF38 + slot * 0x254) | RD16(p + 0x366C)) & 0x7FEu;
        if (sh) unlock(A_SHARD1);
        if (bits16(sh) >= 4) unlock(A_SHARD4);
        if ((sh & 0x1FEu) == 0x1FEu) unlock(A_SHARD8);
        if (sh == 0x7FEu) unlock(A_SHARDALL);
        int ru = bits16((RD16(p + 0xF3A + slot * 0x254) | RD16(p + 0x366E)) & 0x1FFFu);
        if (ru >= 1) unlock(A_RUNE1);
        if (ru >= 7) unlock(A_RUNE7);
        if (ru >= 13) unlock(A_RUNE13);
        int cleared = 0;
        for (uint32_t w = 0; w < 14; w++) cleared += bits16(g_mem[p + 0x3474 + slot * 0xE + w]);
        if (cleared >= 1) unlock(A_CLEAR1);
        if (cleared >= 10) unlock(A_CLEAR10);
        if (cleared >= 25) unlock(A_CLEAR25);
    }

    int enemies = 0;
    for (int i = 0; i < 64; i++) {
        uint32_t en = 0xBD4D80u + (uint32_t)i * 0x394u;
        uint32_t t = RD32(en), st = t && t != 0xFFFFFFFFu ? RD32(en + 0xB4u) : 0;
        if (st >= 1 && st <= 8) enemies++;
        if (st == 8 && prev[i] >= 1 && prev[i] <= 7 && joined) g.kills++;
        prev[i] = (uint8_t)(st < 255 ? st : 0);
    }
    if (g.kills >= 100) unlock(A_KILL100);
    if (g.kills >= 1000) unlock(A_KILL1000);
    if (g.kills >= 5000) unlock(A_KILL5000);
    if (enemies) {   /* a level with enemies, not the Tower */
        if (joined >= 2) unlock(A_COOP2);
        if (joined >= 4) unlock(A_COOP4);
    }
    if (g.kills != g.kills_saved && now >= g.save_due) { save(); g.save_due = now + 300000000; }   /* at most every 30 s */
}

int achv_popup(const AchvDef **def, float *t, float *total) {
    if (!g.qn) return 0;
    uint64_t now = sched_now_100ns();
    if (!g.pop_t0) {
        g.pop_t0 = now;
        if (on_setting("GT_ACHVSND")) g_snd_gen++;
    }
    float dur = g.qn > 1 ? POP_SECS_QUEUED : POP_SECS;
    float el = (float)(now - g.pop_t0) / 1e7f;
    if (el >= dur) {
        memmove(g.queue, g.queue + 1, sizeof(int) * (size_t)(--g.qn));
        g.pop_t0 = 0;
        return 0;   /* one frame without a pop-up, then the next one starts */
    }
    *def = &kAchv[g.queue[0]]; *t = el; *total = dur;
    return 1;
}

/* The unlock sound, made here (no file): a rising four-note bell chord with a high shimmer, 2.2 s. */
#define SND_RATE 48000
#define SND_FRAMES (SND_RATE * 22 / 10)
static float bell(float t, float f, float tau) {
    if (t < 0) return 0;
    const float w = 6.2831853f * f * t;
    float att = t < 0.004f ? t / 0.004f : 1.0f;
    return att * (sinf(w) * expf(-t / tau) + 0.45f * sinf(2.0f * w) * expf(-t / (tau * 0.55f)) +
                  0.22f * sinf(3.01f * w) * expf(-t / (tau * 0.30f)));
}
void achv_mix(float *out, int n, float gain) {
    static int s_pos = -1, s_gen;   /* the mixer's own place in the sound */
    int gen = g_snd_gen;
    if (gen != s_gen) { s_gen = gen; s_pos = 0; }
    int pos = s_pos;
    if (pos < 0) return;
    static const float freq[5] = { 587.33f, 739.99f, 880.00f, 1174.66f, 2349.32f };   /* D5 F#5 A5 D6, D7 shimmer */
    static const float at[5]   = { 0.00f, 0.09f, 0.18f, 0.27f, 0.36f };
    static const float tau[5]  = { 0.40f, 0.40f, 0.45f, 0.70f, 0.35f };
    static const float amp[5]  = { 0.11f, 0.11f, 0.12f, 0.14f, 0.04f };
    static const float pan[5]  = { 0.35f, 0.65f, 0.40f, 0.50f, 0.60f };
    for (int i = 0; i < n && pos < SND_FRAMES; i++, pos++) {
        float t = (float)pos / SND_RATE, l = 0, r = 0;
        for (int k = 0; k < 5; k++) {
            float s = bell(t - at[k], freq[k], tau[k]) * amp[k];
            l += s * (1.0f - pan[k]); r += s * pan[k];
        }
        float fade = pos > SND_FRAMES - 4800 ? (float)(SND_FRAMES - pos) / 4800.0f : 1.0f;   /* no click at the end */
        out[2 * i] += l * 2.0f * fade * gain;
        out[2 * i + 1] += r * 2.0f * fade * gain;
    }
    s_pos = pos >= SND_FRAMES ? -1 : pos;
}
