#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Pure scratchpad sequencing and placement helpers. Each window carries the
 * signed key assigned here: moving to the scratchpad allocates a larger
 * positive key, while hiding through scratchpad-show allocates a smaller
 * negative key. The greatest key is therefore both the most recently
 * scratchpadded window and, after hide-induced demotions, the next window in
 * the cycle. Being header-only lets host tests exercise the exact arithmetic
 * without adding out-of-line kernel code. */
struct wm_scratchpad_clock {
    int32_t move_seq;
    int32_t hide_seq;
};

static inline void wm_scratchpad_reset(struct wm_scratchpad_clock *clock)
{
    clock->move_seq = 0;
    clock->hide_seq = 0;
}

static inline int32_t wm_scratchpad_mark_moved(
    struct wm_scratchpad_clock *clock)
{
    return ++clock->move_seq;
}

static inline int32_t wm_scratchpad_mark_hidden(
    struct wm_scratchpad_clock *clock)
{
    return --clock->hide_seq;
}

/* Host-testable form of the compositor's maximum-key scan. `present` uses
 * nonzero for live scratchpad entries. */
static inline int wm_scratchpad_pick(const int32_t *seqs,
                                     const uint8_t *present, int count)
{
    int best = -1;

    for (int i = 0; i < count; i++) {
        if (!present[i])
            continue;
        if (best < 0 || seqs[i] > seqs[best])
            best = i;
    }
    return best;
}

/* State predicates shared by visibility, focus cycling, and formations. A
 * scratchpad window is never a tiling candidate, including while it is shown
 * as a floating window. */
static inline bool wm_scratchpad_hidden(bool scratchpad, bool shown)
{
    return scratchpad && !shown;
}

static inline bool wm_scratchpad_tiling_excluded(bool scratchpad, bool shown)
{
    (void)shown;
    return scratchpad;
}

/* A hidden scratchpad window may remain composited for a few ticks while
 * its hide fade finishes. This is the only state in which a logically
 * hidden scratchpad window is still painted; input, focus, hit-testing and
 * listings all keep using wm_scratchpad_hidden() and never see it. */
static inline bool wm_scratchpad_fade_ghost(bool scratchpad, bool shown,
                                            bool fading)
{
    return scratchpad && !shown && fading;
}

/* Center a client rectangle in the work area while measuring the decorated
 * frame. wm_scratchpad_geometry() additionally applies the scratchpad's
 * 65%-of-screen nominal client size. */
static inline void wm_scratchpad_center_rect(
    int sw, int sh, int top_inset, int bottom_inset, int title_h, int border,
    int client_w, int client_h, int *out_x, int *out_y)
{
    int area_y = top_inset;
    int area_h = sh - top_inset - bottom_inset;
    int frame_w = client_w + 2 * border;
    int frame_h = client_h + title_h + 2 * border;
    int frame_x;
    int frame_y;
    frame_x = (sw - frame_w) / 2;
    frame_y = area_y + (area_h - frame_h) / 2;
    *out_x = frame_x + border;
    *out_y = frame_y + title_h + border;
}

static inline void wm_scratchpad_geometry(
    int sw, int sh, int top_inset, int bottom_inset, int title_h, int border,
    int *out_x, int *out_y, int *out_w, int *out_h)
{
    int w = (sw * 65) / 100;
    int h = (sh * 65) / 100;

    if (w < 64)
        w = 64;
    if (h < 48)
        h = 48;
    wm_scratchpad_center_rect(sw, sh, top_inset, bottom_inset, title_h,
                              border, w, h, out_x, out_y);
    *out_w = w;
    *out_h = h;
}
