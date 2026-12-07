#include <stdio.h>
#include <string.h>

#include "kestrel_abi.h"
#include "wmkeys.h"

#define EXPECT(x) do { \
    if (!(x)) { \
        fprintf(stderr, "wm rules test failed at line %d: %s\n", \
                __LINE__, #x); \
        return 1; \
    } \
} while (0)

static int parse_rule(const char *text, struct wm_rule *out)
{
    char buf[192];

    if (strlen(text) >= sizeof(buf))
        return -1;
    strcpy(buf, text);
    return wm_rule_parse(buf, out);
}

static int test_exact_targets(void)
{
    struct wm_rule rule;

    EXPECT(parse_rule("float, terminal", &rule) == 0);
    EXPECT(rule.type == WM_RULE_FLOAT);
    EXPECT(rule.match.target == WM_RULE_TARGET_APP);
    EXPECT(!rule.match.negated);
    EXPECT(wm_rule_matcher_match(&rule.match, "terminal", "Terminal") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "TERMinal", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "terminal2", "") == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "xterminal", "") == 0);
    /* A bare matcher is the legacy app matcher: it never matches titles. */
    EXPECT(wm_rule_matcher_match(&rule.match, "browser", "terminal") == 0);

    EXPECT(parse_rule("float, app:terminal", &rule) == 0);
    EXPECT(rule.match.target == WM_RULE_TARGET_APP);
    EXPECT(wm_rule_matcher_match(&rule.match, "terminal", "") == 1);

    EXPECT(parse_rule("float, title:Preferences", &rule) == 0);
    EXPECT(rule.match.target == WM_RULE_TARGET_TITLE);
    EXPECT(wm_rule_matcher_match(&rule.match, "settings", "preferences") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "Preferences", "other") == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "settings", "My Preferences") == 0);
    return 0;
}

static int test_globs(void)
{
    struct wm_rule rule;

    EXPECT(parse_rule("float, app:term*", &rule) == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "terminal", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "term", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "xterminal", "") == 0);

    EXPECT(parse_rule("float, app:*notes", &rule) == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "notes", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "sticky-NOTES", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "notesd", "") == 0);

    EXPECT(parse_rule("float, title:*paint*", &rule) == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "x", "My Paint Document") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "x", "My drawing") == 0);

    EXPECT(parse_rule("float, title:*", &rule) == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "x", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "x", "anything") == 1);

    /* '?' is literal, not a second wildcard operator. */
    EXPECT(parse_rule("float, app:term?", &rule) == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "term?", "") == 1);
    EXPECT(wm_rule_matcher_match(&rule.match, "terminal", "") == 0);

    EXPECT(wm_rule_glob_match("a*x*z", "abxyz") == 1);
    EXPECT(wm_rule_glob_match("a*x*z", "abxy") == 0);
    EXPECT(wm_rule_glob_match("**x**", "x") == 1);
    return 0;
}

static int test_negation(void)
{
    struct wm_rule rule;

    EXPECT(parse_rule("nofocus, app:!terminal", &rule) == 0);
    EXPECT(rule.type == WM_RULE_NOFOCUS);
    EXPECT(rule.match.negated);
    EXPECT(wm_rule_matcher_match(&rule.match, "terminal", "") == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "browser", "") == 1);

    EXPECT(parse_rule("nofocus, !title:*password*", &rule) == 0);
    EXPECT(rule.match.target == WM_RULE_TARGET_TITLE);
    EXPECT(rule.match.negated);
    EXPECT(wm_rule_matcher_match(&rule.match, "x", "password prompt") == 0);
    EXPECT(wm_rule_matcher_match(&rule.match, "x", "editor") == 1);

    EXPECT(parse_rule("nofocus, !!terminal", &rule) != 0);
    EXPECT(parse_rule("nofocus, app:!!terminal", &rule) != 0);
    return 0;
}

static int test_rule_types_and_validation(void)
{
    struct wm_rule rule;

    EXPECT(parse_rule("workspace 2, browser", &rule) == 0);
    EXPECT(rule.type == WM_RULE_WORKSPACE && rule.workspace == 1);
    EXPECT(parse_rule("workspace 0, browser", &rule) != 0);
    EXPECT(parse_rule("workspace 5, browser", &rule) != 0);
    EXPECT(parse_rule("workspace two, browser", &rule) != 0);

    EXPECT(parse_rule("formation grid, terminal", &rule) == 0);
    EXPECT(rule.type == WM_RULE_FORMATION && rule.formation == K_WM_FORM_GRID);
    EXPECT(parse_rule("formation diagonal, terminal", &rule) != 0);

    EXPECT(parse_rule("size 640x480, terminal", &rule) == 0);
    EXPECT(rule.type == WM_RULE_SIZE && rule.width == 640 && rule.height == 480);
    EXPECT(parse_rule("size 2560X1440, terminal", &rule) == 0);
    EXPECT(parse_rule("size 63x480, terminal", &rule) != 0);
    EXPECT(parse_rule("size 640x47, terminal", &rule) != 0);
    EXPECT(parse_rule("size 2561x480, terminal", &rule) != 0);
    EXPECT(parse_rule("size 640x1441, terminal", &rule) != 0);
    EXPECT(parse_rule("size 640, terminal", &rule) != 0);
    EXPECT(parse_rule("size 640x480 junk, terminal", &rule) != 0);

    EXPECT(parse_rule("center, terminal", &rule) == 0);
    EXPECT(rule.type == WM_RULE_CENTER);
    EXPECT(parse_rule("center now, terminal", &rule) != 0);
    EXPECT(parse_rule("nofocus, terminal", &rule) == 0);
    EXPECT(parse_rule("no_focus, terminal", &rule) == 0);
    EXPECT(parse_rule("nobind, terminal", &rule) == 0);
    EXPECT(rule.type == WM_RULE_NOFOCUS);

    EXPECT(parse_rule("float terminal", &rule) != 0);
    EXPECT(parse_rule("float, ", &rule) != 0);
    EXPECT(parse_rule("float extra, terminal", &rule) != 0);
    EXPECT(parse_rule("opacity 50, terminal", &rule) != 0);
    EXPECT(parse_rule("float, title:", &rule) != 0);
    EXPECT(parse_rule("float, app:", &rule) != 0);
    return 0;
}

static int test_matcher_length(void)
{
    struct wm_rule rule;
    char text[128];
    size_t n;

    strcpy(text, "float, ");
    for (n = 0; n < 40; n++)
        text[7 + n] = 'a';
    text[7 + 40] = '\0';
    EXPECT(parse_rule(text, &rule) == 0);

    /* The complete matcher text, including any prefix, is capped at 47
     * characters so it fits in WM_RULE_MATCH_MAX with its NUL. */
    for (n = 40; n < 47; n++) {
        text[7 + n] = 'a';
        text[7 + n + 1] = '\0';
        EXPECT(parse_rule(text, &rule) == 0);
    }
    text[7 + 47] = 'a';
    text[7 + 48] = '\0';
    EXPECT(parse_rule(text, &rule) != 0);
    return 0;
}

static int test_precedence(void)
{
    struct wm_rule first, second;
    struct wm_rule_effects effects;

    memset(&effects, 0, sizeof(effects));
    EXPECT(parse_rule("workspace 1, terminal", &first) == 0);
    EXPECT(parse_rule("workspace 3, terminal", &second) == 0);
    wm_rule_effects_apply(&effects, &first);
    wm_rule_effects_apply(&effects, &second);
    EXPECT(effects.have_workspace && effects.workspace == 2);

    memset(&effects, 0, sizeof(effects));
    EXPECT(parse_rule("formation grid, terminal", &first) == 0);
    EXPECT(parse_rule("formation bsp, terminal", &second) == 0);
    wm_rule_effects_apply(&effects, &first);
    wm_rule_effects_apply(&effects, &second);
    EXPECT(effects.have_formation && effects.formation == K_WM_FORM_BSP);

    memset(&effects, 0, sizeof(effects));
    EXPECT(parse_rule("size 640x480, terminal", &first) == 0);
    EXPECT(parse_rule("size 800x600, terminal", &second) == 0);
    wm_rule_effects_apply(&effects, &first);
    wm_rule_effects_apply(&effects, &second);
    EXPECT(effects.have_size && effects.width == 800 && effects.height == 600);

    EXPECT(parse_rule("float, terminal", &first) == 0);
    EXPECT(parse_rule("center, terminal", &second) == 0);
    wm_rule_effects_apply(&effects, &first);
    wm_rule_effects_apply(&effects, &second);
    EXPECT(effects.floating && effects.center);
    EXPECT(!effects.nofocus);
    return 0;
}

int main(void)
{
    if (test_exact_targets() || test_globs() || test_negation() ||
        test_rule_types_and_validation() || test_matcher_length() ||
        test_precedence())
        return 1;
    puts("wm rules: exact targets, globs, negation, validation, and precedence passed");
    return 0;
}
