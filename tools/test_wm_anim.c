#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#include "wm_anim.h"

static void fail(const char *msg, uint64_t a, uint64_t b)
{
    fprintf(stderr, "wm_anim: %s (%llu, %llu)\n", msg,
            (unsigned long long)a, (unsigned long long)b);
    exit(1);
}

int main(void)
{
    const uint64_t duration = 11;
    uint32_t previous = 0;

    if (wm_anim_ease_out_q10(0, duration) != 0)
        fail("ease-out start is not zero", wm_anim_ease_out_q10(0, duration), 0);
    if (wm_anim_ease_out_q10(duration, duration) != 1024 ||
        wm_anim_ease_out_q10(duration + 20, duration) != 1024)
        fail("ease-out end is not exact", duration, 0);
    if (wm_anim_ease_out_q10(3, 0) != 1024)
        fail("zero-duration ease-out is not terminal", 0, 0);

    for (uint64_t t = 0; t <= duration; t++) {
        uint32_t now = wm_anim_ease_out_q10(t, duration);
        if (now < previous || now > 1024)
            fail("ease-out is not monotonic in range", t, now);
        previous = now;
    }

    if (wm_anim_lerp(-40, 120, 0) != -40 ||
        wm_anim_lerp(-40, 120, 1024) != 120)
        fail("lerp endpoints are inexact", 0, 0);
    for (uint32_t ratio = 0; ratio <= 1024; ratio += 37) {
        int v = wm_anim_lerp(-40, 120, ratio);
        if (v < -40 || v > 120)
            fail("lerp escaped its endpoint range", ratio, (uint64_t)(int64_t)v);
    }

    struct wm_fx_state fx;
    wm_fx_start(&fx, WM_FX_OPEN, 100, 10);
    if (fx.kind != WM_FX_OPEN || fx.alpha != 0)
        fail("open effect did not start transparent", fx.kind, fx.alpha);
    if (wm_fx_step(&fx, 100))
        fail("open effect completed at its start tick", fx.alpha, 0);
    previous = fx.alpha;
    for (uint64_t t = 101; t < 110; t++) {
        if (wm_fx_step(&fx, t))
            fail("open effect completed early", t, fx.alpha);
        if (fx.alpha < previous || fx.alpha >= 255)
            fail("open alpha did not increase toward opaque", t, fx.alpha);
        previous = fx.alpha;
    }
    if (!wm_fx_step(&fx, 110) || fx.kind != WM_FX_NONE || fx.alpha != 255)
        fail("open effect did not finish exactly opaque", fx.kind, fx.alpha);
    if (wm_fx_step(&fx, 111))
        fail("inactive effect completed twice", fx.kind, fx.alpha);

    wm_fx_start(&fx, WM_FX_CLOSE, 200, 10);
    if (fx.kind != WM_FX_CLOSE || fx.alpha != 255)
        fail("close effect did not start opaque", fx.kind, fx.alpha);
    previous = fx.alpha;
    for (uint64_t t = 200; t < 210; t++) {
        if (wm_fx_step(&fx, t))
            fail("close effect completed early", t, fx.alpha);
        if (fx.alpha > previous)
            fail("close alpha increased", t, fx.alpha);
        previous = fx.alpha;
    }
    if (!wm_fx_step(&fx, 210) || fx.kind != WM_FX_NONE || fx.alpha != 0)
        fail("close effect did not finish exactly transparent", fx.kind, fx.alpha);

    wm_fx_start(&fx, WM_FX_OPEN, 300, 0);
    if (fx.dur != 1 || wm_fx_step(&fx, 300) ||
        !wm_fx_step(&fx, 301) || fx.alpha != 255)
        fail("zero-length effect did not clamp to one tick", fx.dur, fx.alpha);

    wm_fx_start_geometry(&fx, WM_FX_MINIMIZE, 400, 10,
                         100, 60, 300, 140, 180, 8);
    if (fx.kind != WM_FX_MINIMIZE || fx.alpha != 255 ||
        fx.cur_x != 100 || fx.cur_y != 60 || fx.cur_h != 300)
        fail("minimize effect did not start at its full geometry",
             fx.alpha, (uint64_t)(int64_t)fx.cur_h);
    if (wm_fx_step(&fx, 400) || fx.cur_x != 100 ||
        fx.cur_y != 60 || fx.cur_h != 300)
        fail("minimize effect moved at its start tick",
             (uint64_t)(int64_t)fx.cur_x, (uint64_t)(int64_t)fx.cur_h);
    previous = fx.alpha;
    int previous_h = fx.cur_h;
    int previous_y = fx.cur_y;
    for (uint64_t t = 401; t < 410; t++) {
        if (wm_fx_step(&fx, t))
            fail("minimize effect completed early", t, fx.alpha);
        if (fx.alpha > previous || fx.cur_h > previous_h ||
            fx.cur_y < previous_y)
            fail("minimize geometry or alpha reversed", t,
                 (uint64_t)(int64_t)fx.cur_h);
        if (fx.cur_x < 100 || fx.cur_x > 140 ||
            fx.cur_y < 60 || fx.cur_y > 180 ||
            fx.cur_h < 8 || fx.cur_h > 300)
            fail("minimize geometry escaped its endpoints", t,
                 (uint64_t)(int64_t)fx.cur_h);
        previous = fx.alpha;
        previous_h = fx.cur_h;
        previous_y = fx.cur_y;
    }
    if (!wm_fx_step(&fx, 410) || fx.kind != WM_FX_NONE || fx.alpha != 0 ||
        fx.cur_x != 140 || fx.cur_y != 180 || fx.cur_h != 8)
        fail("minimize effect did not finish at its compressed endpoint",
             fx.alpha, (uint64_t)(int64_t)fx.cur_h);

    wm_fx_start_geometry(&fx, WM_FX_RESTORE, 500, 10,
                         140, 180, 8, 100, 60, 300);
    if (fx.kind != WM_FX_RESTORE || fx.alpha != 0 ||
        fx.cur_x != 140 || fx.cur_y != 180 || fx.cur_h != 8)
        fail("restore effect did not start compressed", fx.alpha,
             (uint64_t)(int64_t)fx.cur_h);
    previous = fx.alpha;
    previous_h = fx.cur_h;
    previous_y = fx.cur_y;
    for (uint64_t t = 500; t < 510; t++) {
        if (wm_fx_step(&fx, t))
            fail("restore effect completed early", t, fx.alpha);
        if (fx.alpha < previous || fx.cur_h < previous_h ||
            fx.cur_y > previous_y)
            fail("restore geometry or alpha reversed", t,
                 (uint64_t)(int64_t)fx.cur_h);
        previous = fx.alpha;
        previous_h = fx.cur_h;
        previous_y = fx.cur_y;
    }
    if (!wm_fx_step(&fx, 510) || fx.kind != WM_FX_NONE || fx.alpha != 255 ||
        fx.cur_x != 100 || fx.cur_y != 60 || fx.cur_h != 300)
        fail("restore effect did not finish at its full endpoint",
             fx.alpha, (uint64_t)(int64_t)fx.cur_h);

    wm_fx_start_geometry(&fx, WM_FX_RESTORE, 600, 10,
                         140, 180, 90, 100, 60, 300);
    fx.alpha0 = 120;
    fx.alpha = 120;
    if (wm_fx_step(&fx, 600) || fx.alpha != 120)
        fail("custom restore alpha did not hold at its start tick",
             fx.alpha, 120);
    previous = fx.alpha;
    for (uint64_t t = 601; t < 610; t++) {
        if (wm_fx_step(&fx, t) || fx.alpha < previous)
            fail("custom restore alpha regressed", t, fx.alpha);
        previous = fx.alpha;
    }
    if (!wm_fx_step(&fx, 610) || fx.alpha != 255)
        fail("custom restore alpha did not finish opaque", fx.alpha, 255);

    wm_fx_start_geometry(&fx, WM_FX_OPEN, 700, 10, 0, 0, 1, 1, 1, 1);
    if (fx.kind != WM_FX_NONE || fx.alpha != 255)
        fail("invalid geometry effect kind was accepted", fx.kind, fx.alpha);

    puts("wm anim: easing, fades, and geometry effects passed");
    return 0;
}
