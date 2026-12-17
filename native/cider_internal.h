// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CIDER_INTERNAL_H
#define PEAR_CIDER_INTERNAL_H
#include "app.h"
#include "cider.h"
#include <jansson.h>
bool cider_valid_text(const char *, size_t capacity);
struct cider {
    struct area storage, input;
    struct plugin_pack pack;
    int fd;
    bool zip, folder;
    int scan_pid, scan_handle;
    struct cider_snapshot *snapshot;
    struct cider_view view;
    json_t *files, *modules, *config;
    char main[513];
    struct cider_runtime *live;
};
#endif
