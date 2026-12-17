// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Source-over for one overlay pixel at 8-bit coverage.
static inline void over(uint32_t *p, uint32_t color, int coverage) {
    unsigned alpha = ((color >> 24) * coverage + 127) / 255;
    if (!alpha) return;
    if (alpha == 255) {
        *p = color;
        return;
    }
    unsigned d = *p, k = 255 - alpha;
    unsigned rb = ((color & 0xff00ff) * alpha + (d & 0xff00ff) * k + 0x800080);
    rb = ((rb + ((rb >> 8) & 0xff00ff)) >> 8) & 0x00ff00ff;
    unsigned g = (((color >> 8) & 255) * alpha + ((d >> 8) & 255) * k + 127) / 255;
    *p = rb | (g << 8) | ((alpha + ((d >> 24) * k + 127) / 255) << 24);
}

// x / 255 without a division, exact for 0 <= x <= 65534 (tests/blend.c),
// which covers every 8-bit product sum below.
static inline uint32_t div255(uint32_t x) { return (x + 1 + (x >> 8)) >> 8; }

// over(p + i, color, 255) for n pixels, bit for bit. Solid rounded boxes are
// most of every frame; one colour over a run vectorizes where the per-pixel
// path cannot. replace clears each pixel first, as tile_layer does.
static inline void over_span(uint32_t *restrict p, size_t n, uint32_t color, bool replace) {
    uint32_t alpha = color >> 24;
    if (replace || alpha == 255) {
        uint32_t v = replace ? 0 : color;
        if (replace) over(&v, color, 255);
        for (size_t i = 0; i < n; i++)
            p[i] = v;
        return;
    }
    if (!alpha) return;
    uint32_t k = 255 - alpha;
    uint32_t rb0 = (color & 0xff00ffu) * alpha + 0x800080u;
    uint32_t g0 = ((color >> 8) & 255) * alpha + 127;
    for (size_t i = 0; i < n; i++) {
        uint32_t d = p[i];
        uint32_t rb = rb0 + (d & 0xff00ffu) * k;
        rb = ((rb + ((rb >> 8) & 0xff00ffu)) >> 8) & 0x00ff00ffu;
        uint32_t g = div255(g0 + ((d >> 8) & 255) * k);
        uint32_t a = alpha + div255((d >> 24) * k + 127);
        p[i] = rb | g << 8 | a << 24;
    }
}
