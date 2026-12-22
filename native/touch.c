// SPDX-License-Identifier: GPL-3.0-only
#include "touch.h"
#include <math.h>

bool touch_begin(struct touch_gesture *g, int32_t id, double x, double y, uint32_t ms, struct hit target,
                 bool swipeable) {
    if (g->phase != TOUCH_IDLE) return false;
    *g = (struct touch_gesture){.phase = TOUCH_PRESS, .id = id, .swipeable = swipeable, .x0 = x, .y0 = y,
                                .x = x, .y = y, .t0 = ms, .t = ms, .target = target};
    return true;
}
bool touch_move(struct touch_gesture *g, int32_t id, double x, double y, uint32_t ms, int *by) {
    *by = 0;
    if (g->phase == TOUCH_IDLE || id != g->id) return false;
    double dx = x - g->x, dy = y - g->y;
    g->x = x;
    g->y = y;
    g->t = ms;
    if (g->phase == TOUCH_PRESS) {
        double tx = x - g->x0, ty = y - g->y0, travel = hypot(tx, ty);
        if (travel <= TOUCH_SLOP) return true;
        // Past the slop: sideways on the player changes the song, anything
        // else drags the list. Only the travel beyond the slop moves it, so
        // the list starts from where it is instead of jumping.
        if (g->swipeable && fabs(tx) > 1.2 * fabs(ty)) {
            g->phase = TOUCH_SWIPE_X;
            scroll_sample(&g->sideways, ms, tx);
            return true;
        }
        g->phase = TOUCH_SCROLL;
        dy = ty * (1 - TOUCH_SLOP / travel);
    }
    if (g->phase == TOUCH_SWIPE_X) scroll_sample(&g->sideways, ms, dx);
    if (g->phase != TOUCH_SCROLL) return true;
    // The content follows the finger: lifting it moves the list up.
    g->carry -= dy;
    *by = (int)lround(g->carry);
    g->carry -= *by;
    scroll_sample(&g->history, ms, -dy);
    return true;
}
enum touch_outcome touch_end(struct touch_gesture *g, int32_t id, uint32_t ms, double *velocity) {
    *velocity = 0;
    if (g->phase == TOUCH_IDLE || id != g->id) return TOUCH_NONE;
    enum touch_phase phase = g->phase;
    g->phase = TOUCH_IDLE;
    switch (phase) {
    case TOUCH_PRESS:
        return TOUCH_TAP;
    case TOUCH_SCROLL:
        *velocity = scroll_velocity(&g->history, ms);
        return TOUCH_FLING;
    case TOUCH_SWIPE_X: {
        double travel = g->x - g->x0, speed = scroll_velocity(&g->sideways, ms);
        // A long slide, or a quick flick that kept its direction.
        bool far = fabs(travel) >= TOUCH_SWIPE;
        bool flick = fabs(speed) >= TOUCH_SWIPE_SPEED && fabs(travel) >= 2 * TOUCH_SLOP && speed * travel > 0;
        if (!far && !flick) return TOUCH_NONE;
        *velocity = speed;
        return travel < 0 ? TOUCH_NEXT : TOUCH_PREVIOUS;
    }
    case TOUCH_DRAG:
        return TOUCH_RELEASE;
    default:
        return TOUCH_NONE;
    }
}
bool touch_hold(struct touch_gesture *g, double waited) {
    if (g->phase != TOUCH_PRESS || waited < TOUCH_HOLD_MS - 20) return false;
    g->phase = TOUCH_HELD;
    return true;
}
void touch_cancel(struct touch_gesture *g) { g->phase = TOUCH_IDLE; }
