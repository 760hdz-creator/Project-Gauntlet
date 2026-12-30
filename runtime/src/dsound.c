/* DSOUND (XDK 4242) HLE at the C-API level.
 *
 * The game calls DSOUND only through the C wrappers listed in recomp/hle.txt (IDirectSound_*,
 * IDirectSoundBuffer_*, DirectSoundCreate*, DirectSoundDoWork) and through the vtable of the
 * IDirectSoundStream objects it creates (the WMV player). Every other DSOUND function is lifted as
 * an HLE stub that fails loudly (recomp/lift.py), so the library never runs on our fake objects.
 *
 * Objects are small guest allocations; the guest only passes their addresses back to us, except the
 * stream, whose vtable points at HLE sentinels (HSENTINEL_BASE + slot*4, dispatched from
 * x86_call_indirect). Refcounts are cosmetic and objects are never freed.
 *
 * A host mixer thread owns the play cursors: buffers advance only as audio is mixed, so status and
 * cursor queries move in real time. Output is waveOut 48 kHz stereo s16; without a device (or with
 * GT_NOAUDIO=1) the mixer still runs, paced by Sleep, and discards its output. GT_WAVDUMP=<file>
 * writes the mixed output as raw s16 stereo 48 kHz. GT_DSLOG=1 traces IDirectSoundBuffer calls.
 */
#include "rb.h"
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include "rt.h"
#include "hdaudio.h"

#define OUT_RATE    48000
#define OUT_FRAMES  960          /* 20 ms per waveOut buffer */
#define OUT_BUFS    4

#define MAX_BUFFERS 512
#define DSBSTATUS_PLAYING 0x1
#define DSBSTATUS_LOOPING 0x4
#define DSBPLAY_LOOPING   0x1
#define DSBPLAY_FROMSTART 0x2
#define WAVE_FORMAT_PCM_       1
#define WAVE_FORMAT_XBOX_ADPCM 0x69
#define XMEDIAPACKET_STATUS_SUCCESS 0

typedef struct {
    uint16_t tag, channels, block_align, bits;
    uint32_t rate;
} Fmt;

typedef struct {
    uint32_t guest;              /* object address the guest holds */
    Fmt fmt;
    uint32_t data, bytes;        /* guest audio data */
    uint32_t freq;               /* 0 = fmt.rate */
    int32_t volume;              /* hundredths of a dB, <= 0 */
    int32_t bin_vol[2];          /* mix bins 0/1 (front left/right), hundredths of a dB; 0 until set */
    int playing, looping;
    int song;                    /* a music-like loop placed in a level (realm entrances in the Tower): see song_sig */
    int group;                   /* its volume slider (sndcat.h), set when it starts */
    double pos;                  /* in frames */
    int32_t adpcm_block;         /* decoded block cache */
    int16_t adpcm[2 * 65];
} Voice;

static RB_KEEP CRITICAL_SECTION g_lock;
static Voice g_voices[MAX_BUFFERS];
static int g_nvoices;
static HdVoice g_hd[MAX_BUFFERS];   /* HD audio (hdaudio.c), beside g_voices */
static uint32_t g_ds_obj;        /* the IDirectSound the game holds */

/* ---- stream (one WMV soundtrack at a time) ---- */
#define FIFO_BYTES (4u << 20)
typedef struct {
    uint32_t guest;
    Fmt fmt;
    int paused;
    uint8_t *fifo;               /* raw packet bytes in fmt */
    uint32_t rd, wr;             /* byte counters, wrap at FIFO_BYTES */
    double frac;                 /* fractional source frame */
} Stream;
static Stream g_stream;
static uint32_t g_stream_vtbl;

#define STREAM_SLOTS 32

/* ------------------------------------------------------------------ helpers */

static void ret_std(X86Context *c, int nargs, uint32_t eax) {
    c->eax = eax;
    c->esp += 4 + 4 * nargs;
}

static void read_fmt(uint32_t wfx, Fmt *f) {
    if (!wfx) { f->tag = WAVE_FORMAT_PCM_; f->channels = 2; f->rate = 48000; f->bits = 16; f->block_align = 4; return; }
    f->tag = RD16(wfx);
    f->channels = RD16(wfx + 2);
    f->rate = RD32(wfx + 4);
    f->block_align = RD16(wfx + 12);
    f->bits = RD16(wfx + 14);
    if (f->channels < 1) f->channels = 1;
    if (f->channels > 2) f->channels = 2;   /* 6-channel would need mix bins: not used by the game so far */
    if (!f->block_align) f->block_align = (uint16_t)(f->channels * f->bits / 8);
}

static uint32_t fmt_frames(const Fmt *f, uint32_t bytes) {
    if (f->tag == WAVE_FORMAT_XBOX_ADPCM) return bytes / (36u * f->channels) * 64u;
    return f->block_align ? bytes / f->block_align : 0;
}

static uint32_t frames_to_bytes(const Fmt *f, uint32_t frames) {
    if (f->tag == WAVE_FORMAT_XBOX_ADPCM) return frames / 64u * 36u * f->channels;
    return frames * f->block_align;
}

static Voice *voice_of(uint32_t guest) {
    for (int i = 0; i < g_nvoices; i++)
        if (g_voices[i].guest == guest) return &g_voices[i];
    rt_fatal("DSOUND: unknown buffer object %08X", guest);
}

/* Xbox ADPCM = IMA ADPCM, 36-byte blocks per channel: 4-byte header (sample, step index) then
 * 64 nibble samples interleaved in 4-byte words per channel. The header sample is not output
 * (64 frames per block), matching DSOUND's own frame accounting. */
static const int ima_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };
static const int ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767 };

static void adpcm_decode_block(uint32_t src, int ch, int16_t *out /* [64*ch] interleaved */) {
    for (int c = 0; c < ch; c++) {
        int pred = (int16_t)RD16(src + 4 * c);
        int idx = RD8(src + 4 * c + 2);
        if (idx > 88) idx = 88;
        int n = 0;
        for (int word = 0; word < 8; word++) {
            uint32_t w = RD32(src + 4 * ch + (word * ch + c) * 4);
            for (int k = 0; k < 8; k++, w >>= 4) {
                int nib = w & 15, step = ima_step[idx];
                int diff = step >> 3;
                if (nib & 1) diff += step >> 2;
                if (nib & 2) diff += step >> 1;
                if (nib & 4) diff += step;
                pred += (nib & 8) ? -diff : diff;
                if (pred > 32767) pred = 32767;
                if (pred < -32768) pred = -32768;
                idx += ima_index[nib];
                if (idx < 0) idx = 0;
                if (idx > 88) idx = 88;
                out[n++ * ch + c] = (int16_t)pred;
            }
        }
    }
}

/* One source frame as floats in [-1, 1]. */
static void voice_frame(Voice *v, uint32_t frame, float *l, float *r) {
    const Fmt *f = &v->fmt;
    float a, b;
    if (f->tag == WAVE_FORMAT_XBOX_ADPCM) {
        int32_t blk = (int32_t)(frame / 64);
        if (blk != v->adpcm_block) {
            adpcm_decode_block(v->data + (uint32_t)blk * 36u * f->channels, f->channels, v->adpcm);
            v->adpcm_block = blk;
        }
        int k = (int)(frame % 64) * f->channels;
        a = v->adpcm[k] / 32768.0f;
        b = f->channels == 2 ? v->adpcm[k + 1] / 32768.0f : a;
    } else {
        uint32_t p = v->data + frame * f->block_align;
        if (f->bits == 8) {
            a = ((int)RD8(p) - 128) / 128.0f;
            b = f->channels == 2 ? ((int)RD8(p + 1) - 128) / 128.0f : a;
        } else {
            a = (int16_t)RD16(p) / 32768.0f;
            b = f->channels == 2 ? (int16_t)RD16(p + 2) / 32768.0f : a;
        }
    }
    *l = a; *r = b;
}

static float db_gain(int32_t vol) {
    if (vol >= 0) return 1.0f;
    if (vol <= -10000) return 0.0f;
    return powf(10.0f, vol / 2000.0f);
}

/* ------------------------------------------------------------------ mixer */

/* Volume mixer (RECOMP SETTINGS > AUDIO), percent, default 100: GT_VOL everything, GT_VOLMUSIC the level and menu
 * music, GT_VOLSFX every other sound (effects, voices, ambience), GT_VOLMOVIE the movies' sound. The gain is the
 * square of the fraction (50% sounds about half as loud). Read on the game's thread: at start and from rs_set.
 * Music = the game's two mono Xbox ADPCM ring buffers of 0x1F80 bytes (refilled by aud_poll); nothing else has
 * that size and format. */
/* The movies of the start (logo, opening, title) are about 10 dB louder than the Tower and the menus after them: GT_VOLINTRO, default 55,
 * on top of GT_VOLMOVIE. fs.c names each movie the game opens. */
static float g_intro_gain = 0.3025f; static int g_intro;
void dsound_movie(const char *path) {
    const char *n = path; size_t l = strlen(path);
    for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') n = p + 1;
    if (l < 4 || _stricmp(path + l - 4, ".wmv")) return;
    g_intro = !_stricmp(n, "midway.wmv") || !_stricmp(n, "opening.wmv") || !_stricmp(n, "title2.wmv");
}
static float g_vol_gain[3] = { 1.0f, 1.0f, 1.0f };   /* music, other sounds, movies; the master is folded in */
/* One slider per kind of sound (user request: "a level music slider, an effects slider, an announcer slider etc."). The kind of
 * each of the game's 1222 bank sounds comes from tools/hdaudio/sndcat.py (the categories of the HD audio work), found by the
 * hash of its data when it starts, so it works with HD audio on or off. 0 other, 1 announcer, 2 hero voices, 3 enemies and
 * bosses, 4 weapons and hits, 5 magic, 6 ambience, 7 menus and pickups: under GT_VOLSFX. 8 a tune placed in a level: under
 * GT_VOLMUSIC instead. */
#include "sndcat.h"
#define SND_GROUPS 9
static const char *const g_grp_key[SND_GROUPS] = { NULL, "GT_VOLANN", "GT_VOLVOICE", "GT_VOLENEMY", "GT_VOLHIT", "GT_VOLMAGIC", "GT_VOLAMB", "GT_VOLUI", NULL };
static float g_grp_gain[SND_GROUPS] = { 1, 1, 1, 1, 1, 1, 1, 1, 1 };
static int snd_group(const uint8_t *data, uint32_t bytes) {
    if (!data || bytes < 36) return 0;
    uint64_t h = hda_sound_hash(data, bytes);
    int lo = 0, hi = (int)(sizeof kSndCat / sizeof kSndCat[0]) - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (kSndCat[m].hash == h) return kSndCat[m].group;
        if (kSndCat[m].hash < h) lo = m + 1; else hi = m - 1;
    }
    return 0;
}
void dsound_volumes(void) {
    static const char *const keys[4] = { "GT_VOL", "GT_VOLMUSIC", "GT_VOLSFX", "GT_VOLMOVIE" };
    float f[4];
    for (int i = 0; i < 4; i++) {
        const char *e = getenv(keys[i]);
        float p = e && *e ? (float)atof(e) : 100.0f;
        p = p < 0 ? 0 : p > 100.0f ? 100.0f : p;
        f[i] = (p / 100.0f) * (p / 100.0f);
    }
    for (int i = 0; i < 3; i++) g_vol_gain[i] = f[0] * f[i + 1];
    { const char *e = getenv("GT_VOLINTRO"); float p = e && *e ? (float)atof(e) : 55.0f; p = p < 0 ? 0 : p > 100.0f ? 100.0f : p; g_intro_gain = (p / 100.0f) * (p / 100.0f); }
    for (int i = 0; i < SND_GROUPS; i++) {
        const char *e = g_grp_key[i] ? getenv(g_grp_key[i]) : NULL;
        float p = e && *e ? (float)atof(e) : 100.0f;
        p = p < 0 ? 0 : p > 100.0f ? 100.0f : p;
        g_grp_gain[i] = (p / 100.0f) * (p / 100.0f);
    }
    hda_settings();
}
static int voice_is_music(const Voice *v) { return v->fmt.tag == WAVE_FORMAT_XBOX_ADPCM && v->bytes == 0x1F80u; }
static float g_music_duck;
static float voice_gain(const Voice *v) {   /* the sliders for this voice: music rings, a tune in a level, or a sound's own group */
    if (voice_is_music(v)) return g_vol_gain[0] * g_music_duck;
    int g = v->group >= 0 && v->group < SND_GROUPS ? v->group : 0;
    return g == 8 ? g_vol_gain[0] : g_vol_gain[1] * g_grp_gain[g];
}

/* Music fade (GitHub #7 item 11, GT_MUSICFADE, default on): some levels place a tune as a looping sound at one spot
 * (the Tower's realm entrances: dreams3b at the Dream realm, organ2, drums; the Temple's organist). The game plays it
 * over the level music. While one is heard, the level music goes down by as much as that tune is loud, so walking up
 * to an entrance crossfades into its tune and walking away brings the music back. The sounds are known by 16 bytes
 * of their data (as GT_SNDLOG and tools/vbk_names.py: the buffer's data + 36 = the bank's VAGp record + 84). */
static const uint8_t song_sig[][16] = {
    {0xb9,0xd8,0x4e,0x00,0x10,0x91,0x20,0x15,0xdc,0xaa,0x53,0x01,0x0a,0x99,0x29,0x80},   /* TOWAMB/DESERT dreams3b */
    {0x2b,0xf3,0x44,0x00,0xb9,0x21,0x2a,0xa5,0xc3,0x0c,0xc9,0x00,0x7a,0xa1,0x10,0x09},   /* TOWAMB organ2 */
    {0xe7,0x00,0x35,0x00,0x83,0x47,0x30,0xab,0xb1,0x55,0x43,0x0a,0xa9,0x1a,0x04,0x03},   /* TOWAMB/FOREST drums */
    {0x95,0xff,0x27,0x00,0x8c,0xa0,0x99,0x3b,0xb7,0xa7,0x18,0x08,0x12,0x9d,0x06,0x4a},   /* CATH organist */
};
static int voice_song(const Voice *v) {
    if (!v->data || v->bytes < 64) return 0;
    for (size_t i = 0; i < sizeof song_sig / sizeof song_sig[0]; i++)
        if (!memcmp(g_mem + v->data + 36, song_sig[i], 16)) return 1;
    return 0;
}
static float g_music_duck = 1.0f;   /* gain on the level music, eased toward its target each mix call */
static void music_duck_update(int n) {
    static int on = -1, gen = -1; extern int g_rs_gen;
    if (gen != g_rs_gen) { gen = g_rs_gen; const char *e = getenv("GT_MUSICFADE"); on = !(e && *e == '0'); }
    float loud = 0;
    if (on)
        for (int i = 0; i < g_nvoices; i++) {
            const Voice *v = &g_voices[i];
            if (!v->playing || !v->song) continue;
            float g = 0.5f * (db_gain(v->volume + v->bin_vol[0]) + db_gain(v->volume + v->bin_vol[1]));
            if (g > loud) loud = g;
        }
    float k = loud * 2.5f; if (k > 1) k = 1;   /* a tune at -8 dB or louder takes the music all the way down */
    float target = 1.0f - 0.9f * k;
    float a = (float)n / (OUT_RATE * 0.6f); if (a > 1) a = 1;   /* about 0.6 s to settle */
    g_music_duck += (target - g_music_duck) * a;
    static int lg = -1; if (lg < 0) { const char *e = getenv("GT_MUSLOG"); lg = e && *e == '1'; }
    static double last; double now = sched_now_100ns() / 1e7;
    if (lg && now - last > 1.0 && (loud > 0 || g_music_duck < 0.99f)) { last = now; LOG("[mus] fade: tune %.2f music %.2f\n", loud, g_music_duck); }
}

static void mix_voice(Voice *v, float *out, int n) {
    uint32_t frames = fmt_frames(&v->fmt, v->bytes);
    if (!v->data || !frames) { v->playing = 0; return; }
    uint32_t rate = v->freq ? v->freq : v->fmt.rate;
    double step = (double)rate / OUT_RATE;
    float gm = voice_gain(v);
    float gl = db_gain(v->volume + v->bin_vol[0]) * gm, gr = db_gain(v->volume + v->bin_vol[1]) * gm;
    for (int i = 0; i < n; i++) {
        if (v->pos >= frames) {
            if (!v->looping) { v->playing = 0; v->pos = 0; return; }
            v->pos = fmod(v->pos, frames);
        }
        float l, r, l1, r1;   /* linear interpolation between frame k and k+1 (wraps when looping) */
        uint32_t k = (uint32_t)v->pos, k1 = k + 1 < frames ? k + 1 : v->looping ? 0 : k;
        float t = (float)(v->pos - k);
        voice_frame(v, k1, &l1, &r1);
        voice_frame(v, k, &l, &r);
        l += (l1 - l) * t; r += (r1 - r) * t;
        out[2 * i] += l * gl;
        out[2 * i + 1] += r * gr;
        v->pos += step;
    }
}

static void mix_stream(float *out, int n) {
    Stream *s = &g_stream;
    if (!s->guest || s->paused || !s->fifo) return;
    const Fmt *f = &s->fmt;
    if (f->tag != WAVE_FORMAT_PCM_ || !f->block_align) return;
    double step = (double)f->rate / OUT_RATE;
    float gv = g_vol_gain[2] * (g_intro ? g_intro_gain : 1);
    for (int i = 0; i < n; i++) {
        if (s->wr - s->rd < f->block_align) return;   /* underrun */
        const uint8_t *p = s->fifo + (s->rd % FIFO_BYTES);
        float l, r;
        if (f->bits == 8) { l = (p[0] - 128) / 128.0f; r = f->channels == 2 ? (p[1] - 128) / 128.0f : l; }
        else {
            l = *(const int16_t *)p / 32768.0f;
            r = f->channels == 2 ? *(const int16_t *)(p + 2) / 32768.0f : l;
        }
        if (s->wr - s->rd >= 2u * f->block_align) {   /* linear interpolation with the next frame */
            const uint8_t *q = s->fifo + ((s->rd + f->block_align) % FIFO_BYTES);
            float l1, r1, t = (float)s->frac;
            if (f->bits == 8) { l1 = (q[0] - 128) / 128.0f; r1 = f->channels == 2 ? (q[1] - 128) / 128.0f : l1; }
            else {
                l1 = *(const int16_t *)q / 32768.0f;
                r1 = f->channels == 2 ? *(const int16_t *)(q + 2) / 32768.0f : l1;
            }
            l += (l1 - l) * t; r += (r1 - r) * t;
        }
        out[2 * i] += l * gv;
        out[2 * i + 1] += r * gv;
        s->frac += step;
        while (s->frac >= 1.0) { s->frac -= 1.0; s->rd += f->block_align; }
    }
}

/* HD audio: every voice still runs through mix_voice, so positions and status are the same as without it; hdaudio.c decides
 * what is heard. */
static void mix_hd(float *acc, int n) {
    static float own[2 * OUT_FRAMES];
    hda_begin(n);
    for (int i = 0; i < g_nvoices; i++) {
        Voice *v = &g_voices[i];
        if (!v->playing) continue;
        double pos = v->pos, step = (double)(v->freq ? v->freq : v->fmt.rate) / OUT_RATE;
        int adpcm = v->fmt.tag == WAVE_FORMAT_XBOX_ADPCM && v->fmt.channels == 1, music = adpcm && voice_is_music(v);
        memset(own, 0, sizeof(float) * 2 * n);
        mix_voice(v, own, n);
        float gm = voice_gain(v);
        if (!v->data) continue;
        hda_voice(&g_hd[i], own, n, g_mem + v->data, adpcm ? v->bytes : 0, pos, step, v->looping,
                  db_gain(v->volume + v->bin_vol[0]) * gm, db_gain(v->volume + v->bin_vol[1]) * gm, music);
    }
    if (!g_rb_fast) hda_end(acc, n, g_vol_gain[1]);   /* rollback: frames played again only move the voices on */
}

static void mix(int16_t *dst, int n) {
    static float acc[2 * OUT_FRAMES];
    memset(acc, 0, sizeof(float) * 2 * n);
    EnterCriticalSection(&g_lock);
    music_duck_update(n);
    int hd = hda_on();
    float level = 1;
    if (hd) {
        level = hda_level();
        mix_stream(acc, n);
        for (int i = 0; i < 2 * n; i++) acc[i] *= level;
        mix_hd(acc, n);
    } else {
        for (int i = 0; i < g_nvoices; i++)
            if (g_voices[i].playing) mix_voice(&g_voices[i], acc, n);
        mix_stream(acc, n);
    }
    LeaveCriticalSection(&g_lock);
    if (g_rb_fast) return;
    { void achv_mix(float *out, int n, float gain); achv_mix(acc, n, g_vol_gain[1] * level); }   /* achievement chime (achv.c) */
    if (hd) hda_limit(acc, n);
    for (int i = 0; i < 2 * n; i++) {
        float x = acc[i] * 32767.0f;
        dst[i] = (int16_t)(x > 32767.0f ? 32767 : x < -32768.0f ? -32768 : x);
    }
    /* GT_WAVDUMP=<file>: raw s16 stereo 48 kHz copy of the mixer output, for checking audio offline */
    static RB_KEEP FILE *dump;
    static RB_KEEP int dump_init;
    if (!dump_init++) { const char *p = getenv("GT_WAVDUMP"); if (p && *p) dump = fopen(p, "wb"); }
    if (dump) fwrite(dst, 4, (size_t)n, dump);
}

/* Deterministic mode (netplay): voices and the stream advance with guest time, on the scheduler thread (dsound_det_pump,
 * once per round), so GetStatus / GetCurrentPosition / stream packets answer the same on every machine. The mixed
 * audio goes through a ring to the output thread, which stretches it a little when the game is slower than the speakers (stretch.h). */
#include "stretch.h"
static void out_fill(int16_t *dst, int n) { if (g_det) ring_get(dst, n); else mix(dst, n); }
void dsound_det_pump(void) {
    static uint64_t mixed;   /* output frames mixed so far */
    static int16_t pcm[2 * OUT_FRAMES];
    if (!g_ds_obj) return;
    uint64_t due = sched_now_100ns() * OUT_RATE / 10000000ull;
    if (!mixed) mixed = due;
    while (mixed < due) {
        int n = due - mixed > OUT_FRAMES ? OUT_FRAMES : (int)(due - mixed);
        mix(pcm, n);
        if (g_rb_fast) { mixed += n; continue; }   /* this time was already heard */
        uint32_t wr = g_ring_wr;
        for (int i = 0; i < n; i++) { uint32_t j = (wr + i) % RING_FRAMES; g_ring[2 * j] = pcm[2 * i]; g_ring[2 * j + 1] = pcm[2 * i + 1]; }
        g_ring_wr = wr + n;
        mixed += n;
    }
}

/* For reports of a silent game (GitHub #20): the loudest sample handed to the device, in the log every 10 s for the first
 * minute and then once a minute. A peak above 0 with nothing to hear = the sound is lost after us (Windows, driver, device). */
static void out_log(const int16_t *s, int n) {
    static RB_KEEP int peak, frames, lines;
    for (int i = 0; i < 2 * n; i++) { int a = s[i] < 0 ? -s[i] : s[i]; if (a > peak) peak = a; }
    if ((frames += n) < OUT_RATE * (lines < 6 ? 10 : 60)) return;
    LOG("[dsound] output peak %d of 32767 (music gain %.2f, sounds %.2f, movies %.2f)\n", peak, g_vol_gain[0], g_vol_gain[1], g_vol_gain[2]);
    peak = frames = 0; lines++;
}

#ifndef _WIN32
/* Linux: SDL3 audio stream, kept 3 buffers (60 ms) ahead like the waveOut queue. */
#include <SDL3/SDL.h>
static DWORD WINAPI mixer_thread(void *arg) {
    (void)arg;
    static int16_t pcm[2 * OUT_FRAMES];
    SDL_AudioStream *st = NULL;
    const char *no = getenv("GT_NOAUDIO");
    if (!(no && *no == '1') && SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        SDL_AudioSpec spec = {SDL_AUDIO_S16LE, 2, OUT_RATE};
        st = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (st) SDL_ResumeAudioStreamDevice(st);
    }
    LOG("[dsound] mixer: %s\n", st ? "SDL audio 48 kHz" : "no output device (silent, paced)");
    if (!st) {
        for (;;) { out_fill(pcm, OUT_FRAMES); Sleep(OUT_FRAMES * 1000 / OUT_RATE); }
    }
    for (;;) {
        while (SDL_GetAudioStreamQueued(st) < OUT_BUFS * (int)sizeof pcm) {
            out_fill(pcm, OUT_FRAMES);
            out_log(pcm, OUT_FRAMES);
            SDL_PutAudioStreamData(st, pcm, sizeof pcm);
        }
        Sleep(5);
    }
}
#else
static DWORD WINAPI mixer_thread(void *arg) {
    (void)arg;
    static RB_KEEP int16_t pcm[OUT_BUFS][2 * OUT_FRAMES];
    HWAVEOUT wo = NULL;
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    const char *no = getenv("GT_NOAUDIO");
    if (!(no && *no == '1')) {
        WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 2, OUT_RATE, OUT_RATE * 4, 4, 16, 0 };
        MMRESULT r = waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT);
        if (r != MMSYSERR_NOERROR) { wo = NULL; LOG("[dsound] waveOutOpen failed: error %u, %u output devices\n", r, waveOutGetNumDevs()); }
    } else LOG("[dsound] GT_NOAUDIO=1: the sound is switched off\n");
    for (UINT i = 0; i < waveOutGetNumDevs(); i++) {   /* the first one is normally the Windows default, where we play */
        WAVEOUTCAPSA cap;
        if (waveOutGetDevCapsA(i, &cap, sizeof cap) == MMSYSERR_NOERROR) LOG("[dsound] output device %u: %s\n", i, cap.szPname);
    }
    LOG("[dsound] mixer: %s\n", wo ? "waveOut 48 kHz" : "no output device (silent, paced)");
    if (!wo) {
        for (;;) { out_fill(pcm[0], OUT_FRAMES); Sleep(OUT_FRAMES * 1000 / OUT_RATE); }
    }
    WAVEHDR hdr[OUT_BUFS];
    memset(hdr, 0, sizeof hdr);
    for (int i = 0; i < OUT_BUFS; i++) {
        hdr[i].lpData = (LPSTR)pcm[i];
        hdr[i].dwBufferLength = sizeof pcm[i];
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        out_fill(pcm[i], OUT_FRAMES);
        waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    MMRESULT last = MMSYSERR_NOERROR;
    for (;;) {
        WaitForSingleObject(ev, 100);
        for (int i = 0; i < OUT_BUFS; i++) {
            if (!(hdr[i].dwFlags & WHDR_DONE)) continue;
            out_fill(pcm[i], OUT_FRAMES);
            out_log(pcm[i], OUT_FRAMES);
            MMRESULT r = waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
            if (r != last) { last = r; LOG("[dsound] waveOutWrite: %s (error %u)\n", r ? "failed" : "works again", r); }
        }
    }
}
#endif

static void dsound_init(void) {
    static int done;
    if (done++) return;
    InitializeCriticalSection(&g_lock);
    dsound_volumes();
    /* stream vtable: one sentinel per slot */
    g_stream_vtbl = karea_alloc(4 * STREAM_SLOTS);
    for (int i = 0; i < STREAM_SLOTS; i++) WR32(g_stream_vtbl + 4 * i, HSENTINEL_BASE + 4 * i);
    static RB_KEEP int playing;   /* rollback can go back past this start and come here again: a second output would take half of the sound */
    if (!playing++) CreateThread(NULL, 0, mixer_thread, NULL, 0, NULL);
}

/* ------------------------------------------------------------------ stream vtable */

int dsound_vcall(X86Context *c, uint32_t va) {
    if (va < HSENTINEL_BASE || va >= HSENTINEL_BASE + 4 * STREAM_SLOTS || (va & 3)) return 0;
    int slot = (int)(va - HSENTINEL_BASE) / 4;
    sched_maybe_yield();
    uint32_t self = ARG(0);
    if (self != g_stream.guest) rt_fatal("DSOUND stream method %d on unknown object %08X", slot, self);
    switch (slot) {
    case 0: /* ULONG AddRef(this) */
    case 1: /* ULONG Release(this): the stream stays alive (cosmetic refcount), playback stops */
        if (slot == 1) {
            EnterCriticalSection(&g_lock);
            g_stream.rd = g_stream.wr;
            LeaveCriticalSection(&g_lock);
        }
        ret_std(c, 1, 1);
        return 1;
    case 2: { /* HRESULT GetInfo(this, XMEDIAINFO *): dwFlags, dwInputSize, dwOutputSize, dwMaxLookahead */
        uint32_t p = ARG(1);
        if (p) { WR32(p, 0); WR32(p + 4, g_stream.fmt.block_align); WR32(p + 8, 0); WR32(p + 12, 0); }
        ret_std(c, 2, 0);
        return 1;
    }
    case 4: { /* HRESULT Process(this, XMEDIAPACKET *in, XMEDIAPACKET *out) */
        uint32_t pk = ARG(1);
        if (pk) {
            uint32_t buf = RD32(pk), size = RD32(pk + 4), pdone = RD32(pk + 8), pstat = RD32(pk + 12);
            uint32_t evh = RD32(pk + 16);
            EnterCriticalSection(&g_lock);
            Stream *s = &g_stream;
            if (s->wr - s->rd + size > FIFO_BYTES) s->rd = s->wr + size - FIFO_BYTES;   /* overflow: drop oldest */
            for (uint32_t i = 0; i < size; i++) s->fifo[(s->wr + i) % FIFO_BYTES] = RD8(buf + i);
            s->wr += size;
            LeaveCriticalSection(&g_lock);
            if (pdone) WR32(pdone, size);
            if (pstat) WR32(pstat, XMEDIAPACKET_STATUS_SUCCESS);
            if (evh) { uint32_t ev = handle_object(evh); if (ev) WR32(ev + 4, 1); }
        }
        ret_std(c, 3, 0);
        return 1;
    }
    case 5: /* HRESULT Discontinuity(this) */
        ret_std(c, 1, 0);
        return 1;
    case 6: /* HRESULT Flush(this) */
        EnterCriticalSection(&g_lock);
        g_stream.rd = g_stream.wr;
        LeaveCriticalSection(&g_lock);
        ret_std(c, 1, 0);
        return 1;
    default:
        rt_fatal("DSOUND stream vtable slot %d (+0x%X) not implemented (return %08X)", slot, slot * 4, RD32(c->esp));
    }
}

/* ------------------------------------------------------------------ C API */

int dsound_hle(X86Context *c, uint32_t va) {
    switch (va) {
    case 0xD6765: { /* HRESULT DirectSoundCreate(LPGUID, LPDIRECTSOUND *, LPUNKNOWN) */
        dsound_init();
        if (!g_ds_obj) g_ds_obj = mem_alloc(16, 16);
        WR32(ARG(1), g_ds_obj);
        LOG("[dsound] DirectSoundCreate -> %08X\n", g_ds_obj);
        ret_std(c, 3, 0);
        return 1;
    }
    case 0xD50F5: /* ULONG IDirectSound_AddRef(this) */
    case 0xD510B: /* ULONG IDirectSound_Release(this) */
    case 0xD5121: /* ULONG IDirectSoundBuffer_AddRef(this) */
        ret_std(c, 1, 1);
        return 1;
    case 0xD5ADF: /* VOID DirectSoundDoWork(void) */
        c->esp += 4;
        return 1;
    case 0xD5A0E: { /* HRESULT IDirectSound_GetTime(this, REFERENCE_TIME *) */
        sched_time_read();
        uint32_t p = ARG(1);
        if (p) WR64(p, sched_now_100ns());
        ret_std(c, 2, 0);
        return 1;
    }
    case 0xD65AB: { /* HRESULT IDirectSound_CreateSoundBuffer(this, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER *, LPUNKNOWN) */
        dsound_init();
        uint32_t d = ARG(1);
        uint32_t flags = RD32(d + 4), bytes = RD32(d + 8), wfx = RD32(d + 12);
        if (g_nvoices >= MAX_BUFFERS) rt_fatal("DSOUND: more than %d buffers", MAX_BUFFERS);
        EnterCriticalSection(&g_lock);
        Voice *v = &g_voices[g_nvoices];
        memset(v, 0, sizeof *v);
        v->guest = mem_alloc(0x20, 16);
        read_fmt(wfx, &v->fmt);
        v->adpcm_block = -1;
        hda_reset(&g_hd[g_nvoices]);
        if (bytes) { v->data = mem_alloc(bytes, 16); v->bytes = bytes; }
        g_nvoices++;
        LeaveCriticalSection(&g_lock);
        if (g_log_kernel || g_nvoices <= 4)
            LOG("[dsound] CreateSoundBuffer flags %X bytes %X fmt %X ch %u rate %u bits %u -> %08X\n", flags, bytes,
                v->fmt.tag, v->fmt.channels, v->fmt.rate, v->fmt.bits, v->guest);
        WR32(ARG(2), v->guest);
        ret_std(c, 4, 0);
        return 1;
    }
    case 0xD67AC: { /* HRESULT DirectSoundCreateStream(LPCDSSTREAMDESC, LPDIRECTSOUNDSTREAM *) */
        dsound_init();
        uint32_t d = ARG(0);
        uint32_t flags = RD32(d), maxpk = RD32(d + 4), wfx = RD32(d + 8), cb = RD32(d + 12);
        if (cb) rt_fatal("DSOUND: stream completion callback %08X not implemented", cb);
        EnterCriticalSection(&g_lock);
        Stream *s = &g_stream;
        if (!s->guest) {
            s->guest = mem_alloc(0x20, 16);
            WR32(s->guest, g_stream_vtbl);
            s->fifo = malloc(FIFO_BYTES);
        }
        read_fmt(wfx, &s->fmt);
        s->rd = s->wr = 0;
        s->frac = 0;
        s->paused = 0;
        LeaveCriticalSection(&g_lock);
        LOG("[dsound] CreateStream flags %X packets %u fmt %X ch %u rate %u bits %u -> %08X\n", flags, maxpk,
            s->fmt.tag, s->fmt.channels, s->fmt.rate, s->fmt.bits, s->guest);
        WR32(ARG(1), s->guest);
        ret_std(c, 2, 0);
        return 1;
    }
    case 0xD5ADA: { /* HRESULT IDirectSoundStream_Pause(this, DWORD dwPause): 0 resume, 1 pause */
        if (ARG(0) != g_stream.guest) rt_fatal("DSOUND: Pause on unknown stream %08X", ARG(0));
        EnterCriticalSection(&g_lock);
        g_stream.paused = ARG(1) != 0;
        LeaveCriticalSection(&g_lock);
        ret_std(c, 2, 0);
        return 1;
    }
    }

    /* IDirectSoundBuffer_* */
    int nargs;
    switch (va) {
    case 0xD5A2A: case 0xD5A46: case 0xD5A9E: case 0xD5DE7: case 0xD5E03: nargs = 2; break;
    case 0xD5ABA: case 0xD6295: nargs = 3; break;
    case 0xD5A62: nargs = 4; break;
    case 0xD5A86: nargs = 1; break;
    default: return 0;
    }
    static int dslog = -1;
    if (dslog < 0) { const char *e = getenv("GT_DSLOG"); dslog = e && *e == '1'; }
    if (dslog) LOG("[dsound] %05X(%08X, %08X, %08X, %08X)\n", va, ARG(0), ARG(1), ARG(2), ARG(3));
    EnterCriticalSection(&g_lock);
    Voice *v = voice_of(ARG(0));
    uint32_t eax = 0;
    {   /* GT_MUSLOG=1 (test): the music buffers' volume / bins / play / stop calls */
        static int ml = -1; if (ml < 0) { const char *e = getenv("GT_MUSLOG"); ml = e && *e == '1'; }
        if (ml && voice_is_music(v) && va != 0xD5A9E && va != 0xD5ABA)
            LOG("[mus] t=%.2f %05X buf %08X a1 %08X a2 %08X a3 %08X (vol %d bins %d %d playing %d)\n", sched_now_100ns() / 1e7, va, ARG(0),
                ARG(1), ARG(2), ARG(3), v->volume, v->bin_vol[0], v->bin_vol[1], v->playing);
        if (ml && voice_is_music(v) && va == 0xD5A46 && ARG(1)) {
            uint32_t mb = ARG(1), n = RD32(mb), pr = RD32(mb + 4);
            for (uint32_t i = 0; i < n && i < 8 && pr; i++) LOG("[mus]   bin %u vol %d\n", RD32(pr + i * 8), (int32_t)RD32(pr + i * 8 + 4));
        }
    }
    switch (va) {
    case 0xD5A2A: /* SetVolume(this, LONG) */
        v->volume = (int32_t)ARG(1);
        break;
    case 0xD5A46: { /* SetMixBinVolumes(this, LPCDSMIXBINS {count, {bin, LONG volume}*}): only the front pair is
                     * modeled. The game mutes stopped music streams here (-10000), not with Stop. */
        uint32_t mb = ARG(1);
        uint32_t n = mb ? RD32(mb) : 0, pairs = mb ? RD32(mb + 4) : 0;
        for (uint32_t i = 0; i < n && i < 8 && pairs; i++) {
            uint32_t bin = RD32(pairs + i * 8);
            if (bin < 2) v->bin_vol[bin] = (int32_t)RD32(pairs + i * 8 + 4);
        }
        break;
    }
    case 0xD5A62: /* Play(this, reserved, reserved, DWORD flags) */
        v->looping = (ARG(3) & DSBPLAY_LOOPING) != 0;
        if (ARG(3) & DSBPLAY_FROMSTART) v->pos = 0;
        v->playing = 1;
        v->song = voice_song(v);
        v->group = v->data && v->fmt.tag == WAVE_FORMAT_XBOX_ADPCM && !voice_is_music(v) ? snd_group(g_mem + v->data, v->bytes) : 0;
        if (v->data && v->fmt.tag == WAVE_FORMAT_XBOX_ADPCM && !voice_is_music(v)) hda_play(&g_hd[v - g_voices], g_mem + v->data, v->bytes);
        {   /* GT_SNDLOG=1: which sound starts (its first 16 data bytes name it: tools/vbk_names.py) */
            static int sl = -1; if (sl < 0) { const char *e = getenv("GT_SNDLOG"); sl = e && *e == '1'; }
            if (sl && v->data && v->bytes >= 64) { const uint8_t *q = g_mem + v->data + 36;
                LOG("[snd] %u Hz %u bytes vol %d loop %d group %d : %02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n", v->freq ? v->freq : v->fmt.rate, v->bytes, v->volume, v->looping, v->group,
                    q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], q[8], q[9], q[10], q[11], q[12], q[13], q[14], q[15]); }
        }
        break;
    case 0xD5A86: /* Stop(this) */
        v->playing = 0;
        break;
    case 0xD5A9E: { /* GetStatus(this, LPDWORD) */
        sched_time_read();
        uint32_t st = v->playing ? DSBSTATUS_PLAYING | (v->looping ? DSBSTATUS_LOOPING : 0) : 0;
        if (ARG(1)) WR32(ARG(1), st);
        break;
    }
    case 0xD5ABA: { /* GetCurrentPosition(this, LPDWORD play, LPDWORD write) */
        sched_time_read();
        uint32_t play = frames_to_bytes(&v->fmt, (uint32_t)v->pos);
        uint32_t lead = frames_to_bytes(&v->fmt, (v->freq ? v->freq : v->fmt.rate) / 100 + 64);   /* ~10 ms */
        uint32_t write = v->bytes ? (play + lead) % v->bytes : 0;
        {   /* GT_DSGAP=<ms>: log position polls on a playing looped buffer that come more than ms apart */
            static int gap = -1;
            static uint32_t last_buf; static uint64_t last_t;
            if (gap < 0) { const char *e = getenv("GT_DSGAP"); gap = e ? atoi(e) : 0; }
            if (gap && v->playing && v->looping) {
                uint64_t now = sched_now_100ns();
                if (ARG(0) == last_buf && now - last_t >= (uint64_t)gap * 10000)
                    LOG("[dsound] poll gap %08X %.1f ms (ring %u bytes, t=%.1f s)\n", ARG(0), (now - last_t) / 1e4,
                        v->bytes, now / 1e7);
                if (ARG(0) == last_buf || !last_buf) { last_buf = ARG(0); last_t = now; }
            }
        }
        if (ARG(1)) WR32(ARG(1), play);
        if (ARG(2)) WR32(ARG(2), write);
        break;
    }
    case 0xD5DE7: /* SetFormat(this, LPCWAVEFORMATEX) */
        read_fmt(ARG(1), &v->fmt);
        v->adpcm_block = -1;
        if (dslog) LOG("[dsound]   fmt %X ch %u rate %u bits %u align %u\n", v->fmt.tag, v->fmt.channels, v->fmt.rate,
                       v->fmt.bits, v->fmt.block_align);
        break;
    case 0xD5E03: /* SetFrequency(this, DWORD): 0 = format rate */
        v->freq = ARG(1);
        break;
    case 0xD6295: /* SetBufferData(this, LPVOID, DWORD bytes) */
        v->data = ARG(1);
        v->bytes = ARG(2);
        v->pos = 0;
        v->adpcm_block = -1;
        hda_reset(&g_hd[v - g_voices]);
        break;
    }
    LeaveCriticalSection(&g_lock);
    ret_std(c, nargs, eax);
    return 1;
}
