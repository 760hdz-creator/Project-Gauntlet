/* HD audio: finished replacements for the game's sounds and music, and the mix that goes with them (hdaudio.c). */
#pragma once
#include <stdint.h>

typedef struct {                /* beside each DSOUND voice (dsound.c g_hd) */
    int snd;                    /* bank sound: entry in the pack, -1 = none (then the game's own is heard) */
    int tune;                   /* music ring: entry in the pack, -1 = not known (yet) */
    int chan;                   /* music ring: the tune's channel */
    uint32_t tblock;            /* music ring: the tune's block that sits in ring block rblock */
    int32_t rblock;
    double tpos;                /* music ring: position in the HD tune */
    float m;                    /* 0 = the game's own sound, 1 = HD */
} HdVoice;

void hda_settings(void);        /* reads the GT_HDAUDIO... settings; the first call opens the pack */
int  hda_on(void);              /* the HD mix is in use */
float hda_level(void);          /* its level: movies and the achievement chime go down with it */
void hda_reset(HdVoice *h);
uint64_t hda_sound_hash(const uint8_t *data, uint32_t bytes);                         /* a bank sound's hash (pack.py, sndcat.py) */
void hda_play(HdVoice *h, const uint8_t *data, uint32_t bytes);                       /* a bank sound starts: look it up */
void hda_begin(int n);
/* Adds n frames of one voice to the mix. own: the same frames as the game's mixer makes them (volume included); pos, step,
 * looping, data, bytes: the voice as it was before them; gl, gr: its volume; music: one of the two music rings */
void hda_voice(HdVoice *h, const float *own, int n, const uint8_t *data, uint32_t bytes, double pos, double step, int looping,
               float gl, float gr, int music);
void hda_end(float *out, int n, float sfx_gain);                                      /* the finished mix is added to out */
void hda_limit(float *out, int n);                                                    /* last step, 2 ms late */
