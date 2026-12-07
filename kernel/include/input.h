#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Special (non-ASCII) key codes pushed into the input buffer. */
#define KEY_UP     0x80
#define KEY_DOWN   0x81
#define KEY_LEFT   0x82
#define KEY_RIGHT  0x83
#define KEY_HOME   0x84
#define KEY_END    0x85
#define KEY_PGUP   0x86
#define KEY_PGDN   0x87
#define KEY_DELETE 0x88

/* The input stream carries ordinary bytes and bounded WM actions in one
 * ordered queue. Console readers only ever receive the bytes. */
#define INPUT_EVENT_KEY       0U
#define INPUT_EVENT_WM_ACTION 1U

struct input_event {
    uint8_t type;
    uint8_t key;
    uint8_t action;
    uint8_t binding;
    uint32_t arg;
};

void input_push(uint8_t c);
void input_push_wm_action(uint8_t action, uint8_t binding, uint32_t arg);
bool input_available(void);
int  input_getc(void);                    /* blocking; bytes only */
int  input_trygetc(void);                 /* next byte, or -1 if empty */
int  input_tryget_event(struct input_event *out);
int  input_tryget_wm_action(struct input_event *out);
