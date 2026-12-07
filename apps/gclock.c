/* gclock.c - an analogue clock.
 *
 * A drawn dial: rim, hour ticks, minute pips, three hands computed from
 * SYS_TIME, and the digital reading underneath. Repainted when the
 * second changes. Times are UTC - KestrelOS has no timezone database.
 *
 * The trigonometry is libgui's fixed-point sine (there is no libm and no
 * guarantee of an FPU in userspace), so every coordinate here is integer
 * arithmetic in Q16.
 */

#include <kestrel.h>
#include <stdio.h>

#include "gui.h"

#define WIN_W  268
#define WIN_H  318
#define FACE_R 118
#define CX     (WIN_W / 2)

/* Scale-aware text metrics.  The face itself is deliberately fixed-pixel
 * art, but the huge text tier needs a little more vertical room for the
 * digital readout.  Shrinking the dial only in that over-constrained case
 * keeps the normal and large tiers at the historical 118 px radius. */
static int ui_fh(void)
{
    return gui_ui_font_h();
}

static int readout_need_h(void)
{
    return 2 * ui_fh() + 8;             /* 40 px at the normal tier */
}

static int face_r(void)
{
    int r = (WIN_H - readout_need_h() - 24) / 2;

    if (r > FACE_R)
        r = FACE_R;
    if (r < 84)
        r = 84;
    return r;
}

static int face_cy(void)
{
    return face_r() + 12;
}

static int readout_y(void)
{
    return face_cy() + face_r() + 12;
}

/* Point on the dial: angle in tenths of a degree clockwise from 12. */
static void dial_point(int cx, int cy, int angle, int radius, int *x, int *y)
{
    *x = cx + (int)(((long long)gui_sin_q16(angle) * radius) >> 16);
    *y = cy - (int)(((long long)gui_cos_q16(angle) * radius) >> 16);
}

static void draw_face(gui_window *win)
{
    int i;
    int r = face_r();
    int cy = face_cy();
    int fh = ui_fh();

    gui_disc(win, CX, cy, r + 6, gui_shade(GUI_PANEL, -18));
    gui_disc(win, CX, cy, r + 2, GUI_PANEL_HI);
    gui_disc(win, CX, cy, r, gui_shade(GUI_SURFACE, -6));
    gui_circle(win, CX, cy, r, GUI_EDGE);
    gui_circle(win, CX, cy, r - 1, gui_shade(GUI_EDGE, -20));

    for (i = 0; i < 60; i++) {
        int angle = i * 60;             /* 6 degrees per minute */
        int x0, y0, x1, y1;
        int hour = (i % 5) == 0;

        dial_point(CX, cy, angle, r - (hour ? 18 : 8), &x0, &y0);
        dial_point(CX, cy, angle, r - 4, &x1, &y1);
        gui_line_w(win, x0, y0, x1, y1,
                   hour ? GUI_TEXT : GUI_TEXT_DIM, hour ? 3 : 1);
    }

    for (i = 0; i < 12; i++) {
        static const char *label[12] = { "12", "1", "2", "3", "4", "5",
                                         "6", "7", "8", "9", "10", "11" };
        int x, y, tw;

        dial_point(CX, cy, i * 300, r - 34, &x, &y);
        tw = gui_measure_text_aa(label[i], FONT_BODY, FONT_REGULAR,
                                 FONT_ROMAN, 0);
        gui_draw_text_aa(win, x - tw / 2, y - fh / 2, label[i],
                         FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT, GUI_TRANSPARENT);
    }
}

static void draw_hands(gui_window *win, const struct gui_tm *tm)
{
    int x, y;
    int r = face_r();
    int cy = face_cy();
    int hour_angle = (tm->hour % 12) * 300 + tm->min * 5;
    int min_angle = tm->min * 60 + tm->sec;
    int sec_angle = tm->sec * 60;

    dial_point(CX, cy, hour_angle, r / 2, &x, &y);
    gui_line_w(win, CX, cy, x, y, GUI_TEXT, 6);

    dial_point(CX, cy, min_angle, (r * 3) / 4, &x, &y);
    gui_line_w(win, CX, cy, x, y, GUI_TEXT, 4);

    dial_point(CX, cy, sec_angle, (r * 17) / 20, &x, &y);
    gui_line_w(win, CX, cy, x, y, GUI_ERROR, 2);
    /* counterweight, so the second hand reads as pivoting */
    dial_point(CX, cy, sec_angle + 1800, r / 6, &x, &y);
    gui_line_w(win, CX, cy, x, y, GUI_ERROR, 2);

    gui_disc(win, CX, cy, 6, GUI_PANEL_HI);
    gui_disc(win, CX, cy, 4, GUI_ERROR);
}

static void draw_readout(gui_window *win, const struct gui_tm *tm)
{
    char line[64];
    int y = 4;
    int fh = ui_fh();
    int tw;

    snprintf(line, sizeof(line), "%02d:%02d:%02d UTC", tm->hour, tm->min,
             tm->sec);
    tw = gui_measure_text_aa(line, FONT_BODY, FONT_REGULAR, FONT_ROMAN, 0);
    gui_draw_text_aa(win, (WIN_W - tw) / 2, y, line,
                     FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                     GUI_ACCENT, GUI_TRANSPARENT);
    snprintf(line, sizeof(line), "%s %d %s %d", gui_day_name(tm->wday),
             tm->day, gui_month_name(tm->mon), tm->year);
    tw = gui_measure_text_aa(line, FONT_BODY, FONT_REGULAR, FONT_ROMAN, 0);
    gui_draw_text_aa(win, (WIN_W - tw) / 2, y + fh + 4, line,
                     FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                     GUI_TEXT_DIM, GUI_TRANSPARENT);
}

static void paint_clock(gui_window *win, const struct gui_tm *tm)
{
    int w = win->w < WIN_W ? win->w : WIN_W;
    int h = win->h < WIN_H ? win->h : WIN_H;
    int ry = readout_y();
    int face_h = h < ry ? h : ry;
    gui_window face, readout;

    gui_clear(win, GUI_SURFACE);
    if (gui_paint_view(&face, win, gui_mkrc(0, 0, w, face_h)) == 0) {
        draw_face(&face);
        draw_hands(&face, tm);
    }
    if (h > ry &&
        gui_paint_view(&readout, win,
                       gui_mkrc(0, ry, w, h - ry)) == 0)
        draw_readout(&readout, tm);
}

int main(int argc, char **argv)
{
    struct k_event ev;
    struct gui_tm tm;
    gui_window *win;
    unsigned long last = 0, now;

    (void)argc;
    (void)argv;

    win = gui_open("Clock", 620, 90, WIN_W, WIN_H, 0);
    if (!win) {
        printf("gclock: no window manager available\n");
        return 1;
    }

    for (;;) {
        int got;
        int repaint = 0;

        now = gui_time();
        if (now != last)
            repaint = 1;
        got = gui_next_event(win, &ev, repaint ? 0 : 100);
        if (got < 0)
            break;
        if (got > 0 && ev.type == KEV_CLOSE)
            break;
        if (got > 0 && ev.type == KEV_KEY &&
            (ev.key == 'q' || ev.key == 27))
            break;
        if (got > 0 && (ev.type == KEV_THEME || ev.type == KEV_RESIZE))
            repaint = 1;
        if (repaint) {
            last = now;
            gui_gmtime(now, &tm);
            paint_clock(win, &tm);
            if (gui_flush(win) != 0)
                break;
        }
    }

    gui_close(win);
    return 0;
}
