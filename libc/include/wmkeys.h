#pragma once

#include <stddef.h>
#include <stdint.h>

#include <kestrel_abi.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Userspace helpers for the Avionics WM keybinding text syntax. Parsing is
 * case-insensitive. wm_bind_parse_chord() mutates the string it is given. */
int wm_key_from_name(const char *name, uint16_t *key_out);
int wm_bind_parse_chord(char *text, uint16_t *key_out, uint8_t *mods_out);
void wm_bind_format_chord(uint8_t mods, uint16_t key, char *out, size_t cap);

const char *wm_bind_action_name(uint8_t action);
int wm_bind_action_from_name(const char *name);

/* Direction names for K_WM_BIND_ACT_FOCUS_DIR/MOVE_DIR arguments and the
 * K_WIN_CTL_FOCUS_SPATIAL/MOVE_SPATIAL wid field (K_WIN_DIR_*). */
int wm_bind_dir_from_name(const char *name);
const char *wm_bind_dir_name(uint32_t dir);

/* Userspace window-rule text syntax. These are shell policy structures,
 * not kernel ABI: desktop parses wm.conf into them, evaluates the initial
 * app/title identity itself, and pushes only the resulting geometry or
 * focus operations to the compositor. */
#define WM_RULE_MATCH_MAX 48

#define WM_RULE_SIZE_MIN_W 64U
#define WM_RULE_SIZE_MIN_H 48U
#define WM_RULE_SIZE_MAX_W 2560U
#define WM_RULE_SIZE_MAX_H 1440U

enum wm_rule_target {
    WM_RULE_TARGET_APP = 0,
    WM_RULE_TARGET_TITLE = 1
};

struct wm_rule_matcher {
    uint8_t target;
    uint8_t negated;
    char pattern[WM_RULE_MATCH_MAX];
};

enum wm_rule_type {
    WM_RULE_NONE = 0,
    WM_RULE_FLOAT,
    WM_RULE_WORKSPACE,
    WM_RULE_FORMATION,
    WM_RULE_SIZE,
    WM_RULE_CENTER,
    WM_RULE_NOFOCUS
};

struct wm_rule {
    uint8_t type;
    uint8_t workspace;   /* zero-based, valid for WM_RULE_WORKSPACE */
    uint8_t formation;   /* K_WM_FORM_*, valid for WM_RULE_FORMATION */
    uint8_t _pad;
    uint16_t width;      /* client pixels, valid for WM_RULE_SIZE */
    uint16_t height;
    struct wm_rule_matcher match;
};

/* Accumulated effect of every matching rule, in configuration order.
 * workspace/formation/size are scalar: the last matching rule wins. The
 * booleans are sticky because the syntax has no inverse operations. */
struct wm_rule_effects {
    uint8_t floating;
    uint8_t center;
    uint8_t nofocus;
    uint8_t have_workspace;
    uint8_t workspace;
    uint8_t have_formation;
    uint8_t formation;
    uint8_t have_size;
    uint16_t width;
    uint16_t height;
};

/* Parse one complete matcher (`app:x`, `title:x`, legacy bare `x`, with
 * optional `!` negation) or one complete `property, matcher` windowrule.
 * Matching is ASCII case-insensitive and anchored; `*` is the only wildcard
 * and matches zero or more characters. wm_rule_parse() mutates its input. */
int wm_rule_matcher_parse(const char *text, struct wm_rule_matcher *out);
int wm_rule_glob_match(const char *pattern, const char *text);
int wm_rule_matcher_match(const struct wm_rule_matcher *match,
                          const char *app, const char *title);
int wm_rule_parse(char *text, struct wm_rule *out);
void wm_rule_effects_apply(struct wm_rule_effects *effects,
                           const struct wm_rule *rule);

#ifdef __cplusplus
}
#endif
