#include "input.h"
#include "interrupts.h"
#include "proc.h"
#include "spinlock.h"
#include "wm.h"

extern bool wm_keyboard_captured(void) __attribute__((weak));

#define BUFSZ 512
#define INPUT_READY 1U

/* Input is a single ordered stream even though only bytes are ever given
 * to the console. WM actions share that stream so a chord cannot overtake
 * printable input that was typed before it. Console readers skip and drop
 * action entries; while a window is focused the compositor is the reader
 * and sees both kinds in order. */
static struct input_event buf[BUFSZ];
static volatile unsigned head, tail;
static volatile unsigned key_count;
static spinlock_t input_lock = SPINLOCK_INIT;
static struct task_event_channel input_ready;

static void input_push_event(const struct input_event *ev)
{
    uint64_t flags = spin_lock_irqsave(&input_lock);
    unsigned next = (head + 1) % BUFSZ;

    if (next == tail) {
        spin_unlock_irqrestore(&input_lock, flags);
        return;                   /* full: drop */
    }
    buf[head] = *ev;
    head = next;
    if (ev->type == INPUT_EVENT_KEY) {
        key_count++;
        task_event_notify(&input_ready, INPUT_READY);
    }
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
    bool available = key_count != 0;
    spin_unlock_irqrestore(&input_lock, flags);
    return available;
}

/* Pop the next console byte. WM action entries are meaningless to fd 0 and
 * are discarded as they are encountered. */
static int input_pop_key_locked(void)
{
    while (head != tail) {
        struct input_event ev = buf[tail];

        tail = (tail + 1) % BUFSZ;
        if (ev.type != INPUT_EVENT_KEY)
            continue;
        if (key_count)
            key_count--;
        return ev.key;
    }
    return -1;
}

int input_trygetc(void)
{
    uint64_t flags = spin_lock_irqsave(&input_lock);
    int c = input_pop_key_locked();
    spin_unlock_irqrestore(&input_lock, flags);
    return c;
}

/* Pop the head of the ordered stream, whatever kind it is. The compositor
 * uses this while it owns keyboard input, which preserves the ordering of
 * ordinary keys and WM chords. */
int input_tryget_event(struct input_event *out)
{
    uint64_t flags;
    struct input_event ev;

    if (!out)
        return -1;
    flags = spin_lock_irqsave(&input_lock);
    if (head == tail) {
        spin_unlock_irqrestore(&input_lock, flags);
        return -1;
    }
    ev = buf[tail];
    tail = (tail + 1) % BUFSZ;
    if (ev.type == INPUT_EVENT_KEY && key_count)
        key_count--;
    spin_unlock_irqrestore(&input_lock, flags);
    *out = ev;
    return 0;
}

/* Without a focused window the console still owns bytes. In that state the
 * compositor may take a WM action only when it is at the head of the stream;
 * it must not skip or consume console input. */
int input_tryget_wm_action(struct input_event *out)
{
    uint64_t flags;
    struct input_event ev;

    if (!out)
        return -1;
    flags = spin_lock_irqsave(&input_lock);
    if (head == tail || buf[tail].type != INPUT_EVENT_WM_ACTION) {
        spin_unlock_irqrestore(&input_lock, flags);
        return -1;
    }
    ev = buf[tail];
    tail = (tail + 1) % BUFSZ;
    spin_unlock_irqrestore(&input_lock, flags);
    *out = ev;
    return 0;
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
