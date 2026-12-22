// SPDX-License-Identifier: GPL-3.0-only
#include "queue_drawer.h"
#include <assert.h>
#include <stdio.h>

static struct controls controls;
static struct motion motion;
static struct scroll_motion page, sheet;
static struct app app = {.controls = &controls, .motion = &motion, .page = QUEUE, .scale = 2,
                         .scroller = &page, .sheet_scroller = &sheet};
static struct queue_drawer drawer;
enum { TOP_Y = 140 };

static int paint(int start, int height, double now) {
    motion_begin(&motion, now, app.page, controls.sheet, controls.view.reduce_motion, false);
    queue_drawer_index(&drawer, &app, start);
    return queue_drawer_offset(&drawer, &app, TOP_Y, TOP_Y + height);
}

static void bounds(void) {
    drawer.bounds = (struct hit){800, 12, 248, 600, PANEL_BLOCK, 0};
    assert(queue_drawer_contains(&drawer, &app, 800, 12));
    assert(queue_drawer_contains(&drawer, &app, 1047, 611));
    assert(!queue_drawer_contains(&drawer, &app, 799, 30));
    assert(!queue_drawer_contains(&drawer, &app, 800, 612));
    controls.sheet = ACTIONS;
    assert(!queue_drawer_contains(&drawer, &app, 850, 200));
    controls.sheet = HIDDEN;
    drawer.bounds.w = 0;
    assert(!queue_drawer_contains(&drawer, &app, 850, 200));
}

static void sections(struct list *q) {
    // The first upcoming track gets a heading even when it shares a kind
    // with the current one. A later request starts a new section.
    enum queue_kind kinds[] = {Q_SOURCE, Q_REQUEST, Q_REQUEST, Q_REQUEST, Q_SOURCE,
                               Q_SOURCE, Q_AFTER, Q_AUTO, Q_AUTO, Q_REQUEST};
    memcpy(app.queued, kinds, sizeof kinds);
    q->n = LEN(kinds);
    for (int i = 0; i < q->n; ++i) q->songs[i].duration = 60;
    assert(paint(2, 210, 1000) == 0);
    assert(drawer.height == 8 * 46 + 5 * 30 && drawer.seconds == 480);
    int y;
    assert(queue_drawer_first(&drawer, q, 75, &y) == 2 && y == TOP_Y - 75);
    assert(queue_drawer_first(&drawer, q, 76, &y) == 3 && y == TOP_Y);
    assert(queue_drawer_first(&drawer, q, 132, &y) == 4 && y == TOP_Y - 10);
    assert(queue_drawer_first(&drawer, q, drawer.height - 1, &y) == 9 && y == TOP_Y - 75);

    struct hit row = {.action = QUEUE_ROW, .data = 5, .y = TOP_Y, .h = 8};
    assert(queue_drawer_gap(&drawer, row, TOP_Y) == 6);
    row.y = TOP_Y + 202;
    assert(queue_drawer_gap(&drawer, row, row.y + 7) == 5);
    row.h = DRAWER_ROW;
    assert(queue_drawer_gap(&drawer, row, row.y + 22) == 5);
    assert(queue_drawer_gap(&drawer, row, row.y + 23) == 6);
}

static void gestures(struct list *q) {
    q->first = 3;
    page.target = 160;
    sheet.target = 48;
    queue_drawer_scroll(&drawer, &app, DRAWER_ROW, true, 1001);
    int mid = paint(2, 210, 1020);
    assert(mid > 0 && mid < DRAWER_ROW && motion.next);
    assert(paint(2, 210, 1400) == DRAWER_ROW && !motion.next);
    queue_drawer_scroll(&drawer, &app, 17, false, 1410);
    assert(paint(2, 210, 1411) == DRAWER_ROW + 17);
    queue_drawer_lift(&drawer, &app, 1600, 1412);
    assert(drawer.scroll.phase == SCROLL_FLING && motion.next);
    assert(paint(2, 210, 1440) > DRAWER_ROW + 17);
    assert(scroll_catch(&drawer.scroll, &drawer.model, 1450));
    assert(!scroll_moving(&drawer.scroll));

    controls.view.reduce_motion = true;
    queue_drawer_scroll(&drawer, &app, -8192, true, 1500);
    assert(paint(2, 210, 1500) == 0 && !motion.next);
    queue_drawer_scroll(&drawer, &app, 50, false, 1510);
    queue_drawer_lift(&drawer, &app, 5000, 1511);
    assert(paint(2, 210, 1700) == 50 && !motion.next);
    queue_drawer_scroll(&drawer, &app, 8192, true, 1800);
    assert(paint(2, 210, 1800) == drawer.height - 210);
    assert(q->first == 3 && page.target == 160 && sheet.target == 48);
    controls.view.reduce_motion = false;
}

static void changes(struct list *q) {
    assert(paint(2, 250, 1900) == 268); // taller viewport
    assert(paint(4, 250, 1910) == 146); // skip without a revision change
    app.queued[9] = Q_AUTO;
    q->songs[5].duration = 0;
    ++q->revision;
    assert(paint(4, 250, 1920) == 116 && drawer.seconds < 0);
    queue_drawer_scroll(&drawer, &app, -20, false, 1930);
    queue_drawer_lift(&drawer, &app, -900, 1931);
    q->n = 1; // clear while coasting, leaving just the current song
    ++q->revision;
    assert(paint(1, 250, 1940) == 0 && !motion.next && !drawer.height);
    queue_drawer_scroll(&drawer, &app, 100, false, 1950);
    assert(!motion.next && !drawer.scroll.limit && !drawer.model);
    assert(paint(0, 250, 1960) == 0 && drawer.height == 76);
    q->n = 0;
    assert(paint(0, 250, 1970) == 0 && !drawer.height && !drawer.seconds);
}

int main(void) {
    assert(queue_reserve(&app, 10));
    struct list *q = &app.tabs[QUEUE];
    bounds();
    sections(q);
    gestures(q);
    changes(q);
    lists_close(&app);
    puts("Playing Next drawer: sections, hit targets, independent scrolling and clamping passed");
    return 0;
}
