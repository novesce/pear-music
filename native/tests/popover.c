// SPDX-License-Identifier: GPL-3.0-only
// Offline unit tests for Wayland layer-shell tray popover geometry, anchors,
// hit-testing, pin/fallback behavior, volume steps, OS accent color RGB parsing, and motion covers.
#include "popover.h"
#include "desktop.h"
#include "motion_cover.h"
#include "app.h"
#include "controls.h"
#include "firefox.h"
#include "lyrics.h"
#include "media.h"
#include "theme.h"
#include "volume_step.h"
#include "wlr-layer-shell.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int mini_toggled, raised_count;
static enum action last_act;
static double last_val;

// Minimal stubs for popover/desktop/motion_cover external app callbacks.
struct art *cover(struct app *a, const struct song *s) { (void)a; (void)s; return NULL; }
void heart(struct app *a, const struct song *s) { (void)a; (void)s; }
bool firefox_save(struct firefox *f, const char *id, bool v) { (void)f; (void)id; (void)v; return true; }
void firefox_motion_covers(struct firefox *f, bool on) { (void)f; (void)on; }
const struct ff_state *firefox_state(struct firefox *f) { (void)f; return NULL; }
void player_action(struct app *a, enum action act, double val) {
    (void)a; last_act = act; last_val = val;
}
void command(struct app *a, int id) {
    (void)a;
    if (id == CMD_MINI) mini_toggled++;
}
void pear_window_raise(struct app *a) { (void)a; raised_count++; }
bool pear_window_hidden(const struct app *a) { (void)a; return true; }
bool song_id(const char *s) { return s && s[0] >= '1' && s[0] <= '9'; }
void add_local(struct app *a, const char *p) { (void)a; (void)p; }
bool lyrics_load(struct app *a, const char *p) { (void)a; (void)p; return false; }
void controls_import(struct app *a, const char *p) { (void)a; (void)p; }
void controls_export(struct app *a, const char *p) { (void)a; (void)p; }
void theme_apply(struct app *a) { (void)a; }

static void center(const struct popover_rect *r, int *cx, int *cy) {
    *cx = r->x + r->w / 2;
    *cy = r->y + r->h / 2;
}

static bool rect_in_bounds(const struct popover_rect *r, int w, int h) {
    return r->w > 0 && r->h > 0 && r->x >= 0 && r->y >= 0 && r->x + r->w <= w && r->y + r->h <= h;
}

static void test_volume_steps(void) {
    // Missing or invalid settings use the default 5% step.
    struct app a = {.volume = 0.5};
    struct controls c = {0};
    assert(step_volume(&a, -1) && fabs(last_val - 0.45) < 1e-9);
    a.controls = &c;
    assert(step_volume(&a, 1) && fabs(last_val - 0.55) < 1e-9);
    c.view.volume_step = 21;
    assert(step_volume(&a, -1) && fabs(last_val - 0.45) < 1e-9);

    // Read each preference change immediately. Only the sign of a wheel delta matters.
    a.volume = 0.37;
    const int steps[] = {2, 5, 10, 1, 7, 20};
    for (size_t i = 0; i < LEN(steps); i++) {
        c.view.volume_step = steps[i];
        assert(step_volume(&a, 120));
        assert(last_act == VOLUME && fabs(last_val - (37 + steps[i]) / 100.0) < 1e-9);
        assert(step_volume(&a, -0.125));
        assert(last_act == VOLUME && fabs(last_val - (37 - steps[i]) / 100.0) < 1e-9);
    }
    a.volume = 0.99;
    assert(step_volume(&a, 1) && last_val == 1);
    a.volume = 0.01;
    assert(step_volume(&a, -1) && last_val == 0);
    last_act = NO_ACTION;
    assert(!step_volume(&a, 0) && last_act == NO_ACTION);
}

int main(void) {
    // 1. Popover layout geometry & bounds.
    struct popover_layout l;
    popover_compute_layout(&l, POPOVER_W, POPOVER_H);
    assert(l.w == 320 && l.h == 440);
    const struct popover_rect *all[] = {
        &l.pin, &l.open_main, &l.close_btn, &l.title, &l.artist, &l.love, &l.add_lib,
        &l.elapsed, &l.seek_bar, &l.remaining, &l.shuffle, &l.prev, &l.play, &l.next,
        &l.repeat, &l.volume_btn, &l.volume_slider
    };
    for (size_t i = 0; i < LEN(all); i++) assert(rect_in_bounds(all[i], POPOVER_W, POPOVER_H));

    // 2. Hit-testing every interactive control at its center + empty background.
    const struct {
        const struct popover_rect *r;
        enum popover_hit expected;
    } hits[] = {
        {&l.pin, POP_HIT_PIN},
        {&l.open_main, POP_HIT_OPEN_MAIN},
        {&l.close_btn, POP_HIT_CLOSE},
        {&l.love, POP_HIT_LOVE},
        {&l.add_lib, POP_HIT_ADD_LIB},
        {&l.seek_bar, POP_HIT_SEEK},
        {&l.shuffle, POP_HIT_SHUFFLE},
        {&l.prev, POP_HIT_PREV},
        {&l.play, POP_HIT_PLAY},
        {&l.next, POP_HIT_NEXT},
        {&l.repeat, POP_HIT_REPEAT},
        {&l.volume_btn, POP_HIT_VOLUME_BTN},
        {&l.volume_slider, POP_HIT_VOLUME_SLIDER},
    };
    for (size_t i = 0; i < LEN(hits); i++) {
        int cx, cy;
        center(hits[i].r, &cx, &cy);
        assert(popover_hit_test(&l, cx, cy) == hits[i].expected);
    }
    assert(popover_hit_test(&l, 4, 4) == POP_HIT_NONE);
    assert(popover_hit_test(&l, 160, 120) == POP_HIT_NONE);

    // 3. Slider fraction clamping and tray/popover volume steps.
    assert(fabs(popover_slider_fraction(&l.seek_bar, l.seek_bar.x - 10) - 0.0) < 1e-9);
    assert(fabs(popover_slider_fraction(&l.seek_bar, l.seek_bar.x + l.seek_bar.w + 10) - 1.0) < 1e-9);
    double mid = popover_slider_fraction(&l.seek_bar, l.seek_bar.x + l.seek_bar.w / 2);
    assert(mid > 0.48 && mid < 0.52);
    test_volume_steps();

    // 4. Anchor bitmasks, margins, and name round-trip.
    assert(popover_anchor_bits(POPOVER_TOP_RIGHT) ==
           (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT));
    assert(popover_anchor_bits(POPOVER_TOP_LEFT) ==
           (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT));
    assert(popover_anchor_bits(POPOVER_BOTTOM_RIGHT) ==
           (ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT));
    assert(popover_anchor_bits(POPOVER_BOTTOM_LEFT) ==
           (ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT));

    int top, right, bottom, left;
    popover_anchor_margins(POPOVER_BOTTOM_LEFT, 12, &top, &right, &bottom, &left);
    assert(top == 0 && right == 0 && bottom == 12 && left == 12);
    popover_anchor_margins(POPOVER_TOP_RIGHT, 12, &top, &right, &bottom, &left);
    assert(top == 12 && right == 12 && bottom == 0 && left == 0);

    for (int a_i = 0; a_i < 4; a_i++) {
        const char *name = popover_anchor_name((enum popover_anchor)a_i);
        assert((int)popover_anchor_from_name(name) == a_i);
    }
    assert(popover_anchor_from_name("unknown") == POPOVER_TOP_RIGHT);

    // 5. Pin state + graceful fallback to CMD_MINI when compositor lacks layer-shell.
    struct app a = {0};
    struct controls c = {0};
    a.controls = &c;
    struct popover *p = popover_open(&a);
    assert(p && !popover_available(p) && !popover_visible(p) && !popover_pinned(p));
    popover_set_pinned(p, true);
    assert(popover_pinned(p));
    popover_set_pinned(p, false);
    assert(!popover_pinned(p));
    popover_toggle(p);
    assert(mini_toggled == 1 && raised_count == 1 && !popover_visible(p));
    popover_close(p);

    // 6. OS accent color RGB (ddd) portal parsing.
    uint32_t argb = 0;
    assert(desktop_parse_accent_rgb(1.0, 0.0, 0.5, &argb));
    assert(argb == 0xffff0080u);
    assert(desktop_parse_accent_rgb(0.0, 0.0, 0.0, &argb) && argb == 0xff000000u);
    assert(desktop_parse_accent_rgb(0.8509804, 0.2627451, 0.2117647, &argb) && argb == 0xffd94336u);
    assert(!desktop_parse_accent_rgb(-0.01, 0.5, 0.5, &argb));
    assert(!desktop_parse_accent_rgb(0.5, 1.01, 0.5, &argb));
    assert(!desktop_parse_accent_rgb(NAN, 0.5, 0.5, &argb));
    assert(!desktop_parse_accent_rgb(0.5, 0.5, 0.5, NULL));

    // 7. Motion covers URL validation, reduced-motion gating, and Ken Burns curve.
    assert(motion_cover_url_valid("https://mvod.itunes.apple.com/itunes-assets/motion.m3u8"));
    assert(motion_cover_url_valid("https://is1-ssl.mzstatic.com/image/thumb/motion.mp4"));
    assert(!motion_cover_url_valid("http://is1-ssl.mzstatic.com/insecure.mp4"));
    assert(!motion_cover_url_valid("https://evil.example.com/motion.mp4"));
    assert(!motion_cover_url_valid("https://mzstatic.com.evil.com/motion.mp4"));
    assert(!motion_cover_url_valid("https://is1.mzstatic.com/bad url.mp4"));
    assert(motion_cover_active_allowed(true, false, true, true));
    assert(!motion_cover_active_allowed(true, true, true, true));   // reducedMotion disables
    assert(!motion_cover_active_allowed(true, false, false, true)); // unfocused pauses
    assert(!motion_cover_active_allowed(true, false, true, false)); // paused playback pauses
    assert(!motion_cover_active_allowed(false, false, true, true)); // setting off disables

    float sc = 0, ox = 0, oy = 0;
    motion_cover_ken_burns(2.5, &sc, &ox, &oy);
    assert(sc >= 1.0f && sc <= 1.06f && fabsf(ox) <= 0.02f && fabsf(oy) <= 0.02f);

    puts("Popover layout/anchor/hit-testing/pin-fallback, volume steps, OS accent parsing, and motion covers passed.");
    return 0;
}
