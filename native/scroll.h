// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controls.h"
#include "motion.h"
#include "pages.h"
#include <time.h>

// Keep the model in song indices, but paint and hit-test the same pixel offset.
// A Discover header has a different height from a song. Zero means no header.
// A glide eases the view to `target`: wheel notches, keys and content
// changes. Fingers on a touchpad track 1:1, and lifting them hands their
// velocity to a fling, or to a spring past either end of a page.
enum scroll_phase { SCROLL_GLIDE, SCROLL_TRACK, SCROLL_FLING, SCROLL_SPRING };
struct scroll_motion {
    enum page page;
    int limit, header, stride, model, target;
    double position, velocity; // velocity in pixels per second
    double at; // monotonic milliseconds, fractional
    int sheet, count, cursor; // menus only: which sheet, its rows and highlight
    enum scroll_phase phase;
    double raw;          // finger position before the resistance past an end
    double from, speed;  // fling or spring origin and velocity at `start`
    double start, goal;  // milliseconds; where a spring comes to rest
    double decay;        // fling time constant, milliseconds
    double edge;         // resistance length: the height of the view
    double px;           // device pixels per pixel, for the settle rule
    bool elastic;        // pages stretch past their ends; menus stop there
};

// Touchpad momentum as in UIScrollView: a fling slows by 0.998 a millisecond
// on pages, 0.990 in menus, and so comes to rest v × 0.5 s (v × 0.1 s) on.
// A critically damped spring with a 0.4 s response returns a page from past
// an end and settles the Discover banner open or closed.
static const double SCROLL_DECAY_PAGE = 499.5, SCROLL_DECAY_MENU = 99.5; // -1 / ln(rate)
static const double SCROLL_OMEGA = 15.707963, SCROLL_RESIST = .55;
enum { SCROLL_FLING_MIN = 120, SCROLL_FLING_MAX = 8000 }; // pixels per second

// Finger motion over the last 100 ms, timed by the compositor in whole
// milliseconds: the time each motion happened, not when it was read, since
// events arrive in batches. A weighted least-squares slope of the distance
// covered, newer samples counting more (e^(-age / 50 ms)), gives the velocity
// at the lift. Fingers that paused for 40 ms before lifting do not fling.
enum { SCROLL_SAMPLES = 32 };
struct scroll_history {
    struct { uint32_t ms; float dy; } at[SCROLL_SAMPLES];
    unsigned n, head;
};
static inline void scroll_sample(struct scroll_history *h, uint32_t ms, double dy) {
    h->at[h->head].ms = ms;
    h->at[h->head].dy = (float)dy;
    h->head = (h->head + 1) % SCROLL_SAMPLES;
    if (h->n < SCROLL_SAMPLES) h->n++;
}
static inline double scroll_velocity(const struct scroll_history *h, uint32_t stop) {
    double sw = 0, st = 0, sx = 0, stt = 0, stx = 0, x = 0, newest = 1e9, oldest = -1;
    int used = 0;
    for (unsigned i = 0; i < h->n; i++) {
        unsigned k = (h->head + SCROLL_SAMPLES - h->n + i) % SCROLL_SAMPLES;
        double age = (double)(int32_t)(stop - h->at[k].ms);
        x += h->at[k].dy;
        if (age > 100 || age < -5) continue;
        if (age < 0) age = 0;
        double w = exp(-age / 50);
        sw += w;
        st -= w * age;
        sx += w * x;
        stt += w * age * age;
        stx -= w * age * x;
        used++;
        newest = fmin(newest, age);
        oldest = fmax(oldest, age);
    }
    if (used < 3 || newest > 40 || oldest - newest < 12) return 0;
    double spread = stt - st * st / sw;
    if (spread <= 0) return 0;
    double v = (stx - st * sx / sw) / spread * 1000;
    return fmax(-SCROLL_FLING_MAX, fmin(SCROLL_FLING_MAX, v));
}

// Resistance past an end: f(x) = x·d·c / (d + c·|x|) approaches d.
static inline double scroll_rubber(double x, double d) {
    return x * d * SCROLL_RESIST / (d + SCROLL_RESIST * fabs(x));
}
static inline double scroll_unrubber(double y, double d) {
    double a = fmin(fabs(y), d * .999);
    return copysign(a * d / (SCROLL_RESIST * (d - a)), y);
}
static inline double scroll_shown(const struct scroll_motion *s, double raw) {
    if (!s->elastic) return raw < 0 ? 0 : raw > s->limit ? s->limit : raw;
    if (raw < 0) return -scroll_rubber(-raw, s->edge);
    if (raw > s->limit) return s->limit + scroll_rubber(raw - s->limit, s->edge);
    return raw;
}
// At rest once the next frame would move less than a quarter of a device
// pixel at 120 Hz, and it is within a quarter pixel of where it stops.
static inline bool scroll_still(const struct scroll_motion *s, double error, double velocity) {
    double px = s->px > 0 ? s->px : 1;
    return fabs(error) * px < .25 && fabs(velocity) * px < 30;
}
static inline void scroll_rest(struct scroll_motion *s) {
    s->phase = SCROLL_GLIDE;
    s->velocity = 0;
    double p = s->position < 0 ? 0 : s->position > s->limit ? s->limit : s->position;
    s->target = (int)lround(p);
    if (lround(s->position) == s->target) s->position = s->target; // drawn the same
}
// Fling and spring positions are exact functions of time since `start`, so
// every refresh rate traces the same path.
static inline void scroll_momentum(struct scroll_motion *s, double now) {
    double t = now > s->start ? now - s->start : 0;
    if (s->phase == SCROLL_FLING) {
        double total = s->speed * s->decay * .001, bound = s->speed > 0 ? s->limit : 0;
        double room = bound - s->from, cross = -1;
        if (fabs(total) > fabs(room) && room * s->speed >= 0) cross = -s->decay * log(1 - room / total);
        if (cross < 0 || t < cross) {
            double k = exp(-t / s->decay);
            s->position = s->from + total * (1 - k);
            s->velocity = s->speed * k;
            if (scroll_still(s, 0, s->velocity)) scroll_rest(s);
            return;
        }
        if (!s->elastic) {
            s->position = bound;
            scroll_rest(s);
            return;
        }
        // Into the end: the spring takes the velocity, limited so the page
        // overshoots at most 15% of the view (peak v / (ω·e)).
        double v = s->speed * exp(-cross / s->decay), cap = .15 * s->edge * SCROLL_OMEGA * M_E;
        s->phase = SCROLL_SPRING;
        s->from = s->goal = bound;
        s->speed = v > cap ? cap : v < -cap ? -cap : v;
        s->start += cross;
        t -= cross;
    }
    double w = SCROLL_OMEGA, ts = t * .001, e0 = s->from - s->goal;
    double c = s->speed + w * e0, k = exp(-w * ts);
    double e = (e0 + c * ts) * k, v = (s->speed - w * c * ts) * k;
    s->position = s->goal + e;
    s->velocity = v;
    if (scroll_still(s, e, v)) {
        s->position = s->goal;
        scroll_rest(s);
    }
}
static inline int *scroll_model(struct app *a) {
    if (a->page == CATALOG && a->pages && a->pages->section_view) return &a->pages->scroll;
    return a->page == PREFS_PAGE ? &a->controls->view.scroll : &a->tabs[a->page].first;
}

static inline int scroll_origin(int model, int header, int stride, int limit) {
    int px = model <= 0 ? 0 : header + (model - 1) * stride;
    return px > limit ? limit : px;
}

// Exact critically damped step. Advancing by elapsed time keeps the same
// response at different refresh rates and across a missed presentation.
static inline void scroll_advance(struct scroll_motion *s, double now) {
    if (now <= s->at) return;
    if (s->phase != SCROLL_GLIDE) {
        if (s->phase != SCROLL_TRACK) scroll_momentum(s, now);
        s->at = now;
        return;
    }
    double dt = (now - s->at) * .001;
    s->at = now;
    double error = s->position - s->target;
    if (!error) return;
    const double omega = 48;
    double decay = exp(-omega * dt), c = s->velocity + omega * error;
    double left = (error + c * dt) * decay, velocity = (s->velocity - omega * c * dt) * decay;
    if (left * error <= 0 || scroll_still(s, left, velocity)) {
        s->position = s->target;
        s->velocity = 0;
    } else {
        s->position = s->target + left;
        s->velocity = velocity;
    }
}
// Momentum moves the row model with the view, so keys and loading continue
// from where the page is drawn.
static inline void scroll_follow(struct scroll_motion *s, int *model) {
    double p = s->position < 0 ? 0 : s->position > s->limit ? s->limit : s->position;
    s->target = (int)lround(p);
    s->model = *model = s->target < s->header ? 0 : 1 + (s->target - s->header) / s->stride;
}
// A wheel notch or key takes over from fingers or momentum where it is drawn.
static inline void scroll_halt(struct scroll_motion *s, double now) {
    if (s->phase == SCROLL_GLIDE) return;
    bool fingers = s->phase == SCROLL_TRACK;
    if (!fingers) scroll_momentum(s, now);
    if (s->phase == SCROLL_GLIDE) return; // the momentum just came to rest
    s->phase = SCROLL_GLIDE;
    s->at = now;
    if (fingers) s->velocity = 0;
    double p = s->position < 0 ? 0 : s->position > s->limit ? s->limit : s->position;
    s->target = (int)lround(p);
}

// Device pixels per pixel and the height of the view, for the settle rule
// and the resistance past an end. Short pages that fit do not stretch.
static inline void scroll_view(const struct app *a, struct scroll_motion *s) {
    double zoom = a->controls->view.zoom > 0 ? a->controls->view.zoom * .01 : 1;
    double scale = a->scale > 0 ? a->scale : 1;
    s->px = scale * zoom;
    s->edge = fmax(240, a->height / scale / zoom - 218);
    s->elastic = s->limit > 0;
}
static inline bool scroll_moving(const struct scroll_motion *s) {
    return s->phase == SCROLL_FLING || s->phase == SCROLL_SPRING ||
           (s->phase == SCROLL_GLIDE && s->position != s->target);
}

// The renderer supplies the actual viewport after measuring it. Keyboard
// navigation, dragging the scrollbar and content replacement can all change
// the model outside the pointer path and take precedence over an old glide.
// Past either end of a page the offset is below 0 or above `limit`.
static inline int scroll_offset(struct app *a, int limit, int header, int stride) {
    struct scroll_motion *s = a->scroller;
    if (!header) header = stride;
    int model = *scroll_model(a);
    int px = scroll_origin(model, header, stride, limit);
    if (!s || !a->motion) return px;
    if (s->page == a->page && s->model == model && s->header == header && s->stride == stride &&
        s->limit != limit) {
        // Rows streaming in or a section opening only moves the end. Keep the
        // pixel target and any glide instead of snapping to a row boundary.
        // A fling keeps its path; past the new end the spring takes over.
        s->limit = limit;
        if (s->target > limit) s->target = limit;
        if (s->phase == SCROLL_GLIDE && s->position > limit) s->position = limit;
        int fits = s->target < header ? 0 : 1 + (s->target - header) / stride;
        if (fits != model) s->model = *scroll_model(a) = model = fits;
    }
    if (s->page != a->page || s->model != model || s->header != header ||
        s->stride != stride || s->limit != limit) {
        *s = (struct scroll_motion){.page = a->page, .model = model, .stride = stride,
                                    .header = header, .limit = limit, .target = px, .position = px};
    }
    scroll_view(a, s);
    if (a->controls->view.reduce_motion || a->controls->sheet != HIDDEN) {
        s->phase = SCROLL_GLIDE;
        s->position = s->target;
        s->velocity = 0;
    } else {
        enum scroll_phase before = s->phase;
        scroll_advance(s, a->motion->now);
        if (before != SCROLL_GLIDE) scroll_follow(s, scroll_model(a));
        if (scroll_moving(s)) a->motion->next = true;
    }
    return (int)lround(s->position);
}

// Move a scroller's target by pixels and keep its row model in step. The
// glide continues from where it is drawn now; reversing it stops dead.
static inline void scroll_move(struct scroll_motion *s, struct motion *m, int *model, int by,
                               bool immediate, double now) {
    scroll_halt(s, now);
    int target = s->target + by;
    target = target < 0 ? 0 : target > s->limit ? s->limit : target;
    if (target == s->target) return;
    if (s->position != s->target) scroll_advance(s, now);
    if (immediate || (target - s->position) * s->velocity < 0) s->velocity = 0;
    if (immediate) s->position = target;
    s->at = now;
    s->target = target;
    s->model = *model = target < s->header ? 0 : 1 + (target - s->header) / s->stride;
    // No extra timer, audio notification or browser poll. The next Wayland
    // callback presents all input accepted while the GPU was busy.
    if (m) m->next = true;
}

// Fingers move the view 1:1, also out of a fling or spring where it is
// drawn. Past an end of a page the view follows with growing resistance.
static inline void scroll_track(struct scroll_motion *s, struct motion *m, int *model, int by,
                                bool reduced, double now) {
    if (s->phase != SCROLL_TRACK) {
        if (s->phase != SCROLL_GLIDE) scroll_momentum(s, now);
        double p = s->position;
        // A wheel glide jumps to its target, as a finger always did.
        if (s->phase == SCROLL_GLIDE) p = s->target;
        s->raw = !s->elastic ? p
                 : p < 0      ? -scroll_unrubber(-p, s->edge)
                 : p > s->limit ? s->limit + scroll_unrubber(p - s->limit, s->edge)
                                : p;
        s->phase = SCROLL_TRACK;
        s->velocity = 0;
    }
    s->raw += by;
    if (!s->elastic || reduced) s->raw = s->raw < 0 ? 0 : s->raw > s->limit ? s->limit : s->raw;
    s->position = scroll_shown(s, s->raw);
    s->at = now;
    double p = s->raw < 0 ? 0 : s->raw > s->limit ? s->limit : s->raw;
    s->target = (int)lround(p);
    s->model = *model = s->target < s->header ? 0 : 1 + (s->target - s->header) / s->stride;
    if (m) m->next = true;
}

// Fingers lifted with `velocity` pixels per second. Past an end the view
// springs back; inside the Discover banner it settles open or collapsed by
// where the fling would rest; otherwise a fast lift flings.
static inline void scroll_release(struct scroll_motion *s, struct motion *m, int *model,
                                  double velocity, double decay, bool reduced, double now) {
    if (s->phase != SCROLL_TRACK) return;
    velocity = fmax(-SCROLL_FLING_MAX, fmin(SCROLL_FLING_MAX, velocity));
    double p = s->position;
    s->from = p;
    s->start = s->at = now;
    s->decay = decay;
    if (reduced) {
        scroll_rest(s);
        return;
    }
    if (p < 0 || p > s->limit) {
        // The view moved at f'(x) of the fingers' speed: d²c / (d + c·x)².
        double over = p < 0 ? -s->raw : s->raw - s->limit, d = s->edge;
        double slope = SCROLL_RESIST * d * d / ((d + SCROLL_RESIST * over) * (d + SCROLL_RESIST * over));
        s->goal = p < 0 ? 0 : s->limit;
        s->speed = velocity * slope;
        s->phase = SCROLL_SPRING;
    } else {
        double rest = p + velocity * decay * .001;
        bool banner = s->header != s->stride && s->header > 0 && s->header <= s->limit;
        if (banner && rest > 0 && rest < s->header) {
            s->goal = rest < s->header * .5 ? 0 : s->header;
            s->speed = velocity;
            s->phase = SCROLL_SPRING;
        } else if (fabs(velocity) >= SCROLL_FLING_MIN) {
            s->speed = velocity;
            s->phase = SCROLL_FLING;
        } else {
            scroll_rest(s);
            s->model = *model = s->target < s->header ? 0 : 1 + (s->target - s->header) / s->stride;
            return;
        }
    }
    if (m) m->next = true;
}

// A press while the view coasts only stops it, like a touch on iOS. Return
// whether it was moving fast enough that the press should do nothing else.
// A spring settling past an end or inside the banner carries on.
static inline bool scroll_catch(struct scroll_motion *s, int *model, double now) {
    if (s->phase != SCROLL_FLING && s->phase != SCROLL_SPRING) return false;
    scroll_momentum(s, now);
    bool fast = fabs(s->velocity) > 30;
    if (s->phase == SCROLL_FLING) {
        s->at = now;
        scroll_rest(s);
        s->model = *model = s->target < s->header ? 0 : 1 + (s->target - s->header) / s->stride;
    }
    return fast;
}

static inline void scroll_pixels(struct app *a, int by, bool wheel, double now) {
    struct scroll_motion *s = a->scroller;
    if (!s || s->page != a->page || !s->stride || a->mini) return;
    int *model = scroll_model(a);
    if (s->model != *model) return; // Wait for a pending layout after navigation.
    bool reduced = a->controls->view.reduce_motion;
    if (wheel)
        scroll_move(s, a->motion, model, by, reduced, now);
    else
        scroll_track(s, a->motion, model, by, reduced, now);
}

// Monotonic milliseconds, the clock input and frame times share. Keep the
// fraction: at 120 Hz whole milliseconds misplace a glide by up to 8%.
static inline double scroll_clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

// Arrow keys, Page Up/Down and Home/End glide to a new row model the way a
// wheel notch does. False means the caller should set the model directly:
// no laid-out scroller for this page yet, reduced motion, or nothing moves.
static inline bool scroll_glide_to(struct app *a, int model, double now) {
    struct scroll_motion *s = a->scroller;
    int *current = scroll_model(a);
    if (!s || !a->motion || a->mini || s->page != a->page || s->model != *current || !s->stride ||
        a->controls->view.reduce_motion || a->controls->sheet != HIDDEN)
        return false;
    int px = scroll_origin(model, s->header, s->stride, s->limit);
    if (px == s->target) return false;
    scroll_move(s, a->motion, current, px - s->target, false, now);
    return true;
}

// Menus (Commands, Music tools, shortcuts, outputs and the other sheets)
// scroll their rows in pixels like pages do. Scrolling moves the view, not
// the keyboard highlight. Arrow keys still move the highlight, and the view
// glides to keep it visible. A sheet opened afresh starts at its top.
static inline int sheet_offset(struct app *a, int count, int shown, int row) {
    struct scroll_motion *s = a->sheet_scroller;
    struct controls *c = a->controls;
    int limit = count > shown ? (count - shown) * row : 0;
    int top = c->top < 0 ? 0 : c->top;
    int px = top * row > limit ? limit : top * row;
    if (!s || !a->motion) return px;
    if (s->sheet != (int)c->sheet || s->count != count || s->stride != row || s->limit != limit) {
        *s = (struct scroll_motion){.page = a->page, .sheet = (int)c->sheet, .count = count,
                                    .cursor = c->cursor, .stride = row, .header = row,
                                    .limit = limit, .model = top, .target = px, .position = px};
    } else if (s->model != top || s->cursor != c->cursor) {
        // The highlight moved. Glide to the row the keys asked for, and to
        // the whole highlighted row if a pixel scroll left it partly hidden.
        int target = s->model != top ? px : s->target;
        int above = c->cursor * row, below = above + row - shown * row;
        if (s->cursor != c->cursor && target > above) target = above;
        if (s->cursor != c->cursor && target < below) target = below;
        target = target < 0 ? 0 : target > limit ? limit : target;
        scroll_halt(s, a->motion->now); // keys take over from fingers and momentum
        if (s->position == s->target) {
            s->velocity = 0;
            s->at = a->motion->now; // a glide from rest starts now, not at the last input
        }
        s->cursor = c->cursor;
        s->target = target;
        s->model = c->top = target / row;
    }
    s->px = a->scale > 0 ? a->scale * (c->view.zoom > 0 ? c->view.zoom * .01 : 1) : 1;
    if (a->controls->view.reduce_motion) {
        s->phase = SCROLL_GLIDE;
        s->position = s->target;
        s->velocity = 0;
    } else {
        enum scroll_phase before = s->phase;
        scroll_advance(s, a->motion->now);
        if (before != SCROLL_GLIDE) scroll_follow(s, &c->top);
        if (scroll_moving(s)) a->motion->next = true;
    }
    return (int)lround(s->position);
}

// Forget the menu position once no sheet is showing.
static inline void sheet_closed(struct app *a) {
    if (a->sheet_scroller) a->sheet_scroller->sheet = HIDDEN;
}

static inline void sheet_scroll(struct app *a, int by, bool wheel, double now) {
    struct scroll_motion *s = a->sheet_scroller;
    struct controls *c = a->controls;
    if (!s || c->sheet == HIDDEN || s->sheet != (int)c->sheet || !s->stride) return;
    if (s->model != c->top) return; // The highlight moved; wait for the next layout.
    if (wheel)
        scroll_move(s, a->motion, &c->top, by, c->view.reduce_motion, now);
    else
        scroll_track(s, a->motion, &c->top, by, c->view.reduce_motion, now);
}

// The scroller under the pointer: the open menu's, or the page's.
static inline struct scroll_motion *scroll_active(struct app *a, int **model) {
    struct controls *c = a->controls;
    bool menu = c->sheet != HIDDEN;
    struct scroll_motion *s = menu ? a->sheet_scroller : a->scroller;
    if (!s || !a->motion || !s->stride || a->mini) return NULL;
    if (menu ? s->sheet != (int)c->sheet || s->model != c->top
             : s->page != a->page || s->model != *scroll_model(a))
        return NULL;
    *model = menu ? &c->top : scroll_model(a);
    return s;
}
// Fingers resting on the touchpad hold a coasting view where it is drawn.
static inline void scroll_hold(struct app *a, double now) {
    int *model;
    struct scroll_motion *s = scroll_active(a, &model);
    if (s && (s->phase == SCROLL_FLING || s->phase == SCROLL_SPRING))
        scroll_track(s, a->motion, model, 0, a->controls->view.reduce_motion, now);
}
static inline void scroll_lift(struct app *a, double velocity, double now) {
    int *model;
    struct scroll_motion *s = scroll_active(a, &model);
    if (s)
        scroll_release(s, a->motion, model, velocity,
                       a->controls->sheet != HIDDEN ? SCROLL_DECAY_MENU : SCROLL_DECAY_PAGE,
                       a->controls->view.reduce_motion, now);
}
static inline bool scroll_press(struct app *a, double now) {
    int *model;
    struct scroll_motion *s = scroll_active(a, &model);
    return s && scroll_catch(s, model, now);
}
