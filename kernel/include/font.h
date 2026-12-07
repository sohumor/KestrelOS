#pragma once

#include <stdint.h>

/* KestrelOS' own 8x16 console face, designed in tools/mkfont.py and
 * emitted into kernel/font.c. Each row is one byte, bit 7 = leftmost
 * pixel. Glyphs cover ASCII 0x20..0x7E; anything else gets the box. */

#define FONT_W 8
#define FONT_H 16

#define FONT_FIRST 0x20
#define FONT_LAST  0x7E

extern const uint8_t font8x16[95][16];
extern const uint8_t font8x16_fallback[16];

/* The same 96 cells re-sampled as 4-bit coverage for antialiased
 * compositor captions.  Two pixels are packed per byte, low nibble first;
 * each 8x16 cell is therefore 64 bytes and the table has 96 cells. */
#define FONT_COV_BYTES (96 * 8 * 16 / 2)
extern const uint8_t font8x16_cov[FONT_COV_BYTES];

static inline const uint8_t *font_glyph(unsigned char c)
{
    if (c < FONT_FIRST || c > FONT_LAST)
        return font8x16_fallback;
    return font8x16[c - FONT_FIRST];
}
