// SPDX-License-Identifier: GPL-3.0-only
// Sing on synthetic signals: a centred tone in the voice band goes; panned,
// low and binaural side tones stay; amount changes and toggles are smooth;
// the makeup stays under full scale; nothing becomes NaN or subnormal; and
// one hop costs a small part of its 5.3 ms.
#include "sing.h"
#include "studio_dsp.h"
#include <assert.h>
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { HOP = SING_HOP, RATE = STUDIO_RATE };
typedef struct mix_frame frame;
static struct sing s;
// A sine per channel; the right one can lag, as at the far ear.
struct tone {
    double hz, left, right, lag;
};
static void tones(frame *f, long start, const struct tone *t, int n) {
    for (int i = 0; i < HOP; i++) {
        double l = 0, r = 0, time = (double)(start + i) / RATE;
        for (int j = 0; j < n; j++) {
            l += t[j].left * sin(2 * M_PI * t[j].hz * time);
            r += t[j].right * sin(2 * M_PI * t[j].hz * (time - t[j].lag));
        }
        f[i] = (frame){(float)l, (float)r};
    }
}
static double energy(const frame *f) {
    double e = 0;
    for (int i = 0; i < HOP; i++)
        e += (double)f[i].l * f[i].l + (double)f[i].r * f[i].r;
    return e;
}
static double right_share; // of the output, for the image of a hard-left tone
// Output over input level in dB for two seconds of tones, measured over the last.
static double change(const struct tone *t, int n, int percent) {
    sing_init(&s);
    sing_set(&s, percent);
    double in = 0, out = 0, right = 0;
    for (int b = 0; b < 2 * RATE / HOP; b++) {
        frame f[HOP];
        tones(f, (long)b * HOP, t, n);
        if (b >= RATE / HOP) in += energy(f);
        sing_run(&s, f);
        if (b < RATE / HOP) continue;
        out += energy(f);
        for (int i = 0; i < HOP; i++)
            right += (double)f[i].r * f[i].r;
    }
    right_share = right / out;
    return 10 * log10(out / in);
}
// Kept means untouched: no makeup had to hide a loss.
static double kept(const struct tone *t) {
    double db = change(t, 1, 100);
    assert(fabs(db) < .5 && s.gain < 1.01f);
    return db;
}
static bool subnormal(float x) { return fpclassify(x) == FP_SUBNORMAL; }
static bool sane(const frame *f, int n) {
    for (int i = 0; i < n; i++)
        if (!isfinite(f[i].l) || !isfinite(f[i].r) || subnormal(f[i].l) || subnormal(f[i].r)) return false;
    return true;
}
static bool state_sane(void) {
    for (int k = 0; k < SING_BINS; k++)
        if (!isfinite(s.left[k]) || !isfinite(s.right[k]) || subnormal(s.left[k]) || subnormal(s.right[k]) ||
            subnormal(crealf(s.cross[k])) || subnormal(cimagf(s.cross[k])))
            return false;
    return sane(s.input, SING_SIZE) && sane(s.overlap, SING_SIZE) && sane(s.pending, HOP) &&
           isfinite(s.gain) && !subnormal(s.power_in) && !subnormal(s.power_out) && isfinite(s.power_out);
}
// The largest second difference: a click or a step shows as a spike in it.
static double roughness(const frame *f, int n) {
    double worst = 0;
    for (int i = 2; i < n; i++) {
        worst = fmax(worst, fabs(f[i].l - 2 * f[i - 1].l + f[i - 2].l));
        worst = fmax(worst, fabs(f[i].r - 2 * f[i - 1].r + f[i - 2].r));
    }
    return worst;
}
static void separation(void) {
    const struct tone voice = {1000, .3, .3, 0}, high = {3000, .3, .3, 0}, low = {300, .3, .3, 0};
    double cut = change(&voice, 1, 100);
    printf("Centred 1 kHz at 100%%: %.1f dB\n", cut);
    assert(cut < -30);
    assert(change(&high, 1, 100) < -30 && change(&low, 1, 100) < -30);
    double half = change(&voice, 1, 50);
    printf("Centred 1 kHz at 50%%: %.1f dB\n", half);
    // Each step removes 0.4 dB before automatic makeup.
    assert(fabs(half - 20 * log10(s.gain) + 20) < .25);
    double guide = change(&voice, 1, 15);
    assert(fabs(guide - 20 * log10(s.gain) + 6) < .25);
    assert(fabs(change(&voice, 1, 0)) < .01);
    const struct tone left = {1000, .3, 0, 0}, right = {2500, 0, .3, 0}, bass = {60, .3, .3, 0},
                      air = {12000, .2, .2, 0};
    double hard = kept(&left);
    assert(right_share < 1e-6);
    printf("Kept at 100%%: hard left %.2f dB, hard right %.2f dB, centred 60 Hz %.2f dB, centred 12 kHz "
           "%.2f dB\n",
           hard, kept(&right), kept(&bass), kept(&air));
    // Apple's binaural mix: a side object arrives later and softer at the
    // far ear. It is not the shared centre, so it stays.
    const struct tone side = {1000, .3, .18, .00045}, wide = {700, .3, .12, .0006};
    printf("Binaural side objects at 100%%: %.2f dB, %.2f dB\n", kept(&side), kept(&wide));
    // Partly panned: 6 dB off centre loses far less than the centre does.
    const struct tone panned = {1000, .3, .15, 0};
    double off = change(&panned, 1, 100);
    printf("Panned 6 dB at 100%%: %.2f dB after %.2f dB makeup\n", off, 20 * log10(s.gain));
    assert(off - 20 * log10(s.gain) > -3);
}
// The voice goes and the band keeps its level: makeup restores what the
// centre took, at most 3 dB, and holds peaks under full scale.
static void level(void) {
    const struct tone song[] = {{1000, .3, .3, 0}, {440, .3, 0, 0}, {660, 0, .3, 0}};
    sing_init(&s);
    sing_set(&s, 100);
    double music = 0, out = 0;
    for (int b = 0; b < 4 * RATE / HOP; b++) {
        frame f[HOP];
        tones(f, (long)b * HOP, song + 1, 2);
        if (b >= 3 * RATE / HOP) music += energy(f);
        tones(f, (long)b * HOP, song, 3);
        sing_run(&s, f);
        if (b >= 3 * RATE / HOP) out += energy(f);
    }
    double lift = 10 * log10(out / music);
    printf("Music after removing the voice: %+.2f dB (gain %.3f)\n", lift, s.gain);
    assert(lift > .5 && lift < 3.1);
    // A loud kick under a quiet voice: makeup rises between hits, and the
    // look-ahead keeps each hit under the ceiling.
    sing_init(&s);
    sing_set(&s, 100);
    float peak = 0, most = 1;
    for (int b = 0; b < 6 * RATE / HOP; b++) {
        frame f[HOP];
        for (int i = 0; i < HOP; i++) {
            long n = (long)b * HOP + i;
            double t = (double)(n % (RATE / 2)) / RATE, voice = .1 * sin(2 * M_PI * 1000. * n / RATE);
            double kick = .86 * exp(-t / .03) * sin(2 * M_PI * 55 * t);
            f[i] = (frame){(float)(kick + voice), (float)(kick + voice)};
        }
        sing_run(&s, f);
        assert(sane(f, HOP));
        most = fmaxf(most, s.gain);
        for (int i = 0; i < HOP; i++)
            peak = fmaxf(peak, fmaxf(fabsf(f[i].l), fabsf(f[i].r)));
    }
    printf("Kick with makeup: peak %.3f, largest gain %.3f\n", peak, most);
    assert(most > 1.05 && peak <= .971f);
}
// Changing the amount, turning Sing on mid-song and off again stay as smooth
// as the music itself. A hard switch of the same change would not.
static void smoothness(void) {
    enum { BLOCKS = 8 * RATE / HOP };
    const struct tone song[] = {{1000, .3, .3, 0}, {440, .3, 0, 0}};
    static frame dry[BLOCKS][HOP], wet[BLOCKS][HOP], hard[3 * HOP];
    const struct {
        int block, percent;
    } plan[] = {{40, 100}, {300, 20}, {420, 85}, {600, 0}, {900, 60}, {1100, 0}};
    sing_init(&s);
    size_t next = 0;
    bool on = false, off = false;
    for (int b = 0; b < BLOCKS; b++) {
        if (next < sizeof plan / sizeof *plan && b == plan[next].block) sing_set(&s, plan[next++].percent);
        tones(dry[b], (long)b * HOP, song, 2);
        memcpy(wet[b], dry[b], sizeof dry[b]);
        sing_run(&s, wet[b]);
        on |= s.engaged;
        off |= on && !s.engaged;
        assert(sane(wet[b], HOP));
    }
    assert(on && off && !s.engaged);
    // Sing let go: the stream is the input again, sample for sample.
    assert(!memcmp(wet[BLOCKS - 1], dry[BLOCKS - 1], sizeof dry[0]));
    // The voice dropping to a fifth in one step, as a switch without easing.
    for (int i = 0; i < 3 * HOP; i++) {
        double t = (double)i / RATE, voice = .3 * sin(2 * M_PI * 1000 * t) * (i < 390 ? 1 : .2);
        hard[i] = (frame){(float)(voice + .3 * sin(2 * M_PI * 440 * t)), (float)voice};
    }
    double music = roughness(dry[0], HOP * BLOCKS), sung = roughness(wet[0], HOP * BLOCKS);
    double step = roughness(hard, 3 * HOP);
    printf("Second difference: music %.5f, with Sing changes %.5f, hard switch %.5f\n", music, sung, step);
    assert(sung < 1.15 * music && step > 1.5 * music);
}
// Silence after music, and garbage samples, never leave subnormal or NaN state.
static void numbers(void) {
    const struct tone voice = {1000, .3, .3, 0};
    sing_init(&s);
    sing_set(&s, 100);
    frame f[HOP];
    for (int b = 0; b < RATE / HOP; b++) {
        tones(f, (long)b * HOP, &voice, 1);
        sing_run(&s, f);
    }
    for (int b = 0; b < 20 * RATE / HOP; b++) {
        memset(f, 0, sizeof f);
        if (b == 10) f[3] = (frame){NAN, INFINITY};
        if (b == 11) f[5] = (frame){1e-40f, -1e-39f};
        if (b == 12)
            for (int i = 0; i < HOP; i++)
                f[i] = (frame){1e-36f * (i & 1 ? 1 : -1), 1e-37f};
        sing_run(&s, f);
        assert(sane(f, HOP));
    }
    assert(state_sane() && s.engaged && s.gain >= 1 && s.gain < 1.5f);
    for (int k = 0; k < SING_BINS; k++)
        assert(s.left[k] == 0 && s.right[k] == 0);
}
// The worker's processor: CONFIGURE starts it, SING changes it live, a
// prepared effect does not reset it, and 0 returns to plain pass-through.
static void processor(void) {
    struct processor *p = processor_new(), *prepared = processor_new();
    assert(p && prepared);
    struct studio_report report;
    struct studio_command c = {.op = CONFIGURE, .sing = 101};
    assert(!processor_command(p, &c));
    c.sing = 100;
    assert(processor_command(p, &c));
    assert(!processor_command(p, &(struct studio_command){.op = SING, .sing = 200}));
    const struct tone voice = {1000, .3, .3, 0};
    frame f[STUDIO_BLOCK];
    double in = 0, out = 0;
    long t = 0;
    for (int b = 0; b < RATE / HOP; b++, t += HOP) {
        tones(f, t, &voice, 1);
        if (b > 20) in += energy(f);
        processor_run(p, f, &report);
        if (b > 20) out += energy(f);
    }
    assert(10 * log10(out / in) < -30);
    // Applying an EQ prepares a new processor with Sing off; the live one keeps singing.
    assert(processor_command(prepared, &(struct studio_command){.op = CONFIGURE, .bands = {2}}));
    processor_adopt(p, prepared);
    processor_free(prepared);
    in = out = 0;
    for (int b = 0; b < RATE / HOP; b++, t += HOP) {
        tones(f, t, &voice, 1);
        in += energy(f);
        processor_run(p, f, &report);
        out += energy(f);
    }
    assert(10 * log10(out / in) < -25);
    assert(processor_command(p, &(struct studio_command){.op = CONFIGURE}));
    assert(processor_command(p, &(struct studio_command){.op = SING, .sing = 0}));
    for (int b = 0; b < RATE / HOP; b++, t += HOP) {
        tones(f, t, &voice, 1);
        frame copy[STUDIO_BLOCK];
        memcpy(copy, f, sizeof f);
        processor_run(p, f, &report);
        if (b == RATE / HOP - 1) assert(!memcmp(f, copy, sizeof f));
    }
    // A new song after Sing turns on starts processed, with no fade in.
    assert(processor_command(p, &(struct studio_command){.op = SING, .sing = 100}));
    assert(processor_command(p, &(struct studio_command){.op = RESET_TRACK}));
    in = out = 0;
    for (int b = 0; b < 12; b++, t += HOP) {
        tones(f, t, &voice, 1);
        if (b >= 4) in += energy(f);
        processor_run(p, f, &report);
        if (b >= 4) out += energy(f);
    }
    assert(10 * log10(out / in) < -20);
    processor_free(p);
}
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}
// A minute of dense stereo through Sing, against the time it plays for.
static void cost(void) {
    sing_init(&s);
    sing_set(&s, 80);
    frame f[HOP];
    uint32_t seed = 1;
    int hops = 60 * RATE / HOP;
    double busy = 0;
    for (int b = 0; b < hops; b++) {
        for (int i = 0; i < HOP; i++) {
            seed = seed * 1664525 + 1013904223;
            float noise = (int32_t)seed / 2147483648.f * .1f;
            double t = ((double)b * HOP + i) / RATE;
            f[i] = (frame){(float)(.2 * sin(2 * M_PI * 220 * t)) + noise,
                           (float)(.2 * sin(2 * M_PI * 220 * t)) - noise};
        }
        double t0 = now();
        sing_run(&s, f);
        busy += now() - t0;
    }
    double per = busy / hops * 1e6, share = busy / 60 * 100;
    printf("Sing costs %.1f us per %.1f ms hop: %.2f%% of one core\n", per, 1e3 * HOP / RATE, share);
    assert(share < 25);
}
int main(void) {
    separation();
    level();
    smoothness();
    numbers();
    processor();
    cost();
    puts("Sing centre removal, kept tones, binaural sides, makeup, smoothing, numbers, worker "
         "commands and cost passed.");
}
