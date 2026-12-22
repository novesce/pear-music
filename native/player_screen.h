// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <wayland-client.h>

struct player_layout {
    int ax, ay, art, x, w, bar, cy, unit, zoom;
    struct hit buttons[5];
};

// Both drawing and input use logical surface coordinates at the player's
// own scale. Stack the artwork above the transport on a portrait monitor.
static inline struct player_layout player_layout(int w, int h) {
    int unit = w / 23 < h / 15 ? w / 23 : h / 15;
    if (unit < 14) unit = 14;
    if (unit > 84) unit = 84;
    bool wide = w * 4 >= h * 5;
    int edge = wide ? w * 39 / 100 : w * 7 / 10;
    int room = wide ? h * 7 / 10 : h - unit * 10;
    int art = edge < room ? edge : room;
    if (art < 0) art = 0;
    int ax = wide ? w / 14 : (w - art) / 2;
    int ay = wide ? (h - art) / 2 : (h - art - 7 * unit) / 2;
    int x = wide ? ax + art + w / 16 : w / 10;
    int width = w - x - (wide ? ax : x);
    int bar = wide ? h / 2 + unit : ay + art + 4 * unit;
    int cy = bar + 2 * unit;
    int cx = x + width / 2;
    int step = width / 4 < 2 * unit ? width / 4 : 2 * unit;
    int half = unit * 2 / 3;
    if (half < 22) half = 22;
    if (half > step / 2) half = step / 2;
    return (struct player_layout){
        .ax = ax, .ay = ay, .art = art, .x = x, .w = width, .bar = bar, .cy = cy, .unit = unit,
        .zoom = 100,
        .buttons = {{w - 60, 8, 52, 52, DISMISS, 0},
                    {cx - step - half, cy - half, half * 2, half * 2, PREV, 0},
                    {cx - half, cy - half, half * 2, half * 2, PLAY, 0},
                    {cx + step - half, cy - half, half * 2, half * 2, NEXT, 0},
                    {x, bar - unit / 2, width, unit, SEEK, 0}}};
}
static inline struct hit player_target(const struct player_layout *l, int x, int y) {
    if (l->zoom) {
        x = x * 100 / l->zoom;
        y = y * 100 / l->zoom;
        for (unsigned i = 0; i < LEN(l->buttons); i++) {
            struct hit b = l->buttons[i];
            if ((unsigned)(x - b.x) < (unsigned)b.w && (unsigned)(y - b.y) < (unsigned)b.h) return b;
        }
    }
    return (struct hit){0};
}
static inline int player_scale(int w, int h, int scale) {
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return 0;
    if (scale > 4) scale = 4;
    while (scale && (w * scale > 8192 || h * scale > 8192 ||
                     (int64_t)w * h * scale * scale > 33554432)) scale--;
    return scale;
}

struct screen_output {
    struct wl_output *object;
    uint32_t id;
    char name[64], model[128];
    int scale;
    bool here;
};
enum { SCREEN_WINDOW = -2, SCREEN_LYRICS = -3 };
struct screen_window {
    struct wl_surface *surface;
    struct xdg_surface *xdg;
    struct xdg_toplevel *top;
    struct shm_out *soft;
    struct screen_output *target;
    int w, h, scale, second, duration, cue, lines;
    bool fullscreen, lyrics;
    bool configured, resize, pointer, keyboard, touching, playing, have_song;
    int32_t finger;
    int x, y;
    enum action pressed;
    struct player_layout layout;
    struct song song;
    const uint32_t *image;
};
struct player_screen {
    struct wl_compositor *compositor;
    struct xdg_wm_base *wm;
    struct wl_shm *shm;
    struct screen_output outputs[16];
    struct screen_window window;
};
void screen_global(struct player_screen *, struct wl_registry *, uint32_t, uint32_t);
void screen_remove(struct app *, uint32_t);
void screen_menu(struct app *);
void screen_select(struct app *, int);
void screen_present(struct app *);
void screen_dispose(struct app *);
void screen_button(struct app *, bool);
void screen_key(struct app *, uint32_t);
void screen_render(struct app *, struct player_layout *, uint32_t *, int, int, int);
