// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"
#include "desktop.h"
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include "tools/palettes.h"

static const char *fields[] = {"Accent", "Window", "Sidebar", "Panels", "Player", "Text", "Muted text"};
static int theme_watch_fd = -1;
static int theme_watch_wd = -1;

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
    uint32_t accent_src = raw[0];
    uint32_t sys_argb = 0;
    if (a->controls->view.follow_system_accent && desktop_accent_color(a->desktop, &sys_argb)) {
        accent_src = 0xff000000u | ((sys_argb & 0xffu) << 16) | (sys_argb & 0xff00u) |
                     ((sys_argb >> 16) & 0xffu);
    }
    a->accent = v[0] = adjusted(accent_src, ink, 3, v + 1, 4);
    a->dirty = true;
}
static bool parse_hex_color(const char *s, uint32_t *out) {
    if (!s || !out) return false;
    if (*s == '#') s++;
    if (strlen(s) != 6 || strspn(s, "0123456789abcdefABCDEF") != 6) return false;
    unsigned long n = strtoul(s, NULL, 16);
    *out = 0xff000000u | ((uint32_t)(n & 255) << 16) | (uint32_t)(n & 0xff00) | (uint32_t)(n >> 16);
    return true;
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
static const char *preset_detail(const char *name) {
    if (!strcmp(name, "Sumi")) return "Editorial dark · Vermilion";
    if (!strcmp(name, "Washi")) return "Editorial paper · Hanko red";
    return "Preset";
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
        option(a, ICON_COUNT, fields[i], text, THEME_SELECT, i);
    }
    for (size_t i = 0; i < LEN(palette); i++)
        option(a, ICON_SETTINGS, palette[i].name, preset_detail(palette[i].name), THEME_SELECT, PAINTS + i);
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
    uint32_t color;
    if (!parse_hex_color(value, &color)) return false;
    a->controls->paint[a->controls->swatch] = color;
    open_menu(a, THEME_PANEL);
    return true;
}

static bool load_theme_file(struct app *a, const char *path, const char *name) {
    if (!a || !a->controls) return false;
    json_error_t err;
    json_t *root = json_load_file(path, JSON_REJECT_DUPLICATES, &err);
    if (!root) return false;
    struct colors *t = &a->controls->theme;
    uint32_t next[PAINTS];
    memcpy(next, t->original, sizeof next);
    bool updated = false;

    json_t *arr = json_is_array(root) ? root : json_object_get(root, "colors");
    if (json_is_array(arr) && json_array_size(arr) == PAINTS) {
        updated = true;
        for (int i = 0; i < PAINTS; i++) {
            json_t *item = json_array_get(arr, i);
            if (json_is_integer(item)) {
                json_int_t x = json_integer_value(item);
                if (x >= 0xff000000LL && x <= 0xffffffffLL) next[i] = (uint32_t)x;
                else { updated = false; break; }
            } else if (json_is_string(item)) {
                if (!parse_hex_color(json_string_value(item), &next[i])) { updated = false; break; }
            } else {
                updated = false;
                break;
            }
        }
    } else if (json_is_object(root)) {
        static const char *const keys[PAINTS] = {"accent", "window", "sidebar", "panels",
                                                 "player", "text",   "muted"};
        for (int i = 0; i < PAINTS; i++) {
            json_t *item = json_object_get(root, keys[i]);
            if (json_is_string(item) && parse_hex_color(json_string_value(item), &next[i]))
                updated = true;
        }
    }

    json_decref(root);
    if (!updated) return false;
    memcpy(t->original, next, sizeof t->original);
    memcpy(a->controls->paint, next, sizeof a->controls->paint);
    a->controls->changed = true;
    theme_apply(a);
    snprintf(a->status, sizeof a->status, "Reloaded theme · %s", name);
    return true;
}

bool theme_watch_open(struct app *a) {
    if (!a || !a->ring || !*a->root || theme_watch_fd >= 0) return false;
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof dir, "%s/themes", a->root);
    if (n <= 0 || n >= (int)sizeof dir) return false;
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) return false;
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return false;
    int wd = inotify_add_watch(fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    if (wd < 0) {
        close(fd);
        return false;
    }
    if (!ring_watch(a->ring, fd, POLLIN, THEME_WATCH_TAG, true)) {
        inotify_rm_watch(fd, wd);
        close(fd);
        return false;
    }
    theme_watch_fd = fd;
    theme_watch_wd = wd;
    return true;
}

void theme_watch_event(struct app *a, uint64_t tag, int res) {
    if (!a || tag != THEME_WATCH_TAG || theme_watch_fd < 0) return;
    if (res < 0) {
        theme_watch_close(a);
        return;
    }
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        ssize_t got = read(theme_watch_fd, buf, sizeof buf);
        if (got <= 0) break;
        for (char *p = buf; p < buf + got;) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            if (ev->len > 0) {
                const char *dot = strrchr(ev->name, '.');
                if (dot && !strcmp(dot, ".json") && !strchr(ev->name, '/')) {
                    char path[PATH_MAX];
                    int n = snprintf(path, sizeof path, "%s/themes/%s", a->root, ev->name);
                    if (n > 0 && n < (int)sizeof path) load_theme_file(a, path, ev->name);
                }
            }
            p += sizeof(struct inotify_event) + ev->len;
        }
    }
}

void theme_watch_close(struct app *a) {
    if (theme_watch_fd < 0) return;
    if (a && a->ring) ring_unwatch(a->ring, THEME_WATCH_TAG);
    if (theme_watch_wd >= 0) inotify_rm_watch(theme_watch_fd, theme_watch_wd);
    close(theme_watch_fd);
    theme_watch_fd = -1;
    theme_watch_wd = -1;
}

bool theme_select_name(struct app *a, const char *name) {
    if (!a || !a->controls || !name || !*name) return false;
    for (size_t i = 0; i < LEN(palette); i++) {
        if (!strcasecmp(palette[i].name, name)) {
            memcpy(a->controls->theme.original, palette[i].colors, sizeof a->controls->theme.original);
            memcpy(a->controls->paint, palette[i].colors, sizeof a->controls->paint);
            theme_apply(a);
            return true;
        }
    }
    return false;
}
