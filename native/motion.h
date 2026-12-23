// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <math.h>

// View-owned. Offscreen rendering has no motion context. All samples in one
// frame use the same monotonic timestamp, regardless of the display's refresh.
// A glide remembers its velocity, so a new target continues the motion.
struct glide {
    double start; // milliseconds; fractional so frames sample exact scanout times
    float from, target, velocity; // velocity in units per second at start
    bool set;
};

// Settling times in milliseconds. A spring from rest is within 0.1% of its
// target by then and snaps the rest of the way.
enum {
    MOTION_HOVER_IN = 150,
    MOTION_HOVER_OUT = 180,
    MOTION_PRESS = 220,
    MOTION_PAGE = 260,
    MOTION_SHEET = 264, // critical, 0.18 s response, the same both ways
    MOTION_DISSOLVE = 120, // reduced motion: the scrim fades, nothing moves
    MOTION_GLIDE = 320,
    MOTION_LIST = 200,
};
struct motion {
    double now, hover_at, released, entered, modal; // monotonic milliseconds
    struct hit hot, old, down;
    float hover, previous, leaving, pressure, reveal, shade;
    struct glide nav, side, list, panel, switches[32];
    struct glide browser_row, browser_tab, pref_marker;
    int switch_ids[32], used;
    int page, sheet, shift, lift;
    float fade; // scrim when the sheet last changed, for the reduced-motion dissolve
    bool ready, reduced, held, next, opening;
};

// Damped springs, as in SwiftUI's spring(duration:bounce:). Motion starts with
// zero velocity instead of a jump and lands softly. Critical damping never
// overshoots. Bounce (ζ = 0.76) overshoots by about 2.5%, for the sliding
// tab and sidebar highlights only: never on a value clamped afterwards, where
// the overshoot would turn into a hard stop. Each is exact for any frame
// interval, so refresh rate and a missed frame do not change the path.
struct spring {
    float omega, zeta, damped;
};

static inline struct spring spring_for(unsigned duration, bool bounce) {
    // Settle at `duration`: critical (1 + ωt)e^(-ωt) = 0.001 at ωt ≈ 9.23.
    // Bounce envelope e^(-ζωt) / √(1 - ζ²) = 0.001 at ωt ≈ 9.66.
    const float zeta = bounce ? .76f : 1, k = bounce ? 9.66f : 9.23f;
    float omega = k * 1000 / (float)(duration ? duration : 1);
    return (struct spring){omega, zeta, bounce ? omega * sqrtf(1 - zeta * zeta) : 0};
}

// Offset from the target and its velocity t seconds after starting at
// offset e0 with velocity v0.
static inline void spring_at(struct spring s, float e0, float v0, float t, float *e, float *v) {
    float decay = expf(-s.zeta * s.omega * t);
    if (s.zeta >= 1) {
        float c = v0 + s.omega * e0;
        *e = (e0 + c * t) * decay;
        *v = (v0 - s.omega * c * t) * decay;
        return;
    }
    float cw = cosf(s.damped * t), sw = sinf(s.damped * t);
    *e = decay * (e0 * cw + (v0 + s.zeta * s.omega * e0) / s.damped * sw);
    *v = decay * (v0 * cw - (s.zeta * s.omega * v0 + s.omega * s.omega * e0) / s.damped * sw);
}

// Progress from 0 to 1 of a spring that started at rest at `start`.
static inline float motion_curve(struct motion *m, double start, unsigned duration, bool spring) {
    // A just-dispatched input can be newer than this compositor tick.
    double elapsed = m->now > start ? m->now - start : 0;
    if (!start || elapsed >= duration)
        return 1;
    m->next = true;
    float e, v;
    spring_at(spring_for(duration, spring), -1, 0, (float)elapsed * .001f, &e, &v);
    return 1 + e;
}

// Retargeting keeps the current position and velocity, like an interrupted
// UIKit or SwiftUI animation. Nothing jumps, stalls or restarts from rest.
static inline float motion_tween(struct motion *m, struct glide *g, float target, unsigned duration,
                                 bool spring) {
    if (!m || m->reduced)
        return target;
    if (!g->set)
        *g = (struct glide){.target = target, .from = target, .set = true};
    float value = g->target, velocity = 0;
    if (g->start) {
        double elapsed = m->now > g->start ? m->now - g->start : 0;
        struct spring s = spring_for(duration, spring);
        float e0 = g->from - g->target, e, v;
        spring_at(s, e0, g->velocity, (float)elapsed * .001f, &e, &v);
        // From rest it has settled by `duration`. Carried velocity can take
        // longer, up to twice that, before snapping within 0.1% of the move.
        float settle = .001f * (fabsf(e0) + fabsf(g->velocity) / s.omega);
        if (elapsed < duration ||
            (elapsed < 2.0 * duration && (fabsf(e) > settle || fabsf(v) / s.omega > settle))) {
            value = g->target + e;
            velocity = v;
            m->next = true;
        } else {
            g->start = 0;
        }
    }
    if (g->target != target) {
        *g = (struct glide){m->now, value, target, velocity, true};
        m->next = true;
    }
    return value;
}

static inline float motion_glide(struct motion *m, struct glide *g, float target) {
    return motion_tween(m, g, target, MOTION_GLIDE, true);
}

// Keep neighboring choices and timed lyrics moving continuously. A long
// seek should show the new cue immediately, without racing past old lines.
static inline int motion_list(struct motion *m, int target, int row) {
    if (!m) return target;
    if (fabsf(m->list.target - target) > 3 * row) m->list.set = false;
    return (int)lroundf(motion_tween(m, &m->list, target, MOTION_LIST, false));
}

static inline float motion_switch(struct motion *m, int id, bool on) {
    if (!m || m->reduced)
        return on;
    // A click carries no momentum, so the knob lands without a bounce.
    for (int i = 0; i < m->used; ++i)
        if (m->switch_ids[i] == id)
            return motion_tween(m, &m->switches[i], on, MOTION_GLIDE, false);
    if (m->used == (int)LEN(m->switches))
        return on;
    m->switch_ids[m->used] = id;
    m->switches[m->used].set = false;
    return motion_tween(m, &m->switches[m->used++], on, MOTION_GLIDE, false);
}

static inline bool motion_target(struct hit h) {
    // The time bar has hover motion but no pressed highlight (see timeline).
    return h.w > 0 && h.h > 0 && h.action != NO_ACTION && h.action != TITLEBAR &&
           h.action != PANEL_BLOCK && (h.action == SEEK || !action_drags(h.action)) && h.h <= 66;
}

static inline bool motion_same(struct hit h, enum action action, int data, int x, int y) {
    return h.action == action && h.data == data && (unsigned)(x - h.x) < (unsigned)h.w &&
           (unsigned)(y - h.y) < (unsigned)h.h;
}

static inline void motion_point(struct motion *m, struct hit h, double now) {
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

static inline void motion_button(struct motion *m, struct hit h, bool down, double now) {
    if (!m || m->reduced || (down ? !motion_target(h) : !m->held))
        return;
    if (down)
        m->down = h;
    m->held = down;
    m->released = down ? 0 : now;
    m->next = true;
}

static inline void motion_begin(struct motion *m, double now, int page, int sheet, bool reduced,
                                bool reset) {
    if (!m)
        return;
    if (!m->ready || reset || reduced != m->reduced) {
        *m = (struct motion){.ready = true, .page = page, .sheet = sheet, .reduced = reduced};
        m->shade = sheet ? 1 : 0;
    } else if (reduced) {
        // Reduced motion keeps no hover, press or glide, only the dissolve.
        *m = (struct motion){.ready = true, .page = page, .sheet = m->sheet, .reduced = true,
                             .modal = m->modal, .fade = m->fade, .shade = m->shade};
    }
    m->now = now;
    m->next = false;
    if (m->page != page) {
        m->page = page;
        m->entered = now;
        m->pref_marker.set = false;
        m->used = 0;
    }
    if (m->sheet != sheet) {
        m->list.set = false;
        m->opening = !m->sheet;
        m->sheet = sheet;
        m->modal = now;
        m->fade = m->shade;
    }
    if (reduced) {
        float to = sheet ? 1 : 0, t = 1;
        if (m->modal && now - m->modal < MOTION_DISSOLVE) {
            t = (float)((now - m->modal) / MOTION_DISSOLVE);
            m->next = true;
        }
        m->shade = m->fade + (to - m->fade) * t;
        m->reveal = 1;
        return;
    }
    m->reveal = motion_curve(m, m->entered, MOTION_PAGE, false);
    m->shift = (int)lroundf(11 * (1 - m->reveal));
    // The scrim and the lift follow one spring that reverses from where it
    // is drawn: closing a half-open menu fades from there, not from full.
    float scrim = motion_tween(m, &m->panel, sheet ? 1 : 0, MOTION_SHEET, false);
    // One menu replacing another keeps the scrim; only the new rows rise.
    float rise = sheet && !m->opening ? motion_curve(m, m->modal, MOTION_SHEET, false) : scrim;
    m->lift = sheet ? (int)lroundf((m->opening ? 16 : 8) * fmaxf(0, 1 - rise)) : 0;
    m->shade = scrim;
    m->hover = m->hot.action ? motion_curve(m, m->hover_at, MOTION_HOVER_IN, false) : 0;
    m->previous = m->leaving * (1 - motion_curve(m, m->hover_at, MOTION_HOVER_OUT, false));
    m->pressure = m->held ? 1 : fmaxf(0, 1 - motion_curve(m, m->released, MOTION_PRESS, false));
}
