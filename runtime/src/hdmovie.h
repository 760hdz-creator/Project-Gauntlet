/* HD movies (hdmovie.c): upscaled pictures in place of the game's own movie pictures. */
#ifndef HDMOVIE_H
#define HDMOVIE_H
#include <stdint.h>

/* fs.c: the game opened a file; a MOVIES\<name>.wmv starts (or ends) the HD movie of that name. */
void hdmovie_open(const char *guest_path);
/* Renderer: the RGBA picture for the overlay picture counter, or NULL when the game's own picture must be shown. */
const uint8_t *hdmovie_frame(uint32_t ov_frames, uint32_t *w, uint32_t *h, uint32_t *index);
/* GT_HDMLOG=1: log how far the HD picture is from the game's YUY2 picture. */
void hdmovie_check(uint32_t index, const uint8_t *yuy2, uint32_t w, uint32_t h, uint32_t pitch);
#endif
