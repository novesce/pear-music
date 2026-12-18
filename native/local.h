// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_LOCAL_H
#define PEAR_LOCAL_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>
#include <limits.h>
#include "mix.h"
struct app;

struct local {
    int fd, pidfd, mix_input;
    const char *opening;
    pid_t pid, mix_worker;
    char second[PATH_MAX];
    struct mix_options mix, automix;
    bool mix_playlist, continuous, want, draining, cue, resume_paused, retry_direct;
    int control, skip_index, next_index;
    unsigned serial;
    const char *next_path;
    double base, seek, stream_time;
    struct mix_signal next;
    char line[8192], out[8192];
    size_t len, unsent;
    char flac_info[100];
    bool lossless, lossless_pipe;
    // What mpv reports about the file playing: its codec, sample rate and
    // the mean of its bitrate readings, which settles for variable rates.
    char codec[24];
    unsigned flac_bits, flac_rate, rate, kbps, readings;
    double bitrate_sum;
    bool muted_test, waiting, loaded, skipping, paused;
};

const char *local_demuxer(const char *path);
bool local_supported(const char *path);
void local_init(struct app *);
bool local_play_flac(struct app *, int fd); // borrows a prevalidated descriptor
bool local_play(struct app *, const char *path);
bool local_mix(struct app *, const char *first, const char *second, struct mix_options options);
void local_apply_mix(struct app *, struct mix_options);
bool local_skip(struct app *, int index);
void local_target(struct app *, int index, bool overlap);
void local_control(struct app *, const char *command, double value);
void local_stop(struct app *);
void local_event(struct app *, uint64_t tag, int res, bool more);
void local_free(struct app *);
#endif
