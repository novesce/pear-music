// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <jansson.h>
enum paint { ACCENT_INK, WINDOW_FILL, SIDE_FILL, PANEL_FILL, PLAYER_FILL, TEXT_INK, MUTED_INK, PAINTS };
struct colors {
    uint32_t original[PAINTS], value[PAINTS];
    bool light;
};
struct app;
void theme_apply(struct app *);
void theme_read(struct app *, json_t *);
json_t *theme_save(const struct app *);
void theme_menu(struct app *);
void theme_choice(struct app *, int);
bool theme_custom(struct app *, const char *);
enum { THEME_WATCH_TAG = 15350 };
bool theme_watch_open(struct app *);
void theme_watch_event(struct app *, uint64_t tag, int res);
void theme_watch_close(struct app *);
bool theme_select_name(struct app *, const char *name);
