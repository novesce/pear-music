// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controls.h"
#include "motion.h"
#include <time.h>

// Keep the model in song indices, but paint and hit-test the same pixel offset.
// A Discover header has a different height from a song. Zero means no header.
struct scroll_motion {
    enum page page;
    int limit, header, stride, model, target;
    double position, velocity;
    double at; // monotonic milliseconds, fractional
    int sheet, count, cursor; // menus only: which sheet, its rows and highlight
};

static inline int *scroll_model(struct app *a) {
    return a->page == PREFS_PAGE ? &a->controls->view.scroll : &a->tabs[a->page].first;
}

static inline int scroll_origin(int model, int header, int stride, int limit) {
    int px = model <= 0 ? 0 : header + (model - 1) * stride;
    return px > limit ? limit : px;
}

// Exact critically damped step. Advancing by elapsed time keeps the same
// response at different refresh rates and across a missed presentation.
static inline void scroll_advance(struct scroll_motion *s, double now) {
    if (now <= s->at) return;
    double dt = (now - s->at) * .001;
    s->at = now;
    double error = s->position - s->target;
    if (!error) return;
    const double omega = 48;
    double decay = exp(-omega * dt), c = s->velocity + omega * error;
    double left = (error + c * dt) * decay;
    if (fabs(left) < .45 || left * error <= 0 || dt > .25) {
        s->position = s->target;
        s->velocity = 0;
    } else {
        s->position = s->target + left;
        s->velocity = (s->velocity - omega * c * dt) * decay;
    }
}

// The renderer supplies the actual viewport after measuring it. Keyboard
// navigation, dragging the scrollbar and content replacement can all change
// the model outside the pointer path and take precedence over an old glide.
static inline int scroll_offset(struct app *a, int limit, int header, int stride) {
    struct scroll_motion *s = a->scroller;
    if (!header) header = stride;
    int model = *scroll_model(a);
    int px = scroll_origin(model, header, stride, limit);
    if (!s || !a->motion) return px;
    if (s->page == a->page && s->model == model && s->header == header && s->stride == stride &&
        s->limit != limit) {
        // Rows streaming in or a section opening only moves the end. Keep the
        // pixel target and any glide instead of snapping to a row boundary.
        s->limit = limit;
        if (s->target > limit) s->target = limit;
        if (s->position > limit) s->position = limit;
        int fits = s->target < header ? 0 : 1 + (s->target - header) / stride;
        if (fits != model) s->model = *scroll_model(a) = model = fits;
    }
    if (s->page != a->page || s->model != model || s->header != header ||
        s->stride != stride || s->limit != limit) {
        *s = (struct scroll_motion){.page = a->page, .model = model, .stride = stride,
                                    .header = header, .limit = limit, .target = px, .position = px};
    }
    if (a->controls->view.reduce_motion || a->controls->sheet != HIDDEN) {
        s->position = s->target;
        s->velocity = 0;
    } else if (s->position != s->target) {
        scroll_advance(s, a->motion->now);
        if (s->position != s->target) a->motion->next = true;
    }
    return (int)lround(s->position);
}

// Move a scroller's target by pixels and keep its row model in step. The
// glide continues from where it is drawn now; reversing it stops dead.
static inline void scroll_move(struct scroll_motion *s, struct motion *m, int *model, int by,
                               bool immediate, double now) {
    int target = s->target + by;
    target = target < 0 ? 0 : target > s->limit ? s->limit : target;
    if (target == s->target) return;
    if (s->position != s->target) scroll_advance(s, now);
    if (immediate || (target - s->position) * s->velocity < 0) s->velocity = 0;
    if (immediate) s->position = target;
    s->at = now;
    s->target = target;
    s->model = *model = target < s->header ? 0 : 1 + (target - s->header) / s->stride;
    // No extra timer, audio notification or browser poll. The next Wayland
    // callback presents all input accepted while the GPU was busy.
    if (m) m->next = true;
}

static inline void scroll_pixels(struct app *a, int by, bool wheel, double now) {
    struct scroll_motion *s = a->scroller;
    if (!s || s->page != a->page || !s->stride || a->mini) return;
    int *model = scroll_model(a);
    if (s->model != *model) return; // Wait for a pending layout after navigation.
    scroll_move(s, a->motion, model, by, !wheel || a->controls->view.reduce_motion, now);
}

// Monotonic milliseconds, the clock input and frame times share. Keep the
// fraction: at 120 Hz whole milliseconds misplace a glide by up to 8%.
static inline double scroll_clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

// Arrow keys, Page Up/Down and Home/End glide to a new row model the way a
// wheel notch does. False means the caller should set the model directly:
// no laid-out scroller for this page yet, reduced motion, or nothing moves.
static inline bool scroll_glide_to(struct app *a, int model, double now) {
    struct scroll_motion *s = a->scroller;
    int *current = scroll_model(a);
    if (!s || !a->motion || a->mini || s->page != a->page || s->model != *current || !s->stride ||
        a->controls->view.reduce_motion || a->controls->sheet != HIDDEN)
        return false;
    int px = scroll_origin(model, s->header, s->stride, s->limit);
    if (px == s->target) return false;
    scroll_move(s, a->motion, current, px - s->target, false, now);
    return true;
}

// Menus (Commands, Music tools, shortcuts, outputs and the other sheets)
// scroll their rows in pixels like pages do. Scrolling moves the view, not
// the keyboard highlight. Arrow keys still move the highlight, and the view
// glides to keep it visible. A sheet opened afresh starts at its top.
static inline int sheet_offset(struct app *a, int count, int shown, int row) {
    struct scroll_motion *s = a->sheet_scroller;
    struct controls *c = a->controls;
    int limit = count > shown ? (count - shown) * row : 0;
    int top = c->top < 0 ? 0 : c->top;
    int px = top * row > limit ? limit : top * row;
    if (!s || !a->motion) return px;
    if (s->sheet != (int)c->sheet || s->count != count || s->stride != row || s->limit != limit) {
        *s = (struct scroll_motion){.page = a->page, .sheet = (int)c->sheet, .count = count,
                                    .cursor = c->cursor, .stride = row, .header = row,
                                    .limit = limit, .model = top, .target = px, .position = px};
    } else if (s->model != top || s->cursor != c->cursor) {
        // The highlight moved. Glide to the row the keys asked for, and to
        // the whole highlighted row if a pixel scroll left it partly hidden.
        int target = s->model != top ? px : s->target;
        int above = c->cursor * row, below = above + row - shown * row;
        if (s->cursor != c->cursor && target > above) target = above;
        if (s->cursor != c->cursor && target < below) target = below;
        target = target < 0 ? 0 : target > limit ? limit : target;
        if (s->position == s->target) {
            s->velocity = 0;
            s->at = a->motion->now; // a glide from rest starts now, not at the last input
        }
        s->cursor = c->cursor;
        s->target = target;
        s->model = c->top = target / row;
    }
    if (a->controls->view.reduce_motion) {
        s->position = s->target;
        s->velocity = 0;
    } else if (s->position != s->target) {
        scroll_advance(s, a->motion->now);
        if (s->position != s->target) a->motion->next = true;
    }
    return (int)lround(s->position);
}

// Forget the menu position once no sheet is showing.
static inline void sheet_closed(struct app *a) {
    if (a->sheet_scroller) a->sheet_scroller->sheet = HIDDEN;
}

static inline void sheet_scroll(struct app *a, int by, bool wheel, double now) {
    struct scroll_motion *s = a->sheet_scroller;
    struct controls *c = a->controls;
    if (!s || c->sheet == HIDDEN || s->sheet != (int)c->sheet || !s->stride) return;
    if (s->model != c->top) return; // The highlight moved; wait for the next layout.
    scroll_move(s, a->motion, &c->top, by, !wheel || c->view.reduce_motion, now);
}
