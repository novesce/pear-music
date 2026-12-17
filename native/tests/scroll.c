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

int main(void) {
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
    puts("Pixel scrolling, reversal, limits, lyrics, variable refresh and reduced motion passed.");
}
