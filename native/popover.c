// SPDX-License-Identifier: GPL-3.0-only
// Floating Wayland Layer-Shell tray mini-player popover.
// Anchors to a configurable screen corner on zwlr_layer_shell_v1 (overlay layer),
// renders via Wayland SHM + Pear's HarfBuzz text_engine, and falls back gracefully
// to Pear's compact mini-player on compositors without wlr-layer-shell (e.g. Mutter).
#include "popover.h"
#include "app.h"
#include "controls.h"
#include "firefox.h"
#include "media.h"
#include "shm.h"
#include "text.h"
#include "wlr-layer-shell.h"
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

extern const unsigned char pear_font[], pear_font_end[];

enum { POPOVER_TIMER = POPOVER_START };

struct popover {
    struct app *a;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    uint32_t layer_shell_name;
    uint32_t layer_shell_version;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct shm_out *soft;
    struct text_engine *te;

    bool visible, configured, pinned, timer_armed, in_library;
    int width, height;
    int pointer_x, pointer_y;
    enum popover_hit hovered, dragging;
    double scrub_frac;
    double saved_volume;

    // Cached render state to avoid redundant SHM redraws.
    char last_id[25], last_name[240], last_artist[192];
    bool last_playing, last_shuffle, last_fav, last_pinned;
    int last_repeat, last_sec, last_dur, last_vol_pct, last_anchor;
    uint32_t last_accent;
    uint64_t last_art_serial;
    enum popover_hit last_hover;

    struct popover_layout layout;
};

static int iclamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static bool rect_contains(const struct popover_rect *r, int x, int y) {
    return r->w > 0 && r->h > 0 && x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

void popover_compute_layout(struct popover_layout *l, int w, int h) {
    if (!l) return;
    memset(l, 0, sizeof *l);
    if (w < 200) w = POPOVER_W;
    if (h < 240) h = POPOVER_H;
    l->w = w;
    l->h = h;

    // Top-right action buttons (26x26, 6px gap, 12px margin) matching Cider tray-player.js.
    const int top_y = 12, btn = 26, gap = 6;
    l->close_btn = (struct popover_rect){w - 12 - btn, top_y, btn, btn};
    l->open_main = (struct popover_rect){l->close_btn.x - gap - btn, top_y, btn, btn};
    l->pin = (struct popover_rect){l->open_main.x - gap - btn, top_y, btn, btn};

    // Bottom editorial scrim section (anchored to bottom with 14px horizontal padding).
    const int pad = 14;
    const int inner_w = w - pad * 2;

    // Volume row at bottom: [mute/vol btn 26px] [gap 8] [slider]
    const int vol_y = h - 34;
    l->volume_btn = (struct popover_rect){pad, vol_y, 26, 24};
    l->volume_slider = (struct popover_rect){pad + 34, vol_y + 4, inner_w - 34, 16};

    // Transport row above volume: Shuffle, Prev, Play (38x38), Next, Repeat centered.
    const int tr_y = vol_y - 46;
    const int cx = w / 2;
    l->play = (struct popover_rect){cx - 19, tr_y, 38, 38};
    l->prev = (struct popover_rect){l->play.x - 10 - 32, tr_y + 3, 32, 32};
    l->shuffle = (struct popover_rect){l->prev.x - 8 - 30, tr_y + 4, 30, 30};
    l->next = (struct popover_rect){l->play.x + l->play.w + 10, tr_y + 3, 32, 32};
    l->repeat = (struct popover_rect){l->next.x + l->next.w + 8, tr_y + 4, 30, 30};

    // Progress / seek row above transport.
    const int seek_y = tr_y - 26;
    const int time_w = 34;
    l->elapsed = (struct popover_rect){pad, seek_y, time_w, 18};
    l->remaining = (struct popover_rect){w - pad - time_w, seek_y, time_w, 18};
    l->seek_bar = (struct popover_rect){pad + time_w + 6, seek_y, inner_w - (time_w + 6) * 2, 18};

    // Track metadata row above seek bar: Title + Artist on left, Love + Add on right.
    const int meta_y = seek_y - 44;
    l->add_lib = (struct popover_rect){w - pad - 28, meta_y + 6, 28, 28};
    l->love = (struct popover_rect){l->add_lib.x - 4 - 28, meta_y + 6, 28, 28};
    int text_w = l->love.x - pad - 8;
    if (text_w < 40) text_w = 40;
    l->title = (struct popover_rect){pad, meta_y, text_w, 20};
    l->artist = (struct popover_rect){pad, meta_y + 21, text_w, 16};
}

enum popover_hit popover_hit_test(const struct popover_layout *l, int x, int y) {
    if (!l) return POP_HIT_NONE;
    if (rect_contains(&l->pin, x, y)) return POP_HIT_PIN;
    if (rect_contains(&l->open_main, x, y)) return POP_HIT_OPEN_MAIN;
    if (rect_contains(&l->close_btn, x, y)) return POP_HIT_CLOSE;
    if (rect_contains(&l->love, x, y)) return POP_HIT_LOVE;
    if (rect_contains(&l->add_lib, x, y)) return POP_HIT_ADD_LIB;
    if (rect_contains(&l->seek_bar, x, y)) return POP_HIT_SEEK;
    if (rect_contains(&l->shuffle, x, y)) return POP_HIT_SHUFFLE;
    if (rect_contains(&l->prev, x, y)) return POP_HIT_PREV;
    if (rect_contains(&l->play, x, y)) return POP_HIT_PLAY;
    if (rect_contains(&l->next, x, y)) return POP_HIT_NEXT;
    if (rect_contains(&l->repeat, x, y)) return POP_HIT_REPEAT;
    if (rect_contains(&l->volume_btn, x, y)) return POP_HIT_VOLUME_BTN;
    if (rect_contains(&l->volume_slider, x, y)) return POP_HIT_VOLUME_SLIDER;
    return POP_HIT_NONE;
}

uint32_t popover_anchor_bits(enum popover_anchor anchor) {
    switch (anchor) {
    case POPOVER_TOP_LEFT:
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    case POPOVER_BOTTOM_RIGHT:
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    case POPOVER_BOTTOM_LEFT:
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    case POPOVER_TOP_RIGHT:
    default:
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    }
}

void popover_anchor_margins(enum popover_anchor anchor, int pad, int *top, int *right, int *bottom,
                            int *left) {
    int t = 0, r = 0, b = 0, lf = 0;
    if (pad < 0) pad = 0;
    switch (anchor) {
    case POPOVER_TOP_LEFT:
        t = pad;
        lf = pad;
        break;
    case POPOVER_BOTTOM_RIGHT:
        b = pad;
        r = pad;
        break;
    case POPOVER_BOTTOM_LEFT:
        b = pad;
        lf = pad;
        break;
    case POPOVER_TOP_RIGHT:
    default:
        t = pad;
        r = pad;
        break;
    }
    if (top) *top = t;
    if (right) *right = r;
    if (bottom) *bottom = b;
    if (left) *left = lf;
}

double popover_slider_fraction(const struct popover_rect *bar, int x) {
    if (!bar || bar->w <= 1) return 0.0;
    double f = (double)(x - bar->x) / (double)(bar->w - 1);
    if (f < 0.0) return 0.0;
    if (f > 1.0) return 1.0;
    return f;
}

const char *popover_anchor_name(enum popover_anchor anchor) {
    switch (anchor) {
    case POPOVER_TOP_LEFT: return "top-left";
    case POPOVER_BOTTOM_RIGHT: return "bottom-right";
    case POPOVER_BOTTOM_LEFT: return "bottom-left";
    case POPOVER_TOP_RIGHT:
    default: return "top-right";
    }
}

enum popover_anchor popover_anchor_from_name(const char *name) {
    if (!name) return POPOVER_TOP_RIGHT;
    if (!strcmp(name, "top-left")) return POPOVER_TOP_LEFT;
    if (!strcmp(name, "bottom-right")) return POPOVER_BOTTOM_RIGHT;
    if (!strcmp(name, "bottom-left")) return POPOVER_BOTTOM_LEFT;
    return POPOVER_TOP_RIGHT;
}

// --- Software raster helpers (WL_SHM_FORMAT_XRGB8888: 0xFFRRGGBB) ---

static inline uint32_t rgb_u32(uint8_t r, uint8_t g, uint8_t b) {
    return 0xff000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint32_t abgr_to_xrgb(uint32_t c) {
    return rgb_u32((uint8_t)(c & 255u), (uint8_t)((c >> 8) & 255u), (uint8_t)((c >> 16) & 255u));
}

static inline void blend_px(uint32_t *dst, uint32_t src_rgb, uint8_t alpha) {
    if (!alpha) return;
    if (alpha == 255) {
        *dst = 0xff000000u | (src_rgb & 0x00ffffffu);
        return;
    }
    uint32_t d = *dst;
    uint32_t inv = 255u - alpha;
    uint32_t r = (((src_rgb >> 16) & 255u) * alpha + ((d >> 16) & 255u) * inv + 127u) / 255u;
    uint32_t g = (((src_rgb >> 8) & 255u) * alpha + ((d >> 8) & 255u) * inv + 127u) / 255u;
    uint32_t b = ((src_rgb & 255u) * alpha + (d & 255u) * inv + 127u) / 255u;
    *dst = 0xff000000u | (r << 16) | (g << 8) | b;
}

static void fill_rect(uint32_t *px, int W, int H, int x, int y, int w, int h, uint32_t rgb, uint8_t a) {
    int x0 = iclamp(x, 0, W), y0 = iclamp(y, 0, H);
    int x1 = iclamp(x + w, 0, W), y1 = iclamp(y + h, 0, H);
    for (int py = y0; py < y1; py++) {
        uint32_t *row = px + (size_t)py * (size_t)W;
        for (int ix = x0; ix < x1; ix++) blend_px(row + ix, rgb, a);
    }
}

static void fill_rrect(uint32_t *px, int W, int H, int x, int y, int w, int h, int r, uint32_t rgb,
                       uint8_t a) {
    if (w <= 0 || h <= 0 || !a) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    int x0 = iclamp(x, 0, W), y0 = iclamp(y, 0, H);
    int x1 = iclamp(x + w, 0, W), y1 = iclamp(y + h, 0, H);
    float rf = (float)r;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = px + (size_t)py * (size_t)W;
        for (int ix = x0; ix < x1; ix++) {
            float dx = 0.0f, dy = 0.0f;
            if (ix < x + r) dx = (float)(x + r - ix) - 0.5f;
            else if (ix >= x + w - r) dx = (float)(ix - (x + w - r)) + 0.5f;
            if (py < y + r) dy = (float)(y + r - py) - 0.5f;
            else if (py >= y + h - r) dy = (float)(py - (y + h - r)) + 0.5f;
            uint8_t cov = a;
            if (dx > 0.0f && dy > 0.0f) {
                float d = sqrtf(dx * dx + dy * dy);
                if (d >= rf + 0.5f) continue;
                if (d > rf - 0.5f) cov = (uint8_t)((float)a * (rf + 0.5f - d));
            }
            blend_px(row + ix, rgb, cov);
        }
    }
}

static void stroke_rect(uint32_t *px, int W, int H, int x, int y, int w, int h, uint32_t rgb, uint8_t a) {
    fill_rect(px, W, H, x, y, w, 1, rgb, a);
    fill_rect(px, W, H, x, y + h - 1, w, 1, rgb, a);
    fill_rect(px, W, H, x, y + 1, 1, h - 2, rgb, a);
    fill_rect(px, W, H, x + w - 1, y + 1, 1, h - 2, rgb, a);
}

static void draw_line(uint32_t *px, int W, int H, int x0, int y0, int x1, int y1, uint32_t rgb, uint8_t a) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (x0 >= 0 && x0 < W && y0 >= 0 && y0 < H) blend_px(px + (size_t)y0 * (size_t)W + x0, rgb, a);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_triangle(uint32_t *px, int W, int H, int cx, int cy, int half, bool right, uint32_t rgb,
                          uint8_t a) {
    for (int dy = -half; dy <= half; dy++) {
        int span = ((half - abs(dy)) * (half * 2 - 1)) / (half ? half : 1);
        int x_start = right ? (cx - half / 2) : (cx + half / 2 - span);
        fill_rect(px, W, H, x_start, cy + dy, span + 1, 1, rgb, a);
    }
}

static void draw_text_line(struct text_engine *te, uint32_t *px, int W, int H, int x, int baseline,
                           int max_w, int size, uint32_t rgb, uint8_t alpha, const char *s, bool bold,
                           bool tabular) {
    if (!te || !s || !*s || max_w <= 0) return;
    size_t len = strlen(s);
    const struct shaped_run *run = text_shape(te, s, len, size, bold, tabular);
    if (!run) return;
    int pen_x = x;
    for (int i = 0; i < run->count; i++) {
        const struct shaped_glyph *g = &run->glyphs[i];
        if (pen_x + g->x_adv > x + max_w) break;
        FT_Face face = text_face(te, g->face, size);
        if (!face) {
            pen_x += g->x_adv;
            continue;
        }
        if (FT_Load_Glyph(face, g->gid, FT_LOAD_DEFAULT) == 0 &&
            FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) == 0) {
            FT_Bitmap *bm = &face->glyph->bitmap;
            int gx = pen_x + g->x_off + face->glyph->bitmap_left;
            int gy = baseline - g->y_off - face->glyph->bitmap_top;
            for (unsigned row = 0; row < bm->rows; row++) {
                int dy = gy + (int)row;
                if (dy < 0 || dy >= H) continue;
                const unsigned char *src = bm->buffer + (size_t)row * (size_t)abs(bm->pitch);
                uint32_t *dst = px + (size_t)dy * (size_t)W;
                for (unsigned col = 0; col < bm->width; col++) {
                    int dx = gx + (int)col;
                    if (dx < x || dx >= x + max_w || dx < 0 || dx >= W) continue;
                    unsigned cov = ((unsigned)src[col] * (unsigned)alpha) / 255u;
                    if (cov) blend_px(dst + dx, rgb, (uint8_t)cov);
                }
            }
        }
        pen_x += g->x_adv;
    }
}

static void format_mmss(char *out, size_t cap, int sec, bool neg) {
    if (sec < 0) sec = 0;
    snprintf(out, cap, "%s%d:%02d", neg ? "-" : "", sec / 60, sec % 60);
}

static void render_popover(struct popover *p) {
    if (!p || !p->visible || !p->configured || !p->soft || !p->surface) return;
    uint32_t *px = soft_next(p->soft);
    if (!px) return;

    struct app *a = p->a;
    const int W = p->width, H = p->height;
    popover_compute_layout(&p->layout, W, H);
    const struct popover_layout *l = &p->layout;

    uint32_t accent = a && a->accent ? abgr_to_xrgb(a->accent) : rgb_u32(0xd9, 0x43, 0x36);
    uint32_t ink_bg = rgb_u32(0x0d, 0x0d, 0x12);
    uint32_t white = rgb_u32(0xf4, 0xf1, 0xea);
    uint32_t muted = rgb_u32(0x9a, 0x96, 0x8e);

    // 1. Backdrop artwork (cover-fit from 320x320 album cover, or Sumi editorial fallback).
    struct art *im = (a && a->have_song && a->current.art[0]) ? cover(a, &a->current) : NULL;
    if (im && im->ready && im->pixels) {
        // Cover-fit: scale square COVERxCOVER to fill WxH centered.
        int side = W > H ? W : H;
        int off_x = (side - W) / 2;
        int off_y = (side - H) / 4; // bias slightly upward so top of cover shows cleanly
        for (int y = 0; y < H; y++) {
            int sy = ((y + off_y) * COVER) / side;
            sy = iclamp(sy, 0, COVER - 1);
            uint32_t *dst = px + (size_t)y * (size_t)W;
            const uint32_t *src = im->pixels + (size_t)sy * COVER;
            for (int x = 0; x < W; x++) {
                int sx = ((x + off_x) * COVER) / side;
                sx = iclamp(sx, 0, COVER - 1);
                dst[x] = abgr_to_xrgb(src[sx]);
            }
        }
    } else {
        // Sumi dark editorial gradient fallback with quiet architectural hairline cross.
        for (int y = 0; y < H; y++) {
            uint8_t v = (uint8_t)(24 - (y * 12) / H);
            uint32_t c = rgb_u32(v, v, (uint8_t)(v + 4));
            uint32_t *dst = px + (size_t)y * (size_t)W;
            for (int x = 0; x < W; x++) dst[x] = c;
        }
        fill_rect(px, W, H, W / 2 - 28, H / 3 - 28, 56, 56, white, 14);
        stroke_rect(px, W, H, W / 2 - 28, H / 3 - 28, 56, 56, white, 34);
        draw_triangle(px, W, H, W / 2 + 2, H / 3, 12, true, white, 90);
    }

    // 2. Smooth gradient scrim backdrop (transparent top -> rich Sumi ink bottom).
    for (int y = 0; y < H; y++) {
        float t = (float)y / (float)H;
        float alpha_f = 0.0f;
        if (t < 0.25f) alpha_f = 0.14f * (1.0f - t / 0.25f); // subtle top vignette for top buttons
        else if (t < 0.50f) alpha_f = 0.45f * ((t - 0.25f) / 0.25f);
        else if (t < 0.72f) alpha_f = 0.45f + 0.43f * ((t - 0.50f) / 0.22f);
        else alpha_f = 0.88f + 0.08f * ((t - 0.72f) / 0.28f);
        uint8_t sa = (uint8_t)iclamp((int)lroundf(alpha_f * 255.0f), 0, 255);
        uint32_t *dst = px + (size_t)y * (size_t)W;
        for (int x = 0; x < W; x++) blend_px(dst + x, ink_bg, sa);
    }

    // 3. Japanese editorial framing: 1px hairline border + 2px top-left stamp accent bar.
    stroke_rect(px, W, H, 0, 0, W, H, white, 42);
    fill_rect(px, W, H, 0, 0, 72, 2, accent, 255);

    // 4. Top-right buttons: Pin, Open main, Close.
    const struct {
        struct popover_rect r;
        enum popover_hit id;
        bool active;
    } top_btns[3] = {
        {l->pin, POP_HIT_PIN, p->pinned},
        {l->open_main, POP_HIT_OPEN_MAIN, false},
        {l->close_btn, POP_HIT_CLOSE, false},
    };
    for (int i = 0; i < 3; i++) {
        const struct popover_rect *r = &top_btns[i].r;
        bool hov = p->hovered == top_btns[i].id;
        uint32_t bg = top_btns[i].active ? accent : rgb_u32(0, 0, 0);
        uint8_t bg_a = top_btns[i].active ? 64 : (hov ? 160 : 108);
        fill_rrect(px, W, H, r->x, r->y, r->w, r->h, 3, bg, bg_a);
        stroke_rect(px, W, H, r->x, r->y, r->w, r->h, top_btns[i].active ? accent : white,
                    top_btns[i].active ? 180 : 48);
        uint32_t fg = top_btns[i].active ? accent : white;
        int cx = r->x + r->w / 2, cy = r->y + r->h / 2;
        if (i == 0) {
            // Pin glyph: horizontal bar + stem.
            fill_rect(px, W, H, cx - 5, cy - 4, 10, 2, fg, 230);
            fill_rect(px, W, H, cx - 3, cy - 2, 6, 4, fg, 230);
            fill_rect(px, W, H, cx - 1, cy + 2, 2, 5, fg, 230);
        } else if (i == 1) {
            // Open main window glyph: small outlined frame.
            stroke_rect(px, W, H, cx - 5, cy - 5, 10, 10, fg, 225);
            fill_rect(px, W, H, cx - 5, cy - 5, 10, 3, fg, 225);
        } else {
            // Close 'x' glyph.
            draw_line(px, W, H, cx - 4, cy - 4, cx + 4, cy + 4, fg, 230);
            draw_line(px, W, H, cx + 4, cy - 4, cx - 4, cy + 4, fg, 230);
        }
    }

    // 5. Track title, artist, Love and Add-to-Library buttons.
    const char *title = (a && a->have_song && a->current.name[0]) ? a->current.name : "Not Playing";
    const char *artist = (a && a->have_song && a->current.artist[0]) ? a->current.artist : "Pear Music";
    draw_text_line(p->te, px, W, H, l->title.x, l->title.y + 15, l->title.w, 15, white, 245, title, true,
                   false);
    draw_text_line(p->te, px, W, H, l->artist.x, l->artist.y + 12, l->artist.w, 12, muted, 230, artist,
                   false, false);

    bool fav = a && a->have_song && (a->current.favorite || apple_favorite(a, a->current.id));
    if (p->hovered == POP_HIT_LOVE)
        fill_rrect(px, W, H, l->love.x, l->love.y, l->love.w, l->love.h, 3, white, 28);
    {
        int cx = l->love.x + l->love.w / 2, cy = l->love.y + l->love.h / 2;
        uint32_t fg = fav ? accent : white;
        uint8_t fa = fav ? 255 : 175;
        // Clean geometric heart/diamond icon.
        fill_rect(px, W, H, cx - 5, cy - 4, 4, 4, fg, fa);
        fill_rect(px, W, H, cx + 1, cy - 4, 4, 4, fg, fa);
        fill_rect(px, W, H, cx - 4, cy, 8, 3, fg, fa);
        fill_rect(px, W, H, cx - 2, cy + 3, 4, 2, fg, fa);
        fill_rect(px, W, H, cx - 1, cy + 5, 2, 1, fg, fa);
    }

    if (p->hovered == POP_HIT_ADD_LIB)
        fill_rrect(px, W, H, l->add_lib.x, l->add_lib.y, l->add_lib.w, l->add_lib.h, 3, white, 28);
    {
        int cx = l->add_lib.x + l->add_lib.w / 2, cy = l->add_lib.y + l->add_lib.h / 2;
        uint32_t fg = p->in_library ? accent : white;
        uint8_t fa = p->in_library ? 255 : 175;
        if (p->in_library) {
            draw_line(px, W, H, cx - 5, cy, cx - 1, cy + 4, fg, fa);
            draw_line(px, W, H, cx - 1, cy + 4, cx + 5, cy - 4, fg, fa);
        } else {
            fill_rect(px, W, H, cx - 5, cy - 1, 11, 2, fg, fa);
            fill_rect(px, W, H, cx - 1, cy - 5, 2, 11, fg, fa);
        }
    }

    // 6. Seek bar + tabular elapsed / remaining labels.
    double dur = a && a->duration > 0.0 ? a->duration : 0.0;
    double pos = a && a->position > 0.0 ? a->position : 0.0;
    if (pos > dur && dur > 0.0) pos = dur;
    double frac = p->dragging == POP_HIT_SEEK ? p->scrub_frac : (dur > 0.0 ? pos / dur : 0.0);
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double shown_pos = dur > 0.0 ? frac * dur : 0.0;

    char el_buf[16], rem_buf[16];
    format_mmss(el_buf, sizeof el_buf, (int)shown_pos, false);
    format_mmss(rem_buf, sizeof rem_buf, (int)(dur - shown_pos), true);
    draw_text_line(p->te, px, W, H, l->elapsed.x, l->elapsed.y + 13, l->elapsed.w, 11, muted, 220, el_buf,
                   false, true);
    draw_text_line(p->te, px, W, H, l->remaining.x, l->remaining.y + 13, l->remaining.w, 11, muted, 220,
                   rem_buf, false, true);

    int track_y = l->seek_bar.y + l->seek_bar.h / 2 - 1;
    int track_h = (p->hovered == POP_HIT_SEEK || p->dragging == POP_HIT_SEEK) ? 4 : 3;
    fill_rrect(px, W, H, l->seek_bar.x, track_y, l->seek_bar.w, track_h, 1, white, 55);
    int fill_w = (int)lround(frac * l->seek_bar.w);
    if (fill_w > 0) fill_rrect(px, W, H, l->seek_bar.x, track_y, fill_w, track_h, 1, accent, 240);
    if (dur > 0.0) {
        int kx = l->seek_bar.x + fill_w - 4;
        fill_rrect(px, W, H, kx, track_y - 3, 8, 8 + (track_h - 3), 4, white, 255);
    }

    // 7. Transport row: Shuffle, Prev, Play/Pause, Next, Repeat.
    bool playing = a && a->playing;
    bool shuf = a && a->shuffle;
    int rep = a ? (int)a->repeat : 0;

    if (p->hovered == POP_HIT_SHUFFLE)
        fill_rrect(px, W, H, l->shuffle.x, l->shuffle.y, l->shuffle.w, l->shuffle.h, 3, white, 28);
    {
        int cx = l->shuffle.x + l->shuffle.w / 2, cy = l->shuffle.y + l->shuffle.h / 2;
        uint32_t fg = shuf ? accent : white;
        uint8_t fa = shuf ? 255 : 175;
        draw_line(px, W, H, cx - 6, cy - 3, cx + 6, cy + 3, fg, fa);
        draw_line(px, W, H, cx - 6, cy + 3, cx + 6, cy - 3, fg, fa);
        if (shuf) fill_rect(px, W, H, cx - 2, cy + 8, 4, 2, accent, 255);
    }

    if (p->hovered == POP_HIT_PREV)
        fill_rrect(px, W, H, l->prev.x, l->prev.y, l->prev.w, l->prev.h, 3, white, 28);
    {
        int cx = l->prev.x + l->prev.w / 2, cy = l->prev.y + l->prev.h / 2;
        fill_rect(px, W, H, cx - 6, cy - 5, 2, 11, white, 225);
        draw_triangle(px, W, H, cx + 2, cy, 6, false, white, 225);
    }

    fill_rrect(px, W, H, l->play.x, l->play.y, l->play.w, l->play.h, 4,
               p->hovered == POP_HIT_PLAY ? white : accent, p->hovered == POP_HIT_PLAY ? 255 : 235);
    {
        int cx = l->play.x + l->play.w / 2, cy = l->play.y + l->play.h / 2;
        uint32_t fg = p->hovered == POP_HIT_PLAY ? ink_bg : white;
        if (playing) {
            fill_rect(px, W, H, cx - 5, cy - 6, 3, 13, fg, 255);
            fill_rect(px, W, H, cx + 2, cy - 6, 3, 13, fg, 255);
        } else {
            draw_triangle(px, W, H, cx + 1, cy, 7, true, fg, 255);
        }
    }

    if (p->hovered == POP_HIT_NEXT)
        fill_rrect(px, W, H, l->next.x, l->next.y, l->next.w, l->next.h, 3, white, 28);
    {
        int cx = l->next.x + l->next.w / 2, cy = l->next.y + l->next.h / 2;
        draw_triangle(px, W, H, cx - 2, cy, 6, true, white, 225);
        fill_rect(px, W, H, cx + 4, cy - 5, 2, 11, white, 225);
    }

    if (p->hovered == POP_HIT_REPEAT)
        fill_rrect(px, W, H, l->repeat.x, l->repeat.y, l->repeat.w, l->repeat.h, 3, white, 28);
    {
        int cx = l->repeat.x + l->repeat.w / 2, cy = l->repeat.y + l->repeat.h / 2;
        uint32_t fg = rep > 0 ? accent : white;
        uint8_t fa = rep > 0 ? 255 : 175;
        stroke_rect(px, W, H, cx - 6, cy - 4, 12, 9, fg, fa);
        if (rep == REPEAT_ONE) fill_rect(px, W, H, cx - 1, cy - 2, 2, 5, fg, 255);
        if (rep > 0) fill_rect(px, W, H, cx - 2, cy + 8, 4, 2, accent, 255);
    }

    // 8. Slim volume row (hairline divider + speaker icon + horizontal slider).
    fill_rect(px, W, H, 14, l->volume_btn.y - 6, W - 28, 1, white, 28);
    double vol = a ? a->volume : 0.5;
    if (vol < 0.0) vol = 0.0;
    if (vol > 1.0) vol = 1.0;

    if (p->hovered == POP_HIT_VOLUME_BTN)
        fill_rrect(px, W, H, l->volume_btn.x, l->volume_btn.y, l->volume_btn.w, l->volume_btn.h, 3, white, 28);
    {
        int cx = l->volume_btn.x + l->volume_btn.w / 2, cy = l->volume_btn.y + l->volume_btn.h / 2;
        uint32_t fg = vol <= 0.001 ? muted : white;
        fill_rect(px, W, H, cx - 6, cy - 2, 4, 5, fg, 220);
        fill_rect(px, W, H, cx - 2, cy - 4, 3, 9, fg, 220);
        if (vol > 0.001) fill_rect(px, W, H, cx + 3, cy - 3, 2, 7, fg, 190);
        if (vol > 0.5) fill_rect(px, W, H, cx + 6, cy - 5, 2, 11, fg, 160);
    }

    int vy = l->volume_slider.y + l->volume_slider.h / 2 - 1;
    fill_rrect(px, W, H, l->volume_slider.x, vy, l->volume_slider.w, 3, 1, white, 52);
    int vfill = (int)lround(vol * l->volume_slider.w);
    if (vfill > 0) fill_rrect(px, W, H, l->volume_slider.x, vy, vfill, 3, 1, white, 225);
    fill_rrect(px, W, H, l->volume_slider.x + vfill - 4, vy - 3, 8, 9, 4, white, 255);

    soft_present(p->soft, p->surface);

    // Record snapshot for change detection.
    COPY(p->last_id, a && a->have_song ? a->current.id : "");
    COPY(p->last_name, title);
    COPY(p->last_artist, artist);
    p->last_playing = playing;
    p->last_shuffle = shuf;
    p->last_repeat = rep;
    p->last_fav = fav;
    p->last_pinned = p->pinned;
    p->last_sec = (int)shown_pos;
    p->last_dur = (int)dur;
    p->last_vol_pct = (int)lround(vol * 100.0);
    p->last_accent = accent;
    p->last_art_serial = im && im->ready ? im->serial : 0;
    p->last_hover = p->hovered;
    p->last_anchor = (a && a->controls) ? a->controls->view.tray_anchor : POPOVER_TOP_RIGHT;
}

static void arm_timer(struct popover *p) {
    if (!p || !p->a || !p->a->ring) return;
    bool want = p->visible && p->a->playing && p->dragging != POP_HIT_SEEK;
    if (want && !p->timer_armed) {
        p->timer_armed = ring_timeout(p->a->ring, 250, POPOVER_TIMER, false);
    } else if (!want && p->timer_armed) {
        ring_unwatch(p->a->ring, POPOVER_TIMER);
        p->timer_armed = false;
    }
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w,
                            uint32_t h) {
    struct popover *p = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    p->width = w ? (int)w : POPOVER_W;
    p->height = h ? (int)h : POPOVER_H;
    p->configured = true;
    if (p->soft && soft_resize(p->soft, (unsigned)p->width, (unsigned)p->height)) {
        render_popover(p);
        arm_timer(p);
    }
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    popover_hide((struct popover *)data);
}

static const struct zwlr_layer_surface_v1_listener layer_listen = {
    .configure = layer_configure,
    .closed = layer_closed,
};

struct popover *popover_open(struct app *a) {
    struct popover *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->a = a;
    p->width = POPOVER_W;
    p->height = POPOVER_H;
    p->saved_volume = 0.7;
    popover_compute_layout(&p->layout, p->width, p->height);
    p->te = text_open(pear_font, (size_t)((uintptr_t)pear_font_end - (uintptr_t)pear_font));
    return p;
}

void popover_set_wayland(struct popover *p, struct wl_compositor *compositor, struct wl_shm *shm) {
    if (!p) return;
    p->compositor = compositor;
    p->shm = shm;
}

void popover_global(struct popover *p, struct wl_registry *r, uint32_t name, const char *type,
                    uint32_t version) {
    if (!p || !type || p->layer_shell) return;
    if (!strcmp(type, zwlr_layer_shell_v1_interface.name)) {
        uint32_t v = version > 4 ? 4 : version;
        p->layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, v);
        p->layer_shell_name = name;
        p->layer_shell_version = v;
    }
}

void popover_global_remove(struct popover *p, uint32_t name) {
    if (!p || !p->layer_shell || p->layer_shell_name != name) return;
    popover_hide(p);
    if (p->layer_shell_version >= 3) zwlr_layer_shell_v1_destroy(p->layer_shell);
    else wl_proxy_destroy((struct wl_proxy *)p->layer_shell);
    p->layer_shell = NULL;
    p->layer_shell_name = 0;
}

bool popover_available(const struct popover *p) {
    return p && p->layer_shell && p->compositor && p->shm;
}

bool popover_visible(const struct popover *p) { return p && p->visible; }
bool popover_pinned(const struct popover *p) { return p && p->pinned; }

void popover_set_pinned(struct popover *p, bool pinned) {
    if (!p || p->pinned == pinned) return;
    p->pinned = pinned;
    if (p->visible) render_popover(p);
}

struct wl_surface *popover_surface(const struct popover *p) {
    return p && p->visible ? p->surface : NULL;
}

static void apply_anchor(struct popover *p) {
    if (!p || !p->layer_surface) return;
    enum popover_anchor anchor = (p->a && p->a->controls)
                                     ? (enum popover_anchor)p->a->controls->view.tray_anchor
                                     : POPOVER_TOP_RIGHT;
    int top = 0, right = 0, bottom = 0, left = 0;
    popover_anchor_margins(anchor, POPOVER_MARGIN, &top, &right, &bottom, &left);
    zwlr_layer_surface_v1_set_anchor(p->layer_surface, popover_anchor_bits(anchor));
    zwlr_layer_surface_v1_set_margin(p->layer_surface, top, right, bottom, left);
}

void popover_show(struct popover *p) {
    if (!p || !p->a) return;
    if (p->visible) return;
    if (!popover_available(p)) {
        // Graceful fallback (e.g. GNOME Mutter without wlr-layer-shell): toggle compact mini-player.
        if (pear_window_hidden(p->a)) pear_window_raise(p->a);
        command(p->a, CMD_MINI);
        return;
    }
    p->soft = soft_open(p->shm);
    if (!p->soft) return;
    p->surface = wl_compositor_create_surface(p->compositor);
    if (!p->surface) {
        soft_close(p->soft);
        p->soft = NULL;
        return;
    }
    p->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        p->layer_shell, p->surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "pear-tray-player");
    if (!p->layer_surface) {
        wl_surface_destroy(p->surface);
        p->surface = NULL;
        soft_close(p->soft);
        p->soft = NULL;
        return;
    }
    zwlr_layer_surface_v1_add_listener(p->layer_surface, &layer_listen, p);
    zwlr_layer_surface_v1_set_size(p->layer_surface, POPOVER_W, POPOVER_H);
    apply_anchor(p);
    zwlr_layer_surface_v1_set_exclusive_zone(p->layer_surface, 0);
    uint32_t kb = p->layer_shell_version >= 4 ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
                                              : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
    zwlr_layer_surface_v1_set_keyboard_interactivity(p->layer_surface, kb);
    wl_surface_commit(p->surface);
    p->visible = true;
    p->configured = false;
    p->dragging = POP_HIT_NONE;
    p->hovered = POP_HIT_NONE;
}

void popover_hide(struct popover *p) {
    if (!p) return;
    if (p->timer_armed && p->a && p->a->ring) {
        ring_unwatch(p->a->ring, POPOVER_TIMER);
        p->timer_armed = false;
    }
    p->visible = false;
    p->configured = false;
    p->dragging = POP_HIT_NONE;
    p->hovered = POP_HIT_NONE;
    if (p->layer_surface) {
        zwlr_layer_surface_v1_destroy(p->layer_surface);
        p->layer_surface = NULL;
    }
    if (p->surface) {
        wl_surface_destroy(p->surface);
        p->surface = NULL;
    }
    if (p->soft) {
        soft_close(p->soft);
        p->soft = NULL;
    }
}

void popover_toggle(struct popover *p) {
    if (!p) return;
    if (p->visible) popover_hide(p);
    else popover_show(p);
}

void popover_update(struct popover *p) {
    if (!p || !p->visible || !p->configured || !p->a) return;
    struct app *a = p->a;
    int anchor = a->controls ? a->controls->view.tray_anchor : POPOVER_TOP_RIGHT;
    if (anchor != p->last_anchor) {
        apply_anchor(p);
        wl_surface_commit(p->surface);
    }
    struct art *im = (a->have_song && a->current.art[0]) ? cover(a, &a->current) : NULL;
    uint64_t serial = im && im->ready ? im->serial : 0;
    bool fav = a->have_song && (a->current.favorite || apple_favorite(a, a->current.id));
    uint32_t accent = a->accent ? abgr_to_xrgb(a->accent) : rgb_u32(0xd9, 0x43, 0x36);
    int sec = (int)(a->position > 0.0 ? a->position : 0.0);
    int dur = (int)(a->duration > 0.0 ? a->duration : 0.0);
    int vol_pct = (int)lround(a->volume * 100.0);
    if (a->have_song && strcmp(p->last_id, a->current.id)) p->in_library = false;

    bool changed = strcmp(p->last_name, a->have_song ? a->current.name : "Not Playing") ||
                   strcmp(p->last_artist, a->have_song ? a->current.artist : "Pear Music") ||
                   p->last_playing != a->playing || p->last_shuffle != a->shuffle ||
                   p->last_repeat != (int)a->repeat || p->last_fav != fav ||
                   p->last_pinned != p->pinned || p->last_sec != sec || p->last_dur != dur ||
                   p->last_vol_pct != vol_pct || p->last_accent != accent ||
                   p->last_art_serial != serial || p->last_hover != p->hovered ||
                   p->last_anchor != anchor;
    if (changed) render_popover(p);
    arm_timer(p);
}

void popover_event(struct popover *p, uint64_t tag, int res) {
    (void)res;
    if (!p || tag != POPOVER_TIMER) return;
    p->timer_armed = false;
    if (p->visible) {
        render_popover(p);
        arm_timer(p);
    }
}

void popover_pointer_enter(struct popover *p, int x, int y) {
    if (!p || !p->visible) return;
    p->pointer_x = x;
    p->pointer_y = y;
    enum popover_hit h = popover_hit_test(&p->layout, x, y);
    if (h != p->hovered) {
        p->hovered = h;
        render_popover(p);
    }
}

void popover_pointer_motion(struct popover *p, int x, int y) {
    if (!p || !p->visible) return;
    p->pointer_x = x;
    p->pointer_y = y;
    if (p->dragging == POP_HIT_SEEK) {
        p->scrub_frac = popover_slider_fraction(&p->layout.seek_bar, x);
        render_popover(p);
        return;
    }
    if (p->dragging == POP_HIT_VOLUME_SLIDER) {
        double vol = popover_slider_fraction(&p->layout.volume_slider, x);
        player_action(p->a, VOLUME, vol);
        render_popover(p);
        return;
    }
    enum popover_hit h = popover_hit_test(&p->layout, x, y);
    if (h != p->hovered) {
        p->hovered = h;
        render_popover(p);
    }
}

void popover_pointer_leave(struct popover *p) {
    if (!p || !p->visible) return;
    if (p->hovered != POP_HIT_NONE) {
        p->hovered = POP_HIT_NONE;
        render_popover(p);
    }
}

void popover_pointer_button(struct popover *p, uint32_t button, bool pressed) {
    if (!p || !p->visible || !p->a || button != BTN_LEFT) return;
    struct app *a = p->a;
    if (pressed) {
        enum popover_hit h = popover_hit_test(&p->layout, p->pointer_x, p->pointer_y);
        if (h == POP_HIT_SEEK && a->duration > 0.0) {
            p->dragging = POP_HIT_SEEK;
            p->scrub_frac = popover_slider_fraction(&p->layout.seek_bar, p->pointer_x);
            render_popover(p);
            return;
        }
        if (h == POP_HIT_VOLUME_SLIDER) {
            p->dragging = POP_HIT_VOLUME_SLIDER;
            player_action(a, VOLUME, popover_slider_fraction(&p->layout.volume_slider, p->pointer_x));
            render_popover(p);
            return;
        }
        p->dragging = h;
        return;
    }

    // Button released.
    enum popover_hit started = p->dragging;
    p->dragging = POP_HIT_NONE;
    if (started == POP_HIT_SEEK) {
        if (a->duration > 0.0) player_action(a, SEEK, p->scrub_frac);
        render_popover(p);
        arm_timer(p);
        return;
    }
    if (started == POP_HIT_VOLUME_SLIDER) {
        render_popover(p);
        return;
    }
    enum popover_hit released = popover_hit_test(&p->layout, p->pointer_x, p->pointer_y);
    if (started != released || released == POP_HIT_NONE) return;

    switch (released) {
    case POP_HIT_PIN:
        p->pinned = !p->pinned;
        render_popover(p);
        break;
    case POP_HIT_OPEN_MAIN:
        pear_window_raise(a);
        if (!p->pinned) popover_hide(p);
        break;
    case POP_HIT_CLOSE:
        popover_hide(p);
        break;
    case POP_HIT_LOVE:
        if (a->have_song) heart(a, &a->current);
        render_popover(p);
        break;
    case POP_HIT_ADD_LIB:
        if (a->have_song && song_id(a->current.id) && firefox_save(a->ff, a->current.id, a->current.video))
            p->in_library = true;
        render_popover(p);
        break;
    case POP_HIT_SHUFFLE:
        player_action(a, SHUFFLE, 0);
        render_popover(p);
        break;
    case POP_HIT_PREV:
        player_action(a, PREV, 0);
        render_popover(p);
        break;
    case POP_HIT_PLAY:
        player_action(a, PLAY, 0);
        render_popover(p);
        arm_timer(p);
        break;
    case POP_HIT_NEXT:
        player_action(a, NEXT, 0);
        render_popover(p);
        break;
    case POP_HIT_REPEAT:
        player_action(a, REPEAT, 0);
        render_popover(p);
        break;
    case POP_HIT_VOLUME_BTN:
        if (a->volume > 0.001) {
            p->saved_volume = a->volume;
            player_action(a, VOLUME, 0.0);
        } else {
            player_action(a, VOLUME, p->saved_volume > 0.05 ? p->saved_volume : 0.7);
        }
        render_popover(p);
        break;
    default:
        break;
    }
}

void popover_pointer_scroll(struct popover *p, double dy) {
    if (!p || !p->visible || !p->a || dy == 0.0) return;
    double step = dy < 0.0 ? 0.04 : -0.04;
    double nv = p->a->volume + step;
    if (nv < 0.0) nv = 0.0;
    if (nv > 1.0) nv = 1.0;
    player_action(p->a, VOLUME, nv);
    render_popover(p);
}

void popover_keyboard_leave(struct popover *p) {
    if (!p || !p->visible || p->pinned) return;
    popover_hide(p);
}

void popover_key(struct popover *p, xkb_keysym_t sym) {
    if (!p || !p->visible) return;
    if (sym == XKB_KEY_Escape) {
        if (!p->pinned) popover_hide(p);
    } else if (sym == XKB_KEY_space) {
        player_action(p->a, PLAY, 0);
        render_popover(p);
    }
}

void popover_close(struct popover *p) {
    if (!p) return;
    popover_hide(p);
    if (p->layer_shell) {
        if (p->layer_shell_version >= 3) zwlr_layer_shell_v1_destroy(p->layer_shell);
        else wl_proxy_destroy((struct wl_proxy *)p->layer_shell);
        p->layer_shell = NULL;
    }
    if (p->te) {
        text_close(p->te);
        p->te = NULL;
    }
    free(p);
}
