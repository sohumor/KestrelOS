#pragma once

#include <stdint.h>

#include "kestrel_abi.h"

/* Pure decoration-metric helpers shared by the compositor and host tests.
 * The normal tier is intentionally bit-for-bit the historical geometry:
 * every base measurement below is the measurement that used to be a fixed
 * constant in wm.c.  Other tiers scale those measurements proportionally
 * and round to the nearest pixel. */
#define WM_METRICS_TITLE_FULL_H    30
#define WM_METRICS_TITLE_COMPACT_H 22
#define WM_METRICS_BUTTON_SZ       18
#define WM_METRICS_BUTTON_GAP      6
#define WM_METRICS_BUTTON_PAD      7
#define WM_METRICS_TITLE_PAD       10
#define WM_METRICS_MIN_FINAL_H     8
#define WM_METRICS_MIN_SINK_PX     36

static inline uint32_t wm_ui_scale_normalize(uint32_t percent)
{
    static const uint32_t tiers[4] = {
        K_WM_FONT_SCALE_SMALL, K_WM_FONT_SCALE_NORMAL,
        K_WM_FONT_SCALE_LARGE, K_WM_FONT_SCALE_HUGE
    };
    uint32_t best = K_WM_FONT_SCALE_NORMAL;
    uint32_t best_d = 0;
    int i;

    if (!percent)
        return K_WM_FONT_SCALE_NORMAL;
    for (i = 0; i < 4; i++) {
        uint32_t d = percent > tiers[i] ? percent - tiers[i]
                                        : tiers[i] - percent;
        if (i == 0 || d < best_d) {
            best = tiers[i];
            best_d = d;
        }
    }
    return best;
}

/* Scale a positive base pixel measurement by a font-scale percentage,
 * rounding to nearest.  At 100% this is exactly the input, which is the
 * compositor's pixel-compatibility regression invariant. */
static inline int wm_scale_dim(int base, uint32_t scale)
{
    return (base * (int)wm_ui_scale_normalize(scale) + 50) / 100;
}

/* proportional coordinate/length mapping from a design size of `base` to
 * an actual size of `actual`; no minimum is imposed here */
static inline int wm_prop_dim(int value, int actual, int base)
{
    if (base <= 0)
        return 0;
    return (value * actual + base / 2) / base;
}

static inline int wm_prop_dim_min1(int value, int actual, int base)
{
    int out = wm_prop_dim(value, actual, base);
    return value > 0 && out < 1 ? 1 : out;
}

static inline int wm_caption_font_w(uint32_t scale)
{
    switch (wm_ui_scale_normalize(scale)) {
    case K_WM_FONT_SCALE_SMALL: return 6;
    case K_WM_FONT_SCALE_LARGE: return 12;
    case K_WM_FONT_SCALE_HUGE:  return 16;
    default:                    return 8;
    }
}

static inline int wm_caption_font_h(uint32_t scale)
{
    switch (wm_ui_scale_normalize(scale)) {
    case K_WM_FONT_SCALE_SMALL: return 12;
    case K_WM_FONT_SCALE_LARGE: return 24;
    case K_WM_FONT_SCALE_HUGE:  return 32;
    default:                    return 16;
    }
}

static inline int wm_title_height(uint32_t titlebar_mode, uint32_t scale)
{
    int base;

    if (titlebar_mode == K_WM_TITLE_NONE)
        return 0;
    base = titlebar_mode == K_WM_TITLE_COMPACT
         ? WM_METRICS_TITLE_COMPACT_H : WM_METRICS_TITLE_FULL_H;
    return wm_scale_dim(base, scale);
}

static inline int wm_decor_button_size(uint32_t scale)
{
    return wm_scale_dim(WM_METRICS_BUTTON_SZ, scale);
}

static inline int wm_decor_button_gap(uint32_t scale)
{
    return wm_scale_dim(WM_METRICS_BUTTON_GAP, scale);
}

static inline int wm_decor_button_pad(uint32_t scale)
{
    return wm_scale_dim(WM_METRICS_BUTTON_PAD, scale);
}

static inline int wm_decor_title_pad(uint32_t scale)
{
    return wm_scale_dim(WM_METRICS_TITLE_PAD, scale);
}

static inline int wm_minimized_visible_rows(uint32_t scale)
{
    return wm_scale_dim(WM_METRICS_MIN_FINAL_H, scale);
}

static inline int wm_minimized_sink_px(uint32_t scale)
{
    return wm_scale_dim(WM_METRICS_MIN_SINK_PX, scale);
}
