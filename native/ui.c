// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "controls.h"
#include "motion.h"
#include "scroll.h"
#include "library.h"
#include "lyrics.h"
#include "download.h"
#include <stdatomic.h>
#include <ctype.h>
#include <time.h>
#include "firefox.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <png.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
extern const unsigned char pear_font[], pear_font_end[], pear_logo[], pear_logo_end[];
extern const unsigned char pear_icons[], pear_icons_end[];
// Rasterize each glyph once per face, size and weight. Rendering outlines
// with FreeType for every character of every frame used most of the frame
// budget, so text now blends cached coverage. The cache is bounded and
// simply starts over when full.
enum { GLYPH_SLOTS = 8192, GLYPH_BYTES = 8 << 20, MAX_OPS = 8192 };
struct glyph {
    uint64_t key; // 0 marks an empty slot
    int16_t left, top, advance;
    uint16_t width, rows;
    uint8_t face; // 0 Google Sans, 1 Thai, 2 CJK fallback
    bool missing;
    uint32_t offset;
};
struct glyph_cache {
    unsigned used;
    size_t bytes;
    struct glyph slots[GLYPH_SLOTS];
    unsigned char pixels[GLYPH_BYTES];
};
// Resampled images kept between frames. Tiles sit on whole device pixels,
// so an image drawn at one size samples the same pixels on every frame: the
// band that first draws a row samples it into the entry, later frames copy.
enum { SCALED = 32, SCALED_EDGE = 640 };
enum { ROW_EMPTY, ROW_WRITING, ROW_OPAQUE, ROW_TRANSLUCENT };
struct scaled {
    const uint32_t *img;
    int size, w, h;
    uint64_t used; // the ops batch that last drew it; that batch keeps it
    uint32_t *pixels;
    _Atomic unsigned char rows[SCALED_EDGE];
};
struct graphics {
    int clip_top, clip_bottom;
    FT_Library ft;
    FT_Face face, fallback[2];
    bool tried[2];
    struct glyph_cache *glyphs;
    struct op *ops;
    int nops, ops_lo, ops_hi;
    uint32_t icons[ICON_COUNT * 72 * 72];
    uint32_t last_accent, last_background;
    int intensity;
    char last_cover[768];
    float colors[COVER_SIDE * COVER_SIDE][3];
    uint32_t logo[256 * 256];
    struct scaled scaled[SCALED];
    struct area scaled_area;
    uint64_t batch; // ops_flush calls so far
    bool scaled_failed;
    int font;
    unsigned last_w, last_h;
    struct {
        int left, height, offset, index, total, nhits;
        bool recording;
        uint32_t accent;
        char market[3];
        struct song track;
        struct hit hits[8];
    } spot;
};
static struct op *ops_new(void);
bool ui_open(struct app *a) {
    struct graphics *g = a->ui = take(&a->storage, sizeof(*g));
    if (!g || !(g->glyphs = calloc(1, sizeof *g->glyphs)) ||
        !(g->ops = ops_new()) || FT_Init_FreeType(&g->ft) ||
        FT_New_Memory_Face(g->ft, pear_font, (long)((uintptr_t)pear_font_end - (uintptr_t)pear_font), 0,
                           &g->face))
        return false;
    png_image image = {.version = PNG_IMAGE_VERSION};
    if (!png_image_begin_read_from_memory(&image, pear_logo,
                                          (uintptr_t)pear_logo_end - (uintptr_t)pear_logo))
        return false;
    image.format = PNG_FORMAT_RGBA;
    bool ok = image.width == 256 && image.height == 256 &&
              png_image_finish_read(&image, NULL, g->logo, 0, NULL);
    png_image_free(&image);
    image = (png_image){.version = PNG_IMAGE_VERSION};
    if (!ok ||
        !png_image_begin_read_from_memory(&image, pear_icons, (size_t)(pear_icons_end - pear_icons)))
        return false;
    image.format = PNG_FORMAT_RGBA;
    ok = image.width == ICON_COUNT * 72 && image.height == 72 &&
         png_image_finish_read(&image, NULL, g->icons, 0, NULL);
    png_image_free(&image);
    return ok;
}
void ui_close(struct app *a) {
    if (!a->ui) return;
    for (int i = 0; i < 2; i++)
        if (a->ui->fallback[i]) FT_Done_Face(a->ui->fallback[i]);
    if (a->ui->face) FT_Done_Face(a->ui->face);
    if (a->ui->ft) FT_Done_FreeType(a->ui->ft);
    free(a->ui->glyphs);
    a->ui->glyphs = NULL;
    free(a->ui->ops);
    a->ui->ops = NULL;
    area_free(&a->ui->scaled_area);
    for (int i = 0; i < SCALED; i++)
        a->ui->scaled[i].img = NULL;
}
// A cover slot decoded new pixels: its resampled copies are stale.
void ui_forget_image(struct app *a, const uint32_t *pixels) {
    if (!a->ui) return;
    for (int i = 0; i < SCALED; i++)
        if (a->ui->scaled[i].img == pixels) a->ui->scaled[i].img = NULL;
}
static int clamp(int v, int a, int b) { return v < a ? a : v > b ? b : v; }
#define RGBA(r, g, b, a)                                                                                 \
    ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))
#define COLOR(field) (a->controls->theme.value[field])
#define PAINT(field, opacity) ((COLOR(field) & 0xffffffu) | ((uint32_t)(opacity) << 24))
#define WHITE COLOR(TEXT_INK)
#define LIME a->accent
#define GRAY COLOR(MUTED_INK)
#define DARK (a->controls->theme.light ? 0xffffffffu : RGBA(17, 23, 13, 255))
#define FAINT PAINT(TEXT_INK, 16)
#define EDGE PAINT(TEXT_INK, 28)
static float lerp(float a, float b, float t) { return a + (b - a) * t; }
// Pre-filter the artwork into a bounded color field before any magnification.
static void colors(struct graphics *g, const struct art *cover) {
    enum { S = COVER_SIDE, F = COVER / S };
    _Static_assert(COVER % S == 0, "integral cover downsampling");
    for (int y = 0; y < S; y++)
        for (int x = 0; x < S; x++) {
            unsigned sum[3] = {0};
            for (int j = 0; j < F; j++)
                for (int i = 0; i < F; i++) {
                    uint32_t pixel = cover->pixels[(y * F + j) * COVER + x * F + i];
                    for (int k = 0; k < 3; k++)
                        sum[k] += (pixel >> (k * 8)) & 255;
                }
            for (int k = 0; k < 3; k++)
                g->colors[y * S + x][k] = sum[k] / (float)(F * F);
        }
    float tmp[S * S][3];
    for (int pass = 0; pass < 4; pass++) {
        float (*from)[3] = (pass & 1) ? tmp : g->colors;
        float (*to)[3] = (pass & 1) ? g->colors : tmp;
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++)
                for (int k = 0; k < 3; k++) {
                    float sum = 0;
                    for (int d = -4; d <= 4; d++) {
                        int i =
                            (pass & 1) ? clamp(y + d, 0, S - 1) * S + x : y * S + clamp(x + d, 0, S - 1);
                        sum += from[i][k];
                    }
                    to[y * S + x][k] = sum / 9;
                }
    }
}
// Input and layout share a coordinate system. Clamp enlargement so users can
// always reach the scale selector, even on a small desktop.
static int zoom(const struct app *a) {
    if (!a->controls || !a->scale || !a->controls->view.zoom) return 100;
    int z = a->controls->view.zoom;
    if (z <= 100) return z;
    int mx = clamp((int)(a->width / a->scale) * 100 / 800, 100, 125);
    int my = clamp((int)(a->height / a->scale) * 100 / 560, 100, 125);
    return clamp(z, 85, mx < my ? mx : my);
}
int ui_coord(const struct app *a, int v) { return v * 100 / zoom(a); }
static int pixels(const struct app *a, int n) {
    return (n * (int)a->scale * zoom(a) + (n < 0 ? -50 : 50)) / 100;
}
static void aurora(struct app *a) {
    struct graphics *g = a->ui;
    // The light takes its colour from the playing song, or from the chart's
    // No. 1 until something plays.
    const struct art *cover_art = NULL;
    const struct song *source = a->have_song && *a->current.art ? &a->current
                                : a->tabs[DISCOVER].n          ? &a->tabs[DISCOVER].songs[0]
                                                               : NULL;
    if (!a->controls->view.reduce_motion && source) cover_art = cover(a, source);
    const char *url = cover_art ? cover_art->url : "";
    int strength = a->glass ? a->intensity : 0;
    if (g->last_w == a->width && g->last_h == a->height && g->last_accent == LIME &&
        g->last_background == COLOR(WINDOW_FILL) && g->intensity == strength &&
        !strcmp(g->last_cover, url))
        return;
    g->last_w = a->width;
    g->last_h = a->height;
    g->last_accent = LIME;
    g->last_background = COLOR(WINDOW_FILL);
    g->intensity = strength;
    COPY(g->last_cover, url);
    if (cover_art) colors(g, cover_art);
    a->backdrop_changed = true;
    uint32_t base_color = COLOR(WINDOW_FILL);
    const float base[] = {base_color & 255, (base_color >> 8) & 255, (base_color >> 16) & 255};
    // With nothing playing, the light is a neutral graphite, never the accent.
    const float plain = a->controls->theme.light ? 255 : 150;
    enum { S = COVER_SIDE };
    for (unsigned y = 0; y < a->height; y++) {
        float v = (float)y / a->height;
        float fy = port_clamp((y + .5f) * S / a->height - .5f, 0, S - 1);
        int iy = clamp((int)fy, 0, S - 2);
        fy -= iy;
        for (unsigned x = 0; x < a->width; x++) {
            float lum = backdrop((float)x / a->width, v, strength * .01f);
            uint32_t pixel = 0xff000000u;
            if (cover_art) {
                float fx = port_clamp((x + .5f) * S / a->width - .5f, 0, S - 1);
                int ix = clamp((int)fx, 0, S - 2);
                fx -= ix;
                const float (*rgb)[3] = &g->colors[iy * S + ix];
                for (int k = 0; k < 3; k++) {
                    float top = lerp(rgb[0][k], rgb[1][k], fx), bottom = lerp(rgb[S][k], rgb[S + 1][k], fx);
                    pixel |= (unsigned)(lerp(base[k], lerp(top, bottom, fy), lum * 1.6f) + .5f) << (8 * k);
                }
            } else
                for (int k = 0; k < 3; k++)
                    pixel |= (unsigned)(lerp(base[k], plain, lum * .45f) + .5f) << (8 * k);
            a->background[(size_t)y * a->width + x] = pixel;
        }
    }
}
bool ui_resize(struct app *a, unsigned w, unsigned h, unsigned scale) {
    if (!scale || scale > 4 || !w || !h || w > 8192 || h > 8192 || (size_t)w * h > 16777216) return false;
    size_t n = (size_t)w * h * 4;
    if (w == a->width && h == a->height && scale == a->scale) return true;
    struct area area = area_new(2 * n + 128, false);
    if (!area.base) return false;
    area_free(&a->frame);
    a->frame = area;
    a->background = take(&a->frame, n);
    a->overlay = take(&a->frame, n);
    a->width = w;
    a->height = h;
    a->scale = scale;
    a->ui->last_w = 0;
    a->ui->spot.height = 0;
    return true;
}
// Rasterize only text and icon coverage into the staging atlas. All full-window
// filtering, lens shading and final blending run on the GPU.
#include "blend.h"
#include "raster.h"
// The app icon and cover thumbnails average four source taps per pixel:
// columns (4i+1)/4 and (4i+3)/4 of the way across, rows likewise.
static inline uint32_t mean(uint32_t x, uint32_t y) { return (x & y) + (((x ^ y) & 0xfefefefeu) >> 1); }
// Drawing records row jobs and replays them band by band. A band of overlay
// rows stays in cache while every job that touches it runs, in recorded
// order, so each pixel sees exactly the operations immediate drawing gave
// it. Bands run across raster helpers. Anything that reads the overlay or
// frees what jobs point at flushes first.
enum { BAND_ROWS = 32, OP_CTX = 96 };
struct op {
    raster_fn *fn;
    int base, rows; // job row 0 is overlay row base
    _Alignas(16) unsigned char ctx[OP_CTX];
};
static struct op *ops_new(void) { return calloc(MAX_OPS, sizeof(struct op)); }
struct replay {
    const struct op *ops;
    int count, lo, hi;
};
static void replay_bands(void *ctx, int first, int end) {
    const struct replay *r = ctx;
    for (int b = first; b < end; b++) {
        int lo = r->lo + b * BAND_ROWS, hi = lo + BAND_ROWS < r->hi ? lo + BAND_ROWS : r->hi;
        for (int i = 0; i < r->count; i++) {
            const struct op *o = r->ops + i;
            int from = lo - o->base, to = hi - o->base;
            if (from < 0) from = 0;
            if (to > o->rows) to = o->rows;
            if (from < to) o->fn((void *)o->ctx, from, to);
        }
    }
}
static void ops_flush(struct app *a) {
    struct graphics *g = a->ui;
    if (!g->nops) return;
    struct replay r = {g->ops, g->nops, g->ops_lo, g->ops_hi};
    int bands = (r.hi - r.lo + BAND_ROWS - 1) / BAND_ROWS;
    raster_rows(replay_bands, &r, bands, (size_t)BAND_ROWS * a->width * sizeof *a->overlay);
    g->nops = 0;
    g->batch++;
}
static void record(struct app *a, raster_fn *fn, const void *ctx, size_t size, int base, int rows) {
    struct graphics *g = a->ui;
    if (rows <= 0 || size > OP_CTX) return;
    if (g->nops == MAX_OPS) ops_flush(a);
    int lo = base < 0 ? 0 : base, hi = base + rows > (int)a->height ? (int)a->height : base + rows;
    if (lo >= hi) return;
    if (!g->nops || lo < g->ops_lo) g->ops_lo = lo;
    if (!g->nops || hi > g->ops_hi) g->ops_hi = hi;
    struct op *o = &g->ops[g->nops++];
    o->fn = fn;
    o->base = base;
    o->rows = rows;
    memcpy(o->ctx, ctx, size);
}
// Set a rectangle of rows to one value: clearing, and the flat deck strip.
struct set_job {
    uint32_t *overlay;
    size_t pitch;
    int x0, x1, first;
    uint32_t value;
};
static void set_rows(void *ctx, int from, int to) {
    const struct set_job *s = ctx;
    for (int j = s->first + from; j < s->first + to; j++) {
        uint32_t *row = s->overlay + (size_t)j * s->pitch;
        if (!s->value)
            memset(row + s->x0, 0, (size_t)(s->x1 - s->x0) * sizeof *row);
        else
            for (int i = s->x0; i < s->x1; i++)
                row[i] = s->value;
    }
}
static void fill_rect(struct app *a, int x0, int y0, int x1, int y1, uint32_t value) {
    if (x0 >= x1 || y0 >= y1) return;
    struct set_job s = {a->overlay, a->width, x0, x1, y0, value};
    record(a, set_rows, &s, sizeof s, y0, y1 - y0);
}
// Blend an 8-bit coverage mask, a cached glyph or icon, in one colour.
struct mask_job {
    uint32_t *overlay;
    const unsigned char *bits;
    size_t pitch;
    int x, y, width, i0, i1, first;
    uint32_t color;
};
static void mask_rows(void *ctx, int from, int to) {
    const struct mask_job *m = ctx;
    for (int j = m->first + from; j < m->first + to; j++) {
        uint32_t *row = m->overlay + (size_t)(m->y + j) * m->pitch + m->x;
        const unsigned char *src = m->bits + (size_t)j * m->width;
        for (int i = m->i0; i < m->i1; i++)
            if (src[i]) over(&row[i], m->color, src[i]);
    }
}
struct tile_job {
    uint32_t *origin; // the tile's top-left pixel
    const uint32_t *img;
    struct scaled *cache; // img resampled at w x h, or NULL
    size_t pitch;
    int w, h, radius, low, high, line, size, first;
    uint32_t color, border;
    bool replace;
};
// Rows are independent, so large tiles split across raster helpers.
static inline void tile_edge(uint32_t *p, uint32_t c, int fade, bool replace) {
    if (replace && fade == 255) *p = 0;
    over(p, c, fade);
}
static bool sample_row(uint32_t *out, const uint32_t *top, const uint32_t *bottom, const int *left,
                       const int *right, int n) {
    uint32_t all = 0xffffffffu;
    for (int i = 0; i < n; i++) {
        uint32_t c = mean(mean(top[left[i]], top[right[i]]), mean(bottom[left[i]], bottom[right[i]]));
        out[i] = c;
        all &= c;
    }
    return all >> 24 == 255;
}
static void tile_rows(void *ctx, int from, int to) {
    const struct tile_job *t = ctx;
    const int w = t->w, h = t->h, radius = t->radius, low = t->low, high = t->high;
    // Images sample four source taps per pixel. A cached row was sampled by
    // an earlier frame; an opaque one (every JPEG cover) is copied, ends
    // aside. Without a cache entry, each distinct pair of source rows is
    // sampled once per band. Cached rows span the whole tile, uncached ones
    // only the visible columns. ui_resize caps the width at 8192, so these
    // stay within 96 KiB.
    struct scaled *cache = t->cache;
    const int origin = cache ? 0 : low, n = t->img ? (cache ? w : high - low) : 1;
    int left[n], right[n];
    uint32_t sampled[n];
    const uint32_t *sampled_top = NULL, *sampled_bottom = NULL;
    bool tables = false, sampled_opaque = false;
    for (int j = t->first + from; j < t->first + to; j++) {
        int dy = j < radius ? radius - j - 1 : j >= h - radius ? j - h + radius : 0;
        float inset = dy ? radius - sqrtf(radius * radius - (dy + .5f) * (dy + .5f)) : 0;
        int cut = (int)inset, fade = (int)(255 * (1 - (inset - cut)));
        int x0 = cut > low ? cut : low, x1 = w - cut < high ? w - cut : high;
        uint32_t *row = t->origin + (size_t)j * t->pitch;
        const uint32_t *fill = NULL;
        bool opaque = false;
        if (t->img) {
            unsigned char state = ROW_EMPTY;
            if (cache) state = atomic_load_explicit(&cache->rows[j], memory_order_acquire);
            const uint32_t *top = NULL, *bottom = NULL;
            if (state < ROW_OPAQUE) {
                top = t->img + (size_t)((4 * j + 1) * t->size / (4 * h)) * t->size;
                bottom = t->img + (size_t)((4 * j + 3) * t->size / (4 * h)) * t->size;
                if (!tables)
                    for (int i = 0; i < n; i++) {
                        left[i] = (4 * (i + origin) + 1) * t->size / (4 * w);
                        right[i] = (4 * (i + origin) + 3) * t->size / (4 * w);
                    }
                tables = true;
            }
            unsigned char empty = ROW_EMPTY;
            // Only the band that claims a row writes it. Another drawing of
            // the same image this frame samples for itself meanwhile.
            if (cache && state == ROW_EMPTY &&
                atomic_compare_exchange_strong_explicit(&cache->rows[j], &empty, ROW_WRITING,
                                                        memory_order_acquire, memory_order_relaxed)) {
                state = sample_row(cache->pixels + (size_t)j * w, top, bottom, left, right, n) ? ROW_OPAQUE
                                                                                                : ROW_TRANSLUCENT;
                atomic_store_explicit(&cache->rows[j], state, memory_order_release);
            }
            if (state >= ROW_OPAQUE) {
                fill = cache->pixels + (size_t)j * w;
                opaque = state == ROW_OPAQUE;
            } else {
                if (top != sampled_top || bottom != sampled_bottom) {
                    sampled_opaque = sample_row(sampled, top, bottom, left, right, n);
                    sampled_top = top;
                    sampled_bottom = bottom;
                }
                fill = sampled - origin;
                opaque = sampled_opaque;
            }
        }
        if ((!t->img || opaque) && !t->border) {
            // Interior pixels have full coverage: fill the run in one pass and
            // keep the exact per-pixel blend for the two antialiased ends.
            int s0 = x0, s1 = x1;
            for (int i = s0; i < s1 && (i == cut || i == w - cut - 1); i = ++s0)
                tile_edge(&row[i], fill ? fill[i] : t->color, fade, t->replace);
            while (s1 > s0 && (s1 - 1 == cut || s1 - 1 == w - cut - 1)) {
                s1--;
                tile_edge(&row[s1], fill ? fill[s1] : t->color, fade, t->replace);
            }
            if (s1 <= s0) continue;
            if (fill)
                memcpy(row + s0, fill + s0, (size_t)(s1 - s0) * sizeof *row);
            else
                over_span(row + s0, (size_t)(s1 - s0), t->color, t->replace);
            continue;
        }
        for (int i = x0; i < x1; i++) {
            uint32_t c = fill ? fill[i] : t->color;
            if (t->border &&
                (i < cut + t->line || i >= w - cut - t->line || j < t->line || j >= h - t->line))
                c = t->border;
            int coverage = (i == cut || i == w - cut - 1) ? fade : 255;
            if (t->replace && coverage == 255) row[i] = 0;
            over(&row[i], c, coverage);
        }
    }
}
// The entry for img drawn at w x h, claiming the least recently drawn one
// on a miss. Entries the pending ops batch draws are never taken.
static struct scaled *scaled_find(struct app *a, const uint32_t *img, int size, int w, int h) {
    struct graphics *g = a->ui;
    if (w > SCALED_EDGE || h > SCALED_EDGE || g->scaled_failed) return NULL;
    struct scaled *spare = NULL;
    for (int i = 0; i < SCALED; i++) {
        struct scaled *e = &g->scaled[i];
        if (e->img == img && e->size == size && e->w == w && e->h == h) {
            e->used = g->batch;
            return e;
        }
        if (e->img && e->used == g->batch) continue;
        if (!spare || (spare->img && (!e->img || e->used < spare->used))) spare = e;
    }
    if (!spare) return NULL;
    if (!g->scaled_area.base) {
        // Lazily faulted: an entry touches only its own rows.
        g->scaled_area = area_new((size_t)SCALED * SCALED_EDGE * SCALED_EDGE * sizeof(uint32_t), false);
        if (!g->scaled_area.base) {
            g->scaled_failed = true;
            return NULL;
        }
    }
    spare->img = img;
    spare->size = size;
    spare->w = w;
    spare->h = h;
    spare->used = g->batch;
    spare->pixels = (uint32_t *)g->scaled_area.base + (size_t)(spare - g->scaled) * SCALED_EDGE * SCALED_EDGE;
    for (int r = 0; r < h; r++)
        atomic_store_explicit(&spare->rows[r], ROW_EMPTY, memory_order_relaxed);
    return spare;
}
static void tile_layer(struct app *a, int x, int y, int w, int h, int radius, uint32_t color,
                       const uint32_t *img, int size, uint32_t border, bool replace) {
    int W = a->width, H = a->height, top = 0;
    w = pixels(a, x + w) - pixels(a, x);
    h = pixels(a, y + h) - pixels(a, y);
    x = pixels(a, x);
    y = pixels(a, y);
    if (a->ui->clip_bottom) {
        top = pixels(a, a->ui->clip_top);
        H = clamp(pixels(a, a->ui->clip_bottom), 0, H);
    }
    radius = clamp(pixels(a, radius), 0, (w < h ? w : h) / 2);
    if (w <= 0 || h <= 0) return;
    int low = clamp(-x, 0, w), high = clamp(W - x, 0, w);
    if (low >= high) return;
    if (!img && !border && !replace && !(color >> 24)) return; // fully transparent
    int first = clamp(top - y, 0, h), end = clamp(H - y, 0, h);
    struct tile_job t = {.origin = a->overlay + (ptrdiff_t)y * W + x, .img = img, .pitch = (size_t)W,
                         .w = w, .h = h, .radius = radius, .low = low, .high = high,
                         .line = border ? pixels(a, 1) : 0, .size = size, .first = first,
                         .color = color, .border = border, .replace = replace};
    if (img && end > first) t.cache = scaled_find(a, img, size, w, h);
    record(a, tile_rows, &t, sizeof t, y + first, end - first);
}
#define tile(...) tile_layer(__VA_ARGS__, false)
#define box(a, x, y, w, h, r, c) tile(a, x, y, w, h, r, c, NULL, 0, 0)
// Fine rim light for foreground controls. Only the perimeter is visited. The
// two arcs use concentric radii so the light stays thin around the corners.
struct glint_job {
    uint32_t *origin;
    size_t pitch;
    int w, h, start;
    float radius, line, inner, peak;
};
static void glint_rows(void *ctx, int from, int to) {
    const struct glint_job *g = ctx;
    const int w = g->w, h = g->h;
    const float radius = g->radius, line = g->line, inner = g->inner, peak = g->peak;
    for (int j = g->start + from; j < g->start + to; j++) {
        float dy = (j < h / 2 ? j : h - j - 1) + .5f;
        float arc = fmaxf(0, radius - dy);
        float outer = radius - sqrtf(radius * radius - arc * arc);
        float mid = w * .5f;
        float inset = dy < line ? mid : radius - sqrtf(fmaxf(0, inner * inner - arc * arc));
        float t = (j + .5f) / h;
        float l = peak * (.24f + .76f * (1 - t) * (1 - t));
        float right = peak * (.17f + .53f * t * t);
        uint32_t *row = g->origin + (size_t)j * g->pitch;
        for (int i = (int)outer; i < inset; i++) {
            float weight = fminf(i + 1.f, inset) - fmaxf(i, outer);
            float blend = (i + .5f) / w;
            over(row + i, 0xffffffffu, (int)(weight * lerp(l, right, blend)));
            over(row + w - i - 1, 0xffffffffu, (int)(weight * lerp(right, l, blend)));
        }
    }
}
static void glint(struct app *a, int x, int y, int w, int h, int r, int brightness) {
    if (!a->glass || !a->intensity || w <= 0 || h <= 0) return;
    int left = pixels(a, x), top = pixels(a, y);
    w = pixels(a, x + w) - left;
    h = pixels(a, y + h) - top;
    int start = a->ui->clip_bottom ? pixels(a, a->ui->clip_top) : 0;
    int end = a->ui->clip_bottom ? pixels(a, a->ui->clip_bottom) : (int)a->height;
    start = clamp(start - top, 0, h);
    end = clamp(end - top, 0, h);
    if (start >= end || left < 0 || left + w > (int)a->width) return;
    float radius = clamp(pixels(a, r), 0, (w < h ? w : h) / 2);
    float line = fmaxf(.7f, .0065f * a->scale * zoom(a));
    struct glint_job g = {a->overlay + (ptrdiff_t)top * a->width + left, a->width, w, h, start,
                          radius, line, fmaxf(radius - line, 0), brightness * a->intensity * .01f};
    record(a, glint_rows, &g, sizeof g, top + start, end - start);
}
static void knob(struct app *a, int x, int y, int size, uint32_t color) {
    int r = size / 2;
    if (a->glass) box(a, x - r, y - r + 1, size, size, r, RGBA(0, 0, 0, 64));
    box(a, x - r, y - r, size, size, r, color);
    glint(a, x - r, y - r, size, size, r, 215);
}
static unsigned codepoint(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    unsigned ch = *s++;
    *p = (const char *)s;
    if (ch < 128) return ch;
    int n = ch < 194 ? 0 : ch <= 223 ? 1 : ch <= 239 ? 2 : ch <= 244 ? 3 : 0;
    if (!n) return 0xfffd;
    ch &= (1u << (6 - n)) - 1;
    for (int i = 0; i < n; i++) {
        if ((*s & 192) != 128) return 0xfffd;
        ch = (ch << 6) | (*s++ & 63);
    }
    *p = (const char *)s;
    return ch;
}
static uint64_t glyph_key(unsigned c, int size, bool bold, unsigned face, bool hinted) {
    return 1ull << 63 | (uint64_t)face << 40 | (uint64_t)hinted << 39 | (uint64_t)bold << 38 |
           (uint64_t)(size & 0xffff) << 22 | (c & 0x3fffff);
}
static struct glyph *glyph_slot(struct glyph_cache *c, uint64_t key) {
    unsigned i = (unsigned)((key * 0x9e3779b97f4a7c15ull) >> 51) & (GLYPH_SLOTS - 1);
    while (c->slots[i].key && c->slots[i].key != key)
        i = (i + 1) & (GLYPH_SLOTS - 1);
    return &c->slots[i];
}
static void glyph_reset(struct glyph_cache *c) {
    memset(c->slots, 0, sizeof c->slots);
    c->used = 0;
    c->bytes = 0;
}
// Find or rasterize one glyph. face < 0 picks Google Sans or a fallback by
// coverage, unhinted; the ellipsis asks for a given face with hinting, as
// before. NULL means FreeType failed and the caller should stop drawing.
static const struct glyph *glyph(struct app *a, unsigned c, int size, bool bold, int face) {
    struct graphics *g = a->ui;
    struct glyph_cache *cache = g->glyphs;
    bool hinted = face >= 0;
    uint64_t key = glyph_key(c, size, bold, face < 0 ? 3 : (unsigned)face, hinted);
    struct glyph *e = glyph_slot(cache, key);
    if (e->key) return e;
    FT_Face f = g->face;
    int id = 0;
    if (face >= 0) {
        id = face;
        if (id) f = g->fallback[id - 1];
    } else if (c >= 128 && !FT_Get_Char_Index(f, c)) {
        int index = c >= 0x0e00 && c <= 0x0e7f ? 0 : 1;
        if (!g->tried[index]) {
            static const char *paths[] = {"/usr/share/fonts/noto/NotoSansThai-Regular.ttf",
                                          "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"};
            g->tried[index] = true;
            FT_New_Face(g->ft, paths[index], 0, &g->fallback[index]);
        }
        if (g->fallback[index]) {
            f = g->fallback[index];
            id = index + 1;
        }
    }
    if (!f) return NULL;
    if (f != g->face)
        FT_Set_Pixel_Sizes(f, 0, size);
    else if (g->font != size) {
        if (FT_Set_Pixel_Sizes(f, 0, size)) return NULL;
        g->font = size;
    }
    if (cache->used >= GLYPH_SLOTS * 3 / 4) {
        ops_flush(a);
        glyph_reset(cache);
        e = glyph_slot(cache, key);
    }
    struct glyph made = {.key = key, .face = (uint8_t)id};
    if (FT_Load_Char(f, c, hinted ? FT_LOAD_DEFAULT : FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING)) {
        made.missing = true;
    } else {
        FT_GlyphSlot slot = f->glyph;
        if (bold) FT_GlyphSlot_Embolden(slot);
        made.advance = (int16_t)((slot->advance.x + 32) / 64);
        if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL)) return NULL;
        FT_Bitmap *b = &slot->bitmap;
        size_t need = (size_t)b->width * b->rows;
        if (b->width > UINT16_MAX || b->rows > UINT16_MAX || need > GLYPH_BYTES) return NULL;
        if (cache->bytes + need > GLYPH_BYTES) {
            ops_flush(a);
            glyph_reset(cache);
            e = glyph_slot(cache, key);
        }
        made.left = (int16_t)slot->bitmap_left;
        made.top = (int16_t)slot->bitmap_top;
        made.width = (uint16_t)b->width;
        made.rows = (uint16_t)b->rows;
        made.offset = (uint32_t)cache->bytes;
        for (unsigned j = 0; j < b->rows; j++)
            for (unsigned i = 0; i < b->width; i++)
                cache->pixels[cache->bytes + (size_t)j * b->width + i] = b->buffer[j * b->pitch + i];
        cache->bytes += need;
    }
    *e = made;
    cache->used++;
    return e;
}
static int text(struct app *a, int x, int baseline, int width, int px, uint32_t color, const char *string,
                bool bold) {
    struct graphics *g = a->ui;
    if (g->clip_bottom && (baseline + px < g->clip_top || baseline - px > g->clip_bottom)) return 0;
    int font_size = pixels(a, px), pixelbase = pixels(a, baseline);
    int top = pixels(a, g->clip_top),
        bottom = g->clip_bottom ? pixels(a, g->clip_bottom) : (int)a->height;
    if (bottom > (int)a->height) bottom = (int)a->height;
    int left = pixels(a, x), end = pixels(a, x + width);
    int pen = left;
    while (*string && pen < end) {
        unsigned c = codepoint(&string);
        if (c < 32) continue;
        const struct glyph *gl = glyph(a, c, font_size, bold, -1);
        if (!gl) break;
        if (gl->missing) continue;
        int advance = gl->advance;
        bool ellipsis = pen + advance + (int)(*string ? font_size * .7f : 0) > end;
        if (ellipsis) {
            gl = glyph(a, 0x2026, font_size, false, gl->face);
            if (!gl || gl->missing) break;
        }
        int x0 = pen + gl->left, y0 = pixelbase - gl->top;
        int i0 = x0 < 0 ? -x0 : 0, i1 = gl->width;
        int right = end < (int)a->width ? end : (int)a->width;
        if (x0 + i1 > right) i1 = right - x0;
        int j0 = top - y0 > 0 ? top - y0 : 0, j1 = bottom - y0 < gl->rows ? bottom - y0 : gl->rows;
        if (i0 < i1 && j0 < j1) {
            struct mask_job m = {a->overlay, g->glyphs->pixels + gl->offset, a->width, x0, y0,
                                 gl->width, i0, i1, j0, color};
            record(a, mask_rows, &m, sizeof m, y0 + j0, j1 - j0);
        }
        if (ellipsis) break;
        pen += advance;
    }
    return ui_coord(a, (pen - left) / (int)a->scale);
}
static void reg(struct app *a, int x, int y, int w, int h, enum action act, int arg) {
    // Retain original banner coordinates even for a button clipped entirely
    // out of view. Replaying the hits below will clip to the new viewport.
    struct graphics *g = a->ui;
    if (g->spot.recording) {
        int i = g->spot.nhits++;
        if (i < (int)LEN(g->spot.hits))
            g->spot.hits[i] = (struct hit){x, y + g->spot.offset, w, h, act, arg};
    }
    if (g->clip_bottom) {
        int end = clamp(y + h, a->ui->clip_top, a->ui->clip_bottom);
        y = clamp(y, a->ui->clip_top, a->ui->clip_bottom);
        h = end - y;
        if (h <= 0) return;
    }
    if (a->nhits < (int)LEN(a->hits)) a->hits[a->nhits++] = (struct hit){x, y, w, h, act, arg};
}
static uint32_t panel_fill(const struct app *a, enum paint color) {
    int opacity = color == SIDE_FILL ? a->controls->view.sidebar : 100;
    if (!a->glass) return PAINT(color, 255 * opacity / 100);
    static const int alpha[] = {0, 18, 17, 6, 34, 22, 10};
    uint32_t surface = COLOR(color);
    bool standard = surface == (color == PLAYER_FILL ? 0xff161112u
                                 : color == SIDE_FILL ? 0xff31282au
                                                      : 0xff1e1819u);
    uint32_t base = !standard ? surface : color == PANEL_FILL ? RGBA(186, 197, 218, 255)
                                                            : RGBA(245, 252, 255, 255);
    int strength = a->intensity, tint = a->tint * strength / 100;
    int mix = alpha[a->glass] + (standard ? 0 : 100);
    if (a->controls->theme.light) mix = 185;
    mix += tint / 3;
    int cover = (100 - strength) * (100 - strength);
    int density = mix + (255 - mix) * cover / 10000;
    uint32_t result = (uint32_t)(density * opacity / 100) << 24;
    for (int k = 0; k < 24; k += 8) {
        int channel = (((base >> k) & 255) * (100 - tint) + ((LIME >> k) & 255) * tint) / 100;
        channel = (channel * (10000 - cover) + ((surface >> k) & 255) * cover) / 10000;
        result |= (uint32_t)channel << k;
    }
    return result;
}
// Each optical surface refracts only the filtered artwork. Text, controls and
// covers stay in the full-resolution foreground. Nested controls get rim light
// rather than another optical pass over their parent.
static void lens(struct app *a, int x, int y, int w, int h, int radius, float opacity, bool modal) {
    if (!a->glass || w <= 0 || h <= 0) return;
    if (a->ui->clip_bottom) {
        // Keep the light on a scrolling card within its viewport. Ease out
        // before clipping instead of drawing a false edge across its middle.
        int before = y - a->ui->clip_top, after = a->ui->clip_bottom - y - h;
        int margin = before < after ? before : after;
        if (margin <= 0) return;
        opacity *= clamp(margin, 0, 14) / 14.f;
    }
    int left = pixels(a, x), top = pixels(a, y);
    int right = pixels(a, x + w), bottom = pixels(a, y + h);
    for (unsigned i = 0; i < a->count;) {
        const struct lens *l = &a->lenses[i];
        if (l->cx + l->hw <= left || l->cx - l->hw >= right || l->cy + l->hh <= top ||
            l->cy - l->hh >= bottom) {
            i++;
            continue;
        }
        if (!modal) return;
        a->lenses[i] = a->lenses[--a->count];
    }
    // The playback deck is composed after the scrollable preferences cards.
    unsigned limit = a->ui->clip_bottom ? 11 : 12;
    if (a->count >= LEN(a->lenses) || a->count >= limit) return;
    // Depth, refraction strength and opacity of the native lens shader.
    static const float material_style[][3] = {{0},
                                              {14, .58f, .66f},
                                              {18, .88f, .96f},
                                              {11, .68f, .54f},
                                              {22, .40f, .99f},
                                              {20, 1.15f, .90f},
                                              {28, 1.6f, .88f}};
    const float *style = material_style[a->glass];
    float s = a->scale * zoom(a) * .01f;
    float geometry[] = {left, top, right - left, bottom - top};
    float corner = fminf(pixels(a, radius), fminf(geometry[2], geometry[3]) * .5f);
    float material[] = {corner, style[0] * s, style[1], style[2] * opacity};
    pear_pack_lens(&a->lenses[a->count++], geometry, material);
}
static void glass(struct app *a, int x, int y, int w, int h, int radius, enum paint color) {
    radius = a->glass ? clamp(radius * a->roundness / 50, 0, (w < h ? w : h) / 2) : 0;
    float opacity = color == SIDE_FILL ? a->controls->view.sidebar * .01f : 1.f;
    lens(a, x, y, w, h, radius, opacity, false);
    box(a, x, y, w, h, radius, panel_fill(a, color));
    glint(a, x, y, w, h, radius, (int)(opacity * (color == PANEL_FILL ? 65 : 32)));
}
static void art(struct app *a, const struct song *song, int x, int y, int size, int index) {
    struct art *im = cover(a, song);
    if (im)
        tile(a, x, y, size, size, clamp(size / 6, 5, 14), 0, im->pixels, COVER, 0);
    else if (index < 0)
        tile(a, x, y, size, size, 0, 0, a->ui->logo, 256, 0);
    else {
        static const uint32_t palette[] = {RGBA(69, 78, 52, 255), RGBA(64, 61, 95, 255),
                                           RGBA(44, 77, 81, 255), RGBA(88, 56, 71, 255)};
        box(a, x, y, size, size, clamp(size / 6, 5, 14), palette[index % 4]);
        for (int i = 0; i < 4; i++) {
            int h = size * (4 + (i * 3 + index) % 7) / 18;
            box(a, x + size / 4 + i * size / 7, y + (size - h) / 2, size / 14, h, 2, WHITE);
        }
    }
}
static void stamp(char out[16], double seconds) {
    int n = isfinite(seconds) ? clamp((int)fmin(86400, fmax(0, seconds)), 0, 86400) : 0;
    snprintf(out, 16, "%d:%02d", n / 60, n % 60);
}
static int seek_width(int w) { return clamp(w - 850, 200, 360); }
static void timeline(struct app *a, int x, int y) {
    int bw = seek_width(ui_coord(a, a->width / a->scale)), left = x - bw / 2, mid = y + 25;
    double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
    char l[16], r[16];
    stamp(l, shown);
    stamp(r, a->duration);
    text(a, left - 46, y + 30, 46, 12, GRAY, l, false);
    text(a, x + bw / 2 + 12, y + 30, 46, 12, GRAY, r, false);
    // Like a scrubber, the bar thickens and shows its knob under the pointer.
    // Everything stays inside the strip that compose_progress repaints.
    struct motion *m = a->motion;
    float lift = a->seekbar.dragging ? 1 : 0;
    if (m && !m->reduced && a->duration > 0) {
        float hover = motion_same(m->hot, SEEK, 0, x, mid)   ? m->hover :
                      motion_same(m->old, SEEK, 0, x, mid) ? m->previous : 0;
        lift = fmaxf(lift, hover);
    }
    int th = 4 + (int)lroundf(2 * lift), top = mid - th / 2;
    box(a, left, top, bw, th, th / 2, EDGE);
    if (a->duration > 0) {
        int fill = (int)lround(fmin(1, fmax(0, shown / a->duration)) * bw);
        box(a, left, top, fill, th, th / 2, LIME);
        if (lift > .02f) knob(a, left + fill, mid, 4 + 2 * (int)lroundf(4 * lift), LIME);
    }
}
// Only time and the played fraction changed. This strip is entirely inside
// the flat center of the deck. Keep the cached controls, hit map and lenses.
bool compose_progress(struct app *a, int32_t region[4]) {
    if (zoom(a) != 100) return false;
    int sc = a->scale, w = a->width / sc, h = a->height / sc;
    if (w < 820 || h < 632 || a->controls->sheet != HIDDEN || a->mini) return false;
    int x = w / 2, y = h - 60;
    int half = seek_width(w) / 2;
    int32_t box_px[4] = {(x - half - 46) * sc, (y + 16) * sc, (x + half + 58) * sc, (y + 35) * sc};
    pear_expand(region, box_px, 2 * sc);
    uint32_t fill = 0;
    over(&fill, panel_fill(a, PLAYER_FILL), 255);
    fill_rect(a, region[0], region[1], region[2], region[3], fill);
    timeline(a, x, y);
    ops_flush(a);
    return true;
}
// Icons are cached as coverage at each drawn size, next to the glyphs.
static const struct glyph *icon_mask(struct app *a, enum icon_id id, int n) {
    struct glyph_cache *cache = a->ui->glyphs;
    uint64_t key = glyph_key(id, n, false, 4, false);
    struct glyph *e = glyph_slot(cache, key);
    if (e->key) return e;
    size_t need = (size_t)n * n;
    if (n <= 0 || n > UINT16_MAX || need > GLYPH_BYTES) return NULL;
    if (cache->used >= GLYPH_SLOTS * 3 / 4 || cache->bytes + need > GLYPH_BYTES) {
        ops_flush(a);
        glyph_reset(cache);
        e = glyph_slot(cache, key);
    }
    unsigned char *dst = cache->pixels + cache->bytes;
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++) {
            unsigned sum = 0;
            for (int dy = 1; dy < 4; dy += 2)
                for (int dx = 1; dx < 4; dx += 2) {
                    int sx = (4 * i + dx) * 18 / n, sy = (4 * j + dy) * 18 / n;
                    sum += a->ui->icons[sy * 72 * ICON_COUNT + id * 72 + sx] >> 24;
                }
            dst[(size_t)j * n + i] = (unsigned char)((sum + 2) / 4);
        }
    *e = (struct glyph){.key = key, .width = (uint16_t)n, .rows = (uint16_t)n,
                        .advance = (int16_t)n, .offset = (uint32_t)cache->bytes};
    cache->bytes += need;
    cache->used++;
    return e;
}
static void icon(struct app *a, int x, int y, int size, enum icon_id id, uint32_t color) {
    int n = pixels(a, size);
    x = pixels(a, x) - n / 2;
    y = pixels(a, y) - n / 2;
    int lo = 0, hi = n;
    if (a->ui->clip_bottom) {
        lo = clamp(pixels(a, a->ui->clip_top) - y, 0, n);
        hi = clamp(pixels(a, a->ui->clip_bottom) - y, 0, n);
    }
    if (x < 0 || y < 0 || x + n > (int)a->width || y + n > (int)a->height || id >= ICON_COUNT) return;
    if (lo >= hi || !(color >> 24)) return;
    const struct glyph *gl = icon_mask(a, id, n);
    if (!gl) return;
    struct mask_job m = {a->overlay, a->ui->glyphs->pixels + gl->offset, a->width, x, y, n, 0, n, lo, color};
    record(a, mask_rows, &m, sizeof m, y + lo, hi - lo);
}
// Hit targets stay full size even as a pressed glyph compresses.
static float feedback(struct app *a, enum action op, int arg, int x, int y, int w, int h, int radius) {
    struct motion *m = a->motion;
    if (!m || m->reduced) return 0;
    int cx = x + w / 2, cy = y + h / 2;
    float hover = motion_same(m->hot, op, arg, cx, cy) ? m->hover :
                  motion_same(m->old, op, arg, cx, cy) ? m->previous : 0;
    float press = motion_same(m->down, op, arg, cx, cy) ? m->pressure : 0;
    int tint = (int)lroundf(19 * hover + 25 * press);
    if (tint > 0) {
        int inset = (int)lroundf(2 * press);
        box(a, x + inset, y + inset, w - 2 * inset, h - 2 * inset, radius, PAINT(TEXT_INK, tint));
    }
    return press;
}
static void tool(struct app *a, int x, int y, enum icon_id id, uint32_t color, enum action op, int arg) {
    float press = feedback(a, op, arg, x - 16, y - 16, 32, 32, 16);
    icon(a, x, y, 18 - (int)lroundf(3 * press), id, color);
    reg(a, x - 16, y - 16, 32, 32, op, arg);
}
static void pill(struct app *a, int x, int y, int w, const char *name, enum action op, int arg) {
    if (a->glass)
        glass(a, x, y, w, 34, 17, PANEL_FILL);
    else
        box(a, x, y, w, 34, 17, PAINT(TEXT_INK, 24));
    feedback(a, op, arg, x, y, w, 34, 17);
    text(a, x + 15, y + 22, w - 22, 14, WHITE, name, true);
    reg(a, x, y, w, 34, op, arg);
}
static void deck(struct app *a, int w, int h) {
    int x = w / 2, y = h - 70, cy = y - 2;
    glass(a, 12, h - 104, w - 24, 92, 34, PLAYER_FILL);
    if (a->have_song)
        art(a, &a->current, 45, y - 16, 56, -1);
    else {
        box(a, 45, y - 16, 56, 56, 9, RGBA(255, 255, 255, 21));
        icon(a, 73, y + 12, 25, ICON_MUSIC, GRAY);
    }
    int max = x - 184 - seek_width(w) / 2;
    if (a->have_song) {
        text(a, 116, y + 8, max, 16, WHITE, a->current.name, true);
        text(a, 116, y + 28, max, 13, GRAY, a->current.artist, false);
    } else
        text(a, 116, y + 18, max, 15, GRAY, "Not playing", false);
    if (a->have_song) reg(a, 42, y - 16, max + 78, 56, COMMAND, CMD_DETAILS);
    struct motion *m = a->motion;
    float down = m && motion_same(m->down, PLAY, 0, x, cy) ? m->pressure : 0;
    float hot = m && motion_same(m->hot, PLAY, 0, x, cy) ? m->hover : 0;
    knob(a, x, cy, 46 + 2 * (int)lroundf(hot - 3 * down), LIME);
    icon(a, x, cy, 23 - (int)lroundf(3 * down), a->playing ? ICON_PAUSE : ICON_PLAY, DARK);
    reg(a, x - 23, cy - 23, 46, 46, PLAY, 0);
    tool(a, x - 102, cy, ICON_SHUFFLE, a->shuffle ? LIME : GRAY, SHUFFLE, 0);
    tool(a, x - 52, cy, ICON_PREVIOUS, WHITE, PREV, 0);
    tool(a, x + 52, cy, ICON_NEXT, WHITE, NEXT, 0);
    tool(a, x + 102, cy, ICON_REPEAT, a->repeat ? LIME : GRAY, REPEAT, 0);
    if (a->repeat == REPEAT_ONE) text(a, x + 111, cy - 4, 13, 10, LIME, "1", true);
    timeline(a, x, y + 10);
    if (a->duration > 0) reg(a, x - seek_width(w) / 2, y + 24, seek_width(w), 22, SEEK, 0);
    int z = w - 62, bar = w < 986 ? 58 : 85;
    tool(a, z, y + 12, ICON_MINI, WHITE, COMMAND, CMD_MINI);
    int start = z - 24 - bar;
    box(a, start, y + 10, bar, 4, 2, EDGE);
    int vol = (int)round(a->volume * bar);
    box(a, start, y + 10, vol, 4, 2, LIME);
    knob(a, start + vol, y + 12, 10, LIME);
    reg(a, start, y - 2, bar, 28, VOLUME, 0);
    tool(a, start - 25, y + 12, a->volume ? ICON_VOLUME : ICON_MUTED, WHITE, COMMAND, CMD_MUTE);
    tool(a, start - 64, y + 12, ICON_QUEUE, a->page == QUEUE ? LIME : WHITE, TAB, QUEUE);
    if (w >= 912)
        tool(a, start - 104, y + 12, ICON_TIMER, a->controls->sleep ? LIME : WHITE, OPEN_PANEL, TIMER);
    if (w > 1040 && a->have_song)
        tool(a, x - 162, y - 3, ICON_HEART, a->current.favorite ? LIME : WHITE, COMMAND, CMD_HEART);
}
static const char *const names[PAGES] = {
    "Top 50", "Search",    "Apple Library", "History",      "Pear favorites",  "Downloads",  "Radio",
    "Queue",  "Playlists", "Discover",      "Music videos", "Smart playlists", "Preferences"};
static void highlight(struct app *a, int x, int y, int w, int h, int radius, uint32_t fill) {
    box(a, x, y, w, h, radius, fill);
    glint(a, x, y, w, h, radius, 96);
}
static void side(struct app *a, int y, int h, enum icon_id glyph, const char *name, enum action op,
                 int arg, bool active) {
    if (active) {
        int at = a->motion ? (int)lroundf(motion_glide(a->motion, &a->motion->side, y)) : y;
        highlight(a, 21, at, 160, h - 4, (h - 4) / 2, PAINT(TEXT_INK, 36));
    }
    feedback(a, op, arg, 21, y, 160, h - 4, (h - 4) / 2);
    int center = y + (h - 4) / 2;
    icon(a, 44, center, 18, glyph, WHITE);
    text(a, 63, center + 5, 111, 15, WHITE, name, active);
    reg(a, 21, y, 160, h - 4, op, arg);
}
static void header(struct app *a, int w, int h) {
    reg(a, 0, 0, w, 76, TITLEBAR, 0);
    tile(a, 24, 22, 34, 34, 0, 0, a->ui->logo, 256, 0);
    text(a, 68, 46, 126, 21, WHITE, "Pear Music", true);
    reg(a, 20, 14, 42, 50, TAB, DISCOVER);
    static const enum page tabs[] = {DISCOVER, TOP, LIBRARY, RADIO};
    static const char *labels[] = {"Discover", "Top 50", "Library", "Radio"};
    int nav = w >= 1020 ? 217 : 189, cell = clamp((w - 553) / 4, 67, 89);
    if (a->glass)
        glass(a, nav, 16, cell * 4 + 10, 45, 23, PANEL_FILL);
    else {
        box(a, nav, 16, cell * 4 + 10, 45, 23, PAINT(TEXT_INK, 38));
        box(a, nav + 1, 17, cell * 4 + 8, 43, 22, PAINT(PANEL_FILL, 170));
    }
    int selected = -1;
    for (int i = 0; i < 4; i++)
        if (tabs[i] == a->page || (i == 2 && a->page == FAVORITES)) selected = i;
    if (selected >= 0) {
        float at = a->motion ? motion_glide(a->motion, &a->motion->nav, selected) : selected;
        highlight(a, nav + 5 + (int)lroundf(at * cell), 21, cell, 35, 18, PAINT(TEXT_INK, 44));
    } else if (a->motion)
        a->motion->nav.set = false;
    for (int i = 0; i < 4; i++) {
        int x = nav + 5 + i * cell;
        bool active = i == selected;
        feedback(a, TAB, tabs[i], x, 21, cell, 35, 18);
        text(a, x + (cell - (int)strlen(labels[i]) * (cell < 76 ? 6 : 7)) / 2, 43, cell - 4,
             cell < 76 ? 13 : 15, active ? WHITE : GRAY, labels[i], active);
        reg(a, x, 21, cell, 35, TAB, tabs[i]);
    }
    int right = w - 32;
    if (!a->decorated) {
        tool(a, right, 38, ICON_CLOSE, GRAY, QUIT, 0);
        tool(a, right - 31, 38, ICON_MINI, GRAY, MAXIMIZE, 0);
        box(a, right - 69, 38, 13, 2, 0, GRAY);
        reg(a, right - 77, 22, 30, 32, MINIMIZE, 0);
    }
    const struct ff_state *f = firefox_state(a->ff);
    bool sign_in = a->decorated && !a->offline && (!f || !f->authorized);
    int ax = right - (a->decorated ? (sign_in ? 60 : 10) : 110);
    if (a->glass) glass(a, ax - 97, 20, sign_in ? 172 : 121, 37, 19, PANEL_FILL);
    if (sign_in) {
        text(a, ax + 23, 43, 56, 14, WHITE, "Sign in", false);
        reg(a, ax + 17, 19, 64, 38, LOGIN, 0);
    }
    box(a, ax - 16, 22, 32, 32, 16, f && f->authorized ? LIME : GRAY);
    box(a, ax - 15, 23, 30, 30, 15, PAINT(PANEL_FILL, 255));
    tool(a, ax, 38, ICON_USER, a->offline ? GRAY : WHITE, LOGIN, 0);
    char market[] = {(char)toupper(a->market[0]), (char)toupper(a->market[1]), 0};
    icon(a, ax - 81, 38, 18, ICON_GLOBE, WHITE);
    text(a, ax - 63, 43, 31, 14, WHITE, market, true);
    reg(a, ax - 94, 19, 67, 39, MARKET, 0);
    int b = ax - 108, l = nav + cell * 4 + 22;
    if (a->hide_side) {
        tool(a, l + 13, 38, ICON_LIST, WHITE, COMMAND, CMD_SIDE);
        l += 32;
    }
    int width = clamp(b - l, 30, 252);
    l = b - width;
    if (a->glass)
        glass(a, l, 20, width, 37, 19, PANEL_FILL);
    else {
        box(a, l, 20, width, 37, 19, PAINT(TEXT_INK, 36));
        box(a, l + 1, 21, width - 2, 35, 18, PAINT(PANEL_FILL, 162));
    }
    icon(a, l + 22, 38, 16, ICON_SEARCH, GRAY);
    if (width > 75) {
        bool hint = width > 196 && !a->typing && !*a->query;
        text(a, l + 39, 44, width - (hint ? 99 : 47), 14, a->typing ? WHITE : GRAY,
             *a->query           ? a->query
             : a->page == VIDEOS ? "Search videos"
                                 : "Search music",
             false);
        if (hint) text(a, b - 53, 43, 45, 12, GRAY, keys_label(&a->controls->keys, CMD_FIND), false);
    }
    if (a->typing) box(a, l + 19, 54, width - 38, 2, 1, LIME);
    reg(a, l, 20, width, 37, FOCUS, 1);
    if (a->motion && a->page != PREFS_PAGE && a->page != PLAYLISTS && a->page != VIDEOS &&
        a->page != FAVORITES && a->page != HISTORY && a->page != FILES && a->page != QUEUE)
        a->motion->side.set = false;
    if (a->mini || a->hide_side) return;
    glass(a, 12, 78, 178, h - 191, 27, SIDE_FILL);
    int gap = clamp((h - 299) / 11, 30, 43), top = 131;
    text(a, 36, 113, 83, 13, GRAY, "My music", true);
    tool(a, 128, 108, ICON_LEFT, a->controls->nav ? WHITE : GRAY, NAV_BACK, 0);
    tool(a, 164, 108, ICON_RIGHT, a->controls->nav < a->controls->last ? WHITE : GRAY, NAV_NEXT, 0);
    static const enum page rows[] = {VIDEOS, FAVORITES, HISTORY, FILES, QUEUE};
    static const enum icon_id glyphs[] = {ICON_VIDEO, ICON_HEART, ICON_HISTORY, ICON_DOWNLOAD,
                                          ICON_QUEUE};
    for (int i = 0; i < 5; i++)
        side(a, top + gap * i, gap, glyphs[i], i == 0 ? "Videos" : names[rows[i]], TAB, rows[i],
             a->page == rows[i]);
    int y = top + gap * 5 + gap / 2;
    text(a, 36, y + 17, 115, 13, GRAY, "Playlists", true);
    reg(a, 25, y - 6, 112, 30, PLAYLIST_LIST, 0);
    tool(a, 164, y + 12, ICON_PLUS, WHITE, COMMAND, CMD_ADD);
    y += gap - 3;
    int bottom = h - 130 - gap * 3;
    if (playlist_count(a)) {
        int i = 0;
        while (i < playlist_count(a) && y + gap <= bottom) {
            side(a, y, gap, ICON_LIST, playlist_name(a, i), SHOW_PLAYLIST, i,
                 a->page == PLAYLISTS && playlist_active(a) == i);
            y += gap;
            i++;
        }
    } else if (y + gap <= bottom)
        side(a, y, gap, ICON_LIST, "New playlist", COMMAND, CMD_ADD, false);
    side(a, bottom, gap, ICON_SETTINGS, "Music tools", TOOLS, 0, false);
    side(a, bottom + gap, gap, ICON_COMMAND, "Commands", COMMANDS, 0, false);
    side(a, bottom + gap * 2, gap, ICON_SETTINGS, "Preferences", PREFERENCES, 0, a->page == PREFS_PAGE);
}
struct hero_job {
    struct app *a;
    const uint32_t *im;
    int edge, left, top, W, H, R, first;
};
static void hero_rows(void *ctx, int from, int to) {
    const struct hero_job *job = ctx;
    struct app *a = job->a;
    const uint32_t *im = job->im;
    const int edge = job->edge, left = job->left, top = job->top, W = job->W, H = job->H, R = job->R;
    for (int j = job->first + from; j < job->first + to; j++) {
        int dy = j < R ? R - j : j >= H - R ? j - H + R + 1 : 0;
        int cut = dy ? R - (int)sqrtf(R * R - dy * dy) : 0;
        for (int i = cut; i < W - cut; i++) {
            float u = (float)i / W;
            uint32_t pixel = RGBA(24, 24, 28, 255);
            if (im && u >= .37f) {
                float side = fmaxf(W * .63f, H / .92f);
                float sx = port_clamp(((i + .5f - W * .685f) / side + .5f) * edge - .5f, 0, edge - 1);
                float sy = port_clamp(((j + .5f) / side + .08f) * edge - .5f, 0, edge - 1);
                int ix = clamp((int)sx, 0, edge - 2), iy = clamp((int)sy, 0, edge - 2);
                const uint32_t *p = im + iy * edge + ix;
                pixel = 0xff000000u;
                for (int k = 0; k < 24; k += 8) {
                    float top = lerp((p[0] >> k) & 255, (p[1] >> k) & 255, sx - ix);
                    float low = lerp((p[edge] >> k) & 255, (p[edge + 1] >> k) & 255, sx - ix);
                    pixel |= (unsigned)lerp(top, low, sy - iy) << k;
                }
            }
            if (u < .83f) {
                unsigned q = 1;
                while (q + 1 < LEN(veil) && u > veil[q].offset)
                    q++;
                float t = (u - veil[q - 1].offset) / (veil[q].offset - veil[q - 1].offset);
#define STOP(k) ((int)lerp(veil[q - 1].k, veil[q].k, t))
                over(&pixel, RGBA(STOP(r), STOP(g), STOP(b), STOP(a)), 255);
#undef STOP
            }
            a->overlay[(size_t)(top + j) * a->width + left + i] = pixel;
        }
    }
}
static void hero(struct app *a, int x, int w, int h, int offset, const struct song *s) {
    int edge;
    const uint32_t *im = panorama(a, s, &edge);
    int left = pixels(a, x), top = pixels(a, 78 - offset);
    int W = clamp(pixels(a, w), 0, (int)a->width - left);
    int H = pixels(a, h), R = pixels(a, 22);
    int start = clamp(pixels(a, a->ui->clip_top) - top, 0, H);
    int end = clamp(pixels(a, a->ui->clip_bottom) - top, 0, H);
    struct hero_job job = {a, im, edge, left, top, W, H, R, start};
    record(a, hero_rows, &job, sizeof job, top + start, end - start);
}
static void draw_rows(struct app *a, int x, int end, int start, int first, int count) {
    const struct list *l = &a->tabs[a->page];
    int w = end - x, col = x + w * 54 / 100;
    for (int i = 0; i < count && i + first < l->n; i++) {
        bool compact = a->controls->view.compact;
        int idx = i + first, y = start + i * (compact ? 48 : 60);
        const struct song *s = l->songs + idx;
        bool active = a->have_song && (a->page == QUEUE ? idx == a->queue_index
                                                        : ((s->path && s->path == a->current.path) ||
                                                           (*s->id && !strcmp(s->id, a->current.id))));
        if (idx == l->selected || active)
            box(a, x - 7, y - (compact ? 1 : 6), w + 14, compact ? 46 : 56, 14,
                active ? PAINT(ACCENT_INK, 30) : FAINT);
        feedback(a, ROW, idx, x - 7, y - (compact ? 1 : 6), w + 14, compact ? 46 : 56, 14);
        char num[16], duration[16] = "";
        snprintf(num, sizeof num, "%d", idx + 1);
        text(a, x + 30 - 8 * (int)strlen(num), y + 27, 32, 13, active ? LIME : GRAY, num, false);
        art(a, s, x + 38, y, 44, idx);
        text(a, x + 98, y + 28, col - x - 109, 16, active ? LIME : WHITE, s->name, true);
        text(a, col, y + 27, end - col - 157, 14, GRAY, s->artist, false);
        reg(a, x - 7, y - (compact ? 1 : 6), w + 14, compact ? 46 : 56, ROW, idx);
        if (s->duration > 0)
            stamp(duration, s->duration);
        else if (!strncmp(s->id, "ra.", 3))
            COPY(duration, "Live");
        text(a, end - 150, y + 27, 53, 13, GRAY, duration, false);
        if (*s->collection)
            tool(a, end - 12, y + 22, ICON_RIGHT, WHITE, ROW, idx);
        else {
            if (!s->video && song_id(s->id)) {
                tool(a, end - 52, y + 22, ICON_HEART, s->favorite ? LIME : GRAY, FAVORITE, idx);
                tool(a, end - 91, y + 22, ICON_DOWNLOAD, GRAY, SAVE_COPY, idx);
            }
            tool(a, end - 12, y + 22, ICON_MORE, WHITE, TRACK_MENU, idx);
        }
    }
}
// "the United States", "Japan": the chart's country as it reads in a sentence.
static void country(const struct app *a, char out[40]) {
    const char *name = NULL;
    for (unsigned i = 0; i < LEN(markets); i++)
        if (!strcmp(a->market, markets[i].code)) name = markets[i].name;
    if (!name) {
        snprintf(out, 40, "%c%c", toupper((unsigned char)a->market[0]), toupper((unsigned char)a->market[1]));
        return;
    }
    bool article = !strncmp(name, "United ", 7) || !strcmp(name, "Philippines");
    snprintf(out, 40, "%s%s", article ? "the " : "", name);
}
static void spotlight(struct app *a, int x, int end, int tall, int offset) {
    struct list *l = &a->tabs[DISCOVER];
    int w = end - x;
    int index = clamp(a->featured, 0, l->n - 1);
    const struct song *s = &l->songs[index];
    hero(a, x, w, tall, offset, s);
    char caption[120], place[40];
    country(a, place);
    snprintf(caption, sizeof caption, "No. %d in %s", index + 1, place);
    text(a, x + 30, 121 - offset, w - 80, 13, RGBA(200, 198, 206, 255), caption, false);
    int font = clamp((int)fminf(w * .05f, tall * .18f), 28, 60);
    int tx = x + 30, tw = (int)(w * .53f);
    char title[256];
    COPY(title, s->name);
    int max = tw * 19 / (font * 10);
    char *next = NULL;
    const char *p = title;
    for (int i = 0; i < max && *p; i++) {
        if (*p == ' ') next = (char *)p;
        codepoint(&p);
    }
    if (!*p || tall < 287) next = NULL;
    if (next) *next++ = 0;
    int base = (tall < 210 ? 125 : 138) + font - offset;
    text(a, tx, base, tw, font, 0xfffdfaf9u, title, false);
    if (next) {
        base += font + 7;
        text(a, tx, base, tw, font, 0xfffdfaf9u, next, false);
    }
    text(a, tx, base + font / 2 + 15, tw, clamp(font / 2, 15, 24), RGBA(226, 214, 227, 255), s->artist,
         true);
    int y = 78 + tall - offset - (tall >= 315 ? 62 : 43);
    box(a, tx, y - 22, 45, 45, 23, (a->controls->theme.light ? PORT_PEAR : LIME));
    tool(a, tx + 23, y, ICON_PLAY, RGBA(17, 23, 13, 255), ROW, index);
    tool(a, tx + 75, y, ICON_HEART,
         s->favorite ? (a->controls->theme.light ? PORT_PEAR : LIME) : 0xffd2ccd7u, FAVORITE, index);
    tool(a, tx + 122, y, ICON_DOWNLOAD, 0xffd2ccd7u, SAVE_COPY, index);
    tool(a, tx + 169, y, ICON_MORE, 0xfffdfaf9u, TRACK_MENU, index);
    box(a, end - 158, y - 5, 128, 42, 21, RGBA(18, 18, 22, 205));
    tool(a, end - 139, y + 16, ICON_LEFT, 0xfffdfaf9u, FEATURE, -1);
    int total = clamp(l->n, 1, 5);
    snprintf(caption, sizeof caption, "%d of %d", index + 1, total);
    text(a, end - 111, y + 21, 56, 13, 0xfffdfaf9u, caption, false);
    tool(a, end - 49, y + 16, ICON_RIGHT, 0xfffdfaf9u, FEATURE, 1);
}
// At integral zoom the pixels still visible in the banner can move in place.
// Copy in the direction that preserves the source, then repaint only a newly
// exposed strip. No additional full-screen backing store is needed.
static void slide_banner(struct app *a, int x, int end, int offset) {
    struct graphics *g = a->ui;
    int delta = (offset - g->spot.offset) * (int)a->scale;
    if (!delta) return;
    ops_flush(a); // moves pixels drawn so far
    int rows = (g->spot.height - offset) * (int)a->scale;
    int pitch = a->width;
    size_t bytes = (size_t)(end - x) * a->scale * sizeof *a->overlay;
    uint32_t *top = a->overlay + (78 * pitch + x) * a->scale;
    if (delta > 0) {
        for (int j = 0; j < rows; j++)
            memcpy(top + j * pitch, top + (j + delta) * pitch, bytes);
        for (int j = rows; j < rows + delta; j++) memset(top + j * pitch, 0, bytes);
    } else {
        for (int j = rows - 1; j >= -delta; j--)
            memcpy(top + j * pitch, top + (j + delta) * pitch, bytes);
        for (int j = 0; j < -delta; j++) memset(top + j * pitch, 0, bytes);
        int saved = g->clip_bottom, hits = a->nhits;
        g->clip_bottom = 78 + g->spot.offset - offset;
        spotlight(a, x, end, g->spot.height, offset);
        g->clip_bottom = saved;
        a->nhits = hits;
    }
    g->spot.offset = offset;
}
static void banner(struct app *a, int x, int end, int tall, int offset) {
    struct graphics *g = a->ui;
    struct motion *m = a->motion;
    int bottom = 78 + tall - offset;
    bool interacting = m && ((m->hot.x >= x && m->hot.y >= 78 && m->hot.y < bottom) ||
                             (m->previous && m->old.x >= x && m->old.y >= 78 && m->old.y < bottom) ||
                             (m->pressure && m->down.x >= x && m->down.y >= 78 && m->down.y < bottom));
    // Pulled down past the top (offset < 0), the cached banner slides down
    // like any scroll, while all of it stays above the clip. A deeper pull
    // would copy rows the banner never drew, so it is drawn afresh instead.
    bool deep = offset < 0 && bottom > g->clip_bottom;
    if (g->spot.height && (interacting || offset == tall || deep)) {
        slide_banner(a, x, end, g->spot.height);
        g->spot.height = 0;
    }
    if (offset == tall) return;
    if (g->spot.height) {
        slide_banner(a, x, end, offset);
        for (int i = 0; i < g->spot.nhits; i++) {
            struct hit b = g->spot.hits[i];
            reg(a, b.x, b.y - offset, b.w, b.h, b.action, b.data);
        }
        return;
    }
    const struct list *l = &a->tabs[DISCOVER];
    int index = clamp(a->featured, 0, l->n - 1);
    const struct song *song = &l->songs[index];
    g->spot.offset = offset;
    g->spot.nhits = 0;
    g->spot.recording = true;
    spotlight(a, x, end, tall, offset);
    g->spot.recording = false;
    if (!interacting && !deep && zoom(a) == 100 && g->spot.nhits <= (int)LEN(g->spot.hits) &&
        a->poster.size && !a->poster.pending && !strcmp(song->art, a->poster.url)) {
        g->spot.left = x;
        g->spot.height = tall;
        g->spot.index = index;
        g->spot.total = l->n;
        g->spot.accent = LIME;
        COPY(g->spot.market, a->market);
        g->spot.track = *song;
    }
}
// A scrollbar thumb. Past either end of the page it shrinks against that end
// by the stretch, as the page does.
static void thumb_bar(struct app *a, int x, int top, int height, int thumb, int offset, int maximum,
                      int width, uint32_t color) {
    int over = offset < 0 ? -offset : offset > maximum ? offset - maximum : 0;
    int size = clamp(thumb - over, clamp(thumb / 4, 6, 20), thumb);
    int at = top + (height - thumb) * clamp(offset, 0, maximum) / maximum + (offset > maximum ? thumb - size : 0);
    box(a, x, at, width, size, 1, color);
}
static void discover(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[DISCOVER];
    int w = end - x, target = clamp((int)((h - 191) * .302f), 145, 229);
    int num = clamp((w + 12 + target / 2) / target, 4, 10);
    // Keep the album captions above the status line even at minimum window
    // size. At enlarged zoom the shortest view can reveal them by scrolling.
    int top = 78, bottom = h - 140, heading = top + 47;
    int room = bottom - heading - 23 - 50;
    int size = clamp((w - (num - 1) * 12) / num, 86, clamp(room - 178, 86, 260));
    int gap = (w - size * num) / (num - 1);
    int tall = a->controls->view.hide_hero
                   ? 0
                   : clamp(room - size, 178, clamp((int)((h - 191) * .49f), 178, 464));
    bool compact = a->controls->view.compact;
    int stride = compact ? 48 : 60, pad = compact ? 1 : 6;
    int more = heading + 23 + size + 96;
    int row_top = more + 18 - pad;
    int rows = clamp((bottom - row_top) / stride, 1, 16);
    int extra = clamp(l->n - num - 1 - rows, 0, CAP);
    int maximum = tall + extra * stride;
    a->visible = num + rows + !tall;
    l->first = clamp(l->first, 0, extra + (tall != 0));
    int offset = scroll_offset(a, maximum, tall, stride), scrolled = offset;
    // Pulled down past the top, everything moves down by `pull`. Past the
    // bottom the rows move up and leave space after the last.
    int pull = offset < 0 ? -offset : 0;
    if (offset < 0) offset = 0;
    int collapse = clamp(offset, 0, tall), remaining = tall - collapse + pull;
    struct graphics *g = a->ui;
    g->clip_top = top;
    g->clip_bottom = bottom;
    banner(a, x, end, tall, collapse - pull);
    int y = heading + remaining;
    char title[64], place[40];
    country(a, place);
    snprintf(title, sizeof title, "Top songs in %s", place);
    // Bold 32 px runs about 18 px a character. Drop the place before it clips.
    text(a, x, y, w - 150, 32, WHITE, (int)strlen(title) * 18 <= w - 150 ? title : "Top songs", true);
    text(a, end - 92, y - 4, 84, 14, GRAY, "See all 50", false);
    tool(a, end - 8, y - 9, ICON_RIGHT, GRAY, TAB, TOP);
    reg(a, end - 112, y - 27, 112, 38, TAB, TOP);
    y += 23;
    for (int i = 0; i < num && i + 1 < l->n; i++) {
        int j = 1 + i, left = x + i * (size + gap);
        struct song *song = &l->songs[j];
        art(a, song, left, y, size, j);
        reg(a, left, y, size, size + 50, ROW, j);
        text(a, left, y + size + 24, size - 25, 14, WHITE, song->name, true);
        text(a, left, y + size + 42, size - 8, 12, GRAY, song->artist, false);
        tool(a, left + size - 16, y + size + 28, ICON_DOWNLOAD, GRAY, SAVE_COPY, j);
    }
    if (l->n > num + 1) {
        text(a, x, more + remaining, w, 30, WHITE, "Also in the Top 50", true);
        int travel = offset - collapse;
        g->clip_top = row_top + remaining;
        if (g->clip_top < bottom) {
            g->clip_bottom = clamp(g->clip_top + rows * stride, g->clip_top, bottom);
            int count = (g->clip_bottom - g->clip_top + travel % stride + stride - 1) / stride;
            draw_rows(a, x, end, g->clip_top + pad - travel % stride,
                      num + 1 + travel / stride, count);
        }
    }
    g->clip_top = g->clip_bottom = 0;
    if (maximum > 0) {
        int height = h - 191, thumb = clamp(height * height / (height + maximum), 28, height);
        thumb_bar(a, end + 23, top, height, thumb, scrolled, maximum, 2, EDGE);
    }
}
static void sheet(struct app *a, int w, int h) {
    struct controls *c = a->controls;
    float shade = a->motion ? a->motion->shade : c->sheet != HIDDEN;
    int dim = (int)lroundf(shade * (a->glass ? 153 : 172));
    if (c->sheet == HIDDEN) {
        sheet_closed(a);
        if (dim) box(a, 0, 0, w, h, 0, RGBA(3, 3, 10, dim));
        return;
    }
    if (c->sheet == IMMERSIVE) {
        box(a, 0, 0, w, h, 0, PAINT(WINDOW_FILL, (int)lroundf(230 * shade)));
        reg(a, 0, 0, w, h, DISMISS, 0);
        tool(a, w - 45, 43, ICON_CLOSE, WHITE, DISMISS, 0);
        text(a, 48, 52, w - 146, 23, GRAY, a->current.name, true);
        int cue = lyrics_current(a), n = lyrics_count(a);
        int stride = clamp(h / 10, 50, 90);
        int center = motion_list(a->motion, stride * cue, stride);
        for (int i = 0; i < n; i++) {
            int y = h / 2 + stride * i - center;
            if (y < 102 || y > h - 46) continue;
            text(a, 50, y, w - 92, i == cue ? clamp(w / 30, 25, 46) : clamp(w / 41, 18, 33),
                 i == cue ? WHITE : GRAY, lyrics_text(a, i), i == cue);
            reg(a, 40, y - stride * 2 / 3, w - 80, stride, LYRICS_LINE, i);
        }
        return;
    }
    int panel = clamp(w - 56, 320, 568);
    int count = c->sheet == STUDIO_SPECTRUM ? 5 : c->sheet == WORDS ? 8 : c->count;
    int head = c->editing ? 135 : *c->hint ? 112 : 80;
    bool faders = c->sheet == STUDIO && h >= 555;
    if (faders) head += 164;
    int shown = clamp((h - head - 70) / 48, 1, count > 0 ? count : 1);
    int high = head + shown * 48 + 24, x = (w - panel) / 2, y = (h - high) / 2;
    if (a->motion) y += clamp(a->motion->lift, -y, y);
    c->shown = shown;
    a->nhits = 0;
    box(a, 0, 0, w, h, 0, RGBA(3, 3, 10, dim));
    reg(a, 0, 0, w, h, DISMISS, 0);
    // Rows sit 22 px inside the sheet, so their corners follow its curve.
    int outer = a->glass ? clamp(30 * a->roundness / 50, 0, 45) : 26, inner = clamp(outer - 22, 6, 14);
    if (a->glass) {
        int r = outer;
        lens(a, x, y, panel, high, r, 1.f, true);
        // Reveal the soft optical background in the sheet, without sampling
        // the dimmed UI or magnifying the page's text and artwork.
        int alpha = 253 - a->intensity * (c->theme.light ? 52 : 116) / 100;
        tile_layer(a, x, y, panel, high, r, PAINT(PANEL_FILL, alpha), NULL, 0, 0, true);
        glint(a, x, y, panel, high, r, 128);
    } else {
        box(a, x, y, panel, high, 26, RGBA(144, 146, 145, 241));
        box(a, x + 1, y + 1, panel - 2, high - 2, 25, PAINT(PANEL_FILL, 252));
    }
    reg(a, x, y, panel, high, PANEL_BLOCK, 0);
    text(a, x + 25, y + 49, panel - 94, 29, WHITE, c->title, true);
    tool(a, x + panel - 37, y + 37, ICON_CLOSE, WHITE, DISMISS, 0);
    if (c->editing) {
        reg(a, x + 24, y + 67, panel - 48, 45, PANEL_BLOCK, 1);
        highlight(a, x + 24, y + 67, panel - 48, 45, inner, PAINT(PANEL_FILL, 195));
        text(a, x + 40, y + 95, panel - 76, 15, *c->input ? WHITE : GRAY, *c->input ? c->input : c->hint,
             false);
        box(a, x + 40, y + 110, panel - 80, 1, 0, LIME);
    } else if (*c->hint)
        text(a, x + 25, y + 83, panel - 48, 14, GRAY, c->hint, false);
    if (faders) {
        static const char *const hz[] = {"31", "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
        int span = panel - 44, top = y + head - 140;
        box(a, x + 22, top - 28, span, 158, 20, FAINT);
        for (int i = 0; i < 10; i++) {
            int left = x + 22 + span * i / 10, mid = left + span / 20;
            int gain = c->draft_bands[i], center = top + 54, value = center - 6 * gain;
            char db[12];
            snprintf(db, sizeof db, "%+d", gain);
            text(a, mid - 8, top - 12, 26, 12, gain ? WHITE : GRAY, db, true);
            box(a, mid - 2, top, 4, 108, 2, EDGE);
            box(a, mid - 8, center - 1, 16, 2, 1, EDGE);
            if (gain) box(a, mid - 2, gain > 0 ? value : center, 4, abs(6 * gain), 2, LIME);
            knob(a, mid, value, 16, LIME);
            box(a, mid - 3, value - 1, 6, 2, 1, DARK);
            text(a, mid - (int)strlen(hz[i]) * 3, top + 124, 26, 11, WHITE, hz[i], true);
            reg(a, left, top - 8, span / 10, 124, GAIN_SLIDER, i);
        }
    }
    if (c->sheet == STUDIO_SPECTRUM) {
        int bottom = y + head + shown * 48 - 24, available = shown * 48 - 32;
        for (int i = 0; i < 28; i++) {
            int step = (panel - 56) / 28;
            int level = 2 + c->spectrum[i] * available / 100;
            box(a, x + 28 + step * i, bottom - level, step - 3, level, 2, LIME);
        }
        return;
    }
    if (!count) text(a, x + 27, y + head + 29, panel - 60, 16, GRAY, "No matching commands", false);
    bool words = c->sheet == WORDS;
    int cue = words ? lyrics_current(a) : -1;
    int length = words ? lyrics_count(a) : c->count;
    int limit = length > shown ? length - shown : 0;
    int offset = words ? clamp(motion_list(a->motion, clamp(cue - shown / 2, 0, limit) * 48, 48), 0,
                               limit * 48)
                       : sheet_offset(a, length, shown, 48);
    a->ui->clip_top = y + head;
    a->ui->clip_bottom = y + head + shown * 48;
    for (int n = offset / 48; n < length && n * 48 < offset + shown * 48; n++) {
        int top = y + head + 48 * n - offset;
        if (words) {
            text(a, x + 30, top + 31, panel - 60, n == cue ? 21 : 17,
                 n == cue ? WHITE : GRAY, lyrics_text(a, n), n == cue);
            reg(a, x + 24, top, panel - 48, 46, LYRICS_LINE, n);
            continue;
        }
        const struct choice *o = c->items + n;
        // Plain rows. Only the keyboard cursor and the pointer draw a fill.
        if (n == c->cursor) highlight(a, x + 22, top, panel - 44, 43, inner, PAINT(TEXT_INK, 29));
        feedback(a, MENU_CHOICE, n, x + 22, top, panel - 44, 43, inner);
        // Accent choices carry their colour as the argument and no icon.
        bool accent = c->sheet == ACCENT && o->icon == ICON_COUNT;
        if (accent || (c->sheet == THEME_PANEL && n >= 1 && n <= PAINTS)) {
            box(a, x + 34, top + 11, 22, 22, 11, EDGE);
            box(a, x + 35, top + 12, 20, 20, 10, accent ? (uint32_t)o->argument : c->paint[n - 1]);
        } else
            icon(a, x + 45, top + 22, 18, o->icon, GRAY);
        int len = *o->detail ? clamp((int)strlen(o->detail) * 8 + 9, 49, panel / 2 - 27) : 0;
        text(a, x + 65, top + 27, panel - 111 - len, 15, WHITE, o->title, true);
        if (len) text(a, x + panel - 38 - len, top + 27, len, 13, GRAY, o->detail, false);
        reg(a, x + 22, top, panel - 44, 43, MENU_CHOICE, n);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (!words && c->count > shown) {
        int bar = shown * 48;
        box(a, x + panel - 15, y + head + offset * shown / c->count, 3, bar * shown / c->count, 1, GRAY);
    }
}
static void tracks(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[a->page];
    int w = end - x;
    const char *title = names[a->page];
    if (a->page == LIBRARY && *a->library_title) title = a->library_title;
    if (a->page == PLAYLISTS && playlist_active(a) >= 0) title = playlist_name(a, playlist_active(a));
    int tw = w - 152;
    if (a->page == LIBRARY) tw -= 125;
    text(a, x, 135, tw, tw < 320 ? 31 : 43, WHITE, title, true);
    switch (a->page) {
    case LIBRARY:
        pill(a, end - 241, 102, 109, "Collections", LIBRARY_LIST, 0);
        pill(a, end - 116, 102, 116, a->next_offset ? "Load more" : "Refresh", REFRESH, 0);
        break;
    case TOP:
        pill(a, end - 100, 102, 100, "Refresh", REFRESH, 0);
        break;
    case VIDEOS:
    case SEARCH:
        pill(a, end - 106, 102, 106, "Search", *a->query ? REFRESH : FOCUS, 0);
        break;
    case PLAYLISTS:
        pill(a, end - 119, 102, 119, "Playlists", PLAYLIST_LIST, 0);
        break;
    case QUEUE:
        pill(a, end - 118, 102, 118, "Clear queue", CLEAR_QUEUE, 0);
        break;
    case FILES:
        pill(a, end - 124, 102, 124, "Add music", OPEN_PANEL, FILE_MENU);
        break;
    case SMART:
        pill(a, end - 131, 102, 131, "Choose list", OPEN_PANEL, SMART_LISTS);
        break;
    case RADIO:
        if (a->remote && a->have_song && !strncmp(a->current.id, "ra.", 3)) {
            pill(a, end - 137, 102, 137, "Favorite song", COMMAND, CMD_HEART);
        }
        break;
    default:
        break;
    }
    int start = 172;
    if (a->page == FILES) {
        box(a, x, 158, w, 110, 18, FAINT);
        text(a, x + 18, 194, w - 218, 20, WHITE, "Add music", true);
        box(a, x + 18, 211, w - 173, 39, 10, RGBA(12, 11, 16, 202));
        text(a, x + 32, 236, w - 203, 14, GRAY, "Paste a direct HTTPS audio link", false);
        reg(a, x + 18, 211, w - 173, 39, OPEN_PANEL, FILE_URL);
        pill(a, end - 139, 214, 120, "Save FLAC", OPEN_PANEL, FILE_URL);
        text(a, x, 305, w, 24, WHITE, "Saved tracks", true);
        start = 325;
    }
    bool compact = a->controls->view.compact;
    int stride = compact ? 48 : 60, top = start - (compact ? 1 : 6);
    a->visible = clamp((h - top - 140) / stride, 1, 16);
    int extra = clamp(l->n - a->visible, 0, CAP);
    l->first = clamp(l->first, 0, extra);
    int maximum = extra * stride;
    int offset = scroll_offset(a, maximum, stride, stride);
    if (!l->n) {
        const char *message = "No tracks here yet.";
        if (a->page == SEARCH) message = "Type a song or artist in the search field.";
        if (a->page == VIDEOS) message = "Search for a title or artist to find music videos.";
        if (a->page == FILES) message = "No downloads yet. Saved files appear here for offline playback.";
        if (a->page == TOP || a->page == DISCOVER)
            message = a->load_chart ? "Loading chart…" : "Refresh the Top 50 to load music.";
        if (a->page == LIBRARY)
            message = a->getting_library ? "Loading library…" : "Choose Refresh to load your library.";
        if (a->page == QUEUE) message = "Use the menu beside any track to add it to your queue.";
        text(a, x, start + 31, w, 16, GRAY, message, false);
    }
    int height = a->visible * stride;
    a->ui->clip_top = top;
    a->ui->clip_bottom = top + height;
    // Past the top the rows move down; past the bottom, up past the last.
    int pull = offset < 0 ? -offset : 0, shown = offset < 0 ? 0 : offset;
    draw_rows(a, x, end, start + pull - shown % stride, shown / stride,
              a->visible + (shown % stride != 0));
    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (maximum) {
        int thumb = clamp(height * a->visible / l->n, 20, height);
        box(a, end + 18, top, 3, height, 1, FAINT);
        thumb_bar(a, end + 18, top, height, thumb, offset, maximum, 3, GRAY);
    }
}
// Reuse the opaque hero in-place. Album arrivals and player status messages
// should not resample millions of pixels while an Apple request is pending.
static void clear_overlay(struct app *a) {
    struct graphics *g = a->ui;
    const struct list *l = &a->tabs[DISCOVER];
    if (g->spot.height && zoom(a) == 100 && !a->controls->view.hide_hero && !a->mini &&
        a->page == DISCOVER && g->spot.total == l->n && g->spot.index == a->featured &&
        g->spot.left == (a->hide_side ? 30 : 218) && g->spot.accent == LIME &&
        !strcmp(a->market, g->spot.market) &&
        !memcmp(&g->spot.track, &l->songs[g->spot.index], sizeof(struct song))) {
        const size_t pitch = a->width, top = 78 * a->scale;
        size_t bottom = top + (g->spot.height - g->spot.offset) * a->scale;
        size_t left = g->spot.left * a->scale, right = (a->width / a->scale - 30) * a->scale;
        fill_rect(a, 0, 0, (int)pitch, (int)top, 0);
        fill_rect(a, 0, (int)top, (int)left, (int)bottom, 0);
        fill_rect(a, (int)right, (int)top, (int)pitch, (int)bottom, 0);
        fill_rect(a, 0, (int)bottom, (int)pitch, (int)a->height, 0);
        return;
    }
    g->spot.height = 0;
    // Each band clears its rows in cache just before the jobs drawing on them.
    fill_rect(a, 0, 0, (int)a->width, (int)a->height, 0);
}
#include "preferences_view.h"
void compose(struct app *a) {
    clear_overlay(a);
    a->count = 0;
    a->nhits = 0;
    int w = ui_coord(a, a->width / a->scale), h = ui_coord(a, a->height / a->scale);
    int x = a->hide_side ? 30 : 218, end = w - 30;
    aurora(a);
    header(a, w, h);
    if (a->motion && a->page != DISCOVER) {
        x += a->motion->shift;
        end += a->motion->shift;
    }
    if (!a->mini && h >= 560 && w >= 800) {
        if (a->page == PREFS_PAGE)
            preferences_page(a, x + 2, end, h);
        else if (a->page == DISCOVER && a->tabs[DISCOVER].n)
            discover(a, x, end, h);
        else
            tracks(a, x, end, h);
        const char *status = download_active(a) ? download_status(a) : a->status;
        if (status && *status &&
            !(a->page == PREFS_PAGE &&
              (!strcmp(status, "Apple Music") || !strcmp(status, "Offline mode")))) {
            box(a, x - 4, h - 139, end - x + 8, 28, 10, PAINT(PANEL_FILL, 240));
            text(a, x + 7, h - 120, end - x - 18, 13, GRAY, status, false);
        }
    }
    deck(a, w, h);
    sheet(a, w, h);
    ops_flush(a);
    if (a->controls->sheet != HIDDEN || (a->motion && a->motion->shade)) a->ui->spot.height = 0;
}

// Optional offscreen benchmark. Compare the exact same catalog data with
// and without retention and require byte-identical pixels and hit geometry.
bool benchmark_discover(struct app *a) {
    if (!a->guest || !a->ui->spot.height) return false;
    const size_t bytes = (size_t)a->width * a->height * 4;
    struct area saved = area_new(bytes, false);
    if (!saved.base) return false;
    struct hit hits[LEN(a->hits)];
    int count = a->nhits;
    memcpy(hits, a->hits, count * sizeof *hits);
    memcpy(saved.base, a->overlay, bytes);
    bool ok = true;
    for (int pass = 0; pass < 2; pass++) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int i = 0; i < 12; i++) {
            if (!pass) a->ui->spot.height = 0;
            compose(a);
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) * 1e-6;
        fprintf(stderr, "Discover %ux%u %s: %.3f ms per CPU redraw\n", a->width, a->height,
                pass ? "retained" : "full", ms / 12);
        if (count != a->nhits || memcmp(hits, a->hits, count * sizeof *hits) ||
            memcmp(saved.base, a->overlay, bytes))
            ok = false;
    }
    area_free(&saved);
    return ok;
}
