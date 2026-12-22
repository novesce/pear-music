// SPDX-License-Identifier: GPL-3.0-only
// Included in main.c for --test. Drive the same hits and pointer drag path
// as Wayland, with invented offline catalog data.
static struct hit page_hit(struct app *a, enum action op, int data) {
    for (int i = 0; i < a->nhits; i++)
        if (a->hits[i].action == op && a->hits[i].data == data) return a->hits[i];
    return (struct hit){0};
}
static bool page_press(struct view *v, int data) {
    struct hit h = page_hit(v->a, PAGE_ACTION, data);
    if (!h.w) return false;
    v->x = h.x + h.w / 2;
    v->y = h.y + h.h / 2;
    h = hit_at(v);
    if (h.action != PAGE_ACTION || h.data != data) return false;
    action(v, h, 0);
    compose(v->a);
    return true;
}
static bool check_pages_view(struct app *a) {
    struct view v = {.a = a};
    json_t *fixture = json_loads(
        "{\"kind\":\"artist\",\"results\":[{\"artistName\":\"Harbour Trio\",\"artistId\":51},"
        "{\"wrapperType\":\"track\",\"kind\":\"song\",\"trackId\":5,\"trackName\":\"Driftwood\"}],"
        "\"albums\":[{\"wrapperType\":\"collection\",\"collectionId\":99,\"collectionName\":\"High Tide\"}]}",
        0, NULL);
    bool loaded = pages_snapshot(a, fixture);
    json_decref(fixture);
    if (!loaded) return false;
    compose(a);
    int edit = PAGE_OP(PA_EDIT, 0);
    if (!pages_custom(a) || !page_hit(a, TRACK_MENU, 0).w || !page_press(&v, edit) ||
        !page_press(&v, PAGE_OP(PA_SHOW, SEC_ALBUMS)) ||
        !page_press(&v, PAGE_OP(PA_SHOW, SEC_ALBUMS)) ||
        !page_press(&v, PAGE_OP(PA_STYLE, SEC_ALBUMS)) ||
        !page_press(&v, PAGE_OP(PA_COUNT, SEC_TOP_SONGS))) return false;
    struct page_layout *layout = pages_layout(a);
    if (page_layout_row(layout, SEC_ALBUMS) || layout->top_songs != 10) return false;
    for (int commit = 0; commit < 2; commit++) {
        struct hit handle = page_hit(a, PAGE_DRAG, 2);
        if (!handle.w || !acts_on_press(handle.action)) return false;
        v.x = handle.x + 18;
        v.y = handle.y + 20;
        action(&v, hit_at(&v), 0);
        v.y = page_hit(a, PAGE_DRAG, 0).y + 5;
        adjust_fader(&v);
        compose(a);
        if (!a->pages->dragging || a->pages->drop_slot != 0) return false;
        release_fader(&v, commit);
        compose(a);
        if (a->pages->dragging || layout->order[0] != (commit ? SEC_ALBUMS : SEC_TOP_SONGS)) return false;
    }
    if (!page_press(&v, edit) || !page_hit(a, PAGE_ITEM, SEC_ALBUMS << 8).w) return false;
    json_t *settings = json_object();
    preferences_write(a, settings);
    page_layout_default(layout, PAGE_ARTIST);
    preferences_read(a, settings, true);
    json_decref(settings);
    if (layout->order[0] != SEC_ALBUMS || layout->top_songs != 10 ||
        !page_layout_shown(layout, SEC_ALBUMS) || page_layout_row(layout, SEC_ALBUMS)) return false;
    a->pages->scroll = 10000;
    compose(a);
    if (!page_hit(a, TRACK_MENU, 0).w || !page_hit(a, FAVORITE, 0).w) return false;
    a->pages->scroll = 0;
    compose(a);
    if (!page_press(&v, edit) || !page_press(&v, PAGE_OP(PA_RESET, 0)) || !page_press(&v, edit) ||
        !pages_custom(a)) return false;
    fixture = json_loads(
        "{\"kind\":\"album\",\"results\":[{\"collectionId\":99,\"collectionName\":\"High Tide\","
        "\"releaseDate\":\"2023-05-07\",\"artistId\":51,\"artistName\":\"Harbour Trio\"},"
        "{\"wrapperType\":\"track\",\"kind\":\"song\",\"trackId\":5,\"trackName\":\"Driftwood\"}]}",
        0, NULL);
    loaded = pages_snapshot(a, fixture);
    json_decref(fixture);
    compose(a);
    if (!loaded || !page_hit(a, CATALOG_ARTIST, 0).w || !page_press(&v, edit) ||
        !page_press(&v, PAGE_OP(PA_SHOW, SEC_RELEASE)) || !page_press(&v, edit) ||
        !pages_custom(a) || !pages_count(a, SEC_RELEASE) || !page_hit(a, TRACK_MENU, 0).w) return false;
    // A valid release may have no playable songs in the selected region.
    a->tabs[CATALOG].n = 0;
    compose(a);
    return !page_hit(a, ROW, 0).w && !page_hit(a, SHUFFLE_PLAY, 0).w &&
           page_press(&v, edit) && page_press(&v, PAGE_OP(PA_RESET, 0)) && page_press(&v, edit) &&
           page_hit(a, PAGE_ACTION, edit).w;
}

// Use only the guest chart or an offline fixture to preview a library.
static void preview_browser(struct app *a, const char *route) {
    if (strcmp(route, "artists") && strcmp(route, "genres")) return;
    if (!list_copy(&a->tabs[LIBRARY], &a->tabs[a->page])) return;
    a->page = LIBRARY;
    COPY(a->library_route, route);
    if (getenv("PEAR_SNAPSHOT_PICK")) browser_pick(a, atoi(getenv("PEAR_SNAPSHOT_PICK")));
    a->browser.songs = getenv("PEAR_SNAPSHOT_SONGS") != NULL;
}

static bool browser_click(struct view *v, enum action op, int data) {
    struct hit h = page_hit(v->a, op, data);
    if (!h.w) return false;
    v->x = h.x + h.w / 2;
    v->y = h.y + h.h / 2;
    h = hit_at(v);
    if (h.action != op || h.data != data) return false;
    click(v, NULL, 1, 1, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
    click(v, NULL, 2, 2, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
    compose(v->a);
    return true;
}

static bool browser_hits(const struct app *a, enum action op, const int *rows, int count) {
    int n = 0;
    for (int i = 0; i < a->nhits; i++) {
        if (a->hits[i].action != op) continue;
        if (n == count || a->hits[i].data != rows[n++]) return false;
    }
    return n == count;
}

static bool check_artist_titles(struct view *v) {
    struct app *a = v->a;
    struct list *l = &a->tabs[LIBRARY];
    const int matches[] = {5, 3, 0}, solo[] = {1, 3}, trio[] = {0, 2, 4};
    COPY(a->library_route, "genres");
    a->browser = (struct library_browser){.editing=true};
    browser_key(a, 0, 0, "tiDe");
    compose(a);
    if (!browser_hits(a, BROWSE_PICK, NULL, 0)) return false;

    COPY(a->library_route, "artists");
    compose(a);
    if (!browser_hits(a, BROWSE_PICK, matches, LEN(matches)) || browser_filter(a, &l->songs[5]).title)
        return false;
    const char *title = browser_filter(a, &l->songs[3]).title;
    if (!title || strcmp(title, "Tides")) return false;
    if (!browser_click(v, BROWSE_PICK, 3) || strcmp(a->browser.selected, "Solo") ||
        !browser_hits(a, ROW, solo, LEN(solo))) return false;
    if (!browser_click(v, BROWSE_PICK, 0) || strcmp(a->browser.selected, "Trio") ||
        !browser_hits(a, ROW, trio, LEN(trio))) return false;

    if (!browser_click(v, BROWSE_MODE, 0) || a->browser.songs || !browser_click(v, BROWSE_SEARCH, 1))
        return false;
    browser_key(a, 0, 0, "rain");
    compose(a);
    title = browser_filter(a, &l->songs[4]).title;
    return title && !strcmp(title, "Cold Rain") && browser_hits(a, BROWSE_PICK, (int[]){4}, 1) &&
           browser_click(v, BROWSE_PICK, 4) && browser_hits(a, ROW, trio, LEN(trio));
}

static bool check_library_browser(struct app *a) {
    struct view v = {.a = a, .w = 1240, .h = 860, .inside = true};
    struct list *l = &a->tabs[LIBRARY];
    a->scroller = NULL;
    a->have_song = a->mini = a->typing = false;
    a->controls->view.lyrics = a->controls->view.cider_queue_drawer = false;
    open_menu(a, HIDDEN);
    a->library_kind = ALL_ROWS;
    for (int scale = 1; scale <= 2; scale++) {
        if (!ui_resize(a, 1240 * scale, 860 * scale, scale)) return false;
        a->page = LIBRARY;
        l->n = 3;
        l->songs[0] = (struct song){.artist="Trio", .album="Tides", .genre="Jazz", .name="One", .id="201"};
        l->songs[1] = (struct song){.artist="Solo", .album="Sky", .genre="Folk", .name="Two", .id="202"};
        l->songs[2] = (struct song){.artist="Trio", .album="Tides", .genre="Folk", .name="Three", .id="203"};
        for (int pass = 0; pass < 2; pass++) {
            COPY(a->library_route, pass ? "genres" : "artists");
            a->browser = (struct library_browser){0};
            compose(a);
            if (page_hit(a, ROW, 0).w || !browser_click(&v, BROWSE_SEARCH, 0) || !a->browser.editing) return false;
            browser_key(a, 0, 0, pass ? "jazz" : "trio");
            compose(a);
            if (page_hit(a, BROWSE_PICK, 1).w || !browser_click(&v, BROWSE_PICK, 0) ||
                strcmp(a->browser.selected, pass ? "Jazz" : "Trio") || a->have_song) return false;
            if (pass && (a->browser.songs || !browser_click(&v, BROWSE_MODE, 1))) return false;
            if (!a->browser.songs || !page_hit(a, ROW, 0).w ||
                page_hit(a, ROW, 1).w || !!page_hit(a, ROW, 2).w == !!pass) return false;
            if (!browser_click(&v, OPEN_PANEL, BROWSER_OPTIONS) || a->controls->sheet != BROWSER_OPTIONS ||
                a->controls->count < 2) return false;
            open_menu(a, HIDDEN);
            compose(a);
            if (!browser_click(&v, BROWSE_LIST, 0) || !a->browser.collapsed ||
                !browser_click(&v, BROWSE_LIST, 0) || a->browser.collapsed) return false;
        }
        // Both Solo and Trio have a Tides album and songs on other albums.
        l->songs[3] = (struct song){.artist="Solo", .album="Tides", .name="Four", .id="204"};
        l->songs[4] = (struct song){.artist="Trio", .album="Land", .name="Cold Rain", .id="205"};
        l->songs[5] = (struct song){.artist="The Tides", .album="Tides", .name="Six", .id="206"};
        l->n = 6;
        if (!check_artist_titles(&v)) return false;
        l->n = 3;
        // Exercise catalog navigation with the network detached. No HTTP
        // request is made, including when restoring a history entry.
        struct network *net = a->net;
        bool offline = a->offline;
        a->net = NULL;
        a->offline = false;
        if (!list_copy(&a->tabs[SEARCH], l)) return false;
        COPY(a->tabs[SEARCH].songs[0].artist_id, "901");
        a->page = SEARCH;
        compose(a);
        if (!browser_click(&v, SONG_ARTIST, 0) || a->have_song || a->page != CATALOG ||
            !a->catalog_mode || strcmp(a->catalog_artist_id, "901")) return false;
        a->pages->has_latest = true;
        a->pages->latest = (struct song){.name="Tides", .id="71"};
        compose(a);
        if (!browser_click(&v, PAGE_ITEM, SEC_LATEST << 8) || a->catalog_mode) return false;
        command(a, CMD_BACKPAGE);
        if (a->page != CATALOG || !a->catalog_mode || strcmp(a->catalog_artist_id, "901")) return false;
        command(a, CMD_NEXTPAGE);
        if (a->page != CATALOG || a->catalog_mode) return false;
        command(a, CMD_BACKPAGE);
        command(a, CMD_BACKPAGE);
        if (a->page != SEARCH) return false;
        a->net = net;
        a->offline = offline;
    }
    return true;
}
