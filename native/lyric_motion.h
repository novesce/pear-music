// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// Word-by-word lyric motion in the manner of Spicy Lyrics' default "Spring"
// style. Only its published numbers are used (the curves' knots, spring
// frequencies and damping, glow and blur amounts); the code is our own.
//
// Each word or syllable has a few springs: scale, a lift in em and a glow.
// While the word is sung each spring chases a smooth curve of the word's
// progress; before it the spring rests on the curve's start, after it on
// the curve's end. Rather than carry spring state from frame to frame, the
// value at a moment is simulated from the word's start every frame: the
// same instant always draws the same picture, whatever the frame rate, a
// dropped frame, a pause or a seek, so motion cannot stutter or drift.
#include <math.h>
#include <stdbool.h>

// One spring step: x'' = ω²(g − x) − 2ζω x', ω = 2πf, with the goal g held
// over the step. (x − g, v) maps linearly onto itself:
// [y1 v1] = [a b; c d] [y0 v0].
struct spring_map {
    double a, b, c, d;
};
static inline struct spring_map spring_map(double hz, double zeta, double dt) {
    double w = 2 * M_PI * hz, k = zeta * w;
    struct spring_map m;
    if (zeta < 1 - 1e-9) {
        double wd = w * sqrt(1 - zeta * zeta), e = exp(-k * dt), co = cos(wd * dt), si = sin(wd * dt);
        m = (struct spring_map){e * (co + k / wd * si), e * si / wd, -e * w * w / wd * si, e * (co - k / wd * si)};
    } else if (zeta > 1 + 1e-9) {
        double s = w * sqrt(zeta * zeta - 1), r1 = -k + s, r2 = -k - s;
        double e1 = exp(r1 * dt), e2 = exp(r2 * dt), q = r1 - r2;
        // y = c1 e^(r1 t) + c2 e^(r2 t), c1 = (v0 − r2 y0)/q, c2 = y0 − c1.
        m = (struct spring_map){(-r2 * e1 + r1 * e2) / q, (e1 - e2) / q, (-r2 * r1 * e1 + r1 * r2 * e2) / q,
                                (r1 * e1 - r2 * e2) / q};
    } else {
        double e = exp(-w * dt);
        m = (struct spring_map){e * (1 + w * dt), e * dt, -e * w * w * dt, e * (1 - w * dt)};
    }
    return m;
}

// A natural cubic spline through up to six knots, as the curves are given.
struct curve {
    int n;
    double t[6], y[6], m[6]; // m: second derivatives, zero at both ends
};
static inline struct curve curve_make(int n, const double *t, const double *y) {
    struct curve c = {.n = n};
    for (int i = 0; i < n; i++) c.t[i] = t[i], c.y[i] = y[i];
    if (n < 3) return c;
    // Tridiagonal solve for the inner second derivatives.
    double cp[6] = {0}, dp[6] = {0};
    for (int i = 1; i < n - 1; i++) {
        double h0 = t[i] - t[i - 1], h1 = t[i + 1] - t[i];
        double a = h0, b = 2 * (h0 + h1), cc = h1;
        double r = 6 * ((y[i + 1] - y[i]) / h1 - (y[i] - y[i - 1]) / h0);
        double den = b - a * cp[i - 1];
        cp[i] = cc / den;
        dp[i] = (r - a * dp[i - 1]) / den;
    }
    for (int i = n - 2; i >= 1; i--) c.m[i] = dp[i] - cp[i] * c.m[i + 1];
    return c;
}
static inline double curve_at(const struct curve *c, double x) {
    if (x <= c->t[0]) return c->y[0];
    if (x >= c->t[c->n - 1]) return c->y[c->n - 1];
    int i = 0;
    while (i < c->n - 2 && x > c->t[i + 1]) i++;
    double h = c->t[i + 1] - c->t[i], a = (c->t[i + 1] - x) / h, b = (x - c->t[i]) / h;
    return a * c->y[i] + b * c->y[i + 1] + ((a * a * a - a) * c->m[i] + (b * b * b - b) * c->m[i + 1]) * h * h / 6;
}

// A spring that chases a curve of a sung piece's progress.
enum { FOLLOW_HZ = 240 };
struct follow {
    struct curve curve;
    double hz, zeta, cap; // goals above cap are held at it
    struct spring_map step; // one 1/240 s step
};
static inline struct follow follow_make(int n, const double *t, const double *y, double hz, double zeta) {
    return (struct follow){curve_make(n, t, y), hz, zeta, 1e9, spring_map(hz, zeta, 1.0 / FOLLOW_HZ)};
}
static inline double follow_goal(const struct follow *s, double progress) {
    double g = curve_at(&s->curve, progress);
    return g < s->cap ? g : s->cap;
}
// The spring's value at `now` (ms) for a piece sung over [start, end) ms:
// at rest on the curve's start before it, chasing the curve while it is
// sung, a step at a time as frames would, and settling onto the curve's
// end afterwards, in one exact step since that goal no longer moves.
static inline double follow_at(const struct follow *s, double start, double end, double now) {
    double x = follow_goal(s, 0);
    if (now <= start) return x;
    double v = 0, span = end - start > 1 ? end - start : 1, step = 1000.0 / FOLLOW_HZ, t = start;
    double stop = now < end ? now : end;
    const struct spring_map *m = &s->step;
    while (t + step <= stop) {
        double g = follow_goal(s, (t - start) / span), y = x - g;
        x = g + m->a * y + m->b * v;
        v = m->c * y + m->d * v;
        t += step;
    }
    // The rest of the way, exactly: within the last step, then past the end.
    double g = follow_goal(s, now < end ? (t - start) / span : 1);
    if (now < end && now > t) {
        struct spring_map r = spring_map(s->hz, s->zeta, (now - t) / 1000);
        double y = x - g;
        return g + r.a * y + r.b * v;
    }
    if (now >= end) {
        if (t < end) {
            // Finish the last partial step towards the goal it had.
            double gp = follow_goal(s, (t - start) / span);
            struct spring_map r = spring_map(s->hz, s->zeta, (end - t) / 1000);
            double y = x - gp;
            x = gp + r.a * y + r.b * v;
            v = r.c * y + r.d * v;
        }
        struct spring_map r = spring_map(s->hz, s->zeta, (now - end) / 1000);
        double y = x - g;
        return g + r.a * y + r.b * v;
    }
    return x;
}

// CSS cubic-bezier(x1, y1, x2, y2) at u in [0, 1].
static inline double bezier_ease(double x1, double y1, double x2, double y2, double u) {
    if (u <= 0) return 0;
    if (u >= 1) return 1;
    double lo = 0, hi = 1, s = u;
    for (int i = 0; i < 24; i++) {
        double x = 3 * (1 - s) * (1 - s) * s * x1 + 3 * (1 - s) * s * s * x2 + s * s * s;
        if (fabs(x - u) < 1e-5) break;
        if (x < u)
            lo = s;
        else
            hi = s;
        s = (lo + hi) / 2;
    }
    return 3 * (1 - s) * (1 - s) * s * y1 + 3 * (1 - s) * s * s * y2 + s * s * s;
}
// CSS linear(): straight runs between (at, value) stops, at in [0, 1].
static inline double stops_at(const double (*p)[2], int n, double u) {
    if (u <= p[0][0]) return p[0][1];
    for (int i = 1; i < n; i++)
        if (u <= p[i][0]) return p[i - 1][1] + (p[i][1] - p[i - 1][1]) * (u - p[i - 1][0]) / (p[i][0] - p[i - 1][0]);
    return p[n - 1][1];
}

// Spicy Lyrics' numbers for its default style.
struct lyric_springs {
    struct follow scale, lift, glow;                       // a word or syllable
    struct follow letter_scale, letter_lift, letter_glow; // a letter of a long held word
    struct follow dot_scale, dot_lift, dot_glow, dot_shade; // an interlude dot
};
static inline const struct lyric_springs *lyric_springs(void) {
    static struct lyric_springs s;
    static bool ready;
    if (ready) return &s;
    // Words grow from 95% to 104% by 70% of the way and settle at full size;
    // they sit 1/100 em low, rise to 1/60 em high by 90% and come back level;
    // the glow fades in over the first 15%, holds, and is gone at the end.
    s.scale = follow_make(3, (double[]){0, .7, 1}, (double[]){.95, 1.04, 1}, .88, .64);
    s.lift = follow_make(3, (double[]){0, .9, 1}, (double[]){1 / 100., -1 / 60., 0}, 1.45, .52);
    s.glow = follow_make(4, (double[]){0, .15, .6, 1}, (double[]){0, 1, 1, 0}, 1.18, .56);
    // Letters of a held word swell more, and are stiffer.
    s.letter_scale = follow_make(3, (double[]){0, .7, 1}, (double[]){.95, 1.175, 1}, .88, .8);
    s.letter_lift = follow_make(3, (double[]){0, .9, 1}, (double[]){1 / 100., -1 / 56., 0}, 1.45, .75);
    // A letter glows from its start until the word is let go. Over that
    // longer span the curve bulges to about 1.4 between its peaks: held at 1.
    s.letter_glow = s.glow;
    s.letter_glow.cap = 1;
    s.dot_scale = follow_make(3, (double[]){0, .7, 1}, (double[]){.75, 1.05, 1}, .7, .6);
    s.dot_lift = follow_make(3, (double[]){0, .9, 1}, (double[]){0, -.12, 0}, 1.25, .4);
    s.dot_glow = follow_make(3, (double[]){0, .6, 1}, (double[]){0, 1, 1}, 1, .5);
    s.dot_shade = follow_make(3, (double[]){0, .6, 1}, (double[]){.35, 1, 1}, 1, .5);
    ready = true;
    return &s;
}
// Long enough after a piece ends for every spring above to be still.
enum { LYRIC_SETTLE_MS = 2200 };
