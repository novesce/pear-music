// SPDX-License-Identifier: GPL-3.0-only
// The Home spread uses logical units throughout. Give the record sleeve
// priority over the track index when the queue takes a column.
struct home_layout {
    int index, pad, size, rail, gap, row, title;
};

static struct home_layout home_layout(int width, int height, bool top) {
    int rail = width >= 1060 && height >= 540 ? width / 4 : 0;
    int index = width < 620 ? 0 : clamp(width / 14, 54, 118);
    int pad = clamp(height / 30, 14, 34);
    int gap = clamp(width / 54, 14, 28);
    int ideal = clamp(height * (top ? 45 : 43) / 100, 190, 536);
    int size = clamp(ideal, 168, (width - index) * (rail ? 30 : 35) / 100);
    return (struct home_layout){index, pad, size, rail, gap, clamp(size / 7, 32, 56), clamp(width / 52, 23, 34)};
}

static void home_index(struct app *a, int x, int y, int w, int number) {
    if (!w) return;
    char label[12];
    snprintf(label, sizeof label, "%02d", number);
    int size = clamp(w * 46 / 100, 31, 56);
    text_tab(a, x, y + size * 3 / 4, w - 2, size, PAINT(TEXT_INK, CONTRAST ? 205 : 132), label, false);
}

// Only the short, fixed Latin labels use tracking. Let the text engine
// keep the script and cluster boundaries of actual titles and names.
static void home_label(struct app *a, int x, int y, int w, const char *s, int size) {
    int end = x + w;
    while (*s) {
        char c[2] = {*s++, 0};
        int step = label_width(a, c, size, true);
        if (x + step > end) break;
        text(a, x, y, step + 2, size, GRAY, c, true);
        x += step + (size >= 13 ? 2 : 1);
    }
}

static void home_title(struct app *a, int x, int mid, int w, int height, const char *name) {
    int font = clamp((height - 68) / 3, 26, clamp(w / 6, 32, 96));
    if (a->controls->view.small_titles) font = font * 4 / 5;
    char first[256];
    COPY(first, name);
    size_t len = strlen(first);
    if (!len) return;
    struct graphics *g = a->ui;
    int width = pixels(a, w), size = pixels(a, font);
    if (g->wrap.width != width || g->wrap.font != size || strcmp(g->wrap.title, first)) {
        unsigned char breaks[sizeof first];
        text_breaks(g->te, first, len, breaks);
        // Fit two lines once per title and available size. Protect the
        // minimum readable size for very long release names.
        int fit = font, floor = font * 3 / 4;
        for (;;) {
            size_t split = text_fit(g->te, first, len, breaks, width - 2, pixels(a, fit), true);
            g->wrap.split = split;
            while (split < len && first[split] == ' ') split++;
            if (split >= len || fit <= floor || label_width(a, first + split, fit, true) <= w - 2) break;
            fit -= 2;
        }
        g->wrap.fit = fit;
        g->wrap.width = width;
        g->wrap.font = size;
        COPY(g->wrap.title, first);
    }
    font = g->wrap.fit;
    size_t split = g->wrap.split;
    if (split >= len) {
        text(a, x, mid + font / 3, w, font, WHITE, first, true);
        return;
    }
    const char *rest = name + split;
    while (*rest == ' ') rest++;
    while (split && first[split - 1] == ' ') split--;
    first[split] = 0;
    text(a, x, mid - font / 6, w, font, WHITE, first, true);
    text(a, x, mid + font * 5 / 6, w, font, WHITE, rest, true);
}

static void home_button(struct app *a, int x, int y, int w, int h, enum icon_id glyph,
                        const char *label, enum action act, int data) {
    int size = h > 42 ? 16 : 14;
    int left = x + (w - 24 - label_width(a, label, size, true)) / 2;
    box(a, x, y, w, h, 4, LIME);
    feedback(a, act, data, x, y, w, h, 4);
    icon(a, left + 8, y + h / 2, 16, glyph, on_accent(LIME));
    text(a, left + 24, y + h / 2 + size / 3, w - 28, size, on_accent(LIME), label, true);
    reg(a, x, y, w, h, act, data);
}

static void home_link(struct app *a, int x, int y, int w, const char *label, enum action op, int arg) {
    int len = clamp(label_width(a, label, 14, false), 1, w - 25);
    feedback(a, op, arg, x - 6, y - 18, len + 34, 36, 5);
    text(a, x, y + 5, len + 1, 14, WHITE, label, false);
    icon(a, x + len + 15, y, 13, ICON_RIGHT, GRAY);
    reg(a, x - 6, y - 18, len + 34, 36, op, arg);
}

static void home_track_index(struct app *a, struct home_layout b, int end, int y, const struct list *list,
                             int start, enum action row, enum action open, int arg) {
    int left = end - b.rail + b.gap, x = left + b.gap, width = end - x;
    box(a, left, y, 1, b.size, 0, RULE_STRONG);
    bool record = row == HOME_TRACK;
    int n = clamp(list->n - start, 0, 4);
    int at = y + (b.size - (n * b.row + 70)) / 2;
    home_label(a, x, at + 13, width, record ? "ON THIS RECORD" : row == HOME_UP_NEXT ? "UP NEXT" :
               row == HOME_HISTORY ? "RECENT TRACKS" : "CHART TRACKS", b.rail > 350 ? 13 : 11);
    at += 32;
    for (int i = 0; i < n; ++i) {
        int j = start + i;
        const struct song *song = &list->songs[j];
        int mid = at + b.row / 2, size = b.rail > 350 ? 16 : 14;
        rule_h(a, x, at, width, RULE_SOFT);
        feedback(a, row, j, x - 6, at, width + 12, b.row, 4);
        char rank[16], duration[16];
        snprintf(rank, sizeof rank, "%02d", row == HOME_UP_NEXT ? i + 1 : j + 1);
        text_tab(a, x, mid + 5, 28, 13, GRAY, rank, false);
        bool playing = a->have_song && *song->id && !strcmp(song->id, a->current.id);
        text(a, x + 31, mid + 5, width - 87, size, playing ? LIME : WHITE, song->name, false);
        if (song->duration > 0) {
            stamp(duration, song->duration);
            text_tab(a, end - 44, mid + 5, 46, 13, GRAY, duration, false);
        }
        reg(a, x, at, width, b.row, row, j);
        at += b.row;
    }
    rule_h(a, x, at, width, RULE_SOFT);
    char all[40];
    snprintf(all, sizeof all, "All %d tracks", list->n);
    home_link(a, x, at + 27, width, record ? (list->n == 1 ? "View single" : all) :
              row == HOME_HISTORY ? "Full history" : row == HOME_UP_NEXT ? "Playing Next" : "All top songs", open, arg);
}

static void home_feature(struct app *a, struct home_layout b, int left, int end, int y, int feature) {
    const struct editorial_hub *home = &a->editorial->hubs[HUB_HOME];
    const struct editorial_item *it = &home->shelves[feature >> 6].items[feature & 63];
    const struct list *album = editorial_record(a->editorial);
    const struct list *queue = &a->tabs[QUEUE], *history = &a->tabs[HISTORY], *chart = &a->tabs[DISCOVER];
    bool current = a->have_song && !a->pending && !a->playing && *a->current.name;
    int next = queue_active(a) ? a->queue_index + 1 : 0;
    bool same_record = false;
    if (current && album)
        for (int i = 0; i < album->n; ++i)
            if (!strcmp(a->current.id, album->songs[i].id)) { same_record = true; break; }
    const struct list *rail = (!current || same_record) && album ? album : next < queue->n ? queue :
                              history->n && !a->controls->view.no_history ? history : chart;
    bool waiting = !rail->n && !current && it->kind == ED_ITEM_ALBUM &&
                   !a->editorial->record.failed && !a->offline && !a->guest;
    if (!rail->n && !waiting) b.rail = 0;
    int x = left + b.index, side = b.size, ax = end - b.rail - side, tw = ax - x - b.gap;
    int btn_h = clamp(side / 7, 36, 49), btn_y = y + side - btn_h;
    int meta = btn_y - clamp(side / 10, 20, 45);
    int font = clamp(side / 15, 16, 25);
    struct song artwork = {0};
    COPY(artwork.art, it->art);
    const struct song *cover_song = current ? &a->current : &artwork;
    const char *title = current ? (*a->current.album ? a->current.album : a->current.name) : it->name;
    const char *artist = current && !same_record ? a->current.artist : it->subtitle;
    enum action open = current ? (song_id(a->current.id) ? SONG_ALBUM : COMMAND) : EDITORIAL_ITEM;
    int id = current ? (open == COMMAND ? CMD_DETAILS : -1) : feature;
    home_index(a, left, y, b.index, 1);
    accent_bar(a, x, y + 9, 35);
    home_label(a, x + 48, y + 14, tw - 48, current ? "CONTINUE LISTENING" : "PICKED FOR YOU", side >= 370 ? 13 : 11);
    home_title(a, x, y + (meta - y - font + 23) / 2, tw, side, title);
    reg(a, x, y + 19, tw, meta - y - font - 18, open, id);
    char facts[256] = "";
    if (current && !same_record && *a->current.album)
        COPY(facts, a->current.name);
    else if (album && (!current || same_record)) {
        const char *year = album->songs[0].year;
        snprintf(facts, sizeof facts, "%s%s%s  ·  %d %s", album->n == 1 ? "Single" : "Album",
                 *year ? "  ·  " : "", year, album->n, album->n == 1 ? "track" : "tracks");
    }
    int aw = clamp(label_width(a, artist, font, true) + 2, 0, tw);
    text(a, x, meta, aw, font, WHITE, artist, true);
    if (*facts && tw > aw + 100) text(a, x + aw + 16, meta, tw - aw - 16, 14, GRAY, facts, false);
    if (current && song_id(a->current.id)) reg(a, x, meta - font, aw, font + 7, SONG_ARTIST, -1);
    else if (!current && album && aw) reg(a, x, meta - font, aw, font + 7, HOME_ARTIST, 0);
    const char *label = current ? (*a->current.album ? "Resume album" : "Resume") : album ? "Play album" :
                        it->kind == ED_ITEM_ALBUM ? "View album" : it->kind == ED_ITEM_PLAYLIST ? "View playlist" :
                        it->kind == ED_ITEM_ARTIST ? "View artist" : "Play";
    int button = label_width(a, label, btn_h > 42 ? 16 : 14, true) + 60;
    bool view = !current && !album && (it->kind == ED_ITEM_ALBUM || it->kind == ED_ITEM_PLAYLIST || it->kind == ED_ITEM_ARTIST);
    home_button(a, x, btn_y, button, btn_h, view ? ICON_RIGHT : ICON_PLAY, label,
                current ? PLAY : album ? HOME_TRACK : EDITORIAL_ITEM, current || album ? 0 : feature);
    int by = btn_y + btn_h / 2, qx = x + button + 20;
    bool queued = album && (!current || same_record) && queue->revision && a->editorial->record.queue_revision == queue->revision;
    bool add = album && (!current || same_record) && !queued;
    if (qx + 32 <= ax) {
        int width = qx + 85 < ax ? 83 : 32;
        feedback(a, add ? HOME_QUEUE : TAB, add ? 0 : QUEUE, qx, by - 18, width, 36, 5);
        icon(a, qx + 14, by, 17, add ? ICON_PLUS : ICON_QUEUE, WHITE);
        if (width > 32) text(a, qx + 29, by + 5, 54, 14, WHITE, queued ? "Queued" : "Queue", true);
        reg(a, qx, by - 18, width, 36, add ? HOME_QUEUE : TAB, add ? 0 : QUEUE);
        if (qx + width + 42 < ax && (album || current))
            tool(a, qx + width + 22, by, ICON_LIST, WHITE, open, id);
    }
    home_cover(a, ax, y, side, cover_song);
    feedback(a, open, id, ax, y, side, side, 3);
    reg(a, ax, y, side, side, open, id);
    if (b.rail && waiting) {
        int at = end - b.rail + 2 * b.gap;
        int mid = y + side / 2;
        home_label(a, at, mid - 20, end - at, "ON THIS RECORD", 11);
        home_link(a, at, mid + 20, end - at, "View album", open, id);
    } else if (b.rail) {
        enum action op = rail == album ? HOME_TRACK : rail == queue ? HOME_UP_NEXT : rail == history ? HOME_HISTORY : ROW;
        home_track_index(a, b, end, y, rail, rail == queue ? next : 0, op, rail == album ? open : TAB,
                         rail == album ? id : rail == queue ? QUEUE : rail == history ? HISTORY : TOP);
    }
}

static void home_view(struct app *a, int left, int end, int height) {
    struct editorial_hub *h = &a->editorial->hubs[HUB_HOME];
    int width = end - left, bottom = ui_top_player(a) ? height - 12 : height - 116;
    int view = bottom - BAR;
    struct home_layout b = home_layout(width, view, ui_top_player(a));
    int x = left + b.index, w = end - x;
    // A wide spread still fits eight covers beside the contents column.
    int target = clamp(view * 2 / 9, 136, w >= 1480 ? 176 : 200);
    struct tile_grid grid = tile_grid(w, clamp(width / 74, 12, 24), target, 246, EDITORIAL_MAX_ITEMS);
    int feature = a->controls->view.hide_hero || a->controls->view.cider_home_layout ? -1 : editorial_feature(h);
    int start = feature >= 0 ? 2 * b.pad + b.size : b.pad;
    const struct list *history = &a->tabs[HISTORY];
    int order[EDITORIAL_MAX_SHELVES + 1], count = 0;
    int recent = -1;
    for (int s = 0; s < h->n_shelves; s++)
        if (!strcasecmp(h->shelves[s].title, "Recently Played")) { recent = s; break; }
    if (recent >= 0 || (!a->controls->view.no_history && history->n)) order[count++] = recent;
    for (int s = 0; s < h->n_shelves; s++)
        if (s != recent && h->shelves[s].n) order[count++] = s;
    int head = b.title + 37, row = head + grid.size + 54 + b.pad;
    int max = clamp(start + count * row - view, 0, INT_MAX);
    a->visible = clamp(view / 60, 1, 32);
    int scroll = scroll_offset(a, max, start, 60);
    int y = BAR - scroll;
    a->ui->clip_top = BAR;
    a->ui->clip_bottom = bottom;
    if (feature >= 0 && y + start > BAR && y < bottom)
        home_feature(a, b, left, end, y + b.pad, feature);
    y += start;
    struct graphics *g = a->ui;
    if (scroll != g->hub_offset[HUB_HOME]) {
        g->hub_reverse[HUB_HOME] = scroll < g->hub_offset[HUB_HOME];
        g->hub_offset[HUB_HOME] = scroll;
    }
    int ahead = -1;
    for (int k = 0; k < count; k++, y += row) {
        int s = order[k];
        struct editorial_shelf *sh = s >= 0 ? &h->shelves[s] : NULL;
        int n = sh ? sh->n : history->n;
        int last = clamp(n - grid.columns, 0, n);
        int off = sh ? (sh->scroll_off = clamp(sh->scroll_off, 0, last)) : 0;
        if (y + row <= BAR || y >= bottom) {
            if (g->hub_reverse[HUB_HOME] ? y + row <= BAR : y >= bottom && ahead < 0) ahead = s;
            continue;
        }
        rule_h(a, left, y, width, RULE_STRONG);
        accent_bar(a, left, y, b.index ? b.index / 2 : 35);
        home_index(a, left, y + 18, b.index, k + 1 + (feature >= 0));
        int mid = y + 18 + b.title / 2, right = end;
        if (sh && last) {
            tool(a, end - 52, mid, ICON_LEFT, off ? WHITE : GRAY, EDITORIAL_PREV, s);
            tool(a, end - 16, mid, ICON_RIGHT, off < last ? WHITE : GRAY, EDITORIAL_NEXT, s);
            right -= 76;
        }
        if (!k) {
            tool(a, right - 16, mid, ICON_RELOAD, h->loading ? LIME : GRAY, REFRESH, 0);
            right -= 42;
        }
        if (s == recent && w > 440 && !a->controls->view.no_history) {
            home_link(a, right - 108, mid, 108, "Full history", TAB, HISTORY);
            right -= 124;
        }
        const char *title = s == recent ? "Recently played" : *sh->title ? sh->title : "For you";
        text(a, x, mid + b.title / 3, right - x, b.title, WHITE, title, true);
        int cy = y + head;
        if (cy >= bottom || cy + grid.size + 46 < BAR) continue;
        for (int i = 0; i < grid.columns && off + i < n; i++) {
            int j = off + i, cx = x + tile_left(grid, i), size = grid.size;
            const struct editorial_item *it = sh ? &sh->items[j] : NULL;
            const struct song *song = sh ? NULL : &history->songs[j];
            int r = it && it->kind == ED_ITEM_ARTIST ? size / 2 : 3;
            int arg = sh ? (s << 6) | j : j;
            enum action op = sh ? EDITORIAL_ITEM : HOME_HISTORY;
            if (sh)
                editorial_art(a, it, cx, cy, size, r, false,
                              a->have_song && *it->id && !strcmp(a->current.id, it->id));
            else art_rounded(a, song, cx, cy, size, r, j);
            feedback(a, op, arg, cx, cy, size, size, r);
            text(a, cx, cy + size + 23, size, size >= 185 ? 16 : 14, WHITE, it ? it->name : song->name, true);
            text(a, cx, cy + size + 43, size, size >= 185 ? 14 : 12, GRAY, it ? it->subtitle : song->artist, false);
            reg(a, cx, cy, size, size + 47, op, arg);
        }
    }
    if (ahead >= 0) {
        const struct editorial_shelf *sh = &h->shelves[ahead];
        for (int i = 0; i < grid.columns && sh->scroll_off + i < sh->n; i++)
            prefetch_cover(a, sh->items[sh->scroll_off + i].art);
    }
    g->clip_top = g->clip_bottom = 0;
    if (max > 0) thumb_bar(a, end + 14, BAR, view, clamp(view * view / (view + max), 28, view), scroll, max, 2, GRAY);
}
