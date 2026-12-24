// SPDX-License-Identifier: GPL-3.0-only
#include "software_glass.h"
#include "raster.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { W = 577, H = 349, N = W * H };
static uint32_t bg[N], overlay[N], fresh[N], cached[N];
static struct software_glass *live;
static uint32_t retained[N];
static bool check_damage;
static void repaint(void *ctx, int left, int top, int right, int bottom) {
    int width = *(int *)ctx;
    assert(left >= 0 && top >= 0 && left < right && right <= width && top < bottom && bottom <= H);
    for (int y = top; y < bottom; y++)
        glass_span(live, retained, overlay, bg, (size_t)y * width + left, right - left, true);
}
static struct lens lenses[] = {{160, 144, 129, 123, 16, 17, .85f, 1},
                               {320, 85, 105, 38, 28, 12, .97f, .94f},
                               {522, 198, 64, 64, 64, 18, .7f, 1}};
static struct glass_optics optics = {.refraction = 1.25f,
                                     .dispersion = .35f,
                                     .specular = .9f,
                                     .fresnel = 1,
                                     .key_y = -1,
                                     .saturation = 1.1f,
                                     .outer_catch = .5f,
                                     .shadow = .6f,
                                     .caustic = .8f,
                                     .rim_width = 1,
                                     .kf_lobe0 = {1, .17f, 0, .75f},
                                     .kf_lobe1 = {8, .61f, 11, 0}};

static void compare(int w, int h, int generation, int count, struct glass_material m) {
    struct software_glass *cold = NULL;
    assert(glass_prepare(&cold, bg, w, h, generation, &m, &optics, lenses, count));
    glass_span(cold, fresh, overlay, bg, 0, w * h, false);
    glass_free(cold);
    uint64_t before = glass_revision(live);
    assert(glass_prepare(&live, bg, w, h, generation, &m, &optics, lenses, count));
    // Split in the middle of a tile as happens with partial repaints.
    glass_span(live, cached, overlay, bg, 0, 73, true);
    glass_span(live, cached, overlay, bg, 73, w * h - 73, true);
    // The first pair changes the foreground independently. Thereafter
    // only lighting changes until the artwork or dimensions change.
    if (check_damage) {
        glass_damage(live, before, repaint, &w);
        assert(!memcmp(retained, cached, (size_t)w * h * sizeof *cached));
    }
    memcpy(retained, cached, (size_t)w * h * sizeof *cached);
    int changed = 0;
    for (int i = 0; i < w * h; ++i) {
        uint32_t p = fresh[i];
        assert((p >> 24) == 255);
        assert(cached[i] == ((p & 0xff00ff00u) | ((p & 255) << 16) | (p >> 16 & 255)));
        if (overlay[i] >> 24 == 255) assert(p == overlay[i]);
        if (!overlay[i] && bg[i] != p) ++changed;
    }
    assert(changed > 0);
}

int main(void) {
    for (unsigned i = 0; i < N; ++i) {
        bg[i] = 0xff000000u | ((i * 0x12345u) & 0xffffffu);
        overlay[i] = i % 23 == 0 ? 0xff812338u : i % 3 == 0 ? 0x40100804u : 0;
    }
    raster_start(2);
    struct glass_material m = glass_material(2, 50, 89, 2);
    compare(W, H, 1, 2, m);
    memset(overlay, 0, sizeof overlay);
    compare(W, H, 1, 2, m);
    check_damage = true;
    lenses[0].cy += 18;
    compare(W, H, 1, 2, m);
    compare(W, H, 1, 3, m);
    lenses[1].cx = 476;
    compare(W, H, 1, 3, m);
    compare(W, H, 1, 1, m);
    optics.magnify = .12f;
    compare(W, H, 1, 3, m);
    check_damage = false;
    for (int i = 0; i < N; ++i)
        bg[i] ^= 0xffffff;
    compare(W, H, 2, 3, m);
    compare(W, H, 2, 3, glass_material(3, 0, 94, 1));
    compare(W, H, 2, 3, glass_material(4, 85, 95, 1));
    // Change only the spread, then grow and shrink on the same backing
    // map. Stale tile flags must never expose the previous layout.
    compare(W, H, 2, 3, m);
    struct glass_material wide = m;
    wide.spread = 2.f;
    compare(W, H, 2, 3, wide);
    compare(W - 5, H - 13, 2, 2, m);
    compare(W, H, 2, 3, wide);
    compare(W - 1, H - 1, 2, 3, m);
    wide.spread = 2.01f;
    assert(!glass_prepare(&live, bg, W, H, 2, &wide, &optics, lenses, 3));
    assert(!glass_prepare(&live, bg, W, H, 2, &m, &optics, lenses, 0));
    m.strength = 0;
    assert(!glass_prepare(&live, bg, W, H, 2, &m, &optics, lenses, 3));
    glass_span(NULL, cached, overlay, bg, 0, N, false);
    assert(!memcmp(cached, bg, sizeof bg));
    glass_free(live);
    raster_stop();
    puts("Software glass cache matches fresh composition after motion, overlap, artwork, settings and "
         "resize.");
}
