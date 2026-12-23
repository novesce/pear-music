// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c. The editor keeps every handle the same distance apart,
// independent of how many releases or songs each section contains.
enum { PAGE_ROW = 56, PAGE_GAP = 16 };

static void page_thumb(struct app *a, int end, int top, int height, int offset, int maximum) {
    if (!maximum) return;
    int thumb = clamp(height * height / (height + maximum), 28, height);
    box(a, end + 18, top, 3, height, 1, FAINT);
    thumb_bar(a, end + 18, top, height, thumb, offset, maximum, 3, GRAY);
}

static void page_edit_row(struct app *a, int x, int end, int y, int slot, bool lifted) {
    const struct page_layout *l = pages_layout(a);
    enum page_section s = l->order[slot];
    bool shown = page_layout_shown(l, s);
    int cy = y + 25, right = end - 144;
    box(a, x, y, end - x, 50, 8, lifted ? PAINT(PANEL_FILL, 255) : PAINT(TEXT_INK, shown ? 19 : 9));
    ring(a, x, y, end - x, 50, 8, 1, lifted ? LIME : RULE_SOFT);
    for (int i = -1; i <= 1; i++)
        for (int j = 0; j < 2; j++)
            box(a, x + 17 + j * 6, cy - 2 + i * 6, 3, 3, 1, GRAY);
    reg(a, x, y, right - x, 50, PAGE_DRAG, slot);

    if (page_section_cards(s) || s == SEC_TOP_SONGS) {
        char caption[32];
        bool count = s == SEC_TOP_SONGS;
        if (!count)
            COPY(caption, page_layout_row(l, s) ? "Row" : "Grid");
        else if (l->top_songs)
            snprintf(caption, sizeof caption, "%d songs", l->top_songs);
        else
            COPY(caption, "All songs");
        int data = PAGE_OP(count ? PA_COUNT : PA_STYLE, s);
        right -= 104;
        box(a, right, cy - 15, 96, 30, 6, FAINT);
        feedback(a, PAGE_ACTION, data, right, cy - 15, 96, 30, 6);
        text(a, right + 11, cy + 5, 65, 13, WHITE, caption, true);
        icon(a, right + 80, cy, 13, ICON_DOWN, GRAY);
        reg(a, right, cy - 17, 96, 34, PAGE_ACTION, data);
    }
    text(a, x + 42, cy + 5, right - x - 48, 15, shown ? WHITE : GRAY, page_section_title(s), true);
    if (slot > 0) tool(a, end - 122, cy, ICON_UP, WHITE, PAGE_ACTION, PAGE_OP(PA_UP, s));
    if (slot + 1 < l->count) tool(a, end - 86, cy, ICON_DOWN, WHITE, PAGE_ACTION, PAGE_OP(PA_DOWN, s));

    int toggle = PAGE_OP(PA_SHOW, s);
    box(a, end - 56, cy - 11, 40, 22, 11, shown ? LIME : PAINT(TEXT_INK, 64));
    box(a, end - (shown ? 35 : 53), cy - 8, 16, 16, 8, shown ? on_accent(LIME) : WHITE);
    feedback(a, PAGE_ACTION, toggle, end - 56, cy - 11, 40, 22, 11);
    reg(a, end - 65, cy - 20, 60, 40, PAGE_ACTION, toggle);
}

static void page_editor(struct app *a, int x, int end, int bottom) {
    struct pages *p = a->pages;
    const struct page_layout *l = pages_layout(a);
    int top = BAR + 94, height = bottom - top;
    accent_bar(a, x, BAR + 4, 54);
    text(a, x, BAR + 40, end - x - 183, 25, WHITE,
         p->kind == PAGE_ARTIST ? "Edit artist page" : "Edit album page", true);
    pill(a, end - 162, BAR + 12, 76, "Reset", PAGE_ACTION, PAGE_OP(PA_RESET, 0));
    int done = PAGE_OP(PA_EDIT, 0);
    box(a, end - 76, BAR + 12, 76, 34, 8, LIME);
    feedback(a, PAGE_ACTION, done, end - 76, BAR + 12, 76, 34, 8);
    text(a, end - 55, BAR + 34, 49, 13, on_accent(LIME), "Done", true);
    reg(a, end - 76, BAR + 12, 76, 34, PAGE_ACTION, done);
    text(a, x, BAR + 69, end - x, 14, GRAY, p->kind == PAGE_ARTIST
             ? "Drag to reorder. These settings apply to all artists."
             : "Drag to reorder. These settings apply to all albums.", false);

    int max = clamp(l->count * PAGE_ROW - height, 0, PAGE_SLOTS * PAGE_ROW);
    int offset = scroll_offset(a, max, 1, 1);
    a->ui->clip_top = top;
    a->ui->clip_bottom = bottom;
    for (int i = 0; i < l->count; i++) {
        p->slot_top[i] = top + i * PAGE_ROW - offset;
        p->slot_bottom[i] = p->slot_top[i] + 50;
    }
    if (p->dragging) {
        // Re-evaluate the drop slot as the list scrolls under a held pointer.
        pages_drag_move(a, p->drag_y);
        int by = p->drag_y < top + 18 ? -6 : p->drag_y > bottom - 18 ? 6 : 0;
        if ((by < 0 && offset > 0) || (by > 0 && offset < max))
            scroll_pixels(a, by, true, scroll_clock());
    }
    for (int i = 0; i < l->count; i++) {
        int at = i;
        if (p->dragging) {
            if (i == p->drag_slot) continue;
            if (i > p->drag_slot && i <= p->drop_slot) at--;
            if (i < p->drag_slot && i >= p->drop_slot) at++;
        }
        page_edit_row(a, x, end, p->slot_top[at], i, false);
    }
    if (p->dragging) {
        box(a, x, p->slot_top[p->drop_slot], end - x, 50, 8, FAINT);
        page_edit_row(a, x, end, clamp(p->drag_y - p->drag_grab, top, bottom - 50), p->drag_slot, true);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    page_thumb(a, end, top, height, offset, max);
}

static void page_cards_draw(struct app *a, enum page_section section, int x, int y, int cols, int size, int n) {
    const struct page_cards *cards = pages_cards(a->pages, section);
    for (int i = 0; i < n; i++) {
        int left = x + i % cols * (size + PAGE_GAP), top = y + i / cols * (size + 60);
        if (top + size + 48 < BAR || top >= a->ui->clip_bottom) continue;
        int idx = i + a->pages->shelf[section];
        const struct song *s = &cards->items[idx];
        int data = section << 8 | idx;
        art_rounded(a, s, left, top, size, 3, i);
        if (section == SEC_VIDEOS) {
            int cx = left + 23, cy = top + size - 23;
            box(a, cx - 15, cy - 15, 30, 30, 15, RGBA(0, 0, 0, 160));
            icon(a, cx + 1, cy, 14, ICON_PLAY, 0xffffffff);
        }
        text(a, left, top + size + 22, size, 14, WHITE, s->name, true);
        text(a, left, top + size + 41, size, 12, GRAY, s->artist, false);
        feedback(a, PAGE_ITEM, data, left - 4, top - 4, size + 8, size + 52, 3);
        reg(a, left, top, size, size + 48, PAGE_ITEM, data);
    }
}

static void page_latest(struct app *a, int x, int y, int w) {
    const struct song *s = &a->pages->latest;
    int data = SEC_LATEST << 8;
    rule_h(a, x, y + 116, w, RULE_SOFT);
    art_rounded(a, s, x, y + 4, 102, 2, 0);
    text(a, x + 126, y + 33, w - 174, 13, GRAY, s->album, false);
    text(a, x + 126, y + 63, w - 174, 20, WHITE, s->name, true);
    text(a, x + 126, y + 88, w - 174, 14, GRAY, s->artist, false);
    icon(a, x + w - 26, y + 58, 17, ICON_RIGHT, GRAY);
    feedback(a, PAGE_ITEM, data, x, y, w, 116, 10);
    reg(a, x, y, w, 116, PAGE_ITEM, data);
}

// Fit one paragraph line with the same font and zoom used for drawing.
// Bound each shaping request and allow a long unspaced word to wrap.
static int page_line(struct app *a, const char *s, int width) {
    int ends[201] = {0}, n = 0;
    const char *stop = s + strcspn(s, "\n");
    while (n < 200 && s + ends[n] < stop) {
        int at = ends[n];
        ends[++n] = at + (int)text_next_utf8(s + at, stop, NULL);
    }
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (measure(a, s, s + ends[mid], pixels(a, 15)) <= pixels(a, width))
            lo = mid;
        else
            hi = mid - 1;
    }
    if (s + ends[lo] == stop || s[ends[lo]] == ' ') return ends[lo];
    for (int i = lo; i > 0; i--) {
        uint32_t cp = 0;
        text_next_utf8(s + ends[i - 1], stop, &cp);
        if (cp == ' ' || text_no_space_break(cp)) return ends[i];
    }
    return ends[lo ? lo : 1];
}

static int page_paragraph(struct app *a, enum page_section s, int x, int y, int w, bool draw, bool *more) {
    const struct pages *p = a->pages;
    char info[3500];
    const char *body = p->notes;
    if (s == SEC_ABOUT) {
        snprintf(info, sizeof info, "%s%s%s%s%s", p->origin, *p->origin && *p->born ? " · " : "",
                 p->born, (*p->origin || *p->born) && *p->about ? "\n" : "", p->about);
        body = info;
    } else if (s == SEC_RELEASE) {
        char count[32] = "";
        if (p->track_count) snprintf(count, sizeof count, "%d %s", p->track_count, p->track_count == 1 ? "track" : "tracks");
        snprintf(info, sizeof info, "%s%s%s%s%s", p->released, *p->released && *p->genre ? " · " : "",
                 p->genre, (*p->released || *p->genre) && *count ? " · " : "", count);
        const char *fields[][2] = {{"Composition    ", p->composers}, {"Production    ", p->production},
                                   {"Label    ", p->label}, {"", p->copyright}};
        for (unsigned i = 0; i < LEN(fields); i++) {
            if (!*fields[i][1]) continue;
            size_t used = strlen(info);
            snprintf(info + used, sizeof info - used, "%s%s%s", used ? "\n" : "", fields[i][0], fields[i][1]);
        }
        body = info;
    }
    int n = 0;
    while (*body) {
        if (n == 4) {
            *more = true;
            if (!(p->expanded & (1u << s))) break;
        }
        int bytes = page_line(a, body, w - 2);
        if (draw && y + n * 23 < a->ui->clip_bottom && y + (n + 1) * 23 > BAR) {
            char line[801];
            memcpy(line, body, bytes);
            line[bytes] = 0;
            text(a, x, y + n * 23 + 16, w, 15, s == SEC_RELEASE ? GRAY : WHITE, line, false);
        }
        body += bytes;
        while (*body == ' ') body++;
        if (*body == '\n') body++;
        n++;
    }
    return n * 23;
}

// Artist and genre tracks share the same playback, menu and artist hit areas.
static void profile_song(struct app *a, int x, int end, int y, int stride, int i, bool artist) {
    const struct song *s = &a->tabs[a->page].songs[i];
    bool active = a->have_song && *s->id && !strcmp(s->id, a->current.id);
    int cy = y + stride / 2, sz = stride - 12, tx = x + sz + 14;
    bool wide = end - x >= 390;
    int tw = end - tx - (wide ? 146 : 40);
    if (active) box(a, x - 5, y, end - x + 10, stride, 6, FAINT);
    feedback(a, ROW, i, x - 5, y, end - x + 10, stride, 6);
    reg(a, x, y, end - x, stride, ROW, i);
    art_rounded(a, s, x, y + 6, sz, 5, i);
    const char *sub = artist ? s->album : s->artist;
    text(a, tx, cy + (*sub ? -2 : 5), tw, 14, active ? LIME : WHITE, s->name, true);
    if (*sub) {
        text(a, tx, cy + 16, tw, 12, GRAY, sub, false);
        if (song_id(s->id) && tw > 0) reg(a, tx, cy + 2, tw, 21, artist ? SONG_ALBUM : SONG_ARTIST, i);
    }
    if (wide && s->duration > 0) {
        char dur[16];
        stamp(dur, s->duration);
        text_tab(a, end - 127, cy + 5, 48, 12, GRAY, dur, false);
    }
    if (wide && song_id(s->id)) tool(a, end - 55, cy, ICON_HEART, s->favorite ? LIME : GRAY, FAVORITE, i);
    tool(a, end - 16, cy, ICON_MORE, GRAY, TRACK_MENU, i);
    if (tw > 0) rule_h(a, tx, y + stride - 1, end - tx, RULE_SOFT);
}

// Both passes use identical dimensions. Only visible cards and song rows
// submit artwork requests or register hits.
static int page_section_view(struct app *a, enum page_section s, int x, int end, int top, bool draw, int number) {
    struct pages *p = a->pages;
    const struct page_layout *l = pages_layout(a);
    bool expanded = p->expanded & (1u << s), more = false;
    int w = end - x, y = top + 48, n = pages_count(a, s), height;
    if (!n) {
        if (draw) text(a, x, y + 15, w, 14, GRAY, pages_empty(a, s), false);
        height = 24;
    } else if (page_section_cards(s)) {
        int pitch = s == SEC_ALBUMS || s == SEC_MORE_BY ? 196 : 166;
        int cols = clamp((w + PAGE_GAP) / pitch, 2, PAGE_CARDS);
        int size = (w + PAGE_GAP) / cols - PAGE_GAP;
        more = page_layout_row(l, s) && n > cols;
        int last = more && !expanded ? n - cols : 0;
        p->shelf[s] = clamp(p->shelf[s], 0, last);
        if (last) n = cols;
        if (draw && last) {
            if (p->shelf[s]) tool(a, end - 143, top + 25, ICON_LEFT, GRAY, PAGE_ACTION, PAGE_OP(PA_PREV, s));
            if (p->shelf[s] < last) tool(a, end - 110, top + 25, ICON_RIGHT, WHITE, PAGE_ACTION, PAGE_OP(PA_NEXT, s));
        }
        height = (n + cols - 1) / cols * (size + 60) - 10;
        if (draw) page_cards_draw(a, s, x, y, cols, size, n);
    } else if (s == SEC_LATEST) {
        height = 116;
        if (draw && y + height > BAR && y < a->ui->clip_bottom) page_latest(a, x, y, w);
    } else if (s == SEC_TRACKS || s == SEC_TOP_SONGS) {
        int stride = a->controls->view.compact ? 48 : 60;
        more = s == SEC_TOP_SONGS && l->top_songs > 0 && n > l->top_songs;
        if (more && !expanded) n = l->top_songs;
        int header = s == SEC_TOP_SONGS || p->viewport < 435 ? 0 : 32;
        height = header + stride * n;
        if (draw && s == SEC_TOP_SONGS) {
            for (int i = 0; i < n; i++) {
                int row = y + i * stride;
                if (row + stride > BAR && row < a->ui->clip_bottom) profile_song(a, x, end, row, stride, i, true);
            }
        } else if (draw) {
            if (header) column_titles(a, x, end, y);
            int first = clamp((BAR - y - header) / stride, 0, n);
            int count = clamp((a->ui->clip_bottom - y - header + stride - 1) / stride - first, 0, n - first);
            if (count) draw_rows(a, x, end, y + header + first * stride + (stride == 48 ? 1 : 6), first, count);
        } else {
            p->song_top = y + header;
            p->song_count = n;
            if (a->tabs[CATALOG].selected >= n) a->tabs[CATALOG].selected = n - 1;
        }
    } else {
        // Keep the text column aligned with the section name, not the folio.
        int inset = w >= 480 ? 54 : 0;
        height = page_paragraph(a, s, x + inset, y, clamp(w - inset, 1, 744), draw, &more);
    }
    if (draw) {
        rule_h(a, x, top, w, RULE_STRONG);
        accent_bar(a, x, top, 32);
        int gutter = w >= 480 ? 54 : 0;
        home_index(a, x, top + 11, gutter, number);
        text(a, x + gutter, top + 33, w - gutter - (more ? 166 : 0), 22, WHITE, page_section_title(s), true);
        if (more) {
            int data = PAGE_OP(PA_MORE, s);
            feedback(a, PAGE_ACTION, data, end - 93, top + 7, 93, 34, 6);
            text(a, end - 84, top + 30, 82, 13, LIME, expanded ? "Show less" : "Show all", true);
            reg(a, end - 93, top + 7, 93, 34, PAGE_ACTION, data);
        }
    }
    return height + 68;
}

// Artwork keeps its original aspect. Reserve space for long names and
// for the station, favorite and layout actions before sizing the portrait.
static void artist_header(struct app *a, int x, int end, int y, int height) {
    struct pages *p = a->pages;
    const struct list *l = &a->tabs[CATALOG];
    const struct song *art = *p->portrait.art ? &p->portrait : l->n ? l->songs : &p->latest;
    int w = end - x;
    int inset = w >= 780 ? clamp(w / 14, 54, 116) : 0;
    int side = *art->art && w >= 460 ? clamp(w * 39 / 100, 132, height) : 0;
    if (side && w - side - inset < 312) side = w - inset - 312;
    int right = end - (side ? side + 26 : 0);
    int left = x + inset, width = right - left;
    if (side) home_cover(a, end - side, y + (height - side) / 2, side, art);
    home_index(a, x, y, inset, 1);
    accent_bar(a, left, y + 10, 31);
    home_label(a, left + 43, y + 15, width - 150, "ARTIST", 11);
    home_link(a, right - 86, y + 12, 86, "Edit page", PAGE_ACTION, PAGE_OP(PA_EDIT, 0));
    if (a->catalog_albums_n && width >= 318)
        home_link(a, right - 182, y + 12, 83, "Albums", OPEN_PANEL, ARTIST_ALBUMS);

    int by = y + height - 40;
    char detail[240];
    snprintf(detail, sizeof detail, "%s%s%s", p->genre, *p->genre && *p->origin ? "  ·  " : "", p->origin);
    // The lead is a pull from the actual biography. Respect a hidden About
    // section, and keep the full text available in its original position.
    bool lead = *p->about && page_layout_shown(pages_layout(a), SEC_ABOUT) && height >= 268 && width >= 320;
    int lines = lead && height >= 305 ? 2 : lead ? 1 : 0;
    int caption = by - 18 - (lines ? lines * 21 + 10 : 0);
    int headroom = caption - y - (*detail ? 47 : 28);
    home_title(a, left, y + 28 + headroom / 2, width, headroom * 13 / 10 + 68, a->catalog_title);
    if (*detail) text(a, left, caption, width, 15, WHITE, detail, false);
    if (lines) {
        int measure_width = clamp(width, 1, 536);
        const char *body = p->about;
        for (int row = 0; row < lines && *body; row++) {
            int n = page_line(a, body, measure_width);
            if (!n) break;
            char line[808];
            bool cut = row + 1 == lines && body[n] && body[n] != '\n';
            snprintf(line, sizeof line, "%.*s%s", n, body, cut ? "…" : "");
            text(a, left, caption + 31 + 21 * row, measure_width, 15, GRAY, line, false);
            body += n;
            while (*body == ' ') body++;
        }
    }
    int next = left;
    if (l->n) {
        home_button(a, left, by, 96, 40, ICON_PLAY, "Play", ROW, 0);
        tool(a, left + 124, by + 20, ICON_SHUFFLE, WHITE, SHUFFLE_PLAY, 0);
        next += 151;
    }
    if (*a->catalog_artist_id) {
        icon(a, next + 13, by + 20, 17, ICON_RADIO, WHITE);
        text(a, next + 33, by + 25, 61, 14, WHITE, "Radio", true);
        feedback(a, ARTIST_STATION, 0, next - 2, by, 85, 40, 3);
        reg(a, next - 2, by, 85, 40, ARTIST_STATION, 0);
        if (p->favorite_known) tool(a, next + 107, by + 20, ICON_STAR, p->favorite ? LIME : WHITE, ARTIST_STAR, 0);
    }
}

static int page_flow(struct app *a, int x, int end, int y, bool draw) {
    struct pages *p = a->pages;
    const struct page_layout *l = pages_layout(a);
    int number = p->kind == PAGE_ARTIST ? 2 : 1;
    bool pair = p->kind == PAGE_ARTIST && l->order[0] == SEC_TOP_SONGS && l->order[1] == SEC_LATEST &&
                page_layout_shown(l, SEC_TOP_SONGS) && page_layout_shown(l, SEC_LATEST) &&
                p->has_latest && l->top_songs == 5 && !(p->expanded & (1u << SEC_TOP_SONGS)) &&
                a->tabs[CATALOG].n >= 4 && end - x >= 650;
    for (int i = 0; i < l->count && (!draw || y < a->ui->clip_bottom); i++) {
        enum page_section s = l->order[i];
        if (!page_layout_shown(l, s) ||
            ((p->kind == PAGE_ARTIST || s == SEC_RELEASE) && !pages_count(a, s))) continue;
        if (pair && i == 0) {
            int size = clamp((end - x) / 4, 168, a->controls->view.compact ? 186 : 240);
            int right = page_section_view(a, SEC_TOP_SONGS, x + size + 32, end, y, draw, number + 1);
            if (draw && y + size + 100 > BAR) {
                const struct song *latest = &p->latest;
                int data = SEC_LATEST << 8;
                rule_h(a, x, y, size, RULE_STRONG);
                accent_bar(a, x, y, 32);
                int gutter = size >= 204 ? 54 : 0;
                home_index(a, x, y + 11, gutter, number);
                text(a, x + gutter, y + 33, size - gutter, 19, WHITE, page_section_title(SEC_LATEST), true);
                art_rounded(a, latest, x, y + 48, size, 3, 0);
                text(a, x, y + size + 69, size, 14, WHITE, latest->name, true);
                text(a, x, y + size + 89, size, 12, GRAY, latest->album, false);
                feedback(a, PAGE_ITEM, data, x, y + 48, size, size + 48, 3);
                reg(a, x, y + 48, size, size + 48, PAGE_ITEM, data);
            }
            y += right > size + 118 ? right : size + 118;
            i++;
            number += 2;
        } else y += page_section_view(a, s, x, end, y, draw, number++);
    }
    return y;
}

static void page_sections(struct app *a, int x, int end, int bottom, int size) {
    struct pages *p = a->pages;
    p->song_count = 0;
    if (p->editing) {
        page_editor(a, x, end, bottom);
        return;
    }
    bool artist = p->kind == PAGE_ARTIST;
    int height = bottom - BAR, start = artist ? clamp((end - x) * 36 / 100, 210, clamp(height / 2, 210, 448)) + 46 : size + (height < 435 ? 30 : 38);
    p->viewport = height;
    int total = page_flow(a, x, end, start, false);
    int max = total > height ? total - height : 0;
    p->scroll = clamp(p->scroll, 0, max);
    int offset = scroll_offset(a, max, 1, 1);
    a->ui->clip_top = BAR;
    a->ui->clip_bottom = bottom;
    if (offset < start) {
        if (artist) artist_header(a, x, end, BAR + 21 - offset, start - 46);
        else collection_header(a, x, end, BAR + 8 - offset, size);
    }
    int y = BAR + start - offset;
    if (total == start) {
        const char *empty = a->catalog_pending ? "Loading artist…" :
            artist && !a->tabs[CATALOG].n ? "No releases found for this artist." :
            "No visible sections. Choose Edit page to show more.";
        text(a, x, y + 30, end - x, 15, GRAY, empty, false);
    }
    page_flow(a, x, end, y, true);
    a->ui->clip_top = a->ui->clip_bottom = 0;
    page_thumb(a, end, BAR, height, offset, max);
}
