// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "mix.h"

enum { STUDIO_RATE = 48000, STUDIO_BLOCK = 256, STUDIO_BINS = 28 };
enum studio_operation { CONFIGURE, TRANSITION, MONITOR, APPLE_TRACK, ACTIVE, RESET_TRACK, SING };
struct studio_command {
    int32_t op, ms, tempo, loudness;
    uint8_t energy, adaptive, apple, scene, meter;
    uint8_t sing; // Sing: vocal reduction level 0-100 (sing_set), 0 is off
    int8_t bands[10];
    char path[PATH_MAX];
};
struct studio_report {
    enum { READY, LEVELS, FAILED } kind;
    uint8_t levels[STUDIO_BINS];
};
struct processor;
struct processor *processor_new(void);
void processor_adopt(struct processor *current, struct processor *prepared);
void processor_free(struct processor *);
bool processor_command(struct processor *, const struct studio_command *);
// Called on the audio thread. Blocks are interleaved float32 at 48 kHz.
// Returns true when there is a new spectrum frame to forward.
bool processor_run(struct processor *, struct mix_frame block[STUDIO_BLOCK], struct studio_report *);
// In-place radix-2 transform; a stereo pair fits the real and imaginary lanes.
void studio_fft(_Complex float *x, int n, bool inverse);
