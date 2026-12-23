// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c so the desktop Preferences page can use the very same
// clipped raster and input geometry as the library and playback controls.
#include "studio.h"
#include "apple_api.h"
#include "discord.h"

static void pref_link(struct app *a, int x, int y, int width, enum icon_id glyph, const char *label,
                      enum action act, int arg) {
    feedback(a, act, arg, x - 6, y - 18, width + 12, 36, 2);
    icon(a, x + 9, y, 17, glyph, WHITE);
    text(a, x + 25, y + 5, width - 25, 14, WHITE, label, true);
    reg(a, x - 6, y - 18, width + 12, 36, act, arg);
}
// A section is part of the page, with a number in the margin and a
// rule along its top. Only the floating table of contents needs a lens.
static void pref_heading(struct app *a, int x, int y, int width, int index, const char *title) {
    rule_h(a, x, y, width, RULE_STRONG);
    accent_bar(a, x, y, 40);
    home_index(a, x, y + 18, 52, index + 1);
    text(a, x + 56, y + 42, width - 56, width < 540 ? 23 : 26, WHITE, title, true);
}
static void pref_subhead(struct app *a, int x, int y, int width, const char *title) {
    rule_h(a, x + 21, y, width - 42, RULE_SOFT);
    text(a, x + 21, y + 44, width - 42, 19, WHITE, title, true);
}
static void pref_switch(struct app *a, int x, int y, int width, const char *title, bool on, int arg) {
    int end = x + width;
    if (a->ui->clip_bottom && (y + 16 <= a->ui->clip_top || y - 16 >= a->ui->clip_bottom)) return;
    text(a, x, y + 5, width - 56, 15, WHITE, title, arg == PR_GLASS);
    float travel = motion_switch(a->motion, arg, on);
    uint32_t track = PAINT(TEXT_INK, 69), active = LIME;
    int amount = clamp((int)lroundf(256 * travel), 0, 256);
    uint32_t tint = 0;
    for (int i = 0; i < 32; i += 8)
        tint |= ((((track >> i) & 255) * (256 - amount) + ((active >> i) & 255) * amount) >> 8) << i;
    highlight(a, end - 43, y - 10, 40, 20, 10, tint);
    ring(a, end - 43, y - 10, 40, 20, 10, 1, RULE_SOFT);
    feedback(a, arg < 0 ? COMMAND : PREF_ACTION, arg < 0 ? -arg : arg, end - 43, y - 10, 40, 20, 10);
    int kx = end - 40 + (int)lroundf(20 * travel);
    box(a, kx, y - 7, 14, 14, 7, on ? on_accent(LIME) : WHITE);
    reg(a, x, y - 16, width, 32, arg < 0 ? COMMAND : PREF_ACTION, arg < 0 ? -arg : arg);
}
static void pref_slider(struct app *a, int x, int y, int width, const char *title, int amount, int id) {
    bool wide = id == PR_OPACITY || id == PR_SIDEBAR || id == PR_PLAYER_ROUND || id == PR_BACKDROP ||
                id == PR_LYRIC_GLOW || id == PR_LYRIC_LIFT ||
                (id >= PR_OPT_REFRACT && id <= PR_OPT_ANGLE);
    int start = x + (wide ? 139 : 113), len = width - (start - x) - 61;
    int min = id == PR_OPACITY ? 55 : id == PR_SCROLL_SPEED ? SCROLL_MIN : 0;
    int max = 100;
    if (id == PR_TEXT_PERCENT) min = 60, max = 200;
    if (id == PR_LEAD_TIME) max = 800;
    if (id == PR_FRAME_LIMIT) min = 15, max = 240;
    int pos = (clamp(amount, min, max) - min) * len / (max - min);
    char label[16];
    if (id == PR_LEAD_TIME)
        snprintf(label, sizeof label, "%d ms", amount);
    else if (id == PR_FRAME_LIMIT)
        snprintf(label, sizeof label, "%d", amount);
    else if (id == PR_OPT_ANGLE)
        snprintf(label, sizeof label, "%d°", (amount * 36 + 5) / 10);
    else
        snprintf(label, sizeof label, "%d%%", amount);
    text(a, x, y + 5, start - x - 9, 14, WHITE, title, false);
    text_tab(a, x + width - 49, y + 5, 52, 13, GRAY, label, false);
    box(a, start, y - 1, len, 2, 0, RULE_STRONG);
    box(a, start, y - 1, pos, 2, 0, LIME);
    box(a, start + pos - 3, y - 7, 6, 14, 1, a->glass ? 0xffffffffu : LIME);
    ring(a, start + pos - 3, y - 7, 6, 14, 1, 1, RULE_STRONG);
    reg(a, start - 8, y - 15, len + 16, 30, PREF_SLIDER, id);
}
// Keep each label inside its own hit target, including at enlarged UI scales.
static void pref_segment_label(struct app *a, int x, int baseline, int width, int px,
                               const char *label, bool on) {
    int lw = ui_coord(a, advance(a, label, label + strlen(label), pixels(a, px)) / (int)a->scale);
    if (lw > width - 6 && px > 12) {
        --px;
        lw = ui_coord(a, advance(a, label, label + strlen(label), pixels(a, px)) / (int)a->scale);
    }
    int inset = clamp((width - lw) / 2, 3, width / 2);
    text(a, x + inset, baseline, width - inset - 3, px, on ? WHITE : GRAY, label, on);
}
// Use the same text tabs for small choices, glass recipes and advanced
// settings. The whole cell is clickable, including the space between words.
static void pref_tabs(struct app *a, int x, int y, int w, const char *const *labels,
                      int n, int selected, int first) {
    rule_h(a, x, y + 16, w, RULE_SOFT);
    for (int i = 0; i < n; ++i) {
        int left = x + w * i / n, width = w * (i + 1) / n - w * i / n;
        feedback(a, PREF_ACTION, first + i, left, y - 17, width, 35, 2);
        if (i == selected) accent_bar(a, left, y + 15, width);
        pref_segment_label(a, left, y + 5, width, width < 74 ? 12 : 13, labels[i], i == selected);
        reg(a, left, y - 17, width, 35, PREF_ACTION, first + i);
    }
}
static void pref_choice(struct app *a, int x, int y, int width, const char *title, const char *const *labels,
                        int n, int selected, int first) {
    int title_room = clamp(measure(a, title, title + strlen(title), 15) + 16, 104, 168);
    int bar = clamp(n * 96, 144, width - title_room);
    text(a, x, y + 5, width - bar - 10, 15, WHITE, title, false);
    pref_tabs(a, x + width - bar, y, bar, labels, n, selected, first);
}
// Nudges the lyrics a tenth of a second at a time; the value resets them.
static void pref_offset(struct app *a, int x, int y, int width) {
    int ms = a->controls->view.lyric_offset, end = x + width;
    char value[32] = "On time";
    if (ms) snprintf(value, sizeof value, "%d.%02d s %s", abs(ms) / 1000, (abs(ms) % 1000) / 10, ms > 0 ? "earlier" : "later");
    text(a, x, y + 5, width - 250, 15, WHITE, "Timing", false);
    int vw = 124, minus = end - 36 - 8 - vw - 8 - 36;
    box(a, minus, y - 18, 36, 36, 18, EDGE);
    feedback(a, PREF_ACTION, PR_LATER, minus, y - 18, 36, 36, 18);
    box(a, minus + 12, y - 1, 12, 2, 1, WHITE);
    reg(a, minus, y - 18, 36, 36, PREF_ACTION, PR_LATER);
    int lw = ui_coord(a, advance(a, value, value + strlen(value), pixels(a, 14)) / (int)a->scale);
    int vx = minus + 44;
    text(a, vx + (vw - lw) / 2, y + 5, vw, 14, ms ? LIME : GRAY, value, ms != 0);
    reg(a, vx, y - 18, vw, 36, PREF_ACTION, PR_ON_TIME);
    box(a, end - 36, y - 18, 36, 36, 18, EDGE);
    feedback(a, PREF_ACTION, PR_EARLIER, end - 36, y - 18, 36, 36, 18);
    icon(a, end - 18, y, 14, ICON_PLUS, WHITE);
    reg(a, end - 36, y - 18, 36, 36, PREF_ACTION, PR_EARLIER);
}
static int layout_height(const struct app *a) {
    bool no_round = a->controls->view.docked_player || a->controls->view.cider_player_layout == 1;
    return no_round ? 598 : 638;
}
static void pref_layout(struct app *a, int x, int y, int w) {
    const struct preferences *p = &a->controls->view;
    static const char *const places[] = {"Below title", "Top right"};
    static const char *const playouts[] = {"Bottom dock", "Mojave LCD", "Stage"};
    static const char *const hlayouts[] = {"Feature", "Shelves"};
    x += 21;
    w -= 42;
    y += 84;
    pref_choice(a, x, y, w, "Player layout", playouts, 3, clamp(p->cider_player_layout, 0, 2), PR_CO_PLAYER_LAYOUT);
    y += 40;
    pref_switch(a, x, y, w, "Show Up next on the right", p->cider_queue_drawer,
                PR_CO_QUEUE_DRAWER);
    y += 40;
    pref_choice(a, x, y, w, "Home layout", hlayouts, 2, clamp(p->cider_home_layout, 0, 1), PR_CO_HOME_LAYOUT);
    y += 40;
    pref_switch(a, x, y, w, "Floating player", !p->docked_player, PR_FLOATING);
    if (!p->docked_player && p->cider_player_layout != 1) {
        y += 40;
        pref_slider(a, x, y, w, "Player roundness", p->player_round, PR_PLAYER_ROUND);
    }
    pref_switch(a, x, y + 40, w, "Large page titles", !p->small_titles, PR_TITLES);
    pref_choice(a, x, y + 80, w, "Play and Shuffle", places, 2, p->header_right, PR_HEADER_BELOW);
    pref_switch(a, x, y + 120, w, "Icons in menus", !p->plain_menus, PR_MENU_ICONS);
    pref_switch(a, x, y + 160, w, "Compact sidebar", p->compact_side, PR_COMPACT_SIDE);
    pref_switch(a, x, y + 200, w, "Window controls on the left", p->controls_left, PR_CONTROLS_LEFT);
    pref_switch(a, x, y + 240, w, "Show audio quality in the player", p->show_quality, PR_QUALITY);
    pref_switch(a, x, y + 280, w, "Playlist artwork in the sidebar", !p->plain_playlists, PR_PLAYLIST_ART);
    // Two rows that open a list: the page Pear opens at, and the sidebar's items.
    text(a, x, y + 325, w - 200, 15, WHITE, "Open at startup", false);
    int cw = 170;
    pref_link(a, x + w - cw, y + 320, cw - 6, ICON_COMPASS, start_names[clamp(p->start_page, 0, START_COUNT - 1)],
              OPEN_PANEL, START_PICK);
    text(a, x, y + 365, w - 200, 15, WHITE, "Sidebar items", false);
    char shown[32];
    int on = 8 - __builtin_popcount(p->hidden_places & 255);
    snprintf(shown, sizeof shown, "%d of 8 shown", on);
    pref_link(a, x + w - cw, y + 360, cw - 6, ICON_LIST, shown, OPEN_PANEL, SIDEBAR_ITEMS);
}
enum { LYRICS_CARD = 1384, ACCESS_CARD = 262 };
static void pref_song_offset(struct app *a, int x, int y, int width) {
    int ms = song_offset_ms(a), end = x + width;
    char value[32] = "Same as global";
    if (ms) snprintf(value, sizeof value, "%d.%02d s %s", abs(ms) / 1000, (abs(ms) % 1000) / 10, ms > 0 ? "earlier" : "later");
    text(a, x, y + 5, width - 250, 15, WHITE, "This song", false);
    int vw = 124, minus = end - 36 - 8 - vw - 8 - 36;
    box(a, minus, y - 18, 36, 36, 18, EDGE);
    feedback(a, PREF_ACTION, PR_SONG_LATER, minus, y - 18, 36, 36, 18);
    box(a, minus + 12, y - 1, 12, 2, 1, WHITE);
    reg(a, minus, y - 18, 36, 36, PREF_ACTION, PR_SONG_LATER);
    int lw = ui_coord(a, advance(a, value, value + strlen(value), pixels(a, 14)) / (int)a->scale);
    int vx = minus + 44;
    text(a, vx + (vw - lw) / 2, y + 5, vw, 14, ms ? LIME : GRAY, value, ms != 0);
    reg(a, vx, y - 18, vw, 36, PREF_ACTION, PR_SONG_ON_TIME);
    box(a, end - 36, y - 18, 36, 36, 18, EDGE);
    feedback(a, PREF_ACTION, PR_SONG_EARLIER, end - 36, y - 18, 36, 36, 18);
    icon(a, end - 18, y, 14, ICON_PLUS, WHITE);
    reg(a, end - 36, y - 18, 36, 36, PREF_ACTION, PR_SONG_EARLIER);
}
static void pref_lyrics(struct app *a, int x, int y, int w) {
    const struct preferences *p = &a->controls->view;
    static const char *const pins[] = {"Off", "Source", "All"};
    static const char *const styles[] = {"Spring", "Bloom"};
    static const char *const romans[] = {"Off", "Under line", "Replace"};
    x += 21;
    w -= 42;
    pref_offset(a, x, y + 84, w);
    text(a, x, y + 116, w, 13, GRAY, "Adjust in 50 ms steps, up to 5 seconds either way.", false);
    pref_song_offset(a, x, y + 150, w);
    pref_choice(a, x, y + 190, w, "Style", styles, 2, clamp(p->lyric_style, 0, 1), PR_STYLE);
    pref_choice(a, x, y + 230, w, "Romanization", romans, 3, clamp(p->roman_display, 0, 2), PR_ROMAN);
    pref_slider(a, x, y + 270, w, "Text size", p->lyric_percent, PR_TEXT_PERCENT);
    pref_switch(a, x, y + 310, w, "Find lyrics online, Apple Music first", !p->no_auto_lyrics, PR_AUTO_LYRICS);
    pref_switch(a, x, y + 350, w, "Soften lines away from the singer", !p->sharp_lyrics, PR_SOFT_LYRICS);
    pref_switch(a, x, y + 390, w, "Fade away previous lines", p->drop_sung, PR_SUNG);
    pref_switch(a, x, y + 430, w, "Keep overlapping lines visible", p->keep_overlap, PR_KEEP_OVERLAP);
    pref_switch(a, x, y + 470, w, "Background vocal pop-out in Bloom", !p->no_bg_pop, PR_BG_POP);
    pref_switch(a, x, y + 510, w, "Show line times on hover", !p->no_times, PR_TIMES);
    pref_switch(a, x, y + 550, w, "Highlight on hover", !p->no_hover_box, PR_HOVER_BOX);
    pref_switch(a, x, y + 590, w, "Hide lyrics when a song has none", p->hide_empty, PR_HIDE_EMPTY);
    pref_slider(a, x, y + 630, w, "Lyrics backdrop", p->backdrop, PR_BACKDROP);
    pref_slider(a, x, y + 670, w, "Word glow", p->lyric_glow, PR_LYRIC_GLOW);
    pref_slider(a, x, y + 710, w, "Word lift", p->lyric_lift, PR_LYRIC_LIFT);
    // Spicy Lyrics' own options, with its defaults.
    static const char *const joins[] = {"Off", "All", "Even", "Held"};
    pref_choice(a, x, y + 750, w, "Join split words", joins, 4, clamp(p->join_words, 0, 3), PR_JOIN);
    pref_switch(a, x, y + 790, w, "Keep syllable pace", p->syllable_pace, PR_SYLLABLE_PACE);
    pref_switch(a, x, y + 830, w, "Duet lines lean apart", !p->no_duet_inset, PR_DUET_INSET);
    pref_switch(a, x, y + 870, w, "Smooth scrolling", p->smooth_scroll, PR_SMOOTH_SCROLL);
    pref_switch(a, x, y + 910, w, "Early scroll", p->early_scroll, PR_EARLY_SCROLL);
    pref_slider(a, x, y + 950, w, "Scroll lead", p->early_ms, PR_LEAD_TIME);
    pref_switch(a, x, y + 990, w, "Seek a little early on a line click", !p->no_seek_fade, PR_SEEK_FADE);
    pref_switch(a, x, y + 1030, w, "Show return to active line", !p->hide_return, PR_ACTIVE_BUTTON);
    pref_switch(a, x, y + 1070, w, "Auto-scroll untimed lyrics at an even pace", p->static_scroll, PR_STATIC_SCROLL);
    pref_switch(a, x, y + 1110, w, "Align credits with the last singer", p->follow_credit, PR_FOLLOW_CREDIT);
    pref_choice(a, x, y + 1150, w, "Pin credits", pins, 3, p->pin_credit, PR_PIN_CREDIT);
    pref_switch(a, x, y + 1190, w, "Limit frame rate", p->fps_cap != 0, PR_FRAME_TOGGLE);
    pref_slider(a, x, y + 1230, w, "FPS cap", p->fps_limit, PR_FRAME_LIMIT);
    pref_switch(a, x, y + 1270, w, "Wider line spacing in Spring", !p->tight_spring, PR_SPRING_SPACING);
    int half = (w - 12) / 2;
    pref_link(a, x + 6, y + 1320, half - 12, ICON_RELOAD, "Reload lyrics", PREF_ACTION, PR_RELOAD_LYRICS);
    pref_link(a, x + half + 18, y + 1320, half - 12, ICON_CLOSE, "Clear cached lyrics", PREF_ACTION, PR_FORGET_LYRICS);
}
static void pref_access(struct app *a, int x, int y, int w) {
    const struct preferences *p = &a->controls->view;
    pref_switch(a, x + 21, y + 84, w - 42, "Bold text", p->bold, PR_BOLD);
    pref_switch(a, x + 21, y + 124, w - 42, "Higher contrast", p->contrast, PR_CONTRAST);
    pref_switch(a, x + 21, y + 164, w - 42, "Legacy mode: draw without the GPU", p->legacy, PR_LEGACY);
    text(a, x + 21, y + 192, w - 42, 13, GRAY,
         a->legacy ? "On now. Glass uses software effects. Restart to change."
                   : "For older or GPU-less computers. Takes effect after a restart.",
         false);
    pref_switch(a, x + 21, y + 224, w - 42, "Screen reader bridge (AT-SPI2)", p->a11y_enabled, PR_A11Y_BRIDGE);
}
enum { CONNECTIONS_HEIGHT = 268 };
static void pref_connections(struct app *a, int x, int y, int w) {
    const struct ff_state *f = firefox_state(a->ff);
    x += 21;
    w -= 42;
    y += 22;
    text(a, x, y + 66, w - 126, 14, WHITE,
         apple_api_enabled(a) ? "Apple Music API" : "Apple Music via Firefox", false);
    pref_link(a, x + w - 106, y + 61, 106, ICON_USER, "Set up API", COMMAND, CMD_API);
    text(a, x, y + 115, w - 170, 14, WHITE, "Subscription playback", false);
    pref_link(a, x + w - 140, y + 110, 140, ICON_PLAY,
              f && f->account == FF_SIGNED_OUT ? "Player sign-in" : "Player account", LOGIN, 0);
    text(a, x, y + 164, w - 150, 14, WHITE, "Firefox", false);
    pref_link(a, x + w - 132, y + 159, 132, ICON_SETTINGS, "Private Gecko", OPEN_PANEL, GECKO_PANEL);
    for (int i = 0; i < 3; ++i)
        rule_h(a, x, y + 85 + i * 49, w, FAINT);
    pref_link(a, x, y + 208, 135, ICON_SETTINGS, "Music tools", COMMAND, CMD_TOOLS);
    char market[44];
    snprintf(market, sizeof market, "Region · %c%c", toupper(a->market[0]), toupper(a->market[1]));
    pref_link(a, x + w - 121, y + 208, 121, ICON_GLOBE, market, MARKET, 0);
}
static int appearance_height(struct app *a) {
    struct preferences *p = &a->controls->view;
    int fine_h = p->fine ? 196 + (p->glass_pro ? 514 : 0) : 0;
    return PREF_GLASS_Y + (a->glass ? 176 + fine_h : 0) + (p->translucent ? 75 : 0) + 417;
}
static void pref_appearance(struct app *a, int x, int y, int w) {
    struct controls *c = a->controls;
    struct preferences *p = &c->view;
    x += 21;
    w -= 42;
    text(a, x, y + 92, w - 222, 15, WHITE, "Theme preset", false);
    pref_link(a, x + w - 193, y + 87, 89, ICON_OPEN, "Import", OPEN_PANEL, PREF_IMPORT);
    pref_link(a, x + w - 84, y + 87, 82, ICON_DOWNLOAD, "Export", OPEN_PANEL, PREF_EXPORT);
    box(a, x, y + 115, w, 1, 0, FAINT);
    int step = clamp((w - 231) / 7, 23, 33), size = step - 6;
    int start = x + w - 153 - 7 * step;
    if (w < 404) {
        start = x + 97;
        step = (w - 183) / 7;
        size = step - 5;
    }
    text(a, x, y + 150, start - x - 5, 14, WHITE, "Accent color", false);
    for (int i = 0; i < 7; i++) {
        int left = start + i * step;
        box(a, left, y + 145 - size / 2, size, size, 2, swatches[i]);
        ring(a, left, y + 145 - size / 2, size, size, 2, 1, RULE_SOFT);
        if (c->theme.original[0] == swatches[i])
            icon(a, left + size / 2, y + 145, 15, ICON_CHECK, on_accent(swatches[i]));
        reg(a, left - 2, y + 128, step, 34, PREF_ACTION, PR_COLOR + i);
    }
    int field = start + 7 * step + 5;
    uint32_t accent = c->theme.original[0];
    char hex[10];
    snprintf(hex, sizeof hex, "#%02X%02X%02X", accent & 255, accent >> 8 & 255, accent >> 16 & 255);
    int fieldw = x + w - field - (w >= 404 ? 41 : 0);
    box(a, field, y + 124, fieldw, 42, 2, RULE_STRONG);
    box(a, field + 1, y + 125, fieldw - 2, 40, 1, COLOR(PANEL_FILL));
    text_tab(a, field + 8, y + 150, fieldw - 12, 13, WHITE, hex, false);
    if (w >= 404) icon(a, x + w - 16, y + 145, 17, ICON_CHECK, WHITE);
    reg(a, field, y + 124, x + w - field, 42, OPEN_PANEL, CUSTOM_COLOR);
    pref_switch(a, x, y + 189, w, "Accent color from artwork", p->adaptive, PR_ADAPTIVE);
    pref_switch(a, x, y + 229, w, "Follow system accent color", p->follow_system_accent, PR_FOLLOW_ACCENT);
    text(a, x, y + 278, w - 120, 14, WHITE, "Window and text colors", false);
    pref_link(a, x + w - 109, y + 273, 109, ICON_SETTINGS, "Customize", PREF_ACTION, PR_COLORS);
    box(a, x, y + 301, w, 1, 0, FAINT);
    y += PREF_GLASS_Y;
    pref_switch(a, x, y, w, "Liquid Ass", a->glass != 0, PR_GLASS);
    if (a->glass) {
        pref_tabs(a, x, y + 42, w, glass_styles, 5, a->glass == 1 ? 0 : a->glass - 2, PR_LOOK + 2);
        pref_slider(a, x, y + 86, w, "Intensity", a->intensity, PR_AMOUNT);
        pref_switch(a, x, y + 128, w, "Reduce glass on controls", p->cider_glass, PR_GLASS_CIDER);
        text(a, x, y + 170, 90, 14, WHITE, p->fine ? "Show less" : "Fine tune", true);
        icon(a, x + 83, y + 165, 15, p->fine ? ICON_UP : ICON_DOWN, GRAY);
        reg(a, x, y + 148, 103, 34, PREF_ACTION, PR_FINE);
        pref_link(a, x + w - 76, y + 165, 76, ICON_RELOAD, "Reset", PREF_ACTION, PR_RESET);
        y += 176;
        if (p->fine) {
            pref_slider(a, x, y + 22, w, "Diffusion", a->diffusion, PR_DIFFUSION);
            pref_slider(a, x, y + 61, w, "Accent tint", a->tint, PR_TINT);
            pref_slider(a, x, y + 100, w, "Roundness", a->roundness, PR_ROUND);
            pref_tabs(a, x, y + 142, w, glass_recipes, GLASS_RECIPE_COUNT, p->glass_recipe, PR_RECIPE);
            text(a, x, y + 184, 120, 14, WHITE, p->glass_pro ? "Hide full optics" : "Full optics", true);
            icon(a, x + (p->glass_pro ? 116 : 86), y + 179, 15, p->glass_pro ? ICON_UP : ICON_DOWN, GRAY);
            reg(a, x, y + 164, 140, 32, PREF_ACTION, PR_GLASS_PRO);
            y += 196;
            if (p->glass_pro) {
                pref_slider(a, x, y + 20, w, "Refraction", p->glass_refract, PR_OPT_REFRACT);
                pref_slider(a, x, y + 59, w, "Bevel depth", p->glass_bevel, PR_OPT_BEVEL);
                pref_slider(a, x, y + 98, w, "Dispersion", p->glass_dispersion, PR_OPT_DISPERSION);
                pref_slider(a, x, y + 137, w, "Specular", p->glass_specular, PR_OPT_SPECULAR);
                pref_slider(a, x, y + 176, w, "Rim width", p->glass_rim_w, PR_OPT_RIM_W);
                pref_slider(a, x, y + 215, w, "Edge caustic", p->glass_caustic, PR_OPT_CAUSTIC);
                pref_slider(a, x, y + 254, w, "Fresnel sheen", p->glass_fresnel, PR_OPT_FRESNEL);
                pref_slider(a, x, y + 293, w, "Outer rim", p->glass_outer, PR_OPT_OUTER);
                pref_slider(a, x, y + 332, w, "Glass shadow", p->glass_shadow, PR_OPT_SHADOW);
                pref_slider(a, x, y + 371, w, "Surface fill", p->glass_fill, PR_OPT_FILL);
                pref_slider(a, x, y + 410, w, "Saturation", p->glass_sat, PR_OPT_SAT);
                pref_slider(a, x, y + 449, w, "Magnify", p->glass_magnify, PR_OPT_MAGNIFY);
                pref_slider(a, x, y + 488, w, "Light angle", p->glass_angle, PR_OPT_ANGLE);
                y += 514;
            }
        }
    }
    box(a, x, y + 26, w, 1, 0, FAINT);
    pref_switch(a, x, y + 50, w, "Window translucency", p->translucent, PR_BLEND);
    if (p->translucent) {
        pref_slider(a, x, y + 88, w, "Window opacity", p->opacity, PR_OPACITY);
        text(a, x, y + 120, w, 13, GRAY,
             p->can_blend ? "Text and covers stay opaque."
                          : "This compositor requires an opaque background.",
             false);
        y += 75;
    }
    box(a, x, y + 74, w, 1, 0, FAINT);
    char scale[24];
    if (p->auto_scale) snprintf(scale, sizeof scale, "Auto %d%%", zoom(a));
    else snprintf(scale, sizeof scale, "%d%%", p->zoom);
    text(a, x, y + 105, w - 130, 15, WHITE, "Interface scale", false);
    highlight(a, x + w - 122, y + 83, 122, 34, 2, PAINT(TEXT_INK, 14));
    ring(a, x + w - 122, y + 83, 122, 34, 2, 1, RULE_SOFT);
    text_tab(a, x + w - 111, y + 105, 74, 14, WHITE, scale, false);
    icon(a, x + w - 18, y + 100, 15, ICON_DOWN, GRAY);
    reg(a, x + w - 122, y + 83, 122, 34, PREF_ACTION, PR_ZOOM);
    pref_slider(a, x, y + 144, w, "Scroll speed", p->scroll_speed, PR_SCROLL_SPEED);
    pref_switch(a, x, y + 184, w, "Reduce motion", p->reduce_motion, PR_MOTION);
    pref_switch(a, x, y + 224, w, "Animated album artwork (motion covers)",
                p->motion_covers && !p->reduce_motion, PR_MOTION_COVERS);
    pref_switch(a, x, y + 264, w, "Compact song rows", p->compact, PR_COMPACT);
    pref_switch(a, x, y + 304, w, "Show featured banner on Discover", !p->hide_hero, PR_HERO);
    pref_switch(a, x, y + 344, w, "Show sidebar", !a->hide_side, -CMD_SIDE);
    pref_slider(a, x, y + 384, w, "Sidebar opacity", p->sidebar, PR_SIDEBAR);
}
enum { SPATIAL_CARD = 348 };
static void pref_spatial(struct app *a, int x, int y, int w) {
    struct controls *c = a->controls;
    x += 21;
    w -= 42;
    const char *name = strrchr(c->impulse, '/');
    box(a, x, y + 68, w, 32, 2, PAINT(TEXT_INK, 16));
    ring(a, x, y + 68, w, 32, 2, 1, RULE_SOFT);
    text(a, x + 12, y + 89, w - 47, 14, *c->impulse ? WHITE : GRAY, name ? name + 1 : "Off", false);
    icon(a, x + w - 19, y + 84, 15, ICON_DOWN, GRAY);
    reg(a, x, y + 68, w, 32, COMMAND, CMD_STUDIO);
    pref_link(a, x + 12, y + 128, 123, ICON_OPEN, "Import WAV", PREF_ACTION, PR_WAV);
    box(a, x + 139, y + 118, 1, 20, 0, RULE_STRONG);
    pref_link(a, x + 159, y + 128, 80, ICON_SOUND, "Bypass", PREF_ACTION, PR_BYPASS);
    text(a, x, y + 169, w, 13, GRAY, "Import a stereo impulse response up to four seconds long.", false);
    text(a, x, y + 186, w, 13, GRAY, "Choose a file to turn the effect on.", false);
    pref_link(a, x + 14, y + 218, w - 22, ICON_SOUND, "Apple stereo headphone effect", COMMAND,
              CMD_STUDIO);
    pref_link(a, x + 14, y + 265, w - 22, ICON_PLAY, "Play local Atmos", COMMAND, CMD_ATMOS);
    // Firefox can't decode Atmos itself; Apple's own headphone render plays as AAC.
    pref_switch(a, x, y + 312, w, "Dolby Atmos as headphone mix", !c->view.no_atmos, PR_ATMOS);
}
static bool shortcut_match(struct controls *c, int id) {
    const char *q = c->view.filter;
    return !*q || strcasestr(shortcuts[id].name, q) || strcasestr(keys_label(&c->keys, id), q);
}
static void pref_keys(struct app *a, int x, int y, int w, int count) {
    struct controls *c = a->controls;
    x += 21;
    w -= 42;
    text(a, x, y + 81, w, 13, GRAY, "Select a command and press the new keys. Esc cancels.", false);
    icon(a, x + 10, y + 115, 17, ICON_SEARCH, c->view.filtering ? LIME : GRAY);
    text(a, x + 29, y + 120, w - 38, 15, c->view.filter[0] ? WHITE : GRAY,
         c->view.filter[0] ? c->view.filter : "Filter commands or keys", false);
    rule_h(a, x, y + 134, w, c->view.filtering ? LIME : RULE_STRONG);
    reg(a, x, y + 94, w, 41, PREF_ACTION, PR_FILTER);
    if (!count) text(a, x, y + 158, w, 14, GRAY, "No matching shortcuts", false);
    int top = y + 162;
    for (int i = 0; i < CMD_COUNT; i++) {
        if (!shortcut_match(c, i)) continue;
        if (top > a->ui->clip_bottom + 21) break;
        if (top >= a->ui->clip_top - 21) {
            const char *keys = keys_label(&c->keys, i);
            int len = clamp(label_width(a, keys, 13, false) + 22, 52, 145);
            int left = x + w - 52 - len;
            bool custom = c->keys.custom[i].label[0];
            text(a, x, top + 5, left - x - 12, 15, WHITE, shortcuts[i].name, false);
            box(a, left, top - 13, len, 26, 4, FAINT);
            ring(a, left, top - 13, len, 26, 4, 1, RULE_SOFT);
            feedback(a, PREF_ACTION, PR_KEY + i, left, top - 13, len, 26, 4);
            pref_segment_label(a, left, top + 5, len, 13, keys, false);
            reg(a, x, top - 19, w - 44, 38, PREF_ACTION, PR_KEY + i);
            feedback(a, PREF_ACTION, PR_KEY_DEFAULT + i, x + w - 37, top - 17, 34, 34, 3);
            icon(a, x + w - 20, top, 15, ICON_RELOAD, custom ? LIME : GRAY);
            reg(a, x + w - 39, top - 19, 39, 38, PREF_ACTION, PR_KEY_DEFAULT + i);
            rule_h(a, x, top + 20, w, FAINT);
        }
        top += 42;
    }
}
static void pref_general(struct app *a, int x, int y, int w) {
    struct controls *c = a->controls;
    static const char *const steps[] = {"2%", "5%", "10%"};
    const struct preferences *p = &c->view;
    pref_link(a, x + 24, y + 84, 135, ICON_SHUFFLE, "Auto Mix", COMMAND, CMD_MIX);
    pref_link(a, x + w - 159, y + 84, 134, ICON_SOUND, "Audio output", COMMAND, CMD_OUTPUTS);
    pref_switch(a, x + 21, y + 127, w - 42, "Prepare Apple Music on launch", c->early_player, PR_EARLY);
    pref_switch(a, x + 21, y + 169, w - 42, "Remember volume on startup", c->view.remember, PR_REMEMBER);
    pref_switch(a, x + 21, y + 211, w - 42, "Save listening history on this device", !c->view.no_history,
                PR_HISTORY);
    pref_switch(a, x + 21, y + 253, w - 42, "Autoplay more from the artist when music ends", p->autoplay,
                PR_AUTOPLAY);
    pref_switch(a, x + 21, y + 295, w - 42, "Natural volume curve", p->natural_volume, PR_VOLUME_CURVE);
    pref_choice(a, x + 21, y + 337, w - 42, "Volume keys step", steps, 3,
                p->volume_step <= 2 ? 0 : p->volume_step >= 10 ? 2 : 1, PR_VOLUME_STEP);
    pref_switch(a, x + 21, y + 379, w - 42, "Headphone buttons control Pear (pauses other players)",
                !p->share_media_keys, PR_MEDIA_KEYS);
    y += 433;
    pref_subhead(a, x, y, w, "Lossless and offline");
    pref_link(a, x + 24, y + 88, 168, ICON_LINK, "Manage sources", OPEN_PANEL, SOURCE_SETTINGS);
    pref_link(a, x + w - 152, y + 88, 126, ICON_DOWNLOAD, "Downloads", TAB, FILES);
}
static void pref_services(struct app *a, int x, int y, int w) {
    text(a, x + 21, y + 77, w - 42, 15, WHITE, "Discord Rich Presence", true);
    pref_switch(a, x + 21, y + 107, w - 42, "Share listening activity", a->presence, PR_RPC);
    text(a, x + 21, y + 141, w - 40, 14, GRAY,
         a->presence ? discord_status(a) : "Activity sharing is off.", false);
    y += 189;
    pref_subhead(a, x, y, w, "More controls");
    pref_link(a, x + 24, y + 86, 137, ICON_COMMAND, "Plugins", COMMAND, CMD_PLUGINS);
    pref_link(a, x + w - 172, y + 86, 150, ICON_LINK, "Cider plugins", COMMAND, CMD_CIDER);
    pref_link(a, x + 24, y + 133, 168, ICON_CHART, "Scrobbling", COMMAND, CMD_LASTFM);
    pref_link(a, x + w - 172, y + 133, 150, ICON_MINI, "Mini player", COMMAND, CMD_MINI);
}
static void pref_storage(struct app *a, int x, int y, int w) {
    pref_link(a, x + 24, y + 86, 160, ICON_DOWNLOAD, "Export settings", PREF_ACTION, PR_EXPORT);
    pref_link(a, x + w - 172, y + 86, 150, ICON_OPEN, "Import settings", PREF_ACTION, PR_IMPORT);
    pref_link(a, x + 24, y + 133, 136, ICON_RELOAD, "Clear cache", PREF_ACTION, PR_CLEAR_CACHE);
    pref_link(a, x + w - 172, y + 133, 150, ICON_USER, "Welcome guide", PREF_ACTION, PR_GUIDE);
}
enum { INTEGRATIONS_CARD = 556 };
static void pref_integrations(struct app *a, int x, int y, int w) {
    struct preferences *p = &a->controls->view;
    static const char *const dmodes[] = {"Track / Artist", "Artist / Track", "Track / Album"};
    static const char *const tmodes[] = {"Tray: Popover", "Tray: Window", "Tray: Menu"};
    static const char *const tcorners[] = {"Top-Right", "Top-Left", "Bottom-Right", "Bottom-Left"};
    pref_switch(a, x + 21, y + 70, w - 42, "Close window to system tray", p->close_to_tray, PR_CLOSE_TRAY);
    pref_switch(a, x + 21, y + 110, w - 42, "Track-change OS notifications", p->notify_tracks, PR_NOTIFY_TRACKS);
    pref_switch(a, x + 21, y + 150, w - 42, "Keep system awake while playing", p->inhibit_idle, PR_INHIBIT_IDLE);
    pref_switch(a, x + 21, y + 190, w - 42, "Local control API (127.0.0.1:10767)", p->rpc_enabled, PR_RPC_SERVER);
    pref_link(a, x + 24, y + 236, 136, ICON_LINK, "Change token",
              PREF_ACTION, PR_RPC_TOKEN);
    pref_link(a, x + w - 172, y + 236, 150, ICON_GLOBE, p->proxy_url[0] ? "Proxy active" : "Set proxy",
              PREF_ACTION, PR_PROXY_URL);
    pref_link(a, x + 24, y + 278, 170, ICON_SETTINGS, dmodes[p->discord_mode % 3], PREF_ACTION, PR_DISCORD_MODE);
    pref_link(a, x + w - 172, y + 278, 150, ICON_USER, "Discord Client ID", PREF_ACTION, PR_DISCORD_CLIENT_ID);
    pref_switch(a, x + 21, y + 318, w - 42, "Discord timestamps", !p->discord_no_timestamps, PR_DISCORD_TIMESTAMPS);
    pref_switch(a, x + 21, y + 358, w - 42, "Discord RPC buttons", p->discord_buttons, PR_DISCORD_BUTTONS);
    pref_link(a, x + 24, y + 402, 136, ICON_OPEN, "Pick folder", PREF_ACTION, PR_PICK_FOLDER);
    pref_link(a, x + w - 172, y + 402, 150, ICON_SETTINGS, "Diagnostics", PREF_ACTION, PR_DIAGNOSTICS);
    pref_link(a, x + 24, y + 444, 150, ICON_MINI, tmodes[p->tray_icon_mode % 3], PREF_ACTION, PR_TRAY_MODE);
    pref_link(a, x + w - 172, y + 444, 150, ICON_COMPASS, tcorners[p->tray_anchor % 4], PREF_ACTION,
              PR_TRAY_ANCHOR);
    pref_link(a, x + 24, y + 486, 168, ICON_DOWNLOAD, "Check for updates", PREF_ACTION, PR_CHECK_UPDATES);
    pref_link(a, x + w - 172, y + 486, 150, ICON_TIMER,
              p->update_channel ? "Channel: Nightly" : "Channel: Stable", PREF_ACTION, PR_UPDATE_CHANNEL);
    pref_link(a, x + 24, y + 528, 168, ICON_RADIO, "Remote control", PREF_ACTION, PR_REMOTE_CONTROL);
}
#define PEAR_CIDER_OPTIONS_VIEW
#include "cider_options_gen.h"
// A continuous page with a fixed reading order. The contents floats on
// the right, or folds into a pinned grid without losing any destinations.
static const char *const pref_names[PS_COUNT] = {
    "Account", "Appearance", "Layout", "Lyrics", "Playback", "Spatial audio",
    "Accessibility", "Shortcuts", "Storage", "Services", "Desktop", "Advanced"
};
static void pref_contents(struct app *a, int x, int y, int width, int step, int cols, int active) {
    bool rail = cols == 1;
    int pad = rail ? 17 : 8, top = rail ? 48 : 6;
    int height = top + step * (PS_COUNT / cols) + (rail ? 15 : 6);
    int r = glass(a, x, y, width, height, 15, PANEL_FILL);
    if (!a->glass) ring(a, x, y, width, height, r, 1, RULE_STRONG);
    if (rail) {
        home_label(a, x + pad, y + 29, width - 2 * pad, "CONTENTS", 11);
        char position[24];
        snprintf(position, sizeof position, "%02d / %02d", active + 1, PS_COUNT);
        text_tab(a, x + width - pad - 44, y + 29, 48, 12, GRAY, position, false);
        rule_h(a, x + pad, y + 40, width - pad * 2, RULE_STRONG);
        float pos = a->motion ? motion_tween(a->motion, &a->motion->pref_marker, active, MOTION_GLIDE, false)
                              : (float)active;
        int mark = y + top + step / 2 + (int)lroundf(pos * step);
        box(a, x + 6, mark - 9, 2, 18, 0, LIME);
    } else if (a->motion) a->motion->pref_marker.set = false;
    int area = width - 2 * pad;
    for (int i = 0; i < PS_COUNT; i++) {
        int col = i % cols, row = i / cols;
        int left = x + pad + area * col / cols, w = area * (col + 1) / cols - area * col / cols;
        int cy = y + top + row * step + step / 2;
        bool on = active == i;
        feedback(a, PREF_ACTION, PR_JUMP + i, left, cy - step / 2, w, step, 3);
        if (rail) {
            char num[8];
            snprintf(num, sizeof num, "%02d", i + 1);
            text_tab(a, left, cy + 5, 28, 14, on ? LIME : GRAY, num, false);
            text(a, left + 33, cy + 5, w - 33, 15, WHITE, pref_names[i], on);
        } else {
            if (on) accent_bar(a, left + 6, cy + step / 2 - 2, w - 12);
            if (col) box(a, left, cy - 7, 1, 14, 0, RULE_SOFT);
            pref_segment_label(a, left, cy + 5, w, 13, pref_names[i], on);
        }
        reg(a, left, cy - step / 2, w, step, PREF_ACTION, PR_JUMP + i);
    }
}
static void preferences_page(struct app *a, int x, int end, int h) {
    struct preferences *p = &a->controls->view;
    int bottom = h - (foot_reserve(a) + 13), view = bottom - BAR;
    int width = end - x - 14;
    if (width > 1220) {
        x += (width - 1220) / 2;
        width = 1220;
    }
    bool rail = width >= 770 && view >= 476;
    int title = width >= 600 ? 98 : 80;
    int cols = rail ? 1 : width >= 650 ? 6 : 4;
    int step = rail ? clamp((view - title - 70) / PS_COUNT, 25, 40) : 30;
    int nav = rail ? clamp(width / 4, 207, 270) : width;
    int body = rail ? width - nav - clamp(width / 22, 26, 60) : width;
    int inset = rail ? 0 : 12 + step * (PS_COUNT / cols) + 13;
    int count = 0;
    for (int i = 0; i < CMD_COUNT; i++)
        count += shortcut_match(a->controls, i);
    const struct section {
        const char *title;
        int height;
        void (*draw)(struct app *, int, int, int);
    } sections[PS_COUNT] = {
        [PS_ACCOUNT] = {"Account & connections", CONNECTIONS_HEIGHT, pref_connections},
        [PS_APPEARANCE] = {"Appearance", appearance_height(a), pref_appearance},
        [PS_LAYOUT] = {"Layout", layout_height(a), pref_layout},
        [PS_LYRICS] = {"Lyrics", LYRICS_CARD, pref_lyrics},
        [PS_PLAYBACK] = {"Playback", 433 + 128, pref_general},
        [PS_AUDIO] = {"Spatial audio", SPATIAL_CARD, pref_spatial},
        [PS_ACCESS] = {"Accessibility", ACCESS_CARD, pref_access},
        [PS_KEYS] = {"Keyboard shortcuts", 170 + count * 42, NULL},
        [PS_STORAGE] = {"Backup and storage", 172, pref_storage},
        [PS_SERVICES] = {"Connected services", 189 + 172, pref_services},
        [PS_DESKTOP] = {"Desktop & integrations", INTEGRATIONS_CARD, pref_integrations},
        [PS_ADVANCED] = {"Advanced preferences", cider_options_height(a), pref_cider_options}
    };
    // Lay out chapter starts once. Hit testing, navigation and drawing all
    // use these offsets, even when a filter or expanded control changes them.
    int start[PS_COUNT], length = title;
    for (int i = 0; i < PS_COUNT; ++i) {
        start[i] = length;
        p->anchors[i] = i ? length - 12 : 0;
        length += sections[i].height + 18;
    }
    p->maximum = clamp(length + inset - view, p->anchors[PS_COUNT - 1], length);
    if (p->start_glass) {
        // --glass starts at the switch, once the real window size is known.
        p->scroll = p->anchors[PS_APPEARANCE] + PREF_GLASS_Y - 32;
        p->start_glass = false;
    }
    p->scroll = clamp(p->scroll, 0, p->maximum);
    int offset = scroll_offset(a, p->maximum, 1, 1);
    int y = BAR - offset;
    a->ui->clip_top = BAR;
    a->ui->clip_bottom = bottom;
    reg(a, x - 2, BAR, width + 8, view, PANEL_BLOCK, 0);
    int font = clamp((width - 276) / 6, 26, p->small_titles ? 31 : 48);
    int action_y = y + title / 2;
    accent_bar(a, x, y + 13, 36);
    text(a, x, action_y + font / 3, width - 260, font, WHITE, "Preferences", true);
    pref_link(a, x + width - 245, action_y, 90, ICON_USER, "Profiles", OPEN_PANEL, PREF_PROFILES);
    pref_link(a, x + width - 143, action_y, 138, ICON_RELOAD, "Restore defaults", OPEN_PANEL, PREF_RESET);
    int nav_y = clamp(y + title, BAR + 6, bottom);
    if (!rail) a->ui->clip_top = nav_y + inset - 5;
    int active = 0;
    for (int i = 0; i < PS_COUNT; ++i) {
        if (offset >= p->anchors[i] - 4) active = i;
        int top = y + inset + start[i];
        if (top + sections[i].height <= a->ui->clip_top || top >= bottom) continue;
        pref_heading(a, x, top, body, i, sections[i].title);
        if (i == PS_KEYS) pref_keys(a, x, top, body, count);
        else sections[i].draw(a, x, top, body);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    a->ui->nav = a->ui->nops;
    pref_contents(a, x + width - nav, nav_y, nav, step, cols, active);
    if (!p->maximum) return;
    int thumb = clamp(view * view / (view + p->maximum), 28, view);
    box(a, end - 3, BAR, 2, view, 1, FAINT);
    thumb_bar(a, end - 3, BAR, view, thumb, offset, p->maximum, 2, GRAY);
    reg(a, end - 7, BAR, 13, view, PREF_SLIDER, PR_SCROLL);
}
