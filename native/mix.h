// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_MIX_H
#define PEAR_MIX_H
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <jansson.h>
#include <limits.h>
#include <stdint.h>

struct ring;
enum { MIX_STREAM_SECONDS = 10 };
struct mix_options {
    int seconds, tempo, loudness;
    bool adaptive, energy, enabled, apple, skips, albums, playlists, live, dj, autoplay;
};
#define MIX_DEFAULTS                                                                                   \
    ((struct mix_options){.seconds = 4,                                                                \
                          .tempo = 70,                                                                 \
                          .loudness = 60,                                                              \
                          .adaptive = true,                                                            \
                          .apple = true,                                                               \
                          .skips = true,                                                               \
                          .playlists = true,                                                           \
                          .autoplay = true})
bool mix_load(struct mix_options *, json_t *object);
json_t *mix_save(struct mix_options);
bool mix_import(struct mix_options *, const char *json);
bool mix_allows(struct mix_options, bool automatic, bool playlist, const char *album, const char *next);
int mix_stream_ms(struct mix_options, bool eligible, const char *current, const char *next);

enum mix_action { MIX_DIRECT, MIX_OVERLAP, MIX_ECHO, MIX_CLEAR };
struct mix_frame {
    float l, r;
};
struct mixer;
struct mixer *mix_new(int hz);
void mix_free(struct mixer *);
int mix_window(int seconds, double duration, double position, double speed);
float mix_curve(float t, bool bass);
int mix_last_beat(const struct mixer *m);
int mix_frames(const struct mixer *m);
// Single-owner DSP. Pass NULL for a silent deck. Output may alias a deck.
void mix_request(struct mixer *, enum mix_action action, int deck, int milliseconds,
                 struct mix_options);
void mix_render(struct mixer *, const struct mix_frame *a, const struct mix_frame *b,
                struct mix_frame *out, size_t frames);
// Stream stereo float WAV from two pinned local files. Caller retains the
// input descriptors, closes the returned pipe and reaps the worker.
int mix_stream(struct ring *, int fd1, const char *fmt1, int fd2, const char *fmt2,
               struct mix_options options, pid_t *pid);

// A private packet socket carries handoffs, not audio. The worker asks for
// exactly one upcoming local path, when the transition is actually due.
enum { MIX_CONTROL = 13000 };
enum mix_signal_kind { MIX_LENGTH, MIX_WANT, MIX_CUE, MIX_FAILED };
struct mix_signal {
    enum mix_signal_kind kind;
    uint32_t serial;
    double start, duration;
};
struct mix_target {
    uint32_t serial;
    bool skip;
    struct mix_options options;
    double speed;
    char path[PATH_MAX];
};
int mix_continuous(struct ring *, int fd, const char *format, struct mix_options, double speed,
                   double seek, pid_t *pid, int *control);
#endif
