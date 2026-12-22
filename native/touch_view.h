// SPDX-License-Identifier: GPL-3.0-only
// Included by main.c after the pointer handlers: a touchscreen uses the same
// hit map, actions, sliders and scrollers as the mouse and the touchpad.
#include "touch.h"

// The player, its artwork and title, or the artwork beside full-window
// lyrics: where a sideways slide changes the song.
static bool touch_swipeable(const struct view *v, struct hit h, int x, int y) {
    struct app *a = v->a;
    int height = ui_coord(a, (int)(a->height / (a->scale ? a->scale : 1)));
    if (a->controls->sheet == IMMERSIVE) return !lyrics_ui_contains(a, x, y);
    if (a->controls->sheet != HIDDEN) return false;
    if (h.action == COMMAND && h.data == CMD_DETAILS) return true;
    // The player bar along the foot, unless Preferences put it in the toolbar.
    bool top = a->controls->view.cider_player_layout == 1 && !a->mini;
    return !top && y >= height - 106;
}
static void touch_at(struct view *v, wl_fixed_t x, wl_fixed_t y) {
    v->x = wl_fixed_to_int(x);
    v->y = wl_fixed_to_int(y);
}
// The finger is gone: the mouse is back where it was.
static void touch_done(struct view *v) {
    v->x = v->touch.pointer_x;
    v->y = v->touch.pointer_y;
    motion_button(v->a->motion, (struct hit){0}, false, motion_ms());
    ring_unwatch(v->a->ring, TOUCH_HOLD);
    v->a->dirty = true;
}
static void touch_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, struct wl_surface *s,
                       int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)t;
    struct view *v = d;
    struct app *a = v->a;
    struct touch_seat *ts = &v->touch;
    struct screen_window *p = &v->screen.window;
    if (s && s == p->surface) {
        if (p->touching) return;
        p->touching = true;
        p->finger = id;
        p->x = wl_fixed_to_int(x);
        p->y = wl_fixed_to_int(y);
        screen_button(a, true);
        return;
    }
    // The tray popover takes a tap as a click.
    if (a->popover && s && s == popover_surface(a->popover)) {
        if (ts->popover) return;
        ts->popover = id + 1;
        popover_pointer_enter(a->popover, wl_fixed_to_int(x), wl_fixed_to_int(y));
        popover_pointer_button(a->popover, BTN_LEFT, true);
        return;
    }
    if (s != v->surface || ts->gesture.phase != TOUCH_IDLE) return;
    double now = motion_ms();
    ts->pointer_x = v->x;
    ts->pointer_y = v->y;
    touch_at(v, x, y);
    int ux = ui_coord(a, v->x), uy = ui_coord(a, v->y);
    // A touch on a coasting list only stops it, as a click does.
    bool caught = scroll_press(a, now);
    struct hit h = hit_at(v);
    touch_begin(&ts->gesture, id, ux, uy, time, h, touch_swipeable(v, h, ux, uy));
    ts->since = now;
    plugins_serial(a, v->seat, serial);
    a->dirty = true;
    if (caught) {
        ts->gesture.phase = TOUCH_SPENT;
        return;
    }
    // The empty toolbar moves the window. Empty space elsewhere drags the page.
    if (h.action == TITLEBAR && uy < 78) {
        if (v->top && v->seat) xdg_toplevel_move(v->top, v->seat, serial);
        ts->gesture.phase = TOUCH_SPENT;
        return;
    }
    // Include page handles and timeline blocks as well as sliders.
    if (action_drags(h.action)) {
        action(v, h, serial);
        ts->gesture.phase = TOUCH_DRAG;
        return;
    }
    motion_button(a->motion, h, true, now);
    ring_timeout(a->ring, TOUCH_HOLD_MS, TOUCH_HOLD, false);
}
static void touch_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)t;
    struct view *v = d;
    struct app *a = v->a;
    struct touch_seat *ts = &v->touch;
    struct touch_gesture *g = &ts->gesture;
    struct screen_window *p = &v->screen.window;
    if (p->touching && id == p->finger) {
        p->x = wl_fixed_to_int(x);
        p->y = wl_fixed_to_int(y);
        return;
    }
    if (ts->popover == id + 1) {
        popover_pointer_motion(a->popover, wl_fixed_to_int(x), wl_fixed_to_int(y));
        return;
    }
    if (g->phase == TOUCH_IDLE || id != g->id) return;
    touch_at(v, x, y);
    if (g->phase == TOUCH_DRAG) {
        adjust_fader(v);
        return;
    }
    enum touch_phase before = g->phase;
    int by;
    touch_move(g, id, ui_coord(a, v->x), ui_coord(a, v->y), time, &by);
    double now = motion_ms();
    if (before == TOUCH_PRESS && g->phase != TOUCH_PRESS) {
        // Moving: neither a tap nor a hold any more.
        motion_button(a->motion, (struct hit){0}, false, now);
        ring_unwatch(a->ring, TOUCH_HOLD);
    }
    if (!by) return;
    // Whatever the finger first touched scrolls: lyrics, an open menu or the page.
    if (lyrics_ui_contains(a, (int)g->x0, (int)g->y0)) {
        lyrics_ui_wheel(by);
        a->dirty = true;
    } else if (a->controls->sheet != HIDDEN)
        sheet_scroll(a, by, false, now);
    else
        scroll_pixels(a, by, false, now);
}
static void touch_up(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
    (void)t;
    struct view *v = d;
    struct app *a = v->a;
    struct touch_seat *ts = &v->touch;
    if (v->screen.window.touching && id == v->screen.window.finger) {
        v->screen.window.touching = false;
        screen_button(a, false);
        return;
    }
    if (ts->popover == id + 1) {
        ts->popover = 0;
        popover_pointer_button(a->popover, BTN_LEFT, false);
        popover_pointer_leave(a->popover);
        return;
    }
    struct touch_gesture *g = &ts->gesture;
    if (g->phase == TOUCH_IDLE || id != g->id) return;
    struct hit target = g->target;
    bool lyrics = lyrics_ui_contains(a, (int)g->x0, (int)g->y0);
    double velocity, now = motion_ms();
    switch (touch_end(g, id, time, &velocity)) {
    case TOUCH_TAP: {
        // A click lands where the finger lifted, on the control it pressed.
        // Bare background is not a control: it never moves the window.
        struct hit h = hit_at(v);
        motion_button(a->motion, (struct hit){0}, false, now);
        if (target.action && target.action != TITLEBAR && h.action == target.action && h.data == target.data)
            action(v, h, serial);
        break;
    }
    case TOUCH_FLING:
        if (!lyrics) scroll_lift(a, velocity, now);
        break;
    case TOUCH_NEXT:
        player_action(a, NEXT, 0);
        break;
    case TOUCH_PREVIOUS:
        player_action(a, PREV, 0);
        break;
    case TOUCH_RELEASE:
        release_fader(v, true);
        break;
    default:
        break;
    }
    touch_done(v);
}
static void touch_frame(void *d, struct wl_touch *t) {
    (void)d;
    (void)t;
}
static void touch_cancelled(void *d, struct wl_touch *t) {
    (void)t;
    struct view *v = d;
    struct touch_seat *ts = &v->touch;
    if (v->screen.window.touching) {
        v->screen.window.touching = false;
        v->screen.window.pressed = NO_ACTION;
    }
    if (ts->popover) {
        ts->popover = 0;
        popover_pointer_leave(v->a->popover);
    }
    if (ts->gesture.phase == TOUCH_IDLE) return;
    // The compositor took the touch for a gesture of its own: undo, act on nothing.
    if (ts->gesture.phase == TOUCH_DRAG) release_fader(v, false);
    if (ts->gesture.phase == TOUCH_SCROLL) scroll_lift(v->a, 0, motion_ms());
    touch_cancel(&ts->gesture);
    touch_done(v);
}
static void touch_shape(void *d, struct wl_touch *t, int32_t id, wl_fixed_t major, wl_fixed_t minor) {
    (void)d, (void)t, (void)id, (void)major, (void)minor;
}
static void touch_orientation(void *d, struct wl_touch *t, int32_t id, wl_fixed_t orientation) {
    (void)d, (void)t, (void)id, (void)orientation;
}
static const struct wl_touch_listener touch_listen = {.down = touch_down,
                                                      .up = touch_up,
                                                      .motion = touch_motion,
                                                      .frame = touch_frame,
                                                      .cancel = touch_cancelled,
                                                      .shape = touch_shape,
                                                      .orientation = touch_orientation};
// A finger held still opens the menu a right click would.
static void touch_timer(struct view *v) {
    if (!v) return;
    struct app *a = v->a;
    struct touch_gesture *g = &v->touch.gesture;
    double now = motion_ms();
    if (!touch_hold(g, now - v->touch.since)) return;
    motion_button(a->motion, (struct hit){0}, false, now);
    struct hit h = g->target;
    if (h.action == ROW || h.action == SAVE_COPY || h.action == TRACK_MENU || h.action == FAVORITE)
        menu_track(a, h.data);
    a->dirty = true;
}
static void touch_capabilities(struct view *v, struct wl_seat *seat, uint32_t caps) {
    struct touch_seat *ts = &v->touch;
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !ts->device) {
        ts->device = wl_seat_get_touch(seat);
        wl_touch_add_listener(ts->device, &touch_listen, v);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && ts->device) {
        touch_cancelled(v, ts->device);
        wl_touch_release(ts->device);
        ts->device = NULL;
    }
}
static void touch_dispose(struct view *v) {
    if (v->touch.device) wl_touch_release(v->touch.device);
    v->touch.device = NULL;
}
// Offscreen --test: fingers on the laid-out window drive the same controls
// as the mouse. Returns false on the first thing that went wrong.
static struct hit touch_find(const struct app *a, enum action act) {
    for (int i = a->nhits - 1; i >= 0; i--)
        if (a->hits[i].action == act) return a->hits[i];
    return (struct hit){0};
}
static void touch_tap_at(struct view *v, int x, int y, uint32_t *ms) {
    touch_down(v, NULL, 1, *ms, NULL, 7, wl_fixed_from_int(x), wl_fixed_from_int(y));
    touch_up(v, NULL, 2, *ms += 60, 7);
}
static bool touch_check(struct app *a) {
    struct view v = {.a = a, .x = -1, .y = -1};
    uint32_t ms = 5000;
    a->scroller = &v.scroller;
    a->sheet_scroller = &v.sheet_scroller;
    a->motion = &v.motion;
    a->page = TOP;
    int total = a->tabs[TOP].n;
    a->tabs[TOP].n = CAP;
    a->tabs[TOP].first = 0;
    double volume = a->volume;
    bool ok = true;
    motion_begin(a->motion, motion_ms(), TOP, HIDDEN, false, false);
    compose(a);
    // Drag the list up 100 px: it follows less the slop and flings on.
    touch_down(&v, NULL, 1, ms, NULL, 7, wl_fixed_from_int(500), wl_fixed_from_int(420));
    ok &= v.touch.gesture.phase == TOUCH_PRESS && v.x == 500;
    for (int i = 1; i <= 20; i++)
        touch_motion(&v, NULL, ms += 8, 7, wl_fixed_from_int(500), wl_fixed_from_int(420 - 5 * i));
    ok &= v.touch.gesture.phase == TOUCH_SCROLL && fabs(v.scroller.position - 90) <= 1;
    touch_up(&v, NULL, 2, ms, 7);
    ok &= v.scroller.phase == SCROLL_FLING && v.x == -1 && v.touch.gesture.phase == TOUCH_IDLE;
    if (!ok) fprintf(stderr, "Touch: drag reached %.1f px\n", v.scroller.position);
    // A tap stops the fling without choosing the row under it.
    motion_begin(a->motion, motion_ms() + 30, TOP, HIDDEN, false, false);
    compose(a);
    int selected = a->tabs[TOP].selected;
    touch_tap_at(&v, 500, 420, &ms);
    ok &= v.scroller.phase != SCROLL_FLING && a->tabs[TOP].selected == selected && !a->have_song;
    // Held on a row: its menu opens, as with a right click.
    motion_begin(a->motion, motion_ms() + 60, TOP, HIDDEN, false, false);
    compose(a);
    struct hit row = touch_find(a, ROW);
    touch_down(&v, NULL, 1, ms, NULL, 7, wl_fixed_from_int(row.x + 30), wl_fixed_from_int(row.y + row.h / 2));
    v.touch.since -= TOUCH_HOLD_MS;
    touch_timer(&v);
    ok &= row.w && a->controls->sheet == TRACK;
    touch_up(&v, NULL, 2, ms += 600, 7);
    ok &= a->controls->sheet == TRACK; // lifting after the hold does nothing more
    open_menu(a, HIDDEN);
    if (!ok) fprintf(stderr, "Touch: tap or hold on a row failed\n");
    // A tap on a sidebar place navigates there.
    compose(a);
    struct hit tab = {0};
    for (int i = 0; i < a->nhits; i++)
        if (a->hits[i].action == TAB && a->hits[i].data != TOP && a->hits[i].data != SEARCH && !tab.w)
            tab = a->hits[i];
    touch_tap_at(&v, tab.x + tab.w / 2, tab.y + tab.h / 2, &ms);
    ok &= tab.w && (int)a->page == tab.data;
    navigate(a, TOP);
    // The volume follows a finger dragged along it.
    compose(a);
    struct hit fader = touch_find(a, VOLUME);
    touch_down(&v, NULL, 1, ms, NULL, 7, wl_fixed_from_int(fader.x), wl_fixed_from_int(fader.y + fader.h / 2));
    touch_motion(&v, NULL, ms += 16, 7, wl_fixed_from_int(fader.x + fader.w), wl_fixed_from_int(fader.y + 4));
    ok &= fader.w && v.touch.gesture.phase == TOUCH_DRAG && a->volume == 1;
    touch_up(&v, NULL, 2, ms += 16, 7);
    ok &= v.fader.action == NO_ACTION;
    if (!ok) fprintf(stderr, "Touch: tap on a place or volume drag failed\n");
    // Audio Studio and Preferences share this horizontal control. A drag
    // over the open Studio sheet must never move the list underneath.
    int level = a->controls->view.cider_vocal_level;
    open_menu(a, STUDIO);
    compose(a);
    struct hit karaoke = touch_find(a, PREF_SLIDER);
    ok &= karaoke.data == PR_CO_VOCAL_LEVEL && karaoke.w > 16;
    touch_down(&v, NULL, 1, ms, NULL, 7, wl_fixed_from_int(karaoke.x + 8),
               wl_fixed_from_int(karaoke.y + 10));
    touch_motion(&v, NULL, ms += 10, 7, wl_fixed_from_int(karaoke.x + karaoke.w),
                 wl_fixed_from_int(karaoke.y - 40));
    ok &= v.touch.gesture.phase == TOUCH_DRAG && a->controls->view.cider_vocal_level == 100;
    touch_up(&v, NULL, 2, ms += 10, 7);
    a->controls->view.cider_vocal_level = level;
    open_menu(a, HIDDEN);
    compose(a);
    if (!ok) fprintf(stderr, "Touch: Studio slider failed\n");
    // Sideways on the player bar is a swipe, not a scroll or a click.
    int deck = ui_coord(a, (int)(a->height / a->scale)) - 60;
    touch_down(&v, NULL, 1, ms, NULL, 7, wl_fixed_from_int(300), wl_fixed_from_int(deck));
    for (int i = 1; i <= 10; i++)
        touch_motion(&v, NULL, ms += 8, 7, wl_fixed_from_int(300 - 9 * i), wl_fixed_from_int(deck));
    ok &= v.touch.gesture.phase == TOUCH_SWIPE_X;
    touch_up(&v, NULL, 2, ms, 7);
    if (!ok) fprintf(stderr, "Touch: player swipe failed\n");
    ring_unwatch(a->ring, TOUCH_HOLD);
    player_action(a, VOLUME, volume);
    a->tabs[TOP].n = total;
    a->tabs[TOP].first = 0;
    a->scroller = a->sheet_scroller = NULL;
    a->motion = NULL;
    open_menu(a, HIDDEN);
    return ok;
}
