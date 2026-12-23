// SPDX-License-Identifier: GPL-3.0-only
#include "scroll.h"
#include "sleeve_motion.h"
#include "scanout.h"
#include "frame_stats.h"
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
    assert(scanout_needs_timer(&c, base, 120));
    scanout_presented(&c, base, period);
    assert(!scanout_needs_timer(&c, base, 120));
    assert(!scanout_needs_timer(&c, base, 240));
    assert(scanout_needs_timer(&c, base, 60));
    assert(!scanout_needs_timer(&c, base, 0));
    assert(scanout_needs_timer(&c, base + SCANOUT_STALE_NS, 120));
    static struct frame_stats stats;
    stats_presented(&stats, true, base, period);
    stats_presented(&stats, true, base + period, period);
    stats_presented(&stats, true, base + 4 * period, period);
    stats_presented(&stats, false, base + 5 * period, period);
    stats_presented(&stats, true, base + 50 * period, period);
    assert(stats.n[STAT_SCANOUT] == 2 && stats.missed == 2);
    assert(stats.us[STAT_SCANOUT][0] == 8333 && stats.us[STAT_SCANOUT][1] == 24999);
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

// Touchpad momentum. Positions are read unrounded from the scroller.
static double drawn(double t, int limit, int header) {
    motion_begin(&motion, t, app.page, controls.sheet, controls.view.reduce_motion, false);
    scroll_offset(&app, limit, header, 60);
    return pan.position;
}
static void fresh(enum page page, double t, int limit, int header) {
    motion = (struct motion){0};
    pan = (struct scroll_motion){0};
    app.page = page;
    app.tabs[page].first = 0;
    assert(drawn(t, limit, header) == 0);
}
static double settle(double t, double hz, int limit, int header, double *highest) {
    double at = 0;
    for (int i = 0; i < 4000; i++, t += 1000 / hz) {
        at = drawn(t, limit, header);
        if (highest && at > *highest) *highest = at;
        if (!motion.next) break;
    }
    assert(!motion.next);
    return at;
}

static void estimating(void) {
    struct scroll_history h = {0};
    for (int i = 0; i < 6; i++) scroll_sample(&h, 1000 + 8 * i, 40); // 40 px every 8 ms
    assert(fabs(scroll_velocity(&h, 1040) - 5000) < .5);
    assert(scroll_velocity(&h, 1090) == 0); // paused 50 ms before lifting
    struct scroll_history two = {0};
    scroll_sample(&two, 1000, 40);
    scroll_sample(&two, 1008, 40);
    assert(scroll_velocity(&two, 1010) == 0); // too little to judge
    struct scroll_history wrap = {0};
    for (int i = 0; i < 6; i++) scroll_sample(&wrap, 0xfffffff0u + 8u * i, -20);
    assert(fabs(scroll_velocity(&wrap, 0xfffffff0u + 40u) + 2500) < .5); // the clock wraps
    struct scroll_history wild = {0};
    for (int i = 0; i < 6; i++) scroll_sample(&wild, 1000 + i, 400);
    assert(scroll_velocity(&wild, 1005) == 0); // a 5 ms burst is not a flick
    for (int i = 0; i < 40; i++) scroll_sample(&wild, 2000 + 2 * i, 90);
    assert(scroll_velocity(&wild, 2078) == SCROLL_FLING_MAX);
}

static double fling_at(double hz, double until) {
    fresh(TOP, 20000, 1200, 60);
    scroll_pixels(&app, 900, false, 20001);
    drawn(20002, 1200, 60);
    scroll_lift(&app, 3000, 20010);
    for (double t = 20010; t < until; t += 1000 / hz) drawn(t, 1200, 60);
    return drawn(until, 1200, 60);
}

static void flinging(void) {
    // A lift at v comes to rest v × 0.4995 s on, short only by the last
    // quarter pixel a frame.
    fresh(TOP, 10000, 100000, 60);
    scroll_pixels(&app, 1000, false, 10001);
    drawn(10002, 100000, 60);
    scroll_lift(&app, 2000, 10010);
    assert(pan.phase == SCROLL_FLING);
    double rest = settle(10010, 120, 100000, 60, NULL);
    assert(fabs(rest - (1000 + 2000 * .4995)) < 16 && pan.phase == SCROLL_GLIDE);
    assert(app.tabs[TOP].first == 1 + (pan.target - 60) / 60 && rest == pan.target);
    // Slow lifts do not fling.
    scroll_pixels(&app, 10, false, 12000);
    scroll_lift(&app, 100, 12001);
    assert(pan.phase == SCROLL_GLIDE && !scroll_moving(&pan));

    // Into the end and back: the same path at every refresh rate.
    double at60 = fling_at(60, 20500), at120 = fling_at(120, 20500);
    double at165 = fling_at(165, 20500), at240 = fling_at(240, 20500);
    assert(fabs(at60 - at120) < 1e-6 && fabs(at60 - at165) < 1e-6 && fabs(at60 - at240) < 1e-6);
    fling_at(120, 20010);
    double highest = 0, end = settle(20010, 120, 1200, 60, &highest);
    // Past the end by no more than 15% of the view, then back to rest there.
    assert(highest > 1200 && highest < 1200 + .15 * 240 + 1);
    assert(end == 1200 && app.tabs[TOP].first == 20);

    // A press while it coasts only stops it, where it is drawn.
    fresh(TOP, 40000, 100000, 60);
    scroll_pixels(&app, 600, false, 40001);
    drawn(40002, 100000, 60);
    scroll_lift(&app, 3000, 40003);
    double here = drawn(40100, 100000, 60);
    assert(scroll_press(&app, 40100));
    assert(pan.phase == SCROLL_GLIDE && pan.position == pan.target && fabs(pan.position - here) < 1);
    assert(app.tabs[TOP].first == 1 + (pan.target - 60) / 60);
    assert(!scroll_press(&app, 40110)); // at rest, presses act as usual

    // Fingers resting on the pad hold it; lifting them leaves it there.
    scroll_pixels(&app, 10, false, 41000);
    scroll_lift(&app, 3000, 41001);
    here = drawn(41100, 100000, 60);
    scroll_hold(&app, 41100);
    assert(pan.phase == SCROLL_TRACK && fabs(pan.position - here) < 1e-9);
    scroll_lift(&app, 0, 41200);
    assert(drawn(41300, 100000, 60) == pan.target && !motion.next);

    // A wheel notch takes over from a fling and keeps its direction.
    scroll_lift(&app, 0, 41301);
    scroll_pixels(&app, 10, false, 42000);
    scroll_lift(&app, 3000, 42001);
    drawn(42050, 100000, 60);
    double moving = pan.velocity;
    scroll_pixels(&app, 60, true, 42050);
    assert(pan.phase == SCROLL_GLIDE && pan.velocity == moving && pan.target > pan.position + 59);
}

static void stretching(void) {
    // Pulled past the top, the page follows with growing resistance.
    assert(fabs(scroll_rubber(1e-4, 240) / 1e-4 - SCROLL_RESIST) < 1e-4);
    assert(fabs(scroll_unrubber(scroll_rubber(100, 240), 240) - 100) < 1e-9);
    fresh(TOP, 30000, 600, 60);
    scroll_pixels(&app, -100, false, 30001);
    double y = drawn(30002, 600, 60);
    assert(fabs(y + scroll_rubber(100, 240)) < 1e-9 && app.tabs[TOP].first == 0 && !motion.next);
    // Lifting there springs back, starting at the page's own speed.
    scroll_lift(&app, -500, 30003);
    double d = 240, slope = SCROLL_RESIST * d * d / ((d + SCROLL_RESIST * 100) * (d + SCROLL_RESIST * 100));
    assert(pan.phase == SCROLL_SPRING && pan.position == y && fabs(pan.speed + 500 * slope) < 1e-9);
    assert(fabs(drawn(30004, 600, 60) - y) < 1);
    assert(settle(30004, 120, 600, 60, NULL) == 0 && pan.phase == SCROLL_GLIDE);
    // Pages that fit, menus and reduced motion stop at their ends.
    fresh(TOP, 31000, 0, 60);
    scroll_pixels(&app, -100, false, 31001);
    assert(drawn(31002, 0, 60) == 0);
    fresh(TOP, 32000, 600, 60);
    controls.view.reduce_motion = true;
    scroll_pixels(&app, -100, false, 32001);
    assert(drawn(32002, 600, 60) == 0);
    scroll_pixels(&app, 300, false, 32003);
    scroll_lift(&app, 4000, 32004);
    assert(drawn(32005, 600, 60) == 300 && !motion.next);
    controls.view.reduce_motion = false;
}

static void banners(void) {
    // The Discover banner settles open or collapsed by where a lift would rest.
    fresh(DISCOVER, 50000, 2000, 200);
    scroll_pixels(&app, 150, false, 50001);
    drawn(50002, 2000, 200);
    scroll_lift(&app, 0, 50003);
    assert(pan.phase == SCROLL_SPRING && pan.goal == 200);
    assert(settle(50003, 120, 2000, 200, NULL) == 200 && app.tabs[DISCOVER].first == 1);
    fresh(DISCOVER, 51000, 2000, 200);
    scroll_pixels(&app, 60, false, 51001);
    scroll_lift(&app, 0, 51002);
    assert(pan.goal == 0 && settle(51002, 120, 2000, 200, NULL) == 0);
    scroll_pixels(&app, 150, false, 52000);
    scroll_lift(&app, 2000, 52001);
    assert(pan.phase == SCROLL_FLING); // flicked on past the banner
    fresh(DISCOVER, 53000, 2000, 200);
    scroll_pixels(&app, 400, false, 53001);
    scroll_lift(&app, -700, 53002); // would rest at 50: opens the banner
    assert(pan.phase == SCROLL_SPRING && pan.goal == 0);
    double highest = 0;
    assert(settle(53002, 120, 2000, 200, &highest) == 0 && highest <= 400);
}

static void menu_flings(void) {
    // Menus coast a fifth as far and stop at their ends without stretching.
    motion = (struct motion){0};
    controls = (struct controls){.sheet = ACTIONS, .count = 30};
    assert(menu_paint(60000, 30) == 0);
    sheet_scroll(&app, 900, false, 60001);
    assert(menu_paint(60002, 30) == 900);
    scroll_lift(&app, 5000, 60003);
    assert(menu.phase == SCROLL_FLING && menu.decay == SCROLL_DECAY_MENU);
    int highest = 0, at = 0;
    for (double t = 60003; t < 61000; t += 8.333) {
        at = menu_paint(t, 30);
        if (at > highest) highest = at;
    }
    assert(highest == 22 * 48 && at == 22 * 48 && controls.top == 22 && !motion.next);
    controls = (struct controls){0};
}

static void sleeves(void) {
    struct motion m = {.now = 1000};
    struct sleeve_motion s = {0};
    struct sleeve_rect grid = {1, 400, 220, 180, false}, album = {1, 100, 90, 360, true};
    sleeve_begin(&s, &m, 1, true);
    struct sleeve_rect r = grid;
    assert(!sleeve_place(&s, &m, &r));
    m.now += 100;
    sleeve_begin(&s, &m, 2, true);
    r = album;
    assert(sleeve_place(&s, &m, &r) && r.x == grid.x && r.size == grid.size);
    m.now += 45;
    sleeve_begin(&s, &m, 2, true);
    r = album;
    assert(sleeve_place(&s, &m, &r) && r.x > album.x && r.x < grid.x);
    int x = r.x, y = r.y;
    sleeve_begin(&s, &m, 2, true);
    r = album;
    r.y -= 32;
    assert(sleeve_place(&s, &m, &r) && r.y == y - 32);
    sleeve_begin(&s, &m, 1, true);
    r = grid;
    assert(sleeve_place(&s, &m, &r) && r.x == x && r.y == y - 32);
    m.now += 800;
    sleeve_begin(&s, &m, 1, true);
    r = grid;
    assert(!sleeve_place(&s, &m, &r) && r.size == grid.size);
    m.reduced = true;
    sleeve_begin(&s, &m, 2, true);
    r = album;
    assert(!sleeve_place(&s, &m, &r) && r.size == album.size);
}
static void sheets(void) {
    // Closing a half-open menu fades the scrim from where it is drawn.
    struct motion m = {0};
    motion_begin(&m, 1000, TOP, HIDDEN, false, false);
    motion_begin(&m, 1010, TOP, ACTIONS, false, false);
    assert(m.shade == 0 && m.lift == 16 && m.next);
    motion_begin(&m, 1070, TOP, ACTIONS, false, false);
    float open = m.shade;
    assert(open > .2f && open < .95f && m.lift > 0);
    motion_begin(&m, 1070, TOP, HIDDEN, false, false);
    assert(m.shade == open && m.next);
    motion_begin(&m, 1120, TOP, HIDDEN, false, false);
    assert(m.shade < open && m.shade > 0);
    motion_begin(&m, 1600, TOP, HIDDEN, false, false);
    assert(m.shade == 0 && !m.next);
    // Pressed controls and switches land without overshooting.
    struct hit play = {100, 100, 46, 46, PLAY, 0};
    motion_point(&m, play, 2000);
    motion_button(&m, play, true, 2000);
    motion_begin(&m, 2010, TOP, HIDDEN, false, false);
    motion_button(&m, play, false, 2010);
    float last = 1;
    for (double t = 2010; t < 2400; t += 4) {
        motion_begin(&m, t, TOP, HIDDEN, false, false);
        float knob = motion_switch(&m, 7, true);
        assert(m.pressure <= last && knob <= 1);
        last = m.pressure;
    }
    // Reduced motion: the scrim dissolves over 120 ms and nothing rises.
    struct motion r = {0};
    motion_begin(&r, 3000, TOP, HIDDEN, true, false);
    assert(r.shade == 0 && !r.next);
    motion_begin(&r, 3010, TOP, ACTIONS, true, false);
    assert(r.shade == 0 && r.next && !r.lift);
    motion_begin(&r, 3070, TOP, ACTIONS, true, false);
    assert(r.shade > .45f && r.shade < .55f && !r.lift);
    motion_begin(&r, 3130, TOP, ACTIONS, true, false);
    assert(r.shade == 1 && !r.next);
}

static void responsive(void) {
    controls.view.zoom = 100;
    controls.view.auto_scale = true;
    app.width = 2560;
    app.height = 1340;
    app.scale = 1;
    assert(zoom(&app) == 125);
    scroll_view(&app, &pan);
    assert(pan.px == 1.25);
    app.scale = 2;
    assert(zoom(&app) == 100);
    app.width = 3840;
    app.height = 2160;
    assert(zoom(&app) == 110);
    controls.view.auto_scale = false;
    assert(zoom(&app) == 100);
    app.width = 680;
    app.height = 476;
    app.scale = 1;
    assert(zoom(&app) == 85);
    for (int w = 360; w <= 8192; w++) {
        struct tile_grid grid = tile_grid(w, 16, 178, 224, 0);
        assert(grid.columns > 0 && grid.size > 0 && grid.size <= 224);
        assert(tile_left(grid, 0) == 0 && tile_left(grid, grid.columns - 1) + grid.size == w);
        for (int i = 1; i < grid.columns; i++)
            assert(tile_left(grid, i) >= tile_left(grid, i - 1) + grid.size + 16);
        grid = tile_grid(w, 16, 310, 600, 3);
        assert(grid.columns <= 3 && tile_left(grid, grid.columns - 1) + grid.size <= w);
    }
    app.width = app.height = app.scale = controls.view.zoom = 0;
}

int main(void) {
    responsive();
    assert(lists_init(&app));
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
    estimating();
    flinging();
    stretching();
    banners();
    menu_flings();
    sleeves();
    sheets();
    puts("Scanout prediction, springs, time bar scrubbing, pixel scrolling, reversal, limits, lyrics, variable refresh, "
         "menu scrolling, growing lists, reduced motion, touchpad velocity, flings at 60-240 Hz, stretching past the "
         "ends, the Discover banner, menu flings and reversible menus passed.");
}
