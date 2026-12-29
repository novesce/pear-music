// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <wayland-client.h>

enum { PS_CLOSE, PS_PREV, PS_PLAY, PS_NEXT, PS_SEEK, PS_SHUFFLE, PS_REPEAT, PS_VOLUME, PS_TARGETS };

struct player_layout {
    int ax, ay, art, x, w, bar, cy, unit, zoom;
    struct hit buttons[PS_TARGETS];
};

static inline struct hit player_key(int x, int y, int side, enum action action) {
    return (struct hit){x - side / 2, y - side / 2, side, side, action, 0};
}

// Share the exact visual and input geometry on the main and detached surfaces.
// Cap the gap and transport span so the two halves stay together on ultrawides.
static inline struct player_layout player_layout(int w, int h) {
    bool wide = w * 4 >= h * 5;
    int u = w / (wide ? 23 : 14);
    if (u > h / 15) u = h / 15;
    if (u < 17) u = 17;
    if (u > 84) u = 84;
    int edge = wide ? w * 39 / 100 : w * 7 / 10;
    int room = wide ? h * 7 / 10 : h - 8 * u - 52;
    int art = edge < room ? edge : room;
    if (art < 0) art = 0;
    int gap = wide ? u * 3 / 2 : 0;
    int width = wide ? w * 41 / 100 : w * 4 / 5;
    if (width > 12 * u && width > 280) width = 12 * u > 280 ? 12 * u : 280;
    int ax = wide ? (w - art - gap - width) / 2 : (w - art) / 2;
    int ay = wide ? (h - art) / 2 : (h - art - 8 * u + 40) / 2;
    int x = wide ? ax + art + gap : (w - width) / 2;
    int bar = wide ? h / 2 : ay + art + 4 * u;
    int cy = bar + u * 15 / 8;
    int cx = x + width / 2;
    int step = width / 5 < u * 7 / 4 ? width / 5 : u * 7 / 4;
    if (step < 44 && width >= 220) step = 44;
    int side = u * 6 / 5;
    if (side < 44) side = 44;
    if (side > step) side = step;
    if (side > u * 7 / 4) side = u * 7 / 4;
    int vol = width * 2 / 5;
    int slider = u < 24 ? 20 : u < 36 ? 26 : 32;
    return (struct player_layout){
        .ax = ax, .ay = ay, .art = art, .x = x, .w = width, .bar = bar, .cy = cy, .unit = u,
        .zoom = 100,
        .buttons = {
            [PS_CLOSE] = player_key(w - 32, 32, 44, DISMISS),
            [PS_PREV] = player_key(cx - step, cy, side, PREV),
            [PS_PLAY] = player_key(cx, cy, side, PLAY),
            [PS_NEXT] = player_key(cx + step, cy, side, NEXT),
            [PS_SEEK] = {x, bar - slider / 2, width, slider, SEEK, 0},
            [PS_SHUFFLE] = player_key(cx - 2 * step, cy, side, SHUFFLE),
            [PS_REPEAT] = player_key(cx + 2 * step, cy, side, REPEAT),
            [PS_VOLUME] = {cx - vol / 2, bar + 7 * u / 2 - slider / 2, vol, slider, VOLUME, 0}
        }};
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
    bool fullscreen, lyrics, shuffle, light;
    enum repeat_mode repeat;
    int volume, glass, intensity;
    uint32_t accent, ink;
    int zoom, diffusion;
    bool auto_scale;
    bool contrast;
    enum action hot, drawn_hot, drawn_press;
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
void screen_motion(struct app *, int, int);
void screen_key(struct app *, uint32_t);
void screen_render(struct app *, struct player_layout *, uint32_t *, int, int, int);
