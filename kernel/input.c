#include "input.h"
#include "input_ring.h"
#include "interrupts.h"
#include "proc.h"
#include "spinlock.h"
#include "wm.h"

extern bool wm_keyboard_captured(void) __attribute__((weak));
extern bool wm_active(void) __attribute__((weak));

#define INPUT_READY 1U

/* Input is a single ordered stream even though only bytes are ever given
 * to the console. WM actions share that stream so a chord cannot overtake
 * printable input that was typed before it. While the compositor is up,
 * console readers take only KEY entries and leave actions queued for it;
 * without a compositor nothing consumes actions, so they are dropped on
 * sight rather than accumulating. */
static struct input_ring ring;
static spinlock_t input_lock = SPINLOCK_INIT;
static struct task_event_channel input_ready;

static void input_push_event(const struct input_event *ev)
{
    uint64_t flags = spin_lock_irqsave(&input_lock);

    if (!input_ring_push(&ring, ev)) {
        spin_unlock_irqrestore(&input_lock, flags);
        return;                   /* full: drop */
    }
    if (ev->type == INPUT_EVENT_KEY)
        task_event_notify(&input_ready, INPUT_READY);
    spin_unlock_irqrestore(&input_lock, flags);
}

void input_push(uint8_t c)
{
    struct input_event ev = {
        INPUT_EVENT_KEY, c, 0, 0, 0
    };

    input_push_event(&ev);
}

void input_push_wm_action(uint8_t action, uint8_t binding, uint32_t arg)
{
    struct input_event ev = {
        INPUT_EVENT_WM_ACTION, 0, action, binding, arg
    };

    input_push_event(&ev);
}

bool input_available(void)
{
    uint64_t flags = spin_lock_irqsave(&input_lock);
    bool available = ring.key_count != 0;
    spin_unlock_irqrestore(&input_lock, flags);
    return available;
}

/* Pop the next console byte. With the compositor up, WM action entries stay
 * in the ring for it; without one they are meaningless to fd 0 and are
 * discarded as they are encountered. */
static int input_pop_key_locked(void)
{
    struct input_event ev;

    if (wm_active && wm_active()) {
        if (!input_ring_take(&ring, INPUT_EVENT_KEY, &ev))
            return -1;
    } else if (!input_ring_pop_key_dropping(&ring, &ev)) {
        return -1;
    }
    return ev.key;
}

int input_trygetc(void)
{
    uint64_t flags = spin_lock_irqsave(&input_lock);
    bool captured = wm_keyboard_captured && wm_keyboard_captured();
    int c = captured ? -1 : input_pop_key_locked();

    spin_unlock_irqrestore(&input_lock, flags);
    return c;
}

/* Pop the head of the ordered stream, whatever kind it is. The compositor
 * uses this while it owns keyboard input, which preserves the ordering of
 * ordinary keys and WM chords. */
int input_tryget_event(struct input_event *out)
{
    uint64_t flags;
    bool ok;

    if (!out)
        return -1;
    flags = spin_lock_irqsave(&input_lock);
    ok = input_ring_pop(&ring, out);
    spin_unlock_irqrestore(&input_lock, flags);
    return ok ? 0 : -1;
}

/* The compositor may take a WM action wherever it sits in the stream; the
 * take leaves every console byte queued and in order, so an unfocused chord
 * is no longer stuck behind typed input. */
int input_tryget_wm_action(struct input_event *out)
{
    uint64_t flags;
    bool ok;

    if (!out)
        return -1;
    flags = spin_lock_irqsave(&input_lock);
    ok = input_ring_take(&ring, INPUT_EVENT_WM_ACTION, out);
    spin_unlock_irqrestore(&input_lock, flags);
    return ok ? 0 : -1;
}

int input_getc(void)
{
    for (;;) {
        uint64_t flags = spin_lock_irqsave(&input_lock);
        bool captured = wm_keyboard_captured && wm_keyboard_captured();
        if (!captured) {
            int c = input_pop_key_locked();
            if (c >= 0) {
                spin_unlock_irqrestore(&input_lock, flags);
                return c;
            }
            if (sched_active) {
                if (task_event_wait_locked(&input_ready, INPUT_READY,
                                           UINT64_MAX, &input_lock, flags) < 0)
                    return -1;
                continue;
            }
        }
        spin_unlock_irqrestore(&input_lock, flags);
        if (sched_active) {
            if (current && current->kill_pending)
                return -1;
            /* Focus can make queued bytes readable without an enqueue. */
            task_sleep_ticks(1);
        } else {
            __asm__ volatile("sti; hlt");
        }
    }
}
