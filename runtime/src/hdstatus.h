/* What really ran in HD this session (hdstatus.c): shown by the launcher and by the game's RECOMP SETTINGS page. */
#pragma once
enum { HDS_MOVIE_OFF, HDS_MOVIE_NONE, HDS_MOVIE_OPEN, HDS_MOVIE_SHOWN, HDS_MOVIE_PICTURE, HDS_MOVIE_BAD };
void hds_movie(int what, const char *name);    /* a movie started (off / no HD file / HD file open), was really shown, broke off */
void hds_audio_pack(int state, unsigned sounds, unsigned tunes);   /* 0 no pack file, 1 loaded, 2 damaged */
void hds_audio_sound(void);                    /* an HD sound / tune started; any thread, only counts */
void hds_audio_tune(void);
void hds_tick(void);                           /* renderer thread: writes out/hdstatus.ini at once for a movie or the pack, every 10 s for sounds */
const char *hds_text(int audio);               /* one line for the settings page */
