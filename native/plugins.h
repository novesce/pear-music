// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_PLUGINS_H
#define PEAR_PLUGINS_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct app;
struct wl_registry;
struct wl_seat;
enum { PLUGINS_START = 710, PLUGINS_END = 720 };
struct plugin_item {
    char title[193], action[8], text[721];
    double value;
};
struct plugin_pack {
    char id[41], name[145], description[601];
    int count;
    bool enabled;
    struct plugin_item commands[12];
};
bool plugins_open(struct app *);
void plugins_event(struct app *, uint64_t tag, int result);
int plugins_count(const struct app *);
const struct plugin_pack *plugins_get(const struct app *, int index);
bool plugin_render(const struct app *, const struct plugin_item *, char *dst, size_t capacity);
bool clipboard_copy(struct app *, const char *);
bool plugin_copy(struct app *, const struct plugin_item *);
bool plugin_paste(struct app *, void (*completion)(struct app *, const char *));
bool plugin_paste_json(struct app *, void (*completion)(struct app *, const char *));
void plugins_global(struct app *, struct wl_registry *, uint32_t name, const char *type,
                    uint32_t version);
void plugins_serial(struct app *, struct wl_seat *, uint32_t serial);
void plugins_wayland_close(struct app *);
void plugins_close(struct app *); // after ring_close
#endif
