// SPDX-License-Identifier: GPL-3.0-only
// CPU counterpart to shaders/{blur,glass}.spvasm. The optical field is a
// function of the artwork, material and lens geometry, never of the ink.
// Cache it before compositing so even a single CPU can reuse it on scroll.
#include "software_glass.h"
#include "app.h"
#include "blend.h"
#include "raster.h"
#include <math.h>
#if defined(__aarch64__) && defined(__AARCH64EL__)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <stdlib.h>
#include <string.h>

typedef float color __attribute__((vector_size(16)));
typedef uint8_t bytes4 __attribute__((vector_size(4)));
enum { TW = 64, TH = 16, LEVELS = 7, MAX_PANES = 32 };
enum { EMPTY, NEEDED, READY };
struct image {
    int w, h, cols, rows;
    uint32_t *pixels;
    unsigned char *tiles;
};
struct pane {
    struct lens lens;
    float radius, scaled, reach, blend_x, blend_y, softness;
    float bevel, bend, outer_h, outer_bend, catch, inset;
};
struct tile {
    uint32_t mask, next;
    uint64_t revision;
};
struct software_glass {
    struct area memory;
    struct image level[LEVELS];
    struct tile *tiles;
    float *light[3];
    uint64_t generation, revision;
    struct glass_material m;
    struct glass_optics o;
    struct pane panes[MAX_PANES];
    unsigned count;
    float shadow_span, dispersion;
    bool specular;
};

static inline int min_i(int a, int b) { return a < b ? a : b; }
static inline int max_i(int a, int b) { return a > b ? a : b; }
static inline float lo(float a, float b) { return a < b ? a : b; }
static inline float hi(float a, float b) { return a > b ? a : b; }
static inline float sat(float v) { return lo(hi(v, 0.f), 1.f); }
static inline float mix(float a, float b, float t) { return a + (b - a) * t; }
static inline color blend(color a, color b, float t) { return a + (b - a) * t; }
static inline float luma(color c) {
    return .2125999927520752f * c[0] + .7152000069618225f * c[1] + .0722000002861023f * c[2];
}
static inline float square(float x) { return x * x; }
// GCC scalarizes the four-byte convertvector on ARM64. Widen once per
// sample and use a single four-lane conversion. No overread on the last
// texel of a page. ARMv7 keeps the portable path (NEON is optional there).
static inline color unpack(uint32_t p) {
#if defined(__aarch64__) && defined(__AARCH64EL__)
    uint16x8_t pairs = vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(p)));
    return vcvtq_f32_u32(vmovl_u16(vget_low_u16(pairs))) * (1.f / 255.f);
#elif defined(__SSE2__)
    __m128i zero = _mm_setzero_si128();
    __m128i pairs = _mm_unpacklo_epi8(_mm_cvtsi32_si128((int)p), zero);
    return _mm_cvtepi32_ps(_mm_unpacklo_epi16(pairs, zero)) * (1.f / 255.f);
#else
    bytes4 v;
    memcpy(&v, &p, sizeof v);
    return __builtin_convertvector(v, color) * (1.f / 255.f);
#endif
}
static inline uint32_t pack(color c) {
#if defined(__aarch64__) && defined(__AARCH64EL__)
    uint16x4_t halves = vmovn_u32(vcvtq_u32_f32(c * 255.f + .5f));
    return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(halves, halves))), 0);
#elif defined(__SSE2__)
    __m128i v = _mm_cvttps_epi32(c * 255.f + .5f);
    __m128i halves = _mm_packs_epi32(v, v);
    return (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(halves, halves));
#else
    // Vulkan stores the intermediate levels in UNORM8, including rounding
    // at each level. All filter weights are nonnegative and sum to one.
    bytes4 v = __builtin_convertvector(c * 255.f + .5f, bytes4);
    uint32_t p;
    memcpy(&p, &v, sizeof p);
    return p;
#endif
}
struct coord {
    int a, b;
    float frac;
};
static inline struct coord coord(float uv, int n) {
    float p = lo(hi(uv * n - .5f, 0.f), n - 1.f);
    int a = (int)p;
    // Match the 8-bit subtexel grid measured against the Vulkan snapshots.
    return (struct coord){a, min_i(a + 1, n - 1), nearbyintf((p - a) * 256.f) / 256.f};
}
static inline color bilinear(const struct image *im, struct coord x, struct coord y) {
    const uint32_t *a = im->pixels + y.a * im->w, *b = im->pixels + y.b * im->w;
    return blend(blend(unpack(a[x.a]), unpack(a[x.b]), x.frac), blend(unpack(b[x.a]), unpack(b[x.b]), x.frac),
                 y.frac);
}
static inline color sample(const struct image *im, float u, float v) {
    return bilinear(im, coord(u, im->w), coord(v, im->h));
}

// Request only tiles that can feed the final lenses. Propagate the filter
// support backwards through the pyramid, then evaluate in dependency order.
static void need(struct image *im, int left, int top, int right, int bottom) {
    int x0 = max_i(left, 0) / TW, y0 = max_i(top, 0) / TH;
    int x1 = (min_i(right, im->w) + TW - 1) / TW, y1 = (min_i(bottom, im->h) + TH - 1) / TH;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            unsigned char *t = im->tiles + y * im->cols + x;
            if (*t == EMPTY) *t = NEEDED;
        }
}
static void dependencies(struct image *src, const struct image *dst) {
    // The largest axial tap is four source texels away. Include its
    // bilinear neighbour and round the requested support outwards.
    for (int y = 0; y < dst->rows; y++)
        for (int x = 0; x < dst->cols; x++)
            if (dst->tiles[y * dst->cols + x] == NEEDED)
                need(src, x * TW * src->w / dst->w - 5, y * TH * src->h / dst->h - 5,
                     (x + 1) * TW * src->w / dst->w + 6, (y + 1) * TH * src->h / dst->h + 6);
}
struct blur_pass {
    struct image *src, *dst;
    float spread;
    bool up;
};
static inline void taps(struct coord c[5], int x, int n, int src, float step, bool up) {
    float uv = (x + .5f) / n;
    c[1] = coord(uv - step, src);
    c[3] = coord(uv + step, src);
    if (up) {
        c[0] = coord(uv - 2 * step, src);
        c[2] = coord(uv, src);
        c[4] = coord(uv + 2 * step, src);
    }
}
// A column of 16 outputs would independently unpack 832 RGBA values.
// Cache the five horizontal interpolants per source row in L1. Keep the
// vertical arithmetic, rounding and addition tree identical to bilinear().
static inline color vertical(color stripe[][5], int k, struct coord y) {
    return blend(stripe[y.a][k], stripe[y.b][k], y.frac);
}
static void reconstruct(const struct image *src, struct image *dst, float step,
                        int x0, int end, int y0, int bottom) {
    struct coord rows[TH][5];
    int count = bottom - y0;
    if (count <= 0) return;
    for (int j = 0; j < count; j++)
        taps(rows[j], y0 + j, dst->h, src->h, (1.f / src->h) * step, true);
    int base = rows[0][0].a, span = rows[count - 1][4].b - base + 1;
    for (int j = 0; j < count; j++)
        for (int k = 0; k < 5; k++) {
            rows[j][k].a -= base;
            rows[j][k].b -= base;
        }
    // src is at most as tall as dst. Allow four extra rows on either
    // side, the bilinear neighbour and one row for coordinate rounding.
    color stripe[TH + 10][5];
    for (int x = x0; x < end; x++) {
        struct coord u[5];
        taps(u, x, dst->w, src->w, (1.f / src->w) * step, true);
        for (int r = 0; r < span; r++) {
            const uint32_t *p = src->pixels + (base + r) * src->w;
            for (int k = 0; k < 5; k++)
                stripe[r][k] = blend(unpack(p[u[k].a]), unpack(p[u[k].b]), u[k].frac);
        }
        for (int j = 0; j < count; j++) {
            const struct coord *v = rows[j];
            color diag = (vertical(stripe, 3, v[3]) + vertical(stripe, 1, v[1])) +
                         (vertical(stripe, 3, v[1]) + vertical(stripe, 1, v[3]));
            color axial = (vertical(stripe, 3, v[2]) + vertical(stripe, 1, v[2])) +
                          (vertical(stripe, 2, v[3]) + vertical(stripe, 2, v[1]));
            color far = (vertical(stripe, 4, v[2]) + vertical(stripe, 0, v[2])) +
                        (vertical(stripe, 2, v[4]) + vertical(stripe, 2, v[0]));
            color sum = vertical(stripe, 2, v[2]) * .10546875f + diag * .07708740234375f;
            sum += axial * .0902099609375f;
            sum += far * .05633544921875f;
            dst->pixels[(y0 + j) * dst->w + x] = pack(sum);
        }
    }
}
static void filter_tiles(void *ctx, int first, int last) {
    const struct blur_pass *pass = ctx;
    struct image *src = pass->src, *dst = pass->dst;
    for (int by = first; by < last; by++)
        for (int bx = 0; bx < dst->cols; bx++) {
            unsigned char *state = dst->tiles + by * dst->cols + bx;
            if (*state != NEEDED) continue;
            int x0 = bx * TW, end = min_i(x0 + TW, dst->w), bottom = min_i((by + 1) * TH, dst->h);
            if (pass->up) {
                reconstruct(src, dst, pass->spread, x0, end, by * TH, bottom);
            } else {
                struct coord columns[TW][5];
                for (int x = x0; x < end; x++)
                    taps(columns[x - x0], x, dst->w, src->w, .5f / src->w, false);
                for (int y = by * TH; y < bottom; y++) {
                    struct coord v[5];
                    taps(v, y, dst->h, src->h, .5f / src->h, false);
                    for (int x = x0; x < end; x++) {
                        const struct coord *u = columns[x - x0];
                        color diag = (bilinear(src, u[3], v[3]) + bilinear(src, u[1], v[1])) +
                                     (bilinear(src, u[3], v[1]) + bilinear(src, u[1], v[3]));
                        dst->pixels[y * dst->w + x] = pack(diag * .25f);
                    }
                }
            }
            *state = READY;
        }
}

// Continuous corners, with per-axis interpolation to a circle for capsules.
static struct pane resolve(const struct software_glass *g, struct lens l) {
    const float scale = 1.5286649465560913f;
    float half = lo(l.hw, l.hh), r = lo(hi(l.corner, 0), half), inv = 1.f / hi(r, .0001f);
    float bx = sat((scale - l.hw * inv) * 1.891557216644287f),
          by = sat((scale - l.hh * inv) * 1.891557216644287f);
    bool wide = l.hw > 2 * l.hh, clear = g->m.look == 3;
    float bevel = lo(hi(l.depth, 1), hi(half, 1)), power = lo(hi(l.intensity * g->o.refraction, 0), 3.6f);
    float gain = clear ? 2.75f : wide ? 1.65f : 2.2f;
    float outer_h = hi(bevel * (wide ? .72f : .62f), 2 * g->m.scale);
    // Beyond this inset all position-dependent rim, bevel and shadow
    // terms have reached zero, even at the maximum optical settings.
    float wall = hi(6 * g->o.rim_width, g->o.kf_lobe1[0] * g->o.rim_width + g->o.kf_lobe1[3]);
    float inset = hi(hi(scale * r, wall * g->m.scale + 1), hi(bevel, outer_h)) + 1;
    return (struct pane){.inset = inset,
                         .lens = l,
                         .radius = r,
                         .scaled = r * scale,
                         .reach = mix(r * scale, r, hi(bx, by)),
                         .blend_x = bx,
                         .blend_y = by,
                         .softness = wide ? g->m.dock_softness : g->m.softness,
                         .bevel = bevel,
                         .bend = lo(bevel * gain * power, half),
                         .outer_h = outer_h,
                         .outer_bend = lo(outer_h * (wide ? 1.15f : .85f) * power, half * .5f),
                         .catch = g->o.outer_catch >= 0     ? g->o.outer_catch
                                  : clear || g->m.look == 6 ? 0
                                  : wide                    ? .20f
                                                            : .42f};
}
static inline float distance_to_edge(const struct pane *p, float x, float y) {
    float side = hi(x, y);
    if (p->radius <= .00001f) return side;
    // At a half-pixel boundary even a few ULPs decide between the shadow
    // and the antialiased face. Preserve the shader's calculation there.
    if (side <= -p->scaled && p->blend_x == 0 && p->blend_y == 0) return side;
    float inv = 1.f / hi(p->scaled, .0001f);
    float u = hi((x + p->scaled) * inv, 0), v = hi((y + p->scaled) * inv, 0);
    float len = sqrtf(u * u + v * v);
    // On a straight edge t is zero, so the polynomial's denominator
    // is one. For v > u only blend_x survives. On the other axis keep
    // both blends unless disabled: mix(a, b, 1) can round differently.
    if (p->blend_x == 0 && ((u == 0 && v > 0) || (v == 0 && p->blend_y == 0))) {
        float curve = (len + 1) - 1;
        return lo(side + p->reach, 0) + p->scaled * (curve - 1);
    }
    float t = hi(u, v) > .00001f ? lo(u, v) / hi(hi(u, v), .0001f) : 0;
    float k = fmaf(-.9260540008544922f, t, 3.1560099124908447f);
    k = fmaf(k, t, -3.6412200927734375f);
    k = fmaf(k, t, 1.268030047416687f);
    k = fmaf(k, t, .2685309946537018f);
    float curve = (len + 1) - 1.f / hi(fmaf(-t * t * sat(len), k, 1.f), .0001f);
    if (p->blend_x > 0 || p->blend_y > 0) {
        float a = hi(fmaf(u, 1.5286649465560913f, -.5286650061607361f), 0);
        float b = hi(fmaf(v, 1.5286649465560913f, -.5286650061607361f), 0);
        float circle = fmaf(sqrtf(a * a + b * b), .6541655659675598f, .3458344340324402f);
        curve = mix(mix(curve, circle, p->blend_x), mix(curve, circle, p->blend_y),
                    sat(v > u ? t - .5f : 1.5f - t));
    }
    return lo(side + p->reach, 0) + p->scaled * (curve - 1);
}
static inline float dome(float d, float h) {
    float t = sat(d / h);
    return 1 - sat(sqrtf((2 - t) * t));
}
static inline float shadow(float x) {
    x = 4 * sat(x * .5f + .5f) - 2;
    float p = fmaf(.0029544830322265625f, x * x, -.0344543457f);
    p = fmaf(p, x * x, .168212891f);
    p = fmaf(p, x * x, -.560546875f);
    return sat(fmaf(p, x, .5f));
}
static inline color sample_line(const uint32_t *line, int stride, int n, float uv) {
    struct coord c = coord(uv, n);
    return blend(unpack(line[c.a * stride]), unpack(line[c.b * stride]), c.frac);
}
static inline color fringe(const struct image *im, float u, float v, float du, float dv) {
    struct coord x = coord(u, im->w), y = coord(v, im->h);
    color mid = bilinear(im, x, y);
    if (du == 0 && dv == 0) return mid;
    const float a = 1.f / 3.f, b = 2.f / 3.f;
    color p1, m1, p2, m2, p3, m3;
    // Along a straight rim all six neighbours can share one texel
    // row or column. Only skip a zero-weight interpolation, never a
    // fraction rounded up to one or shifted off-grid by magnification.
    bool column = du == 0 && x.frac == 0;
    if (column || (dv == 0 && y.frac == 0)) {
        const uint32_t *line = im->pixels + (column ? x.a : y.a * im->w);
        int stride = column ? im->w : 1, n = column ? im->h : im->w;
        float t = column ? v : u, d = column ? dv : du;
        p1 = sample_line(line, stride, n, t + d * a);
        m1 = sample_line(line, stride, n, t - d * a);
        p2 = sample_line(line, stride, n, t + d * b);
        m2 = sample_line(line, stride, n, t - d * b);
        p3 = sample_line(line, stride, n, t + d);
        m3 = sample_line(line, stride, n, t - d);
    } else {
        p1 = sample(im, u + du * a, v + dv * a);
        m1 = sample(im, u - du * a, v - dv * a);
        p2 = sample(im, u + du * b, v + dv * b);
        m2 = sample(im, u - du * b, v - dv * b);
        p3 = sample(im, u + du, v + dv);
        m3 = sample(im, u - du, v - dv);
    }
    return (color){.5f * fmaf(p1[0], a, fmaf(p2[0], b, p3[0])),
                   a * fmaf(p2[1] + m2[1], a, fmaf(p1[1] + m1[1], b, mid[1])),
                   .5f * fmaf(m1[2], a, fmaf(m2[2], b, m3[2])), 1};
}
static inline float linear(float c) {
    c = sat(c);
    return c <= .040449936f ? c * .0773993805f : powf(fmaf(c, .94786733f, .05213270f), 2.4f);
}
static inline float srgb(float c) {
    c = sat(c);
    return c <= .00313080495f ? c * 12.92f : fmaf(powf(c, .4166666567f), 1.055f, -.055f);
}
static inline float highlight(float edge, float dot, const float *lobe) {
    float a = edge * sat((dot - lobe[1]) / hi(1 - lobe[1], .000001f));
    return a / hi(fmaf(lobe[2], 1 - a, 1), .000001f);
}
static inline float mapped(const float *m, color c) {
    return lo(1, hi(-.75f, m[0] * c[0] + m[1] * c[1] + m[2] * c[2] + m[3]));
}
static inline color reflection(const struct software_glass *g, color body, float d, float nx, float ny) {
    const struct glass_optics *o = &g->o;
    float scale = g->m.scale, wall = hi(6 * scale * o->rim_width, .0001f);
    const float *s = o->kf_lobe0, *b = o->kf_lobe1;
    float dp = d / scale - b[3], hd = hi(b[0] * o->rim_width, .0001f);
    if (!(g->specular && dp <= hd + 1.f / scale) && !(o->caustic > .00001f && d < wall)) return body;
    float dot = o->key_x * nx + o->key_y * ny, aa = sat(fmaf(dp, scale, .5f));
    float hs = hi(s[0] * o->rim_width, .0001f);
    float ts = sat(dp / hs);
    float sharp = aa * sat(fmaf(hs - dp, scale, .5f)) * (ts < 1 ? fmaf(-s[3], ts, 1) : 0);
    float diffuse = aa * sat(fmaf(hd - dp, scale, .5f)) * (1 - sat(dp / hd));
    // Both lobes are narrower than 90 degrees, so at most one of the
    // opposed key/fill directions contributes to either lobe.
    float alpha = sat(sat(highlight(sharp, fabsf(dot), s) + highlight(diffuse, fabsf(dot), b)) * o->specular);
    float fall = 1 - sat(d / wall);
    float caustic = fall * fall * fall * hi(dot, -.55f * dot) * .22f * o->caustic;
    if (alpha + caustic <= .00001f) return body;
    color lin = {linear(body[0]), linear(body[1]), linear(body[2]), 1};
    color lit = {mapped(o->kf_m0, lin), mapped(o->kf_m1, lin), mapped(o->kf_m2, lin), 1};
    lin = blend(lin, lit, alpha) + caustic;
    return (color){srgb(lin[0]), srgb(lin[1]), srgb(lin[2]), 1};
}

static inline color tint(const struct software_glass *g, color light, float s) {
    const struct glass_optics *o = &g->o;
    float lum = luma(light);
    float boost = g->m.look == 5 ? .35f : g->m.look == 6 ? 0 : (1 - sat(fmaf(-lum, .45f, 1))) * .3f * s;
    boost = fmaf(boost, o->saturation, hi(o->saturation - 1, 0) * .22f);
    color rich = light + (light - lum) * boost;
    return rich * fmaf(-.09f, s, 1) + (color){.045f, .05f, .06f, 0} * s;
}
static inline color fill(color c, color blur, float s) {
    float l = luma(blur);
    for (int i = 0; i < 3; i++) {
        float val = mix(lo(c[i], blur[i]), hi(c[i], blur[i]), l);
        c[i] = mix(c[i], val, s * .32f);
    }
    return c;
}
static inline color shade(const struct software_glass *g, const struct pane *p, int x, int y, color base,
                          color under) {
    const struct image *bg = &g->level[0], *soft = &g->level[LEVELS - 1];
    const struct glass_optics *o = &g->o;
    float px = x + .5f - p->lens.cx, py = y + .5f - p->lens.cy;
    float bx = fabsf(px) - p->lens.hw, by = fabsf(py) - p->lens.hh;
    if (hi(bx, by) >= .5f + g->shadow_span) return under;
    float d = -distance_to_edge(p, bx, by);
    float opacity = sat(p->lens.opacity) * g->m.strength;
    if (d <= -.5f) {
        if (o->shadow <= .00001f || d <= -.5f - g->shadow_span) return under;
        return under * (1 - shadow((-d - .5f) / g->shadow_span) * o->shadow * .44f * opacity);
    }
    float qx = hi(0, bx + p->reach), qy = hi(0, by + p->reach), len2 = qx * qx + qy * qy;
    float nx = bx > by ? 1 : 0, ny = 1 - nx;
    if (p->radius > .00001f && len2 > 1e-10f) {
        float inv = 1.f / sqrtf(len2);
        nx = qx * inv;
        ny = qy * inv;
    }
    if (px < 0) nx = -nx;
    if (py < 0) ny = -ny;
    float inner = dome(d, p->bevel), outer = dome(d, p->outer_h);
    float travel = p->bend * inner, off = p->outer_bend * outer;
    float dx = 1.f / bg->w, dy = 1.f / bg->h, u = (x + .5f) * dx, v = (y + .5f) * dy;
    float ox = nx * dx * off, oy = ny * dy * off;
    float s = p->softness;
    color blur = s > .00001f ? unpack(soft->pixels[y * bg->w + x]) : base;
    color light = blend(base, blur, s);
    if (travel > .00001f || o->magnify > .00001f) {
        float ax = nx * dx * travel, ay = ny * dy * travel;
        color c = fringe(bg, u - ax - px * dx * o->magnify, v - ay - py * dy * o->magnify, ax * g->dispersion,
                         ay * g->dispersion);
        light = blend(light, fill(c, blur, s), o->magnify > .00001f ? 1 : inner);
        float weight = outer * p->catch;
        if (weight > .00001f) light = blend(light, sample(bg, u + ox, v + oy), weight);
    }
    color body = tint(g, light, s);
    if (s * outer > .00001f && g->m.look != 6) {
        float w = square(square(sat(luma(body)) * .5f + .5f) * outer) * s * (.28f * o->fresnel);
        body = blend(body, sample(soft, u + ox * .65f, v + oy * .65f), w);
    }
    color lit = reflection(g, body, d, nx, ny);
    if (g->specular) lit += (1.f - lit) * (inner * inner * inner * (.035f * o->fresnel));
    float t = sat(d + .5f);
    return blend(under, lit, opacity * t * t * (3 - 2 * t));
}

// Inside large panes the normal has no effect. Magnification can still
// sample the original texture, but all seven dispersion taps coincide.
static void interior(struct software_glass *g, const struct pane *p, int x0, int y0, int end, int bottom) {
    const struct image *bg = g->level, *soft = bg + LEVELS - 1;
    float s = p->softness, alpha = sat(p->lens.opacity) * g->m.strength, mag = g->o.magnify;
    float dx = 1.f / bg->w, dy = 1.f / bg->h;
    struct coord u[TW];
    if (mag > .00001f)
        for (int x = x0; x < end; x++) {
            float px = x + .5f;
            u[x - x0] = coord(px * dx - (px - p->lens.cx) * dx * mag, bg->w);
        }
    for (int y = y0; y < bottom; y++) {
        float py = y + .5f;
        struct coord v = coord(py * dy - (py - p->lens.cy) * dy * mag, bg->h);
        for (int x = x0; x < end; x++) {
            int i = y * bg->w + x;
            color base = unpack(bg->pixels[i]);
            color blur = s > .00001f ? unpack(soft->pixels[i]) : base;
            color field = blend(base, blur, s);
            if (mag > .00001f) field = blend(field, fill(bilinear(bg, u[x - x0], v), blur, s), 1);
            color lit = blend(base, tint(g, field, s), alpha);
            for (int c = 0; c < 3; c++)
                g->light[c][i] = sat(lit[c]);
        }
    }
}

// Tiles are disjoint writes, even when several panes cast overlapping
// shadows. Apply the panes in the same order as the shader's bit scan.
struct lighting {
    struct software_glass *g;
    uint32_t changed;
    // A sliding pane without magnification samples stationary artwork.
    // Only rows close to its old or new horizontal edges need repainting.
    struct {
        float top, bottom;
    } fixed[MAX_PANES];
};
static void light_tiles(void *ctx, int first, int last) {
    const struct lighting *job = ctx;
    struct software_glass *g = job->g;
    const struct image *bg = g->level;
    for (int by = first; by < last; by++)
        for (int bx = 0; bx < bg->cols; bx++) {
            struct tile *t = &g->tiles[by * bg->cols + bx];
            uint32_t old = t->mask;
            t->mask = t->next;
            t->next = 0;
            if (old == t->mask && !(old & job->changed)) continue;
            // A tile vacated by the lens also needs its plain backdrop restored.
            if (!t->mask) {
                t->revision = g->revision;
                continue;
            }
            int x0 = bx * TW, end = min_i(x0 + TW, bg->w), bottom = min_i((by + 1) * TH, bg->h);
            if (!(t->mask & (t->mask - 1))) {
                unsigned k = __builtin_ctz(t->mask);
                if (old == t->mask && by * TH >= job->fixed[k].top && bottom <= job->fixed[k].bottom)
                    continue;
                const struct pane *p = &g->panes[k];
                float hx = p->lens.hw - p->inset, hy = p->lens.hh - p->inset;
                if (x0 >= p->lens.cx - hx && end <= p->lens.cx + hx && by * TH >= p->lens.cy - hy &&
                    bottom <= p->lens.cy + hy) {
                    t->revision = g->revision;
                    interior(g, p, x0, by * TH, end, bottom);
                    continue;
                }
            }
            t->revision = g->revision;
            for (int y = by * TH; y < bottom; y++)
                for (int x = x0; x < end; x++) {
                    int i = y * bg->w + x;
                    color base = unpack(bg->pixels[i]), under = base;
                    for (unsigned bits = t->mask; bits; bits &= bits - 1)
                        under = shade(g, g->panes + __builtin_ctz(bits), x, y, base, under);
                    for (int c = 0; c < 3; c++)
                        g->light[c][i] = sat(under[c]);
                }
        }
}

uint64_t glass_revision(const struct software_glass *g) {
    return g ? g->revision : 0;
}

void glass_damage(const struct software_glass *g, uint64_t since, glass_damage_fn *mark, void *ctx) {
    const struct image *bg = g->level;
    for (int y = 0; y < bg->rows; y++) {
        const struct tile *tiles = g->tiles + y * bg->cols;
        int x = 0;
        while (x < bg->cols) {
            if (tiles[x].revision <= since) {
                ++x;
                continue;
            }
            int left = x++;
            while (x < bg->cols && tiles[x].revision > since) ++x;
            mark(ctx, left * TW, y * TH, min_i(x * TW, bg->w), min_i((y + 1) * TH, bg->h));
        }
    }
}

void glass_free(struct software_glass *g) {
    if (g) area_free(&g->memory);
    free(g);
}
static struct software_glass *allocate(struct software_glass *old, int w, int h) {
    struct software_glass *g = calloc(1, sizeof *g);
    if (!g) {
        glass_free(old);
        return NULL;
    }
    size_t size = 3 * ((size_t)w * h * sizeof(float) + 64);
    for (int n = 0; n < LEVELS; n++) {
        int div = 1 << min_i(n, LEVELS - 1 - n);
        struct image *im = g->level + n;
        im->w = (w + div - 1) / div;
        im->h = (h + div - 1) / div;
        im->cols = (im->w + TW - 1) / TW;
        im->rows = (im->h + TH - 1) / TH;
        size += (size_t)im->cols * im->rows * (n ? 1 : sizeof(struct tile)) + 128;
        if (n) size += (size_t)im->w * im->h * sizeof(uint32_t);
    }
    // Keep the guarded Linux mapping across small window resizes. Only
    // metadata must be clear: tile state guards every read of old pixels.
    if (old && old->memory.size >= size && old->memory.size - size <= GLASS_SLACK) {
        g->memory = old->memory;
        g->memory.used = 0;
        old->memory = (struct area){0};
    }
    glass_free(old);
    if (!g->memory.base) g->memory = area_new(glass_capacity(size), false);
    if (!g->memory.base) {
        free(g);
        return NULL;
    }
    for (int c = 0; c < 3; c++)
        g->light[c] = take(&g->memory, (size_t)w * h * sizeof(float));
    g->tiles = take(&g->memory, (size_t)g->level->cols * g->level->rows * sizeof(struct tile));
    memset(g->tiles, 0, (size_t)g->level->cols * g->level->rows * sizeof(struct tile));
    for (int n = 1; n < LEVELS; n++) {
        struct image *im = g->level + n;
        im->pixels = take(&g->memory, (size_t)im->w * im->h * sizeof(uint32_t));
        im->tiles = take(&g->memory, (size_t)im->cols * im->rows);
    }
    return g;
}

struct software_glass *glass_prepare(struct software_glass **cache, const uint32_t *background, unsigned w,
                                     unsigned h, uint64_t generation, const struct glass_material *m,
                                     const struct glass_optics *o, const struct lens *lenses,
                                     unsigned count) {
    if (!count || !lenses || !background || count > MAX_PANES || !m->strength ||
        !(m->spread >= 0 && m->spread <= 2) || !w || !h || w > 8192 ||
        h > 8192 || (size_t)w * h > 33554432)
        return NULL;
    struct software_glass *g = *cache;
    if (!g || g->level->w != (int)w || g->level->h != (int)h) {
        *cache = g = allocate(g, w, h);
        if (!g) return NULL;
    }
    struct image *bg = g->level;
    bool artwork = bg->pixels != background || generation != g->generation;
    bool clear = artwork || m->spread != g->m.spread;
    bool reset = clear || memcmp(m, &g->m, sizeof *m) || memcmp(o, &g->o, sizeof *o);
    uint32_t changed = reset ? UINT32_MAX : 0;
    if (!reset) {
        for (unsigned i = 0; i < count; i++)
            if (i >= g->count || memcmp(&g->panes[i].lens, lenses + i, sizeof *lenses)) changed |= 1u << i;
        if (!changed && count == g->count) return g;
    }
    g->revision++;
    bg->pixels = (uint32_t *)background;
    g->generation = generation;
    g->count = count;
    g->m = *m;
    g->o = *o;
    g->shadow_span = 16 * m->scale * o->shadow;
    g->dispersion = o->dispersion >= 0 ? o->dispersion : m->look == 6 ? .34f : .1f;
    g->specular = o->specular > .00001f && (m->look != 6 || o->specular > 1);
    // Diffusion changes the reconstruction taps, never the reduction.
    if (clear)
        for (int n = artwork ? 1 : 4; n < LEVELS; n++) {
            struct image *im = g->level + n;
            memset(im->tiles, EMPTY, (size_t)im->cols * im->rows);
        }
    struct lighting job = {.g = g, .changed = changed};
    for (unsigned i = 0; i < count; i++) {
        struct lens l = lenses[i];
        struct pane *p = &g->panes[i];
        struct lens old = p->lens;
        *p = resolve(g, l);
        float cy = old.cy;
        old.cy = l.cy;
        if (!reset && o->magnify == 0 && !memcmp(&old, &l, sizeof l)) {
            float h = l.hh - p->inset;
            job.fixed[i].top = hi(l.cy, cy) - h;
            job.fixed[i].bottom = lo(l.cy, cy) + h;
        }
        if (l.opacity <= 0) continue;
        int x = (int)floorf(l.cx - l.hw), y = (int)floorf(l.cy - l.hh);
        int r = (int)ceilf(l.cx + l.hw), b = (int)ceilf(l.cy + l.hh);
        int pad = (int)ceilf(g->shadow_span) + 1;
        for (int j = max_i(0, y - pad) / TH; j * TH < min_i(bg->h, b + pad); j++)
            for (int k = max_i(0, x - pad) / TW; k * TW < min_i(bg->w, r + pad); k++)
                g->tiles[j * bg->cols + k].next |= 1u << i;
        if (p->softness > .00001f) {
            int halo = (int)ceilf(p->outer_bend * .65f) + 2;
            need(g->level + LEVELS - 1, x - halo, y - halo, r + halo, b + halo);
        }
    }
    for (int n = LEVELS - 1; n > 1; n--)
        dependencies(g->level + n - 1, g->level + n);
    for (int n = 1; n < LEVELS; n++) {
        struct image *im = g->level + n;
        if (!memchr(im->tiles, NEEDED, (size_t)im->cols * im->rows)) continue;
        struct blur_pass job = {im - 1, im, m->spread, n > 3};
        raster_compute(filter_tiles, &job, im->rows, (size_t)im->w * TH * 4);
    }
    raster_compute(light_tiles, &job, bg->rows, (size_t)w * TH * 4);
    return g;
}

// Keep the common full-width case contiguous and the output unaliased
// so the compiler can vectorize both the full frame and short spans.
static inline void flatten_span(uint32_t *restrict dst, const uint32_t *overlay, const uint32_t *bg, size_t n,
                                bool bgr) {
    for (size_t i = 0; i < n; ++i) {
        uint32_t o = overlay[i], b = bg[i], k = 255 - (o >> 24);
        uint32_t r = (o & 255) + div255((b & 255) * k + 127),
                 g = (o >> 8 & 255) + div255((b >> 8 & 255) * k + 127),
                 bl = (o >> 16 & 255) + div255((b >> 16 & 255) * k + 127);
        r = r > 255 ? 255 : r;
        g = g > 255 ? 255 : g;
        bl = bl > 255 ? 255 : bl;
        dst[i] = 0xff000000u | (bgr ? r << 16 | g << 8 | bl : bl << 16 | g << 8 | r);
    }
}
// The foreground changes independently of the glass. Preserve sub-byte
// precision until source-over, just as the final imageStore does.
static inline unsigned channel(unsigned front, float light, float k) {
    float value = (front * (1.f / 255.f) + light * k) * 255.f;
    return (unsigned)nearbyintf(lo(value, 255.f));
}
static void lit_span(uint32_t *restrict dst, const uint32_t *overlay, const struct software_glass *glass,
                     size_t offset, size_t n, bool bgr) {
    const float *lo8 = glass->light[bgr ? 2 : 0] + offset, *mid = glass->light[1] + offset,
                *hi8 = glass->light[bgr ? 0 : 2] + offset;
    for (size_t i = 0; i < n; i++) {
        uint32_t o = overlay[i];
        float k = 1.f - (o >> 24) * (1.f / 255.f);
        unsigned r = channel((o >> (bgr ? 16 : 0)) & 255, lo8[i], k);
        unsigned g = channel((o >> 8) & 255, mid[i], k);
        unsigned b = channel((o >> (bgr ? 0 : 16)) & 255, hi8[i], k);
        dst[i] = 0xff000000u | (b << 16) | (g << 8) | r;
    }
}
void glass_span(const struct software_glass *g, uint32_t *dst, const uint32_t *overlay, const uint32_t *bg,
                size_t offset, size_t length, bool bgr) {
    if (!g) {
        flatten_span(dst + offset, overlay + offset, bg + offset, length, bgr);
        return;
    }
    const struct image *im = g->level;
    int y = offset / im->w, x = offset % im->w;
    while (length) {
        const struct tile *row = g->tiles + (y / TH) * im->cols;
        int end = x + min_i(length, im->w - x);
        while (x < end) {
            int k = x / TW;
            bool lit = row[k].mask != 0;
            while (++k * TW < end && (row[k].mask != 0) == lit) {
            }
            int n = min_i(k * TW, end) - x;
            if (lit)
                lit_span(dst + offset, overlay + offset, g, offset, n, bgr);
            else
                flatten_span(dst + offset, overlay + offset, bg + offset, n, bgr);
            length -= n;
            offset += n;
            x += n;
        }
        x = 0;
        y++;
    }
}
