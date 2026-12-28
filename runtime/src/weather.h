/* Weather (GT_WEATHER): the particles of weather.c. */
#pragma once
#define WX_MAX 1650
enum { WX_NONE, WX_RAIN, WX_SNOW, WX_STORM, WX_BLIZZARD, WX_DUST, WX_ASH };
typedef struct { float p[3], ax[3], r, a, c[3], seed; int kind; } WxP;   /* centre, half its length (a vector), half its width, opacity, colour; kind 3 a streak, 4 a flake, 6 a cloud of smoke */
int weather_kind(void);                                  /* what falls in this level with the player's setting: WX_* */
int weather_make(WxP *o, double t, const float focus[3], const float eye[3], const float (*hero)[3], int nh);   /* t: a clock that stops with the game */
/* Roofs: every now and then the renderer hands over the level's triangles (world, 3 corners); nothing falls below them. */
void weather_roof_begin(const float focus[3]);
void weather_roof_tri(const float t[9]);
float weather_flash(double t);                           /* sheet lightning, 0 to 1 */
