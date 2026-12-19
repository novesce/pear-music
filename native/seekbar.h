// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

// The time bar behaves like a scrubber. Dragging previews a time without
// seeking, so audio does not stutter. Release seeks once. Until playback
// reports a time near the request, the bar keeps showing it instead of
// jumping back to the old position for a poll or two.
struct seekbar {
    double scrub, target;
    uint64_t until;
    bool dragging;
};
enum { SEEKBAR_HOLD_MS = 2500 };

static inline uint64_t seekbar_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

// CLOCK_MONOTONIC in nanoseconds, the base for position reports.
static inline uint64_t monotonic_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
// A page's clock reading (CLOCK_REALTIME milliseconds, as Date.now()) turned
// into CLOCK_MONOTONIC nanoseconds by the kernel's current offset between
// the two. Readings from the future or over two seconds old count as now.
static inline uint64_t monotonic_from_realtime_ms(double realtime_ms) {
    struct timespec wall;
    clock_gettime(CLOCK_REALTIME, &wall);
    uint64_t now = monotonic_now_ns();
    double age = (double)wall.tv_sec * 1e3 + (double)wall.tv_nsec * 1e-6 - realtime_ms;
    if (!(realtime_ms > 0) || !(age >= 0) || age > 2000) return now;
    return now - (uint64_t)(age * 1e6);
}

static inline double seekbar_fraction(int x, int left, int width) {
    if (width <= 0) return 0;
    double f = (double)(x - left) / width;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

static inline void seekbar_release(struct seekbar *s, double duration, uint64_t now) {
    s->dragging = false;
    s->target = s->scrub * duration;
    s->until = duration > 0 ? now + SEEKBAR_HOLD_MS : 0;
}

// Seconds to paint in the bar and the elapsed label.
static inline double seekbar_shown(struct seekbar *s, double position, double duration,
                                   uint64_t now) {
    if (duration <= 0) {
        s->dragging = false;
        s->until = 0;
        return position;
    }
    if (s->dragging) return s->scrub * duration;
    if (s->until) {
        if (now < s->until && fabs(position - s->target) > 1.5) return s->target;
        s->until = 0;
    }
    return position;
}
