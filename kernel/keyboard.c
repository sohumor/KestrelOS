#include "keyboard.h"
#include "input.h"
#include "kestrel_abi.h"
#include "interrupts.h"
#include "io.h"
#include "random.h"
#include "spinlock.h"
#include "wm_bindings.h"

/* US QWERTY, scancode set 1 */
static const char map_normal[0x40] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0,
};

static const char map_shift[0x40] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0,
};

static bool shift, ctrl, alt, super, caps, ext;
static bool super_chord_used;
static spinlock_t keyboard_lock = SPINLOCK_INIT;

static uint8_t modifiers_now(void)
{
    uint8_t mods = 0;

    if (shift)
        mods |= K_WM_BIND_MOD_SHIFT;
    if (ctrl)
        mods |= K_WM_BIND_MOD_CTRL;
    if (alt)
        mods |= K_WM_BIND_MOD_ALT;
    if (super)
        mods |= K_WM_BIND_MOD_SUPER;
    return mods;
}

static bool try_binding(uint16_t key, uint8_t mods)
{
    struct k_wm_bind binding;
    uint32_t index;

    if (wm_bindings_lookup(key, mods, &binding, &index) < 0)
        return false;
    input_push_wm_action(binding.action, (uint8_t)index, binding.arg);
    return true;
}

static bool try_current_binding(uint16_t key)
{
    return try_binding(key, modifiers_now());
}

static void note_super_keypress(void)
{
    if (super)
        super_chord_used = true;
}

static void handle_extended_scancode(uint8_t sc, bool release)
{
    uint16_t key;

    ext = false;
    /* Right ctrl (E0 1D / E0 9D) carries state, so its break code must
     * be handled before the release filter or `ctrl` latches on. */
    if (sc == 0x1D) {
        ctrl = !release;
        return;
    }
    if (sc == 0x38) {
        alt = !release;
        return;
    }
    if (sc == 0x5B || sc == 0x5C) {
        if (!release) {
            super = true;
            super_chord_used = false;
        } else {
            super = false;
            /* A bare super press is itself a bindable key, but firing it on
             * release lets SUPER act as a modifier for user chords. If any
             * non-modifier key was pressed while it was held, it was a chord
             * attempt rather than a bare press. */
            if (!super_chord_used)
                try_binding(K_WM_BIND_KEY_SUPER, modifiers_now());
        }
        return;
    }
    if (release)
        return;

    note_super_keypress();
    key = wm_bind_key_from_scancode(sc, true);
    if (try_current_binding(key))
        return;

    switch (sc) {
    case 0x48: input_push(KEY_UP); return;
    case 0x50: input_push(KEY_DOWN); return;
    case 0x4B: input_push(KEY_LEFT); return;
    case 0x4D: input_push(KEY_RIGHT); return;
    case 0x47: input_push(KEY_HOME); return;
    case 0x4F: input_push(KEY_END); return;
    case 0x49: input_push(KEY_PGUP); return;
    case 0x51: input_push(KEY_PGDN); return;
    case 0x53: input_push(KEY_DELETE); return;
    case 0x1C: input_push('\n'); return;      /* keypad enter */
    }
}

static void handle_scancode(uint8_t sc)
{
    bool release;
    uint16_t key;
    char c;

    entropy_pool_add_interrupt(ENTROPY_KEYBOARD, sc);

    if (sc == 0xE0) {
        ext = true;
        return;
    }

    release = (sc & 0x80) != 0;
    sc &= 0x7F;

    if (ext) {
        handle_extended_scancode(sc, release);
        return;
    }

    switch (sc) {
    case 0x2A: case 0x36: shift = !release; return;
    case 0x1D: ctrl = !release; return;
    case 0x38: alt = !release; return;
    case 0x3A: if (!release) caps = !caps; return;
    }

    if (release)
        return;

    note_super_keypress();
    key = wm_bind_key_from_scancode(sc, false);
    if (try_current_binding(key))
        return;
    if (sc >= 0x40)
        return;

    c = shift ? map_shift[sc] : map_normal[sc];
    if (!c)
        return;
    if (caps && !shift && c >= 'a' && c <= 'z')
        c -= 32;
    else if (caps && shift && c >= 'A' && c <= 'Z')
        c += 32;
    if (ctrl && (c >= 'a' && c <= 'z'))
        c -= 96;                                  /* ctrl-a = 1 ... */
    else if (ctrl && (c >= 'A' && c <= 'Z'))
        c -= 64;
    input_push((uint8_t)c);
}

void keyboard_handle_scancode(uint8_t sc)
{
    uint64_t flags = spin_lock_irqsave(&keyboard_lock);
    handle_scancode(sc);
    spin_unlock_irqrestore(&keyboard_lock, flags);
}

static void kbd_irq(struct regs *r)
{
    (void)r;
    keyboard_handle_scancode(inb(0x60));
}

void keyboard_init(void)
{
    irq_install_handler(1, kbd_irq);
    pic_clear_mask(1);
    /* drain any pending byte */
    inb(0x60);
}
