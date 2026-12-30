/* The proof that the HD movies, the HD audio and the HD characters are in use: counts what was really shown and heard and writes it to
 * out/hdstatus.ini. The launcher (installer/setup.cpp) shows it as "Last play". Failing to write it changes nothing. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "hdstatus.h"
#include "hdaudio.h"
#include "uilang.h"

static struct { int on, hd, orig, bad, pictures; char last[64], broken[64]; } mov;
static struct { int state; unsigned sounds, tunes; } aud = { -1, 0, 0 };
static struct { int state; volatile LONG hd, orig; char last[64], broken[64]; } mdl = { -1 };   /* state: 0 off or no folder, 1 on */
static volatile LONG n_sound, n_tune;
static int dirty;

void hds_movie(int what, const char *name) {
    switch (what) {
    case HDS_MOVIE_OFF: mov.on = 0; mov.orig++; break;
    case HDS_MOVIE_NONE: mov.on = 1; mov.orig++; break;
    case HDS_MOVIE_OPEN: mov.on = 1; break;
    case HDS_MOVIE_SHOWN: mov.hd++; snprintf(mov.last, sizeof mov.last, "%s", name); break;
    case HDS_MOVIE_PICTURE: mov.pictures++; return;   /* every picture: no write for it */
    case HDS_MOVIE_BAD: mov.bad++; snprintf(mov.broken, sizeof mov.broken, "%s", name); break;
    }
    dirty = 1;
}
void hds_audio_pack(int state, unsigned sounds, unsigned tunes) { aud.state = state; aud.sounds = sounds; aud.tunes = tunes; dirty = 1; }
void hds_audio_sound(void) { InterlockedIncrement(&n_sound); }
void hds_audio_tune(void) { InterlockedIncrement(&n_tune); }

void hds_model(int what, const char *key) {   /* the game's thread and the loading threads */
    switch (what) {
    case HDS_MODEL_OFF: mdl.state = 0; break;
    case HDS_MODEL_ON: mdl.state = 1; break;
    case HDS_MODEL_NONE: InterlockedIncrement(&mdl.orig); break;
    case HDS_MODEL_SHOWN: InterlockedIncrement(&mdl.hd); snprintf(mdl.last, sizeof mdl.last, "%s", key); break;
    case HDS_MODEL_BAD: InterlockedIncrement(&mdl.orig); snprintf(mdl.broken, sizeof mdl.broken, "%s", key); break;
    }
    dirty = 1;
}

void hds_tick(void) {
    static DWORD next; static LONG s0, t0; static int on0 = -1;
    DWORD now = GetTickCount();
    LONG s = n_sound, t = n_tune; int on = hda_on();
    if ((!dirty && (int32_t)(now - next) < 0) || (!dirty && s == s0 && t == t0 && on == on0)) return;
    next = now + 10000; dirty = 0; s0 = s; t0 = t; on0 = on;
    FILE *f = fopen("out/hdstatus.ini", "wb");
    if (!f) return;
    char when[40] = ""; time_t tt = time(NULL); struct tm *tm = localtime(&tt);
    if (tm) strftime(when, sizeof when, "%b %d, %I:%M %p", tm);
    fprintf(f, "[last]\r\ntime=%s\r\nmovies=%d\r\nmovies_hd=%d\r\nmovies_original=%d\r\nmovies_bad=%d\r\nmovies_pictures=%d\r\nmovies_last=%s\r\nmovies_broken=%s\r\n",
            when, mov.on, mov.hd, mov.orig, mov.bad, mov.pictures, mov.last, mov.broken);
    fprintf(f, "audio=%d\r\naudio_pack=%d\r\naudio_sounds=%ld\r\naudio_tunes=%ld\r\n", on, aud.state, (long)s, (long)t);
    if (mdl.state >= 0)
        fprintf(f, "models=%d\r\nmodels_hd=%ld\r\nmodels_original=%ld\r\nmodels_last=%s\r\nmodels_broken=%s\r\n", mdl.state, (long)mdl.hd, (long)mdl.orig, mdl.last, mdl.broken);
    fclose(f);
}

const char *hds_text(int what) {
    static char b[3][200];
    if (what == 2) {
        if (mdl.broken[0]) snprintf(b[2], sizeof b[2], ui_t("Problem: the HD files of %s are damaged."), mdl.broken);
        else if (mdl.hd) snprintf(b[2], sizeof b[2], ui_t(mdl.hd == 1 ? "Working: %ld HD character shown so far. A change counts from the next start." : "Working: %ld HD characters shown so far. A change counts from the next start."), (long)mdl.hd);
        else if (mdl.state == 0) snprintf(b[2], sizeof b[2], "%s", ui_t("Off, or no HD characters next to the game. A change counts from the next start."));
        else if (mdl.orig) snprintf(b[2], sizeof b[2], "%s", ui_t("NOT working: no HD files found for the characters played so far."));
        else snprintf(b[2], sizeof b[2], "%s", ui_t("No HD character shown yet this session."));
    } else if (what) {
        if (aud.state == 1) snprintf(b[1], sizeof b[1], ui_t(hda_on() ? "Working: %ld HD sounds and %ld HD tunes played so far." : "Off. The HD audio file is loaded and good."), (long)n_sound, (long)n_tune);
        else snprintf(b[1], sizeof b[1], "%s", ui_t(aud.state == 2 ? "NOT working: hdaudio.pak is damaged." : "NOT working: hdaudio.pak was not found next to the game."));
        if (aud.state < 0) snprintf(b[1], sizeof b[1], "%s", ui_t("Off."));
    } else {
        if (mov.bad) snprintf(b[0], sizeof b[0], ui_t("Problem: the HD file of %s is damaged."), mov.broken);
        else if (mov.hd) snprintf(b[0], sizeof b[0], ui_t(mov.hd == 1 ? "Working: %d movie shown in HD so far (last: %s)." : "Working: %d movies shown in HD so far (last: %s)."), mov.hd, mov.last);
        else if (mov.on && mov.orig) snprintf(b[0], sizeof b[0], "%s", ui_t("NOT working: no HD files found for the movies played so far."));
        else snprintf(b[0], sizeof b[0], "%s", ui_t("No HD movie shown yet this session."));
    }
    return b[what];
}
