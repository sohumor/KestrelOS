#pragma once

#include <stdint.h>

#include "kestrel_abi.h"
#include "wm_formation.h"

/* Pure tiling-order helpers shared by the compositor's formation placement
 * and directional focus/move paths. Header-only so host tests exercise the
 * exact ordering and neighbour-picking arithmetic without kernel objects. */

/* Stable insertion sort of slots[] ascending by the parallel keys[]; the
 * keys move with their slots so the pairing is preserved for the caller.
 * Stability keeps equal keys in their original relative order. */
static inline void wm_tile_sort(int *slots, int32_t *keys, int n)
{
    for (int i = 1; i < n; i++) {
        int slot = slots[i];
        int32_t key = keys[i];
        int j = i - 1;

        while (j >= 0 && keys[j] > key) {
            slots[j + 1] = slots[j];
            keys[j + 1] = keys[j];
            j--;
        }
        slots[j + 1] = slot;
        keys[j + 1] = key;
    }
}

/* Index of the neighbour of r[from] in `dir` (K_WIN_DIR_*), or -1 when
 * there is none. Centres are compared in doubled units (2*x + w,
 * 2*y + h) so no halves are needed. A candidate qualifies only when its
 * centre is strictly beyond r[from]'s centre along the direction axis.
 * d is the absolute centre distance on that axis and p the one on the
 * other axis; a candidate "overlaps" when its span on the other axis
 * intersects r[from]'s half-open span. Overlapping candidates always beat
 * non-overlapping ones: among overlapping the smallest d wins, ties by p
 * then lower index; among non-overlapping the smallest d+p wins, ties by
 * lower index. dir > K_WIN_DIR_DOWN, an out-of-range `from`, n <= 0 or
 * a NULL rect array all return -1. */
static inline int wm_dir_pick(const struct wm_form_rect *r, int n,
                              int from, unsigned dir)
{
    int best = -1;
    int best_overlap = 0;
    int64_t best_d = 0;
    int64_t best_p = 0;
    int64_t best_sum = 0;
    int fcx2, fcy2;

    if (!r || n <= 0 || from < 0 || from >= n || dir >= 4U)
        return -1;
    fcx2 = 2 * r[from].x + r[from].w;
    fcy2 = 2 * r[from].y + r[from].h;
    for (int i = 0; i < n; i++) {
        const struct wm_form_rect *c = &r[i];
        int ccx2 = 2 * c->x + c->w;
        int ccy2 = 2 * c->y + c->h;
        int64_t d, p;
        int overlap;

        if (i == from)
            continue;
        if (dir == K_WIN_DIR_LEFT || dir == K_WIN_DIR_RIGHT) {
            int64_t dc = (int64_t)ccx2 - fcx2;
            int64_t pc = (int64_t)ccy2 - fcy2;

            if (dir == K_WIN_DIR_RIGHT ? dc <= 0 : dc >= 0)
                continue;
            d = dc < 0 ? -dc : dc;
            p = pc < 0 ? -pc : pc;
            overlap = c->y < r[from].y + r[from].h &&
                      r[from].y < c->y + c->h;
        } else {
            int64_t dc = (int64_t)ccy2 - fcy2;
            int64_t pc = (int64_t)ccx2 - fcx2;

            if (dir == K_WIN_DIR_DOWN ? dc <= 0 : dc >= 0)
                continue;
            d = dc < 0 ? -dc : dc;
            p = pc < 0 ? -pc : pc;
            overlap = c->x < r[from].x + r[from].w &&
                      r[from].x < c->x + c->w;
        }
        if (best < 0 || (overlap && !best_overlap) ||
            (overlap == best_overlap &&
             (overlap ?
              (d < best_d || (d == best_d &&
                 (p < best_p || (p == best_p && i < best)))) :
              (d + p < best_sum || (d + p == best_sum && i < best))))) {
            best = i;
            best_overlap = overlap;
            best_d = d;
            best_p = p;
            best_sum = d + p;
        }
    }
    return best;
}
