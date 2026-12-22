// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c. Widgets read the live lists, never a second queue.
#include "widget_board.h"
#include "queue.h"

static void widget_link(struct app *a, int x, int y, int w, int h, enum icon_id glyph, const char *label,
                        enum action op, int arg, bool active) {
    box(a, x, y, w, h, 8, active ? PAINT(TEXT_INK, 38) : FAINT);
    feedback(a, op, arg, x, y, w, h, 8);
    icon(a, x + 20, y + h / 2, 16, glyph, LIME);
    text(a, x + 37, y + h / 2 + 5, w - 44, 13, WHITE, label, true);
    reg(a, x, y, w, h, op, arg);
}
static void widget_tools(struct app *a, int x, int y, int w, int h) {
    int step = clamp(h / 4, 21, 52);
    int left = x + 14, width = w - 28;
    widget_link(a, left, y, width, step - 4, ICON_VIDEO, "Full-screen player", OPEN_PANEL, SCREEN_PICK, false);
    widget_link(a, left, y + step, width, step - 4, ICON_MUSIC, "Lyrics", COMMAND, CMD_LYRICS,
                a->controls->view.lyrics);
    widget_link(a, left, y + 2 * step, width, step - 4, ICON_SOUND, "Audio studio", COMMAND, CMD_STUDIO, false);
    char timer[64] = "Sleep timer";
    if (a->controls->sleep) snprintf(timer, sizeof timer, "Sleep timer · %d min", a->controls->sleep);
    widget_link(a, left, y + 3 * step, width, step - 4, ICON_TIMER, timer, OPEN_PANEL, TIMER, a->controls->sleep);
}
static void widget_list(struct app *a, int card, int x, int y, int w, int h) {
    int page = widget_page(card);
    const struct list *list = &a->tabs[page];
    int first = page == QUEUE && queue_active(a) ? a->queue_index + 1 : 0;
    if (list->n <= first) {
        const char *label = page == QUEUE ? "Nothing queued" : page == HISTORY ? "No recent plays" : "No favorites yet";
        text(a, x + 16, y + h / 2 - 10, w - 32, 14, GRAY, label, false);
        widget_link(a, x + 16, y + h / 2 + 4, w - 32, 34, a->offline ? ICON_DOWNLOAD : ICON_SEARCH,
                    a->offline ? "Browse downloads" : "Find music", TAB, a->offline ? FILES : SEARCH, false);
        return;
    }
    int count = clamp(h / 48, 1, 8);
    int step = clamp(h / count, 42, 60);
    for (int j = 0; j < count && first + j < list->n; j++) {
        int i = first + j, top = y + step * j, cy = top + step / 2;
        const struct song *s = &list->songs[i];
        int index = card * CAP + i;
        feedback(a, WIDGET_PLAY, index, x + 8, top, w - 16, step, 6);
        art_rounded(a, s, x + 16, cy - 18, 36, 5, i);
        text(a, x + 64, cy - 2, w - 106, 14, WHITE, s->name, true);
        text(a, x + 64, cy + 15, w - 106, 12, GRAY, s->artist, false);
        icon(a, x + w - 25, cy, 14, ICON_PLAY, GRAY);
        reg(a, x + 8, top, w - 16, step, WIDGET_PLAY, index);
    }
}
static void widget_board(struct app *a, int x, int end, int height) {
    int width = end - x, top = 140, bottom = height - foot_reserve(a) - 10;
    struct widget_rect cards[W_COUNT];
    int n = widget_layout(cards, a->controls->view.hidden_widgets, width, bottom - top);
    accent_bar(a, x, 80, 52);
    text(a, x, 117, width - 144, 28, WHITE, "Widget board", true);
    pill(a, end - 116, 88, 116, "Edit widgets", OPEN_PANEL, WIDGET_EDIT);
    if (!n) {
        text(a, x, top + 36, width, 16, GRAY, "Choose Edit widgets to add a widget.", false);
        return;
    }
    static const enum icon_id icons[] = {ICON_QUEUE, ICON_COMMAND, ICON_HISTORY, ICON_HEART};
    static const char *const labels[] = {"Up next", "Quick controls", "Recently played", "Favorites"};
    for (int i = 0; i < W_COUNT; i++) {
        struct widget_rect r = cards[i];
        if (!r.w) continue;
        int left = x + r.x, y = top + r.y;
        box(a, left, y, r.w, r.h, 12, PAINT(PANEL_FILL, 185));
        ring(a, left, y, r.w, r.h, 12, 1, RULE_SOFT);
        icon(a, left + 24, y + 24, 17, icons[i], LIME);
        text(a, left + 42, y + 30, r.w - 84, 16, WHITE, labels[i], true);
        if (i == W_TOOLS)
            widget_tools(a, left, y + 48, r.w, r.h - 58);
        else {
            icon(a, left + r.w - 24, y + 24, 14, ICON_RIGHT, GRAY);
            reg(a, left, y, r.w, 46, TAB, widget_page(i));
            widget_list(a, i, left, y + 48, r.w, r.h - 58);
        }
    }
}
