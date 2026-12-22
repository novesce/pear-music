// SPDX-License-Identifier: GPL-3.0-only
// Touchscreen gestures: tap, hold, drag with a fling, and the player's swipe.
#include "touch.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static const struct hit row = {20, 100, 400, 40, ROW, 3};

// Slide by (dx, dy) per step every `ms`, returning the pixels the list moved.
static int slide(struct touch_gesture *g, int steps, double dx, double dy, uint32_t ms, uint32_t *t) {
    int moved = 0, by;
    for (int i = 0; i < steps; i++) {
        *t += ms;
        assert(touch_move(g, 1, g->x + dx, g->y + dy, *t, &by));
        moved += by;
    }
    return moved;
}

int main(void) {
    struct touch_gesture g = {0};
    double v;
    int by;
    uint32_t t = 1000;
    // A touch that wobbles within the slop and lifts is a tap.
    assert(touch_begin(&g, 1, 200, 120, t, row, false));
    assert(!touch_begin(&g, 2, 50, 50, t, row, false)); // a second finger is ignored
    assert(!touch_move(&g, 2, 90, 90, t + 4, &by) && !by);
    assert(touch_move(&g, 1, 204, 126, t + 30, &by) && !by);
    assert(touch_end(&g, 2, t + 60, &v) == TOUCH_NONE);
    assert(touch_end(&g, 1, t + 60, &v) == TOUCH_TAP && g.phase == TOUCH_IDLE);
    assert(g.target.action == ROW && g.target.data == 3);
    // Held still: the hold fires once, and the lift does nothing more.
    assert(touch_begin(&g, 1, 200, 120, t, row, false));
    assert(!touch_hold(&g, 300));
    assert(touch_hold(&g, TOUCH_HOLD_MS));
    assert(!touch_hold(&g, TOUCH_HOLD_MS + 100));
    assert(touch_end(&g, 1, t + 700, &v) == TOUCH_NONE);
    // Dragged up 5 px every 8 ms: the list follows, less the slop, and
    // keeps the finger's 625 px/s when it lifts.
    t = 2000;
    assert(touch_begin(&g, 1, 200, 400, t, row, false));
    int moved = slide(&g, 20, 0, -5, 8, &t);
    assert(g.phase == TOUCH_SCROLL);
    assert(abs(moved - (100 - TOUCH_SLOP)) <= 1);
    assert(!touch_hold(&g, TOUCH_HOLD_MS)); // moving, so no context menu
    assert(touch_end(&g, 1, t, &v) == TOUCH_FLING);
    assert(v > 560 && v < 690);
    // Dragged down and held still before lifting: no fling.
    assert(touch_begin(&g, 1, 200, 100, t, row, false));
    moved = slide(&g, 12, 0, 6, 8, &t);
    assert(moved < 0 && abs(moved + 72 - TOUCH_SLOP) <= 1);
    assert(touch_end(&g, 1, t + 80, &v) == TOUCH_FLING && v == 0);
    // Sideways on the player: left is the next song, right the previous.
    assert(touch_begin(&g, 1, 300, 780, t, (struct hit){0}, true));
    slide(&g, 10, -9, 1, 8, &t);
    assert(g.phase == TOUCH_SWIPE_X);
    assert(touch_end(&g, 1, t, &v) == TOUCH_NEXT);
    assert(touch_begin(&g, 1, 300, 780, t, (struct hit){0}, true));
    slide(&g, 10, 9, -1, 8, &t);
    assert(touch_end(&g, 1, t, &v) == TOUCH_PREVIOUS);
    // A short, quick flick counts; a short slow slide does not.
    assert(touch_begin(&g, 1, 300, 780, t, (struct hit){0}, true));
    slide(&g, 4, -9, 0, 8, &t);
    assert(touch_end(&g, 1, t, &v) == TOUCH_NEXT);
    assert(touch_begin(&g, 1, 300, 780, t, (struct hit){0}, true));
    slide(&g, 8, -4, 0, 40, &t);
    assert(touch_end(&g, 1, t, &v) == TOUCH_NONE);
    // Sideways anywhere else scrolls (and barely moves the list).
    assert(touch_begin(&g, 1, 300, 300, t, row, false));
    slide(&g, 10, -9, 0, 8, &t);
    assert(g.phase == TOUCH_SCROLL);
    touch_cancel(&g);
    assert(g.phase == TOUCH_IDLE && touch_end(&g, 1, t, &v) == TOUCH_NONE);
    // Steep upward on the player still scrolls rather than swiping.
    assert(touch_begin(&g, 1, 300, 780, t, (struct hit){0}, true));
    slide(&g, 4, -2, -6, 8, &t);
    assert(g.phase == TOUCH_SCROLL);
    puts("touch: ok");
    return 0;
}
