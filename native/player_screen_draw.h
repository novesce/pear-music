// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c. The in-window fallback and independent Wayland surface
// use the same drawing, including the empty state and all five hit targets.
#include "player_screen.h"

static void screen_draw(struct app *a, const struct player_layout *l) {
    const uint32_t ink = 0xffffffff, muted = RGBA(255, 255, 255, 178);
    int x = l->x, w = l->w, u = l->unit, y = l->bar;
    const struct art *im = a->have_song ? cover(a, &a->current) : NULL;
    uint32_t accent = im ? cover_accent(im, false) : 0;
    if (!accent) accent = RGBA(180, 234, 153, 255);
    // A soft wash of the cover's dominant colour fades to graphite.
    for (unsigned row = 0; row < a->height; row++) {
        unsigned k = 48 - 44 * row / a->height;
        uint32_t bg = RGBA(12 + (accent & 255) * k / 256, 13 + (accent >> 8 & 255) * k / 256,
                           16 + (accent >> 16 & 255) * k / 256, 255);
        fill_rect(a, 0, row, a->width, row + 1, bg);
    }
    if (l->art) {
        tile(a, l->ax, l->ay, l->art, l->art, u / 3, 0, im ? im->pixels : a->ui->logo, im ? COVER : 256, 0);
        if (im) ring(a, l->ax, l->ay, l->art, l->art, u / 3, 1, RGBA(255, 255, 255, 35));
    }
    int title = clamp(u, 15, 64), label = clamp(u / 3, 10, 20);
    box(a, x, y - 3 * u - label, u, 3, 1, accent);
    text(a, x, y - 3 * u + 5, w, label, accent,
         !a->have_song ? "PEAR MUSIC" : a->playing ? "NOW PLAYING" : "PAUSED", true);
    text(a, x, y - 17 * u / 10, w, title, ink, a->have_song ? a->current.name : "No song playing", true);
    text(a, x, y - u, w, clamp(u / 2, 12, 35), muted,
         a->have_song ? a->current.artist : "Choose a song in Pear Music", false);
    if (a->have_song) text(a, x, y - u / 2, w, label, muted, a->current.album, false);
    box(a, x, y, w, 4, 2, RGBA(255, 255, 255, 48));
    if (a->duration > 0 && a->have_song) {
        double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
        int played = (int)lround(fmin(1, fmax(0, shown / a->duration)) * w);
        box(a, x, y, played, 4, 2, accent);
        knob(a, x + played, y + 2, 10, ink);
        char left[16], right[16];
        stamp(left, shown);
        stamp(right, a->duration);
        text_tab(a, x, y + label + 10, 6 * label, label, muted, left, false);
        text_tab(a, x + w - (int)strlen(right) * label * 3 / 5, y + label + 10, 6 * label, label,
                 muted, right, false);
    }
    for (int i = 0; i < 4; i++) {
        struct hit b = l->buttons[i];
        int cx = b.x + b.w / 2, cy = b.y + b.h / 2;
        enum icon_id glyph = i == 0 ? ICON_CLOSE : i == 1 ? ICON_PREVIOUS : i == 3 ? ICON_NEXT
                                                    : a->playing ? ICON_PAUSE : ICON_PLAY;
        if (i == 2) knob(a, cx, cy, b.h, ink);
        if (!i) knob(a, cx, cy, 40, RGBA(255, 255, 255, 20));
        icon(a, cx, cy, i ? clamp(u * 3 / 5, 16, 42) : 20, glyph,
             i == 2 ? RGBA(14, 16, 18, 255) : ink);
    }
}

// Borrow just the raster target between main frames. No second copy of the
// library, art cache or font engine, and no changes to the main hit map.
void screen_render(struct app *a, struct player_layout *l, uint32_t *dst, int w, int h, int scale) {
    unsigned ow = a->width, oh = a->height, os = a->scale;
    uint32_t *overlay = a->overlay;
    a->width = w * scale;
    a->height = h * scale;
    a->scale = scale;
    a->overlay = dst;
    *l = player_layout(ui_coord(a, w), ui_coord(a, h));
    l->zoom = zoom(a);
    screen_draw(a, l);
    ops_flush(a);
    // Pear paints RGBA. wl_shm guarantees XRGB8888.
    for (size_t i = 0; i < (size_t)a->width * a->height; i++) {
        uint32_t v = dst[i];
        dst[i] = (v & 0xff00ff00u) | (v & 255) << 16 | (v >> 16 & 255);
    }
    a->overlay = overlay;
    a->width = ow;
    a->height = oh;
    a->scale = os;
}
