// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include "scroll.h"

// One finger on a touchscreen, read as a mouse user would mean it. A touch
// that stays put and lifts is a click; held still it opens the context
// menu; moved up or down it drags the list under it, which keeps the
// finger's speed when it lifts; moved sideways on the player it changes the
// song. Further fingers while one is down are ignored. Positions are in
// interface units, times are the compositor's milliseconds.
enum { VIEWS_TAG_START = 18800, TOUCH_HOLD = VIEWS_TAG_START, VIEWS_TAG_END = 18820 };
enum {
    TOUCH_SLOP = 10,      // movement still read as a touch in place
    TOUCH_HOLD_MS = 500,  // a press held this long opens the context menu
    TOUCH_SWIPE = 64,     // sideways travel that changes the song
    TOUCH_SWIPE_SPEED = 500, // or a shorter flick at this speed, pixels per second
};
enum touch_phase {
    TOUCH_IDLE,
    TOUCH_PRESS, // down, within the slop: a tap or a hold so far
    TOUCH_SCROLL,
    TOUCH_SWIPE_X,
    TOUCH_HELD,  // the hold fired; lifting does nothing more
    TOUCH_DRAG,  // a slider or the time bar follows the finger
    TOUCH_SPENT, // stopped a coasting list, or moved the window: nothing on lift
};
enum touch_outcome { TOUCH_NONE, TOUCH_TAP, TOUCH_FLING, TOUCH_NEXT, TOUCH_PREVIOUS, TOUCH_RELEASE };
struct touch_gesture {
    enum touch_phase phase;
    int32_t id;
    bool swipeable;          // began on the player or the artwork
    double x0, y0, x, y;     // where it began and where it is
    double carry;            // vertical travel not yet handed to the list
    uint32_t t0, t;          // compositor milliseconds
    struct hit target;       // the control under the finger when it began
    struct scroll_history history; // vertical travel, for the speed at the lift
    struct scroll_history sideways;
};
// main.c's touch device and the gesture on it.
struct wl_touch;
struct touch_seat {
    struct wl_touch *device;
    struct touch_gesture gesture;
    double since;           // monotonic ms when the finger went down, for the hold
    int pointer_x, pointer_y; // the mouse's position, restored after the finger lifts
    int32_t popover;        // the finger tapping the tray popover, plus one
};
// False when another finger is already down.
bool touch_begin(struct touch_gesture *, int32_t id, double x, double y, uint32_t ms, struct hit target,
                 bool swipeable);
// Movement of the tracked finger. A scroll returns the whole pixels the
// list should move in `by` (positive moves the content up).
bool touch_move(struct touch_gesture *, int32_t id, double x, double y, uint32_t ms, int *by);
// The finger lifted: what it meant. `velocity` is the fling's, pixels per second.
enum touch_outcome touch_end(struct touch_gesture *, int32_t id, uint32_t ms, double *velocity);
// The hold timer fired `waited` ms after the touch began. True when the
// press was held still that long and now opens the context menu.
bool touch_hold(struct touch_gesture *, double waited);
void touch_cancel(struct touch_gesture *);
