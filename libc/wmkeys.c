#include <wmkeys.h>

#include <string.h>

struct named_key {
    const char *name;
    uint16_t key;
};

/* strcasecmp() is POSIX rather than ISO C, and these helpers are also host
 * tested on Windows. Keep the intended ASCII-only, locale-independent fold
 * locally instead of depending on the host libc. */
static int wm_ascii_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int wm_ascii_casecmp(const char *a, const char *b)
{
    int ca, cb;

    do {
        ca = wm_ascii_lower((unsigned char)*a++);
        cb = wm_ascii_lower((unsigned char)*b++);
    } while (ca == cb && ca != '\0');
    return ca - cb;
}

static const struct named_key named_keys[] = {
    { "ENTER", 0x1C },
    { "RETURN", 0x1C },
    { "TAB", 0x0F },
    { "SPACE", 0x39 },
    { "SPC", 0x39 },
    { "ESC", 0x01 },
    { "ESCAPE", 0x01 },
    { "BACKSPACE", 0x0E },
    { "BKSP", 0x0E },
    { "F1", 0x3B }, { "F2", 0x3C }, { "F3", 0x3D },
    { "F4", 0x3E }, { "F5", 0x3F }, { "F6", 0x40 },
    { "F7", 0x41 }, { "F8", 0x42 }, { "F9", 0x43 },
    { "F10", 0x44 }, { "F11", 0x57 }, { "F12", 0x58 },
    { "UP", K_WM_BIND_KEY_EXTENDED | 0x48 },
    { "DOWN", K_WM_BIND_KEY_EXTENDED | 0x50 },
    { "LEFT", K_WM_BIND_KEY_EXTENDED | 0x4B },
    { "RIGHT", K_WM_BIND_KEY_EXTENDED | 0x4D },
    { "HOME", K_WM_BIND_KEY_EXTENDED | 0x47 },
    { "END", K_WM_BIND_KEY_EXTENDED | 0x4F },
    { "PGUP", K_WM_BIND_KEY_EXTENDED | 0x49 },
    { "PAGEUP", K_WM_BIND_KEY_EXTENDED | 0x49 },
    { "PGDN", K_WM_BIND_KEY_EXTENDED | 0x51 },
    { "PAGEDOWN", K_WM_BIND_KEY_EXTENDED | 0x51 },
    { "DELETE", K_WM_BIND_KEY_EXTENDED | 0x53 },
    { "DEL", K_WM_BIND_KEY_EXTENDED | 0x53 },
    { "INSERT", K_WM_BIND_KEY_EXTENDED | 0x52 },
    { "INS", K_WM_BIND_KEY_EXTENDED | 0x52 },
    { "KP_ENTER", K_WM_BIND_KEY_EXTENDED | 0x1C },
    { "MINUS", 0x0C },
    { "GRAVE", 0x29 },
    { "BACKTICK", 0x29 },
    { "SUPER", K_WM_BIND_KEY_SUPER },
};

static void trim_ascii(char *s)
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

static int single_key_scancode(char c, uint16_t *key_out)
{
    static const char letters[] = "qwertyuiopasdfghjklzxcvbnm";
    static const uint8_t letter_scans[] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19,
        0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
        0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32
    };
    const char *hit;
    size_t index;

    if (c >= 'A' && c <= 'Z')
        c = (char)(c - 'A' + 'a');
    hit = strchr(letters, c);
    if (hit) {
        index = (size_t)(hit - letters);
        *key_out = letter_scans[index];
        return 0;
    }
    if (c >= '1' && c <= '9') {
        *key_out = (uint16_t)(0x01 + (c - '0'));
        return 0;
    }
    if (c == '0') {
        *key_out = 0x0B;
        return 0;
    }
    switch (c) {
    case '-': *key_out = 0x0C; return 0;
    case '=': *key_out = 0x0D; return 0;
    case '[': *key_out = 0x1A; return 0;
    case ']': *key_out = 0x1B; return 0;
    case ';': *key_out = 0x27; return 0;
    case '\'': *key_out = 0x28; return 0;
    case '`': *key_out = 0x29; return 0;
    case '\\': *key_out = 0x2B; return 0;
    case ',': *key_out = 0x33; return 0;
    case '.': *key_out = 0x34; return 0;
    case '/': *key_out = 0x35; return 0;
    default: return -1;
    }
}

int wm_key_from_name(const char *name, uint16_t *key_out)
{
    size_t i;

    if (!name || !*name || !key_out)
        return -1;
    if (!name[1])
        return single_key_scancode(name[0], key_out);
    for (i = 0; i < sizeof(named_keys) / sizeof(named_keys[0]); i++) {
        if (!wm_ascii_casecmp(name, named_keys[i].name)) {
            *key_out = named_keys[i].key;
            return 0;
        }
    }
    return -1;
}

static int mod_from_name(const char *name, uint8_t *bit)
{
    if (!wm_ascii_casecmp(name, "SHIFT")) *bit = K_WM_BIND_MOD_SHIFT;
    else if (!wm_ascii_casecmp(name, "CTRL") || !wm_ascii_casecmp(name, "CONTROL"))
        *bit = K_WM_BIND_MOD_CTRL;
    else if (!wm_ascii_casecmp(name, "ALT")) *bit = K_WM_BIND_MOD_ALT;
    else if (!wm_ascii_casecmp(name, "SUPER") || !wm_ascii_casecmp(name, "META") ||
             !wm_ascii_casecmp(name, "WIN")) *bit = K_WM_BIND_MOD_SUPER;
    else return -1;
    return 0;
}

int wm_bind_parse_chord(char *text, uint16_t *key_out, uint8_t *mods_out)
{
    char *tokens[8];
    char *p;
    size_t len;
    int ntokens = 0;
    uint8_t mods = 0;
    int i;

    if (!text || !key_out || !mods_out)
        return -1;
    trim_ascii(text);
    len = strlen(text);
    if (!len || text[0] == '+' || text[len - 1] == '+')
        return -1;

    p = text;
    while (*p && ntokens < 8) {
        tokens[ntokens++] = p;
        while (*p && *p != '+')
            p++;
        if (*p == '+')
            *p++ = '\0';
        trim_ascii(tokens[ntokens - 1]);
        if (!tokens[ntokens - 1][0])
            return -1;
    }
    if (*p || !ntokens)
        return -1;

    for (i = 0; i + 1 < ntokens; i++) {
        uint8_t bit;
        if (mod_from_name(tokens[i], &bit) < 0 || (mods & bit))
            return -1;
        mods |= bit;
    }
    if (wm_key_from_name(tokens[ntokens - 1], key_out) < 0)
        return -1;
    /* A single ordinary key is also valid: it is a zero-modifier chord. */
    *mods_out = mods;
    return 0;
}

static char key_char_for_scan(uint16_t key)
{
    static const char letters[] = "qwertyuiopasdfghjklzxcvbnm";
    static const uint8_t letter_scans[] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19,
        0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
        0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32
    };
    size_t i;

    if (key & K_WM_BIND_KEY_EXTENDED)
        return 0;
    for (i = 0; i < sizeof(letter_scans); i++)
        if (key == letter_scans[i])
            return (char)(letters[i] - 'a' + 'A');
    if (key >= 0x02 && key <= 0x0A)
        return (char)('1' + key - 0x02);
    if (key == 0x0B)
        return '0';
    switch (key) {
    case 0x0C: return '-';
    case 0x0D: return '=';
    case 0x1A: return '[';
    case 0x1B: return ']';
    case 0x27: return ';';
    case 0x28: return '\'';
    case 0x29: return '`';
    case 0x2B: return '\\';
    case 0x33: return ',';
    case 0x34: return '.';
    case 0x35: return '/';
    default: return 0;
    }
}

static const char *canonical_key_name(uint16_t key, char single[2])
{
    switch (key) {
    case 0x1C: return "ENTER";
    case 0x0F: return "TAB";
    case 0x39: return "SPACE";
    case 0x01: return "ESC";
    case 0x0E: return "BACKSPACE";
    case 0x0C: return "MINUS";
    case 0x29: return "GRAVE";
    case 0x3B: return "F1";
    case 0x3C: return "F2";
    case 0x3D: return "F3";
    case 0x3E: return "F4";
    case 0x3F: return "F5";
    case 0x40: return "F6";
    case 0x41: return "F7";
    case 0x42: return "F8";
    case 0x43: return "F9";
    case 0x44: return "F10";
    case 0x57: return "F11";
    case 0x58: return "F12";
    case K_WM_BIND_KEY_EXTENDED | 0x48: return "UP";
    case K_WM_BIND_KEY_EXTENDED | 0x50: return "DOWN";
    case K_WM_BIND_KEY_EXTENDED | 0x4B: return "LEFT";
    case K_WM_BIND_KEY_EXTENDED | 0x4D: return "RIGHT";
    case K_WM_BIND_KEY_EXTENDED | 0x47: return "HOME";
    case K_WM_BIND_KEY_EXTENDED | 0x4F: return "END";
    case K_WM_BIND_KEY_EXTENDED | 0x49: return "PGUP";
    case K_WM_BIND_KEY_EXTENDED | 0x51: return "PGDN";
    case K_WM_BIND_KEY_EXTENDED | 0x53: return "DELETE";
    case K_WM_BIND_KEY_EXTENDED | 0x52: return "INSERT";
    case K_WM_BIND_KEY_EXTENDED | 0x1C: return "KP_ENTER";
    case K_WM_BIND_KEY_SUPER: return "SUPER";
    default: break;
    }
    single[0] = key_char_for_scan(key);
    single[1] = '\0';
    return single[0] ? single : "UNKNOWN";
}

static void append_text(char *out, size_t cap, const char *text)
{
    size_t used = strlen(out);
    size_t n;

    if (!cap || used >= cap - 1)
        return;
    n = strlen(text);
    if (n > cap - used - 1)
        n = cap - used - 1;
    memcpy(out + used, text, n);
    out[used + n] = '\0';
}

void wm_bind_format_chord(uint8_t mods, uint16_t key, char *out, size_t cap)
{
    char single[2];
    int need_plus = 0;

    if (!out || !cap)
        return;
    out[0] = '\0';
    if (mods & K_WM_BIND_MOD_ALT) {
        append_text(out, cap, "ALT");
        need_plus = 1;
    }
    if (mods & K_WM_BIND_MOD_CTRL) {
        if (need_plus) append_text(out, cap, "+");
        append_text(out, cap, "CTRL");
        need_plus = 1;
    }
    if (mods & K_WM_BIND_MOD_SHIFT) {
        if (need_plus) append_text(out, cap, "+");
        append_text(out, cap, "SHIFT");
        need_plus = 1;
    }
    if (mods & K_WM_BIND_MOD_SUPER) {
        if (need_plus) append_text(out, cap, "+");
        append_text(out, cap, "SUPER");
        need_plus = 1;
    }
    if (need_plus)
        append_text(out, cap, "+");
    append_text(out, cap, canonical_key_name(key, single));
}

const char *wm_bind_action_name(uint8_t action)
{
    switch (action) {
    case K_WM_BIND_ACT_FOCUS_CYCLE: return "focus-cycle";
    case K_WM_BIND_ACT_FOCUS_PREV: return "focus-prev";
    case K_WM_BIND_ACT_FOCUS_NEXT: return "focus-next";
    case K_WM_BIND_ACT_CLOSE: return "close";
    case K_WM_BIND_ACT_FORMATION_CYCLE: return "formation-cycle";
    case K_WM_BIND_ACT_FORMATION_SET: return "formation-set";
    case K_WM_BIND_ACT_WORKSPACE_SWITCH: return "workspace-switch";
    case K_WM_BIND_ACT_WORKSPACE_MOVE: return "workspace-move";
    case K_WM_BIND_ACT_MASTER_INC: return "master-inc";
    case K_WM_BIND_ACT_MASTER_DEC: return "master-dec";
    case K_WM_BIND_ACT_SWAP_MASTER: return "swap-master";
    case K_WM_BIND_ACT_TOGGLE_FLOAT: return "toggle-float";
    case K_WM_BIND_ACT_TOGGLE_FULLSCREEN: return "toggle-fullscreen";
    case K_WM_BIND_ACT_LAUNCHER: return "launcher";
    case K_WM_BIND_ACT_MISSION_CONTROL: return "mission-control";
    case K_WM_BIND_ACT_RELOAD_CONFIG: return "reload-config";
    case K_WM_BIND_ACT_EXEC_TERMINAL: return "exec-terminal";
    case K_WM_BIND_ACT_EXEC: return "exec";
    case K_WM_BIND_ACT_SCRATCHPAD_MOVE: return "scratchpad move";
    case K_WM_BIND_ACT_SCRATCHPAD_SHOW: return "scratchpad show";
    case K_WM_BIND_ACT_WORKSPACE_BACK: return "workspace-back-and-forth";
    case K_WM_BIND_ACT_WORKSPACE_NEXT: return "workspace-next";
    case K_WM_BIND_ACT_WORKSPACE_PREV: return "workspace-prev";
    case K_WM_BIND_ACT_FOCUS_DIR: return "focus";
    case K_WM_BIND_ACT_MOVE_DIR: return "move";
    default: return "unknown";
    }
}

int wm_bind_action_from_name(const char *name)
{
    struct action_name {
        const char *name;
        uint8_t action;
    };
    static const struct action_name names[] = {
        { "focus-cycle", K_WM_BIND_ACT_FOCUS_CYCLE },
        { "focus-prev", K_WM_BIND_ACT_FOCUS_PREV },
        { "focus-next", K_WM_BIND_ACT_FOCUS_NEXT },
        { "close", K_WM_BIND_ACT_CLOSE },
        { "formation-cycle", K_WM_BIND_ACT_FORMATION_CYCLE },
        { "formation-set", K_WM_BIND_ACT_FORMATION_SET },
        { "workspace-switch", K_WM_BIND_ACT_WORKSPACE_SWITCH },
        { "workspace", K_WM_BIND_ACT_WORKSPACE_SWITCH },
        { "workspace-move", K_WM_BIND_ACT_WORKSPACE_MOVE },
        { "move-workspace", K_WM_BIND_ACT_WORKSPACE_MOVE },
        { "master-inc", K_WM_BIND_ACT_MASTER_INC },
        { "master-dec", K_WM_BIND_ACT_MASTER_DEC },
        { "swap-master", K_WM_BIND_ACT_SWAP_MASTER },
        { "toggle-float", K_WM_BIND_ACT_TOGGLE_FLOAT },
        { "float", K_WM_BIND_ACT_TOGGLE_FLOAT },
        { "toggle-fullscreen", K_WM_BIND_ACT_TOGGLE_FULLSCREEN },
        { "fullscreen", K_WM_BIND_ACT_TOGGLE_FULLSCREEN },
        { "launcher", K_WM_BIND_ACT_LAUNCHER },
        { "mission-control", K_WM_BIND_ACT_MISSION_CONTROL },
        { "mission", K_WM_BIND_ACT_MISSION_CONTROL },
        { "reload-config", K_WM_BIND_ACT_RELOAD_CONFIG },
        { "reload", K_WM_BIND_ACT_RELOAD_CONFIG },
        { "exec-terminal", K_WM_BIND_ACT_EXEC_TERMINAL },
        { "terminal", K_WM_BIND_ACT_EXEC_TERMINAL },
        { "exec", K_WM_BIND_ACT_EXEC },
        { "scratchpad-move", K_WM_BIND_ACT_SCRATCHPAD_MOVE },
        { "scratchpad-show", K_WM_BIND_ACT_SCRATCHPAD_SHOW },
        { "workspace-back-and-forth", K_WM_BIND_ACT_WORKSPACE_BACK },
        { "workspace-back", K_WM_BIND_ACT_WORKSPACE_BACK },
        { "workspace-next", K_WM_BIND_ACT_WORKSPACE_NEXT },
        { "workspace-prev", K_WM_BIND_ACT_WORKSPACE_PREV },
        { "focus", K_WM_BIND_ACT_FOCUS_DIR },
        { "move", K_WM_BIND_ACT_MOVE_DIR },
    };
    size_t i;

    if (!name)
        return -1;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!wm_ascii_casecmp(name, names[i].name))
            return names[i].action;
    return -1;
}

int wm_bind_dir_from_name(const char *name)
{
    static const char *const dirs[] = { "left", "right", "up", "down" };
    int i;

    if (!name)
        return -1;
    for (i = 0; i < (int)(sizeof(dirs) / sizeof(dirs[0])); i++)
        if (!wm_ascii_casecmp(name, dirs[i]))
            return i;
    return -1;
}

const char *wm_bind_dir_name(uint32_t dir)
{
    static const char *const dirs[] = { "left", "right", "up", "down" };

    return dir <= K_WIN_DIR_DOWN ? dirs[dir] : "unknown";
}

/* ------------------------------------------------------------ window rules */

static int prefix_ci(const char *text, const char *prefix)
{
    while (*prefix) {
        if (wm_ascii_lower((unsigned char)*text) !=
            wm_ascii_lower((unsigned char)*prefix))
            return 0;
        text++;
        prefix++;
    }
    return 1;
}

int wm_rule_matcher_parse(const char *text, struct wm_rule_matcher *out)
{
    const char *pattern;
    size_t len;
    int negated = 0;
    uint8_t target = WM_RULE_TARGET_APP;

    if (!text || !out)
        return -1;
    len = strlen(text);
    if (!len || len >= WM_RULE_MATCH_MAX)
        return -1;
    if (*text == '!') {
        negated = 1;
        text++;
    }
    if (prefix_ci(text, "app:")) {
        target = WM_RULE_TARGET_APP;
        text += 4;
    } else if (prefix_ci(text, "title:")) {
        target = WM_RULE_TARGET_TITLE;
        text += 6;
    }
    if (*text == '!') {
        if (negated)
            return -1;
        negated = 1;
        text++;
        if (*text == '!')
            return -1;
    }
    pattern = text;
    len = strlen(pattern);
    if (!len || len >= WM_RULE_MATCH_MAX)
        return -1;

    memset(out, 0, sizeof(*out));
    out->target = target;
    out->negated = (uint8_t)negated;
    memcpy(out->pattern, pattern, len + 1);
    return 0;
}

/* Anchored glob with ASCII case folding. Only '*' is special; it matches
 * zero or more characters. The standard star/backtrack walk is linear in
 * the text length for each star and does not recurse into deep C stacks. */
int wm_rule_glob_match(const char *pattern, const char *text)
{
    const char *star = 0;
    const char *retry = 0;

    if (!pattern || !text)
        return 0;
    while (*text) {
        if (*pattern != '*' &&
            wm_ascii_lower((unsigned char)*pattern) ==
            wm_ascii_lower((unsigned char)*text)) {
            pattern++;
            text++;
        } else if (*pattern == '*') {
            star = pattern++;
            retry = text;
        } else if (star) {
            pattern = star + 1;
            text = ++retry;
        } else {
            return 0;
        }
    }
    while (*pattern == '*')
        pattern++;
    return *pattern == '\0';
}

int wm_rule_matcher_match(const struct wm_rule_matcher *match,
                          const char *app, const char *title)
{
    const char *text;
    int hit;

    if (!match)
        return 0;
    text = match->target == WM_RULE_TARGET_TITLE ?
           (title ? title : "") : (app ? app : "");
    hit = wm_rule_glob_match(match->pattern, text);
    return match->negated ? !hit : hit;
}

static char *rule_split_first_word(char *text)
{
    char *rest = text;

    while (*rest && *rest != ' ' && *rest != '\t')
        rest++;
    if (!*rest)
        return rest;
    *rest++ = '\0';
    trim_ascii(rest);
    return rest;
}

static int parse_rule_u32(const char *s, unsigned long *out)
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
        if (v > 0x1000000UL)
            return -1;
        digits = 1;
        s++;
    }
    if (!digits)
        return -1;
    *out = v;
    return 0;
}

static int parse_rule_formation(const char *name, unsigned *out)
{
    static const char *const names[] = {
        "free", "wingman", "grid", "deck", "bsp", "monocle"
    };
    unsigned i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!wm_ascii_casecmp(name, names[i])) {
            *out = i;
            return 0;
        }
    }
    return -1;
}

static int parse_decimal_dimension(const char **sp, unsigned *out)
{
    const char *s = *sp;
    unsigned v = 0;

    if (*s < '0' || *s > '9')
        return -1;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (unsigned)(*s - '0');
        if (v > WM_RULE_SIZE_MAX_W)
            return -1;
        s++;
    }
    *sp = s;
    *out = v;
    return 0;
}

static int parse_rule_size(const char *text, uint16_t *w_out, uint16_t *h_out)
{
    const char *s = text;
    unsigned w, h;

    if (parse_decimal_dimension(&s, &w) < 0)
        return -1;
    if (*s != 'x' && *s != 'X')
        return -1;
    s++;
    if (parse_decimal_dimension(&s, &h) < 0 || *s)
        return -1;
    if (w < WM_RULE_SIZE_MIN_W || w > WM_RULE_SIZE_MAX_W ||
        h < WM_RULE_SIZE_MIN_H || h > WM_RULE_SIZE_MAX_H)
        return -1;
    *w_out = (uint16_t)w;
    *h_out = (uint16_t)h;
    return 0;
}

int wm_rule_parse(char *text, struct wm_rule *out)
{
    char *comma;
    char *property;
    char *args;
    char *match_text;
    struct wm_rule rule;
    struct wm_rule_matcher matcher;
    unsigned long number;
    unsigned mode;

    if (!text || !out)
        return -1;
    trim_ascii(text);
    comma = strchr(text, ',');
    if (!comma)
        return -1;
    *comma = '\0';
    property = text;
    match_text = comma + 1;
    trim_ascii(property);
    trim_ascii(match_text);
    if (!*property || wm_rule_matcher_parse(match_text, &matcher) < 0)
        return -1;

    memset(&rule, 0, sizeof(rule));
    rule.match = matcher;
    args = rule_split_first_word(property);
    if (!wm_ascii_casecmp(property, "float") && !*args) {
        rule.type = WM_RULE_FLOAT;
    } else if (!wm_ascii_casecmp(property, "center") && !*args) {
        rule.type = WM_RULE_CENTER;
    } else if ((!wm_ascii_casecmp(property, "nofocus") ||
                !wm_ascii_casecmp(property, "no_focus") ||
                !wm_ascii_casecmp(property, "nobind")) && !*args) {
        rule.type = WM_RULE_NOFOCUS;
    } else if (!wm_ascii_casecmp(property, "workspace")) {
        if (parse_rule_u32(args, &number) < 0 || number < 1 ||
            number > K_WM_MAX_WORKSPACES)
            return -1;
        rule.type = WM_RULE_WORKSPACE;
        rule.workspace = (uint8_t)(number - 1);
    } else if (!wm_ascii_casecmp(property, "formation")) {
        if (parse_rule_formation(args, &mode) < 0)
            return -1;
        rule.type = WM_RULE_FORMATION;
        rule.formation = (uint8_t)mode;
    } else if (!wm_ascii_casecmp(property, "size")) {
        if (parse_rule_size(args, &rule.width, &rule.height) < 0)
            return -1;
        rule.type = WM_RULE_SIZE;
    } else {
        return -1;
    }

    *out = rule;
    return 0;
}

void wm_rule_effects_apply(struct wm_rule_effects *effects,
                           const struct wm_rule *rule)
{
    if (!effects || !rule)
        return;
    switch (rule->type) {
    case WM_RULE_FLOAT:
        effects->floating = 1;
        break;
    case WM_RULE_WORKSPACE:
        effects->have_workspace = 1;
        effects->workspace = rule->workspace;
        break;
    case WM_RULE_FORMATION:
        effects->have_formation = 1;
        effects->formation = rule->formation;
        break;
    case WM_RULE_SIZE:
        effects->have_size = 1;
        effects->width = rule->width;
        effects->height = rule->height;
        break;
    case WM_RULE_CENTER:
        effects->center = 1;
        break;
    case WM_RULE_NOFOCUS:
        effects->nofocus = 1;
        break;
    default:
        break;
    }
}
