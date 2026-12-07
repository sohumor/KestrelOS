/* about.c - the system information window.
 *
 * A drawn emblem, the release string from /etc/version, and the live
 * numbers: uptime, memory (with a usage bar), process count, the user
 * this window belongs to, the screen mode and the network configuration.
 * Everything refreshes once a second.
 */

#include <kestrel.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

#define WIN_W    540
#define WIN_H    412
#define EMBLEM_X 92
#define EMBLEM_Y 116
#define EMBLEM_R 66
#define INFO_X   190
#define INFO_Y   40
#define ROW_H    26

static char version[64] = "KestrelOS";

/* Scale-aware UI metrics.  Each formula reproduces the historical 8x16
 * normal-tier geometry exactly; larger tiers get proportionally taller
 * rows and controls instead of having their glyphs clipped by fixed boxes. */
static int ui_fw(void)
{
    return gui_ui_font_w();
}

static int ui_fh(void)
{
    return gui_ui_font_h();
}

static int ui_sh(void)
{
    return font_get_ui(FONT_SMALL, FONT_REGULAR, FONT_ROMAN)->h;
}

static int ui_row_h(void)
{
    return ui_fh() + 10;                /* 26 px normally */
}

static int ui_control_h(void)
{
    return ui_fh() + 12;                /* 28 px normally */
}

static int ui_header_h(void)
{
    return ui_fh() + 18;                /* 34 px normally */
}

static int ui_xscale(int px)
{
    return (px * ui_fw() + 4) / 8;
}

static void draw_body(gui_window *win, int x, int y, const char *s,
                      uint32_t fg)
{
    gui_draw_text_aa(win, x, y, s, FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                     fg, GUI_TRANSPARENT);
}

static void draw_body_fit(gui_window *win, int x, int y, const char *s,
                          int max_w, uint32_t fg)
{
    gui_draw_text_aa_run(win, x, y, s, -1, FONT_BODY, FONT_REGULAR,
                         FONT_ROMAN, fg, GUI_TRANSPARENT, max_w, 1);
}

struct about_info {
    char release[64];
    char kernel[48];
    char uptime[32];
    char memory[64];
    char processes[24];
    char user[24];
    char display[32];
    char address[32];
    char mac[32];
    char date[64];
    int memory_pct;
    int net_up;
};

static void read_version(void)
{
    char buf[64];
    char *nl;
    long n;
    int fd = open("/etc/version", O_RDONLY);

    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = '\0';
    nl = strchr(buf, '\n');
    if (nl)
        *nl = '\0';
    if (buf[0])
        snprintf(version, sizeof(version), "%s", buf);
}

/* A drawn mark rather than an imported image: a badge with a stylized
 * kestrel - swept wings, a body and a fanned tail - all straight lines. */
static void draw_emblem(gui_window *win)
{
    int cx = EMBLEM_X, cy = EMBLEM_Y;
    int i;

    gui_disc(win, cx, cy, EMBLEM_R + 4, gui_shade(GUI_SURFACE, -18));
    gui_disc(win, cx, cy, EMBLEM_R, GUI_ACCENT_DARK);
    for (i = 0; i < EMBLEM_R; i++)
        gui_circle(win, cx, cy, EMBLEM_R - i,
                   gui_mix(GUI_ACCENT_DARK, GUI_DESK_TOP, i * 3));
    gui_circle(win, cx, cy, EMBLEM_R, gui_shade(GUI_ACCENT, 20));

    /* wings */
    gui_line_w(win, cx, cy - 6, cx - 46, cy - 32, GUI_WHITE, 3);
    gui_line_w(win, cx - 46, cy - 32, cx - 26, cy - 4, GUI_WHITE, 3);
    gui_line_w(win, cx, cy - 6, cx + 46, cy - 32, GUI_WHITE, 3);
    gui_line_w(win, cx + 46, cy - 32, cx + 26, cy - 4, GUI_WHITE, 3);
    /* body and head */
    gui_line_w(win, cx, cy - 16, cx, cy + 26, GUI_WHITE, 4);
    gui_disc(win, cx, cy - 20, 5, GUI_WHITE);
    gui_line_w(win, cx + 4, cy - 21, cx + 12, cy - 19, GUI_WARN, 2);
    /* fanned tail */
    gui_line_w(win, cx, cy + 24, cx - 12, cy + 40, GUI_WHITE, 2);
    gui_line_w(win, cx, cy + 24, cx, cy + 44, GUI_WHITE, 2);
    gui_line_w(win, cx, cy + 24, cx + 12, cy + 40, GUI_WHITE, 2);
}

static int row(gui_window *win, int y, int label_w, const char *label,
               const char *value)
{
    int x = INFO_X + label_w;
    int max_w = win->w - x - 12;

    draw_body(win, INFO_X, y, label, GUI_TEXT_DIM);
    draw_body_fit(win, x, y, value, max_w, GUI_TEXT);
    return y + ui_row_h();
}

static void draw_meter(gui_window *win, int x, int y, int w, int h,
                       int pct, uint32_t fill)
{
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    gui_rect(win, x, y, w, h, GUI_SUNKEN);
    gui_rect(win, x + 1, y + 1, ((w - 2) * pct) / 100, h - 2, fill);
    gui_frame(win, x, y, w, h, GUI_BORDER);
}

static void collect_info(struct about_info *info)
{
    char buf2[32];
    struct k_netinfo ni;
    struct k_psinfo ps;
    struct k_fbinfo fb;
    struct gui_tm tm;
    uint64_t total_kb = 0, free_kb = 0;
    unsigned long secs;
    int nproc = 0;

    memset(info, 0, sizeof(*info));
    snprintf(info->release, sizeof(info->release), "%s", version);
    snprintf(info->kernel, sizeof(info->kernel), "%s",
             "kestrel x86_64 (long mode)");

    secs = uptime_ms() / 1000;
    snprintf(info->uptime, sizeof(info->uptime), "%luh %02lum %02lus",
             secs / 3600, (secs / 60) % 60, secs % 60);

    if (meminfo(&total_kb, &free_kb) == 0 && total_kb > 0) {
        uint64_t used = total_kb - free_kb;

        info->memory_pct = (int)((used * 100) / total_kb);
        snprintf(info->memory, sizeof(info->memory),
                 "%llu / %llu MiB  (%d%%)",
                 (unsigned long long)(used / 1024),
                 (unsigned long long)(total_kb / 1024), info->memory_pct);
    } else {
        snprintf(info->memory, sizeof(info->memory), "unknown");
    }

    while (psinfo(nproc, &ps) == 0)
        nproc++;
    snprintf(info->processes, sizeof(info->processes), "%d running", nproc);
    snprintf(info->user, sizeof(info->user), "uid %d", gui_uid());

    memset(&fb, 0, sizeof(fb));
    if (syscall(SYS_FBINFO, (long)&fb, 0, 0, 0) == 0 && fb.present)
        snprintf(info->display, sizeof(info->display), "%ux%u  %u bpp",
                 fb.width, fb.height, fb.bpp);
    else
        snprintf(info->display, sizeof(info->display), "text mode");

    if (netinfo(&ni) == 0 && ni.up) {
        info->net_up = 1;
        ip_ntoa(ni.ip, buf2);
        snprintf(info->address, sizeof(info->address), "%s", buf2);
        snprintf(info->mac, sizeof(info->mac),
                 "%02x:%02x:%02x:%02x:%02x:%02x",
                 ni.mac[0], ni.mac[1], ni.mac[2], ni.mac[3], ni.mac[4],
                 ni.mac[5]);
    } else {
        snprintf(info->address, sizeof(info->address), "down");
        snprintf(info->mac, sizeof(info->mac), "unavailable");
    }

    gui_gmtime(gui_time(), &tm);
    snprintf(info->date, sizeof(info->date),
             "%s %d %s %d  %02d:%02d:%02d UTC",
             gui_day_name(tm.wday), tm.day, gui_month_name(tm.mon),
             tm.year, tm.hour, tm.min, tm.sec);
}

static int info_label_w(void)
{
    return gui_measure_text_aa("processes", FONT_BODY, FONT_REGULAR,
                               FONT_ROMAN, 0) + 16;   /* 88 px normally */
}

/* A proportional version of the emblem for the compact large-font layout.
 * The classic layout keeps the hand-tuned 66 px original above untouched. */
static int emblem_delta(int v, int r)
{
    return v * r / EMBLEM_R;
}

static int emblem_width(int v, int r)
{
    int out = v * r / EMBLEM_R;

    return out < 1 ? 1 : out;
}

static void draw_emblem_small(gui_window *win, int cx, int cy, int r)
{
    int i;
    int ring = r + emblem_delta(4, r);

    gui_disc(win, cx, cy, ring, gui_shade(GUI_SURFACE, -18));
    gui_disc(win, cx, cy, r, GUI_ACCENT_DARK);
    for (i = 0; i < r; i++)
        gui_circle(win, cx, cy, r - i,
                   gui_mix(GUI_ACCENT_DARK, GUI_DESK_TOP, i * 3));
    gui_circle(win, cx, cy, r, gui_shade(GUI_ACCENT, 20));

    gui_line_w(win, cx, cy - emblem_delta(6, r),
               cx - emblem_delta(46, r), cy - emblem_delta(32, r),
               GUI_WHITE, emblem_width(3, r));
    gui_line_w(win, cx - emblem_delta(46, r), cy - emblem_delta(32, r),
               cx - emblem_delta(26, r), cy - emblem_delta(4, r),
               GUI_WHITE, emblem_width(3, r));
    gui_line_w(win, cx, cy - emblem_delta(6, r),
               cx + emblem_delta(46, r), cy - emblem_delta(32, r),
               GUI_WHITE, emblem_width(3, r));
    gui_line_w(win, cx + emblem_delta(46, r), cy - emblem_delta(32, r),
               cx + emblem_delta(26, r), cy - emblem_delta(4, r),
               GUI_WHITE, emblem_width(3, r));
    gui_line_w(win, cx, cy - emblem_delta(16, r), cx,
               cy + emblem_delta(26, r), GUI_WHITE, emblem_width(4, r));
    gui_disc(win, cx, cy - emblem_delta(20, r), emblem_width(5, r),
             GUI_WHITE);
    gui_line_w(win, cx + emblem_delta(4, r), cy - emblem_delta(21, r),
               cx + emblem_delta(12, r), cy - emblem_delta(19, r),
               GUI_WARN, emblem_width(2, r));
    gui_line_w(win, cx, cy + emblem_delta(24, r),
               cx - emblem_delta(12, r), cy + emblem_delta(40, r),
               GUI_WHITE, emblem_width(2, r));
    gui_line_w(win, cx, cy + emblem_delta(24, r), cx,
               cy + emblem_delta(44, r), GUI_WHITE, emblem_width(2, r));
    gui_line_w(win, cx, cy + emblem_delta(24, r),
               cx + emblem_delta(12, r), cy + emblem_delta(40, r),
               GUI_WHITE, emblem_width(2, r));
}

static void paint_classic(gui_window *win, gui_ui *ui, int *quit,
                          const struct about_info *info)
{
    int header_h = ui_header_h();
    int row_h = ui_row_h();
    int fh = ui_fh();
    int label_w = info_label_w();
    int value_x = INFO_X + label_w;
    int title_w;
    int y;

    gui_vgradient(win, gui_mkrc(0, 0, win->w, header_h),
                  gui_shade(GUI_PANEL, 10), GUI_PANEL);
    draw_body(win, 12, (header_h - fh) / 2, "About this system", GUI_TEXT);
    gui_rect(win, 0, header_h, win->w, 1, GUI_BORDER);

    draw_emblem(win);
    title_w = gui_measure_text_aa("KestrelOS", FONT_BODY, FONT_REGULAR,
                                  FONT_ROMAN, 0);
    draw_body(win, EMBLEM_X - title_w / 2, EMBLEM_Y + EMBLEM_R + 22,
              "KestrelOS", GUI_ACCENT);

    y = header_h + 20;                  /* first baseline row: 54 normally */
    y = row(win, y, label_w, "release", info->release);
    y = row(win, y, label_w, "kernel", info->kernel);
    y = row(win, y, label_w, "uptime", info->uptime);
    y = row(win, y, label_w, "memory", info->memory);
    draw_meter(win, value_x, y - fh * 3 / 8, ui_xscale(220),
               (10 * fh + 8) / 16, info->memory_pct,
               info->memory_pct > 85 ? GUI_ERROR : GUI_OK);
    y += fh * 3 / 4;                    /* 12 px normally */
    y = row(win, y, label_w, "processes", info->processes);
    y = row(win, y, label_w, "user", info->user);
    y = row(win, y, label_w, "display", info->display);
    if (info->net_up) {
        y = row(win, y, label_w, "address", info->address);
        y = row(win, y, label_w, "mac", info->mac);
    } else {
        y = row(win, y, label_w, "network", "down");
        y += row_h;
    }

    draw_body_fit(win, 14, win->h - 30 - fh - 6, info->date,
                  win->w - 128, GUI_TEXT_DIM);

    if (gui_button(win, gui_mkrc(win->w - 100, win->h - 38, 88,
                                 ui_control_h()), "Close", ui))
        *quit = 1;
}

static int compact_cell_h(void)
{
    return ui_sh() + ui_fh() + 18;      /* label, gap, value and padding */
}

static void draw_info_cell(gui_window *win, gui_rc r, const char *label,
                           const char *value, int memory_pct)
{
    int sh = ui_sh();
    int inner_w = r.w - 16;

    gui_fill_round_rect(win, r, 7, gui_shade(GUI_SURFACE, -3));
    gui_stroke_round_rect(win, r, 7, 1, GUI_BORDER);
    gui_draw_text_aa(win, r.x + 8, r.y + 6, label, FONT_SMALL,
                     FONT_REGULAR, FONT_ROMAN, GUI_TEXT_DIM, GUI_TRANSPARENT);
    draw_body_fit(win, r.x + 8, r.y + 10 + sh, value, inner_w, GUI_TEXT);
    if (memory_pct >= 0)
        draw_meter(win, r.x + 8, r.y + r.h - 5, inner_w, 3, memory_pct,
                   memory_pct > 85 ? GUI_ERROR : GUI_OK);
}

/* Large and huge fonts cannot retain the side-by-side fixed layout in a
 * 540 px window: even the kernel string alone is wider than the historical
 * value column.  The compact layout therefore uses full-width/fixed-grid
 * cards.  Values are ellipsized when the window is physically too narrow;
 * labels themselves always receive their full measured width. */
static void paint_compact(gui_window *win, gui_ui *ui, int *quit,
                          const struct about_info *info)
{
    static const char *const labels[8] = {
        "release", "uptime", "memory", "processes",
        "user", "display", "address", "mac"
    };
    const char *values[8];
    int header_h = ui_header_h();
    int fh = ui_fh();
    int ctl_h = ui_control_h();
    int cols = ui_fw() >= 15 ? 3 : 2;
    int cell_h = compact_cell_h();
    int col_gap = 8;
    int row_gap = 8;
    int content_x = 12;
    int content_w = win->w - 24;
    int col_w = (content_w - (cols - 1) * col_gap) / cols;
    int y = header_h + 8;
    int close_w, close_x, close_y;
    int i;

    values[0] = info->release;
    values[1] = info->uptime;
    values[2] = info->memory;
    values[3] = info->processes;
    values[4] = info->user;
    values[5] = info->display;
    values[6] = info->address;
    values[7] = info->mac;

    gui_vgradient(win, gui_mkrc(0, 0, win->w, header_h),
                  gui_shade(GUI_PANEL, 10), GUI_PANEL);
    draw_body(win, 12, (header_h - fh) / 2, "About this system", GUI_TEXT);
    draw_emblem_small(win, win->w - 14 - (header_h - 12) / 2, header_h / 2,
                      (header_h - 12) / 2);
    gui_rect(win, 0, header_h, win->w, 1, GUI_BORDER);

    draw_info_cell(win, gui_mkrc(content_x, y, content_w, cell_h),
                   "kernel", info->kernel, -1);
    y += cell_h + row_gap;

    for (i = 0; i < 8; i++) {
        int col = i % cols;
        int row = i / cols;
        gui_rc r = gui_mkrc(content_x + col * (col_w + col_gap),
                            y + row * (cell_h + row_gap), col_w, cell_h);

        draw_info_cell(win, r, labels[i], values[i],
                       i == 2 ? info->memory_pct : -1);
    }

    close_w = gui_measure_text_aa("Close", FONT_BODY, FONT_REGULAR,
                                  FONT_ROMAN, 0) + 32;
    if (close_w < 88)
        close_w = 88;
    close_x = win->w - 12 - close_w;
    close_y = win->h - 10 - ctl_h;
    draw_body_fit(win, 12, win->h - fh - 12, info->date,
                  close_x - 22, GUI_TEXT_DIM);
    if (gui_button(win, gui_mkrc(close_x, close_y, close_w, ctl_h),
                   "Close", ui))
        *quit = 1;
}

static void paint(gui_window *win, gui_ui *ui, int *quit)
{
    struct about_info info;
    int label_w, max_value_w = 0;
    const char *row_values[8];
    int i;

    collect_info(&info);
    row_values[0] = info.release;
    row_values[1] = info.kernel;
    row_values[2] = info.uptime;
    row_values[3] = info.memory;
    row_values[4] = info.processes;
    row_values[5] = info.user;
    row_values[6] = info.display;
    row_values[7] = info.net_up ? info.mac : "unavailable";
    for (i = 0; i < 8; i++) {
        int tw = gui_measure_text_aa(row_values[i], FONT_BODY, FONT_REGULAR,
                                     FONT_ROMAN, 0);
        if (tw > max_value_w)
            max_value_w = tw;
    }

    gui_clear(win, GUI_SURFACE);
    label_w = info_label_w();
    if (INFO_X + label_w + max_value_w + 12 <= win->w)
        paint_classic(win, ui, quit, &info);
    else
        paint_compact(win, ui, quit, &info);
}

int main(int argc, char **argv)
{
    struct k_event ev;
    gui_window *win;
    gui_ui ui;
    unsigned long next = 0;
    int quit = 0, dirty = 1;

    (void)argc;
    (void)argv;

    read_version();
    memset(&ui, 0, sizeof(ui));

    win = gui_open("About KestrelOS", 200, 130, WIN_W, WIN_H, 0);
    if (!win) {
        printf("about: no window manager available\n");
        return 1;
    }

    while (win->open && !quit) {
        int got = gui_next_event(win, &ev, 100);

        if (got < 0)
            break;
        gui_ui_begin(&ui);
        if (got > 0) {
            gui_ui_event(&ui, &ev);
            if (ev.type == KEV_CLOSE)
                break;
            if (ev.type == KEV_KEY && (ev.key == 27 || ev.key == 'q'))
                break;
            dirty = 1;
        }
        if (uptime_ms() >= next) {
            next = uptime_ms() + 1000;
            dirty = 1;
        }
        if (!dirty)
            continue;
        paint(win, &ui, &quit);
        if (gui_flush(win) != 0)
            break;
        dirty = 0;
    }

    gui_close(win);
    return 0;
}
