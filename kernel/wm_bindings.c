#include "wm_bindings.h"

#ifdef WM_BINDINGS_HOST_TEST
typedef struct { volatile uint32_t value; } spinlock_t;
#define SPINLOCK_INIT { 0 }
static uint64_t spin_lock_irqsave(spinlock_t *lock)
{
    (void)lock;
    return 0;
}
static void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags)
{
    (void)lock;
    (void)flags;
}
#else
#include "spinlock.h"
#endif
#include "string.h"

/* The factory table reproduces the chords that used to be hardcoded in
 * keyboard.c. Keys are scancode-set-1 make codes; see kestrel_abi.h for the
 * modifier and action ABI. */
#define WM_DEFAULT_BIND_LIST \
    { K_WM_BIND_KEY_SUPER, 0, K_WM_BIND_ACT_LAUNCHER, 0 }, \
    { 0x39, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_LAUNCHER, 0 }, \
    { 0x10, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_CLOSE, 0 }, \
    { 0x02, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_WORKSPACE_MOVE, 0 }, \
    { 0x03, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_WORKSPACE_MOVE, 1 }, \
    { 0x04, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_WORKSPACE_MOVE, 2 }, \
    { 0x05, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_WORKSPACE_MOVE, 3 }, \
    { 0x13, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_RELOAD_CONFIG, 0 }, \
    { 0x1C, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_SWAP_MASTER, 0 }, \
    { 0x25, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_SWAP_MASTER, 0 }, \
    { 0x1C, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_EXEC_TERMINAL, 0 }, \
    { 0x23, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_MASTER_DEC, 0 }, \
    { 0x26, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_MASTER_INC, 0 }, \
    { 0x24, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_NEXT, 0 }, \
    { 0x25, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_PREV, 0 }, \
    { 0x2F, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_TOGGLE_FLOAT, 0 }, \
    { 0x32, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_TOGGLE_FULLSCREEN, 0 }, \
    { 0x0F, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_CYCLE, 0 }, \
    { 0x3E, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_CLOSE, 0 }, \
    { 0x21, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FORMATION_CYCLE, 0 }, \
    { 0x02, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_SWITCH, 0 }, \
    { 0x03, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_SWITCH, 1 }, \
    { 0x04, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_SWITCH, 2 }, \
    { 0x05, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_SWITCH, 3 }, \
    { 0x32, K_WM_BIND_MOD_CTRL, K_WM_BIND_ACT_MISSION_CONTROL, 0 }, \
    { 0x0C, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_SCRATCHPAD_MOVE, 0 }, \
    { 0x0C, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_SCRATCHPAD_SHOW, 0 }, \
    { 0x29, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_BACK, 0 }, \
    { K_WM_BIND_KEY_EXTENDED | 0x48, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_UP }, \
    { K_WM_BIND_KEY_EXTENDED | 0x4D, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_RIGHT }, \
    { K_WM_BIND_KEY_EXTENDED | 0x50, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_DOWN }, \
    { K_WM_BIND_KEY_EXTENDED | 0x4B, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_FOCUS_DIR, K_WIN_DIR_LEFT }, \
    { K_WM_BIND_KEY_EXTENDED | 0x48, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_UP }, \
    { K_WM_BIND_KEY_EXTENDED | 0x4D, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_RIGHT }, \
    { K_WM_BIND_KEY_EXTENDED | 0x50, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_DOWN }, \
    { K_WM_BIND_KEY_EXTENDED | 0x4B, K_WM_BIND_MOD_ALT | K_WM_BIND_MOD_SHIFT, K_WM_BIND_ACT_MOVE_DIR, K_WIN_DIR_LEFT }, \
    { K_WM_BIND_KEY_EXTENDED | 0x51, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_NEXT, 0 }, \
    { K_WM_BIND_KEY_EXTENDED | 0x49, K_WM_BIND_MOD_ALT, K_WM_BIND_ACT_WORKSPACE_PREV, 0 }

static const struct k_wm_bind wm_default_entries[] = {
    WM_DEFAULT_BIND_LIST
};

#define WM_DEFAULT_COUNT (sizeof(wm_default_entries) / sizeof(wm_default_entries[0]))

_Static_assert(WM_DEFAULT_COUNT <= K_WM_BIND_MAX,
               "factory key bindings exceed the ABI table");

static struct k_wm_bind_table active_bindings = {
    WM_DEFAULT_COUNT,
    0,
    { WM_DEFAULT_BIND_LIST }
};
static spinlock_t active_bindings_lock = SPINLOCK_INIT;

uint16_t wm_bind_key_from_scancode(uint8_t scancode, bool extended)
{
    scancode &= 0x7FU;
    if (extended && (scancode == 0x5BU || scancode == 0x5CU))
        return K_WM_BIND_KEY_SUPER;
    return (uint16_t)scancode | (extended ? K_WM_BIND_KEY_EXTENDED : 0U);
}

static uint16_t normalize_key(uint16_t key)
{
    if ((key & K_WM_BIND_KEY_EXTENDED) &&
        (key & 0x7FU) == 0x5CU)
        return K_WM_BIND_KEY_SUPER;
    return key;
}

static bool key_valid(uint16_t key)
{
    uint16_t scan;

    if (!key || (key & ~(uint16_t)(K_WM_BIND_KEY_EXTENDED | 0x7FU)))
        return false;
    key = normalize_key(key);
    if (key == K_WM_BIND_KEY_SUPER)
        return true;
    scan = key & 0x7FU;
    if (!scan)
        return false;

    /* Modifier and lock keys cannot themselves be chord keys. The super
     * keys are the one exception: they are both modifiers and, when used
     * alone, the historical launcher key. */
    if (scan == 0x2AU || scan == 0x36U ||   /* left/right shift */
        scan == 0x1DU ||                    /* control (either side) */
        scan == 0x38U ||                    /* alt (either side) */
        scan == 0x3AU)                      /* caps lock */
        return false;
    return true;
}

static bool action_valid(uint8_t action, uint32_t arg)
{
    if (action == K_WM_BIND_ACT_NONE || action >= K_WM_BIND_ACT_COUNT)
        return false;
    switch (action) {
    case K_WM_BIND_ACT_FORMATION_SET:
        return arg < K_WM_FORM_COUNT;
    case K_WM_BIND_ACT_WORKSPACE_SWITCH:
    case K_WM_BIND_ACT_WORKSPACE_MOVE:
        return arg < K_WM_MAX_WORKSPACES;
    case K_WM_BIND_ACT_FOCUS_DIR:
    case K_WM_BIND_ACT_MOVE_DIR:
        return arg <= K_WIN_DIR_DOWN;
    default:
        return arg == 0;
    }
}

void wm_bind_table_defaults(struct k_wm_bind_table *out)
{
    memset(out, 0, sizeof(*out));
    out->count = (uint32_t)WM_DEFAULT_COUNT;
    memcpy(out->entries, wm_default_entries, sizeof(wm_default_entries));
}

int wm_bind_table_sanitize(const struct k_wm_bind_table *in,
                           struct k_wm_bind_table *out)
{
    uint32_t i;

    if (!in || !out || in->count > K_WM_BIND_MAX || in->reserved)
        return -1;
    memset(out, 0, sizeof(*out));
    for (i = 0; i < in->count; i++) {
        struct k_wm_bind bind = in->entries[i];

        bind.key = normalize_key(bind.key);
        if ((bind.mods & ~K_WM_BIND_MOD_MASK) ||
            !key_valid(bind.key) || !action_valid(bind.action, bind.arg))
            return -1;
        for (uint32_t j = 0; j < out->count; j++)
            if (out->entries[j].key == bind.key &&
                out->entries[j].mods == bind.mods)
                return -1;
        out->entries[out->count++] = bind;
    }
    return 0;
}

int wm_bind_table_lookup(const struct k_wm_bind_table *table,
                         uint16_t key, uint8_t mods,
                         struct k_wm_bind *out, uint32_t *index_out)
{
    uint32_t i;

    if (!table || table->count > K_WM_BIND_MAX)
        return -1;
    key = normalize_key(key);
    mods &= K_WM_BIND_MOD_MASK;
    for (i = 0; i < table->count; i++) {
        const struct k_wm_bind *bind = &table->entries[i];

        if (bind->key == key && bind->mods == mods) {
            if (out)
                *out = *bind;
            if (index_out)
                *index_out = i;
            return 0;
        }
    }
    return -1;
}

void wm_bindings_get(struct k_wm_bind_table *out)
{
    uint64_t flags = spin_lock_irqsave(&active_bindings_lock);

    *out = active_bindings;
    spin_unlock_irqrestore(&active_bindings_lock, flags);
}

void wm_bindings_set(const struct k_wm_bind_table *table)
{
    uint64_t flags = spin_lock_irqsave(&active_bindings_lock);

    active_bindings = *table;
    spin_unlock_irqrestore(&active_bindings_lock, flags);
}

int wm_bindings_lookup(uint16_t key, uint8_t mods,
                       struct k_wm_bind *out, uint32_t *index_out)
{
    uint64_t flags;
    uint32_t i;
    int found = -1;

    key = normalize_key(key);
    mods &= K_WM_BIND_MOD_MASK;
    flags = spin_lock_irqsave(&active_bindings_lock);
    for (i = 0; i < active_bindings.count; i++) {
        const struct k_wm_bind *bind = &active_bindings.entries[i];

        if (bind->key == key && bind->mods == mods) {
            if (out)
                *out = *bind;
            if (index_out)
                *index_out = i;
            found = 0;
            break;
        }
    }
    spin_unlock_irqrestore(&active_bindings_lock, flags);
    return found;
}
