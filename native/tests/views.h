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
