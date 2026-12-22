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
    if (pages_custom(a) || !page_hit(a, TRACK_MENU, 0).w || !page_press(&v, edit) ||
        !page_press(&v, PAGE_OP(PA_SHOW, SEC_ALBUMS)) ||
        !page_press(&v, PAGE_OP(PA_STYLE, SEC_ALBUMS)) ||
        !page_press(&v, PAGE_OP(PA_COUNT, SEC_TOP_SONGS))) return false;
    struct page_layout *layout = pages_layout(a);
    if (!page_layout_row(layout, SEC_ALBUMS) || layout->top_songs != 5) return false;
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
    if (layout->order[0] != SEC_ALBUMS || layout->top_songs != 5 ||
        !page_layout_shown(layout, SEC_ALBUMS) || !page_layout_row(layout, SEC_ALBUMS)) return false;
    a->pages->scroll = 10000;
    compose(a);
    if (!page_hit(a, TRACK_MENU, 0).w || !page_hit(a, FAVORITE, 0).w) return false;
    a->pages->scroll = 0;
    compose(a);
    if (!page_press(&v, edit) || !page_press(&v, PAGE_OP(PA_RESET, 0)) || !page_press(&v, edit) ||
        pages_custom(a)) return false;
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
