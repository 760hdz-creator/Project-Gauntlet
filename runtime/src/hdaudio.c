/* HD audio. The pack (tools/hdaudio/pack.py) holds finished 48 kHz versions of the bank sounds and the music.
 *
 * The game never notices: dsound.c keeps running its own mixer for every voice, so positions, status and timing stay exactly
 * as they are, and this file only decides what is heard. A bank sound is known by a hash of its data when it starts. Music
 * arrives in two small rings the game refills; each 36-byte block is known by its hash, which gives the tune and the place in
 * it. Whatever is not in the pack, or not loaded yet, is heard as the game's own sound.
 *
 * Mix: three buses (music, effects, announcer), a room fed by each sound's own share, music and effects a little lower while
 * the announcer speaks, a limiter at the end. With HD audio off none of this runs (dsound.c mix).
 *
 * GT_HDAUDIO   <pack file>, 0 = off, all / music / sounds = which part (default: hdaudio.pak next to the exe, all)
 * GT_HDAPAK    the pack file, when GT_HDAUDIO only says which part
 * GT_HDAROOM   percent of the room (default 100); GT_HDADUCK=0: music and effects stay up while the announcer speaks
 * GT_VOLANN    the announcer's volume in percent (dsound.c applies it; here only for when the announcer counts as speaking); GT_HDANIGHT=1: less difference between loud and quiet
 * GT_HDALOG=1  logs what is found and what is not
 *
 * Threads: the mixer calls everything but hda_settings / hda_play with dsound.c's lock held or on its own data. It never reads
 * files and never allocates. One loader thread reads the bank sounds at start and each tune when it is first heard. */
#include <windows.h>
#include <math.h>
#include "rt.h"
#include "hdaudio.h"
#include "hdstatus.h"

#ifndef _WIN32
#define MemoryBarrier() __sync_synchronize()
#endif
#define RATE    48000
#define MAXN    960
#define PART    512                      /* room: block of the convolution; its delay is taken off the room's first 18 ms of silence */
#define FFTN    (2 * PART)
#define MAXPART 260
#define LOOK    96
#define TUNES_KEPT 3

#pragma pack(push, 1)
typedef struct { char magic[8]; uint32_t nsnd, ntune, nanchor, nhash, nir, flags; float gain, duck_music, duck_fx, trim; uint64_t snd_bytes, data_at; } Head;
typedef struct { uint64_t hash; uint32_t bytes, rate, frames, bus; float send; uint32_t pad; uint64_t at; } Snd;
typedef struct { uint32_t blocks, rate, ch, frames; float send; uint32_t hashes; uint64_t at; } Tune;
typedef struct { uint32_t hash, tune, block; } Anchor;      /* tune = number * 2 + channel */
#pragma pack(pop)

static char g_path[1024];
static Head g_h;
static Snd *g_snd;
static Tune *g_tune;
static Anchor *g_anchor;
static uint32_t *g_hash;
static int16_t *volatile g_sndpcm;                  /* all bank sounds, set once when loaded */
static struct { int16_t *volatile pcm; volatile LONG want, failed; volatile uint32_t used; } *g_tp;   /* per tune */
static volatile uint32_t g_clock;                   /* mixer calls */
static HANDLE g_wake;
static volatile int g_ready;                        /* tables loaded */
static int g_opened, g_part, g_duck = 1, g_night, g_log;   /* part: 0 off, 1 music, 2 sounds, 3 both */
static float g_room = 1, g_ann = 1;

static int seek64(FILE *f, uint64_t at) {
#ifdef _WIN32
    return _fseeki64(f, (long long)at, SEEK_SET);
#else
    return fseeko(f, (off_t)at, SEEK_SET);
#endif
}

/* ------------------------------------------------------------------ loader */

static int16_t *read_pcm(FILE *f, uint64_t at, uint64_t bytes) {
    int16_t *p = malloc(bytes ? bytes : 2);
    if (p && !seek64(f, g_h.data_at + at) && fread(p, 1, bytes, f) == bytes) return p;
    free(p);
    return NULL;
}

/* Piano of the Ghost Town in packs from before 2026-12-26: takes the treble down to what the original has (tools/hdaudio, PICK piano) */
static const int kPiano[257] = {
    -213, 190, -170, 122, -60, -2, -17, -73, 39, -11, 61, -42, 86, 8, -73, 116,
    -181, 146, -82, 90, -56, 45, -15, -69, 64, -149, 102, -44, 60, -37, 45, -38,
    -34, 31, -91, 95, -88, 148, -140, 92, -45, -67, 60, -125, 109, -69, 107, -79,
    65, -50, -7, 8, -76, 91, -101, 129, -91, 78, -64, 19, -54, -57, 58, -111,
    136, -70, 73, -20, 12, -56, -42, 22, -65, 135, -47, 134, -34, -3, -66, -45,
    -60, 45, 48, 36, 38, 33, -86, -132, -81, -50, 70, 154, 39, 151, -98, -112,
    -179, -119, 8, 128, 247, 83, 148, -208, -178, -311, -110, 68, 279, 320, 197, 22,
    -323, -394, -421, -73, 235, 696, 533, 331, -217, -933, -1018, -885, 141, 1688, 3359, 4695,
    37124, 11943, 6808, 2590, 292, -632, -1003, -859, -504, 163, 524, 630, 562, 8, -346, -448,
    -504, -250, 18, 141, 128, 74, -241, -447, -470, -421, -262, -126, -91, -109, -180, -353,
    -548, -408, -435, -351, -144, -338, -194, -356, -412, -535, -486, -337, -415, -278, -398, -314,
    -419, -384, -518, -406, -428, -309, -372, -375, -376, -420, -387, -458, -412, -397, -344, -337,
    -426, -333, -394, -360, -389, -382, -413, -236, -391, -315, -322, -335, -273, -329, -340, -332,
    -239, -312, -263, -285, -227, -262, -253, -273, -345, -107, -363, -111, -284, -145, -221, -139,
    -293, -185, -199, -146, -147, -212, -61, -228, -71, -233, -156, -101, -148, -14, -221, 79,
    -311, 130, -304, 19, -183, 90, -174, 3, -100, -51, -225, 160, -545, 522, -680, 590,
    -733,
};
static void fix_piano(int16_t *pcm) {
    for (uint32_t i = 0; i < g_h.nsnd; i++) {
        Snd *s = &g_snd[i];
        if (s->hash != 0x537d63f1bd6222bbull || s->send == 0 || s->frames <= 256) continue;    /* a newer pack has no room on it */
        int n = (int)s->frames;
        int16_t *d = pcm + s->at / 2, *o = malloc((size_t)n * 2);
        if (!o) return;
        memcpy(o, d, (size_t)n * 2);
        for (int k = 0; k < n; k++) {                    /* it loops: the ends meet */
            int64_t v = 32768;
            for (int j = 0; j < 257; j++) { int q = k + 128 - j; if (q < 0) q += n; else if (q >= n) q -= n; v += (int64_t)kPiano[j] * o[q]; }
            v >>= 16;
            d[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        free(o);
        s->send = 0;
        LOG("[hdaudio] older pack: the piano is made softer\n");
    }
}

static DWORD WINAPI loader(void *arg) {
    FILE *f = arg;
    int16_t *p = read_pcm(f, 0, g_h.snd_bytes);
    if (!p) { LOG("[hdaudio] the sounds could not be read\n"); hds_audio_pack(2, g_h.nsnd, g_h.ntune); }
    if (p) fix_piano(p);
    MemoryBarrier();
    g_sndpcm = p;
    if (g_log) LOG("[hdaudio] %u sounds in memory, %.0f MB\n", g_h.nsnd, g_h.snd_bytes / 1e6);
    for (;;) {
        WaitForSingleObject(g_wake, 1000);
        for (uint32_t t = 0; t < g_h.ntune; t++) {
            if (!g_tp[t].want || g_tp[t].pcm || g_tp[t].failed) continue;
            /* room for it: the tune not heard for the longest time goes, if that is more than 10 s (500 mixer calls) */
            int have = 0, old = -1;
            for (uint32_t i = 0; i < g_h.ntune; i++)
                if (g_tp[i].pcm) { have++; if (old < 0 || g_clock - g_tp[i].used > g_clock - g_tp[old].used) old = (int)i; }
            if (have >= TUNES_KEPT && g_clock - g_tp[old].used > 500) {
                int16_t *gone = g_tp[old].pcm;
                g_tp[old].want = 0;
                g_tp[old].pcm = NULL;
                MemoryBarrier();
                Sleep(200);                              /* a mixer call that still had the pointer is over by now */
                free(gone);
            }
            p = read_pcm(f, g_tune[t].at, (uint64_t)g_tune[t].frames * g_tune[t].ch * 2);
            if (!p) { g_tp[t].failed = 1; LOG("[hdaudio] tune %u could not be read\n", t); continue; }
            g_tp[t].used = g_clock;
            MemoryBarrier();
            g_tp[t].pcm = p;
            if (g_log) LOG("[hdaudio] tune %u in memory, %.1f s\n", t, g_tune[t].frames / (double)RATE);
        }
    }
    return 0;
}

static void room_init(const float *ir, int n);

static void open_pack(void) {
    FILE *f = fopen(g_path, "rb");
    if (!f) { LOG("[hdaudio] no pack at %s\n", g_path); hds_audio_pack(0, 0, 0); return; }
    Head h;
    int ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, "GTHDAU01", 8) && h.nsnd < 100000 && h.ntune < 10000 &&
             h.nanchor < 10000000 && h.nhash < 100000000 && h.nir <= MAXPART * PART && h.snd_bytes < (1ull << 31);
    float *ir = NULL;
    if (ok) {
        g_snd = malloc((h.nsnd + 1) * sizeof *g_snd); g_tune = malloc((h.ntune + 1) * sizeof *g_tune);
        g_anchor = malloc((h.nanchor + 1) * sizeof *g_anchor); g_hash = malloc(((size_t)h.nhash + 1) * 4);
        ir = malloc((h.nir + 1) * 8); g_tp = calloc(h.ntune + 1, sizeof *g_tp);
        ok = g_snd && g_tune && g_anchor && g_hash && ir && g_tp && fread(g_snd, sizeof *g_snd, h.nsnd, f) == h.nsnd &&
             fread(g_tune, sizeof *g_tune, h.ntune, f) == h.ntune && fread(g_anchor, sizeof *g_anchor, h.nanchor, f) == h.nanchor &&
             fread(g_hash, 4, h.nhash, f) == h.nhash && fread(ir, 8, h.nir, f) == h.nir;
    }
    for (uint32_t i = 0; ok && i < h.nsnd; i++)             /* nothing in the tables may point outside the file's parts */
        ok = g_snd[i].bus < 3 && g_snd[i].frames && g_snd[i].rate && !(g_snd[i].at & 1) && g_snd[i].at + 2ull * g_snd[i].frames <= h.snd_bytes;
    for (uint32_t i = 0; ok && i < h.ntune; i++)
        ok = g_tune[i].ch >= 1 && g_tune[i].ch <= 2 && g_tune[i].blocks && g_tune[i].frames && g_tune[i].rate && (uint64_t)g_tune[i].hashes + (uint64_t)g_tune[i].blocks * g_tune[i].ch <= h.nhash;
    for (uint32_t i = 0; ok && i < h.nanchor; i++)
        ok = g_anchor[i].tune / 2 < h.ntune && (g_anchor[i].tune & 1) < g_tune[g_anchor[i].tune / 2].ch && g_anchor[i].block < g_tune[g_anchor[i].tune / 2].blocks;
    if (!ok) { LOG("[hdaudio] %s is not a good pack: the game's own sound is used\n", g_path); hds_audio_pack(2, 0, 0); fclose(f); free(ir); return; }
    g_h = h;
    room_init(ir, (int)h.nir);
    free(ir);
    g_wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    MemoryBarrier();
    g_ready = 1;
    hds_audio_pack(1, h.nsnd, h.ntune);
    LOG("[hdaudio] %s: %u sounds, %u tunes\n", g_path, h.nsnd, h.ntune);
    CreateThread(NULL, 0, loader, f, 0, NULL);
}

static float percent(const char *key, float dflt) {
    const char *e = getenv(key);
    float p = e && *e ? (float)atof(e) : dflt;
    return (p < 0 ? 0 : p > 100 ? 100 : p) / 100;
}

void hda_settings(void) {
    const char *e = getenv("GT_HDAUDIO"), *p = getenv("GT_HDAPAK");
    const char *l = getenv("GT_HDALOG");
    g_log = l && *l == '1';
    int part = 3;
    if (e && *e) {
        if (!strcmp(e, "0")) part = 0;
        else if (!strcmp(e, "music")) part = 1;
        else if (!strcmp(e, "sounds")) part = 2;
        else if (strcmp(e, "all") && strcmp(e, "1")) p = e;
    }
    g_room = percent("GT_HDAROOM", 100);
    g_ann = percent("GT_VOLANN", 100); g_ann *= g_ann;
    e = getenv("GT_HDADUCK"); g_duck = !(e && *e == '0');
    e = getenv("GT_HDANIGHT"); g_night = e && *e == '1';
    if (part && !g_opened) {
        g_opened = 1;
        if (p && *p) snprintf(g_path, sizeof g_path, "%s", p);
        else {
#ifdef _WIN32
            DWORD n = GetModuleFileNameA(NULL, g_path, sizeof g_path - 16);
            while (n && g_path[n - 1] != '\\' && g_path[n - 1] != '/') n--;
            strcpy(g_path + n, "hdaudio.pak");
#else
            strcpy(g_path, "hdaudio.pak");
#endif
        }
        open_pack();
    }
    g_part = part;
}

int hda_on(void) { return g_ready && g_part; }
float hda_level(void) { return powf(10, g_h.trim / 20); }

/* ------------------------------------------------------------------ finding sounds */

static uint32_t block_hash(const uint8_t *b) {
    uint32_t h = 0x811C9DC5u, w;
    for (int i = 0; i < 9; i++) { memcpy(&w, b + 4 * i, 4); h = (h ^ w) * 0x01000193u; h ^= h >> 15; }
    return h;
}

void hda_reset(HdVoice *h) { memset(h, 0, sizeof *h); h->snd = h->tune = -1; h->rblock = -1; }

uint64_t hda_sound_hash(const uint8_t *data, uint32_t bytes) {
    uint64_t s = 0;
    for (uint32_t i = 0; i < bytes / 36; i++) s += block_hash(data + 36 * i) * ((2ull * i + 1) * 0x9E3779B97F4A7C15ull);
    return s;
}

void hda_play(HdVoice *h, const uint8_t *data, uint32_t bytes) {
    h->snd = -1;
    if (!g_ready || !data || bytes < 36) return;
    uint64_t s = hda_sound_hash(data, bytes);
    int lo = 0, hi = (int)g_h.nsnd - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (g_snd[m].hash == s) { if (g_snd[m].bytes / 36 == bytes / 36 && g_sndpcm) { h->snd = m; if (g_part & 2) hds_audio_sound(); } break; }
        if (g_snd[m].hash < s) lo = m + 1; else hi = m - 1;
    }
    if (g_log) LOG("[hdaudio] sound %016llx %u bytes: %s\n", (unsigned long long)s, bytes, h->snd >= 0 ? "HD" : g_sndpcm ? "not in the pack" : "not loaded yet");
}

static int tune_has(int t, int c, uint32_t block, uint32_t hash) {
    const Tune *u = &g_tune[t];
    return block < u->blocks && g_hash[u->hashes + block * u->ch + c] == hash;
}

/* The voice has come to ring block k: is it the tune's next block? If not, find the place again. */
static void follow_ring(HdVoice *h, const uint8_t *data, uint32_t blocks, int32_t k, double part) {
    uint32_t x = block_hash(data + 36 * k);
    int32_t moved = k - h->rblock;
    if (moved < 0) moved += (int32_t)blocks;
    h->rblock = k;
    if (h->tune >= 0) {
        if (tune_has(h->tune, h->chan, h->tblock + (uint32_t)moved, x)) { h->tblock += (uint32_t)moved; return; }
        if (g_log) LOG("[hdaudio] ring %p left tune %d at block %u of %u\n", (const void *)data, h->tune, h->tblock, g_tune[h->tune].blocks);
        h->tune = -1;
    }
    for (int j = 0; j < 32; j++) {                           /* an anchor sits in every 16 blocks or so */
        uint32_t y = block_hash(data + 36 * ((k + j) % (int32_t)blocks));
        int lo = 0, hi = (int)g_h.nanchor - 1;
        while (lo <= hi) {
            int m = (lo + hi) / 2;
            if (g_anchor[m].hash < y) lo = m + 1;
            else if (g_anchor[m].hash > y) hi = m - 1;
            else {
                int t = (int)(g_anchor[m].tune >> 1), c = (int)(g_anchor[m].tune & 1);
                if (g_anchor[m].block >= (uint32_t)j && tune_has(t, c, g_anchor[m].block - j, x)) {
                    if (!c && (g_part & 1)) hds_audio_tune();
                    h->tune = t; h->chan = c; h->tblock = g_anchor[m].block - j;
                    h->tpos = (h->tblock * 64.0 + part) * RATE / g_tune[t].rate;
                    if (g_log) LOG("[hdaudio] ring %p: tune %d channel %d block %u (%.2f s)\n", (const void *)data, t, c, h->tblock, h->tpos / RATE);
                    return;
                }
                break;
            }
        }
    }
}

/* ------------------------------------------------------------------ mix */

static float g_bus[3][2 * MAXN], g_send[2 * MAXN];
static int g_sent;                              /* the room has something to do */

void hda_begin(int n) { memset(g_bus, 0, sizeof g_bus); memset(g_send, 0, sizeof(float) * 2 * n); g_clock++; }

/* Cubic through four samples; outside the sound: silence, or around the loop */
static inline float sample(const int16_t *p, int32_t n, int ch, double pos, int loop) {
    int32_t i = (int32_t)floor(pos);
    float t = (float)(pos - i), v[4];
    for (int k = 0; k < 4; k++) {
        int32_t j = i - 1 + k;
        if (loop) { if (j < 0) j += n; else if (j >= n) j -= n; }
        v[k] = j >= 0 && j < n ? p[j * ch] : 0;
    }
    return (v[1] + 0.5f * t * (v[2] - v[0] + t * (2 * v[0] - 5 * v[1] + 4 * v[2] - v[3] + t * (3 * (v[1] - v[2]) + v[3] - v[0])))) / 32768.0f;
}

void hda_voice(HdVoice *h, const float *own, int n, const uint8_t *data, uint32_t bytes, double pos, double step, int looping,
               float gl, float gr, int music) {
    float *bus = g_bus[music ? 0 : 1], k = g_h.gain;
    uint32_t blocks = bytes / 36, frames = blocks * 64;
    if (!music) {
        const int16_t *all = g_sndpcm;
        if (h->snd < 0 || !all || !(g_part & 2) || !frames) { for (int i = 0; i < 2 * n; i++) bus[i] += own[i]; return; }
        const Snd *s = &g_snd[h->snd];
        const int16_t *p = all + s->at / 2;
        double ratio = looping ? (double)s->frames / frames : (double)RATE / s->rate;   /* a loop must fit its length exactly */
        bus = g_bus[s->bus];
        /* the announcer's own volume (GT_VOLANN) is in gl, gr already: dsound.c, every sound by its group */
        gl *= k; gr *= k;
        if (s->send > 0) g_sent = 1;
        for (int i = 0; i < n; i++) {
            if (pos >= frames) { if (!looping) return; pos = fmod(pos, frames); }
            float x = sample(p, (int32_t)s->frames, 1, pos * ratio, looping);
            bus[2 * i] += x * gl; bus[2 * i + 1] += x * gr;
            g_send[2 * i] += x * gl * s->send; g_send[2 * i + 1] += x * gr * s->send;
            pos += step;
        }
        return;
    }
    if (blocks) for (int i = 0; i < n; i++) {
        if (pos >= frames) { if (!looping) return; pos = fmod(pos, frames); }
        int32_t b = (int32_t)(pos / 64);
        if (b != h->rblock) follow_ring(h, data, blocks, b, pos - b * 64.0);
        float x = 0, want = 0, send = 0;
        if (h->tune >= 0) {
            const Tune *u = &g_tune[h->tune];
            const int16_t *p = g_tp[h->tune].pcm;
            g_tp[h->tune].used = g_clock;
            if (!p) { if (!g_tp[h->tune].want) { g_tp[h->tune].want = 1; SetEvent(g_wake); } }
            else {
                h->tpos = (h->tblock * 64.0 + pos - b * 64.0) * RATE / u->rate;
                x = sample(p + h->chan, (int32_t)u->frames, (int)u->ch, h->tpos, 0) * k;
                want = g_part & 1 ? 1.0f : 0.0f;
                send = u->send;
            }
        }
        h->m += want > h->m ? 1 / 480.0f : want < h->m ? -1 / 480.0f : 0;    /* 10 ms between the two */
        if (h->m < 0) h->m = 0;
        if (h->m > 1) h->m = 1;
        if (!want) x = 0;
        bus[2 * i] += own[2 * i] * (1 - h->m) + x * gl * h->m;
        bus[2 * i + 1] += own[2 * i + 1] * (1 - h->m) + x * gr * h->m;
        if (send > 0) { g_sent = 1; g_send[2 * i] += x * gl * h->m * send; g_send[2 * i + 1] += x * gr * h->m * send; }
        pos += step;
    }
}

/* ---- room: convolution in blocks of 512 (left and right in one complex transform) */
typedef struct { float re, im; } Cx;
static Cx g_tw[FFTN / 2], g_ir[MAXPART][2][PART + 1], g_in[MAXPART][2][PART + 1];
static float g_fifo[2 * FFTN], g_wet[2 * PART];
static int g_parts, g_at, g_fill, g_idle = MAXPART + 1;

static void fft(Cx *a, int inverse) {
    for (int i = 1, j = 0; i < FFTN; i++) {
        int b = FFTN >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) { Cx t = a[i]; a[i] = a[j]; a[j] = t; }
    }
    for (int len = 2; len <= FFTN; len <<= 1)
        for (int i = 0; i < FFTN; i += len)
            for (int q = 0; q < len / 2; q++) {
                Cx w = g_tw[q * (FFTN / len)], u = a[i + q], v = a[i + q + len / 2];
                if (inverse) w.im = -w.im;
                Cx x = { v.re * w.re - v.im * w.im, v.re * w.im + v.im * w.re };
                a[i + q].re = u.re + x.re; a[i + q].im = u.im + x.im;
                a[i + q + len / 2].re = u.re - x.re; a[i + q + len / 2].im = u.im - x.im;
            }
}
static void split(const Cx *a, Cx out[2][PART + 1]) {            /* transform of l + i r -> those of l and of r */
    for (int i = 0; i <= PART; i++) {
        Cx p = a[i], q = a[(FFTN - i) % FFTN];
        out[0][i].re = (p.re + q.re) / 2; out[0][i].im = (p.im - q.im) / 2;
        out[1][i].re = (p.im + q.im) / 2; out[1][i].im = (q.re - p.re) / 2;
    }
}
static void room_init(const float *ir, int n) {
    for (int i = 0; i < FFTN / 2; i++) { g_tw[i].re = cosf(-6.2831853f * i / FFTN); g_tw[i].im = sinf(-6.2831853f * i / FFTN); }
    static Cx a[FFTN];
    for (int s = PART; s < n && g_parts < MAXPART; s += PART) {  /* the first 512 are silence: they make up for the block's delay */
        memset(a, 0, sizeof a);
        for (int i = 0; i < PART && s + i < n; i++) { a[i].re = ir[2 * (s + i)]; a[i].im = ir[2 * (s + i) + 1]; }
        fft(a, 0);
        split(a, g_ir[g_parts++]);
    }
}
static void room_block(void) {
    static Cx a[FFTN], y[2][PART + 1];
    for (int i = 0; i < FFTN; i++) { a[i].re = g_fifo[2 * i]; a[i].im = g_fifo[2 * i + 1]; }
    fft(a, 0);
    g_at = (g_at + MAXPART - 1) % MAXPART;
    split(a, g_in[g_at]);
    memset(y, 0, sizeof y);
    for (int p = 0; p < g_parts; p++) {
        Cx (*x)[PART + 1] = g_in[(g_at + p) % MAXPART];
        for (int c = 0; c < 2; c++)
            for (int i = 0; i <= PART; i++) {
                Cx u = x[c][i], v = g_ir[p][c][i];
                y[c][i].re += u.re * v.re - u.im * v.im; y[c][i].im += u.re * v.im + u.im * v.re;
            }
    }
    for (int i = 0; i <= PART; i++) {
        a[i].re = y[0][i].re - y[1][i].im; a[i].im = y[0][i].im + y[1][i].re;
        if (i && i < PART) { a[FFTN - i].re = y[0][i].re + y[1][i].im; a[FFTN - i].im = y[1][i].re - y[0][i].im; }
    }
    fft(a, 1);
    for (int i = 0; i < PART; i++) { g_wet[2 * i] = a[PART + i].re / FFTN; g_wet[2 * i + 1] = a[PART + i].im / FFTN; }
    memmove(g_fifo, g_fifo + 2 * PART, sizeof(float) * 2 * PART);
}

void hda_end(float *out, int n, float sfx_gain) {
    static float env, level; static int tick, hold;
    static float acc;
    const float up = 1 - expf(-1 / (.012f * RATE)), down = 1 - expf(-1 / (.25f * RATE));
    float trim = hda_level(), th = .01f * (sfx_gain * g_ann > 0 ? sfx_gain * g_ann : 1);
    (void)level;
    for (int i = 0; i < n; i++) {
        float l = g_bus[2][2 * i], r = g_bus[2][2 * i + 1], dm = 1, df = 1;
        acc += (l * l + r * r) / 2;
        if (++tick == 48) { if (acc > 48 * th * th) hold = 80 * 48; tick = 0; acc = 0; }
        float on = hold > 0 && g_duck ? 1.0f : 0.0f;
        if (hold > 0) hold--;
        env += (on - env) * (on > env ? up : down);
        if (env > 1e-4f) { dm = expf(-.1151293f * g_h.duck_music * env); df = expf(-.1151293f * g_h.duck_fx * env); }
        float wl = 0, wr = 0;
        if (g_parts) {                                          /* the room: in and out of its blocks */
            wl = g_wet[2 * g_fill] * g_room; wr = g_wet[2 * g_fill + 1] * g_room;
            g_fifo[2 * (PART + g_fill)] = g_send[2 * i]; g_fifo[2 * (PART + g_fill) + 1] = g_send[2 * i + 1];
            if (++g_fill == PART) {
                g_fill = 0;
                g_idle = g_sent ? 0 : g_idle < MAXPART + 1 ? g_idle + 1 : g_idle;
                g_sent = 0;
                if (g_idle <= g_parts + 1) room_block(); else memset(g_wet, 0, sizeof g_wet);
            }
        }
        out[2 * i] += trim * (g_bus[0][2 * i] * dm + g_bus[1][2 * i] * df + l + wl);
        out[2 * i + 1] += trim * (g_bus[0][2 * i + 1] * dm + g_bus[1][2 * i + 1] * df + r + wr);
    }
}

/* Limiter: nothing above -1 dB. Each sample's gain is the mean, over the 96 that follow, of the lowest gain any of the 96 before
 * them asked for, so it is already down when the peak comes out. Night mode first lifts quiet parts and holds loud ones. */
void hda_limit(float *out, int n) {
    static float line[2 * LOOK], need[LOOK + 1], box[LOOK], rel = 1; static double sum = LOOK; static int at, nat, init, calm;
    static float lv;
    if (!init) { init = 1; for (int i = 0; i <= LOOK; i++) need[i] = 1; for (int i = 0; i < LOOK; i++) box[i] = 1; }
    const float c = .8912509f, back = 1 - expf(-1 / (.1f * RATE));
    for (int i = 0; i < n; i++) {
        float l = out[2 * i], r = out[2 * i + 1];
        if (g_night) {                                          /* 3:1 above -30 dB, 14 dB up */
            float e = (l * l + r * r) / 2; lv += (e - lv) * (e > lv ? .002f : .00008f);
            float over = 10 * log10f(lv + 1e-9f) + 30, g = 14 - (over > 0 ? over * .667f : 0);
            g = expf(.1151293f * (g > 8 ? 8 : g)); l *= g; r *= g;
        }
        float p = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r), q = p > c ? c / p : 1;
        need[nat] = q; nat = (nat + 1) % (LOOK + 1);
        calm = q < 1 ? 0 : calm < LOOK + 1 ? calm + 1 : calm;
        float m = 1;
        if (calm <= LOOK) for (int k = 0; k <= LOOK; k++) if (need[k] < m) m = need[k];
        rel += (1 - rel) * back;
        if (m < rel) rel = m;
        sum += rel - box[at]; box[at] = rel;
        float g = (float)(sum / LOOK);
        if (g_log) {                                            /* how much the limiter does, every 10 s */
            static int k, busy, hard; static float low = 1;
            busy += g < .891f; hard += g < .708f; if (g < low) low = g;
            if (++k == 10 * RATE) { LOG("[hdaudio] limiter: over 1 dB %.1f%% of the time, over 3 dB %.1f%%, most %.1f dB\n", busy / (float)k * 100, hard / (float)k * 100, -20 * log10f(low)); k = busy = hard = 0; low = 1; }
        }
        out[2 * i] = line[2 * at] * g; out[2 * i + 1] = line[2 * at + 1] * g;
        line[2 * at] = l; line[2 * at + 1] = r;
        at = (at + 1) % LOOK;
    }
}
