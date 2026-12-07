#include "wm_anim.h"

uint32_t wm_anim_ease_out_q10(uint64_t elapsed, uint64_t duration)
{
    uint64_t rem, q, cube, inverse;

    if (!duration)
        return 1024;
    if (elapsed >= duration)
        return 1024;

    /* ratio = 1 - (remaining / duration)^3, in 10.10 fixed point.  The
     * division inside the first term keeps the cube small: q is at most
     * 1024, so q^3 fits comfortably in 32 bits even before promotion. */
    rem = duration - elapsed;
    q = (rem * 1024) / duration;
    cube = q * q * q;
    inverse = cube / (1024 * 1024);
    if (inverse >= 1024)
        return 0;
    return (uint32_t)(1024 - inverse);
}

int wm_anim_lerp(int start, int end, uint32_t ratio_q10)
{
    if (!ratio_q10)
        return start;
    if (ratio_q10 >= 1024)
        return end;
    return start + (int)(((int64_t)(end - start) * ratio_q10) / 1024);
}

static int wm_fx_fades_in(uint8_t kind)
{
    return kind == WM_FX_OPEN || kind == WM_FX_RESTORE;
}

static int wm_fx_has_geometry(uint8_t kind)
{
    return kind == WM_FX_MINIMIZE || kind == WM_FX_RESTORE;
}

static int wm_fx_known_kind(uint8_t kind)
{
    return kind == WM_FX_OPEN || kind == WM_FX_CLOSE ||
           kind == WM_FX_MINIMIZE || kind == WM_FX_RESTORE;
}

void wm_fx_start(struct wm_fx_state *fx, uint8_t kind, uint64_t now,
                 uint64_t duration)
{
    if (kind != WM_FX_OPEN && kind != WM_FX_CLOSE) {
        fx->kind = WM_FX_NONE;
        fx->alpha = 255;
        return;
    }
    if (!duration)
        duration = 1;
    fx->kind = kind;
    fx->start = now;
    fx->dur = duration;
    fx->alpha0 = kind == WM_FX_CLOSE ? 255 : 0;
    fx->alpha1 = kind == WM_FX_CLOSE ? 0 : 255;
    fx->alpha = fx->alpha0;
}

void wm_fx_start_geometry(struct wm_fx_state *fx, uint8_t kind, uint64_t now,
                          uint64_t duration, int x0, int y0, int h0,
                          int x1, int y1, int h1)
{
    if (!wm_fx_has_geometry(kind)) {
        fx->kind = WM_FX_NONE;
        fx->alpha = 255;
        return;
    }
    if (!duration)
        duration = 1;
    if (h0 < 0)
        h0 = 0;
    if (h1 < 0)
        h1 = 0;

    fx->kind = kind;
    fx->start = now;
    fx->dur = duration;
    fx->alpha0 = wm_fx_fades_in(kind) ? 0 : 255;
    fx->alpha1 = wm_fx_fades_in(kind) ? 255 : 0;
    fx->alpha = fx->alpha0;
    fx->x0 = x0;
    fx->y0 = y0;
    fx->x1 = x1;
    fx->y1 = y1;
    fx->h0 = h0;
    fx->h1 = h1;
    fx->cur_x = x0;
    fx->cur_y = y0;
    fx->cur_h = h0;
}

bool wm_fx_step(struct wm_fx_state *fx, uint64_t now)
{
    uint64_t elapsed;
    uint32_t ratio;
    uint8_t kind = fx->kind;
    int geometry;

    if (!wm_fx_known_kind(kind))
        return false;

    geometry = wm_fx_has_geometry(kind);
    elapsed = now - fx->start;
    if (elapsed >= fx->dur) {
        fx->alpha = fx->alpha1;
        if (geometry) {
            fx->cur_x = fx->x1;
            fx->cur_y = fx->y1;
            fx->cur_h = fx->h1;
        }
        fx->kind = WM_FX_NONE;
        return true;
    }

    ratio = wm_anim_ease_out_q10(elapsed, fx->dur);
    /* Preserve the exact alpha curve used by the original open/close fades.
     * Arbitrary endpoints are needed only when a minimize is reversed in
     * mid-flight; those use the same integer lerp as geometry. */
    if (fx->alpha0 == 0 && fx->alpha1 == 255)
        fx->alpha = (255U * ratio) / 1024U;
    else if (fx->alpha0 == 255 && fx->alpha1 == 0)
        fx->alpha = 255U - (255U * ratio) / 1024U;
    else
        fx->alpha = (uint32_t)wm_anim_lerp((int)fx->alpha0, (int)fx->alpha1,
                                           ratio);
    if (geometry) {
        fx->cur_x = wm_anim_lerp(fx->x0, fx->x1, ratio);
        fx->cur_y = wm_anim_lerp(fx->y0, fx->y1, ratio);
        fx->cur_h = wm_anim_lerp(fx->h0, fx->h1, ratio);
    }
    return false;
}
