// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_H
#define PEAR_NATIVE_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
// A transition samples only the old, low-frequency light field. The
// destination remains the original full-resolution artwork backdrop.
enum { FADE_SIDE = 64 };
struct backdrop_fade {
    float previous;
    uint32_t field[FADE_SIDE * FADE_SIDE];
};
struct lens {
    float cx, cy, hw, hh, corner, depth, intensity, opacity;
};
struct push {
    uint32_t src, dst, overlay, sampler_index;
    uint32_t width, height, mode, count;
    float dx, dy, radius, scale;
    uint64_t lenses, pad;
};
_Static_assert(sizeof(struct push) == 64 && offsetof(struct push, lenses) == 48, "shader push ABI");
_Static_assert(sizeof(struct lens) == 32, "shader lens ABI");
void pear_pack_push(struct push *out, const struct push *in);
void pear_pack_lens(struct lens *out, const float xywh[4], const float material[4]);
void pear_expand(int32_t out[4], const int32_t rect[4], int radius);
#endif
