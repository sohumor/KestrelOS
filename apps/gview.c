/* gview.c - KestrelOS image viewer.
 *
 * Decodes PNG, JPEG, GIF (first frame), BMP, ICO/CUR, SVG, QOI and Netpbm
 * files through libimg and presents them in the Avionics desktop style.
 * Scaling uses libimg's integer area-average/bilinear resampler; transparent
 * pixels are composited over the flat dark viewport.
 *
 * Keys: + / - zoom, 0 fit to window, 1 actual size, arrows pan, [ ] or
 * n/p cycle images in the same directory, q/Esc quit.  Dragging with the
 * left mouse button pans, and the mouse wheel zooms when wheel events are
 * available (the event stream does not expose a Ctrl modifier bit).
 *
 * usage: gview [--cwd=<dir>] <image-file>
 */

#include <kestrel.h>
#include <kestrel_cwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui.h"
#include "img.h"

#define INIT_W              800
#define INIT_H              560
#define MAX_PATH            256
#define MAX_NAME            64
#define SCAN_MAX_FILES      256
#define SCAN_MAX_DIRENTS    1024
#define PAN_STEP            48

#define ZOOM_MIN            1
#define ZOOM_MAX            1600

/* libimg accepts much larger inputs, but a 128 MiB machine cannot afford to
 * materialise unbounded pixel planes.  These budgets are still comfortably
 * above ordinary desktop screenshots and camera-sized previews. */
#define MAX_FILE_BYTES      (32UL * 1024UL * 1024UL)
#define MAX_INPUT_PIXELS    (8UL * 1000UL * 1000UL)
#define MAX_OUTPUT_PIXELS   (4UL * 1000UL * 1000UL)

static struct image original;
static struct image scaled;
static int scaled_zoom;

static int have_image;
static int cur_fmt = IMG_FMT_UNKNOWN;
static int cur_frames = 1;
static char cur_path[MAX_PATH];
static char cur_dir[MAX_PATH] = "/";
static char cur_name[MAX_NAME];
static char load_error[160];
static char scale_error[128];
static char notice[96];

static char scan_dir[MAX_PATH] = "/";
static char scan_names[SCAN_MAX_FILES][MAX_NAME];
static int scan_count;
static int scan_index = -1;

static int fit_mode = 1;
static int zoom_percent = 100;
static int pan_x;
static int pan_y;
static int view_needs_reset = 1;

static int dragging;
static int drag_last_x;
static int drag_last_y;

/* 26 px at the normal font tier; grows with the scaled body face. */
static int status_h(void)
{
    return gui_ui_font_h() + 10;
}

static void draw_body_text(gui_window *win, int x, int y, const char *s,
                           uint32_t fg)
{
    gui_draw_text_aa(win, x, y, s, FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                     fg, GUI_TRANSPARENT);
}

/* ------------------------------------------------------------- strings */

static int lower_ch(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int ext_is(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');

    if (!dot || dot == name)
        return 0;
    dot++;
    while (*dot && *ext) {
        if (lower_ch((unsigned char)*dot) != lower_ch((unsigned char)*ext))
            return 0;
        dot++;
        ext++;
    }
    return *dot == '\0' && *ext == '\0';
}

static int is_image_name(const char *name)
{
    return ext_is(name, "png") || ext_is(name, "jpg") ||
           ext_is(name, "jpeg") || ext_is(name, "gif") ||
           ext_is(name, "bmp") || ext_is(name, "ico") ||
           ext_is(name, "cur") || ext_is(name, "svg") ||
           ext_is(name, "qoi") || ext_is(name, "pnm") ||
           ext_is(name, "pbm") || ext_is(name, "pgm") ||
           ext_is(name, "ppm");
}

static int cmp_names(const char *a, const char *b)
{
    int i = 0;

    while (a[i] && b[i]) {
        int ca = lower_ch((unsigned char)a[i]);
        int cb = lower_ch((unsigned char)b[i]);
        if (ca != cb)
            return ca < cb ? -1 : 1;
        i++;
    }
    if (a[i] != b[i])
        return a[i] ? 1 : -1;
    return strcmp(a, b);
}

/* -------------------------------------------------------------- paths */

static void normalize_path(const char *input, char *out, unsigned long outsz)
{
    char copy[MAX_PATH];
    char seg[MAX_NAME];
    const char *p = input;
    unsigned long len = 1;

    if (!outsz)
        return;
    strncpy(copy, input, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';
    p = copy;
    if (outsz > MAX_PATH)
        outsz = MAX_PATH;
    out[0] = '/';
    out[1] = '\0';

    while (*p) {
        unsigned long n = 0;
        unsigned long i;

        while (*p == '/')
            p++;
        while (*p && *p != '/' && n + 1 < sizeof(seg))
            seg[n++] = *p++;
        seg[n] = '\0';
        while (*p && *p != '/')
            p++;
        if (n == 0)
            continue;
        if (strcmp(seg, ".") == 0)
            continue;
        if (strcmp(seg, "..") == 0) {
            while (len > 1 && out[len - 1] != '/')
                len--;
            if (len > 1)
                len--;
            out[len] = '\0';
            continue;
        }
        if (len > 1 && len + 1 < outsz)
            out[len++] = '/';
        for (i = 0; i < n && len + 1 < outsz; i++)
            out[len++] = seg[i];
        out[len] = '\0';
    }
}

static void resolve_path(const char *cwd, const char *raw, char *out,
                         unsigned long outsz)
{
    char joined[MAX_PATH];

    if (!raw || !raw[0]) {
        out[0] = '\0';
        return;
    }
    if (raw[0] == '/') {
        snprintf(joined, sizeof(joined), "%s", raw);
    } else if (!cwd || !cwd[0] || strcmp(cwd, "/") == 0) {
        snprintf(joined, sizeof(joined), "/%s", raw);
    } else {
        snprintf(joined, sizeof(joined), "%s/%s", cwd, raw);
    }
    normalize_path(joined, out, outsz);
}

static void split_path(const char *path, char *dir, unsigned long dirsz,
                       char *name, unsigned long namesz)
{
    const char *slash = strrchr(path, '/');
    unsigned long n;

    if (!slash) {
        snprintf(dir, dirsz, "/");
        snprintf(name, namesz, "%s", path);
        return;
    }
    if (slash == path) {
        snprintf(dir, dirsz, "/");
    } else {
        n = (unsigned long)(slash - path);
        if (n >= dirsz)
            n = dirsz - 1;
        memcpy(dir, path, n);
        dir[n] = '\0';
    }
    snprintf(name, namesz, "%s", slash + 1);
}

static void join_path(const char *dir, const char *name, char *out,
                      unsigned long outsz)
{
    if (!dir[0] || strcmp(dir, "/") == 0)
        snprintf(out, outsz, "/%s", name);
    else
        snprintf(out, outsz, "%s/%s", dir, name);
}

/* ------------------------------------------------------ directory scan */

static void scan_images(const char *dir, const char *current_name)
{
    struct k_dirent de;
    int index;

    scan_count = 0;
    scan_index = -1;
    snprintf(scan_dir, sizeof(scan_dir), "%s", dir);

    for (index = 0; index < SCAN_MAX_DIRENTS; index++) {
        char name[MAX_NAME];
        int pos;

        if (scan_count >= SCAN_MAX_FILES)
            break;
        if (readdir_at(scan_dir, index, &de) != 0)
            break;
        if (de.is_dir || !is_image_name(de.name))
            continue;
        snprintf(name, sizeof(name), "%s", de.name);
        pos = scan_count;
        while (pos > 0 && cmp_names(name, scan_names[pos - 1]) < 0) {
            memcpy(scan_names[pos], scan_names[pos - 1], MAX_NAME);
            pos--;
        }
        memcpy(scan_names[pos], name, MAX_NAME);
        scan_count++;
    }

    for (index = 0; index < scan_count; index++) {
        if (strcmp(scan_names[index], current_name) == 0) {
            scan_index = index;
            break;
        }
    }
}

/* ------------------------------------------------------------ file I/O */

static int read_whole_file(const char *path, unsigned char **out,
                           unsigned long *out_len)
{
    struct k_stat st;
    unsigned char *buf;
    unsigned long done = 0;
    int fd;

    *out = 0;
    *out_len = 0;
    if (stat_(path, &st) != 0) {
        snprintf(load_error, sizeof(load_error), "cannot stat %s", path);
        return -1;
    }
    if (st.is_dir) {
        snprintf(load_error, sizeof(load_error), "%s is a directory", path);
        return -1;
    }
    if (st.size == 0) {
        snprintf(load_error, sizeof(load_error), "%s is empty", path);
        return -1;
    }
    if ((unsigned long)st.size > MAX_FILE_BYTES) {
        snprintf(load_error, sizeof(load_error),
                 "%s exceeds the 32 MiB viewer input limit", path);
        return -1;
    }

    buf = (unsigned char *)malloc(st.size);
    if (!buf) {
        snprintf(load_error, sizeof(load_error),
                 "out of memory reading %s", path);
        return -1;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(load_error, sizeof(load_error), "cannot open %s", path);
        free(buf);
        return -1;
    }
    while (done < st.size) {
        long n = read(fd, buf + done, (unsigned long)st.size - done);
        if (n <= 0)
            break;
        done += (unsigned long)n;
    }
    close(fd);
    if (done != st.size) {
        snprintf(load_error, sizeof(load_error),
                 "could not read %s completely", path);
        free(buf);
        return -1;
    }

    *out = buf;
    *out_len = st.size;
    return 0;
}

/* ----------------------------------------------------------- image state */

static void clear_images(void)
{
    img_free(&original);
    img_free(&scaled);
    scaled_zoom = 0;
    have_image = 0;
}

static void load_image_file(const char *path)
{
    unsigned char *data = 0;
    unsigned long len = 0;
    struct img_info info;
    unsigned long pixels;
    int rc;

    clear_images();
    scale_error[0] = '\0';
    load_error[0] = '\0';
    notice[0] = '\0';
    snprintf(cur_path, sizeof(cur_path), "%s", path);
    split_path(cur_path, cur_dir, sizeof(cur_dir), cur_name, sizeof(cur_name));

    if (read_whole_file(cur_path, &data, &len) != 0)
        goto done;
    rc = img_probe(data, len, &info);
    if (rc != IMG_OK) {
        snprintf(load_error, sizeof(load_error), "%s: %s",
                 cur_name, img_error(rc));
        goto done;
    }
    pixels = (unsigned long)info.w * (unsigned long)info.h;
    if (pixels > MAX_INPUT_PIXELS) {
        snprintf(load_error, sizeof(load_error),
                 "%dx%d exceeds the viewer memory budget", info.w, info.h);
        goto done;
    }

    rc = img_decode(data, len, &original);
    if (rc != IMG_OK) {
        snprintf(load_error, sizeof(load_error), "%s: %s",
                 cur_name, img_error(rc));
        img_free(&original);
        goto done;
    }

    have_image = 1;
    cur_fmt = info.fmt;
    cur_frames = info.frames > 0 ? info.frames : 1;
    view_needs_reset = 1;
    pan_x = pan_y = 0;

done:
    if (data)
        free(data);
    if (!have_image)
        view_needs_reset = 1;
}

static void make_window_title(char *out, unsigned long outsz)
{
    if (have_image) {
        snprintf(out, outsz, "%s - %dx%d %s", cur_name,
                 original.w, original.h, img_format_name(cur_fmt));
    } else {
        snprintf(out, outsz, "%s - image error", cur_name);
    }
}

/* -------------------------------------------------------- zoom and pan */

static void viewport_size(const gui_window *win, int *vw, int *vh)
{
    *vw = win->w;
    *vh = win->h - status_h();
    if (*vw < 1)
        *vw = 1;
    if (*vh < 1)
        *vh = 1;
}

static void dimensions_for_zoom(int zoom, int *w, int *h)
{
    long sw = ((long)original.w * zoom + 99) / 100;
    long sh = ((long)original.h * zoom + 99) / 100;

    if (sw < 1)
        sw = 1;
    if (sh < 1)
        sh = 1;
    if (sw > 0x7fffffffL)
        sw = 0x7fffffffL;
    if (sh > 0x7fffffffL)
        sh = 0x7fffffffL;
    *w = (int)sw;
    *h = (int)sh;
}

static int max_zoom_possible(void);

static int fit_zoom_for(int vw, int vh)
{
    long zw;
    long zh;
    long z;
    int maxz;

    if (!have_image)
        return 100;
    zw = ((long)vw * 100) / original.w;
    zh = ((long)vh * 100) / original.h;
    z = zw < zh ? zw : zh;
    if (z < ZOOM_MIN)
        z = ZOOM_MIN;
    if (z > ZOOM_MAX)
        z = ZOOM_MAX;
    maxz = max_zoom_possible();
    if (z > maxz)
        z = maxz;
    return (int)z;
}

static void sync_fit_zoom(gui_window *win)
{
    int vw, vh;

    if (!fit_mode || !have_image)
        return;
    viewport_size(win, &vw, &vh);
    zoom_percent = fit_zoom_for(vw, vh);
}

static int zoom_output_ok(int zoom)
{
    int w, h;

    if (!have_image)
        return 0;
    dimensions_for_zoom(zoom, &w, &h);
    return w <= IMG_MAX_DIM && h <= IMG_MAX_DIM &&
           (unsigned long)w * (unsigned long)h <= MAX_OUTPUT_PIXELS;
}

static int max_zoom_possible(void)
{
    int lo = ZOOM_MIN;
    int hi = ZOOM_MAX;
    int best = ZOOM_MIN;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (zoom_output_ok(mid)) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

static void clamp_pan(gui_window *win)
{
    int vw, vh, sw, sh;
    int base_x, base_y;
    int x, y;

    if (!have_image) {
        pan_x = pan_y = 0;
        return;
    }
    viewport_size(win, &vw, &vh);
    sync_fit_zoom(win);
    dimensions_for_zoom(zoom_percent, &sw, &sh);
    base_x = (vw - sw) / 2;
    base_y = (vh - sh) / 2;

    if (sw <= vw) {
        pan_x = 0;
    } else {
        x = base_x + pan_x;
        if (x > 0)
            pan_x = -base_x;
        else if (x < vw - sw)
            pan_x = (vw - sw) - base_x;
    }
    if (sh <= vh) {
        pan_y = 0;
    } else {
        y = base_y + pan_y;
        if (y > 0)
            pan_y = -base_y;
        else if (y < vh - sh)
            pan_y = (vh - sh) - base_y;
    }
}

static void reset_view(gui_window *win)
{
    int vw, vh;

    viewport_size(win, &vw, &vh);
    if (have_image && (original.w > vw || original.h > vh)) {
        fit_mode = 1;
        zoom_percent = fit_zoom_for(vw, vh);
    } else {
        fit_mode = 0;
        zoom_percent = 100;
    }
    pan_x = pan_y = 0;
    view_needs_reset = 0;
}

static void set_zoom_preserve_at(gui_window *win, int zoom, int fit,
                                 int anchor_x, int anchor_y)
{
    int vw, vh;
    int oldsw = 0, oldsh = 0;
    int oldx = 0, oldy = 0;
    int newsw, newsh;
    int base_x, base_y;
    long long fx = 0, fy = 0;
    int usable_old = 0;

    viewport_size(win, &vw, &vh);
    if (anchor_x < 0 || anchor_y < 0 || anchor_x >= vw || anchor_y >= vh) {
        anchor_x = vw / 2;
        anchor_y = vh / 2;
    }

    if (have_image) {
        sync_fit_zoom(win);
        dimensions_for_zoom(zoom_percent, &oldsw, &oldsh);
        if (oldsw > 0 && oldsh > 0) {
            oldx = (vw - oldsw) / 2 + pan_x;
            oldy = (vh - oldsh) / 2 + pan_y;
            fx = ((long long)(anchor_x - oldx) * 65536) / oldsw;
            fy = ((long long)(anchor_y - oldy) * 65536) / oldsh;
            usable_old = 1;
        }
    }

    fit_mode = fit;
    zoom_percent = zoom;
    if (zoom_percent < ZOOM_MIN)
        zoom_percent = ZOOM_MIN;
    if (zoom_percent > ZOOM_MAX)
        zoom_percent = ZOOM_MAX;
    sync_fit_zoom(win);

    if (!have_image) {
        pan_x = pan_y = 0;
        return;
    }
    dimensions_for_zoom(zoom_percent, &newsw, &newsh);
    base_x = (vw - newsw) / 2;
    base_y = (vh - newsh) / 2;
    if (!fit_mode && usable_old) {
        int x = anchor_x - (int)((fx * newsw) / 65536);
        int y = anchor_y - (int)((fy * newsh) / 65536);
        pan_x = x - base_x;
        pan_y = y - base_y;
    } else {
        pan_x = pan_y = 0;
    }
    clamp_pan(win);
}

static void set_zoom_preserve(gui_window *win, int zoom, int fit)
{
    int vw, vh;

    viewport_size(win, &vw, &vh);
    set_zoom_preserve_at(win, zoom, fit, vw / 2, vh / 2);
}

static void zoom_in(gui_window *win, int x, int y)
{
    int z = zoom_percent + zoom_percent / 4 + 1;
    int maxz = max_zoom_possible();
    int vw, vh;

    viewport_size(win, &vw, &vh);
    if (x < 0 || y < 0 || x >= vw || y >= vh) {
        x = vw / 2;
        y = vh / 2;
    }
    if (!have_image)
        return;
    if (z > ZOOM_MAX)
        z = ZOOM_MAX;
    if (z > maxz)
        z = maxz;
    if (z <= zoom_percent) {
        snprintf(notice, sizeof(notice), "zoom limited by memory budget");
        return;
    }
    set_zoom_preserve_at(win, z, 0, x, y);
}

static void zoom_out(gui_window *win, int x, int y)
{
    int z = zoom_percent - zoom_percent / 4 - 1;
    int vw, vh;

    viewport_size(win, &vw, &vh);
    if (x < 0 || y < 0 || x >= vw || y >= vh) {
        x = vw / 2;
        y = vh / 2;
    }
    if (!have_image)
        return;
    if (z < ZOOM_MIN)
        z = ZOOM_MIN;
    if (z == zoom_percent)
        return;
    set_zoom_preserve_at(win, z, 0, x, y);
}

static void pan_by(gui_window *win, int dx, int dy)
{
    if (!have_image)
        return;
    pan_x += dx;
    pan_y += dy;
    clamp_pan(win);
}

/* --------------------------------------------------------- scaling/blit */

static const struct image *prepared_image(void)
{
    int sw, sh;
    int rc;

    if (!have_image)
        return 0;
    if (zoom_percent == 100)
        return &original;
    if (scaled_zoom == zoom_percent && scaled.px)
        return &scaled;

    img_free(&scaled);
    scaled_zoom = 0;
    dimensions_for_zoom(zoom_percent, &sw, &sh);
    if ((unsigned long)sw * (unsigned long)sh > MAX_OUTPUT_PIXELS ||
        sw > IMG_MAX_DIM || sh > IMG_MAX_DIM) {
        snprintf(scale_error, sizeof(scale_error),
                 "%dx%d scaled output exceeds the memory budget", sw, sh);
        return 0;
    }
    rc = img_scale(&original, sw, sh, &scaled);
    if (rc != IMG_OK) {
        img_free(&scaled);
        snprintf(scale_error, sizeof(scale_error), "cannot scale image: %s",
                 img_error(rc));
        return 0;
    }
    scale_error[0] = '\0';
    scaled_zoom = zoom_percent;
    return &scaled;
}

static unsigned div255_u(unsigned v)
{
    return ((v + 128U) * 257U) >> 16;
}

static uint32_t blend_over(uint32_t bg, uint32_t fg, unsigned alpha)
{
    unsigned ia = 255U - alpha;
    unsigned r = div255_u(GUI_RED(fg) * alpha + GUI_RED(bg) * ia);
    unsigned g = div255_u(GUI_GREEN(fg) * alpha + GUI_GREEN(bg) * ia);
    unsigned b = div255_u(GUI_BLUE(fg) * alpha + GUI_BLUE(bg) * ia);

    return GUI_RGB(r, g, b);
}

static void blit_image(gui_window *win, const struct image *im,
                       int x, int y, int vw, int vh)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + im->w;
    int y1 = y + im->h;
    int stride = win->row_stride ? win->row_stride : win->w;
    int yy;

    if (x1 > vw)
        x1 = vw;
    if (y1 > vh)
        y1 = vh;
    if (x0 >= x1 || y0 >= y1)
        return;

    for (yy = y0; yy < y1; yy++) {
        int sy = yy - y;
        int sx = x0 - x;
        int count = x1 - x0;
        const uint32_t *src = im->px + (long)sy * im->w + sx;
        uint32_t *dst = win->px + (long)yy * stride + x0;

        if (!im->has_alpha || !im->alpha) {
            memcpy(dst, src, (unsigned long)count * sizeof(uint32_t));
        } else {
            const uint8_t *alpha = im->alpha + (long)sy * im->w + sx;
            int xx;

            for (xx = 0; xx < count; xx++) {
                unsigned a = alpha[xx];
                if (a == 255U)
                    dst[xx] = src[xx] & 0x00FFFFFFU;
                else if (a)
                    dst[xx] = blend_over(dst[xx], src[xx], a);
            }
        }
    }
}

/* -------------------------------------------------------------- drawing */

static void draw_centered(gui_window *win, int vw, int y, const char *text,
                          uint32_t color)
{
    int tw = gui_measure_text_aa(text, FONT_BODY, FONT_REGULAR,
                                 FONT_ROMAN, 0);
    int x = (vw - tw) / 2;

    if (x < 8)
        x = 8;
    draw_body_text(win, x, y, text, color);
}

static void draw_error_view(gui_window *win, int vw, int vh,
                            const char *title, const char *detail)
{
    int y = vh / 2 - 34;

    if (y < 12)
        y = 12;
    gui_push_clip_xy(win, 0, 0, vw, vh);
    draw_centered(win, vw, y, title, GUI_TEXT);
    draw_centered(win, vw, y + gui_ui_font_h() + 10, detail, GUI_ERROR);
    if (scan_count > 1)
        draw_centered(win, vw, y + 2 * (gui_ui_font_h() + 10),
                      "[ or ] chooses another image in this directory",
                      GUI_TEXT_DIM);
    else
        draw_centered(win, vw, y + 2 * (gui_ui_font_h() + 10),
                      "q or Esc quits", GUI_TEXT_DIM);
    gui_pop_clip(win);
}

static void draw_status(gui_window *win)
{
    char text[320];
    char mainpart[224];
    int y = win->h - status_h();

    if (y < 0)
        return;
    if (have_image) {
        int pos;

        snprintf(mainpart, sizeof(mainpart), "%d%%%s  %dx%d %s  %s",
                 zoom_percent, fit_mode ? " fit" : "", original.w, original.h,
                 img_format_name(cur_fmt), cur_name);
        pos = (int)strlen(mainpart);
        if (cur_frames > 1 && pos + 24 < (int)sizeof(mainpart)) {
            snprintf(mainpart + pos, sizeof(mainpart) - (unsigned long)pos,
                     "  frame 1/%d", cur_frames);
            pos = (int)strlen(mainpart);
        }
        if (scan_count > 1 && scan_index >= 0 &&
            pos + 20 < (int)sizeof(mainpart)) {
            snprintf(mainpart + pos, sizeof(mainpart) - (unsigned long)pos,
                     "  %d/%d", scan_index + 1, scan_count);
        }
    } else {
        snprintf(mainpart, sizeof(mainpart), "error  %s", cur_name);
    }

    snprintf(text, sizeof(text), "%s    %s", mainpart,
             notice[0] ? notice : "+/- zoom  0 fit  1 100%  drag/arrows pan");

    gui_rect(win, 0, y, win->w, status_h(), GUI_PANEL);
    gui_rect(win, 0, y, win->w, 1, GUI_BORDER);
    gui_push_clip_xy(win, 8, y, win->w - 16, status_h());
    draw_body_text(win, 8, y + (status_h() - gui_ui_font_h()) / 2, text,
                   GUI_TEXT_DIM);
    gui_pop_clip(win);
}

static void paint(gui_window *win)
{
    const struct image *im;
    int vw, vh;

    viewport_size(win, &vw, &vh);
    gui_rect(win, 0, 0, win->w, win->h, GUI_SURFACE);
    gui_rect(win, 0, 0, vw, vh, GUI_SUNKEN);

    if (view_needs_reset)
        reset_view(win);
    sync_fit_zoom(win);

    im = prepared_image();
    if (have_image && im) {
        int sw = im->w;
        int sh = im->h;
        int base_x = (vw - sw) / 2;
        int base_y = (vh - sh) / 2;
        int x = base_x + pan_x;
        int y = base_y + pan_y;

        clamp_pan(win);
        x = base_x + pan_x;
        y = base_y + pan_y;
        gui_push_clip_xy(win, 0, 0, vw, vh);
        blit_image(win, im, x, y, vw, vh);
        gui_frame(win, x, y, sw, sh, GUI_BORDER);
        gui_pop_clip(win);
    } else if (have_image) {
        draw_error_view(win, vw, vh, "Cannot scale this image", scale_error);
    } else {
        draw_error_view(win, vw, vh, "Cannot open image", load_error);
    }

    draw_status(win);
}

/* -------------------------------------------------------------- actions */

static void open_scan_entry(int index)
{
    char path[MAX_PATH];

    if (index < 0 || index >= scan_count)
        return;
    scan_index = index;
    join_path(scan_dir, scan_names[index], path, sizeof(path));
    load_image_file(path);
}

static void cycle_image(int direction)
{
    int next;

    if (scan_count <= 0) {
        snprintf(notice, sizeof(notice), "no image list for this directory");
        return;
    }
    if (scan_count == 1) {
        snprintf(notice, sizeof(notice), "no other images in this directory");
        return;
    }
    if (scan_index < 0)
        next = direction > 0 ? 0 : scan_count - 1;
    else
        next = (scan_index + direction + scan_count) % scan_count;
    open_scan_entry(next);
}

static int handle_key(gui_window *win, int key)
{
    int vw, vh;

    viewport_size(win, &vw, &vh);
    if (key == 27 || key == 'q' || key == 'Q')
        return 1;

    switch (key) {
    case '+':
    case '=':
        zoom_in(win, vw / 2, vh / 2);
        break;
    case '-':
    case '_':
        zoom_out(win, vw / 2, vh / 2);
        break;
    case '0':
        if (have_image)
            set_zoom_preserve(win, zoom_percent, 1);
        break;
    case '1':
        if (have_image)
            set_zoom_preserve(win, 100, 0);
        break;
    case KEY_LEFT:
        pan_by(win, PAN_STEP, 0);
        break;
    case KEY_RIGHT:
        pan_by(win, -PAN_STEP, 0);
        break;
    case KEY_UP:
        pan_by(win, 0, PAN_STEP);
        break;
    case KEY_DOWN:
        pan_by(win, 0, -PAN_STEP);
        break;
    case '[':
    case 'p':
    case 'P':
        cycle_image(-1);
        break;
    case ']':
    case 'n':
    case 'N':
        cycle_image(1);
        break;
    default:
        break;
    }
    return 0;
}

/* ------------------------------------------------------------------ main */

static int usage(void)
{
    puts("usage: gview [--cwd=<dir>] <image-file>");
    puts("keys: +/- zoom, 0 fit, 1 100%, arrows pan, [/] cycle, q quits");
    return 2;
}

int main(int argc, char **argv)
{
    const char *cwd = kestrel_startup_cwd();
    const char *target = 0;
    char resolved[MAX_PATH];
    char title[64];
    gui_window *win;
    struct k_event ev;
    int initial_error;
    int quit = 0;
    int dirty = 1;
    int i;

    for (i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--cwd=", 6) == 0) {
            cwd = argv[i] + 6;
        } else if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else if (!target) {
            target = argv[i];
        } else {
            return usage();
        }
    }
    if (!target)
        return usage();

    resolve_path(cwd, target, resolved, sizeof(resolved));
    if (!resolved[0])
        return usage();
    split_path(resolved, cur_dir, sizeof(cur_dir), cur_name, sizeof(cur_name));
    scan_images(cur_dir, cur_name);
    load_image_file(resolved);
    initial_error = !have_image;

    make_window_title(title, sizeof(title));
    win = gui_open(title, 70, 44, INIT_W, INIT_H, 0);
    if (!win) {
        if (load_error[0])
            printf("gview: %s\n", load_error);
        printf("gview: no window manager available\n");
        clear_images();
        return 1;
    }

    while (win->open && !quit) {
        int got = gui_next_event(win, &ev, 80);

        if (got < 0)
            break;
        if (got > 0) {
            int vw, vh;

            viewport_size(win, &vw, &vh);
            switch (ev.type) {
            case KEV_CLOSE:
                quit = 1;
                break;
            case KEV_KEY:
                quit = handle_key(win, (int)ev.key);
                break;
            case KEV_MOUSE_WHEEL: {
                int delta = (int)(int32_t)ev.key;
                if (ev.y >= 0 && ev.y < vh) {
                    if (delta > 0)
                        zoom_in(win, ev.x, ev.y);
                    else if (delta < 0)
                        zoom_out(win, ev.x, ev.y);
                }
                break;
            }
            case KEV_MOUSE_DOWN:
                if ((ev.buttons & (unsigned)K_MOUSE_LEFT) &&
                    ev.x >= 0 && ev.y >= 0 && ev.x < vw && ev.y < vh) {
                    dragging = 1;
                    drag_last_x = ev.x;
                    drag_last_y = ev.y;
                }
                break;
            case KEV_MOUSE_MOVE:
                if (dragging) {
                    if (ev.buttons & (unsigned)K_MOUSE_LEFT)
                        pan_by(win, ev.x - drag_last_x, ev.y - drag_last_y);
                    else
                        dragging = 0;
                    drag_last_x = ev.x;
                    drag_last_y = ev.y;
                }
                break;
            case KEV_MOUSE_UP:
                dragging = 0;
                break;
            case KEV_RESIZE:
                clamp_pan(win);
                break;
            default:
                break;
            }
            dirty = 1;
        }

        if (!dirty)
            continue;
        paint(win);
        if (gui_flush(win) != 0)
            break;
        dirty = 0;
    }

    gui_close(win);
    clear_images();
    return initial_error ? 1 : 0;
}
