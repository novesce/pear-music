// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "tools/palettes.h"
static const char *fields[] = {"Accent", "Window", "Sidebar", "Panels", "Player", "Text", "Muted text"};
static double luminance(uint32_t v) {
    return .2126 * linear_rgb(v & 255) + .7152 * linear_rgb(v >> 8 & 255) +
           .0722 * linear_rgb(v >> 16 & 255);
}
static uint32_t adjusted(uint32_t input, uint32_t target, double min, const uint32_t *surface, int n) {
    double lum[4];
    for (int i = 0; i < n; i++)
        lum[i] = luminance(surface[i]) + .05;
    for (int j = 0; j < 32; j++) {
        uint32_t color = 0xff000000;
        for (int k = 0; k < 24; k += 8) {
            int a = input >> k & 255, b = target >> k & 255;
            color |= (uint32_t)(a + (b - a) * j / 32) << k;
        }
        double ink = luminance(color) + .05;
        int i = 0;
        while (i < n && fmax(ink, lum[i]) >= min * fmin(ink, lum[i]))
            i++;
        if (i == n) return color;
    }
    return target;
}
void theme_apply(struct app *a) {
    struct colors *t = &a->controls->theme;
    uint32_t *v = t->value, *raw = t->original;
    t->light = luminance(raw[WINDOW_FILL]) > .179;
    uint32_t ink = t->light ? 0xff000000u : 0xffffffffu;
    v[WINDOW_FILL] = raw[WINDOW_FILL];
    for (int i = SIDE_FILL; i <= PLAYER_FILL; i++)
        v[i] = adjusted(raw[i], raw[WINDOW_FILL], 4.5, &ink, 1);
    v[TEXT_INK] = adjusted(raw[TEXT_INK], ink, 4.5, v + 1, 4);
    v[MUTED_INK] = adjusted(raw[MUTED_INK], ink, 3, v + 1, 4);
    a->accent = v[0] = adjusted(raw[0], ink, 3, v + 1, 4);
    a->dirty = true;
}
void theme_read(struct app *a, json_t *obj) {
    struct colors *t = &a->controls->theme;
    memcpy(t->original, palette[0].colors, sizeof t->original);
    if (a->accent) t->original[0] = a->accent;
    if (json_array_size(obj) == PAINTS)
        for (int i = 0; i < PAINTS; i++) {
            json_int_t x = json_integer_value(json_array_get(obj, i));
            if (x >= 0xff000000LL && x <= 0xffffffffLL) t->original[i] = x;
        }
    theme_apply(a);
}
json_t *theme_save(const struct app *a) {
    json_t *array = json_array();
    for (int i = 0; i < PAINTS; i++)
        json_array_append_new(array, json_integer(a->controls->theme.original[i]));
    return array;
}
void theme_menu(struct app *a) {
    struct controls *c = a->controls;
    COPY(c->title, "Window and text colors");
    COPY(c->hint, "Press Apply to save. Pear adjusts contrast for readability.");
    button(a, ICON_CHECK, "Apply colors", THEME_SELECT, -1);
    for (int i = 0; i < PAINTS; i++) {
        uint32_t n = c->paint[i];
        char text[16];
        snprintf(text, sizeof text, "#%02X%02X%02X", n & 255, n >> 8 & 255, n >> 16 & 255);
        option(a, ICON_SPARKLE, fields[i], text, THEME_SELECT, i);
    }
    for (size_t i = 0; i < LEN(palette); i++)
        option(a, ICON_SETTINGS, palette[i].name, "Preset", THEME_SELECT, PAINTS + i);
}
void theme_choice(struct app *a, int which) {
    struct controls *c = a->controls;
    if (which == -2)
        memcpy(c->paint, c->theme.original, sizeof c->paint);
    else if (which == -1) {
        memcpy(c->theme.original, c->paint, sizeof c->paint);
        c->changed = true;
        theme_apply(a);
        return;
    } else if (which >= PAINTS)
        memcpy(c->paint, palette[which - PAINTS].colors, sizeof c->paint);
    else {
        c->swatch = which;
        open_menu(a, THEME_INPUT);
        COPY(c->title, fields[which]);
        return;
    }
    open_menu(a, THEME_PANEL);
}
bool theme_custom(struct app *a, const char *value) {
    if (*value == '#') value++;
    if (strlen(value) != 6 || strspn(value, "0123456789abcdefABCDEF") != 6) return false;
    uint32_t n = strtoul(value, NULL, 16);
    a->controls->paint[a->controls->swatch] = 0xff000000u | ((n & 255) << 16) | (n & 0xff00) | (n >> 16);
    open_menu(a, THEME_PANEL);
    return true;
}
