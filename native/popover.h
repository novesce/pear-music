// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_POPOVER_H
#define PEAR_POPOVER_H
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

struct app;
struct popover;
struct wl_registry;
struct wl_compositor;
struct wl_shm;
struct wl_surface;

enum {
    POPOVER_START = 16250,
    POPOVER_END = 16279,
    POPOVER_W = 320,
    POPOVER_H = 440,
    POPOVER_MARGIN = 12
};

enum popover_anchor {
    POPOVER_TOP_RIGHT = 0,
    POPOVER_TOP_LEFT = 1,
    POPOVER_BOTTOM_RIGHT = 2,
    POPOVER_BOTTOM_LEFT = 3
};

enum popover_hit {
    POP_HIT_NONE = 0,
    POP_HIT_PIN,
    POP_HIT_OPEN_MAIN,
    POP_HIT_CLOSE,
    POP_HIT_LOVE,
    POP_HIT_ADD_LIB,
    POP_HIT_SEEK,
    POP_HIT_SHUFFLE,
    POP_HIT_PREV,
    POP_HIT_PLAY,
    POP_HIT_NEXT,
    POP_HIT_REPEAT,
    POP_HIT_VOLUME_BTN,
    POP_HIT_VOLUME_SLIDER
};

struct popover_rect {
    int x, y, w, h;
};

struct popover_layout {
    int w, h;
    struct popover_rect pin, open_main, close_btn;
    struct popover_rect title, artist, love, add_lib;
    struct popover_rect elapsed, seek_bar, remaining;
    struct popover_rect shuffle, prev, play, next, repeat;
    struct popover_rect volume_btn, volume_slider;
};

// Pure geometry / state helpers (unit-tested without a Wayland compositor).
void popover_compute_layout(struct popover_layout *l, int w, int h);
enum popover_hit popover_hit_test(const struct popover_layout *l, int x, int y);
uint32_t popover_anchor_bits(enum popover_anchor anchor);
void popover_anchor_margins(enum popover_anchor anchor, int pad, int *top, int *right, int *bottom,
                            int *left);
double popover_slider_fraction(const struct popover_rect *bar, int x);
const char *popover_anchor_name(enum popover_anchor anchor);
enum popover_anchor popover_anchor_from_name(const char *name);

// Lifecycle & Wayland integration.
struct popover *popover_open(struct app *a);
void popover_set_wayland(struct popover *p, struct wl_compositor *compositor, struct wl_shm *shm);
void popover_global(struct popover *p, struct wl_registry *r, uint32_t name, const char *type,
                    uint32_t version);
void popover_global_remove(struct popover *p, uint32_t name);
bool popover_available(const struct popover *p);
bool popover_visible(const struct popover *p);
bool popover_pinned(const struct popover *p);
void popover_set_pinned(struct popover *p, bool pinned);
struct wl_surface *popover_surface(const struct popover *p);

// Show / hide / toggle (gracefully falls back to CMD_MINI if compositor lacks layer-shell).
void popover_show(struct popover *p);
void popover_hide(struct popover *p);
void popover_toggle(struct popover *p);
void popover_update(struct popover *p);
void popover_event(struct popover *p, uint64_t tag, int res);
void popover_close(struct popover *p);

// Input routing from main.c when pointer or keyboard targets popover_surface().
void popover_pointer_enter(struct popover *p, int x, int y);
void popover_pointer_motion(struct popover *p, int x, int y);
void popover_pointer_leave(struct popover *p);
void popover_pointer_button(struct popover *p, uint32_t button, bool pressed);
void popover_pointer_scroll(struct popover *p, double dy);
void popover_keyboard_leave(struct popover *p);
void popover_key(struct popover *p, xkb_keysym_t sym);
#endif
