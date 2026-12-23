// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "motion.h"

// Remember only visible sleeves, never decoded pixels. One matching piece of
// artwork can travel between the gallery and a feature on the next page.
struct sleeve_rect {
    uint64_t key;
    int x, y, size;
    bool feature;
};
struct sleeve_map {
    struct sleeve_rect rects[48];
    unsigned count;
};
struct sleeve_motion {
    struct sleeve_map shown, source;
    struct glide x, y, size;
    uint64_t page, moving;
    double opened;
    bool enabled, placed;
};

static inline void sleeve_begin(struct sleeve_motion *s, struct motion *m, uint64_t page, bool visible) {
    s->enabled = visible && m && !m->reduced;
    if (!s->enabled) {
        s->shown.count = s->source.count = 0;
        s->moving = 0;
        return;
    }
    if (s->page != page) {
        if (!s->placed) s->moving = 0;
        s->source = s->shown;
        s->opened = m->now;
        s->page = page;
    } else if (m->now - s->opened > 900) {
        if (s->source.count) s->moving = 0;
        s->source.count = 0;
    }
    s->shown.count = 0;
    s->placed = false;
}

static inline void sleeve_axis(struct motion *m, struct glide *axis, int start, int target, bool reset) {
    if (reset) *axis = (struct glide){.set = true, .target = start, .from = start};
    motion_tween(m, axis, target, MOTION_GLIDE, false);
}

// Retarget a reversal from the presented position and velocity. After the
// initial retarget, apply scroll deltas directly to both ends of the spring.
static inline int sleeve_place_axis(struct motion *m, struct glide *g, int target) {
    g->from += target - g->target;
    g->target = target;
    return (int)lroundf(motion_tween(m, g, target, MOTION_GLIDE, false));
}

static inline bool sleeve_place(struct sleeve_motion *s, struct motion *m, struct sleeve_rect *r) {
    if (!s->enabled || !r->key || s->shown.count == LEN(s->shown.rects)) return false;
    struct sleeve_rect *pos = &s->shown.rects[s->shown.count++];
    *pos = *r;
    if (s->placed) return false;
    for (unsigned i = 0; i < s->source.count; i++) {
        struct sleeve_rect old = s->source.rects[i];
        if (r->key != old.key || (!old.feature && !r->feature)) continue;
        bool reset = s->moving != r->key;
        sleeve_axis(m, &s->x, old.x, r->x, reset);
        sleeve_axis(m, &s->y, old.y, r->y, reset);
        sleeve_axis(m, &s->size, old.size, r->size, reset);
        s->moving = r->key;
        s->source.count = 0;
        break;
    }
    if (s->moving != r->key || s->source.count) return false;
    s->placed = true;
    pos->x = sleeve_place_axis(m, &s->x, r->x);
    pos->y = sleeve_place_axis(m, &s->y, r->y);
    pos->size = sleeve_place_axis(m, &s->size, r->size);
    if (!s->x.start && !s->y.start && !s->size.start) {
        s->moving = 0;
        return false;
    }
    *r = *pos;
    return true;
}
