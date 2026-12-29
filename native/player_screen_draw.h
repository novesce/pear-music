// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c. The in-window fallback and independent Wayland surface
// use the same drawing, including the empty state and all hit targets.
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

// One opaque job for the backdrop, including the sleeve-free LP fallback.
// A submission per scanline would flush the queue on large displays.
struct player_paper {
    uint32_t *dst, top, bottom, glow;
    int width, height, cx, cy, radius;
    bool record;
};
_Static_assert(sizeof(struct player_paper) <= OP_CTX, "player backdrop too large");

static void player_rows(void *ctx, int from, int to) {
    const struct player_paper *p = ctx;
    float r = p->radius;
    float scale = 1.f / (p->width * .6f + r);
    for (int y = from; y < to; y++) {
        uint32_t *row = p->dst + (size_t)y * p->width;
        uint32_t base = glass_mix(p->top, p->bottom, y * 256 / p->height);
        float dy = y - p->cy + .5f;
        float falloff = 1 - dy * dy * scale * scale * 2;
        for (int x = 0; x < p->width; x++) {
            float dx = (x - p->cx + .5f) * scale;
            float t = fmaxf(0, falloff - dx * dx);
            row[x] = glass_mix(base, p->glow, (unsigned)(t * t * 256));
        }
        if (!p->record || fabsf(dy) >= r + 1) continue;
        // Fixed studio reflections. Only the missing-art disc needs grooves.
        int start = clamp(p->cx - p->radius - 1, 0, p->width);
        int end = clamp(p->cx + p->radius + 1, start, p->width);
        for (int x = start; x < end; x++) {
            float dx = x - p->cx + .5f, d2 = dx * dx + dy * dy;
            if (d2 > (r + 1) * (r + 1)) continue;
            float d = sqrtf(d2);
            float ray = fabsf(.56f * dx + .83f * dy) / fmaxf(1, d);
            float cone = fmaxf(0, 1 - 2.7f * ray);
            int band = (int)(d * 55 / r);
            int shine = (int)(cone * cone * 65 + ray * ray * 14);
            int v = 15 + (band & 1) * 5 + shine;
            if (d < .4f * r || d > .96f * r || band % 8 == 0) v = 10 + shine / 2;
            if (fabsf(d - .37f * r) < 1 || d > r - 1.5f) v += 40;
            uint32_t disc = RGBA(v, v + 2, v + 6, 255);
            row[x] = glass_mix(row[x], disc, (unsigned)(256 * fminf(1, r + 1 - d)));
        }
    }
}

// Shine follows the same lighting controls as the main compositor. Work
// only on the capsule and its penumbra, including on a detached shm surface.
struct player_edge {
    uint32_t *dst;
    int pitch, x0, x1, top;
    float left, right, cy, radius, scale, light_x, light_y, rim, gain, shadow;
};
_Static_assert(sizeof(struct player_edge) <= OP_CTX, "player lighting too large");

static void player_edge_rows(void *ctx, int from, int to) {
    const struct player_edge *j = ctx;
    for (int y = j->top + from; y < j->top + to; ++y) {
        uint32_t *row = j->dst + (size_t)y * j->pitch;
        float dy = y + .5f - j->cy;
        for (int x = j->x0; x < j->x1; ++x) {
            float dx = x + .5f - fminf(j->right, fmaxf(j->left, x + .5f));
            float dist = sqrtf(dx * dx + dy * dy);
            float inset = (j->radius - dist) / j->scale;
            if (inset < 0) {
                float t = fmaxf(0, 1 + inset / 12);
                float shadow = j->shadow * t * t * (1 + dy / dist);
                over(row + x, 0xff000000u, clamp((int)shadow, 0, 255));
            } else if (inset < 10) {
                float dot = (dx * j->light_x + dy * j->light_y) / fmaxf(1, dist);
                float t = 1 - inset * .1f;
                float glint = fmaxf(0, 1 - inset / j->rim);
                float light = (10 + 42 * dot * dot) * t * t + glint * 105;
                over(row + x, 0xffffffffu, clamp((int)(light * j->gain), 0, 255));
            }
        }
    }
}

static void player_lighting(struct app *a, int left, int top, int width, int height) {
    struct glass_optics o;
    preferences_glass_optics(a, &o);
    int x0 = pixels(a, left), x1 = pixels(a, left + width);
    int y0 = pixels(a, top), y1 = pixels(a, top + height);
    float radius = (y1 - y0) * .5f;
    int pad = pixels(a, 12);
    float strength = a->intensity * .01f;
    struct player_edge edge = {
        a->overlay, (int)a->width, clamp(x0 - pad, 0, a->width), clamp(x1 + pad, 0, a->width),
        clamp(y0 - pad, 0, a->height), x0 + radius, x1 - radius, y0 + radius, radius,
        a->scale * zoom(a) * .01f, o.key_x, o.key_y, o.rim_width * 1.5f,
        strength * o.specular, strength * o.shadow * 70
    };
    record_rect(a, player_edge_rows, &edge, sizeof edge, edge.top,
                y1 + pad - edge.top, edge.x0, edge.x1);
}

static void player_transport(struct app *a, const struct player_layout *l, const struct screen_window *win,
                             uint32_t ink, uint32_t accent) {
    int u = l->unit, cy = l->cy;
    const struct hit *b = l->buttons;
    int radius = b[PS_PLAY].w / 2 + clamp(u / 6, 3, 12);
    int left = b[PS_SHUFFLE].x - (radius - b[PS_SHUFFLE].w / 2);
    int top = cy - radius, width = (l->x + l->w / 2 - left) * 2, height = radius * 2;
    bool light = a->controls->theme.light;
    bool glass = a->glass && a->intensity && !CONTRAST;
    uint32_t fill = light ? RGBA(255, 255, 255, glass ? 125 : 255)
                          : glass ? RGBA(255, 255, 255, 25) : RGBA(46, 48, 52, 255);
    if (glass) glass_refract_overlay(a, left, top, width, height, radius);
    box(a, left, top, width, height, radius, fill);
    ring(a, left, top, width, height, radius, 1, PAINT(TEXT_INK, CONTRAST ? 140 : 42));
    if (glass) player_lighting(a, left, top, width, height);
    const enum icon_id glyph[PS_TARGETS] = {
        [PS_CLOSE] = ICON_CLOSE, [PS_SHUFFLE] = ICON_SHUFFLE, [PS_PREV] = ICON_PREVIOUS,
        [PS_PLAY] = a->playing ? ICON_PAUSE : ICON_PLAY, [PS_NEXT] = ICON_NEXT, [PS_REPEAT] = ICON_REPEAT
    };
    for (int i = 0; i < PS_TARGETS; i++) {
        if (i == PS_SEEK || i == PS_VOLUME) continue;
        struct hit key = b[i];
        int x = key.x + key.w / 2, y = key.y + key.h / 2;
        bool active = (i == PS_SHUFFLE && a->shuffle) || (i == PS_REPEAT && a->repeat != REPEAT_OFF);
        bool mode = i == PS_SHUFFLE || i == PS_REPEAT;
        int size = i == PS_CLOSE ? 18 : clamp(key.w * (mode ? 36 : 48) / 100, 12, 40);
        float press;
        if (win) {
            press = win->pressed == key.action;
            if (press || win->hot == key.action)
                knob(a, x, y, key.w, PAINT(TEXT_INK, press ? 48 : 24));
        } else {
            press = feedback(a, key.action, 0, key.x, key.y, key.w, key.h, key.w / 2);
        }
        int shrink = (int)lroundf(press * 2);
        uint32_t color = active ? accent : ink;
        if (i == PS_PLAY) {
            knob(a, x, y, key.w - 2 * shrink, ink);
            color = on_accent(ink);
        } else if (i == PS_CLOSE) {
            box(a, x - 17 + shrink, y - 17 + shrink, 34 - 2 * shrink, 34 - 2 * shrink, 17 - shrink, PAINT(TEXT_INK, 24));
        }
        icon(a, x, y, size - shrink, glyph[i], color);
        if (i == PS_REPEAT && a->repeat == REPEAT_ONE) {
            knob(a, x + size / 2, y - size / 2, 14, accent);
            text_tab(a, x + size / 2 - 3, y - size / 2 + 4, 9, 10, on_accent(accent), "1", true);
        }
        if (active) box(a, x - 2, y + size / 2 + 2, 4, 4, 2, accent);
    }
}

static void screen_draw(struct app *a, const struct player_layout *l, bool lyrics,
                        const struct screen_window *win) {
    int x = l->x, w = l->w, u = l->unit, y = l->bar;
    bool light = a->controls->theme.light;
    const struct art *im = a->have_song ? cover(a, &a->current) : NULL;
    bool verse = lyrics && a->have_song && l->art >= 150 && lyrics_count(a) && lyrics_mode(a) != LYRIC_STATIC;
    uint32_t ink = WHITE, muted = PAINT(TEXT_INK, CONTRAST ? 235 : 185);
    uint32_t tone = im ? cover_accent(im, light) : 0;
    if (!tone) tone = a->accent;
    uint32_t accent = CONTRAST ? ink : glass_mix(tone, ink, light ? 100 : 65);
    uint32_t top = light ? RGBA(250, 249, 247, 255) : RGBA(26, 27, 34, 255);
    uint32_t bottom = light ? RGBA(225, 229, 235, 255) : RGBA(9, 10, 14, 255);
    int cx = l->ax + l->art / 2, cy = l->ay + l->art / 2;
    struct player_paper paper = {
        a->overlay, top, bottom, glass_mix(top, tone, CONTRAST ? 0 : light ? 46 : 56),
        a->width, a->height, pixels(a, cx), pixels(a, cy), pixels(a, l->art / 2),
        !verse && !im && l->art >= 8
    };
    record(a, player_rows, &paper, sizeof paper, 0, a->height);
    if (verse) {
        screen_verse(a, l, ink, muted);
    } else if (im && l->art) {
        int r = u / 3;
        for (int i = 4; i > 0; --i) {
            int pad = i * u / 14;
            box(a, l->ax - pad, l->ay, l->art + 2 * pad, l->art + 2 * pad,
                r + pad, RGBA(0, 0, 0, 13));
        }
        tile(a, l->ax, l->ay, l->art, l->art, r, 0, im->pixels, COVER, 0);
        ring(a, l->ax, l->ay, l->art, l->art, r, 1, RGBA(255, 255, 255, 46));
    } else if (paper.record) {
        int r = l->art / 6;
        box(a, cx - r, cy - r, 2 * r, 2 * r, r, tone);
        icon(a, cx, cy, r, ICON_PEAR, on_accent(tone));
    }

    int label = clamp(u / 3, 11, 20), small = clamp(u / 4, 10, 16);
    int status = y - 3 * u;
    const int levels[] = {5, 9, 14, 7, 11};
    int line = clamp(label / 6, 1, 4);
    for (unsigned i = 0; i < LEN(levels); ++i) {
        int h = levels[i] * label / 14;
        box(a, x + 2 * i * line, status - (label + h) / 2, line, h, line / 2, accent);
    }
    text(a, x + 10 * line + 6, status, w - 10 * line - 6, label, ink,
         !a->have_song ? "Pear Music" : a->playing ? "Now Playing" : "Paused", true);
    text(a, x, y - 19 * u / 10, w, clamp(u * 9 / 10, 15, 64), ink,
         a->have_song ? a->current.name : "Nothing playing", true);
    text(a, x, y - 12 * u / 10, w, clamp(u / 2, 12, 35), muted,
         a->have_song ? a->current.artist : "Choose a song in your library", false);
    if (a->have_song) text(a, x, y - 6 * u / 10, w, label, muted, a->current.album, false);
    int track = u >= 36 ? 6 : 4;
    uint32_t rail = PAINT(TEXT_INK, CONTRAST ? 118 : 54);
    box(a, x, y - track / 2, w, track, track / 2, rail);
    if (a->duration > 0 && a->have_song) {
        double shown = seekbar_shown(&a->seekbar, a->position, a->duration, seekbar_now());
        int played = (int)lround(fmin(1, fmax(0, shown / a->duration)) * w);
        if (played) box(a, x, y - track / 2, played, track, track / 2, accent);
        knob(a, x + played, y, track + 6, ink);
        char left[16], right[16];
        stamp(left, shown);
        stamp(right, a->duration);
        int baseline = y + small + clamp(u / 6, 3, 9);
        text_tab(a, x, baseline, w / 2, small, muted, left, false);
        text_tab(a, x + w - label_width(a, right, small, false), baseline, w / 2, small, muted,
                 right, false);
    }

    player_transport(a, l, win, ink, accent);
    struct hit v = l->buttons[PS_VOLUME];
    int vy = v.y + v.h / 2, filled = (int)lround(fmin(1, fmax(0, a->volume)) * v.w);
    int speaker = clamp(u / 3, 14, 22);
    icon(a, v.x - speaker, vy, speaker, a->volume ? ICON_VOLUME : ICON_MUTED, muted);
    box(a, v.x, vy - 2, v.w, 4, 2, rail);
    if (filled) box(a, v.x, vy - 2, filled, 4, 2, muted);
    knob(a, v.x + filled, vy, 10, ink);
    char value[16];
    snprintf(value, sizeof value, "%d%%", (int)lround(a->volume * 100));
    text_tab(a, v.x + v.w + 12, vy + small / 3, 4 * small, small, muted, value, false);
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
    screen_draw(a, l, a->screen && a->screen->window.lyrics, a->screen ? &a->screen->window : NULL);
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
