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
    bool last_vivid, accent_light;
    int last_backdrop;
    float reveal; // the immersive view's colour coming through, 0 to 1
    uint32_t accent, art_accent; // this frame's accent; the one from the cover
    char accent_cover[768];
    struct {
        int left, right, height, offset, index, total, nhits;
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
#define LIME (a->ui->accent ? a->ui->accent : a->accent)
#define CONTRAST (a->controls->view.contrast)
#define GRAY (CONTRAST ? PAINT(TEXT_INK, 225) : COLOR(MUTED_INK))
#define DARK (a->controls->theme.light ? 0xffffffffu : RGBA(17, 23, 13, 255))
#define FAINT PAINT(TEXT_INK, CONTRAST ? 44 : 16)
#define EDGE PAINT(TEXT_INK, CONTRAST ? 66 : 28)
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
static void aurora(struct app *a, bool vivid) {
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
        g->last_vivid == vivid && g->last_backdrop == a->controls->view.backdrop &&
        !strcmp(g->last_cover, url))
        return;
    g->last_vivid = vivid;
    g->last_backdrop = a->controls->view.backdrop;
    // Full-window brightness, 50 by default: 0 is black, 100 twice as bright.
    const float bright = a->controls->view.backdrop / 50.f;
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
                float field[3];
                for (int k = 0; k < 3; k++) {
                    float top = lerp(rgb[0][k], rgb[1][k], fx), bottom = lerp(rgb[S][k], rgb[S + 1][k], fx);
                    field[k] = lerp(top, bottom, fy);
                }
                // Behind full-window lyrics the artwork's colour is the
                // whole backdrop: saturated, dimmed, darker at the foot.
                float grey = (field[0] + field[1] + field[2]) / 3, dim = .6f * (1 - .32f * v) * bright;
                // Pale covers still leave white lyrics room to read.
                float cap = bright <= 1 ? 84 * bright : 84 + 50 * (bright - 1);
                if (grey * dim > cap) dim = cap / grey;
                for (int k = 0; k < 3; k++) {
                    float value = vivid ? port_clamp((grey + (field[k] - grey) * 1.9f) * dim, 0, 255)
                                        : lerp(base[k], field[k], lum * 1.6f);
                    pixel |= (unsigned)(value + .5f) << (8 * k);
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
    bold |= a->controls->view.bold;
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
    if (!a->glass || a->legacy || w <= 0 || h <= 0) return;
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
static bool words_shown(const struct app *a, int w, int h);
bool compose_progress(struct app *a, int32_t region[4]) {
    if (zoom(a) != 100) return false;
    int sc = a->scale, w = a->width / sc, h = a->height / sc;
    if (w < 820 || h < 632 || a->controls->sheet != HIDDEN || a->mini) return false;
    // Each second's tick redraws the lyrics too, which is how they notice
    // the next line coming.
    if (words_shown(a, w, h) && a->have_song && lyrics_count(a)) return false;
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
static int measure(struct app *a, const char *s, const char *stop, int size);
static void ring(struct app *a, int x, int y, int w, int h, int radius, int line, uint32_t color);
static void khz(char *out, size_t n, unsigned rate) {
    if (rate % 1000)
        snprintf(out, n, "%u.%u kHz", rate / 1000, rate % 1000 / 100);
    else
        snprintf(out, n, "%u kHz", rate / 1000);
}
// The format of what is playing, shown beside the artist as Cider shows its
// quality badge: a FLAC stream's own header, mpv's reading of a local file,
// or the rate MusicKit streams Apple Music at.
static bool quality(struct app *a, char *out, size_t n) {
    const struct local *p = &a->local;
    if (!a->have_song || !a->controls->view.show_quality || a->current.video) return false;
    char rate[16];
    if (p->lossless && p->flac_rate) {
        khz(rate, sizeof rate, p->flac_rate);
        snprintf(out, n, "FLAC · %u-bit · %s", p->flac_bits, rate);
        return true;
    }
    if (a->current.path) {
        if (!*p->codec) return false;
        static const char *const whole[] = {"flac", "alac", "wavpack", "ape", "tta", "truehd", "mlp"};
        bool lossless = !strncmp(p->codec, "pcm_", 4);
        for (size_t i = 0; i < LEN(whole); i++)
            lossless |= !strcmp(p->codec, whole[i]);
        char name[24];
        size_t i = 0;
        for (const char *c = strncmp(p->codec, "pcm_", 4) ? p->codec : "pcm"; *c && i + 1 < sizeof name; c++)
            name[i++] = (char)toupper((unsigned char)*c);
        name[i] = 0;
        if (!lossless && p->kbps)
            snprintf(out, n, "%s · %u kbps", name, p->kbps);
        else if (p->rate) {
            khz(rate, sizeof rate, p->rate);
            snprintf(out, n, "%s · %s", name, rate);
        } else
            snprintf(out, n, "%s", name);
        return true;
    }
    const struct ff_state *f = firefox_state(a->ff);
    if (!a->remote || !f) return false;
    if (f->bitrate)
        snprintf(out, n, "AAC · %d kbps", f->bitrate);
    else
        snprintf(out, n, "AAC");
    return true;
}
static void deck(struct app *a, int w, int h) {
    int x = w / 2, y = h - 70, cy = y - 2;
    const struct preferences *p = &a->controls->view;
    // Floating, the bar is a pill inset from the window; docked, it runs
    // edge to edge along the foot. The controls stay where they are.
    if (p->docked_player)
        glass(a, 0, h - 104, w, 104, 0, PLAYER_FILL);
    else
        glass(a, 12, h - 104, w - 24, 92, 46 * p->player_round / 100, PLAYER_FILL);
    if (a->have_song)
        art(a, &a->current, 45, y - 16, 56, -1);
    else {
        box(a, 45, y - 16, 56, 56, 9, RGBA(255, 255, 255, 21));
        icon(a, 73, y + 12, 25, ICON_MUSIC, GRAY);
    }
    int max = x - 184 - seek_width(w) / 2;
    if (a->have_song) {
        text(a, 116, y + 8, max, 16, WHITE, a->current.name, true);
        char q[64];
        int room = max;
        if (quality(a, q, sizeof q)) {
            int qw = measure(a, q, q + strlen(q), 10) + 16;
            int aw = measure(a, a->current.artist, a->current.artist + strlen(a->current.artist), 13);
            // A little slack: the label never squeezes a name that fits.
            int at = 116 + (aw + 6 < max - qw - 8 ? aw + 6 : max - qw - 8) + 8;
            if (qw + 40 <= max) {
                room = at - 8 - 116;
                ring(a, at, y + 16, qw, 17, 8, 1, PAINT(TEXT_INK, 70));
                text(a, at + 8, y + 28, qw - 12, 10, GRAY, q, false);
            }
        }
        text(a, 116, y + 28, room, 13, GRAY, a->current.artist, false);
    } else
        text(a, 116, y + 18, max, 15, GRAY, "Not playing", false);
    if (a->have_song) reg(a, 42, y - 16, max + 78, 56, COMMAND, CMD_DETAILS);
    struct motion *m = a->motion;
    float down = m && motion_same(m->down, PLAY, 0, x, cy) ? m->pressure : 0;
    float hot = m && motion_same(m->hot, PLAY, 0, x, cy) ? m->hover : 0;
    // With nothing to play, the transport rests in grey rather than
    // inviting a press that does nothing.
    bool idle = !a->have_song && !a->pending && !a->tabs[QUEUE].n;
    knob(a, x, cy, 46 + 2 * (int)lroundf(hot - 3 * down), idle ? PAINT(TEXT_INK, 46) : LIME);
    icon(a, x, cy, 23 - (int)lroundf(3 * down), a->playing ? ICON_PAUSE : ICON_PLAY, idle ? GRAY : DARK);
    reg(a, x - 23, cy - 23, 46, 46, PLAY, 0);
    tool(a, x - 102, cy, ICON_SHUFFLE, a->shuffle ? LIME : GRAY, SHUFFLE, 0);
    tool(a, x - 52, cy, ICON_PREVIOUS, idle ? GRAY : WHITE, PREV, 0);
    tool(a, x + 52, cy, ICON_NEXT, idle ? GRAY : WHITE, NEXT, 0);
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
    "Queue",  "Playlists", "Discover",      "Music videos", "Smart playlists", "Preferences",
    "Album"};
static void highlight(struct app *a, int x, int y, int w, int h, int radius, uint32_t fill) {
    box(a, x, y, w, h, radius, fill);
    glint(a, x, y, w, h, radius, 96);
}
// The window reads like a desktop music library: a full-height sidebar for
// places, a slim toolbar, the page, and an optional lyrics column docked on
// the right. Measurements follow common desktop players: a 212-236 px
// sidebar, 32-38 px rows and a toolbar 78 px deep.
enum { BAR = 78 };
static int side_width(const struct app *a, int w) {
    return a->controls->view.compact_side ? 72 : w >= 1180 ? 236 : 212;
}
static int words_width(int w) { return clamp(w * 27 / 100, 300, 420); }
static bool words_shown(const struct app *a, int w, int h) {
    const struct preferences *p = &a->controls->view;
    if (p->hide_empty && (!a->have_song || !lyrics_count(a))) return false;
    return p->lyrics && !a->mini && w >= 800 && h >= 560;
}
// Lyric sizes from Preferences, in percent of the column's own.
static int lyric_scale(const struct app *a, int size) {
    static const int scale[] = {85, 100, 118, 136};
    return size * scale[clamp(a->controls->view.lyric_size, 0, 3)] / 100;
}
// The page sits between the sidebar and the lyrics. When the window is too
// narrow to give the page 480 px, the lyrics float over it instead.
static bool columns(const struct app *a, int w, int h, int *x, int *end) {
    *x = a->hide_side ? 30 : 40 + side_width(a, w);
    *end = w - 30;
    if (!words_shown(a, w, h)) return false;
    int edge = w - 36 - words_width(w);
    if (edge - *x < 480) return false;
    *end = edge;
    return true;
}
// An antialiased outline of a rounded box, `line` px wide inside its edge.
struct ring_job {
    uint32_t *origin;
    size_t pitch;
    int w, h, start;
    float radius, line;
    uint32_t color;
};
static void ring_rows(void *ctx, int from, int to) {
    const struct ring_job *r = ctx;
    float hw = r->w * .5f, hh = r->h * .5f, rad = r->radius;
    for (int j = r->start + from; j < r->start + to; j++) {
        uint32_t *row = r->origin + (size_t)j * r->pitch;
        float qy = fabsf(j + .5f - hh) - (hh - rad);
        // Rows clear of the top and bottom only touch the rounded ends.
        bool middle = qy < -r->line - 1;
        int reach = (int)ceilf(rad + 1);
        for (int i = 0; i < r->w; i++) {
            if (middle && i == reach && r->w - reach > i) i = r->w - reach;
            float qx = fabsf(i + .5f - hw) - (hw - rad);
            float out = hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - rad;
            float cover = fminf(.5f - out, out + r->line + .5f);
            if (cover <= 0) continue;
            over(&row[i], r->color, cover >= 1 ? 255 : (int)(cover * 255));
        }
    }
}
static void ring(struct app *a, int x, int y, int w, int h, int radius, int line, uint32_t color) {
    int left = pixels(a, x), top = pixels(a, y);
    w = pixels(a, x + w) - left;
    h = pixels(a, y + h) - top;
    int start = a->ui->clip_bottom ? pixels(a, a->ui->clip_top) : 0;
    int end = a->ui->clip_bottom ? pixels(a, a->ui->clip_bottom) : (int)a->height;
    if (end > (int)a->height) end = (int)a->height;
    start = clamp(start - top, 0, h);
    end = clamp(end - top, 0, h);
    if (start >= end || left < 0 || left + w > (int)a->width || top < 0 || w <= 0) return;
    struct ring_job job = {a->overlay + (ptrdiff_t)top * a->width + left, a->width, w, h, start,
                           (float)clamp(pixels(a, radius), 0, (w < h ? w : h) / 2), (float)pixels(a, line), color};
    record(a, ring_rows, &job, sizeof job, top + start, end - start);
}
// Width of text as text() draws it, in device pixels.
static int measure(struct app *a, const char *s, const char *stop, int size) {
    bool bold = a->controls->view.bold;
    int pen = 0;
    while (s < stop && *s) {
        unsigned c = codepoint(&s);
        if (c < 32) continue;
        const struct glyph *gl = glyph(a, c, size, bold, -1);
        if (!gl) break;
        if (!gl->missing) pen += gl->advance;
    }
    return pen;
}
// A round field, as Cider draws its search: a hairline edge at rest, and
// while typing an accent ring around the whole field, a caret after the
// words and a button that clears them. A long query keeps its end in view.
static void search(struct app *a, int l, int y, int width, bool chrome) {
    if (chrome && a->glass)
        glass(a, l, y, width, 36, 18, PANEL_FILL);
    else
        box(a, l, y, width, 36, 18, PAINT(TEXT_INK, chrome ? 30 : a->glass ? 13 : 18));
    bool typing = a->typing, words = *a->query;
    if (typing)
        ring(a, l - 2, y - 2, width + 4, 40, 20, 2, (LIME & 0xffffffu) | 200u << 24);
    else
        ring(a, l, y, width, 36, 18, 1, PAINT(TEXT_INK, CONTRAST ? 70 : 34));
    icon(a, l + 20, y + 18, 16, ICON_SEARCH, typing ? WHITE : GRAY);
    reg(a, l, y, width, 36, FOCUS, 1);
    if (width <= 75) return;
    bool hint = width > 176 && !typing && !words;
    int room = width - 37 - (words ? 40 : hint ? 96 : 16);
    if (!words) {
        text(a, l + 37, y + 23, room, 14, GRAY, a->page == VIDEOS ? "Search videos" : "Search", false);
        if (hint) text(a, l + width - 54, y + 23, 46, 12, GRAY, keys_label(&a->controls->keys, CMD_FIND), false);
    } else {
        int device = pixels(a, 14), fit = pixels(a, room - 4);
        const char *shown = a->query, *end = shown + strlen(shown);
        if (typing)
            while (*shown && measure(a, shown, end, device) > fit) {
                shown++;
                while ((*shown & 0xc0) == 0x80) shown++;
            }
        text(a, l + 37, y + 23, room, 14, WHITE, shown, false);
        if (typing) {
            int used = measure(a, shown, end, device);
            int caret = l + 37 + (used * 100 + pixels(a, 100) / 2) / pixels(a, 100) + 1;
            if (caret < l + 37 + room) box(a, caret, y + 9, 2, 18, 1, LIME);
        }
        // Clear: a round button on the right.
        int cx = l + width - 22;
        feedback(a, CLEAR_SEARCH, 0, cx - 13, y + 5, 26, 26, 13);
        icon(a, cx, y + 18, 12, ICON_CLOSE, typing ? WHITE : GRAY);
        reg(a, cx - 15, y + 3, 30, 30, CLEAR_SEARCH, 0);
    }
}
// A place in the sidebar. The selection is a solid accent pill that glides
// between rows; its icon and label turn to the ink that reads on the accent
// once the pill has arrived.
static void side(struct app *a, int x, int width, int y, int h, enum icon_id glyph, const char *name,
                 enum action op, int arg, bool active) {
    int rh = h - 2, r = a->glass ? clamp(12 * a->roundness / 50, 4, rh / 2) : 8;
    bool lit = false;
    if (active) {
        int at = a->motion ? (int)lroundf(motion_glide(a->motion, &a->motion->side, y)) : y;
        highlight(a, x, at, width, rh, r, LIME);
        lit = abs(at - y) < rh / 2;
    } else
        feedback(a, op, arg, x, y, width, rh, r);
    int center = y + rh / 2;
    icon(a, x + 19, center, 18, glyph, lit ? DARK : LIME);
    text(a, x + 38, center + 5, width - 46, 14, lit ? DARK : WHITE, name, false);
    reg(a, x, y, width, rh, op, arg);
}
static int section(struct app *a, int x, int y, int width, const char *label) {
    text(a, x + 8, y + 13, width - 16, 12, GRAY, label, true);
    return y + 21;
}
// Close, minimise and maximise, from the left: Cider's window controls on
// the left. Returns the width they take.
static int window_buttons(struct app *a, int x, int cy) {
    tool(a, x + 15, cy, ICON_CLOSE, GRAY, QUIT, 0);
    feedback(a, MINIMIZE, 0, x + 31, cy - 16, 30, 32, 15);
    box(a, x + 40, cy, 13, 2, 0, GRAY);
    reg(a, x + 31, cy - 16, 30, 32, MINIMIZE, 0);
    tool(a, x + 77, cy, ICON_MINI, GRAY, MAXIMIZE, 0);
    return 96;
}
static bool controls_left(const struct app *a) { return !a->decorated && a->controls->view.controls_left; }
// A playlist's artwork, or the list icon until it has any.
static void playlist_mark(struct app *a, int index, int cx, int cy, int size, bool lit) {
    struct song art = {0};
    COPY(art.art, playlist_art(a, index));
    struct art *im = *art.art && !a->controls->view.plain_playlists ? cover(a, &art) : NULL;
    if (im)
        tile(a, cx - size / 2, cy - size / 2, size, size, clamp(size / 5, 4, 8), 0, im->pixels, COVER, 0);
    else
        icon(a, cx, cy, 18, ICON_LIST, lit ? DARK : LIME);
}
// A sidebar row with a playlist's artwork in place of an icon.
static void playlist_row(struct app *a, int x, int width, int y, int h, int index, bool active) {
    int rh = h - 2, r = a->glass ? clamp(12 * a->roundness / 50, 4, rh / 2) : 8;
    bool lit = false;
    if (active) {
        int at = a->motion ? (int)lroundf(motion_glide(a->motion, &a->motion->side, y)) : y;
        highlight(a, x, at, width, rh, r, LIME);
        lit = abs(at - y) < rh / 2;
    } else
        feedback(a, SHOW_PLAYLIST, index, x, y, width, rh, r);
    playlist_mark(a, index, x + 19, y + rh / 2, rh - 10, lit);
    text(a, x + 38, y + rh / 2 + 5, width - 46, 14, lit ? DARK : WHITE, playlist_name(a, index), false);
    reg(a, x, y, width, rh, SHOW_PLAYLIST, index);
}
// The compact sidebar: icons only, in a narrow glass column.
static void side_icon(struct app *a, int cx, int y, int h, enum icon_id glyph, enum action op, int arg,
                      bool active, int playlist) {
    int size = h - 4, x = cx - size / 2;
    bool lit = false;
    if (active) {
        int at = a->motion ? (int)lroundf(motion_glide(a->motion, &a->motion->side, y)) : y;
        highlight(a, x, at, size, size, size / 3, LIME);
        lit = abs(at - y) < size / 2;
    } else
        feedback(a, op, arg, x, y, size, size, size / 3);
    if (playlist >= 0)
        playlist_mark(a, playlist, cx, y + size / 2, size - 12, lit);
    else
        icon(a, cx, y + size / 2, 18, glyph, lit ? DARK : WHITE);
    reg(a, x, y, size, size, op, arg);
}
static void compact_sidebar(struct app *a, int h) {
    int sw = side_width(a, 0), bottom = h - 112, cx = 12 + sw / 2;
    glass(a, 12, 12, sw, bottom - 12, 27, SIDE_FILL);
    // Search opens as a round button.
    bool searching = a->page == SEARCH;
    feedback(a, FOCUS, 1, cx - 20, 24, 40, 40, 20);
    box(a, cx - 20, 24, 40, 40, 20, searching ? LIME : PAINT(TEXT_INK, 18));
    icon(a, cx, 44, 17, ICON_SEARCH, searching ? DARK : WHITE);
    reg(a, cx - 20, 24, 40, 40, FOCUS, 1);
    static const enum page places[] = {DISCOVER, TOP, RADIO, VIDEOS, LIBRARY, FAVORITES, HISTORY, FILES};
    static const enum icon_id glyphs[] = {ICON_COMPASS, ICON_CHART, ICON_RADIO,   ICON_VIDEO,
                                          ICON_MUSIC,   ICON_HEART, ICON_HISTORY, ICON_DOWNLOAD};
    int gap = clamp(40 + (h - 640) / 40, 40, 46), y = 76, foot = bottom - 100;
    bool placed = false;
    unsigned hidden = a->controls->view.hidden_places;
    for (int i = 0; i < 8; i++) {
        if (hidden >> i & 1) continue;
        if (i >= 4 && (hidden & 15) != 15 && (hidden >> 4 & ((1u << (i - 4)) - 1)) == (1u << (i - 4)) - 1) {
            box(a, cx - 14, y + 4, 28, 1, 0, FAINT);
            y += 10;
        }
        bool active = a->page == places[i];
        placed |= active;
        side_icon(a, cx, y, gap, glyphs[i], TAB, places[i], active, -1);
        y += gap;
    }
    box(a, cx - 14, y + 4, 28, 1, 0, FAINT);
    y += 10;
    for (int i = 0; i < playlist_count(a) && y + gap <= foot; i++, y += gap) {
        bool active = a->page == PLAYLISTS && playlist_active(a) == i;
        placed |= active;
        side_icon(a, cx, y, gap, ICON_LIST, SHOW_PLAYLIST, i, active, i);
    }
    if (y + gap <= foot) side_icon(a, cx, y, gap, ICON_PLUS, COMMAND, CMD_ADD, false, -1);
    // The account and preferences at the foot.
    const struct ff_state *f = firefox_state(a->ff);
    bool authorized = f && f->authorized;
    int fy = bottom - 92;
    feedback(a, LOGIN, 0, cx - 20, fy, 40, 40, 20);
    box(a, cx - 16, fy + 4, 32, 32, 16, authorized ? LIME : PAINT(TEXT_INK, 30));
    icon(a, cx, fy + 20, 17, ICON_USER, authorized ? DARK : a->offline ? GRAY : WHITE);
    reg(a, cx - 20, fy, 40, 40, LOGIN, 0);
    placed |= a->page == PREFS_PAGE;
    tool(a, cx, bottom - 30, ICON_SETTINGS, a->page == PREFS_PAGE ? LIME : WHITE, PREFERENCES, 0);
    if (a->motion && !placed) a->motion->side.set = false;
}
static void sidebar(struct app *a, int w, int h) {
    if (a->controls->view.compact_side) {
        compact_sidebar(a, h);
        return;
    }
    int sw = side_width(a, w), bottom = h - 112, left = 24, width = sw - 24;
    glass(a, 12, 12, sw, bottom - 12, 27, SIDE_FILL);
    // With the window controls on the left, they take the sidebar's top.
    int shift = 0;
    if (controls_left(a)) {
        window_buttons(a, left - 4, 38);
        shift = 42;
    }
    search(a, left, 24 + shift, width, false);
    int gap = clamp(32 + (h - 640) / 40, 32, 38);
    static const enum page places[] = {DISCOVER, TOP, RADIO, VIDEOS, LIBRARY, FAVORITES, HISTORY, FILES};
    static const enum icon_id glyphs[] = {ICON_COMPASS, ICON_CHART, ICON_RADIO,   ICON_VIDEO,
                                          ICON_MUSIC,   ICON_HEART, ICON_HISTORY, ICON_DOWNLOAD};
    static const char *const labels[] = {"Discover",      "Top 50",         "Radio",   "Videos",
                                         "Apple Library", "Pear favorites", "History", "Downloads"};
    bool placed = false;
    int y = 72 + shift;
    unsigned hidden = a->controls->view.hidden_places;
    for (int i = 0; i < 8; i++) {
        if (hidden >> i & 1) continue;
        // A group's heading shows above its first shown item.
        unsigned group = hidden >> (i & ~3) & 15, earlier = (1u << (i % 4)) - 1;
        if ((group & earlier) == earlier)
            y = section(a, left, y + (y > 72 + shift ? 8 : 0), width, i < 4 ? "Apple Music" : "Library");
        bool active = a->page == places[i];
        placed |= active;
        side(a, left, width, y, gap, glyphs[i], labels[i], TAB, places[i], active);
        y += gap;
    }
    int foot = bottom - 54;
    y = section(a, left, y + 8, width, "Playlists");
    reg(a, left, y - 21, width - 40, 21, PLAYLIST_LIST, 0);
    tool(a, left + width - 16, y - 12, ICON_PLUS, GRAY, COMMAND, CMD_ADD);
    if (playlist_count(a)) {
        for (int i = 0; i < playlist_count(a) && y + gap <= foot; i++, y += gap) {
            bool active = a->page == PLAYLISTS && playlist_active(a) == i;
            placed |= active;
            playlist_row(a, left, width, y, gap, i, active);
        }
    } else if (y + gap <= foot)
        side(a, left, width, y, gap, ICON_PLUS, "New playlist", COMMAND, CMD_ADD, false);
    // The account, the store region and preferences live at the foot.
    const struct ff_state *f = firefox_state(a->ff);
    bool authorized = f && f->authorized;
    int fy = bottom - 50;
    feedback(a, LOGIN, 0, left, fy, width - 86, 40, 20);
    box(a, left + 4, fy + 4, 32, 32, 16, authorized ? LIME : PAINT(TEXT_INK, 30));
    icon(a, left + 20, fy + 20, 17, ICON_USER, authorized ? DARK : a->offline ? GRAY : WHITE);
    text(a, left + 45, fy + 25, width - 135, 14, WHITE,
         a->offline ? "Offline" : authorized ? "Account" : "Sign in", true);
    reg(a, left, fy, width - 86, 40, LOGIN, 0);
    char market[] = {(char)toupper(a->market[0]), (char)toupper(a->market[1]), 0};
    int mx = left + width - 82;
    feedback(a, MARKET, 0, mx, fy + 4, 48, 32, 16);
    icon(a, mx + 14, fy + 20, 15, ICON_GLOBE, GRAY);
    text(a, mx + 25, fy + 25, 22, 12, GRAY, market, true);
    reg(a, mx, fy + 4, 48, 32, MARKET, 0);
    placed |= a->page == PREFS_PAGE;
    tool(a, left + width - 16, fy + 20, ICON_SETTINGS, a->page == PREFS_PAGE ? LIME : WHITE, PREFERENCES, 0);
    if (a->motion && !placed) a->motion->side.set = false;
}
// A row of round controls on one glass capsule.
enum { PLAIN, LIT, DIM };
struct control {
    enum icon_id icon;
    enum action op;
    int arg, state;
};
static int capsule(struct app *a, int x, int y, const struct control *c, int n) {
    int width = n * 36 + 8;
    if (a->glass)
        glass(a, x, y, width, 37, 19, PANEL_FILL);
    else
        box(a, x, y, width, 37, 19, PAINT(TEXT_INK, 30));
    for (int i = 0; i < n; i++)
        tool(a, x + 22 + 36 * i, y + 18, c[i].icon,
             c[i].state == LIT ? LIME : c[i].state == DIM ? GRAY : WHITE, c[i].op, c[i].arg);
    return width;
}
static void toolbar(struct app *a, int w, int x) {
    reg(a, 0, 0, w, 76, TITLEBAR, 0);
    struct controls *c = a->controls;
    int l = a->hide_side || a->mini ? 30 : x;
    // Window controls on the left sit in the sidebar when it has room;
    // otherwise they lead the toolbar.
    bool left_buttons = controls_left(a);
    if (left_buttons && (a->hide_side || a->mini || a->controls->view.compact_side)) l += window_buttons(a, l - 4, 38);
    // The arrows dim at either end of the history.
    struct control nav[] = {{ICON_LIST, COMMAND, CMD_SIDE, PLAIN},
                            {ICON_LEFT, NAV_BACK, 0, c->nav ? PLAIN : DIM},
                            {ICON_RIGHT, NAV_NEXT, 0, c->nav < c->last ? PLAIN : DIM}};
    int used = capsule(a, l, 20, nav, 3);
    int right = a->decorated || left_buttons ? w - 30 : w - 128;
    struct control tools[7];
    int n = 0;
    tools[n++] = (struct control){ICON_MUSIC, COMMAND, CMD_LYRICS, c->view.lyrics ? LIT : PLAIN};
    tools[n++] = (struct control){ICON_QUEUE, TAB, QUEUE, a->page == QUEUE ? LIT : PLAIN};
    tools[n++] = (struct control){ICON_SOUND, TOOLS, 0, PLAIN};
    tools[n++] = (struct control){ICON_COMMAND, COMMANDS, 0, PLAIN};
    if (a->hide_side || a->mini) {
        tools[n++] = (struct control){ICON_USER, LOGIN, 0, a->offline ? DIM : PLAIN};
        tools[n++] = (struct control){ICON_SETTINGS, PREFERENCES, 0, a->page == PREFS_PAGE ? LIT : PLAIN};
    }
    int width = n * 36 + 8;
    capsule(a, right - width, 20, tools, n);
    if (a->hide_side || a->mini) {
        int s = l + used + 12, room = right - width - 12 - s;
        if (room >= 36) search(a, s, 20, clamp(room, 36, 300), true);
    }
    if (!a->decorated && !left_buttons) {
        int edge = w - 32;
        tool(a, edge, 38, ICON_CLOSE, GRAY, QUIT, 0);
        tool(a, edge - 31, 38, ICON_MINI, GRAY, MAXIMIZE, 0);
        box(a, edge - 69, 38, 13, 2, 0, GRAY);
        reg(a, edge - 77, 22, 30, 32, MINIMIZE, 0);
    }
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
// Columns of a song list, shared by its rows and their titles. Wide lists
// make room for the album when the songs name one.
struct track_cols {
    int title, artist, album, time;
    bool timed;
};
static struct track_cols track_cols(const struct list *l, int x, int end) {
    int w = end - x;
    bool album = false, timed = false;
    // One album's own tracks need no Album column.
    for (int i = 0; i < l->n && !(album && timed); i++) {
        album |= *l->songs[i].album && strcmp(l->songs[i].album, l->songs[0].album);
        timed |= l->songs[i].duration > 0 || !strncmp(l->songs[i].id, "ra.", 3);
    }
    if (album && w >= 760)
        return (struct track_cols){x + 98, x + w * 42 / 100, x + w * 66 / 100, end - 150, timed};
    return (struct track_cols){x + 98, x + w * 54 / 100, 0, end - 150, timed};
}
static void column_titles(struct app *a, int x, int end, int y) {
    struct track_cols c = track_cols(&a->tabs[a->page], x, end);
    text(a, x + 22, y + 18, 20, 12, GRAY, "#", true);
    text(a, c.title, y + 18, c.artist - c.title - 11, 12, GRAY, "Title", true);
    text(a, c.artist, y + 18, 90, 12, GRAY, "Artist", true);
    if (c.album) text(a, c.album, y + 18, 90, 12, GRAY, "Album", true);
    if (c.timed) text(a, c.time, y + 18, 60, 12, GRAY, "Time", true);
    box(a, x - 7, y + 27, end - x + 14, 1, 0, FAINT);
}
static void draw_rows(struct app *a, int x, int end, int start, int first, int count) {
    const struct list *l = &a->tabs[a->page];
    int w = end - x;
    struct track_cols c = track_cols(l, x, end);
    for (int i = 0; i < count && i + first < l->n; i++) {
        bool compact = a->controls->view.compact;
        int idx = i + first, y = start + i * (compact ? 48 : 60);
        const struct song *s = l->songs + idx;
        bool active = a->have_song && (a->page == QUEUE ? idx == a->queue_index
                                                        : ((s->path && s->path == a->current.path) ||
                                                           (*s->id && !strcmp(s->id, a->current.id))));
        if (idx == l->selected || active)
            box(a, x - 7, y - (compact ? 1 : 6), w + 14, compact ? 46 : 56, 14,
                active ? (LIME & 0xffffffu) | 30u << 24 : FAINT);
        feedback(a, ROW, idx, x - 7, y - (compact ? 1 : 6), w + 14, compact ? 46 : 56, 14);
        char num[16], duration[16] = "";
        snprintf(num, sizeof num, "%d", idx + 1);
        text(a, x + 30 - 8 * (int)strlen(num), y + 27, 32, 13, active ? LIME : GRAY, num, false);
        art(a, s, x + 38, y, 44, idx);
        text(a, c.title, y + 28, c.artist - c.title - 11, 16, active ? LIME : WHITE, s->name, true);
        text(a, c.artist, y + 27, (c.album ? c.album - 16 : c.time - 7) - c.artist, 14, GRAY, s->artist, false);
        if (c.album) text(a, c.album, y + 27, c.time - 16 - c.album, 14, GRAY, s->album, false);
        reg(a, x - 7, y - (compact ? 1 : 6), w + 14, compact ? 46 : 56, ROW, idx);
        if (s->duration > 0)
            stamp(duration, s->duration);
        else if (!strncmp(s->id, "ra.", 3))
            COPY(duration, "Live");
        text(a, c.time, y + 27, 53, 13, GRAY, duration, false);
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
        g->spot.right = end;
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
    int heading_px = a->controls->view.small_titles ? 26 : 32;
    text(a, x, y, w - 150, heading_px, WHITE,
         (int)strlen(title) * heading_px * 9 / 16 <= w - 150 ? title : "Top songs", true);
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
        text(a, x, more + remaining, w, a->controls->view.small_titles ? 24 : 30, WHITE, "Also in the Top 50",
             true);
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
// Lyrics, drawn as a column the eye can follow: big bold lines, the sung
// line lit from the left as it plays, the rest dimmed, and the column
// springing so the current line rests a third of the way down.
// Measurements follow popular lyric views: 7% of the column for the type,
// 45-51% opacity for lines out of play, a 1.05 lift for the current line,
// a feathered edge of 0.9 em on the fill, and 16-64 px fades at both ends.
struct sweep_job {
    uint32_t *overlay;
    const unsigned char *bits;
    size_t pitch;
    int x, y, width, i0, i1, first;
    int lit, edge, bright, dim; // columns from the glyph's left; alphas
    int fade[4];                // rows: fade in over [0,1], out over [2,3]
    uint32_t color;
};
static void sweep_rows(void *ctx, int from, int to) {
    const struct sweep_job *m = ctx;
    for (int j = m->first + from; j < m->first + to; j++) {
        int y = m->y + j, v = 256;
        if (y < m->fade[1]) v = y <= m->fade[0] ? 0 : (y - m->fade[0]) * 256 / (m->fade[1] - m->fade[0]);
        if (y > m->fade[2]) {
            int out = y >= m->fade[3] ? 0 : (m->fade[3] - y) * 256 / (m->fade[3] - m->fade[2]);
            if (out < v) v = out;
        }
        if (!v) continue;
        uint32_t *row = m->overlay + (size_t)y * m->pitch + m->x;
        const unsigned char *src = m->bits + (size_t)j * m->width;
        for (int i = m->i0; i < m->i1; i++) {
            if (!src[i]) continue;
            int t = i - m->lit;
            int alpha = t <= 0           ? m->bright
                        : t >= m->edge   ? m->dim
                                         : m->bright + (m->dim - m->bright) * t / m->edge;
            over(&row[i], (m->color & 0xffffffu) | (uint32_t)(alpha * v >> 8) << 24, src[i]);
        }
    }
}
// Advance of [s, stop) at a device font size, as text() lays it out.
static int advance(struct app *a, const char *s, const char *stop, int size) {
    int pen = 0;
    while (s < stop && *s) {
        unsigned c = codepoint(&s);
        if (c < 32) continue;
        const struct glyph *gl = glyph(a, c, size, true, -1);
        if (!gl) break;
        if (!gl->missing) pen += gl->advance;
    }
    return pen;
}
struct sweep {
    int lit, edge, bright, dim, fade[4];
    uint32_t color;
};
// One row of a lyric in device pixels, lit up to `lit` px from its start.
static void sweep_text(struct app *a, int left, int baseline, const char *s, const char *stop, int size,
                       const struct sweep *k) {
    struct graphics *g = a->ui;
    int top = pixels(a, g->clip_top), bottom = g->clip_bottom ? pixels(a, g->clip_bottom) : (int)a->height;
    if (bottom > (int)a->height) bottom = (int)a->height;
    int pen = left;
    while (s < stop && *s) {
        unsigned c = codepoint(&s);
        if (c < 32) continue;
        const struct glyph *gl = glyph(a, c, size, true, -1);
        if (!gl) break;
        if (gl->missing) continue;
        int x0 = pen + gl->left, y0 = baseline - gl->top;
        int i0 = x0 < 0 ? -x0 : 0, i1 = gl->width;
        if (x0 + i1 > (int)a->width) i1 = (int)a->width - x0;
        int j0 = top - y0 > 0 ? top - y0 : 0, j1 = bottom - y0 < gl->rows ? bottom - y0 : gl->rows;
        if (i0 < i1 && j0 < j1) {
            struct sweep_job m = {a->overlay, g->glyphs->pixels + gl->offset, a->width, x0, y0, gl->width,
                                  i0, i1, j0, k->lit - (pen - left) - gl->left, k->edge, k->bright,
                                  k->dim, {k->fade[0], k->fade[1], k->fade[2], k->fade[3]}, k->color};
            record(a, sweep_rows, &m, sizeof m, y0 + j0, j1 - j0);
        }
        pen += gl->advance;
    }
}
enum { VERSES = 1024, VERSE_ROWS = 4096, ROW_LIMIT = 6, LAID = 8192 };
struct verse {
    int row, rows, height, top;  // first row, row count, layout height, offset in the column
    int bg_row, bg_rows, bg_top; // background vocal rows and their offset in the verse
    int word, words;             // its laid-out words
    int start, end;              // ms it is sung, or its rest lasts
    short lyric;                 // index into the lyrics, -1 for the opening dots
    bool dots, after, opposite, credit;
};
// A word or syllable in its row: x and width in device pixels from the
// row's start, sung from ms to end. from and to span its whole word.
struct laid {
    const char *s, *e;
    int row, x, width;
    int ms, end, from, to;
    bool bg, space, letters;
};
static struct {
    uint64_t key;
    int count, verses, laid;
    struct verse verse[VERSES + 2];
    const char *row[VERSE_ROWS], *row_end[VERSE_ROWS];
    int row_width[VERSE_ROWS];
    struct laid word[LAID];
} lay;
static bool blank(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return !*s;
}
static double verse_end(const struct app *a, int i) {
    double next = lyrics_time(a, i + 1);
    return next > 0 ? next : a->duration > 0 ? a->duration : lyrics_time(a, i) + 4;
}
// Wraps text into rows no wider than width and returns how many it took.
static int wrap_rows(struct app *a, const char *s, int width, int size, int *rows) {
    int count = 0;
    while (*s == ' ') s++;
    while (*s && count < ROW_LIMIT && *rows < VERSE_ROWS) {
        const char *fit = NULL, *q = s;
        for (;;) {
            const char *end = q;
            while (*end && *end != ' ') end++;
            if (fit && advance(a, s, end, size) > width) break;
            fit = end;
            while (*end == ' ') end++;
            if (!*end) break;
            q = end;
        }
        lay.row[*rows] = s;
        lay.row_end[*rows] = fit;
        lay.row_width[*rows] = advance(a, s, fit, size);
        (*rows)++;
        count++;
        s = fit;
        while (*s == ' ') s++;
    }
    return count;
}
// Places [p, q) in the row that holds p.
static bool place(int first, int count, const char *p, const char *q, struct laid *d) {
    for (int r = first; r < first + count; r++)
        if (p >= lay.row[r] && p < lay.row_end[r]) {
            if (q > lay.row_end[r]) q = lay.row_end[r];
            *d = (struct laid){.s = p, .e = q, .row = r};
            return true;
        }
    return false;
}
static int glyphs(const char *s, const char *e) {
    int n = 0;
    for (; s < e; s++) n += (*s & 0xc0) != 0x80;
    return n;
}
// Lays out the words of a line or of its background vocals. Lines timed
// only as a whole share their length between words by size, so the words
// still light one after another.
static void lay_words(struct app *a, int index, bool bg, const char *text, int first, int rows, int size, int start,
                      int end) {
    int begin = lay.laid;
    const struct lyric_word *w;
    int n = lyrics_words(a, index, bg, &w);
    size_t len = strlen(text);
    for (int k = 0; k < n && lay.laid < LAID; k++) {
        struct laid *d = &lay.word[lay.laid];
        if ((size_t)w[k].at + w[k].len > len ||
            !place(first, rows, text + w[k].at, text + w[k].at + w[k].len, d))
            continue;
        d->ms = w[k].ms;
        d->end = w[k].end > w[k].ms ? w[k].end : w[k].ms + 1;
        d->space = w[k].space;
        lay.laid++;
    }
    if (lay.laid == begin) {
        int weight = 0;
        for (int r = first; r < first + rows; r++)
            for (const char *p = lay.row[r]; p < lay.row_end[r]; p++) weight += *p == ' ' ? 2 : (*p & 0xc0) != 0x80;
        int at = 0;
        for (int r = first; r < first + rows && lay.laid < LAID; r++)
            for (const char *p = lay.row[r]; p < lay.row_end[r] && lay.laid < LAID;) {
                const char *q = p;
                while (q < lay.row_end[r] && *q != ' ') q++;
                struct laid *d = &lay.word[lay.laid++];
                *d = (struct laid){.s = p, .e = q, .row = r, .space = true};
                int share = glyphs(p, q) + 2;
                d->ms = start + (int)((int64_t)(end - start) * at / (weight ? weight : 1));
                at += share;
                d->end = start + (int)((int64_t)(end - start) * at / (weight ? weight : 1));
                p = q;
                while (p < lay.row_end[r] && *p == ' ') p++;
            }
    }
    // Text between timed pieces, such as punctuation, joins the piece
    // before it; anything before the first joins the first.
    for (int k = begin; k < lay.laid; k++) {
        struct laid *d = &lay.word[k];
        bool next = k + 1 < lay.laid && lay.word[k + 1].row == d->row;
        const char *stop = next ? lay.word[k + 1].s : lay.row_end[d->row];
        const char *e = stop;
        while (e > d->e && e[-1] == ' ') e--;
        if (e > d->e) d->e = e;
        if (k == begin || lay.word[k - 1].row != d->row) d->s = lay.row[d->row];
        d->x = advance(a, lay.row[d->row], d->s, size);
        d->width = advance(a, d->s, d->e, size);
        d->bg = bg;
    }
    // Pieces up to one followed by a space make a word, which rises as one.
    // A long held word on its own lights letter by letter.
    for (int k = begin; k < lay.laid;) {
        int j = k;
        while (j + 1 < lay.laid && !lay.word[j].space && lay.word[j + 1].row == lay.word[j].row) j++;
        int from = lay.word[k].ms, to = lay.word[j].end;
        for (int i = k; i <= j; i++) {
            lay.word[i].from = from;
            lay.word[i].to = to;
            lay.word[i].letters = k == j && to - from >= 1000 && glyphs(lay.word[i].s, lay.word[i].e) <= 12;
        }
        k = j + 1;
    }
}
// Wrap every line once per change of lyrics, width or size; drawing then
// only walks the rows in view.
static void lay_out(struct app *a, int width, int size, int line, int gap) {
    int n = lyrics_count(a);
    const char *credit = lyrics_credit(a);
    uint64_t key = 1469598103934665603ull ^ (uint64_t)n;
    key = (key ^ (uint64_t)width) * 1099511628211ull;
    key = (key ^ (uint64_t)size) * 1099511628211ull;
    key = (key ^ (uint64_t)(int)a->duration) * 1099511628211ull;
    for (int i = 0; i < n; i++) {
        const struct lyric_word *w;
        int words = lyrics_words(a, i, false, &w);
        key = (key ^ (uint64_t)(int64_t)(lyrics_time(a, i) * 1000)) * 1099511628211ull;
        key = (key ^ (uint64_t)(uintptr_t)w ^ (uint64_t)words) * 1099511628211ull;
        for (const char *p = lyrics_text(a, i); *p; p++) key = (key ^ (unsigned char)*p) * 1099511628211ull;
        for (const char *p = lyrics_background(a, i); *p; p++) key = (key ^ (unsigned char)*p) * 1099511628211ull;
    }
    for (const char *p = credit; *p; p++) key = (key ^ (unsigned char)*p) * 1099511628211ull;
    if (key == lay.key && lay.count == n) return;
    lay.key = key;
    lay.count = n;
    lay.verses = lay.laid = 0;
    int rows = 0, top = 0;
    int small = size * 62 / 100, small_line = line * 62 / 100, small_gap = gap / 4;
    bool timed = n && lyrics_time(a, 0) >= 0;
    // A long instrumental opening gets the waiting dots, as a gap does.
    if (timed && lyrics_time(a, 0) >= 3) {
        lay.verse[lay.verses++] =
            (struct verse){.height = line, .lyric = -1, .dots = true, .end = (int)(lyrics_time(a, 0) * 1000)};
        top += line + gap;
    }
    for (int i = 0; i < n && lay.verses < VERSES; i++) {
        const char *s = lyrics_text(a, i);
        struct verse *v = &lay.verse[lay.verses];
        *v = (struct verse){.row = rows, .top = top, .lyric = (short)i, .word = lay.laid};
        v->start = (int)lround(lyrics_time(a, i) * 1000);
        if (blank(s)) {
            // Short breaks collapse. Longer ones wait with dots.
            if (!timed || verse_end(a, i) - lyrics_time(a, i) < 2.5) continue;
            v->dots = true;
            v->height = line;
            v->end = (int)lround(verse_end(a, i) * 1000);
        } else {
            v->rows = wrap_rows(a, s, width, size, &rows);
            v->height = v->rows * line;
            v->opposite = lyrics_opposite(a, i);
            double end = lyrics_end(a, i);
            if (end < 0) {
                // Sung lines take their own length, not the silence after them.
                int chars = 0;
                for (int r = 0; r < v->rows; r++) chars += glyphs(lay.row[v->row + r], lay.row_end[v->row + r]);
                end = fmin(verse_end(a, i), lyrics_time(a, i) + .6 + .085 * chars);
            }
            v->end = (int)lround(end * 1000);
            const char *bg = lyrics_background(a, i);
            if (*bg) {
                v->bg_row = rows;
                v->bg_rows = wrap_rows(a, bg, width, small, &rows);
                v->bg_top = v->height + small_gap;
                v->height += small_gap + v->bg_rows * small_line;
            }
            if (timed) {
                lay_words(a, i, false, s, v->row, v->rows, size, v->start, v->end);
                if (*bg) lay_words(a, i, true, bg, v->bg_row, v->bg_rows, small, v->start, v->end);
            }
            v->words = lay.laid - v->word;
        }
        top += v->height + gap;
        lay.verses++;
        // A long rest after a line waits with dots, as a blank line does.
        double next = lyrics_time(a, i + 1);
        if (timed && !v->dots && lyrics_end(a, i) > 0 && next - lyrics_end(a, i) >= 3.5 && lay.verses < VERSES) {
            lay.verse[lay.verses++] = (struct verse){.top = top, .height = line, .lyric = (short)i, .dots = true,
                                                     .after = true, .start = v->end, .end = (int)lround(next * 1000)};
            top += line + gap;
        }
    }
    if (*credit && lay.verses <= VERSES) {
        struct verse *v = &lay.verse[lay.verses];
        *v = (struct verse){.row = rows, .top = top + gap, .lyric = -1, .credit = true};
        v->rows = wrap_rows(a, credit, width, size * 42 / 100, &rows);
        v->height = v->rows * line * 45 / 100;
        if (v->rows) lay.verses++;
    }
}
// Players report their position a few times a second at best, so lyrics
// keep their own clock: it runs on from the last report at the playback
// rate, eases small corrections in so the fill never steps back, and takes
// a seek or a new song at once. A stalled player stops it 2 s on.
static double lyric_clock(struct app *a) {
    static double anchor, reported = -1;
    static uint64_t at;
    static bool was_playing;
    uint64_t now = seekbar_now();
    double shown = seekbar_shown(&a->seekbar, a->position, a->duration, now);
    double rate = a->speed > 0 ? a->speed : 1;
    if (a->playing && !was_playing) at = now;
    was_playing = a->playing;
    double guess = anchor + (a->playing ? (double)(now - at) * .001 * rate : 0);
    if (shown != reported) {
        double gap = shown - guess;
        guess = fabs(gap) < .4 ? guess + gap * .3 : shown;
        reported = shown;
    }
    if (guess > reported + 2 * rate) guess = reported + 2 * rate;
    if (guess < 0) guess = 0;
    anchor = guess;
    at = now;
    return guess;
}
// The last cue at or before t, or -1.
static int cue_at_time(const struct app *a, double t) {
    int lo = 0, hi = lyrics_count(a) - 1, found = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (lyrics_time(a, mid) <= t)
            found = mid, lo = mid + 1;
        else
            hi = mid - 1;
    }
    return found;
}
// The verse in play, or -1 before the first.
static int verse_now(const struct app *a, double t) {
    int cue = cue_at_time(a, t), found = -1;
    for (int j = 0; j < lay.verses; j++) {
        const struct verse *v = &lay.verse[j];
        if (v->credit) continue;
        if (v->lyric < 0) {
            if (cue < 0 && t < lyrics_time(a, 0)) found = j;
        } else if (v->after ? v->lyric < cue || (v->lyric == cue && t * 1000 >= v->start) : v->lyric <= cue)
            found = j;
    }
    return found;
}
static void dots(struct app *a, int x, int y, int line, float on, float progress, int alpha) {
    int d = clamp(line * 2 / 5, 8, 24);
    float breath = 1 + .06f * on * sinf((float)a->position * 4.2f);
    for (int k = 0; k < 3; k++) {
        float fill = port_clamp(progress * 3 - k, 0, 1) * on;
        int size = (int)lroundf(d * (.75f + .25f * on) * breath);
        int shine = (int)lroundf(alpha * (.35f + .65f * fill));
        int cx = x + d / 2 + k * (d + d * 3 / 5), cy = y + line / 2;
        box(a, cx - size / 2, cy - size / 2, size, size, size / 2, PAINT(TEXT_INK, shine));
    }
}
static float ease(float x) { return x * x * (3 - 2 * x); }
// Text drawn softly: four offset copies, for lines away from the singer.
static void soft_text(struct app *a, int left, int baseline, const char *s, const char *e, int size, struct sweep k,
                      int radius) {
    if (radius <= 0) {
        sweep_text(a, left, baseline, s, e, size, &k);
        return;
    }
    // A ring of faint copies around a fainter centre reads as a blur.
    static const int dx[] = {-2, 2, 0, 0, -1, 1, -1, 1, 0}, dy[] = {0, 0, -2, 2, -1, -1, 1, 1, 0};
    int bright = k.bright, dim = k.dim;
    for (int i = 0; i < 9; i++) {
        int share = i == 8 ? 22 : 16;
        k.bright = bright * share / 100;
        k.dim = dim * share / 100;
        sweep_text(a, left + dx[i] * radius / 2, baseline + dy[i] * radius / 2, s, e, size, &k);
    }
}
// A halo around a word being sung: the text again, faint, all around it.
static void glow_text(struct app *a, int left, int baseline, const char *s, const char *e, int size, int alpha,
                      const int fade[4]) {
    if (alpha < 4) return;
    int r = size / 14 > 1 ? size / 14 : 1;
    struct sweep k = {1 << 24, 1, alpha, alpha, {fade[0], fade[1], fade[2], fade[3]}, COLOR(TEXT_INK)};
    static const int dx[] = {-2, 2, 0, 0, -1, 1, -1, 1}, dy[] = {0, 0, -2, 2, -1, -1, 1, 1};
    for (int i = 0; i < 8; i++) sweep_text(a, left + dx[i] * r / 2, baseline + dy[i] * r / 2, s, e, size, &k);
}
// One word or syllable: it fills as it is sung, rises with its word and
// glows while the word lasts. A long held word lights letter by letter.
static void sung_word(struct app *a, const struct laid *d, int left, int baseline, int size, double ms, float settle,
                      int bright, int dim, const int fade[4], int radius) {
    float fill = port_clamp((float)((ms - d->ms) / (d->end - d->ms)), 0, 1);
    float word = port_clamp((float)((ms - d->from) / (d->to > d->from ? d->to - d->from : 1)), 0, 1);
    const struct preferences *pv = &a->controls->view;
    int rise = size * 6 * pv->lyric_lift / 5000;
    if (d->bg) rise = rise * 6 / 10;
    float up = ease(word) * (1 - settle);
    float held = port_clamp((d->to - d->from) / 900.f, .3f, 1);
    float shine = ms < d->from ? 0 : ms <= d->to ? .35f + .65f * word : expf((float)(d->to - ms) / 320.f);
    shine *= held * (1 - settle) * pv->lyric_glow / 50.f;
    int edge = size * 6 / 10 < d->width ? size * 6 / 10 : d->width > 0 ? d->width : 1;
    int lit = (int)lroundf(-edge + fill * (float)(d->width + edge));
    struct sweep k = {lit, edge, bright, dim, {fade[0], fade[1], fade[2], fade[3]}, COLOR(TEXT_INK)};
    if (!d->letters || settle >= 1 || ms < d->from) {
        int y = baseline - (int)lroundf(rise * up);
        if (shine > .02f && !radius) glow_text(a, left, y, d->s, d->e, size, (int)(shine * bright * .16f), fade);
        soft_text(a, left, y, d->s, d->e, size, k, radius);
        return;
    }
    // Each letter pops as the fill passes it, then stays up with the word.
    const char *p = d->s;
    int x = 0;
    while (p < d->e) {
        const char *q = p + 1;
        while (q < d->e && (*q & 0xc0) == 0x80) q++;
        int wide = advance(a, p, q, size);
        float here = port_clamp((float)(lit + edge / 2 - x) / (float)(wide ? wide : 1), 0, 1);
        float pop = sinf(here * 3.14159f) * (1 - settle);
        int y = baseline - (int)lroundf(rise * (up + .9f * pop));
        float glow = shine * (.4f + .6f * pop);
        if (glow > .02f) glow_text(a, left + x, y, p, q, size, (int)(glow * bright * .2f), fade);
        struct sweep one = k;
        one.lit = lit - x;
        sweep_text(a, left + x, y, p, q, size, &one);
        x += wide;
        p = q;
    }
}
// Draws the lyrics into a column and returns whether anything is moving,
// so the caller asks for the next frame.
static bool lyric_column(struct app *a, int x, int y, int w, int h, int size, float anchor) {
    struct graphics *g = a->ui;
    int line = (int)lroundf(size * 1.18f), gap = (int)lroundf(size * .5f);
    int wrap = w - w / 20;
    int device = pixels(a, size), small = device * 62 / 100;
    lay_out(a, pixels(a, wrap), device, line, gap);
    if (!lay.verses) return false;
    const struct preferences *p = &a->controls->view;
    // A positive offset brings the lyrics in earlier.
    double t = lyric_clock(a) + p->lyric_offset / 1000.0, ms = t * 1000;
    bool timed = lyrics_time(a, 0) >= 0;
    int now = timed ? verse_now(a, t) : -1;
    // Draw every frame from just before the next line is due, so it turns
    // on time rather than at the next position report.
    double due = timed ? lyrics_time(a, cue_at_time(a, t) + 1) : -1;
    bool moving = a->playing && due >= 0 && due - t < 1.2;
    int target = now >= 0 ? lay.verse[now].top : 0;
    int scroll = motion_list(a->motion, target, line + gap);
    int rest = y + (timed ? (int)(h * anchor) : 28);
    int saved_top = g->clip_top, saved_bottom = g->clip_bottom;
    g->clip_top = y;
    g->clip_bottom = y + h;
    int fade[4] = {pixels(a, y + 16), pixels(a, y + 64), pixels(a, y + h - 64), pixels(a, y + h - 16)};
    struct motion *m = a->motion;
    // Lines away from the singer go soft, more the further they are.
    bool soften = timed && now >= 0 && !p->sharp_lyrics && !a->legacy;
    for (int j = 0; j < lay.verses; j++) {
        const struct verse *v = &lay.verse[j];
        int top = rest + v->top - scroll;
        if (top + v->height < y || top > y + h) continue;
        if (v->credit) {
            struct sweep k = {1 << 24, 1, 120, 120, {fade[0], fade[1], fade[2], fade[3]}, COLOR(TEXT_INK)};
            for (int r = 0; r < v->rows; r++)
                sweep_text(a, pixels(a, x), pixels(a, top + (r + 1) * line * 45 / 100), lay.row[v->row + r],
                           lay.row_end[v->row + r], device * 42 / 100, &k);
            continue;
        }
        // How far the scroll has arrived at this verse: 1 at rest on it.
        float on = 0;
        if (j == now) {
            int span = j ? v->top - lay.verse[j - 1].top : line + gap;
            on = port_clamp(1 - fabsf((float)(scroll - v->top)) / (float)(span ? span : 1), 0, 1);
        } else if (now >= 0 && j < now) {
            int span = lay.verse[now].top - v->top;
            if (j == now - 1) on = port_clamp(1 - (float)(scroll - v->top) / (float)(span ? span : 1), 0, 1);
        }
        bool hot = m && v->lyric >= 0 && !v->after &&
                   motion_same(m->hot, LYRICS_LINE, v->lyric, x + 8, top + v->height / 2);
        int base = !timed ? 205 : j < now ? (CONTRAST ? 170 : 105) : CONTRAST ? 180 : 125;
        if (hot) base = 215;
        // Sung lines can leave: the last one fades as the next arrives.
        if (p->drop_sung && j < now && !hot) {
            if (j < now - 1 || on <= 0) continue;
            base = 0;
        }
        if (v->dots) {
            float progress = j < now ? 1 : j > now || v->end <= v->start ? 0
                           : port_clamp((float)((ms - v->start) / (v->end - v->start)), 0, 1);
            if (j == now && a->playing) moving = true;
            // Shapes take the column's edge fade at their centre.
            int mid = top + line / 2, near = mid - y < y + h - mid ? mid - y : y + h - mid;
            int shown = clamp((near - 16) * 255 / 48, 0, 255);
            if (shown) dots(a, x, top, line, on, progress, shown);
            continue;
        }
        int radius = 0;
        if (soften && j != now && !hot) {
            int away = abs(j - now) < 3 ? abs(j - now) : 3;
            radius = away * device / 40;
        }
        int bright = base + (int)lroundf((255 - base) * on);
        // Words settle back once the line is over.
        float settle = j > now ? 1 : port_clamp((float)((ms - v->end - 150) / 450), 0, 1);
        if (j == now && a->playing && ms < v->end + 900) moving = true;
        if (j == now - 1 && a->playing && settle < 1) moving = true;
        int left = pixels(a, x), span = pixels(a, wrap);
        if (!v->words) {
            // Static lyrics, or a line not reached: whole rows.
            struct sweep k = {timed ? -device : 1 << 24, device * 9 / 10, bright, base,
                              {fade[0], fade[1], fade[2], fade[3]}, COLOR(TEXT_INK)};
            if (j < now) k.lit = 1 << 24;
            for (int r = 0; r < v->rows; r++) {
                int i = v->row + r, at = v->opposite ? left + span - lay.row_width[i] : left;
                soft_text(a, at, pixels(a, top + r * line + size), lay.row[i], lay.row_end[i], device, k, radius);
            }
        } else {
            for (int k = v->word; k < v->word + v->words; k++) {
                const struct laid *d = &lay.word[k];
                bool bg = d->bg;
                int r = d->row - (bg ? v->bg_row : v->row);
                int at = (v->opposite ? left + span - lay.row_width[d->row] : left) + d->x;
                int baseline = bg ? pixels(a, top + v->bg_top + r * line * 62 / 100 + size * 62 / 100)
                                  : pixels(a, top + r * line + size);
                double clock = j < now ? fmax(ms, d->end) : j > now ? fmin(ms, d->ms - 1) : ms;
                sung_word(a, d, at, baseline, bg ? small : device, clock, settle, bg ? bright * 8 / 10 : bright,
                          bg ? base * 8 / 10 : base, fade, radius);
            }
        }
        if (hot && timed && !p->no_times) {
            // The line's time, to show where a click will take the song.
            char when[16];
            stamp(when, lyrics_time(a, v->lyric));
            int cw = 14 + 8 * (int)strlen(when), cy = top + line / 2;
            box(a, x + w - cw, cy - 13, cw, 26, 13, PAINT(PANEL_FILL, 236));
            text(a, x + w - cw + 8, cy + 5, cw - 10, 13, WHITE, when, true);
        }
        if (v->lyric >= 0 && timed) reg(a, x - 8, top - gap / 2, w + 8, v->height + gap, LYRICS_LINE, v->lyric);
    }
    g->clip_top = saved_top;
    g->clip_bottom = saved_bottom;
    return moving;
}
static void words_panel(struct app *a, int w, int h, bool docked) {
    int width = words_width(w), x = w - 12 - width, y = BAR, height = h - 112 - BAR;
    if (!docked) {
        // Over the page: hide what is underneath and take its clicks.
        box(a, x, y, width, height, 27, PAINT(WINDOW_FILL, 242));
        reg(a, x, y, width, height, PANEL_BLOCK, 0);
    }
    glass(a, x, y, width, height, 27, SIDE_FILL);
    int pad = 26, size = lyric_scale(a, clamp((width - 2 * pad) * 9 / 100, 22, 30));
    if (!a->have_song) {
        text(a, x + pad, y + 54, width - 2 * pad, 15, GRAY, "Play a song to see its lyrics.", false);
        return;
    }
    if (!lyrics_count(a)) {
        text(a, x + pad, y + 54, width - 2 * pad, 18, WHITE, "No lyrics for this song", true);
        text(a, x + pad, y + 80, width - 2 * pad, 13, GRAY, "Add a synced .lrc file or look one up.", false);
        pill(a, x + pad, y + 100, 126, "Find lyrics", OPEN_PANEL, LYRIC_MENU);
        return;
    }
    tool(a, x + width - 34, y + 30, ICON_MORE, GRAY, OPEN_PANEL, LYRIC_MENU);
    if (lyric_column(a, x + pad, y + 8, width - 2 * pad, height - 16, size, .26f) && a->motion)
        a->motion->next = true;
}
// Full-window lyrics over the song's own colour, with the artwork, the
// time and the transport beside them.
static void immersive(struct app *a, int w, int h, float shade, float reveal) {
    int veil = (int)lroundf(255 * shade * (1 - reveal) + 64 * reveal);
    box(a, 0, 0, w, h, 0, RGBA(6, 6, 8, veil));
    reg(a, 0, 0, w, h, PANEL_BLOCK, 0);
    reg(a, 0, 0, w, 64, TITLEBAR, 0);
    tool(a, w - 45, 43, ICON_CLOSE, WHITE, DISMISS, 0);
    if (!a->have_song) return;
    // With no lyrics to show, and Preferences saying to hide them, the
    // song takes the middle of the window.
    bool alone = a->controls->view.hide_empty && !lyrics_count(a);
    bool beside = w >= 900 || alone;
    int lx = 64, lw = w - 128, ly = 84, lh = h - 124;
    if (beside) {
        int column = alone ? w - 48 : w * 42 / 100;
        int s = clamp(h * 46 / 100 < column - 96 ? h * 46 / 100 : column - 96, 180, 520);
        int left = column / 2 + 24 - s / 2, top = (h - s) / 2 - 70;
        art(a, &a->current, left, top, s, -1);
        int ty = top + s + 40;
        text(a, left, ty, s, 24, WHITE, a->current.name, true);
        text(a, left, ty + 28, s, 17, PAINT(TEXT_INK, 170), a->current.artist, false);
        int by = ty + 52;
        double shown = lyric_clock(a);
        box(a, left, by, s, 4, 2, PAINT(TEXT_INK, 56));
        if (a->duration > 0) {
            box(a, left, by, (int)lround(fmin(1, fmax(0, shown / a->duration)) * s), 4, 2, WHITE);
            reg(a, left, by - 8, s, 20, SEEK, 0);
        }
        char l[16], r[16];
        stamp(l, shown);
        stamp(r, a->duration);
        text(a, left, by + 22, 60, 12, GRAY, l, false);
        text(a, left + s - 7 * (int)strlen(r), by + 22, 60, 12, GRAY, r, false);
        int cx = left + s / 2, cy = by + 60;
        tool(a, cx - 66, cy, ICON_PREVIOUS, WHITE, PREV, 0);
        knob(a, cx, cy, 52, WHITE);
        icon(a, cx, cy, 24, a->playing ? ICON_PAUSE : ICON_PLAY, RGBA(10, 10, 12, 255));
        reg(a, cx - 26, cy - 26, 52, 52, PLAY, 0);
        tool(a, cx + 66, cy, ICON_NEXT, WHITE, NEXT, 0);
        lx = column + 40;
        lw = w - lx - 72;
        ly = 40;
        lh = h - 80;
        if (alone) return;
    } else {
        text(a, 64, 52, w - 160, 20, WHITE, a->current.name, true);
        text(a, 64, 74, w - 160, 15, GRAY, a->current.artist, false);
        ly = 100;
        lh = h - 140;
    }
    if (!lyrics_count(a)) {
        text(a, lx, ly + lh / 3, lw, 26, WHITE, "No lyrics for this song", true);
        return;
    }
    int size = lyric_scale(a, clamp(lw * 7 / 100, 30, 52));
    if (lyric_column(a, lx, ly, lw, lh, size, .3f) && a->motion) a->motion->next = true;
}
// What a control does, for its tooltip, and its keyboard shortcut. Only
// controls drawn as a bare icon have one: a labelled button says it already.
static const char *tip_name(struct app *a, struct hit h, const char **keys) {
    const struct pear_keys *k = &a->controls->keys;
    *keys = "";
    int cmd = -1;
    const char *name = NULL;
    switch (h.action) {
    case COMMAND:
        if (h.data >= 0 && h.data < CMD_COUNT) cmd = h.data, name = shortcuts[h.data].name;
        break;
    case TAB: {
        static const struct { int page, cmd; } keyed[] = {
            {DISCOVER, CMD_HOME},    {TOP, CMD_CHART},         {RADIO, CMD_RADIO}, {VIDEOS, CMD_VIDEOS},
            {FAVORITES, CMD_FAVORITES}, {HISTORY, CMD_HISTORY}, {FILES, CMD_DOWNLOADS}, {QUEUE, CMD_QUEUE}};
        if (h.data >= 0 && h.data < PAGES) name = names[h.data];
        for (size_t i = 0; i < LEN(keyed); i++)
            if (keyed[i].page == h.data) cmd = keyed[i].cmd;
        break;
    }
    case SHOW_PLAYLIST:
        name = playlist_name(a, h.data);
        break;
    case PLAY:
        name = a->playing ? "Pause" : !a->have_song && !a->tabs[QUEUE].n ? "Choose a song to play" : "Play";
        cmd = CMD_TOGGLE;
        break;
    case NEXT: name = "Next", cmd = CMD_NEXT; break;
    case PREV: name = "Previous", cmd = CMD_PREVIOUS; break;
    case SHUFFLE: name = a->shuffle ? "Shuffle is on" : "Shuffle", cmd = CMD_SHUFFLE; break;
    case REPEAT:
        name = a->repeat == REPEAT_ONE ? "Repeating this song" : a->repeat ? "Repeating all" : "Repeat";
        cmd = CMD_REPEAT;
        break;
    case NAV_BACK: name = "Back", cmd = CMD_BACKPAGE; break;
    case NAV_NEXT: name = "Forward", cmd = CMD_NEXTPAGE; break;
    case TOOLS: name = "Audio tools", cmd = CMD_TOOLS; break;
    case COMMANDS: name = "All commands", cmd = CMD_COMMANDS; break;
    case PREFERENCES: name = "Preferences", cmd = CMD_SETTINGS; break;
    case LOGIN: name = "Apple Music account"; break;
    case MARKET: name = "Store region"; break;
    case QUIT: name = "Close"; break;
    case MINIMIZE: name = "Minimize"; break;
    case MAXIMIZE: name = "Maximize"; break;
    case CLEAR_SEARCH: name = "Clear search"; break;
    case FOCUS: name = h.data == 1 && a->controls->view.compact_side ? "Search" : NULL, cmd = CMD_FIND; break;
    case OPEN_PANEL: name = h.data == TIMER ? "Sleep timer" : NULL; break;
    default: break;
    }
    if (name && cmd >= 0) *keys = keys_label(k, cmd);
    return name && *name ? name : NULL;
}
static void time_label(char *out, size_t n, double seconds) {
    int s = (int)seconds;
    if (s >= 3600)
        snprintf(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(out, n, "%d:%02d", s / 60, s % 60);
}
// A small label by the control under the pointer: after a short rest for
// icons, at once for the time bar (the time under the pointer) and volume.
static bool tooltip(struct app *a, int w, int h) {
    struct hit t = a->tip;
    if (!t.action || a->pointer_x < 0 || !a->controls) return false;
    char line[160];
    const char *keys = "";
    bool now = false;
    int cx = t.x + t.w / 2;
    if (t.action == SEEK && a->duration > 0 && t.w > 0) {
        if (a->seekbar.dragging) return false;
        double at = port_clamp((float)(a->pointer_x - t.x) / t.w, 0, 1) * a->duration;
        time_label(line, sizeof line, at);
        cx = clamp(a->pointer_x, t.x, t.x + t.w);
        now = true;
    } else if (t.action == VOLUME) {
        snprintf(line, sizeof line, "Volume %d%%", (int)lround(a->volume * 100));
        now = true;
    } else {
        const char *name = tip_name(a, t, &keys);
        if (!name) return false;
        COPY(line, name);
    }
    double since = (a->motion ? a->motion->now : scroll_clock()) - a->tip_since;
    if (!now && since < 600) return false;
    // A gentle fade in, unless motion is reduced.
    float fade = now || !a->motion || a->motion->reduced ? 1 : port_clamp((float)(since - 600) / 120, 0, 1);
    if (fade < 1 && a->motion) a->motion->next = true;
    int lw = measure(a, line, line + strlen(line), 12);
    int kw = *keys ? measure(a, keys, keys + strlen(keys), 11) + 12 : 0;
    int bw = lw + kw + 20, bh = 26;
    int bx = clamp(cx - bw / 2, 8, w - bw - 8);
    // Beside a control at the window's left edge, as in the compact
    // sidebar; below one near the top, above one elsewhere.
    int by = t.y + t.h / 2 < h / 2 ? t.y + t.h + 6 : t.y - bh - 6;
    if (t.x + t.w <= 100 && !now) {
        bx = t.x + t.w + 8;
        by = t.y + (t.h - bh) / 2;
    }
    by = clamp(by, 8, h - bh - 8);
    unsigned alpha = (unsigned)lroundf(238 * fade);
    box(a, bx, by, bw, bh, 9, RGBA(22, 22, 26, alpha));
    ring(a, bx, by, bw, bh, 9, 1, PAINT(TEXT_INK, (int)lroundf(36 * fade)));
    uint32_t ink = (WHITE & 0xffffffu) | (unsigned)lroundf(255 * fade) << 24;
    uint32_t dim = (GRAY & 0xffffffu) | (unsigned)lroundf(255 * fade) << 24;
    text(a, bx + 10, by + 17, lw + 4, 12, ink, line, false);
    if (kw) text(a, bx + 10 + lw + 12, by + 17, kw, 11, dim, keys, false);
    return true;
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
        immersive(a, w, h, shade, a->ui->reveal);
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
        } else if (!c->view.plain_menus)
            icon(a, x + 45, top + 22, 18, o->icon, GRAY);
        int len = *o->detail ? clamp((int)strlen(o->detail) * 8 + 9, 49, panel / 2 - 27) : 0;
        int inset = c->view.plain_menus && !accent && !(c->sheet == THEME_PANEL && n >= 1 && n <= PAINTS) ? 27 : 0;
        text(a, x + 65 - inset, top + 27, panel - 111 - len + inset, 15, WHITE, o->title, true);
        if (len) text(a, x + panel - 38 - len, top + 27, len, 13, GRAY, o->detail, false);
        reg(a, x + 22, top, panel - 44, 43, MENU_CHOICE, n);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (!words && c->count > shown) {
        int bar = shown * 48;
        box(a, x + panel - 15, y + head + offset * shown / c->count, 3, bar * shown / c->count, 1, GRAY);
    }
}
static bool songs_only(const struct list *l) { return l->n > 0 && !*l->songs[0].collection; }
// Lists that are one collection of songs open with its artwork, name and
// a Play and a Shuffle button, as albums and playlists do.
static bool collection_page(const struct app *a) {
    const struct list *l = &a->tabs[a->page];
    switch (a->page) {
    case PLAYLISTS:
    case FAVORITES:
    case HISTORY:
    case SMART:
        return songs_only(l);
    case LIBRARY:
        return *a->library_title && songs_only(l);
    case CATALOG:
        return l->n > 0;
    default:
        return false;
    }
}
static bool one_album(const struct list *l) {
    if (!l->n || !*l->songs[0].album) return false;
    for (int i = 1; i < l->n; i++)
        if (strcmp(l->songs[i].album, l->songs[0].album)) return false;
    return true;
}
// An album shows its cover; a mix of songs shows the first four covers.
static void collection_art(struct app *a, const struct list *l, int x, int y, int s, bool album) {
    const struct song *pick[4];
    int n = 0;
    for (int i = 0; !album && i < l->n && n < 4; i++) {
        bool seen = !*l->songs[i].art;
        for (int k = 0; k < n && !seen; k++) seen = !strcmp(pick[k]->art, l->songs[i].art);
        if (!seen) pick[n++] = &l->songs[i];
    }
    if (n < 4) {
        art(a, &l->songs[0], x, y, s, 0);
        return;
    }
    int half = (s - 4) / 2, r = clamp(s / 24, 4, 9);
    for (int k = 0; k < 4; k++) {
        struct art *im = cover(a, pick[k]);
        int tx = x + (k % 2) * (half + 4), ty = y + (k / 2) * (half + 4);
        if (im)
            tile(a, tx, ty, half, half, r, 0, im->pixels, COVER, 0);
        else
            box(a, tx, ty, half, half, r, PAINT(TEXT_INK, 20));
    }
}
static void collection_header(struct app *a, int x, int end, int y, int s) {
    const struct list *l = &a->tabs[a->page];
    bool artist = a->page == CATALOG && a->catalog_mode;
    bool album = (a->page == LIBRARY && one_album(l)) || (a->page == CATALOG && !artist);
    collection_art(a, l, x, y, s, album);
    int tx = x + s + 28, tw = end - tx;
    const char *title = names[a->page], *kind = "Playlist";
    if (a->page == LIBRARY) title = album ? l->songs[0].album : a->library_title;
    if (a->page == PLAYLISTS && playlist_active(a) >= 0) title = playlist_name(a, playlist_active(a));
    if (a->page == LIBRARY) kind = album ? "Album" : "Apple Music";
    if (a->page == SMART) kind = "Smart playlist";
    if (a->page == HISTORY) kind = "Recently played";
    if (a->page == CATALOG) {
        title = a->catalog_title;
        kind = artist ? "Artist" : "Album";
    }
    long total = 0;
    for (int i = 0; i < l->n; i++) total += l->songs[i].duration > 0 ? l->songs[i].duration : 0;
    char length[32] = "", detail[320];
    if (total >= 3600)
        snprintf(length, sizeof length, " · %ld hr %ld min", total / 3600, total % 3600 / 60);
    else if (total >= 60)
        snprintf(length, sizeof length, " · %ld min", total / 60);
    snprintf(detail, sizeof detail, "%s%s%d %s%s", album ? l->songs[0].artist : "", album ? " · " : "", l->n,
             l->n == 1 ? "song" : "songs", length);
    if (a->page == CATALOG && !artist && *a->catalog_year)
        snprintf(detail, sizeof detail, "%s · %s · %d %s%s", a->catalog_artist, a->catalog_year, l->n,
                 l->n == 1 ? "song" : "songs", length);
    if (artist && a->catalog_albums_n)
        snprintf(detail, sizeof detail, "%d top songs · %d albums", l->n, a->catalog_albums_n);
    // Play and Shuffle sit under the title, or as round buttons in the
    // top-right corner when Preferences ask and the header has room.
    int pills = a->page == LIBRARY ? 237 : a->page == PLAYLISTS ? 119 : a->page == SMART ? 131
              : a->page == CATALOG ? 100 : 0;
    bool corner = a->controls->view.header_right && tw >= pills + 320;
    int by = corner ? y + s : y + s - 40;
    int font = a->controls->view.small_titles ? clamp(tw / 18, 24, 30) : clamp(tw / 14, 28, 44);
    text(a, tx, by - 42 - font - 8, tw, 12, GRAY, kind, true);
    text(a, tx, by - 42, tw, font, WHITE, title, true);
    text(a, tx, by - 16, tw, 14, GRAY, detail, false);
    if (corner) {
        int px = end - 92, sx = end - 44;
        box(a, px, y - 3, 44, 44, 22, LIME);
        feedback(a, ROW, 0, px, y - 3, 44, 44, 22);
        icon(a, px + 23, y + 19, 18, ICON_PLAY, DARK);
        reg(a, px, y - 3, 44, 44, ROW, 0);
        box(a, sx, y - 3, 44, 44, 22, PAINT(TEXT_INK, a->glass ? 24 : 32));
        feedback(a, SHUFFLE_PLAY, 0, sx, y - 3, 44, 44, 22);
        icon(a, sx + 22, y + 19, 18, ICON_SHUFFLE, LIME);
        reg(a, sx, y - 3, 44, 44, SHUFFLE_PLAY, 0);
        end -= 104;
    }
    // Play from the top, or shuffle the whole list.
    if (!corner) {
        box(a, tx, by, 112, 40, 20, LIME);
        feedback(a, ROW, 0, tx, by, 112, 40, 20);
        icon(a, tx + 28, by + 20, 17, ICON_PLAY, DARK);
        text(a, tx + 46, by + 26, 56, 15, DARK, "Play", true);
        reg(a, tx, by, 112, 40, ROW, 0);
        int sx = tx + 124;
        box(a, sx, by, 128, 40, 20, PAINT(TEXT_INK, a->glass ? 24 : 32));
        feedback(a, SHUFFLE_PLAY, 0, sx, by, 128, 40, 20);
        icon(a, sx + 28, by + 20, 17, ICON_SHUFFLE, LIME);
        text(a, sx + 46, by + 26, 74, 15, WHITE, "Shuffle", true);
        reg(a, sx, by, 128, 40, SHUFFLE_PLAY, 0);
    }
    switch (a->page) {
    case LIBRARY:
        pill(a, end - 241, y, 109, "Collections", LIBRARY_LIST, 0);
        pill(a, end - 116, y, 116, a->next_offset ? "Load more" : "Refresh", REFRESH, 0);
        break;
    case PLAYLISTS:
        pill(a, end - 119, y, 119, "Playlists", PLAYLIST_LIST, 0);
        break;
    case SMART:
        pill(a, end - 131, y, 131, "Choose list", OPEN_PANEL, SMART_LISTS);
        break;
    case CATALOG:
        // An album leads to its artist; an artist to all their albums.
        if (!artist && *a->catalog_artist_id)
            pill(a, end - 86, y, 86, "Artist", CATALOG_ARTIST, 0);
        else if (artist && a->catalog_albums_n)
            pill(a, end - 96, y, 96, "Albums", OPEN_PANEL, ARTIST_ALBUMS);
        break;
    default:
        break;
    }
}
// The header scrolls away under the toolbar, then the column titles stay.
static void collection(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[a->page];
    struct graphics *g = a->ui;
    bool compact = a->controls->view.compact;
    int stride = compact ? 48 : 60, pad = compact ? 1 : 6, w = end - x;
    int s = clamp(w * 24 / 100 < (h - 180) * 36 / 100 ? w * 24 / 100 : (h - 180) * 36 / 100, 160, 232);
    int tall = s + 28, bottom = h - 140;
    int rows = clamp((bottom - BAR - 32) / stride, 1, 16);
    a->visible = rows;
    int extra = clamp(l->n - rows, 0, CAP);
    int maximum = tall + extra * stride;
    l->first = clamp(l->first, 0, extra + 1);
    int offset = scroll_offset(a, maximum, tall, stride), scrolled = offset;
    int pull = offset < 0 ? -offset : 0;
    if (offset < 0) offset = 0;
    int collapse = clamp(offset, 0, tall), travel = offset - collapse;
    int y = BAR + 8 - collapse + pull;
    g->clip_top = BAR;
    g->clip_bottom = bottom;
    collection_header(a, x, end, y, s);
    int heads = y + s + 20, rows_top = heads + 32;
    column_titles(a, x, end, heads);
    if (rows_top < bottom) {
        g->clip_top = rows_top;
        int count = (bottom - rows_top + travel % stride + stride - 1) / stride + 1;
        draw_rows(a, x, end, rows_top + pad - travel % stride, travel / stride, count);
    }
    g->clip_top = g->clip_bottom = 0;
    if (maximum > 0) {
        int height = bottom - BAR, thumb = clamp(height * height / (height + maximum), 28, height);
        box(a, end + 18, BAR, 3, height, 1, FAINT);
        thumb_bar(a, end + 18, BAR, height, thumb, scrolled, maximum, 3, GRAY);
    }
}
static void tracks(struct app *a, int x, int end, int h) {
    if (collection_page(a)) {
        collection(a, x, end, h);
        return;
    }
    struct list *l = &a->tabs[a->page];
    int w = end - x;
    const char *title = names[a->page];
    if (a->page == CATALOG) title = a->catalog_mode ? "Artist" : "Album";
    if (a->page == LIBRARY && *a->library_title) title = a->library_title;
    if (a->page == PLAYLISTS && playlist_active(a) >= 0) title = playlist_name(a, playlist_active(a));
    int tw = w - 152;
    if (a->page == LIBRARY) tw -= 125;
    text(a, x, 135, tw, a->controls->view.small_titles ? 28 : tw < 320 ? 31 : 43, WHITE, title, true);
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
    if (a->page != FILES && songs_only(l)) {
        column_titles(a, x, end, 146);
        start = 182;
    }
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
    int x, end;
    columns(a, (int)(a->width / a->scale), (int)(a->height / a->scale), &x, &end);
    if (g->spot.height && zoom(a) == 100 && !a->controls->view.hide_hero && !a->mini &&
        a->page == DISCOVER && g->spot.total == l->n && g->spot.index == a->featured &&
        g->spot.left == x && g->spot.right == end && g->spot.accent == LIME &&
        !strcmp(a->market, g->spot.market) &&
        !memcmp(&g->spot.track, &l->songs[g->spot.index], sizeof(struct song))) {
        const size_t pitch = a->width, top = 78 * a->scale;
        size_t bottom = top + (g->spot.height - g->spot.offset) * a->scale;
        size_t left = g->spot.left * a->scale, right = g->spot.right * a->scale;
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
// Legacy mode: the overlay, premultiplied, goes over the backdrop on the
// CPU, row bands in parallel. bgr writes the compositor's XRGB order.
struct flatten_job {
    const uint32_t *background, *overlay;
    uint32_t *dst;
    unsigned width;
    bool bgr;
};
static void flatten_rows(void *ctx, int from, int to) {
    const struct flatten_job *j = ctx;
    for (size_t i = (size_t)from * j->width, end = (size_t)to * j->width; i < end; i++) {
        uint32_t o = j->overlay[i], b = j->background[i], k = 255 - (o >> 24);
        uint32_t r = (o & 255) + div255((b & 255) * k), g = (o >> 8 & 255) + div255((b >> 8 & 255) * k),
                 bl = (o >> 16 & 255) + div255((b >> 16 & 255) * k);
        r = r > 255 ? 255 : r;
        g = g > 255 ? 255 : g;
        bl = bl > 255 ? 255 : bl;
        j->dst[i] = 0xff000000u | (j->bgr ? r << 16 | g << 8 | bl : bl << 16 | g << 8 | r);
    }
}
void ui_flatten(struct app *a, uint32_t *dst, bool bgr) {
    struct flatten_job j = {a->background, a->overlay, dst, a->width, bgr};
    record(a, flatten_rows, &j, sizeof j, 0, (int)a->height);
    ops_flush(a);
}
// The accent drawn from the playing song's cover: its most common vivid
// hue, set light on dark themes and deep on light ones so the ink on it
// stays readable. A grey cover keeps the chosen accent.
static uint32_t cover_accent(const struct art *art, bool light) {
    enum { BINS = 24 };
    float weight[BINS] = {0}, chroma_sum[BINS] = {0};
    for (int i = 0; i < COVER * COVER; i += 7) {
        uint32_t c = art->pixels[i];
        float r = (c & 255) / 255.f, g = (c >> 8 & 255) / 255.f, b = (c >> 16 & 255) / 255.f;
        float hi = fmaxf(r, fmaxf(g, b)), lo = fminf(r, fminf(g, b)), chroma = hi - lo;
        if (chroma < .14f || hi < .18f) continue;
        float hue = hi == r ? fmodf((g - b) / chroma + 6, 6) : hi == g ? (b - r) / chroma + 2 : (r - g) / chroma + 4;
        int bin = (int)(hue / 6 * BINS) % BINS;
        weight[bin] += chroma * hi;
        chroma_sum[bin] += chroma * chroma * hi;
    }
    int best = -1;
    float most = 40;
    for (int k = 0; k < BINS; k++) {
        float w = weight[k] + .5f * (weight[(k + 1) % BINS] + weight[(k + BINS - 1) % BINS]);
        if (w > most) most = w, best = k;
    }
    if (best < 0) return 0;
    float hue = (best + .5f) * 6 / BINS, sat = port_clamp(.3f + chroma_sum[best] / weight[best], .5f, .85f);
    float l = light ? .38f : .7f, c = (1 - fabsf(2 * l - 1)) * sat;
    float x = c * (1 - fabsf(fmodf(hue, 2) - 1)), m = l - c / 2, rgb[3] = {0};
    int sector = (int)hue % 6;
    const int order[6][3] = {{0, 1, 2}, {1, 0, 2}, {1, 2, 0}, {2, 1, 0}, {2, 0, 1}, {0, 2, 1}};
    // order[s] names which channel takes c, x and 0 in each sixth of the wheel.
    rgb[order[sector][0]] = c;
    rgb[order[sector][1]] = x;
    rgb[order[sector][2]] = 0;
    return RGBA(lroundf((rgb[0] + m) * 255), lroundf((rgb[1] + m) * 255), lroundf((rgb[2] + m) * 255), 255);
}
static void pick_accent(struct app *a) {
    struct graphics *g = a->ui;
    g->accent = a->accent;
    if (!a->controls->view.adaptive || !a->have_song) return;
    bool light = a->controls->theme.light;
    const struct art *art = *a->current.art ? cover(a, &a->current) : NULL;
    // While the next cover loads, the last song's colour stays.
    if (art && art->ready && art->pixels && (strcmp(g->accent_cover, art->url) || g->accent_light != light)) {
        COPY(g->accent_cover, art->url);
        g->accent_light = light;
        g->art_accent = cover_accent(art, light);
    }
    if (g->art_accent) g->accent = g->art_accent;
}
void compose(struct app *a) {
    pick_accent(a);
    clear_overlay(a);
    a->count = 0;
    a->nhits = 0;
    struct controls *c = a->controls;
    struct graphics *g = a->ui;
    int w = ui_coord(a, a->width / a->scale), h = ui_coord(a, a->height / a->scale);
    // Once the immersive view has covered the window, the page steps aside
    // and the song's colour comes up behind the lyrics.
    float shade = a->motion ? a->motion->shade : c->sheet != HIDDEN;
    bool covered = c->sheet == IMMERSIVE && shade > .995f;
    g->reveal = !a->motion ? covered : port_clamp(motion_switch(a->motion, 0x1a5e, covered), 0, 1);
    if (c->sheet != IMMERSIVE) g->reveal = 0;
    bool immersed = c->sheet == IMMERSIVE && g->reveal > 0;
    aurora(a, immersed);
    int x, end;
    bool docked = columns(a, w, h, &x, &end);
    if (!immersed) {
        toolbar(a, w, x);
        if (!a->mini && !a->hide_side)
            sidebar(a, w, h);
        else if (a->motion)
            a->motion->side.set = false;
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
        if (words_shown(a, w, h) && c->sheet != IMMERSIVE && c->sheet != WORDS) words_panel(a, w, h, docked);
        deck(a, w, h);
    }
    sheet(a, w, h);
    bool tipped = tooltip(a, w, h);
    ops_flush(a);
    // A tooltip may lie over the banner, whose pixels are kept between
    // frames: draw it afresh while one shows and once it goes.
    if (c->sheet != HIDDEN || (a->motion && a->motion->shade) || tipped || a->tip_drawn) a->ui->spot.height = 0;
    a->tip_drawn = tipped;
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
