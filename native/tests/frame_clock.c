// SPDX-License-Identifier: GPL-3.0-only
#include "frame_clock.h"
#include <assert.h>
#include <stdio.h>

static void cadence(unsigned hz) {
    struct frame_clock clock = {0};
    uint64_t origin = UINT64_C(10000000000);
    uint32_t initial = UINT32_MAX - 40;
    for (unsigned i = 0; i <= hz; i++) {
        uint32_t elapsed = i * 1000 / hz;
        uint64_t dispatch = origin + elapsed + (i * 3) % 5;
        frame_tick(&clock, initial + elapsed, dispatch);
        assert(frame_sample(&clock, dispatch + i % 2) == origin + elapsed);
    }
}

int main(void) {
    cadence(60);
    cadence(120);
    cadence(144);
    struct frame_clock clock = {0};
    assert(frame_sample(&clock, 0) == 0);
    assert(frame_sample(&clock, 900) == 900);
    // VRR, a dropped frame and a callback at the exact wrap boundary.
    uint32_t stamp = UINT32_MAX - 6;
    uint64_t now = 1000;
    frame_tick(&clock, stamp, now);
    const unsigned intervals[] = {7, 9, 11, 33, 8, 17, 50, 6};
    for (unsigned i = 0; i < sizeof intervals / sizeof *intervals; i++) {
        now += intervals[i];
        stamp += intervals[i];
        frame_tick(&clock, stamp, now + i % 4);
        assert(frame_sample(&clock, now + i % 4) == now);
    }
    frame_tick(&clock, stamp, now + 8); // repeated timestamp
    assert(frame_sample(&clock, now + 8) == now + 8);
    frame_tick(&clock, stamp - 20, now + 15); // backwards
    assert(frame_sample(&clock, now + 15) == now + 15);
    frame_tick(&clock, stamp, now + 24); // projection ahead of dispatch
    assert(frame_sample(&clock, now + 24) == now + 24);
    frame_tick(&clock, stamp + 8, now + 3000); // stale callback after no draws
    assert(frame_sample(&clock, now + 3000) == now + 3000);
    assert(frame_sample(&clock, now + 5000) == now + 5000);
    assert(frame_sample(&clock, now + 4999) == now + 5000);
    frame_tick(&clock, 4000, now + 5002);
    frame_tick(&clock, 4017, now + 5027);
    assert(frame_sample(&clock, now + 5027) == now + 5019);
    assert(frame_sample(&clock, now + 5028) == now + 5028);
    puts("Wayland frame timing, jitter, wrap, variable refresh and stale callbacks passed.");
}
