// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CIDER_INTERNAL_H
#define PEAR_CIDER_INTERNAL_H
#include "app.h"
#include "cider.h"
#include <jansson.h>
bool cider_valid_text(const char *, size_t capacity);
struct cider_slot {
    struct plugin_pack pack;
    struct cider_view view;
    json_t *files, *modules, *config;
    char main[513];
    struct cider_runtime *live;
};
struct cider {
    struct area storage, input;
    int fd;
    bool zip, folder;
    int scan_pid, scan_handle;
    struct cider_snapshot *snapshot;
    int active;
    int loading_slot;
    struct cider_slot slots[CIDER_MAX_SLOTS];
    char pending_install[512];
};
#endif
