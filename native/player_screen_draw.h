// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c. The in-window fallback and independent Wayland surface
// use the same drawing, including the empty state and all five hit targets.
#include "player_screen.h"

// The secondary surface shares text shaping but never mutates the library's
// lyric layout or scroll position. Only the active cue needs multiline layout.
static void screen_verse(struct app *a, const struct player_layout *l, uint32_t ink, uint32_t muted) {
    int cue = lyrics_current(a);
    int x = l->ax, width = l->art, mid = l->ay + width / 2;
    int size = clamp(width / 12, 14, 54), step = size * 5 / 4;
    int small = clamp(size * 2 / 3, 12, 34);
    const char *line = lyrics_text(a, cue);
    unsigned char breaks[LINE_BREAKS];
    size_t n = strlen(line), start[4] = {0};
    int rows = 0;
    if (n < sizeof breaks) {
        text_breaks(a->ui->te, line, n, breaks);
        while (rows < 3 && start[rows] < n) {
            size_t off = start[rows];
            size_t len = text_fit(a->ui->te, line + off, n - off, breaks + off, width, size, true);
            if (!len) break;
            start[++rows] = off + len;
            while (start[rows] < n && line[start[rows]] == ' ') start[rows]++;
        }
    }
    if (!rows) rows = 1;
    int y = mid + size / 3 - (rows - 1) * step / 2;
    text(a, x, y - step - small / 2, width, small, muted, lyrics_text(a, cue - 1), false);
    for (int i = 0; i < rows; i++, y += step) {
        char buf[LINE_BREAKS];
        const char *part = line + start[i];
        if (i + 1 < rows) {
            size_t len = start[i + 1] - start[i];
            while (len && part[len - 1] == ' ') len--;
            memcpy(buf, part, len);
            buf[len] = 0;
            part = buf;
        }
        text(a, x, y, width, size, ink, part, true);
    }
    const char *translation = translated_line(a, cue);
    if (translation && *translation && width >= 8 * step) {
        text(a, x, y, width, small, ink, translation, false);
        y += step;
    }
    text(a, x, y + small / 2, width, small, muted, lyrics_text(a, cue + 1), false);
}

static void screen_draw(struct app *a, const struct player_layout *l, bool lyrics) {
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
    if (lyrics && a->have_song && l->art >= 150 && lyrics_count(a) && lyrics_mode(a) != LYRIC_STATIC) {
        screen_verse(a, l, ink, muted);
    } else if (l->art) {
        if (im) {
            tile(a, l->ax, l->ay, l->art, l->art, u / 3, 0, im->pixels, COVER, 0);
            ring(a, l->ax, l->ay, l->art, l->art, u / 3, 1, RGBA(255, 255, 255, 35));
        } else {
            icon(a, l->ax + l->art / 2, l->ay + l->art / 2, l->art * 3 / 4, ICON_PEAR, ink);
        }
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
    screen_draw(a, l, a->screen && a->screen->window.lyrics);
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
