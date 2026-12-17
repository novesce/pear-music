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
