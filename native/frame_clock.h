// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Wayland supplies a presentation cadence in milliseconds with its own epoch.
// Map the deltas into the local input clock and absorb small dispatch delays.
// The compositor still decides when another frame may be drawn.
struct frame_clock {
    uint64_t mapped, last;
    uint32_t stamp;
    bool valid;
};
enum { FRAME_MAX_LAG_MS = 8 };

static inline void frame_tick(struct frame_clock *c, uint32_t callback_ms, uint64_t local_ms) {
    uint32_t step = callback_ms - c->stamp; // unsigned wrap is intentional
    uint64_t elapsed = local_ms - c->mapped;
    // Preserve skipped or variable intervals. Re-anchor on a stale, repeated
    // or implausible stamp and whenever the projection would be in the future.
    if (c->valid && step && step <= 250 && elapsed >= step && elapsed - step <= FRAME_MAX_LAG_MS)
        c->mapped += step;
    else
        c->mapped = local_ms;
    c->stamp = callback_ms;
    c->valid = true;
}

static inline uint64_t frame_sample(struct frame_clock *c, uint64_t local_ms) {
    // Input after idle can trigger a draw without a recent frame callback.
    if (local_ms - c->mapped > FRAME_MAX_LAG_MS) c->valid = false;
    uint64_t now = c->valid ? c->mapped : local_ms;
    if (now > c->last) c->last = now;
    return c->last;
}
