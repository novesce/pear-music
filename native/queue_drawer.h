// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "scroll.h"

enum { DRAWER_ROW = 46, DRAWER_HEADING = 30 };

struct queue_drawer {
    struct hit bounds;
    struct scroll_motion scroll;
    int model, top;
    unsigned revision;
    int start, count, height;
    double seconds;
};

// The whole visible panel owns the wheel, even when its rows all fit.
struct queue_drawer *queue_drawer_at(const struct app *, int x, int y);

static inline bool queue_drawer_contains(const struct queue_drawer *d, const struct app *a, int x, int y) {
    struct hit b = d->bounds;
    return !a->mini && a->controls->sheet == HIDDEN &&
           (unsigned)(x - b.x) < (unsigned)b.w && (unsigned)(y - b.y) < (unsigned)b.h;
}

static inline bool queue_drawer_heading(const struct app *a, int start, int i) {
    return i == start || a->queued[i] != a->queued[i - 1];
}

// The queue's third scratch vector holds cumulative row bottoms, including
// section headings. Build it in the same pass as the remaining duration.
static inline void queue_drawer_index(struct queue_drawer *d, const struct app *a, int start) {
    const struct list *q = &a->tabs[QUEUE];
    if (d->revision == q->revision && d->start == start && d->count == q->n) return;
    d->revision = q->revision;
    d->start = start;
    d->count = q->n;
    d->height = 0;
    d->seconds = 0;
    for (int i = start; i < q->n; ++i) {
        if (queue_drawer_heading(a, start, i)) d->height += DRAWER_HEADING;
        d->height += DRAWER_ROW;
        q->work[2 * q->capacity + i] = d->height;
        if (d->seconds >= 0) {
            int duration = q->songs[i].duration;
            d->seconds = duration > 0 ? d->seconds + duration : -1;
        }
    }
}

// Skip only completely hidden rows. A visible heading belongs to the row
// below it, and all indices stay absolute in the playback queue.
static inline int queue_drawer_first(const struct queue_drawer *d, const struct list *q, int offset, int *y) {
    int lo = d->start, hi = d->count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (q->work[2 * q->capacity + mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    *y = d->top - offset + (lo == d->start ? 0 : q->work[2 * q->capacity + lo - 1]);
    return lo;
}

static inline int queue_drawer_offset(struct queue_drawer *d, const struct app *a, int top, int bottom) {
    struct scroll_motion *s = &d->scroll;
    d->top = top;
    int limit = d->height > bottom - top ? d->height - (bottom - top) : 0;
    // Like a menu, stop at the ends. Keep the model in pixels since section
    // headings make the distance between successive rows variable.
    if (!s->stride || s->limit != limit || !a->motion || a->controls->view.reduce_motion ||
        a->controls->sheet != HIDDEN) {
        if (d->model > limit) d->model = limit;
        *s = (struct scroll_motion){.header = 1, .stride = 1, .limit = limit,
                                    .model = d->model, .target = d->model, .position = d->model};
    }
    scroll_view(a, s);
    s->elastic = false;
    if (a->motion) {
        enum scroll_phase before = s->phase;
        scroll_advance(s, a->motion->now);
        if (before != SCROLL_GLIDE) scroll_follow(s, &d->model);
        if (scroll_moving(s)) a->motion->next = true;
    }
    return (int)lround(s->position);
}

static inline void queue_drawer_scroll(struct queue_drawer *d, struct app *a, int by, bool wheel, double now) {
    if (!d->scroll.limit) return;
    if (wheel)
        scroll_move(&d->scroll, a->motion, &d->model, by, a->controls->view.reduce_motion, now);
    else
        scroll_track(&d->scroll, a->motion, &d->model, by, a->controls->view.reduce_motion, now);
}

static inline void queue_drawer_lift(struct queue_drawer *d, struct app *a, double velocity, double now) {
    scroll_release(&d->scroll, a->motion, &d->model, velocity, SCROLL_DECAY_MENU,
                   a->controls->view.reduce_motion, now);
}

// reg() clips the hit to the viewport. Split at the original row midpoint
// so a sliver at either edge still targets the gap on the visible side.
static inline int queue_drawer_gap(const struct queue_drawer *d, struct hit h, int y) {
    int row = h.y == d->top ? h.y + h.h - DRAWER_ROW : h.y;
    return h.data + (y >= row + DRAWER_ROW / 2);
}
