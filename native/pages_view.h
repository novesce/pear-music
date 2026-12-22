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
        art_rounded(a, s, left, top, size, section == SEC_SIMILAR ? size / 2 : 9, i);
        if (section == SEC_VIDEOS) {
            int cx = left + 23, cy = top + size - 23;
            box(a, cx - 15, cy - 15, 30, 30, 15, RGBA(0, 0, 0, 160));
            icon(a, cx + 1, cy, 14, ICON_PLAY, 0xffffffff);
        }
        text(a, left, top + size + 22, size, 14, WHITE, s->name, true);
        text(a, left, top + size + 41, size, 12, GRAY, s->artist, false);
        feedback(a, PAGE_ITEM, data, left - 4, top - 4, size + 8, size + 52, 10);
        reg(a, left, top, size, size + 48, PAGE_ITEM, data);
    }
}

static void page_latest(struct app *a, int x, int y, int w) {
    const struct song *s = &a->pages->latest;
    int data = SEC_LATEST << 8;
    box(a, x, y, w, 116, 10, FAINT);
    art_rounded(a, s, x + 10, y + 10, 96, 7, 0);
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
        snprintf(info, sizeof info, "%s%s%s%s%s%s%s%s%s", p->released, *p->released && *p->genre ? " · " : "",
                 p->genre, (*p->released || *p->genre) && *count ? " · " : "", count,
                 *p->label ? "\n" : "", p->label, *p->copyright ? "\n" : "", p->copyright);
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
static int page_section_view(struct app *a, enum page_section s, int x, int end, int top, bool draw) {
    struct pages *p = a->pages;
    const struct page_layout *l = pages_layout(a);
    bool expanded = p->expanded & (1u << s), more = false;
    int w = end - x, y = top + 48, n = pages_count(a, s), height;
    if (!n) {
        if (draw) text(a, x, y + 15, w, 14, GRAY, pages_empty(a, s), false);
        height = 24;
    } else if (page_section_cards(s)) {
        int cols = clamp((w + PAGE_GAP) / 166, 2, PAGE_CARDS);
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
        int header = s == SEC_TOP_SONGS ? 0 : 32;
        height = header + stride * n;
        if (draw && s == SEC_TOP_SONGS) {
            for (int i = 0; i < n; i++) {
                int row = y + i * stride;
                if (row + stride > BAR && row < a->ui->clip_bottom) profile_song(a, x, end, row, stride, i, true);
            }
        } else if (draw) {
            column_titles(a, x, end, y);
            int first = clamp((BAR - y - 32) / stride, 0, n);
            int count = clamp((a->ui->clip_bottom - y - 32 + stride - 1) / stride - first, 0, n - first);
            if (count) draw_rows(a, x, end, y + 32 + first * stride + (stride == 48 ? 1 : 6), first, count);
        } else {
            p->song_top = y + header;
            p->song_count = n;
            if (a->tabs[CATALOG].selected >= n) a->tabs[CATALOG].selected = n - 1;
        }
    } else {
        height = page_paragraph(a, s, x, y, w, draw, &more);
    }
    if (draw) {
        rule_h(a, x, top, w, RULE_SOFT);
        text(a, x, top + 32, w - (more ? 166 : 0), 20, WHITE, page_section_title(s), true);
        if (more) {
            int data = PAGE_OP(PA_MORE, s);
            feedback(a, PAGE_ACTION, data, end - 93, top + 7, 93, 34, 6);
            text(a, end - 84, top + 30, 82, 13, LIME, expanded ? "Show less" : "Show all", true);
            reg(a, end - 93, top + 7, 93, 34, PAGE_ACTION, data);
        }
    }
    return height + 68;
}

// Pull a restrained base colour from a small sample grid. Only the banner
// uses this dark tint, so white type stays readable in light themes too.
static uint32_t artist_tint(const uint32_t *image, int edge) {
    int r = 0, g = 0, b = 0;
    if (image)
        for (int j = 1; j < 16; j += 2)
            for (int i = 1; i < 16; i += 2) {
                uint32_t pixel = image[(j * edge / 16) * edge + i * edge / 16];
                r += pixel & 255;
                g += (pixel >> 8) & 255;
                b += (pixel >> 16) & 255;
            }
    return RGBA(19 + r / 168, 19 + g / 168, 23 + b / 168, 255);
}
static void profile_button(struct app *a, int x, int y, int w, enum icon_id id, const char *label,
                           enum action op, int data, bool primary) {
    uint32_t ink = primary ? on_accent(LIME) : 0xffffffff;
    box(a, x, y, w, 36, 18, primary ? LIME : RGBA(255,255,255,39));
    feedback(a, op, data, x, y, w, 36, 18);
    icon(a, x + 21, y + 18, 15, id, ink);
    text(a, x + 36, y + 23, w - 42, 13, ink, label, true);
    reg(a, x, y, w, 36, op, data);
}
static void artist_header(struct app *a, int x, int end, int y, int height) {
    struct pages *p = a->pages;
    const struct list *l = &a->tabs[CATALOG];
    const struct song *s = *p->portrait.art ? &p->portrait : l->n ? l->songs : &p->latest;
    int edge = 0, w = end - x;
    const uint32_t *im = *s->art ? panorama(a, s, &edge) : NULL;
    int left = pixels(a, x), top = pixels(a, y), h = pixels(a, height);
    int first = clamp(pixels(a, BAR) - top, 0, h);
    int last = clamp(pixels(a, a->ui->clip_bottom) - top, 0, h);
    struct hero_job job = {a, im, edge, left, top, clamp(pixels(a,w), 0, (int)a->width-left),
                           h, pixels(a, 14), first, 1, 0, 0, artist_tint(im, edge)};
    if (last > first) record(a, hero_rows, &job, sizeof job, top + first, last - first);
    int margin = clamp(w / 32, 16, 34), tx = x + margin, by = y + height - margin - 36;
    int size = a->controls->view.small_titles ? 32 : clamp(w / 17, 30, 56);
    int room = w * 64 / 100 - margin;
    const char *title = a->catalog_title;
    int tw = measure(a, title, title + strlen(title), size);
    if (tw > room) size = clamp(size * room / tw, 23, size);
    char detail[240];
    snprintf(detail, sizeof detail, "%s%s%s", p->genre, *p->genre && *p->origin ? " · " : "", p->origin);
    text(a, tx, by - (*detail ? 52 : 26), room, size, 0xffffffff, title, true);
    text(a, tx, by - 22, room, 14, RGBA(255,255,255,216), detail, false);
    if (l->n) {
        profile_button(a, tx, by, 91, ICON_PLAY, "Play", ROW, 0, true);
        profile_button(a, tx + 101, by, 110, ICON_SHUFFLE, "Shuffle", SHUFFLE_PLAY, 0, false);
    }
    if (*a->catalog_artist_id && w >= 365)
        profile_button(a, tx + (l->n ? 221 : 0), by, 96, ICON_RADIO, "Radio", ARTIST_STATION, 0, false);
    if (p->favorite_known && *a->catalog_artist_id && w >= 430) {
        box(a, tx + 327, by, 36, 36, 18, RGBA(0,0,0,92));
        tool(a, tx + 345, by + 18, ICON_STAR, p->favorite ? LIME : 0xffffffff, ARTIST_STAR, 0);
    }
    int edit = PAGE_OP(PA_EDIT, 0);
    box(a, end - 105, y + 15, 90, 32, 16, RGBA(0,0,0,146));
    feedback(a, PAGE_ACTION, edit, end - 105, y + 15, 90, 32, 16);
    text(a, end - 90, y + 36, 69, 12, 0xffffffff, "Edit page", true);
    reg(a, end - 105, y + 15, 90, 32, PAGE_ACTION, edit);
    if (a->catalog_albums_n && w >= 520) {
        box(a, end - 199, y + 15, 85, 32, 16, RGBA(0,0,0,146));
        feedback(a, OPEN_PANEL, ARTIST_ALBUMS, end - 199, y + 15, 85, 32, 16);
        text(a, end - 184, y + 36, 60, 12, 0xffffffff, "Albums", true);
        reg(a, end - 199, y + 15, 85, 32, OPEN_PANEL, ARTIST_ALBUMS);
    }
}

static int page_flow(struct app *a, int x, int end, int y, bool draw) {
    struct pages *p = a->pages;
    const struct page_layout *l = pages_layout(a);
    bool pair = p->kind == PAGE_ARTIST && l->order[0] == SEC_TOP_SONGS && l->order[1] == SEC_LATEST &&
                page_layout_shown(l, SEC_TOP_SONGS) && page_layout_shown(l, SEC_LATEST) &&
                p->has_latest && l->top_songs == 5 && !(p->expanded & (1u << SEC_TOP_SONGS)) &&
                a->tabs[CATALOG].n >= 4 && end - x >= 650;
    for (int i = 0; i < l->count && (!draw || y < a->ui->clip_bottom); i++) {
        enum page_section s = l->order[i];
        if (!page_layout_shown(l, s) || (p->kind == PAGE_ARTIST && !pages_count(a, s))) continue;
        if (pair && i == 0) {
            int size = clamp((end - x) / 4, 168, a->controls->view.compact ? 186 : 240);
            int right = page_section_view(a, SEC_TOP_SONGS, x + size + 32, end, y, draw);
            if (draw && y + size + 100 > BAR) {
                const struct song *latest = &p->latest;
                int data = SEC_LATEST << 8;
                text(a, x, y + 32, size, 20, WHITE, page_section_title(SEC_LATEST), true);
                art_rounded(a, latest, x, y + 48, size, 10, 0);
                text(a, x, y + size + 69, size, 14, WHITE, latest->name, true);
                text(a, x, y + size + 89, size, 12, GRAY, latest->album, false);
                feedback(a, PAGE_ITEM, data, x, y + 48, size, size + 48, 10);
                reg(a, x, y + 48, size, size + 48, PAGE_ITEM, data);
            }
            y += right > size + 118 ? right : size + 118;
            i++;
        } else y += page_section_view(a, s, x, end, y, draw);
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
    int height = bottom - BAR, start = artist ? clamp((end - x) * 3 / 10, 208, 312) + 14 : size + 30;
    p->viewport = height;
    int total = page_flow(a, x, end, start, false);
    int max = total > height ? total - height : 0;
    p->scroll = clamp(p->scroll, 0, max);
    int offset = scroll_offset(a, max, 1, 1);
    a->ui->clip_top = BAR;
    a->ui->clip_bottom = bottom;
    if (offset < start) {
        if (artist) artist_header(a, x, end, BAR - offset, start - 14);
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
