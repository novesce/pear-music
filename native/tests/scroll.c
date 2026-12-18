// SPDX-License-Identifier: GPL-3.0-only
#include "scroll.h"
#include "scanout.h"
#include <assert.h>
#include <stdio.h>

static struct controls controls;
static struct motion motion;
static struct scroll_motion pan, menu;
static struct app app = {.controls = &controls, .motion = &motion, .scroller = &pan,
                         .sheet_scroller = &menu};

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

// Menus such as Commands and Music tools scroll their rows like pages. The
// wheel and touchpad move the view; the keyboard highlight stays where it is.
static int menu_paint(uint64_t t, int count) {
    motion_begin(&motion, t, app.page, controls.sheet, false, false);
    return sheet_offset(&app, count, 8, 48);
}

static void menus(void) {
    motion = (struct motion){0};
    controls = (struct controls){.sheet = ACTIONS, .count = 30};
    assert(menu_paint(3000, 30) == 0);
    sheet_scroll(&app, 30, false, 3001);
    assert(menu_paint(3002, 30) == 30 && controls.cursor == 0 && controls.top == 0);
    sheet_scroll(&app, 48, true, 3010);
    int mid = menu_paint(3020, 30);
    assert(mid > 30 && mid < 78 && motion.next && controls.cursor == 0);
    assert(menu_paint(3400, 30) == 78 && controls.top == 1 && !motion.next);
    sheet_scroll(&app, 8192, false, 3410);
    assert(menu_paint(3420, 30) == 22 * 48 && controls.top == 22 && controls.cursor == 0);
    // Arrow keys after a pause glide back to the highlight instead of jumping.
    controls.cursor = controls.top = 1;
    assert(menu_paint(5000, 30) == 22 * 48 && motion.next);
    int back = menu_paint(5016, 30);
    assert(back < 22 * 48 && back > 48);
    assert(menu_paint(5600, 30) == 48 && !motion.next);
    // A highlight a pixel scroll left half hidden comes fully into view.
    sheet_scroll(&app, 20, false, 5610);
    assert(menu_paint(5611, 30) == 68);
    controls.cursor = 2;
    assert(menu_paint(5620, 30) == 68);
    controls.cursor = 1;
    menu_paint(5630, 30);
    assert(menu_paint(6200, 30) == 48 && controls.top == 1);
    // New results and reopened menus start at the top.
    controls.count = controls.top = controls.cursor = 0;
    assert(menu_paint(6210, 12) == 0);
    sheet_scroll(&app, 96, false, 6220);
    assert(menu_paint(6221, 12) == 96);
    controls.sheet = HIDDEN;
    sheet_closed(&app);
    controls.sheet = ACTIONS;
    controls.top = controls.cursor = 0;
    assert(menu_paint(6300, 12) == 0 && !motion.next);
    // Short menus do not scroll at all.
    sheet_scroll(&app, 200, true, 6310);
    assert(menu_paint(6311, 5) == 0 && !motion.next);
    controls = (struct controls){0};
}

// A list growing while it scrolls keeps its pixel position and glide.
static int grown(uint64_t t, int limit) {
    motion_begin(&motion, t, app.page, controls.sheet, false, false);
    return scroll_offset(&app, limit, 60, 60);
}

static void growth(void) {
    motion = (struct motion){0};
    pan = (struct scroll_motion){0};
    app.page = TOP;
    app.tabs[TOP].first = 0;
    assert(grown(7000, 600) == 0);
    scroll_pixels(&app, 95, false, 7001);
    assert(grown(7002, 900) == 95 && app.tabs[TOP].first == 1);
    scroll_pixels(&app, 60, true, 7010);
    int mid = grown(7020, 1200);
    assert(mid > 95 && mid < 155 && motion.next);
    assert(grown(7500, 1500) == 155 && app.tabs[TOP].first == 2 && !motion.next);
    // Arrow keys glide to a row instead of teleporting, even after a pause.
    assert(scroll_glide_to(&app, 4, 9000) && app.tabs[TOP].first == 4);
    assert(grown(9000, 1500) == 155 && motion.next);
    int glide = grown(9016, 1500);
    assert(glide > 155 && glide < 240 && grown(9600, 1500) == 240 && !motion.next);
    assert(!scroll_glide_to(&app, 4, 9610)); // already there
    controls.view.reduce_motion = true;
    assert(!scroll_glide_to(&app, 1, 9620) && app.tabs[TOP].first == 4);
    controls.view.reduce_motion = false;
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

// Frames sample the next scanout on the compositor's grid: evenly spaced at
// 8.333 ms where whole-millisecond callbacks alternate 8 and 9.
static void scanout(void) {
    struct scanout c = {0};
    double t;
    const uint64_t ms = 1000000, period = 8333333, base = 1000 * ms;
    assert(!scanout_sample(&c, base, &t)); // no feedback yet
    scanout_presented(&c, base, period);
    double last = 0;
    for (int frame = 1; frame <= 240; frame++) {
        // Drawn some time after each scanout; lands on the next one exactly.
        uint64_t now = base + (uint64_t)(frame - 1) * period + (uint64_t)(frame % 7) * ms / 2;
        assert(scanout_sample(&c, now, &t));
        double expect = (double)(base + (uint64_t)frame * period) * 1e-6;
        assert(fabs(t - expect) < 1e-6);
        if (last) assert(fabs((t - last) - 8.333333) < 1e-5);
        last = t;
        if (frame % 3 == 0) scanout_presented(&c, base + (uint64_t)frame * period, period);
    }
    // Two draws before one scanout sample the same instant, never earlier.
    double first, again;
    uint64_t after = base + 240 * period;
    assert(scanout_sample(&c, after + ms, &first) && scanout_sample(&c, after + 2 * ms, &again));
    assert(first == again && first >= last);
    // Variable refresh reports no period, and an old grid is not trusted.
    struct scanout vrr = {0};
    scanout_presented(&vrr, base, 0);
    assert(!scanout_sample(&vrr, base + ms, &t));
    struct scanout stale = {0};
    scanout_presented(&stale, base, period);
    assert(!scanout_sample(&stale, base + SCANOUT_STALE_NS + 1, &t));
    // Fractional input times move a glide by fractions, not whole steps.
    struct scroll_motion s = {.target = 600, .position = 0, .at = 1000};
    scroll_advance(&s, 1008.333333);
    double one = s.position;
    scroll_advance(&s, 1016.666667);
    assert(one > 0 && s.position > one && s.position < 600);
}

int main(void) {
    scanout();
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
    menus();
    growth();
    puts("Scanout prediction, springs, time bar scrubbing, pixel scrolling, reversal, limits, lyrics, variable refresh, "
         "menu scrolling, growing lists and reduced motion passed.");
}
