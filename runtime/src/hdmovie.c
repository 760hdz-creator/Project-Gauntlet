/* HD movies: pictures of an upscaled movie shown in place of the game's own 320x240 movie pictures.
 *
 * The game keeps decoding its WMV (sound and timing come from there). When it opens MOVIES\<name>.wmv and the folder
 * of HD movies holds <name>.gtm (tools/hdtex/movies.py: one JPEG per picture of the original, same order), the
 * renderer asks for picture N of that file each time the game queues its picture N on the video overlay.
 *
 * .gtm, little endian: "GTMV", u32 version (1), u32 width, u32 height, u32 count, count pairs (u32 offset, u32 size),
 * then the JPEG files.
 *
 * GT_HDMOVIES=<dir> picks the folder (default "movies" next to the exe), GT_HDMOVIES=0 turns it off.
 * GT_HDMLOG=1 logs every 30th picture with its difference to the game's picture (hdmovie_check).
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifdef _WIN32
#include <wincodec.h>
#else
#include "linux/stb_image.h"   /* JPEG decoding (linux/stb_image.c) */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "hdmovie.h"
#include "hdstatus.h"
#include "kelvin.h"
#include "rt.h"

static SRWLOCK lock = SRWLOCK_INIT;
static FILE *g_f;                    /* the open .gtm, NULL = the game's own pictures are shown */
static uint32_t g_w, g_h, g_count;
static uint32_t *g_table;            /* count pairs: offset, size */
static uint32_t g_base;              /* overlay picture counter when the game opened the movie */
static char g_name[64];
static uint8_t *g_jpg; static uint32_t g_jpg_cap;
static uint8_t *g_rgba;              /* the decoded picture, g_w x g_h */
static int g_have = -1;              /* index of the picture in g_rgba */
static int g_shown;                  /* a picture of this movie was shown */
static int g_log = -1;

static void close_locked(void) {
    if (g_f) fclose(g_f);
    g_f = NULL;
    free(g_table); g_table = NULL;
    g_have = -1;
}

void hdmovie_open(const char *guest_path) {
    size_t n = strlen(guest_path);
    if (n < 5 || _stricmp(guest_path + n - 4, ".wmv")) return;
    const char *env = getenv("GT_HDMOVIES");
    if (env && !strcmp(env, "0")) { hds_movie(HDS_MOVIE_OFF, ""); return; }
    const char *base = guest_path + n - 4;
    while (base > guest_path && base[-1] != '\\' && base[-1] != '/') base--;
    char name[64], path[MAX_PATH];
    size_t len = (size_t)(guest_path + n - 4 - base);
    if (len >= sizeof name) return;
    for (size_t i = 0; i < len; i++) name[i] = (char)tolower((unsigned char)base[i]);
    name[len] = 0;
    snprintf(path, sizeof path, "%s/%s.gtm", env && *env ? env : "movies", name);

    AcquireSRWLockExclusive(&lock);
    close_locked();
    g_base = nv2a_overlay_count();
    g_shown = 0;
    FILE *f = fopen(path, "rb");
    uint32_t hd[5];
    if (f && fread(hd, 4, 5, f) == 5 && !memcmp(hd, "GTMV", 4) && hd[1] == 1 && hd[2] && hd[3] && hd[2] <= 4096 &&
        hd[3] <= 4096 && hd[4] && hd[4] < 1000000) {
        uint32_t *t = malloc(hd[4] * 8);
        uint8_t *px = realloc(g_rgba, (size_t)hd[2] * hd[3] * 4);
        if (t && px && fread(t, 8, hd[4], f) == hd[4]) {
            g_f = f; f = NULL;
            g_table = t; t = NULL;
            g_w = hd[2]; g_h = hd[3]; g_count = hd[4];
            snprintf(g_name, sizeof g_name, "%s", name);
            LOG("[hdmovie] %s: %ux%u, %u pictures\n", path, g_w, g_h, g_count);
        }
        if (px) g_rgba = px;
        free(t);
    }
    if (!g_f) LOG("[hdmovie] %s: %s\n", path, f ? "not a good HD movie file" : "no such file, the original movie is shown");
    hds_movie(g_f ? HDS_MOVIE_OPEN : f ? HDS_MOVIE_BAD : HDS_MOVIE_NONE, name);
    if (f) fclose(f);
    ReleaseSRWLockExclusive(&lock);
}

#ifdef _WIN32
static int decode(const uint8_t *jpg, uint32_t size) {
    static _Thread_local IWICImagingFactory *wic;
    if (!wic) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                    (void **)&wic))) { wic = NULL; return 0; }
    }
    IWICStream *st = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    UINT w = 0, h = 0;
    int ok = 0;
    if (FAILED(IWICImagingFactory_CreateStream(wic, &st))) goto out;
    if (FAILED(IWICStream_InitializeFromMemory(st, (BYTE *)jpg, size))) goto out;
    if (FAILED(IWICImagingFactory_CreateDecoderFromStream(wic, (IStream *)st, NULL, WICDecodeMetadataCacheOnDemand, &dec)))
        goto out;
    if (FAILED(IWICBitmapDecoder_GetFrame(dec, 0, &frame))) goto out;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(wic, &conv))) goto out;
    if (FAILED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppRGBA,
                                              WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))) goto out;
    IWICFormatConverter_GetSize(conv, &w, &h);
    if (w != g_w || h != g_h) goto out;
    ok = SUCCEEDED(IWICFormatConverter_CopyPixels(conv, NULL, w * 4, w * h * 4, g_rgba));
out:
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (st) IWICStream_Release(st);
    return ok;
}
#else
static int decode(const uint8_t *jpg, uint32_t size) {
    int w, h, n;
    uint8_t *px = stbi_load_from_memory(jpg, (int)size, &w, &h, &n, 4);
    if (!px) return 0;
    int ok = (uint32_t)w == g_w && (uint32_t)h == g_h;
    if (ok) memcpy(g_rgba, px, (size_t)w * h * 4);
    stbi_image_free(px);
    return ok;
}
#endif

const uint8_t *hdmovie_frame(uint32_t ov_frames, uint32_t *w, uint32_t *h, uint32_t *index) {
    const uint8_t *ret = NULL;
    AcquireSRWLockExclusive(&lock);
    if (g_f && ov_frames > g_base) {
        uint32_t i = ov_frames - g_base - 1;
        if (i < g_count) {
            if ((int)i != g_have) {
                uint32_t off = g_table[i * 2], size = g_table[i * 2 + 1];
                g_have = -1;
                if (size > g_jpg_cap) {
                    uint8_t *p = realloc(g_jpg, size + 65536);
                    if (p) { g_jpg = p; g_jpg_cap = size + 65536; }
                }
                if (size && size <= g_jpg_cap && !fseek(g_f, (long)off, SEEK_SET) && fread(g_jpg, 1, size, g_f) == size &&
                    decode(g_jpg, size)) {
                    g_have = (int)i;
                    if (!g_shown) { g_shown = 1; hds_movie(HDS_MOVIE_SHOWN, g_name); }
                    hds_movie(HDS_MOVIE_PICTURE, g_name);
                }
                else {
                    LOG("[hdmovie] %s: picture %u unreadable, back to the game's own pictures\n", g_name, i);
                    hds_movie(HDS_MOVIE_BAD, g_name);
                    close_locked();
                }
            }
            if (g_have == (int)i) { ret = g_rgba; *w = g_w; *h = g_h; *index = i; }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return ret;
}

/* GT_HDMLOG=1: how far the HD picture is from the game's picture (YUY2), as the mean luma difference over a
 * 32 x 24 grid, and the same for the HD picture before it. "prev" clearly below "this" for many pictures in a row
 * would mean the two movies are one picture apart. */
void hdmovie_check(uint32_t index, const uint8_t *yuy2, uint32_t w, uint32_t h, uint32_t pitch) {
    static uint8_t prev[32 * 24];
    static int have_prev;
    if (g_log < 0) g_log = getenv("GT_HDMLOG") != NULL;
    if (!g_log) return;
    uint8_t cur[32 * 24];
    uint32_t d_cur = 0, d_prev = 0;
    for (int gy = 0; gy < 24; gy++)
        for (int gx = 0; gx < 32; gx++) {
            uint32_t sx = (gx * 2 + 1) * w / 64, sy = (gy * 2 + 1) * h / 48;
            uint32_t hx = (gx * 2 + 1) * g_w / 64, hy = (gy * 2 + 1) * g_h / 48;
            int y = (yuy2[sy * pitch + sx * 2] - 16) * 255 / 219;
            const uint8_t *p = g_rgba + ((size_t)hy * g_w + hx) * 4;
            int l = (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;
            cur[gy * 32 + gx] = (uint8_t)l;
            d_cur += (uint32_t)abs(l - y);
            d_prev += (uint32_t)abs(prev[gy * 32 + gx] - y);
        }
    if (index % 30 == 0 || d_cur > 20 * 768)
        LOG("[hdmovie] %s picture %u: luma difference %.1f (previous HD picture %.1f)\n", g_name, index, d_cur / 768.0,
            have_prev ? d_prev / 768.0 : -1.0);
    memcpy(prev, cur, sizeof prev);
    have_prev = 1;
}
