// SPDX-License-Identifier: GPL-3.0-only
// Drawing of the lyrics editor, included in ui.c for its primitives. Its
// behaviour is in lyric_timeline.c. The sheet frame, title and hint come
// from sheet(); this fills the space under them.
#pragma once
#include "lyric_timeline.h"

enum { TIMELINE_ROW = 30, TIMELINE_HEAD = 96, TIMELINE_TOOLS = 48, TIMELINE_FOOT = 108 };
static int lyric_timeline_height(struct app *a, int height) {
    int fixed = TIMELINE_HEAD + TIMELINE_TOOLS + TIMELINE_FOOT;
    int rows = clamp(lyrics_count(a), 3, 12);
    return clamp(height - 48, fixed + TIMELINE_ROW, fixed + rows * TIMELINE_ROW);
}
static void lyric_clock_text(char out[16], double s) {
    int ms = (int)lround(fmax(0, fmin(s, 600000)) * 1000);
    snprintf(out, 16, "%d:%02d.%03d", ms / 60000, ms / 1000 % 60, ms % 1000);
}
static uint32_t lyric_accent(struct app *a, int alpha) { return (LIME & 0xffffffu) | (uint32_t)alpha << 24; }
// Buttons along the top: tap sync, play, the chosen line to the playhead,
// zoom and saving.
static void lyric_timeline_tools(struct app *a, int x, int y, int w) {
    const struct lyric_timeline *t = lyric_timeline();
    bool compact = w < 432;
    int tap = compact ? 86 : 118;
    pill(a, x, y, tap, t->tapping ? (compact ? "Stop" : "Stop tap sync") : "Tap sync", LYRIC_TOOL, TIMELINE_TAP);
    if (t->tapping) ring(a, x, y, tap, 34, 3, 2, LIME);
    tool(a, x + tap + 21, y + 17, a->playing ? ICON_PAUSE : ICON_PLAY, WHITE, LYRIC_TOOL, TIMELINE_PLAY);
    if (compact) {
        tool(a, x + tap + 60, y + 17, ICON_TIMER, LIME, LYRIC_TOOL, TIMELINE_TO_PLAYHEAD);
        pill(a, x + w - 98, y, 98, "Save LRC…", LYRIC_TOOL, TIMELINE_SAVE);
        return;
    }
    pill(a, x + tap + 42, y, 138, t->tapping ? "Stamp next line" : "Line to playhead",
         LYRIC_TOOL, TIMELINE_TO_PLAYHEAD);
    pill(a, x + w - 124, y, 124, "Save LRC as…", LYRIC_TOOL, TIMELINE_SAVE);
    if (w >= 520) {
        int zx = x + w - 188;
        feedback(a, LYRIC_TOOL, TIMELINE_ZOOM_OUT, zx - 16, y + 1, 32, 32, 16);
        box(a, zx - 6, y + 16, 12, 2, 1, GRAY);
        reg(a, zx - 16, y + 1, 32, 32, LYRIC_TOOL, TIMELINE_ZOOM_OUT);
        tool(a, zx + 36, y + 17, ICON_PLUS, GRAY, LYRIC_TOOL, TIMELINE_ZOOM_IN);
    }
}
// The lines around the one being worked on, with their times. A click
// picks a line and plays from just before it.
static void lyric_timeline_rows(struct app *a, int x, int y, int w, int h, double now) {
    const struct lyric_timeline *t = lyric_timeline();
    int n = lyrics_count(a), row = TIMELINE_ROW, shown = h / row;
    if (shown < 1) return;
    int focus = t->tapping ? t->next : t->selected;
    struct controls *c = a->controls;
    if (c->cursor != focus) {
        c->cursor = focus;
        c->top = clamp(focus - shown / 2, 0, n > shown ? n - shown : 0);
    }
    int offset = sheet_offset(a, n, shown, row);
    a->ui->clip_top = y;
    a->ui->clip_bottom = y + shown * row;
    int playing = -1;
    for (int i = 0; i < n && lyrics_time(a, i) >= 0 && lyrics_time(a, i) <= now; i++) playing = i;
    for (int i = offset / row; i < n && i * row < offset + shown * row; i++) {
        int top = y + i * row - offset;
        bool chosen = i == t->selected, next = t->tapping && i == t->next;
        if (next || (!t->tapping && chosen)) highlight(a, x, top, w, row - 2, 3, PAINT(TEXT_INK, 22));
        feedback(a, LYRIC_TOOL, i, x, top, w, row - 2, 3);
        if (next) box(a, x, top + 4, 3, row - 10, 1, LIME);
        char at[16] = "";
        if (lyrics_time(a, i) >= 0) lyric_clock_text(at, t->drag == i ? t->drag_to : lyrics_time(a, i));
        text(a, x + 12, top + 19, 74, 12, next ? LIME : GRAY, *at ? at : "–", false);
        const char *words = lyrics_text(a, i);
        bool sung = i == playing;
        text(a, x + 90, top + 19, w - 100, 14, *words ? (sung ? WHITE : GRAY) : GRAY, *words ? words : "Break", sung);
        reg(a, x, top, w, row - 2, LYRIC_TOOL, i);
    }
    if (n > shown) box(a, x + w - 3, y + offset * shown / n, 3, row * shown * shown / n, 1, GRAY);
    a->ui->clip_top = a->ui->clip_bottom = 0;
}
// The strip: a window of the song with each line as a block from its start
// to its end, the playhead, and under it the whole song.
static void lyric_timeline_strip(struct app *a, int x, int y, int w, double now) {
    struct lyric_timeline *t = lyric_timeline();
    int n = lyrics_count(a), sh = 52;
    t->strip_x = x;
    t->strip_w = w;
    double left = lyric_timeline_left(a, now), span = t->span / 1000.0;
    box(a, x, y, w, sh, 6, PAINT(TEXT_INK, 14));
    ring(a, x, y, w, sh, 6, 1, RULE_SOFT);
    // A tick each second, a label every five (ten when zoomed out).
    int every = span > 30 ? 10 : 5;
    for (int s = (int)ceil(left); s <= left + span; s++) {
        int tx = lyric_timeline_x(t, s);
        bool major = s % every == 0;
        box(a, tx, y + 1, 1, major ? 9 : 5, 0, EDGE);
        if (major && tx + 40 < x + w) {
            char label[16];
            snprintf(label, sizeof label, "%d:%02d", s / 60, s % 60);
            text(a, tx + 4, y + 11, 44, 10, GRAY, label, false);
        }
    }
    for (int i = 0; i < n; i++) {
        double start = lyrics_time(a, i);
        if (start < 0) continue;
        double length = lyric_timeline_end(a, i) - start;
        bool dragged = i == t->drag && t->moved;
        if (dragged) start = t->drag_to;
        if (start + length < left || start > left + span) continue;
        int x0 = clamp(lyric_timeline_x(t, start), x, x + w - 3);
        int x1 = clamp(lyric_timeline_x(t, start + length) - 2, x0 + 3, x + w);
        bool chosen = i == t->selected, next = t->tapping && i == t->next;
        const char *words = lyrics_text(a, i);
        uint32_t fill = chosen || dragged ? lyric_accent(a, 215) : *words ? PAINT(TEXT_INK, 40) : PAINT(TEXT_INK, 16);
        box(a, x0, y + 16, x1 - x0, 30, 4, fill);
        if (next) ring(a, x0, y + 16, x1 - x0, 30, 4, 2, LIME);
        if (x1 - x0 > 18)
            text(a, x0 + 6, y + 35, x1 - x0 - 10, 12, chosen || dragged ? DARK : WHITE, *words ? words : "Break", false);
        reg(a, x0, y + 16, x1 - x0, 30, LYRIC_BLOCK, i);
        if (dragged) {
            char at[16];
            lyric_clock_text(at, start);
            text(a, clamp(x0, x, x + w - 80), y - 6, 80, 12, LIME, at, true);
        }
    }
    if (now >= left && now <= left + span) {
        int px = lyric_timeline_x(t, now);
        box(a, px - 1, y + 2, 2, sh - 4, 1, LIME);
        box(a, px - 4, y, 8, 4, 2, LIME);
    }
    // The whole song: where every line starts and where the strip is.
    int oy = y + sh + 10;
    double length = a->duration > 0 ? a->duration : fmax(lyric_timeline_end(a, n - 1), left + span);
    box(a, x, oy, w, 6, 3, PAINT(TEXT_INK, 20));
    if (length > 0) {
        int ww = clamp((int)lround(fmin(span / length, 1) * w), 6, w);
        int wx = clamp((int)lround(fmin(left / length, 1) * w), 0, w - ww);
        box(a, x + wx, oy, ww, 6, 3, PAINT(TEXT_INK, 60));
        for (int i = 0; i < n; i++) {
            double at = lyrics_time(a, i);
            if (at >= 0 && at <= length) box(a, x + (int)lround(at / length * w), oy, 1, 6, 0, GRAY);
        }
        box(a, x + (int)lround(fmin(now / length, 1) * w) - 1, oy - 2, 2, 10, 1, LIME);
    }
    if (a->duration > 0) reg(a, x, oy - 5, w, 16, SEEK, 0);
}
static void lyric_timeline_draw(struct app *a, int x, int y, int w, int h) {
    int pad = 24, iw = w - 2 * pad;
    x += pad;
    if (!lyric_timeline_sync(a)) {
        text(a, x, y + 30, iw, 16, WHITE, "No lyrics for this song", true);
        text(a, x, y + 54, iw, 13, GRAY, "Load an LRC file or find timed lyrics first.", false);
        pill(a, x, y + 72, 126, "Find lyrics", OPEN_PANEL, LYRIC_MENU);
        return;
    }
    double now = a->seekbar.dragging ? a->seekbar.scrub * a->duration : lyric_timeline_now(a);
    if (iw > 540) {
        char at[16];
        lyric_clock_text(at, now);
        text(a, x + iw - 90, y - 14, 90, 13, LIME, at, true);
    }
    lyric_timeline_tools(a, x, y + 2, iw);
    int strip = y + h - TIMELINE_FOOT + 22;
    lyric_timeline_rows(a, x, y + TIMELINE_TOOLS, iw, h - TIMELINE_TOOLS - TIMELINE_FOOT, now);
    lyric_timeline_strip(a, x, strip, iw, now);
    // The playhead moves between the player's reports.
    if (a->playing && a->motion) a->motion->next = true;
}
