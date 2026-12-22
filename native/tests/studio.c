// SPDX-License-Identifier: GPL-3.0-only
#include "studio_dsp.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
// A hard-panned marker at the end of A must be absent before the switch,
// then sound exactly once under B, even when Firefox is slow to stop A.
static void crossfade(void) {
    struct processor *p = processor_new();
    assert(p);
    struct studio_report r;
    struct mix_frame f[STUDIO_BLOCK];
    assert(processor_command(p, &(struct studio_command){.op = CONFIGURE, .apple = true}));
    assert(processor_command(p, &(struct studio_command){.op = APPLE_TRACK, .apple = true}));
    assert(processor_command(p, &(struct studio_command){
        .op = ARM_FADE, .ms = 1000, .remaining_ms = 30000}));
    unsigned delay = 0;
    for (int n = 0; n < 6000; ++n) {
        for (int i = 0; i < STUDIO_BLOCK; ++i)
            f[i] = (struct mix_frame){n == 5900 && !i ? -.4f : .25f, 0};
        if (processor_run(p, f, &r)) {
            assert(r.kind == LATENCY && r.generation == 0);
            delay = r.delay_ms;
        }
        for (int i = 0; i < STUDIO_BLOCK; ++i) assert(f[i].l == .25f && !f[i].r);
    }
    assert(delay >= 1890 && delay <= 1920);
    assert(processor_command(p, &(struct studio_command){.op = TRANSITION, .ms = 1000, .generation = 1}));
    // The player keeps producing A for 0.1 s, then falls silent for 0.8 s.
    int marker = 0, both = 0;
    for (int n = 0; n < 430; ++n) {
        for (int i = 0; i < STUDIO_BLOCK; ++i)
            f[i] = (struct mix_frame){n < 19 ? .25f : 0, n >= 169 ? .25f : 0};
        processor_run(p, f, &r);
        for (int i = 0; i < STUDIO_BLOCK; ++i) {
            float l = f[i].l, right = f[i].r;
            if (l < 0) {
                assert(right > .05f);
                ++marker;
            } else {
                assert(fabsf(l*l + right*right - .0625f) < 1e-5f);
            }
            if (l > .001f && right > .001f) ++both;
        }
    }
    assert(marker == 1 && both > 47600 && both <= 48000);
    assert(f[0].l == 0 && f[0].r == .25f);
    // A seek discards both the lead and any in-flight fade. Commands from
    // the old generation must not start building another lead.
    assert(processor_command(p, &(struct studio_command){.op = RESET_TRACK, .generation = 2}));
    assert(processor_command(p, &(struct studio_command){.op = ARM_FADE, .ms = 2000, .generation = 1}));
    for (int n = 0; n < 200; n++) {
        memset(f, 0, sizeof f);
        f[0].r = .2f;
        assert(!processor_run(p, f, &r));
        assert(f[0].r == .2f && f[0].l == 0);
    }
    // A quick start must preserve both the ending and the incoming intro. Attenuation and mute
    // take effect on buffered frames without waiting for the source.
    assert(processor_command(p, &(struct studio_command){
        .op = ARM_FADE, .ms = 3000, .remaining_ms = 62000, .generation = 2}));
    for (int n = 0; n < 12500; ++n) {
        for (int i = 0; i < STUDIO_BLOCK; ++i)
            f[i] = (struct mix_frame){.2f, 0};
        processor_run(p, f, &r);
    }
    assert(processor_command(p, &(struct studio_command){.op = STREAM_GAIN, .gain = .5f}));
    processor_run(p, f, &r);
    assert(f[0].l == .1f);
    assert(processor_command(p, &(struct studio_command){.op = STREAM_GAIN, .gain = 0}));
    processor_run(p, f, &r);
    assert(!f[0].l && !f[0].r);
    assert(processor_command(p, &(struct studio_command){.op = STREAM_GAIN, .gain = 1}));
    assert(processor_command(p, &(struct studio_command){.op = TRANSITION, .ms = 3000, .generation = 3}));
    both = 0;
    for (int n = 0; n < 830; ++n) {
        for (int i = 0; i < STUDIO_BLOCK; ++i)
            f[i] = (struct mix_frame){0, n > 50 ? .2f : 0};
        processor_run(p, f, &r);
        for (int i = 0; i < STUDIO_BLOCK; ++i)
            if (f[i].l > .00001f && f[i].r > .00001f) ++both;
    }
    assert(both > 143950 && both <= 144000);
    // A new seek clears the carry from the previous transition.
    assert(processor_command(p, &(struct studio_command){.op = RESET_TRACK, .generation = 3}));
    // An incoming song that takes too long must never loop old audio.
    assert(processor_command(p, &(struct studio_command){
        .op = ARM_FADE, .ms = 1000, .remaining_ms = 9000, .generation = 3}));
    for (int n = 0; n < 600; ++n) processor_run(p, f, &r);
    assert(processor_command(p, &(struct studio_command){.op = TRANSITION, .ms = 1000, .generation = 4}));
    for (int n = 0; n < 200; ++n) {
        memset(f, 0, sizeof f);
        processor_run(p, f, &r);
        if (n > 40) assert(f[0].r == 0);
    }
    processor_free(p);
}

// Simulate a run of tracks and artificial load delays. The final marker
// used to disappear when B arrived before the reserve was exhausted.
static void load_jitter(int seconds, int wait_blocks) {
    struct processor *p = processor_new();
    assert(p);
    struct studio_report report = {0};
    struct mix_frame b[STUDIO_BLOCK];
    assert(processor_command(p, &(struct studio_command){.op=CONFIGURE, .apple=true}));
    assert(processor_command(p, &(struct studio_command){.op=APPLE_TRACK, .apple=true}));
    assert(processor_command(p, &(struct studio_command){
        .op=ARM_FADE, .ms=seconds*1000, .remaining_ms=216000}));
    for (int n = 0; n < 40500; n++) {
        for (int i = 0; i < STUDIO_BLOCK; i++) b[i] = (struct mix_frame){.2f, 0};
        if (n == 40490) b[0].l = -.2f;
        processor_run(p, b, &report);
    }
    assert(processor_command(p, &(struct studio_command){.op=TRANSITION, .ms=seconds*1000, .generation=1}));
    int marker = 0, intro = 0, both = 0;
    for (int n = 0; n < 2400; ++n) {
        for (int j = 0; j < STUDIO_BLOCK; j++)
            b[j] = (struct mix_frame){0, n < wait_blocks ? 0 : .2f};
        if (n == wait_blocks + 10) b[0].r = -.2f;
        if (n == wait_blocks)
            assert(processor_command(p, &(struct studio_command){.op=ARM_FADE, .generation=1}));
        processor_run(p, b, &report);
        for (int j = 0; j < STUDIO_BLOCK; ++j) {
            float l = b[j].l, r = b[j].r;
            assert(fabsf(l*l+r*r-.04f) < .00001f);
            if (l < 0) ++marker;
            if (r < 0) ++intro;
            if (l && r) ++both;
        }
    }
    assert(marker == 1 && intro == 1 && both == STUDIO_RATE * seconds - 1);
    processor_free(p);
}

static void fill(struct mix_frame *b, float l, float r) {
    for (int i = 0; i < STUDIO_BLOCK; ++i) b[i] = (struct mix_frame){l, r};
}

// A single processor, including the carry and latency clock between songs.
static void consecutive(void) {
    struct processor *p = processor_new();
    struct mix_frame b[STUDIO_BLOCK];
    struct studio_report r;
    assert(p && processor_command(p, &(struct studio_command){.op = CONFIGURE, .apple = true}));
    assert(processor_command(p, &(struct studio_command){.op = APPLE_TRACK, .apple = true}));
    struct studio_command arm = {.op = ARM_FADE, .ms = 1000, .remaining_ms = 54000};
    assert(processor_command(p, &arm));
    for (int n = 0; n < 10500; n++) {
        fill(b, .25f, 0);
        processor_run(p, b, &r);
    }
    for (unsigned gen = 1; gen <= 2; gen++) {
        assert(processor_command(p, &(struct studio_command){
            .op = TRANSITION, .ms = 1000, .generation = gen}));
        // First intro stalls for 640 ms after 10 blocks. Second takes
        // 2.4 seconds to arrive, leaving only 600 ms of the 3 s lead.
        int wait = gen == 1 ? 0 : 450, overlap = 0;
        for (int n = 0; n < 10500; ++n) {
            if (n == wait) {
                arm.generation = gen;
                assert(processor_command(p, &arm));
            }
            bool gap = n < wait || (gen == 1 && n >= 10 && n < 130);
            fill(b, !gap && gen == 2 ? .25f : 0, !gap && gen == 1 ? .25f : 0);
            if (processor_run(p, b, &r)) {
                assert(r.kind == LATENCY && r.generation == gen);
                assert(r.delay_ms <= (unsigned)(n + 1 - wait) * STUDIO_BLOCK / 48);
            }
            for (int j = 0; j < STUDIO_BLOCK; ++j) {
                float l = b[j].l, right = b[j].r;
                assert(fabsf(l*l + right*right - .0625f) < 1e-5f);
                if (l && right) ++overlap;
            }
        }
        assert(overlap == (gen == 1 ? STUDIO_RATE : 28800) - 1);
    }

    // Skip B while its intro is being held. No frame from A belongs to B.
    assert(processor_command(p, &(struct studio_command){.op = TRANSITION, .ms = 1000, .generation = 3}));
    arm.generation = 3;
    assert(processor_command(p, &arm));
    for (int n = 0; n < 10; ++n) {
        fill(b, 0, .25f);
        processor_run(p, b, &r);
    }
    assert(processor_command(p, &(struct studio_command){.op = TRANSITION, .ms = 1000, .generation = 4}));
    arm.generation = 4;
    assert(processor_command(p, &arm));
    fill(b, 0, .125f);
    processor_run(p, b, &r);
    for (int i = 0; i < STUDIO_BLOCK; i++) assert(!b[i].l && b[i].r > .2f);
    // Seek in the middle of the shortened overlap.
    assert(processor_command(p, &(struct studio_command){.op = RESET_TRACK, .generation = 5}));
    assert(processor_command(p, &arm));
    fill(b, .3f, 0);
    assert(!processor_run(p, b, &r));
    for (int i = 0; i < STUDIO_BLOCK; i++) assert(b[i].l == .3f && !b[i].r);

    arm.generation = 5;
    assert(processor_command(p, &arm));
    for (int n = 0; n < 900; ++n) {
        fill(b, .2f, 0);
        processor_run(p, b, &r);
    }
    // Source volume can lag the command. A muted marker must stay muted.
    assert(processor_command(p, &(struct studio_command){.op = STREAM_GAIN, .gain = 0}));
    fill(b, 0, .4f);
    processor_run(p, b, &r);
    assert(processor_command(p, &(struct studio_command){.op = STREAM_GAIN, .gain = 1}));
    unsigned delay = 999;
    for (int n = 0; n < 200; ++n) {
        fill(b, 0, 0);
        if (processor_run(p, b, &r)) delay = r.delay_ms;
        for (int i = 0; i < STUDIO_BLOCK; i++) assert(!b[i].r);
    }
    assert(!delay); // Stall drained the lead. Resume without another gap.
    fill(b, 0, .2f);
    processor_run(p, b, &r);
    assert(!b[0].l && b[0].r == .2f);
    // Rebuild after the stall, then cancel the planned successor.
    // The lead must drain once and stay at zero through further playback.
    for (int n = 0; n < 500; n++) {
        fill(b, 0, .2f);
        if (processor_run(p, b, &r)) delay = r.delay_ms;
    }
    assert(delay > 100);
    arm.ms = 0;
    assert(processor_command(p, &arm));
    for (int n = 0; n < 800; n++) {
        fill(b, 0, .2f);
        if (processor_run(p, b, &r)) delay = r.delay_ms;
        if (n >= 600) assert(!delay);
        for (int i = 0; i < STUDIO_BLOCK; i++) assert(!b[i].l && b[i].r == .2f);
    }
    processor_free(p);
}

int main(void) {
    consecutive();
    crossfade();
    load_jitter(4, 0);
    load_jitter(10, 330); // 1.76 s of silence while B loads
    struct processor *p = processor_new();
    assert(p);
    struct mix_frame f[STUDIO_BLOCK], dry[STUDIO_BLOCK];
    struct studio_report report = {0};
    for (int i = 0; i < STUDIO_BLOCK; i++)
        dry[i] = (struct mix_frame){i * .001f, -i * .0008f};
    memcpy(f, dry, sizeof f);
    assert(!processor_run(p, f, &report) && !memcmp(f, dry, sizeof f));
    struct studio_command c = {.op = CONFIGURE, .scene = true, .apple = true};
    assert(processor_command(p, &c));
    assert(processor_command(p, &(struct studio_command){.op = APPLE_TRACK, .apple = true}));
    assert(processor_command(p, &(struct studio_command){.op = MONITOR, .meter = true}));
    for (int i = 0; i < STUDIO_BLOCK; i++)
        dry[i].l = dry[i].r = sinf(2 * M_PI * i / 48) * .3f;
    for (int i = 0; i < 64; i++) {
        memcpy(f, dry, sizeof f);
        bool meter = processor_run(p, f, &report);
        assert(meter == (i % 16 == 15));
        assert(!memcmp(f, dry, sizeof f));
    }
    assert(report.kind == LEVELS && report.levels[15] > 50);
    c.op = TRANSITION;
    c.ms = 1500;
    assert(processor_command(p, &c));
    memset(f, 0, sizeof f);
    processor_run(p, f, &report);
    float peak = 0;
    for (int i = 0; i < STUDIO_BLOCK; i++)
        peak = fmaxf(peak, fabsf(f[i].l));
    assert(peak == 0); // No armed lead must never synthesize an echo.
    assert(processor_command(p, &(struct studio_command){.op = RESET_TRACK}));
    for (int i = 0; i < STUDIO_BLOCK; i++)
        dry[i].r = -dry[i].l;
    memcpy(f, dry, sizeof f);
    processor_run(p, f, &report);
    assert(memcmp(f, dry, sizeof f));
    for (int i = 0; i < STUDIO_BLOCK; i++)
        assert(fabsf(f[i].l + f[i].r) < 1e-6);
    c = (struct studio_command){.op = CONFIGURE, .bands = {3, 3, 2, 1, 0, 0, 0, 0, -1, -1}};
    assert(processor_command(p, &c));
    assert(processor_command(p, &(struct studio_command){.op = RESET_TRACK}));
    double gain[2] = {0};
    for (int hz = 0; hz < 2; hz++)
        for (int b = 0; b < 65; b++) {
            for (int i = 0; i < STUDIO_BLOCK; i++)
                f[i] = (struct mix_frame){
                    .4f * sinf((i + STUDIO_BLOCK * b) * 2 * M_PI * (hz ? 12000 : 60) / 48000), 0};
            processor_run(p, f, &report);
            for (int i = 0; i < STUDIO_BLOCK; i++) {
                assert(isfinite(f[i].l) && fabsf(f[i].l) <= 1 && fabsf(f[i].r) < 1e-5);
                if (b > 35) gain[hz] += f[i].l * f[i].l;
            }
        }
    assert(gain[0] > 2 * gain[1] && gain[0] < 3 * gain[1]);
    char file[] = "/tmp/pear-dsp-XXXXXX";
    int fd = mkstemp(file);
    assert(fd >= 0);
    unsigned char bytes[] = {'R', 'I', 'F', 'F', 44, 0, 0,  0, 'W', 'A', 'V', 'E', 'f',
                             'm', 't', ' ', 16,  0,  0, 0,  1, 0,   2,   0,   128, 187,
                             0,   0,   0,   238, 2,  0, 4,  0, 16,  0,   'd', 'a', 't',
                             'a', 8,   0,   0,   0,  0, 64, 0, 0,   0,   0,   0,   64};
    assert(write(fd, bytes, sizeof bytes) == sizeof bytes);
    strcpy(c.path, file);
    assert(processor_command(p, &c));
    memset(f, 0, sizeof f);
    f[0] = (struct mix_frame){1, 1};
    processor_run(p, f, &report);
    assert(f[0].l > .7 && fabsf(f[0].r) < 1e-6 && f[1].r > .7 && fabsf(f[1].l) < 1e-6);
    assert(ftruncate(fd, 49) == 0 && !processor_command(p, &c));
    close(fd);
    unlink(file);
    f[0] = (struct mix_frame){NAN, INFINITY};
    processor_run(p, f, &report);
    assert(isfinite(f[0].l) && isfinite(f[0].r));
    processor_free(p);
    puts("Studio PCM pass-through, mono, KEMAR, equal-power crossfade, spectrum, EQ, stereo WAV and rejection "
         "passed.");
}
