#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "kestrel_abi.h"

/* Pure keybinding-table operations. These are shared by the keyboard IRQ
 * path, the WM configuration syscall, and host tests. */
uint16_t wm_bind_key_from_scancode(uint8_t scancode, bool extended);
void wm_bind_table_defaults(struct k_wm_bind_table *out);
int wm_bind_table_sanitize(const struct k_wm_bind_table *in,
                           struct k_wm_bind_table *out);
int wm_bind_table_lookup(const struct k_wm_bind_table *table,
                         uint16_t key, uint8_t mods,
                         struct k_wm_bind *out, uint32_t *index_out);

/* Active kernel table. Replacements are atomic with respect to IRQ-time
 * lookups; lookup copies the winning entry before returning it. */
void wm_bindings_get(struct k_wm_bind_table *out);
void wm_bindings_set(const struct k_wm_bind_table *table);
int wm_bindings_lookup(uint16_t key, uint8_t mods,
                       struct k_wm_bind *out, uint32_t *index_out);
