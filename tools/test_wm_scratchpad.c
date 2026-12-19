#include <stdio.h>
#include <stdint.h>

#include "wm_caption.h"
#include "wm_metrics.h"
#include "wm_scratchpad.h"

/* The build links this geometry-only test without kernel objects.  Including
 * the generated font translation unit here keeps the canonical bitmap input
 * under test without changing host-test build wiring. */
#include "../kernel/font.c"

#define EXPECT(x) do { \
    if (!(x)) { \
        fprintf(stderr, "wm scratchpad test failed at line %d: %s\n", \
                __LINE__, #x); \
        return 1; \
    } \
} while (0)

static int test_sequence_cycle(void)
{
    struct wm_scratchpad_clock clock;
    int32_t seq[3] = {0, 0, 0};
    uint8_t present[3] = {1, 1, 1};

    wm_scratchpad_reset(&clock);
    seq[0] = wm_scratchpad_mark_moved(&clock);  /* first, oldest */
    seq[1] = wm_scratchpad_mark_moved(&clock);
    seq[2] = wm_scratchpad_mark_moved(&clock);  /* most recent */
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 2);

    /* Hiding through scratchpad-show demotes the visible entry behind all
     * existing positive entries. The cycle is therefore 2,1,0,2.... */
    seq[2] = wm_scratchpad_mark_hidden(&clock);
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 1);
    seq[1] = wm_scratchpad_mark_hidden(&clock);
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 0);
    seq[0] = wm_scratchpad_mark_hidden(&clock);
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 2);

    /* Re-moving a window makes it most-recent again. Closing it (represented
     * by clearing present) requires no queue removal or stale-entry pruning. */
    seq[0] = wm_scratchpad_mark_moved(&clock);
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 0);
    present[0] = 0;
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 2);
    present[2] = 0;
    EXPECT(wm_scratchpad_pick(seq, present, 3) == 1);
    present[1] = 0;
    EXPECT(wm_scratchpad_pick(seq, present, 3) == -1);
    return 0;
}

static int test_predicates(void)
{
    EXPECT(wm_scratchpad_hidden(true, false));
    EXPECT(!wm_scratchpad_hidden(true, true));
    EXPECT(!wm_scratchpad_hidden(false, false));

    /* Both hidden and shown scratchpad windows are formation-exempt. The
     * shown case is floating too, but this predicate is the invariant the
     * compositor uses so the exemption cannot depend on that secondary bit. */
    EXPECT(wm_scratchpad_tiling_excluded(true, false));
    EXPECT(wm_scratchpad_tiling_excluded(true, true));
    EXPECT(!wm_scratchpad_tiling_excluded(false, false));

    /* The hide-fade ghost exists only for a scratchpad window that is
     * logically hidden and still animating; every other combination is an
     * ordinary visible/hidden window. */
    EXPECT(wm_scratchpad_fade_ghost(true, false, true));
    EXPECT(!wm_scratchpad_fade_ghost(true, false, false));
    EXPECT(!wm_scratchpad_fade_ghost(true, true, true));
    EXPECT(!wm_scratchpad_fade_ghost(false, false, true));
    EXPECT(!wm_scratchpad_fade_ghost(false, true, true));
    EXPECT(!wm_scratchpad_fade_ghost(false, false, false));
    return 0;
}

static int test_geometry(void)
{
    int x = 0, y = 0, w = 0, h = 0;

    wm_scratchpad_geometry(1280, 800, 34, 60, 30, 2, &x, &y, &w, &h);
    EXPECT(w == 832 && h == 520);
    EXPECT(x == 224 && y == 142);

    /* The decorated frame, rather than only the client rectangle, is centered
     * in the work area. */
    EXPECT(x - 2 + (w + 4) / 2 == 1280 / 2);
    EXPECT(y - 32 + (h + 34) / 2 == 34 + (800 - 34 - 60) / 2);

    wm_scratchpad_center_rect(1280, 800, 34, 60, 30, 2, 640, 480,
                              &x, &y);
    EXPECT(x == 320 && y == 162);
    return 0;
}

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;

    while (n--) {
        h ^= *p++;
        h *= 16777619u;
    }
    return h;
}

static int test_scale_metrics(void)
{
    /* Zero is the compatibility/unspecified value and means normal. Ties
     * snap downward exactly as libgui's tier selection does. */
    EXPECT(wm_ui_scale_normalize(0) == K_WM_FONT_SCALE_NORMAL);
    EXPECT(wm_ui_scale_normalize(74) == K_WM_FONT_SCALE_SMALL);
    EXPECT(wm_ui_scale_normalize(125) == K_WM_FONT_SCALE_NORMAL);
    EXPECT(wm_ui_scale_normalize(176) == K_WM_FONT_SCALE_HUGE);
    EXPECT(wm_ui_scale_normalize(1000) == K_WM_FONT_SCALE_HUGE);

    /* Normal-scale regression invariants: every historical fixed metric is
     * reproduced exactly. */
    EXPECT(wm_title_height(K_WM_TITLE_FULL, 100) == 30);
    EXPECT(wm_title_height(K_WM_TITLE_COMPACT, 100) == 22);
    EXPECT(wm_title_height(K_WM_TITLE_NONE, 100) == 0);
    EXPECT(wm_decor_button_size(100) == 18);
    EXPECT(wm_decor_button_gap(100) == 6);
    EXPECT(wm_decor_button_pad(100) == 7);
    EXPECT(wm_decor_title_pad(100) == 10);
    EXPECT(wm_minimized_visible_rows(100) == 8);
    EXPECT(wm_minimized_sink_px(100) == 36);
    EXPECT(wm_caption_font_w(100) == 8 && wm_caption_font_h(100) == 16);

    /* Proportional tier geometry, rounded to nearest pixel. */
    EXPECT(wm_title_height(K_WM_TITLE_FULL, 75) == 23);
    EXPECT(wm_title_height(K_WM_TITLE_FULL, 150) == 45);
    EXPECT(wm_title_height(K_WM_TITLE_FULL, 200) == 60);
    EXPECT(wm_title_height(K_WM_TITLE_COMPACT, 75) == 17);
    EXPECT(wm_title_height(K_WM_TITLE_COMPACT, 150) == 33);
    EXPECT(wm_title_height(K_WM_TITLE_COMPACT, 200) == 44);
    EXPECT(wm_decor_button_size(75) == 14);
    EXPECT(wm_decor_button_size(150) == 27);
    EXPECT(wm_decor_button_size(200) == 36);
    EXPECT(wm_caption_font_w(75) == 6 && wm_caption_font_h(75) == 12);
    EXPECT(wm_caption_font_w(150) == 12 && wm_caption_font_h(150) == 24);
    EXPECT(wm_caption_font_w(200) == 16 && wm_caption_font_h(200) == 32);

    /* Icon coordinate mapping is exact at the historical 18px design size. */
    EXPECT(wm_prop_dim(5, 18, 18) == 5);
    EXPECT(wm_prop_dim(8, 18, 18) == 8);
    EXPECT(wm_prop_dim_min1(1, 18, 18) == 1);
    return 0;
}

static int test_caption_faces(void)
{
    static uint8_t small[WM_CAPTION_GLYPHS * 6 * 12 / 2];
    static uint8_t large[WM_CAPTION_GLYPHS * 12 * 24 / 2];
    static uint8_t huge[WM_CAPTION_GLYPHS * 16 * 32 / 2];
    struct wm_caption_face_spec small_spec = WM_CAPTION_FACE_6X12;
    struct wm_caption_face_spec large_spec = WM_CAPTION_FACE_12X24;
    struct wm_caption_face_spec huge_spec = WM_CAPTION_FACE_16X32;

    wm_caption_build_face(font8x16, font8x16_fallback, &small_spec, small);
    wm_caption_build_face(font8x16, font8x16_fallback, &large_spec, large);
    wm_caption_build_face(font8x16, font8x16_fallback, &huge_spec, huge);

    /* FNV-1a checksums of libgui's generated faces. Equality proves the
     * integer kernel re-sampler reproduces the floating-point generator
     * exactly, including the hand-corrected small-glyph overrides. */
    EXPECT(fnv1a(small, sizeof(small)) == 0xC8986D83u);
    EXPECT(fnv1a(large, sizeof(large)) == 0xC6779A91u);
    EXPECT(fnv1a(huge, sizeof(huge)) == 0x6A2D3C8Bu);
    return 0;
}

int main(void)
{
    if (test_sequence_cycle() || test_predicates() || test_geometry() ||
        test_scale_metrics() || test_caption_faces())
        return 1;
    puts("wm scratchpad: MRU cycling, formation exclusion, centered geometry, scale metrics, and caption faces passed");
    return 0;
}
