#pragma once

#include <stdbool.h>

#include "kestrel_abi.h"

/* Pure workspace navigation helpers shared by the compositor's bind and
 * ctl paths. Header-only so host tests exercise the exact wrap and
 * back-and-forth arithmetic without kernel objects. */

/* Move `delta` workspaces from `cur` with wraparound in both directions
 * (cur=0, delta=-1, count=4 -> 3). Any in-range `cur` is accepted; the
 * result is always 0..count-1, or -1 when count is not positive. */
static inline int wm_ws_step(int cur, int delta, int count)
{
    int span;

    if (count <= 0)
        return -1;
    cur %= count;
    if (cur < 0)
        cur += count;
    delta %= count;
    if (delta < 0)
        delta += count;
    span = cur + delta;
    if (span >= count)
        span -= count;
    return span;
}

/* Resolve a requested workspace switch. `target` outside 0..count-1 is a
 * no-op (-1). A different target always wins; a target equal to the active
 * workspace is a no-op unless `auto_back` is set and a distinct previous
 * workspace exists, in which case it jumps back to `prev` (the i3
 * workspace_auto_back_and_forth contract). */
static inline int wm_ws_resolve(int cur, int prev, int target, bool auto_back)
{
    if (target < 0 || target >= K_WM_MAX_WORKSPACES)
        return -1;
    if (target != cur)
        return target;
    return (auto_back && prev != cur && prev >= 0 &&
            prev < K_WM_MAX_WORKSPACES) ? prev : -1;
}
