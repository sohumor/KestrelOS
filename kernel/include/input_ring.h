#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "input.h"

/* The console/WM input stream is a single ordered ring shared by keyboard
 * bytes and bounded WM actions. One slot is always kept empty so a full ring
 * stays distinguishable from an empty one, and key_count tracks the live KEY
 * entries exactly so availability checks never scan. Header-only so host
 * tests exercise the same wrap, take and drop arithmetic the kernel runs
 * under input_lock. */
#define INPUT_RING_SIZE 512

struct input_ring {
    struct input_event buf[INPUT_RING_SIZE];
    unsigned head;
    unsigned tail;
    unsigned key_count;
};

static inline bool input_ring_push(struct input_ring *r,
                                   const struct input_event *ev)
{
    unsigned next = (r->head + 1) % INPUT_RING_SIZE;

    if (next == r->tail)
        return false;               /* full: drop */
    r->buf[r->head] = *ev;
    r->head = next;
    if (ev->type == INPUT_EVENT_KEY)
        r->key_count++;
    return true;
}

/* Remove the entry at the head of the stream, whatever kind it is. */
static inline bool input_ring_pop(struct input_ring *r, struct input_event *out)
{
    struct input_event ev;

    if (r->head == r->tail)
        return false;
    ev = r->buf[r->tail];
    r->tail = (r->tail + 1) % INPUT_RING_SIZE;
    if (ev.type == INPUT_EVENT_KEY && r->key_count)
        r->key_count--;
    *out = ev;
    return true;
}

/* Remove the first entry of `type` wherever it sits in the stream. Entries
 * ahead of the match keep their relative order: they slide one slot toward
 * it and the freed tail slot is dropped, so head and the tail..head span
 * stay exact and no other entry is consumed or reordered. */
static inline bool input_ring_take(struct input_ring *r, uint8_t type,
                                   struct input_event *out)
{
    unsigned count = (r->head + INPUT_RING_SIZE - r->tail) % INPUT_RING_SIZE;
    unsigned k;

    for (k = 0; k < count; k++) {
        if (r->buf[(r->tail + k) % INPUT_RING_SIZE].type == type)
            break;
    }
    if (k == count)
        return false;
    *out = r->buf[(r->tail + k) % INPUT_RING_SIZE];
    for (unsigned j = k; j > 0; j--)
        r->buf[(r->tail + j) % INPUT_RING_SIZE] =
            r->buf[(r->tail + j - 1) % INPUT_RING_SIZE];
    r->tail = (r->tail + 1) % INPUT_RING_SIZE;
    if (out->type == INPUT_EVENT_KEY && r->key_count)
        r->key_count--;
    return true;
}

/* Legacy console pop: leading non-KEY entries are discarded as they are met
 * and the first KEY entry is returned. Only used when no compositor will
 * ever consume WM actions, so they must not accumulate. */
static inline bool input_ring_pop_key_dropping(struct input_ring *r,
                                               struct input_event *out)
{
    while (r->head != r->tail) {
        struct input_event ev = r->buf[r->tail];

        r->tail = (r->tail + 1) % INPUT_RING_SIZE;
        if (ev.type != INPUT_EVENT_KEY)
            continue;
        if (r->key_count)
            r->key_count--;
        *out = ev;
        return true;
    }
    return false;
}
