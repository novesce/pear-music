// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <math.h>

// View-owned. Offscreen rendering has no motion context. All samples in one
// frame use the same monotonic timestamp, regardless of the display's refresh.
struct glide {
    uint64_t start;
    float from, target;
    bool set;
};
struct motion {
    uint64_t now, hover_at, released, entered, modal;
    struct hit hot, old, down;
    float hover, previous, leaving, pressure, reveal, shade;
    struct glide nav, side, list, switches[32];
    int switch_ids[32], used;
    int page, sheet, shift, lift;
    bool ready, reduced, held, next, opening;
};

static inline float motion_curve(struct motion *m, uint64_t start, unsigned duration, bool spring) {
    // A just-dispatched input can be newer than this compositor tick.
    uint64_t elapsed = m->now > start ? m->now - start : 0;
    if (!start || elapsed >= duration)
        return 1;
    m->next = true;
    float t = 1 - (float)elapsed / duration;
    // Cubic ease-out. Switches and pills settle with a small overshoot.
    return 1 - t * t * (spring ? 1.85f * t - .85f : t);
}

static inline float motion_tween(struct motion *m, struct glide *g, float target, unsigned duration,
                                 bool spring) {
    if (!m || m->reduced)
        return target;
    if (!g->set)
        *g = (struct glide){.target = target, .from = target, .set = true};
    float v = g->from + (g->target - g->from) * motion_curve(m, g->start, duration, spring);
    if (g->target != target) {
        *g = (struct glide){m->now, v, target, true};
        m->next = true;
    }
    return v;
}

static inline float motion_glide(struct motion *m, struct glide *g, float target) {
    return motion_tween(m, g, target, 235, true);
}

// Keep neighboring choices and timed lyrics moving continuously. A long
// seek should show the new cue immediately, without racing past old lines.
static inline int motion_list(struct motion *m, int target, int row) {
    if (!m) return target;
    if (fabsf(m->list.target - target) > 3 * row) m->list.set = false;
    return (int)lroundf(motion_tween(m, &m->list, target, 155, false));
}

static inline float motion_switch(struct motion *m, int id, bool on) {
    if (!m || m->reduced)
        return on;
    for (int i = 0; i < m->used; ++i)
        if (m->switch_ids[i] == id)
            return motion_glide(m, &m->switches[i], on);
    if (m->used == (int)LEN(m->switches))
        return on;
    m->switch_ids[m->used] = id;
    m->switches[m->used].set = false;
    return motion_glide(m, &m->switches[m->used++], on);
}

static inline bool motion_target(struct hit h) {
    return h.w > 0 && h.h > 0 && h.action != NO_ACTION && h.action != TITLEBAR &&
           h.action != PANEL_BLOCK && h.action != SEEK && h.action != VOLUME &&
           h.action != GAIN_SLIDER && h.action != PREF_SLIDER && h.h <= 66;
}

static inline bool motion_same(struct hit h, enum action action, int data, int x, int y) {
    return h.action == action && h.data == data && (unsigned)(x - h.x) < (unsigned)h.w &&
           (unsigned)(y - h.y) < (unsigned)h.h;
}

static inline void motion_point(struct motion *m, struct hit h, uint64_t now) {
    if (!m || m->reduced)
        return;
    if (!motion_target(h))
        h = (struct hit){0};
    if (h.action == m->hot.action && h.data == m->hot.data &&
        (!h.action || motion_same(m->hot, h.action, h.data, h.x + h.w / 2, h.y + h.h / 2))) {
        m->hot = h;
        return;
    }
    m->old = m->hot;
    m->leaving = m->hover;
    m->hot = h;
    m->hover = 0;
    m->hover_at = now;
    m->next = true;
}

static inline void motion_button(struct motion *m, struct hit h, bool down, uint64_t now) {
    if (!m || m->reduced || (down ? !motion_target(h) : !m->held))
        return;
    if (down)
        m->down = h;
    m->held = down;
    m->released = down ? 0 : now;
    m->next = true;
}

static inline void motion_begin(struct motion *m, uint64_t now, int page, int sheet, bool reduced,
                                bool reset) {
    if (!m)
        return;
    if (!m->ready || reset || reduced || m->reduced)
        *m = (struct motion){.ready = true, .page = page, .sheet = sheet, .reduced = reduced};
    m->now = now;
    m->next = false;
    if (m->page != page) {
        m->page = page;
        m->entered = now;
        m->used = 0;
    }
    if (m->sheet != sheet) {
        m->list.set = false;
        m->opening = !m->sheet;
        m->sheet = sheet;
        m->modal = now;
    }
    m->reveal = motion_curve(m, m->entered, 195, false);
    m->shift = (int)lroundf(11 * (1 - m->reveal));
    float panel = motion_curve(m, m->modal, sheet ? 220 : 130, !!sheet);
    m->lift = sheet ? (int)lroundf((m->opening ? 16 : 8) * (1 - panel)) : 0;
    m->shade = sheet ? (m->opening ? fminf(1, .4f + .6f * panel) : 1) : 1 - panel;
    m->hover = m->hot.action ? motion_curve(m, m->hover_at, 120, false) : 0;
    m->previous = m->leaving * (1 - motion_curve(m, m->hover_at, 140, false));
    m->pressure = m->held ? 1 : 1 - motion_curve(m, m->released, 180, true);
}
