#include <stdio.h>
#include <string.h>

#include "kestrel_abi.h"
#include "wm_bindings.h"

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
    EXPECT(table.count == 27);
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

int main(void)
{
    if (test_defaults() || test_sanitize() || test_active_and_keys())
        return 1;
    puts("wm bindings: defaults, exact matching, validation, and atomic table passed");
    return 0;
}
