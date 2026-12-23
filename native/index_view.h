// SPDX-License-Identifier: GPL-3.0-only
// Pear's table of contents. A destination never relies on the margin
// being visible, including when lyrics, large text or the queue take space.
static const char *const index_titles[] = {"Apple Music", "Library", "Playlists"};

static void music_index(struct app *a, int w, int h, int dim) {
    struct controls *c = a->controls;
    int width = clamp(w - 64, 640, 926), gap = clamp(width / 28, 20, 34);
    int step = clamp((h - 198) / 8, 34, 44), height = 154 + step * 8;
    int x = (w - width) / 2, y = (h - height) / 2;
    if (a->motion) y += clamp(a->motion->lift, -y, y);
    int col = (width - gap * 4) / 3;
    c->shown = c->count;
    c->top = 0;
    a->nhits = 0;
    reg(a, 0, 0, w, h, DISMISS, 0);
    box(a, 0, 0, w, h, 0, RGBA(3,3,10,dim));
    int r = a->glass ? clamp(16 * a->roundness / 50, 2, 26) : 3;
    if (a->glass) {
        glass_refract_overlay(a, x, y, width, height, r);
        lens(a, x, y, width, height, r, 1, true);
    }
    box(a, x, y, width, height, r, PAINT(PANEL_FILL, a->glass && !CONTRAST ? 214 : 255));
    ring(a, x, y, width, height, r, 1, RULE_STRONG);
    reg(a, x, y, width, height, PANEL_BLOCK, 0);
    const char *title = c->view.cider_sidebar_wordmark ? "Pear Music  /  Index" : c->title;
    text(a, x + gap, y + 47, width - 340, 32, WHITE, title, true);
    int right = x + width - gap;
    if (c->view.cider_sidebar_profile) {
        icon(a, right - 213, y + 36, 16, ICON_USER, GRAY);
        text(a, right - 194, y + 41, 65, 14, WHITE, "Account", false);
        feedback(a, LOGIN, 0, right - 226, y + 18, 100, 36, 3);
        reg(a, right - 226, y + 18, 100, 36, LOGIN, 0);
    }
    tool(a, right - 100, y + 36, ICON_LEFT, c->nav ? WHITE : GRAY, NAV_BACK, 0);
    tool(a, right - 64, y + 36, ICON_RIGHT, c->nav < c->last ? WHITE : GRAY, NAV_NEXT, 0);
    tool(a, right - 14, y + 36, ICON_CLOSE, WHITE, DISMISS, 0);
    for (int s = 0; s < CIDER_NAV_SECTION_COUNT; ++s) {
        int left = x + gap + s * (col + gap);
        rule_h(a, left, y + 68, col, RULE_STRONG);
        accent_bar(a, left, y + 68, 32);
        home_index(a, left, y + 85, 52, s + 1);
        text(a, left + 50, y + 107, col - 50, 19, WHITE, index_titles[s], true);
        int top = y + 128;
        for (int i = 0; i < c->count; ++i) {
            if ((i < CIDER_NAV_ITEM_COUNT ? cider_nav_items[i].section : 2) != s) continue;
            const struct choice *item = c->items + i;
            bool active = i < CIDER_NAV_ITEM_COUNT && side_nav_active(a, cider_nav_items + i);
            int cy = top + step / 2;
            bool extra = i > CIDER_NAV_ITEM_COUNT;
            if (i == CIDER_NAV_ITEM_COUNT + 1) rule_h(a, left, top, col, RULE_STRONG);
            if (i == c->cursor) box(a, left - 5, top, col + 10, step, 3, FAINT);
            feedback(a, MENU_CHOICE, i, left - 5, top, col + 10, step, 3);
            if (active) box(a, left - 5, top + 6, 2, step - 12, 0, LIME);
            icon(a, left + 13, cy, 16, item->icon, active ? LIME : GRAY);
            text(a, left + 34, cy + 5, col - 34, col >= 220 ? 16 : 14, extra ? GRAY : WHITE, item->title, active);
            reg(a, left - 5, top, col + 10, step, MENU_CHOICE, i);
            top += step;
        }
    }
}

// Fit all three sections even at the minimum full-page height. Only
// extra user playlists below the built-in links depend on spare space.
static void margin_index(struct app *a, int left, int end, int h) {
    struct preferences *p = &a->controls->view;
    bool compact = end - left == COMPACT_INDEX;
    int width = end - left - (compact ? 32 : 46);
    int y = BAR + (h < 650 ? 8 : 16), bottom = h - foot_reserve(a) - 4;
    int rows = 0;
    for (int i = 0; i < CIDER_NAV_ITEM_COUNT; ++i) {
        const struct cider_nav_spec *it = &cider_nav_items[i];
        if (!(p->sidebar_collapsed & (1u << it->section)) && !side_nav_hidden(it, p->hidden_places)) ++rows;
    }
    int room = bottom - y;
    int head = clamp((room - rows * 24) / CIDER_NAV_SECTION_COUNT, 24, 52);
    int step = clamp((room - CIDER_NAV_SECTION_COUNT * head) / (rows ? rows : 1), 16, 39);
    int font = step < 22 ? 12 : step < 28 ? 13 : step >= 36 ? 16 : 15;
    int number_size = clamp(head / 2, 14, 26);
    int indent = head >= 40 ? 38 : 28;
    bool active = false;
    box(a, end - (compact ? 16 : 23), y, 1, bottom - y, 0, RULE_SOFT);
    for (int section = 0; section < CIDER_NAV_SECTION_COUNT; ++section) {
        bool folded = p->sidebar_collapsed & (1u << section);
        bool playlists = section == 2;
        int mid = y + head / 2;
        rule_h(a, left, y, width, RULE_SOFT);
        if (!compact) {
            char number[4];
            snprintf(number, sizeof number, "%02d", section + 1);
            text_tab(a, left, mid + number_size / 3, indent, number_size,
                     PAINT(TEXT_INK, CONTRAST ? 220 : 118), number, false);
            text(a, left + indent, mid + 5, width - indent - (playlists ? 48 : 20),
                 font, WHITE, index_titles[section], true);
        }
        icon(a, left + width - (compact ? 18 : 8), mid, 12, folded ? ICON_RIGHT : ICON_DOWN, GRAY);
        reg(a, left, y, width, head, SIDE_SECTION, section);
        if (!compact && playlists) {
            int cx = left + width - 36;
            feedback(a, PLAYLIST_LIST, 0, cx - 15, y, 30, head, 4);
            icon(a, cx, mid, 15, ICON_MORE, GRAY);
            reg(a, cx - 15, y, 30, head, PLAYLIST_LIST, 0);
        }
        y += head;
        if (!folded) {
            for (int i = 0; i < CIDER_NAV_ITEM_COUNT; ++i) {
                const struct cider_nav_spec *it = &cider_nav_items[i];
                if (it->section != section || side_nav_hidden(it, p->hidden_places)) continue;
                bool selected = side_nav_active(a, it);
                if (selected) {
                    int at = a->motion ? (int)lroundf(motion_glide(a->motion, &a->motion->side, y)) : y;
                    box(a, left - 7, at + 5, 2, step - 10, 0, LIME);
                    active = true;
                }
                feedback(a, SIDE_NAV, i, left - 4, y, width + 4, step, 3);
                icon(a, left + (compact ? 18 : (indent - 8) / 2), y + step / 2, font + 1, it->icon,
                     selected ? LIME : CONTRAST ? GRAY : PAINT(TEXT_INK, 164));
                if (!compact)
                    text(a, left + indent, y + step / 2 + 5, width - indent, font, selected ? WHITE : GRAY, it->label, selected);
                reg(a, left - 4, y, width + 4, step, SIDE_NAV, i);
                y += step;
            }
        }
    }
    if (!(p->sidebar_collapsed & 4)) {
        for (int i = 0; i < playlist_count(a) && y + step <= bottom; ++i, y += step) {
            bool selected = a->page == PLAYLISTS && playlist_active(a) == i;
            playlist_mark(a, i, left + (compact ? 18 : (indent - 8) / 2), y + step / 2, 19, selected);
            if (!compact) text(a, left + indent, y + step / 2 + 5, width - indent, font,
                               selected ? WHITE : GRAY, playlist_name(a, i), selected);
            feedback(a, SHOW_PLAYLIST, i, left, y, width, step, 3);
            reg(a, left, y, width, step, SHOW_PLAYLIST, i);
        }
    }
    if (a->motion && !active) a->motion->side.set = false;
}

static void library_heading(struct app *a, int x, int end, const char *title, const char *detail, int actions) {
    int room = end - x - actions;
    int size = a->controls->view.small_titles ? 28 : clamp(room / 8, 26, 44);
    accent_bar(a, x, BAR + 22, 28);
    home_label(a, x + 40, BAR + 27, room - 40, "LIBRARY", 11);
    int title_width = label_width(a, title, size, true);
    if (title_width > room) size = clamp(room * size / title_width, 21, size);
    int used = text(a, x, BAR + 72, room, size, WHITE, title, true);
    if (detail && used + 20 + label_width(a, detail, 13, false) < room)
        text_tab(a, x + used + 18, BAR + 71, room - used - 18, 13, GRAY, detail, false);
    rule_h(a, x, BAR + 89, end - x, RULE_STRONG);
}
