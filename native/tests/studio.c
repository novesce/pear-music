// SPDX-License-Identifier: GPL-3.0-only
#include "studio_dsp.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
int main(void) {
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
    assert(peak > .05);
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
    puts("Studio PCM pass-through, mono, KEMAR, transitions, spectrum, EQ, stereo WAV and rejection "
         "passed.");
}
