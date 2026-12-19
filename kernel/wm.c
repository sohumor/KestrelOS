#include "kernel.h"
#include "string.h"
#include "console.h"
#include "fb.h"
#include "font.h"
#include "input.h"
#include "mouse.h"
#include "pmm.h"
#include "vmm.h"
#include "proc.h"
#include "timer.h"
#include "uproc.h"
#include "wm.h"
#include "wm_anim.h"
#include "wm_bindings.h"
#include "wm_caption.h"
#include "wm_formation.h"
#include "wm_metrics.h"
#include "wm_scratchpad.h"
#include "wm_tile.h"
#include "wm_workspace.h"

#include "pulse.h"
#include "hangar_fmt.h"

/* KestrelOS window manager / compositor.
 *
 * A window is a kernel object that owns one contiguous run of physical
 * frames holding 0x00RRGGBB pixels, width*height with no row padding. The
 * allocation is a high-water capacity so resizes never leave a hole in the
 * user mapping; only the current width*height prefix is logical image data.
 * The run is mapped into the creating process at USER_WIN_BASE + wid*USER_WIN_STRIDE
 * with PTE_U|PTE_W, so an application draws by writing memory and then
 * tells the compositor which window changed with SYS_WIN_FLUSH. Nothing is
 * copied on the syscall path; the only copy is the one the compositor makes
 * when it stacks the window onto the screen.
 *
 * Compositing is damage driven. Everything that can change a pixel --- a
 * flush, a move, a raise, a focus change, a create, a destroy, the pointer
 * moving --- calls damage() with the screen rectangle it invalidated. Once
 * per tick (100 Hz, from the housekeeper thread) wm_tick() takes the damage
 * list, repaints only those rectangles into fb_back(), and publishes them
 * with fb_flush_rect(). A quiet desktop costs nothing; a moving pointer
 * costs two 12x19 rectangles.
 *
 * Paint order inside a damage rectangle: desktop fill, K_WIN_DESKTOP
 * windows, ordinary windows bottom-to-top, then the pointer. Because every
 * rectangle is recomposited from the bottom up there is no save-under to
 * get wrong and the cursor cannot leave a trail.
 *
 * Console handover. wm_active() is false until the first window exists and
 * the compositor never writes a pixel before that, so the boot console owns
 * the framebuffer exactly as it does today. Keyboard input is only taken
 * away from the console while the compositor is active AND some window has
 * focus. When the last window goes away the compositor stands down and asks
 * wm_tick() to run console_init(), which repaints the text console.
 *
 * Locking. No IRQ handler enters the window manager. A recursive sleepable
 * mutex serializes its syscall and compositor entry points across CPUs,
 * including the paint pass; contenders sleep rather than spinning while a
 * frame is drawn. The small irq_save sections remain local atomicity guards.
 * `compositing` still defers frame release until the end of the paint pass.
 */

/* ------------------------------------------------------------ geometry */

#define WM_MAX_WINDOWS  USER_WIN_MAX          /* 16 */
#define WM_MAX_W        WM_WINDOW_MAX_W        /* 1440p, from wm.h */
#define WM_MAX_H        WM_WINDOW_MAX_H
#define WM_EVQ          32                    /* per-window events */

/* Historical fixed decoration measurements now live in wm_metrics.h as
 * normal-scale baselines; runtime access goes through the scale-aware
 * helpers so FREE hit-testing, painting, placement and tiling cannot drift
 * apart. */

/* Frames the compositor refuses to eat into, so a huge window request
 * fails instead of starving the kernel (pmm_alloc*() panics when dry). */
#define WM_PMM_RESERVE  512

/* Self-heal: repaint everything this often, so kernel output that reached
 * the shadow buffer behind the compositor's back cannot linger. */
#define WM_HEAL_TICKS   50                    /* ~1 s at 50 Hz */

#define WM_MAX_DAMAGE   8
#define WM_SHADOW_PX    8
#define WM_WS_SLIDE_PX  36

/* ---------------------------------------------------------------- theme */

#define C_CURSOR_EDGE   0x00000000
#define C_CURSOR_FILL   0x00FFFFFF

static const struct k_wm_theme wm_theme_default = {
    .desktop_bg      = 0x00090D16,
    .title_active    = 0x00172234,
    .title_inactive  = 0x00131B28,
    .border_active   = 0x004B6382,
    .border_inactive = 0x00232E3D,
    .accent          = 0x005BA8FF,
    .text_active     = 0x00EDF4FC,
    .text_inactive   = 0x008B9AAF,
    .btn_bg          = 0x0028394F,
    .close_bg        = 0x00E05A65,
    .close_fg        = 0x00FFFFFF,
    ._pad            = 0,
};

static struct k_wm_theme wm_theme = {
    .desktop_bg      = 0x00090D16,
    .title_active    = 0x00172234,
    .title_inactive  = 0x00131B28,
    .border_active   = 0x004B6382,
    .border_inactive = 0x00232E3D,
    .accent          = 0x005BA8FF,
    .text_active     = 0x00EDF4FC,
    .text_inactive   = 0x008B9AAF,
    .btn_bg          = 0x0028394F,
    .close_bg        = 0x00E05A65,
    .close_fg        = 0x00FFFFFF,
    ._pad            = 0,
};

/* 12x19 arrow. 'X' is the black outline, '.' the white body, ' ' passes
 * the background through, which is what makes it readable over anything. */
#define WM_CUR_W 12
#define WM_CUR_H 19

static const char *const wm_cursor[WM_CUR_H] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X.....XXXXX ",
    "X..X..X     ",
    "X.X X..X    ",
    "XX   X..X   ",
    "     X..X   ",
    "      X..X  ",
    "      X..X  ",
    "       XX   ",
};

/* ----------------------------------------------------------- structures */

struct rect {
    int x, y, w, h;
};

struct window {
    bool      used;          /* slot allocated */
    bool      dying;         /* dead to clients/input; frames not released yet */
    bool      closing;       /* dying fade-out ghost still present in zord */
    bool      frames_detached;/* user PTEs are down; PMM frames are compositor-owned */
    uint32_t  wid;           /* == slot index, the compositor's id */
    uint32_t  uwid;          /* id the owner uses; fixes the user VA */
    int       pid;           /* owning process */
    uint32_t  uid;           /* desktop controls stay within this uid */
    uint64_t *pml4;          /* owner address space, for the unmap */

    int       x, y;          /* client-area origin on screen */
    int       w, h;          /* client-area size */
    int       orig_x, orig_y;/* pre-maximize client origin */
    int       orig_w, orig_h;/* pre-maximize client size */
    uint32_t  flags;         /* K_WIN_* */
    bool      minimized;     /* linked but omitted from hit-test/paint */
    bool      maximized;     /* toggled by title [+] or K_WIN_CTL_MAXIMIZE */
    bool      pinned;        /* visible on every workspace */
    bool      floating;      /* exempt from tiling formations */
    bool      fullscreen;    /* covers the whole framebuffer */
    bool      scratchpad;    /* belongs to the hidden scratchpad set */
    bool      scratchpad_shown; /* currently shown floating from scratchpad */
    bool      scratch_fade;  /* hidden scratchpad close-fade still painting */
    int32_t   scratch_seq;   /* signed MRU/cycling key; zero when inactive */
    int32_t   tile_seq;      /* stable tiling order key; lower sorts first */
    bool      anim_active;   /* cur_x/cur_y are easing toward x/y */
    int       cur_x, cur_y;  /* animated client-area origin */
    int       anim_x0, anim_y0;
    uint64_t  anim_start;    /* timer tick at animation start */
    uint64_t  anim_dur;      /* animation length in timer ticks */
    struct wm_fx_state fx;   /* whole-window opacity/geometry effect */
    bool      fx_focus_on_done; /* deferred activation for animated restore */
    uint8_t   workspace;     /* 0 .. K_WM_MAX_WORKSPACES - 1 */
    char      title[64];

    uint64_t  phys;          /* first frame of the pixel run */
    int       npages;        /* allocated and mapped high-water capacity */
    uint32_t *pix;           /* kernel view of the pixels (direct map) */
    uint64_t  uva;           /* user view */

    struct k_event evq[WM_EVQ];
    unsigned  ev_head, ev_tail;
};

static struct window wins[WM_MAX_WINDOWS];

/* Slot lifetimes can end before their sleepers return. Keep wait state
 * outside the window record so zeroing or reusing it cannot unlink them. */
static struct {
    struct task_event_channel channel;
    uint64_t generation;
} window_events[WM_MAX_WINDOWS];
static spinlock_t window_event_lock = SPINLOCK_INIT;

/* Stacking order, bottom first, holding slot indices. K_WIN_DESKTOP
 * windows are kept as a block at the bottom and never leave it. */
static uint8_t zord[WM_MAX_WINDOWS];
static int     nz;
static struct wm_scratchpad_clock scratch_clock;

static bool     active;              /* compositor owns the framebuffer */
static bool     restore_console;     /* wm_tick must repaint the console */
static bool     full_repaint;
static volatile bool compositing;    /* a paint pass is in flight */

static int      focus = -1;          /* slot index, or -1 */
static int      current_ws = 0;      /* active workspace 0..3 */
static int      prev_ws = 0;         /* workspace before the last switch */
static int      dragging = -1;       /* slot being dragged by the title bar */
static int      drag_dx, drag_dy;    /* pointer offset inside the window */
static int      press_grab = -1;     /* slot that owns the button press */
static int      resizing = -1;       /* slot being interactively resized */
static int      resize_mode;         /* HIT_RESIZE_* while resizing */
static int      resize_w, resize_h;  /* live resize preview dimensions */
static int      resize_start_w, resize_start_h;
static int      resize_start_x, resize_start_y;
static uint8_t  ws_formation[K_WM_MAX_WORKSPACES];
static uint32_t ws_cascade_seq[K_WM_MAX_WORKSPACES];
static int32_t  tile_front, tile_back; /* stable tiling order keys */
static struct k_wm_config wm_cfg = {
    K_WM_FORM_FREE, 10, 10, 2, 8, K_WM_TITLE_FULL, 60, 1, 0,
    34, 60, 110, 0, 0, K_WM_FONT_SCALE_NORMAL, 0, 0
};

static int      ptr_x, ptr_y;        /* where the cursor is drawn */
static uint32_t tickno;

static struct rect dmg[WM_MAX_DAMAGE];
static int         ndmg;

/* Whole-manager task-context mutex. Recursive entry is useful because the
 * public paths call helpers such as damage(), focus, and destroy in layers. */
static volatile int wm_held;
static struct task *wm_owner;
static int wm_depth;

static void wm_lock(void)
{
    if (__atomic_load_n(&wm_owner, __ATOMIC_ACQUIRE) == current) {
        wm_depth++;
        return;
    }
    while (__atomic_exchange_n(&wm_held, 1, __ATOMIC_ACQUIRE)) {
        if (sched_active)
            task_sleep_ticks(1);
        else
            __asm__ volatile("pause");
    }
    __atomic_store_n(&wm_owner, current, __ATOMIC_RELEASE);
    wm_depth = 1;
}

static void wm_unlock(void)
{
    if (--wm_depth == 0) {
        __atomic_store_n(&wm_owner, NULL, __ATOMIC_RELEASE);
        __atomic_store_n(&wm_held, 0, __ATOMIC_RELEASE);
    }
}

/* ------------------------------------------------------- rectangle math */

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

static bool rect_isect(const struct rect *a, const struct rect *b,
                       struct rect *out)
{
    int x0 = imax(a->x, b->x);
    int y0 = imax(a->y, b->y);
    int x1 = imin(a->x + a->w, b->x + b->w);
    int y1 = imin(a->y + a->h, b->y + b->h);

    if (x1 <= x0 || y1 <= y0)
        return false;
    out->x = x0;
    out->y = y0;
    out->w = x1 - x0;
    out->h = y1 - y0;
    return true;
}

static void rect_union(const struct rect *a, const struct rect *b,
                       struct rect *out)
{
    int x0 = imin(a->x, b->x);
    int y0 = imin(a->y, b->y);
    int x1 = imax(a->x + a->w, b->x + b->w);
    int y1 = imax(a->y + a->h, b->y + b->h);

    out->x = x0;
    out->y = y0;
    out->w = x1 - x0;
    out->h = y1 - y0;
}

static uint64_t rect_area(const struct rect *r)
{
    if (r->w <= 0 || r->h <= 0)
        return 0;
    return (uint64_t)r->w * (uint64_t)r->h;
}

static bool rect_contains(const struct rect *r, int x, int y)
{
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

static void screen_rect(struct rect *r)
{
    r->x = 0;
    r->y = 0;
    r->w = (int)fb_width();
    r->h = (int)fb_height();
}

/* --------------------------------------------------------------- damage */

/* Add one invalidated screen rectangle. Rectangles are merged whenever the
 * union is no more expensive to paint than the two pieces, which keeps the
 * common cases (a pointer step, a window flush) at one or two entries. */
static void damage(int x, int y, int w, int h)
{
    struct rect r, scr, clipped, u;
    uint64_t f;

    if (!active || w <= 0 || h <= 0)
        return;

    r.x = x; r.y = y; r.w = w; r.h = h;
    screen_rect(&scr);
    if (!rect_isect(&r, &scr, &clipped))
        return;

    f = irq_save();

    for (int i = 0; i < ndmg; i++) {
        rect_union(&dmg[i], &clipped, &u);
        if (rect_area(&u) <= rect_area(&dmg[i]) + rect_area(&clipped)) {
            dmg[i] = u;
            irq_restore(f);
            return;
        }
    }

    if (ndmg < WM_MAX_DAMAGE) {
        dmg[ndmg++] = clipped;
        irq_restore(f);
        return;
    }

    /* Full: fold into whichever neighbour grows least. */
    int best = 0;
    uint64_t best_cost = (uint64_t)-1;
    for (int i = 0; i < ndmg; i++) {
        rect_union(&dmg[i], &clipped, &u);
        uint64_t cost = rect_area(&u) - rect_area(&dmg[i]);
        if (cost < best_cost) {
            best_cost = cost;
            best = i;
        }
    }
    rect_union(&dmg[best], &clipped, &u);
    dmg[best] = u;
    irq_restore(f);
}

static void damage_all(void)
{
    uint64_t f = irq_save();
    full_repaint = true;
    irq_restore(f);
}

/* ------------------------------------------------ window geometry rules */

static inline int win_index(const struct window *win)
{
    return (int)(win - wins);
}

static inline bool win_decorated(const struct window *win)
{
    return !(win->flags & (K_WIN_NODECOR | K_WIN_DESKTOP));
}

static inline bool win_scratchpad_hidden(const struct window *win)
{
    return wm_scratchpad_hidden(win->scratchpad, win->scratchpad_shown);
}

/* Captionless shell surfaces are normally workspace-global. A scratchpad
 * window is the exception even if it is NODECOR: while shown it belongs to
 * exactly one workspace (unless explicitly pinned), and while hidden it is
 * not on any workspace at all. */
static inline bool win_workspace_visible(const struct window *win)
{
    return (win->flags & (K_WIN_DESKTOP | K_WIN_NODECOR)) ||
           win->pinned || (int)win->workspace == current_ws;
}

static inline bool win_visible(const struct window *win)
{
    return win->used && !win->dying && !win->minimized &&
           !win_scratchpad_hidden(win) && win_workspace_visible(win);
}

/* A closing window is dead to input, listings and focus, but remains in the
 * stacking order for a few ticks so the compositor can fade its final pixels
 * out at the correct z position. */
static inline bool win_close_ghost(const struct window *win)
{
    return win->used && win->dying && win->closing &&
           !win_scratchpad_hidden(win) && win_workspace_visible(win);
}

/* Minimized windows are logically hidden (and therefore impossible to hit
 * or focus), but the compositor may still paint their collapsing/expanding
 * frame for a few ticks. This is deliberately simpler than close ghosts:
 * the window and its user mapping stay alive, so no ownership transfer is
 * needed. */
static inline bool win_min_fx_active(const struct window *win)
{
    return win->fx.kind == WM_FX_MINIMIZE || win->fx.kind == WM_FX_RESTORE;
}

static inline bool win_min_fx_visible(const struct window *win)
{
    return win->used && !win->dying && win->minimized &&
           win_min_fx_active(win) && win_workspace_visible(win);
}

/* A scratchpad window hidden with animation stays in the compositor's
 * paint set until its fade finishes, but only while its workspace is the
 * active one. It remains invisible to hit-testing, focus and listings
 * because win_visible() still reports it hidden. */
static inline bool win_scratch_fade_visible(const struct window *win)
{
    return win->used && !win->dying &&
           wm_scratchpad_fade_ghost(win->scratchpad,
                                    win->scratchpad_shown,
                                    win->scratch_fade) &&
           win->fx.kind == WM_FX_CLOSE && win_workspace_visible(win);
}

static inline int win_title_h(const struct window *win)
{
    if (!win_decorated(win) || win->fullscreen)
        return 0;
    return wm_title_height(wm_cfg.titlebar_mode, wm_cfg.font_scale);
}

static inline int wm_button_size(void)
{
    return wm_decor_button_size(wm_cfg.font_scale);
}

static inline int wm_button_gap(void)
{
    return wm_decor_button_gap(wm_cfg.font_scale);
}

static inline int wm_button_pad(void)
{
    return wm_decor_button_pad(wm_cfg.font_scale);
}

static inline int wm_title_pad(void)
{
    return wm_decor_title_pad(wm_cfg.font_scale);
}

static inline int win_border_w(const struct window *win)
{
    if (!win_decorated(win) || win->fullscreen)
        return 0;
    return (int)wm_cfg.border_width;
}

static inline int win_draw_x(const struct window *win)
{
    if (win_min_fx_active(win))
        return win->fx.cur_x;
    return win->anim_active ? win->cur_x : win->x;
}

static inline int win_draw_y(const struct window *win)
{
    if (win_min_fx_active(win))
        return win->fx.cur_y;
    return win->anim_active ? win->cur_y : win->y;
}

/* Minimize/restore compression changes only the visible frame height. The
 * logical client size and pixel allocation never change, so application
 * rendering and resize semantics are completely unaffected. */
static inline int win_draw_h(const struct window *win)
{
    int h;

    if (!win_min_fx_active(win))
        return win->h;
    /* A client-initiated resize may legitimately race the visual effect in
     * syscall order. Never let the cosmetic height overread the smaller
     * pixel allocation; the effect endpoint itself remains logical geometry. */
    h = win->fx.cur_h;
    if (h < 0)
        return 0;
    return imin(h, win->h);
}

/* Outer rectangle including decorations. */
static void win_frame(const struct window *win, struct rect *out)
{
    if (!win_decorated(win)) {
        out->x = win_draw_x(win);
        out->y = win_draw_y(win);
        out->w = win->w;
        out->h = win_draw_h(win);
        return;
    }
    int bw = win_border_w(win);
    int th = win_title_h(win);
    int dx = win_draw_x(win);
    int dy = win_draw_y(win);

    out->x = dx - bw;
    out->y = dy - bw - th;
    out->w = win->w + 2 * bw;
    out->h = win_draw_h(win) + 2 * bw + th;
}

/* Outer bounding rectangle including decorations and drop shadow, for damage(). */
static void win_bounds(const struct window *win, struct rect *out)
{
    win_frame(win, out);
    if (win_decorated(win)) {
        out->w += WM_SHADOW_PX;
        out->h += WM_SHADOW_PX;
    }
}

/* Title bar and caption buttons in screen coordinates. Button widths are
 * zero when the window is too narrow to hold usable controls. */
static void win_title_rects(const struct window *win, struct rect *bar,
                            struct rect *maximize, struct rect *minimize,
                            struct rect *close)
{
    int th = win_title_h(win);
    int bsz = wm_button_size();
    int gap = wm_button_gap();
    int pad = wm_button_pad();

    bar->x = win_draw_x(win);
    bar->y = win_draw_y(win) - th;
    bar->w = win->w;
    bar->h = th;

    close->x = bar->x + bar->w - bsz - pad;
    close->y = bar->y + (th - bsz) / 2;
    close->w = bsz;
    close->h = bsz;

    minimize->x = close->x - gap - bsz;
    minimize->y = close->y;
    minimize->w = bsz;
    minimize->h = bsz;

    maximize->x = minimize->x - gap - bsz;
    maximize->y = close->y;
    maximize->w = bsz;
    maximize->h = bsz;

    if (th <= 0) {
        maximize->w = maximize->h = 0;
        minimize->w = minimize->h = 0;
        close->w = close->h = 0;
        return;
    }
    if (bar->w < 3 * bsz + 2 * gap + 2 * pad) {
        maximize->w = 0;
        maximize->h = 0;
    }
    if (bar->w < 2 * bsz + gap + 2 * pad) {
        minimize->w = 0;
        minimize->h = 0;
    }
    if (bar->w < bsz + 2 * pad) {
        close->w = 0;
        close->h = 0;
    }
}

/* Hangar caption button, left of maximize. Hidden on narrow windows so
 * the title keeps some room. */
static void win_park_rect(const struct window *win, const struct rect *maximize,
                          struct rect *park)
{
    int bsz = wm_button_size();
    int gap = wm_button_gap();
    int pad = wm_button_pad();

    park->x = maximize->x - gap - bsz;
    park->y = maximize->y;
    park->w = bsz;
    park->h = bsz;
    if (!maximize->w || (win->flags & K_WIN_DESKTOP) ||
        win->w < 4 * bsz + 3 * gap + 2 * pad + 96) {
        park->w = 0;
        park->h = 0;
    }
}

/* Keep the frame on screen. A window larger than the screen is allowed to
 * hang off the far edge but never off the near one, so its top-left corner
 * (and therefore its title bar) is always reachable. */
static void win_clamp(struct window *win)
{
    struct rect f;
    bool was_animating;
    uint8_t fx_kind;
    int sw = (int)fb_width(), sh = (int)fb_height();

    /* Clamping is a logical-position operation. Minimize/restore compression
     * is visual-only, so hide it for the duration of this measurement just
     * like a translation-in-progress. */
    was_animating = win->anim_active;
    fx_kind = win->fx.kind;
    win->anim_active = false;
    if (win_min_fx_active(win))
        win->fx.kind = WM_FX_NONE;
    int lo, hi, dx = 0, dy = 0;

    if (win->flags & K_WIN_DESKTOP) {
        win->x = 0;
        win->y = 0;
        win->anim_active = was_animating;
        win->fx.kind = fx_kind;
        return;
    }

    win_frame(win, &f);

    lo = imin(0, sw - f.w);
    hi = imax(0, sw - f.w);
    if (f.x < lo)
        dx = lo - f.x;
    else if (f.x > hi)
        dx = hi - f.x;

    lo = imin(0, sh - f.h);
    hi = imax(0, sh - f.h);
    if (f.y < lo)
        dy = lo - f.y;
    else if (f.y > hi)
        dy = hi - f.y;

    win->x += dx;
    win->y += dy;
    win->anim_active = was_animating;
    win->fx.kind = fx_kind;
}

/* ------------------------------------------------------ stacking order */

/* Callers hold interrupts off. */
static void z_remove(int idx)
{
    int j = 0;
    for (int i = 0; i < nz; i++)
        if (zord[i] != (uint8_t)idx)
            zord[j++] = zord[i];
    nz = j;
}

static int z_desktop_count(void)
{
    int n = 0;
    for (int i = 0; i < nz; i++)
        if (wins[zord[i]].flags & K_WIN_DESKTOP)
            n++;
    return n;
}

/* Insert at the top of the window's own group: desktop windows above the
 * other desktop windows but below everything else, the rest at the front. */
static void z_insert(int idx)
{
    int at = (wins[idx].flags & K_WIN_DESKTOP) ? z_desktop_count() : nz;

    if (!(wins[idx].flags & (K_WIN_DESKTOP | K_WIN_OVERLAY)))
        while (at > 0 && (wins[zord[at - 1]].flags & K_WIN_OVERLAY))
            at--;

    for (int i = nz; i > at; i--)
        zord[i] = zord[i - 1];
    zord[at] = (uint8_t)idx;
    nz++;
}

/* Returns true when the order actually changed. */
static bool z_raise(int idx)
{
    uint64_t f = irq_save();
    bool changed = false;

    if (!(wins[idx].flags & K_WIN_DESKTOP) && nz > 0 &&
        zord[nz - 1] != (uint8_t)idx) {
        z_remove(idx);
        z_insert(idx);
        changed = true;
    }
    irq_restore(f);
    return changed;
}

/* Topmost visible focusable window on the active workspace, or -1. */
static int z_top_focusable(void)
{
    for (int i = nz - 1; i >= 0; i--) {
        const struct window *win = &wins[zord[i]];
        if (!(win->flags & (K_WIN_DESKTOP | K_WIN_OVERLAY)) && win_visible(win))
            return zord[i];
    }
    return -1;
}

/* ---------------------------------------------------------- event queue */

/* Called with wm_lock held, after publishing the queue or lifetime change. */
static void evq_notify(int idx)
{
    uint64_t f = spin_lock_irqsave(&window_event_lock);
    task_event_notify(&window_events[idx].channel, 1);
    spin_unlock_irqrestore(&window_event_lock, f);
}

static void evq_push(struct window *win, uint32_t type, int x, int y,
                     uint32_t key, uint32_t buttons)
{
    uint64_t f = irq_save();

    /* Collapse a run of moves so a fast pointer cannot flush older,
     * more interesting events out of a slow client's queue. */
    if (type == KEV_MOUSE_MOVE && win->ev_head != win->ev_tail) {
        unsigned last = (win->ev_head + WM_EVQ - 1) % WM_EVQ;
        if (win->evq[last].type == KEV_MOUSE_MOVE) {
            win->evq[last].x = x;
            win->evq[last].y = y;
            win->evq[last].buttons = buttons;
            irq_restore(f);
            return;
        }
    }

    /* Accumulate a run of wheel steps at the same position. Wheel input is
     * the same class of high-frequency delta stream as pointer motion: a
     * client that is behind should see fewer, larger steps rather than a
     * backlog of single notches (which repaint-loops would otherwise answer
     * with one full repaint each, lagging further every tick). Direction
     * reversal cancels out arithmetically; any interleaved event or a change
     * in position breaks the run, so ordering semantics are preserved. */
    if (type == KEV_MOUSE_WHEEL && win->ev_head != win->ev_tail) {
        unsigned last = (win->ev_head + WM_EVQ - 1) % WM_EVQ;
        if (win->evq[last].type == KEV_MOUSE_WHEEL &&
            win->evq[last].x == x && win->evq[last].y == y) {
            win->evq[last].key += key;
            win->evq[last].buttons = buttons;
            irq_restore(f);
            return;
        }
    }

    unsigned next = (win->ev_head + 1) % WM_EVQ;
    if (next == win->ev_tail)
        win->ev_tail = (win->ev_tail + 1) % WM_EVQ;   /* drop the oldest */

    win->evq[win->ev_head].type = type;
    win->evq[win->ev_head].x = x;
    win->evq[win->ev_head].y = y;
    win->evq[win->ev_head].key = key;
    win->evq[win->ev_head].buttons = buttons;
    win->ev_head = next;

    irq_restore(f);
    evq_notify(win->wid);
}

static bool evq_pop(struct window *win, struct k_event *out)
{
    uint64_t f = irq_save();
    bool got = false;

    if (win->ev_head != win->ev_tail) {
        *out = win->evq[win->ev_tail];
        win->ev_tail = (win->ev_tail + 1) % WM_EVQ;
        got = true;
    }
    irq_restore(f);
    return got;
}

/* --------------------------------------------------------------- focus */

static void set_focus(int idx)
{
    struct rect f;
    int old;

    if (idx >= 0 &&
        ((wins[idx].flags & (K_WIN_DESKTOP | K_WIN_OVERLAY)) || !win_visible(&wins[idx])))
        return;                       /* the desktop layer never takes focus */
    if (focus == idx)
        return;

    old = focus;
    __atomic_store_n(&focus, idx, __ATOMIC_RELEASE);

    if (old >= 0 && wins[old].used && !wins[old].dying) {
        evq_push(&wins[old], KEV_FOCUS, 0, 0, 0, 0);
        win_bounds(&wins[old], &f);
        damage(f.x, f.y, f.w, f.h);
    }
    if (idx >= 0) {
        evq_push(&wins[idx], KEV_FOCUS, 0, 0, 1, 0);
        win_bounds(&wins[idx], &f);
        damage(f.x, f.y, f.w, f.h);
    }
    pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_FOCUS,
                  idx >= 0 ? (uint32_t)idx : (uint32_t)-1,
                  idx >= 0 ? (uint32_t)wins[idx].pid : 0,
                  idx >= 0 ? wins[idx].title : "");
}

/* ------------------------------------------------- clipped drawing ops */

/* Every painter below takes the damage rectangle currently being composed
 * and writes nothing outside it: the shadow buffer must stay identical to
 * the device everywhere that is not about to be flushed. */

static uint32_t blend_px(uint32_t bg, uint32_t fg, unsigned alpha)
{
    unsigned br = (bg >> 16) & 0xFFU, bgc = (bg >> 8) & 0xFFU;
    unsigned bb = bg & 0xFFU;
    unsigned fr = (fg >> 16) & 0xFFU, fg2 = (fg >> 8) & 0xFFU;
    unsigned fb = fg & 0xFFU;
    unsigned inv = 255U - alpha;

    return (((br * inv + fr * alpha) / 255U) << 16) |
           (((bgc * inv + fg2 * alpha) / 255U) << 8) |
           ((bb * inv + fb * alpha) / 255U);
}

static unsigned alpha_mul(unsigned alpha, unsigned global_alpha)
{
    return (alpha * global_alpha) / 255U;
}

/* Fill with whole-window opacity. The opaque case keeps the rectangular fast
 * path; translucent fills blend over whatever the bottom-up paint pass has
 * already composed underneath this window. */
static void fill_clip_alpha(const struct rect *clip, int x, int y, int w, int h,
                            uint32_t rgb, unsigned global_alpha)
{
    uint32_t *back;
    struct rect r, o;
    int stride;

    if (!global_alpha)
        return;
    r.x = x; r.y = y; r.w = w; r.h = h;
    if (!rect_isect(&r, clip, &o))
        return;
    if (global_alpha == 255) {
        fb_fill_rect(o.x, o.y, o.w, o.h, rgb);
        return;
    }

    back = fb_back();
    if (!back)
        return;
    stride = (int)fb_width();
    for (int row = 0; row < o.h; row++) {
        int py = o.y + row;
        uint32_t *dst = back + (uint64_t)py * (uint64_t)stride;
        for (int col = 0; col < o.w; col++) {
            int px = o.x + col;
            dst[px] = blend_px(dst[px], rgb, global_alpha);
        }
    }
}

static void fill_clip(const struct rect *clip, int x, int y, int w, int h,
                      uint32_t rgb)
{
    fill_clip_alpha(clip, x, y, w, h, rgb, 255);
}

static int rounded_radius(const struct window *win)
{
    int r = (int)wm_cfg.corner_radius;
    struct rect frame;

    if (r <= 0 || win->fullscreen || !win_decorated(win))
        return 0;
    win_frame(win, &frame);
    if (r > 12)
        r = 12;
    if (r * 2 > frame.w)
        r = frame.w / 2;
    if (r * 2 > frame.h)
        r = frame.h / 2;
    return r;
}

static unsigned frame_corner_alpha(const struct rect *frame, int r,
                                   int x, int y)
{
    int cx = 0, cy = 0, dx, dy, d2, r2;

    if (r <= 0)
        return 255;
    if (x < frame->x + r) {
        cx = frame->x + r;
        dx = cx - x;
    } else if (x >= frame->x + frame->w - r) {
        cx = frame->x + frame->w - r - 1;
        dx = x - cx;
    } else {
        return 255;
    }
    if (y < frame->y + r) {
        cy = frame->y + r;
        dy = cy - y;
    } else if (y >= frame->y + frame->h - r) {
        cy = frame->y + frame->h - r - 1;
        dy = y - cy;
    } else {
        return 255;
    }
    d2 = dx * dx + dy * dy;
    r2 = r * r;
    if (d2 > r2)
        return 0;
    if (r > 1 && d2 > (r - 1) * (r - 1))
        return 128;
    return 255;
}

static void fill_round_clip(const struct rect *clip, const struct rect *frame,
                            int radius, int x, int y, int w, int h,
                            uint32_t rgb, unsigned global_alpha)
{
    uint32_t *back = fb_back();
    struct rect r, o;
    int stride;

    if (!global_alpha)
        return;
    if (!back || radius <= 0) {
        fill_clip_alpha(clip, x, y, w, h, rgb, global_alpha);
        return;
    }
    r.x = x; r.y = y; r.w = w; r.h = h;
    if (!rect_isect(&r, clip, &o))
        return;
    stride = (int)fb_width();
    for (int row = 0; row < o.h; row++) {
        int py = o.y + row;
        uint32_t *dst = back + (uint64_t)py * (uint64_t)stride;
        for (int col = 0; col < o.w; col++) {
            int px = o.x + col;
            unsigned alpha = alpha_mul(
                frame_corner_alpha(frame, radius, px, py), global_alpha);
            if (alpha == 255)
                dst[px] = rgb;
            else if (alpha)
                dst[px] = blend_px(dst[px], rgb, alpha);
        }
    }
}

static void blit_clip(const struct rect *clip, int x, int y, int w, int h,
                      const uint32_t *src, int stride)
{
    struct rect r, o;

    if (!src || stride <= 0)
        return;
    r.x = x; r.y = y; r.w = w; r.h = h;
    if (!rect_isect(&r, clip, &o))
        return;
    fb_blit(o.x, o.y, o.w, o.h,
            src + (uint64_t)(o.y - y) * (uint64_t)stride + (o.x - x), stride);
}

/* Generated non-normal caption faces.  They live in bss rather than
 * kernel.bin and are re-sampled lazily from the one canonical 8x16 bitmap
 * the first time a scale tier needs them, so the normal boot path carries
 * neither the table-embedding cost nor a generation pause. */
static uint8_t caption_cov6x12[WM_CAPTION_GLYPHS * 6 * 12 / 2];
static uint8_t caption_cov12x24[WM_CAPTION_GLYPHS * 12 * 24 / 2];
static uint8_t caption_cov16x32[WM_CAPTION_GLYPHS * 16 * 32 / 2];
static bool caption_ready_small, caption_ready_large, caption_ready_huge;

struct caption_face {
    const uint8_t *cov;
    int w, h;
    bool bitmap_anchor;
};

static void caption_face_get(struct caption_face *out)
{
    struct wm_caption_face_spec spec;
    uint8_t *data = 0;
    bool *ready = 0;
    uint32_t scale = wm_ui_scale_normalize(wm_cfg.font_scale);

    out->bitmap_anchor = false;
    switch (scale) {
    case K_WM_FONT_SCALE_SMALL:
        spec = (struct wm_caption_face_spec)WM_CAPTION_FACE_6X12;
        data = caption_cov6x12;
        ready = &caption_ready_small;
        break;
    case K_WM_FONT_SCALE_LARGE:
        spec = (struct wm_caption_face_spec)WM_CAPTION_FACE_12X24;
        data = caption_cov12x24;
        ready = &caption_ready_large;
        break;
    case K_WM_FONT_SCALE_HUGE:
        spec = (struct wm_caption_face_spec)WM_CAPTION_FACE_16X32;
        data = caption_cov16x32;
        ready = &caption_ready_huge;
        break;
    default:
        out->cov = font8x16_cov;
        out->w = FONT_W;
        out->h = FONT_H;
        out->bitmap_anchor = true;
        return;
    }

    if (!*ready) {
        wm_caption_build_face(font8x16, font8x16_fallback, &spec, data);
        *ready = true;
    }
    out->cov = data;
    out->w = spec.w;
    out->h = spec.h;
}

/* Coverage 0..255 of one pixel in the selected caption face.  The normal
 * 8x16 face keeps its historical bitmap anchoring exactly; scaled faces are
 * pure coverage, like the corresponding libgui faces. */
static unsigned caption_cov_at(const struct caption_face *face,
                               unsigned char c, int x, int y)
{
    unsigned gi = c < FONT_FIRST || c > FONT_LAST ? 95u
                                                 : (unsigned)(c - FONT_FIRST);
    unsigned b, n;

    if (x < 0 || y < 0 || x >= face->w || y >= face->h)
        return 0;
    if (face->bitmap_anchor) {
        const uint8_t *bits = gi == 95u ? font8x16_fallback : font8x16[gi];
        if (bits[y] & (0x80u >> x))
            return 255u;
    }

    b = face->cov[gi * (unsigned)(face->w * face->h / 2) +
                  (unsigned)(y * face->w + x) / 2u];
    n = (x & 1) ? (b >> 4) : (b & 0x0Fu);
    return n * 17u;
}

/* Antialiased caption glyph.  Unlike the console renderer this does not
 * repaint the cell background: the title bar has already been painted (and
 * softly graduated), so blending into the existing pixels keeps both the
 * gradient and the coverage edges intact. */
static void glyph_clip_aa(const struct rect *clip,
                          const struct caption_face *face,
                          int x, int y, char c,
                          uint32_t fg, unsigned global_alpha)
{
    uint32_t *back = fb_back();
    struct rect g, o;
    int stride;

    if (!back || !global_alpha)
        return;
    g.x = x; g.y = y; g.w = face->w; g.h = face->h;
    if (!rect_isect(&g, clip, &o))
        return;

    stride = (int)fb_width();
    for (int r = 0; r < o.h; r++) {
        int py = o.y + r;
        uint32_t *row = back + (uint64_t)py * (uint64_t)stride;
        for (int cx = 0; cx < o.w; cx++) {
            int px = o.x + cx;
            unsigned alpha = alpha_mul(
                caption_cov_at(face, (unsigned char)c, px - x, py - y),
                global_alpha);

            if (alpha >= 255)
                row[px] = fg;
            else if (alpha)
                row[px] = blend_px(row[px], fg, alpha);
        }
    }
}

static void text_clip_aa(const struct rect *clip, int x, int y, const char *s,
                         uint32_t fg, unsigned global_alpha)
{
    struct caption_face face;

    if (!s)
        return;
    caption_face_get(&face);
    for (; *s; s++, x += face.w) {
        if (x >= clip->x + clip->w)
            break;
        glyph_clip_aa(clip, &face, x, y, *s, fg, global_alpha);
    }
}

/* A compact rounded caption button. The compositor has no alpha channel, so
 * the corners are shaped with short horizontal spans over the title colour. */
static void caption_button(const struct rect *clip, const struct rect *r,
                           uint32_t bg, unsigned global_alpha)
{
    int base = WM_METRICS_BUTTON_SZ;
    int c3 = wm_prop_dim(3, r->w, base);
    int c1 = wm_prop_dim(1, r->w, base);
    int c2 = wm_prop_dim(2, r->w, base);
    int c4 = wm_prop_dim(4, r->w, base);

    fill_clip_alpha(clip, r->x + c3, r->y, r->w - 2 * c3, r->h, bg,
                    global_alpha);
    fill_clip_alpha(clip, r->x + c1, r->y + c2, r->w - 2 * c1,
                    r->h - 2 * c2, bg, global_alpha);
    fill_clip_alpha(clip, r->x, r->y + c4, r->w, r->h - 2 * c4, bg,
                    global_alpha);
}

/* Scale one icon sub-rectangle whose coordinates were designed inside the
 * historical 18x18 caption button.  At normal size every coordinate reduces
 * exactly to the old constant geometry. */
static void icon_part(const struct rect *clip, const struct rect *r,
                      int xoff, int yoff, int w, int h,
                      uint32_t fg, unsigned global_alpha)
{
    int base = WM_METRICS_BUTTON_SZ;
    int x = r->x + wm_prop_dim(xoff, r->w, base);
    int y = r->y + wm_prop_dim(yoff, r->h, base);
    int ww = wm_prop_dim_min1(w, r->w, base);
    int hh = wm_prop_dim_min1(h, r->h, base);

    fill_clip_alpha(clip, x, y, ww, hh, fg, global_alpha);
}

/* ---------------------------------------------------------- compositing */

static void paint_shadow(const struct window *win, const struct rect *clip,
                         unsigned global_alpha)
{
    uint32_t *back = fb_back();
    struct rect frame, bot, right, o;
    int stride;

    if (!back || !global_alpha)
        return;
    win_frame(win, &frame);
    stride = (int)fb_width();

    bot.x = frame.x;
    bot.y = frame.y + frame.h;
    bot.w = frame.w + WM_SHADOW_PX;
    bot.h = WM_SHADOW_PX;
    if (rect_isect(&bot, clip, &o)) {
        for (int r = 0; r < o.h; r++) {
            int py = o.y + r;
            int dy = py - bot.y;
            uint32_t *row = back + (uint64_t)py * (uint64_t)stride;
            for (int c = 0; c < o.w; c++) {
                int px = o.x + c;
                int dx = px - (frame.x + frame.w);
                int d = dx > dy ? dx : dy;
                int rem = WM_SHADOW_PX - d;
                unsigned alpha;
                if (d < 0 || d >= WM_SHADOW_PX)
                    continue;
                alpha = (unsigned)(rem * rem * 96) /
                        (unsigned)(WM_SHADOW_PX * WM_SHADOW_PX);
                alpha = alpha_mul(alpha, global_alpha);
                if (alpha)
                    row[px] = blend_px(row[px], 0, alpha);
            }
        }
    }

    right.x = frame.x + frame.w;
    right.y = frame.y + 2;
    right.w = WM_SHADOW_PX;
    right.h = frame.h - 2;
    if (frame.h > 2 && rect_isect(&right, clip, &o)) {
        for (int r = 0; r < o.h; r++) {
            int py = o.y + r;
            uint32_t *row = back + (uint64_t)py * (uint64_t)stride;
            for (int c = 0; c < o.w; c++) {
                int px = o.x + c;
                int d = px - right.x;
                int rem = WM_SHADOW_PX - d;
                unsigned alpha = (unsigned)(rem * rem * 96) /
                                 (unsigned)(WM_SHADOW_PX * WM_SHADOW_PX);
                alpha = alpha_mul(alpha, global_alpha);
                if (alpha)
                    row[px] = blend_px(row[px], 0, alpha);
            }
        }
    }
}

static void paint_decor(const struct window *win, const struct rect *clip,
                         unsigned global_alpha)
{
    struct rect frame, bar, maximize, minimize, close, tclip, o, park;
    bool foc = (focus == win_index(win));
    uint32_t active_rgb = wm_cfg.border_active_rgb
                        ? wm_cfg.border_active_rgb : wm_theme.accent;
    uint32_t inactive_rgb = wm_cfg.border_inactive_rgb
                          ? wm_cfg.border_inactive_rgb
                          : wm_theme.border_inactive;
    uint32_t border = foc ? active_rgb : inactive_rgb;
    int bw = win_border_w(win);
    uint32_t barbg  = foc ? wm_theme.title_active  : wm_theme.title_inactive;
    uint32_t edge   = foc ? wm_theme.accent        : wm_theme.border_inactive;
    uint32_t text   = foc ? wm_theme.text_active   : wm_theme.text_inactive;
    uint32_t mbg    = foc ? wm_theme.btn_bg        : wm_theme.border_inactive;
    uint32_t mfg    = text;

    win_frame(win, &frame);

    /* Configurable border ring, drawn as four bars so the client area is
     * never touched. The accent ring remains visible in borderless-title
     * layouts, which is how focus is communicated there. */
    {
        int radius = rounded_radius(win);
        if (bw > 0) {
            fill_round_clip(clip, &frame, radius, frame.x, frame.y,
                            frame.w, bw, border, global_alpha);
            fill_round_clip(clip, &frame, radius, frame.x,
                            frame.y + frame.h - bw, frame.w, bw, border, global_alpha);
            fill_round_clip(clip, &frame, radius, frame.x, frame.y,
                            bw, frame.h, border, global_alpha);
            fill_round_clip(clip, &frame, radius,
                            frame.x + frame.w - bw, frame.y, bw,
                            frame.h, border, global_alpha);
        }
    }

    win_title_rects(win, &bar, &maximize, &minimize, &close);
    win_park_rect(win, &maximize, &park);
    if (bar.h <= 0)
        return;
    for (int yy = 0; yy < bar.h; yy++) {
        unsigned alpha = bar.h > 1 ?
                         30U - (unsigned)yy * 30U / (unsigned)(bar.h - 1) : 0;
        fill_round_clip(clip, &frame, rounded_radius(win), bar.x, bar.y + yy,
                        bar.w, 1, blend_px(barbg, 0xFFFFFFU, alpha), global_alpha);
    }
    fill_round_clip(clip, &frame, rounded_radius(win), bar.x, bar.y,
                    bar.w, 1, blend_px(barbg, 0xFFFFFFU, 72), global_alpha);
    fill_round_clip(clip, &frame, rounded_radius(win), bar.x,
                    bar.y + bar.h - 2, bar.w, 2, edge, global_alpha);

    /* Title text, clipped to the space left of the caption buttons so a
     * long name is cut off rather than scribbled over the buttons. */
    {
        struct caption_face capface;
        int before_buttons = wm_scale_dim(8, wm_cfg.font_scale);
        int no_button_end = wm_scale_dim(4, wm_cfg.font_scale);

        caption_face_get(&capface);
        tclip.x = bar.x + wm_title_pad();
        tclip.y = bar.y;
        tclip.h = bar.h - 1;
        tclip.w = (park.w ? park.x - before_buttons :
                   maximize.w ? maximize.x - before_buttons :
                   minimize.w ? minimize.x - before_buttons :
                   close.w ? close.x - before_buttons :
                   bar.x + bar.w - no_button_end) - tclip.x;
        if (tclip.w > 0 && rect_isect(&tclip, clip, &o))
            text_clip_aa(&o, tclip.x,
                         bar.y + (bar.h - capface.h) / 2,
                         win->title, text, global_alpha);
    }

    if (maximize.w) {
        caption_button(clip, &maximize, mbg, global_alpha);
        if (win->maximized) {
            icon_part(clip, &maximize, 7, 4, 7, 1, mfg, global_alpha);
            icon_part(clip, &maximize, 13, 4, 1, 7, mfg, global_alpha);
            icon_part(clip, &maximize, 4, 7, 7, 2, mfg, global_alpha);
            icon_part(clip, &maximize, 4, 13, 7, 1, mfg, global_alpha);
            icon_part(clip, &maximize, 4, 7, 1, 7, mfg, global_alpha);
            icon_part(clip, &maximize, 10, 7, 1, 7, mfg, global_alpha);
        } else {
            icon_part(clip, &maximize, 5, 5, 8, 2, mfg, global_alpha);
            icon_part(clip, &maximize, 5, 12, 8, 1, mfg, global_alpha);
            icon_part(clip, &maximize, 5, 5, 1, 8, mfg, global_alpha);
            icon_part(clip, &maximize, 12, 5, 1, 8, mfg, global_alpha);
        }
    }

    if (park.w) {
        /* Hangar: an arrow settling onto a bay floor. */
        caption_button(clip, &park, mbg, global_alpha);
        icon_part(clip, &park, 8, 4, 2, 8, mfg, global_alpha);
        icon_part(clip, &park, 7, 10, 4, 1, mfg, global_alpha);
        icon_part(clip, &park, 6, 9, 6, 1, mfg, global_alpha);
        icon_part(clip, &park, 5, 8, 8, 1, mfg, global_alpha);
        icon_part(clip, &park, 4, 14, 10, 1, mfg, global_alpha);
        icon_part(clip, &park, 4, 11, 1, 3, mfg, global_alpha);
        icon_part(clip, &park, 13, 11, 1, 3, mfg, global_alpha);
    }

    if (minimize.w) {
        caption_button(clip, &minimize, mbg, global_alpha);
        icon_part(clip, &minimize, 5, 12, 8, 2, mfg, global_alpha);
    }

    if (close.w) {
        uint32_t cbg = foc ? wm_theme.close_bg : wm_theme.border_inactive;
        uint32_t cfg = foc ? wm_theme.close_fg : wm_theme.text_inactive;
        int inset = wm_prop_dim(5, close.w, WM_METRICS_BUTTON_SZ);
        int segw = wm_prop_dim_min1(2, close.w, WM_METRICS_BUTTON_SZ);
        int segh = wm_prop_dim_min1(1, close.h, WM_METRICS_BUTTON_SZ);

        caption_button(clip, &close, cbg, global_alpha);
        for (int i = inset; i < close.w - inset; i++) {
            fill_clip_alpha(clip, close.x + i, close.y + i, segw, segh,
                            cfg, global_alpha);
            fill_clip_alpha(clip, close.x + i,
                            close.y + close.h - segh - i, segw, segh,
                            cfg, global_alpha);
        }
    }
}

static void blit_client_clip(const struct window *win,
                             const struct rect *clip, unsigned global_alpha)
{
    uint32_t *back = fb_back();
    struct rect frame, r, o;
    int radius, stride, x, y, draw_h;

    if (!global_alpha)
        return;
    draw_h = win_draw_h(win);
    if (!back) {
        if (global_alpha == 255)
            blit_clip(clip, win_draw_x(win), win_draw_y(win), win->w, draw_h,
                      win->pix, win->w);
        return;
    }
    radius = rounded_radius(win);
    if (!radius && global_alpha == 255) {
        blit_clip(clip, win_draw_x(win), win_draw_y(win), win->w, draw_h,
                  win->pix, win->w);
        return;
    }
    win_frame(win, &frame);
    x = win_draw_x(win);
    y = win_draw_y(win);
    r.x = x; r.y = y; r.w = win->w; r.h = draw_h;
    if (!rect_isect(&r, clip, &o))
        return;
    stride = (int)fb_width();
    for (int row = 0; row < o.h; row++) {
        int py = o.y + row;
        const uint32_t *srcrow = win->pix +
            (uint64_t)(py - y) * (uint64_t)win->w;
        uint32_t *dstrow = back + (uint64_t)py * (uint64_t)stride;
        for (int col = 0; col < o.w; col++) {
            int px = o.x + col;
            uint32_t pxv = srcrow[px - x];
            unsigned alpha = radius ?
                alpha_mul(frame_corner_alpha(&frame, radius, px, py),
                          global_alpha) : global_alpha;
            if (alpha == 255)
                dstrow[px] = pxv;
            else if (alpha)
                dstrow[px] = blend_px(dstrow[px], pxv, alpha);
        }
    }
}

static unsigned win_paint_alpha(const struct window *win)
{
    if (win->fx.kind != WM_FX_NONE)
        return win->fx.alpha;
    return 255;
}

static void paint_window(const struct window *win, const struct rect *clip)
{
    unsigned alpha = win_paint_alpha(win);

    if (!alpha)
        return;
    if (win_decorated(win)) {
        paint_shadow(win, clip, alpha);
        paint_decor(win, clip, alpha);
    }
    blit_client_clip(win, clip, alpha);
}

static void paint_cursor(const struct rect *clip)
{
    uint32_t *back = fb_back();
    struct rect cr, o;
    int stride;

    if (!back)
        return;
    cr.x = ptr_x; cr.y = ptr_y; cr.w = WM_CUR_W; cr.h = WM_CUR_H;
    if (!rect_isect(&cr, clip, &o))
        return;

    stride = (int)fb_width();
    for (int r = 0; r < o.h; r++) {
        const char *row = wm_cursor[o.y - ptr_y + r];
        int py = o.y + r + 1;
        for (int c = 0; c < o.w; c++) {
            char ch = row[o.x - ptr_x + c];
            int px = o.x + c + 1;
            uint32_t *dst;
            if (ch == ' ' || px >= (int)fb_width() || py >= (int)fb_height() ||
                px < clip->x || py < clip->y ||
                px >= clip->x + clip->w || py >= clip->y + clip->h)
                continue;
            dst = back + (uint64_t)py * (uint64_t)stride;
            dst[px] = blend_px(dst[px], 0, 72);
        }
    }
    for (int r = 0; r < o.h; r++) {
        const char *row = wm_cursor[o.y - ptr_y + r];
        uint32_t *dst = back + (uint64_t)(o.y + r) * (uint64_t)stride;
        for (int c = 0; c < o.w; c++) {
            char ch = row[o.x - ptr_x + c];
            if (ch == 'X')
                dst[o.x + c] = C_CURSOR_EDGE;
            else if (ch == '.')
                dst[o.x + c] = C_CURSOR_FILL;
        }
    }
}

/* True when a K_WIN_DESKTOP window already covers `clip` completely, in
 * which case the background fill underneath it is wasted work. */
static bool desktop_covers(const struct rect *clip)
{
    for (int i = 0; i < nz; i++) {
        const struct window *win = &wins[zord[i]];
        struct rect r;

        if (!(win->flags & K_WIN_DESKTOP))
            continue;
        r.x = win->x; r.y = win->y; r.w = win->w; r.h = win->h;
        if (clip->x >= r.x && clip->y >= r.y &&
            clip->x + clip->w <= r.x + r.w &&
            clip->y + clip->h <= r.y + r.h)
            return true;
    }
    return false;
}

static void compose_rect(const struct rect *clip)
{
    if (!desktop_covers(clip))
        fb_fill_rect(clip->x, clip->y, clip->w, clip->h,
                     wm_theme.desktop_bg);

    for (int i = 0; i < nz; i++) {
        struct window *win = &wins[zord[i]];
        if ((!win_visible(win) && !win_close_ghost(win) &&
             !win_min_fx_visible(win) && !win_scratch_fade_visible(win)) ||
            !win->pix)
            continue;
        paint_window(win, clip);
    }

    if (resizing >= 0 && resizing < WM_MAX_WINDOWS &&
        wins[resizing].used && !wins[resizing].dying) {
        struct window *win = &wins[resizing];
        int bw = win_border_w(win);
        int th = win_title_h(win);
        int x = win->x - bw - 1;
        int y = win->y - th - bw - 1;
        int w = resize_w + 2 * bw + 2;
        int h = resize_h + th + 2 * bw + 2;
        uint32_t c = wm_theme.accent;
        fill_clip(clip, x, y, w, 2, c);
        fill_clip(clip, x, y + h - 2, w, 2, c);
        fill_clip(clip, x, y + 2, 2, h - 4, c);
        fill_clip(clip, x + w - 2, y + 2, 2, h - 4, c);
    }

    paint_cursor(clip);
}

/* -------------------------------------------------------- hit testing */

enum {
    HIT_NONE = 0,
    HIT_CLIENT,
    HIT_TITLE,
    HIT_MAXIMIZE,
    HIT_PARK,
    HIT_MINIMIZE,
    HIT_CLOSE,
    HIT_FRAME,
    HIT_RESIZE_R,
    HIT_RESIZE_B,
    HIT_RESIZE_BR,
};

/* Topmost window under (mx,my), with the region it was hit in. */
static int hit_test(int mx, int my, int *region)
{
    *region = HIT_NONE;

    for (int i = nz - 1; i >= 0; i--) {
        int idx = zord[i];
        struct window *win = &wins[idx];
        struct rect frame, client, bar, maximize, minimize, close, park;

        if (!win_visible(win))
            continue;

        win_frame(win, &frame);
        if (!rect_contains(&frame, mx, my))
            continue;

        if (win_decorated(win)) {
            int grab = 6, corner = 10;
            int edge_x = frame.x + frame.w - grab;
            int edge_y = frame.y + frame.h - grab;
            int corner_x = frame.x + frame.w - corner;
            int corner_y = frame.y + frame.h - corner;
            if (mx >= corner_x && my >= corner_y) {
                *region = HIT_RESIZE_BR;
                return idx;
            }
            if (mx >= edge_x && my >= frame.y + win_title_h(win)) {
                *region = HIT_RESIZE_R;
                return idx;
            }
            if (my >= edge_y && mx >= frame.x) {
                *region = HIT_RESIZE_B;
                return idx;
            }
        }
        client.x = win_draw_x(win); client.y = win_draw_y(win);
        client.w = win->w; client.h = win->h;
        if (rect_contains(&client, mx, my)) {
            *region = HIT_CLIENT;
            return idx;
        }
        if (win_decorated(win)) {
            win_title_rects(win, &bar, &maximize, &minimize, &close);
            win_park_rect(win, &maximize, &park);
            if (park.w && rect_contains(&park, mx, my)) {
                *region = HIT_PARK;
                return idx;
            }
            if (close.w && rect_contains(&close, mx, my)) {
                *region = HIT_CLOSE;
                return idx;
            }
            if (minimize.w && rect_contains(&minimize, mx, my)) {
                *region = HIT_MINIMIZE;
                return idx;
            }
            if (maximize.w && rect_contains(&maximize, mx, my)) {
                *region = HIT_MAXIMIZE;
                return idx;
            }
            if (rect_contains(&bar, mx, my)) {
                *region = HIT_TITLE;
                return idx;
            }
        }
        *region = HIT_FRAME;
        return idx;
    }
    return -1;
}

static int wm_resize_window(int slot, int nw, int nh);
static void move_window(int idx, int nx, int ny);
static void move_window_animated(int idx, int nx, int ny);
static void sync_window_visibility(int idx);
static void scratchpad_hide_window(int idx, bool rotate, bool animate);
static int scratchpad_find_shown(void);

/* Tiling order is an explicit per-window sequence rather than a function of
 * focus or z-order: attaching to a workspace takes the next key at the
 * master end (tile_front) or the stack end (tile_back) of the order, and
 * only swap-master or a directional move rewrites it afterwards. */
static void tile_attach(struct window *win)
{
    if (wm_cfg.new_window_stack)
        win->tile_seq = ++tile_back;
    else
        win->tile_seq = --tile_front;
}

static bool window_tiling_eligible(const struct window *win, int ws)
{
    return win->used && !win->dying && !win->minimized &&
           win_decorated(win) && !win->floating && !win->fullscreen &&
           !wm_scratchpad_tiling_excluded(win->scratchpad,
                                          win->scratchpad_shown) &&
           (int)win->workspace == ws;
}

/* Slot indices of the tiled-eligible windows on `ws` in ascending tile_seq
 * order (the master first). Returns the count. */
static int tiled_windows(int ws, int *slots)
{
    int32_t keys[WM_MAX_WINDOWS];
    int n = 0;

    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        struct window *win = &wins[i];

        if (!window_tiling_eligible(win, ws))
            continue;
        slots[n] = i;
        keys[n] = win->tile_seq;
        n++;
    }
    wm_tile_sort(slots, keys, n);
    return n;
}

/* Caller holds wm_lock(). Arrange the tiled windows on one workspace into
 * its active flight formation, in stable tile_seq order with the master
 * first. The order changes only when a window attaches to the workspace,
 * on swap-master, or on a directional move; retile triggers like ratio
 * changes, closes or focus moves never reshuffle the stack. BSP remains a
 * stateless balanced solver over that order rather than a persistent leaf
 * tree, which is deterministic and overlap-free (host-tested). */
static void apply_formation(int ws)
{
    int slots[WM_MAX_WINDOWS];
    struct wm_form_rect rects[WM_MAX_WINDOWS];
    int n;

    if (ws < 0 || ws >= K_WM_MAX_WORKSPACES ||
        ws_formation[ws] == K_WM_FORM_FREE)
        return;
    n = tiled_windows(ws, slots);
    if (!n)
        return;
    struct wm_form_params params = {
        ws_formation[ws], (int)fb_width(), (int)fb_height(),
        (int)wm_cfg.top_inset, (int)wm_cfg.bottom_inset,
        wm_title_height(wm_cfg.titlebar_mode, wm_cfg.font_scale),
        (int)wm_cfg.border_width, (int)wm_cfg.gaps_inner,
        (int)wm_cfg.gaps_outer, (int)wm_cfg.master_ratio_pct
    };
    if (!wm_formation_solve_ex(&params, n, rects))
        return;
    for (int i = 0; i < n; i++) {
        struct window *win = &wins[slots[i]];
        if (win->maximized)
            win->maximized = false;
        if (wm_resize_window(slots[i], rects[i].w, rects[i].h) == 0)
            move_window_animated(slots[i], rects[i].x, rects[i].y);
    }
}

/* dwm zoom semantics on the stable tile order: promote `idx` to the front
 * of its workspace's order, or when it already leads, promote the second
 * window and hand it focus. A target that is not tiled-eligible is a
 * no-op. */
static void swap_master_window(int idx)
{
    struct window *win;
    int slots[WM_MAX_WINDOWS];
    int n, pos;

    if (idx < 0 || idx >= WM_MAX_WINDOWS)
        return;
    win = &wins[idx];
    if (!window_tiling_eligible(win, (int)win->workspace))
        return;
    n = tiled_windows((int)win->workspace, slots);
    pos = -1;
    for (int i = 0; i < n; i++)
        if (slots[i] == idx) {
            pos = i;
            break;
        }
    if (pos < 0)
        return;
    if (pos == 0) {
        if (n < 2)
            return;
        wins[slots[1]].tile_seq = --tile_front;
        z_raise(slots[1]);
        set_focus(slots[1]);
    } else {
        win->tile_seq = --tile_front;
    }
    apply_formation((int)win->workspace);
}

static const char *formation_name(unsigned mode)
{
    switch (mode) {
    case K_WM_FORM_WINGMAN: return "wingman";
    case K_WM_FORM_GRID:    return "grid";
    case K_WM_FORM_DECK:    return "deck";
    case K_WM_FORM_BSP:     return "bsp";
    case K_WM_FORM_MONOCLE: return "monocle";
    default:                return "free";
    }
}

/* ------------------------------------------------------- input routing */

static int wm_resize_window(int slot, int nw, int nh);
static void finish_close_animation(struct window *win);

static uint64_t anim_ticks(uint32_t ms)
{
    uint64_t ticks = ((uint64_t)ms * TIMER_HZ + 999) / 1000;

    return ticks ? ticks : 1;
}

/* Caller has already stored the logical destination in x/y. cur_x/cur_y are
 * the visible position and glide back to that destination under wm_tick(). */
static void begin_translation_animation(struct window *win, int sx, int sy,
                                        uint64_t duration)
{
    win->anim_x0 = sx;
    win->anim_y0 = sy;
    win->cur_x = sx;
    win->cur_y = sy;
    win->anim_start = timer_ticks();
    win->anim_dur = duration ? duration : 1;
    win->anim_active = (sx != win->x || sy != win->y);
    if (!win->anim_active) {
        win->cur_x = win->x;
        win->cur_y = win->y;
    }
}

/* Opening uses opacity rather than pixel scaling: the bottom-up compositor
 * already has the correct underneath pixels in the backbuffer, so fading the
 * frame, decorations and client together is both exact at completion and
 * inexpensive compared with resampling the client image. */
static void start_open_animation(struct window *win)
{
    if (!wm_cfg.anim_ms || (win->flags & K_WIN_DESKTOP) || !win_visible(win))
        return;
    wm_fx_start(&win->fx, WM_FX_OPEN, timer_ticks(),
                anim_ticks(wm_cfg.anim_ms));
}

/* Minimize uses the cheap half of a genie effect: the decorated frame keeps
 * its width, loses visible client rows, sinks slightly, and fades out. The
 * client image is clipped, never resampled; the logical window size remains
 * untouched. This is intentionally the simple fade+vertical-compression
 * design rather than a long flight to an exact dock icon, which the shell
 * (not the compositor) owns. */
static void minimized_pose(const struct window *win, int base_x, int base_y,
                           int *out_x, int *out_y, int *out_h)
{
    int end_h = imin(win->h, wm_minimized_visible_rows(wm_cfg.font_scale));
    int loss = win->h - end_h;

    *out_x = base_x;
    *out_y = base_y + loss / 2 + wm_minimized_sink_px(wm_cfg.font_scale);
    *out_h = end_h;
}

static void capture_effect_pose(const struct window *win, int *x, int *y,
                                int *h, uint32_t *alpha)
{
    if (win_min_fx_active(win)) {
        *x = win->fx.cur_x;
        *y = win->fx.cur_y;
        *h = win->fx.cur_h;
        *alpha = win->fx.alpha;
    } else {
        *x = win_draw_x(win);
        *y = win_draw_y(win);
        *h = win->h;
        *alpha = 255;
    }
}

static bool start_minimize_animation(struct window *win)
{
    int sx, sy, sh, ex, ey, eh;
    uint32_t alpha;
    bool reversing_restore = win->fx.kind == WM_FX_RESTORE;

    if (!wm_cfg.anim_ms || (win->flags & K_WIN_DESKTOP) || !win->pix)
        return false;
    if (!win_visible(win) && !reversing_restore)
        return false;

    capture_effect_pose(win, &sx, &sy, &sh, &alpha);
    /* The endpoint is anchored to the logical restore rectangle, not to a
     * possibly mid-flight visual position, so minimize/restore/minimize
     * sequences cannot accumulate downward drift. */
    minimized_pose(win, win->x, win->y, &ex, &ey, &eh);

    /* A formation/maximize translation and a minimize compression must not
     * fight over cur_x/cur_y. The compression effect owns visible geometry
     * until it completes; logical x/y remain the restore destination. */
    win->anim_active = false;
    win->cur_x = win->x;
    win->cur_y = win->y;
    win->fx_focus_on_done = false;
    wm_fx_start_geometry(&win->fx, WM_FX_MINIMIZE, timer_ticks(),
                         anim_ticks(wm_cfg.anim_ms), sx, sy, sh,
                         ex, ey, eh);
    win->fx.alpha0 = alpha;
    win->fx.alpha = alpha;
    return true;
}

/* Begin the reverse compression. `use_pose` supplies the live midpoint when
 * a minimize is reversed before completion; otherwise start from the same
 * compressed pose the minimize animation would have ended in. */
static bool start_restore_animation(struct window *win, bool use_pose,
                                    int sx, int sy, int sh,
                                    uint32_t start_alpha)
{
    if (!wm_cfg.anim_ms || (win->flags & K_WIN_DESKTOP) || !win->pix)
        return false;
    if (!win->pinned && (int)win->workspace != current_ws)
        return false;

    if (!use_pose)
        minimized_pose(win, win->x, win->y, &sx, &sy, &sh);

    /* The restore effect itself travels from the compressed pose to the
     * final logical position, so no separate formation translation may be
     * left running underneath it. Other windows in the reflow still glide. */
    win->anim_active = false;
    win->cur_x = win->x;
    win->cur_y = win->y;
    wm_fx_start_geometry(&win->fx, WM_FX_RESTORE, timer_ticks(),
                         anim_ticks(wm_cfg.anim_ms), sx, sy, sh,
                         win->x, win->y, win->h);
    if (use_pose) {
        win->fx.alpha0 = start_alpha;
        win->fx.alpha = start_alpha;
    }
    return true;
}

/* Incoming ordinary windows arrive from a small horizontal offset. The
 * outgoing workspace has no off-screen trajectory (it is simply removed by
 * the workspace visibility rule), so keeping the offset small avoids the
 * illusion of a full-screen pager while still making direction legible. */
static void workspace_slide_in(int old_ws, int new_ws)
{
    int offset = new_ws > old_ws ? WM_WS_SLIDE_PX : -WM_WS_SLIDE_PX;
    uint64_t duration;

    if (!wm_cfg.anim_ms)
        return;
    duration = anim_ticks(wm_cfg.anim_ms);
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        struct window *win = &wins[i];

        if (!win->used || win->dying || win->minimized ||
            !win_decorated(win) || win->pinned || win->fullscreen ||
            (int)win->workspace != new_ws)
            continue;
        begin_translation_animation(win, win->x + offset, win->y, duration);
    }
}

static void switch_workspace(int ws)
{
    int old_ws;

    if (ws < 0 || ws >= K_WM_MAX_WORKSPACES)
        return;
    if (current_ws == ws)
        return;
    old_ws = current_ws;
    current_ws = ws;
    prev_ws = old_ws;
    {
        int shown = scratchpad_find_shown();
        if (shown >= 0)
            scratchpad_hide_window(shown, false, false);
    }
    dragging = -1;
    press_grab = -1;
    resizing = -1;
    workspace_slide_in(old_ws, ws);
    set_focus(z_top_focusable());
    damage_all();
    pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_WS, (uint32_t)current_ws, 0, "ws");
}

static void move_window(int idx, int nx, int ny)
{
    struct window *win = &wins[idx];
    struct rect before, after;

    win_bounds(win, &before);
    win->anim_active = false;
    win->x = nx;
    win->y = ny;
    win_clamp(win);
    win->cur_x = win->x;
    win->cur_y = win->y;
    win_bounds(win, &after);

    if (before.x == after.x && before.y == after.y)
        return;
    damage(before.x, before.y, before.w, before.h);
    damage(after.x, after.y, after.w, after.h);
}

/* Formation moves use the logical x/y as their destination immediately,
 * while cur_x/cur_y glide there under wm_tick(). Direct mouse drags still
 * use move_window() above and therefore remain instantaneous. */
static void move_window_animated(int idx, int nx, int ny)
{
    struct window *win = &wins[idx];
    struct rect before, after;
    int sx, sy;

    if (!wm_cfg.anim_ms) {
        move_window(idx, nx, ny);
        return;
    }
    win_bounds(win, &before);
    sx = win->anim_active ? win->cur_x : win->x;
    sy = win->anim_active ? win->cur_y : win->y;
    win->x = nx;
    win->y = ny;
    win_clamp(win);
    begin_translation_animation(win, sx, sy, anim_ticks(wm_cfg.anim_ms));
    win_bounds(win, &after);
    damage(before.x, before.y, before.w, before.h);
    damage(after.x, after.y, after.w, after.h);
}

/* Translation uses the shared integer cubic ease-out: fast at departure,
 * soft at arrival, and exact on the final tick. Opacity effects are stepped
 * independently so a formation move and an open/close fade can overlap. */
static void step_window_animations(void)
{
    uint64_t now = timer_ticks();

    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        struct window *win = &wins[i];
        struct rect before, after;

        if (win->used && !win->dying && win->anim_active) {
            uint64_t el = now - win->anim_start;

            win_bounds(win, &before);
            if (el >= win->anim_dur) {
                win->anim_active = false;
                win->cur_x = win->x;
                win->cur_y = win->y;
            } else {
                uint32_t ratio = wm_anim_ease_out_q10(el, win->anim_dur);
                win->cur_x = wm_anim_lerp(win->anim_x0, win->x, ratio);
                win->cur_y = wm_anim_lerp(win->anim_y0, win->y, ratio);
            }
            win_bounds(win, &after);
            damage(before.x, before.y, before.w, before.h);
            damage(after.x, after.y, after.w, after.h);
        }

        if (win->used && win->fx.kind != WM_FX_NONE &&
            (!win->dying || win->closing)) {
            uint8_t kind = win->fx.kind;
            bool done;

            win_bounds(win, &before);
            done = wm_fx_step(&win->fx, now);
            if (win->closing && done) {
                finish_close_animation(win);
                continue;
            }

            /* Alpha effects invalidate their static frame once per tick.
             * Minimize/restore additionally change the frame rectangle, so
             * invalidate both the old and new compressed geometry. */
            win_bounds(win, &after);
            damage(before.x, before.y, before.w, before.h);
            damage(after.x, after.y, after.w, after.h);

            if (done && win->scratch_fade) {
                /* The scratchpad hide fade is a paint-only ghost: the
                 * window is already logically hidden, so completion just
                 * retires the flag and restores the opaque alpha a later
                 * show fades in from. Never routed through
                 * finish_close_animation, which is for dying windows. */
                win->scratch_fade = false;
                win->fx.alpha = 255;
            }

            if (done && kind == WM_FX_RESTORE) {
                bool take_focus = win->fx_focus_on_done;

                /* Input and hit-testing stay disabled until this exact tick:
                 * minimized remains set for the whole reverse animation. */
                win->minimized = false;
                win->fx_focus_on_done = false;
                win_bounds(win, &after);
                damage(after.x, after.y, after.w, after.h);
                if (take_focus)
                    set_focus(win_index(win));
            }
        }
    }
}

/* ---------------------------------------------------------- scratchpad */

static void scratchpad_cancel_effects(struct window *win)
{
    win->anim_active = false;
    win->cur_x = win->x;
    win->cur_y = win->y;
    win->fx.kind = WM_FX_NONE;
    win->fx.alpha = 255;
    win->fx_focus_on_done = false;
    win->scratch_fade = false;
}

static bool scratchpad_window_live(int idx)
{
    return idx >= 0 && idx < WM_MAX_WINDOWS && wins[idx].used &&
           !wins[idx].dying && !(wins[idx].flags & K_WIN_DESKTOP);
}

/* Hide a shown scratchpad window without minimizing it. Rotation is part of
 * the scratchpad-show cycling state machine: a window hidden by that toggle
 * becomes the least-recent entry, so the next press reaches the next window.
 * With `animate` the logical hide is immediate (input, focus and listings
 * treat the window as gone at once) but its last frame keeps compositing
 * as a fade-out ghost until the effect completes. */
static void scratchpad_hide_window(int idx, bool rotate, bool animate)
{
    struct window *win;
    struct rect bounds;
    bool fade;
    uint32_t start_alpha = 255;

    if (!scratchpad_window_live(idx))
        return;
    win = &wins[idx];
    if (!win->scratchpad || !win->scratchpad_shown)
        return;

    /* Capture the in-flight alpha before the effect reset below; a rapid
     * show->hide while the open fade is still running must fade out from
     * the visible opacity rather than snapping back to opaque first. */
    fade = animate && wm_cfg.anim_ms && win_visible(win);
    if (fade && win->fx.kind != WM_FX_NONE)
        start_alpha = win->fx.alpha;

    win_bounds(win, &bounds);
    win->scratchpad_shown = false;
    scratchpad_cancel_effects(win);
    if (dragging == idx)
        dragging = -1;
    if (resizing == idx)
        resizing = -1;
    if (press_grab == idx)
        press_grab = -1;
    if (focus == idx)
        set_focus(-1);
    if (rotate)
        win->scratch_seq = wm_scratchpad_mark_hidden(&scratch_clock);
    if (fade) {
        wm_fx_start(&win->fx, WM_FX_CLOSE, timer_ticks(),
                    anim_ticks(wm_cfg.anim_ms));
        win->fx.alpha0 = start_alpha;
        win->fx.alpha = start_alpha;
        win->scratch_fade = true;
    }
    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    if (focus < 0)
        set_focus(z_top_focusable());
}

static void scratchpad_move_window(int idx)
{
    struct window *win;

    if (!scratchpad_window_live(idx))
        return;
    win = &wins[idx];
    if (!win_decorated(win))
        return;

    /* Re-moving an already shown scratchpad window is the explicit command
     * to put it back. Either way the command makes it the most-recent entry. */
    win->scratch_seq = wm_scratchpad_mark_moved(&scratch_clock);
    if (win->scratchpad) {
        if (win->scratchpad_shown)
            scratchpad_hide_window(idx, false, true);
        return;
    }

    /* Install the state atomically under the WM lock, then reuse the normal
     * scratchpad hide path for damage, focus, grabs, and effect cancellation.
     * The transient shown bit can never be observed by the compositor. */
    win->scratchpad = true;
    win->scratchpad_shown = true;
    win->floating = true;
    win->fullscreen = false;
    win->maximized = false;
    win->minimized = false;
    scratchpad_hide_window(idx, false, true);
    apply_formation((int)win->workspace);
}

static int scratchpad_find_shown(void)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (scratchpad_window_live(i) && wins[i].scratchpad &&
            wins[i].scratchpad_shown)
            return i;
    return -1;
}

static int scratchpad_next_window(void)
{
    int best = -1;

    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (!scratchpad_window_live(i) || !wins[i].scratchpad)
            continue;
        if (best < 0 || wins[i].scratch_seq > wins[best].scratch_seq)
            best = i;
    }
    return best;
}

static void scratchpad_show_window(int idx)
{
    struct window *win;
    struct rect bounds;
    uint32_t start_alpha = 255;
    bool resume_fade;
    int x, y, w, h;

    if (!scratchpad_window_live(idx))
        return;
    win = &wins[idx];
    if (!win->scratchpad)
        return;

    /* Shown scratchpad windows live on the current workspace and obey the
     * same focus/raise rules as other floating windows. They are nevertheless
     * formation-exempt because the scratchpad bit itself excludes them. */
    win->workspace = (uint8_t)current_ws;
    win->scratchpad_shown = true;
    win->floating = true;
    win->fullscreen = false;
    win->maximized = false;
    win->minimized = false;

    /* A show during an in-flight hide fade resumes the open fade from the
     * ghost's current alpha instead of restarting from transparent, so a
     * rapid toggle never pops. */
    resume_fade = win->scratch_fade && win->fx.kind == WM_FX_CLOSE;
    if (resume_fade)
        start_alpha = win->fx.alpha;
    scratchpad_cancel_effects(win);

    wm_scratchpad_geometry((int)fb_width(), (int)fb_height(),
                           (int)wm_cfg.top_inset, (int)wm_cfg.bottom_inset,
                           win_title_h(win), win_border_w(win),
                           &x, &y, &w, &h);
    (void)wm_resize_window(idx, w, h);
    move_window(idx, x, y);
    z_raise(idx);
    start_open_animation(win);
    if (resume_fade && win->fx.kind == WM_FX_OPEN) {
        win->fx.alpha0 = start_alpha;
        win->fx.alpha = start_alpha;
    }
    set_focus(idx);
    win_bounds(win, &bounds);
    damage(bounds.x, bounds.y, bounds.w, bounds.h);
}

static void scratchpad_show_action(void)
{
    int shown = scratchpad_find_shown();
    int idx;

    if (shown >= 0) {
        scratchpad_hide_window(shown, true, true);
        return;
    }
    idx = scratchpad_next_window();
    if (idx >= 0)
        scratchpad_show_window(idx);
}

static void minimize_window(int idx)
{
    struct window *win = &wins[idx];
    struct rect bounds, start;
    bool reversing_restore, animated;

    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
        return;
    if (win->scratchpad) {
        if (win->scratchpad_shown)
            scratchpad_hide_window(idx, true, true);
        return;
    }
    reversing_restore = win->minimized && win->fx.kind == WM_FX_RESTORE;
    if (win->minimized && !reversing_restore)
        return;

    win_bounds(win, &bounds);
    animated = start_minimize_animation(win);
    if (focus == idx)
        set_focus(-1);
    win->minimized = true;
    win->fx_focus_on_done = false;

    /* Once the collapse starts the window is logically minimized, so none
     * of the input grabs that existed before the button/policy request may
     * continue to move, resize, or deliver pointer events to it. */
    if (dragging == idx)
        dragging = -1;
    if (resizing == idx)
        resizing = -1;
    if (press_grab == idx)
        press_grab = -1;

    if (!animated) {
        win->anim_active = false;
        win->cur_x = win->x;
        win->cur_y = win->y;
        win->fx.kind = WM_FX_NONE;
        win->fx.alpha = 255;
    }

    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    if (animated) {
        win_bounds(win, &start);
        damage(start.x, start.y, start.w, start.h);
    }
    if (focus < 0)
        set_focus(z_top_focusable());
    apply_formation((int)win->workspace);
}

static void restore_window(int idx, bool activate)
{
    struct window *win = &wins[idx];
    struct rect final_bounds, start_bounds;
    bool was_minimized, reversing_minimize, animated;
    int sx = 0, sy = 0, sh = 0;
    uint32_t start_alpha = 0;

    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
        return;
    /* A second click/Alt-Tab during the reverse animation must not restart
     * it (and particularly must not pop alpha or geometry back to zero). */
    if (win->minimized && win->fx.kind == WM_FX_RESTORE) {
        struct rect bounds;

        if (activate)
            win->fx_focus_on_done = true;
        if (z_raise(idx)) {
            win_bounds(win, &bounds);
            damage(bounds.x, bounds.y, bounds.w, bounds.h);
        }
        return;
    }

    reversing_minimize = win->minimized && win->fx.kind == WM_FX_MINIMIZE;
    if (reversing_minimize)
        capture_effect_pose(win, &sx, &sy, &sh, &start_alpha);

    if (activate && win_decorated(win) && !win->pinned &&
        (int)win->workspace != current_ws)
        switch_workspace(win->workspace);

    was_minimized = win->minimized;
    if (!was_minimized) {
        struct rect bounds;

        z_raise(idx);
        win_bounds(win, &bounds);
        damage(bounds.x, bounds.y, bounds.w, bounds.h);
        if (activate)
            set_focus(idx);
        apply_formation((int)win->workspace);
        return;
    }

    /* Make the window logically visible long enough for formation placement
     * to assign its final tile. The compositor lock is held throughout, so
     * no frame can catch this temporary state before the restore effect (or
     * the instant path below) is installed. */
    win->minimized = false;
    z_raise(idx);
    apply_formation((int)win->workspace);

    win->anim_active = false;
    win->cur_x = win->x;
    win->cur_y = win->y;
    win_bounds(win, &final_bounds);

    animated = start_restore_animation(win, reversing_minimize,
                                       sx, sy, sh, start_alpha);
    if (animated) {
        win->minimized = true;     /* hit tests and keyboard stay off */
        win->fx_focus_on_done = activate;
        win_bounds(win, &start_bounds);
        damage(start_bounds.x, start_bounds.y, start_bounds.w,
               start_bounds.h);
        damage(final_bounds.x, final_bounds.y, final_bounds.w,
               final_bounds.h);
    } else {
        win->fx.kind = WM_FX_NONE;
        win->fx.alpha = 255;
        win->fx_focus_on_done = false;
        damage(final_bounds.x, final_bounds.y, final_bounds.w,
               final_bounds.h);
        if (activate)
            set_focus(idx);
    }
}

static void maximized_client_geometry(const struct window *win,
                                      int *wx, int *wy, int *ww, int *wh)
{
    int sw = (int)fb_width(), sh = (int)fb_height();

    *wx = 0;
    *wy = win_decorated(win)
        ? win_title_h(win) + (int)wm_cfg.top_inset
        : (int)wm_cfg.top_inset;
    *ww = sw;
    *wh = sh - *wy - (int)wm_cfg.bottom_inset;

    if (*wh < 48) {
        *wy = win_decorated(win) ? win_title_h(win) + win_border_w(win) : 0;
        *wh = sh - *wy - win_border_w(win);
    }
    if (*ww < 64) *ww = 64;
    if (*ww > WM_MAX_W) *ww = WM_MAX_W;
    if (*wh < 48) *wh = 48;
    if (*wh > WM_MAX_H) *wh = WM_MAX_H;
}

static int toggle_maximize(int slot)
{
    struct window *win;
    struct rect bounds;
    int wx, wy, ww, wh;

    if (slot < 0 || slot >= WM_MAX_WINDOWS)
        return -1;
    win = &wins[slot];
    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
        return -1;

    if (!win->maximized) {
        maximized_client_geometry(win, &wx, &wy, &ww, &wh);

        win->orig_x = win->x;
        win->orig_y = win->y;
        win->orig_w = win->w;
        win->orig_h = win->h;

        if (wm_resize_window(slot, ww, wh) < 0)
            return -1;
        win->maximized = true;
        move_window_animated(slot, wx, wy);
        win_bounds(win, &bounds);
        damage(bounds.x, bounds.y, bounds.w, bounds.h);
    } else {
        int rw = imax(64, imin(WM_MAX_W, win->orig_w));
        int rh = imax(48, imin(WM_MAX_H, win->orig_h));

        if (wm_resize_window(slot, rw, rh) < 0)
            return -1;
        win->maximized = false;
        move_window_animated(slot, win->orig_x, win->orig_y);
        win_bounds(win, &bounds);
        damage(bounds.x, bounds.y, bounds.w, bounds.h);
    }
    return 0;
}

/* Alt-Tab walks backward through the current workspace stack and restores a
 * minimized candidate when necessary. Captionless shell popups participate
 * naturally, which makes the launcher dismissible with the same shortcut. */
static void focus_next_window(void)
{
    int start = nz - 1;

    for (int i = 0; i < nz; i++) {
        if (zord[i] == (uint8_t)focus) {
            start = i - 1;
            break;
        }
    }
    for (int pass = 0; pass < nz; pass++) {
        int pos = start - pass;
        int idx;

        while (pos < 0)
            pos += nz;
        idx = zord[pos];
        if (wins[idx].used && !wins[idx].dying &&
            !(wins[idx].flags & (K_WIN_DESKTOP | K_WIN_OVERLAY)) &&
            !win_scratchpad_hidden(&wins[idx]) &&
            win_workspace_visible(&wins[idx])) {
            restore_window(idx, true);
            return;
        }
    }
}

static void focus_direction(int forward)
{
    int start = nz - 1;

    if (!nz)
        return;
    if (!forward) {
        focus_next_window();
        return;
    }
    for (int i = 0; i < nz; i++)
        if (zord[i] == (uint8_t)focus) {
            start = i + 1;
            break;
        }
    for (int pass = 0; pass < nz; pass++) {
        int pos = (start + pass) % nz;
        int idx = zord[pos];

        if (wins[idx].used && !wins[idx].dying &&
            !(wins[idx].flags & (K_WIN_DESKTOP | K_WIN_OVERLAY)) &&
            !win_scratchpad_hidden(&wins[idx]) &&
            win_workspace_visible(&wins[idx])) {
            restore_window(idx, true);
            return;
        }
    }
}

/* Directional focus candidates are exactly the windows focus_direction()
 * would visit, minus minimized ones (a minimized window is not a spatial
 * target), with rects taken from the logical x/y/w/h destinations rather
 * than the animated cur_x/cur_y. */
static void focus_spatial(int dir)
{
    struct wm_form_rect rects[WM_MAX_WINDOWS];
    int slots[WM_MAX_WINDOWS];
    int n = 0, from = -1, pick, top;

    if (dir < 0 || dir > (int)K_WIN_DIR_DOWN)
        return;
    if (focus < 0 || focus >= WM_MAX_WINDOWS) {
        top = z_top_focusable();
        if (top >= 0)
            restore_window(top, true);
        return;
    }
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        struct window *win = &wins[i];

        if (!win->used || win->dying ||
            (win->flags & (K_WIN_DESKTOP | K_WIN_OVERLAY)) ||
            win->minimized || win_scratchpad_hidden(win) ||
            !win_workspace_visible(win))
            continue;
        slots[n] = i;
        rects[n].x = win->x;
        rects[n].y = win->y;
        rects[n].w = win->w;
        rects[n].h = win->h;
        if (i == focus)
            from = n;
        n++;
    }
    pick = wm_dir_pick(rects, n, from, (unsigned)dir);
    if (pick >= 0) {
        restore_window(slots[pick], true);
        return;
    }
    /* Monocle stacks every window on the same rect, so there is never a
     * spatial neighbour; fall back to stack order in that formation. */
    if (ws_formation[current_ws] == K_WM_FORM_MONOCLE)
        focus_direction(dir == K_WIN_DIR_LEFT || dir == K_WIN_DIR_UP ? 0 : 1);
}

/* Directional move on the focused window. A tiled window on a non-FREE,
 * non-MONOCLE formation swaps its tile_seq with the neighbour picked in
 * `dir` and retiles in place; a floating window (or any window on FREE
 * formation) is nudged 48 px instead. */
static void move_spatial(int dir)
{
    struct window *win;
    struct wm_form_rect rects[WM_MAX_WINDOWS];
    int slots[WM_MAX_WINDOWS];
    int n, from, pick, ws;

    if (dir < 0 || dir > (int)K_WIN_DIR_DOWN ||
        focus < 0 || focus >= WM_MAX_WINDOWS)
        return;
    win = &wins[focus];
    if (!win->used || win->dying || win->fullscreen || win->maximized)
        return;
    ws = (int)win->workspace;
    if (window_tiling_eligible(win, ws) &&
        ws_formation[ws] != K_WM_FORM_FREE) {
        if (ws_formation[ws] == K_WM_FORM_MONOCLE)
            return;
        n = tiled_windows(ws, slots);
        from = -1;
        for (int i = 0; i < n; i++) {
            struct window *w = &wins[slots[i]];

            rects[i].x = w->x;
            rects[i].y = w->y;
            rects[i].w = w->w;
            rects[i].h = w->h;
            if (slots[i] == focus)
                from = i;
        }
        pick = wm_dir_pick(rects, n, from, (unsigned)dir);
        if (pick < 0)
            return;
        {
            int32_t seq = win->tile_seq;

            win->tile_seq = wins[slots[pick]].tile_seq;
            wins[slots[pick]].tile_seq = seq;
        }
        apply_formation(ws);
        return;
    }
    switch (dir) {
    case K_WIN_DIR_LEFT:
        move_window_animated(focus, win->x - 48, win->y);
        return;
    case K_WIN_DIR_RIGHT:
        move_window_animated(focus, win->x + 48, win->y);
        return;
    case K_WIN_DIR_UP:
        move_window_animated(focus, win->x, win->y - 48);
        return;
    default:
        move_window_animated(focus, win->x, win->y + 48);
        return;
    }
}

static void master_delta(int delta)
{
    int ratio = (int)wm_cfg.master_ratio_pct + delta;

    if (ratio < 35)
        ratio = 35;
    if (ratio > 80)
        ratio = 80;
    if ((uint32_t)ratio == wm_cfg.master_ratio_pct)
        return;
    wm_cfg.master_ratio_pct = (uint32_t)ratio;
    apply_formation(current_ws);
    pulse_emit(K_TOPIC_WIN, K_PULSE_WM_CONFIG, 0, wm_cfg.master_ratio_pct,
               "master_ratio");
}

static void toggle_floating(int idx)
{
    struct window *win;
    struct rect bounds;

    if (idx < 0 || idx >= WM_MAX_WINDOWS)
        return;
    win = &wins[idx];
    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
        return;
    win_bounds(win, &bounds);
    win->floating = !win->floating;
    /* i3 treats a shown scratchpad window as an ordinary floating window:
     * toggling it back to tiling is also the way to remove it from the
     * scratchpad set. Hidden scratchpad windows are always floating, so the
     * same policy escape works if one is targeted through K_WIN_CTL. */
    if (win->scratchpad && !win->floating) {
        win->scratchpad = false;
        win->scratchpad_shown = false;
        win->scratch_seq = 0;
        /* Leaving the scratchpad set also retires a hide fade still in
         * flight: the window is becoming an ordinary tiled window and must
         * not keep fading out underneath the new formation. */
        win->scratch_fade = false;
        if (win->fx.kind == WM_FX_CLOSE) {
            win->fx.kind = WM_FX_NONE;
            win->fx.alpha = 255;
        }
    }
    if (win->floating)
        z_raise(idx);
    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    apply_formation((int)win->workspace);
}

/* Center the complete decorated frame in the usable work area. x/y remain
 * client-area coordinates, so the title bar and border thickness are added
 * back after positioning the frame itself. */
static void center_window(int idx)
{
    struct window *win;
    int bw, th, frame_w, frame_h, area_y, area_h, nx, ny;

    if (idx < 0 || idx >= WM_MAX_WINDOWS)
        return;
    win = &wins[idx];
    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
        return;

    bw = win_border_w(win);
    th = win_title_h(win);
    frame_w = win->w + 2 * bw;
    frame_h = win->h + th + 2 * bw;
    area_y = (int)wm_cfg.top_inset;
    area_h = (int)fb_height() - area_y - (int)wm_cfg.bottom_inset;
    if (area_h < 1) {
        area_y = 0;
        area_h = (int)fb_height();
    }

    nx = ((int)fb_width() - frame_w) / 2 + bw;
    ny = area_y + (area_h - frame_h) / 2 + th + bw;
    move_window(idx, nx, ny);
}

static void toggle_fullscreen(int idx)
{
    struct window *win;
    struct rect bounds;
    int sw, sh;

    if (idx < 0 || idx >= WM_MAX_WINDOWS)
        return;
    win = &wins[idx];
    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
        return;
    sw = (int)fb_width();
    sh = (int)fb_height();
    win_bounds(win, &bounds);
    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    if (!win->fullscreen) {
        win->orig_x = win->x;
        win->orig_y = win->y;
        win->orig_w = win->w;
        win->orig_h = win->h;
        if (wm_resize_window(idx, sw, sh) == 0) {
            win->fullscreen = true;
            win->maximized = false;
            move_window(idx, 0, 0);
        }
    } else {
        int rw = imax(64, imin(WM_MAX_W, win->orig_w));
        int rh = imax(48, imin(WM_MAX_H, win->orig_h));

        win->fullscreen = false;
        if (wm_resize_window(idx, rw, rh) == 0)
            move_window_animated(idx, win->orig_x, win->orig_y);
    }
    win_bounds(win, &bounds);
    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    apply_formation((int)win->workspace);
}

static void move_focused_workspace(int ws)
{
    int oldws;

    if (focus < 0 || focus >= WM_MAX_WINDOWS || ws < 0 ||
        ws >= K_WM_MAX_WORKSPACES)
        return;
    if (!wins[focus].used || wins[focus].dying ||
        (wins[focus].flags & K_WIN_DESKTOP))
        return;
    oldws = wins[focus].workspace;
    if (oldws == ws)
        return;
    wins[focus].workspace = (uint8_t)ws;
    tile_attach(&wins[focus]);
    sync_window_visibility(focus);
    apply_formation(oldws);
    apply_formation(ws);
    damage_all();
}

static void route_to_desktop(uint32_t key, uint32_t data)
{
    for (int i = nz - 1; i >= 0; i--) {
        struct window *win = &wins[zord[i]];

        if (win->used && !win->dying && (win->flags & K_WIN_DESKTOP)) {
            evq_push(win, KEV_KEY, (int)data, 0, key, 0);
            return;
        }
    }
}

static void on_press(int mx, int my, uint32_t buttons)
{
    struct window *win;
    int region, idx = hit_test(mx, my, &region);

    if (idx < 0)
        return;
    win = &wins[idx];

    if (!(win->flags & K_WIN_DESKTOP)) {
        struct rect f;
        if (z_raise(idx)) {
            win_bounds(win, &f);
            damage(f.x, f.y, f.w, f.h);
        }
        set_focus(idx);
    }

    switch (region) {
    case HIT_CLOSE:
        evq_push(win, KEV_CLOSE, 0, 0, 0, buttons);
        break;
    case HIT_PARK:
        /* The shell owns Hangar policy and feedback: it asks the kernel
         * to park the window's process and reports why if it cannot. */
        if (buttons & K_MOUSE_LEFT) {
            for (int i = nz - 1; i >= 0; i--) {
                struct window *d = &wins[zord[i]];
                if (d->used && !d->dying && (d->flags & K_WIN_DESKTOP)) {
                    evq_push(d, KEV_HANGAR, 0, 0, win->wid, 0);
                    break;
                }
            }
        }
        break;
    case HIT_MAXIMIZE:
        if (buttons & K_MOUSE_LEFT)
            toggle_maximize(idx);
        break;
    case HIT_MINIMIZE:
        if (buttons & K_MOUSE_LEFT)
            minimize_window(idx);
        break;
    case HIT_RESIZE_R:
    case HIT_RESIZE_B:
    case HIT_RESIZE_BR:
        if (buttons & K_MOUSE_LEFT) {
            resizing = idx;
            resize_mode = region;
            resize_start_w = win->w;
            resize_start_h = win->h;
            resize_w = win->w;
            resize_h = win->h;
            resize_start_x = mx;
            resize_start_y = my;
        }
        break;
    case HIT_TITLE:
        if (buttons & K_MOUSE_LEFT) {
            dragging = idx;
            drag_dx = mx - win->x;
            drag_dy = my - win->y;
        }
        break;
    case HIT_CLIENT:
        press_grab = idx;
        evq_push(win, KEV_MOUSE_DOWN, mx - win->x, my - win->y, 0, buttons);
        break;
    default:
        break;
    }
}

static void on_move(int mx, int my, uint32_t buttons)
{
    int region, idx;

    if (resizing >= 0) {
        struct window *win = &wins[resizing];
        if (!win->used || win->dying) {
            resizing = -1;
            return;
        }
        damage(win->x - 3, win->y - win_title_h(win) - 3,
               resize_w + 10, resize_h + win_title_h(win) + 10);
        if (resize_mode != HIT_RESIZE_B)
            resize_w = resize_start_w + mx - resize_start_x;
        if (resize_mode != HIT_RESIZE_R)
            resize_h = resize_start_h + my - resize_start_y;
        if (resize_w < 64) resize_w = 64;
        if (resize_h < 48) resize_h = 48;
        if (resize_w > WM_MAX_W) resize_w = WM_MAX_W;
        if (resize_h > WM_MAX_H) resize_h = WM_MAX_H;
        damage(win->x - 3, win->y - win_title_h(win) - 3,
               resize_w + 10, resize_h + win_title_h(win) + 10);
        return;
    }
    if (dragging >= 0) {
        if (wins[dragging].used && !wins[dragging].dying)
            move_window(dragging, mx - drag_dx, my - drag_dy);
        else
            dragging = -1;
        return;
    }
    if (press_grab >= 0) {
        struct window *win = &wins[press_grab];
        if (win->used && !win->dying)
            evq_push(win, KEV_MOUSE_MOVE, mx - win->x, my - win->y, 0,
                     buttons);
        else
            press_grab = -1;
        return;
    }

    idx = hit_test(mx, my, &region);
    if (wm_cfg.focus_follows_mouse && idx >= 0 && idx != focus &&
        !(wins[idx].flags & K_WIN_DESKTOP))
        set_focus(idx);
    if (idx >= 0 && region == HIT_CLIENT)
        evq_push(&wins[idx], KEV_MOUSE_MOVE, mx - wins[idx].x,
                 my - wins[idx].y, 0, buttons);
}

static void on_release(int mx, int my, uint32_t buttons)
{
    bool left_up = !(buttons & K_MOUSE_LEFT);

    if (dragging >= 0 && left_up)
        dragging = -1;

    if (resizing >= 0 && left_up) {
        int idx = resizing;
        resizing = -1;
        if (wins[idx].used && !wins[idx].dying) {
            wins[idx].maximized = false;
            wm_resize_window(idx, resize_w, resize_h);
        }
    }

    if (press_grab >= 0) {
        struct window *win = &wins[press_grab];
        if (win->used && !win->dying)
            evq_push(win, KEV_MOUSE_UP, mx - win->x, my - win->y, 0, buttons);
        if (left_up)
            press_grab = -1;
    }
}

static void on_wheel(int mx, int my, uint32_t delta, uint32_t buttons)
{
    int region, idx = hit_test(mx, my, &region);

    if (idx < 0 || region != HIT_CLIENT)
        return;
    struct window *win = &wins[idx];
    if (!win_visible(win))
        return;
    evq_push(win, KEV_MOUSE_WHEEL, mx - win->x, my - win->y, delta, buttons);
}

static void pump_mouse(void)
{
    struct k_event ev;
    struct k_mouse m;

    while (mouse_pop_event(&ev)) {
        switch (ev.type) {
        case KEV_MOUSE_MOVE:
            on_move(ev.x, ev.y, ev.buttons);
            break;
        case KEV_MOUSE_DOWN:
            on_press(ev.x, ev.y, ev.buttons);
            break;
        case KEV_MOUSE_UP:
            on_release(ev.x, ev.y, ev.buttons);
            break;
        case KEV_MOUSE_WHEEL:
            on_wheel(ev.x, ev.y, ev.key, ev.buttons);
            break;
        default:
            break;
        }
    }

    memset(&m, 0, sizeof(m));
    mouse_get(&m);
    if (m.present && (m.x != ptr_x || m.y != ptr_y)) {
        damage(ptr_x, ptr_y, WM_CUR_W, WM_CUR_H);
        ptr_x = m.x;
        ptr_y = m.y;
        damage(ptr_x, ptr_y, WM_CUR_W, WM_CUR_H);
    }
}

static void set_workspace_formation(unsigned mode)
{
    if (mode >= K_WM_FORM_COUNT)
        return;
    ws_formation[current_ws] = (uint8_t)mode;
    apply_formation(current_ws);
    pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_FORM, (uint32_t)current_ws,
               mode, formation_name(mode));
}

/* Route a workspace navigation request through the shared resolve policy.
 * `request` is either a workspace index 0..K_WM_MAX_WORKSPACES-1 or one of
 * the K_WIN_WS_* sentinels (also used by the bind actions BACK/NEXT/PREV).
 * A resolved no-op leaves the current workspace untouched. */
static void workspace_request(uint32_t request)
{
    int target = -1;

    if (request == K_WIN_WS_BACK)
        target = prev_ws;
    else if (request == K_WIN_WS_NEXT)
        target = wm_ws_step(current_ws, 1, K_WM_MAX_WORKSPACES);
    else if (request == K_WIN_WS_PREV)
        target = wm_ws_step(current_ws, -1, K_WM_MAX_WORKSPACES);
    else if (request < K_WM_MAX_WORKSPACES)
        target = (int)request;
    target = wm_ws_resolve(current_ws, prev_ws, target,
                           wm_cfg.ws_auto_back_and_forth != 0);
    if (target >= 0)
        switch_workspace(target);
}

static void dispatch_wm_action(const struct input_event *ev)
{
    uint32_t key = 0;
    uint32_t data = 0;

    switch (ev->action) {
    case K_WM_BIND_ACT_FOCUS_CYCLE:
        focus_next_window();
        return;
    case K_WM_BIND_ACT_FOCUS_PREV:
    case K_WM_BIND_ACT_FOCUS_NEXT:
        focus_direction(ev->action == K_WM_BIND_ACT_FOCUS_NEXT);
        return;
    case K_WM_BIND_ACT_FOCUS_DIR:
        focus_spatial((int)ev->arg);
        return;
    case K_WM_BIND_ACT_MOVE_DIR:
        move_spatial((int)ev->arg);
        return;
    case K_WM_BIND_ACT_CLOSE:
        if (focus >= 0 && wins[focus].used && !wins[focus].dying)
            evq_push(&wins[focus], KEV_CLOSE, 0, 0, 0, 0);
        return;
    case K_WM_BIND_ACT_FORMATION_CYCLE:
        set_workspace_formation((ws_formation[current_ws] + 1) % K_WM_FORM_COUNT);
        return;
    case K_WM_BIND_ACT_FORMATION_SET:
        set_workspace_formation(ev->arg);
        return;
    case K_WM_BIND_ACT_WORKSPACE_SWITCH:
        workspace_request(ev->arg);
        return;
    case K_WM_BIND_ACT_WORKSPACE_BACK:
        workspace_request(K_WIN_WS_BACK);
        return;
    case K_WM_BIND_ACT_WORKSPACE_NEXT:
        workspace_request(K_WIN_WS_NEXT);
        return;
    case K_WM_BIND_ACT_WORKSPACE_PREV:
        workspace_request(K_WIN_WS_PREV);
        return;
    case K_WM_BIND_ACT_WORKSPACE_MOVE:
        move_focused_workspace((int)ev->arg);
        return;
    case K_WM_BIND_ACT_MASTER_INC:
    case K_WM_BIND_ACT_MASTER_DEC:
        master_delta(ev->action == K_WM_BIND_ACT_MASTER_DEC ? -5 : 5);
        return;
    case K_WM_BIND_ACT_SWAP_MASTER:
        if (focus >= 0)
            swap_master_window(focus);
        return;
    case K_WM_BIND_ACT_TOGGLE_FLOAT:
        toggle_floating(focus);
        return;
    case K_WM_BIND_ACT_TOGGLE_FULLSCREEN:
        toggle_fullscreen(focus);
        return;
    case K_WM_BIND_ACT_SCRATCHPAD_MOVE:
        if (focus >= 0)
            scratchpad_move_window(focus);
        return;
    case K_WM_BIND_ACT_SCRATCHPAD_SHOW:
        scratchpad_show_action();
        return;
    case K_WM_BIND_ACT_LAUNCHER:
        key = KEY_LAUNCHER;
        break;
    case K_WM_BIND_ACT_MISSION_CONTROL:
        key = KEY_MISSION;
        break;
    case K_WM_BIND_ACT_RELOAD_CONFIG:
        key = KEY_WM_RELOAD;
        break;
    case K_WM_BIND_ACT_EXEC_TERMINAL:
        key = KEY_WM_TERM;
        break;
    case K_WM_BIND_ACT_EXEC:
        key = KEY_WM_EXEC;
        data = ev->binding;
        break;
    default:
        return;
    }
    route_to_desktop(key, data);
}

/* Keystrokes are only taken from the shared console buffer while the
 * compositor is up AND a window has focus. Anything else and the text
 * console and the shell keep every byte, exactly as without a compositor. */
static void pump_keyboard(void)
{
    for (int i = 0; i < 64; i++) {
        bool focused = (focus >= 0 && wins[focus].used && !wins[focus].dying);
        struct input_event ev;

        if (focused) {
            if (input_tryget_event(&ev) < 0)
                return;
        } else if (input_tryget_wm_action(&ev) < 0) {
            return;
        }
        if (ev.type == INPUT_EVENT_WM_ACTION) {
            dispatch_wm_action(&ev);
            continue;
        }
        if (!focused)
            continue;
        if (focus < 0 || !wins[focus].used || wins[focus].dying)
            continue;
        evq_push(&wins[focus], KEV_KEY, 0, 0, ev.key, 0);
    }
}

/* ------------------------------------------------ allocation / teardown */

/* Clear the PTEs for a mapped run without freeing the page tables; the
 * tables themselves belong to the address space and go away with it. */
static void unmap_run(uint64_t *pml4, uint64_t va, int npages)
{
    for (int i = 0; i < npages; i++) {
        uint64_t a = va + (uint64_t)i * PAGE_SIZE;
        uint64_t *t = pml4;
        int idx[4] = { (int)((a >> 39) & 511), (int)((a >> 30) & 511),
                       (int)((a >> 21) & 511), (int)((a >> 12) & 511) };
        bool ok = true;

        for (int lvl = 0; lvl < 3; lvl++) {
            uint64_t e = t[idx[lvl]];
            if (!(e & PTE_P) || (e & PTE_PS)) {
                ok = false;
                break;
            }
            t = P2V(PTE_ADDR(e));
        }
        if (!ok)
            continue;
        t[idx[3]] = 0;
        invlpg(a);
    }
}

/* True while the address space the window was mapped into is still the one
 * its owner is running on. When the owner has already been torn down its
 * page tables (and with them the pixel frames) are gone, so this is also
 * the test for "are these frames still ours to free". */
static bool owner_space_alive(const struct window *win)
{
    return task_address_space_matches(win->pid, win->pml4);
}

/* Slow half of a destroy: drop the user mapping unless it was already
 * detached for a close fade, return the frames, and free the slot. Never
 * called with the compositor mid-pass. */
static void win_release(struct window *win)
{
    uint64_t f;

    if (win->phys && win->npages > 0 && win->frames_detached) {
        /* A fade-out ghost is pure kernel-owned memory: its user PTEs were
         * cleared up front, so later process teardown cannot reclaim the
         * frames underneath the compositor. */
        pmm_free_contig(win->phys, win->npages);
    } else if (win->phys && win->npages > 0 && owner_space_alive(win)) {
        unmap_run(win->pml4, win->uva, win->npages);
        pmm_free_contig(win->phys, win->npages);
    }
    /* Otherwise vmm_destroy_user() already reclaimed the frames along with
     * the rest of the user half; freeing them again would corrupt the
     * allocator. */

    f = irq_save();
    memset(win, 0, sizeof(*win));
    irq_restore(f);
}

/* Repack the live rectangle after a size change that still fits in the
 * allocation. Rows move toward the front when the stride shrinks and toward
 * the back when it grows; copying in that order (with memmove inside a row)
 * keeps overlapping source rows intact. Areas not inherited from the old
 * image are zeroed, matching a freshly allocated pixel run. */
static void repack_pixels(uint32_t *pix, int old_w, int old_h,
                          int new_w, int new_h)
{
    int copy_w = imin(old_w, new_w);
    int copy_h = imin(old_h, new_h);
    int row;

    if (new_w <= old_w) {
        for (row = 0; row < copy_h; row++)
            memmove(pix + (uint64_t)row * (uint64_t)new_w,
                    pix + (uint64_t)row * (uint64_t)old_w,
                    (size_t)copy_w * sizeof(uint32_t));
    } else {
        for (row = copy_h - 1; row >= 0; row--)
            memmove(pix + (uint64_t)row * (uint64_t)new_w,
                    pix + (uint64_t)row * (uint64_t)old_w,
                    (size_t)copy_w * sizeof(uint32_t));
    }

    for (row = 0; row < copy_h; row++) {
        if (copy_w < new_w)
            memset(pix + (uint64_t)row * (uint64_t)new_w + copy_w, 0,
                   (size_t)(new_w - copy_w) * sizeof(uint32_t));
    }
    for (row = copy_h; row < new_h; row++)
        memset(pix + (uint64_t)row * (uint64_t)new_w, 0,
               (size_t)new_w * sizeof(uint32_t));
}

/* Caller holds wm_lock(). Resize the logical pixel buffer without ever
 * making its user mapping not-present underneath a client that has not yet
 * received KEV_RESIZE. Shrinks (and same-capacity shape changes) reuse the
 * high-water allocation; growth atomically replaces PTEs one at a time while
 * the old frames are still allocated, so every write lands in either the old
 * or the new backing store. */
static int wm_resize_window(int slot, int nw, int nh)
{
    struct window *win;
    struct rect old_bounds, new_bounds;
    uint64_t need, new_phys, old_phys, f;
    uint32_t *new_pix;
    int new_npages, old_npages, copy_w, copy_h;
    bool grow;

    if (slot < 0 || slot >= WM_MAX_WINDOWS)
        return -1;
    win = &wins[slot];
    if (!win->used || win->dying || !win->pix ||
        (win->flags & K_WIN_DESKTOP))
        return -1;
    if (nw < 64 || nw > WM_MAX_W || nh < 48 || nh > WM_MAX_H)
        return -1;
    if (nw == win->w && nh == win->h)
        return 0;

    new_npages = (int)(((uint64_t)nw * (uint64_t)nh * 4 + PAGE_SIZE - 1) /
                       PAGE_SIZE);
    if ((uint64_t)new_npages * PAGE_SIZE > USER_WIN_STRIDE)
        return -1;
    if (!owner_space_alive(win))
        return -1;

    win_bounds(win, &old_bounds);
    old_phys = win->phys;
    old_npages = win->npages;
    grow = new_npages > old_npages;
    copy_w = imin(win->w, nw);
    copy_h = imin(win->h, nh);

    if (grow) {
        need = (uint64_t)new_npages + (uint64_t)new_npages / 512 + 8 +
               WM_PMM_RESERVE;
        if (pmm_free_pages() < need)
            return -1;

        new_phys = pmm_alloc_contig(new_npages);
        new_pix = (uint32_t *)P2V(new_phys);
        for (int row = 0; row < copy_h; row++) {
            memcpy(new_pix + (uint64_t)row * (uint64_t)nw,
                   win->pix + (uint64_t)row * (uint64_t)win->w,
                   (size_t)copy_w * sizeof(uint32_t));
        }

        /* vmm_map_page() replaces an existing leaf with one aligned 64-bit
         * store. Do not unmap first: at every instant each page in the slot
         * is present and backed by either the old or the new run. */
        for (int i = 0; i < new_npages; i++)
            vmm_map_page(win->pml4, win->uva + (uint64_t)i * PAGE_SIZE,
                         new_phys + (uint64_t)i * PAGE_SIZE, PTE_U | PTE_W);
    } else {
        repack_pixels(win->pix, win->w, win->h, nw, nh);
        new_phys = old_phys;
        new_pix = win->pix;
    }

    f = irq_save();
    win->w = nw;
    win->h = nh;
    win->phys = new_phys;
    if (grow)
        win->npages = new_npages;
    win->pix = new_pix;
    bool can_free = !compositing;
    irq_restore(f);

    if (grow && can_free && old_phys && old_npages > 0)
        pmm_free_contig(old_phys, old_npages);

    win_clamp(win);
    win_bounds(win, &new_bounds);
    damage(old_bounds.x, old_bounds.y, old_bounds.w, old_bounds.h);
    damage(new_bounds.x, new_bounds.y, new_bounds.w, new_bounds.h);
    evq_push(win, KEV_RESIZE, nw, nh, 0, 0);
    return 0;
}

/* Fast half: make the window unreachable to clients, focus and input. The
 * caller decides whether to remove it from zord immediately or keep it there
 * as a non-interactive close ghost. Interrupts off. */
static void win_unlink(struct window *win)
{
    int idx = win_index(win);

    win->dying = true;
    window_events[idx].generation++;
    evq_notify(idx);
    if (focus == idx)
        __atomic_store_n(&focus, -1, __ATOMIC_RELEASE);
    if (dragging == idx)
        dragging = -1;
    if (resizing == idx)
        resizing = -1;
    if (press_grab == idx)
        press_grab = -1;
}

static int live_window_count(void)
{
    int n = 0;

    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && !wins[i].dying)
            n++;
    return n;
}

/* Move pixel-frame ownership entirely into the compositor by removing the
 * user mapping while leaving the contiguous PMM allocation intact. This is
 * what makes a deferred close fade memory-safe even if the owner exits and
 * its address space is destroyed before the animation completes. */
static bool detach_window_frames(struct window *win)
{
    if (win->frames_detached)
        return true;
    if (!win->phys || win->npages <= 0 || !owner_space_alive(win))
        return false;
    unmap_run(win->pml4, win->uva, win->npages);
    win->frames_detached = true;
    return true;
}

/* End a fade-out ghost: remove the dead stack entry, invalidate its final
 * rectangle once, and release the detached pixel frames. */
static void finish_close_animation(struct window *win)
{
    struct rect bounds;
    uint64_t f;
    int idx = win_index(win);

    if (!win->used || !win->dying || !win->closing)
        return;
    win_bounds(win, &bounds);
    f = irq_save();
    z_remove(idx);
    irq_restore(f);
    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    win_release(win);
}

/* Close effects are deliberately shorter than open/reflow effects: enough
 * to read as a fade, not long enough to feel like the close request is being
 * ignored. The effect is offered only when the window is currently visible
 * and its frames can be detached from the user address space up front. */
static bool start_close_animation(struct window *win)
{
    uint32_t close_ms;

    if (!wm_cfg.anim_ms || (win->flags & K_WIN_DESKTOP) ||
        !win_visible(win) || !win->pix)
        return false;
    if (!detach_window_frames(win))
        return false;

    close_ms = (wm_cfg.anim_ms * 3U) / 4U;
    if (!close_ms)
        close_ms = 1;
    wm_fx_start(&win->fx, WM_FX_CLOSE, timer_ticks(), anim_ticks(close_ms));
    return true;
}

static void win_destroy(struct window *win)
{
    struct rect bounds;
    char title[24];
    uint32_t wid = win->wid;
    uint32_t pid = (uint32_t)win->pid;
    bool fade, defer;
    uint64_t f;
    int idx = win_index(win);

    strncpy(title, win->title, sizeof(title) - 1);
    title[sizeof(title) - 1] = '\0';
    win_bounds(win, &bounds);

    /* Detachment must happen while the recorded address space is known to
     * be alive. After this point process teardown cannot free the pixel
     * frames behind the compositor's back. */
    fade = start_close_animation(win);

    f = irq_save();
    if (!fade)
        z_remove(idx);
    win_unlink(win);
    if (fade)
        win->closing = true;
    defer = compositing;
    irq_restore(f);

    damage(bounds.x, bounds.y, bounds.w, bounds.h);
    pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_CLOSE, wid, pid, title);

    /* Focus follows the stack: hand it to whatever is now on top. The ghost
     * is dying and therefore cannot receive focus or input during its fade. */
    if (focus < 0)
        set_focus(z_top_focusable());
    apply_formation((int)win->workspace);

    if (!fade && !defer)
        win_release(win);

    if (live_window_count() == 0)
        restore_console = true;
}

static void reap_dying(bool force)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (!wins[i].used || !wins[i].dying)
            continue;
        if (wins[i].closing) {
            if (force)
                finish_close_animation(&wins[i]);
        } else {
            win_release(&wins[i]);
        }
    }
}

/* -------------------------------------------------------- public entry */

void wm_init(void)
{
    memset(wins, 0, sizeof(wins));
    memset(dmg, 0, sizeof(dmg));
    nz = 0;
    ndmg = 0;
    __atomic_store_n(&active, false, __ATOMIC_RELEASE);
    restore_console = false;
    full_repaint = false;
    compositing = false;
    __atomic_store_n(&focus, -1, __ATOMIC_RELEASE);
    current_ws = 0;
    prev_ws = 0;
    wm_theme = wm_theme_default;
    dragging = -1;
    press_grab = -1;
    resizing = -1;
    memset(ws_formation, 0, sizeof(ws_formation));
    memset(ws_cascade_seq, 0, sizeof(ws_cascade_seq));
    tile_front = tile_back = 0;
    wm_scratchpad_reset(&scratch_clock);
    ptr_x = ptr_y = 0;
    tickno = 0;

    kprintf("wm: compositor ready (%d windows max, %dx%d each)\n",
            WM_MAX_WINDOWS, WM_MAX_W, WM_MAX_H);
}

bool wm_active(void)
{
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE);
}

bool wm_keyboard_captured(void)
{
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&focus, __ATOMIC_ACQUIRE) >= 0;
}

void wm_tick(void)
{
    struct rect todo[WM_MAX_DAMAGE];
    int ntodo;
    uint64_t f;

    wm_lock();

    /* Standing down: the text console gets the screen back. Done here, on
     * a kernel thread, rather than inside the syscall that destroyed the
     * last window, because console_init() repaints the whole screen. */
    if (restore_console) {
        f = irq_save();
        restore_console = false;
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        ndmg = 0;
        full_repaint = false;
        irq_restore(f);
        reap_dying(true);
        console_init();
        wm_unlock();
        return;
    }

    if (!active || !fb_present()) {
        wm_unlock();
        return;
    }

    pump_mouse();
    pump_keyboard();
    step_window_animations();

    if (++tickno % WM_HEAL_TICKS == 0)
        damage_all();

    f = irq_save();
    if (full_repaint) {
        full_repaint = false;
        ndmg = 0;
        screen_rect(&todo[0]);
        ntodo = 1;
    } else {
        ntodo = ndmg;
        for (int i = 0; i < ntodo; i++)
            todo[i] = dmg[i];
        ndmg = 0;
    }
    compositing = (ntodo > 0);
    irq_restore(f);

    if (ntodo == 0) {
        reap_dying(false);
        wm_unlock();
        return;
    }

    for (int i = 0; i < ntodo; i++)
        compose_rect(&todo[i]);
    for (int i = 0; i < ntodo; i++)
        fb_flush_rect(todo[i].x, todo[i].y, todo[i].w, todo[i].h);

    compositing = false;
    reap_dying(false);
    wm_unlock();
}

void wm_cleanup_task(int pid)
{
    wm_lock();
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (!wins[i].used || wins[i].pid != pid)
            continue;
        if (!wins[i].dying) {
            win_destroy(&wins[i]);
        } else if (wins[i].closing && !wins[i].frames_detached) {
            /* This should be unreachable because close ghosts detach before
             * becoming visible, but never let a cosmetic path outlive the
             * address-space ownership rule it depends on. */
            finish_close_animation(&wins[i]);
        }
        /* Detached close ghosts are kernel-owned until their few remaining
         * frames complete; vmm_destroy_user() can no longer reclaim them. */
    }
    wm_unlock();
}

/* ------------------------------------------------------------ syscalls */

/* Never trust a wid: bounds-check it, require the slot to be live, and
 * require the caller to be the process that created it. */
/* The process-visible id for a new window: its slot, unless the process
 * already holds that id through a window resumed from the Hangar. */
static uint32_t owner_free_uwid(int pid, uint32_t slot)
{
    for (uint32_t cand = slot; cand < slot + WM_MAX_WINDOWS; cand++) {
        uint32_t u = cand % WM_MAX_WINDOWS;
        bool taken = false;
        for (int i = 0; i < WM_MAX_WINDOWS; i++)
            if ((uint32_t)i != slot && wins[i].used && wins[i].pid == pid &&
                wins[i].uwid == u)
                taken = true;
        if (!taken)
            return u;
    }
    return slot;
}

static struct window *win_lookup(uint64_t wid)
{
    struct window *win;

    if (wid >= WM_MAX_WINDOWS)
        return NULL;
    if (!current)
        return NULL;
    win = &wins[wid];
    if (win->used && !win->dying && win->pix &&
        win->pid == current->pid && win->uwid == wid)
        return win;
    /* A window resumed from the Hangar keeps the id its process knew,
     * which need not be the slot it landed in. */
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        win = &wins[i];
        if (win->used && !win->dying && win->pix &&
            win->pid == current->pid && win->uwid == wid)
            return win;
    }
    return NULL;
}

static void sanitize_title(char *dst, const char *src)
{
    int i;

    for (i = 0; i < 63 && src[i]; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
    }
    dst[i] = '\0';
}

/* Caller holds wm_lock(). When a desktop shell for this uid exists it owns
 * focus policy and explicitly focuses new clients after applying wm.conf
 * rules. Without a shell (serial/kiosk-style use), preserve the traditional
 * focus-on-open behavior in the compositor. */
static bool uid_has_desktop(uint32_t uid)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && !wins[i].dying &&
            (wins[i].flags & K_WIN_DESKTOP) && wins[i].uid == uid)
            return true;
    return false;
}

long wm_sys_create(uint64_t ureq, uint64_t uout)
{
    struct k_wincreate req;
    struct k_wininfo info;
    struct k_mouse pointer;
    struct window *win = NULL;
    struct rect frame;
    uint32_t w, h;
    uint64_t need, phys, f;
    int npages, slot = -1;

    if (!fb_present())
        return -1;
    if (!current)
        return -1;
    if (copy_from_user(&req, (const void *)ureq, sizeof(req)) < 0)
        return -1;
    if (req.flags & ~(uint32_t)(K_WIN_NODECOR | K_WIN_DESKTOP | K_WIN_OVERLAY))
        return -1;
    if ((req.flags & K_WIN_OVERLAY) &&
        (!(req.flags & K_WIN_NODECOR) || (req.flags & K_WIN_DESKTOP)))
        return -1;
    if (!user_range_ok((const void *)uout, sizeof(info)))
        return -1;

    w = req.width;
    h = req.height;

    if (req.flags & K_WIN_DESKTOP) {
        /* The background layer is granted the screen, capped at the
         * compositor's per-window ceiling; k_wininfo reports what it got. */
        w = fb_width();
        h = fb_height();
        if (w > WM_MAX_W)
            w = WM_MAX_W;
        if (h > WM_MAX_H)
            h = WM_MAX_H;
    }
    if (w == 0 || h == 0 || w > WM_MAX_W || h > WM_MAX_H)
        return -1;

    npages = (int)(((uint64_t)w * h * 4 + PAGE_SIZE - 1) / PAGE_SIZE);
    if ((uint64_t)npages * PAGE_SIZE > USER_WIN_STRIDE)
        return -1;

    /* pmm_alloc_contig() and vmm_map_page() panic when memory runs out, so
     * refuse the window instead of taking the machine down with it. The
     * slack covers the page tables the mapping will need. */
    need = (uint64_t)npages + (uint64_t)npages / 512 + 8 + WM_PMM_RESERVE;
    if (pmm_free_pages() < need)
        return -1;

    wm_lock();

    if (req.flags & K_WIN_DESKTOP) {
        for (int i = 0; i < WM_MAX_WINDOWS; i++) {
            if (wins[i].used && !wins[i].dying &&
                (wins[i].flags & K_WIN_DESKTOP)) {
                wm_unlock();
                return -1;
            }
        }
    }

    /* Reserve the slot before the slow work so two concurrent creates
     * cannot land on the same wid (and the same user address). */
    f = irq_save();
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (!wins[i].used) {
            slot = i;
            memset(&wins[i], 0, sizeof(wins[i]));
            wins[i].used = true;
            wins[i].wid = (uint32_t)i;
            wins[i].pid = current->pid;
            wins[i].uid = current->uid;
            wins[i].uwid = owner_free_uwid(current->pid, (uint32_t)i);
            break;
        }
    }
    irq_restore(f);
    if (slot < 0) {
        wm_unlock();
        return -1;
    }

    win = &wins[slot];
    win->pml4 = current->pml4;
    win->w = (int)w;
    win->h = (int)h;
    win->flags = req.flags;
    win->npages = npages;
    win->uva = USER_WIN_BASE + (uint64_t)win->uwid * USER_WIN_STRIDE;
    win->x = req.x;
    win->y = req.y;

    /* In FREE formation the application x/y is a base hint, not a promise
     * that every instance may stack on top of the previous one. Ordinary
     * decorated windows receive a bounded diagonal cascade slot; shell
     * surfaces (NODECOR/DESKTOP) keep exact coordinates, and tiling
     * formations immediately supersede this placement in apply_formation(). */
    if (win_decorated(win) && ws_formation[current_ws] == K_WM_FORM_FREE) {
        unsigned sequence = ws_cascade_seq[current_ws]++;

        wm_formation_free_place((int)fb_width(), (int)fb_height(),
                                (int)wm_cfg.bottom_inset, win_title_h(win),
                                win_border_w(win), req.x, req.y,
                                win->w, win->h, sequence,
                                &win->x, &win->y);
    }
    sanitize_title(win->title, req.title);
    win_clamp(win);
    win->orig_x = win->x;
    win->orig_y = win->y;
    win->orig_w = win->w;
    win->orig_h = win->h;
    win->cur_x = win->x;
    win->cur_y = win->y;
    win->maximized = false;
    win->pinned = false;
    win->workspace = (uint8_t)current_ws;
    tile_attach(win);

    phys = pmm_alloc_contig(npages);
    for (int i = 0; i < npages; i++)
        vmm_map_page(win->pml4, win->uva + (uint64_t)i * PAGE_SIZE,
                     phys + (uint64_t)i * PAGE_SIZE, PTE_U | PTE_W);

    win->phys = phys;
    win->pix = (uint32_t *)P2V(phys);

    info.wid = win->uwid;
    info.width = w;
    info.height = h;
    info.buffer = win->uva;
    if (copy_to_user((void *)uout, &info, sizeof(info)) < 0) {
        f = irq_save();
        win_unlink(win);
        irq_restore(f);
        win_release(win);
        wm_unlock();
        return -1;
    }

    /* First window: take the framebuffer over from the boot console. */
    memset(&pointer, 0, sizeof(pointer));
    mouse_get(&pointer);

    f = irq_save();
    if (!active) {
        __atomic_store_n(&active, true, __ATOMIC_RELEASE);
        ndmg = 0;
        full_repaint = true;
        ptr_x = pointer.x;
        ptr_y = pointer.y;
    }
    z_insert(slot);
    irq_restore(f);

    start_open_animation(win);
    pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_OPEN, win->wid,
                  (uint32_t)win->pid, win->title);
    if (!uid_has_desktop(win->uid))
        set_focus(slot);
    win_bounds(win, &frame);
    damage(frame.x, frame.y, frame.w, frame.h);
    apply_formation(win->workspace);
    wm_unlock();
    return 0;
}

long wm_sys_destroy(uint64_t wid)
{
    wm_lock();
    struct window *win = win_lookup(wid);

    if (!win) {
        wm_unlock();
        return -1;
    }
    win_destroy(win);
    wm_unlock();
    return 0;
}

long wm_sys_flush(uint64_t wid)
{
    wm_lock();
    struct window *win = win_lookup(wid);

    if (!win) {
        wm_unlock();
        return -1;
    }
    damage(win_draw_x(win), win_draw_y(win), win->w, win->h);
    wm_unlock();
    return 0;
}

long wm_sys_event(uint64_t wid, uint64_t uevent, uint64_t timeout_ms)
{
    struct k_event ev;
    if (!user_range_ok((const void *)uevent, sizeof(ev)))
        return -1;

    if (timeout_ms > (1ULL << 40))
        timeout_ms = 1ULL << 40;
    uint64_t ticks = (timeout_ms * TIMER_HZ) / 1000;
    if (timeout_ms && !ticks)
        ticks = 1;

    wm_lock();
    struct window *win = win_lookup(wid);
    if (!win) {
        wm_unlock();
        return -1;
    }
    uint64_t generation = window_events[wid].generation;
    uint64_t deadline = timer_ticks() + ticks;
    for (;;) {
        if (!win || window_events[wid].generation != generation) {
            wm_unlock();
            return -1;
        }

        if (evq_pop(win, &ev)) {
            wm_unlock();
            if (copy_to_user((void *)uevent, &ev, sizeof(ev)) < 0)
                return -1;
            return 1;
        }
        if (timeout_ms == 0 || timer_ticks() >= deadline) {
            wm_unlock();
            return 0;
        }

        /* A publisher must take the handoff lock to notify, so it cannot
         * miss us between dropping the manager mutex and parking. */
        uint64_t f = spin_lock_irqsave(&window_event_lock);
        wm_unlock();
        if (task_event_wait_locked(&window_events[wid].channel, 1, deadline,
                                   &window_event_lock, f) < 0)
            return 0;
        /* A pending kill or park is only acted on when the task leaves a
         * syscall, so a woken wait must not loop back to sleep on it. */
        if (current->kill_pending || current->park_state)
            return 0;
        wm_lock();
        win = win_lookup(wid);
    }
}

long wm_sys_move(uint64_t wid, int x, int y)
{
    wm_lock();
    struct window *win = win_lookup(wid);

    if (!win) {
        wm_unlock();
        return -1;
    }
    if (win->flags & K_WIN_DESKTOP) {
        wm_unlock();
        return -1;                    /* the background layer does not move */
    }
    move_window(win_index(win), x, y);
    wm_unlock();
    return 0;
}

/* A desktop window is the capability for shell policy operations. Keeping
 * this check inside the compositor means an ordinary GUI program cannot list
 * or manipulate its neighbours merely by guessing their small window ids. */
static bool caller_is_desktop(void)
{
    if (!current)
        return false;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && !wins[i].dying &&
            wins[i].pid == current->pid &&
            (wins[i].flags & K_WIN_DESKTOP))
            return true;
    return false;
}

/* Shell-control policy: the desktop itself, root, or a same-user WM-capable
 * utility such as kctl may adjust shared window-manager policy. */
static bool caller_can_wm_policy(void)
{
    if (!current)
        return false;
    if (current->uid == 0 || caller_is_desktop())
        return true;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && !wins[i].dying &&
            (wins[i].flags & K_WIN_DESKTOP) && wins[i].uid == current->uid)
            return true;
    return false;
}

long wm_sys_list(uint64_t index, uint64_t uout)
{
    struct k_winsummary out;
    uint64_t seen = 0;

    if (!user_range_ok((const void *)uout, sizeof(out)) || !current)
        return -1;

    wm_lock();
    for (int zi = nz - 1; zi >= 0; zi--) {
        struct window *win = &wins[zord[zi]];

        /* Panels and the desktop's launcher popup are shell surfaces, not
         * tasks. Only decorated application windows belong in the dock. */
        if (!win->used || win->dying ||
            (win->flags & (K_WIN_DESKTOP | K_WIN_NODECOR)) ||
            (win->uid != current->uid && current->uid != 0))
            continue;
        if (seen++ != index)
            continue;

        memset(&out, 0, sizeof(out));
        out.wid = win->wid;
        out.pid = win->pid;
        out.x = win->x;
        out.y = win->y;
        out.width = (uint32_t)win->w;
        out.height = (uint32_t)win->h;
        out.flags = win->flags;
        if (focus == win_index(win))
            out.state |= K_WIN_STATE_FOCUSED;
        if (win->minimized)
            out.state |= K_WIN_STATE_MINIMIZED;
        if (win->pinned)
            out.state |= K_WIN_STATE_PINNED;
        if (win->maximized)
            out.state |= K_WIN_STATE_MAXIMIZED;
        if (win->floating)
            out.state |= K_WIN_STATE_FLOATING;
        if (win->scratchpad)
            out.state |= K_WIN_STATE_SCRATCHPAD;
        if (win->scratchpad_shown)
            out.state |= K_WIN_STATE_SCRATCHPAD_SHOWN;
        out.state |= ((uint32_t)(win->workspace & K_WIN_STATE_WS_MASK)
                      << K_WIN_STATE_WS_SHIFT);
        out.state |= ((uint32_t)(current_ws & K_WIN_STATE_WS_MASK)
                      << K_WIN_STATE_ACTIVE_WS_SHIFT);
        out.state |= ((uint32_t)(ws_formation[current_ws] & K_WIN_STATE_FORM_MASK)
                      << K_WIN_STATE_FORM_SHIFT);
        strncpy(out.title, win->title, sizeof(out.title) - 1);
        wm_unlock();
        return copy_to_user((void *)uout, &out, sizeof(out)) < 0 ? -1 : 0;
    }
    wm_unlock();
    return -1;
}

static void sync_window_visibility(int idx)
{
    struct window *win = &wins[idx];
    struct rect bounds;

    if (!win->pinned && (int)win->workspace != current_ws &&
        win->scratchpad_shown)
        scratchpad_hide_window(idx, false, false);
    if (!win->minimized) {
        win_bounds(win, &bounds);
        damage(bounds.x, bounds.y, bounds.w, bounds.h);
    }
    if (!win->pinned && (int)win->workspace != current_ws) {
        if (dragging == idx)
            dragging = -1;
        if (press_grab == idx)
            press_grab = -1;
        if (focus == idx)
            set_focus(z_top_focusable());
    }
}

long wm_sys_ctl(uint64_t wid, uint64_t action)
{
    struct window *win;
    int idx;

    wm_lock();
    if (!current) {
        wm_unlock();
        return -1;
    }
    if (action == K_WIN_CTL_SWITCH_WS) {
        bool nav = wid < K_WM_MAX_WORKSPACES || wid == K_WIN_WS_BACK ||
                   wid == K_WIN_WS_NEXT || wid == K_WIN_WS_PREV;
        if (!nav || (!caller_can_wm_policy() && !wm_active())) {
            wm_unlock();
            return -1;
        }
        workspace_request((uint32_t)wid);
        wm_unlock();
        return 0;
    }
    if ((action & 0xFFU) == K_WIN_CTL_SET_FORMATION ||
        (action & 0xFFU) == K_WIN_CTL_CYCLE_FORMATION) {
        unsigned ws, mode;
        if (wid >= K_WM_MAX_WORKSPACES ||
            !caller_can_wm_policy()) {
            wm_unlock();
            return -1;
        }
        ws = (unsigned)wid;
        if ((action & 0xFFU) == K_WIN_CTL_SET_FORMATION)
            mode = (unsigned)(action >> 8);
        else
            mode = (ws_formation[ws] + 1) % K_WM_FORM_COUNT;
        if (mode >= K_WM_FORM_COUNT) {
            wm_unlock();
            return -1;
        }
        ws_formation[ws] = (uint8_t)mode;
        if ((int)ws == current_ws)
            apply_formation((int)ws);
        pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_FORM, ws, mode,
                   formation_name(mode));
        wm_unlock();
        return 0;
    }
    if ((action == K_WIN_CTL_FOCUS_DIR || action == K_WIN_CTL_FOCUS_SPATIAL ||
         action == K_WIN_CTL_MOVE_SPATIAL || action == K_WIN_CTL_MASTER_DELTA ||
         ((action == K_WIN_CTL_SWAP_MASTER ||
           action == K_WIN_CTL_TOGGLE_FLOAT ||
           action == K_WIN_CTL_TOGGLE_FULLSCREEN) && wid == 0xFFFFFFFFU)) &&
        !caller_can_wm_policy()) {
        wm_unlock();
        return -1;
    }
    if (action == K_WIN_CTL_FOCUS_DIR) {
        if (wid > 1) {
            wm_unlock();
            return -1;
        }
        focus_direction((int)wid == 0);
        wm_unlock();
        return 0;
    }
    if (action == K_WIN_CTL_FOCUS_SPATIAL || action == K_WIN_CTL_MOVE_SPATIAL) {
        if (wid > K_WIN_DIR_DOWN) {
            wm_unlock();
            return -1;
        }
        if (action == K_WIN_CTL_FOCUS_SPATIAL)
            focus_spatial((int)wid);
        else
            move_spatial((int)wid);
        wm_unlock();
        return 0;
    }
    if (action == K_WIN_CTL_MASTER_DELTA) {
        master_delta((int)(int32_t)(uint32_t)wid);
        wm_unlock();
        return 0;
    }
    if ((action == K_WIN_CTL_SWAP_MASTER || action == K_WIN_CTL_TOGGLE_FLOAT ||
         action == K_WIN_CTL_TOGGLE_FULLSCREEN) && wid == 0xFFFFFFFFU) {
        if (focus < 0) {
            wm_unlock();
            return -1;
        }
        if (action == K_WIN_CTL_SWAP_MASTER) {
            swap_master_window(focus);
        } else if (action == K_WIN_CTL_TOGGLE_FLOAT) {
            toggle_floating(focus);
        } else {
            toggle_fullscreen(focus);
        }
        wm_unlock();
        return 0;
    }
    if (wid >= WM_MAX_WINDOWS) {
        wm_unlock();
        return -1;
    }
    win = &wins[wid];
    if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP) ||
        (win->uid != current->uid && current->uid != 0)) {
        wm_unlock();
        return -1;
    }
    idx = win_index(win);

    if ((action & 0xFFU) == K_WIN_CTL_MOVE_WS) {
        uint64_t ws = action >> 8;
        if (ws >= K_WM_MAX_WORKSPACES) {
            wm_unlock();
            return -1;
        }
        win->workspace = (uint8_t)ws;
        tile_attach(win);
        sync_window_visibility(idx);
        apply_formation((int)ws);
        apply_formation(current_ws);
        wm_unlock();
        return 0;
    }

    if ((action & 0xFFU) == K_WIN_CTL_SET_SIZE) {
        unsigned nw = (unsigned)((action >> 8) & 0xFFFU);
        unsigned nh = (unsigned)((action >> 20) & 0xFFFU);
        long rc = wm_resize_window(idx, (int)nw, (int)nh);

        if (rc == 0) {
            win->maximized = false;
            win->fullscreen = false;
            if (!win->floating)
                apply_formation((int)win->workspace);
        }
        wm_unlock();
        return rc;
    }

    switch (action) {
    case K_WIN_CTL_FOCUS:
    case K_WIN_CTL_RESTORE:
        restore_window(idx, true);
        break;
    case K_WIN_CTL_MINIMIZE:
        minimize_window(idx);
        break;
    case K_WIN_CTL_CLOSE:
        evq_push(win, KEV_CLOSE, 0, 0, 0, 0);
        break;
    case K_WIN_CTL_MAXIMIZE:
        if (win->minimized)
            restore_window(idx, true);
        if (toggle_maximize(idx) < 0) {
            wm_unlock();
            return -1;
        }
        break;
    case K_WIN_CTL_TOGGLE_PIN:
        win->pinned = !win->pinned;
        sync_window_visibility(idx);
        break;
    case K_WIN_CTL_SWAP_MASTER:
        swap_master_window(idx);
        break;
    case K_WIN_CTL_TOGGLE_FLOAT:
        toggle_floating(idx);
        break;
    case K_WIN_CTL_CENTER:
        center_window(idx);
        break;
    case K_WIN_CTL_TOGGLE_FULLSCREEN:
        toggle_fullscreen(idx);
        break;
    default:
        wm_unlock();
        return -1;
    }
    wm_unlock();
    return 0;
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

long wm_sys_config(uint64_t op, uint64_t ucfg)
{
    struct k_wm_config cfg;
    unsigned oldform;
    uint32_t oldscale;

    if (!current)
        return -1;

    if (op == K_WM_CFG_BIND_GET || op == K_WM_CFG_BIND_SET) {
        struct k_wm_bind_table table, clean;
        bool allowed;

        if (!user_range_ok((const void *)ucfg, sizeof(table)))
            return -1;
        if (op == K_WM_CFG_BIND_GET) {
            wm_bindings_get(&table);
            return copy_to_user((void *)ucfg, &table, sizeof(table)) < 0 ? -1 : 0;
        }
        wm_lock();
        allowed = caller_can_wm_policy();
        wm_unlock();
        if (!allowed)
            return -1;
        if (copy_from_user(&table, (const void *)ucfg, sizeof(table)) < 0)
            return -1;
        if (wm_bind_table_sanitize(&table, &clean) < 0)
            return -1;
        wm_bindings_set(&clean);
        pulse_emit(K_TOPIC_WIN, K_PULSE_WM_CONFIG, 0, clean.count, "wm binds");
        return 0;
    }

    if (op == K_WM_CFG_WS_GET) {
        struct k_wm_ws_info snap;

        if (!user_range_ok((const void *)ucfg, sizeof(snap)))
            return -1;
        memset(&snap, 0, sizeof(snap));
        wm_lock();
        snap.active = (uint32_t)current_ws;
        snap.previous = (uint32_t)prev_ws;
        for (int i = 0; i < K_WM_MAX_WORKSPACES; i++)
            snap.formation[i] = ws_formation[i];
        for (int i = 0; i < WM_MAX_WINDOWS; i++) {
            struct window *win = &wins[i];

            if (!win->used || win->dying || !win_decorated(win) ||
                win->pinned || win->workspace >= K_WM_MAX_WORKSPACES ||
                win_scratchpad_hidden(win))
                continue;
            snap.windows[win->workspace]++;
        }
        wm_unlock();
        return copy_to_user((void *)ucfg, &snap, sizeof(snap)) < 0 ? -1 : 0;
    }

    if (!user_range_ok((const void *)ucfg, sizeof(cfg)))
        return -1;

    wm_lock();
    if (op == K_WM_CFG_GET) {
        cfg = wm_cfg;
        wm_unlock();
        return copy_to_user((void *)ucfg, &cfg, sizeof(cfg)) < 0 ? -1 : 0;
    }
    if (op != K_WM_CFG_SET) {
        wm_unlock();
        return -1;
    }
    if (!caller_can_wm_policy()) {
        wm_unlock();
        return -1;
    }
    if (copy_from_user(&cfg, (const void *)ucfg, sizeof(cfg)) < 0) {
        wm_unlock();
        return -1;
    }
    if (cfg.default_formation >= K_WM_FORM_COUNT ||
        cfg.titlebar_mode > K_WM_TITLE_NONE) {
        wm_unlock();
        return -1;
    }

    oldform = wm_cfg.default_formation;
    oldscale = wm_ui_scale_normalize(wm_cfg.font_scale);
    cfg.font_scale = wm_ui_scale_normalize(cfg.font_scale);
    cfg.gaps_inner = clamp_u32(cfg.gaps_inner, 0, 64);
    cfg.gaps_outer = clamp_u32(cfg.gaps_outer, 0, 64);
    cfg.border_width = clamp_u32(cfg.border_width, 0, 8);
    cfg.corner_radius = clamp_u32(cfg.corner_radius, 0, 32);
    cfg.anim_ms = clamp_u32(cfg.anim_ms, 0, 1000);
    cfg.master_ratio_pct = clamp_u32(cfg.master_ratio_pct, 35, 80);
    cfg.focus_follows_mouse = cfg.focus_follows_mouse != 0;
    cfg.hide_dock = cfg.hide_dock != 0;
    cfg.ws_auto_back_and_forth = cfg.ws_auto_back_and_forth != 0;
    cfg.new_window_stack = cfg.new_window_stack != 0;
    cfg.top_inset = clamp_u32(cfg.top_inset, 0, 240);
    cfg.bottom_inset = clamp_u32(cfg.bottom_inset, 0, 240);
    wm_cfg = cfg;

    if (oldform != cfg.default_formation) {
        ws_formation[current_ws] = (uint8_t)cfg.default_formation;
        pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_FORM, (uint32_t)current_ws,
                   cfg.default_formation,
                   formation_name(cfg.default_formation));
    }
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && wins[i].dying && wins[i].closing)
            finish_close_animation(&wins[i]);
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (wins[i].used && !wins[i].dying) {
            /* Configuration reloads cancel effects atomically. A restore in
             * flight must complete logically rather than leave the window in
             * the input-proof minimized state whose effect was just removed. */
            if (wins[i].minimized && wins[i].fx.kind == WM_FX_RESTORE)
                wins[i].minimized = false;
            wins[i].anim_active = false;
            wins[i].cur_x = wins[i].x;
            wins[i].cur_y = wins[i].y;
            wins[i].fx.kind = WM_FX_NONE;
            wins[i].fx.alpha = 255;
            wins[i].fx_focus_on_done = false;
            wins[i].scratch_fade = false;
        }
    }

    if (oldscale != cfg.font_scale) {
        /* Decorations scale around the client surface: x/y/w/h remain the
         * same for ordinary windows and only the frame extents change.
         * Maximized windows are the exception because maximization is itself
         * a layout contract, so re-solve that contract against the new title
         * height.  Everything is then re-clamped and tiling formations are
         * re-run below; animation/effect endpoints have already been cancelled
         * above, so no stale pre-scale geometry can be retained. */
        for (int i = 0; i < WM_MAX_WINDOWS; i++) {
            struct window *win = &wins[i];

            if (!win->used || win->dying || (win->flags & K_WIN_DESKTOP))
                continue;
            if (win->maximized && !win->fullscreen) {
                int wx, wy, ww, wh;

                maximized_client_geometry(win, &wx, &wy, &ww, &wh);
                if (wm_resize_window(i, ww, wh) == 0) {
                    win->x = wx;
                    win->y = wy;
                    win->cur_x = wx;
                    win->cur_y = wy;
                }
            } else {
                win_clamp(win);
                win->cur_x = win->x;
                win->cur_y = win->y;
            }
        }
    }
    apply_formation(current_ws);
    damage_all();
    wm_unlock();
    pulse_emit(K_TOPIC_WIN, K_PULSE_WM_CONFIG, 0, cfg.default_formation,
               "wm config");
    return 0;
}

long wm_sys_theme(uint64_t utheme)
{
    struct k_wm_theme t;
    uint32_t uid;

    if (!current)
        return -1;
    if (copy_from_user(&t, (const void *)utheme, sizeof(t)) < 0)
        return -1;

    wm_lock();
    if (!caller_is_desktop() && current->uid != 0) {
        wm_unlock();
        return -1;
    }
    wm_theme = t;
    damage_all();
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (wins[i].used && !wins[i].dying)
            evq_push(&wins[i], KEV_THEME, 0, 0, 0, 0);
    }
    uid = current->uid;
    wm_unlock();

    pulse_emit(K_TOPIC_THEME, K_PULSE_THEME_SET, uid, 0, "theme");
    return 0;
}

long wm_sys_resize(uint64_t wid, uint64_t w, uint64_t h)
{
    long rc;

    if (w < 64 || w > WM_MAX_W || h < 48 || h > WM_MAX_H)
        return -1;

    wm_lock();
    struct window *win = win_lookup(wid);
    if (!win) {
        wm_unlock();
        return -1;
    }
    rc = wm_resize_window(win_index(win), (int)w, (int)h);
    wm_unlock();
    return rc;
}

/* ------------------------------------------------------------- Hangar */

int wm_hangar_window(int pid, int index, struct hangar_win *meta,
                     const uint32_t **pix)
{
    int seen = 0, rc = 0;

    wm_lock();
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        struct window *win = &wins[i];
        if (!win->used || win->dying || win->pid != pid || !win->pix)
            continue;
        if (win->flags & K_WIN_DESKTOP) {
            rc = -1;
            break;
        }
        if (seen++ != index)
            continue;
        memset(meta, 0, sizeof(*meta));
        meta->uwid = win->uwid;
        meta->flags = win->flags;
        meta->x = win->x;
        meta->y = win->y;
        meta->w = win->w;
        meta->h = win->h;
        meta->orig_x = win->orig_x;
        meta->orig_y = win->orig_y;
        meta->orig_w = win->orig_w;
        meta->orig_h = win->orig_h;
        meta->minimized = win->minimized;
        meta->maximized = win->maximized;
        meta->pinned = win->pinned;
        meta->workspace = win->workspace;
        memcpy(meta->title, win->title, sizeof(meta->title));
        meta->title[sizeof(meta->title) - 1] = '\0';
        *pix = win->pix;
        rc = 1;
        break;
    }
    wm_unlock();
    return rc;
}

int wm_hangar_count(int pid)
{
    int n = 0;

    wm_lock();
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && !wins[i].dying && wins[i].pid == pid)
            n++;
    wm_unlock();
    return n;
}

uint32_t *wm_hangar_restore(const struct hangar_win *meta, int *slot_out)
{
    struct window *win;
    uint64_t need, phys, f;
    int npages, slot = -1;

    if (!fb_present() || !current || meta->uwid >= WM_MAX_WINDOWS ||
        meta->w <= 0 || meta->h <= 0 || meta->w > WM_MAX_W ||
        meta->h > WM_MAX_H)
        return NULL;
    npages = (int)(((uint64_t)meta->w * (uint64_t)meta->h * 4 + PAGE_SIZE - 1)
                   / PAGE_SIZE);
    need = (uint64_t)npages + (uint64_t)npages / 512 + 8 + WM_PMM_RESERVE;
    if (pmm_free_pages() < need)
        return NULL;

    wm_lock();
    f = irq_save();
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (!wins[i].used) {
            slot = i;
            memset(&wins[i], 0, sizeof(wins[i]));
            wins[i].used = true;
            wins[i].wid = (uint32_t)i;
            wins[i].pid = current->pid;
            wins[i].uid = current->uid;
            wins[i].uwid = meta->uwid;
            break;
        }
    }
    irq_restore(f);
    if (slot < 0) {
        wm_unlock();
        return NULL;
    }
    win = &wins[slot];
    win->pml4 = current->pml4;
    win->w = meta->w;
    win->h = meta->h;
    win->flags = meta->flags & K_WIN_NODECOR;
    win->npages = npages;
    win->uva = USER_WIN_BASE + (uint64_t)meta->uwid * USER_WIN_STRIDE;
    win->x = meta->x;
    win->y = meta->y;
    sanitize_title(win->title, meta->title);
    win_clamp(win);
    win->orig_x = meta->orig_x;
    win->orig_y = meta->orig_y;
    win->orig_w = meta->orig_w;
    win->orig_h = meta->orig_h;
    win->maximized = meta->maximized;
    win->pinned = meta->pinned;
    win->cur_x = win->x;
    win->cur_y = win->y;
    win->workspace = meta->workspace < K_WM_MAX_WORKSPACES
                   ? meta->workspace : (uint8_t)current_ws;
    tile_attach(win);

    phys = pmm_alloc_contig(npages);
    for (int i = 0; i < npages; i++)
        vmm_map_page(win->pml4, win->uva + (uint64_t)i * PAGE_SIZE,
                     phys + (uint64_t)i * PAGE_SIZE, PTE_U | PTE_W);
    win->phys = phys;
    win->pix = (uint32_t *)P2V(phys);
    memset(win->pix, 0, (size_t)npages * PAGE_SIZE);
    wm_unlock();
    *slot_out = slot;
    return win->pix;
}

void wm_hangar_show(int slot, bool minimized)
{
    struct k_mouse pointer;
    struct rect frame;
    struct window *win;
    uint64_t f;

    if (slot < 0 || slot >= WM_MAX_WINDOWS)
        return;
    memset(&pointer, 0, sizeof(pointer));
    mouse_get(&pointer);

    wm_lock();
    win = &wins[slot];
    if (!win->used || win->dying || !current || win->pid != current->pid) {
        wm_unlock();
        return;
    }
    f = irq_save();
    if (!active) {
        __atomic_store_n(&active, true, __ATOMIC_RELEASE);
        ndmg = 0;
        full_repaint = true;
        ptr_x = pointer.x;
        ptr_y = pointer.y;
    }
    z_insert(slot);
    irq_restore(f);
    if (!minimized)
        start_open_animation(win);
    pulse_emit(K_TOPIC_WIN, K_PULSE_WIN_OPEN, win->wid,
               (uint32_t)win->pid, win->title);
    sync_window_visibility(slot);
    if (minimized) {
        minimize_window(slot);
        /* Restoring a parked-but-minimized window is state reconstruction,
         * not a user minimize action. Cancel the cosmetic collapse inside
         * the same lock hold so no frame ever flashes a window that was
         * never visible. */
        win->anim_active = false;
        win->cur_x = win->x;
        win->cur_y = win->y;
        win->fx.kind = WM_FX_NONE;
        win->fx.alpha = 255;
        win->fx_focus_on_done = false;
    } else if (win->workspace == current_ws || win->pinned)
        set_focus(slot);
    win_bounds(win, &frame);
    damage(frame.x, frame.y, frame.w, frame.h);
    evq_push(win, KEV_THEME, 0, 0, 0, 0);
    wm_unlock();
}
