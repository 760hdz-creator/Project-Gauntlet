/* Living fog: the grid of fogsim.c. */
#pragma once
#include <stdint.h>
#define FS_N 128            /* cells a side, one world unit each */
#define FS_DMAX 16.0f       /* px: x, y = how far the air was carried (world units / FS_DMAX), z = (mist - 1) / 2; signed 16 bit */
typedef struct { const int16_t *px; float x, z; int n_src, n_burst; } FogSim;   /* x, z: the grid's corner in the world */
/* now = seconds, floor_y = the height the players stand at. 0 = no level is being played. Once a real frame. */
int fogsim_step(FogSim *o, double now, float floor_y, int level);
