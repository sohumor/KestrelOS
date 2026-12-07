/* Host regression tests for libgui's pure raster primitives. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

#define W 96
#define H 72
#define GUARD 0xA55AA55AU
#define BG 0x102030U

static gui_theme test_theme = {
    .desk_top = 0x111A2A, .desk_bottom = 0x070B12,
    .panel = 0x151F2F, .panel_hi = 0x243249,
    .surface = 0x192436, .surface_alt = 0x223047,
    .sunken = 0x0F1724, .border = 0x0A101A, .edge = 0x3B4D67,
    .text = 0xE9F0F8, .text_dim = 0x91A0B5, .text_inv = 0x101827,
    .accent = 0x60A5FA, .accent_dark = 0x335F91,
    .ok = 0x4ADE80, .warn = 0xFBBF24, .error = 0xFB7185,
    .white = 0xF8FAFC, .black = 0x060A11,
};

const gui_theme *gui_theme_current(void)
{
    return &test_theme;
}

/* editor.c is included directly so the existing host-test target can cover
 * the drag-source state machine without changing the host-test manifest. */
static char last_drag_text[256];
static int drag_begins, drag_ends, drag_cancels;

int gui_dnd_begin_text(const char *text, int len, const char *label)
{
    (void)label;
    if (len < 0)
        len = (int)strlen(text);
    if (len >= (int)sizeof(last_drag_text))
        len = (int)sizeof(last_drag_text) - 1;
    memcpy(last_drag_text, text, (size_t)len);
    last_drag_text[len] = '\0';
    drag_begins++;
    return 0;
}

int gui_dnd_end(void)
{
    drag_ends++;
    return 0;
}

int gui_dnd_cancel(void)
{
    drag_cancels++;
    return 0;
}

unsigned long uptime_ms(void)
{
    return 0;
}

int gui_clipboard_copy(const char *text, int len, const char *label)
{
    (void)text;
    (void)len;
    (void)label;
    return 0;
}

int gui_clipboard_paste(char *out, int cap)
{
    (void)out;
    (void)cap;
    return 0;
}

int gui_scrollbar(gui_window *win, gui_rc r, int total, int visible,
                  int *top, gui_ui *ui)
{
    (void)win;
    (void)r;
    (void)total;
    (void)visible;
    (void)top;
    (void)ui;
    return 0;
}

int gui_hit(gui_rc r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

#include "../libgui/editor.c"

static int changed_pixels(const uint32_t *pixels, uint32_t bg)
{
    int changed = 0;

    for (int i = 0; i < W * H; i++)
        if (pixels[i] != bg)
            changed++;
    return changed;
}

static void test_text_aa(void)
{
    enum { TW = 24, TH = 24 };
    uint32_t backing[TW * TH];
    uint32_t before[TW * TH];
    gui_window root = {
        .w = TW, .h = TH, .px = backing, .open = 1,
        .clip = { 0, 0, TW, TH },
    };
    gui_window pane = { 0 };
    int mid = 0;

    for (unsigned i = 0; i < sizeof(backing) / sizeof(*backing); i++)
        backing[i] = GUARD;
    assert(gui_paint_view(&pane, &root, gui_mkrc(2, 2, 12, 18)) == 0);
    gui_clear(&pane, BG);

    /* Metrics are inherited from the legacy API exactly, while the glyph
     * itself is blended through coverage and therefore has intermediate
     * colours at its edges. */
    assert(gui_text(&pane, 1, 1, "A", 0xFFFFFF, GUI_TRANSPARENT) == 9);
    assert(gui_text_w("abcde") == 5 * GUI_FONT_W);
    assert(gui_text_n(&pane, 1, 1, "abc", 2, 0xFFFFFF,
                      GUI_TRANSPARENT) == 17);
    assert(gui_text_n(&pane, 1, 1, "abc", -1, 0xFFFFFF,
                      GUI_TRANSPARENT) == 1);
    assert(gui_text(NULL, 5, 3, "abc", 0xFFFFFF,
                    GUI_TRANSPARENT) == 5 + 3 * GUI_FONT_W);
    assert(gui_char(NULL, 5, 3, 'A', 0xFFFFFF,
                    GUI_TRANSPARENT) == 5 + GUI_FONT_W);

    for (int y = 2; y < 20; y++)
        for (int x = 2; x < 14; x++) {
            uint32_t v = backing[y * TW + x];

            if (v != BG && v != 0xFFFFFF)
                mid++;
        }
    assert(mid > 0);

    /* NUL was historically just another out-of-range glyph in gui_char:
     * it draws the fallback box and advances one cell. */
    gui_clear(&pane, BG);
    assert(gui_char(&pane, 1, 1, '\0', 0xFFFFFF, GUI_TRANSPARENT) == 9);
    {
        int fallback_ink = 0;

        for (int y = 2; y < 20; y++)
            for (int x = 2; x < 14; x++)
                if (backing[y * TW + x] != BG)
                    fallback_ink++;
        assert(fallback_ink > 0);
    }

    /* An opaque background still fills the whole glyph cell first. */
    gui_clear(&pane, BG);
    assert(gui_text(&pane, 1, 1, "A", 0xFFFFFF, 0x112233L) == 9);
    assert(backing[(2 + 1) * TW + (2 + 1)] == 0x112233);

    /* Negative-length text is a no-op in this legacy API, and nothing may
     * escape the paint view into the backing store. */
    memcpy(before, backing, sizeof(before));
    assert(gui_text_n(&pane, 1, 1, "A", -2, 0xFFFFFF,
                      GUI_TRANSPARENT) == 1);
    assert(memcmp(before, backing, sizeof(before)) == 0);
    for (int y = 0; y < TH; y++)
        for (int x = 0; x < TW; x++)
            if (x < 2 || x >= 14 || y < 2 || y >= 20)
                assert(backing[y * TW + x] == GUARD);

    puts("gui text: antialiasing, metrics, backgrounds and view stride ok");
}

static void test_paint_views(void)
{
    uint32_t backing[8 * 6];
    const uint32_t image[] = { 1, 2, 0, 3, 4, 0 };
    gui_window root = {
        .w = 8, .h = 6, .px = backing, .open = 1,
        .clip = { 1, 1, 6, 4 },
    };
    gui_window pane = { 0 }, inset;

    for (unsigned i = 0; i < sizeof(backing) / sizeof(*backing); i++)
        backing[i] = GUARD;
    assert(gui_paint_view(&pane, &root, gui_mkrc(0, 1, 3, 3)) == -1);
    assert(pane.px == NULL);
    assert(gui_paint_view(&pane, &root, gui_mkrc(2, 1, 4, 4)) == 0);
    assert(!pane.open && pane.px == &backing[10]);
    gui_clear(&pane, BG);

    gui_clip(&pane, gui_mkrc(1, 0, 3, 4));
    assert(gui_paint_view(&inset, &pane, gui_mkrc(0, 0, 2, 3)) == -1);
    assert(gui_paint_view(&inset, &pane, gui_mkrc(1, 1, 2, 3)) == 0);
    gui_clip(&inset, gui_mkrc(0, 0, 1, 1));
    gui_unclip(&inset);
    gui_bitmap(&inset, 0, 1, 2, 2, image, 3);
    gui_scroll_up(&inset, 1, BG);
    gui_blend_pixel(&inset, 1, 2, 0xFFFFFF, 255);
    gui_pixel(&inset, 2, 0, 0);
    gui_pixel(&inset, 0, -1, 0);
    assert(gui_peek(&inset, 0, 0) == 1);
    assert(gui_peek(&inset, 1, 1) == 4);
    assert(gui_peek(&inset, 1, 2) == 0xFFFFFF);

    for (int y = 0; y < root.h; y++) {
        for (int x = 0; x < root.w; x++) {
            uint32_t expected = GUARD;
            if (x >= 2 && x < 6 && y >= 1 && y < 5)
                expected = BG;
            if (x >= 3 && x < 5 && y >= 2 && y < 4)
                expected = image[(y - 2) * 3 + (x - 3)];
            if (x == 4 && y == 4)
                expected = 0xFFFFFF;
            assert(backing[y * root.w + x] == expected);
        }
    }
    puts("gui paint views: nested bounds and backing stride ok");
}

static void test_dnd_protocol(void)
{
    char buf[128], name[K_SLIP_NAME_MAX];
    uint32_t parcel = 0, ptype = 0, wid = 0;
    int32_t x = 0, y = 0;

    assert(gui_dnd_pack_begin(buf, sizeof(buf), 123, K_PARCEL_TEXT) == 0);
    assert(!strcmp(buf, GUI_DND_BEGIN_HEADER "123\t1\n"));
    assert(gui_dnd_parse_begin(buf, &parcel, &ptype) == 0);
    assert(parcel == 123 && ptype == K_PARCEL_TEXT);
    assert(gui_dnd_parse_begin("@krec parcel:int ptype:int\n1\t\n",
                               &parcel, &ptype) != 0);
    assert(gui_dnd_parse_begin("bogus\n1\t1\n", &parcel, &ptype) != 0);

    assert(gui_dnd_pack_drop(buf, sizeof(buf), 123, 7, -20, 451) == 0);
    assert(gui_dnd_parse_drop(buf, &parcel, &wid, &x, &y) == 0);
    assert(parcel == 123 && wid == 7 && x == -20 && y == 451);
    assert(gui_dnd_service_name(name, sizeof(name), 42) == 0);
    assert(!strcmp(name, GUI_DND_SERVICE_PREFIX "42"));
    puts("gui dnd protocol: pack/parse ok");
}

static void editor_ui_event(gui_editor *ed, gui_rc r, gui_ui *ui)
{
    (void)gui_editor_event(ed, r, ui);
    memset(ui, 0, sizeof(*ui));
}

static void test_editor_drag_source(void)
{
    gui_editor *ed = gui_editor_create();
    gui_rc r = gui_mkrc(0, 0, 240, 120);
    gui_ui ui;
    int x0 = 45, y0 = 4, x1 = 45 + 5 * GUI_FONT_W;
    char sel[32];

    assert(ed != 0);
    assert(gui_editor_set_text(ed, "hello world\nsecond line") == 0);
    gui_editor_set_dnd(ed, 1);
    memset(&ui, 0, sizeof(ui));
    drag_begins = drag_ends = drag_cancels = 0;
    last_drag_text[0] = '\0';

    /* Create a selection of "hello" with the pre-existing mouse selection. */
    ui.down = 1;
    ui.down_x = x0;
    ui.down_y = y0;
    ui.mx = x0;
    ui.my = y0;
    ui.buttons = K_MOUSE_LEFT;
    editor_ui_event(ed, r, &ui);
    ui.down_x = x0;
    ui.down_y = y0;
    ui.mx = x1;
    ui.my = y0;
    ui.buttons = K_MOUSE_LEFT;
    editor_ui_event(ed, r, &ui);
    ui.up = 1;
    ui.up_x = x1;
    ui.up_y = y0;
    ui.down_x = x0;
    ui.down_y = y0;
    editor_ui_event(ed, r, &ui);
    assert(ed->sel_active);
    assert(gui_editor_selection_text(ed, sel, sizeof(sel)) == 5);
    assert(!strcmp(sel, "hello"));

    /* Press inside that selection and cross the drag threshold. */
    ui.down = 1;
    ui.down_x = x0 + 2 * GUI_FONT_W;
    ui.down_y = y0;
    ui.mx = ui.down_x;
    ui.my = y0;
    ui.buttons = K_MOUSE_LEFT;
    editor_ui_event(ed, r, &ui);
    assert(ed->sel_active && ed->drag_pending);
    ui.down_x = x0 + 2 * GUI_FONT_W;
    ui.down_y = y0;
    ui.mx = x0 + 2 * GUI_FONT_W + 12;
    ui.my = y0;
    ui.buttons = K_MOUSE_LEFT;
    editor_ui_event(ed, r, &ui);
    assert(drag_begins == 1);
    assert(!strcmp(last_drag_text, "hello"));
    ui.up = 1;
    ui.up_x = x0 + 2 * GUI_FONT_W + 12;
    ui.up_y = y0;
    ui.down_x = x0 + 2 * GUI_FONT_W;
    ui.down_y = y0;
    editor_ui_event(ed, r, &ui);
    assert(drag_ends == 1);
    assert(drag_cancels == 0);
    assert(ed->sel_active);

    /* A click inside a selection without crossing the threshold collapses it. */
    ui.down = 1;
    ui.down_x = x0 + GUI_FONT_W;
    ui.down_y = y0;
    ui.mx = ui.down_x;
    ui.my = y0;
    ui.buttons = K_MOUSE_LEFT;
    editor_ui_event(ed, r, &ui);
    ui.up = 1;
    ui.up_x = x0 + GUI_FONT_W;
    ui.up_y = y0;
    ui.down_x = x0 + GUI_FONT_W;
    ui.down_y = y0;
    editor_ui_event(ed, r, &ui);
    assert(!ed->sel_active);

    gui_editor_destroy(ed);
    puts("gui editor drag source: threshold, payload, click fallback ok");
}

int main(void)
{
    uint32_t storage[W * H + 2];
    gui_window win;

    storage[0] = GUARD;
    storage[W * H + 1] = GUARD;
    for (int i = 0; i < W * H; i++)
        storage[i + 1] = BG;

    memset(&win, 0, sizeof(win));
    win.w = W;
    win.h = H;
    win.px = storage + 1;
    win.clip = gui_mkrc(0, 0, W, H);

    gui_round_rect(&win, gui_mkrc(10, 8, 30, 24), 7, 0xCC3355);
    assert(gui_peek(&win, 10, 8) == BG);
    assert(gui_peek(&win, 25, 20) == 0xCC3355);

    gui_round_frame(&win, gui_mkrc(44, 8, 30, 24), 7, 0x33CC88);
    assert(gui_peek(&win, 59, 8) == 0x33CC88);
    assert(gui_peek(&win, 59, 20) == BG);

    gui_hgradient(&win, gui_mkrc(4, 38, 40, 8), 0x000000, 0xFFFFFF);
    assert(gui_peek(&win, 4, 40) == 0x000000);
    assert(gui_peek(&win, 43, 40) == 0xFFFFFF);

    for (int icon = GUI_ICON_APPS; icon <= GUI_ICON_CHECK; icon++)
        gui_icon(&win, 48 + (icon % 4) * 11, 38 + (icon / 4) * 7,
                 16, (enum gui_icon)icon, 0xFFFFFF);

    /* Filled discs and weighted lines: the primitives gpaint's brush,
     * shapes and eyedropper preview exercise. */
    gui_fill_circle(&win, 80, 66, 5, 0x2277EE);
    assert(gui_peek(&win, 80, 66) == 0x2277EE);
    assert(gui_peek(&win, 78, 66) == 0x2277EE);
    gui_disc(&win, 12, 52, 4, 0xEE2277);
    assert(gui_peek(&win, 12, 52) == 0xEE2277);

    gui_line_w(&win, 4, 60, 44, 60, 0x0A0A0A, 3);
    assert(gui_peek(&win, 24, 60) == 0x0A0A0A);
    assert(gui_peek(&win, 24, 61) == 0x0A0A0A);
    assert(gui_peek(&win, 24, 59) == 0x0A0A0A);
    assert(gui_peek(&win, 24, 62) == BG);
    assert(gui_peek(&win, 24, 58) == BG);
    gui_line_w(&win, 8, 66, 8, 70, 0x335577, 3);
    assert(gui_peek(&win, 7, 68) == 0x335577);
    assert(gui_peek(&win, 9, 68) == 0x335577);

    assert(changed_pixels(win.px, BG) > 500);
    assert(storage[0] == GUARD);
    assert(storage[W * H + 1] == GUARD);
    assert(gui_mix(0x000000, 0xFFFFFF, 128) == 0x7F7F7F);
    assert(gui_shade(0x808080, 25) == 0x9F9F9F);

    test_paint_views();
    test_text_aa();
    test_dnd_protocol();
    test_editor_drag_source();
    puts("gui primitives: ok");
    return 0;
}
