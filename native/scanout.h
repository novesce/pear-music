// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// Predict when the frame being drawn now turns to light, from wp_presentation
// feedback: the last scanout time and the refresh period, in CLOCK_MONOTONIC
// nanoseconds. Animations sample that instant, so successive frames advance
// by exactly one refresh period. Frame callbacks carry whole milliseconds,
// which at 120 Hz alternate 8 and 9 ms steps against 8.333 ms of scanout.
#include <stdbool.h>
#include <stdint.h>

struct scanout {
    uint64_t last_ns;   // most recent reported scanout
    uint32_t refresh_ns; // 0 while unknown or variable
    double sampled;     // last prediction handed out, in milliseconds
};
// Beyond this, a fixed refresh grid is too old to trust: draw for now.
enum { SCANOUT_STALE_NS = 2000000000 };

static inline void scanout_presented(struct scanout *c, uint64_t ns, uint32_t refresh_ns) {
    if (ns > c->last_ns) c->last_ns = ns;
    // 1000 Hz to 10 Hz. Zero means variable refresh: no grid to project.
    c->refresh_ns = refresh_ns >= 1000000 && refresh_ns <= 100000000 ? refresh_ns : 0;
}

static inline bool scanout_known(const struct scanout *c, uint64_t now_ns) {
    return c->refresh_ns && c->last_ns && now_ns >= c->last_ns && now_ns - c->last_ns < SCANOUT_STALE_NS;
}

// A cap at or above the panel rate is already enforced by frame callbacks.
// Allow 0.1% for fractional refresh rates and rounding. A timer here can
// turn a callback arriving a few microseconds early into a missed vblank.
static inline bool scanout_needs_timer(const struct scanout *c, uint64_t now_ns, unsigned cap) {
    return cap && (!scanout_known(c, now_ns) || (uint64_t)c->refresh_ns * cap < 999000000ull);
}

// The first refresh after now_ns, in milliseconds, never earlier than a
// previous answer. Callers fall back to their own clock when this is false.
static inline bool scanout_sample(struct scanout *c, uint64_t now_ns, double *ms) {
    if (!scanout_known(c, now_ns)) return false;
    uint64_t periods = (now_ns - c->last_ns) / c->refresh_ns + 1;
    double next = (double)(c->last_ns + periods * c->refresh_ns) * 1e-6;
    if (next < c->sampled) next = c->sampled;
    c->sampled = next;
    *ms = next;
    return true;
}
