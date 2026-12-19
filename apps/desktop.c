/* desktop.c - the KestrelOS Avionics desktop environment.
 *
 * Full-screen K_WIN_DESKTOP shell owning the wallpaper, Top Telemetry Panel
 * (Perch trigger, Wind-Hover Workspaces 1..4, active-workspace task pills,
 * Talon Shelf badge, live CPU/RAM sparklines, network & clock), bottom
 * quick-launch dock, toast notifications, and undecorated overlay popups for
 * Kestrel Perch, Talon Visual Shelf, and Quick Settings.
 */

#include <kestrel.h>
#include <mission.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wmkeys.h>

#include "gui.h"

#define TOP_H          34
#define DOCK_H_FULL    60
#define DOCK_H_COMPACT 50
#define MAX_CHILDREN   32
#define MAX_TASKS      16
#define SPARK_SAMPLES  24

#define LAUNCH_W       660
#define LAUNCH_H       480
#define TALON_W        476
#define TALON_H        496
#define QUICK_W        396
#define QUICK_H        452
#define HANGAR_W       760
#define HANGAR_H       468

#define CALC_LONG_MAX  __LONG_MAX__
#define CALC_LONG_MIN  (-__LONG_MAX__ - 1L)

/* Shell chrome derives from the scaled UI body face.  At the normal tier
 * these formulas reproduce the historical 34 px top panel and 50/60 px
 * dock; larger font tiers enlarge hit targets instead of clipping text. */
static int shell_top_h(void)
{
    return gui_ui_font_h() + 18;
}

static int shell_small_h(void)
{
    return font_get_ui(FONT_SMALL, FONT_REGULAR, FONT_ROMAN)->h;
}

static int shell_small_w(void)
{
    return font_get_ui(FONT_SMALL, FONT_REGULAR, FONT_ROMAN)->w;
}

static int shell_dock_item_h(int compact)
{
    return gui_ui_font_h() + (compact ? 20 : 28);
}

static int shell_text_center_y(int y, int h, int fh)
{
    return y + (h - fh) / 2;
}

enum popup_kind {
    POP_NONE = 0,
    POP_LAUNCHER,
    POP_TALON,
    POP_QUICK,
    POP_BRIEF,
    POP_HANGAR
};

struct app_entry {
    const char *name;
    const char *desc;
    const char *path;
    const char *arg;
    enum gui_icon icon;
    uint32_t color;
    int enabled;
    int pinned_dock;
};

static struct app_entry apps[] = {
    { "Sight", "Kernel, proc & IPC inspector", "/bin/sight", 0,
      GUI_ICON_SEARCH, 0x06B6D4U, 0, 1 },
    { "Notes", "Quick notes & Talon pad", "/bin/notes", 0,
      GUI_ICON_INFO, 0xFBBF24U, 0, 1 },
    { "KJS Demo", "Flight HUD JavaScript demo", "/bin/kjs",
      "/doc/demos/flight_hud.js", GUI_ICON_TERMINAL, 0xA855F7U, 0, 0 },
    { "Editor", "Text and code editor", "/bin/edit", 0,
      GUI_ICON_PAINT, 0x10B981U, 0, 1 },
    { "Browser", "Explore web and local docs", "/bin/browser", 0,
      GUI_ICON_BROWSER, 0x3B82F6U, 0, 1 },
    { "Terminal", "Command line and shell", "/bin/terminal", 0,
      GUI_ICON_TERMINAL, 0x475569U, 0, 1 },
    { "Files", "Browse files and folders", "/bin/gfiles", 0,
      GUI_ICON_FILES, 0xF59E0BU, 0, 1 },
    { "System Monitor", "Telemetry, procs & pulses", "/bin/sysmon", 0,
      GUI_ICON_MONITOR, 0x22C55EU, 0, 1 },
    { "Atlas", "Live system topology map", "/bin/atlas", 0,
      GUI_ICON_MONITOR, 0x38BDF8U, 0, 1 },
    { "Paint", "Draw and edit KPX images", "/bin/gpaint", 0,
      GUI_ICON_PAINT, 0xEC4899U, 0, 0 },
    { "Image Viewer", "View PNG, JPEG, GIF and BMP images", "/bin/gview", 0,
      GUI_ICON_PAINT, 0xF97316U, 0, 0 },
    { "Calculator", "64-bit desktop calculator", "/bin/gcalc", 0,
      GUI_ICON_CALCULATOR, 0x14B8A6U, 0, 0 },
    { "Clock", "UTC dial and calendar", "/bin/gclock", 0,
      GUI_ICON_CLOCK, 0x8B5CF6U, 0, 0 },
    { "Audio Player", "WAV playback & master volume", "/bin/play", 0,
      GUI_ICON_MONITOR, 0x14B8A6U, 0, 0 },
    { "Settings", "Avionics themes & workspaces", "/bin/settings", 0,
      GUI_ICON_SETTINGS, 0x64748BU, 0, 1 },
    { "About", "KestrelOS system information", "/bin/about", 0,
      GUI_ICON_INFO, 0x0EA5E9U, 0, 0 },
};
#define NAPPS ((int)(sizeof(apps) / sizeof(apps[0])))

struct talon_slot {
    struct k_parcel_info info;
    char preview[96];
    int has_color;
    uint32_t color_rgb;
};

struct perch_eval {
    int valid;
    int is_error;
    uint32_t parcel_type;
    char title[72];
    char subtitle[96];
    char copy_text[96];
    char copy_label[48];
    int has_color;
    uint32_t color_rgb;
};

static int children[MAX_CHILDREN];
static int nchildren;
static char toast[192];
static unsigned long toast_until;
static int toast_needs_background;

/* Shell live state updated by kernel pulses & periodic telemetry tick. */
static struct k_winsummary tasks[MAX_TASKS];
static int ntasks;
static int active_ws;
static int active_formation;
static struct k_wm_config shell_wm_cfg;
static char wm_terminal[96] = "/bin/terminal";
static char wm_browser[96] = "/bin/browser";
static int desktop_slip = -1;

#define WM_EXEC_COMMAND_MAX 128
#define WM_RULE_MAX 16
#define WM_AUTOSTART_MAX 8

struct wm_shell_config {
    struct k_wm_bind_table binds;
    char exec_commands[K_WM_BIND_MAX][WM_EXEC_COMMAND_MAX];
    char autostart_once[WM_AUTOSTART_MAX][WM_EXEC_COMMAND_MAX];
    char autostart[WM_AUTOSTART_MAX][WM_EXEC_COMMAND_MAX];
    uint32_t autostart_once_count;
    uint32_t autostart_count;
    struct wm_rule rules[WM_RULE_MAX];
    uint32_t rule_count;
};

/* The kernel table and exec_commands share indices exactly: KEY_WM_EXEC
 * carries only the binding index, never a string. */
static struct wm_shell_config wm_shell_active;
static struct wm_shell_config wm_shell_scratch;
static char wm_reload_error[48] = "none";

/* Autostart commands are launched from the main event loop, never inside
 * reload_wm_config(): the pending flags let startup entries wait until the
 * desktop window exists. exec-once is claimed by the first successful
 * config load of the session and never re-armed by later reloads. */
static int autostart_exec_pending;
static int autostart_once_pending;
static int autostart_once_claimed;

static struct k_netinfo net_cache;
static int net_online;
static uint64_t pulse_seq;

static int cpu_hist[SPARK_SAMPLES];
static int ram_hist[SPARK_SAMPLES];
static int last_cpu_pct;
static int last_ram_pct;
static uint32_t pulse_burst;

static struct talon_slot talon_slots[K_PARCEL_MAX_SLOTS];
static int ntalon;

/* Desktop-mediated drag-and-drop state. The payload lives in Talon; these
 * fields track only the gesture and its parcel reference. */
static gui_window *dnd_chip;
static int dnd_active, dnd_end_pending, dnd_saw_down;
static uint32_t dnd_parcel, dnd_ptype;
static int dnd_source_pid;
static char dnd_label[48], dnd_preview[56];
static unsigned long dnd_started, dnd_next_probe;
static int dnd_hover_valid, dnd_hover_accepting;
static uint32_t dnd_hover_wid;

/* Popup overlay state */
static gui_window *popup;
static enum popup_kind popup_kind;
static gui_ui popup_ui;
static char search[64];
static gui_textbox_state searchbox;
static int perch_scroll;
static int perch_sel;
static int talon_scroll;
static int power_confirm = -1;

/* Cached panel button hit regions so mouse-down closes popups cleanly. */
static gui_rc perch_btn_rc;
static gui_rc talon_btn_rc;
static gui_rc quick_btn_rc;
static gui_rc mission_btn_rc;
static int screen_w, screen_h;
static int brief_app, brief_scroll;
static struct mission_manifest brief_manifest;
static int brief_read[K_MISSION_PATHS], brief_write[K_MISSION_PATHS];
static int brief_net, brief_hosts[K_MISSION_HOSTS], brief_device[4], brief_ipc[5];
static int brief_display, brief_spawn;
static char brief_scope[64], brief_error[96];
static gui_textbox_state brief_scope_box;
static gui_window *mission_hud;
static gui_ui mission_ui;
static int mission_hidden, mission_scroll, mission_count;
static struct k_mission_info mission_snap[K_MISSION_MAX];
static struct {
    uint32_t id;
    unsigned long use[K_MISSION_CHANNELS], deny[K_MISSION_CHANNELS];
} mission_flashes[K_MISSION_MAX];
static void open_brief(int index);
static void close_popup(void);
static void user_home_path(char *out, size_t outsz, const char *fallback);

static gui_rc hangar_btn_rc;

/* Hangar: parked apps, refreshed on open and after every park/resume. */
static struct k_hangar_info hangar_bays[K_HANGAR_BAYS];
static uint32_t hangar_thumbs[K_HANGAR_BAYS][K_HANGAR_THUMB_W * K_HANGAR_THUMB_H];
static int hangar_has_thumb[K_HANGAR_BAYS];
static int nhangar;
static int hangar_scroll;
static int hangar_confirm = -1;

/* ----------------------------------------------------------------- helpers */

static int win_ctl(uint32_t wid, int action)
{
    return gui_window_control(wid, action);
}

static int dock_h(const gui_settings *settings)
{
    int item_h;

    if (shell_wm_cfg.hide_dock)
        return 0;
    item_h = shell_dock_item_h(settings->compact);
    return item_h + (settings->compact ? 14 : 16);
}

static int clicked(const gui_ui *ui, gui_rc r)
{
    return ui->up && (ui->up_btn & (unsigned)K_MOUSE_LEFT) &&
           gui_hit(r, ui->up_x, ui->up_y) &&
           gui_hit(r, ui->down_x, ui->down_y);
}

static int right_clicked(const gui_ui *ui, gui_rc r)
{
    return ui->up && (ui->up_btn & (unsigned)K_MOUSE_RIGHT) &&
           gui_hit(r, ui->up_x, ui->up_y) &&
           gui_hit(r, ui->down_x, ui->down_y);
}

static void notify(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

static void notify(const char *fmt, ...)
{
    va_list ap;

    if (toast[0])
        toast_needs_background = 1;
    va_start(ap, fmt);
    vsnprintf(toast, sizeof(toast), fmt, ap);
    va_end(ap);
    toast_until = uptime_ms() + 4500;
}

static void refresh_app_availability(void)
{
    struct k_stat st;

    for (int i = 0; i < NAPPS; i++)
        apps[i].enabled = stat_(apps[i].path, &st) == 0 && !st.is_dir;
}

static int app_index(const char *path)
{
    for (int i = 0; i < NAPPS; i++)
        if (!strcmp(apps[i].path, path))
            return i;
    return -1;
}

/* Plain spawn() and spawn_caps() with no fd mappings both give the child
 * console-backed stdio and no copied file table. Keep that behavior while
 * adding the desktop user's home as first-class cwd metadata. */
static int spawn_home_cwd(const char *path, char *const argv[])
{
    struct k_spawn_caps caps;

    memset(&caps, 0, sizeof(caps));
    user_home_path(caps.cwd, sizeof(caps.cwd), "/");
    return spawn_caps(path, argv, &caps);
}

static int launch_mission_app(int index, const struct mission_options *options)
{
    char *argv[3];
    char home[128];
    int pid;

    if (index < 0 || index >= NAPPS || !apps[index].enabled) {
        notify("%s is not installed", index >= 0 && index < NAPPS
                                      ? apps[index].name : "Application");
        return -1;
    }
    argv[0] = (char *)apps[index].path;
    argv[1] = (char *)apps[index].arg;
    argv[2] = 0;
    struct mission_manifest m;
    struct k_mission_grant grant;
    struct k_stat st;
    char path[128], error[96];
    const char *id = apps[index].path + 5;
    snprintf(path, sizeof(path), "/etc/missions/%s.mission", id);
    if (stat_(path, &st) == 0) {
        if (mission_load(id, &m, error, sizeof(error)) < 0 ||
            mission_build_current(&m, options, &grant, error, sizeof(error)) < 0) {
            notify("Mission: %s", error);
            return -1;
        }
        user_home_path(home, sizeof(home), "/");
        pid = mission_spawn_cwd(m.exec, argv, &grant, home);
    } else if (options) {
        notify("No manifest for %s", apps[index].name);
        return -1;
    } else pid = spawn_home_cwd(apps[index].path, argv);
    if (pid < 0) {
        notify("Could not start %s", apps[index].name);
        return -1;
    }
    if (nchildren < MAX_CHILDREN)
        children[nchildren++] = pid;
    notify("Opening %s", apps[index].name);
    return pid;
}

static void launch_app(int index)
{
    launch_mission_app(index, NULL);
}

static void reap_children(void)
{
    struct k_psinfo ps;

    for (int i = 0; i < nchildren; i++) {
        int found = 0, state = -1;

        for (int j = 0; psinfo(j, &ps) == 0; j++) {
            if (ps.pid == children[i]) {
                found = 1;
                state = ps.state;
                break;
            }
        }
        if (found && state != K_STATE_ZOMBIE)
            continue;
        if (found)
            waitpid(children[i]);
        for (int j = i + 1; j < nchildren; j++)
            children[j - 1] = children[j];
        nchildren--;
        i--;
    }
}

static int lower_char(int c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int contains_case(const char *haystack, const char *needle)
{
    if (!needle || !*needle)
        return 1;
    for (; *haystack; haystack++) {
        const char *h = haystack;
        const char *n = needle;

        while (*h && *n && lower_char(*h) == lower_char(*n)) {
            h++;
            n++;
        }
        if (!*n)
            return 1;
    }
    return 0;
}

/* Returns 0 on no match, >0 score on substring or subsequence fuzzy match. */
static int fuzzy_score(const char *haystack, const char *needle)
{
    int score = 0, run = 0, first = 1;
    const char *h, *n;

    if (!needle || !*needle)
        return 1;
    if (!haystack || !*haystack)
        return 0;
    if (contains_case(haystack, needle)) {
        score = 120;
        if (lower_char(haystack[0]) == lower_char(needle[0]))
            score += 40;
        return score;
    }

    h = haystack;
    n = needle;
    while (*n == ' ')
        n++;
    if (!*n)
        return 1;
    while (*h && *n) {
        if (*n == ' ') {
            n++;
            continue;
        }
        if (lower_char(*h) == lower_char(*n)) {
            run++;
            score += 10 + run * 4;
            if (first || h[-1] == ' ' || h[-1] == '-' || h[-1] == '/')
                score += 12;
            n++;
        } else {
            run = 0;
        }
        first = 0;
        h++;
    }
    while (*n == ' ')
        n++;
    return *n == '\0' ? score : 0;
}

static enum gui_icon title_icon(const char *title)
{
    if (strstr(title, "Sight"))
        return GUI_ICON_SEARCH;
    if (strstr(title, "Note"))
        return GUI_ICON_INFO;
    if (strstr(title, "HUD") || strstr(title, "KJS"))
        return GUI_ICON_TERMINAL;
    if (strstr(title, "Edit"))
        return GUI_ICON_PAINT;
    if (strstr(title, "Browser"))
        return GUI_ICON_BROWSER;
    if (strstr(title, "File"))
        return GUI_ICON_FILES;
    if (strstr(title, "Terminal"))
        return GUI_ICON_TERMINAL;
    if (strstr(title, "Paint"))
        return GUI_ICON_PAINT;
    if (strstr(title, "Clock"))
        return GUI_ICON_CLOCK;
    if (strstr(title, "Calculator"))
        return GUI_ICON_CALCULATOR;
    if (strstr(title, "Monitor"))
        return GUI_ICON_MONITOR;
    if (strstr(title, "Settings"))
        return GUI_ICON_SETTINGS;
    return GUI_ICON_INFO;
}

static int task_running_for_app(const struct app_entry *app)
{
    for (int i = 0; i < ntasks; i++) {
        if (contains_case(tasks[i].title, app->name))
            return 1;
        if (!strcmp(app->path, "/bin/gfiles") &&
            contains_case(tasks[i].title, "File"))
            return 1;
    }
    return 0;
}

static void clock_text(char *buf, unsigned long size, int include_date)
{
    struct gui_tm tm;
    unsigned long now = gui_time();

    if (now == 0 || (long)now < 0) {
        snprintf(buf, size, "--:--");
        return;
    }
    gui_gmtime(now, &tm);
    if (include_date)
        snprintf(buf, size, "%s %d %s  %02d:%02d",
                 gui_day_name(tm.wday), tm.day, gui_month_name(tm.mon),
                 tm.hour, tm.min);
    else
        snprintf(buf, size, "%02d:%02d", tm.hour, tm.min);
}

/* ----------------------------------------------------- state / pulse sync */

static int hex_val(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_color_string(const char *s, int len, uint32_t *rgb_out)
{
    while (len > 0 && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) {
        s++;
        len--;
    }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        len--;
    }
    if (len == 4 && s[0] == '#') {
        int r = hex_val(s[1]), g = hex_val(s[2]), b = hex_val(s[3]);
        if (r < 0 || g < 0 || b < 0)
            return -1;
        *rgb_out = GUI_RGB(r * 17, g * 17, b * 17);
        return 0;
    }
    if ((len == 7 || len == 9) && s[0] == '#') {
        uint32_t v = 0;
        for (int i = 1; i < 7; i++) {
            int d = hex_val(s[i]);
            if (d < 0)
                return -1;
            v = (v << 4) | (uint32_t)d;
        }
        *rgb_out = v & 0xFFFFFFU;
        return 0;
    }
    if (len == 8 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        uint32_t v = 0;
        for (int i = 2; i < 8; i++) {
            int d = hex_val(s[i]);
            if (d < 0)
                return -1;
            v = (v << 4) | (uint32_t)d;
        }
        *rgb_out = v & 0xFFFFFFU;
        return 0;
    }
    return -1;
}

static void trim_ws(char *s)
{
    char *p = s;
    size_t n;

    while (*p == ' ' || *p == '\t')
        p++;
    if (p != s)
        memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                 s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
}

static unsigned long parse_u32_text(const char *s)
{
    unsigned long v = 0;
    int base = 10;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    } else if (s[0] == '#') {
        base = 16;
        s++;
    }
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned long)base + (unsigned long)d;
        s++;
    }
    return v;
}

static unsigned formation_from_name(const char *name)
{
    if (!strcmp(name, "wingman")) return K_WM_FORM_WINGMAN;
    if (!strcmp(name, "grid")) return K_WM_FORM_GRID;
    if (!strcmp(name, "deck")) return K_WM_FORM_DECK;
    if (!strcmp(name, "bsp")) return K_WM_FORM_BSP;
    if (!strcmp(name, "monocle")) return K_WM_FORM_MONOCLE;
    return K_WM_FORM_FREE;
}

static unsigned titlebar_from_name(const char *name)
{
    if (!strcmp(name, "compact")) return K_WM_TITLE_COMPACT;
    if (!strcmp(name, "none")) return K_WM_TITLE_NONE;
    return K_WM_TITLE_FULL;
}

static int parse_u32_strict(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    int base = 10;
    int digits = 0;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    } else if (s[0] == '#') {
        base = 16;
        s++;
    }
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return -1;
        if (d >= base)
            return -1;
        v = v * (unsigned long)base + (unsigned long)d;
        digits = 1;
        s++;
    }
    if (!digits)
        return -1;
    *out = v;
    return 0;
}

static int formation_parse_strict(const char *name, unsigned *out)
{
    static const char *const names[] = {
        "free", "wingman", "grid", "deck", "bsp", "monocle"
    };
    unsigned i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!strcasecmp(name, names[i])) {
            *out = i;
            return 0;
        }
    }
    return -1;
}

static const char *formation_display_name(unsigned mode)
{
    static const char *const names[] = {
        "free", "wingman", "grid", "deck", "bsp", "monocle"
    };

    return mode < K_WM_FORM_COUNT ? names[mode] : "unknown";
}

static void warn_conf(const char *path, int line_no, const char *kind)
{
    printf("desktop: %s:%d: ignoring invalid %s\n",
           path ? path : "wm.conf", line_no, kind);
}

/* UI scaling is deliberately tiered rather than fractional: the typeface
 * only exists at 6x12, 8x16, 12x24 and 16x32.  wm.conf uses names; the
 * percent forms are accepted as aliases because desktop.conf stores the
 * setting numerically. */
static int font_scale_value(const char *val)
{
    unsigned long n;

    if (!strcasecmp(val, "small"))
        return FONT_UI_SCALE_SMALL;
    if (!strcasecmp(val, "normal") || !strcasecmp(val, "medium"))
        return FONT_UI_SCALE_NORMAL;
    if (!strcasecmp(val, "large"))
        return FONT_UI_SCALE_LARGE;
    if (!strcasecmp(val, "huge") || !strcasecmp(val, "xlarge"))
        return FONT_UI_SCALE_HUGE;
    if (parse_u32_strict(val, &n) == 0 && n <= 1000)
        return font_ui_scale_normalize((int)n);
    return -1;
}

/* Scan only the font_scale key.  This intentionally stays independent of
 * the window-rule parser above: the desktop is just the configuration
 * broker, while libgui/desktop.conf is the system-wide propagation
 * mechanism applications already understand. */
static int scan_font_scale_file(const char *path, int *scale_out)
{
    char buf[8192];
    long n;
    int fd, line_no = 0, found = 0;

    fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    for (char *line = buf; line && *line;) {
        char *next = strchr(line, '\n');
        char *eq, *key, *val;
        int scale;

        if (next)
            *next = '\0';
        line_no++;
        trim_ws(line);
        if (line[0] && line[0] != '#') {
            eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                key = line;
                val = eq + 1;
                trim_ws(key);
                trim_ws(val);
                if (!strcmp(key, "font_scale")) {
                    scale = font_scale_value(val);
                    if (scale < 0)
                        warn_conf(path, line_no, "font_scale");
                    else {
                        *scale_out = scale;
                        found = 1;
                    }
                }
            }
        }
        line = next ? next + 1 : 0;
    }
    return found;
}

static void apply_font_scale_setting(int scale)
{
    gui_settings settings;

    if (scale <= 0)
        return;
    gui_settings_get(&settings);
    if (settings.font_scale == scale) {
        font_ui_scale_set(scale);
        return;
    }
    settings.font_scale = scale;
    if (gui_settings_save(&settings) < 0)
        notify("Could not apply font scale");
}

static int bind_find(const struct wm_shell_config *state,
                     uint16_t key, uint8_t mods)
{
    uint32_t i;

    for (i = 0; i < state->binds.count; i++)
        if (state->binds.entries[i].key == key &&
            state->binds.entries[i].mods == mods)
            return (int)i;
    return -1;
}

static int bind_upsert(struct wm_shell_config *state,
                       const struct k_wm_bind *bind, const char *exec_command)
{
    int index = bind_find(state, bind->key, bind->mods);
    uint32_t at;

    if (index < 0) {
        if (state->binds.count >= K_WM_BIND_MAX)
            return -1;
        index = (int)state->binds.count++;
    }
    at = (uint32_t)index;
    state->binds.entries[at] = *bind;
    state->exec_commands[at][0] = '\0';
    if (exec_command) {
        strncpy(state->exec_commands[at], exec_command,
                WM_EXEC_COMMAND_MAX - 1);
        state->exec_commands[at][WM_EXEC_COMMAND_MAX - 1] = '\0';
    }
    return 0;
}

static void bind_remove(struct wm_shell_config *state, int index)
{
    uint32_t at = (uint32_t)index;
    uint32_t tail = state->binds.count - at - 1;

    if (tail) {
        memmove(&state->binds.entries[at], &state->binds.entries[at + 1],
                tail * sizeof(state->binds.entries[0]));
        memmove(&state->exec_commands[at], &state->exec_commands[at + 1],
                tail * sizeof(state->exec_commands[0]));
    }
    state->binds.count--;
    state->binds.entries[state->binds.count].key = 0;
    state->exec_commands[state->binds.count][0] = '\0';
}

static char *split_first_word(char *text)
{
    char *rest = text;

    while (*rest && *rest != ' ' && *rest != '\t')
        rest++;
    if (!*rest)
        return rest;
    *rest++ = '\0';
    trim_ws(rest);
    return rest;
}

/* One-word directional bind aliases: focus-left, move-right, ... The
 * two-word forms (`focus left`) parse as an ordinary action plus argument
 * instead. Returns the bind action and stores the direction in dir_out. */
static int bind_dir_alias(const char *action_text, int *dir_out)
{
    const char *dash;
    char word[16];
    size_t len;
    int dir;

    dash = strrchr(action_text, '-');
    if (!dash || dash == action_text)
        return -1;
    dir = wm_bind_dir_from_name(dash + 1);
    if (dir < 0)
        return -1;
    len = (size_t)(dash - action_text);
    if (len >= sizeof(word))
        return -1;
    memcpy(word, action_text, len);
    word[len] = '\0';
    if (!strcasecmp(word, "focus")) {
        *dir_out = dir;
        return K_WM_BIND_ACT_FOCUS_DIR;
    }
    if (!strcasecmp(word, "move")) {
        *dir_out = dir;
        return K_WM_BIND_ACT_MOVE_DIR;
    }
    return -1;
}

static void parse_bind_value(char *val, struct wm_shell_config *state,
                             const char *path, int line_no)
{
    struct k_wm_bind bind;
    char *comma = strchr(val, ',');
    char *chord, *action_text, *args;
    const char *exec_command = 0;
    int action, dir_arg = -1;

    if (!comma)
        return warn_conf(path, line_no, "bind");
    *comma = '\0';
    chord = val;
    action_text = comma + 1;
    trim_ws(chord);
    trim_ws(action_text);
    memset(&bind, 0, sizeof(bind));
    if (wm_bind_parse_chord(chord, &bind.key, &bind.mods) < 0)
        return warn_conf(path, line_no, "bind chord");

    args = split_first_word(action_text);
    if (!strcasecmp(action_text, "scratchpad")) {
        char *subcommand = args;

        if (!*subcommand)
            return warn_conf(path, line_no, "scratchpad bind");
        args = split_first_word(subcommand);
        if (!strcasecmp(subcommand, "move"))
            action = K_WM_BIND_ACT_SCRATCHPAD_MOVE;
        else if (!strcasecmp(subcommand, "show"))
            action = K_WM_BIND_ACT_SCRATCHPAD_SHOW;
        else
            return warn_conf(path, line_no, "scratchpad bind");
    } else {
        action = wm_bind_action_from_name(action_text);
        if (action < 0)
            action = bind_dir_alias(action_text, &dir_arg);
    }
    if (action < 0)
        return warn_conf(path, line_no, "bind action");
    bind.action = (uint8_t)action;

    if (bind.action == K_WM_BIND_ACT_FORMATION_SET) {
        unsigned long number;
        unsigned mode;
        if (!*args)
            return warn_conf(path, line_no, "formation-set bind");
        if (parse_u32_strict(args, &number) == 0) {
            if (number >= K_WM_FORM_COUNT)
                return warn_conf(path, line_no, "formation-set bind");
            mode = (unsigned)number;
        } else if (formation_parse_strict(args, &mode) < 0) {
            return warn_conf(path, line_no, "formation-set bind");
        }
        bind.arg = mode;
    } else if (bind.action == K_WM_BIND_ACT_WORKSPACE_SWITCH ||
               bind.action == K_WM_BIND_ACT_WORKSPACE_MOVE) {
        unsigned long ws;
        if (parse_u32_strict(args, &ws) < 0 || ws < 1 ||
            ws > K_WM_MAX_WORKSPACES)
            return warn_conf(path, line_no, "workspace bind");
        bind.arg = (uint32_t)ws - 1;
    } else if (bind.action == K_WM_BIND_ACT_EXEC) {
        if (!*args || strlen(args) >= WM_EXEC_COMMAND_MAX)
            return warn_conf(path, line_no, "exec bind");
        exec_command = args;
    } else if (bind.action == K_WM_BIND_ACT_FOCUS_DIR ||
               bind.action == K_WM_BIND_ACT_MOVE_DIR) {
        int dir = dir_arg >= 0 ? dir_arg : wm_bind_dir_from_name(args);

        if (dir < 0 || (dir_arg >= 0 && *args))
            return warn_conf(path, line_no, "bind arguments");
        bind.arg = (uint32_t)dir;
    } else if (*args) {
        return warn_conf(path, line_no, "bind arguments");
    }

    if (bind_upsert(state, &bind, exec_command) < 0)
        warn_conf(path, line_no, "bind (table full)");
}

static void parse_unbind_value(char *val, struct wm_shell_config *state,
                               const char *path, int line_no)
{
    uint16_t key;
    uint8_t mods;
    int index;

    if (wm_bind_parse_chord(val, &key, &mods) < 0)
        return warn_conf(path, line_no, "unbind");
    index = bind_find(state, key, mods);
    if (index >= 0)
        bind_remove(state, index);
}

static void parse_autostart_value(char *val, struct wm_shell_config *state,
                                  int once, const char *path, int line_no)
{
    char (*list)[WM_EXEC_COMMAND_MAX];
    uint32_t *count;

    if (once) {
        list = state->autostart_once;
        count = &state->autostart_once_count;
    } else {
        list = state->autostart;
        count = &state->autostart_count;
    }
    if (!*val || strlen(val) >= WM_EXEC_COMMAND_MAX ||
        *count >= WM_AUTOSTART_MAX)
        return warn_conf(path, line_no, once ? "exec-once" : "exec");
    strncpy(list[*count], val, WM_EXEC_COMMAND_MAX - 1);
    list[*count][WM_EXEC_COMMAND_MAX - 1] = '\0';
    (*count)++;
}

static void parse_windowrule_value(char *val, struct wm_shell_config *state,
                                   const char *path, int line_no)
{
    struct wm_rule rule;

    if (state->rule_count >= WM_RULE_MAX)
        return warn_conf(path, line_no, "windowrule (table full)");
    if (wm_rule_parse(val, &rule) < 0)
        return warn_conf(path, line_no, "windowrule");
    state->rules[state->rule_count++] = rule;
}

static void parse_wm_conf_text(char *text, struct k_wm_config *cfg,
                               struct wm_shell_config *state,
                               const char *path)
{
    int line_no = 0;

    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        char *eq, *key, *val;
        unsigned long v;

        if (next)
            *next = '\0';
        line_no++;
        trim_ws(line);
        if (line[0] && line[0] != '#') {
            eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                key = line;
                val = eq + 1;
                trim_ws(key);
                trim_ws(val);
                v = parse_u32_text(val);
                if (!strcmp(key, "bind"))
                    parse_bind_value(val, state, path, line_no);
                else if (!strcmp(key, "unbind"))
                    parse_unbind_value(val, state, path, line_no);
                else if (!strcmp(key, "windowrule"))
                    parse_windowrule_value(val, state, path, line_no);
                else if (!strcmp(key, "formation")) cfg->default_formation = formation_from_name(val);
                else if (!strcmp(key, "gaps_inner")) cfg->gaps_inner = (uint32_t)v;
                else if (!strcmp(key, "gaps_outer")) cfg->gaps_outer = (uint32_t)v;
                else if (!strcmp(key, "border_width")) cfg->border_width = (uint32_t)v;
                else if (!strcmp(key, "corner_radius")) cfg->corner_radius = (uint32_t)v;
                else if (!strcmp(key, "titlebar")) cfg->titlebar_mode = titlebar_from_name(val);
                else if (!strcmp(key, "master_ratio")) cfg->master_ratio_pct = (uint32_t)v;
                else if (!strcmp(key, "focus_follows_mouse")) cfg->focus_follows_mouse = (uint32_t)(v != 0);
                else if (!strcmp(key, "workspace_auto_back_and_forth")) cfg->ws_auto_back_and_forth = (uint32_t)(v != 0);
                else if (!strcmp(key, "hide_dock")) cfg->hide_dock = (uint32_t)(v != 0);
                else if (!strcmp(key, "top_inset")) cfg->top_inset = (uint32_t)v;
                else if (!strcmp(key, "bottom_inset")) cfg->bottom_inset = (uint32_t)v;
                else if (!strcmp(key, "anim_ms")) cfg->anim_ms = (uint32_t)v;
                else if (!strcmp(key, "border_active")) cfg->border_active_rgb = (uint32_t)v;
                else if (!strcmp(key, "border_inactive")) cfg->border_inactive_rgb = (uint32_t)v;
                else if (!strcmp(key, "terminal")) {
                    strncpy(wm_terminal, val, sizeof(wm_terminal) - 1);
                    wm_terminal[sizeof(wm_terminal) - 1] = '\0';
                } else if (!strcmp(key, "browser")) {
                    strncpy(wm_browser, val, sizeof(wm_browser) - 1);
                    wm_browser[sizeof(wm_browser) - 1] = '\0';
                } else if (!strcmp(key, "exec-once")) {
                    parse_autostart_value(val, state, 1, path, line_no);
                } else if (!strcmp(key, "exec")) {
                    parse_autostart_value(val, state, 0, path, line_no);
                } else if (!strcmp(key, "new_window")) {
                    if (!strcasecmp(val, "master"))
                        cfg->new_window_stack = 0;
                    else if (!strcasecmp(val, "stack"))
                        cfg->new_window_stack = 1;
                    else
                        warn_conf(path, line_no, "new_window");
                }
            }
        }
        line = next ? next + 1 : 0;
    }
}

static int split_passwd_fields(char *line, char *fields[6])
{
    int count = 1;
    char *p = line;

    fields[0] = line;
    while (*p && count < 6) {
        if (*p == ':') {
            *p = '\0';
            fields[count++] = p + 1;
        }
        p++;
    }
    return count;
}

/* Resolve the desktop process uid's home from /etc/passwd. `fallback`
 * preserves the caller's preferred behavior when the account database is
 * missing, unreadable, or has no valid entry for this uid. */
static void user_home_path(char *out, size_t outsz, const char *fallback)
{
    char buf[2048];
    uint32_t uid = getuid_();
    long n;
    int fd;

    if (!outsz)
        return;
    snprintf(out, outsz, "%s", fallback);
    fd = open("/etc/passwd", O_RDONLY);
    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = '\0';
    for (char *line = buf; *line;) {
        char *end = strchr(line, '\n');
        char *fields[6];

        if (end)
            *end = '\0';
        if (*line && *line != '#' && split_passwd_fields(line, fields) == 6 &&
            parse_u32_text(fields[1]) == uid && fields[4][0] == '/' &&
            strlen(fields[4]) < outsz) {
            strcpy(out, fields[4]);
            return;
        }
        if (!end)
            break;
        line = end + 1;
    }
}

static void user_wm_conf_path(char out[96])
{
    char home[96];

    user_home_path(home, sizeof(home), "/home/kestrel");
    if (home[1])
        snprintf(out, 96, "%s/.wm.conf", home);
    else
        strcpy(out, "/.wm.conf");
}

static void parse_wm_conf_file(const char *path, struct k_wm_config *cfg,
                               struct wm_shell_config *state)
{
    char buf[8192];
    long n;
    int fd = open(path, O_RDONLY);

    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = '\0';
    parse_wm_conf_text(buf, cfg, state, path);
}

static int reload_wm_config(int quiet)
{
    struct k_wm_config cfg;
    int font_scale = 0;

    if (wm_config_get(&cfg) < 0)
        memset(&cfg, 0, sizeof(cfg));
    if (!cfg.master_ratio_pct) {
        cfg.default_formation = K_WM_FORM_FREE;
        cfg.gaps_inner = cfg.gaps_outer = 10;
        cfg.border_width = 2;
        cfg.corner_radius = 8;
        cfg.titlebar_mode = K_WM_TITLE_FULL;
        cfg.master_ratio_pct = 60;
        cfg.focus_follows_mouse = 1;
        cfg.top_inset = shell_top_h();
        cfg.bottom_inset = DOCK_H_FULL;
        cfg.anim_ms = 110;
    }
    strcpy(wm_terminal, "/bin/terminal");
    strcpy(wm_browser, "/bin/browser");
    memset(&wm_shell_scratch, 0, sizeof(wm_shell_scratch));
    {
        char user_conf[96];
        user_wm_conf_path(user_conf);
        parse_wm_conf_file("/etc/wm.conf", &cfg, &wm_shell_scratch);
        parse_wm_conf_file(user_conf, &cfg, &wm_shell_scratch);
        scan_font_scale_file("/etc/wm.conf", &font_scale);
        scan_font_scale_file(user_conf, &font_scale);
    }
    if (cfg.hide_dock)
        cfg.bottom_inset = 0;
    else if (cfg.bottom_inset == 0)
        cfg.bottom_inset = DOCK_H_FULL;
    /* Carry the UI text tier into the kernel so titlebar metrics follow
     * the same scale as libgui applications (0 = normal). */
    cfg.font_scale = (uint32_t)font_scale;
    if (wm_config_set(&cfg) < 0) {
        snprintf(wm_reload_error, sizeof(wm_reload_error), "config-denied");
        if (!quiet)
            notify("WM config update denied");
        return -1;
    }
    if (wm_bindings_set(&wm_shell_scratch.binds) < 0) {
        snprintf(wm_reload_error, sizeof(wm_reload_error),
                 "bindings-denied count=%u", wm_shell_scratch.binds.count);
        if (!quiet)
            notify("WM keybinding update denied");
        return -1;
    }
    snprintf(wm_reload_error, sizeof(wm_reload_error), "none");
    wm_shell_active = wm_shell_scratch;
    /* Launching is deferred to the main event loop so startup entries run
     * only once the desktop window exists; exec re-arms on every successful
     * load while exec-once is claimed exactly once per session. */
    autostart_exec_pending = 1;
    if (!autostart_once_claimed) {
        autostart_once_claimed = 1;
        autostart_once_pending = 1;
    }
    apply_font_scale_setting(font_scale);
    if (wm_config_get(&shell_wm_cfg) == 0)
        cfg = shell_wm_cfg;
    else
        shell_wm_cfg = cfg;
    active_formation = (int)cfg.default_formation;
    if (!quiet)
        notify("WM config reloaded");
    return 0;
}

static void launch_terminal(void)
{
    char *argv[2];
    int pid;
    int index = app_index(wm_terminal);

    if (index >= 0) {
        launch_app(index);
        return;
    }
    argv[0] = wm_terminal;
    argv[1] = 0;
    pid = spawn_home_cwd(wm_terminal, argv);
    if (pid < 0) {
        notify("Could not start terminal");
        return;
    }
    if (nchildren < MAX_CHILDREN)
        children[nchildren++] = pid;
    notify("Opening Terminal");
}

/* Exec bindings carry a small command line, not shell syntax: whitespace
 * separates argv entries, paths containing / are used verbatim, and a bare
 * command is resolved in /bin. */
static void launch_exec_command(const char *command)
{
    char text[WM_EXEC_COMMAND_MAX];
    char path[160];
    char *argv[10];
    int argc = 0;
    char *p;
    int pid;

    strncpy(text, command, sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    p = text;
    while (*p && argc < 9) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        if (*p)
            *p++ = '\0';
    }
    argv[argc] = 0;
    if (!argc)
        return;
    if (strchr(argv[0], '/')) {
        strncpy(path, argv[0], sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
    } else {
        snprintf(path, sizeof(path), "/bin/%s", argv[0]);
    }
    if (argc == 1) {
        int index = app_index(path);
        if (index >= 0) {
            launch_app(index);
            return;
        }
    }
    argv[0] = path;
    pid = spawn_home_cwd(path, argv);
    if (pid < 0) {
        notify("Could not exec %s", path);
        return;
    }
    if (nchildren < MAX_CHILDREN)
        children[nchildren++] = pid;
}

static void launch_exec_binding(uint32_t index)
{
    if (index >= K_WM_BIND_MAX || !wm_shell_active.exec_commands[index][0]) {
        notify("No command for exec binding %u", index);
        return;
    }
    launch_exec_command(wm_shell_active.exec_commands[index]);
}

static void launch_autostart(int once)
{
    char (*list)[WM_EXEC_COMMAND_MAX] = once ? wm_shell_active.autostart_once
                                             : wm_shell_active.autostart;
    uint32_t count = once ? wm_shell_active.autostart_once_count
                          : wm_shell_active.autostart_count;

    for (uint32_t i = 0; i < count; i++)
        launch_exec_command(list[i]);
}

static void refresh_tasks(void)
{
    int n = 0;

    while (n < MAX_TASKS && gui_window_list(n, &tasks[n]) == 0)
        n++;
    ntasks = n;
    if (ntasks > 0) {
        active_ws = (int)((tasks[0].state >> K_WIN_STATE_ACTIVE_WS_SHIFT) &
                          K_WIN_STATE_WS_MASK);
        active_formation = (int)((tasks[0].state >> K_WIN_STATE_FORM_SHIFT) &
                                 K_WIN_STATE_FORM_MASK);
    }
}

static void refresh_hangar(void)
{
    int n = 0;

    while (n < K_HANGAR_BAYS && hangar_list(n, &hangar_bays[n]) == 0) {
        hangar_has_thumb[n] = hangar_thumb((int)hangar_bays[n].bay,
                                           hangar_thumbs[n]) == 0;
        n++;
    }
    nhangar = n;
}

static int task_for_app(const struct app_entry *app)
{
    for (int i = 0; i < ntasks; i++) {
        if (contains_case(tasks[i].title, app->name))
            return i;
        if (!strcmp(app->path, "/bin/gfiles") &&
            contains_case(tasks[i].title, "File"))
            return i;
    }
    return -1;
}

/* Park the process behind one window. The kernel blocks until the image
 * is on disk, or explains in one sentence why the app cannot be parked. */
static void park_task(const struct k_winsummary *t)
{
    char reason[K_HANGAR_REASON_MAX];
    char title[64];
    int bay;

    memcpy(title, t->title, sizeof(title));
    title[sizeof(title) - 1] = '\0';
    reason[0] = '\0';
    bay = hangar_park(t->pid, reason);
    if (bay < 0)
        notify("Hangar: %s", reason[0] ? reason : "could not park the app");
    else
        notify("%s parked in Hangar bay %02d", title, bay);
    refresh_tasks();
    refresh_hangar();
}

static void park_window(uint32_t wid)
{
    refresh_tasks();
    for (int i = 0; i < ntasks; i++) {
        if (tasks[i].wid == wid) {
            park_task(&tasks[i]);
            return;
        }
    }
    notify("Hangar: that window is gone");
}

static int resume_bay(int idx)
{
    char reason[K_HANGAR_REASON_MAX];
    struct k_hangar_info info = hangar_bays[idx];
    int pid;

    reason[0] = '\0';
    pid = hangar_resume((int)info.bay, reason);
    if (pid < 0) {
        notify("Hangar: %s", reason[0] ? reason : "could not resume");
        refresh_hangar();
        return -1;
    }
    if (nchildren < MAX_CHILDREN)
        children[nchildren++] = pid;
    notify("%s cleared for takeoff from bay %02u",
           info.nwins ? info.title : info.name, info.bay);
    refresh_hangar();
    return 0;
}

static void refresh_net(void)
{
    memset(&net_cache, 0, sizeof(net_cache));
    net_online = netinfo(&net_cache) == 0 && net_cache.up;
}

static void refresh_talon(void)
{
    struct k_parcel_info info;
    int i;

    ntalon = 0;
    for (i = 0; i < K_PARCEL_MAX_SLOTS; i++) {
        char raw[96];
        long got;
        int o = 0;

        if (parcel_list(i, &info) != 0)
            break;
        talon_slots[ntalon].info = info;
        talon_slots[ntalon].info.mime[sizeof(info.mime) - 1] = '\0';
        talon_slots[ntalon].info.label[sizeof(info.label) - 1] = '\0';
        talon_slots[ntalon].preview[0] = '\0';
        talon_slots[ntalon].has_color = 0;
        talon_slots[ntalon].color_rgb = 0;

        got = parcel_get(info.id, 0, raw, sizeof(raw) - 1);
        if (got > 0) {
            raw[got] = '\0';
            if (info.type == K_PARCEL_COLOR &&
                parse_color_string(raw, (int)got,
                                   &talon_slots[ntalon].color_rgb) == 0) {
                talon_slots[ntalon].has_color = 1;
            }
            for (long k = 0; k < got && o < (int)sizeof(talon_slots[0].preview) - 1; k++) {
                unsigned char ch = (unsigned char)raw[k];
                if (ch == '\n' || ch == '\r' || ch == '\t')
                    talon_slots[ntalon].preview[o++] = ' ';
                else if (ch >= 0x20 && ch <= 0x7E)
                    talon_slots[ntalon].preview[o++] = (char)ch;
            }
            talon_slots[ntalon].preview[o] = '\0';
        }
        ntalon++;
    }
}

static int memory_percent(uint64_t *used_mib, uint64_t *total_mib)
{
    uint64_t total = 0, free = 0, used;

    if (meminfo(&total, &free) != 0 || total == 0) {
        *used_mib = *total_mib = 0;
        return 0;
    }
    used = total - free;
    *used_mib = used / 1024;
    *total_mib = total / 1024;
    return (int)((used * 100) / total);
}

static void sample_telemetry(void)
{
    struct k_cpuinfo cpu;
    struct k_psinfo ps;
    uint64_t used_mib = 0, total_mib = 0;
    int ram_pct = memory_percent(&used_mib, &total_mib);
    int online = 1, active_tasks = 0, total_tasks = 0, raw_cpu, cpu_pct;

    memset(&cpu, 0, sizeof(cpu));
    if (cpuinfo(&cpu) == 0 && cpu.online > 0)
        online = (int)cpu.online;

    for (int i = 0; psinfo(i, &ps) == 0; i++) {
        if (strncmp(ps.name, "idle/", 5) == 0)
            continue;
        total_tasks++;
        if (ps.state == K_STATE_RUNNING)
            active_tasks += 2;
        else if (ps.state == K_STATE_RUNNABLE)
            active_tasks += 1;
    }

    raw_cpu = 4 + (active_tasks * 18) / online + total_tasks / 3 +
              (int)(pulse_burst * 5);
    pulse_burst = 0;
    if (raw_cpu > 98)
        raw_cpu = 98;
    if (raw_cpu < 3)
        raw_cpu = 3;

    cpu_pct = last_cpu_pct > 0 ? (last_cpu_pct * 2 + raw_cpu) / 3 : raw_cpu;
    last_cpu_pct = cpu_pct;
    last_ram_pct = ram_pct;

    for (int i = 0; i < SPARK_SAMPLES - 1; i++) {
        cpu_hist[i] = cpu_hist[i + 1];
        ram_hist[i] = ram_hist[i + 1];
    }
    cpu_hist[SPARK_SAMPLES - 1] = cpu_pct;
    ram_hist[SPARK_SAMPLES - 1] = ram_pct;
}

static int desktop_theme_preset(const char *name)
{
    if (!strcmp(name, "avionics") || !strcmp(name, "dark"))
        return GUI_THEME_AVIONICS_DARK;
    if (!strcmp(name, "daylight") || !strcmp(name, "light"))
        return GUI_THEME_DAYLIGHT;
    if (!strcmp(name, "amber"))
        return GUI_THEME_AMBER;
    if (!strcmp(name, "borealis"))
        return GUI_THEME_BOREALIS;
    return -1;
}

static int desktop_set_theme(const char *name)
{
    gui_settings settings;
    int preset = desktop_theme_preset(name);

    if (preset < 0)
        return -1;
    gui_settings_get(&settings);
    settings.preset = preset;
    settings.light = preset == GUI_THEME_DAYLIGHT;
    if (preset == GUI_THEME_AMBER)
        settings.accent = 4;
    else if (preset == GUI_THEME_BOREALIS)
        settings.accent = 2;
    else
        settings.accent = 0;
    if (gui_settings_save(&settings) < 0)
        return -1;
    (void)gui_theme_sync_wm();
    return 0;
}

static void desktop_launch_name(const char *name)
{
    char path[96];
    int index;

    if (!name || !*name)
        return;
    if (name[0] == '/')
        index = app_index(name);
    else {
        snprintf(path, sizeof(path), "/bin/%s", name);
        index = app_index(path);
    }
    if (index >= 0)
        launch_app(index);
    else
        notify("No installed app named %s", name);
}

static int find_task_window(uint32_t wid, struct k_winsummary *out)
{
    int i;

    for (i = 0; i < MAX_TASKS; i++) {
        if (gui_window_list(i, out) != 0)
            break;
        if (out->wid == wid)
            return 0;
    }
    return -1;
}

static void process_name_for_pid(int pid, char out[32])
{
    struct k_psinfo ps;
    int i;

    out[0] = '\0';
    for (i = 0; psinfo(i, &ps) == 0; i++) {
        if (ps.pid == pid) {
            strncpy(out, ps.name, 31);
            out[31] = '\0';
            return;
        }
    }
}

static int another_window_focused(uint32_t wid)
{
    struct k_winsummary other;
    int i;

    for (i = 0; i < MAX_TASKS; i++) {
        if (gui_window_list(i, &other) != 0)
            break;
        if (other.wid != wid && (other.state & K_WIN_STATE_FOCUSED))
            return 1;
    }
    return 0;
}

/* Window rules are shell policy. The compositor intentionally leaves focus
 * selection to the desktop when one owns this uid (see wm_sys_create), so
 * evaluation here is complete before the first focus decision is made. */
static void apply_window_rules(uint32_t wid, int pid, const char *pulse_title)
{
    struct k_winsummary summary;
    struct wm_rule_effects effects;
    char process[32], title[64];
    const char *base;
    unsigned ws;
    uint32_t i;

    memset(&summary, 0, sizeof(summary));
    if (find_task_window(wid, &summary) == 0) {
        strncpy(title, summary.title, sizeof(title) - 1);
        ws = (summary.state >> K_WIN_STATE_WS_SHIFT) & K_WIN_STATE_WS_MASK;
    } else {
        strncpy(title, pulse_title ? pulse_title : "", sizeof(title) - 1);
        ws = (unsigned)active_ws;
    }
    title[sizeof(title) - 1] = '\0';
    process_name_for_pid(pid, process);
    base = strrchr(process, '/');
    base = base ? base + 1 : process;

    memset(&effects, 0, sizeof(effects));
    for (i = 0; i < wm_shell_active.rule_count; i++) {
        const struct wm_rule *rule = &wm_shell_active.rules[i];

        if (wm_rule_matcher_match(&rule->match, base, title))
            wm_rule_effects_apply(&effects, rule);
    }

    /* Apply the accumulated result in a fixed order rather than simulating
     * a series of user commands. In particular centering always uses the
     * final size, and formation changes always target the final workspace. */
    if (effects.have_workspace) {
        if (win_ctl(wid, K_WIN_CTL_MOVE_WS |
                    ((int)effects.workspace << 8)) == 0)
            ws = effects.workspace;
    }
    if (effects.have_formation)
        win_ctl(ws, K_WIN_CTL_SET_FORMATION | ((int)effects.formation << 8));
    if ((effects.floating || effects.center) &&
        !(summary.state & K_WIN_STATE_FLOATING))
        win_ctl(wid, K_WIN_CTL_TOGGLE_FLOAT);
    if (effects.have_size) {
        uint32_t action = K_WIN_CTL_SIZE_ACTION(effects.width, effects.height);
        win_ctl(wid, (int)action);
    }
    if (effects.center)
        win_ctl(wid, K_WIN_CTL_CENTER);

    /* i3's no_focus first-window exception is important here: focus is a
     * scarce keyboard resource in this compositor, so a negative rule must
     * not leave the very first client with no keyboard owner at all. */
    if ((int)ws == active_ws &&
        (!effects.nofocus || !another_window_focused(wid)))
        win_ctl(wid, K_WIN_CTL_FOCUS);
}

static void format_rule_matcher(const struct wm_rule_matcher *match,
                                char out[64])
{
    const char *neg = match->negated ? "!" : "";

    if (match->target == WM_RULE_TARGET_TITLE)
        snprintf(out, 64, "title:%s%s", neg, match->pattern);
    else if (match->negated)
        snprintf(out, 64, "app:!%s", match->pattern);
    else
        snprintf(out, 64, "%s", match->pattern);
}

static void format_window_rules(char *out, size_t cap)
{
    size_t used = 0;
    uint32_t i;

    if (!cap)
        return;
    out[0] = '\0';
    if (!wm_shell_active.rule_count) {
        snprintf(out, cap, "none\n");
        return;
    }
    for (i = 0; i < wm_shell_active.rule_count; i++) {
        const struct wm_rule *rule = &wm_shell_active.rules[i];
        char matcher[64];
        char line[160];
        int n;

        format_rule_matcher(&rule->match, matcher);
        if (rule->type == WM_RULE_FLOAT)
            n = snprintf(line, sizeof(line), "float, %s\n", matcher);
        else if (rule->type == WM_RULE_WORKSPACE)
            n = snprintf(line, sizeof(line), "workspace %u, %s\n",
                         (unsigned)rule->workspace + 1, matcher);
        else if (rule->type == WM_RULE_FORMATION)
            n = snprintf(line, sizeof(line), "formation %s, %s\n",
                         formation_display_name(rule->formation), matcher);
        else if (rule->type == WM_RULE_SIZE)
            n = snprintf(line, sizeof(line), "size %ux%u, %s\n",
                         (unsigned)rule->width, (unsigned)rule->height,
                         matcher);
        else if (rule->type == WM_RULE_CENTER)
            n = snprintf(line, sizeof(line), "center, %s\n", matcher);
        else if (rule->type == WM_RULE_NOFOCUS)
            n = snprintf(line, sizeof(line), "nofocus, %s\n", matcher);
        else
            continue;
        if (n < 0 || used + (size_t)n >= cap)
            break;
        memcpy(out + used, line, (size_t)n);
        used += (size_t)n;
        out[used] = '\0';
    }
}

/* --------------------------------------------------------- Talon DnD shell */

static const char *dnd_type_name(uint32_t type)
{
    switch (type) {
    case K_PARCEL_TEXT:   return "text";
    case K_PARCEL_PATH:   return "path";
    case K_PARCEL_URL:    return "url";
    case K_PARCEL_COLOR:  return "color";
    case K_PARCEL_NUMBER: return "number";
    case K_PARCEL_KREC:   return "krec";
    case K_PARCEL_IMAGE:  return "image";
    default:              return "parcel";
    }
}

static void dnd_reset(void)
{
    if (dnd_chip) {
        gui_close(dnd_chip);
        dnd_chip = 0;
    }
    dnd_active = 0;
    dnd_end_pending = 0;
    dnd_saw_down = 0;
    dnd_parcel = 0;
    dnd_ptype = K_PARCEL_NONE;
    dnd_source_pid = 0;
    dnd_hover_valid = 0;
    dnd_hover_accepting = 0;
    dnd_hover_wid = 0;
    dnd_next_probe = 0;
}

static void dnd_chip_paint(void)
{
    char type_line[32];
    uint32_t edge;

    if (!dnd_chip)
        return;
    edge = dnd_hover_accepting ? GUI_OK : GUI_ACCENT;
    gui_clear(dnd_chip, GUI_PANEL);
    gui_fill_round_rect(dnd_chip, gui_mkrc(0, 0, dnd_chip->w, dnd_chip->h),
                        7, gui_mix(GUI_SURFACE_ALT, GUI_ACCENT, 18));
    gui_stroke_round_rect(dnd_chip, gui_mkrc(0, 0, dnd_chip->w, dnd_chip->h),
                          7, 1, edge);
    snprintf(type_line, sizeof(type_line), "Talon %s",
             dnd_type_name(dnd_ptype));
    gui_draw_text_aa(dnd_chip, 10, 6, type_line, FONT_SMALL, FONT_BOLD,
                     FONT_ROMAN, edge, GUI_TRANSPARENT);
    gui_push_clip_xy(dnd_chip, 8, 20, dnd_chip->w - 16, 18);
    gui_text(dnd_chip, 10, 22,
             dnd_preview[0] ? dnd_preview : dnd_label,
             GUI_TEXT, GUI_TRANSPARENT);
    gui_pop_clip(dnd_chip);
    gui_flush(dnd_chip);
}

static void dnd_position_chip(int x, int y)
{
    int nx, ny;

    if (!dnd_chip)
        return;
    nx = x + 14;
    ny = y + 18;
    if (nx + dnd_chip->w > screen_w - 2)
        nx = x - dnd_chip->w - 10;
    if (ny + dnd_chip->h > screen_h - 2)
        ny = y - dnd_chip->h - 10;
    if (nx < 2)
        nx = 2;
    if (ny < 2)
        ny = 2;
    gui_move(dnd_chip, nx, ny);
}

static int dnd_load_parcel(uint32_t parcel, uint32_t claimed_type)
{
    struct k_parcel_info info;
    char raw[40];
    long got;
    int o = 0;

    if (parcel_get(parcel, &info, 0, 0) < 0 || info.size == 0 ||
        info.type != claimed_type)
        return -1;
    info.label[sizeof(info.label) - 1] = '\0';
    dnd_ptype = info.type;
    snprintf(dnd_label, sizeof(dnd_label), "%s",
             info.label[0] ? info.label : dnd_type_name(info.type));
    dnd_preview[0] = '\0';
    got = parcel_get(info.id, 0, raw, sizeof(raw) - 1);
    if (got > 0) {
        long k;
        raw[got] = '\0';
        for (k = 0; k < got && o < (int)sizeof(dnd_preview) - 1; k++) {
            unsigned char ch = (unsigned char)raw[k];
            if (ch == '\n' || ch == '\r' || ch == '\t')
                dnd_preview[o++] = ' ';
            else if (ch >= 0x20 && ch <= 0x7e)
                dnd_preview[o++] = (char)ch;
        }
        dnd_preview[o] = '\0';
    }
    return 0;
}

static void dnd_begin(uint32_t parcel, uint32_t ptype, int sender_pid)
{
    struct k_mouse m;
    int lw, pw, w;

    dnd_reset();
    if (ptype == K_PARCEL_NONE || ptype > K_PARCEL_IMAGE ||
        dnd_load_parcel(parcel, ptype) != 0)
        return;

    dnd_active = 1;
    dnd_parcel = parcel;
    dnd_source_pid = sender_pid;
    dnd_started = uptime_ms();
    memset(&m, 0, sizeof(m));
    if (gui_mouse(&m) == 0)
        dnd_saw_down = (m.buttons & K_MOUSE_LEFT) != 0;

    lw = gui_measure_text_aa(dnd_label, FONT_SMALL, FONT_BOLD,
                             FONT_ROMAN, 0);
    pw = gui_measure_text_aa(dnd_preview, FONT_SMALL, FONT_REGULAR,
                             FONT_ROMAN, 0);
    w = (lw > pw ? lw : pw) + 44;
    if (w < 112)
        w = 112;
    if (w > 236)
        w = 236;
    dnd_chip = gui_open("Talon Drag", 0, 0, w, 42,
                        K_WIN_NODECOR | K_WIN_OVERLAY);
    if (dnd_chip) {
        dnd_chip_paint();
        dnd_position_chip((int)m.x, (int)m.y);
    }
    dnd_next_probe = 0;
}

static int dnd_target_at(int x, int y, struct k_winsummary *out)
{
    int i;

    for (i = 0; i < ntasks; i++) {
        const struct k_winsummary *t = &tasks[i];
        int ws = (int)((t->state >> K_WIN_STATE_WS_SHIFT) &
                       K_WIN_STATE_WS_MASK);
        int aws = (int)((t->state >> K_WIN_STATE_ACTIVE_WS_SHIFT) &
                        K_WIN_STATE_WS_MASK);
        int pinned = (t->state & K_WIN_STATE_PINNED) != 0;

        if ((t->state & K_WIN_STATE_MINIMIZED) ||
            (!pinned && ws != aws) ||
            ((t->state & K_WIN_STATE_SCRATCHPAD) &&
             !(t->state & K_WIN_STATE_SCRATCHPAD_SHOWN)))
            continue;
        if (x >= t->x && x < t->x + (int)t->width &&
            y >= t->y && y < t->y + (int)t->height) {
            if (out)
                *out = *t;
            return 1;
        }
    }
    return 0;
}

static int dnd_service_available(int pid)
{
    struct k_slip_port_info info;
    char name[K_SLIP_NAME_MAX];
    int i;

    if (gui_dnd_service_name(name, sizeof(name), pid) != 0)
        return 0;
    for (i = 0; i < K_SLIP_MAX_PORTS; i++) {
        if (slip_list(i, &info) != 0)
            break;
        info.name[sizeof(info.name) - 1] = '\0';
        if (!strcmp(info.name, name))
            return info.owner_pid == pid;
    }
    return 0;
}

static void dnd_probe_target(int x, int y)
{
    struct k_winsummary target;
    int valid, accepting = 0;
    uint32_t wid = 0;

    refresh_tasks();
    valid = dnd_target_at(x, y, &target);
    if (valid) {
        wid = target.wid;
        accepting = dnd_service_available(target.pid);
    }
    if (valid != dnd_hover_valid || accepting != dnd_hover_accepting ||
        wid != dnd_hover_wid) {
        dnd_hover_valid = valid;
        dnd_hover_accepting = accepting;
        dnd_hover_wid = wid;
        dnd_chip_paint();
    }
}

static void dnd_complete(int x, int y)
{
    struct k_winsummary target;
    char service[K_SLIP_NAME_MAX];
    char payload[128];
    int h, sent = 0;

    refresh_tasks();
    if (dnd_target_at(x, y, &target) &&
        gui_dnd_service_name(service, sizeof(service), target.pid) == 0 &&
        dnd_service_available(target.pid) &&
        gui_dnd_pack_drop(payload, sizeof(payload), dnd_parcel, target.wid,
                          x - target.x, y - target.y) == 0) {
        h = slip_connect(service);
        if (h >= 0) {
            sent = slip_send(h, K_SLIP_KREC, GUI_DND_VERB_DROP,
                             payload, (uint32_t)strlen(payload)) >= 0;
            (void)slip_close(h);
        }
    }
    if (sent) {
        target.title[sizeof(target.title) - 1] = '\0';
        notify("Dropped %s into %s", dnd_type_name(dnd_ptype), target.title);
    }
    dnd_reset();
}

static void poll_dnd(void)
{
    struct k_mouse m;
    unsigned long now;

    if (!dnd_active)
        return;
    now = uptime_ms();
    memset(&m, 0, sizeof(m));
    if (gui_mouse(&m) != 0 || !m.present) {
        if (now - dnd_started > 3000)
            dnd_reset();
        return;
    }

    if (m.buttons & K_MOUSE_LEFT)
        dnd_saw_down = 1;
    dnd_position_chip((int)m.x, (int)m.y);
    if (now >= dnd_next_probe) {
        dnd_next_probe = now + 70;
        dnd_probe_target((int)m.x, (int)m.y);
    }

    if (dnd_end_pending && !(m.buttons & K_MOUSE_LEFT)) {
        if (dnd_saw_down)
            dnd_complete((int)m.x, (int)m.y);
        else
            dnd_reset();
        return;
    }
    if (now - dnd_started > 30000)
        dnd_reset();
}

static void poll_desktop_service(void)
{
    char buf[K_SLIP_MAX_PAYLOAD + 1];
    struct k_slip_msg meta;

    if (desktop_slip < 0)
        return;
    for (;;) {
        long n = slip_recv(desktop_slip, buf, K_SLIP_MAX_PAYLOAD, 0, &meta);
        /* slip_recv() uses -2 for a nonblocking empty queue. Zero is a
         * valid zero-length message and must still be consumed; treating it
         * as empty leaves that message permanently at the head of the queue. */
        if (n < 0)
            break;
        buf[n] = '\0';
        if (!strcmp(meta.verb, "notify")) {
            notify("%s", buf);
        } else if (!strcmp(meta.verb, "reload")) {
            int rc = reload_wm_config(0);
            if (meta.reply_handle) {
                char reply[256];
                int len = snprintf(reply, sizeof(reply), "%s count=%u rules=%u error=%s",
                                   rc == 0 ? "ok" : "error",
                                   wm_shell_scratch.binds.count,
                                   wm_shell_scratch.rule_count,
                                   wm_reload_error);
                slip_send((int)meta.reply_handle, K_SLIP_REPLY, "ok", reply,
                          (uint32_t)len);
            }
        } else if (!strcmp(meta.verb, "theme")) {
            if (desktop_set_theme(buf) == 0)
                notify("Theme: %s", buf);
            else
                notify("Unknown theme %s", buf);
        } else if (!strcmp(meta.verb, "form")) {
            unsigned mode;
            int action;
            if (!strcmp(buf, "cycle")) {
                action = K_WIN_CTL_CYCLE_FORMATION;
            } else {
                mode = formation_from_name(buf);
                if (strcmp(buf, "free") && mode == K_WM_FORM_FREE &&
                    strcmp(buf, "wingman") && strcmp(buf, "grid") &&
                    strcmp(buf, "deck") && strcmp(buf, "bsp") &&
                    strcmp(buf, "monocle")) {
                    notify("Unknown formation %s", buf);
                    continue;
                }
                action = K_WIN_CTL_SET_FORMATION | ((int)mode << 8);
            }
            win_ctl((uint32_t)active_ws, action);
        } else if (!strcmp(meta.verb, "launch")) {
            desktop_launch_name(buf);
        } else if (!strcmp(meta.verb, "status")) {
            char reply[128];
            if (meta.reply_handle) {
                snprintf(reply, sizeof(reply),
                         "ws:%d form:%d wins:%d cpu:%d%% ram:%d%%",
                         active_ws + 1, active_formation, ntasks,
                         last_cpu_pct, last_ram_pct);
                slip_send((int)meta.reply_handle, K_SLIP_REPLY, "ok", reply,
                          (uint32_t)strlen(reply));
            }
        } else if (!strcmp(meta.verb, GUI_DND_VERB_BEGIN)) {
            uint32_t parcel, ptype;
            if (meta.kind == K_SLIP_KREC &&
                gui_dnd_parse_begin(buf, &parcel, &ptype) == 0)
                dnd_begin(parcel, ptype, meta.sender_pid);
        } else if (!strcmp(meta.verb, GUI_DND_VERB_END)) {
            uint32_t parcel, ptype;
            if (dnd_active && meta.kind == K_SLIP_KREC &&
                meta.sender_pid == dnd_source_pid &&
                gui_dnd_parse_begin(buf, &parcel, &ptype) == 0 &&
                parcel == dnd_parcel && ptype == dnd_ptype)
                dnd_end_pending = 1;
        } else if (!strcmp(meta.verb, GUI_DND_VERB_CANCEL)) {
            uint32_t parcel, ptype;
            if (dnd_active && meta.kind == K_SLIP_KREC &&
                meta.sender_pid == dnd_source_pid &&
                gui_dnd_parse_begin(buf, &parcel, &ptype) == 0 &&
                parcel == dnd_parcel && ptype == dnd_ptype)
                dnd_reset();
        } else if (!strcmp(meta.verb, "rules")) {
            char reply[K_SLIP_MAX_PAYLOAD];
            if (meta.reply_handle) {
                format_window_rules(reply, sizeof(reply));
                slip_send((int)meta.reply_handle, K_SLIP_REPLY, "ok", reply,
                          (uint32_t)strlen(reply));
            }
        }
    }
}

static void init_pulses(void)
{
    struct k_pulse_query q;

    memset(&q, 0, sizeof(q));
    q.seq = 0;
    q.topic_mask = K_TOPIC_WIN | K_TOPIC_PROC | K_TOPIC_PARCEL |
                   K_TOPIC_THEME | K_TOPIC_NET | K_TOPIC_MISSION;
    q.max_out = 0;
    q.timeout_ms = 0;
    if (pulse_poll(&q, 0) >= 0)
        pulse_seq = q.seq;
}

static void poll_pulses(gui_settings *settings, int *wallpaper_dirty,
                        int *shell_dirty, int *popup_dirty)
{
    struct k_pulse_query q;
    struct k_pulse pulses[16];
    int got_win = 0, got_proc = 0, got_parcel = 0, got_theme = 0, got_net = 0;

    for (;;) {
        int n;

        memset(&q, 0, sizeof(q));
        q.seq = pulse_seq;
        q.topic_mask = K_TOPIC_WIN | K_TOPIC_PROC | K_TOPIC_PARCEL |
                       K_TOPIC_THEME | K_TOPIC_NET | K_TOPIC_MISSION;
        q.max_out = 16;
        q.timeout_ms = 0;
        n = pulse_poll(&q, pulses);
        if (n <= 0) {
            if (n == 0)
                pulse_seq = q.seq;
            break;
        }
        pulse_seq = q.seq;
        pulse_burst += (uint32_t)n;
        for (int i = 0; i < n; i++) {
            if (pulses[i].topic & K_TOPIC_MISSION) {
                unsigned slot;
                for (slot = 0; slot < K_MISSION_MAX; slot++)
                    if (mission_flashes[slot].id == pulses[i].arg0) break;
                if (slot == K_MISSION_MAX)
                    for (slot = 0; slot < K_MISSION_MAX; slot++)
                        if (!mission_flashes[slot].id) break;
                if (slot < K_MISSION_MAX) {
                    mission_flashes[slot].id = pulses[i].arg0;
                    if (pulses[i].arg1 < K_MISSION_CHANNELS) {
                        if (pulses[i].kind == K_PULSE_MISSION_USE)
                            mission_flashes[slot].use[pulses[i].arg1] = uptime_ms() + 700;
                        if (pulses[i].kind == K_PULSE_MISSION_DENY)
                            mission_flashes[slot].deny[pulses[i].arg1] = uptime_ms() + 700;
                    }
                }
                if (pulses[i].kind == K_PULSE_MISSION_START) mission_hidden = 0;
                if (pulses[i].kind == K_PULSE_MISSION_END && slot < K_MISSION_MAX)
                    memset(&mission_flashes[slot], 0, sizeof(mission_flashes[slot]));
                *shell_dirty = 1;
            }
            if (pulses[i].topic & K_TOPIC_WIN) {
                got_win = 1;
                if (pulses[i].kind == K_PULSE_WIN_OPEN)
                    apply_window_rules(pulses[i].arg0, (int)pulses[i].arg1,
                                       pulses[i].tag);
                if (pulses[i].kind == K_PULSE_WIN_WS)
                    active_ws = (int)(pulses[i].arg0 & K_WIN_STATE_WS_MASK);
                if (pulses[i].kind == K_PULSE_WIN_FORM &&
                    (int)(pulses[i].arg0 & K_WIN_STATE_WS_MASK) == active_ws)
                    active_formation = (int)(pulses[i].arg1 & K_WIN_STATE_FORM_MASK);
                if (pulses[i].kind == K_PULSE_WM_CONFIG)
                    wm_config_get(&shell_wm_cfg);
            }
            if (pulses[i].topic & K_TOPIC_PROC)
                got_proc = 1;
            if (pulses[i].topic & K_TOPIC_PARCEL)
                got_parcel = 1;
            if (pulses[i].topic & K_TOPIC_THEME)
                got_theme = 1;
            if (pulses[i].topic & K_TOPIC_NET)
                got_net = 1;
        }
        if (n < 16)
            break;
    }

    if (got_proc) {
        reap_children();
        *shell_dirty = 1;
    }
    if (got_win) {
        refresh_tasks();
        *shell_dirty = 1;
        if (popup && popup_kind == POP_LAUNCHER)
            *popup_dirty = 1;
    }
    if (got_parcel) {
        refresh_talon();
        *shell_dirty = 1;
        if (popup && popup_kind == POP_TALON)
            *popup_dirty = 1;
    }
    if (got_net) {
        refresh_net();
        *shell_dirty = 1;
        if (popup && popup_kind == POP_QUICK)
            *popup_dirty = 1;
    }
    if (got_theme) {
        gui_settings_reload();
        gui_settings_get(settings);
        *wallpaper_dirty = 1;
        *shell_dirty = 1;
        if (popup)
            *popup_dirty = 1;
    }
}

/* ----------------------------------------------------- Perch evaluator */

struct expr_parser {
    const char *p;
    int err;
    int depth;
};

static void ep_skip_ws(struct expr_parser *ep)
{
    while (*ep->p == ' ' || *ep->p == '\t')
        ep->p++;
}

static long ep_or(struct expr_parser *ep);

static long ep_primary(struct expr_parser *ep)
{
    unsigned long uv = 0;
    int digits = 0;

    ep_skip_ws(ep);
    if (*ep->p == '(') {
        long v;
        ep->p++;
        v = ep_or(ep);
        ep_skip_ws(ep);
        if (*ep->p != ')') {
            ep->err = 1;
            return 0;
        }
        ep->p++;
        return v;
    }
    if (ep->p[0] == '0' && (ep->p[1] == 'x' || ep->p[1] == 'X')) {
        ep->p += 2;
        while (hex_val(*ep->p) >= 0) {
            unsigned d = (unsigned)hex_val(*ep->p++);
            if (uv > ((unsigned long)CALC_LONG_MAX - d) / 16UL) {
                ep->err = 2;
                return 0;
            }
            uv = uv * 16UL + d;
            digits = 1;
        }
        if (!digits) {
            ep->err = 1;
            return 0;
        }
        return (long)uv;
    }
    if (ep->p[0] == '0' && (ep->p[1] == 'b' || ep->p[1] == 'B')) {
        ep->p += 2;
        while (*ep->p == '0' || *ep->p == '1') {
            unsigned d = (unsigned)(*ep->p++ - '0');
            if (uv > ((unsigned long)CALC_LONG_MAX - d) / 2UL) {
                ep->err = 2;
                return 0;
            }
            uv = uv * 2UL + d;
            digits = 1;
        }
        if (!digits) {
            ep->err = 1;
            return 0;
        }
        return (long)uv;
    }
    if (*ep->p < '0' || *ep->p > '9') {
        ep->err = 1;
        return 0;
    }
    while (*ep->p >= '0' && *ep->p <= '9') {
        unsigned d = (unsigned)(*ep->p++ - '0');
        if (uv > ((unsigned long)CALC_LONG_MAX - d) / 10UL) {
            ep->err = 2;
            return 0;
        }
        uv = uv * 10UL + d;
    }
    return (long)uv;
}

static long ep_unary(struct expr_parser *ep)
{
    long v;

    if (ep->depth >= 32) {
        ep->err = 1;
        return 0;
    }
    ep_skip_ws(ep);
    if (*ep->p == '-' || *ep->p == '+' || *ep->p == '~') {
        char op = *ep->p++;
        ep->depth++;
        v = ep_unary(ep);
        ep->depth--;
        if (ep->err)
            return 0;
        if (op == '-') {
            if (v == CALC_LONG_MIN) {
                ep->err = 2;
                return 0;
            }
            return -v;
        }
        if (op == '~')
            return ~v;
        return v;
    }
    ep->depth++;
    v = ep_primary(ep);
    ep->depth--;
    return v;
}

static long ep_mul(struct expr_parser *ep)
{
    long v = ep_unary(ep);

    for (;;) {
        char op;
        long r;
        if (ep->err)
            return 0;
        ep_skip_ws(ep);
        op = *ep->p;
        if (op != '*' && op != '/' && op != '%')
            return v;
        ep->p++;
        r = ep_unary(ep);
        if (ep->err)
            return 0;
        if (op == '*') {
            if (__builtin_mul_overflow(v, r, &v)) {
                ep->err = 2;
                return 0;
            }
        } else {
            if (r == 0) {
                ep->err = 3;
                return 0;
            }
            if (v == CALC_LONG_MIN && r == -1) {
                ep->err = 2;
                return 0;
            }
            v = op == '/' ? (v / r) : (v % r);
        }
    }
}

static long ep_add(struct expr_parser *ep)
{
    long v = ep_mul(ep);

    for (;;) {
        char op;
        long r;
        if (ep->err)
            return 0;
        ep_skip_ws(ep);
        op = *ep->p;
        if (op != '+' && op != '-')
            return v;
        ep->p++;
        r = ep_mul(ep);
        if (ep->err)
            return 0;
        if (op == '+') {
            if (__builtin_add_overflow(v, r, &v)) {
                ep->err = 2;
                return 0;
            }
        } else {
            if (__builtin_sub_overflow(v, r, &v)) {
                ep->err = 2;
                return 0;
            }
        }
    }
}

static long ep_shift(struct expr_parser *ep)
{
    long v = ep_add(ep);

    for (;;) {
        int dir = 0;
        long r;
        if (ep->err)
            return 0;
        ep_skip_ws(ep);
        if (ep->p[0] == '<' && ep->p[1] == '<')
            dir = 1;
        else if (ep->p[0] == '>' && ep->p[1] == '>')
            dir = 2;
        else
            return v;
        ep->p += 2;
        r = ep_add(ep);
        if (ep->err)
            return 0;
        if (r < 0 || r >= 63) {
            ep->err = 2;
            return 0;
        }
        v = (dir == 1) ? (long)((unsigned long)v << r) : (v >> r);
    }
}

static long ep_and(struct expr_parser *ep)
{
    long v = ep_shift(ep);

    for (;;) {
        if (ep->err)
            return 0;
        ep_skip_ws(ep);
        if (*ep->p != '&')
            return v;
        ep->p++;
        v &= ep_shift(ep);
    }
}

static long ep_xor(struct expr_parser *ep)
{
    long v = ep_and(ep);

    for (;;) {
        if (ep->err)
            return 0;
        ep_skip_ws(ep);
        if (*ep->p != '^')
            return v;
        ep->p++;
        v ^= ep_and(ep);
    }
}

static long ep_or(struct expr_parser *ep)
{
    long v = ep_xor(ep);

    for (;;) {
        if (ep->err)
            return 0;
        ep_skip_ws(ep);
        if (*ep->p != '|')
            return v;
        ep->p++;
        v |= ep_xor(ep);
    }
}

static void eval_perch_query(const char *query, struct perch_eval *out)
{
    const char *q = query;
    struct expr_parser ep;
    uint32_t rgb = 0;
    long val;
    int explicit_eq = 0;

    memset(out, 0, sizeof(*out));
    while (*q == ' ' || *q == '\t')
        q++;
    if (!*q)
        return;

    if (strncmp(q, "@krec", 5) == 0 &&
        (q[5] == '\0' || q[5] == ' ' || q[5] == '\t')) {
        out->valid = 1;
        out->parcel_type = K_PARCEL_TEXT;
        snprintf(out->title, sizeof(out->title),
                 "@krec Typed Record Protocol");
        snprintf(out->subtitle, sizeof(out->subtitle),
                 "Header: @krec col:type ...  |  str int u64 hex bytes ip bool");
        snprintf(out->copy_text, sizeof(out->copy_text),
                 "@krec name:str value:int");
        snprintf(out->copy_label, sizeof(out->copy_label), "@krec schema");
        return;
    }

    if (q[0] == '#' && parse_color_string(q, (int)strlen(q), &rgb) == 0) {
        out->valid = 1;
        out->has_color = 1;
        out->color_rgb = rgb;
        out->parcel_type = K_PARCEL_COLOR;
        snprintf(out->title, sizeof(out->title), "#%06X", rgb);
        snprintf(out->subtitle, sizeof(out->subtitle),
                 "RGB(%u, %u, %u)  -  Enter copies color to Talon",
                 GUI_RED(rgb), GUI_GREEN(rgb), GUI_BLUE(rgb));
        snprintf(out->copy_text, sizeof(out->copy_text), "#%06X", rgb);
        snprintf(out->copy_label, sizeof(out->copy_label), "Color #%06X", rgb);
        return;
    }

    if (*q == '=') {
        explicit_eq = 1;
        q++;
        while (*q == ' ' || *q == '\t')
            q++;
        if (!*q) {
            out->is_error = 1;
            snprintf(out->title, sizeof(out->title), "Evaluator");
            snprintf(out->subtitle, sizeof(out->subtitle),
                     "Type arithmetic, 0x hex, 0b bin, #RRGGBB, or @krec");
            return;
        }
    } else {
        int looks_num = (q[0] >= '0' && q[0] <= '9') ||
                        q[0] == '(' || q[0] == '-' || q[0] == '~';
        if (!looks_num)
            return;
    }

    ep.p = q;
    ep.err = 0;
    ep.depth = 0;
    val = ep_or(&ep);
    ep_skip_ws(&ep);
    if (ep.err || *ep.p != '\0') {
        if (explicit_eq) {
            const char *emsg = ep.err == 3 ? "Division by zero"
                             : ep.err == 2 ? "64-bit integer overflow"
                                           : "Expected + - * / % << >> & | ^ or ()";
            out->is_error = 1;
            snprintf(out->title, sizeof(out->title), "Expression error");
            snprintf(out->subtitle, sizeof(out->subtitle), "%s", emsg);
        }
        return;
    }

    out->valid = 1;
    out->parcel_type = K_PARCEL_NUMBER;
    snprintf(out->title, sizeof(out->title), "%ld", val);
    snprintf(out->subtitle, sizeof(out->subtitle),
             "dec %ld   hex 0x%lx   Enter -> Talon",
             val, (unsigned long)val);
    snprintf(out->copy_text, sizeof(out->copy_text), "%ld", val);
    snprintf(out->copy_label, sizeof(out->copy_label), "%s", q);
}

/* ---------------------------------------------------------------- wallpaper */

static void text_scaled(gui_window *win, int x, int y, const char *s,
                        int scale, uint32_t color)
{
    for (; *s; s++) {
        const uint8_t *g = gui_glyph((unsigned char)*s);

        for (int row = 0; row < GUI_FONT_H; row++)
            for (int col = 0; col < GUI_FONT_W; col++)
                if (g[row] & (0x80 >> col))
                    gui_rect(win, x + col * scale, y + row * scale,
                             scale, scale, color);
        x += GUI_FONT_W * scale;
    }
}

static gui_rc shortcut_rc(int index)
{
    return gui_mkrc(30, shell_top_h() + 34 + index * 86, 188, 70);
}

static void paint_shortcut(gui_window *win, int index, const char *path,
                           const char *sub)
{
    int app = app_index(path);
    gui_rc r = shortcut_rc(index);
    gui_rc icon = gui_mkrc(r.x + 12, r.y + 11, 48, 48);

    if (app < 0)
        return;
    gui_shadow(win, r, 10, gui_mix(GUI_BORDER, GUI_DESK_BOTTOM, 80));
    gui_round_rect(win, r, 10, gui_mix(GUI_SURFACE, GUI_DESK_TOP, 70));
    gui_round_frame(win, r, 10, gui_mix(GUI_EDGE, GUI_DESK_TOP, 100));
    gui_round_rect(win, icon, 12,
                   apps[app].enabled ? apps[app].color : GUI_TEXT_DIM);
    gui_icon(win, icon.x + 10, icon.y + 10, 28, apps[app].icon, GUI_WHITE);
    gui_text(win, r.x + 72, r.y + 15, apps[app].name,
             apps[app].enabled ? GUI_TEXT : GUI_TEXT_DIM, GUI_TRANSPARENT);
    gui_text(win, r.x + 72, r.y + 37, sub, GUI_TEXT_DIM, GUI_TRANSPARENT);
}

static void paint_wallpaper(gui_window *win, const gui_settings *settings)
{
    int h = win->h - dock_h(settings);
    uint32_t top = GUI_DESK_TOP, bottom = GUI_DESK_BOTTOM;

    if (settings->wallpaper == 3) {
        top = gui_mix(GUI_DESK_TOP, 0x4B244AU, 104);
        bottom = gui_mix(GUI_DESK_BOTTOM, 0x19143BU, 80);
    }
    gui_vgradient(win, gui_mkrc(0, 0, win->w, h), top, bottom);

    switch (settings->wallpaper) {
    case 0: /* aurora */
        gui_disc(win, win->w - 110, 120, 340,
                 gui_mix(top, GUI_ACCENT, 30));
        gui_disc(win, win->w - 10, h - 60, 270,
                 gui_mix(bottom, 0x8B5CF6U, 28));
        gui_disc(win, win->w / 2 + 80, -120, 260,
                 gui_mix(top, 0x2DD4BFU, 18));
        break;
    case 1: /* contour */
        for (int i = -6; i < 16; i++)
            gui_line_w(win, 0, 120 + i * 48, win->w,
                       -80 + i * 48, gui_mix(top, GUI_ACCENT, 24), 2);
        break;
    case 2: /* quiet */
        gui_round_frame(win, gui_mkrc(win->w / 2 - 250, h / 2 - 150,
                                      500, 300), 36,
                        gui_mix(top, GUI_TEXT, 18));
        break;
    default: /* sunset */
        gui_disc(win, win->w - 180, h / 2, 250,
                 gui_mix(top, 0xFB7185U, 46));
        gui_disc(win, win->w - 90, h / 2 + 100, 190,
                 gui_mix(bottom, 0xFBBF24U, 28));
        break;
    }

    text_scaled(win, win->w - 420, h - 164, "Kestrel", 3,
                gui_mix(bottom, GUI_TEXT, settings->light ? 70 : 40));
    gui_draw_text_aa(win, win->w - 418, h - 106,
                     "Avionics Desktop  -  Super: Perch  Alt+1..4: Workspaces",
                     FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                     GUI_TEXT_DIM, GUI_TRANSPARENT);

    paint_shortcut(win, 0, "/bin/gfiles", "Home folder");
    paint_shortcut(win, 1, "/bin/browser", "Start browsing");
    paint_shortcut(win, 2, "/bin/terminal", "Shell & tools");
}

/* ----------------------------------------------------- Top Telemetry Panel */

static void close_popup(void);
static void open_popup(enum popup_kind kind, int sw, int sh,
                       const gui_settings *settings);

static void task_title(const char *src, char out[20], int max_chars)
{
    int i;

    if (max_chars < 1)
        max_chars = 1;
    if (max_chars > 18)
        max_chars = 18;
    for (i = 0; i < max_chars && src[i]; i++)
        out[i] = src[i];
    if (src[i] && i >= 3) {
        out[i - 3] = '.';
        out[i - 2] = '.';
        out[i - 1] = '.';
    }
    out[i] = '\0';
}

static void paint_topbar(gui_window *win, gui_ui *ui)
{
    char clock_s[32], talon_lbl[24], cpu_s[16], ram_s[16];
    int compact_bar = win->w < 920;
    int small_h = shell_small_h();
    int small_w = shell_small_w();
    int body_h = gui_ui_font_h();
    int x = 8;
    int clock_w, net_w, spark_w, talon_w, right_x;
    gui_rc clock_rc, net_rc, spark_rc;
    int ws_tasks[MAX_TASKS], n_ws_tasks = 0;

    gui_rect(win, 0, 0, win->w, shell_top_h(), gui_mix(GUI_PANEL, GUI_BLACK, 26));
    gui_rect(win, 0, shell_top_h() - 1, win->w, 1, GUI_EDGE);

    /* 1. [Perch] Apps button + Super badge */
    perch_btn_rc = gui_mkrc(x, 4, compact_bar ? 84 : 104, shell_top_h() - 8);
    {
        int hov = gui_hit(perch_btn_rc, ui->mx, ui->my);
        int act = popup_kind == POP_LAUNCHER;
        uint32_t bg = act ? GUI_ACCENT_DARK
                    : hov ? GUI_PANEL_HI
                          : gui_mix(GUI_SURFACE, GUI_PANEL, 128);
        uint32_t bd = act ? GUI_ACCENT : hov ? GUI_EDGE : GUI_BORDER;

        gui_fill_round_rect(win, perch_btn_rc, 7, bg);
        gui_stroke_round_rect(win, perch_btn_rc, 7, 1, bd);
        gui_icon(win, perch_btn_rc.x + 7, perch_btn_rc.y + 5, 16,
                 GUI_ICON_APPS, act ? GUI_WHITE : GUI_ACCENT);
        gui_draw_text_aa(win, perch_btn_rc.x + 26,
                         shell_text_center_y(perch_btn_rc.y, perch_btn_rc.h, small_h),
                         "Perch", FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         act ? GUI_WHITE : GUI_TEXT, GUI_TRANSPARENT);
        if (!compact_bar) {
            gui_rc sup = gui_mkrc(perch_btn_rc.x + perch_btn_rc.w - 34,
                                  perch_btn_rc.y + 4, 28, small_h + 6);
            gui_draw_pill(win, sup,
                          act ? gui_mix(GUI_ACCENT, GUI_BLACK, 80) : GUI_SUNKEN,
                          (long)(act ? GUI_WHITE : GUI_EDGE));
            gui_draw_text_aa(win, sup.x + 5,
                             shell_text_center_y(sup.y, sup.h, small_h), "Sup",
                             FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                             act ? GUI_WHITE : GUI_TEXT_DIM, GUI_TRANSPARENT);
        }
        if (clicked(ui, perch_btn_rc)) {
            if (popup_kind == POP_LAUNCHER)
                close_popup();
            else
                open_popup(POP_LAUNCHER, win->w, win->h, 0);
        }
    }
    x += perch_btn_rc.w + 8;

    /* 2. Wind-Hover Workspaces 1 2 3 4 pill strip */
    {
        int ws_w = compact_bar ? 28 : 32;
        int ws_strip_w = K_WM_MAX_WORKSPACES * ws_w +
                         (K_WM_MAX_WORKSPACES - 1) * 3 + 6;
        gui_rc strip = gui_mkrc(x, 3, ws_strip_w, shell_top_h() - 6);

        gui_fill_round_rect(win, strip, 8, GUI_SUNKEN);
        gui_stroke_round_rect(win, strip, 8, 1, GUI_BORDER);

        for (int ws = 0; ws < K_WM_MAX_WORKSPACES; ws++) {
            gui_rc wr = gui_mkrc(x + 3 + ws * (ws_w + 3), 5, ws_w, shell_top_h() - 10);
            int is_act = (ws == active_ws);
            int hov = gui_hit(wr, ui->mx, ui->my);
            int win_cnt = 0;
            char num[2];

            for (int k = 0; k < ntasks; k++) {
                int w_ws = (int)((tasks[k].state >> K_WIN_STATE_WS_SHIFT) &
                                 K_WIN_STATE_WS_MASK);
                int pinned = (tasks[k].state & K_WIN_STATE_PINNED) != 0;
                if (w_ws == ws || pinned)
                    win_cnt++;
            }

            if (is_act) {
                gui_fill_round_rect(win, wr, 6, GUI_ACCENT_DARK);
                gui_stroke_round_rect(win, wr, 6, 1, GUI_ACCENT);
            } else if (hov) {
                gui_fill_round_rect(win, wr, 6, GUI_PANEL_HI);
                gui_stroke_round_rect(win, wr, 6, 1, GUI_EDGE);
            }

            num[0] = (char)('1' + ws);
            num[1] = '\0';
            gui_draw_text_aa(win, wr.x + (wr.w - small_w) / 2,
                             shell_text_center_y(wr.y, wr.h - 4, small_h), num,
                             FONT_SMALL, is_act ? FONT_BOLD : FONT_REGULAR,
                             FONT_ROMAN,
                             is_act ? GUI_WHITE
                                    : (win_cnt > 0 ? GUI_TEXT : GUI_TEXT_DIM),
                             GUI_TRANSPARENT);

            if (win_cnt > 0) {
                int dots = win_cnt > 4 ? 4 : win_cnt;
                int total_dw = dots * 4 + (dots - 1) * 2;
                int dx = wr.x + (wr.w - total_dw) / 2;
                uint32_t dc = is_act ? GUI_WHITE : GUI_ACCENT;

                for (int d = 0; d < dots; d++)
                    gui_rect(win, dx + d * 6, wr.y + wr.h - 4, 3, 2, dc);
            }

            if (clicked(ui, wr)) {
                if (win_ctl((uint32_t)ws, K_WIN_CTL_SWITCH_WS) == 0) {
                    active_ws = ws;
                    refresh_tasks();
                }
            }
        }
        x += ws_strip_w + 8;
    }

    /* 3. Flight formation selector */
    {
        static const char *const form_names[] = { "FREE", "WING", "GRID", "DECK", "BSP", "MONO" };
        static const char *const form_toasts[] = {
            "Formation: Free Flight", "Formation: Wingman Split",
            "Formation: Grid Patrol", "Formation: Deck Stack",
            "Formation: BSP Canopy", "Formation: Monocle Focus"
        };
        unsigned mode = (unsigned)active_formation & K_WIN_STATE_FORM_MASK;
        gui_rc fr = gui_mkrc(x, 4, compact_bar ? 52 : 64, shell_top_h() - 8);
        int hov = gui_hit(fr, ui->mx, ui->my);

        gui_fill_round_rect(win, fr, 7, mode ? GUI_ACCENT_DARK : GUI_SUNKEN);
        gui_stroke_round_rect(win, fr, 7, 1,
                              hov || mode ? GUI_ACCENT : GUI_BORDER);
        gui_draw_text_aa(win, fr.x + (fr.w - gui_measure_text_aa(form_names[mode], FONT_SMALL,
                         FONT_REGULAR, FONT_ROMAN, 0)) / 2,
                         shell_text_center_y(fr.y, fr.h, small_h),
                         form_names[mode], FONT_SMALL,
                         mode ? FONT_BOLD : FONT_REGULAR, FONT_ROMAN,
                         mode ? GUI_WHITE : GUI_TEXT_DIM, GUI_TRANSPARENT);
        if (clicked(ui, fr) &&
            win_ctl((uint32_t)active_ws, K_WIN_CTL_CYCLE_FORMATION) == 0) {
            active_formation = (active_formation + 1) % (int)K_WM_FORM_COUNT;
            notify("%s", form_toasts[active_formation & K_WIN_STATE_FORM_MASK]);
            refresh_tasks();
        }
        x += fr.w + 8;
    }

    /* 4. Right telemetry cluster */
    mission_btn_rc = gui_mkrc(x, 4,
        gui_measure_text_aa("Missions", FONT_BODY, FONT_REGULAR, FONT_ROMAN, 0) + 24,
        shell_top_h() - 8);
    if (gui_button_ex(win, mission_btn_rc, "Missions", ui, 1, mission_hud != NULL))
        mission_hidden = !mission_hidden;
    x += mission_btn_rc.w + 8;
    clock_text(clock_s, sizeof(clock_s), win->w >= 1160);
    clock_w = gui_measure_text_aa(clock_s, FONT_BODY, FONT_REGULAR,
                                  FONT_ROMAN, 0) + 18;
    net_w = 30 + gui_measure_text_aa(net_online ? "NET" : "OFF", FONT_SMALL,
                                 FONT_BOLD, FONT_ROMAN, 0);
    spark_w = compact_bar ? 104 : 124;
    talon_w = compact_bar ? 96 : 134;

    right_x = win->w - 8 - clock_w;
    clock_rc = gui_mkrc(right_x, 4, clock_w, shell_top_h() - 8);

    right_x -= (4 + net_w);
    net_rc = gui_mkrc(right_x, 4, net_w, shell_top_h() - 8);

    right_x -= (4 + spark_w);
    spark_rc = gui_mkrc(right_x, 4, spark_w, shell_top_h() - 8);

    right_x -= (4 + talon_w);
    talon_btn_rc = gui_mkrc(right_x, 4, talon_w, shell_top_h() - 8);

    /* Clock pill */
    {
        int hov = gui_hit(clock_rc, ui->mx, ui->my);
        gui_fill_round_rect(win, clock_rc, 7,
                            hov ? GUI_PANEL_HI : GUI_SUNKEN);
        gui_stroke_round_rect(win, clock_rc, 7, 1,
                              hov ? GUI_EDGE : GUI_BORDER);
        gui_draw_text_aa(win, clock_rc.x + 9,
                         shell_text_center_y(clock_rc.y, clock_rc.h, body_h),
                         clock_s, FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT, GUI_TRANSPARENT);
        if (clicked(ui, clock_rc)) {
            if (popup_kind == POP_QUICK)
                close_popup();
            else
                open_popup(POP_QUICK, win->w, win->h, 0);
        }
    }

    /* Network badge */
    {
        int hov = gui_hit(net_rc, ui->mx, ui->my);
        uint32_t nc = net_online ? GUI_OK : GUI_TEXT_DIM;
        gui_fill_round_rect(win, net_rc, 7,
                            hov ? GUI_PANEL_HI : GUI_SUNKEN);
        gui_stroke_round_rect(win, net_rc, 7, 1,
                              net_online ? gui_mix(GUI_OK, GUI_BORDER, 140)
                                         : GUI_BORDER);
        gui_icon(win, net_rc.x + 6, net_rc.y + 5, 16, GUI_ICON_NETWORK, nc);
        gui_draw_text_aa(win, net_rc.x + 24,
                         shell_text_center_y(net_rc.y, net_rc.h, small_h),
                         net_online ? "NET" : "OFF",
                         FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         net_online ? GUI_OK : GUI_TEXT_DIM,
                         GUI_TRANSPARENT);
        if (clicked(ui, net_rc)) {
            if (popup_kind == POP_QUICK)
                close_popup();
            else
                open_popup(POP_QUICK, win->w, win->h, 0);
        }
    }

    /* Live CPU & RAM mini sparklines */
    {
        int hov = gui_hit(spark_rc, ui->mx, ui->my);
        int half = (spark_rc.w - 10) / 2;
        gui_rc cpu_sp = gui_mkrc(spark_rc.x + 4, spark_rc.y + 10,
                                 half - 2, spark_rc.h - 12);
        gui_rc ram_sp = gui_mkrc(spark_rc.x + 6 + half, spark_rc.y + 10,
                                 half - 2, spark_rc.h - 12);

        gui_fill_round_rect(win, spark_rc, 7,
                            hov ? GUI_PANEL_HI : GUI_SUNKEN);
        gui_stroke_round_rect(win, spark_rc, 7, 1,
                              hov ? GUI_EDGE : GUI_BORDER);
        snprintf(cpu_s, sizeof(cpu_s), "C%d%%", last_cpu_pct);
        snprintf(ram_s, sizeof(ram_s), "M%d%%", last_ram_pct);
        gui_draw_text_aa(win, spark_rc.x + 4, spark_rc.y + 1, cpu_s,
                         FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         GUI_OK, GUI_TRANSPARENT);
        gui_draw_text_aa(win, spark_rc.x + 6 + half, spark_rc.y + 1, ram_s,
                         FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         GUI_ACCENT, GUI_TRANSPARENT);
        gui_draw_sparkline(win, cpu_sp, cpu_hist, SPARK_SAMPLES, 100,
                           GUI_OK, (long)GUI_OK);
        gui_draw_sparkline(win, ram_sp, ram_hist, SPARK_SAMPLES, 100,
                           GUI_ACCENT, (long)GUI_ACCENT);
        if (clicked(ui, spark_rc))
            launch_app(app_index("/bin/sysmon"));
    }

    /* Talon Shelf button */
    {
        int hov = gui_hit(talon_btn_rc, ui->mx, ui->my);
        int act = popup_kind == POP_TALON;
        char cnt_s[8];
        gui_rc cnt_rc = gui_mkrc(talon_btn_rc.x + 5, talon_btn_rc.y + 4,
                                 18, 18);

        gui_fill_round_rect(win, talon_btn_rc, 7,
                            act ? GUI_ACCENT_DARK
                                : (hov ? GUI_PANEL_HI : GUI_SUNKEN));
        gui_stroke_round_rect(win, talon_btn_rc, 7, 1,
                              act ? GUI_ACCENT : (hov ? GUI_EDGE : GUI_BORDER));

        snprintf(cnt_s, sizeof(cnt_s), "%d", ntalon);
        gui_draw_pill(win, cnt_rc,
                      ntalon > 0 ? (act ? GUI_ACCENT : GUI_ACCENT_DARK)
                                 : GUI_PANEL,
                      (long)(ntalon > 0 ? GUI_ACCENT : GUI_BORDER));
        gui_draw_text_aa(win, cnt_rc.x + 6, cnt_rc.y + 3, cnt_s,
                         FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         ntalon > 0 ? GUI_WHITE : GUI_TEXT_DIM,
                         GUI_TRANSPARENT);

        if (ntalon > 0 && talon_slots[0].has_color) {
            gui_fill_round_rect(win, gui_mkrc(talon_btn_rc.x + 27,
                                              talon_btn_rc.y + 6, 14, 14),
                                3, talon_slots[0].color_rgb);
            gui_stroke_round_rect(win, gui_mkrc(talon_btn_rc.x + 27,
                                                talon_btn_rc.y + 6, 14, 14),
                                  3, 1, GUI_EDGE);
        }

        if (ntalon == 0) {
            snprintf(talon_lbl, sizeof(talon_lbl), "Talon");
        } else if (talon_slots[0].info.label[0]) {
            snprintf(talon_lbl, sizeof(talon_lbl), "%s",
                     talon_slots[0].info.label);
        } else if (talon_slots[0].preview[0]) {
            snprintf(talon_lbl, sizeof(talon_lbl), "%s",
                     talon_slots[0].preview);
        } else {
            snprintf(talon_lbl, sizeof(talon_lbl), "Parcel #%u",
                     talon_slots[0].info.id);
        }
        {
            int tx = talon_btn_rc.x +
                     ((ntalon > 0 && talon_slots[0].has_color) ? 45 : 27);
            int max_tw = talon_btn_rc.x + talon_btn_rc.w - tx - 5;
            if (max_tw > 12) {
                gui_draw_text_aa_run(win, tx, talon_btn_rc.y + 7, talon_lbl,
                                     -1, FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                                     act ? GUI_WHITE
                                         : (ntalon > 0 ? GUI_TEXT : GUI_TEXT_DIM),
                                     GUI_TRANSPARENT, max_tw, 1);
            }
        }
        if (clicked(ui, talon_btn_rc)) {
            if (popup_kind == POP_TALON)
                close_popup();
            else
                open_popup(POP_TALON, win->w, win->h, 0);
        }
    }

    /* 4. Middle: Active workspace task pills */
    for (int i = 0; i < ntasks; i++) {
        int w_ws = (int)((tasks[i].state >> K_WIN_STATE_WS_SHIFT) &
                         K_WIN_STATE_WS_MASK);
        int pinned = (tasks[i].state & K_WIN_STATE_PINNED) != 0;
        if (w_ws == active_ws || pinned)
            ws_tasks[n_ws_tasks++] = i;
    }

    {
        int mid_x = x;
        int mid_end = right_x - 8;
        int avail = mid_end - mid_x;

        if (n_ws_tasks == 0 && avail > 120) {
            char hint[48];
            snprintf(hint, sizeof(hint), "WS %d  -  Clear airspace",
                     active_ws + 1);
            gui_draw_text_aa_run(win, mid_x + 4, 10, hint, -1,
                                 FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                                 GUI_TEXT_DIM, GUI_TRANSPARENT,
                                 avail - 8, 1);
        } else if (n_ws_tasks > 0 && avail >= 48) {
            int pill_w = avail / n_ws_tasks;
            if (pill_w > 174)
                pill_w = 174;
            if (pill_w < 54)
                pill_w = 54;

            for (int j = 0; j < n_ws_tasks && mid_x + pill_w <= mid_end; j++) {
                const struct k_winsummary *t = &tasks[ws_tasks[j]];
                int focused = (t->state & K_WIN_STATE_FOCUSED) != 0;
                int minimized = (t->state & K_WIN_STATE_MINIMIZED) != 0;
                int pinned = (t->state & K_WIN_STATE_PINNED) != 0;
                gui_rc pr = gui_mkrc(mid_x, 4, pill_w - 4, shell_top_h() - 8);
                int show_pin = pr.w >= 96;
                int show_close = pr.w >= 76;
                gui_rc close_rc = show_close
                    ? gui_mkrc(pr.x + pr.w - 18, pr.y + 5, 14, 16)
                    : gui_mkrc(0, 0, 0, 0);
                gui_rc pin_rc = show_pin
                    ? gui_mkrc(pr.x + pr.w - 34, pr.y + 5, 14, 16)
                    : gui_mkrc(0, 0, 0, 0);
                int hov = gui_hit(pr, ui->mx, ui->my);
                uint32_t bg = focused ? GUI_ACCENT_DARK
                            : hov ? GUI_PANEL_HI
                                  : gui_mix(GUI_SURFACE, GUI_PANEL, 128);
                uint32_t bd = focused ? GUI_ACCENT
                            : pinned ? GUI_WARN
                                     : (hov ? GUI_EDGE : GUI_BORDER);
                char ttl[20];
                int text_max;

                gui_fill_round_rect(win, pr, 7, bg);
                gui_stroke_round_rect(win, pr, 7, 1, bd);
                gui_icon(win, pr.x + 6, pr.y + 5, 16,
                         title_icon(t->title),
                         focused ? GUI_WHITE
                                 : (minimized ? GUI_TEXT_DIM : GUI_ACCENT));

                text_max = (show_pin ? pin_rc.x : (show_close ? close_rc.x
                                                              : pr.x + pr.w)) -
                           (pr.x + 26) - 2;
                if (text_max >= 12) {
                    task_title(t->title, ttl, text_max / 6 + 2);
                    gui_draw_text_aa_run(win, pr.x + 25, pr.y + 7, ttl, -1,
                                         FONT_SMALL,
                                         focused ? FONT_BOLD : FONT_REGULAR,
                                         FONT_ROMAN,
                                         focused ? GUI_WHITE
                                                 : (minimized ? GUI_TEXT_DIM
                                                              : GUI_TEXT),
                                         GUI_TRANSPARENT, text_max, 1);
                }

                if (show_pin) {
                    int phov = gui_hit(pin_rc, ui->mx, ui->my);
                    if (pinned || phov) {
                        gui_draw_pill(win, pin_rc,
                                      pinned ? GUI_WARN : GUI_PANEL,
                                      (long)(pinned ? GUI_WARN : GUI_EDGE));
                    }
                    gui_draw_text_aa(win, pin_rc.x + 4, pin_rc.y + 2, "P",
                                     FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                                     pinned ? GUI_TEXT_INV : GUI_TEXT_DIM,
                                     GUI_TRANSPARENT);
                }
                if (show_close) {
                    int chov = gui_hit(close_rc, ui->mx, ui->my);
                    if (chov)
                        gui_fill_round_rect(win, close_rc, 4, GUI_ERROR);
                    gui_draw_text_aa(win, close_rc.x + 4, close_rc.y + 2, "x",
                                     FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                                     chov ? GUI_WHITE : GUI_TEXT_DIM,
                                     GUI_TRANSPARENT);
                }

                if (minimized)
                    gui_rect(win, pr.x + 8, pr.y + pr.h - 2, pr.w - 16, 2,
                             GUI_TEXT_DIM);

                if (show_close && clicked(ui, close_rc)) {
                    win_ctl(t->wid, K_WIN_CTL_CLOSE);
                    refresh_tasks();
                } else if (show_pin && clicked(ui, pin_rc)) {
                    win_ctl(t->wid, K_WIN_CTL_TOGGLE_PIN);
                    refresh_tasks();
                    notify(pinned ? "Unpinned %s" : "Pinned %s across workspaces",
                           t->title);
                } else if (right_clicked(ui, pr)) {
                    win_ctl(t->wid, K_WIN_CTL_TOGGLE_PIN);
                    refresh_tasks();
                    notify(pinned ? "Unpinned %s" : "Pinned %s across workspaces",
                           t->title);
                } else if (clicked(ui, pr)) {
                    if (focused && !minimized)
                        win_ctl(t->wid, K_WIN_CTL_MINIMIZE);
                    else
                        win_ctl(t->wid, K_WIN_CTL_RESTORE);
                    refresh_tasks();
                }
                mid_x += pill_w;
            }
        }
    }
}

/* ----------------------------------------------------------- bottom dock */

static void paint_dock(gui_window *win, gui_ui *ui,
                       const gui_settings *settings)
{
    int bar_h = dock_h(settings);
    int y = win->h - bar_h;
    int item_h = shell_dock_item_h(settings->compact);
    int item_y = y + (bar_h - item_h) / 2;
    int x = 14;
    int status_w = 194;
    int hangar_w = 136;
    int max_x = win->w - status_w - hangar_w - 32;

    gui_rect(win, 0, y, win->w, bar_h, gui_mix(GUI_PANEL, GUI_BLACK, 20));
    gui_rect(win, 0, y, win->w, 1, GUI_EDGE);

    for (int i = 0; i < NAPPS; i++) {
        gui_rc r;
        int running;

        if (!apps[i].pinned_dock)
            continue;
        if (x + item_h + 8 > max_x)
            break;
        r = gui_mkrc(x, item_y, item_h, item_h);
        running = task_running_for_app(&apps[i]);
        {
            int hov = gui_hit(r, ui->mx, ui->my);
            uint32_t bg = hov ? GUI_PANEL_HI : GUI_SURFACE;
            uint32_t bd = running ? GUI_ACCENT : (hov ? GUI_EDGE : GUI_BORDER);

            gui_fill_round_rect(win, r, 10, bg);
            gui_stroke_round_rect(win, r, 10, 1, bd);
            gui_fill_round_rect(win, gui_mkrc(r.x + 5, r.y + 5,
                                              r.w - 10, r.h - 10),
                                7,
                                apps[i].enabled ? apps[i].color : GUI_TEXT_DIM);
            gui_icon(win, r.x + 9, r.y + 9, r.w - 18, apps[i].icon,
                     GUI_WHITE);
            if (running) {
                gui_fill_round_rect(win, gui_mkrc(r.x + r.w / 2 - 6,
                                                  y + bar_h - 4, 12, 3),
                                    1, GUI_ACCENT);
            }
            if (clicked(ui, r))
                launch_app(i);
            else if (right_clicked(ui, r)) {
                /* Right-click parks a running app (Hangar); on a dock icon
                 * that is not running it opens the Mission briefing so the
                 * launch-time grant review stays reachable for every app. */
                if (running) {
                    int ti = task_for_app(&apps[i]);
                    if (ti >= 0)
                        park_task(&tasks[ti]);
                } else {
                    open_brief(i);
                }
            }
        }
        x += item_h + 8;
    }

    if (x + 120 < max_x) {
        gui_draw_text_aa(win, x + 8, y + (bar_h - 12) / 2,
                         "Super: Perch   Ctrl+T: Talon   Alt+1..4: WS",
                         FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
    }

    hangar_btn_rc = gui_mkrc(win->w - status_w - hangar_w - 22, item_y,
                             hangar_w, item_h);
    if (gui_button_ex(win, hangar_btn_rc, 0, ui, 1,
                      popup_kind == POP_HANGAR)) {
        if (popup_kind == POP_HANGAR)
            close_popup();
        else
            open_popup(POP_HANGAR, win->w, win->h, settings);
    }
    {
        gui_rc hr = hangar_btn_rc;
        uint32_t fg = popup_kind == POP_HANGAR ? GUI_WHITE : GUI_ACCENT;
        int gx = hr.x + 12, gy = hr.y + (item_h - 18) / 2;
        char line[24];

        /* Hangar glyph: a bay roof over an arrow settling to the floor. */
        gui_line_aa(win, gx, gy + 7, gx + 9, gy + 1, fg);
        gui_line_aa(win, gx + 9, gy + 1, gx + 18, gy + 7, fg);
        gui_rect(win, gx, gy + 7, 2, 11, fg);
        gui_rect(win, gx + 16, gy + 7, 2, 11, fg);
        gui_rect(win, gx + 8, gy + 6, 2, 8, fg);
        gui_rect(win, gx + 6, gy + 11, 6, 2, fg);
        gui_rect(win, gx + 7, gy + 13, 4, 2, fg);
        gui_rect(win, gx + 3, gy + 16, 12, 2, fg);
        snprintf(line, sizeof(line), "Hangar  %d", nhangar);
        gui_draw_text_aa(win, hr.x + 38, hr.y + (item_h - 12) / 2, line,
                         FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         popup_kind == POP_HANGAR ? GUI_WHITE : GUI_TEXT,
                         GUI_TRANSPARENT);
        if (nhangar > 0)
            gui_fill_circle(win, hr.x + hr.w - 14, hr.y + item_h / 2, 4,
                            0xF59E0BU);
    }

    quick_btn_rc = gui_mkrc(win->w - status_w - 12, item_y, status_w, item_h);
    if (gui_button_ex(win, quick_btn_rc, 0, ui, 1,
                      popup_kind == POP_QUICK)) {
        if (popup_kind == POP_QUICK)
            close_popup();
        else
            open_popup(POP_QUICK, win->w, win->h, settings);
    }
    {
        uint64_t um = 0, tm = 0;
        int mp = memory_percent(&um, &tm);
        char line[32];

        gui_icon(win, quick_btn_rc.x + 10,
                 quick_btn_rc.y + (item_h - 18) / 2,
                 18, GUI_ICON_SETTINGS,
                 popup_kind == POP_QUICK ? GUI_WHITE : GUI_ACCENT);
        snprintf(line, sizeof(line), "Control  %d%%", mp);
        gui_draw_text_aa(win, quick_btn_rc.x + 34,
                         quick_btn_rc.y + (item_h - 12) / 2,
                         line, FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         popup_kind == POP_QUICK ? GUI_WHITE : GUI_TEXT,
                         GUI_TRANSPARENT);
        gui_icon(win, quick_btn_rc.x + quick_btn_rc.w - 28,
                 quick_btn_rc.y + (item_h - 18) / 2,
                 18, GUI_ICON_POWER,
                 popup_kind == POP_QUICK ? GUI_WHITE : GUI_TEXT_DIM);
    }
}

static void paint_toast(gui_window *win)
{
    gui_rc r;
    int w;

    if (!toast[0] || uptime_ms() >= toast_until)
        return;
    w = gui_text_w(toast) + 58;
    if (w > 640)
        w = 640;
    r = gui_mkrc(win->w - w - 18, shell_top_h() + 14, w, 50);
    gui_shadow(win, r, 10, gui_mix(GUI_BORDER, GUI_DESK_BOTTOM, 80));
    gui_round_rect(win, r, 10, GUI_PANEL);
    gui_round_frame(win, r, 10, GUI_ACCENT);
    gui_round_rect(win, gui_mkrc(r.x + 10, r.y + 9, 32, 32), 8,
                   GUI_ACCENT_DARK);
    gui_icon(win, r.x + 18, r.y + 17, 16, GUI_ICON_CHECK, GUI_WHITE);
    gui_push_clip(win, gui_mkrc(r.x + 50, r.y, r.w - 58, r.h));
    gui_text(win, r.x + 50, r.y + 17, toast, GUI_TEXT, GUI_TRANSPARENT);
    gui_pop_clip(win);
}

static void paint_shell(gui_window *win, gui_ui *ui,
                        const gui_settings *settings)
{
    paint_topbar(win, ui);
    if (!shell_wm_cfg.hide_dock)
        paint_dock(win, ui, settings);
    paint_toast(win);
}

/* ----------------------------------------------------------------- popups */

static void close_popup(void)
{
    if (popup)
        gui_close(popup);
    popup = 0;
    popup_kind = POP_NONE;
    power_confirm = -1;
}

static void open_popup(enum popup_kind kind, int sw, int sh,
                       const gui_settings *settings)
{
    gui_settings cur_s;
    int w, h, x, y, dh;
    const char *title = "Panel";

    if (!settings) {
        gui_settings_get(&cur_s);
        settings = &cur_s;
    }
    if (kind == POP_NONE) {
        close_popup();
        return;
    }
    close_popup();
    dh = dock_h(settings);

    if (kind == POP_LAUNCHER) {
        refresh_app_availability();
        refresh_tasks();
        w = sw - 28 < LAUNCH_W ? sw - 28 : LAUNCH_W;
        h = sh - shell_top_h() - dh - 20 < LAUNCH_H ? sh - shell_top_h() - dh - 20 : LAUNCH_H;
        x = 10;
        y = shell_top_h() + 6;
        title = "Kestrel Perch";
    } else if (kind == POP_TALON) {
        refresh_talon();
        w = sw - 28 < TALON_W ? sw - 28 : TALON_W;
        h = sh - shell_top_h() - dh - 20 < TALON_H ? sh - shell_top_h() - dh - 20 : TALON_H;
        x = sw - w - 10;
        y = shell_top_h() + 6;
        title = "Talon Visual Shelf";
    } else if (kind == POP_HANGAR) {
        refresh_hangar();
        w = sw - 28 < HANGAR_W ? sw - 28 : HANGAR_W;
        h = sh - shell_top_h() - dh - 20 < HANGAR_H ? sh - shell_top_h() - dh - 20 : HANGAR_H;
        x = (sw - w) / 2;
        y = sh - dh - h - 8;
        title = "Hangar";
    } else {
        w = sw - 28 < QUICK_W ? sw - 28 : QUICK_W;
        h = sh - shell_top_h() - dh - 20 < QUICK_H ? sh - shell_top_h() - dh - 20 : QUICK_H;
        x = sw - w - 10;
        y = sh - dh - h - 8;
        title = "Quick settings";
    }

    popup = gui_open(title, x, y, w, h, K_WIN_NODECOR);
    if (!popup) {
        notify("Could not open %s", title);
        return;
    }
    popup_kind = kind;
    memset(&popup_ui, 0, sizeof(popup_ui));
    perch_scroll = 0;
    perch_sel = 0;
    talon_scroll = 0;
    hangar_scroll = 0;
    hangar_confirm = -1;
    if (kind == POP_LAUNCHER) {
        search[0] = '\0';
        memset(&searchbox, 0, sizeof(searchbox));
        searchbox.buf = search;
        searchbox.cap = sizeof(search);
        searchbox.focus = 1;
    }
}

static void copy_eval_to_talon(const struct perch_eval *ev)
{
    const char *mime = ev->parcel_type == K_PARCEL_NUMBER ? "text/x-number"
                     : ev->parcel_type == K_PARCEL_COLOR  ? "text/x-color"
                                                          : "text/plain";
    if (parcel_put(ev->parcel_type, mime, ev->copy_label,
                   ev->copy_text, (uint32_t)strlen(ev->copy_text)) >= 0) {
        refresh_talon();
        notify("Copied %s to Talon", ev->copy_text);
    } else {
        notify("Failed to copy to Talon");
    }
}

static int perch_is_url(const char *q)
{
    return !strncmp(q, "http://", 7) || !strncmp(q, "https://", 8) ||
           !strncmp(q, "kestrel://", 10);
}

static void perch_open_url(const char *url)
{
    char *argv[3];
    int pid;

    argv[0] = wm_browser;
    argv[1] = (char *)url;
    argv[2] = 0;
    pid = spawn_home_cwd(wm_browser, argv);
    if (pid >= 0) {
        if (nchildren < MAX_CHILDREN)
            children[nchildren++] = pid;
        notify("Opening %s", url);
    } else {
        notify("Could not open browser");
    }
}

/* Execute a Perch ':' command. Returns nonzero when the popup should close. */
static int run_perch_command(const char *query)
{
    char cmd[96], arg[64];
    struct k_wm_config cfg;
    const char *sp;
    size_t len;

    if (query[0] != ':')
        return 0;
    memset(cmd, 0, sizeof(cmd));
    memset(arg, 0, sizeof(arg));
    sp = strchr(query, ' ');
    len = sp ? (size_t)(sp - query) : strlen(query);
    if (len >= sizeof(cmd))
        len = sizeof(cmd) - 1;
    memcpy(cmd, query, len);
    if (sp) {
        while (*sp == ' ')
            sp++;
        strncpy(arg, sp, sizeof(arg) - 1);
    }
    if (wm_config_get(&cfg) < 0)
        memset(&cfg, 0, sizeof(cfg));

    if (!strcmp(cmd, ":form")) {
        unsigned mode = K_WM_FORM_COUNT;
        int action;
        if (!strcmp(arg, "cycle")) {
            action = K_WIN_CTL_CYCLE_FORMATION;
        } else {
            if (!strcmp(arg, "wing")) mode = K_WM_FORM_WINGMAN;
            else if (!strcmp(arg, "grid")) mode = K_WM_FORM_GRID;
            else if (!strcmp(arg, "deck")) mode = K_WM_FORM_DECK;
            else if (!strcmp(arg, "bsp")) mode = K_WM_FORM_BSP;
            else if (!strcmp(arg, "mono")) mode = K_WM_FORM_MONOCLE;
            else if (!strcmp(arg, "free")) mode = K_WM_FORM_FREE;
            else if (!strcmp(arg, "wingman")) mode = K_WM_FORM_WINGMAN;
            else if (!strcmp(arg, "monocle")) mode = K_WM_FORM_MONOCLE;
            if (mode == K_WM_FORM_COUNT)
                return 1;
            action = K_WIN_CTL_SET_FORMATION | ((int)mode << 8);
        }
        win_ctl((uint32_t)active_ws, action);
        return 1;
    }
    if (!strcmp(cmd, ":theme")) {
        if (desktop_set_theme(arg) == 0)
            notify("Theme: %s", arg);
        return 1;
    }
    if (!strcmp(cmd, ":reload")) {
        reload_wm_config(0);
        return 1;
    }
    if (!strcmp(cmd, ":park")) {
        if (ntasks > 0 && hangar_park(tasks[0].pid, 0) >= 0)
            notify("Parked %s", tasks[0].title);
        return 1;
    }

    if (!strcmp(cmd, ":gaps")) {
        cfg.gaps_inner = cfg.gaps_outer = (uint32_t)parse_u32_text(arg);
    } else if (!strcmp(cmd, ":border")) {
        cfg.border_width = (uint32_t)parse_u32_text(arg);
    } else if (!strcmp(cmd, ":ratio")) {
        cfg.master_ratio_pct = (uint32_t)parse_u32_text(arg);
    } else if (!strcmp(cmd, ":barless")) {
        cfg.titlebar_mode = K_WM_TITLE_NONE;
    } else if (!strcmp(cmd, ":bar")) {
        cfg.titlebar_mode = K_WM_TITLE_FULL;
    } else if (!strcmp(cmd, ":dock")) {
        cfg.hide_dock = !cfg.hide_dock;
        cfg.bottom_inset = cfg.hide_dock ? 0 : DOCK_H_FULL;
    } else {
        return 1;
    }
    if (wm_config_set(&cfg) == 0)
        shell_wm_cfg = cfg;
    return 1;
}

/* Paint Kestrel Perch. Returns:
 *   >= 0  app index to launch
 *   -2    close popup
 *   -1    stay open */
static int paint_launcher(gui_window *win, gui_ui *ui)
{
    struct perch_eval evres;
    int win_matches[MAX_TASKS], nwin_matches = 0;
    int app_matches[NAPPS], app_scores[NAPPS], napp_matches = 0;
    int margin = 14, gap = 8;
    int cols = win->w >= 540 ? 3 : 2;
    int bar_w = 12;
    int view_x = margin, view_y = 92;
    int view_w = win->w - 2 * margin - bar_w - 4;
    int view_h = win->h - view_y - 28;
    int cell_w = (view_w - (cols - 1) * gap) / cols;
    int cur_y = 0, total_h = 0;
    int launch = -1;
    int activate_win = -1;
    int copy_eval = 0;
    int entered = 0;
    gui_rc search_rc = gui_mkrc(48, 48, win->w - 64, 32);

    gui_clear(win, GUI_PANEL);
    gui_hgradient(win, gui_mkrc(0, 0, win->w, 38),
                  gui_mix(GUI_PANEL, GUI_ACCENT, 28), GUI_PANEL);
    gui_icon(win, 14, 9, 20, GUI_ICON_APPS, GUI_ACCENT);
    gui_draw_text_aa(win, 40, 11, "Kestrel Perch", FONT_BODY, FONT_BOLD,
                     FONT_ROMAN, GUI_TEXT, GUI_TRANSPARENT);
    if (gui_icon_button(win, gui_mkrc(win->w - 38, 6, 30, 26),
                        GUI_ICON_CLOSE, 0, ui, 1, 0))
        return -2;

    gui_icon(win, 18, 53, 20, GUI_ICON_SEARCH, GUI_ACCENT);
    if (gui_textbox(win, search_rc, &searchbox, ui))
        entered = 1;

    eval_perch_query(search, &evres);

    /* Filter open windows across all workspaces when searching. */
    if (search[0]) {
        for (int i = 0; i < ntasks; i++) {
            if (fuzzy_score(tasks[i].title, search) > 0)
                win_matches[nwin_matches++] = i;
        }
    }

    /* Filter and sort apps by fuzzy score (enabled first on ties). */
    for (int i = 0; i < NAPPS; i++) {
        int sc = search[0]
            ? (fuzzy_score(apps[i].name, search) * 2 +
               fuzzy_score(apps[i].desc, search))
            : (apps[i].enabled ? 200 : 50);
        if (sc > 0) {
            app_matches[napp_matches] = i;
            app_scores[napp_matches] = sc + (apps[i].enabled ? 20 : 0);
            napp_matches++;
        }
    }
    for (int i = 1; i < napp_matches; i++) {
        int ai = app_matches[i], sc = app_scores[i], j = i - 1;
        while (j >= 0 && app_scores[j] < sc) {
            app_matches[j + 1] = app_matches[j];
            app_scores[j + 1] = app_scores[j];
            j--;
        }
        app_matches[j + 1] = ai;
        app_scores[j + 1] = sc;
    }

    if (entered) {
        if (search[0] == ':') {
            if (run_perch_command(search))
                return -2;
        } else if (perch_is_url(search)) {
            perch_open_url(search);
            return -2;
        } else if (evres.valid) {
            copy_eval = 1;
        } else if (nwin_matches > 0) {
            activate_win = win_matches[0];
        } else {
            for (int i = 0; i < napp_matches; i++) {
                if (apps[app_matches[i]].enabled) {
                    launch = app_matches[i];
                    break;
                }
            }
        }
    }

    /* Compute scrollable virtual content height first. */
    if (evres.valid || evres.is_error)
        total_h += 64;
    if (nwin_matches > 0)
        total_h += 22 + nwin_matches * 36 + 6;
    if (napp_matches > 0) {
        int rows = (napp_matches + cols - 1) / cols;
        total_h += 22 + rows * 68;
    } else if (!evres.valid && !evres.is_error && nwin_matches == 0) {
        total_h += 40;
    }

    if (ui->wheel && gui_hit(gui_mkrc(view_x, view_y, view_w + bar_w + 4,
                                      view_h), ui->mx, ui->my)) {
        perch_scroll -= ui->wheel * 34;
        ui->wheel = 0;
    }
    {
        int max_scroll = total_h - view_h;
        if (max_scroll < 0)
            max_scroll = 0;
        if (perch_scroll < 0)
            perch_scroll = 0;
        if (perch_scroll > max_scroll)
            perch_scroll = max_scroll;
        gui_scrollbar(win, gui_mkrc(win->w - margin - bar_w, view_y,
                                    bar_w, view_h),
                      total_h > 0 ? total_h : 1, view_h, &perch_scroll, ui);
    }

    gui_push_clip(win, gui_mkrc(view_x, view_y, view_w, view_h));
    cur_y = view_y - perch_scroll;

    /* 1. Inline Perch Evaluator card */
    if (evres.valid || evres.is_error) {
        gui_rc er = gui_mkrc(view_x, cur_y, view_w, 56);
        uint32_t bd = evres.is_error ? GUI_WARN : GUI_ACCENT;
        uint32_t bg = evres.is_error
            ? gui_mix(GUI_SURFACE_ALT, GUI_WARN, 24)
            : gui_mix(GUI_SURFACE_ALT, GUI_ACCENT, 26);

        gui_fill_round_rect(win, er, 8, bg);
        gui_stroke_round_rect(win, er, 8, 1, bd);
        if (evres.has_color) {
            gui_fill_round_rect(win, gui_mkrc(er.x + 12, er.y + 12, 32, 32),
                                7, evres.color_rgb);
            gui_stroke_round_rect(win, gui_mkrc(er.x + 12, er.y + 12, 32, 32),
                                  7, 1, GUI_EDGE);
        } else {
            gui_draw_pill(win, gui_mkrc(er.x + 12, er.y + 15, 44, 24),
                          evres.is_error ? GUI_WARN : GUI_ACCENT_DARK,
                          (long)bd);
            gui_draw_text_aa(win, er.x + 21, er.y + 21,
                             evres.is_error ? "ERR" : "EVAL",
                             FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                             GUI_WHITE, GUI_TRANSPARENT);
        }
        {
            int tx = er.x + (evres.has_color ? 56 : 68);
            gui_draw_text_aa_run(win, tx, er.y + 8, evres.title, -1,
                                 FONT_BODY, FONT_BOLD, FONT_ROMAN,
                                 GUI_TEXT, GUI_TRANSPARENT,
                                 er.w - (tx - er.x) - 96, 1);
            gui_draw_text_aa_run(win, tx, er.y + 31, evres.subtitle, -1,
                                 FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                                 GUI_TEXT_DIM, GUI_TRANSPARENT,
                                 er.w - (tx - er.x) - 14, 1);
        }
        if (evres.valid) {
            gui_rc cp = gui_mkrc(er.x + er.w - 84, er.y + 12, 74, 22);
            gui_draw_pill(win, cp, GUI_ACCENT_DARK, (long)GUI_ACCENT);
            gui_draw_text_aa(win, cp.x + 8, cp.y + 5, "Enter Copy",
                             FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                             GUI_WHITE, GUI_TRANSPARENT);
            if (clicked(ui, er) && gui_hit(gui_mkrc(view_x, view_y,
                                                    view_w, view_h),
                                           ui->up_x, ui->up_y)) {
                copy_eval = 1;
            }
        }
        cur_y += 64;
    }

    /* 2. Matching open windows across workspaces */
    if (nwin_matches > 0) {
        gui_draw_text_aa(win, view_x, cur_y + 2,
                         "OPEN WINDOWS (CLICK TO SWITCH & FOCUS)",
                         FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
        cur_y += 22;
        for (int k = 0; k < nwin_matches; k++) {
            const struct k_winsummary *t = &tasks[win_matches[k]];
            int w_ws = (int)((t->state >> K_WIN_STATE_WS_SHIFT) &
                             K_WIN_STATE_WS_MASK);
            int pinned = (t->state & K_WIN_STATE_PINNED) != 0;
            gui_rc wr = gui_mkrc(view_x, cur_y, view_w, 32);
            int hov = gui_hit(wr, ui->mx, ui->my);
            char ws_s[16];

            gui_fill_round_rect(win, wr, 7,
                                hov ? GUI_PANEL_HI : GUI_SURFACE_ALT);
            gui_stroke_round_rect(win, wr, 7, 1,
                                  hov ? GUI_ACCENT : GUI_BORDER);
            gui_icon(win, wr.x + 8, wr.y + 7, 18, title_icon(t->title),
                     GUI_ACCENT);
            gui_draw_text_aa_run(win, wr.x + 32, wr.y + 8, t->title, -1,
                                 FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                                 GUI_TEXT, GUI_TRANSPARENT,
                                 wr.w - 130, 1);
            snprintf(ws_s, sizeof(ws_s), pinned ? "PIN" : "WS %d", w_ws + 1);
            gui_draw_pill(win, gui_mkrc(wr.x + wr.w - 92, wr.y + 6, 46, 20),
                          pinned ? GUI_WARN : GUI_ACCENT_DARK,
                          (long)(pinned ? GUI_WARN : GUI_ACCENT));
            gui_draw_text_aa(win, wr.x + wr.w - 83, wr.y + 10, ws_s,
                             FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                             pinned ? GUI_TEXT_INV : GUI_WHITE,
                             GUI_TRANSPARENT);
            gui_draw_text_aa(win, wr.x + wr.w - 40, wr.y + 10, "Focus",
                             FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                             GUI_TEXT_DIM, GUI_TRANSPARENT);
            if (clicked(ui, wr) && gui_hit(gui_mkrc(view_x, view_y,
                                                    view_w, view_h),
                                           ui->up_x, ui->up_y)) {
                activate_win = win_matches[k];
            }
            cur_y += 36;
        }
        cur_y += 6;
    }

    /* 3. Applications grid */
    if (napp_matches > 0) {
        gui_draw_text_aa(win, view_x, cur_y + 2,
                         search[0] ? "APPLICATIONS" : "ALL APPLICATIONS",
                         FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
        cur_y += 22;
        for (int k = 0; k < napp_matches; k++) {
            int idx = app_matches[k];
            int col = k % cols;
            int row = k / cols;
            gui_rc card = gui_mkrc(view_x + col * (cell_w + gap),
                                   cur_y + row * 68, cell_w, 60);
            gui_rc icon = gui_mkrc(card.x + 8, card.y + 10, 40, 40);
            int hov = gui_hit(card, ui->mx, ui->my);

            gui_fill_round_rect(win, card, 8,
                                hov && apps[idx].enabled
                                    ? GUI_PANEL_HI : GUI_SURFACE_ALT);
            gui_stroke_round_rect(win, card, 8, 1,
                                  hov && apps[idx].enabled
                                      ? GUI_ACCENT : GUI_EDGE);
            gui_round_rect(win, icon, 10,
                           apps[idx].enabled ? apps[idx].color : GUI_TEXT_DIM);
            gui_icon(win, icon.x + 8, icon.y + 8, 24, apps[idx].icon,
                     GUI_WHITE);
            gui_draw_text_aa_run(win, card.x + 56, card.y + 10, apps[idx].name,
                                 -1, FONT_BODY, FONT_BOLD, FONT_ROMAN,
                                 apps[idx].enabled ? GUI_TEXT : GUI_TEXT_DIM,
                                 GUI_TRANSPARENT, card.w - 64, 1);
            gui_draw_text_aa_run(win, card.x + 56, card.y + 33,
                                 apps[idx].enabled ? apps[idx].desc
                                                   : "Not installed",
                                 -1, FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                                 GUI_TEXT_DIM, GUI_TRANSPARENT,
                                 card.w - 64, 1);

            if (clicked(ui, card) &&
                gui_hit(gui_mkrc(view_x, view_y, view_w, view_h),
                        ui->up_x, ui->up_y)) {
                launch = gui_hit(gui_mkrc(card.x + card.w - 48, card.y + 34, 44, 22),
                                 ui->up_x, ui->up_y) ? -10 - idx : idx;
            }
            gui_fill_round_rect(win, gui_mkrc(card.x + card.w - 50, card.y + 33, 46, 23),
                                4, GUI_SUNKEN);
            gui_draw_text_aa(win, card.x + card.w - 44, card.y + 38, "Brief",
                             FONT_SMALL, FONT_BOLD, FONT_ROMAN, GUI_ACCENT, GUI_TRANSPARENT);
            if (right_clicked(ui, card)) launch = -10 - idx;
        }
    } else if (!evres.valid && !evres.is_error && nwin_matches == 0) {
        gui_draw_text_aa(win, view_x, cur_y + 10,
                         "No matching apps, windows, or expressions.",
                         FONT_BODY, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
    }

    gui_pop_clip(win);

    gui_rect(win, 0, win->h - 24, win->w, 24, GUI_SUNKEN);
    gui_draw_text_aa(win, margin, win->h - 18,
                     "Tip: =2+2*8, #60A5FA, URLs, window titles, or :form/:theme commands",
                     FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                     GUI_TEXT_DIM, GUI_TRANSPARENT);

    if (copy_eval && evres.valid) {
        copy_eval_to_talon(&evres);
        return -2;
    }
    if (activate_win >= 0 && activate_win < ntasks) {
        win_ctl(tasks[activate_win].wid, K_WIN_CTL_RESTORE);
        refresh_tasks();
        return -2;
    }
    return launch;
}

/* ----------------------------------------------------- Talon Visual Shelf */

static const char *parcel_type_tag(uint32_t t, uint32_t *color_out)
{
    switch (t) {
    case K_PARCEL_URL:    *color_out = 0x3B82F6U; return "URL";
    case K_PARCEL_COLOR:  *color_out = 0xEC4899U; return "COLOR";
    case K_PARCEL_KREC:   *color_out = 0x8B5CF6U; return "KREC";
    case K_PARCEL_PATH:   *color_out = 0xF59E0BU; return "PATH";
    case K_PARCEL_NUMBER: *color_out = 0x14B8A6U; return "NUM";
    case K_PARCEL_IMAGE:  *color_out = 0x64748BU; return "IMG";
    case K_PARCEL_TEXT:
    default:              *color_out = 0x0EA5E9U; return "TEXT";
    }
}

static void promote_talon_slot(int idx)
{
    struct k_parcel_info info;
    char *buf;
    long got;
    int new_id;

    if (idx < 0 || idx >= ntalon)
        return;
    info = talon_slots[idx].info;
    if (info.size > K_PARCEL_MAX_BYTES)
        return;
    buf = malloc(info.size ? info.size : 1);
    if (!buf) {
        notify("Out of memory promoting parcel");
        return;
    }
    got = parcel_get(info.id, &info, buf, info.size);
    if (got < 0) {
        free(buf);
        notify("Parcel #%u no longer available", info.id);
        refresh_talon();
        return;
    }
    info.mime[sizeof(info.mime) - 1] = '\0';
    info.label[sizeof(info.label) - 1] = '\0';
    new_id = parcel_put(info.type, info.mime, info.label, buf, (uint32_t)got);
    free(buf);
    if (new_id >= 0) {
        refresh_talon();
        notify("Promoted %s to Talon slot 0 (#%d)",
               info.label[0] ? info.label : "parcel", new_id);
    } else {
        notify("Could not promote parcel #%u", info.id);
    }
}

static int paint_talon_shelf(gui_window *win, gui_ui *ui)
{
    int margin = 14, bar_w = 12, row_h = 54;
    int view_y = 48, view_h = win->h - view_y - 30;
    int view_w = win->w - 2 * margin - bar_w - 4;
    int total_h = ntalon > 0 ? ntalon * row_h : 60;
    int max_scroll = total_h - view_h;
    int clicked_slot = -1;
    char hdr_badge[24];

    gui_clear(win, GUI_PANEL);
    gui_hgradient(win, gui_mkrc(0, 0, win->w, 40),
                  gui_mix(GUI_PANEL, GUI_ACCENT, 26), GUI_PANEL);
    gui_draw_text_aa(win, 14, 12, "Talon Visual Shelf", FONT_BODY, FONT_BOLD,
                     FONT_ROMAN, GUI_TEXT, GUI_TRANSPARENT);
    snprintf(hdr_badge, sizeof(hdr_badge), "%d / %d slots",
             ntalon, K_PARCEL_MAX_SLOTS);
    gui_badge(win, gui_mkrc(win->w - 134, 8, 86, 24), hdr_badge, GUI_ACCENT);
    if (gui_icon_button(win, gui_mkrc(win->w - 40, 7, 30, 26),
                        GUI_ICON_CLOSE, 0, ui, 1, 0))
        return -2;

    if (max_scroll < 0)
        max_scroll = 0;
    if (ui->wheel && gui_hit(gui_mkrc(margin, view_y, view_w + bar_w + 4,
                                      view_h), ui->mx, ui->my)) {
        talon_scroll -= ui->wheel * 36;
        ui->wheel = 0;
    }
    if (talon_scroll < 0)
        talon_scroll = 0;
    if (talon_scroll > max_scroll)
        talon_scroll = max_scroll;

    gui_scrollbar(win, gui_mkrc(win->w - margin - bar_w, view_y,
                                bar_w, view_h),
                  total_h, view_h, &talon_scroll, ui);

    gui_push_clip(win, gui_mkrc(margin, view_y, view_w, view_h));
    if (ntalon == 0) {
        gui_card(win, gui_mkrc(margin, view_y + 4, view_w, 64));
        gui_draw_text_aa(win, margin + 14, view_y + 18,
                         "Talon clipboard is empty", FONT_BODY, FONT_BOLD,
                         FONT_ROMAN, GUI_TEXT, GUI_TRANSPARENT);
        gui_draw_text_aa(win, margin + 14, view_y + 40,
                         "Copy text, colors, or Perch results to populate MRU",
                         FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
    } else {
        for (int i = 0; i < ntalon; i++) {
            const struct talon_slot *ts = &talon_slots[i];
            int cy = view_y + i * row_h - talon_scroll;
            gui_rc card = gui_mkrc(margin, cy, view_w, row_h - 6);
            int hov = gui_hit(card, ui->mx, ui->my);
            uint32_t tcol = GUI_ACCENT;
            const char *ttag = parcel_type_tag(ts->info.type, &tcol);
            struct gui_tm tm;
            char meta[48], sz[16], tm_s[16];
            int tx;

            gui_fill_round_rect(win, card, 8,
                                i == 0 ? gui_mix(GUI_SURFACE_ALT, GUI_ACCENT, 22)
                                       : (hov ? GUI_PANEL_HI : GUI_SURFACE_ALT));
            gui_stroke_round_rect(win, card, 8, 1,
                                  i == 0 ? GUI_ACCENT
                                         : (hov ? GUI_EDGE : GUI_BORDER));

            /* Type pill */
            gui_draw_pill(win, gui_mkrc(card.x + 8, card.y + 12, 48, 22),
                          gui_mix(tcol, GUI_SURFACE, 150), (long)tcol);
            gui_draw_text_aa(win, card.x + 15, card.y + 17, ttag,
                             FONT_SMALL, FONT_BOLD, FONT_ROMAN,
                             GUI_TEXT, GUI_TRANSPARENT);

            tx = card.x + 64;
            if (ts->has_color) {
                gui_rc sw = gui_mkrc(tx, card.y + 10, 28, 28);
                gui_fill_round_rect(win, sw, 6, ts->color_rgb);
                gui_stroke_round_rect(win, sw, 6, 1, GUI_EDGE);
                tx += 36;
            }

            if (ts->info.size < 1024)
                snprintf(sz, sizeof(sz), "%uB", ts->info.size);
            else
                snprintf(sz, sizeof(sz), "%uK", ts->info.size / 1024);
            if (ts->info.time > 0) {
                gui_gmtime(ts->info.time, &tm);
                snprintf(tm_s, sizeof(tm_s), "%02d:%02d:%02d",
                         tm.hour, tm.min, tm.sec);
            } else {
                snprintf(tm_s, sizeof(tm_s), "--:--");
            }
            snprintf(meta, sizeof(meta), "%s  %s  #%u", sz, tm_s, ts->info.id);

            int meta_w = gui_measure_text_aa(meta, FONT_SMALL, FONT_REGULAR,
                                             FONT_ROMAN, 0);
            gui_draw_text_aa_run(win, tx, card.y + 6,
                                 ts->info.label[0] ? ts->info.label : ttag,
                                 -1, FONT_BODY, FONT_BOLD, FONT_ROMAN,
                                 GUI_TEXT, GUI_TRANSPARENT,
                                 card.x + card.w - tx - meta_w - 14, 1);
            gui_draw_text_aa(win, card.x + card.w - meta_w - 8,
                             card.y + 8, meta, FONT_SMALL, FONT_REGULAR,
                             FONT_ROMAN, GUI_TEXT_DIM, GUI_TRANSPARENT);
            gui_draw_text_aa_run(win, tx, card.y + 29,
                                 ts->preview[0] ? ts->preview : "(binary payload)",
                                 -1, FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                                 GUI_TEXT_DIM, GUI_TRANSPARENT,
                                 card.x + card.w - tx - 10, 1);

            if (clicked(ui, card) &&
                gui_hit(gui_mkrc(margin, view_y, view_w, view_h),
                        ui->up_x, ui->up_y)) {
                clicked_slot = i;
            }
        }
    }
    gui_pop_clip(win);

    gui_rect(win, 0, win->h - 24, win->w, 24, GUI_SUNKEN);
    gui_draw_text_aa(win, margin, win->h - 18,
                     "Click any parcel to promote it to active MRU slot 0",
                     FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                     GUI_TEXT_DIM, GUI_TRANSPARENT);

    if (clicked_slot >= 0) {
        promote_talon_slot(clicked_slot);
        return -1;
    }
    return -1;
}

/* --------------------------------------------------------- Quick settings */

static int read_volume(void)
{
    char line[32];
    int fd = open("/dev/mixer", O_RDONLY);
    if (fd < 0)
        return -1;
    long n = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (n < 8 || memcmp(line, "volume=", 7))
        return -1;
    line[n] = 0;
    return atoi(line + 7);
}

static int write_volume(int volume)
{
    char line[8];
    int fd = open("/dev/mixer", O_WRONLY);
    if (fd < 0)
        return -1;
    int n = snprintf(line, sizeof(line), "%d\n", volume);
    long result = write(fd, line, n);
    close(fd);
    return result == n ? 0 : -1;
}

static int paint_quick(gui_window *win, gui_ui *ui, gui_settings *settings)
{
    struct gui_tm tm;
    struct k_cpuinfo cpu;
    uint64_t used_mib, total_mib;
    int mem_pct = memory_percent(&used_mib, &total_mib);
    char line[96], ip[16];
    int changed = 0;

    gui_clear(win, GUI_PANEL);
    gui_hgradient(win, gui_mkrc(0, 0, win->w, 42),
                  gui_mix(GUI_PANEL, GUI_ACCENT, 24), GUI_PANEL);
    gui_draw_text_aa(win, 16, 13, "Quick Control", FONT_BODY, FONT_BOLD,
                     FONT_ROMAN, GUI_TEXT, GUI_TRANSPARENT);
    if (gui_icon_button(win, gui_mkrc(win->w - 40, 7, 32, 28),
                        GUI_ICON_CLOSE, 0, ui, 1, 0))
        return -2;

    gui_gmtime(gui_time(), &tm);
    snprintf(line, sizeof(line), "%02d:%02d", tm.hour, tm.min);
    text_scaled(win, 18, 54, line, 2, GUI_TEXT);
    snprintf(line, sizeof(line), "%s, %d %s %d", gui_day_name(tm.wday),
             tm.day, gui_month_name(tm.mon), tm.year);
    gui_text(win, 20, 90, line, GUI_TEXT_DIM, GUI_TRANSPARENT);

    gui_card(win, gui_mkrc(16, 118, win->w - 32, 72));
    gui_icon(win, 30, 132, 28, GUI_ICON_NETWORK,
             net_online ? GUI_OK : GUI_TEXT_DIM);
    gui_text(win, 70, 130,
             net_online ? "Network connected" : "Network offline",
             GUI_TEXT, GUI_TRANSPARENT);
    if (net_online) {
        ip_ntoa(net_cache.ip, ip);
        snprintf(line, sizeof(line), "%s  gateway available", ip);
    } else {
        snprintf(line, sizeof(line), "No configured network interface");
    }
    gui_text(win, 70, 154, line, GUI_TEXT_DIM, GUI_TRANSPARENT);

    gui_text(win, 20, 206, "Memory", GUI_TEXT_DIM, GUI_TRANSPARENT);
    snprintf(line, sizeof(line), "%llu / %llu MiB",
             (unsigned long long)used_mib, (unsigned long long)total_mib);
    gui_text(win, win->w - gui_text_w(line) - 20, 206, line, GUI_TEXT,
             GUI_TRANSPARENT);
    gui_progress(win, gui_mkrc(20, 230, win->w - 40, 12), mem_pct,
                 mem_pct > 85 ? GUI_ERROR : GUI_ACCENT);

    memset(&cpu, 0, sizeof(cpu));
    cpuinfo(&cpu);
    snprintf(line, sizeof(line), "%u CPU%s online", cpu.online,
             cpu.online == 1 ? "" : "s");
    gui_badge(win, gui_mkrc(20, 256, 136, 26), line, GUI_OK);
    snprintf(line, sizeof(line), "WS %d / %d", active_ws + 1,
             K_WM_MAX_WORKSPACES);
    gui_badge(win, gui_mkrc(166, 256, 92, 26), line, GUI_ACCENT);

    {
        int volume = read_volume();
        int target = volume;
        gui_text(win, 20, 298, "Volume", GUI_TEXT_DIM, GUI_TRANSPARENT);
        if (gui_button_ex(win, gui_mkrc(20, 322, 32, 28), "-", ui, volume >= 0, 0))
            target = volume < 5 ? 0 : volume - 5;
        gui_progress(win, gui_mkrc(64, 330, win->w - 190, 12),
                     volume < 0 ? 0 : volume, volume < 0 ? GUI_TEXT_DIM : GUI_ACCENT);
        snprintf(line, sizeof(line), volume < 0 ? "N/A" : "%d%%", volume);
        gui_text(win, win->w - 112, 328, line, GUI_TEXT_DIM, GUI_TRANSPARENT);
        if (gui_button_ex(win, gui_mkrc(win->w - 52, 322, 32, 28), "+", ui, volume >= 0, 0))
            target = volume > 95 ? 100 : volume + 5;
        if (target != volume && write_volume(target) != 0)
            notify("Could not update volume");
    }

    {
        int light = settings->light;
        int compact = settings->compact;

        if (gui_toggle(win, 20, 370, "Daylight mode", &light, ui)) {
            settings->light = light;
            settings->preset = light ? GUI_THEME_DAYLIGHT
                                     : GUI_THEME_AVIONICS_DARK;
            changed = 1;
        }
        if (gui_toggle(win, 196, 370, "Compact dock", &compact, ui)) {
            settings->compact = compact;
            changed = 1;
        }
    }

    if (changed) {
        if (gui_settings_save(settings) != 0)
            notify("Could not save desktop settings");
        else
            notify("Appearance updated");
    }

    if (power_confirm < 0) {
        if (gui_icon_button(win, gui_mkrc(20, win->h - 42, 126, 30),
                            GUI_ICON_SETTINGS, "Settings", ui, 1, 0)) {
            launch_app(app_index("/bin/settings"));
            return -2;
        }
        if (gui_icon_button(win,
                            gui_mkrc(win->w - 148, win->h - 42, 128, 30),
                            GUI_ICON_POWER, "Power", ui, 1, 0))
            power_confirm = K_POWER_REBOOT;
    } else {
        gui_text(win, 20, win->h - 37, "Restart or shut down?",
                 GUI_WARN, GUI_TRANSPARENT);
        if (gui_button(win, gui_mkrc(win->w - 226, win->h - 44, 66, 32),
                       "Restart", ui))
            syscall(SYS_POWER, K_POWER_REBOOT, 0, 0, 0);
        if (gui_button(win, gui_mkrc(win->w - 154, win->h - 44, 64, 32),
                       "Halt", ui))
            syscall(SYS_POWER, K_POWER_HALT, 0, 0, 0);
        if (gui_button(win, gui_mkrc(win->w - 84, win->h - 44, 64, 32),
                       "Cancel", ui))
            power_confirm = -1;
    }
    return -1;
}

/* ------------------------------------------------------------- Hangar */

static int paint_hangar(gui_window *win, gui_ui *ui)
{
    int margin = 14, bar_w = 12, gap = 10;
    int view_y = 64, view_h = win->h - view_y - 30;
    int view_w = win->w - 2 * margin - bar_w - 4;
    int card_w = (view_w - gap) / 2, card_h = 164, row_h = card_h + gap;
    int rows = (nhangar + 1) / 2;
    int total_h = rows > 0 ? rows * row_h : 80;
    int max_scroll = total_h - view_h;
    int sweep = (int)((uptime_ms() / 30) % (K_HANGAR_THUMB_H + 40)) - 20;
    int resume_idx = -1, discard_idx = -1;
    char badge[24];

    gui_clear(win, GUI_PANEL);
    gui_hgradient(win, gui_mkrc(0, 0, win->w, 40),
                  gui_mix(GUI_PANEL, 0xF59E0BU, 30), GUI_PANEL);
    gui_draw_text_aa(win, 14, 12, "Hangar", FONT_BODY, FONT_BOLD,
                     FONT_ROMAN, GUI_TEXT, GUI_TRANSPARENT);
    snprintf(badge, sizeof(badge), "%d / %d bays", nhangar, K_HANGAR_BAYS);
    gui_badge(win, gui_mkrc(win->w - 152, 8, 104, 24), badge, 0xF59E0BU);
    if (gui_icon_button(win, gui_mkrc(win->w - 40, 7, 30, 26),
                        GUI_ICON_CLOSE, 0, ui, 1, 0))
        return -2;
    gui_draw_text_aa(win, 14, 44,
                     "Parked apps are sealed to disk with their memory, "
                     "registers, files and windows - even across reboots.",
                     FONT_SMALL, FONT_REGULAR, FONT_ROMAN, GUI_TEXT_DIM,
                     GUI_TRANSPARENT);

    if (max_scroll < 0)
        max_scroll = 0;
    if (ui->wheel && gui_hit(gui_mkrc(margin, view_y, view_w + bar_w + 4,
                                      view_h), ui->mx, ui->my)) {
        hangar_scroll -= ui->wheel * 48;
        ui->wheel = 0;
    }
    if (hangar_scroll < 0)
        hangar_scroll = 0;
    if (hangar_scroll > max_scroll)
        hangar_scroll = max_scroll;
    gui_scrollbar(win, gui_mkrc(win->w - margin - bar_w, view_y, bar_w,
                                view_h),
                  total_h, view_h, &hangar_scroll, ui);

    gui_push_clip(win, gui_mkrc(margin, view_y, view_w, view_h));
    if (nhangar == 0) {
        gui_card(win, gui_mkrc(margin, view_y + 4, view_w, 76));
        gui_draw_text_aa(win, margin + 14, view_y + 18,
                         "All bays are clear", FONT_BODY, FONT_BOLD,
                         FONT_ROMAN, GUI_TEXT, GUI_TRANSPARENT);
        gui_draw_text_aa(win, margin + 14, view_y + 40,
                         "Park an app with the arrow button in its title bar,",
                         FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
        gui_draw_text_aa(win, margin + 14, view_y + 56,
                         "or right-click a running app in the dock.",
                         FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         GUI_TEXT_DIM, GUI_TRANSPARENT);
    }
    for (int i = 0; i < nhangar; i++) {
        const struct k_hangar_info *hb = &hangar_bays[i];
        int cx = margin + (i % 2) * (card_w + gap);
        int cy = view_y + (i / 2) * row_h - hangar_scroll;
        gui_rc card = gui_mkrc(cx, cy, card_w, card_h);
        gui_rc thumb = gui_mkrc(cx + 10, cy + 10, K_HANGAR_THUMB_W,
                                K_HANGAR_THUMB_H);
        gui_rc resume_rc = gui_mkrc(cx + 10, cy + card_h - 40, 112, 30);
        gui_rc drop_rc = gui_mkrc(cx + card_w - 40, cy + card_h - 40, 30, 30);
        int hov = gui_hit(card, ui->mx, ui->my);
        int tx = thumb.x + thumb.w + 12, tw = card.x + card.w - tx - 8;
        struct gui_tm tm;
        char line[48], bayname[12];

        if (cy + card_h < view_y || cy > view_y + view_h)
            continue;
        gui_fill_round_rect(win, card, 10, hov ? GUI_PANEL_HI
                                               : GUI_SURFACE_ALT);
        gui_stroke_round_rect(win, card, 10, 1, hov ? 0xF59E0BU : GUI_BORDER);

        /* The frozen window, with a slow sensor sweep across it. */
        if (hangar_has_thumb[i])
            gui_bitmap(win, thumb.x, thumb.y, thumb.w, thumb.h,
                       hangar_thumbs[i], K_HANGAR_THUMB_W);
        else
            gui_rect(win, thumb.x, thumb.y, thumb.w, thumb.h, GUI_SUNKEN);
        if (sweep >= 0 && sweep < thumb.h)
            gui_fill_rect_alpha(win, thumb.x, thumb.y + sweep, thumb.w, 2,
                                0xF59E0BU, 90);
        gui_frame(win, thumb.x - 1, thumb.y - 1, thumb.w + 2, thumb.h + 2,
                  GUI_EDGE);

        snprintf(bayname, sizeof(bayname), "BAY %02u", hb->bay);
        gui_badge(win, gui_mkrc(tx, cy + 10, 64, 22), bayname, 0xF59E0BU);
        gui_draw_text_aa_run(win, tx, cy + 38, hb->name, -1, FONT_BODY,
                             FONT_BOLD, FONT_ROMAN, GUI_TEXT,
                             GUI_TRANSPARENT, tw, 1);
        gui_draw_text_aa_run(win, tx, cy + 58,
                             hb->nwins ? hb->title : "(no window)", -1,
                             FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                             GUI_TEXT_DIM, GUI_TRANSPARENT, tw, 1);
        gui_gmtime(hb->parked_at, &tm);
        snprintf(line, sizeof(line), "Parked %02d:%02d UTC", tm.hour, tm.min);
        gui_draw_text_aa(win, tx, cy + 76, line, FONT_SMALL, FONT_REGULAR,
                         FONT_ROMAN, GUI_TEXT_DIM, GUI_TRANSPARENT);
        if (hb->bytes >= 1024 * 1024)
            snprintf(line, sizeof(line), "%lu.%lu MiB sealed",
                     (unsigned long)(hb->bytes >> 20),
                     (unsigned long)((hb->bytes & 0xFFFFF) * 10 >> 20));
        else
            snprintf(line, sizeof(line), "%lu KiB sealed",
                     (unsigned long)((hb->bytes + 1023) >> 10));
        gui_draw_text_aa(win, tx, cy + 92, line, FONT_SMALL, FONT_REGULAR,
                         FONT_ROMAN, GUI_TEXT_DIM, GUI_TRANSPARENT);
        gui_fill_circle(win, tx + 4, cy + 115, 3, 0xF59E0BU);
        gui_draw_text_aa(win, tx + 12, cy + 109, "COLD  -  SEALED",
                         FONT_SMALL, FONT_BOLD, FONT_ROMAN, 0xF59E0BU,
                         GUI_TRANSPARENT);

        if (gui_button_ex(win, resume_rc, "Resume", ui, 1, 0) &&
            gui_hit(gui_mkrc(margin, view_y, view_w, view_h),
                    ui->up_x, ui->up_y))
            resume_idx = i;
        if (hangar_confirm == (int)hb->bay)
            gui_draw_text_aa(win, resume_rc.x + resume_rc.w + 8,
                             resume_rc.y + 8, "Discard?", FONT_SMALL,
                             FONT_BOLD, FONT_ROMAN, 0xEF4444U,
                             GUI_TRANSPARENT);
        if (gui_icon_button(win, drop_rc, GUI_ICON_CLOSE, 0, ui, 1,
                            hangar_confirm == (int)hb->bay) &&
            gui_hit(gui_mkrc(margin, view_y, view_w, view_h),
                    ui->up_x, ui->up_y))
            discard_idx = i;
    }
    gui_pop_clip(win);

    gui_rect(win, 0, win->h - 24, win->w, 24, GUI_SUNKEN);
    gui_draw_text_aa(win, margin, win->h - 18,
                     "Apps with live network links, pipes or devices "
                     "will tell you why they cannot park",
                     FONT_SMALL, FONT_REGULAR, FONT_ROMAN, GUI_TEXT_DIM,
                     GUI_TRANSPARENT);

    if (resume_idx >= 0) {
        hangar_confirm = -1;
        return resume_bay(resume_idx) == 0 ? -2 : -1;
    }
    if (discard_idx >= 0) {
        int bay = (int)hangar_bays[discard_idx].bay;
        if (hangar_confirm != bay) {
            hangar_confirm = bay;
        } else {
            hangar_confirm = -1;
            if (hangar_discard(bay) == 0)
                notify("Hangar bay %02d cleared", bay);
            refresh_hangar();
        }
    }
    return -1;
}

static int paint_popup(gui_settings *settings)
{
    if (!popup)
        return -1;
    if (popup_kind == POP_LAUNCHER)
        return paint_launcher(popup, &popup_ui);
    if (popup_kind == POP_TALON)
        return paint_talon_shelf(popup, &popup_ui);
    if (popup_kind == POP_QUICK)
        return paint_quick(popup, &popup_ui, settings);
    if (popup_kind == POP_HANGAR)
        return paint_hangar(popup, &popup_ui);
    return -1;
}

/* -------------------------------------------------------------------- main */

static void open_brief(int index)
{
    if (index < 0 || index >= NAPPS) return;
    if (mission_load(apps[index].path + 5, &brief_manifest, brief_error, sizeof(brief_error)) < 0) {
        notify("Mission: %s", brief_error); return;
    }
    close_popup();
    brief_app = index; brief_scroll = 0;
    struct k_mission_grant *g = &brief_manifest.declared;
    for (unsigned i = 0; i < K_MISSION_PATHS; i++) {
        brief_read[i] = i < g->path_count && (g->paths[i].mode & K_MISSION_READ);
        brief_write[i] = i < g->path_count && (g->paths[i].mode & K_MISSION_WRITE);
    }
    brief_net = !!g->net_mode;
    for (unsigned i = 0; i < K_MISSION_HOSTS; i++) brief_hosts[i] = i < g->host_count;
    for (unsigned i = 0; i < 4; i++)
        brief_device[i] = !!(g->device_bits & (1U << i));
    for (unsigned i = 0; i < 5; i++)
        brief_ipc[i] = !!(g->ipc_bits & (1U << i));
    brief_display = !!(g->cap_mask & KCAP_WM); brief_spawn = !!(g->cap_mask & KCAP_SPAWN);
    brief_scope[0] = brief_error[0] = 0;
    memset(&brief_scope_box, 0, sizeof(brief_scope_box));
    brief_scope_box.buf = brief_scope; brief_scope_box.cap = sizeof(brief_scope);
    int height = screen_h - shell_top_h() - DOCK_H_FULL - 20;
    if (height > 660) height = 660;
    popup = gui_open("Mission Briefing", 12, shell_top_h() + 8, 510, height, K_WIN_NODECOR);
    if (!popup) { notify("Could not open Mission Briefing"); return; }
    popup_kind = POP_BRIEF;
    memset(&popup_ui, 0, sizeof(popup_ui));
}

static void mission_text(gui_window *w, int x, int y, const char *s, uint32_t color)
{
    gui_draw_text_aa_run(w, x, y, s, -1, FONT_SMALL, FONT_REGULAR, FONT_ROMAN,
                         color, GUI_TRANSPARENT, w->w - x - 14, 1);
}

static void brief_toggle(gui_window *w, gui_ui *ui, int *y, const char *s, int *on)
{
    if (*y >= 84 && *y + 24 <= w->h - 118) gui_toggle(w, 18, *y, s, on, ui);
    *y += 28;
}

static int paint_brief(gui_window *w, gui_ui *ui)
{
    struct k_mission_grant *g = &brief_manifest.declared;
    static const char *const devices[] = {"audio", "camera", "input", "random"};
    static const char *const ipc[] = {"talon", "pulse", "signal", "pipe", "slip"};
    gui_clear(w, GUI_PANEL);
    gui_rect(w, 0, 0, w->w, 3, GUI_ACCENT);
    gui_text(w, 18, 16, "MISSION BRIEFING", GUI_ACCENT, GUI_TRANSPARENT);
    gui_text(w, 18, 40, g->app, GUI_TEXT, GUI_TRANSPARENT);
    mission_text(w, 18, 65, g->title, GUI_TEXT_DIM);
    int rows = !!(g->cap_mask & KCAP_WM) + !!(g->cap_mask & KCAP_SPAWN) + !!g->net_mode;
    for (unsigned i = 0; i < g->path_count; i++)
        rows += !!(g->paths[i].mode & K_MISSION_READ) + !!(g->paths[i].mode & K_MISSION_WRITE);
    rows += g->host_count;
    for (unsigned i = 0; i < 4; i++) rows += !!(g->device_bits & (1U << i));
    for (unsigned i = 0; i < 5; i++) rows += !!(g->ipc_bits & (1U << i));
    brief_scroll -= ui->wheel * 56;
    int max = rows * 28 - (w->h - 210);
    if (brief_scroll > max) brief_scroll = max;
    if (brief_scroll < 0) brief_scroll = 0;
    int y = 88 - brief_scroll;
    char label[112];
    gui_push_clip(w, gui_mkrc(8, 84, w->w - 16, w->h - 202));
    if (g->cap_mask & KCAP_WM) brief_toggle(w, ui, &y, "Display / windows", &brief_display);
    for (unsigned i = 0; i < g->path_count; i++) {
        if (g->paths[i].mode & K_MISSION_READ) {
            snprintf(label, sizeof(label), "Read   %s", g->paths[i].prefix);
            brief_toggle(w, ui, &y, label, &brief_read[i]);
        }
        if (g->paths[i].mode & K_MISSION_WRITE) {
            snprintf(label, sizeof(label), "Write  %s", g->paths[i].prefix);
            brief_toggle(w, ui, &y, label, &brief_write[i]);
        }
    }
    if (g->net_mode) brief_toggle(w, ui, &y, "Network", &brief_net);
    for (unsigned i = 0; i < g->host_count; i++) {
        snprintf(label, sizeof(label), "Host   %s", brief_manifest.hosts[i]);
        brief_toggle(w, ui, &y, label, &brief_hosts[i]);
    }
    for (unsigned i = 0; i < 4; i++) {
        if (g->device_bits & (1U << i)) {
            snprintf(label, sizeof(label), "Device / %s", devices[i]);
            brief_toggle(w, ui, &y, label, &brief_device[i]);
        }
    }
    for (unsigned i = 0; i < 5; i++) {
        if (g->ipc_bits & (1U << i)) {
            snprintf(label, sizeof(label), "IPC / %s", ipc[i]);
            brief_toggle(w, ui, &y, label, &brief_ipc[i]);
        }
    }
    if (g->cap_mask & KCAP_SPAWN) brief_toggle(w, ui, &y, "Spawn helpers", &brief_spawn);
    gui_pop_clip(w);
    gui_rect(w, 12, w->h - 118, w->w - 24, 1, GUI_EDGE);
    mission_text(w, 18, w->h - 108, "Wheel: more grants. Optional narrower write prefix:", GUI_TEXT_DIM);
    gui_textbox(w, gui_mkrc(18, w->h - 88, w->w - 36, 26), &brief_scope_box, ui);
    mission_text(w, 18, w->h - 55, brief_error[0] ? brief_error :
                 "Empty prefix keeps selected writes. Grants can only shrink.", GUI_TEXT_DIM);
    if (gui_button_ex(w, gui_mkrc(18, w->h - 34, 90, 26), "Cancel", ui, 1, 0)) return -2;
    if (gui_button_ex(w, gui_mkrc(w->w - 138, w->h - 34, 120, 26), "Launch", ui, 1, 1)) {
        struct mission_options o = {0};
        struct k_mission_grant grant;
        o.read_set = o.write_set = o.net_set = 1;
        for (unsigned i = 0; i < g->path_count; i++) {
            if (brief_read[i]) strcpy(o.read[o.read_count++], g->paths[i].prefix);
            if (brief_write[i]) strcpy(o.write[o.write_count++], g->paths[i].prefix);
        }
        if (brief_scope[0]) { o.write_count = 1; strcpy(o.write[0], brief_scope); }
        o.net_mode = brief_net ? g->net_mode : K_MISSION_NET_NONE;
        if (brief_net && g->net_mode == K_MISSION_NET_HOSTS) {
            for (unsigned i = 0; i < g->host_count; i++)
                if (brief_hosts[i]) strcpy(o.hosts[o.host_count++], brief_manifest.hosts[i]);
            if (!o.host_count) o.net_mode = K_MISSION_NET_NONE;
        }
        for (unsigned i = 0; i < 4; i++)
            if (!brief_device[i]) o.drop_devices |= 1U << i;
        for (unsigned i = 0; i < 5; i++)
            if (!brief_ipc[i]) o.drop_ipc |= 1U << i;
        if (!brief_display) o.drop_caps |= KCAP_WM;
        if (!brief_spawn) o.drop_caps |= KCAP_SPAWN;
        if (mission_build_current(&brief_manifest, &o, &grant, brief_error, sizeof(brief_error)) < 0) return -1;
        if (launch_mission_app(brief_app, &o) >= 0) return -2;
        snprintf(brief_error, sizeof(brief_error), "Launch failed; see desktop notification.");
    }
    return -1;
}

static int mission_channel_enabled(const struct k_mission_grant *g, unsigned c)
{
    static const uint64_t caps[] = {KCAP_FS_READ, KCAP_FS_WRITE, KCAP_NET, KCAP_WM, KCAP_SPAWN, KCAP_IPC};
    return c < K_MISSION_AUDIO ? !!(g->cap_mask & caps[c]) : !!(g->device_bits & (1U << (c - K_MISSION_AUDIO)));
}

static int mission_hud_height(void)
{
    int max_height = screen_h - shell_top_h() - DOCK_H_FULL - 20;
    int height;

    if (max_height > 660) max_height = 660;
    /* Mission cards are 222 px tall on a 232 px pitch, beginning at y=66.
     * Size the panel to the final card plus enough room for the footer instead
     * of always using the full 660 px maximum and leaving a dead lower band
     * when only one or two missions are live. Scroll still takes over once
     * the content exceeds the capped height. */
    height = 106 + mission_count * 232;
    if (height > max_height) height = max_height;
    if (height < 180) height = 180;
    return height;
}

static void update_mission_hud(void)
{
    int height;

    mission_count = 0;
    while (mission_count < K_MISSION_MAX && mission_info(mission_count, &mission_snap[mission_count]) == 0) mission_count++;
    if (mission_hidden || !mission_count) {
        if (mission_hud) gui_close(mission_hud);
        mission_hud = NULL; return;
    }
    height = mission_hud_height();
    if (!mission_hud) {
        mission_hud = gui_open("Mission HUD", screen_w - 482, shell_top_h() + 8, 470,
                               height, K_WIN_NODECOR | K_WIN_OVERLAY);
        memset(&mission_ui, 0, sizeof(mission_ui));
    } else if (mission_hud->h != height) {
        if (gui_resize(mission_hud, 470, height) < 0) {
            gui_close(mission_hud);
            mission_hud = NULL;
            return;
        }
    }
    if (!mission_hud) return;
    struct k_event ev;
    gui_ui_begin(&mission_ui);
    while (gui_next_event(mission_hud, &ev, 0) > 0) gui_ui_event(&mission_ui, &ev);
    gui_window *w = mission_hud;
    gui_clear(w, GUI_PANEL);
    gui_rect(w, 0, 0, w->w, 3, GUI_ACCENT);
    char text[192];
    snprintf(text, sizeof(text), "MISSION CONTROL  /  %d LIVE", mission_count);
    gui_text(w, 14, 16, text, GUI_ACCENT, GUI_TRANSPARENT);
    if (gui_button_ex(w, gui_mkrc(w->w - 65, 9, 54, 24), "Hide", &mission_ui, 1, 0)) mission_hidden = 1;
    mission_text(w, 14, 39, "Green active   Amber use   Red deny   [x] revoke", GUI_TEXT_DIM);
    mission_scroll -= mission_ui.wheel * 60;
    int max = mission_count * 232 - (w->h - 82);
    if (mission_scroll > max) mission_scroll = max;
    if (mission_scroll < 0) mission_scroll = 0;
    gui_push_clip(w, gui_mkrc(8, 62, w->w - 16, w->h - 88));
    unsigned long now = uptime_ms();
    for (int i = 0; i < mission_count; i++) {
        struct k_mission_info *m = &mission_snap[i];
        int y = 66 + i * 232 - mission_scroll;
        gui_rc card = gui_mkrc(10, y, w->w - 20, 222);
        gui_fill_round_rect(w, card, 8, GUI_SURFACE_ALT);
        gui_stroke_round_rect(w, card, 8, 1, GUI_BORDER);
        snprintf(text, sizeof(text), "%s  #%u / PID %d", m->grant.app, m->id, m->pid_count ? m->pids[0] : 0);
        gui_text(w, 20, y + 10, text, GUI_TEXT, GUI_TRANSPARENT);
        if (y >= 62 && y + 34 <= w->h - 26 &&
            gui_button_ex(w, gui_mkrc(w->w - 76, y + 6, 54, 26), "End", &mission_ui, 1, 0))
            if (mission_ctl(m->id, K_MISSION_END, 0) < 0) notify("Mission end denied");
        mission_text(w, 20, y + 34, m->grant.title, GUI_TEXT_DIM);
        for (unsigned c = 0; c < K_MISSION_CHANNELS; c++) {
            int revoked = !!(m->revoked & (1ULL << c));
            int enabled = mission_channel_enabled(&m->grant, c);
            uint32_t color = enabled && !revoked ? 0x34D399 : GUI_TEXT_DIM;
            for (unsigned s = 0; s < K_MISSION_MAX; s++) if (mission_flashes[s].id == m->id && !revoked) {
                if (mission_flashes[s].deny[c] > now) color = 0xF87171;
                else if (mission_flashes[s].use[c] > now) color = GUI_WARN;
            }
            gui_rc chip = gui_mkrc(18 + (int)(c % 5) * 87, y + 58 + (int)(c / 5) * 42, 82, 36);
            gui_fill_round_rect(w, chip, 5, gui_mix(GUI_SURFACE, color, 40));
            gui_stroke_round_rect(w, chip, 5, 1, color);
            mission_text(w, chip.x + 4, chip.y + 4, mission_channel_name(c), color);
            if (revoked) strcpy(text, "revoked");
            else if (!enabled) strcpy(text, "off");
            else snprintf(text, sizeof(text), "%lu/%lu", (unsigned long)m->counters[c].uses, (unsigned long)m->counters[c].denies);
            mission_text(w, chip.x + 4, chip.y + 21, text, GUI_TEXT_DIM);
            gui_rc revoke = gui_mkrc(chip.x + 65, chip.y + 1, 16, 18);
            mission_text(w, revoke.x + 3, revoke.y + 2, "x", color);
            if (!revoked && chip.y >= 62 && chip.y + chip.h <= w->h - 26 && clicked(&mission_ui, revoke))
                if (mission_ctl(m->id, K_MISSION_REVOKE_CAP, c) < 0) notify("Mission revoke denied");
        }
        strcpy(text, "Write: ");
        for (unsigned p = 0; p < m->grant.path_count; p++) if (m->grant.paths[p].mode & K_MISSION_WRITE) {
            size_t n = strlen(text); snprintf(text + n, sizeof(text) - n, "%s ", m->grant.paths[p].prefix);
        }
        if (!strcmp(text, "Write: ")) strcat(text, "none");
        mission_text(w, 20, y + 150, text, GUI_TEXT);
        snprintf(text, sizeof(text), "Network: %s   Tasks: %u   Counters: use/deny",
                 !m->grant.net_mode ? "none" : m->grant.net_mode == K_MISSION_NET_ANY ? "any" : "hosts", m->task_count);
        mission_text(w, 20, y + 170, text, GUI_TEXT_DIM);
        snprintf(text, sizeof(text), "Last deny: %s", m->last_deny[0] ? m->last_deny : "none");
        mission_text(w, 20, y + 194, text, m->last_deny[0] ? 0xF87171 : GUI_TEXT_DIM);
    }
    gui_pop_clip(w);
    mission_text(w, 14, w->h - 18, "Ctrl+M toggle / Wheel scroll / Live task-scoped grants", GUI_TEXT_DIM);
    if (gui_flush(w) < 0) { gui_close(w); mission_hud = NULL; }
}

int main(int argc, char **argv)
{
    struct k_event ev;
    gui_window *desktop;
    gui_ui ui;
    gui_settings settings, painted_settings;
    int sw, sh, wallpaper_dirty = 1, shell_dirty = 1, popup_dirty = 0;
    unsigned long next_telemetry = 0, next_blink = 0, next_hangar = 0;

    (void)argc;
    (void)argv;

    if (gui_screen(&sw, &sh) != 0) {
        printf("desktop: no framebuffer, nothing to draw on\n");
        return 1;
    }
    screen_w = sw;
    screen_h = sh;
    desktop = gui_open("Kestrel Desktop", 0, 0, sw, sh,
                       K_WIN_DESKTOP | K_WIN_NODECOR);
    if (!desktop) {
        printf("desktop: no window manager available\n");
        return 1;
    }

    refresh_app_availability();
    refresh_tasks();
    refresh_net();
    refresh_talon();
    refresh_hangar();
    init_pulses();
    sample_telemetry();

    memset(&ui, 0, sizeof(ui));
    gui_settings_get(&settings);
    painted_settings = settings;
    reload_wm_config(1);
    desktop_slip = slip_bind("svc://desktop", "@krec verb:str arg:str",
                             K_SLIP_FLAG_PUBLIC);

    while (desktop->open) {
        unsigned long now;
        int got;

        if (autostart_once_pending) {
            autostart_once_pending = 0;
            launch_autostart(1);
        }
        if (autostart_exec_pending) {
            autostart_exec_pending = 0;
            launch_autostart(0);
        }
        gui_ui_begin(&ui);
        got = gui_next_event(desktop, &ev,
                             dnd_active ? 16 : (popup ? 20 : 40));
        if (got < 0)
            break;
        if (got > 0) {
            gui_ui_event(&ui, &ev);
            if (ev.type == KEV_CLOSE)
                break;
            if (ev.type == KEV_HANGAR) {
                paint_shell(desktop, &ui, &settings);
                gui_flush(desktop);
                park_window(ev.key);
                if (popup && popup_kind == POP_HANGAR)
                    popup_dirty = 1;
            }
            if (ev.type == KEV_KEY) {
                if (ev.key == KEY_LAUNCHER) {
                    open_popup(popup_kind == POP_LAUNCHER ? POP_NONE
                                                          : POP_LAUNCHER,
                               sw, sh, &settings);
                    popup_dirty = popup != 0;
                    shell_dirty = 1;
                } else if (ev.key == KEY_MISSION) {
                    mission_hidden = !mission_hidden;
                    shell_dirty = 1;
                } else if (ev.key == KEY_WM_TERM) {
                    launch_terminal();
                } else if (ev.key == KEY_WM_EXEC) {
                    launch_exec_binding((uint32_t)ev.x);
                } else if (ev.key == KEY_WM_RELOAD) {
                    reload_wm_config(0);
                    wallpaper_dirty = 1;
                    shell_dirty = 1;
                } else if (ev.key >= KEY_WM_WS1 && ev.key <= KEY_WM_WS4) {
                    int ws = (int)(ev.key - KEY_WM_WS1);
                    if (win_ctl((uint32_t)ws, K_WIN_CTL_SWITCH_WS) == 0) {
                        active_ws = ws;
                        refresh_tasks();
                    }
                } else if (ev.key == 20) { /* Ctrl+T: Talon Shelf */
                    open_popup(popup_kind == POP_TALON ? POP_NONE : POP_TALON,
                               sw, sh, &settings);
                    popup_dirty = popup != 0;
                    shell_dirty = 1;
                } else if (ev.key == 17) { /* Ctrl+Q: Quick Control */
                    open_popup(popup_kind == POP_QUICK ? POP_NONE : POP_QUICK,
                               sw, sh, &settings);
                    popup_dirty = popup != 0;
                    shell_dirty = 1;
                }
            }
            if (popup && ev.type == KEV_MOUSE_DOWN &&
                !gui_hit(perch_btn_rc, ev.x, ev.y) &&
                !gui_hit(talon_btn_rc, ev.x, ev.y) &&
                !gui_hit(quick_btn_rc, ev.x, ev.y) &&
                !gui_hit(hangar_btn_rc, ev.x, ev.y)) {
                close_popup();
            }
            if (clicked(&ui, shortcut_rc(0)))
                launch_app(app_index("/bin/gfiles"));
            if (clicked(&ui, shortcut_rc(1)))
                launch_app(app_index(wm_browser));
            if (clicked(&ui, shortcut_rc(2)))
                launch_app(app_index("/bin/terminal"));
            shell_dirty = 1;
        }

        if (popup) {
            struct k_event pev;
            int pgot;

            gui_ui_begin(&popup_ui);
            pgot = gui_next_event(popup, &pev, 0);
            if (pgot < 0) {
                close_popup();
                shell_dirty = 1;
            } else if (pgot > 0) {
                gui_ui_event(&popup_ui, &pev);
                if (pev.type == KEV_CLOSE ||
                    (pev.type == KEV_KEY && pev.key == 27)) {
                    close_popup();
                    shell_dirty = 1;
                } else {
                    popup_dirty = 1;
                }
            }
        }

        poll_pulses(&settings, &wallpaper_dirty, &shell_dirty, &popup_dirty);
        poll_desktop_service();
        poll_dnd();
        update_mission_hud();

        now = uptime_ms();
        if (toast[0] && now >= toast_until) {
            toast[0] = '\0';
            toast_needs_background = 1;
        }
        if (toast_needs_background) {
            toast_needs_background = 0;
            wallpaper_dirty = 1;
            shell_dirty = 1;
        }

        if (now >= next_telemetry) {
            next_telemetry = now + 1000;
            reap_children();
            sample_telemetry();
            /* Resumes finish asynchronously and the CLI can park too. */
            if (now >= next_hangar) {
                next_hangar = now + 3000;
                refresh_hangar();
                if (popup && popup_kind == POP_HANGAR)
                    popup_dirty = 1;
            }
            gui_settings_get(&settings);
            if (memcmp(&settings, &painted_settings, sizeof(settings)) != 0) {
                painted_settings = settings;
                wallpaper_dirty = 1;
                if (popup)
                    popup_dirty = 1;
            }
            shell_dirty = 1;
            if (popup && popup_kind == POP_QUICK)
                popup_dirty = 1;
        }

        if (popup && popup_kind == POP_LAUNCHER && now >= next_blink) {
            next_blink = now + 500;
            popup_dirty = 1;
        }
        if (popup && popup_kind == POP_HANGAR && now >= next_blink) {
            next_blink = now + 60;
            popup_dirty = 1;
        }

        if (wallpaper_dirty) {
            paint_wallpaper(desktop, &settings);
            wallpaper_dirty = 0;
            shell_dirty = 1;
        }
        if (shell_dirty) {
            paint_shell(desktop, &ui, &settings);
            if (gui_flush(desktop) != 0)
                break;
            shell_dirty = 0;
        }
        if (popup && (popup_dirty || popup_kind == POP_BRIEF)) {
            int action = popup_kind == POP_BRIEF ? paint_brief(popup, &popup_ui) : paint_popup(&settings);

            if (action <= -10) {
                open_brief(-10 - action);
                shell_dirty = 1;
            } else if (action == -2) {
                close_popup();
                shell_dirty = 1;
            } else if (action >= 0) {
                launch_app(action);
                close_popup();
                shell_dirty = 1;
            } else if (gui_flush(popup) != 0) {
                close_popup();
                shell_dirty = 1;
            }
            popup_dirty = 0;
        }
    }

    close_popup();
    dnd_reset();
    if (desktop_slip >= 0) slip_close(desktop_slip);
    if (mission_hud) gui_close(mission_hud);
    gui_close(desktop);
    return 0;
}
