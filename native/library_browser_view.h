// SPDX-License-Identifier: GPL-3.0-only
// Artists and Genres retain a searchable, independently scrolling index.
static void browser_index(struct app *a, int x, int end, int bottom, bool artists) {
    struct library_browser *b = &a->browser;
    const struct list *l = &a->tabs[LIBRARY];
    const int *group = l->work;
    int n = a->ui->library.groups;
    int w = end - x, cy = BAR + 21, top = BAR + 53, stride = artists ? 56 : 40;
    int height = bottom - top, field = w - (b->narrow ? 46 : 82);
    box(a, end, BAR, 1, bottom - BAR, 0, RULE_SOFT);
    rule_h(a, x, top - 6, w, RULE_SOFT);
    tool(a, x + 17, cy, ICON_RELOAD, a->getting_library ? LIME : GRAY, REFRESH, 0);
    box(a, x + 38, cy - 15, field, 30, 8, PAINT(TEXT_INK, 16));
    ring(a, x + 38, cy - 15, field, 30, 8, 1, b->editing ? LIME : RULE_SOFT);
    icon(a, x + 52, cy, 13, ICON_SEARCH, GRAY);
    int space = field - (*b->filter ? 51 : 28);
    int tw = text(a, x + 64, cy + 5, space, 13, *b->filter ? WHITE : GRAY,
                  *b->filter ? b->filter : b->editing ? "" : "Search", false);
    if (b->editing) box(a, x + 64 + clamp(tw, 0, space), cy - 8, 1, 16, 0, LIME);
    reg(a, x + 38, cy - 15, field, 30, BROWSE_SEARCH, 0);
    if (*b->filter) tool(a, x + 38 + field - 15, cy, ICON_CLOSE, GRAY, BROWSE_SEARCH, 1);
    if (!b->narrow) tool(a, end - 22, cy, ICON_LIST, GRAY, BROWSE_LIST, 0);
    b->limit = clamp(n * stride - height, 0, LIST_MAX * stride);
    b->offset = clamp(b->offset, 0, b->limit);
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;
    for (int j = b->offset / stride; j < n; j++) {
        int i = group[j], y = top + j * stride - b->offset;
        if (y >= bottom) break;
        const struct song *s = l->songs + i;
        bool selected = browser_matches(a, s);
        if (selected) box(a, x + 1, y, w - 10, stride, 12, (LIME & 0xffffffu) | 66u << 24);
        feedback(a, BROWSE_PICK, i, x + 1, y, w - 10, stride, 12);
        if (artists) art_rounded(a, selected && *b->portrait.art ? &b->portrait : s, x + 10, y + 8, 40, 20, i);
        int tx = x + (artists ? 61 : 10);
        text(a, tx, y + stride / 2 + 5, end - tx - 18, 14, WHITE, browser_name(a, s), selected);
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
    box(a, x, cy - 20, 204, 40, 20, PAINT(TEXT_INK, 10));
    ring(a, x, cy - 20, 204, 40, 20, 1, RULE_STRONG);
    for (int i = 0; i < 2; i++) {
        int left = x + 5 + i * 98;
        if (songs == i) box(a, left, cy - 15, 96, 30, 15, (LIME & 0xffffffu) | 70u << 24);
        feedback(a, BROWSE_MODE, i, left, cy - 15, 96, 30, 15);
        icon(a, left + 20, cy, 15, i ? ICON_MUSIC : ICON_LIST, WHITE);
        text(a, left + 34, cy + 5, 60, 13, WHITE, i ? "Songs" : "Albums", songs == i);
        reg(a, left, cy - 17, 96, 34, BROWSE_MODE, i);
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
    int pane = clamp((end - x) * 27 / 100, 178, 246);
    b->list_end = x + pane;
    bool narrow = b->narrow = end - x < 530;
    if ((narrow && !*b->selected) || (!narrow && !b->collapsed)) {
        if (narrow) b->list_end = end;
        browser_index(a, x, b->list_end, bottom, artists);
        if (narrow) return;
        x += pane + 18;
    } else {
        tool(a, x + 16, BAR + 20, ICON_LIST, WHITE, BROWSE_LIST, 0);
        if (narrow) b->list_end = x;
    }
    int w = end - x, mid = x + w / 2;
    int n = cache->count;
    if (!n) {
        const char *msg = a->getting_library && !l->n ? "Loading your library…" :
            !l->n && *a->status ? a->status : !l->n ? "No songs in your library" :
            *b->filter && !cache->groups ? "Try a different search" :
            artists ? "Select an artist" : "Select a genre";
        int len = clamp(measure(a, msg, msg + strlen(msg), 14), 0, w - 10);
        text(a, mid - len / 2, (bottom + BAR) / 2 + 5, w - 5, 14, GRAY, msg, false);
        scroll_offset(a, 0, 1, 1);
        return;
    }
    int count = cache->albums;
    bool stacked = w < 590;
    bool short_view = bottom - BAR < 480;
    int cy = BAR + (short_view && !b->collapsed && !narrow ? 32 :
                    stacked ? 62 : clamp((bottom - BAR) / 7, 64, 118));
    bool star = artists && b->favorite_known && *b->artist_id;
    int space = stacked ? w - (star ? 148 : 118) : w / 2 - 116;
    bool link = artists && song_id(l->songs[songs[0]].id) && !a->offline;
    int width = text(a, x, cy + 8, space - (link ? 20 : 0), 23, WHITE, b->selected, true);
    if (link) {
        icon(a, x + clamp(width + 14, 12, space - 8), cy, 15, ICON_RIGHT, WHITE);
        feedback(a, SONG_ARTIST, songs[0], x - 3, cy - 19, space, 38, 7);
        reg(a, x - 3, cy - 19, space, 38, SONG_ARTIST, songs[0]);
    }
    browser_switch(a, mid - 102, cy + (stacked ? 50 : 0), b->songs);
    for (int i = 0; i < 4; i++) {
        if (i == 2 && !star) continue;
        int cx = end - 17 - 35 * (3 - i - (!star && i < 2));
        box(a, cx - 15, cy - 15, 30, 30, 15, FAINT);
        enum icon_id id = i == 0 ? ICON_PLAY : i == 1 ? ICON_SHUFFLE : i == 2 ? ICON_STAR : ICON_MORE;
        tool(a, cx, cy, id, i == 2 && b->favorite ? LIME : WHITE,
             i == 3 ? OPEN_PANEL : i == 2 ? ARTIST_STAR : BROWSE_PLAY, i == 3 ? BROWSER_OPTIONS : i);
    }
    int top = cy + (stacked ? 84 : 54);
    int height = bottom - 38 - top;
    if (height < 20) return;
    int cols = clamp((w + 18) / (stacked ? 174 : 198), 1, count);
    int size = clamp((w + 18) / cols - 18, 1, 200);
    int stride = b->songs ? (a->controls->view.compact ? 48 : 60) : size + 67;
    int rows = b->songs ? n : (count + cols - 1) / cols;
    int max = clamp(rows * stride - height, 0, LIST_MAX * stride);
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
        int base = mid - (cols * (size + 18) - 18) / 2;
        for (int k = 0; k < cols && j * cols + k < count; k++) {
            int idx = albums[j * cols + k], left = base + k * (size + 18);
            const struct song *s = &l->songs[idx];
            enum action open = song_id(s->id) && !a->offline ? SONG_ALBUM : BROWSE_MODE;
            int data = open == SONG_ALBUM ? idx : 1;
            art_rounded(a, s, left, y, size, 11, idx);
            text(a, left, y + size + 22, size, 14, WHITE, *s->album ? s->album : s->name, false);
            char sub[240];
            snprintf(sub, sizeof sub, "%s%s%.4s", s->artist, *s->artist && *s->year ? " · " : "", s->year);
            text(a, left, y + size + 40, size, 12, GRAY, sub, false);
            feedback(a, open, data, left, y, size, size + 44, 11);
            reg(a, left, y, size, size + 44, open, data);
            if (!artists && song_id(s->id) && !a->offline)
                reg(a, left, y + size + 26, size, 21, SONG_ARTIST, idx);
        }
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    int ahead = (clamp(offset, 0, max) + height + stride - 1) / stride;
    if (!b->songs) ahead *= cols;
    for (int j = ahead; j < ahead + 5 && j < (b->songs ? n : count); ++j)
        prefetch_cover(a, l->songs[b->songs ? songs[j] : albums[j]].art);
    page_thumb(a, end, top, height, offset, max);
    char total[80];
    snprintf(total, sizeof total, "%d %s, %d %s", count, count == 1 ? "ALBUM" : "ALBUMS",
             n, n == 1 ? "SONG" : "SONGS");
    int tw = measure(a, total, total + strlen(total), 12);
    text_tab(a, mid - tw / 2, bottom - 13, w, 12, GRAY, total, true);
}
