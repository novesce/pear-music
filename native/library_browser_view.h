// SPDX-License-Identifier: GPL-3.0-only
// Albums, artists and genres all use the same shelf and heading rhythm.
// Keep a single hit per group, using the original row index for playback.
static void browser_field(struct app *a, int x, int y, int width) {
    struct library_browser *b = &a->browser;
    int room = width - (*b->filter ? 62 : 32);
    rule_h(a, x, y + 18, width, b->editing ? LIME : RULE_STRONG);
    icon(a, x + 10, y, 15, ICON_SEARCH, GRAY);
    const char *value = *b->filter || b->editing ? b->filter : "Filter";
    if (b->editing) {
        size_t n = strlen(value);
        while (n && label_width(a, value, 14, false) > room - 3) {
            size_t skip = text_cluster_next(value, n, 0);
            value += skip;
            n -= skip;
        }
    }
    int tw = text(a, x + 25, y + 5, room, 14, *b->filter ? WHITE : GRAY, value, false);
    if (b->editing) box(a, x + 25 + clamp(tw, 0, room), y - 8, 1, 16, 0, LIME);
    reg(a, x, y - 18, width, 36, BROWSE_SEARCH, 0);
    if (*b->filter) tool(a, x + width - 15, y, ICON_CLOSE, GRAY, BROWSE_SEARCH, 1);
}

static void browser_gallery(struct app *a, int x, int end, int bottom, bool artists) {
    struct library_browser *b = &a->browser;
    struct list *l = a->tabs + LIBRARY;
    int n = a->ui->library.groups, w = end - x;
    int field = clamp(w / 3, 146, 292), top = BAR + 108;
    b->list_end = 0;
    char count[24];
    snprintf(count, sizeof count, "%d", n);
    library_heading(a, x, end, artists ? "Artists" : "Genres", n ? count : NULL, field + 62);
    browser_field(a, end - field - 46, BAR + 49, field);
    tool(a, end - 16, BAR + 49, ICON_RELOAD, a->getting_library ? LIME : GRAY, REFRESH, 0);
    struct tile_grid grid = tile_grid(w, 22, artists ? 188 : 220, 246, n);
    int cols = grid.columns, size = grid.size, stride = size + 66;
    int height = bottom - top, rows = (n + cols - 1) / cols;
    int max = clamp(rows * stride - height, 0, LIST_MAX * stride);
    a->visible = clamp(height / stride, 1, CAP);
    l->first = clamp(l->first, 0, max ? (max + stride - 1) / stride : 0);
    int offset = scroll_offset(a, max, stride, stride);
    b->gallery_row = l->first;
    if (!n) {
        const char *msg = a->getting_library ? "Loading your library…" : *b->filter ? "No matches" :
                          *a->status ? a->status : artists ? "No artists in your library yet" : "No genres yet";
        text(a, x, top + 22, w, 15, GRAY, msg, false);
        if (*b->filter) home_link(a, x, top + 56, 154, "Clear filter", BROWSE_SEARCH, 1);
        return;
    }
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;
    int j = clamp(offset / stride, 0, rows) * cols;
    for (; j < n; ++j) {
        int y = top + j / cols * stride - offset;
        if (y >= bottom) break;
        int i = l->work[j], left = x + tile_left(grid, j % cols);
        const struct song *s = l->songs + i;
        struct browser_label label = browser_filter(a, s);
        art_rounded(a, s, left, y, size, 3, i);
        feedback(a, BROWSE_PICK, i, left, y, size, size, 3);
        text(a, left, y + size + 24, size - 17, 16, WHITE, label.name, true);
        icon(a, left + size - 7, y + size + 19, 12, ICON_RIGHT, GRAY);
        if (label.title) text(a, left, y + size + 42, size, 13, GRAY, label.title, false);
        reg(a, left, y, size, size + 46, BROWSE_PICK, i);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    for (int k = j; k < n && k < j + cols; ++k) prefetch_cover(a, l->songs[l->work[k]].art);
    page_thumb(a, end, top, height, offset, max);
}

static void browser_index(struct app *a, int x, int end, int bottom, bool artists) {
    struct library_browser *b = &a->browser;
    const struct list *l = &a->tabs[LIBRARY];
    const int *group = l->work;
    int n = a->ui->library.groups;
    int w = end - x, cy = BAR + 70, top = BAR + 101, stride = artists ? 56 : 40;
    int height = bottom - top;
    box(a, end, BAR + 18, 1, bottom - BAR - 18, 0, RULE_SOFT);
    icon(a, x + 6, BAR + 31, 13, ICON_LEFT, GRAY);
    text(a, x + 22, BAR + 37, w - 74, 17, WHITE, artists ? "Artists" : "Genres", true);
    reg(a, x, BAR + 11, w - 50, 40, BROWSE_LIST, 1);
    tool(a, end - 25, BAR + 31, ICON_LIST, GRAY, BROWSE_LIST, 0);
    browser_field(a, x, cy, w - 54);
    tool(a, end - 25, cy, ICON_RELOAD, a->getting_library ? LIME : GRAY, REFRESH, 0);
    b->limit = clamp(n * stride - height, 0, LIST_MAX * stride);
    b->offset = clamp(b->offset, 0, b->limit);
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;
    for (int j = b->offset / stride; j < n; j++) {
        int i = group[j], y = top + j * stride - b->offset;
        if (y >= bottom) break;
        const struct song *s = l->songs + i;
        bool selected = browser_matches(a, s);
        if (selected) {
            int at = j * stride;
            if (a->motion) {
                struct glide *g = &a->motion->browser_row;
                if (fabsf(g->target - at) > 4 * stride) g->set = false;
                at = (int)lroundf(motion_tween(a->motion, g, at, MOTION_LIST, false));
            }
            box(a, x - 7, top + at - b->offset + 8, 2, stride - 16, 0, LIME);
        }
        feedback(a, BROWSE_PICK, i, x, y, w - 10, stride, 3);
        if (artists) art_rounded(a, selected && *b->portrait.art ? &b->portrait : s, x + 2, y + 9, 38, 3, i);
        int tx = x + (artists ? 52 : 6);
        text(a, tx, y + stride / 2 + 5, end - tx - 16, 14, selected ? WHITE : GRAY, browser_name(a, s), selected);
        reg(a, x, y, w - 5, stride, BROWSE_PICK, i);
    }
    if (!n) {
        const char *msg = a->getting_library ? "Loading…" : *b->filter ? "No matches" :
                          artists ? "No artists yet" : "No genres yet";
        text(a, x + 10, top + 27, w - 20, 14, GRAY, msg, false);
        if (*b->filter && !a->getting_library)
            pill(a, x + 10, top + 43, 114, "Clear search", BROWSE_SEARCH, 1);
    }
    if (b->limit) thumb_bar(a, end - 4, top, height, clamp(height * height / (n * stride), 20, height),
                            b->offset, b->limit, 2, GRAY);
    a->ui->clip_top = a->ui->clip_bottom = 0;
}

static void browser_switch(struct app *a, int x, int cy, bool songs) {
    float t = a->motion ? motion_tween(a->motion, &a->motion->browser_tab, songs, MOTION_LIST, false) : songs;
    int from = label_width(a, "Albums", 15, true), to = label_width(a, "Songs", 15, true);
    accent_bar(a, x + (int)lroundf(t * 84), cy + 21, (int)lroundf(lerp(from, to, t)));
    for (int i = 0; i < 2; ++i) {
        const char *label = i ? "Songs" : "Albums";
        int left = x + i * 84;
        text(a, left, cy + 5, 76, 15, songs == i ? WHITE : GRAY, label, songs == i);
        feedback(a, BROWSE_MODE, i, left - 5, cy - 18, 76, 36, 3);
        reg(a, left - 5, cy - 18, 76, 36, BROWSE_MODE, i);
    }
}

static void library_browser_view(struct app *a, int x, int end, int h) {
    struct library_browser *b = &a->browser;
    struct list *l = &a->tabs[LIBRARY];
    int *songs = l->work + l->capacity, *albums = songs + l->capacity;
    struct library_layout *cache = &a->ui->library;
    if (reindex(a, INDEX_BROWSER)) {
        cache->groups = browser_indices(a, l->work, true);
        cache->count = browser_indices(a, songs, false);
        cache->albums = browser_albums(l, songs, cache->count, albums);
    }
    bool artists = !strcmp(a->library_route, "artists");
    int bottom = ui_top_player(a) ? h - 12 : h - foot_reserve(a) - 20;
    int n = cache->count, count = cache->albums;
    bool narrow = b->narrow = end - x < 670;
    if (!*b->selected || !n) {
        browser_gallery(a, x, end, bottom, artists);
        return;
    }
    bool listed = !narrow && !b->collapsed;
    int pane = clamp((end - x) / 4, 196, 264);
    b->list_start = x;
    b->list_end = listed ? x + pane : 0;
    if (listed) {
        browser_index(a, x, b->list_end, bottom, artists);
        x += pane + 28;
    }
    int w = end - x, cy = BAR + 134;
    bool star = artists && b->favorite_known && *b->artist_id;
    bool link = artists && song_id(l->songs[songs[0]].id) && !a->offline;
    int left = x;
    if (!listed) {
        tool(a, x + 13, BAR + 28, narrow ? ICON_LEFT : ICON_LIST, WHITE, BROWSE_LIST, 0);
        left += 40;
    }
    accent_bar(a, left, BAR + 27, 26);
    home_label(a, left + 38, BAR + 32, w - 100, artists ? "LIBRARY ARTIST" : "GENRE", 11);
    if (link && w > 510) home_link(a, end - 117, BAR + 28, 115, "Artist page", SONG_ARTIST, songs[0]);
    int font = a->controls->view.small_titles ? 30 : clamp(w / 16, 31, 57);
    int title = label_width(a, b->selected, font, true);
    if (title > w - 30) font = clamp(font * (w - 30) / title, 24, font);
    int used = text(a, x, BAR + 92, w - 30, font, WHITE, b->selected, true);
    if (link) {
        if (w <= 510) icon(a, x + used + 13, BAR + 82, 16, ICON_RIGHT, GRAY);
        reg(a, x, BAR + 38, clamp(used + 26, 1, w), 65, SONG_ARTIST, songs[0]);
    }
    char total[80];
    snprintf(total, sizeof total, "%d %s  ·  %d %s", count, count == 1 ? "album" : "albums",
             n, n == 1 ? "song" : "songs");
    if (w > 600) text_tab(a, x + 167, cy + 5, w - 436, 13, GRAY, total, false);
    rule_h(a, x, cy + 22, w, RULE_STRONG);
    browser_switch(a, x, cy, b->songs);
    int play = end - (star ? 210 : 174);
    home_button(a, play, cy - 19, 86, 34, ICON_PLAY, "Play", BROWSE_PLAY, 0);
    tool(a, play + 111, cy - 2, ICON_SHUFFLE, WHITE, BROWSE_PLAY, 1);
    if (star) tool(a, end - 52, cy - 2, ICON_STAR, b->favorite ? LIME : WHITE, ARTIST_STAR, 0);
    tool(a, end - 16, cy - 2, ICON_MORE, WHITE, OPEN_PANEL, BROWSER_OPTIONS);
    int top = cy + 39, height = bottom - top;
    struct tile_grid grid = tile_grid(w, 22, 192, 248, count);
    bool spread = count == 1 && !b->songs && w >= 630 && height >= 214;
    int cols = grid.columns, size = spread ? clamp(w / 3, 154, clamp(height - 56, 154, 404)) : grid.size;
    int stride = b->songs ? (a->controls->view.compact ? 48 : 60) : size + 67;
    int rows = b->songs ? n : (count + cols - 1) / cols;
    int max = spread ? 0 : clamp(rows * stride - height, 0, LIST_MAX * stride);
    a->visible = clamp(height / stride, 1, CAP);
    l->first = clamp(l->first, 0, rows - 1);
    int offset = scroll_offset(a, max, stride, stride);
    a->ui->clip_top = top;
    a->ui->clip_bottom = top + height;
    for (int j = clamp(offset / stride, 0, rows); j < rows; j++) {
        int y = top + j * stride - offset;
        if (y + stride < top) continue;
        if (y >= top + height) break;
        if (b->songs) {
            profile_song(a, x, end, y, stride, songs[j], false);
            continue;
        }
        for (int k = 0; k < cols && j * cols + k < count; k++) {
            int idx = albums[j * cols + k], left = x + tile_left(grid, k);
            const struct song *s = &l->songs[idx];
            enum action open = song_id(s->id) && !a->offline ? SONG_ALBUM : BROWSE_MODE;
            int data = open == SONG_ALBUM ? idx : 1;
            if (spread) home_cover(a, left, y, size, s);
            else art_rounded(a, s, left, y, size, 3, idx);
            text(a, left, y + size + 22, size, 15, WHITE, *s->album ? s->album : s->name, true);
            char sub[240];
            snprintf(sub, sizeof sub, "%s%s%.4s", s->artist, *s->artist && *s->year ? " · " : "", s->year);
            text(a, left, y + size + 40, size, 12, GRAY, sub, false);
            feedback(a, open, data, left, y, size, size + 44, 3);
            reg(a, left, y, size, size + 44, open, data);
            if (!artists && song_id(s->id) && !a->offline)
                reg(a, left, y + size + 26, size, 21, SONG_ARTIST, idx);
        }
    }
    if (spread) {
        int tx = x + size + 34;
        home_label(a, tx, top + 12, end - tx, "ON THIS RECORD", 11);
        int pitch = (height - 24) / n >= 46 ? clamp((height - 24) / n, 46, 54) : 52;
        int shown = height - 24 >= n * pitch ? n : clamp((height - 65) / pitch, 1, n);
        for (int i = 0; i < shown; ++i) {
            int y = top + 24 + i * pitch, idx = songs[i];
            const struct song *s = &l->songs[idx];
            char rank[20], dur[16] = "";
            snprintf(rank, sizeof rank, "%02d", i + 1);
            if (s->duration > 0) stamp(dur, s->duration);
            rule_h(a, tx, y, end - tx, RULE_SOFT);
            text_tab(a, tx, y + pitch / 2 + 5, 30, 13, GRAY, rank, false);
            text(a, tx + 33, y + pitch / 2 + 5, end - tx - 126, 15,
                 a->have_song && *s->id && !strcmp(s->id, a->current.id) ? LIME : WHITE, s->name, false);
            text_tab(a, end - 82, y + pitch / 2 + 5, 46, 13, GRAY, dur, false);
            feedback(a, ROW, idx, tx, y, end - tx - 36, pitch, 3);
            reg(a, tx, y, end - tx - 36, pitch, ROW, idx);
            tool(a, end - 16, y + pitch / 2, ICON_MORE, GRAY, TRACK_MENU, idx);
        }
        if (shown < n) home_link(a, tx, top + 45 + shown * pitch, 155, "All songs", BROWSE_MODE, 1);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    int ahead = (clamp(offset, 0, max) + height + stride - 1) / stride;
    if (!b->songs) ahead *= cols;
    for (int j = ahead; j < ahead + 5 && j < (b->songs ? n : count); ++j)
        prefetch_cover(a, l->songs[b->songs ? songs[j] : albums[j]].art);
    page_thumb(a, end, top, height, offset, max);
}
