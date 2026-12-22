// SPDX-License-Identifier: GPL-3.0-only
// Karaoke vocal reduction for the Audio Studio worker.
//
// Each hop takes one short-time spectrum of the stereo pair. Per bin, the
// voice is estimated as the part of the mid (L+R)/2 that both channels share
// in phase and at equal level, from smoothed L/R cross-spectra. Only that part
// of the mid is lowered, and only between about 150 Hz and 7 kHz with smooth
// crossovers, so bass and kick stay centred, the side (L-R)/2 is untouched,
// and panned or decorrelated instruments keep their level. Apple's binaural
// Dolby Atmos mix works the same way: a front-centre voice reaches both ears
// alike, while side objects differ in time and level between them.
//
// A slow makeup gain restores the loudness the centre took with it, held
// under full scale by a one-hop look-ahead.
#include "sing.h"
#include "studio_dsp.h"
#include <complex.h>
#include <math.h>
#include <string.h>

enum { N = SING_SIZE, HOP = SING_HOP, BINS = SING_BINS, FADE = 512 };
_Static_assert((int)SING_HOP == (int)STUDIO_BLOCK, "Sing runs one hop per Studio block");
typedef float complex bin;
typedef struct mix_frame frame;
static const float ceiling = .97f, makeup = .41f, quiet = 1e-9f;
static float rate(float seconds) { return 1 - expf(-HOP / (seconds * STUDIO_RATE)); }
// 0 below from, 1 above to, a raised cosine between them on a log scale.
static float ramp(double hz, double from, double to) {
    if (hz <= from) return 0;
    if (hz >= to) return 1;
    return (float)(.5 - .5 * cos(M_PI * log(hz / from) / log(to / from)));
}
void sing_init(struct sing *s) {
    memset(s, 0, sizeof *s);
    // The square root of a periodic Hann window, both ways: overlap-added
    // four times it sums to 2, hence the .5 in the synthesis.
    for (int i = 0; i < N; i++)
        s->window[i] = sinf((float)M_PI * i / N);
    for (int k = 0; k < BINS; k++) {
        double hz = k * (double)STUDIO_RATE / N;
        s->band[k] = ramp(hz, 105, 210) * (1 - ramp(hz, 6000, 8500));
    }
    s->gain = 1;
    s->fresh = true;
}
void sing_set(struct sing *s, int level) {
    // target is the fraction of the centre's amplitude to take away.
    s->target = level <= 0 ? 0 : level >= 100 ? 1 : 1 - powf(10, -.02f * level);
}
void sing_reset(struct sing *s) {
    s->engaged = false;
    s->fresh = true;
}
static void start(struct sing *s, bool fresh) {
    memset(s->input, 0, sizeof s->input);
    memset(s->overlap, 0, sizeof s->overlap);
    memset(s->pending, 0, sizeof s->pending);
    memset(s->cross, 0, sizeof s->cross);
    memset(s->left, 0, sizeof s->left);
    memset(s->right, 0, sizeof s->right);
    s->power_in = s->power_out = s->pending_peak = 0;
    s->gain = 1;
    s->warm = N / HOP;
    // At the start of a stream there is nothing to fade from.
    s->amount = fresh ? s->target : 0;
    s->blend = fresh;
    s->engaged = true;
}
static inline float clean(float x) { return isfinite(x) && fabsf(x) > 1e-30f ? x : 0; }
static inline float power(bin z) { return crealf(z) * crealf(z) + cimagf(z) * cimagf(z); }
// Lowers the shared centre of one spectrum. Returns the power before and the
// change, for the makeup gain.
static void reduce(struct sing *s, float *before, float *change) {
    bin *x = s->spectrum;
    const float keep = 1 - rate(.025f);
    float total = 0;
    for (int k = 0; k < BINS; k++) {
        // X = L + iR, so conj(X[-k]) = L - iR separates the channels.
        bin a = x[k], b = conjf(x[(N - k) & (N - 1)]);
        bin l = .5f * (a + b), r = -.5f * I * (a - b);
        float ll = power(l), rr = power(r);
        total += ll + rr;
        s->left[k] = keep * s->left[k] + (1 - keep) * ll;
        s->right[k] = keep * s->right[k] + (1 - keep) * rr;
        s->cross[k] = keep * s->cross[k] + (1 - keep) * l * conjf(r);
        if (s->left[k] + s->right[k] < 1e-20f) s->left[k] = s->right[k] = s->cross[k] = 0;
    }
    *before = total;
    *change = 0;
    if (s->amount <= 0) return;
    for (int k = 1; k < BINS - 1; k++) {
        if (s->band[k] <= 0) continue;
        // Neighbouring bins share the estimate, which steadies the mask.
        float ll = s->left[k - 1] + s->left[k] + s->left[k + 1];
        float rr = s->right[k - 1] + s->right[k] + s->right[k + 1];
        float lr = crealf(s->cross[k - 1] + s->cross[k] + s->cross[k + 1]);
        float sum = ll + rr;
        if (lr <= 0 || sum < 1e-18f) continue;
        // The shared power over the mid's power is the Wiener estimate of the
        // voice in the mid. Squared balance spares sources panned off centre.
        float share = fminf(1, 4 * lr / (sum + 2 * lr)), balance = 2 * fminf(ll, rr) / sum;
        float cut = s->amount * s->band[k] * share * balance * balance;
        bin a = x[k], b = conjf(x[N - k]);
        bin l = .5f * (a + b), r = -.5f * I * (a - b), d = cut * .5f * (l + r);
        // Both channels lose d: L' = L - d and R' = R - d, so X' = X - (1 + i) d.
        x[k] -= (1 + I) * d;
        x[N - k] -= (1 + I) * conjf(d);
        *change += power(l - d) + power(r - d) - power(l) - power(r);
    }
}
// One hop through the transform. out receives the hop from SING_SIZE frames ago.
static void hop(struct sing *s, const frame *data, frame *out) {
    memmove(s->input, s->input + HOP, (N - HOP) * sizeof *s->input);
    for (int i = 0; i < HOP; i++)
        s->input[N - HOP + i] = (frame){clean(data[i].l), clean(data[i].r)};
    for (int i = 0; i < N; i++)
        s->spectrum[i] = s->window[i] * (s->input[i].l + I * s->input[i].r);
    studio_fft(s->spectrum, N, false);
    s->amount += (s->target - s->amount) * rate(.06f);
    if (fabsf(s->target - s->amount) < 1e-4f) s->amount = s->target;
    float before, change;
    reduce(s, &before, &change);
    studio_fft(s->spectrum, N, true);
    for (int i = 0; i < N; i++) {
        float w = .5f * s->window[i];
        s->overlap[i].l += w * crealf(s->spectrum[i]);
        s->overlap[i].r += w * cimagf(s->spectrum[i]);
    }
    frame ready[HOP];
    memcpy(ready, s->overlap, sizeof ready);
    memmove(s->overlap, s->overlap + HOP, (N - HOP) * sizeof *s->overlap);
    memset(s->overlap + N - HOP, 0, HOP * sizeof *s->overlap);
    // Makeup follows the mean loudness over a second or two, never a beat.
    if (before > quiet) {
        float slow = rate(1.5f);
        s->power_in += (before - s->power_in) * slow;
        s->power_out += (fmaxf(before + change, 0) - s->power_out) * slow;
    }
    float want = 1;
    if (s->power_out > quiet) want = sqrtf(s->power_in / s->power_out);
    want = fminf(fmaxf(want, 1), 1 + makeup * s->amount);
    float peak = 0;
    for (int i = 0; i < HOP; i++) {
        ready[i] = (frame){clean(ready[i].l), clean(ready[i].r)};
        peak = fmaxf(peak, fmaxf(fabsf(ready[i].l), fabsf(ready[i].r)));
    }
    // Both ends of the ramp over the held hop respect its peak and the next
    // one's, so the makeup never pushes a sample past the ceiling.
    float room = ceiling / fmaxf(fmaxf(peak, s->pending_peak), 1e-9f);
    float next = fminf(want, room);
    if (next > s->gain) next = fminf(next, s->gain * 1.003f);
    next = fmaxf(next, 1);
    for (int i = 0; i < HOP; i++) {
        float g = s->gain + (next - s->gain) * (i + 1) / HOP;
        out[i] = (frame){s->pending[i].l * g, s->pending[i].r * g};
    }
    s->gain = next;
    memcpy(s->pending, ready, sizeof ready);
    s->pending_peak = peak;
}
void sing_run(struct sing *s, frame data[HOP]) {
    bool fresh = s->fresh;
    s->fresh = false;
    if (!s->engaged) {
        if (s->target <= 0) return;
        start(s, fresh);
    }
    frame out[HOP];
    hop(s, data, out);
    if (s->warm) {
        // Until the transform holds real music, keep playing the input.
        s->warm--;
        if (!s->blend) return;
    }
    // Turned off and settled: the processed signal is the input delayed, so
    // crossfade back to the input and stop spending the CPU.
    bool leaving = s->target <= 0 && s->amount < 1e-3f && s->gain < 1.0005f;
    float goal = leaving ? 0 : 1, step = 1.f / FADE;
    for (int i = 0; i < HOP; i++) {
        if (s->blend != goal) s->blend = goal > s->blend ? fminf(goal, s->blend + step) : fmaxf(goal, s->blend - step);
        // A smoothstep has no corners, so the fade adds no tick at either end.
        float b = s->blend * s->blend * (3 - 2 * s->blend);
        frame dry = {clean(data[i].l), clean(data[i].r)};
        data[i] = b >= 1 ? out[i] : (frame){dry.l + b * (out[i].l - dry.l), dry.r + b * (out[i].r - dry.r)};
    }
    if (leaving && !s->blend) s->engaged = false;
}
