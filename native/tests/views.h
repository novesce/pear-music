// SPDX-License-Identifier: GPL-3.0-only
// Exercise both views using --test's private app and real renderer.
static bool check_views(struct app *a, uint32_t *pixels) {
    struct controls *c = a->controls;
    open_menu(a, SCREEN_PICK);
    if (c->count != 1) return false; // No compositor in an offscreen run.
    choose(a, 0);
    if (c->sheet != SCREEN_HERE) return false;
    compose(a);
    if (a->nhits != 5) return false;
    struct player_layout layout;
    uint32_t *main_overlay = a->overlay;
    int w = a->width, h = a->height;
    screen_render(a, &layout, pixels, w, h, 1);
    if (a->overlay != main_overlay || a->nhits != 5 || memcmp(a->hits, layout.buttons, sizeof layout.buttons))
        return false;
    for (int i = 0; i < w * h; i++) {
        uint32_t v = main_overlay[i];
        if (pixels[i] != ((v & 0xff00ff00u) | (v & 255) << 16 | (v >> 16 & 255))) return false;
    }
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

// Last offscreen test. Feed the real pointer handlers the drawer's hit map
// at both scales, including a tiny movement before the drag threshold.
static bool check_queue_drag(struct app *a) {
    a->page = QUEUE;
    a->have_song = a->mini = false;
    a->scroller = NULL;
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
        q->songs[1] = (struct song){.id="42", .name="Second"};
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
    }
    return true;
}
