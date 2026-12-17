// SPDX-License-Identifier: GPL-3.0-only
#include "scroll.h"
#include <assert.h>
#include <stdio.h>

static struct controls controls;
static struct motion motion;
static struct scroll_motion pan;
static struct app app = {.controls = &controls, .motion = &motion, .scroller = &pan};

static int paint(uint64_t t) {
    motion_begin(&motion, t, app.page, controls.sheet, controls.view.reduce_motion, false);
    return scroll_offset(&app, 600, 60, 60);
}

static void wheel(unsigned hz) {
    motion = (struct motion){0};
    pan = (struct scroll_motion){0};
    app.page = TOP;
    app.tabs[TOP].first = 0;
    assert(paint(1000) == 0);
    scroll_pixels(&app, 60, true, 1003);
    assert(motion.next && paint(1001) == 0 && motion.next);
    int prev = 0, changes = 0;
    for (unsigned i = 1; i <= hz / 4; i++) {
        int at = paint(1003 + i * 1000 / hz);
        assert(prev <= at && at <= 60);
        changes += at != prev;
        prev = at;
    }
    assert(prev == 60 && changes >= 6 && !motion.next);
    scroll_pixels(&app, 60, true, 1300);
    int one = paint(1320);
    scroll_pixels(&app, 60, true, 1320);
    int two = paint(1340);
    assert(one > 60 && one < two && two < 180);
    scroll_pixels(&app, -180, true, 1340);
    assert(paint(1350) < two && paint(1940) == 0 && !motion.next);
}

static float sample(struct motion *m, struct glide *g, uint64_t t, float target) {
    motion_begin(m, t, TOP, HIDDEN, false, false);
    return motion_tween(m, g, target, 300, false);
}

// Springs start gently, keep their momentum when retargeted and settle.
static void springs(void) {
    struct motion m = {0};
    struct glide g = {0};
    assert(sample(&m, &g, 1000, 0) == 0 && !m.next);
    assert(motion_tween(&m, &g, 100, 300, false) == 0 && m.next);
    float a = sample(&m, &g, 1008, 100), b = sample(&m, &g, 1016, 100);
    assert(a > 0 && b - a > a); // accelerates out of rest, no first-frame jump
    float before = sample(&m, &g, 1100, 100);
    assert(before > 50 && before < 100);
    assert(motion_tween(&m, &g, 0, 300, false) == before); // same frame, same value
    assert(sample(&m, &g, 1108, 0) > before); // carries on briefly, then turns back
    assert(sample(&m, &g, 1250, 0) < before);
    assert(sample(&m, &g, 1708, 0) == 0 && !m.next);
    // Bounce overshoots slightly and still lands exactly.
    struct glide pill = {0};
    motion_begin(&m, 2000, TOP, HIDDEN, false, false);
    motion_tween(&m, &pill, 0, 300, true);
    motion_tween(&m, &pill, 1, 300, true);
    float peak = 0;
    for (uint64_t t = 2000; t <= 2300; t += 4) {
        motion_begin(&m, t, TOP, HIDDEN, false, false);
        peak = fmaxf(peak, motion_tween(&m, &pill, 1, 300, true));
    }
    assert(peak > 1.01f && peak < 1.04f && motion_tween(&m, &pill, 1, 300, true) == 1);
}

// The time bar previews while dragging and never snaps back after release.
static void seeking(void) {
    struct seekbar s = {0};
    assert(seekbar_fraction(50, 100, 200) == 0 && seekbar_fraction(400, 100, 200) == 1);
    assert(seekbar_fraction(150, 100, 200) == .25);
    s.dragging = true;
    s.scrub = .5;
    assert(seekbar_shown(&s, 10, 200, 5000) == 100);
    seekbar_release(&s, 200, 5000);
    assert(!s.dragging && s.target == 100);
    assert(seekbar_shown(&s, 10.5, 200, 5100) == 100); // stale poll
    assert(seekbar_shown(&s, 100.4, 200, 5300) == 100.4 && !s.until); // landed
    assert(seekbar_shown(&s, 11, 200, 5400) == 11);
    s.dragging = true;
    s.scrub = .9;
    seekbar_release(&s, 200, 6000);
    assert(seekbar_shown(&s, 12, 200, 6000 + SEEKBAR_HOLD_MS - 1) == 180);
    assert(seekbar_shown(&s, 12, 200, 6000 + SEEKBAR_HOLD_MS) == 12); // gave up
    s.dragging = true;
    assert(seekbar_shown(&s, 3, 0, 7000) == 3 && !s.dragging);
}

int main(void) {
    springs();
    seeking();
    wheel(60);
    wheel(120);
    wheel(144);
    // Finger motion never waits for a whole row or adds synthetic momentum.
    scroll_pixels(&app, 5, false, 2000);
    assert(paint(2010) == 5 && !motion.next && !app.tabs[TOP].first);
    scroll_pixels(&app, 55, false, 2012);
    assert(paint(2020) == 60 && app.tabs[TOP].first == 1);
    scroll_pixels(&app, 8192, true, 2022);
    assert(paint(2030) > 60 && paint(2300) == 600 && !motion.next);
    scroll_pixels(&app, -60, true, 2310);
    app.tabs[TOP].first = 3;
    assert(paint(2320) == 180 && !motion.next);
    app.page = DISCOVER;
    assert(scroll_offset(&app, 800, 200, 60) == 0);
    scroll_pixels(&app, 75, false, 2400);
    assert(scroll_offset(&app, 800, 200, 60) == 75 && !app.tabs[DISCOVER].first);
    scroll_pixels(&app, 185, false, 2410);
    assert(scroll_offset(&app, 800, 200, 60) == 260 && app.tabs[DISCOVER].first == 2);
    controls.view.reduce_motion = true;
    app.page = TOP;
    assert(paint(2500) == 180);
    scroll_pixels(&app, -60, true, 2502);
    assert(paint(2505) == 120 && !motion.next);
    assert(motion_list(&motion, 48, 48) == 48);
    controls.view.reduce_motion = false;
    motion_begin(&motion, 2600, TOP, WORDS, false, false);
    assert(motion_list(&motion, 48, 48) == 48 && motion_list(&motion, 96, 48) == 48);
    motion_begin(&motion, 2640, TOP, WORDS, false, false);
    int between = motion_list(&motion, 96, 48);
    assert(between > 48 && between < 96 && motion_list(&motion, 960, 48) == 960);
    puts("Springs, time bar scrubbing, pixel scrolling, reversal, limits, lyrics, variable refresh "
         "and reduced motion passed.");
}
