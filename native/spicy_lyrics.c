// SPDX-License-Identifier: GPL-3.0-only
#include "spicy_lyrics.h"
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---- UTF-8 helper ----
static uint32_t sl_utf8_next(const char **p, const char *end) {
    if (*p >= end) return 0;
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t cp = s[0];
    if (cp < 0x80) {
        *p += 1;
        return cp;
    }
    if ((cp & 0xe0) == 0xc0 && *p + 2 <= end && (s[1] & 0xc0) == 0x80) {
        *p += 2;
        return ((cp & 0x1f) << 6) | (s[1] & 0x3f);
    }
    if ((cp & 0xf0) == 0xe0 && *p + 3 <= end && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
        *p += 3;
        return ((cp & 0x0f) << 12) | ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
    }
    if ((cp & 0xf8) == 0xf0 && *p + 4 <= end && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80 &&
        (s[3] & 0xc0) == 0x80) {
        *p += 4;
        return ((cp & 0x07) << 18) | ((uint32_t)(s[1] & 0x3f) << 12) | ((uint32_t)(s[2] & 0x3f) << 6) |
               (s[3] & 0x3f);
    }
    *p += 1;
    return 0xfffd;
}

static bool sl_is_space_cp(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x00a0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200a) || cp == 0x202f || cp == 0x205f || cp == 0x3000;
}

// ---- Exact Fraktality Spring (src/modules/Spring.ts) ----
static const double SL_SLEEP_OFFSET_SQ_LIMIT = (1.0 / 3840.0) * (1.0 / 3840.0);
static const double SL_SLEEP_VELOCITY_SQ_LIMIT = 1e-2 * 1e-2;
static const double SL_SPRING_EPS = 1e-5;

void sl_spring_init(struct sl_spring *s, double start_pos, double frequency, double damping_ratio, double goal) {
    s->d = damping_ratio;
    s->f = frequency;
    s->g = goal;
    s->p = start_pos;
    s->v = 0.0;
}

double sl_spring_step(struct sl_spring *s, double dt) {
    if (dt <= 0.0) return s->p;
    double d = s->d;
    double f = s->f * (2.0 * M_PI); // Hz -> rad/s
    double g = s->g;
    double p = s->p;
    double v = s->v;

    if (d == 1.0) { // critically damped
        double q = exp(-f * dt);
        double w = dt * q;

        double c0 = q + w * f;
        double c2 = q - w * f;
        double c3 = w * f * f;

        double o = p - g;
        p = o * c0 + v * w + g;
        v = v * c2 - o * c3;
    } else if (d < 1.0) { // underdamped
        double q = exp(-d * f * dt);
        double c = sqrt(1.0 - d * d);

        double i = cos(dt * f * c);
        double j = sin(dt * f * c);

        double z;
        if (c > SL_SPRING_EPS) {
            z = j / c;
        } else {
            double a = dt * f;
            z = a + ((a * a) * (c * c) * (c * c) / 20.0 - c * c) * (a * a * a) / 6.0;
        }

        double y;
        if (f * c > SL_SPRING_EPS) {
            y = j / (f * c);
        } else {
            double b = f * c;
            y = dt + ((dt * dt) * (b * b) * (b * b) / 20.0 - b * b) * (dt * dt * dt) / 6.0;
        }

        double o = p - g;
        p = (o * (i + z * d) + v * y) * q + g;
        v = (v * (i - z * d) - o * (z * f)) * q;
    } else { // overdamped
        double c = sqrt(d * d - 1.0);

        double r1 = -f * (d + c);
        double r2 = -f * (d - c);

        double ec1 = exp(r1 * dt);
        double ec2 = exp(r2 * dt);

        double o = p - g;
        double co2 = (v - o * r1) / (2.0 * f * c);
        double co1 = ec1 * (o - co2);

        p = co1 + co2 * ec2 + g;
        v = co1 * r1 + co2 * ec2 * r2;
    }

    s->p = p;
    s->v = v;
    return p;
}

bool sl_spring_can_sleep(const struct sl_spring *s) {
    if (s->v * s->v > SL_SLEEP_VELOCITY_SQ_LIMIT) return false;
    double offset = s->p - s->g;
    if (offset * offset > SL_SLEEP_OFFSET_SQ_LIMIT) return false;
    return true;
}

double sl_spring_get_goal(const struct sl_spring *s) { return s->g; }

void sl_spring_set_goal(struct sl_spring *s, double goal, bool replace_position) {
    s->g = goal;
    if (replace_position) {
        s->p = goal;
        s->v = 0.0;
    }
}

void sl_spring_set_damping(struct sl_spring *s, double damping_ratio) { s->d = damping_ratio; }

void sl_spring_set_frequency(struct sl_spring *s, double frequency) { s->f = frequency; }

// ---- Natural cubic spline & easing ----
void sl_spline_init(struct sl_spline *sp, int n, const double *t, const double *y) {
    if (n > SL_SPLINE_MAX) n = SL_SPLINE_MAX;
    sp->n = n;
    for (int i = 0; i < n; i++) {
        sp->t[i] = t[i];
        sp->y[i] = y[i];
        sp->m[i] = 0.0;
    }
    if (n < 3) return;
    double cp[SL_SPLINE_MAX] = {0};
    double dp[SL_SPLINE_MAX] = {0};
    for (int i = 1; i < n - 1; i++) {
        double h0 = t[i] - t[i - 1];
        double h1 = t[i + 1] - t[i];
        double a = h0;
        double b = 2.0 * (h0 + h1);
        double cc = h1;
        double r = 6.0 * ((y[i + 1] - y[i]) / h1 - (y[i] - y[i - 1]) / h0);
        double den = b - a * cp[i - 1];
        cp[i] = cc / den;
        dp[i] = (r - a * dp[i - 1]) / den;
    }
    for (int i = n - 2; i >= 1; i--) sp->m[i] = dp[i] - cp[i] * sp->m[i + 1];
}

double sl_spline_at(const struct sl_spline *sp, double x) {
    if (sp->n <= 0) return 0.0;
    if (x <= sp->t[0]) return sp->y[0];
    if (x >= sp->t[sp->n - 1]) return sp->y[sp->n - 1];
    int i = 0;
    while (i < sp->n - 2 && x > sp->t[i + 1]) i++;
    double h = sp->t[i + 1] - sp->t[i];
    double a = (sp->t[i + 1] - x) / h;
    double b = (x - sp->t[i]) / h;
    return a * sp->y[i] + b * sp->y[i + 1] +
           ((a * a * a - a) * sp->m[i] + (b * b * b - b) * sp->m[i + 1]) * h * h / 6.0;
}

// Newton-Raphson with bisection fallback for exact CSS cubic-bezier(x1,y1,x2,y2).
double sl_cubic_bezier(double x1, double y1, double x2, double y2, double u) {
    if (u <= 0.0) return 0.0;
    if (u >= 1.0) return 1.0;
    if (x1 == y1 && x2 == y2) return u;
    double lo = 0.0, hi = 1.0, s = u;
    for (int i = 0; i < 8; i++) {
        double mt = 1.0 - s;
        double x = 3.0 * mt * mt * s * x1 + 3.0 * mt * s * s * x2 + s * s * s;
        double err = x - u;
        if (fabs(err) < 1e-6) goto eval_y;
        double dx = 3.0 * mt * mt * x1 + 6.0 * mt * s * (x2 - x1) + 3.0 * s * s * (1.0 - x2);
        if (fabs(dx) < 1e-6) break;
        double next = s - err / dx;
        if (next <= lo || next >= hi) break;
        s = next;
    }
    for (int i = 0; i < 24; i++) {
        double mt = 1.0 - s;
        double x = 3.0 * mt * mt * s * x1 + 3.0 * mt * s * s * x2 + s * s * s;
        if (fabs(x - u) < 1e-6) break;
        if (x < u)
            lo = s;
        else
            hi = s;
        s = 0.5 * (lo + hi);
    }
eval_y:;
    double mt = 1.0 - s;
    return 3.0 * mt * mt * s * y1 + 3.0 * mt * s * s * y2 + s * s * s;
}

double sl_ease_sin_out(double t) {
    t = sl_clamp(t, 0.0, 1.0);
    return sin(t * (M_PI * 0.5));
}

double sl_stops_at(const double (*pts)[2], int n, double u) {
    if (n <= 0) return 0.0;
    if (u <= pts[0][0]) return pts[0][1];
    for (int i = 1; i < n; i++) {
        if (u <= pts[i][0]) {
            double span = pts[i][0] - pts[i - 1][0];
            if (span <= 0.0) return pts[i][1];
            return pts[i - 1][1] + (pts[i][1] - pts[i - 1][1]) * (u - pts[i - 1][0]) / span;
        }
    }
    return pts[n - 1][1];
}

// ---- GetProgress.ts wall-clock synchronization ----
void sl_clock_reset(struct sl_clock *c) { memset(c, 0, sizeof *c); }

static double sl_clamp_track(double pos_ms, double duration_ms) {
    if (!(pos_ms >= 0.0)) pos_ms = 0.0;
    if (duration_ms > 0.0 && pos_ms > duration_ms) pos_ms = duration_ms;
    return pos_ms;
}

void sl_clock_sample(struct sl_clock *c, uint64_t track_key, double position_ms, double sampled_wall_ms,
                     double fallback_pos_ms, bool is_playing) {
    if (!isfinite(position_ms) || position_ms < 0.0) return;
    if (!isfinite(sampled_wall_ms) || sampled_wall_ms <= 0.0) sampled_wall_ms = sl_now_ms();

    // Jump detector on optional fallback source (matches getLocalPosition stateJumped).
    bool fallback_jumped = false;
    if (isfinite(fallback_pos_ms)) {
        if (c->has_fallback_reading && c->last_fallback_playing && is_playing) {
            double expected = c->last_fallback_pos_ms + (sampled_wall_ms - c->last_fallback_at_ms);
            fallback_jumped = fabs(fallback_pos_ms - expected) > SL_LOCAL_ANCHOR_RESYNC_THRESHOLD_MS;
        }
        c->has_fallback_reading = true;
        c->last_fallback_pos_ms = fallback_pos_ms;
        c->last_fallback_at_ms = sampled_wall_ms;
        c->last_fallback_playing = is_playing;
    }

    bool raw_changed = !c->has_raw || c->last_raw_pos_ms != position_ms;
    c->has_raw = true;
    c->last_raw_pos_ms = position_ms;

    if (is_playing) {
        if (!c->last_change_at_ms) {
            c->last_change_at_ms = sampled_wall_ms;
            c->run_changes = raw_changed ? 1 : 0;
            c->using_fallback = false;
        } else if (raw_changed) {
            c->run_changes = (sampled_wall_ms - c->last_change_at_ms > SL_LOCAL_SOURCE_STALL_TIMEOUT_MS)
                                 ? 1
                                 : c->run_changes + 1;
            c->last_change_at_ms = sampled_wall_ms;
        }
        bool stalled = (sampled_wall_ms - c->last_change_at_ms) > SL_LOCAL_SOURCE_STALL_TIMEOUT_MS;
        if (stalled) c->run_changes = 0;

        if (c->using_fallback && c->run_changes >= SL_LOCAL_SOURCE_RECOVERY_STREAK)
            c->using_fallback = false;
        else if (stalled && isfinite(fallback_pos_ms))
            c->using_fallback = true;
    } else if (c->last_change_at_ms) {
        // Paused legitimately holds raw position: reset observation window, keep verdict.
        c->last_change_at_ms = sampled_wall_ms;
        c->run_changes = 0;
    }

    // Hold repeated local samples across normal polls, including the first
    // frame of a resume. Pear can suspend polling during a long pause.
    bool resumed = is_playing && !c->sync_playing &&
                   sampled_wall_ms - c->sync_at_ms > SL_LOCAL_SOURCE_STALL_TIMEOUT_MS;
    c->sync_playing = is_playing;
    if (c->using_fallback && is_playing && isfinite(fallback_pos_ms)) {
        c->has_sync = true;
        c->sync_pos_ms = fallback_pos_ms;
        c->sync_at_ms = sampled_wall_ms;
        c->sync_track = track_key;
        return;
    }

    bool anchor_stale = c->has_sync && is_playing && (c->sync_track != track_key || fallback_jumped);
    if (!c->has_sync || c->sync_pos_ms != position_ms || !is_playing || resumed || anchor_stale) {
        c->has_sync = true;
        c->sync_pos_ms = position_ms;
        c->sync_at_ms = sampled_wall_ms;
        c->sync_track = track_key;
    }
}

static double sl_normalize_progress(struct sl_clock *c, uint64_t track_key, double measured_ms,
                                    double now_wall_ms, double duration_ms, double rate, bool is_playing) {
    double measured = sl_clamp_track(measured_ms, duration_ms);
    if (!c->has_pred || c->pred_track != track_key || !is_playing) {
        c->has_pred = true;
        c->pred_track = track_key;
        c->pred_pos_ms = measured;
        c->pred_at_ms = now_wall_ms;
        return measured;
    }

    double elapsed = now_wall_ms - c->pred_at_ms;
    if (elapsed < 0.0) elapsed = 0.0;
    double predicted = c->pred_pos_ms + elapsed * (rate > 0.0 ? rate : 1.0);
    double error = measured - predicted;

    if (fabs(error) > SL_JITTER_RESYNC_THRESHOLD_MS) {
        // Seek, track change, or large discontinuity: snap immediately.
        predicted = measured;
    } else {
        // Proportional low-pass pull (zero steady-state lag, frame-rate independent).
        double alpha = 1.0 - exp(-elapsed / SL_JITTER_TIME_CONSTANT_MS);
        predicted += error * alpha;
    }

    predicted = sl_clamp_track(predicted, duration_ms);
    c->pred_track = track_key;
    c->pred_pos_ms = predicted;
    c->pred_at_ms = now_wall_ms;
    return predicted;
}

double sl_clock_progress(struct sl_clock *c, uint64_t track_key, double raw_pos_ms, double now_wall_ms,
                         double duration_ms, double playback_offset_ms, double rate, bool is_playing,
                         bool deterministic) {
    if (deterministic) return sl_clamp_track(raw_pos_ms - playback_offset_ms, duration_ms);
    if (!isfinite(now_wall_ms) || now_wall_ms <= 0.0) now_wall_ms = sl_now_ms();
    double r = rate > 0.0 ? rate : 1.0;

    if (!c->has_sync || c->sync_track != track_key) {
        double lead = is_playing ? SL_PROGRESS_POSITION_OFFSET_MS : 0.0;
        return sl_normalize_progress(c, track_key, raw_pos_ms + lead - playback_offset_ms, now_wall_ms,
                                     duration_ms, r, is_playing);
    }

    if (!is_playing) {
        return sl_normalize_progress(c, track_key, c->sync_pos_ms - playback_offset_ms, now_wall_ms,
                                     duration_ms, r, false);
    }

    double delta_ms = now_wall_ms - c->sync_at_ms;
    if (delta_ms < 0.0) delta_ms = 0.0;
    double final_pos = c->sync_pos_ms + delta_ms * r;
    return sl_normalize_progress(c, track_key, final_pos + SL_PROGRESS_POSITION_OFFSET_MS - playback_offset_ms,
                                 now_wall_ms, duration_ms, r, true);
}

// ---- Text & word preprocessing ----
static bool sl_is_rtl_cp(uint32_t cp) {
    return (cp >= 0x0590 && cp <= 0x05ff) || // Hebrew
           (cp >= 0x0600 && cp <= 0x06ff) || // Arabic
           (cp >= 0x0700 && cp <= 0x074f) || // Syriac
           (cp >= 0x0750 && cp <= 0x077f) || // Arabic Supplement
           (cp >= 0x0780 && cp <= 0x07bf) || // Thaana
           (cp >= 0x07c0 && cp <= 0x07ff) || // NKo
           (cp >= 0x08a0 && cp <= 0x08ff) || // Arabic Extended-A
           (cp >= 0xfb1d && cp <= 0xfb4f) || // Hebrew Presentation Forms
           (cp >= 0xfb50 && cp <= 0xfdff) || // Arabic Presentation Forms-A
           (cp >= 0xfe70 && cp <= 0xfeff);   // Arabic Presentation Forms-B
}

bool sl_is_rtl(const char *s, size_t len) {
    if (!s || !len) return false;
    const char *p = s, *end = s + len;
    while (p < end) {
        uint32_t cp = sl_utf8_next(&p, end);
        if (sl_is_rtl_cp(cp)) return true;
        // Stop on the first strong LTR character to match standard bidi base direction.
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
            (cp >= 0x00c0 && cp <= 0x02af) || (cp >= 0x0370 && cp <= 0x052f) ||
            (cp >= 0x3040 && cp <= 0x30ff) || (cp >= 0x4e00 && cp <= 0x9fff) ||
            (cp >= 0xac00 && cp <= 0xd7af) || (cp >= 0x0e00 && cp <= 0x0e7f))
            return false;
    }
    return false;
}

bool sl_is_unspaced_script(uint32_t cp) {
    return (cp >= 0x2e80 && cp <= 0x2eff) ||   // CJK Radicals Supplement
           (cp >= 0x3000 && cp <= 0x303f) ||   // CJK Symbols & Punctuation
           (cp >= 0x3040 && cp <= 0x309f) ||   // Hiragana
           (cp >= 0x30a0 && cp <= 0x30ff) ||   // Katakana
           (cp >= 0x31f0 && cp <= 0x31ff) ||   // Katakana Phonetic Extensions
           (cp >= 0x3400 && cp <= 0x4dbf) ||   // CJK Unified Ideographs Ext A
           (cp >= 0x4e00 && cp <= 0x9fff) ||   // CJK Unified Ideographs
           (cp >= 0xf900 && cp <= 0xfaff) ||   // CJK Compatibility Ideographs
           (cp >= 0xff65 && cp <= 0xff9f) ||   // Halfwidth Katakana
           (cp >= 0x20000 && cp <= 0x2ebef) || // CJK Unified Ideographs Ext B-F
           (cp >= 0x0e00 && cp <= 0x0e7f) ||   // Thai
           (cp >= 0x0e80 && cp <= 0x0eff) ||   // Lao
           (cp >= 0x1780 && cp <= 0x17ff) ||   // Khmer
           (cp >= 0x19e0 && cp <= 0x19ff) ||   // Khmer Symbols
           (cp >= 0x1000 && cp <= 0x109f) ||   // Myanmar
           (cp >= 0xa9e0 && cp <= 0xa9ff) ||   // Myanmar Ext-B
           (cp >= 0xaa60 && cp <= 0xaa7f);     // Myanmar Ext-A
}

bool sl_has_unspaced_script(const char *s, size_t len) {
    if (!s || !len) return false;
    const char *p = s, *end = s + len;
    while (p < end) {
        if (sl_is_unspaced_script(sl_utf8_next(&p, end))) return true;
    }
    return false;
}

static bool sl_is_dash_or_slash(uint32_t cp) {
    return cp == '-' || cp == '/' || (cp >= 0x2010 && cp <= 0x2015);
}

bool sl_starts_new_word(const char *prev, size_t prev_len, const char *next, size_t next_len) {
    if (prev && prev_len > 0) {
        const char *p = prev, *end = prev + prev_len;
        uint32_t last = 0;
        while (p < end) last = sl_utf8_next(&p, end);
        if (sl_is_dash_or_slash(last)) return true;
    }
    if (next && next_len > 0) {
        const char *p = next, *end = next + next_len;
        uint32_t first = sl_utf8_next(&p, end);
        if (sl_is_dash_or_slash(first)) return true;
    }
    return false;
}

// Brahmic viramas + ZWJ from SplitLetters.ts JoinsNextRegex.
static bool sl_joins_next(uint32_t cp) {
    switch (cp) {
    case 0x094d: // Devanagari
    case 0x09cd: // Bengali
    case 0x0a4d: // Gurmukhi
    case 0x0acd: // Gujarati
    case 0x0b4d: // Oriya
    case 0x0bcd: // Tamil
    case 0x0c4d: // Telugu
    case 0x0ccd: // Kannada
    case 0x0d4d: // Malayalam
    case 0x0dca: // Sinhala
    case 0x1039: // Myanmar
    case 0x17d2: // Khmer
    case 0x200d: // ZERO WIDTH JOINER
        return true;
    default:
        return false;
    }
}

// Combining marks that must stay attached to their preceding base glyph cluster.
static bool sl_is_extending_mark(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036f) ||   // Combining Diacritical Marks
           (cp >= 0x0483 && cp <= 0x0489) ||   // Cyrillic combining
           (cp >= 0x0591 && cp <= 0x05bd) ||   // Hebrew points
           cp == 0x05bf || cp == 0x05c1 || cp == 0x05c2 || cp == 0x05c4 || cp == 0x05c5 || cp == 0x05c7 ||
           (cp >= 0x0610 && cp <= 0x061a) ||   // Arabic combining
           (cp >= 0x064b && cp <= 0x065f) ||
           cp == 0x0670 || (cp >= 0x06d6 && cp <= 0x06ed) ||
           // Thai combining vowels & tone marks (critical: fixes broken Thai lyrics!)
           cp == 0x0e31 || cp == 0x0e33 || (cp >= 0x0e34 && cp <= 0x0e3a) || (cp >= 0x0e47 && cp <= 0x0e4e) ||
           // Lao combining vowels & tone marks
           cp == 0x0eb1 || cp == 0x0eb3 || (cp >= 0x0eb4 && cp <= 0x0ebc) || (cp >= 0x0ec8 && cp <= 0x0ecd) ||
           // Devanagari / Bengali / Gurmukhi / Gujarati / Oriya / Tamil / Telugu / Kannada / Malayalam / Sinhala
           (cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093a && cp <= 0x094f) || (cp >= 0x0951 && cp <= 0x0957) ||
           (cp >= 0x0962 && cp <= 0x0963) ||
           (cp >= 0x0981 && cp <= 0x0983) || (cp >= 0x09bc && cp <= 0x09cd) || cp == 0x09d7 ||
           (cp >= 0x09e2 && cp <= 0x09e3) ||
           (cp >= 0x0a01 && cp <= 0x0a03) || (cp >= 0x0a3c && cp <= 0x0a4d) || (cp >= 0x0a70 && cp <= 0x0a75) ||
           (cp >= 0x0a81 && cp <= 0x0a83) || (cp >= 0x0abc && cp <= 0x0acd) ||
           (cp >= 0x0b01 && cp <= 0x0b03) || (cp >= 0x0b3c && cp <= 0x0b4d) || (cp >= 0x0b55 && cp <= 0x0b57) ||
           (cp >= 0x0b82 && cp <= 0x0b82) || (cp >= 0x0bbe && cp <= 0x0bcd) || cp == 0x0bd7 ||
           (cp >= 0x0c00 && cp <= 0x0c04) || (cp >= 0x0c3e && cp <= 0x0c56) ||
           (cp >= 0x0c81 && cp <= 0x0c83) || (cp >= 0x0cbc && cp <= 0x0ccd) || (cp >= 0x0cd5 && cp <= 0x0cd6) ||
           (cp >= 0x0d00 && cp <= 0x0d03) || (cp >= 0x0d3b && cp <= 0x0d4d) || cp == 0x0d57 ||
           (cp >= 0x0d81 && cp <= 0x0d83) || (cp >= 0x0dca && cp <= 0x0ddf) ||
           // Myanmar
           (cp >= 0x102b && cp <= 0x103e) || (cp >= 0x1056 && cp <= 0x1059) ||
           (cp >= 0x105e && cp <= 0x1060) || (cp >= 0x1062 && cp <= 0x1064) ||
           (cp >= 0x1067 && cp <= 0x106d) || (cp >= 0x1071 && cp <= 0x1074) ||
           (cp >= 0x1082 && cp <= 0x108d) || cp == 0x108f ||
           // Khmer
           (cp >= 0x17b4 && cp <= 0x17d3) || cp == 0x17dd ||
           // Hangul Jamo medial/final & general combining
           (cp >= 0x1ab0 && cp <= 0x1aff) || (cp >= 0x1dc0 && cp <= 0x1dff) ||
           (cp >= 0x20d0 && cp <= 0x20ff) ||
           (cp >= 0xfe00 && cp <= 0xfe0f) ||   // Variation Selectors
           (cp >= 0xfe20 && cp <= 0xfe2f) ||   // Combining Half Marks
           (cp >= 0x1f3fb && cp <= 0x1f3ff) || // Emoji skin tone modifiers
           (cp >= 0xe0100 && cp <= 0xe01ef) || // Variation Selectors Supplement
           cp == 0x200c || cp == 0x200d;       // ZWNJ / ZWJ
}

int sl_split_letters(const char *s, size_t len, struct sl_letter *out, int cap) {
    if (!s || !len || cap <= 0) return 0;
    // Never split RTL words — preserves Arabic/Syriac cursive shaping.
    if (sl_is_rtl(s, len)) {
        out[0] = (struct sl_letter){0, (unsigned short)len, false};
        return 1;
    }

    int n = 0;
    const char *p = s, *end = s + len;
    uint32_t prev_last_cp = 0;
    bool prev_space = false;

    while (p < end) {
        const char *cp_start = p;
        uint32_t cp = sl_utf8_next(&p, end);
        size_t cp_len = (size_t)(p - cp_start);
        bool sp = sl_is_space_cp(cp);

        bool attach = false;
        if (n > 0) {
            if (sl_is_extending_mark(cp))
                attach = true;
            else if (sl_joins_next(prev_last_cp) && !sp)
                attach = true;
            else if (cp >= 0x1f1e6 && cp <= 0x1f1ff && prev_last_cp >= 0x1f1e6 && prev_last_cp <= 0x1f1ff &&
                     out[n - 1].len == 4)
                attach = true; // Regional indicator flag pair
        }

        if (attach) {
            out[n - 1].len = (unsigned short)(out[n - 1].len + cp_len);
            if (!sp) out[n - 1].is_space = false;
        } else {
            if (n >= cap) {
                // Fold tail into last cluster rather than truncating text.
                out[cap - 1].len = (unsigned short)((size_t)(end - (s + out[cap - 1].at)));
                break;
            }
            out[n++] = (struct sl_letter){(unsigned short)(cp_start - s), (unsigned short)cp_len, sp};
            prev_space = sp;
        }
        prev_last_cp = cp;
        (void)prev_space;
    }
    return n;
}

bool sl_is_letter_capable(enum sl_style style, int letter_count, double duration_ms, bool is_bg) {
    if (duration_ms < SL_LETTER_MIN_DURATION_MS) return false;
    if (style == SL_STYLE_BLOOM) {
        if (is_bg) return false;
        return letter_count >= SL_BLOOM_MIN_LETTERS && letter_count <= SL_BLOOM_MAX_LETTERS;
    }
    return true;
}

static bool sl_has_text(const char *s, size_t len) {
    const char *p = s, *end = s + len;
    while (p < end) {
        if (!sl_is_space_cp(sl_utf8_next(&p, end))) return true;
    }
    return false;
}

static bool sl_has_space(const char *s, size_t len) {
    if (!s) return false;
    const char *p = s, *end = s + len;
    while (p < end) {
        if (sl_is_space_cp(sl_utf8_next(&p, end))) return true;
    }
    return false;
}

static bool sl_run_is_one_word(const struct sl_syllable *run, int n) {
    for (int i = 0; i < n; i++) {
        if (!sl_has_text(run[i].text, run[i].text_len)) return false;
        if (sl_has_space(run[i].text, run[i].text_len)) return false;
        if (run[i].roman_len > 0 && sl_has_space(run[i].roman, run[i].roman_len)) return false;
        if (sl_has_unspaced_script(run[i].text, run[i].text_len)) return false;
    }
    return true;
}

static bool sl_run_is_steady(const struct sl_syllable *run, int n) {
    for (int i = 1; i < n; i++) {
        if (run[i].start_ms - run[i - 1].end_ms > SL_MAX_JOIN_GAP_MS) return false;
    }
    double duration = run[n - 1].end_ms - run[0].start_ms;
    size_t chars = 0;
    for (int i = 0; i < n; i++) chars += run[i].text_len;
    if (duration <= 0.0 || chars == 0) return false;
    for (int i = 0; i < n; i++) {
        double time_share = (run[i].end_ms - run[i].start_ms) / duration;
        double char_share = (double)run[i].text_len / (double)chars;
        if (time_share < char_share / SL_MAX_PACE_RATIO || time_share > char_share * SL_MAX_PACE_RATIO)
            return false;
    }
    return true;
}

int sl_join_split_words(const struct sl_syllable *in, int count, enum sl_join_mode mode, enum sl_style style,
                        bool is_bg, struct sl_syllable *out, int cap) {
    if (!in || count <= 0 || !out || cap <= 0) return 0;
    int n = 0;
    for (int i = 0; i < count && n < cap; i++) {
        if (mode == SL_JOIN_OFF) {
            out[n++] = in[i];
            continue;
        }
        int end = i;
        while (in[end].is_part_of_word && end + 1 < count && end - i < 15 &&
               !sl_starts_new_word(in[end].text, in[end].text_len, in[end + 1].text, in[end + 1].text_len)) {
            end++;
        }
        int run_len = end - i + 1;
        bool can_join = run_len > 1 && sl_run_is_one_word(in + i, run_len);
        if (can_join && mode == SL_JOIN_STEADY) can_join = sl_run_is_steady(in + i, run_len);
        if (can_join && mode == SL_JOIN_HELD) {
            double max_end = in[i].end_ms;
            int total_letters = 0;
            struct sl_letter tmp[64];
            for (int k = i; k <= end; k++) {
                if (in[k].end_ms > max_end) max_end = in[k].end_ms;
                total_letters += sl_split_letters(in[k].text, in[k].text_len, tmp, 64);
            }
            can_join = sl_is_letter_capable(style, total_letters, max_end - in[i].start_ms, is_bg);
        }
        if (can_join) {
            struct sl_syllable j = in[i];
            j.part_count = run_len;
            j.raw_start_ms = in[i].start_ms;
            double max_end = in[i].end_ms;
            struct sl_letter tmp[64];
            for (int k = 0; k < run_len; k++) {
                j.part_start[k] = in[i + k].start_ms;
                j.part_letters[k] = sl_split_letters(in[i + k].text, in[i + k].text_len, tmp, 64);
                if (in[i + k].end_ms > max_end) max_end = in[i + k].end_ms;
            }
            j.end_ms = max_end;
            j.raw_end_ms = max_end;
            j.text_len = (size_t)((in[end].text + in[end].text_len) - in[i].text);
            j.is_part_of_word = in[end].is_part_of_word;
            j.roman_part_of_word = in[end].roman_part_of_word;
            out[n++] = j;
        } else {
            for (int k = i; k <= end && n < cap; k++) out[n++] = in[k];
        }
        i = end;
    }
    return n;
}

void sl_emphasize_window(enum sl_style style, double start_ms, double end_ms, double *out_start, double *out_end) {
    double sub_start = (style == SL_STYLE_BLOOM) ? -21.0 : 0.0;
    double sub_end = (style == SL_STYLE_BLOOM) ? -40.0 : 250.0;
    double s = start_ms - sub_start;
    double e = end_ms - sub_end;
    if (style == SL_STYLE_BLOOM) {
        double sung = e - s;
        double min_len = sung * SL_BLOOM_EMPHASIS_MIN_SHARE;
        double trimmed = sung - SL_BLOOM_EMPHASIS_TRIM_MS;
        e = s + (trimmed > min_len ? trimmed : min_len);
    }
    if (e < s + 1.0) e = s + 1.0;
    *out_start = s;
    *out_end = e;
}

void sl_letter_times(int letter_count, double start_ms, double end_ms, const struct sl_syllable *lead,
                     bool keep_pace, double *out_start, double *out_end) {
    if (letter_count <= 0) return;
    double span = end_ms - start_ms;
    if (!keep_pace || !lead || lead->part_count <= 1) {
        for (int i = 0; i < letter_count; i++) {
            out_start[i] = start_ms + span * i / letter_count;
            out_end[i] = start_ms + span * (i + 1) / letter_count;
        }
        return;
    }
    double sung_start = lead->raw_start_ms;
    double sung_span = lead->raw_end_ms - sung_start;
    double scale = span / (sung_span > 1.0 ? sung_span : 1.0);
    double cursor = start_ms;
    int idx = 0;
    for (int p = 0; p < lead->part_count && idx < letter_count; p++) {
        double part_end = end_ms;
        if (p + 1 < lead->part_count) {
            double mapped = start_ms + (lead->part_start[p + 1] - sung_start) * scale;
            if (mapped < cursor) mapped = cursor;
            if (mapped > end_ms) mapped = end_ms;
            part_end = mapped;
        }
        int n = lead->part_letters[p] > 0 ? lead->part_letters[p] : 1;
        if (idx + n > letter_count || p == lead->part_count - 1) n = letter_count - idx;
        for (int i = 0; i < n; i++) {
            out_start[idx] = cursor + (part_end - cursor) * i / n;
            out_end[idx] = cursor + (part_end - cursor) * (i + 1) / n;
            idx++;
        }
        cursor = part_end;
    }
}

// ---- Spring renderer curves & helpers ----
const struct sl_spring_curves *sl_get_spring_curves(void) {
    static struct sl_spring_curves sc;
    static bool ready;
    if (ready) return &sc;

    sl_spline_init(&sc.word_scale, 3, (const double[]){0.0, 0.7, 1.0}, (const double[]){0.95, 1.04, 1.0});
    sl_spline_init(&sc.word_y, 3, (const double[]){0.0, 0.9, 1.0},
                   (const double[]){1.0 / 100.0, -1.0 / 60.0, 0.0});
    sl_spline_init(&sc.word_glow, 4, (const double[]){0.0, 0.15, 0.6, 1.0}, (const double[]){0.0, 1.0, 1.0, 0.0});

    sl_spline_init(&sc.letter_scale, 3, (const double[]){0.0, 0.7, 1.0}, (const double[]){0.95, 1.175, 1.0});
    sl_spline_init(&sc.letter_y, 3, (const double[]){0.0, 0.9, 1.0},
                   (const double[]){1.0 / 100.0, -1.0 / 56.0, 0.0});
    sc.letter_glow = sc.word_glow;

    sl_spline_init(&sc.dot_scale, 3, (const double[]){0.0, 0.7, 1.0}, (const double[]){0.75, 1.05, 1.0});
    sl_spline_init(&sc.dot_y, 3, (const double[]){0.0, 0.9, 1.0}, (const double[]){0.0, -0.12, 0.0});
    sl_spline_init(&sc.dot_glow, 3, (const double[]){0.0, 0.6, 1.0}, (const double[]){0.0, 1.0, 1.0});
    sl_spline_init(&sc.dot_opacity, 3, (const double[]){0.0, 0.6, 1.0}, (const double[]){0.35, 1.0, 1.0});

    sl_spline_init(&sc.line_glow, 3, (const double[]){0.0, 0.5, 1.0}, (const double[]){0.0, 1.0, 0.0});
    ready = true;
    return &sc;
}

// The envelope follows the authored interval. The spring itself supplies
// the tail, including for very short final syllables.
static double follow(struct sl_spring *s, const struct sl_spline *curve, double hz, double damping,
                     double cap, double start, double end, double ms, double dt) {
    if (!s) return sl_spring_eval_follow(curve, hz, damping, cap, start, end, ms);
    if (!s->f) {
        double rest = sl_spline_at(curve, ms >= end ? 1 : 0);
        sl_spring_init(s, rest, hz, damping, rest);
    }
    double goal = fmin(cap, sl_spline_at(curve, sl_line_fraction(ms, start, end)));
    sl_spring_set_goal(s, goal, false);
    return sl_spring_step(s, dt);
}

struct sl_pose sl_motion_sample(struct sl_motion *m, bool letter, double start, double end,
                                double word_end, double ms, double dt) {
    const struct sl_spring_curves *c = sl_get_spring_curves();
    double fraction = sl_line_fraction(ms, start, end);
    double scale = follow(m ? &m->scale : NULL, letter ? &c->letter_scale : &c->word_scale,
                          .88, letter ? .80 : .64, INFINITY, start, end, ms, dt);
    double y = follow(m ? &m->y : NULL, letter ? &c->letter_y : &c->word_y,
                      1.45, letter ? .75 : .52, INFINITY, start, end, ms, dt);
    double glow = follow(m ? &m->glow : NULL, &c->word_glow, 1.18, .56, letter ? 1 : INFINITY,
                         start, letter ? word_end : end, ms, dt);
    return (struct sl_pose){scale, letter ? 2 * y : y, fmax(0, glow),
                            letter ? sin(fraction * (M_PI / 2)) : fraction};
}

bool sl_motion_awake(const struct sl_motion *m) {
    return !sl_spring_can_sleep(&m->scale) || !sl_spring_can_sleep(&m->y) || !sl_spring_can_sleep(&m->glow);
}

bool sl_background_open(int lead, int backing, bool was_open, bool moving) {
    return lead == SL_ACTIVE || backing == SL_ACTIVE ||
           (was_open && !moving && lead == SL_SUNG && backing == SL_SUNG);
}

// The scroll anchor can be pinned to the first singer while the focus for
// optical falloff follows the last active row. Both singers stay sharp.
int sl_blur_focus(const struct sl_scroll_line *lines, int count, double ms, int fallback) {
    for (int i = count - 1; i >= 0; i--)
        if (sl_state_at(ms, lines[i].start_ms, lines[i].end_ms) == SL_ACTIVE) return i;
    return fallback;
}

double sl_spring_eval_follow(const struct sl_spline *sp, double freq, double damp, double cap_goal,
                             double start_ms, double end_ms, double now_ms) {
    double g0 = sl_spline_at(sp, 0.0);
    if (g0 > cap_goal) g0 = cap_goal;
    if (now_ms <= start_ms) return g0;

    struct sl_spring s;
    sl_spring_init(&s, g0, freq, damp, g0);
    double span = end_ms - start_ms;
    if (span < 1.0) span = 1.0;

    const double step_ms = 1000.0 / 240.0;
    const double step_s = step_ms * 0.001;
    double t = start_ms;
    double stop = now_ms < end_ms ? now_ms : end_ms;

    while (t + step_ms <= stop) {
        double g = sl_spline_at(sp, (t - start_ms) / span);
        if (g > cap_goal) g = cap_goal;
        sl_spring_set_goal(&s, g, false);
        sl_spring_step(&s, step_s);
        t += step_ms;
    }

    if (now_ms < end_ms) {
        double rem = (now_ms - t) * 0.001;
        if (rem > 0.0) {
            double g = sl_spline_at(sp, (t - start_ms) / span);
            if (g > cap_goal) g = cap_goal;
            sl_spring_set_goal(&s, g, false);
            sl_spring_step(&s, rem);
        }
        return s.p;
    }

    if (t < end_ms) {
        double g = sl_spline_at(sp, (t - start_ms) / span);
        if (g > cap_goal) g = cap_goal;
        sl_spring_set_goal(&s, g, false);
        sl_spring_step(&s, (end_ms - t) * 0.001);
    }
    double gend = sl_spline_at(sp, 1.0);
    if (gend > cap_goal) gend = cap_goal;
    sl_spring_set_goal(&s, gend, false);
    return sl_spring_step(&s, (now_ms - end_ms) * 0.001);
}

static double sl_spring_line_ease(double ms) { return sl_cubic_bezier(0.61, 1.0, 0.88, 1.0, ms / 200.0); }

double sl_spring_line_opacity(enum sl_line_state state, double ms, double start_ms, double end_ms) {
    if (state == SL_NOT_SUNG) return 0.51;
    double on = 0.51 + 0.49 * sl_spring_line_ease(ms - start_ms);
    if (state == SL_ACTIVE) return on;
    double was = 0.51 + 0.49 * sl_spring_line_ease(end_ms - start_ms);
    // Hold briefly (180ms) then ease out over 380ms so the last word's glow finishes cleanly.
    double u = sl_clamp((ms - end_ms - 180.0) / 380.0, 0.0, 1.0);
    double out = sl_cubic_bezier(0.39, 0.575, 0.565, 1.0, u);
    return was + (0.497 - was) * out;
}

static const double sl_collapse_stops[][2] = {
    {0.0, 0.0},     {0.094, -0.006}, {0.18, -0.029}, {0.433, -0.157}, {0.514, -0.185},
    {0.559, -0.189}, {0.6, -0.182},  {0.639, -0.163}, {0.676, -0.133}, {0.723, -0.074},
    {0.767, 0.006}, {0.85, 0.238},   {0.927, 0.566}, {1.0, 1.0}};

double sl_spring_dot_open(double ms, double start_ms, double end_ms) {
    if (ms < start_ms || ms >= end_ms) return 0.0;
    double open = sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, (ms - start_ms) / 300.0);
    double shut = ms - (end_ms - 500.0);
    if (shut > 0.0) open *= 1.0 - sl_stops_at(sl_collapse_stops, (int)(sizeof(sl_collapse_stops) / sizeof(sl_collapse_stops[0])), shut / 400.0);
    return open;
}

double sl_spring_dot_room(double ms, double start_ms, double end_ms) {
    if (ms < start_ms || ms >= end_ms) return 0.0;
    double span = end_ms - start_ms;
    double fade = span < 600.0 ? span * 0.5 : 300.0;
    if (fade < 1.0) return 1.0;
    if (ms < start_ms + fade) return sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, (ms - start_ms) / fade);
    if (ms > end_ms - fade) return 1.0 - sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, (ms - (end_ms - fade)) / fade);
    return 1.0;
}

double sl_spring_blur_px(int line_distance) {
    if (line_distance <= 0) return 0.0;
    double b = SL_BLUR_MULTIPLIER * (double)line_distance;
    return b > SL_BLUR_MAX_PX ? SL_BLUR_MAX_PX : b;
}

struct sl_caption sl_spring_caption(enum sl_line_state state, double ms, double start_ms, double end_ms) {
    // Spring line mode transitions both properties in 200 ms. A short line
    // starts its release from the scale and opacity actually reached.
    if (state == SL_NOT_SUNG) return (struct sl_caption){1, .51};
    double on = sl_cubic_bezier(.37, 0, .63, 1, (fmin(ms, end_ms) - start_ms) / 200);
    double off = state == SL_SUNG ? sl_cubic_bezier(.37, 0, .63, 1, (ms - end_ms) / 200) : 0;
    return (struct sl_caption){1 + .05 * on * (1 - off), (.51 + .49 * on) * (1 - off) + .497 * off};
}

// ---- Bloom renderer exact math ----
double sl_bloom_lift(double elapsed_ms) {
    if (elapsed_ms <= 0.0) return 0.0;
    double w = SL_BLOOM_LIFT_OMEGA;
    double z = SL_BLOOM_LIFT_DAMPING;
    double t = elapsed_ms * 0.001;
    double decay = exp(-z * w * t);
    if (decay < 1e-4) return 1.0;
    double wd = w * sqrt(1.0 - z * z);
    return 1.0 - decay * (cos(wd * t) + ((z * w) / wd) * sin(wd * t));
}

double sl_bloom_sung_alpha(enum sl_line_state state, double ms, double start_ms, double end_ms, bool is_bg) {
    double lit = is_bg ? SL_BLOOM_BG_LIT_ALPHA : SL_BLOOM_LIT_ALPHA;
    if (state == SL_NOT_SUNG) return SL_BLOOM_UNLIT_ALPHA;
    if (state == SL_ACTIVE) {
        (void)start_ms;
        return lit;
    }
    // transition: --SLR_SungAlpha 0.35s cubic-bezier(0.39, 0.575, 0.565, 1) 0.25s
    double u = (ms - end_ms - SL_BLOOM_SUNG_DIM_DELAY_MS) / SL_BLOOM_SUNG_DIM_DURATION_MS;
    if (u <= 0.0) return lit;
    if (u >= 1.0) return SL_BLOOM_UNLIT_ALPHA;
    double e = sl_cubic_bezier(0.39, 0.575, 0.565, 1.0, u);
    return lit + (SL_BLOOM_UNLIT_ALPHA - lit) * e;
}

double sl_bloom_line_scale(enum sl_line_state state, double ms, double start_ms, double end_ms, bool bloom_focus) {
    // Mixed.css:1737-1748 — scale 0.98 -> 1.0, cubic-bezier(0.4, 0.1, 0, 1),
    // 0.5s enter with 0.15s delay, 0.35s exit with 0.05s delay.
    if (state == SL_ACTIVE || bloom_focus) {
        double u = (ms - start_ms - 150.0) / SL_BLOOM_LINE_ENTER_MS;
        return 0.98 + 0.02 * sl_cubic_bezier(0.4, 0.1, 0.0, 1.0, u);
    }
    if (state == SL_SUNG) {
        double was = 0.98 + 0.02 * sl_cubic_bezier(0.4, 0.1, 0.0, 1.0, (end_ms - start_ms - 150.0) / SL_BLOOM_LINE_ENTER_MS);
        double u = (ms - end_ms - 50.0) / SL_BLOOM_LINE_EXIT_MS;
        return was + (0.98 - was) * sl_cubic_bezier(0.4, 0.1, 0.0, 1.0, u);
    }
    return 0.98;
}

double sl_bloom_line_mode_alpha(enum sl_line_state state, double ms, double start_ms, double end_ms) {
    // Bloom Line-synced mode: 0.3s fade-up, 0.4s fade-down, cubic-bezier(0.33, 0, 0.2, 1).
    if (state == SL_NOT_SUNG) return SL_BLOOM_UNLIT_ALPHA;
    if (state == SL_ACTIVE) {
        double e = sl_cubic_bezier(0.33, 0.0, 0.2, 1.0, (ms - start_ms) / 300.0);
        return SL_BLOOM_UNLIT_ALPHA + (SL_BLOOM_LIT_ALPHA - SL_BLOOM_UNLIT_ALPHA) * e;
    }
    double e = sl_cubic_bezier(0.33, 0.0, 0.2, 1.0, (ms - end_ms) / 400.0);
    return SL_BLOOM_LIT_ALPHA + (SL_BLOOM_UNLIT_ALPHA - SL_BLOOM_LIT_ALPHA) * e;
}

void sl_bloom_flame(int n, const double *widths_em, double start_ms, double end_ms, double position_ms,
                    struct sl_flame_state *out) {
    if (n <= 0) {
        out->rest = 0;
        out->count = 0;
        return;
    }
    if (n > SL_FLAME_MAX) n = SL_FLAME_MAX;
    double duration = end_ms - start_ms;
    if (duration < 1.0) duration = 1.0;

    double phase = duration < SL_BLOOM_EMPHASIS_MAX_PHASE_MS ? duration : SL_BLOOM_EMPHASIS_MAX_PHASE_MS;
    double stagger = (SL_BLOOM_EMPHASIS_STAGGER * duration) / (double)n;
    if (stagger > SL_BLOOM_EMPHASIS_MAX_STAGGER_MS) stagger = SL_BLOOM_EMPHASIS_MAX_STAGGER_MS;
    double hold_ms = (2.0 * duration) / (double)n;
    double peak = SL_BLOOM_EMPHASIS_SCALE *
                  (sl_clamp(duration / SL_BLOOM_EMPHASIS_FROM_MS, 1.0,
                            SL_BLOOM_EMPHASIS_TO_MS / SL_BLOOM_EMPHASIS_FROM_MS) -
                   1.0);
    double held = sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, fmin(1.0, hold_ms / phase));
    double elapsed = position_ms - start_ms;

    if (elapsed <= 0.0) {
        out->rest = 0;
        out->count = n;
        for (int i = 0; i < n; i++) {
            out->scale[i] = 1.0;
            out->x_em[i] = 0.0;
            out->y_em[i] = 0.0;
            out->glow[i] = 0.0;
            out->moving[i] = false;
        }
        return;
    }
    double last_at = elapsed - (double)(n - 1) * stagger;
    if (last_at >= hold_ms + phase && sl_bloom_lift(last_at) == 1.0) {
        out->rest = 1;
        out->count = n;
        for (int i = 0; i < n; i++) {
            out->scale[i] = 1.0;
            out->x_em[i] = 0.0;
            out->y_em[i] = -SL_BLOOM_LIFT_EM;
            out->glow[i] = 0.0;
            out->moving[i] = false;
        }
        return;
    }

    out->rest = -1;
    out->count = n;
    double half[SL_FLAME_MAX];
    for (int i = 0; i < n; i++) {
        double at = elapsed - (double)i * stagger;
        double amount = 0.0;
        if (at > 0.0 && at < hold_ms)
            amount = sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, fmin(1.0, at / phase));
        else if (at >= hold_ms)
            amount = held * (1.0 - sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, fmin(1.0, (at - hold_ms) / phase)));
        double lift = sl_bloom_lift(at);
        out->scale[i] = 1.0 + peak * amount;
        out->glow[i] = SL_BLOOM_EMPHASIS_GLOW_ALPHA * amount;
        out->y_em[i] = -SL_BLOOM_LIFT_EM * lift;
        out->moving[i] = (at < hold_ms + phase) || (lift < 1.0);
        out->x_em[i] = 0.0;
        double w_em = widths_em ? widths_em[i] : 0.0;
        half[i] = ((out->scale[i] - 1.0) * w_em) * 0.5;
    }

    // Center-outward sideways neighbor push (exact copy of getRefreshedFlame).
    double middle = (n % 2 == 0) ? (double)n * 0.5 - 0.5 : floor((double)n * 0.5);
    bool mid_is_int = (n % 2 != 0);
    int left_start = mid_is_int ? (int)middle - 1 : (int)floor(middle);
    int right_start = mid_is_int ? (int)middle + 1 : (int)ceil(middle);

    for (int i = left_start; i >= 0; i--) {
        double push = half[i];
        if ((double)(i + 1) <= middle) push += half[i + 1];
        if ((double)(i + 1) < middle) push += fabs(out->x_em[i + 1]);
        out->x_em[i] = -push * 0.5;
    }
    for (int i = right_start; i < n; i++) {
        double push = half[i];
        if ((double)(i - 1) >= middle) push += half[i - 1];
        if ((double)(i - 1) > middle) push += fabs(out->x_em[i - 1]);
        out->x_em[i] = push * 0.5;
    }
}

double sl_bloom_sweep_reach(bool is_letter_group, bool row_end, int letters) {
    if (is_letter_group) return letters <= 2 ? 0.25 : 0.12;
    if (row_end) return 1.0;
    return letters <= 2 ? 0.5 : 0.25;
}

void sl_bloom_sweep_update(int count, const struct sl_sweep_span *spans, double fade_px, double position_ms,
                           double *out_edges) {
    double half = fade_px * 0.5;
    double reached = -INFINITY;
    double carried = -INFINITY;
    for (int i = 0; i < count; i++) {
        const struct sl_sweep_span *sp = &spans[i];
        if (sp->is_dot) {
            out_edges[i] = -INFINITY;
            continue;
        }
        double start = sp->x - half;
        double from = sp->row_start ? start : fmax(start, carried);
        double to = fmax(from, sp->x + sp->w + fade_px * sp->reach - half);
        carried = to;
        double at = -INFINITY;
        if (position_ms >= sp->end_ms) {
            at = to;
            double lit = sp->x + sp->w + half;
            if (sp->row_end && to < lit) {
                double rush = (position_ms - sp->end_ms) / SL_BLOOM_SWEEP_RUSH_MS;
                if (rush > 1.0) rush = 1.0;
                at = to + (lit - to) * rush;
            }
        } else if (position_ms > sp->start_ms) {
            double len = sp->end_ms - sp->start_ms;
            double share = sp->has_paced_share
                               ? sl_clamp(sp->paced_share, 0.0, 1.0)
                               : (len > 0.0 ? (position_ms - sp->start_ms) / len : 1.0);
            at = from + (to - from) * share;
        }
        out_edges[i] = at;
        if (at > reached) reached = at;
    }

    double before = -INFINITY;
    for (int i = 0; i < count; i++) {
        const struct sl_sweep_span *sp = &spans[i];
        if (sp->is_dot) continue;
        if (sp->row_start) before = -INFINITY;
        double at = out_edges[i];
        if (position_ms >= sp->end_ms)
            out_edges[i] = reached;
        else if (position_ms <= sp->start_ms)
            out_edges[i] = before;
        if (at > before) before = at;
    }
}

double sl_bloom_sweep_gradient_pos(double edge, double x, double width, double fade_px) {
    if (!isfinite(edge) || edge < -1e20) return -50.0;
    double denom = width + fade_px;
    if (denom <= 0.0) return 100.0;
    double rest = (width + fade_px * 0.5 - (edge - x)) / denom;
    return sl_clamp(100.0 - 150.0 * rest, -50.0, 100.0);
}

double sl_bloom_letter_tone(double gradient_pos) {
    double lit = sl_clamp((gradient_pos + 50.0) / 150.0, 0.0, 1.0);
    return SL_BLOOM_UNLIT_ALPHA + (SL_BLOOM_LIT_ALPHA - SL_BLOOM_UNLIT_ALPHA) * lit;
}

static double sl_dot_fill_ease(double u) { return sl_cubic_bezier(0.0, 0.25, 1.0, 0.58, u); }
static double sl_dot_exit_ease(double u) { return sl_cubic_bezier(0.25, 0.0, 1.0, 0.2, u); }
static double sl_dot_breath_ease(double u) { return sl_cubic_bezier(0.5, 0.02, 0.42, 0.98, u); }

static double sl_dot_breath(double x) {
    double extra = SL_BLOOM_DOT_BREATH_SCALE;
    return x < 0.5 ? 1.0 + extra * sl_dot_breath_ease(x * 2.0)
                   : 1.0 + extra - extra * sl_dot_breath_ease((x - 0.5) * 2.0);
}

void sl_bloom_dot_eval(int index, int count, double line_start_ms, double line_end_ms, double position_ms,
                       struct sl_bloom_dot_state *out) {
    if (count < 1) count = 1;
    double elapsed = position_ms - line_start_ms;
    double exit_at = line_end_ms - line_start_ms - SL_BLOOM_PRE_HIDDEN_DOT_MS - SL_BLOOM_DOT_EXIT_GROW_MS;
    if (exit_at < 0.0) exit_at = 0.0;
    double share = (exit_at + SL_BLOOM_DOT_EXIT_GROW_MS) / (double)count;
    if (share < 1.0) share = 1.0;

    double fill;
    if (index < count - 1) {
        fill = sl_dot_fill_ease(sl_clamp((elapsed - index * share) / share, 0.0, 1.0));
    } else {
        double from = index * share;
        double room = exit_at - from;
        if (room < 1.0) room = 1.0;
        double reached = fmin(1.0, room / share);
        fill = elapsed < exit_at ? reached * sl_dot_fill_ease(sl_clamp((elapsed - from) / room, 0.0, 1.0))
                                 : reached + (1.0 - reached) * sl_clamp((elapsed - exit_at) / SL_BLOOM_DOT_EXIT_GROW_MS, 0.0, 1.0);
    }

    double enter_t = sl_clamp((elapsed - index * SL_BLOOM_DOT_ENTER_STAGGER_MS) / SL_BLOOM_DOT_ENTER_MS, 0.0, 1.0);
    double enter = enter_t * enter_t;
    out->opacity = (SL_BLOOM_DOT_DIM + (SL_BLOOM_DOT_LIT - SL_BLOOM_DOT_DIM) * fill) * enter;

    int cycles = (int)floor(exit_at / SL_BLOOM_DOT_BREATH_MS);
    double length = cycles >= 1 ? exit_at / (double)cycles : 1.0;
    double breath_at = cycles >= 1 ? sl_dot_breath(fmod(sl_clamp(elapsed, 0.0, exit_at), length) / length) : 1.0;

    if (elapsed < exit_at) {
        out->group_scale = breath_at;
        out->group_opacity = 1.0;
    } else if (elapsed < exit_at + SL_BLOOM_DOT_EXIT_GROW_MS) {
        double from = cycles >= 1 ? sl_dot_breath(fmod(exit_at, length) / length) : 1.0;
        double top = 1.0 + SL_BLOOM_DOT_BREATH_SCALE;
        out->group_scale = from + (top - from) * sl_cubic_bezier(0.25, 0.1, 0.25, 1.0, (elapsed - exit_at) / SL_BLOOM_DOT_EXIT_GROW_MS);
        out->group_opacity = 1.0;
    } else {
        double x = sl_dot_exit_ease(sl_clamp((elapsed - exit_at - SL_BLOOM_DOT_EXIT_GROW_MS) / SL_BLOOM_DOT_EXIT_SHRINK_MS, 0.0, 1.0));
        out->group_scale = 1.0 + SL_BLOOM_DOT_BREATH_SCALE + (SL_BLOOM_DOT_EXIT_SCALE - 1.0 - SL_BLOOM_DOT_BREATH_SCALE) * x;
        out->group_opacity = 1.0 - x;
    }
}

void sl_bloom_scroll_timing(double prev_end_ms, double next_start_ms, double *out_ms, double *out_lead_ms) {
    if (!isfinite(next_start_ms)) {
        *out_ms = SL_BLOOM_SCROLL_MAX_MS;
        *out_lead_ms = 0.0;
        return;
    }
    double room = next_start_ms - prev_end_ms;
    double gap = sl_clamp(room, SL_BLOOM_SCROLL_GAP_FROM_MS, SL_BLOOM_SCROLL_GAP_TO_MS);
    double share = (gap - SL_BLOOM_SCROLL_GAP_FROM_MS) / (SL_BLOOM_SCROLL_GAP_TO_MS - SL_BLOOM_SCROLL_GAP_FROM_MS);
    double ms = round(SL_BLOOM_SCROLL_MIN_MS + (SL_BLOOM_SCROLL_MAX_MS - SL_BLOOM_SCROLL_MIN_MS) * share);
    *out_ms = ms;
    *out_lead_ms = fmin(ms, fmax(0.0, room));
}

// ---- Scroll Targeting (ScrollTarget.ts) ----
static int sl_resolve_to_lead(const struct sl_scroll_line *lines, int index) {
    int i = index;
    while (i > 0 && lines[i].is_bg) i--;
    return i;
}

static double sl_group_end_time(const struct sl_scroll_line *lines, int count, int lead_idx) {
    double end = lines[lead_idx].end_ms;
    for (int i = lead_idx + 1; i < count && lines[i].is_bg; i++) {
        if (lines[i].end_ms > end) end = lines[i].end_ms;
    }
    return end;
}

static int sl_lookahead_line(const struct sl_scroll_line *lines, int count, int lead_idx) {
    int remaining = SL_PIN_LOOKAHEAD;
    for (int i = lead_idx + 1; i < count; i++) {
        if (lines[i].is_bg) continue;
        if (--remaining == 0) return i;
    }
    return -1;
}

static double sl_words_start_time(const struct sl_scroll_line *line) {
    return line->lead_word_start_ms > line->start_ms ? line->lead_word_start_ms : line->start_ms;
}

static bool sl_has_lead_between(const struct sl_scroll_line *lines, int from, int to) {
    for (int i = from + 1; i < to; i++) {
        if (!lines[i].is_bg) return true;
    }
    return false;
}

int sl_pick_scroll_line(const struct sl_scroll_line *lines, int count, double position_ms) {
    if (!lines || count <= 0) return -1;
    // Track front lead and active leads without heap allocation.
    int front_lead = -1;
    for (int i = 0; i < count; i++) {
        if (lines[i].start_ms <= position_ms && lines[i].end_ms >= position_ms) {
            int lead = sl_resolve_to_lead(lines, i);
            if (lead > front_lead) front_lead = lead;
        }
    }
    if (front_lead < 0) return -1;

    int first_lead = -1, last_lead = -1;
    for (int i = 0; i < count; i++) {
        if (!(lines[i].start_ms <= position_ms && lines[i].end_ms >= position_ms)) continue;
        int lead = sl_resolve_to_lead(lines, i);
        if (lines[i].is_bg && lead < front_lead) continue;
        if (first_lead < 0) first_lead = lead;
        last_lead = lead;
    }
    if (first_lead < 0) return -1;

    int lookahead = sl_lookahead_line(lines, count, first_lead);
    if (lookahead < 0 || sl_group_end_time(lines, count, first_lead) <= sl_words_start_time(&lines[lookahead])) {
        return first_lead;
    }
    return sl_has_lead_between(lines, first_lead, last_lead) ? last_lead : first_lead;
}

// ---- Scroll controller & Bloom cascade ripple ----
void sl_scroll_reset(struct sl_scroll_controller *sc) {
    memset(sc, 0, sizeof *sc);
    sc->pending_line = -1;
    sc->last_line = -1;
}

void sl_scroll_user_wheel(struct sl_scroll_controller *sc, double delta_px, double now_ms) {
    sc->user_scrolling = true;
    sc->last_user_scroll_ms = now_ms;
    sc->user_offset_px += delta_px;
    sc->force_glide = false;
    sc->cascade_active = false;
    memset(sc->cascade_row_active, 0, sizeof sc->cascade_row_active);
}

void sl_scroll_resume(struct sl_scroll_controller *sc, double now_ms) {
    (void)now_ms;
    sc->user_scrolling = false;
    sc->last_user_scroll_ms = 0.0;
    sc->user_offset_px = 0.0;
    sc->scroll_to_active_dir = 0;
}

// Untimed pages use a top offset, not a cue index. Consume wheel deltas
// once so reversing direction at either end responds immediately.
double sl_static_scroll(struct sl_scroll_controller *sc, double target, double limit,
                        double height, double position_ms, double now_ms, bool automatic) {
    double pos = sc->smooth_spring.p;
    double dt = sl_clamp(now_ms - sc->last_step_ms, 0, 100);
    bool snap = !sc->spring_ready || sc->snap_next ||
                fabs(position_ms - sc->last_position_ms) > SL_DRASTIC_POSITION_MS;
    sc->spring_ready = true;
    sc->snap_next = false;
    sc->last_step_ms = now_ms;
    sc->last_position_ms = position_ms;
    target = sl_clamp(target, 0, limit);
    if (sc->user_scrolling) {
        pos = sl_clamp(pos + sc->user_offset_px, 0, limit);
        sc->user_offset_px = 0;
        bool far = fabs(target - pos) > height * .5;
        sc->scroll_to_active_dir = automatic && far ? (target < pos ? -1 : 1) : 0;
        if (automatic && !far && now_ms - sc->last_user_scroll_ms > SL_USER_SCROLL_COOLDOWN_MS)
            sl_scroll_resume(sc, now_ms);
    }
    if (automatic && !sc->user_scrolling) {
        if (snap || fabs(target - pos) < .1) pos = target;
        else pos += (target - pos) * -expm1(-dt / 200);
    }
    sc->smooth_spring.p = sl_clamp(pos, 0, limit);
    return sc->smooth_spring.p;
}

void sl_scroll_cascade_trigger(struct sl_scroll_controller *sc, int anchor_row, int row_count,
                               double from_y, double to_y, double viewport_h, double now_ms,
                               bool timed_mode, double bloom_duration_ms,
                               const double *row_bottom_y) {
    if (row_count <= 0 || viewport_h <= 0.0) return;
    double delta_y = to_y - from_y;
    if (fabs(delta_y) < 0.5) return;
    if (fabs(delta_y) > viewport_h * SL_CASCADE_MAX_JUMP) {
        sc->cascade_active = false;
        memset(sc->cascade_row_active, 0, sizeof sc->cascade_row_active);
        return;
    }
    if (row_count > SL_CASCADE_MAX_ROWS) row_count = SL_CASCADE_MAX_ROWS;
    static const double bloom_delays[4] = {25.0, 44.0, 56.0, 63.0};
    double delay = 0.0;
    double step = SL_CASCADE_STEP_MS;
    double dur = bloom_duration_ms > 1.0 ? bloom_duration_ms : SL_BLOOM_SCROLL_MAX_MS;

    sc->cascade_active = true;
    sc->cascade_timed = timed_mode;
    sc->cascade_anchor = anchor_row;
    sc->cascade_scroll = to_y;
    sc->cascade_last_ms = now_ms;

    for (int i = 0; i < row_count; i++) {
        double cur_p = sc->cascade_row_active[i] ? sc->cascade_p[i] : from_y;
        sc->cascade_row_active[i] = true;
        sc->cascade_p[i] = cur_p;

        if (timed_mode) {
            int below = i - anchor_row;
            double d = below > 0 ? bloom_delays[(below > 4 ? 4 : below) - 1] : 0.0;
            sc->cascade_v[i] = 0.0;
            sc->cascade_goal[i] = to_y;
            sc->cascade_next[i] = to_y;
            sc->cascade_tween_from[i] = cur_p;
            sc->cascade_at[i] = now_ms + d;
            sc->cascade_tween_dur[i] = dur;
        } else {
            sc->cascade_tween_dur[i] = 0.0;
            if (row_bottom_y && (row_bottom_y[i] - from_y <= 0.0)) {
                sc->cascade_goal[i] = to_y;
                sc->cascade_next[i] = to_y;
                sc->cascade_at[i] = 0.0;
            } else {
                sc->cascade_next[i] = to_y;
                sc->cascade_at[i] = now_ms + delay;
                delay += step;
                if (i >= anchor_row) step *= SL_CASCADE_STEP_FALLOFF;
            }
        }
    }
    for (int i = row_count; i < SL_CASCADE_MAX_ROWS; i++) {
        sc->cascade_row_active[i] = false;
    }
}

bool sl_scroll_cascade_step(struct sl_scroll_controller *sc, int row_count, double now_ms) {
    if (!sc->cascade_active) return false;
    if (row_count > SL_CASCADE_MAX_ROWS) row_count = SL_CASCADE_MAX_ROWS;
    double elapsed = (now_ms - sc->cascade_last_ms) * 0.001;
    if (elapsed > SL_CASCADE_MAX_ELAPSED) elapsed = SL_CASCADE_MAX_ELAPSED;
    if (elapsed < 0.0) elapsed = 0.0;
    sc->cascade_last_ms = now_ms;

    bool any_moving = false;
    for (int i = 0; i < row_count; i++) {
        if (!sc->cascade_row_active[i]) continue;
        if (sc->cascade_tween_dur[i] > 0.0) {
            double u = sl_clamp((now_ms - sc->cascade_at[i]) / sc->cascade_tween_dur[i], 0.0, 1.0);
            double e = sl_cubic_bezier(0.4, 0.1, 0.0, 1.0, u);
            sc->cascade_p[i] = sc->cascade_tween_from[i] + (sc->cascade_goal[i] - sc->cascade_tween_from[i]) * e;
            if (u >= 1.0 && sc->cascade_goal[i] == sc->cascade_scroll) {
                sc->cascade_p[i] = sc->cascade_goal[i];
                sc->cascade_row_active[i] = false;
            } else {
                any_moving = true;
            }
            continue;
        }
        if (sc->cascade_at[i] > 0.0 && now_ms >= sc->cascade_at[i]) {
            sc->cascade_goal[i] = sc->cascade_next[i];
            sc->cascade_at[i] = 0.0;
        }
        double rem = elapsed;
        while (rem > 0.0) {
            double dt = rem > SL_CASCADE_MAX_STEP ? SL_CASCADE_MAX_STEP : rem;
            struct sl_spring sp;
            sl_spring_init(&sp, sc->cascade_p[i], SL_CASCADE_FREQUENCY, 1.0, sc->cascade_goal[i]);
            sp.v = sc->cascade_v[i];
            sl_spring_step(&sp, dt);
            sc->cascade_p[i] = sp.p;
            sc->cascade_v[i] = sp.v;
            rem -= dt;
        }
        bool home = sc->cascade_at[i] == 0.0 &&
                    sc->cascade_goal[i] == sc->cascade_scroll &&
                    fabs(sc->cascade_p[i] - sc->cascade_goal[i]) < SL_CASCADE_SETTLE_PX &&
                    fabs(sc->cascade_v[i]) < SL_CASCADE_SETTLE_SPEED;
        if (home) {
            sc->cascade_p[i] = sc->cascade_goal[i];
            sc->cascade_v[i] = 0.0;
            sc->cascade_row_active[i] = false;
        } else {
            any_moving = true;
        }
    }
    if (!any_moving) sc->cascade_active = false;
    return any_moving;
}

double sl_scroll_cascade_row_offset(const struct sl_scroll_controller *sc, int row) {
    if (!sc->cascade_active || row < 0 || row >= SL_CASCADE_MAX_ROWS || !sc->cascade_row_active[row]) return 0.0;
    return sc->cascade_scroll - sc->cascade_p[row];
}
