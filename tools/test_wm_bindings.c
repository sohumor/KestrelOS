#include <stdio.h>
#include <string.h>

#include <wmkeys.h>

#include "kestrel_abi.h"
#include "wm_bindings.h"
#include "wm_workspace.h"

#define EXPECT(x) do { \
    if (!(x)) { \
        fprintf(stderr, "wm bindings test failed at line %d: %s\n", \
                __LINE__, #x); \
        return 1; \
    } \
} while (0)

static int test_defaults(void)
{
    struct k_wm_bind_table table;
    struct k_wm_bind bind;
    uint32_t index = 99;

    wm_bind_table_defaults(&table);
    EXPECT(table.count == 38);
    EXPECT(table.count <= K_WM_BIND_MAX);
    EXPECT(table.entries[0].key == K_WM_BIND_KEY_SUPER);
    EXPECT(table.entries[0].mods == 0);
    EXPECT(table.entries[0].action == K_WM_BIND_ACT_LAUNCHER);

    EXPECT(wm_bind_table_lookup(&table, 0x0F, K_WM_BIND_MOD_ALT,
                                &bind, &index) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_FOCUS_CYCLE);
    EXPECT(index == 17);

    /* Matching is exact: ALT+TAB must not fire for ALT+SHIFT+TAB. */
    EXPECT(wm_bind_table_lookup(&table, 0x0F,
                                K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
                                0, 0) < 0);

    /* The key itself is canonical; shift is represented only in mods. */
    EXPECT(wm_bind_table_lookup(&table, 0x1C,
                                K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
                                &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_SWAP_MASTER);

    EXPECT(wm_bind_table_lookup(&table, 0x05, K_WM_BIND_MOD_ALT,
                                &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_WORKSPACE_SWITCH && bind.arg == 3);
    EXPECT(wm_bind_table_lookup(&table, 0x05,
                                K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
                                &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_WORKSPACE_MOVE && bind.arg == 3);

    EXPECT(wm_bind_table_lookup(&table, 0x0C,
                                K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
                                &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_SCRATCHPAD_MOVE && bind.arg == 0);
    EXPECT(wm_bind_table_lookup(&table, 0x0C, K_WM_BIND_MOD_ALT,
                                &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_SCRATCHPAD_SHOW && bind.arg == 0);
    return 0;
}

static int test_sanitize(void)
{
    struct k_wm_bind_table in, out;
    struct k_wm_bind bind;

    memset(&in, 0, sizeof(in));
    in.count = 2;
    in.entries[0].key = 0x18; /* O */
    in.entries[0].mods = K_WM_BIND_MOD_CTRL | K_WM_BIND_MOD_SUPER;
    in.entries[0].action = K_WM_BIND_ACT_EXEC;
    in.entries[1].key = 0x3B; /* F1 */
    in.entries[1].mods = K_WM_BIND_MOD_ALT;
    in.entries[1].action = K_WM_BIND_ACT_FORMATION_SET;
    in.entries[1].arg = K_WM_FORM_GRID;
    EXPECT(wm_bind_table_sanitize(&in, &out) == 0);
    EXPECT(out.count == 2);
    EXPECT(wm_bind_table_lookup(&out, 0x18,
                                K_WM_BIND_MOD_CTRL | K_WM_BIND_MOD_SUPER,
                                &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_EXEC);

    in.entries[1].key = 0x18;
    in.entries[1].mods = K_WM_BIND_MOD_CTRL | K_WM_BIND_MOD_SUPER;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);

    memset(&in, 0, sizeof(in));
    in.count = 1;
    in.entries[0].key = 0x2A; /* shift cannot be a chord key */
    in.entries[0].action = K_WM_BIND_ACT_CLOSE;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);

    in.entries[0].key = 0x20;
    in.entries[0].action = K_WM_BIND_ACT_FORMATION_SET;
    in.entries[0].arg = K_WM_FORM_COUNT;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);

    in.entries[0].action = K_WM_BIND_ACT_WORKSPACE_SWITCH;
    in.entries[0].arg = K_WM_MAX_WORKSPACES;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);

    in.entries[0].action = K_WM_BIND_ACT_CLOSE;
    in.entries[0].arg = 1;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);

    in.entries[0].arg = 0;
    in.entries[0].mods = 0x80;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    in.entries[0].mods = 0;
    in.reserved = 1;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    in.reserved = 0;

    in.count = K_WM_BIND_MAX + 1;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    return 0;
}

static int test_active_and_keys(void)
{
    struct k_wm_bind_table table, copy;
    struct k_wm_bind bind;
    uint32_t index;

    EXPECT(wm_bind_key_from_scancode(0x5B, 1) == K_WM_BIND_KEY_SUPER);
    EXPECT(wm_bind_key_from_scancode(0x5C, 1) == K_WM_BIND_KEY_SUPER);
    EXPECT(wm_bind_key_from_scancode(0x48, 1) ==
           (K_WM_BIND_KEY_EXTENDED | 0x48));
    EXPECT(wm_bind_key_from_scancode(0x48, 0) == 0x48);

    memset(&table, 0, sizeof(table));
    table.count = 1;
    table.entries[0].key = 0x18;
    table.entries[0].mods = K_WM_BIND_MOD_CTRL | K_WM_BIND_MOD_ALT;
    table.entries[0].action = K_WM_BIND_ACT_EXEC;
    wm_bindings_set(&table);
    wm_bindings_get(&copy);
    EXPECT(copy.count == 1 && copy.entries[0].key == 0x18);
    EXPECT(wm_bindings_lookup(0x18,
                              K_WM_BIND_MOD_CTRL | K_WM_BIND_MOD_ALT,
                              &bind, &index) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_EXEC && index == 0);
    EXPECT(wm_bindings_lookup(0x18, K_WM_BIND_MOD_CTRL, 0, 0) < 0);

    wm_bind_table_defaults(&table);
    wm_bindings_set(&table);
    return 0;
}

static int test_workspace_nav(void)
{
    /* The three navigation actions are arg-less like every other action
     * outside formation-set/workspace-switch/workspace-move. */
    struct k_wm_bind_table in, out;

    memset(&in, 0, sizeof(in));
    in.count = 4;
    in.entries[0].key = 0x29;
    in.entries[0].mods = K_WM_BIND_MOD_ALT;
    in.entries[0].action = K_WM_BIND_ACT_WORKSPACE_BACK;
    in.entries[1].key = 0x4D | K_WM_BIND_KEY_EXTENDED;
    in.entries[1].mods = K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT;
    in.entries[1].action = K_WM_BIND_ACT_WORKSPACE_NEXT;
    in.entries[2].key = 0x4B | K_WM_BIND_KEY_EXTENDED;
    in.entries[2].mods = K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT;
    in.entries[2].action = K_WM_BIND_ACT_WORKSPACE_PREV;
    in.entries[3].key = 0x1E;
    in.entries[3].mods = K_WM_BIND_MOD_ALT;
    in.entries[3].action = K_WM_BIND_ACT_CLOSE;
    EXPECT(wm_bind_table_sanitize(&in, &out) == 0);
    EXPECT(out.count == 4);

    in.entries[0].arg = 1;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    in.entries[0].arg = 0;

    in.count = 1;
    memset(in.entries, 0, sizeof(in.entries));
    in.entries[0].key = 0x20;
    in.entries[0].action = K_WM_BIND_ACT_COUNT;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    in.entries[0].action = K_WM_BIND_ACT_WORKSPACE_NEXT - 1;
    in.entries[0].arg = 1;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    return 0;
}

static int test_workspace_names(void)
{
    char chord[48];
    uint16_t key;
    uint8_t mods;

    EXPECT(wm_bind_action_from_name("workspace-back-and-forth") ==
           K_WM_BIND_ACT_WORKSPACE_BACK);
    EXPECT(wm_bind_action_from_name("workspace-back") ==
           K_WM_BIND_ACT_WORKSPACE_BACK);
    EXPECT(wm_bind_action_from_name("workspace-next") ==
           K_WM_BIND_ACT_WORKSPACE_NEXT);
    EXPECT(wm_bind_action_from_name("workspace-prev") ==
           K_WM_BIND_ACT_WORKSPACE_PREV);
    EXPECT(strcmp(wm_bind_action_name(K_WM_BIND_ACT_WORKSPACE_BACK),
                  "workspace-back-and-forth") == 0);
    EXPECT(strcmp(wm_bind_action_name(K_WM_BIND_ACT_WORKSPACE_NEXT),
                  "workspace-next") == 0);
    EXPECT(strcmp(wm_bind_action_name(K_WM_BIND_ACT_WORKSPACE_PREV),
                  "workspace-prev") == 0);

    /* GRAVE, BACKTICK and the literal ` all name scancode 0x29, and the
     * canonical display form is ALT+GRAVE. */
    EXPECT(wm_key_from_name("GRAVE", &key) == 0 && key == 0x29);
    EXPECT(wm_key_from_name("grave", &key) == 0 && key == 0x29);
    EXPECT(wm_key_from_name("BACKTICK", &key) == 0 && key == 0x29);
    EXPECT(wm_key_from_name("`", &key) == 0 && key == 0x29);
    wm_bind_format_chord(K_WM_BIND_MOD_ALT, 0x29, chord, sizeof(chord));
    EXPECT(strcmp(chord, "ALT+GRAVE") == 0);

    {
        char named[] = "ALT+GRAVE";
        char literal[] = "ALT+`";
        EXPECT(wm_bind_parse_chord(named, &key, &mods) == 0);
        EXPECT(key == 0x29 && mods == K_WM_BIND_MOD_ALT);
        EXPECT(wm_bind_parse_chord(literal, &key, &mods) == 0);
        EXPECT(key == 0x29 && mods == K_WM_BIND_MOD_ALT);
    }
    return 0;
}

static int test_directional(void)
{
    struct k_wm_bind_table in, out;
    struct k_wm_bind bind;

    /* The directional actions take a K_WIN_DIR_* argument: 0..3 sanitize,
     * anything larger is rejected. */
    memset(&in, 0, sizeof(in));
    in.count = 2;
    in.entries[0].key = K_WM_BIND_KEY_EXTENDED | 0x4B;
    in.entries[0].mods = K_WM_BIND_MOD_ALT;
    in.entries[0].action = K_WM_BIND_ACT_FOCUS_DIR;
    in.entries[0].arg = K_WIN_DIR_LEFT;
    in.entries[1].key = K_WM_BIND_KEY_EXTENDED | 0x4D;
    in.entries[1].mods = K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT;
    in.entries[1].action = K_WM_BIND_ACT_MOVE_DIR;
    in.entries[1].arg = K_WIN_DIR_RIGHT;
    EXPECT(wm_bind_table_sanitize(&in, &out) == 0);
    EXPECT(out.count == 2);
    EXPECT(wm_bind_table_lookup(&out, K_WM_BIND_KEY_EXTENDED | 0x4B,
                                K_WM_BIND_MOD_ALT, &bind, 0) == 0);
    EXPECT(bind.action == K_WM_BIND_ACT_FOCUS_DIR &&
           bind.arg == K_WIN_DIR_LEFT);

    in.entries[0].arg = 4;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    in.entries[0].arg = K_WIN_DIR_DOWN;
    in.entries[1].arg = 4;
    EXPECT(wm_bind_table_sanitize(&in, &out) < 0);
    in.entries[1].arg = 0;

    /* Action and direction names round-trip through the text syntax. */
    EXPECT(wm_bind_action_from_name("focus") == K_WM_BIND_ACT_FOCUS_DIR);
    EXPECT(wm_bind_action_from_name("move") == K_WM_BIND_ACT_MOVE_DIR);
    EXPECT(wm_bind_action_from_name("FOCUS") == K_WM_BIND_ACT_FOCUS_DIR);
    EXPECT(wm_bind_action_from_name("Move") == K_WM_BIND_ACT_MOVE_DIR);
    EXPECT(strcmp(wm_bind_action_name(K_WM_BIND_ACT_FOCUS_DIR),
                  "focus") == 0);
    EXPECT(strcmp(wm_bind_action_name(K_WM_BIND_ACT_MOVE_DIR),
                  "move") == 0);

    EXPECT(wm_bind_dir_from_name("left") == K_WIN_DIR_LEFT);
    EXPECT(wm_bind_dir_from_name("RIGHT") == K_WIN_DIR_RIGHT);
    EXPECT(wm_bind_dir_from_name("Up") == K_WIN_DIR_UP);
    EXPECT(wm_bind_dir_from_name("down") == K_WIN_DIR_DOWN);
    EXPECT(wm_bind_dir_from_name("north") < 0);
    EXPECT(wm_bind_dir_from_name("") < 0);
    EXPECT(wm_bind_dir_from_name(0) < 0);
    EXPECT(strcmp(wm_bind_dir_name(K_WIN_DIR_LEFT), "left") == 0);
    EXPECT(strcmp(wm_bind_dir_name(K_WIN_DIR_RIGHT), "right") == 0);
    EXPECT(strcmp(wm_bind_dir_name(K_WIN_DIR_UP), "up") == 0);
    EXPECT(strcmp(wm_bind_dir_name(K_WIN_DIR_DOWN), "down") == 0);
    EXPECT(strcmp(wm_bind_dir_name(4), "unknown") == 0);
    return 0;
}

static int test_factory_directional(void)
{
    struct k_wm_bind_table table;
    struct k_wm_bind bind;
    static const struct {
        uint16_t key;
        uint8_t mods;
        uint8_t action;
        uint32_t arg;
    } want[] = {
        { 0x29, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_BACK, 0 },
        { K_WM_BIND_KEY_EXTENDED | 0x48, K_WM_BIND_MOD_ALT,
          K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_UP },
        { K_WM_BIND_KEY_EXTENDED | 0x4D, K_WM_BIND_MOD_ALT,
          K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_RIGHT },
        { K_WM_BIND_KEY_EXTENDED | 0x50, K_WM_BIND_MOD_ALT,
          K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_DOWN },
        { K_WM_BIND_KEY_EXTENDED | 0x4B, K_WM_BIND_MOD_ALT,
          K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_LEFT },
        { K_WM_BIND_KEY_EXTENDED | 0x48,
          K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
          K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_UP },
        { K_WM_BIND_KEY_EXTENDED | 0x4D,
          K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
          K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_RIGHT },
        { K_WM_BIND_KEY_EXTENDED | 0x50,
          K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
          K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_DOWN },
        { K_WM_BIND_KEY_EXTENDED | 0x4B,
          K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT,
          K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_LEFT },
        { K_WM_BIND_KEY_EXTENDED | 0x51, K_WM_BIND_MOD_ALT,
          K_WM_BIND_ACT_WORKSPACE_NEXT, 0 },
        { K_WM_BIND_KEY_EXTENDED | 0x49, K_WM_BIND_MOD_ALT,
          K_WM_BIND_ACT_WORKSPACE_PREV, 0 },
    };

    wm_bind_table_defaults(&table);
    EXPECT(table.count <= K_WM_BIND_MAX);
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        EXPECT(wm_bind_table_lookup(&table, want[i].key, want[i].mods,
                                    &bind, 0) == 0);
        EXPECT(bind.action == want[i].action && bind.arg == want[i].arg);
    }
    return 0;
}

static int test_workspace_math(void)
{
    /* Wraparound in both directions. */
    EXPECT(wm_ws_step(0, -1, 4) == 3);
    EXPECT(wm_ws_step(3, 1, 4) == 0);
    EXPECT(wm_ws_step(1, 1, 4) == 2);
    EXPECT(wm_ws_step(2, -1, 4) == 1);
    EXPECT(wm_ws_step(0, 1, 0) == -1);

    /* Out-of-range and different targets always resolve; the active
     * workspace only resolves through auto-back-and-forth. */
    EXPECT(wm_ws_resolve(1, 0, 5, false) == -1);
    EXPECT(wm_ws_resolve(1, 0, -1, true) == -1);
    EXPECT(wm_ws_resolve(1, 0, 2, false) == 2);
    EXPECT(wm_ws_resolve(1, 0, 1, false) == -1);
    EXPECT(wm_ws_resolve(1, 0, 1, true) == 0);
    EXPECT(wm_ws_resolve(1, 1, 1, true) == -1);
    EXPECT(wm_ws_resolve(1, 2, 3, true) == 3);
    return 0;
}

int main(void)
{
    if (test_defaults() || test_sanitize() || test_active_and_keys() ||
        test_workspace_nav() || test_workspace_names() ||
        test_directional() || test_factory_directional() ||
        test_workspace_math())
        return 1;
    puts("wm bindings: defaults, exact matching, validation, workspace navigation, directional actions, and atomic table passed");
    return 0;
}
