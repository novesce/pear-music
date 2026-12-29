// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"

// Build full serial reference frames, then visit the same offsets with
// the threaded renderer and two buffers released in a non-alternating
// order. Include the pin transition, reverse motion and optical changes.
static bool check_preference_frames(struct app *a) {
    struct preferences *p = &a->controls->view;
    int scroll = p->scroll, glass = a->glass, zoom = p->zoom;
    static const int offsets[] = {0, 32, 106, 134, 245, 213, 213, 675, 721, 740, 2400, 0};
    size_t n = (size_t)a->width * a->height;
    uint32_t *frames = malloc((LEN(offsets) + 2) * n * sizeof *frames);
    if (!frames) return false;
    bool same = true;
    for (int pass = 0; pass < 2 && same; pass++) {
        if (pass) raster_start_auto(4);
        for (unsigned i = 0; i < LEN(offsets); i++) {
            if (!pass || !i) ui_resize(a, a->width, a->height, a->scale);
            a->glass = i == 7 ? 3 : i == 10 ? 0 : 2;
            p->zoom = i < 9 ? 100 : 85;
            p->scroll = offsets[i];
            uint32_t *ref = frames + i * n;
            if (!pass) {
                compose(a);
                ui_flatten(a, ref, true, NULL);
                continue;
            }
            uint32_t *dst = frames + (LEN(offsets) + (i % 3 == 1)) * n;
            if (i & 1) ui_record_frame(a);
            else compose(a);
            ui_flatten_retained(a, dst, NULL);
            if (memcmp(ref, dst, n * sizeof *ref)) {
                fprintf(stderr, "Preferences mismatch at scroll offset %d\n", offsets[i]);
                same = false;
                break;
            }
        }
        if (pass) raster_stop();
    }
    ui_resize(a, a->width, a->height, a->scale);
    p->scroll = scroll;
    p->zoom = zoom;
    a->glass = glass;
    free(frames);
    return same;
}

// Exercise the detached surface's drag and release handlers without a display.
static bool check_screen_input(struct app *a, struct player_layout layout) {
    struct player_screen *saved = a->screen;
    struct player_screen test = {0};
    test.window.layout = layout;
    a->screen = &test;
    double volume = a->volume;
    struct hit slider = layout.buttons[PS_VOLUME];
    screen_motion(a, slider.x, slider.y + slider.h / 2);
    screen_button(a, true);
    bool ok = test.window.pressed == VOLUME && a->volume == 0;
    screen_motion(a, slider.x + slider.w + 1, slider.y - slider.h);
    screen_button(a, false);
    ok &= a->volume == 1 && test.window.pressed == NO_ACTION;
    screen_motion(a, slider.x, slider.y);
    ok &= a->volume == 1;
    player_action(a, VOLUME, volume);
    struct hit repeat = layout.buttons[PS_REPEAT];
    enum repeat_mode initial = a->repeat;
    screen_motion(a, repeat.x + repeat.w / 2, repeat.y + repeat.h / 2);
    screen_button(a, true);
    screen_button(a, false);
    ok &= a->repeat != initial;
    screen_key(a, XKB_KEY_r);
    screen_key(a, XKB_KEY_R);
    a->screen = saved;
    return ok && a->repeat == initial;
}

// Exercise both views using --test's private app and real renderer.
static bool check_views(struct app *a, uint32_t *pixels) {
    struct controls *c = a->controls;
    open_menu(a, SCREEN_PICK);
    if (c->count != 1) return false; // No compositor in an offscreen run.
    choose(a, 0);
    if (c->sheet != SCREEN_HERE) return false;
    compose(a);
    if (a->nhits != PS_TARGETS) return false;
    struct player_layout layout;
    uint32_t *main_overlay = a->overlay;
    int w = a->width, h = a->height;
    screen_render(a, &layout, pixels, w, h, 1);
    if (a->overlay != main_overlay || a->nhits != PS_TARGETS || memcmp(a->hits, layout.buttons, sizeof layout.buttons))
        return false;
    for (int i = 0; i < w * h; i++) {
        uint32_t v = main_overlay[i];
        if (pixels[i] != ((v & 0xff00ff00u) | (v & 255) << 16 | (v >> 16 & 255))) return false;
    }
    if (!check_screen_input(a, layout)) return false;
    menu_key(a, XKB_KEY_Escape, 0, "");
    if (c->sheet != HIDDEN) return false;
    navigate(a, WIDGET_BOARD);
    compose(a);
    bool edit = false, recent = false;
    for (int i = 0; i < a->nhits; i++) {
        struct hit b = a->hits[i];
        edit |= b.action == OPEN_PANEL && b.data == WIDGET_EDIT;
        recent |= b.action == WIDGET_PLAY && b.data == W_HISTORY * CAP;
    }
    if (!edit || !recent) return false;
    open_menu(a, WIDGET_EDIT);
    choose(a, W_HISTORY);
    if (c->sheet != WIDGET_EDIT || c->view.hidden_widgets != (1u << W_HISTORY)) return false;
    choose(a, W_HISTORY);
    choose(a, W_COUNT);
    return c->sheet == HIDDEN && !c->view.hidden_widgets && a->page == WIDGET_BOARD;
}

// Start at desktop size, then shrink to the first width with a queue drawer.
static bool check_narrow_views(struct app *a, int scale) {
    struct controls *c = a->controls;
    command(a, CMD_MIX);
    compose(a);
    move_choice(a, c->count - 1);
    if (!ui_resize(a, 980 * scale, 632 * scale, scale)) return false;
    compose(a);
    if (c->shown >= c->count || !page_hit(a, MENU_CHOICE, c->cursor).w) return false;
    menu_key(a, XKB_KEY_Up, 0, NULL);
    compose(a);
    if (!page_hit(a, MENU_CHOICE, c->cursor).w) return false;

    // Open only the review. The track is readable, but not a third button.
    c->target = (struct song){.name="Between the Stars (Live at the Royal Albert Hall)",
                              .artist="The Night Ferries & The Northern Lights Orchestra"};
    c->cloud_op = CLOUD_MOVE_UP;
    c->row = 1;
    COPY(c->cloud_name, "Night drives");
    open_menu(a, CLOUD_EDIT_CONFIRM);
    compose(a);
    if (c->count < 3 || !page_hit(a, MENU_CHOICE, 0).w || !page_hit(a, MENU_CHOICE, 1).w ||
        page_hit(a, MENU_CHOICE, 2).w) return false;
    menu_key(a, XKB_KEY_Escape, 0, NULL);
    compose(a);
    struct hit row = page_hit(a, ROW, 0), artist = page_hit(a, SONG_ARTIST, 0);
    struct hit drawer = page_hit(a, QUEUE_ROW, 0), more = page_hit(a, TRACK_MENU, 0);
    struct hit tools = page_hit(a, COMMANDS, 0);
    if (!row.w || !artist.w || !drawer.w || !more.w || !tools.w || row.x + row.w > drawer.x ||
        tools.x + tools.w > drawer.x || artist.y <= row.y || artist.y + artist.h > row.y + row.h)
        return false;
    struct view v = {.a = a, .x = more.x + more.w / 2, .y = more.y + more.h / 2};
    if (hit_at(&v).action != TRACK_MENU) return false;

    // Keep the header actions visible and the last track fully on screen
    // when the keyboard moves beyond the collapsed collection header.
    a->page = LIBRARY;
    COPY(a->library_route, "playlists/p.demo");
    COPY(a->library_title, "Night drives");
    struct list *l = &a->tabs[LIBRARY];
    if (!list_reserve(l, 100)) return false;
    l->n = 100;
    ++l->revision;
    l->selected = l->first = 0;
    for (int i = 0; i < l->n; ++i) l->songs[i] = a->tabs[QUEUE].songs[i % 2];
    compose(a);
    struct hit rename = page_hit(a, OPEN_PANEL, CLOUD_RENAME_LIST);
    if (!rename.w || rename.x + rename.w > drawer.x) return false;
    l->first = 1;
    compose(a);
    l->selected = 98;
    dispatch_key(&v, XKB_KEY_Down, 0, NULL);
    compose(a);
    bool last = l->selected == 99 && page_hit(a, TRACK_MENU, 99).h == more.h;
    l->first = l->selected = 0;
    a->library_title[0] = 0;
    return last;
}

// Last offscreen test. Feed the real pointer handlers the drawer's hit map
// at both scales, including a tiny movement before the drag threshold.
static bool check_queue_drag(struct app *a) {
    a->page = QUEUE;
    a->have_song = a->mini = false;
    a->scroller = NULL;
    a->hide_side = a->controls->view.compact_side = false;
    a->controls->view.zoom = 100;
    a->controls->view.lyrics = false;
    a->controls->view.cider_queue_drawer = true;
    open_menu(a, HIDDEN);
    for (int scale = 1; scale <= 2; scale++) {
        if (!ui_resize(a, 1240 * scale, 860 * scale, scale)) return false;
        // The on-screen row, source index and keyboard focus must agree.
        a->page = LIBRARY;
        a->cider_view = (struct cider_view_state){0};
        COPY(a->library_route, "songs");
        struct list *songs = a->tabs + LIBRARY;
        ++songs->revision;
        songs->n = 3;
        songs->songs[0] = (struct song){.id="5", .name="Zed", .favorite=true};
        songs->songs[1] = (struct song){.id="6", .name="Bravo"};
        songs->songs[2] = (struct song){.id="7", .name="Ace", .favorite=true};
        struct view keyboard = {.a = a};
        action(&keyboard, (struct hit){.action = CIDER_VIEW_OP, .data = 10 + CIDER_SORT_NAME}, 1);
        action(&keyboard, (struct hit){.action = CIDER_VIEW_OP, .data = 0}, 2);
        compose(a);
        if (songs->selected != 2) return false;
        dispatch_key(&keyboard, XKB_KEY_Down, 0, NULL);
        if (songs->selected != 0) return false;
        dispatch_key(&keyboard, XKB_KEY_Home, 0, NULL);
        if (songs->selected != 2) return false;
        a->page = QUEUE;
        struct list *q = &a->tabs[QUEUE];
        q->first = q->selected = 0;
        q->n = 2;
        q->songs[0] = (struct song){.id="41", .name="First"};
        q->songs[1] = (struct song){.id="42", .name="Second", .artist="The Night Ferries"};
        a->queued[0] = a->queued[1] = Q_REQUEST;
        compose(a);
        struct hit from = {0}, to = {0};
        for (int i = 0; i < a->nhits; i++) {
            struct hit h = a->hits[i];
            if (h.action != QUEUE_ROW) continue;
            if (h.data == 0) to = h;
            if (h.data == 1) from = h;
        }
        if (!from.w || !to.w) return false;
        struct view v = {.a = a, .w = 1240, .h = 860, .inside = true,
                         .x = from.x + 12, .y = from.y + 12};
        click(&v, NULL, 1, 1, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
        point(&v, NULL, 2, wl_fixed_from_int(v.x + 3), wl_fixed_from_int(v.y));
        if (a->drop.dragging) return false;
        point(&v, NULL, 3, wl_fixed_from_int(to.x + 12), wl_fixed_from_int(to.y + 8));
        if (!a->drop.dragging || a->drop.before != 0) return false;
        compose(a);
        click(&v, NULL, 4, 4, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
        if (a->drop.dragging || a->have_song || q->n != 2 || strcmp(q->songs[0].id, "42")) return false;
        action(&v, (struct hit){.action = CLEAR_QUEUE}, 5);
        if (q->n || !queue_can_undo(a)) return false;
        compose(a);
        struct hit undo = {0};
        for (int i = 0; i < a->nhits; ++i)
            if (a->hits[i].action == UNDO_QUEUE) undo = a->hits[i];
        if (!undo.w) return false;
        if (scale == 1) action(&v, undo, 6);
        else dispatch_key(&v, XKB_KEY_z, 1, NULL);
        if (queue_can_undo(a) || q->n != 2 || strcmp(q->songs[0].id, "42") ||
            strcmp(q->songs[1].id, "41") || a->have_song) return false;
        if (!check_narrow_views(a, scale)) return false;
    }
    return true;
}

// Use a full shelf so both the last cover and the pager can be hit-tested
// after live resizes. Exercise the top-player preference with the queue open.
static bool check_responsive_home(struct app *a) {
    struct preferences *p = &a->controls->view;
    a->page = DISCOVER;
    a->hide_side = a->mini = p->compact_side = p->lyrics = false;
    a->motion = NULL;
    a->scroller = NULL;
    p->auto_scale = true;
    p->zoom = 100;
    p->cider_player_layout = 1;
    open_menu(a, HIDDEN);
    if (!a->editorial && !(a->editorial = editorial_open())) return false;
    struct editorial_hub *home = &a->editorial->hubs[HUB_HOME];
    home->n_shelves = 1;
    struct editorial_shelf *shelf = &home->shelves[0];
    COPY(shelf->title, "Recently Played");
    shelf->kind = SHELF_CARDS;
    shelf->n = EDITORIAL_MAX_ITEMS;
    a->tabs[DISCOVER].first = 0;
    static const int sizes[][4] = {
        {680, 476, 1, 0}, {820, 632, 2, 0}, {980, 720, 1, 1}, {1240, 860, 1, 0},
        {1080, 1920, 1, 0}, {2560, 1340, 1, 0}, {1920, 1080, 2, 0}, {3440, 1440, 1, 1},
    };
    for (unsigned i = 0; i < LEN(sizes); i++) {
        int w = sizes[i][0], h = sizes[i][1], scale = sizes[i][2];
        p->cider_queue_drawer = sizes[i][3];
        if (!ui_resize(a, w * scale, h * scale, scale)) return false;
        shelf->scroll_off = shelf->n - 1;
        compose(a);
        struct hit play = page_hit(a, PLAY, 0), next = page_hit(a, EDITORIAL_NEXT, 0);
        struct hit last = page_hit(a, EDITORIAL_ITEM, shelf->n - 1);
        if (!play.w || !next.w || !last.w || last.x + last.w != next.x + next.w ||
            last.x + last.w > ui_coord(a, w) || (w == 2560 && shelf->n - shelf->scroll_off < 8))
            return false;
        struct view pointer = {.a = a, .w = w, .h = h,
                               .x = (last.x + last.w / 2) * zoom(a) / 100,
                               .y = (last.y + last.h / 2) * zoom(a) / 100};
        struct hit found = hit_at(&pointer);
        if (found.action != last.action || found.data != last.data) return false;
    }
    // Selecting Stage must respect the drawer preference. Probe the
    // actual top toggle and the bottom seekbar on the same rendered frame.
    struct home_record *r = &a->editorial->record;
    if (!list_reserve(&r->tracks, 4)) return false;
    r->complete = true;
    r->tracks.n = 4;
    COPY(r->id, "7654");
    shelf->items[0] = (struct editorial_item){.kind=ED_ITEM_ALBUM, .name="Test record", .id="7654", .art="art"};
    for (int i = 0; i < r->tracks.n; ++i)
        r->tracks.songs[i] = (struct song){.name="Sample", .artist="Artist", .duration=201};
    a->have_song = a->playing = true;
    a->duration = 201;
    a->position = 15;
    a->decorated = true;
    for (int player = 0; player < 3; ++player) {
        p->cider_player_layout = player;
        p->cider_queue_drawer = false;
        if (!ui_resize(a, 1460, 856, 1)) return false;
        compose(a);
        struct hit play = page_hit(a, PLAY, 0), seek = page_hit(a, SEEK, 0);
        if (!play.w || !seek.w || (play.y < 78) != (player == 1) ||
            !page_hit(a, HOME_TRACK, 3).w || !page_hit(a, HOME_QUEUE, 0).w ||
            !page_hit(a, SIDE_NAV, CIDER_NAV_SONGS).w || !page_hit(a, FOCUS, 1).w ||
            queue_drawer_at(a, 1330, 220)) return false;
        if (player == 2 && (seek.y >= play.y || seek.w < 1000)) return false;
        struct hit toggle = page_hit(a, PREF_ACTION, PR_CO_QUEUE_DRAWER);
        if (!toggle.w) return false;
        struct view v = {.a=a, .w=1460, .h=856};
        action(&v, toggle, 0);
        compose(a);
        if (!queue_drawer_at(a, 1330, 220) || page_hit(a, HOME_TRACK, 3).w ||
            !page_hit(a, HOME_TRACK, 0).w || !page_hit(a, PLAY, 0).w) return false;
        action(&v, toggle, 0);
        compose(a);
        if (queue_drawer_at(a, 1330, 220) || !page_hit(a, HOME_TRACK, 3).w) return false;
    }
    return true;
}

static bool view_target(struct view *v, enum action op, int data) {
    struct hit h = page_hit(v->a, op, data);
    int z = zoom(v->a);
    if (!h.w || !h.h || h.x < 0 || h.y < 0 || (h.x + h.w) * z > (int)v->w * 100 ||
        (h.y + h.h) * z > (int)v->h * 100) return false;
    v->x = (h.x + h.w / 2) * z / 100;
    v->y = (h.y + h.h / 2) * z / 100;
    struct hit found = hit_at(v);
    return found.action == op && found.data == data;
}
// The partial clock update must cover all changes, including the edge
// of the software glass. Compare the resulting screen with a fresh frame.
static bool check_lcd_tick(struct app *a) {
    size_t bytes = (size_t)a->width * a->height * sizeof(uint32_t);
    uint32_t *frames = malloc(2 * bytes);
    if (!frames) return false;
    double position = a->position;
    a->position = 180;
    compose(a);
    int hits = a->nhits;
    unsigned lenses = a->count;
    ui_flatten(a, frames, true, NULL);
    int32_t rect[4];
    a->position = 4;
    bool same = compose_progress(a, rect) && a->nhits == hits && a->count == lenses &&
                rect[3] < (int)a->height / 4;
    if (same) {
        ui_flatten(a, frames, true, rect);
        compose(a);
        uint32_t *full = frames + bytes / sizeof *frames;
        ui_flatten(a, full, true, NULL);
        same = !memcmp(frames, full, bytes);
    }
    a->position = position;
    free(frames);
    return same;
}
// Use the actual transport, including the 1440 logical pixel window with
// lyrics shown that used to hide Repeat. Check both the hit and the mode.
static bool check_transports(struct app *a) {
    struct preferences *p = &a->controls->view;
    static const int widths[] = {800, 980, 1200, 1440};
    a->hide_side = a->mini = p->compact_side = p->cider_queue_drawer = false;
    a->motion = NULL;
    a->scroller = NULL;
    a->page = DISCOVER;
    a->repeat = REPEAT_OFF;
    a->have_song = true;
    a->duration = 220;
    p->sidebar_collapsed = p->hidden_places = 0;
    p->auto_scale = true;
    p->zoom = 100;
    open_menu(a, HIDDEN);
    for (unsigned i = 0; i < LEN(widths); ++i) {
        int w = widths[i], h = i == 0 ? 560 : 778, scale = w == 1440 ? 2 : 1;
        a->decorated = w != 980;
        p->lyrics = w == 1440;
        p->hide_empty = false;
        if (!ui_resize(a, w * scale, h * scale, scale)) return false;
        struct view v = {.a = a, .w = w, .h = h, .inside = true};
        for (int player = 0; player < 3; ++player) {
            p->cider_player_layout = player;
            if (player == 1 && w >= 1200) {
                p->lyrics = false;
                if (!check_lcd_tick(a)) {
                    fprintf(stderr, "Mojave progress repaint failed at %d\n", w);
                    return false;
                }
                p->lyrics = w == 1440;
            }
            for (int click_no = 1; click_no <= 3; ++click_no) {
                compose(a);
                if (!view_target(&v, VOLUME, 0) || !view_target(&v, COMMAND, CMD_MUTE) ||
                    !view_target(&v, NEXT, 0) || !view_target(&v, SEEK, 0) ||
                    !view_target(&v, REPEAT, 0)) return false;
                if (w == 1440 && player == 1 && page_hit(a, REPEAT, 0).y >= 78) return false;
                click(&v, NULL, 1, 1, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
                click(&v, NULL, 2, 2, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
                if ((int)a->repeat != click_no % 3) return false;
            }
            for (int id = 0; id < CIDER_NAV_ITEM_COUNT; ++id)
                if (!view_target(&v, SIDE_NAV, id)) return false;
            for (int section = 0; section < CIDER_NAV_SECTION_COUNT; ++section)
                if (!view_target(&v, SIDE_SECTION, section)) return false;
            if (!view_target(&v, PLAYLIST_LIST, 0)) return false;
        }
    }
    return true;
}

// Check the real hit map after layout, including compact chrome, a docked
// queue and auto zoom. Hidden margin rows must stay reachable from Index.
static bool check_music_index(struct app *a) {
    struct controls *c = a->controls;
    struct preferences *p = &c->view;
    static const char *const labels[] = {
        "Home", "New", "Radio", "Concerts", "Videos",
        "Recently Added", "Songs", "Albums", "Artists", "Genres", "Podcasts", "Downloads", "History",
        "Create New", "All Playlists", "Favourite Songs"
    };
    static const int sizes[][3] = {{800,560,1}, {980,632,2}, {1460,856,1}, {2560,1340,1}};
    a->page = LIBRARY;
    COPY(a->library_route, "songs");
    a->have_song = a->mini = p->lyrics = false;
    a->motion = NULL;
    a->scroller = NULL;
    p->auto_scale = true;
    p->zoom = 100;
    for (unsigned step = 0; step < LEN(sizes); ++step) {
        int w = sizes[step][0], h = sizes[step][1], scale = sizes[step][2];
        struct view v = {.a = a, .w = w, .h = h, .inside = true};
        a->decorated = step > 1;
        p->compact_side = step == 3;
        p->sidebar_collapsed = step < 2 ? 7 : 0;
        p->hidden_places = step < 2 ? 255 : 0;
        a->hide_side = !step;
        p->cider_queue_drawer = step == 1;
        p->cider_player_layout = step == 2 ? 1 : step == 1 ? 2 : 0;
        if (!ui_resize(a, w * scale, h * scale, scale)) return false;
        open_menu(a, HIDDEN);
        compose(a);
        if (step >= 2)
            for (unsigned i = 0; i < LEN(labels); ++i)
                if (!view_target(&v, SIDE_NAV, i)) return false;
        if (step == 2) {
            // The ellipsis opens the menu independently of the chapter heading.
            struct hit chapter = page_hit(a, SIDE_SECTION, 2);
            struct hit menu = page_hit(a, PLAYLIST_LIST, 0);
            if (chapter.x + chapter.w > menu.x || !view_target(&v, SIDE_SECTION, 2)) return false;
            action(&v, hit_at(&v), 0);
            compose(a);
            if (page_hit(a, SIDE_NAV, CIDER_NAV_CREATE_PL).w || !view_target(&v, SIDE_NAV, CIDER_NAV_SONGS) ||
                !view_target(&v, PLAYLIST_LIST, 0)) return false;
            action(&v, hit_at(&v), 0);
            if (c->sheet != PLAYLIST_PICK) return false;
            open_menu(a, HIDDEN);
            compose(a);
            if (!view_target(&v, SIDE_SECTION, 2)) return false;
            action(&v, hit_at(&v), 0);
            compose(a);
            if (!view_target(&v, SIDE_NAV, CIDER_NAV_CREATE_PL)) return false;
        }
        if (!view_target(&v, OPEN_PANEL, MUSIC_INDEX)) return false;
        action(&v, hit_at(&v), 0);
        compose(a);
        if (c->sheet != MUSIC_INDEX || c->count < (int)LEN(labels)) return false;
        for (unsigned i = 0; i < LEN(labels); ++i) {
            const struct choice *row = &c->items[i];
            if (row->op != OPEN_DESTINATION || row->argument != (int)i || strcmp(row->title, labels[i]) ||
                !view_target(&v, MENU_CHOICE, i)) return false;
        }
        menu_key(a, XKB_KEY_Right, 0, "");
        if (c->cursor != CIDER_NAV_RECENTLY_ADDED) return false;
        menu_key(a, XKB_KEY_Right, 0, "");
        if (c->cursor != CIDER_NAV_CREATE_PL) return false;
        menu_key(a, XKB_KEY_Return, 0, "");
        if (c->sheet != NEW_LIST) return false;
    }
    open_menu(a, MUSIC_INDEX);
    choose(a, CIDER_NAV_PODCASTS);
    compose(a);
    if (a->page != LIBRARY || strcmp(a->library_route, "podcasts") || !page_hit(a, OPEN_PODCASTS, 0).w)
        return false;
    open_menu(a, MUSIC_INDEX);
    choose(a, CIDER_NAV_HISTORY);
    return a->page == HISTORY && c->sheet == HIDDEN;
}
