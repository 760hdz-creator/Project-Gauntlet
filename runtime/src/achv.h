/* Achievements (achv.c): the recomp's own, read from the game's memory, never written to it. */
#pragma once
#include <stdint.h>

enum { ACHV_COUNT = 23 };
typedef struct { const char *id, *name, *desc; } AchvDef;
extern const AchvDef kAchv[ACHV_COUNT];

void achv_tick(void);                 /* once per shown frame (invui.c): checks the conditions */
int achv_unlocked(int i);
int achv_unlocked_count(void);
void achv_preview(int i);             /* shows achievement i's pop-up again (ACHIEVEMENTS page); nothing is saved */
void achv_movie(uint32_t id);         /* init_gamemovie (hle.c hook) */

/* The pop-up on screen now: 0 = none. t = seconds since it came up, of total seconds. */
int achv_popup(const AchvDef **def, float *t, float *total);

/* Adds the unlock sound to n stereo frames at 48 kHz (dsound.c mixer); gain = the sound effects volume. */
void achv_mix(float *out, int n, float gain);
