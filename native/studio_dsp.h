// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "mix.h"

enum { STUDIO_RATE = 48000, STUDIO_BLOCK = 256, STUDIO_BINS = 28 };
enum studio_operation {
    CONFIGURE,
    TRANSITION,
    MONITOR,
    APPLE_TRACK,
    ACTIVE,
    RESET_TRACK,
    SING,
    ARM_FADE,
    STREAM_GAIN
};
struct studio_command {
    int32_t op;
    union {
        int32_t ms;
        float gain;
    };
    int32_t remaining_ms;
    struct mix_options mix; // TRANSITION takes a snapshot of the applied settings.
    uint32_t generation;
    uint8_t apple, scene, meter;
    uint8_t sing; // Sing: vocal reduction level 0-100 (sing_set), 0 is off
    int8_t bands[10];
    char path[PATH_MAX];
};
struct studio_report {
    enum { READY, LEVELS, FAILED, LATENCY } kind;
    union {
        uint8_t levels[STUDIO_BINS];
        struct {
            uint32_t generation, delay_ms;
        };
    };
};
struct processor;
struct processor *processor_new(void);
void processor_adopt(struct processor *current, struct processor *prepared);
void processor_free(struct processor *);
bool processor_command(struct processor *, const struct studio_command *);
// Called on the audio thread. Blocks are interleaved float32 at 48 kHz.
// Returns true when there is a new spectrum or latency report to forward.
bool processor_run(struct processor *, struct mix_frame block[STUDIO_BLOCK], struct studio_report *);
// In-place radix-2 transform; a stereo pair fits the real and imaginary lanes.
void studio_fft(_Complex float *x, int n, bool inverse);
