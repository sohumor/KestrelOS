#ifndef KERNEL_INCLUDE_WM_ANIM_H_
#define KERNEL_INCLUDE_WM_ANIM_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Small integer-only animation core shared by the compositor and host
 * tests. Positions use a cubic ease-out in 10.10 fixed point; window
 * effects use the same curve to derive an 8-bit alpha. Minimize and
 * restore additionally interpolate a client-space origin and visible
 * height, letting the compositor compress the decorated frame without
 * resampling the client pixels. */
enum wm_fx_kind {
    WM_FX_NONE = 0,
    WM_FX_OPEN = 1,
    WM_FX_CLOSE = 2,
    WM_FX_MINIMIZE = 3,
    WM_FX_RESTORE = 4,
};

struct wm_fx_state {
    uint8_t   kind;
    uint64_t  start;   /* timer tick at which the effect started */
    uint64_t  dur;     /* effect length in timer ticks, never zero while active */
    uint32_t  alpha;   /* current whole-window opacity, 0..255 */
    uint32_t  alpha0, alpha1; /* opacity endpoints (usually 0/255 or 255/0) */

    /* Geometry effect endpoints and current values. x/y are the client
     * origin; h is the visible client height. They are meaningful only for
     * WM_FX_MINIMIZE and WM_FX_RESTORE, and remain exact at completion so a
     * reverse effect can inspect them if needed. */
    int       x0, y0, x1, y1;
    int       h0, h1;
    int       cur_x, cur_y, cur_h;
};

/* Cubic ease-out progress, 0..1024 inclusive. The result is exact at both
 * endpoints and monotonic for every finite tick duration the compositor can
 * request. */
uint32_t wm_anim_ease_out_q10(uint64_t elapsed, uint64_t duration);

/* Interpolate between integer endpoints with a 10.10 progress ratio. */
int wm_anim_lerp(int start, int end, uint32_t ratio_q10);

/* Start one opening or closing effect. A zero duration is clamped to one
 * tick so completion cannot be deferred forever. */
void wm_fx_start(struct wm_fx_state *fx, uint8_t kind, uint64_t now,
                 uint64_t duration);

/* Start a minimize or restore geometry effect. The frame may move while its
 * visible client height interpolates from h0 to h1; endpoints are exact. */
void wm_fx_start_geometry(struct wm_fx_state *fx, uint8_t kind, uint64_t now,
                          uint64_t duration, int x0, int y0, int h0,
                          int x1, int y1, int h1);

/* Advance an effect to `now`. Returns true exactly once, on the tick that
 * reaches the terminal state; the kind is then WM_FX_NONE and alpha is the
 * exact endpoint (255 for open/restore, 0 for close/minimize). Geometry
 * currents are exact at their endpoints as well. */
bool wm_fx_step(struct wm_fx_state *fx, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif  /* KERNEL_INCLUDE_WM_ANIM_H_ */
