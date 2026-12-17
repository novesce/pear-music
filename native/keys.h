// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <jansson.h>
#include <xkbcommon/xkbcommon.h>
#include "tools/desktop.h"

// A zeroed table uses the generated defaults. The recorder is active only
// while Pear's own shortcut dialog has focus.
struct pear_keys {
    struct {
        xkb_keysym_t key;
        unsigned mods;
        char label[48];
    } custom[CMD_COUNT];
};
enum { KEYS_SET = -1, KEYS_INVALID = -2, KEYS_WAIT = -3, KEYS_CANCEL = -4 };
void keys_load(struct pear_keys *, json_t *overrides);
json_t *keys_save(const struct pear_keys *);
const char *keys_label(const struct pear_keys *, int id);
int keys_match(const struct pear_keys *, xkb_keysym_t, unsigned mods, bool typing);
// Returns the command ID on conflict, otherwise a negative KEYS_* result.
int keys_assign(struct pear_keys *, int id, xkb_keysym_t, unsigned mods);
int keys_reset(struct pear_keys *, int id);
