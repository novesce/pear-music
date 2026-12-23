// SPDX-License-Identifier: GPL-3.0-only
// Native lyric clock, text preprocessing, Spring and Bloom animators and
// scroll targeting. See tools/check-lyrics.sh for the Spicy Lyrics comparison.
#ifndef PEAR_SPICY_LYRICS_H
#define PEAR_SPICY_LYRICS_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/time.h>

// ---- Exact Spicy Lyrics timing & layout constants ----
#define SL_PROGRESS_POSITION_OFFSET_MS      100.0
#define SL_BLOOM_POSITION_OFFSET_MS         33.5
#define SL_JITTER_RESYNC_THRESHOLD_MS       500.0
#define SL_JITTER_TIME_CONSTANT_MS          300.0
#define SL_LOCAL_ANCHOR_RESYNC_THRESHOLD_MS 1000.0
#define SL_LOCAL_SOURCE_STALL_TIMEOUT_MS    500.0
#define SL_LOCAL_SOURCE_RECOVERY_STREAK     3
#define SL_OFFSET_LIMIT_MS                  5000
#define SL_OFFSET_STEP_MS                   50
#define SL_USER_SCROLL_COOLDOWN_MS          750.0
#define SL_DRASTIC_POSITION_MS              1000.0
#define SL_INTERLUDE_EXIT_DELAY_MS          240.0
#define SL_PIN_LOOKAHEAD                    2

// Word-joining thresholds (JoinSplitWords.ts)
#define SL_MAX_JOIN_GAP_MS                  100
#define SL_MAX_PACE_RATIO                   3.0

// Letter capability (IsLetterCapable.ts)
#define SL_LETTER_MIN_DURATION_MS           1000.0
#define SL_BLOOM_MIN_LETTERS                2
#define SL_BLOOM_MAX_LETTERS                7

// Blur constants (Shared.ts / Mixed.css)
#define SL_BLUR_MULTIPLIER                  1.25
#define SL_BLUR_MAX_PX                      (1.25 * 5.465) /* 6.83125 */

// Spring renderer alpha & glow constants (LyricsAnimator.ts / Mixed.css)
#define SL_SPRING_SUNG_ALPHA                0.85
#define SL_SPRING_WAIT_ALPHA                0.50
#define SL_SPRING_BG_SUNG_ALPHA             0.60
#define SL_SPRING_BG_WAIT_ALPHA             0.30
#define SL_SPRING_LETTER_GLOW_MULT          80.0
#define SL_BLOOM_LETTER_GLOW_MULT           185.0
#define SL_SPRING_SETTLE_MS                 2200.0

// Bloom renderer constants (LyricsAnimator.ts / Mixed.css)
#define SL_BLOOM_LIFT_EM                    0.0588
#define SL_BLOOM_LIFT_OMEGA                 5.0
#define SL_BLOOM_LIFT_DAMPING               0.93
#define SL_BLOOM_EMPHASIS_SCALE             0.14
#define SL_BLOOM_EMPHASIS_FROM_MS           1000.0
#define SL_BLOOM_EMPHASIS_TO_MS             2000.0
#define SL_BLOOM_EMPHASIS_STAGGER           0.4
#define SL_BLOOM_EMPHASIS_MAX_STAGGER_MS    400.0
#define SL_BLOOM_EMPHASIS_MAX_PHASE_MS      3000.0
#define SL_BLOOM_EMPHASIS_GLOW_ALPHA        0.5
#define SL_BLOOM_EMPHASIS_BLUR_EM           0.17
#define SL_BLOOM_EMPHASIS_BLUR_PX           1.0
#define SL_BLOOM_EMPHASIS_TRIM_MS           0.0
#define SL_BLOOM_EMPHASIS_MIN_SHARE         0.5
#define SL_BLOOM_SWEEP_FADE_EM              0.882
#define SL_BLOOM_SWEEP_RUSH_MS              500.0
#define SL_BLOOM_UNLIT_ALPHA                0.18
#define SL_BLOOM_LIT_ALPHA                  0.94
#define SL_BLOOM_BG_LIT_ALPHA               0.35
#define SL_BLOOM_SUNG_DIM_DELAY_MS          250.0
#define SL_BLOOM_SUNG_DIM_DURATION_MS       350.0
#define SL_BLOOM_DOT_DIM                    0.18
#define SL_BLOOM_DOT_LIT                    0.94
#define SL_BLOOM_DOT_ENTER_MS               750.0
#define SL_BLOOM_DOT_ENTER_STAGGER_MS       50.0
#define SL_BLOOM_DOT_BREATH_MS              4000.0
#define SL_BLOOM_DOT_BREATH_SCALE           0.2
#define SL_BLOOM_DOT_EXIT_GROW_MS           750.0
#define SL_BLOOM_DOT_EXIT_SHRINK_MS         250.0
#define SL_BLOOM_DOT_EXIT_SCALE             0.5
#define SL_BLOOM_PRE_HIDDEN_DOT_MS          500.0
#define SL_INTERLUDE_TIME_PADDING_MS        550.0
#define SL_BLOOM_LINE_ENTER_MS              500.0
#define SL_BLOOM_LINE_EXIT_MS               350.0
#define SL_BLOOM_GAP_EM                     0.8

// Bloom cascade ripple scroll (LyricsVirtualizer.ts)
#define SL_CASCADE_FREQUENCY                2.1
#define SL_CASCADE_STEP_MS                  42.0
#define SL_CASCADE_STEP_FALLOFF             0.9
#define SL_CASCADE_MAX_JUMP                 0.7
#define SL_CASCADE_SETTLE_PX                0.2
#define SL_CASCADE_SETTLE_SPEED             4.0
#define SL_CASCADE_MAX_STEP                 0.05
#define SL_CASCADE_MAX_ELAPSED              0.1

// Bloom timed scroll (ScrollToActiveLine.ts)
#define SL_BLOOM_SCROLL_MIN_MS              480.0
#define SL_BLOOM_SCROLL_MAX_MS              750.0
#define SL_BLOOM_SCROLL_GAP_FROM_MS         200.0
#define SL_BLOOM_SCROLL_GAP_TO_MS           750.0

// Renderer style & romanization display modes
enum sl_style {
    SL_STYLE_SPRING = 0,
    SL_STYLE_BLOOM = 1
};

enum sl_roman_mode {
    SL_ROMAN_OFF = 0,
    SL_ROMAN_UNDER = 1,
    SL_ROMAN_REPLACE = 2
};

enum sl_join_mode {
    SL_JOIN_OFF = 0,
    SL_JOIN_FULL = 1,
    SL_JOIN_STEADY = 2,
    SL_JOIN_HELD = 3
};

enum sl_line_state {
    SL_NOT_SUNG = 0,
    SL_ACTIVE = 1,
    SL_SUNG = 2
};

// Userspace wall-clock time in milliseconds (CLOCK_REALTIME / gettimeofday).
// Intentionally decoupled from CLOCK_MONOTONIC and Wayland wp_presentation.
static inline double sl_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec * 0.001;
}

static inline double sl_clamp(double v, double lo, double hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

// The offline parity test runs these exact three functions on the GPU.
#ifdef __CUDACC__
#define SL_TIMING_FN static __host__ __device__ inline
#else
#define SL_TIMING_FN static inline
#endif
// Scroll selection uses the playback clock. Only the animator is delayed in Bloom.
SL_TIMING_FN double sl_animation_ms(double clock_ms, bool bloom) {
    return bloom ? clock_ms - SL_BLOOM_POSITION_OFFSET_MS : clock_ms;
}

SL_TIMING_FN enum sl_line_state sl_state_at(double ms, double start, double end) {
    return ms < start ? SL_NOT_SUNG : ms < end ? SL_ACTIVE : SL_SUNG;
}

SL_TIMING_FN double sl_line_fraction(double ms, double start, double end) {
    if (ms <= start) return 0;
    if (ms >= end) return 1;
    return (ms - start) / (end - start);
}

#undef SL_TIMING_FN

static inline int sl_offset_clamp(int ms) {
    return ms < -SL_OFFSET_LIMIT_MS ? -SL_OFFSET_LIMIT_MS
           : ms > SL_OFFSET_LIMIT_MS ? SL_OFFSET_LIMIT_MS
                                     : ms;
}

static inline int sl_offset_snap(int ms) {
    int q = ms >= 0 ? (ms + SL_OFFSET_STEP_MS / 2) / SL_OFFSET_STEP_MS
                    : -((-ms + SL_OFFSET_STEP_MS / 2) / SL_OFFSET_STEP_MS);
    return sl_offset_clamp(q * SL_OFFSET_STEP_MS);
}

// NTP-style midpoint timestamp for an async position poll.
static inline double sl_midpoint_ms(double started_ms, double arrived_ms) {
    return arrived_ms >= started_ms ? started_ms + (arrived_ms - started_ms) * 0.5 : arrived_ms;
}

// ---- Exact Fraktality Spring (src/modules/Spring.ts) ----
struct sl_spring {
    double d; // damping ratio
    double f; // frequency (Hz)
    double g; // goal
    double p; // position
    double v; // velocity
};

void sl_spring_init(struct sl_spring *s, double start_pos, double frequency, double damping_ratio, double goal);
double sl_spring_step(struct sl_spring *s, double dt_sec);
bool sl_spring_can_sleep(const struct sl_spring *s);
double sl_spring_get_goal(const struct sl_spring *s);
void sl_spring_set_goal(struct sl_spring *s, double goal, bool replace_position);
void sl_spring_set_damping(struct sl_spring *s, double damping_ratio);
void sl_spring_set_frequency(struct sl_spring *s, double frequency);

// ---- Natural cubic spline & easing functions ----
enum { SL_SPLINE_MAX = 8 };
struct sl_spline {
    int n;
    double t[SL_SPLINE_MAX];
    double y[SL_SPLINE_MAX];
    double m[SL_SPLINE_MAX];
};

void sl_spline_init(struct sl_spline *sp, int n, const double *t, const double *y);
double sl_spline_at(const struct sl_spline *sp, double x);
double sl_cubic_bezier(double x1, double y1, double x2, double y2, double u);
double sl_ease_sin_out(double t);
double sl_stops_at(const double (*pts)[2], int n, double u);

// ---- GetProgress.ts wall-clock synchronization ----
struct sl_clock {
    // Synced anchor (held when raw sample does not change while playing)
    bool has_sync, sync_playing;
    double sync_pos_ms;
    double sync_at_ms;
    uint64_t sync_track;

    // Raw local source health / stall detector
    bool has_raw;
    double last_raw_pos_ms;
    double last_change_at_ms;
    int run_changes;
    bool using_fallback;

    // Fallback state jump detector
    bool has_fallback_reading;
    double last_fallback_pos_ms;
    double last_fallback_at_ms;
    bool last_fallback_playing;

    // normalizeProgress predicted clock
    bool has_pred;
    uint64_t pred_track;
    double pred_pos_ms;
    double pred_at_ms;
};

void sl_clock_reset(struct sl_clock *c);
// Submit a new raw playback position reading (position_ms, sampled_wall_ms).
// fallback_pos_ms is optional (pass NAN if unavailable).
void sl_clock_sample(struct sl_clock *c, uint64_t track_key, double position_ms, double sampled_wall_ms,
                     double fallback_pos_ms, bool is_playing);
// Compute current lyric clock in ms. Adds +100ms audio lead when playing and
// subtracts playback_offset_ms (global + per-song) in both playing and paused.
// When deterministic is true, returns position_ms clamped to [0, duration_ms]
// with no wall-clock advancement or lead offset (for snapshots/tests).
double sl_clock_progress(struct sl_clock *c, uint64_t track_key, double raw_pos_ms, double now_wall_ms,
                         double duration_ms, double playback_offset_ms, double rate, bool is_playing,
                         bool deterministic);

// ---- Text & word preprocessing ----
bool sl_is_rtl(const char *s, size_t len);
bool sl_is_unspaced_script(uint32_t cp);
bool sl_has_unspaced_script(const char *s, size_t len);
bool sl_starts_new_word(const char *prev, size_t prev_len, const char *next, size_t next_len);

struct sl_letter {
    unsigned short at;
    unsigned short len;
    bool is_space;
};

// Grapheme-cluster + Brahmic virama + ZWJ aware letter splitter.
// Returns the whole string as one cluster if RTL (Arabic cursive shaping intact).
int sl_split_letters(const char *s, size_t len, struct sl_letter *out, int cap);

// Whether a word should animate letter-by-letter (IsLetterCapable.ts).
bool sl_is_letter_capable(enum sl_style style, int letter_count, double duration_ms, bool is_bg);

// Word joining input/output unit (JoinSplitWords.ts).
struct sl_syllable {
    const char *text;
    size_t text_len;
    const char *roman;
    size_t roman_len;
    double start_ms;
    double end_ms;
    bool is_part_of_word;
    bool roman_part_of_word;
    // Joined parts metadata (when part_count > 1)
    int part_count;
    double part_start[16];
    int part_letters[16];
    double raw_start_ms;
    double raw_end_ms;
};

int sl_join_split_words(const struct sl_syllable *in, int count, enum sl_join_mode mode, enum sl_style style,
                        bool is_bg, struct sl_syllable *out, int cap);

// Emphasis window subtractions (Emphasize.ts).
void sl_emphasize_window(enum sl_style style, double start_ms, double end_ms, double *out_start, double *out_end);

// Per-letter [start, end] distribution (even or Keep Syllable Pace).
void sl_letter_times(int letter_count, double start_ms, double end_ms, const struct sl_syllable *lead,
                     bool keep_pace, double *out_start, double *out_end);

// ---- Spring renderer curves & helpers ----
struct sl_spring_curves {
    struct sl_spline word_scale, word_y, word_glow;
    struct sl_spline letter_scale, letter_y, letter_glow;
    struct sl_spline dot_scale, dot_y, dot_glow, dot_opacity;
    struct sl_spline line_glow;
};

const struct sl_spring_curves *sl_get_spring_curves(void);
// Live state is per glyph. A null state evaluates a still frame independently.
struct sl_motion { struct sl_spring scale, y, glow; };
struct sl_pose { double scale, lift, glow, fill; };
struct sl_pose sl_motion_sample(struct sl_motion *motion, bool letter, double start, double end,
                                double word_end, double ms, double dt);
bool sl_motion_awake(const struct sl_motion *motion);
bool sl_background_open(int lead, int backing, bool was_open, bool moving);
struct sl_scroll_line;
int sl_blur_focus(const struct sl_scroll_line *lines, int count, double ms, int fallback);
double sl_spring_eval_follow(const struct sl_spline *sp, double freq, double damp, double cap_goal,
                             double start_ms, double end_ms, double now_ms);
double sl_spring_line_opacity(enum sl_line_state state, double ms, double start_ms, double end_ms);
double sl_spring_dot_open(double ms, double start_ms, double end_ms);
double sl_spring_dot_room(double ms, double start_ms, double end_ms);
double sl_spring_blur_px(int line_distance);
struct sl_caption { double scale, opacity; };
struct sl_caption sl_spring_caption(enum sl_line_state state, double ms, double start_ms, double end_ms);

// ---- Bloom renderer exact math ----
double sl_bloom_lift(double elapsed_ms);
double sl_bloom_sung_alpha(enum sl_line_state state, double ms, double start_ms, double end_ms, bool is_bg);
double sl_bloom_line_scale(enum sl_line_state state, double ms, double start_ms, double end_ms, bool bloom_focus);
double sl_bloom_line_mode_alpha(enum sl_line_state state, double ms, double start_ms, double end_ms);

enum { SL_FLAME_MAX = 64 };
struct sl_flame_state {
    int rest; // -1 = active arrays valid, 0 = before start, 1 = settled after end
    int count;
    double scale[SL_FLAME_MAX];
    double x_em[SL_FLAME_MAX];
    double y_em[SL_FLAME_MAX];
    double glow[SL_FLAME_MAX];
    bool moving[SL_FLAME_MAX];
};

// Compute RefreshedFlame across `n` letters (or a whole multi-syllable FlameGroup).
// widths_em[i] is letter i's advance width divided by font size in px.
void sl_bloom_flame(int n, const double *widths_em, double start_ms, double end_ms, double position_ms,
                    struct sl_flame_state *out);

struct sl_sweep_span {
    double x;
    double w;
    double reach;
    bool row_start;
    bool row_end;
    double start_ms;
    double end_ms;
    bool is_dot;
    bool has_paced_share;
    double paced_share;
};

double sl_bloom_sweep_reach(bool is_letter_group, bool row_end, int letters);
void sl_bloom_sweep_update(int count, const struct sl_sweep_span *spans, double fade_px, double position_ms,
                           double *out_edges);
double sl_bloom_sweep_gradient_pos(double edge, double x, double width, double fade_px);
double sl_bloom_letter_tone(double gradient_pos);

struct sl_bloom_dot_state {
    double opacity;
    double group_scale;
    double group_opacity;
};

void sl_bloom_dot_eval(int index, int count, double line_start_ms, double line_end_ms, double position_ms,
                       struct sl_bloom_dot_state *out);

// Bloom timed scroll (GetBloomScroll).
void sl_bloom_scroll_timing(double prev_end_ms, double next_start_ms, double *out_ms, double *out_lead_ms);

// ---- Scroll Targeting (ScrollTarget.ts) ----
struct sl_scroll_line {
    double start_ms;
    double end_ms;
    double lead_word_start_ms; // first lead word's StartTime, or same as start_ms
    bool is_bg;
    bool is_dot;
};

// Returns index into lines[] to scroll to, or -1 if no line is active.
int sl_pick_scroll_line(const struct sl_scroll_line *lines, int count, double position_ms);

// Persistent smooth-scroll & Bloom cascade ripple state.
enum { SL_CASCADE_MAX_ROWS = 1026 };
struct sl_scroll_controller {
    // Persistent 1 Hz critically-damped spring (velocity preserved on retarget)
    struct sl_spring smooth_spring;
    bool spring_ready;
    double last_step_ms;

    // Non-smooth ease-in-out glide state
    double ease_from;
    double ease_to;
    double ease_start_ms;
    double ease_duration_ms;

    // Interlude exit 240ms delay
    int pending_line;
    double pending_at_ms;
    bool pending_active;

    // Active line tracking & manual scroll override
    int last_line;
    double last_position_ms;
    bool user_scrolling;
    double last_user_scroll_ms;
    double user_offset_px; // manual scroll offset added to auto target
    int scroll_to_active_dir; // -1 = above, 0 = hidden, +1 = below
    bool force_glide; // smooth 1Hz spring return from "Scroll to Active"
    bool snap_next;   // immediate snap after explicit seek/line click

    // Bloom cascade ripple (matches LyricsVirtualizer.ts _cascadeRows)
    bool cascade_active;
    bool cascade_timed;
    int cascade_anchor;
    double cascade_scroll; // base scroll position the list snapped to
    double cascade_last_ms;
    double cascade_p[SL_CASCADE_MAX_ROWS];
    double cascade_v[SL_CASCADE_MAX_ROWS];
    double cascade_goal[SL_CASCADE_MAX_ROWS];
    double cascade_next[SL_CASCADE_MAX_ROWS];
    double cascade_at[SL_CASCADE_MAX_ROWS];
    double cascade_tween_from[SL_CASCADE_MAX_ROWS];
    double cascade_tween_dur[SL_CASCADE_MAX_ROWS];
    bool cascade_row_active[SL_CASCADE_MAX_ROWS];
};

void sl_scroll_reset(struct sl_scroll_controller *sc);
void sl_scroll_user_wheel(struct sl_scroll_controller *sc, double delta_px, double now_ms);
double sl_static_scroll(struct sl_scroll_controller *sc, double target, double limit,
                        double height, double position_ms, double now_ms, bool automatic);
void sl_scroll_resume(struct sl_scroll_controller *sc, double now_ms);
// Trigger a Bloom cascade ripple when base scroll jumps from from_y to to_y.
void sl_scroll_cascade_trigger(struct sl_scroll_controller *sc, int anchor_row, int row_count,
                               double from_y, double to_y, double viewport_h, double now_ms,
                               bool timed_mode, double bloom_duration_ms,
                               const double *row_bottom_y);
bool sl_scroll_cascade_step(struct sl_scroll_controller *sc, int row_count, double now_ms);
double sl_scroll_cascade_row_offset(const struct sl_scroll_controller *sc, int row);

// ---- Thin UI bridge (defined in ui.c lyrics region, called by main.c) ----
struct app;
void lyrics_ui_wheel(double delta_px);
void lyrics_ui_scroll_active(void);
void lyrics_ui_seek(struct app *a, double target_s);
bool lyrics_ui_timing(void);
bool lyrics_ui_visible(const struct app *);
bool lyrics_ui_contains(const struct app *, int ux, int uy);

#endif // PEAR_SPICY_LYRICS_H
