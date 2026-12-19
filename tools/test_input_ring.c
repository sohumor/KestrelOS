#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "input_ring.h"

#define EXPECT(x) do { \
    if (!(x)) { \
        fprintf(stderr, "input ring test failed at line %d: %s\n", \
                __LINE__, #x); \
        return 1; \
    } \
} while (0)

#define KEV(k) ((struct input_event){ INPUT_EVENT_KEY, (uint8_t)(k), 0, 0, 0 })
#define AEV(a) ((struct input_event){ INPUT_EVENT_WM_ACTION, 0, (uint8_t)(a), 0, (uint32_t)(a) })

static void ring_reset(struct input_ring *r)
{
    memset(r, 0, sizeof(*r));
}

static int test_ordered_stream(void)
{
    struct input_ring r;
    struct input_event ev;

    ring_reset(&r);
    EXPECT(input_ring_push(&r, &KEV(0x11)));
    EXPECT(input_ring_push(&r, &AEV(0x21)));
    EXPECT(input_ring_push(&r, &KEV(0x22)));
    EXPECT(r.key_count == 2);

    /* Console take(KEY) must not swallow the queued chord, and the chord
     * take must not swallow the trailing byte. */
    EXPECT(input_ring_take(&r, INPUT_EVENT_KEY, &ev));
    EXPECT(ev.type == INPUT_EVENT_KEY && ev.key == 0x11);
    EXPECT(r.key_count == 1);
    EXPECT(input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    EXPECT(ev.type == INPUT_EVENT_WM_ACTION && ev.action == 0x21);
    EXPECT(input_ring_pop(&r, &ev));
    EXPECT(ev.type == INPUT_EVENT_KEY && ev.key == 0x22);
    EXPECT(r.key_count == 0);
    EXPECT(!input_ring_pop(&r, &ev));
    EXPECT(!input_ring_take(&r, INPUT_EVENT_KEY, &ev));
    EXPECT(!input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    return 0;
}

static int test_take_skips_without_reordering(void)
{
    struct input_ring r;
    struct input_event ev;

    /* The regression: a chord queued behind console bytes must survive a
     * console read and still reach the compositor in order. */
    ring_reset(&r);
    EXPECT(input_ring_push(&r, &AEV(0x31)));
    EXPECT(input_ring_push(&r, &KEV(0x41)));
    EXPECT(r.key_count == 1);

    EXPECT(input_ring_take(&r, INPUT_EVENT_KEY, &ev));
    EXPECT(ev.type == INPUT_EVENT_KEY && ev.key == 0x41);
    EXPECT(r.key_count == 0);
    /* The action is still queued, untouched. */
    EXPECT(input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    EXPECT(ev.type == INPUT_EVENT_WM_ACTION && ev.action == 0x31);
    EXPECT(r.head == r.tail);

    /* Two chords behind two keys: taking the first action leaves the
     * remaining stream byte-for-byte ordered. */
    ring_reset(&r);
    EXPECT(input_ring_push(&r, &KEV(0x51)));
    EXPECT(input_ring_push(&r, &KEV(0x52)));
    EXPECT(input_ring_push(&r, &AEV(0x61)));
    EXPECT(input_ring_push(&r, &AEV(0x62)));
    EXPECT(r.key_count == 2);

    EXPECT(input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    EXPECT(ev.type == INPUT_EVENT_WM_ACTION && ev.action == 0x61);
    EXPECT(r.key_count == 2);
    EXPECT(input_ring_pop(&r, &ev) && ev.key == 0x51);
    EXPECT(input_ring_pop(&r, &ev) && ev.key == 0x52);
    EXPECT(input_ring_pop(&r, &ev));
    EXPECT(ev.type == INPUT_EVENT_WM_ACTION && ev.action == 0x62);
    EXPECT(r.key_count == 0);
    EXPECT(!input_ring_pop(&r, &ev));
    return 0;
}

static int test_take_across_wrap(void)
{
    struct input_ring r;
    struct input_event ev;

    /* Park head/tail so the four entries straddle the wrap point. */
    ring_reset(&r);
    r.tail = INPUT_RING_SIZE - 2;
    r.head = INPUT_RING_SIZE - 2;
    EXPECT(input_ring_push(&r, &KEV(0x71)));
    EXPECT(input_ring_push(&r, &KEV(0x72)));
    EXPECT(input_ring_push(&r, &AEV(0x81)));
    EXPECT(input_ring_push(&r, &AEV(0x82)));
    EXPECT(r.head == 2 && r.tail == INPUT_RING_SIZE - 2);
    EXPECT(r.key_count == 2);

    EXPECT(input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    EXPECT(ev.type == INPUT_EVENT_WM_ACTION && ev.action == 0x81);
    EXPECT(r.key_count == 2);
    EXPECT(input_ring_pop(&r, &ev) && ev.key == 0x71);
    EXPECT(input_ring_pop(&r, &ev) && ev.key == 0x72);
    EXPECT(input_ring_pop(&r, &ev));
    EXPECT(ev.type == INPUT_EVENT_WM_ACTION && ev.action == 0x82);
    EXPECT(r.key_count == 0);
    EXPECT(!input_ring_pop(&r, &ev));
    return 0;
}

static int test_capacity(void)
{
    struct input_ring r;
    struct input_event ev;
    unsigned i;

    ring_reset(&r);
    for (i = 0; i < INPUT_RING_SIZE - 1; i++) {
        if (!input_ring_push(&r, &KEV((uint8_t)i)))
            break;
    }
    EXPECT(i == INPUT_RING_SIZE - 1);
    EXPECT(r.key_count == INPUT_RING_SIZE - 1);
    EXPECT(!input_ring_push(&r, &KEV(0xEE)));

    /* Taking from a full ring works and frees exactly one slot. */
    EXPECT(input_ring_take(&r, INPUT_EVENT_KEY, &ev));
    EXPECT(ev.key == 0);
    EXPECT(r.key_count == INPUT_RING_SIZE - 2);
    EXPECT(input_ring_push(&r, &KEV(0xEF)));
    EXPECT(r.key_count == INPUT_RING_SIZE - 1);
    return 0;
}

static int test_pop_key_dropping(void)
{
    struct input_ring r;
    struct input_event ev;

    /* Legacy console behaviour: actions ahead of the first key are dropped. */
    ring_reset(&r);
    EXPECT(input_ring_push(&r, &AEV(0x91)));
    EXPECT(input_ring_push(&r, &AEV(0x92)));
    EXPECT(input_ring_push(&r, &KEV(0x93)));
    EXPECT(r.key_count == 1);

    EXPECT(input_ring_pop_key_dropping(&r, &ev));
    EXPECT(ev.type == INPUT_EVENT_KEY && ev.key == 0x93);
    EXPECT(r.key_count == 0);
    EXPECT(!input_ring_pop_key_dropping(&r, &ev));
    EXPECT(r.head == r.tail);

    /* Actions alone are discarded too; the ring ends empty either way. */
    ring_reset(&r);
    EXPECT(input_ring_push(&r, &AEV(0xA1)));
    EXPECT(!input_ring_pop_key_dropping(&r, &ev));
    EXPECT(r.head == r.tail);
    EXPECT(r.key_count == 0);
    return 0;
}

static int test_empty_and_absent(void)
{
    struct input_ring r;
    struct input_event ev;
    unsigned head, tail, keys;

    ring_reset(&r);
    head = r.head; tail = r.tail; keys = r.key_count;
    EXPECT(!input_ring_pop(&r, &ev));
    EXPECT(!input_ring_take(&r, INPUT_EVENT_KEY, &ev));
    EXPECT(!input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    EXPECT(!input_ring_pop_key_dropping(&r, &ev));
    EXPECT(r.head == head && r.tail == tail && r.key_count == keys);

    /* A take for an absent type must leave every entry untouched. */
    ring_reset(&r);
    EXPECT(input_ring_push(&r, &KEV(0xB1)));
    head = r.head; tail = r.tail; keys = r.key_count;
    EXPECT(!input_ring_take(&r, INPUT_EVENT_WM_ACTION, &ev));
    EXPECT(r.head == head && r.tail == tail && r.key_count == keys);
    EXPECT(input_ring_pop(&r, &ev));
    EXPECT(ev.key == 0xB1);
    EXPECT(r.key_count == 0);
    return 0;
}

int main(void)
{
    if (test_ordered_stream() || test_take_skips_without_reordering() ||
        test_take_across_wrap() || test_capacity() ||
        test_pop_key_dropping() || test_empty_and_absent())
        return 1;
    puts("input ring: ordered stream, take/pop/drop, wrap and capacity passed");
    return 0;
}
