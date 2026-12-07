#pragma once

#include <stdint.h>

/* Kernel caption-face re-sampler.
 *
 * This is the exact integer form of tools/mkfont.py's bitmap -> bilinear
 * contour -> area-sampling pipeline.  The kernel cannot use floating point
 * (it is built with general-registers-only codegen), so every coordinate is
 * represented as an exact rational number and the gamma correction is a
 * table indexed by the integer sub-sample hit count.  A host-side oracle
 * comparison against mkfont.py showed zero differing coverage pixels for
 * the 6x12, 12x24 and 16x32 faces. */

#define WM_CAPTION_GLYPHS 96   /* ASCII 0x20..0x7e plus one fallback cell */
#define WM_CAPTION_SUB    8

struct wm_caption_face_spec {
    int w, h;
    int thresh_num, thresh_den;
    int gain_permille;
};

#define WM_CAPTION_FACE_6X12   { 6, 12, 44, 100, 1300 }
#define WM_CAPTION_FACE_12X24  { 12, 24, 50, 100, 1000 }
#define WM_CAPTION_FACE_16X32  { 16, 32, 50, 100, 1000 }

static inline int wm_caption_floor_div(int n, int d)
{
    int q = n / d;

    if ((n % d) && ((n < 0) != (d < 0)))
        q--;
    return q;
}

static inline unsigned wm_caption_bit(const uint8_t bm[16], int x, int y)
{
    if (x < 0 || y < 0 || x >= 8 || y >= 16)
        return 0;
    return bm[y] & (0x80u >> x) ? 1u : 0u;
}

static inline unsigned wm_caption_gamma(unsigned hit, int gain_permille)
{
    static const uint8_t gain1000[65] = {
        0,1,1,2,2,2,3,3,3,4,4,4,5,5,5,5,
        6,6,6,6,7,7,7,7,7,8,8,8,8,9,9,9,
        9,9,10,10,10,10,10,11,11,11,11,11,11,12,12,12,
        12,12,13,13,13,13,13,13,14,14,14,14,14,14,15,15,
        15
    };
    static const uint8_t gain1300[65] = {
        0,1,2,2,2,3,3,4,4,4,5,5,5,6,6,6,
        7,7,7,8,8,8,8,9,9,9,10,10,10,10,11,11,
        11,11,12,12,12,12,12,13,13,13,13,14,14,14,14,15,
        15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
        15
    };

    if (hit > 64)
        hit = 64;
    return gain_permille >= 1300 ? gain1300[hit] : gain1000[hit];
}

/* Coverage level for target pixel (tx,ty), in 0..15.  Coordinates are
 * exact: xu = xn/(2*tw), yv = yn/(2*th), both already shifted by the
 * half-pixel offset used by mkfont.py's bilinear reconstruction. */
static inline unsigned wm_caption_level(const uint8_t bm[16],
                                        const struct wm_caption_face_spec *spec,
                                        int tx, int ty)
{
    int dx = 2 * spec->w;
    int dy = 2 * spec->h;
    unsigned hit = 0;
    int a, b;

    for (b = 0; b < WM_CAPTION_SUB; b++) {
        int yn = 32 * ty + 4 * b + 2 - spec->h;
        int j = wm_caption_floor_div(yn, dy);
        int yr = yn - j * dy;

        for (a = 0; a < WM_CAPTION_SUB; a++) {
            int xn = 16 * tx + 2 * a + 1 - spec->w;
            int i = wm_caption_floor_div(xn, dx);
            int xr = xn - i * dx;
            unsigned c00 = wm_caption_bit(bm, i, j);
            unsigned c10 = wm_caption_bit(bm, i + 1, j);
            unsigned c01 = wm_caption_bit(bm, i, j + 1);
            unsigned c11 = wm_caption_bit(bm, i + 1, j + 1);
            int num = (int)c00 * (dx - xr) * (dy - yr) +
                      (int)c10 * xr * (dy - yr) +
                      (int)c01 * (dx - xr) * yr +
                      (int)c11 * xr * yr;

            if (num * spec->thresh_den >=
                spec->thresh_num * dx * dy)
                hit++;
        }
    }
    return wm_caption_gamma(hit, spec->gain_permille);
}

static inline unsigned wm_caption_hexart_level(char c)
{
    if (c == '#')
        return 15;
    if (c >= '0' && c <= '9')
        return (unsigned)(c - '0');
    if (c >= 'a' && c <= 'f')
        return (unsigned)(c - 'a' + 10);
    return 0;
}

/* Hand corrections from libgui/mkfont_user.py for the eight glyphs whose
 * one-pixel counters cannot survive the 0.75x resample.  Rows are exactly
 * six pixels wide and concatenated; missing bottom rows are zero. */
static inline const char *wm_caption_small_override(char c)
{
    switch (c) {
    case '#':
        return "......"
               "......"
               "......"
               ".d.d.."
               "adada."
               ".d.d.."
               "adada."
               ".d.d.."
               ".d.d..";
    case '%':
        return "......"
               "......"
               "......"
               "cc...a"
               "cc..a."
               "...a.."
               "..a..."
               ".a..cc"
               "a...cc";
    case '&':
        return "......"
               ".dd..."
               "d..d.."
               "d..d.."
               ".dd..."
               "dd.d.."
               "d..d.d"
               "d...dd"
               ".ddd.d";
    case '@':
        return "......"
               ".dddd."
               "d....d"
               "d.dd.d"
               "d.d.dd"
               "d.d.dd"
               "d.ddd."
               "d....."
               ".dddd.";
    case 'M':
        return "......"
               "d...d."
               "dd.dd."
               "d.d.d."
               "d...d."
               "d...d."
               "d...d."
               "d...d."
               "d...d.";
    case 'W':
        return "......"
               "c...c."
               "c...c."
               "c...c."
               "c...c."
               "c...c."
               "c.a.c."
               "c.e.c."
               ".ded..";
    case 'm':
        return "......"
               "......"
               "......"
               "......"
               "ddddd."
               "d.d.d."
               "d.d.d."
               "d.d.d."
               "d.d.d.";
    case 'w':
        return "......"
               "......"
               "......"
               "......"
               "c...c."
               "c...c."
               "c.a.c."
               "c.e.c."
               ".ded..";
    default:
        return 0;
    }
}

static inline void wm_caption_emit_override(const char *art, int tw, int th,
                                            uint8_t *out)
{
    int x, y;

    for (y = 0; y < th; y++) {
        for (x = 0; x < tw; x += 2) {
            int pos = y * tw + x;
            unsigned lo = pos < tw * 9 ? wm_caption_hexart_level(art[pos]) : 0;
            unsigned hi = pos + 1 < tw * 9 ? wm_caption_hexart_level(art[pos + 1]) : 0;
            *out++ = (uint8_t)(lo | (hi << 4));
        }
    }
}

static inline void wm_caption_emit_cell(const uint8_t bm[16],
                                        const struct wm_caption_face_spec *spec,
                                        uint8_t *out)
{
    int x, y;

    for (y = 0; y < spec->h; y++) {
        for (x = 0; x < spec->w; x += 2) {
            unsigned lo = wm_caption_level(bm, spec, x, y);
            unsigned hi = x + 1 < spec->w
                        ? wm_caption_level(bm, spec, x + 1, y) : 0;
            *out++ = (uint8_t)(lo | (hi << 4));
        }
    }
}

/* Build one packed 4-bit coverage face from the kernel's 95 ASCII glyphs
 * plus fallback. `out` must hold WM_CAPTION_GLYPHS*w*h/2 bytes. */
static inline void wm_caption_build_face(const uint8_t glyphs[95][16],
                                         const uint8_t fallback[16],
                                         const struct wm_caption_face_spec *spec,
                                         uint8_t *out)
{
    int cell_bytes = spec->w * spec->h / 2;
    int i;

    for (i = 0; i < WM_CAPTION_GLYPHS; i++) {
        const uint8_t *bm = i < 95 ? glyphs[i] : fallback;
        const char *override_art = 0;
        char c = (char)(0x20 + i);

        if (spec->w == 6 && spec->h == 12 && i < 95)
            override_art = wm_caption_small_override(c);
        if (override_art)
            wm_caption_emit_override(override_art, spec->w, spec->h, out);
        else
            wm_caption_emit_cell(bm, spec, out);
        out += cell_bytes;
    }
}
