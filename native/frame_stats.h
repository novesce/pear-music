// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// Opt-in frame pacing statistics. Set PEAR_FRAME_STATS=1 to print a summary
// to stderr on exit. Nothing is allocated or measured otherwise.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { FRAME_STATS_MAX = 16384 };
// Durations are kept in microseconds. STAT_FAULTS counts page faults per
// animated frame (stored times 1000 so one formatter serves every series).
enum frame_series { STAT_INTERVAL, STAT_DISPATCH, STAT_COMPOSE, STAT_DRAW, STAT_GPU, STAT_LATENCY,
                    STAT_FAULTS, STAT_SCANOUT, STAT_SERIES };
struct frame_stats {
    uint64_t last_present, callback, submitted;
    bool animating;
    uint64_t last_scanout;
    unsigned missed;
    unsigned skipped, presented;
    unsigned n[STAT_SERIES];
    uint32_t us[STAT_SERIES][FRAME_STATS_MAX];
};

static inline uint64_t stats_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
static inline void stats_add(struct frame_stats *s, enum frame_series k, uint64_t ns) {
    if (!s || s->n[k] >= FRAME_STATS_MAX) return;
    uint64_t us = ns / 1000;
    s->us[k][s->n[k]++] = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}
// Callbacks tell us when drawing can start. Presentation feedback counts
// refresh periods actually missed, even when the median is already slow.
static inline void stats_presented(struct frame_stats *s, bool animating, uint64_t ns, uint32_t period) {
    if (!s) return;
    if (animating && s->last_scanout && ns > s->last_scanout) {
        uint64_t elapsed = ns - s->last_scanout;
        stats_add(s, STAT_SCANOUT, elapsed);
        if (period >= 1000000 && elapsed > period + period / 2)
            s->missed += (elapsed + period / 2) / period - 1;
    }
    s->last_scanout = animating ? ns : 0;
}
static int stats_order(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static inline void stats_print(struct frame_stats *s, unsigned width, unsigned height) {
    static const char *names[] = {"frame interval while animating", "callback to draw",
                                  "CPU compose", "upload and submit", "GPU until fence",
                                  "scroll input to scanout", "page faults per frame", "displayed frame interval"};
    if (!s) return;
    fprintf(stderr, "Frame stats at %ux%u: %u frames, %u retried for want of a swapchain image\n",
            width, height, s->presented, s->skipped);
    for (int k = 0; k < STAT_SERIES; k++) {
        unsigned n = s->n[k];
        if (!n) continue;
        qsort(s->us[k], n, sizeof s->us[k][0], stats_order);
        const uint32_t *v = s->us[k];
        fprintf(stderr, "  %-31s n=%-5u p50 %6.2f  p90 %6.2f  p95 %6.2f  p99 %6.2f  max %6.2f%s\n",
                names[k], n, v[n / 2] / 1e3, v[n * 9 / 10] / 1e3, v[n * 95 / 100] / 1e3,
                v[n * 99 / 100] / 1e3, v[n - 1] / 1e3, k == STAT_FAULTS ? "" : " ms");
        if (k == STAT_SCANOUT)
            fprintf(stderr, "  %u missed refresh periods in %u animated intervals\n", s->missed, n);
        if (k == STAT_INTERVAL) {
            unsigned over = 0, double_ = 0;
            for (unsigned i = 0; i < n; i++) {
                over += v[i] > v[n / 2] * 3 / 2;
                double_ += v[i] > v[n / 2] * 5 / 2;
            }
            fprintf(stderr, "  %u intervals over 1.5x the median, %u over 2.5x\n", over, double_);
        }
    }
}
