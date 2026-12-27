/* HD texture replacement: PCSX2-format packs (<TEX0 hash>-<CLUT hash>-<bits>.png).
 * The Xbox build keeps the PS2 8-bit indexed textures, so the PS2 hashes can be rebuilt from the Xbox data. */
#pragma once
#include <stdint.h>
#include <d3d11.h>

int hdtex_enabled(void);
/* idx: linear 8-bit indices (w*h). pal: guest A8R8G8B8 palette (pal_len entries). Returns a pack entry id or -1. */
const char *hdtex_path(int id);
int hdtex_find(const uint8_t *idx, int w, int h, const uint32_t *pal, uint32_t pal_len);
/* FNV-1a 64 of the four pack key texts hdtex_find tries for this texture (0 = that try does not apply). Works without
 * a pack: the materials table (pbr_builtin.h) is keyed by them. */
void hdtex_keys(const uint8_t *idx, int w, int h, const uint32_t *pal, uint32_t pal_len, uint64_t out[4]);
/* The entry's texture with a new reference once it is loaded; NULL while it is loading (the first call queues it)
 * or when it failed. */
ID3D11ShaderResourceView *hdtex_get(ID3D11Device *dev, int id);
/* Loaded HD textures use more VRAM than the budget (GT_HDVRAM=<MB>, default half the adapter's). */
int hdtex_over_budget(void);
/* Free loaded HD textures that no texture cache entry holds, oldest first, until under the budget. */
void hdtex_trim(ID3D11Device *dev);
/* A picture file as a texture with mips, made on the calling thread; mean = 0xRRGGBB of the picture. NULL on failure. */
ID3D11ShaderResourceView *hdtex_load_file(ID3D11Device *dev, const char *path, int *pw, int *ph, uint32_t *mean);
