// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "glass_math.h"
#include "software_glass.h"
#include "panels.h"
#include "sing.h"
#include "controls.h"
#include "replay_panel.h"
#define PEAR_CIDER_VIEWS_NAV_TABLE
#define PEAR_CIDER_VIEWS_LOGIC
#include "cider_views_gen.h"
#include "motion.h"
#include "sleeve_motion.h"
#include "motion_cover.h"
#include "spicy_lyrics.h"
#include "scroll.h"
#include "library.h"
#include "queue.h"
#include "song_order.h"
#include "queue_drawer.h"
#include "lyrics.h"
#include "translate.h"
#include "editorial.h"
#include "pages.h"
#include "library_browser.h"
#include "download.h"
#include <stdatomic.h>
#include <ctype.h>
#include <time.h>
#include "text.h"
#include "firefox.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <png.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
extern const unsigned char pear_font[], pear_font_end[], pear_note[], pear_note_end[];
extern const unsigned char pear_icons[], pear_icons_end[];
// Rasterize each glyph once per face, size and weight. Rendering outlines
// with FreeType for every character of every frame used most of the frame
// budget, so text now blends cached coverage. The cache is bounded and
// simply starts over when full.
#define ICON_PEAR ((enum icon_id)(ICON_COUNT + 2))
enum { NOTE_SIDE = 512 };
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
    uint64_t generation;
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
// While the user moves a menu, keep the settled glass and scrim in
// place. The live area is just the original panel plus its new rows.
// This cache borrows the refraction scratch buffer until the next full
// compose. Its pixels never survive a resize or a change of overlay.
struct menu_plate {
    uint32_t *overlay, *plate;
    int x, y, w, h, stride, zoom;
    enum sheet sheet;
    enum page page;
    int count, head;
    bool refresh;
};
// Text-heavy screens leave large areas of glass untouched. Each word
// describes eight physical scanlines, with at most 64 tiles across a row.
// The mask is conservative: drawing outside the known glyph/box cases
// invalidates the whole width of the affected rows.
enum { INK_HEIGHT = 8 };
struct draw_ink {
    uint64_t row[8192 / INK_HEIGHT];
};
struct painted_buffer {
    uint32_t *dst;
    bool page;
    struct draw_ink ink;
};
static int ink_shift(int w) { return w <= 2048 ? 5 : w <= 4096 ? 6 : 7; }
static void ink_mark(struct draw_ink *ink, const struct menu_plate *m, int x, int y, int end, int bottom) {
    x = x < m->x ? 0 : x - m->x;
    y = y < m->y ? 0 : y - m->y;
    end = end > m->x + m->w ? m->w : end - m->x;
    bottom = bottom > m->y + m->h ? m->h : bottom - m->y;
    if (x >= end || y >= bottom) return;
    int shift = ink_shift(m->w);
    uint64_t mask = (UINT64_MAX << (x >> shift)) & (UINT64_MAX >> (63 - ((end - 1) >> shift)));
    for (int i = y / INK_HEIGHT; i <= (bottom - 1) / INK_HEIGHT; i++) ink->row[i] |= mask;
}
// Combine adjacent tiles into a single copy or vector blend.
static inline bool ink_span(uint64_t *bits, int w, int *left, int *right) {
    if (!*bits) return false;
    int lo = __builtin_ctzll(*bits);
    uint64_t gaps = ~*bits & (UINT64_MAX << lo);
    int hi = gaps ? __builtin_ctzll(gaps) : 64;
    *bits = hi == 64 ? 0 : *bits & (UINT64_MAX << hi);
    *left = lo << ink_shift(w);
    *right = hi << ink_shift(w);
    if (*right > w) *right = w;
    return true;
}
struct backdrop_image {
    struct area buffer;
    unsigned width, height;
    uint32_t base;
    int strength, brightness;
    bool vivid, light;
    char cover[768];
    float colors[COVER_SIDE * COVER_SIDE][3];
};
struct library_layout {
    const struct list *source;
    unsigned revision;
    int rows, mode, key, count, groups, albums, card_capacity;
    char filter[192], selected[192], route[176];
    struct cider_group_card *cards;
};
struct graphics {
    struct library_layout library;
    struct sleeve_motion sleeves;
    struct {
        struct sleeve_rect rect;
        struct song song;
        bool drawing;
    } transfer;
    struct hit rim, mojave;
    struct glide light, shine;
    struct queue_drawer drawer;
    int clip_top, clip_bottom;
    int hub_offset[HUB_COUNT];
    bool hub_reverse[HUB_COUNT];
    struct text_engine *te;
    struct glyph_cache *glyphs;
    struct op *ops;
    int nops, ops_lo, ops_hi;
    uint32_t icons[ICON_COUNT * 72 * 72];
    struct backdrop_image backdrop[2];
    struct backdrop_fade fade;
    double fade_start;
    unsigned front;
    struct art_render render;
    unsigned char note[NOTE_SIDE * NOTE_SIDE];
    struct scaled scaled[SCALED];
    struct area scaled_area;
    struct area glass_scratch;
    struct software_glass *software;
    uint64_t background_generation;
    struct menu_plate menu;
    struct draw_ink ink[2];
    struct painted_buffer painted[2];
    unsigned ink_index;
    bool marking, pref_frame;
    struct op *previous;
    int previous_count, previous_nav, nav, retained;
    struct draw_ink changed;
    uint64_t glyph_generation;
    const uint32_t *pref_overlay;
    uint64_t painted_generation, painted_glass;
    uint64_t batch; // ops_flush calls so far
    bool scaled_failed, full_glass, menu_reused;
    int font;
    bool accent_light;
    float reveal; // the immersive view's colour coming through, 0 to 1
    uint32_t accent, art_accent; // this frame's accent; the one from the cover
    char accent_cover[768];
    struct {
        char title[256];
        int width, font, fit;
        size_t split;
    } wrap;
    struct {
        int left, right, height, offset, index, total, nhits, bottom;
        bool recording;
        uint32_t accent;
        char market[3];
        struct song track;
        struct hit hits[16];
    } spot;
};
static struct op *ops_new(void);
bool ui_open(struct app *a) {
    struct graphics *g = a->ui = take(&a->storage, sizeof(*g));
    if (!g || !(g->glyphs = calloc(1, sizeof *g->glyphs)) ||
        !(g->ops = ops_new()) ||
        !(g->te = text_open(pear_font, (size_t)((uintptr_t)pear_font_end - (uintptr_t)pear_font))))
        return false;
    g->full_glass = getenv("PEAR_GLASS_FULL") != NULL;
    png_image image = {.version = PNG_IMAGE_VERSION};
    // Decode once into the still-empty glyph arena. Only coverage is cached,
    // so a text-colour change takes effect even when the mark is already warm.
    if (!png_image_begin_read_from_memory(&image, pear_note,
                                          (uintptr_t)pear_note_end - (uintptr_t)pear_note))
        return false;
    image.format = PNG_FORMAT_GA;
    _Static_assert(2 * NOTE_SIDE * NOTE_SIDE <= GLYPH_BYTES, "note decode scratch");
    bool ok = image.width == NOTE_SIDE && image.height == NOTE_SIDE &&
              png_image_finish_read(&image, NULL, g->glyphs->pixels, 0, NULL);
    png_image_free(&image);
    if (ok)
        for (size_t i = 0; i < sizeof g->note; ++i)
            g->note[i] = g->glyphs->pixels[2 * i + 1];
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
    free(a->ui->library.cards);
    a->ui->library.cards = NULL;
    text_close(a->ui->te);
    a->ui->te = NULL;
    free(a->ui->glyphs);
    a->ui->glyphs = NULL;
    free(a->ui->ops);
    free(a->ui->previous);
    a->ui->ops = NULL;
    // art_stop has joined the renderer before either buffer is released.
    for (int i = 0; i < 2; ++i) area_free(&a->ui->backdrop[i].buffer);
    area_free(&a->ui->scaled_area);
    area_free(&a->ui->glass_scratch);
    glass_free(a->ui->software);
    a->ui->software = NULL;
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
static void colors(struct backdrop_image *g, const struct art *cover) {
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
int ui_coord(const struct app *a, int v) { return v * 100 / zoom(a); }
static int pixels(const struct app *a, int n) {
    return (n * (int)a->scale * zoom(a) + (n < 0 ? -50 : 50)) / 100;
}
static void draw_backdrop(void *ctx) {
    struct backdrop_image *g = ctx;
    size_t bytes = (size_t)g->width * g->height * sizeof(uint32_t);
    if (g->buffer.size < bytes) {
        area_free(&g->buffer);
        g->buffer = area_new(bytes, false);
        if (!g->buffer.base) {
            g->width = 0;
            return;
        }
    }
    uint32_t *out = g->buffer.base;
    int strength = g->strength;
    float bright = g->brightness / 50.f;
    uint32_t base_color = g->base;
    bool vivid = g->vivid;
    const float base[] = {base_color & 255, (base_color >> 8) & 255, (base_color >> 16) & 255};
    // With nothing playing, the light is a neutral graphite, never the accent.
    const float plain = g->light ? 255 : 150;
    enum { S = COVER_SIDE };
    for (unsigned y = 0; y < g->height; y++) {
        float v = (float)y / g->height;
        float fy = port_clamp((y + .5f) * S / g->height - .5f, 0, S - 1);
        int iy = clamp((int)fy, 0, S - 2);
        fy -= iy;
        for (unsigned x = 0; x < g->width; x++) {
            float lum = backdrop((float)x / g->width, v, strength * .01f);
            uint32_t pixel = 0xff000000u;
            if (*g->cover) {
                float fx = port_clamp((x + .5f) * S / g->width - .5f, 0, S - 1);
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
            out[(size_t)y * g->width + x] = pixel;
        }
    }
}
static bool matches_backdrop(struct app *a, const struct backdrop_image *b, const char *url, bool vivid) {
    return b->width == a->width && b->height == a->height && b->base == COLOR(WINDOW_FILL) &&
           b->light == a->controls->theme.light && b->strength == (a->glass ? a->intensity : 0) &&
           b->vivid == vivid && b->brightness == a->controls->view.backdrop && !strcmp(b->cover, url);
}

const struct backdrop_fade *ui_backdrop_fade(const struct app *a) {
    return a->ui->fade.previous > 0 ? &a->ui->fade : NULL;
}

// Capture the last visible colour, including an interrupted transition.
// Read the old front only here, before returning it to the artwork worker.
// No extra full-window copy, allocation, or CPU blend on animation frames.
static void change_light(struct graphics *g, const struct backdrop_image *front, double now) {
    const uint32_t *src = front->buffer.base;
    float old = g->fade.previous;
    for (unsigned y = 0; y < FADE_SIDE; ++y) {
        unsigned row = (2 * y + 1) * front->height / (2 * FADE_SIDE);
        for (unsigned x = 0; x < FADE_SIDE; ++x) {
            unsigned col = (2 * x + 1) * front->width / (2 * FADE_SIDE);
            uint32_t c = src[row * front->width + col], *p = &g->fade.field[y * FADE_SIDE + x];
            uint32_t pixel = 0xff000000u;
            for (unsigned k = 0; k < 24; k += 8)
                pixel |= (uint32_t)(lerp((c >> k) & 255, (*p >> k) & 255, old) + .5f) << k;
            *p = pixel;
        }
    }
    g->fade_start = now;
    g->fade.previous = 1;
}

static void aurora(struct app *a, bool vivid) {
    struct graphics *g = a->ui;
    // The light takes its colour from the playing song, or from the chart's
    // No. 1 until something plays.
    const struct art *cover_art = NULL;
    const struct song *source = a->have_song && *a->current.art ? &a->current
                                : a->tabs[DISCOVER].n          ? &a->tabs[DISCOVER].songs[0]
                                                               : NULL;
    if (!a->controls->view.reduce_motion && a->controls->view.cider_aura && source) cover_art = cover(a, source);
    const char *url = cover_art ? cover_art->url : "";
    struct backdrop_image *front = &g->backdrop[g->front], *next = &g->backdrop[g->front ^ 1];
    bool animate = a->motion && !a->motion->reduced && !a->legacy && !a->native_test;
    if (g->fade.previous > 0)
        g->fade.previous = animate ? 1 - motion_curve(a->motion, g->fade_start, 640, false) : 0;
    if (matches_backdrop(a, front, url, vivid)) return;
    // While a replacement downloads, keep the previous colour instead
    // of passing through grey between two songs.
    if (animate && !cover_art && source && *front->cover && a->controls->view.cider_aura &&
        matches_backdrop(a, front, front->cover, vivid)) {
        for (int i = 0; i < ART; i++)
            if (a->covers[i].pending && !strcmp(a->covers[i].url, source->art)) return;
    }

    // Never wait for a cover. The worker reads a private, prefiltered 64x64
    // field, so artwork eviction and resizing cannot invalidate its inputs.
    // Recheck the key on completion: tracks can change faster than we paint.
    bool async = front->width && a->motion && !a->native_test;
    if (async && g->render.pending) return;
    // If the spare buffer allocation failed, paint into the existing
    // front once. Do not keep queuing the same failed job on every wake.
    if (async && g->render.ctx == next && !next->width) {
        async = false;
        g->render.ctx = NULL;
    }
    if (async && matches_backdrop(a, next, url, vivid)) {
        if (animate && front->vivid == vivid && strcmp(front->cover, url)) {
            change_light(g, front, a->motion->now);
            a->motion->next = true;
        } else g->fade.previous = 0;
        g->front ^= 1;
        a->background = next->buffer.base;
        g->background_generation++;
        a->backdrop_changed = true;
        return;
    }
    struct backdrop_image *b = async ? next : front;
    b->width = a->width;
    b->height = a->height;
    b->base = COLOR(WINDOW_FILL);
    b->light = a->controls->theme.light;
    b->strength = a->glass ? a->intensity : 0;
    b->brightness = a->controls->view.backdrop;
    b->vivid = vivid;
    COPY(b->cover, url);
    if (cover_art) colors(b, cover_art);
    if (async) {
        g->render = (struct art_render){.draw = draw_backdrop, .ctx = b};
        if (art_render(a, &g->render)) return;
        // With no worker use the already allocated front buffer.
        struct area swap = b->buffer;
        b->buffer = front->buffer;
        front->buffer = swap;
        front->width = 0;
        g->front ^= 1;
    }
    g->fade.previous = 0;
    draw_backdrop(b);
    a->background = b->buffer.base;
    g->background_generation++;
    a->backdrop_changed = true;
}
bool ui_resize(struct app *a, unsigned w, unsigned h, unsigned scale) {
    if (!scale || scale > 4 || !w || !h || w > 8192 || h > 8192 || (size_t)w * h > 33554432) return false;
    // Wayland may allocate new buffers at the same addresses even when
    // the surface size is unchanged.
    a->ui->pref_overlay = NULL;
    for (unsigned i = 0; i < LEN(a->ui->painted); ++i) a->ui->painted[i].dst = NULL;
    size_t n = (size_t)w * h * 4;
    if (w == a->width && h == a->height && scale == a->scale) return true;
    struct area area = area_new(n, false);
    if (!area.base) return false;
    struct area background = area_new(n, false);
    if (!background.base) {
        area_free(&area);
        return false;
    }
    struct backdrop_image *front = &a->ui->backdrop[a->ui->front];
    area_free(&front->buffer);
    a->ui->fade.previous = 0;
    a->ui->mojave.w = 0;
    a->ui->sleeves = (struct sleeve_motion){0};
    front->buffer = background;
    front->width = 0;
    area_free(&a->frame);
    a->frame = area;
    a->background = background.base;
    a->overlay = area.base;
    a->width = w;
    a->height = h;
    a->scale = scale;
    a->ui->menu = (struct menu_plate){0};
    a->ui->spot.height = 0;
    return true;
}
// Both compositors consume the same premultiplied foreground and lens list.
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
_Static_assert(BAND_ROWS % INK_HEIGHT == 0, "damage tiles must fit in a raster band");
struct op {
    raster_fn *fn;
    int base, rows; // job row 0 is overlay row base
    uint64_t columns;
    size_t size;
    _Alignas(16) unsigned char ctx[OP_CTX];
};
static struct op *ops_new(void) { return calloc(MAX_OPS, sizeof(struct op)); }
struct replay {
    const struct op *ops;
    int count, lo, hi;
    const struct draw_ink *changed;
    uint32_t *overlay;
    int width, retained;
};
// Jobs may touch several tiles. Grow the erase set to include every
// overlapping job in this band, so a translucent shape is never drawn
// twice over a retained pixel. This only expands the work in the overlay,
// not the set of pixels that need to be sent to the compositor.
static uint64_t redraw_band(const struct replay *r, int lo, int hi) {
    uint64_t cols = 0;
    for (int y = lo; y < hi; y += INK_HEIGHT) cols |= r->changed->row[y / INK_HEIGHT];
    if (!cols) return 0;
    uint64_t before;
    do {
        before = cols;
        for (int i = 1; i < r->retained; i++) {
            const struct op *o = r->ops + i;
            if ((o->columns & cols) && o->base < hi && o->base + o->rows > lo) cols |= o->columns;
        }
    } while (cols != before);
    uint64_t bits = cols;
    int left, right;
    while (ink_span(&bits, r->width, &left, &right))
        for (int y = lo; y < hi; y++)
            memset(r->overlay + (size_t)y * r->width + left, 0, (right - left) * sizeof(uint32_t));
    return cols;
}
static void replay_bands(void *ctx, int first, int end) {
    const struct replay *r = ctx;
    for (int b = first; b < end; b++) {
        int lo = r->lo + b * BAND_ROWS, hi = lo + BAND_ROWS < r->hi ? lo + BAND_ROWS : r->hi;
        uint64_t cols = r->retained ? redraw_band(r, lo, hi) : 0;
        // Job zero is the full clear, replaced above. A final composite
        // job still runs when this particular output missed older frames.
        int begin = cols ? 1 : r->retained;
        for (int i = begin; i < r->count; i++) {
            const struct op *o = r->ops + i;
            if (i < r->retained && !(o->columns & cols)) continue;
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
    struct replay r = {g->ops, g->nops, g->ops_lo, g->ops_hi, &g->changed, a->overlay, a->width, g->retained};
    g->retained = 0;
    int bands = (r.hi - r.lo + BAND_ROWS - 1) / BAND_ROWS;
    raster_rows(replay_bands, &r, bands, (size_t)BAND_ROWS * a->width * sizeof *a->overlay);
    g->nops = 0;
    g->batch++;
}
static void record_rect(struct app *a, raster_fn *fn, const void *ctx, size_t size,
                        int base, int rows, int left, int right) {
    struct graphics *g = a->ui;
    if (rows <= 0 || size > OP_CTX) return;
    if (g->nops == MAX_OPS) ops_flush(a);
    int lo = base < 0 ? 0 : base, hi = base + rows > (int)a->height ? (int)a->height : base + rows;
    if (lo >= hi) return;
    if (g->marking) ink_mark(&g->ink[g->ink_index], &g->menu, left, lo, right, hi);
    if (!g->nops || lo < g->ops_lo) g->ops_lo = lo;
    if (!g->nops || hi > g->ops_hi) g->ops_hi = hi;
    struct op *o = &g->ops[g->nops++];
    if (g->pref_frame) {
        int shift = ink_shift(a->width);
        int x = clamp(left, 0, (int)a->width), end = clamp(right, 0, (int)a->width);
        if (x >= end) {
            x = 0;
            end = a->width;
        }
        o->columns = (UINT64_MAX << (x >> shift)) & (UINT64_MAX >> (63 - ((end - 1) >> shift)));
        o->size = size;
    }
    o->fn = fn;
    o->base = base;
    o->rows = rows;
    memcpy(o->ctx, ctx, size);
}
static void record(struct app *a, raster_fn *fn, const void *ctx, size_t size, int base, int rows) {
    record_rect(a, fn, ctx, size, base, rows, 0, a->width);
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
    record_rect(a, set_rows, &s, sizeof s, y0, y1 - y0, x0, x1);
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
    if (img && end > first && !a->ui->transfer.drawing) t.cache = scaled_find(a, img, size, w, h);
    record_rect(a, tile_rows, &t, sizeof t, y + first, end - first, x + low, x + high);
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
    record_rect(a, glint_rows, &g, sizeof g, top + start, end - start, left, left + w);
}
bool ui_rim_at(const struct app *a, int x, int y) {
    if (!a->ui) return false;
    struct hit b = a->ui->rim;
    return (unsigned)(x - b.x) < (unsigned)b.w && (unsigned)(y - b.y) < (unsigned)b.h;
}

// A short travelling reflection on the top edge of the front glass sheet.
// It never touches the transport or the type. Only the rim strip asks the
// event loop for pointer redraws, and the plate cache excludes this light.
static void reading_light(struct app *a, int x, int y, int w, int radius) {
    struct graphics *g = a->ui;
    struct motion *m = a->motion;
    if (!m || m->reduced || !a->glass || !a->intensity || CONTRAST || w < 140) return;
    g->rim = (struct hit){x, y, w, 86, PANEL_BLOCK, 0};
    bool near = ui_rim_at(a, a->pointer_x, a->pointer_y);
    float target = near ? (86 - (a->pointer_y - y)) / 86.f : 0;
    float strength = motion_tween(m, &g->shine, target, MOTION_HOVER_OUT, false);
    if (strength < .01f && !near) {
        g->light.set = false;
        return;
    }
    float cx = near ? clamp(a->pointer_x - x, radius, w - radius) : g->light.target;
    cx = motion_tween(m, &g->light, cx, MOTION_HOVER_IN, false);
    for (int i = -10; i < 10; i++) {
        int u = (int)lroundf(cx) + i * 6;
        int lo = clamp(u, radius, w - radius), hi = clamp(u + 6, radius, w - radius);
        float ratio = (i + .5f) * .1f;
        int alpha = (int)(a->intensity * strength * (1 - ratio * ratio) * .9f);
        if (hi > lo && alpha > 0) box(a, x + lo, y + 1, hi - lo, 1, 0, RGBA(255, 255, 255, alpha));
    }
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
static uint64_t glyph_key(unsigned gid, int size, bool bold, unsigned face, bool hinted) {
    return 1ull << 63 | (uint64_t)face << 42 | (uint64_t)hinted << 41 | (uint64_t)bold << 40 |
           (uint64_t)(size & 0xfff) << 28 | (gid & 0xfffffff);
}
static struct glyph *glyph_slot(struct glyph_cache *c, uint64_t key) {
    unsigned i = (unsigned)((key * 0x9e3779b97f4a7c15ull) >> 51) & (GLYPH_SLOTS - 1);
    while (c->slots[i].key && c->slots[i].key != key)
        i = (i + 1) & (GLYPH_SLOTS - 1);
    return &c->slots[i];
}
static void glyph_reset(struct glyph_cache *c) {
    c->generation++;
    memset(c->slots, 0, sizeof c->slots);
    c->used = 0;
    c->bytes = 0;
}
// Rasterize and cache one shaped glyph by FreeType glyph index and face id.
static const struct glyph *glyph_by_id(struct app *a, unsigned gid, int size, bool bold, unsigned face_id,
                                       bool hinted) {
    struct graphics *g = a->ui;
    struct glyph_cache *cache = g->glyphs;
    uint64_t key = glyph_key(gid, size, bold, face_id, hinted);
    struct glyph *e = glyph_slot(cache, key);
    if (e->key) return e;
    FT_Face f = text_face(g->te, face_id, size);
    if (!f) return NULL;
    if (cache->used >= GLYPH_SLOTS * 3 / 4) {
        ops_flush(a);
        glyph_reset(cache);
        e = glyph_slot(cache, key);
    }
    struct glyph made = {.key = key, .face = (uint8_t)face_id};
    if (!gid || FT_Load_Glyph(f, gid, hinted ? FT_LOAD_DEFAULT : FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING)) {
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
static int text_run(struct app *a, int x, int baseline, int width, int px, uint32_t color, const char *string,
                    bool bold, bool tabular) {
    struct graphics *g = a->ui;
    if (!string || !*string || width <= 0) return 0;
    if (g->clip_bottom && (baseline + px < g->clip_top || baseline - px > g->clip_bottom)) return 0;
    bold |= a->controls->view.bold;
    int font_size = pixels(a, px), pixelbase = pixels(a, baseline);
    int top = pixels(a, g->clip_top),
        bottom = g->clip_bottom ? pixels(a, g->clip_bottom) : (int)a->height;
    if (bottom > (int)a->height) bottom = (int)a->height;
    int left = pixels(a, x), end = pixels(a, x + width);
    size_t slen = strlen(string);
    const struct shaped_run *run = text_shape(g->te, string, slen, font_size, bold, tabular);
    if (!run || !run->count) return 0;
    // Too wide: keep the longest prefix of whole clusters that leaves room for an
    // ellipsis. Right-to-left text is cut logically and shaped again with the
    // ellipsis, so a title keeps its start and the ellipsis ends the reading.
    bool truncated = run->width > end - left;
    size_t keep = slen;
    struct shaped_glyph dots = {0};
    char cut[1024];
    if (truncated) {
        const struct shaped_run *er = text_shape(g->te, "\xe2\x80\xa6", 3, font_size, false, false);
        if (er->count) dots = er->glyphs[0];
        run = text_shape(g->te, string, slen, font_size, bold, tabular);
        keep = text_prefix_fit(run, string, slen, end - left - dots.x_adv);
        if (run->has_rtl && keep + 4 <= sizeof cut) {
            memcpy(cut, string, keep);
            memcpy(cut + keep, "\xe2\x80\xa6", 4);
            run = text_shape(g->te, cut, keep + 3, font_size, bold, tabular);
            keep = keep + 3;
            truncated = false;
        }
    }
    int pen = left;
    for (int i = 0; i < run->count; i++) {
        const struct shaped_glyph *sg = &run->glyphs[i];
        if (sg->cluster >= keep) break;
        const struct glyph *gl = glyph_by_id(a, sg->gid, font_size, bold, sg->face, false);
        if (!gl) break;
        if (!gl->missing && gl->width && gl->rows) {
            int x0 = pen + sg->x_off + gl->left, y0 = pixelbase - sg->y_off - gl->top;
            int i0 = x0 < 0 ? -x0 : 0, i1 = gl->width;
            int right = end < (int)a->width ? end : (int)a->width;
            if (x0 + i1 > right) i1 = right - x0;
            int j0 = top - y0 > 0 ? top - y0 : 0, j1 = bottom - y0 < gl->rows ? bottom - y0 : gl->rows;
            if (i0 < i1 && j0 < j1) {
                struct mask_job m = {a->overlay, g->glyphs->pixels + gl->offset, a->width, x0, y0,
                                     gl->width, i0, i1, j0, color};
                record_rect(a, mask_rows, &m, sizeof m, y0 + j0, j1 - j0, x0 + i0, x0 + i1);
            }
        }
        pen += sg->x_adv;
    }
    if (truncated && dots.x_adv && pen < end) {
        const struct glyph *gl = glyph_by_id(a, dots.gid, font_size, false, dots.face, true);
        if (gl && !gl->missing && gl->width && gl->rows) {
            int x0 = pen + gl->left, y0 = pixelbase - gl->top;
            int i0 = x0 < 0 ? -x0 : 0, i1 = gl->width;
            int right = end < (int)a->width ? end : (int)a->width;
            if (x0 + i1 > right) i1 = right - x0;
            int j0 = top - y0 > 0 ? top - y0 : 0, j1 = bottom - y0 < gl->rows ? bottom - y0 : gl->rows;
            if (i0 < i1 && j0 < j1) {
                struct mask_job m = {a->overlay, g->glyphs->pixels + gl->offset, a->width, x0, y0,
                                     gl->width, i0, i1, j0, color};
                record_rect(a, mask_rows, &m, sizeof m, y0 + j0, j1 - j0, x0 + i0, x0 + i1);
            }
            pen += dots.x_adv;
        }
    }
    return ui_coord(a, (pen - left) / (int)a->scale);
}
static int text(struct app *a, int x, int baseline, int width, int px, uint32_t color, const char *string,
                bool bold) {
    return text_run(a, x, baseline, width, px, color, string, bold, false);
}
static int text_tab(struct app *a, int x, int baseline, int width, int px, uint32_t color, const char *string,
                    bool bold) {
    return text_run(a, x, baseline, width, px, color, string, bold, true);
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
    const struct preferences *p = a->controls ? &a->controls->view : NULL;
    int opacity = color == SIDE_FILL ? (p ? p->sidebar : 50) : 100;
    if (!a->glass) return PAINT(color, 255 * opacity / 100);
    static const int alpha[] = {0, 18, 17, 6, 34, 22, 10};
    uint32_t surface = COLOR(color);
    bool standard = surface == (color == PLAYER_FILL ? 0xff161112u
                                 : color == SIDE_FILL ? 0xff31282au
                                                      : 0xff1e1819u) ||
                    surface == (color == PLAYER_FILL ? 0xff141111u
                                 : color == SIDE_FILL ? 0xff171414u
                                                      : 0xff1a1616u);
    bool ice = p && p->glass_recipe == GLASS_RECIPE_ICE;
    bool cider = p && p->cider_glass;
    uint32_t base = (!standard || cider) ? surface
                    : ice     ? RGBA(224, 244, 255, 255)
                    : color == PANEL_FILL ? RGBA(186, 197, 218, 255)
                                          : RGBA(245, 252, 255, 255);
    int strength = a->intensity, tint = a->tint * strength / 100;
    int mix = cider ? 132 : (alpha[a->glass] + (standard ? 0 : 100));
    if (a->controls->theme.light) mix = ice ? 42 : 185;
    mix += tint / 3;
    int cover = (100 - strength) * (100 - strength);
    int density = mix + (255 - mix) * cover / 10000;
    int fill_pct = p ? p->glass_fill : 45;
    if (fill_pct <= 45)
        density = density * fill_pct / 45;
    else
        density = density + (220 - density) * (fill_pct - 45) / 55;
    density = clamp(density, 0, 255);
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
    // Depth, refraction strength and opacity resolved via stripped Apple 26A434
    // SIMD assembly (glass_math.S), scaled by user bevel & style overrides.
    static const float material_style[][3] = {{0},
                                              {16, .68f, .76f},
                                              {22, 1.05f, .96f},
                                              {24, 1.32f, .94f},
                                              {24, .65f, .99f},
                                              {26, 1.35f, .96f},
                                              {30, 1.80f, .96f}};
    const float *style = material_style[a->glass];
    const struct preferences *p = a->controls ? &a->controls->view : NULL;
    float bevel_mul = p ? (0.25f + p->glass_bevel * 0.021f) : 1.0f;
    float s = a->scale * zoom(a) * .01f;
    float geometry[] = {left, top, right - left, bottom - top};
    float min_pt = (float)(w < h ? w : h);
    unsigned role = modal ? PEAR_ROLE_POPOVER
                    : a->glass == 3 ? PEAR_ROLE_CLEAR
                    : w > 2 * h ? PEAR_ROLE_DOCK
                    : PEAR_ROLE_REGULAR;
    struct pear_glass_26a434 m26;
    pear_glass_resolve_26a434(&m26, role, min_pt, a->controls ? !a->controls->theme.light : 1u);
    float base_depth = fmaxf(m26.inner_height, style[0]);
    float corner = fminf(pixels(a, radius), fminf(geometry[2], geometry[3]) * .5f);
    float material[] = {corner, base_depth * bevel_mul * s, style[1], style[2] * opacity};
    pear_pack_lens(&a->lenses[a->count++], geometry, material);
}
static bool cider_glass_only(const struct app *a) {
    return a->glass && a->controls && a->controls->view.cider_glass;
}
static void glass_refract_overlay(struct app *a, int x, int y, int w, int h, int radius);
static int glass_with_radius(struct app *a, int x, int y, int w, int h, int radius, enum paint color) {
    radius = clamp(radius, 0, (w < h ? w : h) / 2);
    float side_op = a->controls->view.sidebar * .01f;
    float opacity = color == SIDE_FILL ? (side_op > 0.f ? fmaxf(side_op, 0.72f) : 0.f) : 1.f;
    lens(a, x, y, w, h, radius, opacity, false);
    box(a, x, y, w, h, radius, panel_fill(a, color));
    return radius;
}
static int glass_float(struct app *a, int x, int y, int w, int h, int radius, enum paint color) {
    radius = clamp(radius, 0, (w < h ? w : h) / 2);
    if (a->glass) glass_refract_overlay(a, x, y, w, h, radius);
    return glass_with_radius(a, x, y, w, h, radius, color);
}
static int glass(struct app *a, int x, int y, int w, int h, int base, enum paint color) {
    int radius = a->glass ? clamp(base * a->roundness / 50, 0, (w < h ? w : h) / 2) : 0;
    return glass_with_radius(a, x, y, w, h, radius, color);
}
// Editorial geometry helpers: 1px architectural hairlines and the 2px stamp-accent bar.
static void ring(struct app *a, int x, int y, int w, int h, int radius, int line, uint32_t color);
static void rule_h(struct app *a, int x, int y, int w, uint32_t color) {
    if (w > 0) box(a, x, y, w, 1, 0, color);
}
static void accent_bar(struct app *a, int x, int y, int w) {
    if (w > 0) box(a, x, y, w, 2, 0, LIME);
}
static uint32_t on_accent(uint32_t c) {
    float r = linear_rgb(c & 255), g = linear_rgb(c >> 8 & 255), b = linear_rgb(c >> 16 & 255);
    float lum = .2126f * r + .7152f * g + .0722f * b;
    return lum > .32f ? RGBA(17, 17, 20, 255) : RGBA(253, 250, 249, 255);
}
#define RULE_SOFT PAINT(TEXT_INK, CONTRAST ? 64 : 28)
#define RULE_STRONG PAINT(TEXT_INK, CONTRAST ? 110 : 52)
static int matte_panel(struct app *a, int x, int y, int w, int h, int base, enum paint color) {
    int r = clamp(base * a->roundness / 50, 2, (w < h ? w : h) / 2);
    int alpha_byte = color == SIDE_FILL ? clamp(178 + a->controls->view.sidebar * 70 / 100, 178, 248) : 242;
    box(a, x, y, w, h, r, PAINT(color, alpha_byte));
    ring(a, x, y, w, h, r, 1, RULE_SOFT);
    return r;
}
static inline void sample_overlay_bilerp(const uint32_t *buf, int sw, int sh, float fx, float fy,
                                         float out[4]) {
    if (fx < 0.f) fx = 0.f;
    if (fy < 0.f) fy = 0.f;
    if (fx > (float)(sw - 1)) fx = (float)(sw - 1);
    if (fy > (float)(sh - 1)) fy = (float)(sh - 1);
    int x0 = (int)fx, y0 = (int)fy;
    int x1 = x0 + 1 < sw ? x0 + 1 : x0;
    int y1 = y0 + 1 < sh ? y0 + 1 : y0;
    float tx = fx - (float)x0, ty = fy - (float)y0;
    float w00 = (1.f - tx) * (1.f - ty), w10 = tx * (1.f - ty);
    float w01 = (1.f - tx) * ty, w11 = tx * ty;
    uint32_t p00 = buf[y0 * sw + x0], p10 = buf[y0 * sw + x1];
    uint32_t p01 = buf[y1 * sw + x0], p11 = buf[y1 * sw + x1];
    out[0] = (p00 & 255) * w00 + (p10 & 255) * w10 + (p01 & 255) * w01 + (p11 & 255) * w11;
    out[1] = ((p00 >> 8) & 255) * w00 + ((p10 >> 8) & 255) * w10 + ((p01 >> 8) & 255) * w01 +
             ((p11 >> 8) & 255) * w11;
    out[2] = ((p00 >> 16) & 255) * w00 + ((p10 >> 16) & 255) * w10 + ((p01 >> 16) & 255) * w01 +
             ((p11 >> 16) & 255) * w11;
    out[3] = (p00 >> 24) * w00 + (p10 >> 24) * w10 + (p01 >> 24) * w01 + (p11 >> 24) * w11;
}
// Branchless 4-cycle parabolic sine approximation in [-1, 1] for Clear Ice facet ripple.
static inline float fast_wave(float t) {
    t -= floorf(t);
    float x = t * 4.f - 2.f; // [-2, 2]
    float y = 2.f - fabsf(x);
    return (y * 2.f - 2.f) * (1.f - 0.14f * fabsf(y * 2.f - 2.f));
}
struct blur_h_job {
    const uint32_t *src;
    uint32_t *dst;
    uint32_t w, r, recip;
};
static void blur_h_rows(void *ctx, int from, int to) {
    const struct blur_h_job *j = ctx;
    for (int y = from; y < to; y++) {
        size_t off = (size_t)y * j->w;
        pear_overlay_blur_row_h(j->src + off, j->dst + off, j->w, j->r, j->recip);
    }
}
struct blur_v_job {
    const uint32_t *src;
    uint32_t *dst;
    int w, h, r;
    uint32_t recip;
};
static void blur_v_cols(void *ctx, int from, int to) {
    const struct blur_v_job *j = ctx;
    int w = j->w, h = j->h, r = j->r, hm1 = h - 1;
    uint32_t recip = j->recip;
    // Walk contiguous blocks instead of striding down the whole
    // image for every pixel. Each lane maintains its own vertical sum.
    enum { LANES = 128 };
    for (int x = from; x < to; x += LANES) {
        int n = to - x < LANES ? to - x : LANES;
        uint32_t rb[LANES] = {0}, ga[LANES] = {0};
        const uint32_t mask = 0x00ff00ff;
        for (int y = -r; y <= r; ++y) {
            const uint32_t *row = j->src + clamp(y, 0, hm1) * w + x;
            for (int i = 0; i < n; ++i) {
                rb[i] += row[i] & mask;
                ga[i] += (row[i] >> 8) & mask;
            }
        }
        for (int y = 0; y < h; ++y) {
            uint32_t *out = j->dst + y * w + x;
            const uint32_t *sub = j->src + clamp(y - r, 0, hm1) * w + x;
            const uint32_t *add = j->src + clamp(y + r + 1, 0, hm1) * w + x;
            for (int i = 0; i < n; ++i) {
                uint32_t u = rb[i], v = ga[i];
                out[i] = RGBA(((u & 65535) * recip) >> 16, ((v & 65535) * recip) >> 16,
                              ((u >> 16) * recip) >> 16, ((v >> 16) * recip) >> 16);
                rb[i] += (add[i] & mask) - (sub[i] & mask);
                ga[i] += ((add[i] >> 8) & mask) - ((sub[i] >> 8) & mask);
            }
        }
    }
}
struct refract_job {
    const uint32_t *buf;
    uint32_t *overlay;
    unsigned stride;
    int x0, y0, x1, sx0, sy0, bw, bh;
    float cx, cy, hw, hh, cr, bevel_px, max_refract, mag, disp, keep;
    float ice_ripple, inv_cell, sample_scale;
    bool ice, fast;
};
// Q8 bilinear weights, two channels per multiply. Packed channel sums
// (including the rounding bias) never exceed 255 * 256 + 128.
static inline uint32_t glass_mix(uint32_t a, uint32_t b, unsigned t) {
    const uint32_t m = 0x00ff00ffu, bias = 0x00800080u;
    uint32_t rb = (a & m) * (256 - t) + (b & m) * t + bias;
    uint32_t ga = ((a >> 8) & m) * (256 - t) + ((b >> 8) & m) * t + bias;
    return ((rb >> 8) & m) | (ga & ~m);
}
static inline uint32_t glass_sample(const struct refract_job *j, int u, int v) {
    u = clamp(u, 0, (j->bw - 1) * 256 - 1);
    v = clamp(v, 0, (j->bh - 1) * 256 - 1);
    const uint32_t *p = j->buf + (v >> 8) * j->bw + (u >> 8);
    // Most of the substrate between glyphs is a uniform scrim.
    const uint32_t *q = p + j->bw;
    if (!((p[0] ^ p[1]) | (p[0] ^ q[0]) | (p[0] ^ q[1]))) return p[0];
    return glass_mix(glass_mix(p[0], p[1], u & 255), glass_mix(q[0], q[1], u & 255), v & 255);
}
// Outside the bevel the normal and dispersion have no effect. Interpolate
// the smooth displacement over short spans, never the actual image.
static inline void refract_center(const struct refract_job *j, uint32_t *dst, int lo, int hi, float py, float uy) {
    int keep = (int)(j->keep * 256 + .5f);
    int u = 0, v = 0;
    for (int x = lo; x < hi + 8; x += 8) {
        float px = x + .5f - j->cx;
        float dx = 0, dy = 0;
        if (j->ice_ripple > .01f) {
            float a = (px * .92f + py * .39f) * j->inv_cell;
            float b = (py * .92f - px * .39f) * j->inv_cell;
            dx = fast_wave(a) * fast_wave(b * .7f + .25f) * j->ice_ripple;
            dy = fast_wave(a * .8f + .25f) * fast_wave(b) * j->ice_ripple;
        }
        int un = (int)(((x - j->sx0) - px * j->mag + dx) * j->sample_scale * 2048);
        int vn = (int)((uy + dy) * j->sample_scale * 2048);
        if (x > lo) {
            int du = (un - u) / 8, dv = (vn - v) / 8;
            for (int i = x - 8; i < x && i < hi; ++i, u += du, v += dv)
                dst[i] = glass_mix(0, glass_sample(j, u / 8, v / 8), keep);
        }
        u = un;
        v = vn;
    }
}
static void refract_rows(void *ctx, int from, int to) {
    const struct refract_job *j = ctx;
    float hw_cr = j->hw - j->cr, hh_cr = j->hh - j->cr;
    float inv_bevel = j->bevel_px > 0.f ? (1.f / j->bevel_px) : 0.f;
    float sc = j->sample_scale;
    for (int rel = from; rel < to; rel++) {
        int gy = j->y0 + rel;
        uint32_t *dst_row = j->overlay + (size_t)gy * j->stride;
        float py_f = ((float)gy + .5f) - j->cy;
        float qy = fabsf(py_f) - hh_cr;
        float oy = qy > 0.f ? qy : 0.f;
        float uy_base = (float)(gy - j->sy0) - py_f * j->mag;
        int pad = (int)ceilf(fmaxf(j->cr, j->bevel_px));
        int lo = j->x0 + pad, hi = j->x1 - pad;
        bool span = j->fast && lo < hi && fabsf(py_f) <= j->hh - pad;
        for (int gx = j->x0; gx < j->x1; gx++) {
            if (span && gx == lo) {
                refract_center(j, dst_row, lo, hi, py_f, uy_base);
                gx = hi - 1;
                continue;
            }
            float px_f = ((float)gx + .5f) - j->cx;
            float qx = fabsf(px_f) - hw_cr;
            float ox = qx > 0.f ? qx : 0.f;
            float outside = (ox > 0.f || oy > 0.f) ? sqrtf(ox * ox + oy * oy) : 0.f;
            float inside = fminf(fmaxf(qx, qy), 0.f);
            float d = outside + inside - j->cr;
            float cov = 0.5f - d;
            if (cov <= 0.f) continue;
            if (cov > 1.f) cov = 1.f;
            float nx = 0.f, ny = 0.f;
            if (outside > 1e-4f) {
                float inv_o = 1.f / outside;
                nx = copysignf(ox, px_f) * inv_o;
                ny = copysignf(oy, py_f) * inv_o;
            } else if (qx > qy) {
                nx = px_f >= 0.f ? 1.f : -1.f;
            } else {
                ny = py_f >= 0.f ? 1.f : -1.f;
            }
            float d_in = d < 0.f ? -d : 0.f;
            float edge = (d_in < j->bevel_px) ? (1.f - d_in * inv_bevel) : 0.f;
            float bend = j->max_refract * (edge * edge);
            float fx = 0.f, fy = 0.f;
            if (j->ice_ripple > 0.01f) {
                float u1 = (px_f * 0.92f + py_f * 0.39f) * j->inv_cell;
                float u2 = (-px_f * 0.39f + py_f * 0.92f) * j->inv_cell;
                fx = fast_wave(u1) * fast_wave(u2 * 0.7f + 0.25f) * j->ice_ripple;
                fy = fast_wave(u1 * 0.8f + 0.25f) * fast_wave(u2) * j->ice_ripple;
            }
            float ux = ((float)(gx - j->sx0) - px_f * j->mag + fx) * sc;
            float uy = (uy_base + fy) * sc;
            float bsc = bend * sc;
            float g_px[4], r_px[4], b_px[4];
            sample_overlay_bilerp(j->buf, j->bw, j->bh, ux - nx * bsc, uy - ny * bsc, g_px);
            float rr, gg = g_px[1], bb, aa = g_px[3];
            if (j->disp > 0.01f && bend > 0.4f) {
                sample_overlay_bilerp(j->buf, j->bw, j->bh, ux - nx * bsc * (1.f + j->disp),
                                      uy - ny * bsc * (1.f + j->disp), r_px);
                sample_overlay_bilerp(j->buf, j->bw, j->bh, ux - nx * bsc * (1.f - j->disp),
                                      uy - ny * bsc * (1.f - j->disp), b_px);
                rr = r_px[0];
                bb = b_px[2];
                aa = (r_px[3] + g_px[3] + b_px[3]) * (1.f / 3.f);
            } else {
                rr = g_px[0];
                bb = g_px[2];
            }
            rr *= j->keep;
            gg *= j->keep;
            bb *= j->keep;
            aa *= j->keep;
            if (j->ice && edge > 0.1f && aa > 4.f) {
                float cool = edge * 0.18f;
                gg = fminf(255.f, gg + aa * cool * 0.35f);
                bb = fminf(255.f, bb + aa * cool * 0.65f);
            }
            if (aa > 210.f) {
                float asc = 210.f / aa;
                rr *= asc;
                gg *= asc;
                bb *= asc;
                aa = 210.f;
            }
            if (cov < 1.f) {
                uint32_t orig = dst_row[gx];
                float ic = 1.f - cov;
                rr = (orig & 255) * ic + rr * cov;
                gg = ((orig >> 8) & 255) * ic + gg * cov;
                bb = ((orig >> 16) & 255) * ic + bb * cov;
                aa = (orig >> 24) * ic + aa * cov;
            }
            dst_row[gx] = RGBA((uint32_t)clamp((int)(rr + .5f), 0, 255),
                               (uint32_t)clamp((int)(gg + .5f), 0, 255),
                               (uint32_t)clamp((int)(bb + .5f), 0, 255),
                               (uint32_t)clamp((int)(aa + .5f), 0, 255));
        }
    }
}
// Reuse the largest scratch allocation across frames. area_new hints
// for transparent huge pages when the kernel supports them.
static uint32_t *glass_scratch_get(struct graphics *g, size_t pixels_needed) {
    g->menu.plate = NULL; // the next writer takes ownership of this scratch
    size_t bytes = pixels_needed * sizeof(uint32_t);
    if (bytes < 4 * MIB) bytes = 4 * MIB; // triggers MADV_HUGEPAGE in area_new()
    if (!g->glass_scratch.base || g->glass_scratch.size < bytes) {
        area_free(&g->glass_scratch);
        g->glass_scratch = area_new(bytes, false);
    }
    return g->glass_scratch.base;
}
// Assembly + Linux-kernel parallel frosted blur & Clear Ice / Prism refraction
// of live UI overlay content inside floating Liquid Glass surfaces.
static void glass_refract_overlay(struct app *a, int x, int y, int w, int h, int radius) {
    if (!a->glass || !a->overlay || !a->ui || w <= 0 || h <= 0) return;
    struct graphics *g = a->ui;
    int x0 = clamp(pixels(a, x), 0, (int)a->width);
    int y0 = clamp(pixels(a, y), 0, (int)a->height);
    int x1 = clamp(pixels(a, x + w), 0, (int)a->width);
    int y1 = clamp(pixels(a, y + h), 0, (int)a->height);
    if (x1 <= x0 || y1 <= y0) return;
    // Flush queued UI ops only if any op actually overlaps this floating surface.
    if (g->nops && g->ops_lo < y1 && g->ops_hi > y0) ops_flush(a);
    float s = a->scale * zoom(a) * .01f;
    const struct preferences *p = a->controls ? &a->controls->view : NULL;
    bool ice = (p && p->glass_recipe == GLASS_RECIPE_ICE) || a->diffusion <= 8;
    bool prism = (p && p->glass_recipe == GLASS_RECIPE_PRISM) || a->glass == 6;
    float refract_scale = p ? (p->glass_refract <= 50 ? p->glass_refract * 0.02f
                                                      : 1.0f + (p->glass_refract - 50) * 0.036f)
                            : 1.0f;
    float bevel_scale = p ? (0.35f + p->glass_bevel * 0.014f) : 1.0f;
    float disp = p ? p->glass_dispersion * 0.0022f : 0.05f;
    if (ice) disp = fminf(fmaxf(disp, 0.07f), 0.13f);
    if (prism) disp = fminf(fmaxf(disp * 1.4f, 0.16f), 0.26f);
    int blur_r = ice ? 0 : clamp((int)lroundf((1.5f + a->diffusion * 0.075f) * s), 1, 16);
    float max_refract = fminf(fmaxf((ice ? 9.5f : 8.5f) * refract_scale * s,
                                    (refract_scale > 0.05f ? 2.5f * s : 0.f)),
                              20.f * s);
    int pad = blur_r * 2 + (int)ceilf(max_refract * (1.f + disp)) + 4;
    int sx0 = clamp(x0 - pad, 0, (int)a->width), sy0 = clamp(y0 - pad, 0, (int)a->height);
    int sx1 = clamp(x1 + pad, 0, (int)a->width), sy1 = clamp(y1 + pad, 0, (int)a->height);
    int sw = sx1 - sx0, sh = sy1 - sy0;
    if (sw <= 2 || sh <= 2 || (size_t)sw * (size_t)sh > 2400000) return;
    // SIMD SSE2/NEON scan: skip immediately if underlying overlay is empty or uniform tint.
    if (!pear_overlay_has_variation(a->overlay + (size_t)sy0 * a->width + (size_t)sx0,
                                    a->width, (uint32_t)sw, (uint32_t)sh))
        return;
    bool half = !ice && blur_r >= 3 && sw >= 8 && sh >= 8;
    int bw = half ? (sw >> 1) : sw;
    int bh = half ? (sh >> 1) : sh;
    size_t bcount = (size_t)bw * (size_t)bh;
    uint32_t *buf = glass_scratch_get(g, bcount * (blur_r > 0 ? 2 : 1));
    if (!buf) return;
    if (half) {
        pear_overlay_downsample2x(a->overlay + (size_t)sy0 * a->width + (size_t)sx0,
                                  a->width, buf, (uint32_t)bw, (uint32_t)bh);
    } else {
        for (int row = 0; row < bh; row++) {
            memcpy(buf + (size_t)row * (size_t)bw,
                   a->overlay + (size_t)(sy0 + row) * a->width + (size_t)sx0,
                   (size_t)bw * sizeof *buf);
        }
    }
    if (blur_r > 0) {
        uint32_t *tmp = buf + bcount;
        int br = half ? clamp(blur_r / 2, 1, 14) : clamp(blur_r, 1, 16);
        uint32_t recip = (65536u + (uint32_t)(2 * br + 1) / 2u) / (uint32_t)(2 * br + 1);
        struct blur_h_job hj = {buf, tmp, (uint32_t)bw, (uint32_t)br, recip};
        raster_rows(blur_h_rows, &hj, bh, (size_t)bw * sizeof(uint32_t));
        struct blur_v_job vj = {tmp, buf, bw, bh, br, recip};
        raster_rows(blur_v_cols, &vj, bw, (size_t)bh * sizeof(uint32_t));
        if (!half && br >= 3) {
            int br2 = clamp(br * 2 / 3, 1, 16);
            uint32_t recip2 = (65536u + (uint32_t)(2 * br2 + 1) / 2u) / (uint32_t)(2 * br2 + 1);
            hj.r = (uint32_t)br2;
            hj.recip = recip2;
            raster_rows(blur_h_rows, &hj, bh, (size_t)bw * sizeof(uint32_t));
            vj.r = br2;
            vj.recip = recip2;
            raster_rows(blur_v_cols, &vj, bw, (size_t)bh * sizeof(uint32_t));
        }
    }
    float hw = (float)(x1 - x0) * .5f, hh = (float)(y1 - y0) * .5f;
    float cr = fminf((float)pixels(a, radius), fminf(hw, hh));
    struct refract_job rj = {
        .buf = buf,
        .overlay = a->overlay,
        .stride = a->width,
        .x0 = x0,
        .y0 = y0,
        .x1 = x1,
        .sx0 = sx0,
        .sy0 = sy0,
        .bw = bw,
        .bh = bh,
        .cx = (float)(x0 + x1) * .5f,
        .cy = (float)(y0 + y1) * .5f,
        .hw = hw,
        .hh = hh,
        .cr = cr,
        .bevel_px = fminf(fminf(hw, hh) * .92f, fmaxf(14.f * bevel_scale * s, cr * .75f)),
        .max_refract = max_refract,
        .mag = p ? p->glass_magnify * 0.0014f : 0.f,
        .disp = disp,
        .keep = (p && p->cider_glass) ? 0.52f : ice ? 0.62f : 0.66f,
        .ice_ripple = ice ? (0.85f * refract_scale * s) : 0.f,
        .inv_cell = 0.008f / fmaxf(s, 0.5f),
        .sample_scale = half ? 0.5f : 1.0f,
        .ice = ice, .fast = !g->full_glass,
    };
    raster_compute(refract_rows, &rj, y1 - y0, (size_t)(x1 - x0) * sizeof(uint32_t) * 8);
}
static void icon(struct app *a, int x, int y, int size, enum icon_id id, uint32_t color);
static bool draw_cover(struct app *a, const struct song *song, int x, int y, int size, int r) {
    int m_dim = 0;
    const uint32_t *m_px = NULL;
    if (a->motion_cover && a->have_song && song &&
        (song == &a->current || (song->id[0] && !strcmp(song->id, a->current.id)))) {
        m_px = motion_cover_frame(a->motion_cover, &m_dim);
    }
    struct art *im = m_px ? NULL : cover(a, song);
    if (m_px && m_dim > 0)
        tile(a, x, y, size, size, r, 0, m_px, m_dim, 0);
    else if (im && im->pixels)
        tile(a, x, y, size, size, r, 0, im->pixels, COVER, 0);
    else
        return false;
    return true;
}
// Use the same quiet surface while a cover loads and when none is available.
static void art_placeholder(struct app *a, int x, int y, int size, int r, enum icon_id glyph) {
    box(a, x, y, size, size, r, FAINT);
    icon(a, x + size / 2, y + size / 2, clamp(size / 3, 12, 36), glyph,
         PAINT(TEXT_INK, CONTRAST ? 192 : 100));
}
// Match catalog and library sizes of the same Apple artwork, leaving
// unrelated local image names distinct. No image buffer crosses a frame.
static bool moving_sleeve(struct app *a, const struct song *s, int x, int y, int size, bool feature) {
    struct graphics *g = a->ui;
    if (!g->sleeves.enabled || size < 96 || !s || !*s->art || !g->clip_bottom ||
        y + size / 2 < g->clip_top || y + size / 2 >= g->clip_bottom) return false;
    const char *tail = strrchr(s->art, '/');
    if (!tail || (!strstr(tail, "bb.jpg") && !strstr(tail, "{w}"))) tail = s->art + strlen(s->art);
    uint64_t key = 1469598103934665603ull;
    for (const char *p = s->art; p < tail; ++p) key = (key ^ (unsigned char)*p) * 1099511628211ull;
    struct sleeve_rect r = {key, x, y, size, feature};
    if (!sleeve_place(&g->sleeves, a->motion, &r)) return false;
    g->transfer.rect = r;
    g->transfer.song = *s;
    return true;
}

static void art_rounded(struct app *a, const struct song *song, int x, int y, int size, int r, int index) {
    if (size >= 96 && moving_sleeve(a, song, x, y, size, false)) return;
    if (!draw_cover(a, song, x, y, size, r)) {
        if (index < 0 && song == &a->current && size <= 56)
            icon(a, x + size / 2, y + size / 2, size * 3 / 4, ICON_PEAR, WHITE);
        else
            art_placeholder(a, x, y, size, r, r == size / 2 ? ICON_USER :
                            song && song->collection[0] == 'p' ? ICON_LIST : ICON_MUSIC);
    }
    ring(a, x, y, size, size, r, 1, RULE_SOFT);
}
static void art(struct app *a, const struct song *song, int x, int y, int size, int index) {
    art_rounded(a, song, x, y, size, 3, index);
}
static void stamp(char out[16], double seconds) {
    int n = isfinite(seconds) ? clamp((int)fmin(86400, fmax(0, seconds)), 0, 86400) : 0;
    snprintf(out, 16, "%d:%02d", n / 60, n % 60);
}
static bool cider_stage_mode(const struct app *a) {
    return a->controls && a->controls->view.cider_player_layout == 2 && !a->mini;
}
static int foot_reserve(const struct app *a) { return ui_top_player(a) ? 12 : 112; }
static int content_bottom(const struct app *a, int h) {
    return ui_top_player(a) ? h - 12 : h - 140;
}
static int side_foot_reserve(const struct app *a) {
    return (ui_top_player(a) || cider_stage_mode(a)) ? 12 : 112;
}
// Live spectrum energy in [0..1] for band i of n: uses Studio's real 28-band
// DSP FFT when active, or rhythmic multi-harmonic playback motion when streaming.
static float vis_band(struct app *a, int i, int n) {
    if (n <= 0) return 0.f;
    bool have_dsp = false;
    for (int k = 0; k < 28; k++)
        if (a->controls && a->controls->spectrum[k] > 2) {
            have_dsp = true;
            break;
        }
    if (have_dsp) {
        int idx = clamp(i * 28 / n, 0, 27);
        return clamp(a->controls->spectrum[idx], 0, 100) / 100.f;
    }
    double t = a->playing ? seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now()) : 0.7;
    float u = (i + 0.5f) / (float)n;
    float env = 0.45f + 0.55f * sinf(u * 3.14159265f);
    float w1 = 0.5f + 0.5f * sinf((float)(t * 5.2 + i * 0.78));
    float w2 = 0.5f + 0.5f * cosf((float)(t * 8.9 - i * 1.31));
    float w3 = 0.5f + 0.5f * sinf((float)(t * 3.1 + i * 0.41));
    float v = env * (0.45f * w1 + 0.35f * w2 + 0.20f * w3);
    return a->playing ? port_clamp(v, 0.08f, 1.0f) : port_clamp(v * 0.42f, 0.06f, 0.45f);
}
// Cider PlayerBarVisualizer (Bars / Wave / Glow) styled in Japanese Editorial accent ink.
static void player_visualizer(struct app *a, int x, int y, int w, int h) {
    int look = a->controls ? a->controls->view.cider_bar_vis : 0;
    if (look <= 0 || w < 48 || h < 8) return;
    if (look == 1) { // Bars
        int n = clamp(w / 10, 12, 32);
        int gap = 3, bw = clamp((w - (n - 1) * gap) / n, 2, 7);
        int total = n * bw + (n - 1) * gap, sx = x + (w - total) / 2;
        for (int i = 0; i < n; i++) {
            float v = vis_band(a, i, n);
            int bh = clamp((int)lroundf(v * (h - 2)), 2, h - 2);
            int bx = sx + i * (bw + gap), by = y + h - bh;
            box(a, bx, by, bw, bh, 1, PAINT(ACCENT_INK, 155));
            box(a, bx, by, bw, 2, 0, LIME);
        }
    } else if (look == 2) { // Wave
        int n = clamp(w / 6, 18, 56);
        int step = w / n;
        int cy = y + h / 2;
        for (int i = 0; i < n; i++) {
            float v = vis_band(a, i, n);
            int hh = clamp((int)lroundf(v * (h / 2 - 1)), 1, h / 2);
            int bx = x + i * step;
            box(a, bx, cy - hh, clamp(step - 1, 2, 4), hh * 2, 1, PAINT(ACCENT_INK, 120));
            box(a, bx, cy - 1, clamp(step - 1, 2, 4), 2, 0, LIME);
        }
    } else { // Glow
        float bass = vis_band(a, 2, 16), mid = vis_band(a, 7, 16);
        int a1 = clamp((int)(34 + 54 * bass), 16, 110);
        int a2 = clamp((int)(20 + 40 * mid), 10, 80);
        int gw = clamp((int)(w * (0.45f + 0.45f * bass)), 40, w);
        box(a, x + (w - gw) / 2, y + h - 5, gw, 5, 2, PAINT(ACCENT_INK, a1));
        box(a, x + w / 8, y + h - 2, w * 3 / 4, 2, 1, PAINT(ACCENT_INK, a2));
    }
}
static int seek_width(int w) { return clamp(w - 850, 200, 360); }
static void timeline(struct app *a, int x, int y) {
    int bw = seek_width(ui_coord(a, a->width / a->scale)), left = x - bw / 2, mid = y + 25;
    double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
    char l[16], r[16];
    stamp(l, shown);
    stamp(r, a->duration);
    text_tab(a, left - 46, y + 30, 46, 12, GRAY, l, false);
    text_tab(a, x + bw / 2 + 12, y + 30, 46, 12, GRAY, r, false);
    // Razor hairline scrubber with crisp architectural playhead notch.
    struct motion *m = a->motion;
    float lift = a->seekbar.dragging ? 1 : 0;
    if (m && !m->reduced && a->duration > 0) {
        float hover = motion_same(m->hot, SEEK, 0, x, mid)   ? m->hover :
                      motion_same(m->old, SEEK, 0, x, mid) ? m->previous : 0;
        lift = fmaxf(lift, hover);
    }
    int th = 2 + (int)lroundf(2 * lift), top = mid - th / 2;
    uint32_t bar_col = a->controls && a->controls->view.cider_progress_accent ? LIME : WHITE;
    box(a, left, top, bw, th, 0, RULE_STRONG);
    if (a->duration > 0) {
        int fill = (int)lround(fmin(1, fmax(0, shown / a->duration)) * bw);
        box(a, left, top, fill, th, 0, bar_col);
        int mh = 6 + (int)lroundf(6 * lift);
        box(a, left + fill - 1, mid - mh / 2, 2, mh, 0, bar_col);
    }
}
// Only the clock and played fraction changed. Keep the page, hit map and
// lenses from the last full frame.
static void mojave_lcd(struct app *a, int x, int y, int w);
static bool words_shown(const struct app *a, int w, int h);
bool compose_progress(struct app *a, int32_t region[4]) {
    if (zoom(a) != 100 || cider_stage_mode(a) || a->tip_drawn || a->drop.dragging ||
        (a->controls && a->controls->view.cider_bar_vis != 0))
        return false;
    int sc = a->scale, w = a->width / sc, h = a->height / sc;
    if (w < 820 || h < 632 || a->controls->sheet != HIDDEN || a->mini) return false;
    // Each second's tick redraws the lyrics too, which is how they notice
    // the next line coming.
    if (words_shown(a, w, h) && a->have_song && lyrics_count(a)) return false;
    if (ui_top_player(a)) {
        // The glass field and shadow stay cached behind the transport.
        struct hit b = a->ui->mojave;
        if (!b.w || !a->have_song || a->duration <= 0 || (a->motion && a->motion->shade)) return false;
        int32_t rect[4] = {b.x * sc, b.y * sc, (b.x + b.w) * sc, (b.y + b.h) * sc};
        memcpy(region, rect, sizeof rect);
        if (region[0] < 0 || region[1] < 0 || region[2] > (int)a->width || region[3] > (int)a->height)
            return false;
        int hits = a->nhits;
        unsigned count = a->count;
        a->ui->pref_overlay = NULL;
        fill_rect(a, region[0], region[1], region[2], region[3], 0);
        mojave_lcd(a, b.x, b.y, b.w);
        ops_flush(a);
        a->nhits = hits;
        a->count = count;
        return true;
    }
    int x = w / 2, y = h - 60;
    int half = seek_width(w) / 2;
    int32_t box_px[4] = {(x - half - 46) * sc, (y + 16) * sc, (x + half + 58) * sc, (y + 35) * sc};
    pear_expand(region, box_px, 2 * sc);
    uint32_t fill = 0;
    over(&fill, panel_fill(a, PLAYER_FILL), 255);
    a->ui->pref_overlay = NULL;
    fill_rect(a, region[0], region[1], region[2], region[3], fill);
    timeline(a, x, y);
    ops_flush(a);
    return true;
}
// Icons are cached as coverage at each drawn size, next to the glyphs.
// A capsule with a U-shaped cradle and stand, in the 72 px icon grid.
static unsigned mic_sample(int sx, int sy) {
    int x = sx - 36, y = sy - 35, d = y < -18 ? y + 18 : y > 0 ? y : 0;
    int r = x*x + y*y;
    bool body = x*x + d*d <= 121;
    bool arc = y < 0 ? y >= -7 && abs(x) >= 18 && abs(x) <= 22 : r >= 324 && r <= 484;
    bool stand = (abs(x) <= 2 && y >= 20 && y <= 29) || (abs(x) <= 11 && y >= 27 && y <= 31);
    return body || arc || stand ? 255 : 0;
}
// The note is much larger than a toolbar icon. Average its coverage over
// each output pixel so the cut-outs survive small and fractional scales.
static void note_mask(const unsigned char *src, unsigned char *dst, int n) {
    for (int y = 0; y < n; ++y) {
        int top = y * NOTE_SIDE / n, bottom = (y + 1) * NOTE_SIDE / n;
        if (bottom == top) ++bottom;
        for (int x = 0; x < n; ++x) {
            int left = x * NOTE_SIDE / n, right = (x + 1) * NOTE_SIDE / n;
            if (right == left) ++right;
            unsigned area = (right - left) * (bottom - top), sum = 0;
            for (int j = top; j < bottom; ++j)
                for (int i = left; i < right; ++i)
                    sum += src[j * NOTE_SIDE + i];
            *dst++ = (unsigned char)((sum + area / 2) / area);
        }
    }
}
// icon_mask uses face id 31 so it never collides with text_engine faces (0..15).
static const struct glyph *icon_mask(struct app *a, enum icon_id id, int n) {
    struct glyph_cache *cache = a->ui->glyphs;
    uint64_t key = glyph_key(id, n, false, 31, false);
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
    if (id == ICON_PEAR) {
        note_mask(a->ui->note, dst, n);
    } else {
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                unsigned sum = 0;
                for (int dy = 1; dy < 4; dy += 2)
                    for (int dx = 1; dx < 4; dx += 2) {
                        int sx = (4 * i + dx) * 18 / n, sy = (4 * j + dy) * 18 / n;
                        sum += id == ICON_MIC ? mic_sample(sx, sy)
                                              : a->ui->icons[sy * 72 * ICON_COUNT + id * 72 + sx] >> 24;
                    }
                dst[(size_t)j * n + i] = (unsigned char)((sum + 2) / 4);
            }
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
    if (x < 0 || y < 0 || x + n > (int)a->width || y + n > (int)a->height || (id >= ICON_COUNT && id != ICON_MIC && id != ICON_PEAR)) return;
    if (lo >= hi || !(color >> 24)) return;
    const struct glyph *gl = icon_mask(a, id, n);
    if (!gl) return;
    struct mask_job m = {a->overlay, a->ui->glyphs->pixels + gl->offset, a->width, x, y, n, 0, n, lo, color};
    record_rect(a, mask_rows, &m, sizeof m, y + lo, hi - lo, m.x + m.i0, m.x + m.i1);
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
// Keep the same hit target and repeat-one mark on every transport.
static void repeat_button(struct app *a, int x, int y) {
    tool(a, x, y, ICON_REPEAT, a->repeat == REPEAT_OFF ? GRAY : LIME, REPEAT, 0);
    if (a->repeat == REPEAT_ONE) {
        knob(a, x + 9, y - 8, 14, LIME);
        text_tab(a, x + 6, y - 4, 9, 10, on_accent(LIME), "1", true);
    }
}
static void pill(struct app *a, int x, int y, int w, const char *name, enum action op, int arg) {
    int r = 2;
    bool use_glass = a->glass && !cider_glass_only(a);
    if (use_glass)
        r = glass(a, x, y, w, 34, 9, PANEL_FILL);
    else {
        r = cider_glass_only(a) ? clamp(9 * a->roundness / 50, 2, 17) : 2;
        box(a, x, y, w, 34, r, PAINT(TEXT_INK, 22));
        ring(a, x, y, w, 34, r, 1, RULE_STRONG);
    }
    feedback(a, op, arg, x, y, w, 34, r);
    text(a, x + 15, y + 22, w - 22, 13, WHITE, name, true);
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
    if (f->spatial)
        snprintf(out, n, "Dolby Atmos · Headphones");
    else if (f->bitrate)
        snprintf(out, n, "AAC · %d kbps", f->bitrate);
    else
        snprintf(out, n, "AAC");
    return true;
}
// Full pages share the masthead. Only the mini player has its own chrome.
static bool editorial_page(const struct app *a) {
    return !a->mini && a->controls && ui_coord(a, a->width / a->scale) >= 800 &&
           ui_coord(a, a->height / a->scale) >= 560;
}
static int page_margin(int w) { return clamp(w * 43 / 1000, 24, 104); }
static bool library_page(enum page page) {
    return page == LIBRARY || page == HISTORY || page == FAVORITES || page == FILES ||
           page == PLAYLISTS || page == SMART || page == REPLAY;
}

static void stage_deck(struct app *a, int sx, int sw, int h) {
    const struct preferences *p = &a->controls->view;
    // Leave the full scrubber on top and keep the LCD centred as the drawer opens.
    int dh = 88, dy = h - dh - 18;
    int dr = clamp(42 * p->player_round / 100, 2, 42);
    glass_with_radius(a, sx, dy, sw, dh, dr, PLAYER_FILL);
    if (!a->glass) ring(a, sx, dy, sw, dh, dr, 1, RULE_SOFT);
    // Top full-width scrubber: elapsed on left, -remaining on right
    double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
    double rem = a->duration > shown ? a->duration - shown : 0.0;
    char lts[16], rts[20], rem_s[16];
    stamp(lts, shown);
    stamp(rem_s, rem);
    snprintf(rts, sizeof rts, "-%s", rem_s);
    int pad = clamp(dr / 2 + 12, 18, 28);
    int tx = sx + pad, tw = sw - 2 * pad;
    text_tab(a, tx, dy + 20, 42, 11, GRAY, lts, false);
    text_tab(a, sx + sw - pad - 42, dy + 20, 42, 11, GRAY, rts, false);
    int bx = tx + 46, bw = tw - 92, by = dy + 15;
    uint32_t bar_col = p->cider_progress_accent ? LIME : WHITE;
    box(a, bx, by, bw, 3, 1, RULE_STRONG);
    if (a->duration > 0) {
        int fill = (int)lround(fmin(1, fmax(0, shown / a->duration)) * bw);
        box(a, bx, by, fill, 3, 1, bar_col);
        knob(a, bx + fill, by + 1, 8, bar_col);
        reg(a, bx, by - 7, bw, 18, SEEK, 0);
    }
    if (p->cider_bar_vis && bw >= 80) player_visualizer(a, bx, dy + 2, bw, 12);
    // Bottom row: Left transport | Center inset LCD card | Right volume/cast/mini
    int cy = dy + 56;
    bool idle = !a->have_song && !a->pending && !a->tabs[QUEUE].n;
    int lx = tx + 8;
    tool(a, lx, cy, ICON_SHUFFLE, a->shuffle ? LIME : GRAY, SHUFFLE, 0);
    tool(a, lx + 30, cy, ICON_PREVIOUS, idle ? GRAY : WHITE, PREV, 0);
    knob(a, lx + 62, cy, 34, idle ? PAINT(TEXT_INK, 46) : LIME);
    icon(a, lx + 62, cy, 17, a->playing ? ICON_PAUSE : ICON_PLAY, idle ? GRAY : on_accent(LIME));
    reg(a, lx + 45, cy - 17, 34, 34, PLAY, 0);
    tool(a, lx + 94, cy, ICON_NEXT, idle ? GRAY : WHITE, NEXT, 0);
    repeat_button(a, lx + 124, cy);
    int left_end = lx + 144;
    if (sw >= 720) {
        if (a->have_song) tool(a, left_end + 10, cy, ICON_HEART, a->current.favorite ? LIME : GRAY, COMMAND, CMD_HEART);
        tool(a, left_end + 38, cy, ICON_MUSIC, p->lyrics ? LIME : GRAY, COMMAND, CMD_LYRICS);
        left_end += 56;
    }
    // Right controls: volume + output/cast + mini
    int rx = sx + sw - pad;
    if (sw >= 620) {
        int w = ui_coord(a, a->width / a->scale);
        bool drawer = w >= 980 && !words_shown(a, w, h);
        tool(a, rx - 70, cy, ICON_QUEUE, drawer && p->cider_queue_drawer ? LIME : WHITE,
             drawer ? PREF_ACTION : TAB, drawer ? PR_CO_QUEUE_DRAWER : QUEUE);
        rx -= 30;
    }
    int right = sx + sw - pad;
    tool(a, right - 10, cy, ICON_MINI, WHITE, COMMAND, CMD_MINI);
    tool(a, right - 40, cy, ICON_SOUND, WHITE, COMMAND, CMD_OUTPUTS);
    int vbar = sw >= 680 ? 74 : 52;
    int vx = rx - 66 - vbar;
    box(a, vx, cy - 2, vbar, 4, 2, EDGE);
    int vol = (int)round(a->volume * vbar);
    box(a, vx, cy - 2, vol, 4, 2, LIME);
    knob(a, vx + vol, cy, 9, LIME);
    reg(a, vx, cy - 12, vbar, 24, VOLUME, 0);
    tool(a, vx - 20, cy, a->volume ? ICON_VOLUME : ICON_MUTED, WHITE, COMMAND, CMD_MUTE);
    int right_start = vx - 38;
    // Center inset LCD track card
    int avail = right_start - left_end - 16;
    if (avail >= 108) {
        int cw = clamp(avail, 108, 360);
        int cx = clamp(sx + (sw - cw) / 2, left_end + 8, right_start - cw - 8);
        int ch = 44, ctop = cy - ch / 2;
        int cr = a->glass ? clamp(6 * a->roundness / 50, 2, 12) : 3;
        box(a, cx, ctop, cw, ch, cr, PAINT(TEXT_INK, a->glass ? 16 : 22));
        ring(a, cx, ctop, cw, ch, cr, 1, RULE_SOFT);
        if (a->have_song) {
            art(a, &a->current, cx + 5, ctop + 5, 34, -1);
            text(a, cx + 47, ctop + 19, cw - 60, 13, WHITE, a->current.name, true);
            text(a, cx + 47, ctop + 34, cw - 60, 11, GRAY, a->current.artist, false);
            reg(a, cx, ctop, cw, ch, COMMAND, CMD_DETAILS);
            if (song_id(a->current.id)) reg(a, cx + 47, ctop + 21, cw - 60, 18, SONG_ARTIST, -1);
        } else {
            box(a, cx + 5, ctop + 5, 34, 34, 2, PAINT(TEXT_INK, 18));
            icon(a, cx + 22, ctop + 22, 16, ICON_MUSIC, GRAY);
            text(a, cx + 47, ctop + 26, cw - 58, 13, GRAY, "Not playing", false);
        }
    }
}
static void deck(struct app *a, int w, int h) {
    if (ui_top_player(a) || cider_stage_mode(a)) return;
    int x = w / 2, y = h - 70, cy = y - 2;
    const struct preferences *p = &a->controls->view;
    int inset = editorial_page(a) && !p->docked_player ? clamp((w - 1460) / 2, 22, w / 8) : 0;
    // Floating Liquid Glass deck scales independently from sharp (0%) to full pill (100%).
    if (p->docked_player) {
        glass_with_radius(a, 0, h - 104, w, 104, 0, PLAYER_FILL);
        rule_h(a, 0, h - 104, w, RULE_STRONG);
    } else {
        int dr = clamp(46 * p->player_round / 100, 0, 46);
        glass_with_radius(a, 12 + inset, h - 104, w - 24 - 2 * inset, 92, dr, PLAYER_FILL);
        if (!a->glass) ring(a, 12 + inset, h - 104, w - 24 - 2 * inset, 92, dr, 1, RULE_SOFT);
    }
    if (a->have_song)
        art(a, &a->current, 45 + inset, y - 16, 56, -1);
    else {
        box(a, 45 + inset, y - 16, 56, 56, 3, PAINT(TEXT_INK, 16));
        ring(a, 45 + inset, y - 16, 56, 56, 3, 1, RULE_SOFT);
        icon(a, 73 + inset, y + 12, 25, ICON_MUSIC, GRAY);
    }
    int max = x - inset - 184 - seek_width(w) / 2;
    if (a->have_song) {
        text(a, 116 + inset, y + 8, max, 16, WHITE, a->current.name, true);
        char q[64];
        int room = max;
        if (quality(a, q, sizeof q)) {
            int qw = measure(a, q, q + strlen(q), 10) + 16;
            int aw = measure(a, a->current.artist, a->current.artist + strlen(a->current.artist), 13);
            int at = 116 + inset + (aw + 6 < max - qw - 8 ? aw + 6 : max - qw - 8) + 8;
            if (qw + 40 <= max) {
                room = at - 8 - 116 - inset;
                ring(a, at, y + 16, qw, 17, 2, 1, RULE_STRONG);
                text_tab(a, at + 8, y + 28, qw - 12, 10, GRAY, q, false);
            }
        }
        text(a, 116 + inset, y + 28, room, 13, GRAY, a->current.artist, false);
    } else
        text(a, 116 + inset, y + 18, max, 15, GRAY, "Not playing", false);
    if (a->have_song) reg(a, 42 + inset, y - 16, max + 78, 56, COMMAND, CMD_DETAILS);
    if (a->have_song && song_id(a->current.id)) reg(a, 116 + inset, y + 12, max, 22, SONG_ARTIST, -1);
    struct motion *m = a->motion;
    float down = m && motion_same(m->down, PLAY, 0, x, cy) ? m->pressure : 0;
    float hot = m && motion_same(m->hot, PLAY, 0, x, cy) ? m->hover : 0;
    // With nothing to play, the transport rests in grey rather than
    // inviting a press that does nothing.
    bool idle = !a->have_song && !a->pending && !a->tabs[QUEUE].n;
    knob(a, x, cy, 46 + 2 * (int)lroundf(hot - 3 * down), idle ? PAINT(TEXT_INK, 46) : LIME);
    icon(a, x, cy, 23 - (int)lroundf(3 * down), a->playing ? ICON_PAUSE : ICON_PLAY, idle ? GRAY : on_accent(LIME));
    reg(a, x - 23, cy - 23, 46, 46, PLAY, 0);
    tool(a, x - 102, cy, ICON_SHUFFLE, a->shuffle ? LIME : GRAY, SHUFFLE, 0);
    tool(a, x - 52, cy, ICON_PREVIOUS, idle ? GRAY : WHITE, PREV, 0);
    tool(a, x + 52, cy, ICON_NEXT, idle ? GRAY : WHITE, NEXT, 0);
    repeat_button(a, x + 102, cy);
    timeline(a, x, y + 10);
    if (p->cider_bar_vis) {
        int vw = seek_width(w);
        player_visualizer(a, x - vw / 2, y + 12, vw, 18);
    }
    if (a->duration > 0) reg(a, x - seek_width(w) / 2, y + 24, seek_width(w), 22, SEEK, 0);
    int z = w - inset - 62, bar = w < 986 ? 58 : 85;
    tool(a, z, y + 12, ICON_MINI, WHITE, COMMAND, CMD_MINI);
    int start = z - 24 - bar;
    box(a, start, y + 10, bar, 4, 2, EDGE);
    int vol = (int)round(a->volume * bar);
    box(a, start, y + 10, vol, 4, 2, LIME);
    knob(a, start + vol, y + 12, 10, LIME);
    reg(a, start, y - 2, bar, 28, VOLUME, 0);
    tool(a, start - 25, y + 12, a->volume ? ICON_VOLUME : ICON_MUTED, WHITE, COMMAND, CMD_MUTE);
    tool(a, start - 64, y + 12, ICON_QUEUE, a->page == QUEUE ? LIME : WHITE, TAB, QUEUE);
    if (w >= 912 && p->cider_quick_actions)
        tool(a, start - 104, y + 12, ICON_TIMER, a->controls->sleep ? LIME : WHITE, OPEN_PANEL, TIMER);
    if (w > 1040 && a->have_song && p->cider_quick_actions)
        tool(a, x - 162, y - 3, ICON_HEART, a->current.favorite ? LIME : WHITE, COMMAND, CMD_HEART);
}
static const char *const names[PAGES] = {
    "New",   "Search",    "Apple Library", "History",      "Favourite Songs", "Downloads",  "Radio",
    "Queue", "Playlists", "Home",          "Music videos", "Smart playlists", "Preferences",
    "Album", "Concerts", "Replay", "Widget board"};
static void highlight(struct app *a, int x, int y, int w, int h, int radius, uint32_t fill) {
    box(a, x, y, w, h, radius, fill);
    glint(a, x, y, w, h, radius, 96);
}
enum { BAR = 78, COMPACT_INDEX = 68 };
// Keep the contents in the same place when changing sections. A drawer
// can compress the margin to icons, but never remove selected destinations.
static int index_width(const struct app *a, int span) {
    if (a->hide_side) return 0;
    if (a->controls->view.compact_side || span < 682) return COMPACT_INDEX;
    return clamp(span / 5, 202, 244);
}
static int words_width(int w) { return clamp(w * 27 / 100, 300, 420); }
static int queue_drawer_width(int w) { return clamp(w * 22 / 100, 248, 296); }
static bool words_shown(const struct app *a, int w, int h) {
    const struct preferences *p = &a->controls->view;
    if (p->hide_empty && (!a->have_song || !lyrics_count(a))) return false;
    return p->lyrics && !a->mini && w >= 800 && h >= 560;
}
static bool queue_drawer_shown(const struct app *a, int w, int h) {
    const struct preferences *p = &a->controls->view;
    if (a->mini || w < 980 || h < 560 || words_shown(a, w, h)) return false;
    return p->cider_queue_drawer;
}
// Lyric sizes from Preferences, in percent of the column's own.
static int lyric_scale(const struct app *a, int size) {
    static const int scale[] = {85, 100, 118, 136};
    return size * scale[clamp(a->controls->view.lyric_size, 0, 3)] / 100;
}
// The page sits between the sidebar and the right-hand drawer (lyrics or Playing Next).
// When the window is too narrow to give the page 480 px, lyrics float over it instead.
static bool columns(const struct app *a, int w, int h, int *x, int *end) {
    *x = editorial_page(a) ? page_margin(w) : 30;
    *end = w - *x;
    bool docked = false;
    if (words_shown(a, w, h)) {
        int edge = w - 36 - words_width(w);
        // A very narrow window can use the floating lyrics presentation.
        if (edge - *x - index_width(a, edge - *x) >= 480) *end = edge, docked = true;
    } else if (queue_drawer_shown(a, w, h)) {
        *end = w - 36 - queue_drawer_width(w);
        docked = true;
    }
    if (editorial_page(a)) *x += index_width(a, *end - *x);
    return docked;
}
// An antialiased outline of a rounded box, `line` px wide inside its edge.
struct ring_job {
    uint32_t *origin;
    size_t pitch;
    int w, h, start;
    int radius, line;
    uint32_t color;
};
static void ring_rows(void *ctx, int from, int to) {
    const struct ring_job *r = ctx;
    const int rad = r->radius, line = r->line, w = r->w;
    for (int j = r->start + from; j < r->start + to; j++) {
        uint32_t *row = r->origin + (size_t)j * r->pitch;
        int edge = j < r->h - j - 1 ? j : r->h - j - 1;
        // The straight runs are aligned to device pixels. Only the paired
        // corners need a signed distance and partial coverage.
        int corner = edge < rad ? rad : 0;
        if (edge < line) {
            over_span(row + corner, w - 2 * corner, r->color, false);
        } else if (line > corner) {
            int span = line < w / 2 ? line : w / 2;
            over_span(row + corner, span - corner, r->color, false);
            over_span(row + w - span, span - corner, r->color, false);
            if ((w & 1) && line > w / 2) over(row + span, r->color, 255);
        }
        for (int i = 0; i < corner; i++) {
            float out = hypotf(rad - i - .5f, rad - edge - .5f) - rad;
            float cover = fminf(.5f - out, out + line + .5f);
            if (cover <= 0) continue;
            int alpha = cover >= 1 ? 255 : (int)(cover * 255);
            over(row + i, r->color, alpha);
            over(row + w - 1 - i, r->color, alpha);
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
                           clamp(pixels(a, radius), 0, (w < h ? w : h) / 2), pixels(a, line), color};
    record_rect(a, ring_rows, &job, sizeof job, top + start, end - start, left, left + w);
}
// Width of text as text() draws it, in device pixels.
static int measure(struct app *a, const char *s, const char *stop, int size) {
    if (!s || stop <= s) return 0;
    bool bold = a->controls->view.bold;
    return text_shape(a->ui->te, s, (size_t)(stop - s), size, bold, false)->width;
}
// Measure at the rendered font size, then round up to whole layout units.
static int label_width(struct app *a, const char *s, int size, bool bold) {
    int scale = a->scale * zoom(a);
    int width = text_shape(a->ui->te, s, strlen(s), pixels(a, size), bold || a->controls->view.bold, false)->width;
    return (width * 100 + scale - 1) / scale;
}
// Keep the query and caret visible even when the LCD has to move below.
static void search(struct app *a, int l, int y, int width) {
    bool typing = a->typing, words = *a->query;
    rule_h(a, l, y + 35, width, typing ? LIME : RULE_STRONG);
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
        // Drop whole clusters from the front, so the field never starts on a mark.
        if (typing)
            while (*shown && measure(a, shown, end, device) > fit)
                shown += text_cluster_next(shown, (size_t)(end - shown), 0);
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
static int window_buttons(struct app *a, int x, int cy) {
    tool(a, x + 15, cy, ICON_CLOSE, GRAY, QUIT, 0);
    feedback(a, MINIMIZE, 0, x + 31, cy - 16, 30, 32, 15);
    box(a, x + 40, cy, 13, 2, 0, GRAY);
    reg(a, x + 31, cy - 16, 30, 32, MINIMIZE, 0);
    tool(a, x + 77, cy, ICON_MINI, GRAY, MAXIMIZE, 0);
    return 96;
}
static bool controls_left(const struct app *a) { return !a->decorated && a->controls->view.controls_left; }
// Reserve all interactive controls before deciding which player fits.
struct masthead {
    int left, right, brand, index, tab, history, search, lcd, tools;
};
static struct masthead masthead_layout(const struct app *a, int w, int margin) {
    int left = margin, right = w - margin;
    if (controls_left(a)) left += 104;
    else if (!a->decorated) right -= 104;
    int span = right - left;
    bool top = a->controls->view.cider_player_layout == 1;
    bool field = a->page == SEARCH || a->page == VIDEOS;
    int brand = span >= (top ? 1210 : 900) ? (span >= 1450 ? 202 : 166) : 48;
    int index = span >= 1040 ? 86 : 38;
    int history = span >= 975 ? 72 : 0;
    // On full pages the margin is the navigation. Bring back a small
    // set of page shortcuts only when the user has hidden the margin.
    int tab = !a->hide_side ? 0 : span >= 1360 ? 94 : span >= 1000 ? 80 : 66;
    int tools = span >= 960 ? 5 : 4;
    int available = span - brand - index - history - 4 * tab - 36 * tools - 24;
    // Keep the volume slider at common laptop widths by tightening the
    // tabs before dropping controls from the player.
    if (tab && top && !field && available < 496 && available + 4 * (tab - 66) >= 496) {
        available += 4 * (tab - 66);
        tab = 66;
    }
    if (top && available < (field ? 500 : 358)) {
        available += brand - 48 + (tab ? 4 * (tab - 66) : 0) + index - 38;
        brand = 48;
        if (tab) tab = 66;
        index = 38;
    }
    int query = available >= (top ? 610 : 264) ? clamp(available / 4, 156, 286) : 36;
    if (field && query == 36) query = clamp(available - (top && available >= 500 ? 320 : 0), 120, 280);
    int lcd = top ? clamp(available - query, 0, 680) : 0;
    return (struct masthead){left, right, brand, index, tab, history, query, lcd, tools};
}

bool ui_top_player(const struct app *a) {
    if (!a->controls || a->controls->view.cider_player_layout != 1 || a->mini || !a->scale) return false;
    int w = ui_coord(a, a->width / a->scale);
    return editorial_page(a) && masthead_layout(a, w, page_margin(w)).lcd >= 320;
}
// A playlist's artwork, or the list icon until it has any.
static void playlist_mark(struct app *a, int index, int cx, int cy, int size, bool lit) {
    struct song art = {0};
    COPY(art.art, playlist_art(a, index));
    struct art *im = *art.art && !a->controls->view.plain_playlists ? cover(a, &art) : NULL;
    if (im) {
        tile(a, cx - size / 2, cy - size / 2, size, size, 2, 0, im->pixels, COVER, 0);
        ring(a, cx - size / 2, cy - size / 2, size, size, 2, 1, RULE_SOFT);
    } else
        icon(a, cx, cy, 17, ICON_LIST, lit ? LIME : GRAY);
}
static bool side_nav_hidden(const struct cider_nav_spec *it, unsigned hidden) {
    // Preserve Pear's 8-bit hidden_places preference mapping.
    if (it->kind == CIDER_NAV_LIBRARY && it->section == 1 && (hidden & 16)) return true;
    switch (it->id) {
    case CIDER_NAV_HOME:      return (hidden >> 0) & 1;
    case CIDER_NAV_NEW:       return (hidden >> 1) & 1;
    case CIDER_NAV_RADIO:     return (hidden >> 2) & 1;
    case CIDER_NAV_VIDEOS:    return (hidden >> 3) & 1;
    case CIDER_NAV_FAV_SONGS: return (hidden >> 5) & 1;
    case CIDER_NAV_HISTORY:   return (hidden >> 6) & 1;
    case CIDER_NAV_DOWNLOADS: return (hidden >> 7) & 1;
    default:                  return false;
    }
}
static bool side_nav_active(const struct app *a, const struct cider_nav_spec *it) {
    if (it->kind == CIDER_NAV_TAB) return a->page == (enum page)it->target;
    if (it->kind == CIDER_NAV_LIBRARY) {
        if (a->page != LIBRARY) return false;
        if (!*a->library_route) return !strcmp(it->route, "songs");
        return !strcmp(a->library_route, it->route);
    }
    if (it->kind == CIDER_NAV_QUERY)
        return a->page == SEARCH && *a->query && !strcasecmp(a->query, it->route);
    return false;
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
    int r = 2;
    bool use_glass = a->glass && !cider_glass_only(a);
    if (use_glass)
        r = glass(a, x, y, width, 37, 10, PANEL_FILL);
    else {
        r = cider_glass_only(a) ? clamp(10 * a->roundness / 50, 2, 18) : 2;
        box(a, x, y, width, 37, r, PAINT(TEXT_INK, 20));
        ring(a, x, y, width, 37, r, 1, RULE_SOFT);
    }
    for (int i = 0; i < n; i++)
        tool(a, x + 22 + 36 * i, y + 18, c[i].icon,
             c[i].state == LIT ? LIME : c[i].state == DIM ? GRAY : WHITE, c[i].op, c[i].arg);
    return width;
}
// Mojave keeps transport, artwork, seek and volume in one glass strip.
static void mojave_lcd(struct app *a, int x, int y, int w) {
    const struct preferences *p = &a->controls->view;
    int h = 48;
    a->ui->mojave = (struct hit){.x = x, .y = y, .w = w, .h = h};
    int r = a->glass ? glass(a, x, y, w, h, 12, PLAYER_FILL) : 4;
    if (!a->glass) {
        box(a, x, y, w, h, r, PAINT(PLAYER_FILL, 240));
        ring(a, x, y, w, h, r, 1, RULE_STRONG);
    }
    // Five fixed 32 px targets fit even at the 320 px minimum. Shrink
    // metadata first, keeping repeat next to Next regardless of the view.
    bool idle = !a->have_song && !a->pending && !a->tabs[QUEUE].n;
    int cy = y + h / 2, play = x + (w < 400 ? 86 : 94);
    tool(a, play - 64, cy, ICON_SHUFFLE, a->shuffle ? LIME : GRAY, SHUFFLE, 0);
    tool(a, play - 32, cy, ICON_PREVIOUS, idle ? GRAY : WHITE, PREV, 0);
    knob(a, play, cy, 30, idle ? PAINT(TEXT_INK, 46) : LIME);
    icon(a, play, cy, 16, a->playing ? ICON_PAUSE : ICON_PLAY, idle ? GRAY : on_accent(LIME));
    reg(a, play - 16, cy - 16, 32, 32, PLAY, 0);
    tool(a, play + 32, cy, ICON_NEXT, idle ? GRAY : WHITE, NEXT, 0);
    repeat_button(a, play + 64, cy);
    // At the narrowest width the title replaces the sleeve, leaving both
    // the seek and volume controls available without opening another view.
    bool sleeve = w >= 412;
    int bar = w >= 520 ? 60 : w >= 380 ? 44 : 34;
    int vx = x + w - 14 - bar;
    box(a, vx, cy - 2, bar, 4, 2, EDGE);
    int vol = (int)round(a->volume * bar);
    box(a, vx, cy - 2, vol, 4, 2, LIME);
    knob(a, vx + vol, cy, 8, LIME);
    reg(a, vx, cy - 12, bar, 24, VOLUME, 0);
    tool(a, vx - 18, cy, a->volume ? ICON_VOLUME : ICON_MUTED, WHITE, COMMAND, CMD_MUTE);
    // A single recessed LCD on the glass, independent of the lens fill.
    // Keep its outline outside the cover and the scrubber at every scale.
    int lx = play + 84, lw = vx - 38 - lx;
    int lr = clamp(r - 4, 3, 9);
    int inset = w < 380 ? 6 : 8;
    int right = lx + lw - inset;
    box(a, lx, y + 4, lw, h - 8, lr, PAINT(PLAYER_FILL, CONTRAST ? 238 : 152));
    if (!a->glass) box(a, lx, y + 4, lw, h - 8, lr, FAINT);
    ring(a, lx, y + 4, lw, h - 8, lr, 1, RULE_STRONG);
    if (sleeve) {
        if (a->have_song)
            art_rounded(a, &a->current, lx + 4, y + 8, 32, 4, -1);
        else
            icon(a, lx + 20, cy, 16, ICON_MUSIC, GRAY);
    }
    int info_x = lx + (sleeve ? 44 : inset), info_w = right - info_x;
    if (p->cider_bar_vis && info_w > 120) player_visualizer(a, info_x, y + 8, info_w, 26);
    double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
    if (!a->have_song) {
        text(a, info_x, cy + 4, info_w, 13, GRAY, "Not playing", false);
        return;
    }
    int title_w = info_w;
    if (info_w >= 140 && a->duration > 0) {
        char ts[16];
        stamp(ts, shown);
        int tw = strlen(ts) > 4 ? 42 : 29;
        text_tab(a, right - tw, y + 19, tw, 11, GRAY, ts, false);
        title_w -= tw + 6;
    }
    text(a, info_x, y + 19, title_w, 13, WHITE, a->current.name, true);
    text(a, info_x, y + 32, info_w, 11, GRAY, a->current.artist, false);
    reg(a, lx, y + 4, lw, h - 8, COMMAND, CMD_DETAILS);
    if (song_id(a->current.id)) reg(a, info_x, y + 21, info_w, 13, SONG_ARTIST, -1);
    if (a->duration > 0) {
        int fill = (int)lround(fmin(1, fmax(0, shown / a->duration)) * info_w);
        box(a, info_x, y + 38, info_w, 2, 1, RULE_STRONG);
        box(a, info_x, y + 38, fill, 2, 1, p->cider_progress_accent ? LIME : WHITE);
        reg(a, info_x, y + 34, info_w, 14, SEEK, 0);
    }
}
static void masthead(struct app *a, int w, int margin) {
    struct masthead m = masthead_layout(a, w, margin);
    reg(a, 0, 0, w, BAR, TITLEBAR, 0);
    if (controls_left(a)) window_buttons(a, margin, 38);
    else if (!a->decorated) {
        int right = w - margin;
        tool(a, right - 16, 38, ICON_CLOSE, GRAY, QUIT, 0);
        tool(a, right - 48, 38, ICON_MINI, GRAY, MAXIMIZE, 0);
        box(a, right - 86, 38, 12, 2, 0, GRAY);
        reg(a, right - 96, 22, 32, 32, MINIMIZE, 0);
    }
    rule_h(a, margin, BAR - 2, w - margin * 2, RULE_STRONG);
    int x = m.left, mark = m.brand > 200 ? 37 : 32;
    icon(a, x + mark / 2, 38, mark, ICON_PEAR, WHITE);
    if (m.brand > 50) text(a, x + mark + 10, 46, m.brand - mark - 18, mark == 37 ? 25 : 21, WHITE, "Pear Music", true);
    feedback(a, COMMANDS, 0, x - 4, 16, m.brand - 8, 44, 8);
    reg(a, x - 4, 16, m.brand - 8, 44, COMMANDS, 0);
    x += m.brand;
    feedback(a, OPEN_PANEL, MUSIC_INDEX, x, 19, m.index - 4, 38, 4);
    icon(a, x + 16, 38, 17, ICON_LIST, WHITE);
    if (m.index >= 80) text(a, x + 32, 43, m.index - 32, 14, WHITE, "Index", true);
    reg(a, x, 16, m.index - 2, 44, OPEN_PANEL, MUSIC_INDEX);
    x += m.index;
    static const struct { const char *name; enum page page; } tabs[] = {
        {"Home", DISCOVER}, {"New", TOP}, {"Library", LIBRARY}, {"Radio", RADIO}
    };
    int size = m.tab >= 94 ? 17 : m.tab >= 80 ? 15 : 14;
    for (unsigned i = 0; m.tab && i < LEN(tabs); i++, x += m.tab) {
        bool active = a->page == tabs[i].page || (tabs[i].page == TOP && (a->page == CONCERTS || a->page == VIDEOS)) ||
                      (tabs[i].page == LIBRARY && library_page(a->page));
        int tw = label_width(a, tabs[i].name, size, active);
        int at = x + (m.tab - tw) / 2;
        feedback(a, TAB, tabs[i].page, x + 2, 18, m.tab - 4, 40, 7);
        text(a, at, 38 + size / 3, m.tab, size, active ? WHITE : GRAY, tabs[i].name, active);
        if (active) accent_bar(a, at, BAR - 3, tw);
        reg(a, x, 14, m.tab, 48, TAB, tabs[i].page);
    }
    if (m.history) {
        tool(a, x + 20, 38, ICON_LEFT, a->controls->nav ? WHITE : PAINT(TEXT_INK, 80), NAV_BACK, 0);
        tool(a, x + 54, 38, ICON_RIGHT, a->controls->nav < a->controls->last ? WHITE : PAINT(TEXT_INK, 80), NAV_NEXT, 0);
        x += m.history;
    }
    int right = m.right;
    if (!cider_glass_only(a)) lens(a, right - 32, 22, 32, 32, 16, .8f, false);
    box(a, right - 32, 22, 32, 32, 16, FAINT);
    tool(a, right - 16, 38, ICON_USER, a->offline ? GRAY : WHITE, LOGIN, 0);
    tool(a, right - 52, 38, ICON_SETTINGS, WHITE, PREFERENCES, 0);
    bool drawer = w >= 980 && !words_shown(a, w, ui_coord(a, a->height / a->scale));
    tool(a, right - 88, 38, ICON_QUEUE, drawer && a->controls->view.cider_queue_drawer ? LIME : WHITE,
         drawer ? PREF_ACTION : TAB, drawer ? PR_CO_QUEUE_DRAWER : QUEUE);
    tool(a, right - 124, 38, ICON_MUSIC, a->controls->view.lyrics ? LIME : WHITE, COMMAND, CMD_LYRICS);
    if (m.tools == 5) tool(a, right - 160, 38, ICON_SOUND, WHITE, TOOLS, 0);
    right -= m.tools * 36 + 6;
    int sx = right - m.search;
    if (!m.lcd && !m.tab && m.search > 36)
        sx = clamp((w - m.search) / 2, x + 8, sx);
    if (a->page == SEARCH || a->page == VIDEOS) search(a, sx, 20, m.search);
    else if (m.search > 36) {
        icon(a, sx + 12, 38, 18, ICON_SEARCH, GRAY);
        text(a, sx + 30, 43, m.search - 38, 14, GRAY, "Search music", false);
        if (m.search > 192) text(a, sx + m.search - 52, 43, 50, 12, GRAY, keys_label(&a->controls->keys, CMD_FIND), false);
        rule_h(a, sx, 56, m.search, RULE_STRONG);
        reg(a, sx, 20, m.search, 36, FOCUS, 1);
    } else tool(a, sx + 16, 38, ICON_SEARCH, GRAY, FOCUS, 1);
    if (m.lcd >= 320) mojave_lcd(a, x + (sx - x - m.lcd) / 2, 14, m.lcd);
    else if (!m.history && sx - x > 102 && (a->controls->nav || a->controls->last)) {
        tool(a, x + 26, 38, ICON_LEFT, a->controls->nav ? WHITE : GRAY, NAV_BACK, 0);
        tool(a, x + 62, 38, ICON_RIGHT, a->controls->nav < a->controls->last ? WHITE : GRAY, NAV_NEXT, 0);
    }
}
static void toolbar(struct app *a, int w, int end) {
    reg(a, 0, 0, w, 76, TITLEBAR, 0);
    struct controls *c = a->controls;
    int l = 30;
    // Window controls on the left sit in the sidebar when it has room;
    // otherwise they lead the toolbar.
    bool left_buttons = controls_left(a);
    if (left_buttons) l += window_buttons(a, l - 4, 38);
    // The arrows dim at either end of the history.
    struct control nav[] = {{ICON_LIST, OPEN_PANEL, MUSIC_INDEX, PLAIN},
                            {ICON_LEFT, NAV_BACK, 0, c->nav ? PLAIN : DIM},
                            {ICON_RIGHT, NAV_NEXT, 0, c->nav < c->last ? PLAIN : DIM}};
    int used = capsule(a, l, 20, nav, 3);
    bool qdrawer = queue_drawer_shown(a, w, ui_coord(a, a->height / a->scale));
    int right = qdrawer ? end : (a->decorated || left_buttons ? w - 30 : w - 128);
    struct control tools[7];
    int n = 0;
    tools[n++] = (struct control){ICON_MUSIC, COMMAND, CMD_LYRICS, c->view.lyrics ? LIT : PLAIN};
    bool toggle = cider_stage_mode(a) && w >= 980 && !words_shown(a, w, ui_coord(a, a->height / a->scale));
    tools[n++] = (struct control){ICON_QUEUE, toggle ? PREF_ACTION : TAB,
                                  toggle ? PR_CO_QUEUE_DRAWER : QUEUE,
                                  (a->page == QUEUE || qdrawer) ? LIT : PLAIN};
    if (!a->mini && !ui_top_player(a) && right - l > 480)
        tools[n++] = (struct control){ICON_COMPASS, TAB, WIDGET_BOARD, a->page == WIDGET_BOARD ? LIT : PLAIN};
    tools[n++] = (struct control){ICON_SOUND, TOOLS, 0, PLAIN};
    tools[n++] = (struct control){ICON_COMMAND, COMMANDS, 0, PLAIN};
    if (a->hide_side || a->mini) {
        tools[n++] = (struct control){ICON_USER, LOGIN, 0, a->offline ? DIM : PLAIN};
        tools[n++] = (struct control){ICON_SETTINGS, PREFERENCES, 0, a->page == PREFS_PAGE ? LIT : PLAIN};
    }
    int width = n * 36 + 8;
    capsule(a, right - width, 20, tools, n);
    if (ui_top_player(a)) {
        int s = l + used + 12, room = right - width - 12 - s;
        if (room >= 320) {
            int lw = clamp(room, 320, 620);
            mojave_lcd(a, s + (room - lw) / 2, 14, lw);
        }
    } else if (a->hide_side || a->mini) {
        int s = l + used + 12, room = right - width - 12 - s;
        if (room >= 36) search(a, s, 20, clamp(room, 36, 300));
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
    float kb_scale, kb_ox, kb_oy;
};
static void hero_rows(void *ctx, int from, int to) {
    const struct hero_job *job = ctx;
    struct app *a = job->a;
    const uint32_t *im = job->im;
    const int edge = job->edge, left = job->left, top = job->top, W = job->W, H = job->H, R = job->R;
    const float kb_scale = job->kb_scale > 0.0f ? job->kb_scale : 1.0f;
    const float kb_ox = job->kb_ox, kb_oy = job->kb_oy;
    for (int j = job->first + from; j < job->first + to; j++) {
        int dy = j < R ? R - j : j >= H - R ? j - H + R + 1 : 0;
        int cut = dy ? R - (int)sqrtf(R * R - dy * dy) : 0;
        for (int i = cut; i < W - cut; i++) {
            uint32_t pixel = RGBA(24, 24, 28, 255);
            if (im) {
                float side = W * kb_scale;
                float sx = port_clamp(((i + .5f - W * .5f) / side + .5f + kb_ox) * edge - .5f, 0, edge - 1);
                float sy = port_clamp(((j + .5f) / side + kb_oy) * edge - .5f, 0, edge - 1);
                int ix = clamp((int)sx, 0, edge - 2), iy = clamp((int)sy, 0, edge - 2);
                const uint32_t *p = im + iy * edge + ix;
                pixel = 0xff000000u;
                for (int k = 0; k < 24; k += 8) {
                    float top = lerp((p[0] >> k) & 255, (p[1] >> k) & 255, sx - ix);
                    float low = lerp((p[edge] >> k) & 255, (p[edge + 1] >> k) & 255, sx - ix);
                    pixel |= (unsigned)lerp(top, low, sy - iy) << k;
                }
            }
            a->overlay[(size_t)(top + j) * a->width + left + i] = pixel;
        }
    }
}
static void home_cover(struct app *a, int x, int y, int size, const struct song *s) {
    if (moving_sleeve(a, s, x, y, size, true)) return;
    int edge = 0;
    const uint32_t *im = NULL;
    if (a->motion_cover && a->have_song && s && s->id[0] && !strcmp(s->id, a->current.id))
        im = motion_cover_frame(a->motion_cover, &edge);
    if (!im) im = panorama(a, s, &edge);
    float kb_scale = 1.0f, kb_ox = 0.0f, kb_oy = 0.0f;
    if (a->motion_cover && a->controls &&
        motion_cover_active_allowed(a->controls->view.motion_covers, a->controls->view.reduce_motion,
                                    a->focused, a->playing) &&
        !a->native_test) {
        motion_cover_ken_burns(motion_cover_phase(a->motion_cover), &kb_scale, &kb_ox, &kb_oy);
    }
    if (!im) {
        art_placeholder(a, x, y, size, 3, ICON_MUSIC);
    } else if (kb_scale == 1.0f && !kb_ox && !kb_oy) {
        tile(a, x, y, size, size, 3, 0, im, edge, 0);
    } else {
        int left = pixels(a, x), top = pixels(a, y), side = pixels(a, size);
        int start = clamp(pixels(a, a->ui->clip_top) - top, 0, side);
        int end = clamp(pixels(a, a->ui->clip_bottom) - top, 0, side);
        struct hero_job job = {a, im, edge, left, top, side, side, pixels(a, 3), start, kb_scale, kb_ox, kb_oy};
        if (end > start) record(a, hero_rows, &job, sizeof job, top + start, end - start);
    }
}
// Columns of a song list, shared by its rows and their titles. Narrow
// lists stack the artist below the title, wide ones can show the album.
// A record already has one large sleeve. Give the space that would repeat
// it on every row to the title instead, including on narrow windows.
static bool record_page(const struct app *a) {
    return (a->page == CATALOG && !a->catalog_mode) ||
           (a->page == LIBRARY && (!strncmp(a->library_route, "albums/", 7) ||
                                   !strncmp(a->library_route, "catalog/albums/", 15)));
}
struct track_cols {
    int title, artist, album, time;
    bool timed;
};
static struct track_cols track_cols(const struct app *a, int x, int end) {
    const struct list *l = &a->tabs[a->page];
    if (record_page(a)) {
        int start = x + (end - x < 520 ? 40 : 54);
        return (struct track_cols){start, end - x < 600 ? start : x + (end - x) * 55 / 100, 0, end - 150, true};
    }
    int w = end - x;
    bool album = false, timed = false;
    // One album's own tracks need no Album column.
    for (int i = 0; i < l->n && !(album && timed); i++) {
        album |= *l->songs[i].album && strcmp(l->songs[i].album, l->songs[0].album);
        timed |= l->songs[i].duration > 0 || !strncmp(l->songs[i].id, "ra.", 3);
    }
    if (album && w >= 760)
        return (struct track_cols){x + 98, x + w * 42 / 100, x + w * 66 / 100, end - 150, timed};
    if (w < 680)
        return (struct track_cols){x + 98, x + 98, 0, end - 150, timed};
    return (struct track_cols){x + 98, x + w * 54 / 100, 0, end - 150, timed};
}
static void column_titles(struct app *a, int x, int end, int y) {
    struct track_cols c = track_cols(a, x, end);
    text_tab(a, x + (record_page(a) ? 3 : 16), y + 18, 32, 10, GRAY, "N°", true);
    if (c.title == c.artist)
        text(a, c.title, y + 18, c.time - c.title - 11, 10, GRAY, "TITLE · ARTIST", true);
    else {
        text(a, c.title, y + 18, c.artist - c.title - 11, 10, GRAY, "TITLE", true);
        text(a, c.artist, y + 18, 90, 10, GRAY, "ARTIST", true);
    }
    if (c.album) text(a, c.album, y + 18, 90, 10, GRAY, "ALBUM", true);
    if (c.timed) text(a, c.time, y + 18, 60, 10, GRAY, "TIME", true);
    rule_h(a, x, y + 27, end - x, RULE_STRONG);
}
static void draw_rows(struct app *a, int x, int end, int start, int first, int count) {
    const struct list *l = &a->tabs[a->page];
    int w = end - x;
    struct track_cols c = track_cols(a, x, end);
    for (int i = 0; i < count && i + first < l->n; i++) {
        bool compact = a->controls->view.compact;
        int idx = i + first, y = start + i * (compact ? 48 : 60);
        const struct song *s = l->songs + idx;
        bool active = a->have_song && (a->page == QUEUE ? idx == a->queue_index
                                                        : ((s->path && s->path == a->current.path) ||
                                                           (*s->id && !strcmp(s->id, a->current.id))));
        int rh = compact ? 46 : 56, ry = y - (compact ? 1 : 6);
        if (idx == l->selected || active) {
            box(a, x - 7, ry, w + 14, rh, 2,
                active ? (LIME & 0xffffffu) | 22u << 24 : FAINT);
            if (active) box(a, x - 7, ry + 6, 2, rh - 12, 0, LIME);
        }
        feedback(a, ROW, idx, x - 7, ry, w + 14, rh, 2);
        if (idx == l->selected && (a->page == QUEUE || a->page == PLAYLISTS ||
                                   (a->page == LIBRARY && !strncmp(a->library_route, "playlists/", 10))))
            ring(a, x - 7, ry, w + 14, rh, 2, 1, LIME);
        rule_h(a, x - 7, ry + rh, w + 14, PAINT(TEXT_INK, CONTRAST ? 28 : 13));
        char num[16], duration[16] = "";
        snprintf(num, sizeof num, "%02d", idx + 1);
        if (record_page(a))
            text_tab(a, x + 3, y + 27, c.title - x - 5, 14, active ? LIME : GRAY, num, active);
        else {
            text_tab(a, x + 10, y + 27, 26, 12, active ? LIME : GRAY, num, active);
            art(a, s, x + 38, y, 44, idx);
        }
        bool stacked = c.title == c.artist;
        int title_end = stacked ? c.time : c.artist;
        text(a, c.title, y + (stacked && *s->artist ? 19 : 28), title_end - c.title - 11, 15,
             active ? LIME : WHITE, s->name, true);
        int artist = text(a, c.artist, y + (stacked ? 37 : 27), (c.album ? c.album - 16 : c.time - 7) - c.artist,
                          13, GRAY, s->artist, false);
        if (c.album) text(a, c.album, y + 27, c.time - 16 - c.album, 13, GRAY, s->album, false);
        reg(a, x - 7, ry, w + 14, rh, ROW, idx);
        if (song_id(s->id) && *s->artist && !*s->collection && c.time > c.artist) {
            if (stacked)
                reg(a, c.artist, y + 23, artist + 4, 21, SONG_ARTIST, idx);
            else
                reg(a, c.artist, ry, (c.album ? c.album : c.time) - c.artist, rh, SONG_ARTIST, idx);
        }
        if (s->duration > 0)
            stamp(duration, s->duration);
        else if (!strncmp(s->id, "ra.", 3))
            COPY(duration, "LIVE");
        text_tab(a, c.time, y + 27, 53, 12, GRAY, duration, false);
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
static void editorial_art(struct app *, const struct editorial_item *, int, int, int, int, bool, bool);
static void thumb_bar(struct app *, int, int, int, int, int, int, int, uint32_t);
#include "home_view.h"
#include "index_view.h"

// A guest gets the same cover-first layout, backed by the public chart.
static void spotlight(struct app *a, int x, int end, int tall, int offset) {
    const struct list *l = &a->tabs[DISCOVER];
    int index = clamp(a->featured, 0, l->n - 1);
    const struct song *s = &l->songs[index];
    int viewport = content_bottom(a, ui_coord(a, a->height / a->scale)) - BAR;
    struct home_layout b = home_layout(end - x, viewport, ui_top_player(a));
    int pad = clamp(tall / 13, 8, 26);
    b.size = clamp(tall - 2 * pad, 150, (end - x - b.index) * 36 / 100);
    if (b.size < 220) b.rail = 0;
    b.row = clamp(b.size / 7, 32, 56);
    int at = BAR + (tall - b.size) / 2 - offset;
    int tx = x + b.index, ax = end - b.rail - b.size, tw = ax - tx - b.gap;
    home_index(a, x, at, b.index, 1);
    accent_bar(a, tx, at + 8, 35);
    home_label(a, tx + 45, at + 13, tw - 45, "CHART SPOTLIGHT", 11);
    int by = at + b.size - 36, font = clamp(b.size / 15, 15, 24);
    int meta = by - clamp(b.size / 10, 16, 40);
    home_title(a, tx, at + (meta - at - font + 21) / 2, tw, b.size, s->name);
    text(a, tx, meta, tw, font, WHITE, s->artist, true);
    reg(a, tx, meta - font, tw, font + 4, SONG_ARTIST, index);
    home_button(a, tx, by, 98, 36, ICON_PLAY, "Play", ROW, index);
    tool(a, tx + 122, by + 18, ICON_HEART, s->favorite ? LIME : WHITE, FAVORITE, index);
    tool(a, tx + 160, by + 18, ICON_DOWNLOAD, WHITE, SAVE_COPY, index);
    tool(a, tx + 198, by + 18, ICON_MORE, WHITE, TRACK_MENU, index);
    if (tw >= 300) {
        tool(a, ax - b.gap - 52, by + 18, ICON_LEFT, GRAY, FEATURE, -1);
        tool(a, ax - b.gap - 16, by + 18, ICON_RIGHT, GRAY, FEATURE, 1);
    }
    home_cover(a, ax, at, b.size, s);
    reg(a, ax, at, b.size, b.size, SONG_ALBUM, index);
    if (b.rail) home_track_index(a, b, end, at, l, 0, ROW, TAB, TOP);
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
        g->spot.bottom = g->clip_bottom;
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
    int at = top + (int64_t)(height - thumb) * clamp(offset, 0, maximum) / maximum + (offset > maximum ? thumb - size : 0);
    box(a, x, at, width, size, 1, color);
}
static void discover(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[DISCOVER];
    int w = end - x, target = clamp((int)((h - 191) * .302f), 145, 229);
    int num = clamp((w + 12 + target / 2) / target, 4, 10);
    // Keep the album captions above the status line even at minimum window
    // size. At enlarged zoom the shortest view can reveal them by scrolling.
    int top = 78, bottom = content_bottom(a, h), heading = top + 47;
    int room = bottom - heading - 23 - 50;
    int size = clamp((w - (num - 1) * 12) / num, 86, clamp(room - 178, 86, 260));
    int gap = (w - size * num) / (num - 1);
    int tall = (a->controls->view.hide_hero || a->controls->view.cider_home_layout)
                   ? 0
                   : clamp(room - size, 178, clamp((int)((h - 191) * .49f), 178, 464));
    bool compact = a->controls->view.compact;
    int stride = compact ? 48 : 60, pad = compact ? 1 : 6;
    int more = heading + 23 + size + 96;
    int row_top = more + 18 - pad;
    int rows = clamp((bottom - row_top) / stride, 1, 32);
    int extra = clamp(l->n - num - 1 - rows, 0, LIST_MAX);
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
    int heading_px = a->controls->view.small_titles ? 24 : 30;
    rule_h(a, x, y - heading_px - 6, w, RULE_SOFT);
    accent_bar(a, x, y - heading_px - 6, 56);
    text_tab(a, x, y, 30, 12, LIME, tall ? "02" : "01", true);
    text(a, x + 28, y, w - 178, heading_px, WHITE,
         (int)strlen(title) * heading_px * 9 / 16 <= w - 178 ? title : "Top songs", true);
    text(a, end - 92, y - 4, 84, 12, GRAY, "SEE ALL 50", true);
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
        int mh = a->controls->view.small_titles ? 22 : 28;
        rule_h(a, x, more + remaining - mh - 4, w, RULE_SOFT);
        accent_bar(a, x, more + remaining - mh - 4, 56);
        text_tab(a, x, more + remaining, 30, 12, LIME, tall ? "03" : "02", true);
        text(a, x + 28, more + remaining, w - 28, mh, WHITE, "Also in the Top 50", true);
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
        int height = bottom - top, thumb = clamp(height * height / (height + maximum), 28, height);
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
    if (!s || stop <= s) return 0;
    return text_shape(a->ui->te, s, (size_t)(stop - s), size, true, false)->width;
}
struct sweep {
    int lit, edge, bright, dim, fade[4];
    uint32_t color;
};
// One row of a lyric in device pixels, lit up to `lit` px from its start.
static void sweep_text(struct app *a, int left, int baseline, const char *s, const char *stop, int size,
                       const struct sweep *k) {
    struct graphics *g = a->ui;
    if (!s || stop <= s) return;
    int top = pixels(a, g->clip_top), bottom = g->clip_bottom ? pixels(a, g->clip_bottom) : (int)a->height;
    if (bottom > (int)a->height) bottom = (int)a->height;
    const struct shaped_run *run = text_shape(g->te, s, (size_t)(stop - s), size, true, false);
    int pen = left;
    for (int i = 0; i < run->count; i++) {
        const struct shaped_glyph *sg = &run->glyphs[i];
        const struct glyph *gl = glyph_by_id(a, sg->gid, size, true, sg->face, false);
        if (!gl) break;
        if (!gl->missing && gl->width && gl->rows) {
            int x0 = pen + sg->x_off + gl->left, y0 = baseline - sg->y_off - gl->top;
            int i0 = x0 < 0 ? -x0 : 0, i1 = gl->width;
            if (x0 + i1 > (int)a->width) i1 = (int)a->width - x0;
            int j0 = top - y0 > 0 ? top - y0 : 0, j1 = bottom - y0 < gl->rows ? bottom - y0 : gl->rows;
            if (i0 < i1 && j0 < j1) {
                struct sweep_job m = {a->overlay, g->glyphs->pixels + gl->offset, a->width, x0, y0, gl->width,
                                      i0, i1, j0, k->lit - (pen + sg->x_off - left) - gl->left, k->edge, k->bright,
                                      k->dim, {k->fade[0], k->fade[1], k->fade[2], k->fade[3]}, k->color};
                record(a, sweep_rows, &m, sizeof m, y0 + j0, j1 - j0);
            }
        }
        pen += sg->x_adv;
    }
}
enum { VERSES = 1024, VERSE_ROWS = 4096, ROW_LIMIT = 6, LAID = 8192, LINE_BREAKS = 4224 };
struct verse {
    int row, rows, height, top;  // first row, row count, layout height, offset in the column
    int roman_row, roman_rows, roman_top; // romanization / transliteration rows (0.6em)
    int trans_row, trans_rows, trans_top; // translation rows (0.55em)
    int word, words;             // its laid-out words
    int start, end, lead_end;    // ms it is sung (end may extend to next line in Bloom/drop_sung)
    int lead_word_start;         // ms first lead word starts (for ScrollTarget.ts)
    short lyric;                 // index into the lyrics, -1 for the opening dots
    short parent_verse;          // -1 unless is_bg; index of parent lead verse
    bool is_bg;
    bool dots, after, opposite, credit, rtl;
};
// A word or syllable in its row: x and width in device pixels from the
// row's start, sung from ms to end. from and to span its whole word.
struct laid {
    const char *s, *e;
    int row, x, width, travel;
    int ms, end, from, to;
    bool bg, space, letters;
    bool part_of_word;           // true when this syllable is part of a larger word
    bool is_word_first, is_word_last;
    // Multi-syllable FlameGroup (Bloom): shared word range across split syllables.
    int flame_start_ms, flame_end_ms;
    short flame_group;           // -1 if standalone
    unsigned char flame_offset, flame_total, word_letters;
    // A word joined from syllables: where each began, and its letters.
    unsigned char parts, part_glyphs[8];
    int part_ms[8];
};
static struct {
    uint64_t key, content_key;
    int count, verses, laid;
    struct verse verse[VERSES + 2];
    const char *row[VERSE_ROWS], *row_end[VERSE_ROWS];
    int row_width[VERSE_ROWS];
    struct laid word[LAID];
} lay;
static struct sl_clock sl_sync;
static struct sl_scroll_controller sl_scroll;
static uint64_t sl_last_track_key;
static double sl_last_report_wall_ms;
static double sl_last_report_pos;
static bool sl_last_report_playing;
static bool frame_clock_ready;
static double frame_clock_s;
static bool lyrics_col_drawn;
static int lyrics_col_x, lyrics_col_y, lyrics_col_w, lyrics_col_h;
static int sl_bloom_focus_verse = -1;
static double sl_bloom_focus_at_ms;

// Persistent Fraktality Spring animation pools (zero per-frame heap allocation).
enum { SL_LETTER_POOL = 16, SL_DOT_POOL = 8, SL_LINE_GLOW_POOL = 8 };
static struct {
    uint32_t gen;
    bool valid;
    double last_wall_ms;
    double last_pos_ms;
    double dt_s;
    uint64_t use_clock;
    struct {
        uint32_t gen;
        struct sl_spring scale, y, glow;
    } word[LAID];
    struct {
        uint32_t gen;
        int laid_idx;
        int count;
        uint64_t used;
        struct sl_spring scale[SL_FLAME_MAX], y[SL_FLAME_MAX], glow[SL_FLAME_MAX];
    } letter_pool[SL_LETTER_POOL];
    struct {
        uint32_t gen;
        int verse_idx;
        uint64_t used;
        struct sl_spring scale[3], y[3], glow[3], opacity[3];
    } dot_pool[SL_DOT_POOL];
    struct {
        uint32_t gen;
        int verse_idx;
        uint64_t used;
        struct sl_spring glow;
    } line_glow_pool[SL_LINE_GLOW_POOL];
    struct {
        uint32_t gen;
        float open;
        bool want_open;
        bool anim_active;
        double anim_start_ms;
        float anim_from;
    } bg_pop[VERSES + 2];
} sl_anim = {.gen = 1};

static void sl_anim_reset(void) {
    sl_anim.gen++;
    if (!sl_anim.gen) {
        memset(&sl_anim, 0, sizeof sl_anim);
        sl_anim.gen = 1;
    }
    sl_anim.valid = false;
    sl_anim.dt_s = 0.0;
    sl_bloom_focus_verse = -1;
    sl_bloom_focus_at_ms = 0.0;
}

static int sl_letter_slot(int laid_idx) {
    int free_i = -1, lru_i = 0;
    uint64_t lru_t = UINT64_MAX;
    for (int i = 0; i < SL_LETTER_POOL; i++) {
        if (sl_anim.letter_pool[i].gen == sl_anim.gen && sl_anim.letter_pool[i].laid_idx == laid_idx) {
            sl_anim.letter_pool[i].used = ++sl_anim.use_clock;
            return i;
        }
        if (sl_anim.letter_pool[i].gen != sl_anim.gen && free_i < 0) free_i = i;
        if (sl_anim.letter_pool[i].used < lru_t) lru_t = sl_anim.letter_pool[i].used, lru_i = i;
    }
    int slot = free_i >= 0 ? free_i : lru_i;
    sl_anim.letter_pool[slot].gen = 0;
    sl_anim.letter_pool[slot].laid_idx = laid_idx;
    sl_anim.letter_pool[slot].used = ++sl_anim.use_clock;
    return slot;
}

static int sl_dot_slot(int verse_idx) {
    int free_i = -1, lru_i = 0;
    uint64_t lru_t = UINT64_MAX;
    for (int i = 0; i < SL_DOT_POOL; i++) {
        if (sl_anim.dot_pool[i].gen == sl_anim.gen && sl_anim.dot_pool[i].verse_idx == verse_idx) {
            sl_anim.dot_pool[i].used = ++sl_anim.use_clock;
            return i;
        }
        if (sl_anim.dot_pool[i].gen != sl_anim.gen && free_i < 0) free_i = i;
        if (sl_anim.dot_pool[i].used < lru_t) lru_t = sl_anim.dot_pool[i].used, lru_i = i;
    }
    int slot = free_i >= 0 ? free_i : lru_i;
    sl_anim.dot_pool[slot].gen = 0;
    sl_anim.dot_pool[slot].verse_idx = verse_idx;
    sl_anim.dot_pool[slot].used = ++sl_anim.use_clock;
    return slot;
}

static int sl_line_glow_slot(int verse_idx) {
    int free_i = -1, lru_i = 0;
    uint64_t lru_t = UINT64_MAX;
    for (int i = 0; i < SL_LINE_GLOW_POOL; i++) {
        if (sl_anim.line_glow_pool[i].gen == sl_anim.gen && sl_anim.line_glow_pool[i].verse_idx == verse_idx) {
            sl_anim.line_glow_pool[i].used = ++sl_anim.use_clock;
            return i;
        }
        if (sl_anim.line_glow_pool[i].gen != sl_anim.gen && free_i < 0) free_i = i;
        if (sl_anim.line_glow_pool[i].used < lru_t) lru_t = sl_anim.line_glow_pool[i].used, lru_i = i;
    }
    int slot = free_i >= 0 ? free_i : lru_i;
    sl_anim.line_glow_pool[slot].gen = 0;
    sl_anim.line_glow_pool[slot].verse_idx = verse_idx;
    sl_anim.line_glow_pool[slot].used = ++sl_anim.use_clock;
    return slot;
}

void lyrics_ui_wheel(double delta_px) {
    sl_scroll_user_wheel(&sl_scroll, delta_px, sl_now_ms());
}
void lyrics_ui_scroll_active(void) {
    sl_scroll_resume(&sl_scroll, sl_now_ms());
    sl_scroll.force_glide = true;
}
static uint64_t song_track_key(const struct app *a);
void lyrics_ui_seek(struct app *a, double target_s) {
    if (!a) return;
    if (a->duration > 0) target_s = sl_clamp(target_s, 0.0, a->duration);
    if (target_s < 0.0) target_s = 0.0;
    double now_wall = sl_now_ms();
    uint64_t tkey = song_track_key(a);
    a->position = target_s;
    a->position_wall_ms = now_wall;
    a->seekbar.target = target_s;
    a->seekbar.dragging = false;
    a->seekbar.until = a->duration > 0 ? seekbar_now() + SEEKBAR_HOLD_MS : 0;

    sl_clock_reset(&sl_sync);
    sl_clock_sample(&sl_sync, tkey, target_s * 1000.0, now_wall, NAN, a->playing);
    sl_sync.has_pred = true;
    sl_sync.pred_track = tkey;
    sl_sync.pred_pos_ms = target_s * 1000.0 + (a->playing ? SL_PROGRESS_POSITION_OFFSET_MS : 0.0);
    sl_sync.pred_at_ms = now_wall;
    sl_last_track_key = tkey;
    sl_last_report_pos = target_s;
    sl_last_report_wall_ms = now_wall;
    sl_last_report_playing = a->playing;

    sl_scroll_resume(&sl_scroll, now_wall);
    sl_scroll.cascade_active = false;
    memset(sl_scroll.cascade_row_active, 0, sizeof sl_scroll.cascade_row_active);
    sl_scroll.force_glide = false;
    sl_scroll.snap_next = true;
    sl_scroll.last_position_ms = target_s * 1000.0;
    sl_anim_reset();
    frame_clock_ready = false;
    a->dirty = true;
}
bool lyrics_ui_visible(const struct app *a) {
    if (!a || !a->controls || !a->have_song || !lyrics_count(a)) return false;
    return a->controls->sheet == IMMERSIVE || a->controls->sheet == WORDS ||
           a->controls->sheet == LYRIC_TIMELINE || a->controls->view.lyrics;
}
bool lyrics_ui_contains(const struct app *a, int ux, int uy) {
    if (!lyrics_ui_visible(a) || !lyrics_col_drawn) return false;
    // A modal owns scrolling even when the docked lyrics are visible behind it.
    if (a->controls->sheet != HIDDEN && a->controls->sheet != IMMERSIVE) return false;
    return ux >= lyrics_col_x - 16 && ux <= lyrics_col_x + lyrics_col_w + 16 &&
           uy >= lyrics_col_y - 16 && uy <= lyrics_col_y + lyrics_col_h + 16;
}
static bool blank(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return !*s;
}
static double verse_end(const struct app *a, int i) {
    double next = lyrics_time(a, i + 1);
    return next > 0 ? next : a->duration > 0 ? a->duration : lyrics_time(a, i) + 4;
}
static uint32_t cp_before(const char *s, size_t i) {
    size_t j = i;
    while (j && ((unsigned char)s[j - 1] & 0xc0) == 0x80) j--;
    if (j) j--;
    const char *p = s + j;
    return codepoint(&p);
}
// In word-timed lines of scripts written without spaces, rows end between timed
// words, as Spicy Lyrics keeps each word whole. A dictionary word boundary still
// wins over a syllable boundary, and breaks inside a word become a fallback.
static void timed_breaks(struct text_engine *te, const char *s, size_t len, unsigned char *brk, const struct lyric_word *w, int nw) {
    static unsigned char edge[LINE_BREAKS];
    if (nw <= 0 || !w) return;
    memset(edge, 0, len + 1);
    for (int k = 0; k < nw; k++) {
        if ((size_t)w[k].at <= len) edge[w[k].at] = 1;
        if ((size_t)w[k].at + w[k].len <= len) edge[w[k].at + w[k].len] = 1;
    }
    bool dictionary = text_dictionary(te);
    for (size_t i = 1; i < len; i++) {
        if (brk[i] == TEXT_BREAK_NONE || brk[i] == TEXT_BREAK_SPACE) continue;
        const char *p = s + i;
        uint32_t before = cp_before(s, i), after = codepoint(&p);
        if (!text_no_space_break(before) || !text_no_space_break(after)) continue;
        bool thai = before >= 0x0e00 && before <= 0x0e7f && after >= 0x0e00 && after <= 0x0e7f;
        if (edge[i])
            brk[i] = brk[i] >= TEXT_BREAK_WORD || !(dictionary && thai) ? TEXT_BREAK_WORD : TEXT_BREAK_SYLLABLE;
        else if (brk[i] == TEXT_BREAK_WORD)
            brk[i] = TEXT_BREAK_SYLLABLE;
    }
}
// A greedy wrap can strand a single short word. Redistribute only whole
// words between adjacent rows, working back from the last line. This runs
// once at layout time, before the syllables are assigned to their rows.
static void balance_verse(struct app *a, const char *s, const unsigned char *brk, int start, int end,
                          int width, int size) {
    for (int i = end - 1; i > start; --i) {
        int best = lay.row_width[i - 1] - lay.row_width[i];
        if (best < width / 5) continue;
        const char *from = lay.row[i - 1], *to = lay.row_end[i];
        const char *cut = lay.row_end[i - 1];
        int tries = 0;
        while (cut > from + 1 && tries < 8) {
            --cut;
            if (brk[cut - s] < TEXT_BREAK_WORD) continue;
            const char *left = cut, *right = cut;
            while (left > from && left[-1] == ' ') left--;
            while (right < to && *right == ' ') right++;
            if (left == from || right >= lay.row[i]) continue;
            tries++;
            int tail = advance(a, right, to, size);
            if (tail > width) break;
            int head = advance(a, from, left, size);
            if (head <= width && abs(head - tail) < best) {
                best = abs(head - tail);
                lay.row_end[i - 1] = left;
                lay.row_width[i - 1] = head;
                lay.row[i] = right;
                lay.row_width[i] = tail;
            }
            if (head <= tail) break;
        }
    }
}
// Wraps text into rows no wider than width and returns how many it took. Rows end
// at spaces and dashes, between CJK characters (never before small kana or closing
// punctuation) and at Thai word boundaries; a word wider than the column splits
// between grapheme clusters, never inside one. w gives the line's timed words.
static int wrap_rows(struct app *a, const char *s, int width, int size, int *rows, const struct lyric_word *w,
                     int nw) {
    static unsigned char brk[LINE_BREAKS];
    size_t len = strlen(s);
    if (len >= sizeof brk) len = sizeof brk - 1;
    text_breaks(a->ui->te, s, len, brk);
    timed_breaks(a->ui->te, s, len, brk, w, nw);
    int count = 0;
    size_t at = 0;
    while (at < len && s[at] == ' ') at++;
    while (at < len && count < ROW_LIMIT && *rows < VERSE_ROWS) {
        size_t fit = at + text_fit(a->ui->te, s + at, len - at, brk + at, width, size, true);
        size_t stop = fit;
        while (stop > at && s[stop - 1] == ' ') stop--;
        lay.row[*rows] = s + at;
        lay.row_end[*rows] = s + stop;
        lay.row_width[*rows] = advance(a, s + at, s + stop, size);
        (*rows)++;
        count++;
        at = fit;
        while (at < len && s[at] == ' ') at++;
    }
    if (count > 1) balance_verse(a, s, brk, *rows - count, *rows, width, size);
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
                      int end, int next_start) {
    int begin = lay.laid;
    const struct lyric_word *w = NULL;
    // Word times belong to the text they were taken on: romanized text has
    // its own, a translation shown in a line's place has none.
    int n = text == lyrics_romanized(a, index, bg) ? lyrics_romanized_words(a, index, bg, &w)
            : text == (bg ? lyrics_background(a, index) : lyrics_text(a, index)) ? lyrics_words(a, index, bg, &w)
                                                                                : 0;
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
    bool has_real_marks = (lay.laid > begin);
    if (!has_real_marks) {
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
        d->bg = bg;
    }
    // Repair stub-duration last words (e.g. 20-120ms KPoe/TTML final syllables)
    // using the line's cadence so bounce, sweep, and glow never snap off in 1 frame.
    if (has_real_marks && lay.laid > begin) {
        struct laid *last = &lay.word[lay.laid - 1];
        int raw_dur = last->end - last->ms;
        if (raw_dur < 180) {
            int64_t sum_dur = 0;
            int cnt = 0;
            for (int k = begin; k < lay.laid - 1; k++) {
                int kd = lay.word[k].end - lay.word[k].ms;
                if (kd >= 80 && kd <= 2000) {
                    sum_dur += kd;
                    cnt++;
                }
            }
            int avg = cnt > 0 ? (int)(sum_dur / cnt) : 480;
            int target = clamp(avg * 5 / 4, 460, 720);
            int cap = (next_start > last->ms + 260) ? next_start
                      : (next_start > last->ms)     ? last->ms + 260
                                                    : last->ms + target;
            int new_end = last->ms + target;
            if (new_end > cap) new_end = cap;
            if (new_end > last->end) last->end = new_end;
        }
    }
    // Pieces up to one followed by a space make a word. Use Spicy Lyrics'
    // JoinSplitWords rules (OFF, FULL, STEADY, HELD), Unicode UnspacedScript,
    // dash/slash StartsNewWord, and grapheme-aware letter counts.
    const struct preferences *pv = &a->controls->view;
    int join = pv->join_words;
    enum sl_style style = pv->lyric_style == SL_STYLE_SPRING ? SL_STYLE_SPRING : SL_STYLE_BLOOM;
    int flame_group_id = 0;
    for (int k = begin; k < lay.laid;) {
        int j = k;
        while (j + 1 < lay.laid && !lay.word[j].space && lay.word[j + 1].row == lay.word[j].row &&
               !sl_starts_new_word(lay.word[j].s, (size_t)(lay.word[j].e - lay.word[j].s),
                                   lay.word[j + 1].s, (size_t)(lay.word[j + 1].e - lay.word[j + 1].s)))
            j++;
        bool spaced = true;
        for (int i = k; i <= j && spaced; i++)
            if (sl_has_unspaced_script(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s)))
                spaced = false;
        bool merge = join != JOIN_OFF && j > k && j - k < 8 && spaced;
        if (merge && join == JOIN_STEADY) {
            int span = lay.word[j].end - lay.word[k].ms, letters = 0;
            struct sl_letter tmp[64];
            for (int i = k; i <= j; i++)
                letters += sl_split_letters(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s), tmp, 64);
            for (int i = k; i <= j && merge; i++) {
                if (i > k && lay.word[i].ms - lay.word[i - 1].end > SL_MAX_JOIN_GAP_MS) merge = false;
                double time = span > 0 ? (double)(lay.word[i].end - lay.word[i].ms) / span : 0;
                int li = sl_split_letters(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s), tmp, 64);
                double share = letters ? (double)li / letters : 0;
                if (time < share / SL_MAX_PACE_RATIO || time > share * SL_MAX_PACE_RATIO) merge = false;
            }
        }
        if (merge && join == JOIN_HELD) {
            int total_letters = 0;
            struct sl_letter tmp[64];
            for (int i = k; i <= j; i++)
                total_letters += sl_split_letters(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s), tmp, 64);
            if (!sl_is_letter_capable(style, total_letters, lay.word[j].end - lay.word[k].ms, bg)) merge = false;
        }
        if (merge) {
            struct laid *d = &lay.word[k];
            d->parts = (unsigned char)(j - k + 1);
            struct sl_letter tmp[64];
            for (int i = k; i <= j; i++) {
                d->part_ms[i - k] = lay.word[i].ms;
                d->part_glyphs[i - k] = (unsigned char)sl_split_letters(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s), tmp, 64);
                if (lay.word[i].end > d->end) d->end = lay.word[i].end;
            }
            d->e = lay.word[j].e;
            d->space = lay.word[j].space;
            memmove(&lay.word[k + 1], &lay.word[j + 1], sizeof *lay.word * (size_t)(lay.laid - j - 1));
            lay.laid -= j - k;
            j = k;
        }
        int from = lay.word[k].ms, to = lay.word[j].end;
        int group_letters = 0;
        struct sl_letter tmp[64];
        for (int i = k; i <= j; i++)
            group_letters += sl_split_letters(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s), tmp, 64);
        bool group_capable = has_real_marks && sl_is_letter_capable(style, group_letters, to - from, bg);
        int off = 0;
        int gid = (j > k && group_capable && style == SL_STYLE_BLOOM) ? ++flame_group_id : -1;
        for (int i = k; i <= j; i++) {
            int li = sl_split_letters(lay.word[i].s, (size_t)(lay.word[i].e - lay.word[i].s), tmp, 64);
            lay.word[i].from = from;
            lay.word[i].to = to;
            lay.word[i].part_of_word = (j > k);
            lay.word[i].is_word_first = (i == k);
            lay.word[i].is_word_last = (i == j);
            lay.word[i].flame_group = (short)gid;
            lay.word[i].flame_start_ms = from;
            lay.word[i].flame_end_ms = to;
            lay.word[i].flame_offset = (unsigned char)off;
            lay.word[i].flame_total = (unsigned char)(group_letters > 255 ? 255 : group_letters);
            lay.word[i].word_letters = (unsigned char)(group_letters > 255 ? 255 : group_letters);
            lay.word[i].letters = !has_real_marks ? false
                                  : (gid >= 0) ? true
                                               : sl_is_letter_capable(style, li, lay.word[i].end - lay.word[i].ms, bg);
            off += li;
        }
        k = j + 1;
    }
    // Timing stays in logical order. Derive visual positions from the full
    // shaped row so bidi runs, ligatures and joining forms survive the split.
    int travel = 0;
    for (int k = begin; k < lay.laid; k++) {
        struct laid *d = &lay.word[k];
        const char *row = lay.row[d->row];
        const struct shaped_run *run = text_shape(a->ui->te, row, lay.row_end[d->row] - row, size, true, false);
        if (k == begin || lay.word[k - 1].row != d->row) travel = 0;
        else travel += text_span(run, lay.word[k - 1].e - row, d->s - row, NULL);
        d->width = text_span(run, d->s - row, d->e - row, &d->x);
        d->travel = travel;
        travel += d->width;
    }
}
// Wrap every line once per change of lyrics, width or size; drawing then
// only walks the rows in view.
static void lay_out(struct app *a, int width, int size, int line, int gap) {
    int n = lyrics_count(a);
    const char *credit = lyrics_credit(a);
    bool local_translation = translated_current(a);
    const struct preferences *pv = &a->controls->view;
    uint64_t ckey = 1469598103934665603ull ^ (uint64_t)n;
    for (int i = 0; i < n; i++) {
        const struct lyric_word *w;
        int words = lyrics_words(a, i, false, &w);
        ckey = (ckey ^ (uint64_t)(int64_t)(lyrics_time(a, i) * 1000)) * 1099511628211ull;
        ckey = (ckey ^ (uint64_t)(int64_t)(lyrics_end(a, i) * 1000)) * 1099511628211ull;
        ckey = (ckey ^ (uint64_t)(uintptr_t)w ^ (uint64_t)words) * 1099511628211ull;
        for (const char *p = lyrics_text(a, i); *p; p++) ckey = (ckey ^ (unsigned char)*p) * 1099511628211ull;
        for (const char *p = lyrics_background(a, i); *p; p++) ckey = (ckey ^ (unsigned char)*p) * 1099511628211ull;
        for (const char *p = lyrics_romanized(a, i, false); *p; p++) ckey = (ckey ^ (unsigned char)*p) * 1099511628211ull;
        for (const char *p = lyrics_romanized(a, i, true); *p; p++) ckey = (ckey ^ (unsigned char)*p) * 1099511628211ull;
        for (const char *p = translated_line(a, i); *p; p++) ckey = (ckey ^ (unsigned char)*p) * 1099511628211ull;
    }
    for (const char *p = credit; *p; p++) ckey = (ckey ^ (unsigned char)*p) * 1099511628211ull;

    uint64_t key = ckey;
    key = (key ^ (uint64_t)width) * 1099511628211ull;
    key = (key ^ (uint64_t)size) * 1099511628211ull;
    key = (key ^ (uint64_t)line ^ ((uint64_t)gap << 16)) * 1099511628211ull;
    if (n > 0 && lyrics_end(a, n - 1) < 0)
        key = (key ^ (uint64_t)(int)a->duration) * 1099511628211ull;
    key = (key ^ (uint64_t)(pv->drop_sung | pv->join_words << 1 | pv->syllable_pace << 4 |
                            pv->lyric_style << 5 | pv->roman_display << 7 | pv->no_bg_pop << 9 |
                            pv->cider_parens_bg << 10 | (pv->cider_lyrics_translate || local_translation) << 11 |
                            pv->cider_lyrics_dual << 12)) * 1099511628211ull;
    if (key == lay.key && lay.count == n) return;
    bool content_changed = (ckey != lay.content_key || n != lay.count);
    lay.key = key;
    lay.content_key = ckey;
    lay.count = n;
    lay.verses = lay.laid = 0;
    if (content_changed) {
        sl_scroll_reset(&sl_scroll);
        sl_anim_reset();
    } else {
        sl_scroll.cascade_active = false;
        memset(sl_scroll.cascade_row_active, 0, sizeof sl_scroll.cascade_row_active);
        sl_scroll.spring_ready = false;
        sl_anim_reset();
    }
    int rows = 0, top = 0;
    int small = size * 75 / 100, small_line = line * 75 / 100, small_gap = gap / 4;
    int roman_sz = size * 60 / 100, roman_line = line * 62 / 100;
    int bg_roman_sz = small * 60 / 100, bg_roman_line = small_line * 62 / 100;
    int trans_sz = size * 55 / 100, trans_line = line * 58 / 100;
    bool timed = n && lyrics_time(a, 0) >= 0;
    // Rests of 3 s or more get the waiting dots, 5 s when sung lines fade away.
    double rest = pv->drop_sung ? 5 : 3;
    // A long instrumental opening gets the waiting dots, as a gap does.
    if (timed && lyrics_time(a, 0) >= 3) {
        lay.verse[lay.verses++] =
            (struct verse){.height = line, .lyric = -1, .parent_verse = -1, .dots = true,
                           .end = (int)lround(lyrics_time(a, 0) * 1000),
                           .lead_end = (int)lround(lyrics_time(a, 0) * 1000)};
        top += line + gap;
    }
    for (int i = 0; i < n && lay.verses < VERSES; i++) {
        const char *raw_s = lyrics_text(a, i);
        const char *roman_s = lyrics_romanized(a, i, false);
        const char *s = (pv->roman_display == SL_ROMAN_REPLACE && *roman_s) ? roman_s : raw_s;
        // Translations show under each line, or alone in its place when
        // dual-language display is off.
        const char *trans_s = (pv->cider_lyrics_translate || local_translation) ? translated_line(a, i) : "";
        bool translated = *trans_s && !pv->cider_lyrics_dual;
        if (translated) s = trans_s, trans_s = "";
        int lead_idx = lay.verses;
        struct verse *v = &lay.verse[lead_idx];
        *v = (struct verse){.row = rows, .top = top, .lyric = (short)i, .parent_verse = -1, .word = lay.laid};
        v->start = (int)lround(lyrics_time(a, i) * 1000);
        v->lead_word_start = v->start;
        if (blank(s)) {
            // Short breaks collapse. Longer ones wait with dots.
            if (!timed || verse_end(a, i) - lyrics_time(a, i) < rest) continue;
            v->dots = true;
            v->height = line;
            v->end = v->lead_end = (int)lround(verse_end(a, i) * 1000);
            top += v->height + gap;
            lay.verses++;
            continue;
        }
        const char *raw_bg = lyrics_background(a, i);
        size_t slen = strlen(s);
        bool parens_bg = pv->cider_parens_bg && !*raw_bg &&
                         ((slen >= 2 && s[0] == '(' && s[slen - 1] == ')') ||
                          (slen >= 6 && (unsigned char)s[0] == 0xef && (unsigned char)s[1] == 0xbc &&
                           (unsigned char)s[2] == 0x88 && (unsigned char)s[slen - 3] == 0xef &&
                           (unsigned char)s[slen - 2] == 0xbc && (unsigned char)s[slen - 1] == 0x89));
        v->is_bg = parens_bg;
        if (parens_bg && lead_idx > 0 && !lay.verse[lead_idx - 1].is_bg && !lay.verse[lead_idx - 1].dots)
            v->parent_verse = (short)(lead_idx - 1);
        v->rtl = sl_is_rtl(s, slen);
        const struct lyric_word *marks = NULL;
        int nmarks = s == raw_s ? lyrics_words(a, i, false, &marks) : 0;
        v->rows = wrap_rows(a, s, width, parens_bg ? small : size, &rows, marks, nmarks);
        v->height = v->rows * (parens_bg ? small_line : line);
        v->opposite = lyrics_opposite(a, i);
        double lead_end_s = lyrics_end(a, i);
        if (lead_end_s < 0) {
            // Sung lines take their own length, not the silence after them.
            int chars = 0;
            for (int r = 0; r < v->rows; r++) chars += glyphs(lay.row[v->row + r], lay.row_end[v->row + r]);
            lead_end_s = fmin(verse_end(a, i), lyrics_time(a, i) + .6 + .085 * chars);
        }
        v->lead_end = (int)lround(lead_end_s * 1000);
        // Keep a line active across short gaps (< interlude threshold) until the next line
        // starts so the last word's glow/tail never gets cut off during a brief pause.
        double ext_end_s = lead_end_s;
        if (i + 1 < n) {
            double next_s = lyrics_time(a, i + 1);
            if (next_s > lead_end_s && next_s - lead_end_s < rest) ext_end_s = next_s;
        }
        v->end = (int)lround(ext_end_s * 1000);
        if (pv->roman_display == SL_ROMAN_UNDER && *roman_s) {
            v->roman_row = rows;
            v->roman_rows = wrap_rows(a, roman_s, width, roman_sz, &rows, NULL, 0);
            v->roman_top = v->height + small_gap;
            v->height += small_gap + v->roman_rows * roman_line;
        }
        if (*trans_s) {
            v->trans_row = rows;
            v->trans_rows = wrap_rows(a, trans_s, width, trans_sz, &rows, NULL, 0);
            v->trans_top = v->height + small_gap;
            v->height += small_gap + v->trans_rows * trans_line;
        }
        // A subtitle follows its cue as a whole. Its words need not
        // correspond to the original syllables, even in number or order.
        if (timed && !translated) {
            int next_ms = (i + 1 < n) ? (int)lround(lyrics_time(a, i + 1) * 1000) : 0;
            lay_words(a, i, false, s, v->row, v->rows, parens_bg ? small : size, v->start, v->lead_end, next_ms);
            if (lay.laid > v->word) {
                if (lay.word[v->word].ms > v->lead_word_start)
                    v->lead_word_start = lay.word[v->word].ms;
                int wend = lay.word[lay.laid - 1].end;
                if (wend > v->lead_end) v->lead_end = wend;
                if (wend > v->end) v->end = wend;
            }
        }
        v->words = lay.laid - v->word;
        const char *roman_bg = lyrics_romanized(a, i, true);
        const char *bg = (pv->roman_display == SL_ROMAN_REPLACE && *roman_bg) ? roman_bg : raw_bg;
        bool has_bg = (*bg != 0) && lay.verses + 1 < VERSES;
        top += v->height + (has_bg ? small_gap : gap);
        lay.verses++;

        // Separate BGLine verse (Syllable.ts:457-570) so BG vocals get independent
        // sweeps, styling, and Background Vocal Pop-Out collapse/expand.
        if (has_bg) {
            struct verse *bgv = &lay.verse[lay.verses];
            *bgv = (struct verse){.row = rows, .top = top, .lyric = (short)i, .parent_verse = (short)lead_idx,
                                  .is_bg = true, .word = lay.laid, .opposite = v->opposite,
                                  .rtl = sl_is_rtl(bg, strlen(bg))};
            const struct lyric_word *bg_marks = NULL;
            int bg_nmarks = bg == raw_bg ? lyrics_words(a, i, true, &bg_marks) : 0;
            bgv->rows = wrap_rows(a, bg, width, small, &rows, bg_marks, bg_nmarks);
            bgv->height = bgv->rows * small_line;
            if (pv->roman_display == SL_ROMAN_UNDER && *roman_bg) {
                bgv->roman_row = rows;
                bgv->roman_rows = wrap_rows(a, roman_bg, width, bg_roman_sz, &rows, NULL, 0);
                bgv->roman_top = bgv->height + small_gap / 2;
                bgv->height += small_gap / 2 + bgv->roman_rows * bg_roman_line;
            }
            bgv->start = v->start;
            bgv->end = bgv->lead_end = v->lead_end;
            if (timed) {
                const struct lyric_word *bw = NULL;
                int bwn = lyrics_words(a, i, true, &bw);
                if (bwn > 0 && bw) {
                    bgv->start = bw[0].ms;
                    int bend = bw[bwn - 1].end > bw[bwn - 1].ms ? bw[bwn - 1].end : bw[bwn - 1].ms + 1;
                    bgv->end = bgv->lead_end = bend;
                }
                int next_ms = (i + 1 < n) ? (int)lround(lyrics_time(a, i + 1) * 1000) : 0;
                lay_words(a, i, true, bg, bgv->row, bgv->rows, small, bgv->start, bgv->lead_end,
                          next_ms > 0 ? next_ms : v->end);
                if (lay.laid > bgv->word) {
                    if (lay.word[bgv->word].ms > bgv->start)
                        bgv->lead_word_start = lay.word[bgv->word].ms;
                    else
                        bgv->lead_word_start = bgv->start;
                    int bwend = lay.word[lay.laid - 1].end;
                    if (bwend > bgv->lead_end) bgv->lead_end = bwend;
                    if (bwend > bgv->end) bgv->end = bwend;
                    if (bwend > v->end) v->end = bwend;
                } else {
                    bgv->lead_word_start = bgv->start;
                }
            }
            bgv->words = lay.laid - bgv->word;
            top += bgv->height + gap;
            lay.verses++;
        }

        // A long rest after a line waits with dots, as a blank line does.
        double next = lyrics_time(a, i + 1);
        if (timed && lyrics_end(a, i) > 0 && next - lyrics_end(a, i) >= rest && lay.verses < VERSES) {
            int dend = (int)lround(next * 1000);
            lay.verse[lay.verses++] = (struct verse){.top = top, .height = line, .lyric = (short)i,
                                                     .parent_verse = -1, .dots = true, .after = true,
                                                     .start = v->lead_end, .end = dend, .lead_end = dend};
            top += line + gap;
        }
    }
    if (*credit && lay.verses <= VERSES) {
        struct verse *v = &lay.verse[lay.verses];
        *v = (struct verse){.row = rows, .top = top + gap, .lyric = -1, .parent_verse = -1, .credit = true};
        v->rows = wrap_rows(a, credit, width, size * 42 / 100, &rows, NULL, 0);
        v->height = v->rows * line * 45 / 100;
        if (v->rows) lay.verses++;
    }
}
// Faithful port of Spicy Lyrics' GetProgress.ts wall-clock synchronization:
// runs on userspace wall-clock time (sl_now_ms), adds +100ms audio-output
// lead when playing, holds anchors on unchanged raw polls while playing,
// pulls jitter smoothly via normalizeProgress (TAU=300ms, snap >500ms),
// and completely removes the old CLOCK_MONOTONIC / wp_presentation coupling,
// 5% adjtime clamp, and 2-second freeze.
static uint64_t song_track_key(const struct app *a) {
    uint64_t h = 1469598103934665603ull;
    if (!a->have_song) return 0;
    const char *id = a->current.id[0] ? a->current.id : (a->current.path ? a->current.path : a->current.name);
    for (const char *p = id; p && *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ull;
    return h;
}
static double lyric_clock(struct app *a) {
    bool deterministic = a->native_test || !a->motion;
    if (deterministic) {
        double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
        return shown < 0 ? 0 : shown;
    }
    if (frame_clock_ready) return frame_clock_s;

    double rate = a->speed > 0 ? a->speed : 1.0;
    double now_wall = sl_now_ms();
    uint64_t tkey = song_track_key(a);
    if (tkey != sl_last_track_key) {
        sl_clock_reset(&sl_sync);
        sl_scroll_reset(&sl_scroll);
        sl_anim_reset();
        sl_last_track_key = tkey;
        sl_last_report_wall_ms = 0;
        sl_last_report_pos = -1;
        sl_last_report_playing = a->playing;
    }

    if (a->seekbar.dragging && a->duration > 0) {
        double preview = sl_clamp(a->seekbar.scrub * a->duration, 0.0, a->duration);
        sl_clock_sample(&sl_sync, tkey, preview * 1000.0, now_wall, NAN, false);
        sl_last_report_pos = preview;
        sl_last_report_wall_ms = now_wall;
        sl_last_report_playing = false;
        frame_clock_s = preview;
        frame_clock_ready = true;
        return frame_clock_s;
    }

    bool holding_seek = false;
    if (a->seekbar.until) {
        if (seekbar_now() < a->seekbar.until && fabs(a->position - a->seekbar.target) > 1.5) {
            holding_seek = true;
        } else {
            a->seekbar.until = 0;
        }
    }

    bool playing = a->playing;
    double raw_pos = holding_seek ? a->seekbar.target : a->position;
    if (!holding_seek) {
        double report_wall = a->position_wall_ms > 0 ? a->position_wall_ms : now_wall;
        if (raw_pos != sl_last_report_pos || report_wall != sl_last_report_wall_ms ||
            playing != sl_last_report_playing) {
            sl_clock_sample(&sl_sync, tkey, raw_pos * 1000.0, report_wall, NAN, playing);
            sl_last_report_pos = raw_pos;
            sl_last_report_wall_ms = report_wall;
            sl_last_report_playing = playing;
        }
    }

    // Note sign convention: Pear UI positive lyric_offset = earlier,
    // Spicy's GetProgress subtracts playbackOffset (negative = earlier).
    double pos_ms = sl_clock_progress(&sl_sync, tkey, raw_pos * 1000.0, now_wall,
                                      a->duration > 0 ? a->duration * 1000.0 : 0.0, 0.0, rate, playing, false);
    frame_clock_s = pos_ms * 0.001;
    frame_clock_ready = true;
    return frame_clock_s;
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
// The lead verse in play, or -1 before the first.
static int verse_now(const struct app *a, double t) {
    int cue = cue_at_time(a, t), found = -1;
    for (int j = 0; j < lay.verses; j++) {
        const struct verse *v = &lay.verse[j];
        if (v->credit || v->is_bg) continue;
        if (v->lyric < 0) {
            if (cue < 0 && t < lyrics_time(a, 0)) found = j;
        } else if (v->after ? v->lyric < cue || (v->lyric == cue && t * 1000 >= v->start) : v->lyric <= cue)
            found = j;
    }
    return found;
}
// ---- Lyrics in the manner of Spicy Lyrics' default style ----
// Each line is drawn into an alpha mask in device pixels: words at
// fractional positions and scales, sampled bilinearly, so a lift of a pixel
// and a half glides instead of snapping. The mask is then laid over the page
// at the line's fractional scroll position. Lines at rest (not reached yet,
// or sung and settled) keep their mask between frames; only the line being
// sung and those still settling are drawn again.
struct ink {
    unsigned char *px;
    int w, h;
    int x0, y0, x1, y1; // the part with anything drawn; empty when x0 >= x1
};
static void ink_touch(struct ink *k, int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > k->w) x1 = k->w;
    if (y1 > k->h) y1 = k->h;
    if (x0 >= x1 || y0 >= y1) return;
    if (k->x0 >= k->x1) {
        k->x0 = x0, k->y0 = y0, k->x1 = x1, k->y1 = y1;
        return;
    }
    if (x0 < k->x0) k->x0 = x0;
    if (y0 < k->y0) k->y0 = y0;
    if (x1 > k->x1) k->x1 = x1;
    if (y1 > k->y1) k->y1 = y1;
}
static struct {
    unsigned char *chunk[32];
    size_t size[32], used[32];
    int n, at;
} arena;
// Zeroed bytes that last until the next lyric frame.
static unsigned char *ink_bytes(size_t bytes) {
    bytes = (bytes + 63) & ~(size_t)63;
    for (; arena.at < arena.n; arena.at++)
        if (arena.size[arena.at] - arena.used[arena.at] >= bytes) {
            unsigned char *p = arena.chunk[arena.at] + arena.used[arena.at];
            arena.used[arena.at] += bytes;
            memset(p, 0, bytes);
            return p;
        }
    if (arena.n == (int)LEN(arena.chunk)) return NULL;
    size_t size = bytes > (16u << 20) ? bytes : 16u << 20;
    unsigned char *c = malloc(size);
    if (!c) return NULL;
    arena.chunk[arena.n] = c;
    arena.size[arena.n] = size;
    arena.used[arena.n] = bytes;
    arena.at = arena.n++;
    memset(c, 0, bytes);
    return c;
}
static void ink_reset(void) {
    for (int i = 0; i < arena.n; i++) arena.used[i] = 0;
    arena.at = 0;
}
static struct ink ink_new(int w, int h) {
    struct ink k = {w > 0 && h > 0 ? ink_bytes((size_t)w * h) : NULL, w, h, 0, 0, 0, 0};
    if (!k.px) k.w = k.h = 0;
    return k;
}
// Masks of lines at rest, kept between frames.
enum { KEPT = 64 };
static struct kept {
    uint64_t key;
    struct ink ink;
    unsigned used;
} kept[KEPT];
static unsigned kept_clock;
static const struct ink *kept_find(uint64_t key) {
    for (int i = 0; i < KEPT; i++)
        if (kept[i].key == key && kept[i].ink.px) {
            kept[i].used = ++kept_clock;
            return &kept[i].ink;
        }
    return NULL;
}
static const struct ink *kept_put(uint64_t key, const struct ink *k) {
    int old = 0;
    for (int i = 1; i < KEPT; i++)
        if (kept[i].used < kept[old].used) old = i;
    struct kept *s = &kept[old];
    size_t bytes = (size_t)k->w * k->h;
    if ((size_t)s->ink.w * s->ink.h < bytes || !s->ink.px) {
        free(s->ink.px);
        s->ink.px = malloc(bytes);
        if (!s->ink.px) {
            s->key = 0;
            s->ink.w = s->ink.h = 0;
            return k;
        }
    }
    memcpy(s->ink.px, k->px, bytes);
    s->ink.w = k->w;
    s->ink.h = k->h;
    s->ink.x0 = k->x0, s->ink.y0 = k->y0, s->ink.x1 = k->x1, s->ink.y1 = k->y1;
    s->key = key;
    s->used = ++kept_clock;
    return &s->ink;
}
// Where a piece of text lands in a mask: x' = x * scale + ox, and the same
// for y; and its fill along its own width: alphas 0-255.
struct pen {
    float scale, ox, oy;
    int lit, edge, bright, dim;
    int width; // word width in px (used when rtl is true)
    bool rtl;  // reverse gradient sweep (-90deg) for RTL scripts
};
static inline float glyph_px(const unsigned char *bits, int w, int h, int x, int y) {
    return x < 0 || y < 0 || x >= w || y >= h ? 0 : bits[y * w + x];
}
// Draws [s, e) into the mask with its pen origin at (left, baseline), before
// the pen's scale and move. Fill positions count from left.
static void ink_range(struct app *a, struct ink *k, int left, int baseline, const struct shaped_run *run,
                      size_t lo, size_t hi, int size, const struct pen *p) {
    const unsigned char *atlas = a->ui->glyphs->pixels;
    float sc = p->scale > .05f ? p->scale : .05f, inv = 1 / sc;
    int pen = 0;
    for (int gi = 0; gi < run->count; gi++) {
        const struct shaped_glyph *sg = &run->glyphs[gi];
        if (sg->cluster < lo || sg->cluster >= hi) continue;
        const struct glyph *gl = glyph_by_id(a, sg->gid, size, true, sg->face, false);
        if (!gl) break;
        if (!gl->missing && gl->width && gl->rows) {
            const unsigned char *bits = atlas + gl->offset;
            int gw = gl->width, gh = gl->rows, from = pen + sg->x_off + gl->left;
            float gx = (float)(left + from), gy = (float)(baseline - sg->y_off - gl->top);
            float x0 = gx * sc + p->ox, y0 = gy * sc + p->oy;
            int i0 = (int)floorf(x0), i1 = (int)ceilf(x0 + gw * sc) + 1, j0 = (int)floorf(y0), j1 = (int)ceilf(y0 + gh * sc) + 1;
            if (i0 < 0) i0 = 0;
            if (j0 < 0) j0 = 0;
            if (i1 > k->w) i1 = k->w;
            if (j1 > k->h) j1 = k->h;
            ink_touch(k, i0, j0, i1, j1);
            // Per column: its two source taps, their weight and the fill's alpha.
            enum { SPAN = 640 };
            short tap[SPAN];
            unsigned char wx[SPAN], fill[SPAN];
            if (i1 - i0 > SPAN) i1 = i0 + SPAN;
            for (int i = i0; i < i1; i++) {
                float u = (i + .5f - x0) * inv - .5f;
                int ux = (int)floorf(u);
                tap[i - i0] = (short)(ux < -1 ? -2 : ux >= gw ? -2 : ux);
                wx[i - i0] = (unsigned char)((u - ux) * 255 + .5f);
                int t = p->rtl ? (p->width - (from + (int)lroundf(u))) - p->lit
                               : (from + (int)lroundf(u)) - p->lit;
                fill[i - i0] = (unsigned char)(t <= 0 ? p->bright : t >= p->edge ? p->dim : p->bright + (p->dim - p->bright) * t / p->edge);
            }
            for (int j = j0; j < j1; j++) {
                float v = (j + .5f - y0) * inv - .5f;
                int vy = (int)floorf(v);
                if (vy < -1 || vy >= gh) continue;
                int fy = (int)((v - vy) * 255 + .5f);
                const unsigned char *r0 = vy >= 0 ? bits + vy * gw : NULL, *r1 = vy + 1 < gh ? bits + (vy + 1) * gw : NULL;
                unsigned char *row = k->px + (size_t)j * k->w;
                for (int i = i0; i < i1; i++) {
                    int ux = tap[i - i0];
                    if (ux == -2) continue;
                    int fx = wx[i - i0];
                    int t0 = r0 ? ((ux >= 0 ? r0[ux] : 0) * (255 - fx) + (ux + 1 < gw ? r0[ux + 1] : 0) * fx) : 0;
                    int t1 = r1 ? ((ux >= 0 ? r1[ux] : 0) * (255 - fx) + (ux + 1 < gw ? r1[ux + 1] : 0) * fx) : 0;
                    int cov = (t0 * (255 - fy) + t1 * fy) / 65025;
                    if (cov < 1) continue;
                    int add = (cov * fill[i - i0] + 127) / 255;
                    row[i] = (unsigned char)(row[i] + add - row[i] * add / 255);
                }
            }
        }
        pen += sg->x_adv;
    }
}
static void ink_text(struct app *a, struct ink *k, int left, int baseline, const char *s, const char *e, int size,
                     const struct pen *p) {
    if (!s || e <= s) return;
    const struct shaped_run *run = text_shape(a->ui->te, s, (size_t)(e - s), size, true, false);
    ink_range(a, k, left, baseline, run, 0, e - s, size, p);
}
static const struct shaped_run *shaped_row(struct app *a, const struct laid *d, int px) {
    const char *s = lay.row[d->row];
    return text_shape(a->ui->te, s, lay.row_end[d->row] - s, px, true, false);
}
static int letter_width(const struct shaped_run *run, const struct laid *d, struct sl_letter letter, int *x) {
    size_t lo = d->s - lay.row[d->row] + letter.at;
    int pos;
    int w = text_span(run, lo, lo + letter.len, &pos);
    if (x) *x = pos - d->x;
    return w;
}
// A filled disc, antialiased over its edge pixel.
static void ink_disc(struct ink *k, float cx, float cy, float r, int alpha) {
    int i0 = (int)floorf(cx - r - 1), i1 = (int)ceilf(cx + r + 1), j0 = (int)floorf(cy - r - 1), j1 = (int)ceilf(cy + r + 1);
    ink_touch(k, i0, j0, i1, j1);
    for (int j = j0 < 0 ? 0 : j0; j < j1 && j < k->h; j++)
        for (int i = i0 < 0 ? 0 : i0; i < i1 && i < k->w; i++) {
            float d = hypotf(i + .5f - cx, j + .5f - cy), cov = port_clamp(r + .5f - d, 0, 1);
            int add = (int)(cov * alpha + .5f);
            unsigned char *q = k->px + (size_t)j * k->w + i;
            *q = (unsigned char)(*q + add - *q * add / 255);
        }
}
// Three box blurs make a Gaussian of deviation sigma: a CSS blur radius r
// is sigma r / 2. Rows, then columns, each with running sums.
static void ink_blur(struct ink *k, float sigma) {
    if (sigma < .4f || !k->px || k->x0 >= k->x1) return;
    int box[3];
    float ideal = sqrtf(12 * sigma * sigma / 3 + 1);
    int lo = (int)floorf(ideal);
    if (lo % 2 == 0) lo--;
    int m = (int)lroundf((12 * sigma * sigma - 3 * lo * lo - 12 * lo - 9) / (-4.f * lo - 4));
    int reach = 0;
    for (int i = 0; i < 3; i++) reach += box[i] = (i < m ? lo : lo + 2) / 2;
    // Only the drawn part, grown by how far the blur spreads it.
    ink_touch(k, k->x0 - reach, k->y0 - reach, k->x1 + reach, k->y1 + reach);
    int x0 = k->x0, x1 = k->x1, y0 = k->y0, y1 = k->y1, w = k->w;
    unsigned char *tmp = ink_bytes((size_t)w * k->h);
    int *sum = (int *)(void *)ink_bytes(sizeof(int) * (size_t)w);
    if (!tmp || !sum) return;
    for (int pass = 0; pass < 3; pass++) {
        int r = box[pass], n = 2 * r + 1;
        if (r < 1) continue;
        // Rows.
        for (int j = y0; j < y1; j++) {
            unsigned char *row = k->px + (size_t)j * w, *out = tmp + (size_t)j * w;
            int acc = 0;
            for (int i = x0; i <= x0 + r && i < x1; i++) acc += row[i];
            for (int i = x0; i < x1; i++) {
                out[i] = (unsigned char)((acc + n / 2) / n);
                if (i + r + 1 < x1) acc += row[i + r + 1];
                if (i - r >= x0) acc -= row[i - r];
            }
        }
        // Columns, a row at a time.
        memset(sum + x0, 0, sizeof(int) * (size_t)(x1 - x0));
        for (int j = y0; j <= y0 + r && j < y1; j++)
            for (int i = x0; i < x1; i++) sum[i] += tmp[(size_t)j * w + i];
        for (int j = y0; j < y1; j++) {
            unsigned char *out = k->px + (size_t)j * w;
            const unsigned char *add = j + r + 1 < y1 ? tmp + (size_t)(j + r + 1) * w : NULL;
            const unsigned char *sub = j - r >= y0 ? tmp + (size_t)(j - r) * w : NULL;
            for (int i = x0; i < x1; i++) {
                out[i] = (unsigned char)((sum[i] + n / 2) / n);
                if (add) sum[i] += add[i];
                if (sub) sum[i] -= sub[i];
            }
        }
    }
}
// A wide blur at half resolution: a quarter of the pixels to spread, then
// filled back in bilinearly. Glows are soft enough not to show it.
static void ink_glow_blur(struct ink *k, float sigma) {
    if (sigma < 3 || !k->px || k->x0 >= k->x1) {
        ink_blur(k, sigma);
        return;
    }
    int reach = (int)ceilf(3 * sigma) + 2;
    ink_touch(k, k->x0 - reach, k->y0 - reach, k->x1 + reach, k->y1 + reach);
    int x0 = k->x0 & ~1, y0 = k->y0 & ~1, w = (k->x1 - x0 + 1) / 2, h = (k->y1 - y0 + 1) / 2;
    struct ink half = ink_new(w, h);
    if (!half.px) return;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int sx = x0 + 2 * i, sy = y0 + 2 * j, sum = 0;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++)
                    if (sx + dx < k->w && sy + dy < k->h) sum += k->px[(size_t)(sy + dy) * k->w + sx + dx];
            half.px[(size_t)j * w + i] = (unsigned char)((sum + 2) / 4);
        }
    half.x0 = half.y0 = 0, half.x1 = w, half.y1 = h;
    ink_blur(&half, sigma / 2);
    for (int y = k->y0; y < k->y1; y++) {
        float v = (y - y0 + .5f) / 2 - .5f;
        int vy = (int)floorf(v);
        float fy = v - vy;
        int ya = vy < 0 ? 0 : vy >= h ? h - 1 : vy, yb = vy + 1 >= h ? h - 1 : vy + 1 < 0 ? 0 : vy + 1;
        unsigned char *out = k->px + (size_t)y * k->w;
        const unsigned char *ra = half.px + (size_t)ya * w, *rb = half.px + (size_t)yb * w;
        for (int x = k->x0; x < k->x1; x++) {
            float u = (x - x0 + .5f) / 2 - .5f;
            int ux = (int)floorf(u);
            float fx = u - ux;
            int xa = ux < 0 ? 0 : ux >= w ? w - 1 : ux, xb = ux + 1 >= w ? w - 1 : ux + 1 < 0 ? 0 : ux + 1;
            float top = ra[xa] * (1 - fx) + ra[xb] * fx, low = rb[xa] * (1 - fx) + rb[xb] * fx;
            out[x] = (unsigned char)(top * (1 - fy) + low * fy + .5f);
        }
    }
}
// Puts glow under text: text over glow, one colour.
static void ink_under(struct ink *text, const struct ink *glow, bool compact) {
    if (!glow->px || !text->px || glow->x0 >= glow->x1) return;
    for (int j = glow->y0; j < glow->y1; j++) {
        unsigned char *t = text->px + (size_t)j * text->w;
        const unsigned char *g = glow->px + (size_t)j * glow->w;
        for (int i = glow->x0; i < glow->x1; i++)
            if (g[i]) {
                int a = compact ? g[i] / 4 : g[i] * 3 / 4;
                t[i] = (unsigned char)(t[i] + a - t[i] * a / 255);
            }
    }
    ink_touch(text, glow->x0, glow->y0, glow->x1, glow->y1);
}
// Lays a mask over the page in one colour, frac/256 px lower than row y.
struct ink_job {
    uint32_t *overlay;
    const unsigned char *px;
    int pitch, x, y, w, h, first, frac, i0, i1;
    int fade[4];
    uint32_t color;
};
// over(row + i, color, coverage) for a run of mask pixels, bit for bit, in
// blocks of sixteen with no branches so they vectorize; clear blocks are
// skipped whole. Coverage is the mask row (or two rows mixed for a fractional
// offset) scaled by v / 256.
static void lay_block(uint32_t *restrict row, const unsigned char *restrict a0, const unsigned char *restrict a1,
                      int keep, int frac, uint32_t color, int v) {
    uint32_t ca = color >> 24, crb = color & 0xff00ffu, cg = (color >> 8) & 255;
    for (int j = 0; j < 16; j++) {
        uint32_t c = (uint32_t)(a0[j] * keep + (a1 ? a1[j] : 0) * frac) >> 8;
        uint32_t al = div255(ca * (c * (uint32_t)v >> 8) + 127), k = 255 - al, d = row[j];
        uint32_t rb = crb * al + (d & 0xff00ffu) * k + 0x800080u;
        rb = ((rb + ((rb >> 8) & 0xff00ffu)) >> 8) & 0x00ff00ffu;
        uint32_t g = div255(cg * al + ((d >> 8) & 255) * k + 127);
        uint32_t na = al + div255((d >> 24) * k + 127);
        row[j] = rb | g << 8 | na << 24;
    }
}
static void lay_span(uint32_t *row, const unsigned char *a0, const unsigned char *a1, int keep, int frac, int i0,
                     int i1, uint32_t color, int v) {
    int i = i0;
    for (; i + 16 <= i1; i += 16) {
        uint64_t q[2], r[2] = {0, 0};
        memcpy(q, a0 + i, 16);
        if (a1) memcpy(r, a1 + i, 16);
        if (!(q[0] | q[1] | r[0] | r[1])) continue;
        lay_block(row + i, a0 + i, a1 ? a1 + i : NULL, keep, frac, color, v);
    }
    for (; i < i1; i++) {
        int c = (a0[i] * keep + (a1 ? a1[i] * frac : 0)) >> 8;
        if (c) over(&row[i], color, c * v >> 8);
    }
}
static void ink_rows(void *ctx, int from, int to) {
    const struct ink_job *m = ctx;
    for (int r = m->first + from; r < m->first + to; r++) {
        int y = m->y + r, v = 256;
        if (y < m->fade[1]) v = y <= m->fade[0] ? 0 : (y - m->fade[0]) * 256 / (m->fade[1] - m->fade[0]);
        if (y > m->fade[2]) {
            int out = y >= m->fade[3] ? 0 : (m->fade[3] - y) * 256 / (m->fade[3] - m->fade[2]);
            if (out < v) v = out;
        }
        if (!v) continue;
        const unsigned char *a0 = r < m->h ? m->px + (size_t)r * m->w : NULL;
        const unsigned char *a1 = r > 0 && r - 1 < m->h ? m->px + (size_t)(r - 1) * m->w : NULL;
        uint32_t *row = m->overlay + (size_t)y * m->pitch + m->x;
        int keep = 256 - m->frac;
        if (!m->frac || !a1) a1 = NULL, keep = 256;
        if (!a0) a0 = a1, a1 = NULL, keep = m->frac;
        if (!a0) continue;
        lay_span(row, a0, a1, keep, m->frac, m->i0, m->i1, m->color, v);
    }
}
// Lays mask k with its top-left at device (x, y + frac) in colour at alpha.
static void ink_lay(struct app *a, const struct ink *k, int x, float y, uint32_t color, int alpha, const int fade[4]) {
    struct graphics *g = a->ui;
    if (!k->px || alpha <= 0 || k->x0 >= k->x1) return;
    int top = pixels(a, g->clip_top), bottom = g->clip_bottom ? pixels(a, g->clip_bottom) : (int)a->height;
    if (bottom > (int)a->height) bottom = (int)a->height;
    int base = (int)floorf(y), frac = (int)((y - base) * 256);
    int r0 = top - base > k->y0 ? top - base : k->y0, r1 = k->y1 + 1;
    if (base + r1 > bottom) r1 = bottom - base;
    int i0 = x < 0 ? -x : 0, i1 = x + k->w > (int)a->width ? (int)a->width - x : k->w;
    if (i0 < k->x0) i0 = k->x0;
    if (i1 > k->x1) i1 = k->x1;
    if (r0 >= r1 || i0 >= i1) return;
    struct ink_job m = {a->overlay, k->px, (int)a->width, x, base, k->w, k->h, r0, frac, i0, i1,
                        {fade[0], fade[1], fade[2], fade[3]}, (color & 0xffffffu) | (uint32_t)clamp(alpha, 0, 255) << 24};
    record(a, ink_rows, &m, sizeof m, base + r0, r1 - r0);
}
// Spicy Lyrics' line looks, by state: words are white at 85% where sung and
// 50% where not, with a fill edge 20% of the word wide; background vocals at
// 60% and 30%. A line waiting to be sung shows at 51%, the line being sung
// at full strength and a sung one at 49.7%, easing between in 0.2 s.
enum { NOT_SUNG, ACTIVE, SUNG };
static const float SUNG_ALPHA = .85f, WAIT_ALPHA = .5f, BG_SUNG_ALPHA = .6f, BG_WAIT_ALPHA = .3f;
static float dots_open(double ms, int start, int end) {
    return (float)sl_spring_dot_open(ms, (double)start, (double)end);
}
// How far the interlude's row has opened, 0 to 1: it takes no room until
// its rest begins.
static float dots_room(double ms, const struct verse *v) {
    return (float)sl_spring_dot_room(ms, (double)v->start, (double)v->end);
}
static bool draw_dots(struct ink *k, float cx, float cy, int device, double ms, const struct verse *v,
                      int verse_idx, float dpr, struct ink *glow, float *glow_max, bool bloom,
                      bool deterministic, double anim_dt) {
    if (bloom) {
        // Bloom RefreshedDots: enter stagger, breathing 4s cycles, exit swell/shrink/fade.
        if (ms < v->start || ms >= v->end) return false;
        float r = device * .4f / 2, step = device * .4f * 1.6f;
        for (int i = 0; i < 3; i++) {
            struct sl_bloom_dot_state ds;
            sl_bloom_dot_eval(i, 3, (double)v->start, (double)v->end, ms, &ds);
            float scale = (float)ds.group_scale;
            float alpha = (float)(ds.opacity * ds.group_opacity);
            if (alpha <= 0.004f) continue;
            float x = cx + (i - 1) * step * scale;
            ink_disc(k, x, cy, r * scale, (int)(255 * port_clamp(alpha, 0, 1)));
        }
        return true;
    }
    const struct sl_spring_curves *sp = sl_get_spring_curves();
    float open = dots_open(ms, v->start, v->end);
    if (open <= 0) return false;
    double each = (v->end - v->start - SL_INTERLUDE_TIME_PADDING_MS) / 3.0;
    if (each < 50) each = 50;
    float r = device * .4f / 2, step = device * .4f * 1.6f;
    bool moving = false;
    int slot = -1;
    if (!deterministic) {
        slot = sl_dot_slot(verse_idx);
        if (sl_anim.dot_pool[slot].gen != sl_anim.gen) {
            sl_anim.dot_pool[slot].gen = sl_anim.gen;
            for (int i = 0; i < 3; i++) {
                sl_spring_init(&sl_anim.dot_pool[slot].scale[i], sl_spline_at(&sp->dot_scale, 0.0), 0.7, 0.6, sl_spline_at(&sp->dot_scale, 0.0));
                sl_spring_init(&sl_anim.dot_pool[slot].y[i], sl_spline_at(&sp->dot_y, 0.0), 1.25, 0.4, sl_spline_at(&sp->dot_y, 0.0));
                sl_spring_init(&sl_anim.dot_pool[slot].glow[i], sl_spline_at(&sp->dot_glow, 0.0), 1.0, 0.5, sl_spline_at(&sp->dot_glow, 0.0));
                sl_spring_init(&sl_anim.dot_pool[slot].opacity[i], sl_spline_at(&sp->dot_opacity, 0.0), 1.0, 0.5, sl_spline_at(&sp->dot_opacity, 0.0));
            }
        }
    }
    for (int i = 0; i < 3; i++) {
        double from = v->start + i * each, to = from + each;
        float scale, lift, shine, shade;
        if (deterministic) {
            scale = (float)sl_spring_eval_follow(&sp->dot_scale, 0.7, 0.6, 1e9, from, to, ms) * open;
            lift = (float)sl_spring_eval_follow(&sp->dot_y, 1.25, 0.4, 1e9, from, to, ms) * device;
            shine = (float)sl_spring_eval_follow(&sp->dot_glow, 1.0, 0.5, 1e9, from, to, ms);
            shade = (float)sl_spring_eval_follow(&sp->dot_opacity, 1.0, 0.5, 1e9, from, to, ms);
        } else {
            double pct = ms < from ? 0.0 : ms >= to ? 1.0 : (ms - from) / (to - from);
            sl_spring_set_goal(&sl_anim.dot_pool[slot].scale[i], sl_spline_at(&sp->dot_scale, pct), false);
            sl_spring_set_goal(&sl_anim.dot_pool[slot].y[i], sl_spline_at(&sp->dot_y, pct), false);
            sl_spring_set_goal(&sl_anim.dot_pool[slot].glow[i], sl_spline_at(&sp->dot_glow, pct), false);
            sl_spring_set_goal(&sl_anim.dot_pool[slot].opacity[i], sl_spline_at(&sp->dot_opacity, pct), false);
            scale = (float)sl_spring_step(&sl_anim.dot_pool[slot].scale[i], anim_dt) * open;
            lift = (float)sl_spring_step(&sl_anim.dot_pool[slot].y[i], anim_dt) * device;
            shine = (float)sl_spring_step(&sl_anim.dot_pool[slot].glow[i], anim_dt);
            shade = (float)sl_spring_step(&sl_anim.dot_pool[slot].opacity[i], anim_dt);
            if (!sl_spring_can_sleep(&sl_anim.dot_pool[slot].scale[i]) ||
                !sl_spring_can_sleep(&sl_anim.dot_pool[slot].y[i]) ||
                !sl_spring_can_sleep(&sl_anim.dot_pool[slot].glow[i]) ||
                !sl_spring_can_sleep(&sl_anim.dot_pool[slot].opacity[i]))
                moving = true;
        }
        float x = cx + (i - 1) * step * open, y = cy + lift;
        ink_disc(k, x, y, r * scale, (int)(255 * SUNG_ALPHA * port_clamp(shade, 0, 1)));
        if (glow && shine > .01f) {
            ink_disc(glow, x, y, r * scale, (int)(255 * port_clamp(shine * .9f, 0, 1)));
            float radius = (4 + 6 * shine) * dpr;
            if (radius > *glow_max) *glow_max = radius;
        }
    }
    return moving || (ms >= v->start && ms < v->end);
}
static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; }
// Draws a line's words into a mask for either Spring (default) or Bloom style.
// Uses grapheme/virama/ZWJ-aware sl_split_letters() so Thai combining marks,
// Indic conjuncts, and Arabic cursive shaping stay intact.
static double sl_glow_spring_step(struct sl_spring *s, double goal, double rise_freq, double rise_damp, double dt) {
    if (goal < s->p && (s->v <= 0.0 || goal <= 0.01)) {
        // Smooth critically-damped release once the glow crests (never kill upward
        // momentum mid-rise) so lyrics unglow gracefully with zero overshoot.
        sl_spring_set_frequency(s, 0.45);
        sl_spring_set_damping(s, 1.0);
    } else {
        sl_spring_set_frequency(s, rise_freq);
        sl_spring_set_damping(s, rise_damp);
    }
    sl_spring_set_goal(s, goal, false);
    double v = sl_spring_step(s, dt);
    return v > 0.0 ? v : 0.0;
}
static bool draw_words(struct app *a, struct ink *k, struct ink *glow, struct ink *letters_glow, float *glow_max,
                       float *letter_max, const struct verse *v, int pad, int span, int inset, int device, int small,
                       int line, int size, double ms, int state, int sung_at_ms, float line_scale, bool bloom,
                       bool deterministic, double anim_dt) {
    const struct sl_spring_curves *sp = sl_get_spring_curves();
    const struct preferences *pv = &a->controls->view;
    float lift_share = pv->lyric_lift / 50.f, glow_share = pv->lyric_glow / 50.f;
    bool moving = false;
    float dpr = a->scale * zoom(a) / 100.f;
    int px = v->is_bg ? small : device;
    int row_line = v->is_bg ? (line * 75 / 100) : line;
    int text_size = v->is_bg ? (size * 75 / 100) : size;
    // Lines scale about their leading edge (flipped for duet OppositeAligned or RTL, Mixed.css:1520).
    float lx = (v->opposite != v->rtl) ? (float)(pad + span + inset) : (float)pad;
    float ly = bloom ? (float)(pad + pixels(a, v->height)) : (pad + pixels(a, v->height) / 2.f);

    // Precompute continuous line sweep edges for Bloom style using real row pixel offsets.
    double sweep_edges[64];
    struct sl_sweep_span sweep_spans[64];
    double fade_px = px * SL_BLOOM_SWEEP_FADE_EM;
    int nw = v->words > 64 ? 64 : v->words;
    double last_word_end = (double)v->lead_end;
    if (bloom && nw > 0) {
        double row_base = 0.0;
        int prev_row = -1;
        double prev_row_w = 0.0;
        for (int idx = 0; idx < nw; idx++) {
            const struct laid *d = &lay.word[v->word + idx];
            bool row_start = (idx == 0) || (d->row != prev_row);
            if (row_start && idx > 0) {
                sweep_spans[idx - 1].row_end = true;
                row_base += prev_row_w;
            }
            struct sl_letter tmp[64];
            int nl = sl_split_letters(d->s, (size_t)(d->e - d->s), tmp, 64);
            int wl = d->word_letters > 0 ? d->word_letters : nl;
            double sw_s = (double)d->ms;
            double sw_e = (double)(d->end > d->ms ? d->end : d->ms + 1);
            if (d->letters) sl_emphasize_window(SL_STYLE_BLOOM, sw_s, sw_e, &sw_s, &sw_e);
            if (sw_e > last_word_end) last_word_end = sw_e;
            bool has_paced = false;
            double paced = 0.0;
            if (pv->syllable_pace && d->parts > 1 && nl > 0 && ms > sw_s && ms < sw_e) {
                int lw_tot = 0, lw_acc = 0;
                int clw[64];
                const struct shaped_run *run = shaped_row(a, d, px);
                for (int ci = 0; ci < nl; ci++) {
                    clw[ci] = letter_width(run, d, tmp[ci], NULL);
                    lw_tot += clw[ci];
                }
                if (lw_tot > 0) {
                    double raw_span = d->end > d->ms ? (double)(d->end - d->ms) : 1.0;
                    double kscale = (sw_e - sw_s) / raw_span;
                    double px_fill = 0.0;
                    for (int ci = 0; ci < nl; ci++) {
                        int part = 0, before = 0;
                        while (part + 1 < d->parts && ci >= before + d->part_glyphs[part])
                            before += d->part_glyphs[part++];
                        double ps = sw_s + (d->part_ms[part] - d->ms) * kscale;
                        double pe = part + 1 < d->parts ? sw_s + (d->part_ms[part + 1] - d->ms) * kscale : sw_e;
                        int pcnt = d->part_glyphs[part] > 0 ? d->part_glyphs[part] : 1;
                        double ls = ps + (pe - ps) * (ci - before) / pcnt;
                        double le = ps + (pe - ps) * (ci - before + 1) / pcnt;
                        if (ms < ls) break;
                        double filled = le > ls ? sl_clamp((ms - ls) / (le - ls), 0.0, 1.0) : 1.0;
                        px_fill = (double)lw_acc + (double)clw[ci] * filled;
                        lw_acc += clw[ci];
                        if (filled < 1.0) break;
                    }
                    has_paced = true;
                    paced = sl_clamp(px_fill / (double)lw_tot, 0.0, 1.0);
                }
            }
            sweep_spans[idx] = (struct sl_sweep_span){
                .x = row_base + (double)d->travel,
                .w = d->width > 1 ? (double)d->width : 1.0,
                .reach = sl_bloom_sweep_reach(d->letters, false, wl),
                .row_start = row_start,
                .row_end = false,
                .start_ms = sw_s,
                .end_ms = sw_e,
                .is_dot = false,
                .has_paced_share = has_paced,
                .paced_share = paced};
            prev_row = d->row;
            prev_row_w = lay.row_width[d->row] > 0 ? (double)lay.row_width[d->row] : (double)(d->x + d->width);
        }
        sweep_spans[nw - 1].row_end = true;
        // Update final RowEnd reach values using whole-word letter counts.
        for (int idx = 0; idx < nw; idx++) {
            if (sweep_spans[idx].row_end) {
                const struct laid *d = &lay.word[v->word + idx];
                int wl = d->word_letters;
                if (wl <= 0) {
                    struct sl_letter tmp[64];
                    wl = sl_split_letters(d->s, (size_t)(d->e - d->s), tmp, 64);
                }
                sweep_spans[idx].reach = sl_bloom_sweep_reach(d->letters, true, wl);
            }
        }
        sl_bloom_sweep_update(nw, sweep_spans, fade_px, ms, sweep_edges);
    }

    // Bloom monotonic floatCap (LyricsAnimator.ts:1524, 1583) & SUNG lift settle (2197-2221).
    double float_cap = 1.0;
    double bloom_lift_left = (bloom && state == SUNG) ? (1.0 - sl_bloom_lift(ms - (double)sung_at_ms)) : 1.0;
    if (bloom && state == SUNG &&
        (bloom_lift_left > 0.0 ||
         ms < (double)sung_at_ms + SL_BLOOM_SUNG_DIM_DELAY_MS + SL_BLOOM_SUNG_DIM_DURATION_MS ||
         ms < last_word_end + SL_BLOOM_SWEEP_RUSH_MS))
        moving = true;

    for (int idx = 0; idx < v->words; idx++) {
        int n = v->word + idx;
        const struct laid *d = &lay.word[n];
        bool bg = v->is_bg || d->bg;
        int r = d->row - v->row;
        int row_left = (v->opposite != v->rtl) ? span + inset - lay.row_width[d->row] : 0;
        int left = pad + row_left + d->x;
        const struct shaped_run *run = shaped_row(a, d, px);
        size_t lo = d->s - lay.row[d->row], hi = d->e - lay.row[d->row];
        int baseline = pad + pixels(a, r * row_line + text_size);
        double from = d->ms, to = d->end > d->ms ? d->end : d->ms + 1;
        double clock = state == NOT_SUNG ? fmin(ms, from) : ms;
        int width = d->width > 1 ? d->width : 1;

        if (bloom) {
            double sung_a = sl_bloom_sung_alpha((enum sl_line_state)state, ms, v->start, (double)sung_at_ms, bg);
            float lit_a = (float)sung_a;
            bool rushing = (state == SUNG && ms < last_word_end + SL_BLOOM_SWEEP_RUSH_MS);
            float dim_a = (float)((state == SUNG && !rushing) ? sung_a : SL_BLOOM_UNLIT_ALPHA);
            if (clock < to + 1400 && clock > from) moving = true;

            double edge_px = fade_px > 1.0 ? fade_px : 1.0;
            double half_fade = edge_px * 0.5;
            double edge = (idx < nw) ? sweep_edges[idx]
                                     : (clock >= to ? (nw > 0 ? sweep_spans[nw - 1].x + sweep_spans[nw - 1].w + half_fade : 0.0)
                                                    : -INFINITY);

            if (!d->letters) {
                double lift_u = sl_bloom_lift(clock - from);
                if (state != NOT_SUNG && lift_u < float_cap) float_cap = lift_u;
                float lift = (float)(-SL_BLOOM_LIFT_EM * (state == NOT_SUNG ? 0.0 : float_cap * bloom_lift_left) * px * lift_share);
                double sx = idx < nw ? sweep_spans[idx].x : 0.0;
                double sw_end = idx < nw ? sweep_spans[idx].end_ms : to;
                int lit_px;
                if (state == NOT_SUNG || !isfinite(edge) || edge < -1e20)
                    lit_px = -(int)ceil(edge_px) - 2;
                else if (state == SUNG && ms >= sw_end + SL_BLOOM_SWEEP_RUSH_MS && !rushing)
                    lit_px = 1 << 24;
                else
                    lit_px = (int)lround((edge - half_fade) - sx);
                struct pen p = {line_scale, lx * (1 - line_scale), ly * (1 - line_scale) + lift * line_scale,
                                lit_px, (int)lround(edge_px), (int)lroundf(255 * lit_a), (int)lroundf(255 * dim_a),
                                width, v->rtl};
                ink_range(a, k, left, baseline, run, lo, hi, px, &p);
                continue;
            }

            // Bloom RefreshedFlame (with exact center-outward push & measured FlameGroup widths).
            double emp_s, emp_e;
            sl_emphasize_window(SL_STYLE_BLOOM, from, to, &emp_s, &emp_e);
            struct sl_letter clusters[SL_FLAME_MAX];
            int count = sl_split_letters(d->s, (size_t)(d->e - d->s), clusters, SL_FLAME_MAX);
            if (count <= 0) continue;
            double widths_em[SL_FLAME_MAX];
            int lx_px[SL_FLAME_MAX], lw_px[SL_FLAME_MAX];
            for (int i = 0; i < count; i++) {
                lw_px[i] = letter_width(run, d, clusters[i], &lx_px[i]);
                widths_em[i] = px > 0 ? (double)lw_px[i] / (double)px : 0.0;
            }
            struct sl_flame_state flame = {0};
            if (d->flame_group >= 0 && d->flame_total > 0 && d->flame_total <= SL_FLAME_MAX) {
                // Multi-syllable FlameGroup: measure all sibling syllables' letter widths.
                double g_emp_s, g_emp_e;
                sl_emphasize_window(SL_STYLE_BLOOM, d->flame_start_ms, d->flame_end_ms, &g_emp_s, &g_emp_e);
                double g_widths[SL_FLAME_MAX];
                for (int gi = 0; gi < d->flame_total; gi++) g_widths[gi] = 0.45;
                for (int sj = 0; sj < v->words; sj++) {
                    const struct laid *sd = &lay.word[v->word + sj];
                    if (sd->flame_group != d->flame_group) continue;
                    struct sl_letter sc[SL_FLAME_MAX];
                    int sn = sl_split_letters(sd->s, (size_t)(sd->e - sd->s), sc, SL_FLAME_MAX);
                    const struct shaped_run *other = shaped_row(a, sd, px);
                    for (int si = 0; si < sn && sd->flame_offset + si < d->flame_total; si++) {
                        int sw = letter_width(other, sd, sc[si], NULL);
                        g_widths[sd->flame_offset + si] = px > 0 ? (double)sw / (double)px : 0.0;
                    }
                }
                run = shaped_row(a, d, px);
                int gpos = d->flame_offset;
                struct sl_flame_state gflame;
                sl_bloom_flame(d->flame_total, g_widths, g_emp_s, g_emp_e, clock, &gflame);
                flame.rest = gflame.rest;
                flame.count = count;
                for (int i = 0; i < count && gpos + i < gflame.count; i++) {
                    flame.scale[i] = gflame.scale[gpos + i];
                    flame.x_em[i] = gflame.x_em[gpos + i];
                    flame.y_em[i] = gflame.y_em[gpos + i];
                    flame.glow[i] = gflame.glow[gpos + i];
                    flame.moving[i] = gflame.moving[gpos + i];
                }
            } else {
                sl_bloom_flame(count, widths_em, emp_s, emp_e, clock, &flame);
            }
            if (flame.rest == -1) moving = true;

            for (int i = 0; i < count; i++) {
                if (clusters[i].is_space) continue;
                float lsc = (float)flame.scale[i];
                float push_x = (float)(flame.x_em[i] * px);
                float lift_y = (float)(flame.y_em[i] * bloom_lift_left * px * lift_share);
                float lcx = left + lx_px[i] + lw_px[i] * 0.5f;
                float lby = (float)baseline; // Bloom split letters grow from their baseline!
                float s = lsc * line_scale;
                float ox = (lcx * (1 - lsc) + push_x) * line_scale + lx * (1 - line_scale);
                float oy = (lby * (1 - lsc) + lift_y) * line_scale + ly * (1 - line_scale);

                double sx = (idx < nw ? sweep_spans[idx].x : 0.0) + (double)lx_px[i];
                double gp = idx < nw ? sl_bloom_sweep_gradient_pos(edge, sx, lw_px[i] > 1 ? lw_px[i] : 1, fade_px)
                                     : (clock >= to ? 100.0 : -50.0);
                double tone = sl_bloom_letter_tone(gp);
                int lit_px;
                if (state == NOT_SUNG || !isfinite(edge) || edge < -1e20)
                    lit_px = -(int)ceil(edge_px) - 2;
                else if (state == SUNG && !rushing)
                    lit_px = 1 << 24;
                else
                    lit_px = (int)lround((edge - half_fade) - sx);
                struct pen pn = {s, ox, oy, lit_px, (int)lround(edge_px), (int)lroundf(255 * lit_a),
                                 (int)lroundf(255 * dim_a), lw_px[i], v->rtl};
                ink_range(a, k, left + lx_px[i], baseline, run, lo + clusters[i].at,
                         lo + clusters[i].at + clusters[i].len, px, &pn);
                float lglow = (float)(flame.glow[i] * tone * glow_share);
                if (letters_glow && lglow > 0.008f) {
                    struct pen gq = pn;
                    gq.lit = 1 << 24;
                    gq.bright = gq.dim = (int)(255 * fminf(lglow, 1.0f));
                    ink_range(a, letters_glow, left + lx_px[i], baseline, run, lo + clusters[i].at,
                         lo + clusters[i].at + clusters[i].len, px, &gq);
                    float radius = (float)(SL_BLOOM_EMPHASIS_BLUR_EM * px + SL_BLOOM_EMPHASIS_BLUR_PX * dpr);
                    if (radius > *letter_max) *letter_max = radius;
                }
            }
            continue;
        }

        // ---- Spring Renderer (stateful Fraktality Springs when live, eval_follow when deterministic) ----
        float lit_a = bg ? BG_SUNG_ALPHA : SUNG_ALPHA, dim_a = bg ? BG_WAIT_ALPHA : WAIT_ALPHA;
        if (n < LAID && !deterministic && sl_anim.word[n].gen != sl_anim.gen) {
            double init_pct = clock >= to ? 1.0 : 0.0;
            sl_anim.word[n].gen = sl_anim.gen;
            sl_spring_init(&sl_anim.word[n].scale, sl_spline_at(&sp->word_scale, init_pct), 0.88, 0.64, sl_spline_at(&sp->word_scale, init_pct));
            sl_spring_init(&sl_anim.word[n].y, sl_spline_at(&sp->word_y, init_pct), 1.45, 0.52, sl_spline_at(&sp->word_y, init_pct));
            sl_spring_init(&sl_anim.word[n].glow, sl_spline_at(&sp->word_glow, init_pct), 1.18, 0.56, sl_spline_at(&sp->word_glow, init_pct));
        }
        bool is_last_word = (idx == v->words - 1) || (d->to >= v->lead_end - 5);
        if (!d->letters) {
            float scale, lift, raw_shine, shine;
            // Ensure short syllables (and especially line-ending words) have enough
            // spring window to complete a full Spicy Lyrics bounce and glow tail.
            double min_bounce = is_last_word ? 480.0 : 260.0;
            double min_glow = is_last_word ? 560.0 : 340.0;
            double bounce_to = to - from < min_bounce ? from + min_bounce : to;
            double glow_to = to - from < min_glow ? from + min_glow : to;
            if (is_last_word && glow_to < to + 140.0) glow_to = to + 140.0;
            if (deterministic || n >= LAID) {
                scale = (float)sl_spring_eval_follow(&sp->word_scale, 0.88, 0.64, 1e9, from, bounce_to, clock);
                lift = (float)sl_spring_eval_follow(&sp->word_y, 1.45, 0.52, 1e9, from, bounce_to, clock) * device * lift_share;
                raw_shine = (float)fmax(0.0, sl_spring_eval_follow(&sp->word_glow, 0.65, 1.0, 1e9, from, glow_to, clock));
                shine = raw_shine * glow_share;
                if (clock < glow_to + SL_SPRING_SETTLE_MS && clock > from) moving = true;
            } else {
                double pct = clock < from ? 0.0 : clock >= bounce_to ? 1.0 : (clock - from) / (bounce_to - from);
                double gpct = clock < from ? 0.0 : clock >= glow_to ? 1.0 : (clock - from) / (glow_to - from);
                sl_spring_set_goal(&sl_anim.word[n].scale, sl_spline_at(&sp->word_scale, pct), false);
                sl_spring_set_goal(&sl_anim.word[n].y, sl_spline_at(&sp->word_y, pct), false);
                scale = (float)sl_spring_step(&sl_anim.word[n].scale, anim_dt);
                lift = (float)sl_spring_step(&sl_anim.word[n].y, anim_dt) * device * lift_share;
                raw_shine = (float)sl_glow_spring_step(&sl_anim.word[n].glow, sl_spline_at(&sp->word_glow, gpct),
                                                       1.18, 0.56, anim_dt);
                shine = raw_shine * glow_share;
                if (!sl_spring_can_sleep(&sl_anim.word[n].scale) ||
                    !sl_spring_can_sleep(&sl_anim.word[n].y) ||
                    !sl_spring_can_sleep(&sl_anim.word[n].glow) ||
                    (clock >= from && clock < glow_to))
                    moving = true;
            }
            float progress = (float)port_clamp((clock - from) / (to - from), 0, 1);
            // PartOfWord transform-origin rules (flipped for RTL).
            float origin_x = d->part_of_word
                                 ? (d->is_word_first ? (v->rtl ? left : left + width)
                                    : d->is_word_last ? (v->rtl ? left + width : left)
                                                      : left + width / 2.f)
                                 : left + width / 2.f;
            float cy = baseline - .35f * px;
            float s = scale * line_scale;
            struct pen p = {s, origin_x * line_scale * (1 - scale) + lx * (1 - line_scale),
                            (cy * (1 - scale) + lift) * line_scale + ly * (1 - line_scale),
                            (int)lroundf((-.2f + 1.2f * progress) * width),
                            (int)lroundf(.2f * width) > 0 ? (int)lroundf(.2f * width) : 1,
                            (int)(255 * lit_a), (int)(255 * dim_a), width, v->rtl};
            if (state == NOT_SUNG) p.bright = p.dim;
            ink_range(a, k, left, baseline, run, lo, hi, px, &p);
            if (glow && shine > .01f) {
                struct pen q = p;
                q.lit = 1 << 24;
                q.bright = q.dim = (int)(255 * fminf(shine * .35f, 1));
                ink_range(a, glow, left, baseline, run, lo, hi, px, &q);
                float radius = (4 + 2 * fminf(raw_shine, 1.2f)) * dpr;
                if (radius > *glow_max) *glow_max = radius;
            }
            continue;
        }
        // Spring held word: emphasize window [from, to - 250ms], grapheme-aware letters.
        double end = to - 250 > from + 1 ? to - 250 : from + 1;
        float scale, lift;
        if (deterministic || n >= LAID) {
            scale = (float)sl_spring_eval_follow(&sp->word_scale, 0.88, 0.64, 1e9, from, end, clock);
            lift = (float)sl_spring_eval_follow(&sp->word_y, 1.45, 0.52, 1e9, from, end, clock) * device * lift_share;
        } else {
            double wpct = clock < from ? 0.0 : clock >= end ? 1.0 : (clock - from) / (end - from);
            sl_spring_set_goal(&sl_anim.word[n].scale, sl_spline_at(&sp->word_scale, wpct), false);
            sl_spring_set_goal(&sl_anim.word[n].y, sl_spline_at(&sp->word_y, wpct), false);
            scale = (float)sl_spring_step(&sl_anim.word[n].scale, anim_dt);
            lift = (float)sl_spring_step(&sl_anim.word[n].y, anim_dt) * device * lift_share;
            if (!sl_spring_can_sleep(&sl_anim.word[n].scale) || !sl_spring_can_sleep(&sl_anim.word[n].y) ||
                (clock >= from && clock < end))
                moving = true;
        }
        struct sl_letter clusters[SL_FLAME_MAX];
        int count = sl_split_letters(d->s, (size_t)(d->e - d->s), clusters, SL_FLAME_MAX);
        if (count <= 0) continue;
        int lslot = -1;
        if (!deterministic) {
            lslot = sl_letter_slot(n);
            if (sl_anim.letter_pool[lslot].gen != sl_anim.gen) {
                double init_pct = clock >= end ? 1.0 : 0.0;
                sl_anim.letter_pool[lslot].gen = sl_anim.gen;
                sl_anim.letter_pool[lslot].count = count;
                for (int i = 0; i < count; i++) {
                    sl_spring_init(&sl_anim.letter_pool[lslot].scale[i], sl_spline_at(&sp->letter_scale, init_pct), 0.88, 0.80, sl_spline_at(&sp->letter_scale, init_pct));
                    sl_spring_init(&sl_anim.letter_pool[lslot].y[i], sl_spline_at(&sp->letter_y, init_pct), 1.45, 0.75, sl_spline_at(&sp->letter_y, init_pct));
                    sl_spring_init(&sl_anim.letter_pool[lslot].glow[i], sl_spline_at(&sp->letter_glow, init_pct), 1.18, 0.56, sl_spline_at(&sp->letter_glow, init_pct));
                }
            }
        }
        float wcx = left + width / 2.f, wcy = baseline - .35f * px;
        for (int i = 0; i < count; i++) {
            int x;
            int wide = letter_width(run, d, clusters[i], &x);
            double ls = from + (end - from) * i / count, le = from + (end - from) * (i + 1) / count;
            if (pv->syllable_pace && d->parts > 1) {
                int part = 0, before = 0;
                while (part + 1 < d->parts && i >= before + d->part_glyphs[part]) before += d->part_glyphs[part++];
                double kk = (end - from) / (to - from > 1 ? to - from : 1);
                double ps = from + (d->part_ms[part] - from) * kk;
                double pe = part + 1 < d->parts ? from + (d->part_ms[part + 1] - from) * kk : end;
                int pn_cnt = d->part_glyphs[part] ? d->part_glyphs[part] : 1;
                ls = ps + (pe - ps) * (i - before) / pn_cnt;
                le = ps + (pe - ps) * (i - before + 1) / pn_cnt;
            }
            float lsc, llift, raw_shine, shine;
            double lglow_to = is_last_word ? to + 140.0 : to;
            if (deterministic || lslot < 0) {
                lsc = (float)sl_spring_eval_follow(&sp->letter_scale, 0.88, 0.80, 1e9, ls, le, clock);
                llift = 2 * (float)sl_spring_eval_follow(&sp->letter_y, 1.45, 0.75, 1e9, ls, le, clock) * device * lift_share;
                raw_shine = (float)fmax(0.0, sl_spring_eval_follow(&sp->letter_glow, 0.65, 1.0, 1.0, ls, lglow_to, clock));
                shine = raw_shine * glow_share;
                if (clock < lglow_to + SL_SPRING_SETTLE_MS && clock > from) moving = true;
            } else {
                double lpct = clock < ls ? 0.0 : clock >= le ? 1.0 : (clock - ls) / (le - ls > 1 ? le - ls : 1);
                double lglow_pct = clock < ls ? 0.0 : clock >= lglow_to ? 1.0 : (clock - ls) / (lglow_to - ls > 1 ? lglow_to - ls : 1);
                double lglow_goal = fmin(1.0, sl_spline_at(&sp->letter_glow, lglow_pct));
                sl_spring_set_goal(&sl_anim.letter_pool[lslot].scale[i], sl_spline_at(&sp->letter_scale, lpct), false);
                sl_spring_set_goal(&sl_anim.letter_pool[lslot].y[i], sl_spline_at(&sp->letter_y, lpct), false);
                lsc = (float)sl_spring_step(&sl_anim.letter_pool[lslot].scale[i], anim_dt);
                llift = 2 * (float)sl_spring_step(&sl_anim.letter_pool[lslot].y[i], anim_dt) * device * lift_share;
                raw_shine = (float)sl_glow_spring_step(&sl_anim.letter_pool[lslot].glow[i], lglow_goal,
                                                       1.18, 0.56, anim_dt);
                shine = raw_shine * glow_share;
                if (!sl_spring_can_sleep(&sl_anim.letter_pool[lslot].scale[i]) ||
                    !sl_spring_can_sleep(&sl_anim.letter_pool[lslot].y[i]) ||
                    !sl_spring_can_sleep(&sl_anim.letter_pool[lslot].glow[i]))
                    moving = true;
            }
            float own = (float)port_clamp((clock - ls) / (le - ls > 1 ? le - ls : 1), 0, 1);
            int lit = clock < ls ? -wide : clock >= le ? 1 << 24 : (int)lroundf((-.2f + 1.2f * sinf(own * 1.5707963f)) * wide);
            float lcx = left + x + wide / 2.f;
            float s = lsc * scale;
            float ox = wcx * (1 - scale) + lcx * (1 - lsc) * scale;
            float oy = wcy * (1 - scale) + (wcy * (1 - lsc) + llift) * scale + lift;
            struct pen pn = {s * line_scale, ox * line_scale + lx * (1 - line_scale), oy * line_scale + ly * (1 - line_scale),
                             lit, wide / 5 > 0 ? wide / 5 : 1, (int)(255 * lit_a), (int)(255 * dim_a), wide, v->rtl};
            if (state == NOT_SUNG) pn.bright = pn.dim;
            ink_range(a, k, left + x, baseline, run, lo + clusters[i].at,
                         lo + clusters[i].at + clusters[i].len, px, &pn);
            if (letters_glow && shine > .01f) {
                struct pen gq = pn;
                gq.lit = 1 << 24;
                gq.bright = gq.dim = (int)(255 * fminf(shine * (float)(SL_SPRING_LETTER_GLOW_MULT / 100.0), 1));
                ink_range(a, letters_glow, left + x, baseline, run, lo + clusters[i].at,
                         lo + clusters[i].at + clusters[i].len, px, &gq);
                float radius = (4 + 8 * fminf(raw_shine, 1.2f)) * dpr;
                if (radius > *letter_max) *letter_max = radius;
            }
        }
    }
    return moving;
}
// Persistent smooth-scroll spring (velocity preserved on retarget!), non-smooth
// ease-in-out with 240ms interlude exit delay, and exact Bloom jump-then-cascade.
static double verse_since(int j) { return j < 0 ? 0 : lay.verse[j].lyric < 0 ? 0 : lay.verse[j].start; }
static double verse_mid(int j, const double *top) {
    return j < 0 ? 0 : top[j] + lay.verse[j].height / 2.0;
}
static double lyric_scroll(int at, double ms, bool spring, const double *top,
                           bool deterministic, bool bloom, bool drop_sung,
                           double bloom_scroll_ms, const double *row_bottom,
                           double viewport_h, double min_scroll, double max_scroll) {
    if (at < 0) return verse_mid(0, top);
    double target = sl_clamp(verse_mid(at, top), min_scroll, max_scroll);
    if (deterministic) return target;

    double wall_ms = sl_now_ms();
    // Explicit seek / line-click snap.
    if (sl_scroll.snap_next) {
        sl_scroll.snap_next = false;
        sl_scroll.force_glide = false;
        sl_scroll.cascade_active = false;
        memset(sl_scroll.cascade_row_active, 0, sizeof sl_scroll.cascade_row_active);
        sl_spring_init(&sl_scroll.smooth_spring, target, 1.0, 1.0, target);
        sl_scroll.spring_ready = true;
        sl_scroll.last_step_ms = wall_ms;
        sl_scroll.ease_from = sl_scroll.ease_to = target;
        sl_scroll.last_line = at;
        sl_scroll.last_position_ms = ms;
        return target;
    }

    // Drastic position change (> 1s): snap scroll & resume from manual scroll override.
    if (sl_scroll.last_position_ms > 0 && fabs(ms - sl_scroll.last_position_ms) > SL_DRASTIC_POSITION_MS) {
        sl_scroll_resume(&sl_scroll, wall_ms);
        sl_scroll.force_glide = false;
        sl_scroll.cascade_active = false;
        memset(sl_scroll.cascade_row_active, 0, sizeof sl_scroll.cascade_row_active);
        sl_spring_init(&sl_scroll.smooth_spring, target, 1.0, 1.0, target);
        sl_scroll.spring_ready = true;
        sl_scroll.last_step_ms = wall_ms;
        sl_scroll.ease_from = sl_scroll.ease_to = target;
        sl_scroll.last_line = at;
        sl_scroll.last_position_ms = ms;
        return target;
    }
    sl_scroll.last_position_ms = ms;

    if (!sl_scroll.spring_ready) {
        sl_spring_init(&sl_scroll.smooth_spring, target, 1.0, 1.0, target);
        sl_scroll.spring_ready = true;
        sl_scroll.last_step_ms = wall_ms;
        sl_scroll.ease_from = sl_scroll.ease_to = target;
        sl_scroll.last_line = at;
        return target;
    }

    // Check if user manual scroll override should resume after 750ms cooldown.
    if (sl_scroll.user_scrolling) {
        double active_y = verse_mid(at, top);
        double cur_view_center = sl_clamp(sl_scroll.smooth_spring.p + sl_scroll.user_offset_px, min_scroll, max_scroll);
        sl_scroll.user_offset_px = cur_view_center - sl_scroll.smooth_spring.p;
        bool in_view = fabs(active_y - cur_view_center) < viewport_h * 0.45;
        sl_scroll.scroll_to_active_dir = in_view ? 0 : (active_y < cur_view_center ? -1 : 1);
        if (in_view && wall_ms - sl_scroll.last_user_scroll_ms > SL_USER_SCROLL_COOLDOWN_MS) {
            sl_scroll_resume(&sl_scroll, wall_ms);
            sl_scroll.force_glide = true;
        } else {
            return cur_view_center;
        }
    } else {
        sl_scroll.scroll_to_active_dir = 0;
    }

    // Smooth return from "Scroll to Active" pill regardless of renderer style.
    if (sl_scroll.force_glide) {
        double dt = (wall_ms - sl_scroll.last_step_ms) * 0.001;
        if (dt > 0.1) dt = 0.1;
        if (dt < 0.0) dt = 0.0;
        sl_scroll.last_step_ms = wall_ms;
        sl_spring_set_goal(&sl_scroll.smooth_spring, target, false);
        double val = sl_spring_step(&sl_scroll.smooth_spring, dt);
        sl_scroll.last_line = at;
        if (fabs(val - target) < 0.25 && fabs(sl_scroll.smooth_spring.v) < 0.05) {
            sl_scroll.smooth_spring.p = target;
            sl_scroll.smooth_spring.v = 0.0;
            sl_scroll.force_glide = false;
            return target;
        }
        return val;
    }

    // Bloom mode (LyricsVirtualizer.ts:1680-1686): base scroll SNAPS immediately
    // to target while per-row cascade offsets hold rows at old_y and ripple/tween home.
    if (bloom) {
        if (at != sl_scroll.last_line) {
            double from_y = sl_scroll.smooth_spring.p;
            sl_scroll.last_line = at;
            sl_scroll.smooth_spring.p = sl_scroll.smooth_spring.g = target;
            sl_scroll.smooth_spring.v = 0.0;
            sl_scroll_cascade_trigger(&sl_scroll, at, lay.verses, from_y, target,
                                      viewport_h, wall_ms, !drop_sung, bloom_scroll_ms, row_bottom);
        } else {
            sl_scroll.smooth_spring.p = sl_scroll.smooth_spring.g = target;
        }
        sl_scroll.last_step_ms = wall_ms;
        return sl_scroll.smooth_spring.p;
    }

    // Spring mode line change: optional 240ms interlude exit delay when not smooth-scrolling.
    if (at != sl_scroll.last_line) {
        bool leaving_dots = !spring && at > 0 && lay.verse[at - 1].dots;
        if (leaving_dots && (!sl_scroll.pending_active || sl_scroll.pending_line != at)) {
            sl_scroll.pending_active = true;
            sl_scroll.pending_line = at;
            sl_scroll.pending_at_ms = wall_ms + SL_INTERLUDE_EXIT_DELAY_MS;
        }
        if (leaving_dots && wall_ms < sl_scroll.pending_at_ms) {
            at = sl_scroll.last_line;
            target = sl_clamp(verse_mid(at, top), min_scroll, max_scroll);
        } else {
            double old_y = sl_scroll.smooth_spring.p;
            sl_scroll.pending_active = false;
            sl_scroll.last_line = at;
            if (!spring) {
                sl_scroll.ease_from = old_y;
                sl_scroll.ease_to = target;
                sl_scroll.ease_start_ms = wall_ms;
                double frames = fmin(sqrt(fabs(target - old_y)), 12.0);
                sl_scroll.ease_duration_ms = frames / 60.0 * 1000.0;
            }
        }
    }

    if (!spring) {
        double span = sl_scroll.ease_duration_ms;
        if (span <= 0.0 || wall_ms - sl_scroll.ease_start_ms >= span) {
            sl_scroll.smooth_spring.p = target;
            sl_scroll.smooth_spring.g = target;
            return target;
        }
        double u = (wall_ms - sl_scroll.ease_start_ms) / span;
        double val = sl_scroll.ease_from + (sl_scroll.ease_to - sl_scroll.ease_from) * sl_cubic_bezier(0.42, 0.0, 0.58, 1.0, u);
        sl_scroll.smooth_spring.p = val;
        return val;
    }

    double dt = (wall_ms - sl_scroll.last_step_ms) * 0.001;
    if (dt > 0.1) dt = 0.1;
    if (dt < 0.0) dt = 0.0;
    sl_scroll.last_step_ms = wall_ms;
    sl_spring_set_goal(&sl_scroll.smooth_spring, target, false);
    double rem = dt;
    while (rem > 0.0) {
        double step = rem > 0.05 ? 0.05 : rem;
        sl_spring_step(&sl_scroll.smooth_spring, step);
        rem -= step;
    }
    return sl_scroll.smooth_spring.p;
}
static bool verse_springs_settled(int verse_idx, const struct verse *v, bool bloom, bool deterministic) {
    if (deterministic || bloom) return true;
    for (int p = 0; p < SL_LINE_GLOW_POOL; p++) {
        if (sl_anim.line_glow_pool[p].gen == sl_anim.gen && sl_anim.line_glow_pool[p].verse_idx == verse_idx &&
            !sl_spring_can_sleep(&sl_anim.line_glow_pool[p].glow))
            return false;
    }
    for (int idx = 0; idx < v->words; idx++) {
        int n = v->word + idx;
        if (n >= LAID) continue;
        if (sl_anim.word[n].gen == sl_anim.gen) {
            if (!sl_spring_can_sleep(&sl_anim.word[n].scale) ||
                !sl_spring_can_sleep(&sl_anim.word[n].y) ||
                !sl_spring_can_sleep(&sl_anim.word[n].glow))
                return false;
        }
        if (lay.word[n].letters) {
            for (int p = 0; p < SL_LETTER_POOL; p++) {
                if (sl_anim.letter_pool[p].gen != sl_anim.gen || sl_anim.letter_pool[p].laid_idx != n) continue;
                for (int i = 0; i < sl_anim.letter_pool[p].count; i++) {
                    if (!sl_spring_can_sleep(&sl_anim.letter_pool[p].scale[i]) ||
                        !sl_spring_can_sleep(&sl_anim.letter_pool[p].y[i]) ||
                        !sl_spring_can_sleep(&sl_anim.letter_pool[p].glow[i]))
                        return false;
                }
            }
        }
    }
    return true;
}
// Draws the lyrics into a column and returns whether anything is moving,
// so the caller asks for the next frame.
static bool lyric_column(struct app *a, int x, int y, int w, int h, int size, bool dark_surface, bool compact_view) {
    struct graphics *g = a->ui;
    lyrics_col_x = x;
    lyrics_col_y = y;
    lyrics_col_w = w;
    lyrics_col_h = h;
    lyrics_col_drawn = true;
    // Masks from an earlier column this frame are laid down before reuse.
    ops_flush(a);
    ink_reset();
    const struct preferences *p = &a->controls->view;
    bool bloom = (p->lyric_style == SL_STYLE_BLOOM);
    enum lyric_mode mode = lyrics_mode(a);
    int line = (int)lroundf(size * (compact_view ? 1.24f : 1.21f));
    int gap = (int)lroundf(size * (bloom ? (float)SL_BLOOM_GAP_EM : compact_view ? .68f : .59f));
    int small_gap = gap / 4;
    int wrap = w - w / 20;
    // Duet lines lean away from each other: each voice keeps its own edge
    // and stops 15% of the column short of the other (5% with the option off).
    bool duet = false;
    for (int i = 0; i < lyrics_count(a) && !duet; i++) duet = lyrics_opposite(a, i);
    if (duet) wrap -= w * (p->no_duet_inset ? 5 : 15) / 100;
    int device = pixels(a, size), small = device * 75 / 100;
    int roman_px = device * 60 / 100, trans_px = device * 55 / 100;
    float dpr = a->scale * zoom(a) / 100.f;
    lay_out(a, pixels(a, wrap), device, line, gap);
    if (!lay.verses) return false;
    bool deterministic = a->native_test || !a->motion;
    double now_wall = sl_now_ms();
    // Pear's offset UI: positive brings lyrics earlier; add per-song offset.
    int total_offset_ms = p->lyric_offset + song_offset_ms(a);
    double t = lyric_clock(a) + total_offset_ms / 1000.0, ms = t * 1000.0;
    double proc_ms = bloom ? ms - SL_BLOOM_POSITION_OFFSET_MS : ms;
    bool timed = lyrics_time(a, 0) >= 0 && mode != LYRIC_STATIC;

    // Update frame dt for stateful Spring pool.
    if (!deterministic) {
        if (!sl_anim.valid || fabs(proc_ms - sl_anim.last_pos_ms) > SL_DRASTIC_POSITION_MS) {
            sl_anim_reset();
            sl_anim.valid = true;
            sl_anim.last_wall_ms = now_wall;
            sl_anim.dt_s = 0.0;
        } else {
            sl_anim.dt_s = sl_clamp((now_wall - sl_anim.last_wall_ms) * 0.001, 0.0, 0.05);
            sl_anim.last_wall_ms = now_wall;
        }
        sl_anim.last_pos_ms = proc_ms;
    }

    // Build ScrollTarget.ts line list mapping scroll index -> lay.verse index.
    static struct sl_scroll_line slines[VERSES + 2];
    static int sv_map[VERSES + 2];
    int scnt = 0;
    if (timed && lay.verses > 0) {
        for (int j = 0; j < lay.verses; j++) {
            const struct verse *v = &lay.verse[j];
            if (v->credit) continue;
            sv_map[scnt] = j;
            slines[scnt++] = (struct sl_scroll_line){
                .start_ms = v->lyric < 0 && !v->after ? 0.0 : (double)v->start,
                .end_ms = (double)v->end,
                .lead_word_start_ms = (double)v->lead_word_start,
                .is_bg = v->is_bg,
                .is_dot = v->dots};
        }
    }

    // Active line at real playback position (for blur & line state).
    int now = -1;
    if (timed && scnt > 0) {
        int picked = sl_pick_scroll_line(slines, scnt, proc_ms);
        now = picked >= 0 ? sv_map[picked] : verse_now(a, proc_ms * 0.001);
    }

    // Bloom timed scroll (GetBloomScroll from ScrollToActiveLine.ts:381-404, 608-629).
    // ScrollToActiveLine uses Position (`ms`, without Bloom's -33.5ms Animate offset),
    // and bloomEarly only applies in tiny card/PiP views (< 300px tall).
    bool bloom_timed = bloom && !p->drop_sung && timed;
    bool bloom_early = bloom_timed && compact_view && h < 300;
    double bloom_scroll_ms = SL_BLOOM_SCROLL_MAX_MS;
    double scroll_lead_ms = p->early_scroll ? p->early_ms : 0.0;
    if (bloom_timed && scnt > 0) {
        int next_lead = -1;
        for (int j = 0; j < lay.verses; j++) {
            const struct verse *v = &lay.verse[j];
            if (!v->credit && !v->is_bg && v->start > ms) {
                next_lead = j;
                break;
            }
        }
        double next_start = next_lead >= 0 ? (double)lay.verse[next_lead].start : INFINITY;
        double prev_end = -INFINITY;
        if (next_lead >= 0) {
            for (int j = next_lead - 1; j >= 0; j--) {
                const struct verse *v = &lay.verse[j];
                if (v->credit) continue;
                if (v->lead_end > prev_end) prev_end = (double)v->lead_end;
                if (!v->is_bg) break;
            }
        }
        double b_ms = SL_BLOOM_SCROLL_MAX_MS, b_lead = 0.0;
        sl_bloom_scroll_timing(prev_end, next_start, &b_ms, &b_lead);
        bloom_scroll_ms = b_ms;
        if (bloom_early) scroll_lead_ms = b_lead;
    }

    // Scroll target verse (ScrollToActiveLine.ts:625 uses Position + PositionOffset).
    int target_verse = now;
    if (timed && scnt > 0) {
        double scroll_pos_ms = ms + scroll_lead_ms;
        int picked = sl_pick_scroll_line(slines, scnt, scroll_pos_ms);
        if (picked >= 0) target_verse = sv_map[picked];
        else {
            int vn = verse_now(a, scroll_pos_ms * 0.001);
            if (vn >= 0) target_verse = vn;
        }
    }
    if (bloom_timed && target_verse != sl_bloom_focus_verse) {
        sl_bloom_focus_verse = target_verse;
        sl_bloom_focus_at_ms = proc_ms;
    }

    bool moving = false;
    bool all_sung = timed && lay.verses > 0;
    for (int j = 0; j < lay.verses; j++) {
        const struct verse *v = &lay.verse[j];
        if (!v->credit && !v->dots && proc_ms < v->end) {
            all_sung = false;
            break;
        }
    }

    // Background Vocal Pop-Out state (LyricsAnimator.ts:914-945), active in both Spring and Bloom when enabled.
    bool bg_pop_enabled = !p->no_bg_pop && timed;
    bool list_moving = sl_scroll.cascade_active || sl_scroll.force_glide || sl_scroll.pending_active;
    static double bg_open[VERSES + 2];
    static double top[VERSES + 2];
    static double row_bottom[VERSES + 2];
    double shift = 0;
    for (int j = 0; j < lay.verses; j++) {
        const struct verse *v = &lay.verse[j];
        bg_open[j] = 1.0;
        if (v->is_bg && bg_pop_enabled && v->parent_verse >= 0) {
            const struct verse *pv_line = &lay.verse[v->parent_verse];
            int pstate = proc_ms < pv_line->start ? NOT_SUNG : proc_ms < pv_line->end ? ACTIVE : SUNG;
            int bstate = proc_ms < v->start ? NOT_SUNG : proc_ms < v->end ? ACTIVE : SUNG;
            bool want = (pstate == ACTIVE || bstate == ACTIVE);
            if (!want && pstate == SUNG && bstate == SUNG && sl_anim.bg_pop[j].gen == sl_anim.gen &&
                sl_anim.bg_pop[j].want_open && !list_moving) {
                want = true; // hold open until list moves so it folds inside a scroll
            }
            if (deterministic) {
                bg_open[j] = want ? 1.0 : 0.0;
            } else {
                if (sl_anim.bg_pop[j].gen != sl_anim.gen) {
                    sl_anim.bg_pop[j].gen = sl_anim.gen;
                    sl_anim.bg_pop[j].open = want ? 1.0f : 0.0f;
                    sl_anim.bg_pop[j].want_open = want;
                    sl_anim.bg_pop[j].anim_active = false;
                } else if (sl_anim.bg_pop[j].want_open != want) {
                    sl_anim.bg_pop[j].want_open = want;
                    sl_anim.bg_pop[j].anim_active = true;
                    sl_anim.bg_pop[j].anim_start_ms = now_wall;
                    sl_anim.bg_pop[j].anim_from = sl_anim.bg_pop[j].open;
                }
                if (sl_anim.bg_pop[j].anim_active) {
                    double dur = want ? 500.0 : 300.0;
                    double u = (now_wall - sl_anim.bg_pop[j].anim_start_ms) / dur;
                    if (u >= 1.0) {
                        sl_anim.bg_pop[j].open = want ? 1.0f : 0.0f;
                        sl_anim.bg_pop[j].anim_active = false;
                    } else {
                        double e = sl_cubic_bezier(0.22, 1.0, 0.36, 1.0, u);
                        sl_anim.bg_pop[j].open = (float)(sl_anim.bg_pop[j].anim_from + ((want ? 1.0 : 0.0) - sl_anim.bg_pop[j].anim_from) * e);
                        moving = true;
                    }
                }
                bg_open[j] = sl_anim.bg_pop[j].open;
            }
        }
        top[j] = v->top - shift;
        int row_gap = (j + 1 < lay.verses && lay.verse[j + 1].is_bg) ? small_gap : gap;
        if (v->dots && timed) {
            float room = dots_room(proc_ms, v);
            shift += (v->height + row_gap) * (1 - room);
            if (room > 0 && room < 1) moving = true;
        } else if (v->is_bg && bg_pop_enabled) {
            shift += (v->height + row_gap) * (1.0 - bg_open[j]);
        }
        row_bottom[j] = top[j] + v->height;
    }

    double min_scroll = lay.verses > 0 ? verse_mid(0, top) : 0.0;
    double max_scroll = lay.verses > 0 ? verse_mid(lay.verses - 1, top) : 0.0;
    if (max_scroll < min_scroll) max_scroll = min_scroll;
    double scroll = timed ? lyric_scroll(target_verse, proc_ms, p->smooth_scroll, top,
                                         deterministic, bloom, p->drop_sung,
                                         bloom_scroll_ms, row_bottom, (double)h,
                                         min_scroll, max_scroll)
                          : 0;
    if (!deterministic && bloom && sl_scroll_cascade_step(&sl_scroll, lay.verses, now_wall))
        moving = true;
    if (timed && target_verse >= 0) {
        double rest = sl_clamp(verse_mid(target_verse, top), min_scroll, max_scroll);
        if (fabs(scroll - rest) > .01 || sl_scroll.pending_active || sl_scroll.force_glide ||
            (target_verse + 1 < lay.verses && p->early_scroll && verse_since(target_verse + 1) - proc_ms < scroll_lead_ms + 1300))
            moving = true;
    }

    // Focus anchor: immersive uses Bloom 85px / Spring 60px offset; compact sidebar anchors higher.
    double focus;
    if (!timed)
        focus = y + 28;
    else if (compact_view)
        focus = y + clamp(h / 3, 70, 252);
    else
        focus = y + h / 2.0 - (bloom ? fmin(85, h * .12) : fmin(60, h * .10));

    int saved_top = g->clip_top, saved_bottom = g->clip_bottom;
    g->clip_top = y;
    g->clip_bottom = y + h;
    int top_fade = clamp(h * 11 / 100, 32, 96);
    int bot_fade = clamp(h * 14 / 100, 40, 128);
    int fade[4] = {pixels(a, y), pixels(a, y + top_fade), pixels(a, y + h - bot_fade), pixels(a, y + h)};

    uint32_t fg_ink = dark_surface ? RGBA(255, 255, 255, 255) : COLOR(TEXT_INK);
    uint32_t hover_bg = dark_surface ? RGBA(255, 255, 255, 26) : PAINT(TEXT_INK, 26);
    uint32_t chip_bg = dark_surface ? RGBA(18, 18, 22, 232) : PAINT(PANEL_FILL, 236);
    uint32_t chip_fg = dark_surface ? RGBA(255, 255, 255, 255) : WHITE;

    struct motion *m = a->motion;
    int left = pixels(a, x), span = pixels(a, wrap);
    int inset = duet ? pixels(a, w - w / 20) - span : 0;
    int pad = (int)(22 * dpr + device * .2f);
    // Clear blur while user is manually scrolling (HideLineBlur).
    bool soften = timed && now >= 0 && !p->sharp_lyrics && !a->legacy && !sl_scroll.user_scrolling &&
                  !(compact_view && CONTRAST);
    const struct sl_spring_curves *sp_curves = sl_get_spring_curves();

    for (int j = 0; j < lay.verses; j++) {
        const struct verse *v = &lay.verse[j];
        if (v->is_bg && bg_pop_enabled && bg_open[j] <= 0.01) continue;
        double cascade_y = (!deterministic && bloom && !sl_scroll.user_scrolling && !sl_scroll.force_glide)
                               ? sl_scroll_cascade_row_offset(&sl_scroll, j)
                               : 0.0;
        double bg_slide = (v->is_bg && bg_pop_enabled) ? (-0.6 * (size * 0.75) * (1.0 - bg_open[j])) : 0.0;
        double vtop = (timed ? focus + top[j] - scroll : focus + v->top) + cascade_y + bg_slide;
        if (vtop + v->height + 40 < y || vtop - 40 > y + h) continue;
        float device_top = (float)(vtop * a->scale * zoom(a) / 100.0);
        if (v->credit) {
            int ca = all_sung ? 185 : 120;
            struct sweep k = {1 << 24, 1, ca, ca, {fade[0], fade[1], fade[2], fade[3]}, fg_ink};
            for (int r = 0; r < v->rows; r++)
                sweep_text(a, left, (int)lroundf(device_top) + pixels(a, (r + 1) * line * 45 / 100), lay.row[v->row + r],
                           lay.row_end[v->row + r], device * 42 / 100, &k);
            continue;
        }
        int start = v->lyric < 0 && !v->after ? 0 : v->start, end = v->end, lead_end = v->lead_end;
        int state = !timed ? SUNG : proc_ms < start ? NOT_SUNG : proc_ms < end ? ACTIVE : SUNG;
        int sung_at = end;
        // getBloomLineState (LyricsAnimator.ts:1280-1288): early scroll marks finished lines above as Sung.
        if (bloom_early && target_verse >= 0 && state == ACTIVE && j < target_verse && proc_ms >= lead_end) {
            state = SUNG;
            sung_at = lead_end;
        }
        bool hot = m && v->lyric >= 0 && !v->after && !v->is_bg &&
                   motion_same(m->hot, LYRICS_LINE, v->lyric, x + 8, (int)vtop + v->height / 2);
        if (v->dots) {
            if (!timed || state != ACTIVE) continue;
            moving |= a->playing;
            int dh = pixels(a, line) + 2 * pad, dw = device * 3 + 2 * pad;
            struct ink k = ink_new(dw, dh), halo = ink_new(dw, dh);
            float halo_max = 0;
            int at = (v->opposite ? left + span + inset - device * 2 : left) - pad;
            if (draw_dots(&k, pad + device * .9f, pad + pixels(a, line) / 2.f, device, proc_ms, v, j,
                          dpr, &halo, &halo_max, bloom, deterministic, sl_anim.dt_s))
                moving = true;
            if (!bloom) {
                ink_glow_blur(&halo, halo_max / 2);
                ink_under(&k, &halo, compact_view);
            }
            ink_lay(a, &k, at, device_top - pad, fg_ink, 255, fade);
            continue;
        }
        // Lines away from the one in play blur by 1.25 px a line, at most 6.83125.
        // Smoothly ramp blur in after a brief hold on SUNG lines so the last word doesn't
        // snap blurry in one frame while its glow is still fading out.
        float blur = 0;
        int dist_ref = v->is_bg && v->parent_verse >= 0 ? v->parent_verse : j;
        if (soften && state != ACTIVE && dist_ref != now && !hot) {
            int distance = abs(dist_ref - now);
            // The reading column keeps adjacent verses sharp. Reserve
            // the deeper optical falloff for full-window lyrics.
            float target_blur = compact_view ? fminf(.85f, .28f * (distance - 1))
                                             : (float)sl_spring_blur_px(distance);
            if (state == SUNG) {
                double bu = sl_clamp((proc_ms - (double)sung_at - 180.0) / 380.0, 0.0, 1.0);
                blur = target_blur * (float)sl_cubic_bezier(0.39, 0.575, 0.565, 1.0, bu);
            } else {
                blur = target_blur;
            }
        }
        float opacity = 1.0f;
        float line_scale = 1.0f;
        if (!timed) {
            opacity = 1.0f;
        } else if (bloom) {
            // Mixed.css:1676-1677 — Bloom container opacity stays 1.0 so pixel tones
            // (0.18..0.94) are never double-multiplied!
            opacity = 1.0f;
            if (!v->is_bg) {
                bool is_focus = bloom_timed && (j == target_verse);
                double f_start = (is_focus && state == NOT_SUNG) ? sl_bloom_focus_at_ms : (double)start;
                line_scale = (float)sl_bloom_line_scale((enum sl_line_state)state, proc_ms, f_start, sung_at, is_focus);
            }
        } else {
            opacity = (float)sl_spring_line_opacity((enum sl_line_state)state, proc_ms, start, end);
            if (v->is_bg && state == NOT_SUNG && v->parent_verse == now) opacity = 0.85f;
            if (mode == LYRIC_LINE && !v->is_bg)
                line_scale = (float)sl_spring_line_scale((enum sl_line_state)state, proc_ms, start, end);
        }
        if (v->is_bg && bg_pop_enabled) {
            opacity *= (float)bg_open[j];
            line_scale *= (float)(0.80 + 0.20 * bg_open[j]);
        }
        if (p->drop_sung && timed && !all_sung) {
            // MinimalLyricsMode ("Fade away previous lines") + KeepOverlappingLines.
            float into = (float)sl_cubic_bezier(.42, 0, .58, 1, (proc_ms - start) / 400.0);
            float out = (float)port_clamp((proc_ms - end) / 400.0, 0, 1);
            float scale_out = (float)sl_cubic_bezier(.42, 0, .58, 1, (proc_ms - end) / 400.0);
            bool sung_after_active = p->keep_overlap && state == SUNG && j > now;
            if (sung_after_active) {
                opacity = bloom ? 1.0f : .45f;
                line_scale = 1.0f;
                blur = 0;
            } else if (state == NOT_SUNG) {
                opacity = bloom ? 1.0f : .5f, line_scale = .965f;
            } else if (state == ACTIVE) {
                opacity = bloom ? 1.0f : (.5f + .5f * port_clamp((float)(proc_ms - start) / 400.f, 0, 1));
                line_scale = .965f + .035f * into;
            } else {
                opacity = 1 - out, line_scale = 1 - .05f * scale_out;
                if (out >= 1 && !hot) continue;
            }
        }
        if (all_sung && timed && p->drop_sung) {
            opacity = .5f;
            line_scale = 1.0f;
        }
        if (compact_view && timed && !v->is_bg && !p->drop_sung && !bloom)
            opacity = fmaxf(opacity, CONTRAST ? .95f : .78f);
        if (hot) opacity = 1, blur = 0;
        if (hot && timed && !p->no_hover_box) {
            int bx = x - w / 400 - 6, bw = w - w / 20 + w / 200 + 12, by = (int)vtop - w * 85 / 10000 - 4;
            box(a, bx, by, bw, v->height + w * 17 / 1000 + 8, 16, hover_bg);
        }
        // Settled lines keep their mask. Include sung_at/end so Bloom's SUNG dim
        // (250ms delay + 350ms fade) and lift settle complete before caching.
        int last = sung_at > lead_end ? sung_at : lead_end;
        for (int n = v->word; n < v->word + v->words; n++) last = lay.word[n].end > last ? lay.word[n].end : last;
        bool still = (!timed || state == NOT_SUNG || (state == SUNG && proc_ms >= last + SL_SPRING_SETTLE_MS)) &&
                     verse_springs_settled(j, v, bloom, deterministic);
        bool active_glow = timed && !still;
        int blur_px = (int)lroundf(blur * dpr * 4);
        int text_px = v->is_bg ? small : device;
        int row_line = v->is_bg ? (line * 75 / 100) : line;
        int text_size = v->is_bg ? (size * 75 / 100) : size;
        uint64_t key = mix(mix(mix(mix(lay.key, (uint64_t)j), (uint64_t)state), (uint64_t)blur_px),
                           mix((uint64_t)text_px, (uint64_t)(line_scale * 1000) ^ (uint64_t)inset << 20));
        key = mix(key, (uint64_t)p->lyric_lift << 8 ^ (uint64_t)p->lyric_glow ^
                       (uint64_t)bloom << 24 ^ (uint64_t)compact_view << 25);
        bool line_mode_active = (!v->words || mode == LYRIC_STATIC);
        if (bloom && line_mode_active && timed && state != NOT_SUNG) {
            double lm_a = sl_bloom_line_mode_alpha((enum sl_line_state)state, proc_ms, start, sung_at);
            key = mix(key, (uint64_t)lround(lm_a * 255));
        }
        const struct ink *ready = still ? kept_find(key) : NULL;
        int kw = span + inset + 2 * pad, kh = pixels(a, v->height) + 2 * pad;
        if (!ready) {
            bool has_letters = false;
            if (!line_mode_active && active_glow && p->lyric_glow > 0) {
                for (int n = v->word; n < v->word + v->words; n++)
                    if (lay.word[n].letters) {
                        has_letters = true;
                        break;
                    }
            }
            struct ink k = ink_new(kw, kh);
            struct ink halo = (active_glow && p->lyric_glow > 0 && !bloom) ? ink_new(kw, kh) : (struct ink){0};
            struct ink lhalo = has_letters ? ink_new(kw, kh) : (struct ink){0};
            float halo_max = 0, letter_max = 0;
            bool words_moving = false;
            if (line_mode_active) {
                // Static or Line-synced lyrics: whole rows (+ LineGlow spring in Spring Line mode).
                double a_val;
                if (mode == LYRIC_STATIC || !timed) {
                    a_val = 1.0;
                } else if (bloom) {
                    a_val = sl_bloom_line_mode_alpha((enum sl_line_state)state, proc_ms, start, sung_at);
                    if (v->is_bg && a_val > SL_BLOOM_BG_LIT_ALPHA) a_val = SL_BLOOM_BG_LIT_ALPHA;
                } else {
                    double ease_on = sl_cubic_bezier(0.37, 0.0, 0.63, 1.0, (proc_ms - start) / 200.0);
                    double hi_a = v->is_bg ? BG_SUNG_ALPHA : SUNG_ALPHA;
                    double lo_a = v->is_bg ? BG_WAIT_ALPHA : compact_view ? .57 : .35;
                    a_val = state == NOT_SUNG ? lo_a : state == ACTIVE ? (lo_a + (hi_a - lo_a) * ease_on) : hi_a;
                }
                float lm_lx = (v->opposite != v->rtl) ? (float)(pad + span + inset) : (float)pad;
                struct pen pn = {line_scale, lm_lx * (1 - line_scale),
                                 (pad + pixels(a, v->height) / 2.f) * (1 - line_scale),
                                 1 << 24, 1, (int)lround(255 * a_val), (int)lround(255 * a_val), span, v->rtl};
                for (int r = 0; r < v->rows; r++) {
                    int i = v->row + r, at = (v->opposite != v->rtl) ? span + inset - lay.row_width[i] : 0;
                    ink_text(a, &k, pad + at, pad + pixels(a, r * row_line + text_size), lay.row[i], lay.row_end[i], text_px, &pn);
                }
                if (!bloom && mode == LYRIC_LINE && (state == ACTIVE || state == SUNG) && halo.px) {
                    float raw_lg;
                    if (deterministic) {
                        raw_lg = (float)fmax(0.0, sl_spring_eval_follow(&sp_curves->line_glow, 0.65, 1.0, 1e9, start, end, proc_ms));
                    } else {
                        int gslot = sl_line_glow_slot(j);
                        if (sl_anim.line_glow_pool[gslot].gen != sl_anim.gen) {
                            sl_anim.line_glow_pool[gslot].gen = sl_anim.gen;
                            sl_spring_init(&sl_anim.line_glow_pool[gslot].glow, 0.0, 1.0, 0.5, 0.0);
                        }
                        double pct = (proc_ms - start) / (end > start ? end - start : 1);
                        double goal = state == ACTIVE ? sl_spline_at(&sp_curves->line_glow, pct) : 0.0;
                        raw_lg = (float)sl_glow_spring_step(&sl_anim.line_glow_pool[gslot].glow, goal,
                                                            1.0, 0.5, sl_anim.dt_s);
                        if (!sl_spring_can_sleep(&sl_anim.line_glow_pool[gslot].glow)) moving = true;
                    }
                    float lg = raw_lg * (p->lyric_glow / 50.f);
                    if (lg > 0.01f) {
                        struct pen gq = pn;
                        gq.bright = gq.dim = (int)(255 * fminf(lg * 0.45f, 1.0f));
                        for (int r = 0; r < v->rows; r++) {
                            int i = v->row + r, at = (v->opposite != v->rtl) ? span + inset - lay.row_width[i] : 0;
                            ink_text(a, &halo, pad + at, pad + pixels(a, r * row_line + text_size), lay.row[i], lay.row_end[i], text_px, &gq);
                        }
                        halo_max = (4 + 8 * fminf(raw_lg, 1.2f)) * dpr;
                    }
                }
            } else {
                words_moving = draw_words(a, &k, halo.px ? &halo : NULL, lhalo.px ? &lhalo : NULL, &halo_max, &letter_max, v,
                                          pad, span, inset, device, small, line, size, proc_ms, state, sung_at, line_scale, bloom,
                                          deterministic, sl_anim.dt_s);
                if (words_moving) moving = true;
            }

            // Romanized row (0.6em, 0.65 opacity) with timed syllable sweep (-20%..100%).
            if (v->roman_rows > 0) {
                const struct lyric_word *rw = NULL;
                int rn = lyrics_romanized_words(a, v->lyric, v->is_bg, &rw);
                const char *rtext = lyrics_romanized(a, v->lyric, v->is_bg);
                int rbase_base = pad + pixels(a, v->roman_top);
                int r_px = v->is_bg ? (small * 60 / 100) : roman_px;
                int r_line = v->is_bg ? (line * 75 / 100 * 62 / 100) : (line * 62 / 100);
                int r_size = v->is_bg ? (size * 75 / 100 * 60 / 100) : (size * 60 / 100);
                for (int r = 0; r < v->roman_rows; r++) {
                    int ri = v->roman_row + r, at = (v->opposite != v->rtl) ? span + inset - lay.row_width[ri] : 0;
                    int rbaseline = rbase_base + pixels(a, r * r_line + r_size);
                    if (rn > 0 && state == ACTIVE) {
                        const char *rs = lay.row[ri], *re = lay.row_end[ri];
                        for (int wi = 0; wi < rn; wi++) {
                            const char *ws = rtext + rw[wi].at, *we = ws + rw[wi].len;
                            if (ws < rs || ws >= re) continue;
                            if (we > re) we = re;
                            int wpx = advance(a, ws, we, r_px);
                            double prog = port_clamp((proc_ms - rw[wi].ms) / (rw[wi].end > rw[wi].ms ? rw[wi].end - rw[wi].ms : 1), 0, 1);
                            struct pen rp = {line_scale, pad * (1 - line_scale),
                                             (pad + pixels(a, v->height) / 2.f) * (1 - line_scale),
                                             (int)lroundf((-.2f + 1.2f * (float)prog) * wpx),
                                             wpx / 5 > 0 ? wpx / 5 : 1,
                                             (int)(255 * .75f), (int)(255 * .38f), wpx, v->rtl};
                            int rx = advance(a, rs, ws, r_px);
                            ink_text(a, &k, pad + at + rx, rbaseline, ws, we, r_px, &rp);
                        }
                    } else {
                        int ra = (int)(255 * (state == NOT_SUNG ? .35f : .65f));
                        struct pen rp = {line_scale, pad * (1 - line_scale),
                                         (pad + pixels(a, v->height) / 2.f) * (1 - line_scale),
                                         1 << 24, 1, ra, ra, span, v->rtl};
                        ink_text(a, &k, pad + at, rbaseline, lay.row[ri], lay.row_end[ri], r_px, &rp);
                    }
                }
            }
            // Translation row (0.55em, subtle muted opacity).
            if (v->trans_rows > 0) {
                int ta = (int)(255 * (state == NOT_SUNG ? .48f : .68f));
                struct pen tp = {line_scale, pad * (1 - line_scale),
                                 (pad + pixels(a, v->height) / 2.f) * (1 - line_scale),
                                 1 << 24, 1, ta, ta, span, false};
                for (int r = 0; r < v->trans_rows; r++) {
                    int ti = v->trans_row + r, at = (v->opposite != v->rtl) ? span + inset - lay.row_width[ti] : 0;
                    int tbaseline = pad + pixels(a, v->trans_top + r * line * 58 / 100 + size * 55 / 100);
                    ink_text(a, &k, pad + at, tbaseline, lay.row[ti], lay.row_end[ti], trans_px, &tp);
                }
            }

            if (halo.px && halo_max > 0) {
                ink_glow_blur(&halo, halo_max / 2);
                ink_under(&k, &halo, compact_view);
            }
            if (lhalo.px && letter_max > 0) {
                ink_glow_blur(&lhalo, letter_max / 2);
                ink_under(&k, &lhalo, compact_view);
            }
            ink_blur(&k, blur * dpr / 2);
            bool cache_ok = still && !words_moving && k.px;
            ready = cache_ok ? kept_put(key, &k) : NULL;
            if (!ready) {
                struct ink *copy = (struct ink *)(void *)ink_bytes(sizeof k);
                if (copy) *copy = k, ready = copy;
            }
        }
        if (timed && !still && a->playing) moving = true;
        if (timed && state != NOT_SUNG && proc_ms < last + 700 && a->playing) moving = true;
        if (compact_view && timed && j == now && !v->is_bg && !v->after)
            box(a, x - 12, (int)lround(vtop) + 4, 2, v->height - 6, 1, LIME);
        if (ready) ink_lay(a, ready, left - pad, device_top - pad, fg_ink, (int)lroundf(255 * opacity), fade);
        if (hot && timed && !p->no_times) {
            char when[16];
            stamp(when, lyrics_time(a, v->lyric));
            int cw = 14 + 8 * (int)strlen(when), cy = (int)vtop + line / 2;
            box(a, x + w - cw, cy - 13, cw, 26, 13, chip_bg);
            text(a, x + w - cw + 8, cy + 5, cw - 10, 13, chip_fg, when, true);
        }
        if (v->lyric >= 0 && timed && !v->is_bg) {
            int row_gap = (j + 1 < lay.verses && lay.verse[j + 1].is_bg) ? small_gap : gap;
            reg(a, x - 8, (int)vtop - row_gap / 2, w + 8, v->height + row_gap, LYRICS_LINE, v->lyric);
        }
    }

    // Floating "Scroll to Active" pill when user manually scrolled away from active line.
    if (timed && sl_scroll.user_scrolling && sl_scroll.scroll_to_active_dir != 0) {
        const char *label = sl_scroll.scroll_to_active_dir < 0 ? "↑  Scroll to Active" : "↓  Scroll to Active";
        int pw = 166, ph = 34;
        int px = x + (w - pw) / 2, py = y + h - ph - 18;
        box(a, px, py, pw, ph, ph / 2, chip_bg);
        box(a, px + 1, py + 1, pw - 2, ph - 2, ph / 2 - 1, hover_bg);
        text(a, px + 18, py + 22, pw - 36, 13, chip_fg, label, true);
        reg(a, px, py, pw, ph, LYRICS_LINE, -1);
    }

    // Keep animating when a cue is active, settling, soon to start (within the
    // 1-second progress tick), or while manual scroll cooldown is active.
    if (a->playing && timed && !deterministic && !moving) {
        if (sl_scroll.user_scrolling &&
            now_wall - sl_scroll.last_user_scroll_ms <= SL_USER_SCROLL_COOLDOWN_MS + 100.0) {
            moving = true;
        } else {
            for (int j = 0; j < lay.verses; j++) {
                const struct verse *v = &lay.verse[j];
                if (v->credit) continue;
                double vs = v->lyric < 0 && !v->after ? 0.0 : (double)v->start;
                if ((vs > proc_ms && vs - proc_ms <= 1300.0 + scroll_lead_ms) ||
                    (vs <= proc_ms && proc_ms < (double)v->end + SL_SPRING_SETTLE_MS)) {
                    moving = true;
                    break;
                }
            }
        }
    }
    g->clip_top = saved_top;
    g->clip_bottom = saved_bottom;
    return moving;
}
struct queue_drawer *queue_drawer_at(const struct app *a, int x, int y) {
    return a->ui && queue_drawer_contains(&a->ui->drawer, a, x, y) ? &a->ui->drawer : NULL;
}

// Right-hand Playing Next drawer, independent of the selected player.
static void queue_caption(const struct app *a, const struct queue_drawer *d, char eta[80]) {
    int remaining = d->count - d->start;
    double seconds = a->have_song ? fmax(0, a->duration - a->position) : 0;
    bool known = (!a->have_song || a->duration > 0) && d->seconds >= 0;
    seconds += d->seconds;
    int used = snprintf(eta, 80, "%d track%s", remaining, remaining == 1 ? "" : "s");
    if (known && seconds > 0 && a->speed > 0) {
        double minutes = ceil(seconds / (60 * a->speed));
        if (minutes >= 60)
            snprintf(eta + used, 80 - used, "  ·  %.0fh %02.0fm left", floor(minutes / 60), fmod(minutes, 60));
        else
            snprintf(eta + used, 80 - used, "  ·  %.0f min left", minutes);
    }
}

static void queue_panel(struct app *a, int w, int h) {
    const struct preferences *p = &a->controls->view;
    struct graphics *g = a->ui;
    struct queue_drawer *d = &g->drawer;
    const struct list *q = &a->tabs[QUEUE];
    bool active = queue_active(a);
    int pw = queue_drawer_width(w);
    int px = w - 12 - pw;
    int py = editorial_page(a) ? BAR + 8 : (!a->decorated && !controls_left(a)) ? 62 : 12;
    int ph = h - side_foot_reserve(a) - py;
    d->bounds = (struct hit){px, py, pw, ph, PANEL_BLOCK, 0};
    reg(a, px, py, pw, ph, PANEL_BLOCK, 0);
    int r = cider_glass_only(a) ? matte_panel(a, px, py, pw, ph, 10, SIDE_FILL)
                                : glass(a, px, py, pw, ph, 16, SIDE_FILL);
    if (!a->glass) ring(a, px, py, pw, ph, r, 1, RULE_SOFT);
    if (!cider_glass_only(a) && a->controls->sheet == HIDDEN) reading_light(a, px, py, pw, r);
    int lx = px + 14, lw = pw - 28, y = py + 12;
    text(a, lx + 2, y + 28, lw - 44, 25, WHITE, "Up next", true);
    tool(a, lx + lw - 16, y + 20, ICON_CLOSE, WHITE, PREF_ACTION, PR_CO_QUEUE_DRAWER);
    y += 42;
    // The close button only hides the drawer. Clearing the queue has a
    // named action alongside Undo, including at the narrowest width.
    rule_h(a, lx, y, lw, RULE_SOFT);
    rule_h(a, lx, y + 34, lw, RULE_SOFT);
    tool(a, lx + 17, y + 17, ICON_QUEUE, LIME, TAB, QUEUE);
    tool(a, lx + 49, y + 17, ICON_SHUFFLE, a->shuffle ? LIME : GRAY, SHUFFLE, 0);
    repeat_button(a, lx + 81, y + 17);
    tool(a, lx + 113, y + 17, ICON_PLAY, p->autoplay ? LIME : GRAY, PREF_ACTION, PR_AUTOPLAY);
    bool clear = q->n > (active ? 1 : 0);
    if (queue_can_undo(a)) {
        // The narrowest strip is 220 px. Leave the play and clear hits intact.
        int ux = lx + lw - (clear ? 84 : 38);
        feedback(a, UNDO_QUEUE, 0, ux, y + 1, 36, 32, 6);
        text(a, ux + 3, y + 21, 32, 11, LIME, "Undo", true);
        reg(a, ux, y + 1, 36, 32, UNDO_QUEUE, 0);
    }
    if (clear) {
        int cx = lx + lw - 46;
        feedback(a, CLEAR_QUEUE, 0, cx, y + 1, 44, 32, 6);
        text(a, cx + 6, y + 21, 37, 12, WHITE, "Clear", true);
        reg(a, cx, y + 1, 44, 32, CLEAR_QUEUE, 0);
    }
    y += 44;
    int start = active ? a->queue_index + 1 : 0;
    int remaining = q->n - start;
    if (a->have_song) {
        feedback(a, COMMAND, CMD_DETAILS, lx, y, lw, 54, 7);
        box(a, lx, y + 3, 2, 50, 0, LIME);
        art(a, &a->current, lx + 10, y + 3, 50, 0);
        home_label(a, lx + 71, y + 13, lw - 72, a->playing ? "NOW PLAYING" : "PAUSED", 10);
        text(a, lx + 71, y + 33, lw - 72, 15, WHITE, a->current.name, true);
        text(a, lx + 71, y + 50, lw - 72, 12, GRAY, a->current.artist, false);
        reg(a, lx, y, lw, 54, COMMAND, CMD_DETAILS);
        y += 66;
    }
    int foot_y = py + ph - 42, top = y, bottom = foot_y - 8;
    queue_drawer_index(d, a, start);
    int offset = queue_drawer_offset(d, a, top, bottom);
    int first = queue_drawer_first(d, q, offset, &y);
    // The gap can change underneath a stationary pointer during a glide.
    bool dropping = a->drop.dragging && a->controls->sheet == HIDDEN &&
                    a->drop.x >= lx && a->drop.x < lx + lw && a->drop.y >= top && a->drop.y < foot_y;
    int end = top + d->height - offset;
    if (dropping) a->drop.before = a->drop.y >= end ? q->n : -1;
    g->clip_top = top;
    g->clip_bottom = bottom;
    for (int i = first; i < q->n && y < bottom; ++i) {
        if (queue_drawer_heading(a, start, i)) {
            int kind = a->queued[i];
            const char *section = kind == Q_REQUEST ? "Playing next" : kind == Q_AFTER ? "After this list" :
                                  kind == Q_AUTO ? "Autoplay" : "From this list";
            rule_h(a, lx, y, lw, RULE_SOFT);
            accent_bar(a, lx, y, 20);
            text(a, lx + 2, y + 20, lw - 4, 12, kind == Q_REQUEST ? LIME : GRAY, section, true);
            y += DRAWER_HEADING;
            if (y >= bottom) break;
        }
        const struct song *s = &q->songs[i];
        feedback(a, QUEUE_ROW, i, lx, y, lw, DRAWER_ROW, 7);
        int gutter = remaining > 9999 ? 50 : remaining > 999 ? 39 : 31;
        char no[16], time[16];
        snprintf(no, sizeof no, "%02d", i - start + 1);
        text_tab(a, lx + 2, y + 21, gutter - 3, remaining > 999 ? 11 : 13, GRAY, no, false);
        text(a, lx + gutter, y + 20, lw - gutter - 22, 14, WHITE, s->name, true);
        text(a, lx + gutter, y + 37, lw - gutter - (s->duration > 0 ? 69 : 22), 12, GRAY, s->artist, false);
        if (s->duration > 0) {
            stamp(time, s->duration);
            text_tab(a, lx + lw - 64, y + 37, 45, 11, GRAY, time, false);
        }
        for (int k = -1; k <= 1; k++)
            rule_h(a, lx + lw - 14, y + 23 + k * 4, 11, RULE_STRONG);
        reg(a, lx, y, lw, DRAWER_ROW, QUEUE_ROW, i);
        if (dropping && a->drop.y >= y && a->drop.y < y + DRAWER_ROW && a->drop.y < bottom)
            a->drop.before = i + (a->drop.y >= y + DRAWER_ROW / 2);
        y += DRAWER_ROW;
    }
    if (!remaining) {
        text(a, lx + 2, y + 32, lw - 4, 15, WHITE, "Your queue is empty", true);
        text(a, lx + 2, y + 54, lw - 4, 12, GRAY, "Drag a song here to play it next.", false);
    }
    g->clip_top = g->clip_bottom = 0;
    if (d->scroll.limit) {
        int height = bottom - top;
        int thumb = clamp((int64_t)height * height / d->height, 24, height);
        thumb_bar(a, lx + lw + 2, top, height, thumb, offset, d->scroll.limit, 2, EDGE);
    }
    if (end < foot_y) reg(a, lx, end, lw, foot_y - end, QUEUE_END, q->n);
    rule_h(a, lx, foot_y - 6, lw, RULE_SOFT);
    char eta[80];
    queue_caption(a, d, eta);
    feedback(a, TAB, QUEUE, lx, foot_y, lw - 40, 34, 6);
    text_tab(a, lx + 4, foot_y + 21, lw - 46, 12, GRAY, eta, false);
    reg(a, lx, foot_y, lw - 40, 34, TAB, QUEUE);
    tool(a, lx + lw - 18, foot_y + 17, ICON_TIMER, a->controls->sleep ? LIME : GRAY, OPEN_PANEL, TIMER);
}
static void words_panel(struct app *a, int w, int h, bool docked) {
    int width = words_width(w), x = w - 12 - width, y = BAR + 16;
    int height = h - side_foot_reserve(a) - y;
    int wr = a->glass ? clamp(12 * a->roundness / 50, 0, 24) : 2;
    if (!docked) {
        box(a, x, y, width, height, wr, PAINT(WINDOW_FILL, 242));
        reg(a, x, y, width, height, PANEL_BLOCK, 0);
        glass_float(a, x, y, width, height, wr, SIDE_FILL);
    } else if (cider_glass_only(a)) {
        matte_panel(a, x, y, width, height, 10, SIDE_FILL);
    } else {
        // Lower the specular rim on this tall reading surface without
        // changing the user's glass material or background tint.
        lens(a, x, y, width, height, wr, .42f * a->controls->view.sidebar / 100.f, false);
        box(a, x, y, width, height, wr, panel_fill(a, SIDE_FILL));
        ring(a, x, y, width, height, wr, 1, RULE_SOFT);
    }
    if ((!docked || !cider_glass_only(a)) && a->controls->sheet == HIDDEN) reading_light(a, x, y, width, wr);
    int pad = clamp(width / 15, 20, 28), span = width - 2 * pad;
    int size = lyric_scale(a, clamp(span * 76 / 1000, 20, 28));
    int title = text(a, x + pad, y + 34, span - 110, 20, WHITE, "Lyrics", true);
    rule_h(a, x + pad, y + 55, span, RULE_SOFT);
    if (!a->have_song) {
        text(a, x + pad, y + 90, span, 15, GRAY, "Play a song to see its lyrics.", false);
        return;
    }
    if (!lyrics_count(a)) {
        text(a, x + pad, y + 94, span, 18, WHITE, "No lyrics for this song", true);
        text(a, x + pad, y + 120, span, 14, GRAY, "Add a synced .lrc file or look one up.", false);
        pill(a, x + pad, y + 144, 126, "Find lyrics", OPEN_PANEL, LYRIC_MENU);
        return;
    }
    bool language = a->translating || translated_current(a);
    int start = language && width < 370 ? 80 : 58;
    if (lyric_column(a, x + pad, y + start, span, height - start - 8, size, false, true) && a->motion)
        a->motion->next = true;
    if (language) {
        int indent = start == 80 ? 0 : title + 12;
        text(a, x + pad + indent, y + (indent ? 33 : 74), width - pad - indent - 138, 13, GRAY,
             a->translating ? "Translating…" : a->translated.language, false);
    }
    tool(a, x + width - 118, y + 27, ICON_GLOBE, a->translating || translated_current(a) ? LIME : GRAY,
         OPEN_PANEL, LYRIC_TRANSLATE);
    tool(a, x + width - 76, y + 27, ICON_MIC, a->controls->view.cider_vocal_cancel ? LIME : GRAY,
         PREF_ACTION, PR_CO_VOCAL_CANCEL);
    tool(a, x + width - 34, y + 27, ICON_MORE, GRAY, OPEN_PANEL, LYRIC_MENU);
}
// Full-window lyrics with Cider v4.1.0 Immersive modes (Mesh / Artwork / Minimal / Spectrum Deck)
// styled in Japanese Editorial + Liquid Glass.
static void immersive_spectrum_deck(struct app *a, int w, int h) {
    int bands = 24;
    int deck_w = clamp(w - 128, 320, 1080), dx = (w - deck_w) / 2;
    int horizon = h - 76;
    int max_h = clamp(h / 8, 52, 104);
    // Editorial perspective horizon grid
    for (int r = 0; r < 3; r++) {
        int gy = horizon + 12 + r * 20;
        if (gy < h - 6) rule_h(a, dx - r * 14, gy, deck_w + r * 28, PAINT(TEXT_INK, 26 - r * 6));
    }
    rule_h(a, dx, horizon, deck_w, PAINT(ACCENT_INK, 120));
    int gap = 6, bw = clamp((deck_w - (bands - 1) * gap) / bands, 6, 36);
    int total = bands * bw + (bands - 1) * gap, sx = (w - total) / 2;
    for (int i = 0; i < bands; i++) {
        float v = vis_band(a, i, bands);
        int bh = clamp((int)lroundf(v * max_h), 4, max_h);
        int bx = sx + i * (bw + gap);
        // Main spectrum column + bright editorial peak-hold cap
        box(a, bx, horizon - bh, bw, bh, 1, PAINT(ACCENT_INK, 130));
        box(a, bx, horizon - bh - 5, bw, 3, 0, LIME);
        // Mirrored translucent reflection below horizon
        int rh = clamp(bh * 45 / 100, 3, 52);
        box(a, bx, horizon + 3, bw, rh, 1, PAINT(ACCENT_INK, 44));
    }
}
static void immersive(struct app *a, int w, int h, float shade, float reveal) {
    const uint32_t imm_white = RGBA(255, 255, 255, 255);
    const uint32_t imm_muted = RGBA(255, 255, 255, 175);
    const uint32_t imm_track = RGBA(255, 255, 255, 56);
    int bg_mode = a->controls ? clamp(a->controls->view.cider_imm_bg, 0, 3) : 0;
    int base_veil = bg_mode == 2 ? 236 : bg_mode == 3 ? 210 : 64;
    int veil = (int)lroundf(255 * shade * (1 - reveal) + base_veil * reveal);
    box(a, 0, 0, w, h, 0, RGBA(6, 6, 8, veil));
    reg(a, 0, 0, w, h, PANEL_BLOCK, 0);
    reg(a, 0, 0, w, 64, TITLEBAR, 0);
    // Editorial mode index stamp at top-left
    static const char *const imm_tags[4] = {"IMMERSIVE · MESH", "IMMERSIVE · ARTWORK",
                                            "IMMERSIVE · MINIMAL", "IMMERSIVE · SPECTRUM DECK"};
    accent_bar(a, 44, 24, 48);
    text_tab(a, 44, 42, 240, 10, LIME, imm_tags[bg_mode], true);
    tool(a, w - 45, 43, ICON_CLOSE, imm_white, DISMISS, 0);
    if (!a->have_song) return;
    tool(a, w - 91, 43, ICON_MIC, a->controls->view.cider_vocal_cancel ? LIME : imm_white,
         PREF_ACTION, PR_CO_VOCAL_CANCEL);
    if (bg_mode == 3) immersive_spectrum_deck(a, w, h);
    // With no lyrics to show, and Preferences saying to hide them, the
    // song takes the middle of the window.
    bool alone = a->controls->view.hide_empty && !lyrics_count(a);
    bool beside = w >= 900 || alone;
    int lx = 64, lw = w - 128, ly = 84, lh = h - (bg_mode == 3 ? 240 : 124);
    if (beside) {
        int column = alone ? w - 48 : w * 42 / 100;
        int max_s = bg_mode == 1 ? 540 : bg_mode == 2 ? 420 : 520;
        int s = clamp(h * 44 / 100 < column - 96 ? h * 44 / 100 : column - 96, 180, max_s);
        int left = column / 2 + 24 - s / 2, top = (h - s) / 2 - (bg_mode == 3 ? 110 : 70);
        if (bg_mode == 1) {
            // Solarium editorial matte plate framing the cover
            box(a, left - 14, top - 14, s + 28, s + 28, 4, RGBA(255, 255, 255, 18));
            ring(a, left - 14, top - 14, s + 28, s + 28, 4, 1, RGBA(255, 255, 255, 72));
            accent_bar(a, left - 14, top - 14, 68);
        }
        art(a, &a->current, left, top, s, -1);
        int ty = top + s + 40;
        text(a, left, ty, s, 24, imm_white, a->current.name, true);
        text(a, left, ty + 28, s, 17, imm_muted, a->current.artist, false);
        if (song_id(a->current.id)) reg(a, left, ty + 8, s, 26, SONG_ARTIST, -1);
        int by = ty + 52;
        double shown = lyric_clock(a);
        uint32_t bar_col = a->controls && a->controls->view.cider_progress_accent ? LIME : imm_white;
        box(a, left, by, s, 4, 2, imm_track);
        if (a->duration > 0) {
            box(a, left, by, (int)lround(fmin(1, fmax(0, shown / a->duration)) * s), 4, 2, bar_col);
            reg(a, left, by - 8, s, 20, SEEK, 0);
        }
        char l[16], r[16];
        stamp(l, shown);
        stamp(r, a->duration);
        text(a, left, by + 22, 60, 12, imm_muted, l, false);
        text(a, left + s - 7 * (int)strlen(r), by + 22, 60, 12, imm_muted, r, false);
        int cx = left + s / 2, cy = by + 60;
        tool(a, cx - 66, cy, ICON_PREVIOUS, imm_white, PREV, 0);
        knob(a, cx, cy, 52, imm_white);
        icon(a, cx, cy, 24, a->playing ? ICON_PAUSE : ICON_PLAY, RGBA(10, 10, 12, 255));
        reg(a, cx - 26, cy - 26, 52, 52, PLAY, 0);
        tool(a, cx + 66, cy, ICON_NEXT, imm_white, NEXT, 0);
        if (bg_mode == 1) box(a, column + 14, 72, 1, h - 144, 0, RGBA(255, 255, 255, 36));
        lx = column + 40;
        lw = w - lx - 72;
        ly = 56;
        lh = h - (bg_mode == 3 ? 220 : 96);
        if (alone) return;
    } else {
        text(a, 64, 52, w - 160, 20, imm_white, a->current.name, true);
        text(a, 64, 74, w - 160, 15, imm_muted, a->current.artist, false);
        if (song_id(a->current.id)) reg(a, 64, 55, w - 160, 24, SONG_ARTIST, -1);
        ly = 100;
        lh = h - (bg_mode == 3 ? 240 : 140);
    }
    if (!lyrics_count(a)) {
        text(a, lx, ly + lh / 3, lw, 26, imm_white, "No lyrics for this song", true);
        return;
    }
    int size = lyric_scale(a, clamp(lw * 7 / 100, 30, 52));
    if (lyric_column(a, lx, ly, lw, lh, size, true, false) && a->motion) a->motion->next = true;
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
    case UNDO_QUEUE: name = "Undo queue edit", *keys = "Ctrl+Z"; break;
    case CLEAR_QUEUE: name = "Clear queue"; break;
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
        name = a->repeat == REPEAT_OFF ? "Repeat off · Click to repeat all" :
               a->repeat == REPEAT_ALL ? "Repeating all · Click to repeat this song" :
                                        "Repeating this song · Click to turn off";
        cmd = CMD_REPEAT;
        break;
    case PREF_ACTION:
        if (h.data == PR_AUTOPLAY && h.w == 32)
            name = a->controls->view.autoplay ? "Turn off autoplay" : "Turn on autoplay";
        else if (h.data == PR_CO_QUEUE_DRAWER)
            name = a->controls->view.cider_queue_drawer ? "Hide Playing Next" : "Show Playing Next";
        else if (h.data == PR_CO_VOCAL_CANCEL)
            name = a->controls->view.cider_vocal_cancel ? "Restore vocals" : "Reduce vocals";
        else if (h.data == PR_COMPACT && h.w == 32)
            name = a->controls->view.compact ? "Use taller rows" : "Use compact rows";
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
    case FOCUS:
        if (h.data == 1 && (h.w == 32 || a->controls->view.compact_side)) name = "Search", cmd = CMD_FIND;
        break;
    case REFRESH:
        if (h.w <= 36) name = a->page == LIBRARY && a->next_offset ? "Load more" : "Refresh";
        break;
    case SHUFFLE_PLAY: name = "Shuffle and play"; break;
    case TRACK_MENU: name = "More options"; break;
    case OPEN_PANEL:
        name = h.data == MUSIC_INDEX ? "Index" : h.data == TIMER ? "Sleep timer" : h.data == BROWSER_OPTIONS ? "More options" :
               h.data == LYRIC_TRANSLATE ? "Translate lyrics with local Ollama" :
               h.data == LYRIC_MENU ? "Lyrics options" : NULL;
        break;
    case SONG_ARTIST: name = "Go to artist"; break;
    case SONG_ALBUM: name = "Go to album"; break;
    case BROWSE_SEARCH: name = h.data ? "Clear filter" : NULL; break;
    case BROWSE_LIST:
        name = a->browser.narrow || h.data ? "Back to gallery" : a->browser.collapsed ? "Show list" : "Hide list";
        break;
    case BROWSE_PLAY: name = h.data ? "Shuffle" : "Play"; break;
    case ARTIST_STAR: {
        bool on = a->page == CATALOG && a->pages ? a->pages->favorite : a->browser.favorite;
        name = on ? "Remove artist from favorites" : "Favorite artist";
        break;
    }
    case SIDE_SECTION:
        if (h.data >= 0 && h.data < CIDER_NAV_SECTION_COUNT) name = "Collapse / expand section";
        break;
    case SIDE_NAV:
        if (h.w < 80 && h.data >= 0 && h.data < CIDER_NAV_ITEM_COUNT) {
            name = cider_nav_items[h.data].label;
            cmd = cider_nav_items[h.data].command;
        }
        break;
    case CIDER_VIEW_OP:
        switch (h.data) {
        case 0: name = a->cider_view.lib_favs_only ? "Show all items" : "Favorites only"; break;
        case 1: name = a->cider_view.lib_list_mode ? "Switch to grid view" : "Switch to list view"; break;
        case 2: name = "Cycle sort field"; break;
        case 3: name = a->cider_view.lib_desc ? "Sort ascending" : "Sort descending"; break;
        case 20: case 22: name = "Previous"; break;
        case 21: case 23: name = "Next"; break;
        default: break;
        }
        break;
    case HOME_QUEUE: name = "Add album to Playing Next"; break;
    case HOME_TRACK:
    case HOME_UP_NEXT:
    case HOME_HISTORY: {
        const struct list *list = h.action == HOME_TRACK ? editorial_record(a->editorial) :
                                  &a->tabs[h.action == HOME_HISTORY ? HISTORY : QUEUE];
        if (list && (unsigned)h.data < (unsigned)list->n) name = list->songs[h.data].name;
        break;
    }
    case EDITORIAL_ITEM:
        if (a->editorial) {
            int hub = (h.data >> 12) & 0xF, sh = (h.data >> 6) & 0x3F, idx = h.data & 0x3F;
            if (hub < HUB_COUNT && sh < a->editorial->hubs[hub].n_shelves &&
                idx < a->editorial->hubs[hub].shelves[sh].n) {
                const struct editorial_item *it = &a->editorial->hubs[hub].shelves[sh].items[idx];
                name = it->name;
            }
        }
        break;
    case PAGE_DRAG: name = "Drag to reorder"; break;
    case PAGE_ACTION:
        switch (h.data >> 8) {
        case PA_PREV: name = "Previous"; break;
        case PA_NEXT: name = "Next"; break;
        case PA_UP: name = "Move up"; break;
        case PA_DOWN: name = "Move down"; break;
        case PA_STYLE: name = "Switch between row and grid"; break;
        case PA_COUNT: name = "Change the number of top songs"; break;
        case PA_SHOW: name = "Show or hide this section"; break;
        case PA_RESET: name = "Restore default layout"; break;
        default: break;
        }
        break;
    case EDITORIAL_PREV: name = "Previous"; break;
    case EDITORIAL_NEXT: name = "Next"; break;
    case EDITORIAL_TOGGLE_CHART:
        name = a->editorial && a->editorial->new_show_chart ? "Switch to New editorial" : "View Top 50 chart";
        break;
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
    int lw = label_width(a, line, 12, false) + 1;
    int kw = *keys ? label_width(a, keys, 11, false) + 13 : 0;
    lw = clamp(lw, 0, w - kw - 36);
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
    box(a, bx, by, bw, bh, 3, PAINT(PANEL_FILL, alpha));
    ring(a, bx, by, bw, bh, 3, 1, PAINT(TEXT_INK, (int)lroundf(36 * fade)));
    uint32_t ink = (WHITE & 0xffffffu) | (unsigned)lroundf(255 * fade) << 24;
    uint32_t dim = (GRAY & 0xffffffu) | (unsigned)lroundf(255 * fade) << 24;
    text(a, bx + 10, by + 17, lw + 4, 12, ink, line, false);
    if (kw) text(a, bx + 10 + lw + 12, by + 17, kw, 11, dim, keys, false);
    return true;
}
#include "lyric_timeline_view.h"
static uint32_t cover_accent(const struct art *, bool);
#include "player_screen_draw.h"
struct restore_job {
    const struct menu_plate *plate;
    const struct draw_ink *old;
};
static void restore_plate(void *ctx, int from, int to) {
    const struct restore_job *job = ctx;
    const struct menu_plate *m = job->plate;
    for (int i = from; i < to; ++i) {
        uint64_t bits = job->old->row[i / INK_HEIGHT];
        int x, end;
        while (ink_span(&bits, m->w, &x, &end))
            memcpy(m->overlay + (size_t)(i + m->y) * m->stride + m->x + x,
                   m->plate + (size_t)i * m->w + x, (size_t)(end - x) * sizeof *m->plate);
    }
}
// The stored glass plate and the hit targets have to agree on where
// scrolling starts, including when switching from a list to an editor.
static int menu_head(const struct controls *c) {
    return c->editing ? 145 : *c->hint ? 120 : 92;
}
static bool moving_menu(struct app *a) {
    const struct menu_plate *m = &a->ui->menu;
    const struct scroll_motion *s = a->sheet_scroller;
    const struct controls *c = a->controls;
    if (!m->plate || m->overlay != a->overlay || m->sheet != c->sheet || m->page != a->page ||
        m->count != c->count || m->head != menu_head(c) ||
        m->zoom != zoom(a) || a->tip_drawn || !a->motion || a->motion->lift || a->motion->shade != 1 ||
        !s || s->sheet != (int)c->sheet) return false;
    return scroll_moving(s) || (s->phase == SCROLL_TRACK && a->motion->now - s->at < 100);
}
static void save_plate(struct app *a, int x, int y, int w, int h, int head) {
    struct controls *c = a->controls;
    int x0 = pixels(a, x), y0 = pixels(a, y);
    int cols = pixels(a, x + w) - x0, rows = pixels(a, y + h) - y0;
    size_t n = (size_t)cols * rows;
    if (!a->motion || a->motion->lift || a->motion->shade != 1 || !a->sheet_scroller ||
        c->count <= c->shown || c->sheet == STUDIO || c->sheet == STUDIO_SPECTRUM ||
        c->sheet == WORDS || c->sheet == LYRIC_TIMELINE || x0 < 0 || y0 < 0 ||
        x0 + cols > (int)a->width || y0 + rows > (int)a->height || n > 2400000) return;
    ops_flush(a);
    uint32_t *plate = glass_scratch_get(a->ui, n);
    if (!plate) return;
    for (int i = 0; i < rows; ++i)
        memcpy(plate + (size_t)i * cols, a->overlay + (size_t)(y0 + i) * a->width + x0,
               (size_t)cols * sizeof *plate);
    a->ui->menu = (struct menu_plate){a->overlay, plate, x0, y0, cols, rows, a->width, zoom(a),
                                      c->sheet, a->page, c->count, head, false};
}
// Use a short section label rather than a second rendering of the title.
// Only static Latin captions go through home_label's tracked lettering.
static const char *menu_section(enum sheet sheet) {
    switch (sheet) {
    case PALETTE: case KEY_PANEL: case KEY_CAPTURE: return "SHORTCUTS";
    case STUDIO: case STUDIO_BANDS: case STUDIO_BAND: case STUDIO_PRESETS:
    case STUDIO_WAVE: case STUDIO_SPECTRUM: case LOCAL_EQ: case AUDIO_OUTPUTS:
    case ATMOS_MODE: case ATMOS_PATH: return "AUDIO";
    case AUTO_MIX: case MIX_IMPORT: case MIX_DURATION_PANEL: case MIX_TEMPO:
    case MIX_LEVEL: case MIX_EXCLUSIONS: case SPEEDS: case TIMER: case REHEARSAL:
    case SCREEN_PICK: return "PLAYBACK";
    case THEME_PANEL: case THEME_INPUT: case ACCENT: case CUSTOM_COLOR:
    case GLASS_LEVEL: case GLASS_STYLES: return "APPEARANCE";
    case PREF_PROFILES: case PREF_NAME: case PREF_MANAGE: case PREF_DELETE:
    case PREF_IMPORT: case PREF_EXPORT: case PREF_RESET: case PREF_SCALE:
    case SETTINGS_EXPORT: case SETTINGS_IMPORT: case START_PICK: case SIDEBAR_ITEMS:
    case PROXY_URL_EDIT: case RPC_TOKEN_EDIT: case DIAGNOSTICS: return "PREFERENCES";
    case WORDS: case LYRIC_MENU: case LYRIC_LOAD: case LYRIC_ADD: case LYRIC_SAVE:
    case LYRIC_EDIT: case LYRIC_CONFIRM: case LYRIC_PUBLISH_CONFIRM:
    case LYRIC_TIMELINE: case LYRIC_FIND: case LYRIC_TRANSLATE: return "NOW PLAYING";
    case TRACK: case SONG_DETAILS: case SONG_CREDITS: case FAVORITE_CHECK: return "TRACK";
    case PLAYLIST_PICK: case NEW_LIST: case RENAME_LIST: case DELETE_LIST: case ADD_LIST:
    case CLOUD_LIST: case CLOUD_RENAME_LIST: case CLOUD_EDIT_CONFIRM: case CLOUD_POSITION:
    case SMART_LISTS: case RULE_PANEL: case RULE_NAME: case RULE_ARTIST: case RULE_TEXT:
    case RULE_LIMIT: case RULE_MAX: case RULE_MIN: case RULE_DELETE: return "PLAYLISTS";
    case COLLECTIONS: case ARTIST_ALBUMS: case FILE_MENU: case FILE_URL:
    case SOURCE_SETTINGS: case SOURCE_MANIFEST: case SOURCE_MUSIC: case ORIGINAL_URL:
    case BROWSER_OPTIONS: return "LIBRARY";
    case AIRPLAY2_PANEL: case AIRPLAY2_PIN: case AIRPLAY2_ADDRESS: case CAST_PANEL:
    case CAST_ADDRESS: case CAST_CONFIRM: case CAST_APP_ID: case LAN_CHOOSE:
    case LAN_CONFIRM: case REMOTE_PANEL: case REMOTE_ADDRESS: return "DEVICES";
    case REGIONS: case GECKO_PANEL: case API_PANEL: case API_SETUP: case API_DEVELOPER:
    case API_TEAM: case API_KEY: case API_USER: case API_CONFIRM: return "APPLE MUSIC";
    case REPLAY_MONTHS: case REPLAY_YEARS: case REPLAY_GOAL: case REPLAY_GOAL_MINUTES:
    case REPLAY_SHARE: case REPLAY_SAVE_PATH: return "REPLAY";
    default: return "PEAR MUSIC";
    }
}
static void menu_header(struct app *a, int x, int y, int w) {
    const struct controls *c = a->controls;
    bool timeline = c->sheet == LYRIC_TIMELINE;
    int left = x + 26, right = x + w - 26;
    accent_bar(a, left, y + 23, 25);
    home_label(a, left + 36, y + 28, w - 170, menu_section(c->sheet), 11);
    int font = w >= 472 ? 33 : 27;
    if (label_width(a, c->title, font, true) > w - 100) font -= 5;
    text(a, left, y + 64, w - 94, font, WHITE, c->title, true);
    tool(a, right - 10, y + 43, ICON_CLOSE, WHITE, DISMISS, 0);
    if (c->editing) {
        int inset = c->sheet == PALETTE || c->sheet == LYRIC_FIND ? 30 : 0;
        reg(a, left, y + 77, right - left, 52, PANEL_BLOCK, 1);
        if (inset) icon(a, left + 10, y + 104, 17, ICON_SEARCH, GRAY);
        text(a, left + inset, y + 109, right - left - inset, 16, *c->input ? WHITE : GRAY,
             *c->input ? (c->sheet == RPC_TOKEN_EDIT ? "••••••••" : c->input) : c->hint, false);
        rule_h(a, left, y + 126, right - left, LIME);
    } else {
        if (*c->hint)
            text(a, left, y + (timeline ? 85 : 91), right - left - (timeline && w > 588 ? 96 : 0),
                 14, GRAY, c->hint, false);
        if (!timeline) rule_h(a, left, y + (*c->hint ? 105 : 78), right - left, RULE_STRONG);
    }
}
// Keep the word beside the switch so its state is readable without colour.
// The whole row remains the target, including its trailing control.
static void choice_label(struct app *a, const struct choice *o, int left, int top, int right, bool focused) {
    const struct controls *c = a->controls;
    const char *title = o->title;
    bool selected = o->op == MIX_SET && *o->detail;
    if (o->op == MIX_TOGGLE && (!strcmp(o->detail, "On") || !strcmp(o->detail, "Off"))) {
        bool on = !strcmp(o->detail, "On");
        float travel = motion_switch(a->motion, 0x4d00 + o->argument, on);
        highlight(a, right - 36, top + 13, 36, 18, 9, on ? LIME : PAINT(TEXT_INK, 69));
        box(a, right - 33 + (int)lroundf(18 * travel), top + 16, 12, 12, 6, on ? on_accent(LIME) : WHITE);
        right -= 46;
    } else if (!c->view.plain_menus && (selected || o->op == OPEN)) {
        icon(a, right - 8, top + 22, 15, selected ? ICON_CHECK : ICON_RIGHT, selected ? LIME : GRAY);
        right -= 26;
    }
    int room = right - left;
    int len = *o->detail ? label_width(a, o->detail, 13, false) + 2 : 0;
    // Keep review metadata together, and give long values (including
    // non-Latin names) a full second line within the same 48 px stride.
    bool track = o->op == TEXT_ONLY && o->icon == ICON_MUSIC;
    bool heading = c->sheet == SONG_CREDITS && o->icon == ICON_LIST;
    bool strong = heading || selected || focused || o->op == MIX_SAVE;
    int font = room >= 410 ? 16 : 15;
    bool two = len && (track || label_width(a, title, font, true) + len + 18 > room);
    text(a, left, top + (two ? 18 : 27), room - (len && !two ? len + 18 : 0), font,
         heading ? LIME : WHITE, title, strong);
    if (len)
        text(a, two ? left : right - len, top + (two ? 36 : 27), two ? room : len, 13,
             selected ? LIME : GRAY, o->detail, false);
}
static void sheet(struct app *a, int w, int h, bool reuse) {
    struct controls *c = a->controls;
    float shade = a->motion ? a->motion->shade : c->sheet != HIDDEN;
    int dim = (int)lroundf(shade * (a->glass ? 153 : 172));
    if (c->sheet == HIDDEN) {
        sheet_closed(a);
        if (dim) box(a, 0, 0, w, h, 0, RGBA(3, 3, 10, dim));
        return;
    }
    if (c->sheet == MUSIC_INDEX && w >= 730 && h >= 500) {
        music_index(a, w, h, dim);
        return;
    }
    if (c->sheet == SCREEN_HERE) {
        struct player_layout layout = player_layout(w, h);
        a->nhits = a->count = 0;
        screen_draw(a, &layout, c->view.lyrics);
        for (unsigned i = 0; i < LEN(layout.buttons); i++) a->hits[a->nhits++] = layout.buttons[i];
        return;
    }
    if (c->sheet == IMMERSIVE) {
        immersive(a, w, h, shade, a->ui->reveal);
        return;
    }
    bool timeline = c->sheet == LYRIC_TIMELINE;
    int panel = clamp(w - 56, 320, timeline ? 780 : 568);
    int count = c->sheet == STUDIO_SPECTRUM ? 5 : c->sheet == WORDS ? 8 : c->count;
    int head = menu_head(c);
    bool faders = c->sheet == STUDIO && h >= 555;
    if (faders) head += 164;
    int shown = clamp((h - head - 70) / 48, 1, count > 0 ? count : 1);
    int high = timeline ? lyric_timeline_height(a, h) : head + shown * 48 + 24;
    int x = (w - panel) / 2, y = (h - high) / 2;
    if (a->motion) y += clamp(a->motion->lift, -y, y);
    // Preserve a visible keyboard cursor when resizing shortens the list.
    // Scrolling away from it intentionally must still work.
    if (shown < c->shown && c->cursor >= c->top + shown && c->cursor < c->top + c->shown)
        c->top = c->cursor - shown + 1;
    c->shown = shown;
    a->nhits = 0;
    reg(a, 0, 0, w, h, DISMISS, 0);
    int outer = a->glass ? clamp(16 * a->roundness / 50, 0, 32) : 6;
    int inner = a->glass ? clamp(outer / 4, 2, 6) : 2;
    if (reuse) {
        struct menu_plate *m = &a->ui->menu;
        // Restore each band just before drawing its text, while the pixels
        // are still hot. This also saves a round trip to the raster workers.
        struct restore_job job = {m, &a->ui->ink[a->ui->ink_index]};
        record(a, restore_plate, &job, sizeof job, m->y, m->h);
    } else {
        box(a, 0, 0, w, h, 0, RGBA(3, 3, 10, dim));
        if (a->glass) {
            int r = outer;
            glass_refract_overlay(a, x, y, panel, high, r);
            lens(a, x, y, panel, high, r, 1.f, true);
            int fill_pct = a->controls ? a->controls->view.glass_fill : 45;
            // Keep large high-contrast sleeve lettering behind the lens
            // from competing with the menu, even on dark themes.
            int alpha = 253 - a->intensity * (c->theme.light ? 52 : 84) / 100;
            alpha = CONTRAST ? 244 : clamp(alpha * (20 + fill_pct) / 65, 36, 224);
            box(a, x, y, panel, high, r, PAINT(PANEL_FILL, alpha));
            ring(a, x, y, panel, high, r, 1, RULE_SOFT);
        } else {
            box(a, x, y, panel, high, outer, RULE_STRONG);
            box(a, x + 1, y + 1, panel - 2, high - 2, outer > 0 ? outer - 1 : 0, PAINT(PANEL_FILL, 252));
        }
        save_plate(a, x, y, panel, high, head);
    }
    if (a->ui->menu.plate) {
        struct graphics *g = a->ui;
        g->ink_index ^= 1;
        memset(&g->ink[g->ink_index], 0, sizeof *g->ink);
        g->marking = true;
        if (!reuse) g->painted[0].dst = g->painted[1].dst = NULL;
    }
    reading_light(a, x, y, panel, outer);
    reg(a, x, y, panel, high, PANEL_BLOCK, 0);
    menu_header(a, x, y, panel);
    if (timeline) {
        lyric_timeline_draw(a, x, y + TIMELINE_HEAD, panel, high - TIMELINE_HEAD);
        return;
    }
    if (faders) {
        static const char *const hz[] = {"31", "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
        int span = panel - 44, top = y + head - 140;
        rule_h(a, x + 26, top + 134, panel - 52, RULE_STRONG);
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
    if (!count) text(a, x + 27, y + head + 29, panel - 60, 16, GRAY,
                     c->sheet == PALETTE ? "No matching commands" : "No items", false);
    bool words = c->sheet == WORDS;
    int cue = words ? lyrics_current(a) : -1;
    int length = words ? lyrics_count(a) : c->count;
    int limit = length > shown ? length - shown : 0;
    int offset = words ? clamp(motion_list(a->motion, clamp(cue - shown / 2, 0, limit) * 48, 48), 0,
                               limit * 48)
                       : sheet_offset(a, length, shown, 48);
    if (!words && length > shown) {
        char range[40];
        int first = clamp((offset + 24) / 48, 0, length - shown);
        snprintf(range, sizeof range, "%d–%d  /  %d", first + 1, first + shown, length);
        int len = label_width(a, range, 12, false) + 6;
        text(a, x + panel - 74 - len, y + 28, len, 12, GRAY, range, false);
    }
    a->ui->clip_top = y + head;
    a->ui->clip_bottom = y + head + shown * 48;
    for (int n = offset / 48; n < length && n * 48 < offset + shown * 48; n++) {
        int top = y + head + 48 * n - offset;
        if (words) {
            const char *tr = (translated_current(a) || c->view.cider_lyrics_translate) ? translated_line(a, n) : "";
            bool dual = *tr && c->view.cider_lyrics_dual;
            text(a, x + 30, top + (dual ? 19 : 31), panel - 60, dual ? 16 : n == cue ? 21 : 17,
                 n == cue ? WHITE : GRAY, *tr && !dual ? tr : lyrics_text(a, n), n == cue);
            if (dual) text(a, x + 30, top + 38, panel - 60, 13, GRAY, tr, false);
            reg(a, x + 24, top, panel - 48, 46, LYRICS_LINE, n);
            continue;
        }
        const struct choice *o = c->items + n;
        // A pointer hover can differ from the row activated by Enter.
        // The margin mark stays with the keyboard, including on a glass panel.
        bool focused = n == c->cursor && o->op != TEXT_ONLY;
        if (o->op != TEXT_ONLY)
            feedback(a, MENU_CHOICE, n, x + 22, top, panel - 44, 43, inner);
        if (focused) {
            highlight(a, x + 22, top, panel - 44, 43, inner, PAINT(TEXT_INK, CONTRAST ? 38 : 16));
            box(a, x + 22, top + 6, 2, 31, 0, LIME);
            if (CONTRAST) ring(a, x + 22, top, panel - 44, 43, inner, 2, LIME);
        }
        if (n && c->sheet == AUTO_MIX &&
            (c->items[n - 1].op == MIX_SAVE || (c->items[n - 1].op == MIX_TOGGLE && o->op != MIX_TOGGLE) ||
             (o->op == OPEN && o->argument == MIX_IMPORT)))
            rule_h(a, x + 26, top - 3, panel - 52, RULE_SOFT);
        // Accent choices carry their colour as the argument and no icon.
        bool accent = c->sheet == ACCENT && o->icon == ICON_COUNT;
        bool paint = c->sheet == THEME_PANEL && o->op == THEME_SELECT && o->argument >= 0;
        const uint32_t *preset = paint ? theme_preset_colors(o->argument - PAINTS) : NULL;
        if (preset) {
            // A small printed colour key for the surface, text and accent.
            box(a, x + 33, top + 13, 24, 18, 2, preset[WINDOW_FILL]);
            box(a, x + 41, top + 13, 8, 18, 0, preset[TEXT_INK]);
            box(a, x + 49, top + 13, 8, 18, 1, preset[ACCENT_INK]);
            ring(a, x + 33, top + 13, 24, 18, 2, 1, RULE_STRONG);
        } else if (accent || (paint && o->argument < PAINTS)) {
            uint32_t swatch = accent ? (uint32_t)o->argument : c->paint[o->argument];
            box(a, x + 35, top + 12, 20, 20, 2, swatch);
            ring(a, x + 35, top + 12, 20, 20, 2, 1, RULE_STRONG);
        } else if (!c->view.plain_menus) {
            if (c->sheet == PALETTE || c->sheet == KEY_PANEL) {
                char num[16];
                snprintf(num, sizeof num, "%02d", n + 1);
                text_tab(a, x + 33, top + 27, 30, 14, focused ? LIME : GRAY, num, false);
            } else {
                icon(a, x + 45, top + 22, 18, o->icon, focused || o->op == MIX_SAVE ? LIME : GRAY);
            }
        }
        if (c->sheet == STUDIO && o->op == STUDIO_SING_LEVEL) {
            int inset_sing = c->view.plain_menus ? 27 : 0;
            int level = c->view.cider_vocal_level;
            int span = clamp(panel / 3, 92, 178), left = x + panel - 96 - span;
            int filled = (span * level + 50) / 100;
            char value[12];
            snprintf(value, sizeof value, "%d%%", level);
            text(a, x + 65 - inset_sing, top + 27, left - x - 80 + inset_sing, 15, WHITE,
                 panel < 490 ? "Level" : o->title, true);
            box(a, left, top + 20, span, 4, 2, EDGE);
            if (filled) box(a, left, top + 20, filled, 4, 2, LIME);
            knob(a, left + filled, top + 22, 14, WHITE);
            text_tab(a, left + span + 16, top + 27, 50, 13, GRAY, value, false);
            reg(a, left - 8, top, span + 16, 43, PREF_SLIDER, PR_CO_VOCAL_LEVEL);
            continue;
        }
        int inset = c->view.plain_menus && !accent && !paint ? 27 : 0;
        choice_label(a, o, x + 65 - inset, top, x + panel - 38, focused);
        if (o->op != TEXT_ONLY) reg(a, x + 22, top, panel - 44, 43, MENU_CHOICE, n);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (!words && c->count > shown) {
        int bar = shown * 48;
        int thumb = clamp(bar * shown / c->count, 16, bar);
        box(a, x + panel - 13, y + head, 2, bar, 1, FAINT);
        thumb_bar(a, x + panel - 13, y + head, bar, thumb, offset, limit * 48, 2, GRAY);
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
        return l->n > 0 || (a->pages && *a->catalog_title);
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
// The playlist sleeve is made from distinct covers in listening order.
static void collection_art(struct app *a, const struct list *l, int x, int y, int s, bool album) {
    const struct song *pick[4];
    int n = 0;
    for (int i = 0; !album && i < l->n && n < 4; i++) {
        bool seen = !*l->songs[i].art;
        for (int k = 0; k < n && !seen; k++) seen = !strcmp(pick[k]->art, l->songs[i].art);
        if (!seen) pick[n++] = &l->songs[i];
    }
    if (n < 4) {
        art_rounded(a, &l->songs[0], x, y, s, 3, 0);
        ring(a, x, y, s, s, 3, 1, RULE_SOFT);
        return;
    }
    int half = (s - 4) / 2, r = 3;
    for (int k = 0; k < 4; k++) {
        struct art *im = cover(a, pick[k]);
        int tx = x + (k % 2) * (half + 4), ty = y + (k / 2) * (half + 4);
        if (im)
            tile(a, tx, ty, half, half, r, 0, im->pixels, COVER, 0);
        else
            box(a, tx, ty, half, half, r, PAINT(TEXT_INK, 20));
        ring(a, tx, ty, half, half, r, 1, RULE_SOFT);
    }
}
static void collection_button(struct app *a, int x, int y, int width, int r, enum icon_id glyph,
                              const char *label, enum action op, int arg) {
    bool primary = op == ROW;
    uint32_t ink = primary ? on_accent(LIME) : WHITE;
    box(a, x, y, width, 38, r, primary ? LIME : PAINT(TEXT_INK, a->glass ? 20 : 28));
    if (!primary) ring(a, x, y, width, 38, r, 1, RULE_STRONG);
    feedback(a, op, arg, x, y, width, 38, r);
    int inset = (width - label_width(a, label, 14, true)) / 2;
    if (glyph != ICON_COUNT) {
        icon(a, x + 28, y + 19, 16, glyph, primary ? ink : LIME);
        inset = 46;
    }
    text(a, x + inset, y + 25, width - inset - 6, 14, ink, label, true);
    reg(a, x, y, width, 38, op, arg);
}
// The jacket and type share a baseline. Reserve the controls first so a
// second title line, translations and a docked drawer cannot crowd them.
static void record_header(struct app *a, int x, int end, int y, int height) {
    const struct list *l = &a->tabs[a->page];
    bool catalog = a->page == CATALOG;
    const struct pages *p = catalog ? a->pages : NULL;
    const struct song *first = l->n ? l->songs : NULL;
    const char *name = catalog ? a->catalog_title : first && *first->album ? first->album : a->library_title;
    const char *artist = catalog && *a->catalog_artist ? a->catalog_artist : first ? first->artist : "";
    const char *year = catalog && *a->catalog_year ? a->catalog_year : first ? first->year : "";
    const char *genre = p && *p->genre ? p->genre : first ? first->genre : "";
    int w = end - x, gap = clamp(w / 26, 16, 48);
    int size = clamp(w - gap - 204, 0, height);
    if (size < 112) size = 0;
    int left = x + (size ? size + gap : 0), tw = end - left;
    if (size) {
        int cy = y + (height - size) / 2;
        if (first && *first->art) home_cover(a, x, cy, size, first);
        else if (p && *p->latest.art) home_cover(a, x, cy, size, &p->latest);
        else art_placeholder(a, x, cy, size, 2, ICON_MUSIC);
    }
    bool corner = first && a->controls->view.header_right && tw >= (catalog ? 364 : 470);
    int edge = end;
    if (corner) {
        home_button(a, end - 138, y, 92, 36, ICON_PLAY, "Play", ROW, 0);
        tool(a, end - 17, y + 18, ICON_SHUFFLE, WHITE, SHUFFLE_PLAY, 0);
        edge -= 154;
    }
    if (p) {
        home_link(a, edge - 88, y + 16, 88, "Edit page", PAGE_ACTION, PAGE_OP(PA_EDIT, 0));
        edge -= 100;
    } else if (!catalog) {
        if (tw >= 334) {
            home_link(a, edge - 209, y + 16, 106, "Collections", LIBRARY_LIST, 0);
            home_link(a, edge - 94, y + 16, 94, a->next_offset ? "Load more" : "Refresh", REFRESH, 0);
            edge -= 222;
        } else {
            tool(a, edge - 56, y + 16, ICON_LIST, WHITE, LIBRARY_LIST, 0);
            tool(a, edge - 16, y + 16, ICON_RELOAD, WHITE, REFRESH, 0);
            edge -= 76;
        }
    }
    bool dated = strspn(year, "0123456789") >= 4;
    accent_bar(a, left, y + 15, 27);
    home_label(a, left + 38, y + 20, edge - left - 38, "ALBUM", 11);
    if (dated && edge - left > 153) {
        char date[8];
        snprintf(date, sizeof date, "%.4s", year);
        text_tab(a, left + 106, y + 20, 44, 13, GRAY, date, false);
        dated = false;
    }
    int by = y + height - (corner || !first ? 0 : 40);
    int artist_size = clamp(tw / 24, 16, 25);
    int line = by - 48, room = line - artist_size - y - 37;
    home_title(a, left, y + 35 + room / 2, tw, 68 + room * 13 / 10, name);
    bool link = catalog && *a->catalog_artist_id;
    int used = text(a, left, line, tw - (link ? 26 : 0), artist_size, WHITE, artist, false);
    if (link) {
        icon(a, left + used + 14, line - artist_size / 3, 14, ICON_RIGHT, GRAY);
        reg(a, left, line - artist_size, used + 24, artist_size + 8, CATALOG_ARTIST, 0);
    }
    long total = 0;
    bool timed = l->n > 0;
    for (int i = 0; i < l->n; i++) {
        if (l->songs[i].duration <= 0) timed = false;
        else total += l->songs[i].duration;
    }
    char length[48] = "", detail[384];
    if (timed) snprintf(length, sizeof length, "   ·   %ld:%02ld", total / 60, total % 60);
    char date[16] = "";
    if (dated) snprintf(date, sizeof date, "%.4s   ·   ", year);
    snprintf(detail, sizeof detail, "%s%d %s%s%s%s", date, l->n,
             l->n == 1 ? "track" : "tracks", length, *genre ? "   ·   " : "", genre);
    int meta = text_tab(a, left, by - 18, tw, 13, GRAY, detail, false);
    if (p && *p->label && tw - meta > 96)
        text(a, left + meta + 18, by - 18, tw - meta - 18, 13, GRAY, p->label, false);
    if (!corner && first) {
        home_button(a, left, by, 100, 40, ICON_PLAY, "Play", ROW, 0);
        tool(a, left + 130, by + 20, ICON_SHUFFLE, WHITE, SHUFFLE_PLAY, 0);
    }
}

static void collection_header(struct app *a, int x, int end, int y, int s) {
    if (record_page(a)) {
        record_header(a, x, end, y, s);
        return;
    }
    const struct list *l = &a->tabs[a->page];
    bool artist = a->page == CATALOG && a->catalog_mode;
    bool album = (a->page == LIBRARY && one_album(l)) || (a->page == CATALOG && !artist);
    bool empty = a->page == CATALOG && !l->n;
    if (empty)
        art_rounded(a, &a->pages->latest, x, y, s, 3, 0);
    else
        collection_art(a, l, x, y, s, album);
    int tx = x + s + (end - x < 580 ? 16 : 28), tw = end - tx;
    const char *title = names[a->page], *kind = "PLAYLIST";
    if (a->page == LIBRARY) title = album ? l->songs[0].album : a->library_title;
    if (a->page == PLAYLISTS && playlist_active(a) >= 0) title = playlist_name(a, playlist_active(a));
    if (a->page == LIBRARY) kind = album ? "ALBUM" : "APPLE MUSIC";
    if (a->page == SMART) kind = "SMART PLAYLIST";
    if (a->page == HISTORY) kind = "RECENTLY PLAYED";
    if (a->page == CATALOG) {
        title = a->catalog_title;
        kind = artist ? "ARTIST" : "ALBUM";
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
        snprintf(detail, sizeof detail, "%d top %s · %d %s", l->n, l->n == 1 ? "song" : "songs",
                 a->catalog_albums_n, a->catalog_albums_n == 1 ? "album" : "albums");
    if (empty) COPY(detail, artist ? "No playable songs in this region." : a->catalog_artist);
    // Play and Shuffle sit under the title, or as round buttons in the
    // top-right corner when Preferences ask and the header has room.
    int pills = a->page == LIBRARY ? 241 : a->page == PLAYLISTS ? 119 : a->page == SMART ? 131
              : a->page == CATALOG ? 202 : a->page == HISTORY ? 90 : 0;
    bool corner = !empty && a->controls->view.header_right && tw >= pills + 320;
    int by = corner || empty ? y + s : y + s - 40;
    int font = a->controls->view.small_titles ? clamp(tw / 18, 24, 30) : clamp(tw / 14, 28, 44);
    if (tw < 340 && label_width(a, title, font, true) > tw) font = 24;
    int caption = by - 66 - font;
    if (caption >= y + 42 || tw >= pills + label_width(a, kind, 11, true) + 74) {
        accent_bar(a, tx, caption, 30);
        home_label(a, tx + 42, caption + 5, tw - 42, kind, 11);
    }
    text(a, tx, by - 46, tw, font, WHITE, title, true);
    text_tab(a, tx, by - 16, tw, 13, GRAY, detail, false);
    if (a->page == CATALOG && !artist && *a->catalog_artist_id)
        reg(a, tx, by - 33, clamp(label_width(a, a->catalog_artist, 13, false) + 8, 32, tw), 22, CATALOG_ARTIST, 0);
    if (corner) {
        int px = end - 92, sx = end - 44;
        box(a, px, y - 3, 44, 44, 4, LIME);
        feedback(a, ROW, 0, px, y - 3, 44, 44, 4);
        icon(a, px + 23, y + 19, 18, ICON_PLAY, on_accent(LIME));
        reg(a, px, y - 3, 44, 44, ROW, 0);
        box(a, sx, y - 3, 44, 44, 4, PAINT(TEXT_INK, a->glass ? 20 : 28));
        ring(a, sx, y - 3, 44, 44, 4, 1, RULE_STRONG);
        feedback(a, SHUFFLE_PLAY, 0, sx, y - 3, 44, 44, 4);
        icon(a, sx + 22, y + 19, 18, ICON_SHUFFLE, LIME);
        reg(a, sx, y - 3, 44, 44, SHUFFLE_PLAY, 0);
        end -= 104;
    }
    // Keep the playlist actions together when the queue takes a column.
    if (!corner && !empty) {
        int br = 4;
        bool rename = a->page == LIBRARY && !strncmp(a->library_route, "playlists/p.", 12);
        // Drop the decorative icons before losing a playlist action.
        bool tight = rename && tw < 380;
        int play_w = tight ? 68 : 116, shuffle_w = tight ? 86 : 130;
        int sx = tx + play_w + (tight ? 8 : 12);
        collection_button(a, tx, by, play_w, br, tight ? ICON_COUNT : ICON_PLAY, "Play", ROW, 0);
        collection_button(a, sx, by, shuffle_w, br, tight ? ICON_COUNT : ICON_SHUFFLE, "Shuffle", SHUFFLE_PLAY, 0);
        if (rename) {
            int rx = sx + shuffle_w + (tight ? 8 : 10), rw = tight ? 94 : 108;
            collection_button(a, rx, by, rw, br, ICON_COUNT, "Rename", OPEN_PANEL, CLOUD_RENAME_LIST);
        }
    }
    switch (a->page) {
    case HISTORY:
        if (a->replay) pill(a, end - 82, y, 82, "Replay", TAB, REPLAY);
        break;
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
        if (a->pages) {
            pill(a, end - 94, y, 94, "Edit page", PAGE_ACTION, PAGE_OP(PA_EDIT, 0));
            end -= 104;
        }
        // An album leads to its artist; an artist to all their albums.
        if (!artist && *a->catalog_artist_id)
            pill(a, end - 86, y, 86, "Artist", CATALOG_ARTIST, 0);
        else if (artist) {
            if (a->catalog_albums_n) {
                pill(a, end - 96, y, 96, "Albums", OPEN_PANEL, ARTIST_ALBUMS);
                end -= 108;
            }
            if (*a->catalog_artist_id && end - tx >= 134)
                pill(a, end - 134, y, 134, "Start station", ARTIST_STATION, 0);
        }
        break;
    default:
        break;
    }
}
#include "pages_view.h"
// The header scrolls away under the toolbar, then the column titles stay.
static void collection(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[a->page];
    struct graphics *g = a->ui;
    bool compact = a->controls->view.compact;
    int stride = compact ? 48 : 60, pad = compact ? 1 : 6, w = end - x;
    int s = clamp(w * 24 / 100 < (h - 180) * 36 / 100 ? w * 24 / 100 : (h - 180) * 36 / 100, 160, 232);
    int bottom = content_bottom(a, h);
    if (record_page(a)) s = clamp(w * 36 / 100, 200, clamp((bottom - BAR) / 2, 200, 480));
    int tall = s + 28;
    int rows = clamp((bottom - BAR - 32) / stride, 1, 32);
    if (a->page == CATALOG && a->pages) {
        a->pages->section_view = pages_custom(a);
        if (a->pages->section_view) {
            a->visible = rows;
            page_sections(a, x, end, bottom, s);
            return;
        }
    }
    int extra = clamp(l->n - rows, 0, LIST_MAX);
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
    // Keyboard navigation compares the song index to first + visible.
    // At first == 0 the artwork takes space. After it scrolls away, model
    // position 1 still starts at song index 0, so reserve that extra step.
    a->visible = clamp(l->first ? rows - 1 : (bottom - rows_top) / stride, 1, rows);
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
// Index the model once per change, then draw only visible rows on scroll.
enum { INDEX_GRID = 1, INDEX_BROWSER };
static bool reindex(struct app *a, int mode) {
    struct library_layout *cache = &a->ui->library;
    const struct list *l = a->tabs + a->page;
    int key = a->cider_view.lib_sort * 4 + a->cider_view.lib_desc * 2 + a->cider_view.lib_favs_only;
    if (cache->source == l && cache->revision == l->revision && cache->rows == l->n &&
        cache->mode == mode && cache->key == key && !strcmp(cache->route, a->library_route) &&
        !strcmp(cache->filter, a->browser.filter) && !strcmp(cache->selected, a->browser.selected))
        return false;
    a->song_table.source = NULL; // Grid and browser use the same list workspace.
    cache->source = l;
    cache->revision = l->revision;
    cache->rows = l->n;
    cache->mode = mode;
    cache->key = key;
    COPY(cache->route, a->library_route);
    COPY(cache->filter, a->browser.filter);
    COPY(cache->selected, a->browser.selected);
    return true;
}

static void library_empty(struct app *a, int x, int y, int w, bool songs) {
    bool filtered = a->cider_view.lib_favs_only;
    const char *message = filtered ? "No favorites in this view" :
                          songs ? "No songs here yet" : "No items here yet";
    text(a, x, y, w, 16, WHITE, message, true);
    pill(a, x, y + 16, 110, filtered ? "Show all" : a->next_offset ? "Load more" : "Refresh",
         filtered ? CIDER_VIEW_OP : REFRESH, 0);
}

// Covers, captions and hit regions share the same responsive grid.
static void library_grid(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[a->page];
    int w = end - x, bottom = ui_top_player(a) ? h - 12 : h - (foot_reserve(a) + 20);
    const char *title = *a->library_title ? a->library_title : names[a->page];
    bool is_recent = !strcmp(a->library_route, "recently-added");
    struct library_layout *cache = &a->ui->library;
    if (reindex(a, INDEX_GRID)) {
        if (cache->card_capacity < l->n) {
            struct cider_group_card *cards = realloc(cache->cards, l->capacity * sizeof *cards);
            if (!cards) {
                cache->mode = 0;
                text(a, x, 152, w, 15, GRAY, "Not enough memory to display albums.", false);
                return;
            }
            cache->cards = cards;
            cache->card_capacity = l->capacity;
        }
        cache->count = cider_build_grid_cards(l, a->library_route, a->cider_view.lib_favs_only,
                                               a->cider_view.lib_sort, a->cider_view.lib_desc, cache->cards, l->n);
    }
    const struct cider_group_card *cards = cache->cards;
    int n = cache->count;
    bool more = a->next_offset && !a->getting_library && w >= 620;
    char count_s[68];
    snprintf(count_s, sizeof count_s, "%d %s", n, n == 1 ? "item" : "items");
    library_heading(a, x, end, title, n ? count_s : NULL, more ? 382 : 268);
    int iy = BAR + 53;
    int rx = end - 14;
    tool(a, rx, iy, ICON_SEARCH, GRAY, FOCUS, 1);
    tool(a, rx - 34, iy, ICON_RELOAD, a->getting_library ? LIME : GRAY, REFRESH, 0);
    tool(a, rx - 68, iy, a->cider_view.lib_desc ? ICON_DOWN : ICON_UP,
         a->cider_view.lib_sort ? LIME : GRAY, CIDER_VIEW_OP, 3);
    tool(a, rx - 102, iy, ICON_LIST, LIME, CIDER_VIEW_OP, 1);
    tool(a, rx - 136, iy, ICON_STAR, a->cider_view.lib_favs_only ? LIME : GRAY, CIDER_VIEW_OP, 0);
    const char *sort = a->cider_view.lib_sort ? cider_sort_names[a->cider_view.lib_sort] : "Sort";
    text(a, rx - 233, iy + 5, 72, 13, WHITE, sort, false);
    feedback(a, CIDER_VIEW_OP, 2, rx - 238, iy - 16, 81, 32, 3);
    reg(a, rx - 238, iy - 16, 81, 32, CIDER_VIEW_OP, 2);
    if (more) home_link(a, rx - 348, iy, 102, "Load more", REFRESH, 0);
    struct tile_grid albums = is_recent ? tile_grid(w, 26, 246, 326, 0)
                                        : tile_grid(w, 22, 192, 246, 0);
    int cols = albums.columns, sz = albums.size;
    if (!n) {
        scroll_offset(a, 0, 1, 1);
        if (a->getting_library) {
            text(a, x, 197, w, 14, GRAY, "Loading your library…", false);
            for (int i = 0; i < cols; i++) {
                int cx = x + tile_left(albums, i), cy = 217;
                if (cy + sz + 38 <= bottom) {
                    box(a, cx, cy, sz, sz, 12, PAINT(TEXT_INK, 12));
                    ring(a, cx, cy, sz, sz, 12, 1, RULE_SOFT);
                    box(a, cx, cy + sz + 10, sz * 3 / 4, 12, 4, PAINT(TEXT_INK, 14));
                    box(a, cx, cy + sz + 28, sz / 2, 10, 4, PAINT(TEXT_INK, 10));
                }
            }
        } else {
            library_empty(a, x, 203, w, false);
        }
        return;
    }
    int row_h = sz + 68;
    int total_rows = (n + cols - 1) / cols;
    int top = BAR + 102;
    int view_h = bottom - top;
    int maximum = total_rows * row_h > view_h ? total_rows * row_h - view_h + 16 : 0;
    a->visible = clamp(view_h / row_h, 1, 8);
    int offset = scroll_offset(a, maximum, row_h, row_h);
    int pull = offset < 0 ? -offset : 0, shown = offset < 0 ? 0 : offset;
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;
    int i = clamp(shown / row_h - 1, 0, total_rows) * cols;
    for (; i < n; i++) {
        int r = i / cols, c = i % cols;
        int cy = top + 6 + r * row_h - shown + pull;
        if (cy > bottom) break;
        if (cy + row_h < top) continue;
        int cx = x + tile_left(albums, c);
        const struct cider_group_card *card = &cards[i];
        const struct song *s = &l->songs[card->song_idx];
        int ar = 3;
        art_rounded(a, s, cx, cy, sz, ar, card->song_idx);
        enum action open = !*s->collection && song_id(s->id) ?
                           (card->circular ? SONG_ARTIST : SONG_ALBUM) : ROW;
        feedback(a, open, card->song_idx, cx, cy, sz, sz, ar);
        reg(a, cx, cy, sz, sz + 46, open, card->song_idx);
        // Keep the sleeve unobstructed until the pointer arrives.
        if ((a->tip.action == open || a->tip.action == ROW || a->tip.action == TRACK_MENU) &&
            a->tip.data == card->song_idx) {
            int bx = cx + 10, by = cy + sz - 42;
            box(a, bx, by, 32, 32, 16, LIME);
            icon(a, bx + 17, by + 16, 14, ICON_PLAY, on_accent(LIME));
            reg(a, bx, by, 32, 32, ROW, card->song_idx);
            int mx = cx + sz - 42;
            box(a, mx, by, 32, 32, 16, RGBA(10, 10, 14, 215));
            ring(a, mx, by, 32, 32, 16, 1, RULE_STRONG);
            icon(a, mx + 16, by + 16, 14, ICON_MORE, 0xffffffffu);
            reg(a, mx, by, 32, 32, TRACK_MENU, card->song_idx);
        }
        int ty = cy + sz + 23;
        const char *sub = *card->subtitle ? card->subtitle : (s->collection[0] == 'p' ? "Playlist" : "");
        int inset = s->favorite ? 21 : 0;
        text(a, cx, ty, sz - inset, 15, WHITE, card->title, true);
        if (inset) icon(a, cx + sz - 9, ty - 5, 14, ICON_STAR, LIME);
        if (is_recent && s->collection[0] == 'p') {
            text(a, cx, ty + 18, sz, 12, GRAY, "Playlist", false);
        } else if (*sub) text(a, cx, ty + 18, sz, 13, GRAY, sub, false);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    for (int j = i; j < n && j < i + cols; ++j)
        prefetch_cover(a, l->songs[cards[j].song_idx].art);
    if (maximum > 0) {
        int thumb = clamp(view_h * view_h / (view_h + maximum), 24, view_h);
        box(a, end + 14, top, 3, view_h, 1, FAINT);
        thumb_bar(a, end + 14, top, view_h, thumb, offset, maximum, 3, GRAY);
    }
}

// Sorting and playback actions stay in the heading, leaving every row accessible.
// Group only adjacent releases. A shared title alone ("Greatest Hits")
// is too ambiguous. Never remove rows from the playback or hit index.
static bool same_release(const struct song *a, const struct song *b) {
    if (!*a->album || strcmp(a->album, b->album)) return false;
    if (*a->art && *b->art) return !strcmp(a->art, b->art);
    return *a->artist && !strcmp(a->artist, b->artist) && !strcmp(a->year, b->year);
}

static void catalogue_letter(char out[20], const struct song *s, int key) {
    const char *name = key == CIDER_SORT_NAME ? s->name : key == CIDER_SORT_ARTIST ? s->artist : s->album;
    unsigned char c = (unsigned char)*name;
    if (c < 128) {
        out[0] = isalpha(c) ? (char)toupper(c) : '#';
        out[1] = 0;
    } else {
        size_t bytes = text_cluster_next(name, strlen(name), 0);
        if (bytes > 19) bytes = 0;
        memcpy(out, name, bytes);
        out[bytes] = 0;
    }
}

static void songs_table(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[a->page];
    int w = end - x, bottom = ui_top_player(a) ? h - 12 : h - (foot_reserve(a) + 20);
    int *order = l->work;
    a->ui->library.source = NULL;
    int n = song_table_rows(a);
    const char *title = a->page == FAVORITES ? "Favourite Songs" : "Songs";
    char total[36];
    snprintf(total, sizeof total, "%d %s", n, n == 1 ? "track" : "tracks");
    bool spacious = w >= 640, compact = a->controls->view.compact;
    library_heading(a, x, end, title, total, spacious ? 332 : 185);
    int cy = BAR + 53;
    if (spacious) {
        int sx = end - 318;
        feedback(a, SHUFFLE_PLAY, 0, sx, cy - 16, 92, 32, 3);
        icon(a, sx + 14, cy, 17, ICON_SHUFFLE, WHITE);
        text(a, sx + 30, cy + 5, 60, 14, WHITE, "Shuffle", true);
        reg(a, sx, cy - 16, 92, 32, SHUFFLE_PLAY, 0);
        box(a, sx + 100, cy - 9, 1, 18, 0, RULE_SOFT);
        int key = a->cider_view.lib_sort;
        feedback(a, CIDER_VIEW_OP, 2, end - 206, cy - 16, 66, 32, 3);
        text(a, end - 202, cy + 5, 62, 13, key ? LIME : GRAY, cider_sort_names[key], false);
        reg(a, end - 206, cy - 16, 66, 32, CIDER_VIEW_OP, 2);
    } else {
        tool(a, end - 156, cy, ICON_SHUFFLE, WHITE, SHUFFLE_PLAY, 0);
    }
    tool(a, end - 121, cy, a->cider_view.lib_desc ? ICON_DOWN : ICON_UP,
         a->cider_view.lib_sort ? LIME : GRAY, CIDER_VIEW_OP, spacious ? 3 : 2);
    tool(a, end - 86, cy, ICON_LIST, compact ? LIME : GRAY, PREF_ACTION, PR_COMPACT);
    tool(a, end - 51, cy, ICON_RELOAD, a->getting_library ? LIME : GRAY, REFRESH, 0);
    tool(a, end - 16, cy, ICON_SEARCH, GRAY, FOCUS, 1);
    int cover = w < 560 ? 0 : compact ? 26 : 36;
    int sleeve = cover ? cover + 10 : 0;
    bool show_rel = w >= 700, show_gen = w >= 920;
    bool year_only = show_rel && !show_gen;
    int key = a->cider_view.lib_sort;
    bool grouped = key == CIDER_SORT_ALBUM;
    int margin = w >= 620 && (grouped || key == CIDER_SORT_NAME || key == CIDER_SORT_ARTIST) ? 30 : 0;
    int col_fav = x + margin + 6;
    int col_more = end - 24;
    int col_time = col_more - 52;
    int col_gen = show_gen ? col_time - 92 : col_time;
    int col_rel = show_rel ? col_gen - (year_only ? 54 : 96) : col_gen;
    int col_name = x + margin + 34 + sleeve;
    int flex = col_rel - col_name;
    int col_artist = col_name + flex * 43 / 100;
    int col_album = col_artist + flex * 27 / 100;
    int hy = BAR + 90, hh = 34;
    rule_h(a, x, hy + hh, w, RULE_SOFT);
    tool(a, col_fav + 10, hy + 15, ICON_STAR, a->cider_view.lib_favs_only ? LIME : GRAY, CIDER_VIEW_OP, 0);
    struct { int cx, cw, key; const char *lbl; } cols[6] = {
        {col_name, col_artist - col_name - 8, CIDER_SORT_NAME, "Name"},
        {col_artist, col_album - col_artist - 8, CIDER_SORT_ARTIST, "Artist"},
        {col_album, col_rel - col_album - 8, CIDER_SORT_ALBUM, "Album"},
        {col_rel, show_rel ? col_gen - col_rel - 8 : 0, CIDER_SORT_RELEASED, year_only ? "Year" : "Released"},
        {col_gen, show_gen ? col_time - col_gen - 8 : 0, CIDER_SORT_GENRE, "Genre"},
        {col_time, 48, CIDER_SORT_TIME, "Time"},
    };
    for (int i = 0; i < 6; i++) {
        if (cols[i].cw <= 0) continue;
        if (cols[i].key == CIDER_SORT_TIME && a->page == LIBRARY && a->next_offset &&
            !a->getting_library) {
            text(a, col_time, hy + 19, 74, 11, LIME, "Load more", true);
            reg(a, col_time - 4, hy, 78, hh, REFRESH, 0);
            continue;
        }
        bool lit = a->cider_view.lib_sort == cols[i].key;
        char hdr[32];
        snprintf(hdr, sizeof hdr, "%s%s", cols[i].lbl, lit ? (a->cider_view.lib_desc ? " ↓" : " ↑") : "");
        text(a, cols[i].cx, hy + 20, cols[i].cw, 12, lit ? LIME : GRAY, hdr, true);
        reg(a, cols[i].cx - 4, hy, cols[i].cw + 4, hh, CIDER_VIEW_OP, 10 + cols[i].key);
    }
    int top = hy + hh + 2;
    int stride = compact ? 38 : 52;
    int view_h = bottom - top;
    a->visible = clamp(view_h / stride, 1, 128);
    int extra = clamp(n - a->visible, 0, LIST_MAX);
    int maximum = extra * stride;
    int offset = scroll_offset(a, maximum, stride, stride);
    if (!n) {
        if (a->getting_library)
            text(a, x + 8, top + 34, w - 16, 14, GRAY, "Loading your library…", false);
        else
            library_empty(a, x + 8, top + 34, w - 16, true);
    } else {
        int pull = offset < 0 ? -offset : 0, shown = offset < 0 ? 0 : offset;
        int first = shown / stride, count = a->visible + 3;
        a->ui->clip_top = top;
        a->ui->clip_bottom = bottom;
        for (int i = 0; i < count && first + i < n; i++) {
            int row_i = first + i;
            int idx = order[row_i];
            const struct song *s = &l->songs[idx];
            int ry = top + i * stride + pull - shown % stride;
            if (ry + stride < top || ry > bottom) continue;
            bool active = a->have_song && ((s->path && s->path == a->current.path) ||
                                           (*s->id && !strcmp(s->id, a->current.id)));
            if (active) {
                box(a, x - 6, ry, w + 12, stride - 1, 2, (LIME & 0xffffffu) | 22u << 24);
                box(a, x - 6, ry + 5, 2, stride - 11, 0, LIME);
            } else if (idx == l->selected) {
                box(a, x - 6, ry, w + 12, stride - 1, 2, PAINT(TEXT_INK, 12));
            }
            feedback(a, ROW, idx, x - 6, ry, w + 12, stride - 1, 2);
            int cy = ry + stride / 2;
            // Repeat the heading as its row crosses the top edge. A long
            // album still has an identifiable cover halfway through a scroll.
            const struct song *prev = i && ry - stride / 2 >= top ? &l->songs[order[row_i - 1]] : NULL;
            bool shared = grouped && prev && same_release(prev, s);
            bool next = grouped && row_i + 1 < n && same_release(s, &l->songs[order[row_i + 1]]);
            int rule = next ? col_name : x + margin;
            rule_h(a, rule, ry + stride - 1, end - rule, grouped && !next ? RULE_SOFT :
                   PAINT(TEXT_INK, CONTRAST ? 48 : 12));
            if (margin) {
                char ch[20], old[20] = "";
                catalogue_letter(ch, s, key);
                if (prev) catalogue_letter(old, prev, key);
                if (strcmp(ch, old)) text(a, x, cy + 6, margin - 2, 18, GRAY, ch, false);
            }
            bool fav = cider_is_fav(s);
            if (fav || ((a->tip.action == ROW || a->tip.action == FAVORITE) && a->tip.data == idx)) {
                icon(a, col_fav + 10, cy, 13, ICON_STAR, fav ? LIME : GRAY);
            }
            reg(a, col_fav - 2, ry, 26, stride, FAVORITE, idx);
            if (cover && !shared) art_rounded(a, s, col_name - sleeve, cy - cover / 2, cover, 2, idx);
            if (cover && shared)
                box(a, col_name - sleeve + cover / 2, ry, 1, next ? stride : stride / 2, 0, RULE_SOFT);
            int name_w = col_artist - col_name - (s->explicit_flag ? 28 : 10);
            text(a, col_name, cy + 5, name_w, compact ? 14 : 15, active ? LIME : WHITE, s->name, true);
            if (s->explicit_flag) {
                int ex = col_artist - 24;
                box(a, ex, cy - 7, 15, 14, 2, PAINT(TEXT_INK, 30));
                text_tab(a, ex + 4, cy + 4, 10, 9, GRAY, "E", true);
            }
            text(a, col_artist, cy + 5, col_album - col_artist - 10, 13, GRAY, s->artist, false);
            bool reveal = shared && a->tip.data == idx &&
                          (a->tip.action == ROW || a->tip.action == SONG_ALBUM || a->tip.action == SONG_ARTIST);
            if (!shared || reveal)
                text(a, col_album, cy + 5, col_rel - col_album - 10, 13, grouped ? WHITE : GRAY, s->album, grouped);
            if (show_rel && (!shared || strcmp(s->year, prev->year))) {
                char year[5];
                const char *date = *s->year ? s->year : "—";
                if (year_only && strspn(date, "0123456789") >= 4) {
                    snprintf(year, sizeof year, "%.4s", date);
                    date = year;
                }
                text_tab(a, col_rel, cy + 5, col_gen - col_rel - 8, 12, GRAY, date, false);
            }
            if (show_gen && (!shared || strcmp(s->genre, prev->genre)))
                text(a, col_gen, cy + 5, col_time - col_gen - 10, 11, GRAY, *s->genre ? s->genre : "Music", false);
            char dur[16] = "";
            if (s->duration > 0) stamp(dur, s->duration);
            text_tab(a, col_time, cy + 5, 48, 12, GRAY, dur, false);
            reg(a, col_name - sleeve - 4, ry, col_more - col_name + sleeve, stride, ROW, idx);
            if (song_id(s->id) && *s->artist && col_album > col_artist)
                reg(a, col_artist, ry, col_album - col_artist, stride, SONG_ARTIST, idx);
            if (song_id(s->id) && *s->album && col_rel > col_album && (!shared || reveal))
                reg(a, col_album, ry, col_rel - col_album, stride, SONG_ALBUM, idx);
            tool(a, col_more + 10, cy, ICON_MORE, GRAY, TRACK_MENU, idx);
        }
        a->ui->clip_top = a->ui->clip_bottom = 0;
        for (int i = first + count - 1; i < n && i < first + count + 4; ++i)
            prefetch_cover(a, l->songs[order[i]].art);
        if (maximum > 0) {
            int thumb = clamp(view_h * a->visible / n, 22, view_h);
            box(a, end + 14, top, 3, view_h, 1, FAINT);
            thumb_bar(a, end + 14, top, view_h, thumb, offset, maximum, 3, GRAY);
        }
    }
}

static void search_results(struct app *a, int x, int end, int h) {
    struct list *l = &a->tabs[SEARCH];
    int w = end - x, bottom = ui_top_player(a) ? h - 12 : h - (foot_reserve(a) + 20);
    struct cider_search_sections sec;
    cider_group_search(l, &sec);
    int top_cols = w >= 660 ? 3 : 2;
    int top_rows = (sec.n_top + top_cols - 1) / top_cols;
    int top_card_h = 80, top_gap = 12;
    int top_h = 38 + top_rows * (top_card_h + top_gap);
    struct tile_grid artists = tile_grid(w, 18, 140, 182, sec.n_artists);
    int art_sz = artists.size;
    int art_h = sec.n_artists ? (40 + art_sz + 36) : 0;
    struct tile_grid albums = tile_grid(w, 16, 162, 206, sec.n_albums);
    int alb_sz = albums.size;
    int alb_h = sec.n_albums ? (40 + alb_sz + 52) : 0;
    int song_rows = clamp(l->n, 0, 20);
    int songs_h = 38 + song_rows * 48;
    int content_h = top_h + art_h + alb_h + songs_h + 24;
    int top = BAR + 17, view_h = bottom - top;
    int maximum = content_h > view_h ? content_h - view_h : 0;
    a->visible = clamp(view_h / 56, 1, 14);
    int offset = scroll_offset(a, maximum, 56, 56);
    int pull = offset < 0 ? -offset : 0, shown = offset < 0 ? 0 : offset;
    int y = top + pull - shown;
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;

    home_index(a, x, y, 52, 1);
    text(a, x + 53, y + 23, w - 55, 22, WHITE, "Top results", true);
    y += 36;
    int cw = (w - (top_cols - 1) * top_gap) / top_cols;
    for (int i = 0; i < sec.n_top; i++) {
        int r = i / top_cols, c = i % top_cols;
        int cx = x + c * (cw + top_gap), cy = y + r * (top_card_h + top_gap);
        if (cy + top_card_h >= top && cy <= bottom) {
            const struct cider_group_card *card = &sec.top[i];
            const struct song *s = &l->songs[card->song_idx];
            rule_h(a, cx, cy + top_card_h, cw, RULE_SOFT);
            enum action open = card->circular ? SONG_ARTIST : ROW;
            feedback(a, open, card->song_idx, cx, cy, cw, top_card_h, 8);
            int asz = 56;
            art_rounded(a, s, cx + 12, cy + 12, asz, 3, card->song_idx);
            int tx = cx + 12 + asz + 12, tw = cw - (asz + 50);
            if (*card->eyebrow && !card->circular)
                text_tab(a, tx, cy + 24, tw, 10, GRAY, card->eyebrow, false);
            text(a, tx, cy + (card->circular ? 45 : 44), tw, 13, WHITE, card->title, true);
            if (*card->subtitle) text(a, tx, cy + 62, tw, 11, GRAY, card->subtitle, false);
            reg(a, cx, cy, cw, top_card_h, open, card->song_idx);
            if (!card->circular) {
                if (*card->subtitle && tw > 0) reg(a, tx, cy + 49, tw, 20, SONG_ARTIST, card->song_idx);
                tool(a, cx + cw - 16, cy + top_card_h - 18, ICON_MORE, GRAY, TRACK_MENU, card->song_idx);
            }
        }
    }
    y += top_rows * (top_card_h + top_gap) + 12;

    // Artists and albums share the same square covers as Library.
    if (sec.n_artists > 0) {
        int vis = artists.columns;
        int max_off = clamp(sec.n_artists - vis, 0, sec.n_artists);
        a->cider_view.search_artist_off = clamp(a->cider_view.search_artist_off, 0, max_off);
        if (y + 30 >= top && y <= bottom) {
            rule_h(a, x, y, w, RULE_SOFT);
            home_index(a, x, y + 6, 52, 2);
            text(a, x + 53, y + 26, w - 135, 19, WHITE, "Artists", true);
            if (max_off) {
                tool(a, end - 52, y + 18, ICON_LEFT, a->cider_view.search_artist_off > 0 ? WHITE : GRAY, CIDER_VIEW_OP, 20);
                tool(a, end - 16, y + 18, ICON_RIGHT,
                     a->cider_view.search_artist_off < max_off ? WHITE : GRAY, CIDER_VIEW_OP, 21);
            }
        }
        y += 38;
        for (int i = 0; i < vis && a->cider_view.search_artist_off + i < sec.n_artists; i++) {
            const struct cider_group_card *card = &sec.artists[a->cider_view.search_artist_off + i];
            int cx = x + tile_left(artists, i);
            if (y + art_sz + 28 >= top && y <= bottom) {
                art_rounded(a, &l->songs[card->song_idx], cx, y, art_sz, 3, card->song_idx);
                feedback(a, SONG_ARTIST, card->song_idx, cx, y, art_sz, art_sz, 3);
                int nw = clamp(measure(a, card->title, card->title + strlen(card->title), 13), 0, art_sz);
                text(a, cx + (art_sz - nw) / 2, y + art_sz + 18, art_sz, 13, WHITE, card->title, true);
                reg(a, cx, y, art_sz, art_sz + 26, SONG_ARTIST, card->song_idx);
            }
        }
        y += art_sz + 36;
    }

    // 03 · Albums (square artwork carousel with < > buttons)
    if (sec.n_albums > 0) {
        int vis = albums.columns;
        int max_off = clamp(sec.n_albums - vis, 0, sec.n_albums);
        a->cider_view.search_album_off = clamp(a->cider_view.search_album_off, 0, max_off);
        if (y + 30 >= top && y <= bottom) {
            rule_h(a, x, y, w, RULE_SOFT);
            home_index(a, x, y + 6, 52, 3);
            text(a, x + 53, y + 26, w - 135, 19, WHITE, "Albums", true);
            if (max_off) {
                tool(a, end - 52, y + 18, ICON_LEFT, a->cider_view.search_album_off > 0 ? WHITE : GRAY, CIDER_VIEW_OP, 22);
                tool(a, end - 16, y + 18, ICON_RIGHT,
                     a->cider_view.search_album_off < max_off ? WHITE : GRAY, CIDER_VIEW_OP, 23);
            }
        }
        y += 38;
        for (int i = 0; i < vis && a->cider_view.search_album_off + i < sec.n_albums; i++) {
            const struct cider_group_card *card = &sec.albums[a->cider_view.search_album_off + i];
            int cx = x + tile_left(albums, i);
            if (y + alb_sz + 44 >= top && y <= bottom) {
                art_rounded(a, &l->songs[card->song_idx], cx, y, alb_sz, 3, card->song_idx);
                feedback(a, SONG_ALBUM, card->song_idx, cx, y, alb_sz, alb_sz, 3);
                text(a, cx, y + alb_sz + 18, alb_sz, 13, WHITE, card->title, true);
                if (*card->subtitle) text(a, cx, y + alb_sz + 34, alb_sz, 11, GRAY, card->subtitle, false);
                reg(a, cx, y, alb_sz, alb_sz + 42, SONG_ALBUM, card->song_idx);
            }
        }
        y += alb_sz + 52;
    }

    // 04 · Songs
    if (y + 30 >= top && y <= bottom) {
        rule_h(a, x, y, w, RULE_SOFT);
        home_index(a, x, y + 6, 52, 4);
        text(a, x + 53, y + 26, w - 135, 19, WHITE, "Songs", true);
    }
    y += 36;
    for (int i = 0; i < song_rows; i++) {
        int ry = y + i * 48;
        if (ry + 48 < top || ry > bottom) continue;
        const struct song *s = &l->songs[i];
        feedback(a, ROW, i, x - 4, ry, w + 8, 46, 3);
        rule_h(a, x - 4, ry + 46, w + 8, PAINT(TEXT_INK, 12));
        art_rounded(a, s, x + 4, ry + 5, 36, 4, i);
        text(a, x + 50, ry + 22, w - 160, 13, WHITE, s->name, true);
        text(a, x + 50, ry + 37, w - 160, 11, GRAY, s->artist, false);
        char dur[16] = "";
        if (s->duration > 0) stamp(dur, s->duration);
        text_tab(a, end - 86, ry + 27, 46, 11, GRAY, dur, false);
        reg(a, x - 4, ry, w - 36, 46, ROW, i);
        if (*s->artist && w > 160) reg(a, x + 50, ry + 24, w - 160, 20, SONG_ARTIST, i);
        tool(a, end - 14, ry + 23, ICON_MORE, GRAY, TRACK_MENU, i);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (maximum > 0) {
        int thumb = clamp(view_h * view_h / (view_h + maximum), 24, view_h);
        box(a, end + 14, top, 3, view_h, 1, FAINT);
        thumb_bar(a, end + 14, top, view_h, thumb, offset, maximum, 3, GRAY);
    }
}

static int browser_label_text(struct app *a, int x, int baseline, int width, int px, uint32_t color,
                              struct browser_label label, bool bold) {
    if (label.title) {
        text(a, x, baseline + 8, width, 12, GRAY, label.title, false);
        baseline -= 10;
    }
    return text(a, x, baseline, width, px, color, label.name, bold);
}

// Only the index passes browser_name to text. Give that label both lines
// inside the existing hit area and leave ordinary strings on the usual path.
#define browser_name browser_filter
#define text(a, x, y, w, px, color, label, bold)                                                         \
    _Generic((label), struct browser_label: browser_label_text, default: text)(                           \
        a, x, y, w, px, color, label, bold)
#include "library_browser_view.h"
#undef text
#undef browser_name

static void tracks(struct app *a, int x, int end, int h) {
    if (browser_page(a)) {
        library_browser_view(a, x, end, h);
        return;
    }
    if (a->page == SEARCH && a->tabs[SEARCH].n > 0) {
        search_results(a, x, end, h);
        return;
    }
    bool grid_list = false;
    if (a->page == LIBRARY && !strcmp(a->library_route, "podcasts")) {
        library_heading(a, x, end, "Podcasts", NULL, 0);
        text(a, x, BAR + 124, end - x, 16, GRAY, "Browse shows and listen in your browser.", false);
        home_button(a, x, BAR + 150, 226, 42, ICON_OPEN, "Open Apple Podcasts", OPEN_PODCASTS, 0);
        if (*a->status) text(a, x, BAR + 220, end - x, 14, GRAY, a->status, false);
        scroll_offset(a, 0, 1, 1);
        return;
    }
    if (a->page == LIBRARY) {
        bool songs_route = !*a->library_route || !strcmp(a->library_route, "songs");
        bool grid_route = !strcmp(a->library_route, "albums") || !strcmp(a->library_route, "artists") ||
                          !strcmp(a->library_route, "recently-added") ||
                          !strcmp(a->library_route, "playlists");
        if (songs_route) {
            songs_table(a, x, end, h);
            return;
        }
        if (grid_route && a->cider_view.lib_list_mode) {
            grid_list = true;
            tool(a, end - 263, 119, ICON_LIST, LIME, CIDER_VIEW_OP, 1);
        } else if (grid_route) {
            library_grid(a, x, end, h);
            return;
        }
    }
    if (a->page == FAVORITES && a->tabs[FAVORITES].n > 0) {
        songs_table(a, x, end, h);
        return;
    }
    if (!grid_list && collection_page(a)) {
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
    if (a->page == LIBRARY) tw -= grid_list ? 146 : 125;
    bool undo = a->page == QUEUE && queue_can_undo(a);
    bool clear = a->page == QUEUE && l->n > (queue_active(a) ? 1 : 0);
    if (undo && clear) tw -= w < 408 ? 42 : 82;
    accent_bar(a, x, 92, 64);
    int title_width = text(a, x, 135, tw, a->controls->view.small_titles ? 28 : tw < 320 ? 31 : 43, WHITE, title, true);
    if (a->page == QUEUE && l->n && tw - title_width > 192) {
        struct queue_drawer *d = &a->ui->drawer;
        queue_drawer_index(d, a, queue_active(a) ? a->queue_index + 1 : 0);
        char eta[80];
        queue_caption(a, d, eta);
        text_tab(a, x + title_width + 18, 134, tw - title_width - 22, 13, GRAY, eta, false);
    }
    rule_h(a, x - 7, 144, w + 14, RULE_SOFT);
    switch (a->page) {
    case HISTORY:
        if (a->replay) pill(a, end - 82, 102, 82, "Replay", TAB, REPLAY);
        break;
    case LIBRARY:
        pill(a, end - 241, 102, 109, "Collections", LIBRARY_LIST, 0);
        pill(a, end - 116, 102, 116, a->next_offset ? "Load more" : "Refresh", REFRESH, 0);
        break;
    case TOP:
        if (a->editorial && a->editorial->hubs[HUB_NEW].n_shelves > 0)
            pill(a, end - 212, 102, 104, "Editorial", EDITORIAL_TOGGLE_CHART, 0);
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
        if (clear) pill(a, end - 118, 102, 118, "Clear queue", CLEAR_QUEUE, 0);
        if (undo) {
            if (clear && w < 408)
                tool(a, end - 145, 119, ICON_LEFT, WHITE, UNDO_QUEUE, 0);
            else
                pill(a, end - (clear ? 200 : 74), 102, 74, "Undo", UNDO_QUEUE, 0);
        }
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
        box(a, x, 158, w, 110, 2, PAINT(TEXT_INK, a->glass ? 10 : 13));
        ring(a, x, 158, w, 110, 2, 1, RULE_STRONG);
        accent_bar(a, x, 158, clamp(w / 6, 56, 84));
        text(a, x + 18, 194, w - 218, 20, WHITE, "Add music", true);
        box(a, x + 18, 211, w - 173, 39, 2, COLOR(PANEL_FILL));
        ring(a, x + 18, 211, w - 173, 39, 2, 1, RULE_SOFT);
        text(a, x + 32, 236, w - 203, 14, GRAY, "Paste a direct HTTPS audio link", false);
        reg(a, x + 18, 211, w - 173, 39, OPEN_PANEL, FILE_URL);
        pill(a, end - 139, 214, 120, "Save FLAC", OPEN_PANEL, FILE_URL);
        rule_h(a, x, 282, w, RULE_SOFT);
        text(a, x, 305, w, 24, WHITE, "Saved tracks", true);
        start = 325;
    }
    bool compact = a->controls->view.compact;
    int stride = compact ? 48 : 60, top = start - (compact ? 1 : 6);
    int bottom = content_bottom(a, h);
    a->visible = clamp((bottom - top) / stride, 1, 32);
    int extra = clamp(l->n - a->visible, 0, LIST_MAX);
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
    int height = bottom - top;
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;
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
static void editorial_art(struct app *a, const struct editorial_item *item, int x, int y, int size,
                          int r, bool live, bool playing) {
    struct song song = {0};
    COPY(song.name, item->name);
    COPY(song.art, item->art);
    if (!draw_cover(a, &song, x, y, size, r)) {
        enum icon_id glyph = live || item->kind == ED_ITEM_STATION ? ICON_RADIO :
                             item->kind == ED_ITEM_ARTIST ? ICON_USER :
                             item->kind == ED_ITEM_PLAYLIST ? ICON_LIST :
                             item->kind == ED_ITEM_VIDEO ? ICON_VIDEO : ICON_MUSIC;
        art_placeholder(a, x, y, size, r, glyph);
        // Live tiles have no caption outside the artwork.
        if (live && *item->name) {
            int width = clamp(measure(a, item->name, item->name + strlen(item->name), 12), 0, size - 16);
            int inset = (size - width) / 2;
            text(a, x + inset, y + size - 10, size - inset - 8, 12, WHITE, item->name, false);
        }
    }
    ring(a, x, y, size, size, r, playing ? 2 : 1, playing ? LIME : RULE_SOFT);
}
// Shared Apple Music shelves for New, Radio, Concerts and compact Home.
// Renders live radio square tiles, hero feature cards, horizontal scrollable
// media shelves with circular < > buttons, and concert cards with zero dead gap.
static void editorial_hub_view(struct app *a, int x, int end, int h, int hub_id) {
    if (!a->editorial || hub_id < 0 || hub_id >= HUB_COUNT) return;
    struct editorial_hub *hub = &a->editorial->hubs[hub_id];
    if (hub_id == HUB_HOME && editorial_page(a) && hub->n_shelves) {
        home_view(a, x, end, h);
        return;
    }
    int w = end - x;
    int top = BAR, bottom = content_bottom(a, h);
    int view_h = bottom - top;
    if (view_h < 80) return;

    // Each shelf has one measurement shared by scrolling, artwork,
    // skeletons and pointer targets. Measure after both drawers take space.
    struct tile_grid cards = tile_grid(w, 16, 178, 224, EDITORIAL_MAX_ITEMS);
    struct tile_grid grids[EDITORIAL_MAX_SHELVES];
    int heights[EDITORIAL_MAX_SHELVES];
    int total_h = 64;
    for (int s = 0; s < hub->n_shelves; s++) {
        const struct editorial_shelf *sh = &hub->shelves[s];
        if (!sh->n) continue;
        struct tile_grid grid;
        int height;
        if (sh->kind == SHELF_LIVE_RADIO) {
            grid = tile_grid(w, 14, 142, 240, sh->n);
            int rows = (sh->n + grid.columns - 1) / grid.columns;
            height = rows * (grid.size + 14) + 12;
        } else if (sh->kind == SHELF_HERO || sh->kind == SHELF_CONCERTS) {
            bool hero = sh->kind == SHELF_HERO;
            int target = clamp(view_h / 3, 165, hero ? 290 : 240);
            grid = tile_grid(w, 20, target, target + 30, sh->n);
            height = 54 + grid.size + 66 + 24;
        } else {
            grid = tile_grid(w, 20, 178, 240, sh->n);
            height = 54 + grid.size + 52 + 24;
        }
        grids[s] = grid;
        heights[s] = height;
        total_h += height;
    }
    bool show_fm = (hub_id == HUB_RADIO && a->tabs[RADIO].n > 0);
    if (show_fm) total_h += 38 + clamp(a->tabs[RADIO].n, 1, 8) * (a->controls->view.compact ? 48 : 60);
    int state_h = hub->loading ? 40 + cards.size + 54 : 128;
    if (hub->n_shelves == 0) total_h += state_h;
    total_h += 16;

    int maximum = total_h > view_h ? total_h - view_h : 0;
    a->visible = clamp(view_h / 60, 1, 32);
    int offset = scroll_offset(a, maximum, 64, 64);
    int pull = offset < 0 ? -offset : 0, shown = offset < 0 ? 0 : offset;

    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;

    int y = top + 6 + pull - shown;
    static const char *const hub_titles[HUB_COUNT] = {"Home", "New", "Radio", "Concerts"};
    const char *title = hub_titles[hub_id];

    if (y + 56 >= top && y <= bottom) {
        int size = a->controls->view.small_titles ? 29 : 42;
        bool station = hub_id == HUB_RADIO && a->remote && a->have_song && !strncmp(a->current.id, "ra.", 3);
        int room = w - (station ? 192 : hub_id == HUB_NEW ? 150 : 48);
        int used = text(a, x, y + 42, room, size, WHITE, title, true);
        if (hub->loading && hub->n_shelves && used + 164 <= room)
            text(a, x + used + 16, y + 40, 150, 13, GRAY, "Syncing Apple Music…", false);
        tool(a, end - 16, y + 28, ICON_RELOAD, hub->loading ? LIME : WHITE, REFRESH, 0);
        if (hub_id == HUB_NEW)
            home_link(a, end - 127, y + 28, 80, "Top 50", EDITORIAL_TOGGLE_CHART, 0);
        else if (station)
            home_link(a, end - 175, y + 28, 128, "Favorite song", COMMAND, CMD_HEART);
    }
    y += 58;

    // Empty / loading / unsigned state
    if (hub->n_shelves == 0) {
        if (hub->loading) {
            // Subtle skeleton cards matching the card grid while Apple responds
            text(a, x, y + 20, w, 14, GRAY, "Loading Apple Music shelves…", false);
            int sy = y + 40, card_sz = cards.size;
            for (int i = 0; i < cards.columns; i++) {
                int cx = x + tile_left(cards, i);
                if (sy + card_sz >= top && sy <= bottom) {
                    box(a, cx, sy, card_sz, card_sz, 10, PAINT(TEXT_INK, 12));
                    ring(a, cx, sy, card_sz, card_sz, 10, 1, RULE_SOFT);
                    box(a, cx, sy + card_sz + 10, card_sz * 3 / 4, 12, 4, PAINT(TEXT_INK, 14));
                    box(a, cx, sy + card_sz + 28, card_sz / 2, 10, 4, PAINT(TEXT_INK, 10));
                }
            }
        } else {
            const struct ff_state *f = firefox_state(a->ff);
            bool signing = f && f->account == FF_SIGNING_IN;
            bool guest = !a->offline && (!f || f->account == FF_SIGNED_OUT);
            const char *msg = a->offline ? "Offline mode" :
                              signing ? "Finish signing in on Apple’s page in Firefox." :
                              guest ? "Sign in to Apple Music to load this page." :
                              *hub->message ? hub->message :
                              hub_id == HUB_CONCERTS ? "No upcoming concerts found in your region." :
                              "No music to show yet.";
            box(a, x, y + 8, w, 104, 10, PAINT(TEXT_INK, a->glass ? 10 : 14));
            ring(a, x, y + 8, w, 104, 10, 1, RULE_SOFT);
            text(a, x + 20, y + 44, w - 40, 15, WHITE, msg, true);
            if (!a->offline && !signing)
                pill(a, x + 20, y + 62, 132, guest ? "Sign in" : "Refresh", guest ? LOGIN : REFRESH, 0);
        }
        y += state_h;
    }

    // Remember direction during touch tracking as well as momentum.
    if (shown != a->ui->hub_offset[hub_id]) {
        a->ui->hub_reverse[hub_id] = shown < a->ui->hub_offset[hub_id];
        a->ui->hub_offset[hub_id] = shown;
    }
    bool reverse = a->ui->hub_reverse[hub_id];
    const struct editorial_shelf *ahead = NULL;
    int ahead_count = 0;
    for (int s = 0; s < hub->n_shelves; s++) {
        struct editorial_shelf *sh = &hub->shelves[s];
        if (sh->n <= 0) continue;

        struct tile_grid grid = grids[s];
        int vis = grid.columns;
        if (sh->kind == SHELF_LIVE_RADIO) {
            // Wrap stations instead of silently losing the last ones in a
            // narrow window. Only request covers for rows on screen.
            int sz = grid.size;
            for (int i = 0; i < sh->n; i++) {
                int cy = y + i / vis * (sz + 14);
                if (cy + sz < top || cy >= bottom) continue;
                const struct editorial_item *it = &sh->items[i];
                int cx = x + tile_left(grid, i % vis);
                int act = (hub_id << 12) | (s << 6) | i;
                bool playing_here = a->have_song && *it->id && !strcmp(a->current.id, it->id);
                editorial_art(a, it, cx, cy, sz, 3, true, playing_here);
                feedback(a, EDITORIAL_ITEM, act, cx, cy, sz, sz, 12);
                reg(a, cx, cy, sz, sz, EDITORIAL_ITEM, act);
            }
            y += heights[s];
            continue;
        }

        int max_off = sh->n > vis ? sh->n - vis : 0;
        if (sh->scroll_off > max_off) sh->scroll_off = max_off;
        if (sh->scroll_off < 0) sh->scroll_off = 0;

        if (y + 54 >= top && y <= bottom) {
            rule_h(a, x, y, w, RULE_STRONG);
            accent_bar(a, x, y, 30);
            home_index(a, x, y + 12, 54, s + 1);
            const char *stitle = *sh->title ? sh->title : "Featured";
            int ty = *sh->subtitle ? 25 : 34;
            text(a, x + 54, y + ty, w - 137, 21, WHITE, stitle, true);
            if (*sh->subtitle) text(a, x + 54, y + 43, w - 137, 12, GRAY, sh->subtitle, false);
            if (sh->n > vis) {
                int data = (hub_id << 8) | s;
                tool(a, end - 52, y + 27, ICON_LEFT, sh->scroll_off > 0 ? WHITE : GRAY, EDITORIAL_PREV, data);
                tool(a, end - 16, y + 27, ICON_RIGHT, sh->scroll_off < max_off ? WHITE : GRAY, EDITORIAL_NEXT, data);
            }
        }
        y += 54;
        int extent = heights[s] - 54 - 24;
        if (reverse ? y + extent < top : !ahead && y > bottom) {
            ahead = sh;
            ahead_count = vis;
        }

        int size = grid.size;
        if (y + extent >= top && y <= bottom) {
            for (int i = 0; i < vis && sh->scroll_off + i < sh->n; i++) {
                int idx = sh->scroll_off + i;
                const struct editorial_item *it = &sh->items[idx];
                int cx = x + tile_left(grid, i);
                int act = (hub_id << 12) | (s << 6) | idx;
                bool playing = a->have_song && *it->id && !strcmp(a->current.id, it->id);
                editorial_art(a, it, cx, y, size, 3, false, playing);
                feedback(a, EDITORIAL_ITEM, act, cx, y, size, size, 3);
                int ty = y + size + 22;
                if (*it->badge && (sh->kind == SHELF_HERO || sh->kind == SHELF_CONCERTS)) {
                    text_tab(a, cx, ty - 4, size, 11, GRAY, it->badge, true);
                    ty += 17;
                }
                text(a, cx, ty, size, 15, WHITE, it->name, true);
                if (*it->subtitle) text(a, cx, ty + 18, size, 13, GRAY, it->subtitle, false);
                reg(a, cx, y, size, extent, EDITORIAL_ITEM, act);
            }
        }
        y += heights[s] - 54;
    }

    // Visible tiles always get first claim on download and decode slots.
    if (ahead)
        for (int i = 0; i < ahead_count && ahead->scroll_off + i < ahead->n; i++)
            prefetch_cover(a, ahead->items[ahead->scroll_off + i].art);

    // Preserve Pear's custom / community FM stations cleanly at the bottom of Radio
    if (show_fm) {
        if (y + 34 >= top && y <= bottom) {
            rule_h(a, x, y, w, RULE_SOFT);
            text(a, x, y + 24, w, 16, WHITE, "Community FM Stations", true);
        }
        y += 38;
        int fm_n = clamp(a->tabs[RADIO].n, 0, 8);
        draw_rows(a, x, end, y, 0, fm_n);
    }

    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (maximum > 0) {
        int thumb = clamp(view_h * view_h / (view_h + maximum), 28, view_h);
        box(a, end + 18, top, 3, view_h, 1, FAINT);
        thumb_bar(a, end + 18, top, view_h, thumb, shown, maximum, 3, GRAY);
    }
}
// Compare immutable drawing commands, never the addresses of mutable
// artwork. Glyph masks remain valid until the glyph arena is reset.
static bool same_op(const struct op *a, const struct op *b) {
    if (a->fn == tile_rows) {
        const struct tile_job *t = (const void *)a->ctx;
        if (t->img) return false;
    } else if (a->fn != mask_rows && a->fn != ring_rows && a->fn != glint_rows && a->fn != set_rows)
        return false;
    return a->fn == b->fn && a->base == b->base && a->rows == b->rows &&
           a->size == b->size && !memcmp(a->ctx, b->ctx, a->size);
}
static void mark_op(struct draw_ink *ink, const struct op *o, int height) {
    int top = clamp(o->base, 0, height), end = clamp(o->base + o->rows, 0, height);
    for (int i = top / INK_HEIGHT; i * INK_HEIGHT < end; ++i) ink->row[i] |= o->columns;
}
static void compare_ops(struct graphics *g, int height, int i, int end, int j, int last) {
    while (i < end || j < last) {
        if (i >= end || j >= last || !same_op(g->ops + i, g->previous + j)) {
            if (i < end) mark_op(&g->changed, g->ops + i, height);
            if (j < last) mark_op(&g->changed, g->previous + j, height);
        }
        ++i;
        ++j;
    }
}
static void retain_preferences(struct app *a, uint64_t batch) {
    struct graphics *g = a->ui;
    // Intermediate flushes (e.g. refraction or glyph eviction) already
    // consumed the full clear. Leave these frames on the normal path.
    if (!g->pref_frame || g->batch != batch || !g->nav || g->ops[0].fn != set_rows) {
        g->pref_overlay = NULL;
        return;
    }
    if (!g->previous) g->previous = ops_new();
    if (!g->previous) return;
    if (g->pref_overlay == a->overlay && g->glyph_generation == g->glyphs->generation) {
        memset(&g->changed, 0, sizeof g->changed);
        // The number of visible controls changes as they scroll past.
        // Align the pinned contents separately from the scrolling text.
        compare_ops(g, a->height, 1, g->nav, 1, g->previous_nav);
        compare_ops(g, a->height, g->nav, g->nops, g->previous_nav, g->previous_count);
        g->retained = g->nops;
        for (unsigned i = 0; i < LEN(g->painted); i++) {
            struct painted_buffer *b = &g->painted[i];
            if (!b->dst || !b->page) continue;
            for (unsigned k = 0; k * INK_HEIGHT < a->height; ++k)
                b->ink.row[k] |= g->changed.row[k];
        }
    } else {
        for (unsigned i = 0; i < LEN(g->painted); i++) g->painted[i].dst = NULL;
    }
    memcpy(g->previous, g->ops, g->nops * sizeof *g->ops);
    g->previous_nav = g->nav;
    g->previous_count = g->nops;
    g->glyph_generation = g->glyphs->generation;
    g->pref_overlay = a->overlay;
}
// Reuse the public chart spotlight in place. Album arrivals and player status messages
// should not resample millions of pixels while an Apple request is pending.
static void clear_overlay(struct app *a) {
    struct graphics *g = a->ui;
    const struct list *l = &a->tabs[DISCOVER];
    int x, end;
    columns(a, (int)(a->width / a->scale), (int)(a->height / a->scale), &x, &end);
    if (g->spot.height && zoom(a) == 100 && !a->controls->view.hide_hero && !a->controls->view.cider_home_layout && !a->mini &&
        a->page == DISCOVER && g->spot.total == l->n && g->spot.index == a->featured &&
        g->spot.left == x && g->spot.right == end && g->spot.accent == LIME &&
        g->spot.bottom == content_bottom(a, a->height / a->scale) &&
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
#include "widget_board_draw.h"
// Legacy mode: the overlay, premultiplied, goes over the backdrop on the
// CPU, row bands in parallel. bgr writes the compositor's XRGB order.
struct flatten_job {
    const uint32_t *background, *overlay;
    uint32_t *dst;
    unsigned width, left, right, top;
    bool bgr;
    const struct draw_ink *now, *old;
    const struct software_glass *glass;
};
static void flatten_rows(void *ctx, int from, int to) {
    const struct flatten_job *j = ctx;
    size_t offset = (size_t)(from + j->top) * j->width + j->left;
    size_t n = j->right - j->left;
    if (j->old) {
        for (int y = from; y < to; ++y, offset += j->width) {
            int k = y / INK_HEIGHT, x, end;
            uint64_t bits = j->old->row[k] | j->now->row[k];
            while (ink_span(&bits, n, &x, &end)) {
                size_t i = offset + x;
                glass_span(j->glass, j->dst, j->overlay, j->background, i, end - x, j->bgr);
            }
        }
        return;
    }
    if (n == j->width) {
        glass_span(j->glass, j->dst, j->overlay, j->background, offset, n * (to - from), j->bgr);
        return;
    }
    for (int y = from; y < to; ++y, offset += j->width)
        glass_span(j->glass, j->dst, j->overlay, j->background, offset, n, j->bgr);
}
// Moving the Contents pane changes its rim and shadow even where no
// foreground paint changed. Keep this out of the overlay erase mask.
static void mark_lighting(void *ctx, int x, int y, int end, int bottom) {
    struct app *a = ctx;
    const struct menu_plate frame = {.w = a->width, .h = a->height};
    for (unsigned i = 0; i < LEN(a->ui->painted); ++i) {
        struct painted_buffer *b = &a->ui->painted[i];
        if (b->dst && b->page) ink_mark(&b->ink, &frame, x, y, end, bottom);
    }
}
static void flatten(struct app *a, uint32_t *dst, bool bgr, const int32_t *damage, bool retained) {
    int top = damage ? damage[1] : 0, bottom = damage ? damage[3] : (int)a->height;
    struct flatten_job j = {a->background, a->overlay, dst, a->width, damage ? damage[0] : 0,
                            damage ? (unsigned)damage[2] : a->width, top, bgr, NULL, NULL, NULL};
    _Static_assert(sizeof j <= OP_CTX, "flatten job too large");
    struct graphics *g = a->ui;
    if (!a->glass && g->software) {
        glass_free(g->software);
        g->software = NULL;
    }
    if (a->count && a->glass && a->intensity) {
        struct glass_material m = glass_material(a->glass, a->diffusion, a->intensity, a->scale);
        struct glass_optics o;
        preferences_glass_optics(a, &o);
        j.glass = glass_prepare(&g->software, a->background, a->width, a->height,
                                g->background_generation, &m, &o, a->lenses, a->count);
    }
    struct painted_buffer *out = NULL;
    int32_t rect[4];
    // Track what was drawn into this exact shared buffer. A release can
    // skip any number of frames. New buffers and larger invalidations get
    // the complete requested rectangle before becoming eligible.
    bool page = retained && !damage && g->pref_overlay == a->overlay;
    uint64_t revision = glass_revision(j.glass);
    if (g->painted_generation != g->background_generation || g->painted_glass != revision) {
        if (page && g->painted_generation == g->background_generation &&
            g->painted_glass && g->painted_glass < revision)
            glass_damage(j.glass, g->painted_glass, mark_lighting, a);
        else
            for (unsigned i = 0; i < LEN(g->painted); ++i) g->painted[i].dst = NULL;
        g->painted_generation = g->background_generation;
        g->painted_glass = revision;
    }
    if (page || (bgr && damage && ui_menu_damage(a, rect) && !memcmp(damage, rect, sizeof rect))) {
        out = &g->painted[0];
        if (out->dst && out->dst != dst) out = &g->painted[1];
        j.now = page ? &g->changed : &g->ink[g->ink_index];
        if (out->dst == dst && out->page == page) j.old = &out->ink;
    } else {
        for (unsigned i = 0; i < LEN(g->painted); ++i)
            if (g->painted[i].dst == dst) g->painted[i].dst = NULL;
    }
    record(a, flatten_rows, &j, sizeof j, top, bottom - top);
    ops_flush(a);
    if (out) {
        out->dst = dst;
        out->page = page;
        if (page) memset(&out->ink, 0, sizeof out->ink);
        else out->ink = *j.now;
    }
}
void ui_flatten(struct app *a, uint32_t *dst, bool bgr, const int32_t *damage) {
    flatten(a, dst, bgr, damage, false);
}
void ui_flatten_retained(struct app *a, uint32_t *dst, const int32_t *damage) {
    flatten(a, dst, true, damage, true);
}
bool ui_menu_damage(const struct app *a, int32_t damage[4]) {
    if (!a->ui->menu_reused) return false;
    const struct menu_plate *m = &a->ui->menu;
    damage[0] = m->x;
    damage[1] = m->y;
    damage[2] = m->x + m->w;
    damage[3] = m->y + m->h;
    return true;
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
#include "replay_view.h"

void compose(struct app *a) {
    ui_record_frame(a);
    ops_flush(a);
}
void ui_record_frame(struct app *a) {
    frame_clock_ready = false;
    lyrics_col_drawn = false;
    a->ui->drawer.bounds.w = 0;
    a->ui->menu_reused = moving_menu(a);
    if (a->ui->menu_reused) {
        a->ui->menu.refresh |= a->dirty || a->progress_dirty;
        a->nhits = 0;
        sheet(a, ui_coord(a, a->width / a->scale), ui_coord(a, a->height / a->scale), true);
        a->ui->marking = false;
        // Complete any pending updates behind the sheet after the last
        // moving frame, even if playback or artwork changed mid-fling.
        if (a->ui->menu.refresh && !moving_menu(a)) a->motion->next = true;
        return;
    }
    a->ui->menu = (struct menu_plate){0};
    pick_accent(a);
    // A signed-in hub may arrive while the public spotlight is cached.
    if (a->editorial && a->editorial->hubs[HUB_HOME].n_shelves)
        a->ui->spot.height = 0;
    uint64_t batch = a->ui->batch;
    a->ui->nav = 0;
    a->ui->pref_frame = a->page == PREFS_PAGE && a->controls->sheet == HIDDEN && !a->ui->nops;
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
    uint64_t route = (uint64_t)a->page << 32;
    if (a->page == LIBRARY) route |= a->library_generation;
    if (a->page == CATALOG) route |= a->catalog_ticket;
    sleeve_begin(&g->sleeves, a->motion, route, !immersed && !a->mini && c->sheet == HIDDEN);
    g->transfer.rect.size = 0;
    g->rim.w = g->mojave.w = 0;
    if (!immersed) {
        if (editorial_page(a)) {
            int margin = page_margin(w);
            masthead(a, w, margin);
            if (x > margin) margin_index(a, margin, x, h);
            else if (a->motion) a->motion->side.set = false;
        } else {
            toolbar(a, w, end);
        }
        if (a->motion && a->page != DISCOVER) {
            x += a->motion->shift;
            end += a->motion->shift;
        }
        if (!a->mini && h >= 560 && w >= 800) {
            if (a->page == WIDGET_BOARD)
                widget_board(a, x, end, h);
            else if (a->page == PREFS_PAGE)
                preferences_page(a, x + 2, end, h);
            else if (a->page == REPLAY)
                replay_page(a, x, end, h);
            else if (a->page == RADIO && a->editorial)
                editorial_hub_view(a, x, end, h, HUB_RADIO);
            else if (a->page == CONCERTS && a->editorial)
                editorial_hub_view(a, x, end, h, HUB_CONCERTS);
            else if (a->page == DISCOVER && a->editorial &&
                     (a->editorial->hubs[HUB_HOME].n_shelves > 0 || (!a->tabs[DISCOVER].n && !a->load_chart)))
                editorial_hub_view(a, x, end, h, HUB_HOME);
            else if (a->page == TOP && a->editorial && !a->editorial->new_show_chart &&
                     a->editorial->hubs[HUB_NEW].n_shelves > 0)
                editorial_hub_view(a, x, end, h, HUB_NEW);
            else if (a->page == DISCOVER && a->tabs[DISCOVER].n)
                discover(a, x, end, h);
            else
                tracks(a, x, end, h);
        }
        // Draw above the typeset page but below controls. Hits and scrolling
        // use the destination immediately, even if the listener goes back.
        g->sleeves.enabled = false;
        if (g->transfer.rect.size > 0) {
            struct sleeve_rect r = g->transfer.rect;
            g->clip_top = BAR;
            g->clip_bottom = content_bottom(a, h);
            g->transfer.drawing = true;
            home_cover(a, r.x, r.y, r.size, &g->transfer.song);
            g->transfer.drawing = false;
            g->clip_top = g->clip_bottom = 0;
        }
        if (words_shown(a, w, h) && c->sheet != IMMERSIVE && c->sheet != WORDS)
            words_panel(a, w, h, docked);
        else if (queue_drawer_shown(a, w, h) && c->sheet != IMMERSIVE && c->sheet != WORDS)
            queue_panel(a, w, h);
        if (cider_stage_mode(a))
            stage_deck(a, page_margin(w) - 4, end - page_margin(w) + 8, h);
        else
            deck(a, w, h);
    }
    sheet(a, w, h, false);
    g->marking = false;
    bool tipped = !a->drop.dragging && tooltip(a, w, h);
    if (a->drop.dragging && c->sheet == HIDDEN) {
        int before = a->drop.before;
        int dx = clamp(a->drop.x + 14, 6, w - 222), dy = clamp(a->drop.y + 14, 6, h - 63);
        for (int i = a->nhits - 1; i >= 0 && before >= 0; --i) {
            struct hit b = a->hits[i];
            if (b.action != QUEUE_ROW && (a->page != QUEUE || b.action != ROW)) continue;
            if (before != b.data && before != b.data + 1) continue;
            if (a->drop.x < b.x || a->drop.x >= b.x + b.w ||
                a->drop.y < b.y || a->drop.y >= b.y + b.h) continue;
            box(a, b.x, b.y + (before == b.data ? 0 : b.h) - 1, b.w, 2, 1, LIME);
            break;
        }
        box(a, dx, dy, 216, 55, 12, PAINT(PANEL_FILL, 252));
        ring(a, dx, dy, 216, 55, 12, 1, RULE_STRONG);
        text(a, dx + 12, dy + 21, 191, 13, WHITE, a->drop.song.name, true);
        const char *label = before < 0 ? "Drop on the queue" :
            before == a->tabs[QUEUE].n ? "End of queue" : a->drop.page == QUEUE ? "Move here" : "Insert here";
        text(a, dx + 12, dy + 40, 191, 12, before < 0 ? GRAY : LIME, label, false);
        a->ui->spot.height = 0;
    }
    // A tooltip may lie over the banner, whose pixels are kept between
    // frames: draw it afresh while one shows and once it goes.
    if (c->sheet != HIDDEN || (a->motion && a->motion->shade) || tipped || a->tip_drawn) a->ui->spot.height = 0;
    a->tip_drawn = tipped;
    retain_preferences(a, batch);
    g->pref_frame = false;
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
