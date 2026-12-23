// SPDX-License-Identifier: GPL-3.0-only
#include "spicy_lyrics.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int approx(double a, double b, double eps) { return fabs(a - b) <= eps; }

static void test_spring(void) {
    // Critically damped (d == 1): converges monotonically without overshoot.
    struct sl_spring s;
    sl_spring_init(&s, 0.0, 1.0, 1.0, 100.0);
    double prev = 0.0;
    for (int i = 0; i < 60; i++) {
        double p = sl_spring_step(&s, 1.0 / 60.0);
        assert(p >= prev - 1e-9);
        assert(p <= 100.0 + 1e-6);
        prev = p;
    }
    // Exact analytical value for 1 Hz critically damped at t=1s: 1 - (1 + 2*pi)*exp(-2*pi) ~= 0.9864.
    assert(approx(s.p, 100.0 * (1.0 - (1.0 + 2.0 * 3.14159265358979323846) * exp(-2.0 * 3.14159265358979323846)), 0.05));

    // Step further to sleep.
    for (int i = 0; i < 300; i++) sl_spring_step(&s, 1.0 / 60.0);
    assert(sl_spring_can_sleep(&s));

    // Underdamped (d < 1): overshoots goal then settles.
    sl_spring_init(&s, 0.0, 1.45, 0.52, 1.0);
    double max_p = 0.0;
    for (int i = 0; i < 120; i++) {
        double p = sl_spring_step(&s, 1.0 / 120.0);
        if (p > max_p) max_p = p;
    }
    assert(max_p > 1.05);
    assert(approx(s.p, 1.0, 0.05));

    // Near-critical underdamped Taylor fallback (c <= EPS).
    sl_spring_init(&s, 0.0, 1.0, 1.0 - 1e-12, 1.0);
    double p_near = sl_spring_step(&s, 0.1);
    assert(isfinite(p_near) && p_near > 0.0 && p_near < 1.0);

    // Overdamped (d > 1): converges without overshoot.
    sl_spring_init(&s, 0.0, 1.0, 2.0, 1.0);
    for (int i = 0; i < 240; i++) {
        double p = sl_spring_step(&s, 1.0 / 60.0);
        assert(p >= 0.0 && p <= 1.0 + 1e-9);
    }
    assert(approx(s.p, 1.0, 0.01));

    // SetGoal(replace_position=true) resets velocity.
    sl_spring_set_goal(&s, 42.0, true);
    assert(s.p == 42.0 && s.g == 42.0 && s.v == 0.0);
    assert(sl_spring_can_sleep(&s));
}

static void test_splines_and_bezier(void) {
    struct sl_spline sp;
    sl_spline_init(&sp, 3, (const double[]){0.0, 0.7, 1.0}, (const double[]){0.95, 1.04, 1.0});
    assert(approx(sl_spline_at(&sp, 0.0), 0.95, 1e-9));
    assert(approx(sl_spline_at(&sp, 0.7), 1.04, 1e-9));
    assert(approx(sl_spline_at(&sp, 1.0), 1.0, 1e-9));
    assert(sl_spline_at(&sp, -1.0) == 0.95);
    assert(sl_spline_at(&sp, 2.0) == 1.0);

    assert(approx(sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, 0.0), 0.0, 1e-9));
    assert(approx(sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, 1.0), 1.0, 1e-9));
    assert(sl_cubic_bezier(0.22, 1.0, 0.36, 1.0, 0.25) > 0.5);
    assert(approx(sl_ease_sin_out(0.0), 0.0, 1e-9));
    assert(approx(sl_ease_sin_out(1.0), 1.0, 1e-9));
}

static void test_clock_sync(void) {
    struct sl_clock c;
    sl_clock_reset(&c);

    // Deterministic bypass returns raw position clamped, no +100ms lead.
    double det = sl_clock_progress(&c, 1, 5000.0, 100000.0, 180000.0, 0.0, 1.0, true, true);
    assert(approx(det, 5000.0, 1e-9));

    // NTP midpoint check.
    assert(approx(sl_midpoint_ms(1000.0, 1040.0), 1020.0, 1e-9));

    // Playing adds +100ms lead and advances strictly with wall clock.
    sl_clock_sample(&c, 1, 10000.0, 1000.0, NAN, true);
    double p0 = sl_clock_progress(&c, 1, 10000.0, 1000.0, 180000.0, 0.0, 1.0, true, false);
    assert(approx(p0, 10100.0, 1e-6));

    // Held anchor: identical raw position while playing still extrapolates forward!
    sl_clock_sample(&c, 1, 10000.0, 1200.0, NAN, true);
    double p1 = sl_clock_progress(&c, 1, 10000.0, 1250.0, 180000.0, 0.0, 1.0, true, false);
    assert(approx(p1, 10350.0, 1e-2));

    // Jitter resync: small 200ms error pulls smoothly (no 5% clamp freeze!).
    sl_clock_sample(&c, 1, 10450.0, 1250.0, NAN, true);
    double p2 = sl_clock_progress(&c, 1, 10450.0, 1400.0, 180000.0, 0.0, 1.0, true, false);
    // Expected predicted = 10350+150=10500, measured = 10450+150+100=10700 -> error +200 -> pulls by alpha=1-exp(-0.5)
    assert(p2 > 10550.0 && p2 < 10700.0);

    // Large seek (>500ms) snaps immediately.
    sl_clock_sample(&c, 1, 60000.0, 1400.0, NAN, true);
    double p3 = sl_clock_progress(&c, 1, 60000.0, 1400.0, 180000.0, 0.0, 1.0, true, false);
    assert(approx(p3, 60100.0, 1e-6));

    // Paused is static and does NOT add +100ms lead; applies playbackOffset.
    sl_clock_sample(&c, 1, 60000.0, 2000.0, NAN, false);
    double pp = sl_clock_progress(&c, 1, 60000.0, 5000.0, 180000.0, -250.0, 1.0, false, false);
    assert(approx(pp, 60250.0, 1e-6));

    // A duplicate on the next poll keeps its local timestamp.
    sl_clock_sample(&c, 1, 60000, 5010, NAN, false);
    sl_clock_sample(&c, 1, 60000, 5026, NAN, true);
    assert(c.sync_at_ms == 5010);
    sl_clock_sample(&c, 1, 60000, 5040, NAN, false);
    // The first resumed report can repeat the paused position after a long silence.
    sl_clock_sample(&c, 1, 60000, 35000, NAN, true);
    double resumed = sl_clock_progress(&c, 1, 60000, 35000, 180000, 0, 1, true, false);
    assert(resumed == 60100);
    assert(sl_animation_ms(resumed, false) == 60100 && sl_animation_ms(resumed, true) == 60066.5);
    assert(sl_state_at(9179.99, 9180, 21950) == SL_NOT_SUNG);
    assert(sl_state_at(9180, 9180, 21950) == SL_ACTIVE);
    assert(sl_state_at(21950, 9180, 21950) == SL_SUNG);
    assert(sl_state_at(21950, 21950, 23650) == SL_ACTIVE);
    assert(sl_line_fraction(15565, 9180, 21950) == .5);
    assert(sl_line_fraction(21950, 9180, 21950) == 1);
    assert(sl_line_fraction(0, 0, 0) == 0);

    // Stall detector & 3-sample recovery streak.
    sl_clock_reset(&c);
    sl_clock_sample(&c, 2, 1000.0, 1000.0, 1000.0, true);
    assert(!c.using_fallback);
    sl_clock_sample(&c, 2, 1000.0, 1600.0, 1600.0, true);
    assert(c.using_fallback);
    sl_clock_sample(&c, 2, 1700.0, 1700.0, 1700.0, true);
    assert(c.using_fallback);
    sl_clock_sample(&c, 2, 1800.0, 1800.0, 1800.0, true);
    assert(c.using_fallback);
    sl_clock_sample(&c, 2, 1900.0, 1900.0, 1900.0, true);
    assert(!c.using_fallback);

    // Offset snap & clamp.
    assert(sl_offset_snap(73) == 50);
    assert(sl_offset_snap(-76) == -100);
    assert(sl_offset_clamp(9999) == 5000);
    assert(sl_offset_clamp(-9999) == -5000);
}

static void test_text_and_words(void) {
    struct sl_letter out[32];

    // Thai combining vowel + tone mark must stay with consonant!
    const char *thai = "ก้ำ"; // ก + ้ + ำ (actually ้ is tone mark, ำ is vowel sign)
    int nt = sl_split_letters(thai, strlen(thai), out, 32);
    assert(nt == 1 && out[0].len == strlen(thai)); // SARA AM belongs with the base and tone.
    assert(sl_has_unspaced_script(thai, strlen(thai)));

    // Tamil ஸ்ரீ (virama + ZWJ conjunct) must stay whole!
    const char *tamil = "ஸ்ரீ";
    int nta = sl_split_letters(tamil, strlen(tamil), out, 32);
    assert(nta == 1);

    // Devanagari क्ष (consonant + virama + consonant) must stay whole!
    const char *deva = "क्ष";
    int nd = sl_split_letters(deva, strlen(deva), out, 32);
    assert(nd == 1);

    // Arabic / Hebrew RTL must NEVER be split!
    const char *arabic = "مرحبا";
    assert(sl_is_rtl(arabic, strlen(arabic)));
    assert(sl_split_letters(arabic, strlen(arabic), out, 32) == 1);
    assert(out[0].len == strlen(arabic));
    assert(sl_is_rtl("שלום", strlen("שלום")));
    assert(!sl_is_rtl("Hello", 5));

    // ASCII word splits cleanly.
    assert(sl_split_letters("glow", 4, out, 32) == 4);

    // IsLetterCapable rules: Spring >=1000ms, Bloom 2..7 non-bg >=1000ms.
    assert(sl_is_letter_capable(SL_STYLE_SPRING, 10, 1200, false));
    assert(!sl_is_letter_capable(SL_STYLE_BLOOM, 10, 1200, false));
    assert(!sl_is_letter_capable(SL_STYLE_BLOOM, 1, 1200, false));
    assert(!sl_is_letter_capable(SL_STYLE_BLOOM, 4, 1200, true));
    assert(sl_is_letter_capable(SL_STYLE_BLOOM, 5, 1000, false));
    assert(!sl_is_letter_capable(SL_STYLE_BLOOM, 5, 999, false));

    // JoinSplitWords: dash breaks words, unspaced scripts never join.
    assert(sl_starts_new_word("tea-", 4, "eyed", 4));
    assert(sl_starts_new_word("a", 1, "/b", 2));
    assert(!sl_starts_new_word("Pa", 2, "per", 3));

    struct sl_syllable syl[2] = {
        {.text = "Paper", .text_len = 2, .start_ms = 0, .end_ms = 400, .is_part_of_word = true},
        {.text = "per", .text_len = 3, .start_ms = 400, .end_ms = 1000, .is_part_of_word = false},
    };
    struct sl_syllable joined[4];
    int nj = sl_join_split_words(syl, 2, SL_JOIN_FULL, SL_STYLE_BLOOM, false, joined, 4);
    assert(nj == 1 && joined[0].part_count == 2 && joined[0].text_len == 5);
    assert(sl_join_split_words(syl, 2, SL_JOIN_OFF, SL_STYLE_BLOOM, false, joined, 4) == 2);

    // Emphasize window subtractions.
    double es, ee;
    sl_emphasize_window(SL_STYLE_SPRING, 1000, 2200, &es, &ee);
    assert(approx(es, 1000, 1e-6) && approx(ee, 1950, 1e-6));
    sl_emphasize_window(SL_STYLE_BLOOM, 1000, 2200, &es, &ee);
    assert(approx(es, 1021, 1e-6) && approx(ee, 2240, 1e-6));
}

static void test_bloom_and_scroll(void) {
    // RefreshedLift: 0 before start, approaches 1.0 over time.
    assert(sl_bloom_lift(-10.0) == 0.0);
    assert(sl_bloom_lift(0.0) == 0.0);
    assert(sl_bloom_lift(250.0) > 0.2 && sl_bloom_lift(250.0) < 0.8);
    assert(approx(sl_bloom_lift(3000.0), 1.0, 1e-3));

    // RefreshedFlame sideways push: symmetric around middle letter.
    struct sl_flame_state fl;
    const double widths[5] = {0.5, 0.5, 0.5, 0.5, 0.5};
    sl_bloom_flame(5, widths, 1000.0, 3000.0, 1600.0, &fl);
    assert(fl.rest == -1 && fl.count == 5);
    assert(fl.x_em[0] < 0.0 && fl.x_em[4] > 0.0);
    assert(fl.x_em[2] == 0.0);
    assert(fl.scale[0] > 1.0);

    // Continuous line sweep gradient pos stays in [-50, 100].
    struct sl_sweep_span sp[2] = {
        {.x = 0, .w = 100, .reach = 0.25, .row_start = true, .row_end = false, .start_ms = 0, .end_ms = 500},
        {.x = 100, .w = 100, .reach = 1.0, .row_start = false, .row_end = true, .start_ms = 500, .end_ms = 1000},
    };
    double edges[2];
    sl_bloom_sweep_update(2, sp, 40.0, 250.0, edges);
    double gp0 = sl_bloom_sweep_gradient_pos(edges[0], 0, 100, 40.0);
    double gp1 = sl_bloom_sweep_gradient_pos(edges[1], 100, 100, 40.0);
    assert(gp0 > -50.0 && gp0 < 100.0);
    assert(gp1 >= -50.0 && gp1 < gp0);

    // Bloom sung alpha dim-back (0.94 -> 0.18 for lead, 0.35 -> 0.18 for BG after 250ms delay over 350ms).
    assert(approx(sl_bloom_sung_alpha(SL_NOT_SUNG, 0, 100, 500, false), 0.18, 1e-6));
    assert(approx(sl_bloom_sung_alpha(SL_ACTIVE, 300, 100, 500, false), 0.94, 1e-6));
    assert(approx(sl_bloom_sung_alpha(SL_SUNG, 700, 100, 500, false), 0.94, 1e-6));
    assert(approx(sl_bloom_sung_alpha(SL_SUNG, 1200, 100, 500, false), 0.18, 1e-6));
    assert(approx(sl_bloom_sung_alpha(SL_ACTIVE, 300, 100, 500, true), 0.35, 1e-6));
    assert(approx(sl_bloom_sung_alpha(SL_SUNG, 700, 100, 500, true), 0.35, 1e-6));
    assert(approx(sl_bloom_sung_alpha(SL_SUNG, 1200, 100, 500, true), 0.18, 1e-6));

    // ScrollTarget PickScrollLineIndex (PIN_LOOKAHEAD = 2).
    struct sl_scroll_line lines[5] = {
        {.start_ms = 0, .end_ms = 2000, .lead_word_start_ms = 0, .is_bg = false},
        {.start_ms = 1000, .end_ms = 4000, .lead_word_start_ms = 1000, .is_bg = true},
        {.start_ms = 2500, .end_ms = 4500, .lead_word_start_ms = 2500, .is_bg = false},
        {.start_ms = 3500, .end_ms = 5500, .lead_word_start_ms = 3500, .is_bg = false},
        {.start_ms = 3600, .end_ms = 6000, .lead_word_start_ms = 3600, .is_bg = false},
    };
    assert(sl_pick_scroll_line(lines, 5, 1500.0) == 0);
    // At 3600ms: BG line 1 (lead 0) is dropped because frontLead = 4; adjacent leads [2, 3, 4]
    // have lookahead line 4 starting at 3600 <= groupEnd(2)=4500 -> returns last lead (4)!
    assert(sl_pick_scroll_line(lines, 5, 3600.0) == 4);
    // With only 4 lines, no lookahead line exists after lead 2 -> keeps anchor 2.
    assert(sl_pick_scroll_line(lines, 4, 3600.0) == 2);
    assert(sl_pick_scroll_line(lines, 5, 9000.0) == -1);

    // Renderer style enum matches Spicy Lyrics default (Spring = 0, Bloom = 1).
    assert(SL_STYLE_SPRING == 0 && SL_STYLE_BLOOM == 1);

    // Bloom line-scale delays: 150ms enter delay, 50ms exit delay (Mixed.css:1737-1748).
    assert(approx(sl_bloom_line_scale(SL_NOT_SUNG, 0, 1000, 3000, false), 0.98, 1e-6));
    assert(approx(sl_bloom_line_scale(SL_ACTIVE, 1100, 1000, 3000, false), 0.98, 1e-6));
    assert(sl_bloom_line_scale(SL_ACTIVE, 1300, 1000, 3000, false) > 0.985);
    assert(approx(sl_bloom_line_scale(SL_ACTIVE, 1700, 1000, 3000, false), 1.0, 1e-6));
    assert(approx(sl_bloom_line_scale(SL_SUNG, 3040, 1000, 3000, false), 1.0, 1e-6));
    assert(sl_bloom_line_scale(SL_SUNG, 3150, 1000, 3000, false) < 0.999);
    assert(approx(sl_bloom_line_scale(SL_SUNG, 3450, 1000, 3000, false), 0.98, 1e-6));

    // Spring line-scale smooth ease: 1.0 <-> 1.05 over 200ms (Mixed.css:680-706).
    assert(approx(sl_spring_caption(SL_NOT_SUNG, 0, 1000, 3000).scale, 1.0, 1e-6));
    assert(approx(sl_spring_caption(SL_ACTIVE, 1000, 1000, 3000).scale, 1.0, 1e-6));
    assert(approx(sl_spring_caption(SL_ACTIVE, 1100, 1000, 3000).opacity, .755, 1e-6));
    assert(approx(sl_spring_caption(SL_SUNG, 3250, 1000, 3000).opacity, .497, 1e-6));
    double mid_s = sl_spring_caption(SL_ACTIVE, 1100, 1000, 3000).scale;
    assert(mid_s > 1.01 && mid_s < 1.04);
    assert(approx(sl_spring_caption(SL_ACTIVE, 1250, 1000, 3000).scale, 1.05, 1e-6));
    double mid_exit = sl_spring_caption(SL_SUNG, 3100, 1000, 3000).scale;
    assert(mid_exit > 1.01 && mid_exit < 1.04);
    assert(approx(sl_spring_caption(SL_SUNG, 3250, 1000, 3000).scale, 1.0, 1e-6));

    // Bloom LineSweep pixel edge math: before word starts, (edge - half) - x <= -fade_px (0% lit).
    {
        struct sl_sweep_span sw[2] = {
            {.x = 10, .w = 80, .reach = 0.25, .row_start = true, .row_end = false, .start_ms = 100, .end_ms = 600},
            {.x = 110, .w = 90, .reach = 1.0, .row_start = false, .row_end = true, .start_ms = 600, .end_ms = 1100},
        };
        double fade_px = 40.0, half = fade_px * 0.5, e2[2];
        sl_bloom_sweep_update(2, sw, fade_px, 0.0, e2);
        assert(!isfinite(e2[0]) && !isfinite(e2[1]));
        sl_bloom_sweep_update(2, sw, fade_px, 101.0, e2);
        double lit_start = (e2[0] - half) - sw[0].x;
        assert(lit_start <= -fade_px + 1.0); // essentially 0% lit at word start
        sl_bloom_sweep_update(2, sw, fade_px, 350.0, e2);
        double lit_mid = (e2[0] - half) - sw[0].x;
        assert(lit_mid > -fade_px && lit_mid < sw[0].w);
        sl_bloom_sweep_update(2, sw, fade_px, 1100.0 + SL_BLOOM_SWEEP_RUSH_MS, e2);
        double lit_end = (e2[1] - half) - sw[1].x;
        assert(lit_end >= sw[1].w - 1e-6); // 100% lit after end + rush
    }

    // Bloom timed cascade: frame-0 zero-jump invariant + [25, 44, 56, 63]ms row stagger below anchor.
    struct sl_scroll_controller sc;
    sl_scroll_reset(&sc);
    double row_bot[6] = {-20, 80, 160, 240, 320, 400};
    sl_scroll_cascade_trigger(&sc, 1, 6, 100.0, 180.0, 600.0, 1000.0, true, 600.0, row_bot);
    assert(sc.cascade_active && sc.cascade_timed);
    for (int i = 0; i < 6; i++) {
        // At t=trigger, base scroll snapped to 180 and offset is +(180-100)=+80 -> ZERO jump!
        assert(approx(sl_scroll_cascade_row_offset(&sc, i), 80.0, 1e-9));
    }
    assert(approx(sc.cascade_at[0], 1000.0, 1e-9));
    assert(approx(sc.cascade_at[1], 1000.0, 1e-9));
    assert(approx(sc.cascade_at[2], 1025.0, 1e-9));
    assert(approx(sc.cascade_at[3], 1044.0, 1e-9));
    assert(approx(sc.cascade_at[4], 1056.0, 1e-9));
    assert(approx(sc.cascade_at[5], 1063.0, 1e-9));
    // Mid-flight: anchor row has moved while delayed rows still hold or trail.
    assert(sl_scroll_cascade_step(&sc, 6, 1100.0));
    assert(sl_scroll_cascade_row_offset(&sc, 1) < sl_scroll_cascade_row_offset(&sc, 5));
    for (int i = 1; i <= 20; i++) sl_scroll_cascade_step(&sc, 6, 1100.0 + i * 50.0);
    assert(!sc.cascade_active);
    for (int i = 0; i < 6; i++) assert(approx(sl_scroll_cascade_row_offset(&sc, i), 0.0, 1e-9));

    // Bloom Fade-Away spring ripple: frame-0 zero-jump invariant + row above viewport snaps immediately.
    sl_scroll_reset(&sc);
    sl_scroll_cascade_trigger(&sc, 2, 6, 100.0, 180.0, 600.0, 1000.0, false, 0.0, row_bot);
    assert(sc.cascade_active && !sc.cascade_timed);
    for (int i = 0; i < 6; i++) assert(approx(sl_scroll_cascade_row_offset(&sc, i), 80.0, 1e-9));
    assert(sc.cascade_at[0] == 0.0 && sc.cascade_at[1] == 0.0); // row_bot <= from_y (100)
    assert(approx(sc.cascade_at[2], 1000.0, 1e-9));
    assert(approx(sc.cascade_at[3], 1042.0, 1e-9));
    assert(approx(sc.cascade_at[4], 1042.0 + 42.0 * 0.9, 1e-6));
    assert(sl_scroll_cascade_step(&sc, 6, 1050.0));
    for (int i = 1; i <= 40; i++) sl_scroll_cascade_step(&sc, 6, 1050.0 + i * 50.0);
    assert(!sc.cascade_active);

    // Bloom RefreshedDots + pre-hidden timing (500ms) + interlude collapse before end_ms.
    assert(approx(SL_BLOOM_PRE_HIDDEN_DOT_MS, 500.0, 1e-9));
    assert(approx(sl_spring_dot_room(0.0, 0.0, 5000.0), 0.0, 1e-6));
    assert(approx(sl_spring_dot_room(2500.0, 0.0, 5000.0), 1.0, 1e-6));
    assert(sl_spring_dot_room(4850.0, 0.0, 5000.0) > 0.1 && sl_spring_dot_room(4850.0, 0.0, 5000.0) < 0.9);
    assert(approx(sl_spring_dot_room(5000.0, 0.0, 5000.0), 0.0, 1e-6));

    // Bloom paced sweep share overrides linear interpolation when set.
    {
        struct sl_sweep_span psp[1] = {
            {.x = 0, .w = 100, .reach = 1.0, .row_start = true, .row_end = true,
             .start_ms = 0, .end_ms = 1000, .has_paced_share = true, .paced_share = 0.8},
        };
        double pe[1], le[1];
        sl_bloom_sweep_update(1, psp, 40.0, 200.0, pe);
        psp[0].has_paced_share = false;
        sl_bloom_sweep_update(1, psp, 40.0, 200.0, le);
        assert(pe[0] > le[0] + 40.0);
    }

    struct sl_bloom_dot_state ds;
    sl_bloom_dot_eval(0, 3, 0, 5000, 1000, &ds);
    assert(ds.opacity > 0.1 && ds.group_opacity == 1.0);
    // exit_at = 5000 - 500 - 750 = 3750; grow ends at 4500; shrink/fade ends at 4750.
    sl_bloom_dot_eval(0, 3, 0, 5000, 4499, &ds);
    assert(ds.group_opacity == 1.0);
    sl_bloom_dot_eval(0, 3, 0, 5000, 4749, &ds);
    assert(ds.group_opacity < 0.1);
}

static void test_vocal_boundaries(void) {
    struct sl_motion m = {0};
    assert(sl_motion_sample(&m, false, 100, 160, 160, 130, .008).fill == .5);
    assert(sl_motion_sample(&m, false, 100, 160, 160, 160, .008).fill == 1);
    assert(fabs(sl_motion_sample(NULL, true, 100, 160, 500, 130, 0).fill - sqrt(.5)) < 1e-9);
    struct sl_scroll_line v[] = {{.start_ms = 10, .end_ms = 80}, {.start_ms = 30, .end_ms = 50}};
    assert(sl_blur_focus(v, 2, 40, -1) == 1);
    assert(sl_blur_focus(v, 2, 60, -1) == 0);
    assert(sl_blur_focus(v, 2, 90, -1) == -1);
    assert(sl_background_open(SL_SUNG, SL_ACTIVE, false, true));
    assert(sl_background_open(SL_SUNG, SL_SUNG, true, false));
    assert(!sl_background_open(SL_SUNG, SL_SUNG, true, true));
}

static void test_static_scroll(void) {
    struct sl_scroll_controller sc;
    sl_scroll_reset(&sc);
    assert(sl_static_scroll(&sc, 300, 600, 200, 1200, 0, true) == 300);
    sl_scroll_user_wheel(&sc, 700, 10);
    assert(sl_static_scroll(&sc, 300, 600, 200, 1210, 10, true) == 600);
    assert(sc.scroll_to_active_dir == -1);
    sl_scroll_user_wheel(&sc, -50, 20);
    assert(sl_static_scroll(&sc, 300, 600, 200, 1220, 20, true) == 550);
    assert(sl_static_scroll(&sc, 300, 600, 200, 1220, 2000, true) == 550);
    sl_scroll_resume(&sc, 2000);
    assert(sl_static_scroll(&sc, 300, 600, 200, 1220, 2010, true) < 550);
    assert(sl_static_scroll(&sc, 100, 600, 200, 7000, 2020, true) == 100);
    sl_scroll_user_wheel(&sc, 200, 2040);
    assert(sl_static_scroll(&sc, 0, 600, 200, 7000, 2040, false) == 300);
    assert(sl_static_scroll(&sc, 0, 600, 200, 7000, 5000, false) == 300);
}

int main(void) {
    test_vocal_boundaries();
    test_static_scroll();
    test_spring();
    test_splines_and_bezier();
    test_clock_sync();
    test_text_and_words();
    test_bloom_and_scroll();
    printf("spicy_lyrics tests passed\n");
    return 0;
}
