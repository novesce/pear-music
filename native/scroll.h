// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controls.h"
#include "motion.h"

// Keep the model in song indices, but paint and hit-test the same pixel offset.
// A Discover header has a different height from a song. Zero means no header.
struct scroll_motion {
    enum page page;
    int limit, header, stride, model, target;
    double position, velocity;
    uint64_t at;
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
static inline void scroll_advance(struct scroll_motion *s, uint64_t now) {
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

static inline void scroll_pixels(struct app *a, int by, bool wheel, uint64_t now) {
    struct scroll_motion *s = a->scroller;
    if (!s || s->page != a->page || !s->stride || a->mini) return;
    int *model = scroll_model(a);
    if (s->model != *model) return; // Wait for a pending layout after navigation.
    bool immediate = !wheel || a->controls->view.reduce_motion;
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
    a->motion->next = true;
}
