// SPDX-License-Identifier: GPL-3.0-only
// A second xdg_toplevel shares the player, artwork cache and font atlas.
// Its own shm buffers keep presentation independent of the main swapchain.
#include "player_screen.h"
#include "panels.h"
#include "lyrics.h"
#include "shm.h"
#include "xdg-shell-client-protocol.h"
#include "spicy_lyrics.h"
#include <stdio.h>
#include <math.h>

static void geometry(void *d, struct wl_output *o, int x, int y, int w, int h, int sub,
                     const char *make, const char *model, int rotation) {
    (void)o; (void)x; (void)y; (void)w; (void)h; (void)sub; (void)rotation;
    struct screen_output *out = d;
    snprintf(out->model, sizeof out->model, "%s %s", make, model);
}
static void mode(void *d, struct wl_output *o, uint32_t flags, int w, int h, int rate) {
    (void)d; (void)o; (void)flags; (void)w; (void)h; (void)rate;
}
static void done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void factor(void *d, struct wl_output *o, int scale) {
    (void)o;
    if (scale > 0) ((struct screen_output *)d)->scale = scale;
}
static void name(void *d, struct wl_output *o, const char *s) {
    (void)o;
    COPY(((struct screen_output *)d)->name, s);
}
static void description(void *d, struct wl_output *o, const char *s) {
    (void)o;
    if (*s) COPY(((struct screen_output *)d)->model, s);
}
static const struct wl_output_listener outputs = {
    .geometry = geometry, .mode = mode, .done = done, .scale = factor, .name = name, .description = description};

void screen_global(struct player_screen *s, struct wl_registry *r, uint32_t id, uint32_t version) {
    for (unsigned i = 0; i < LEN(s->outputs); i++) {
        struct screen_output *out = &s->outputs[i];
        if (out->object) continue;
        out->object = wl_registry_bind(r, id, &wl_output_interface, version < 4 ? version : 4);
        if (!out->object) return;
        out->id = id;
        out->scale = 1;
        snprintf(out->name, sizeof out->name, "Display %u", id);
        wl_output_add_listener(out->object, &outputs, out);
        return;
    }
}
static void release_output(struct screen_output *out) {
    if (wl_output_get_version(out->object) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
        wl_output_release(out->object);
    else
        wl_output_destroy(out->object);
    *out = (struct screen_output){0};
}
static void close_window(struct app *a) {
    struct screen_window *p = &a->screen->window;
    if (p->top) xdg_toplevel_destroy(p->top);
    if (p->xdg) xdg_surface_destroy(p->xdg);
    if (p->surface) wl_surface_destroy(p->surface);
    soft_close(p->soft);
    *p = (struct screen_window){0};
    a->dirty = true;
}
void screen_remove(struct app *a, uint32_t id) {
    struct player_screen *s = a->screen;
    for (unsigned i = 0; i < LEN(s->outputs); i++) {
        struct screen_output *out = &s->outputs[i];
        if (!out->object || out->id != id) continue;
        if (s->window.target == out) close_window(a);
        release_output(out);
        if (a->controls->sheet == SCREEN_PICK) open_menu(a, SCREEN_PICK);
    }
}
void screen_dispose(struct app *a) {
    struct player_screen *s = a->screen;
    if (!s) return;
    close_window(a);
    for (unsigned i = 0; i < LEN(s->outputs); i++)
        if (s->outputs[i].object) release_output(&s->outputs[i]);
    a->screen = NULL;
}
void screen_menu(struct app *a) {
    struct controls *c = a->controls;
    struct player_screen *s = a->screen;
    COPY(c->title, "Player window");
    COPY(c->hint, "S for shuffle, R for repeat, L for lyrics, F for full screen, Esc to close.");
    if (s && s->shm) {
        if (s->window.surface) button(a, ICON_CLOSE, "Close player window", PICK_SCREEN, -1);
        button(a, ICON_VIDEO, "Open in a separate window", PICK_SCREEN, SCREEN_WINDOW);
        button(a, ICON_MUSIC, "Open lyrics window", PICK_SCREEN, SCREEN_LYRICS);
        int n = 0;
        // Offer the other displays before those occupied by the library.
        for (int here = 0; here <= 1; here++)
            for (unsigned i = 0; i < LEN(s->outputs); i++) {
                struct screen_output *out = &s->outputs[i];
                if (!out->object || out->here != here) continue;
                char label[112];
                snprintf(label, sizeof label, "%s%s", out->name, here ? " · This display" : "");
                option(a, s->window.target == out ? ICON_CHECK : ICON_VIDEO, label, out->model,
                       PICK_SCREEN, (int)out->id);
                n++;
            }
        if (!n) button(a, ICON_VIDEO, "Default display", PICK_SCREEN, 0);
    } else
        COPY(c->hint, "A separate window is unavailable. Use this window instead.");
    button(a, ICON_MUSIC, "Show in this window", OPEN, SCREEN_HERE);
}
static void configure(void *d, struct xdg_surface *xdg, uint32_t serial) {
    xdg_surface_ack_configure(xdg, serial);
    ((struct screen_window *)d)->configured = true;
}
static void resize(void *d, struct xdg_toplevel *top, int w, int h, struct wl_array *states) {
    (void)top; (void)states;
    struct app *a = d;
    struct screen_window *p = &a->screen->window;
    if (w > 0 && h > 0 && (w != p->w || h != p->h)) {
        p->w = w;
        p->h = h;
        p->resize = true;
    }
}
static void closed(void *d, struct xdg_toplevel *top) {
    (void)top;
    close_window(d);
}
static void scaled(void *d, struct wl_surface *surface, int scale) {
    (void)surface;
    struct screen_window *p = d;
    if (scale > 0 && scale != p->scale) {
        p->scale = scale;
        p->resize = true;
    }
}
static void output(void *d, struct wl_surface *surface, struct wl_output *o) {
    (void)d; (void)surface; (void)o;
}
static void transform(void *d, struct wl_surface *surface, uint32_t t) {
    (void)d; (void)surface; (void)t;
}
static const struct wl_surface_listener surface_listener = {
    .enter = output, .leave = output, .preferred_buffer_scale = scaled, .preferred_buffer_transform = transform};
static const struct xdg_surface_listener xdg_listener = {.configure = configure};
static const struct xdg_toplevel_listener top_listener = {.configure = resize, .close = closed};

void screen_select(struct app *a, int id) {
    struct player_screen *s = a->screen;
    if (!s) {
        open_menu(a, SCREEN_HERE);
        return;
    }
    close_window(a);
    if (id == -1) return;
    struct screen_window *p = &s->window;
    for (unsigned i = 0; i < LEN(s->outputs); i++)
        if (s->outputs[i].object && s->outputs[i].id == (uint32_t)id) p->target = &s->outputs[i];
    p->fullscreen = id != SCREEN_WINDOW && id != SCREEN_LYRICS;
    p->lyrics = id == SCREEN_LYRICS;
    if (p->fullscreen && id && !p->target) {
        open_menu(a, SCREEN_PICK);
        return;
    }
    p->w = 960;
    p->h = 600;
    p->scale = p->target ? p->target->scale : 1;
    p->resize = true;
    if (!s->compositor || !s->wm || !(p->soft = soft_open(s->shm)) ||
        !(p->surface = wl_compositor_create_surface(s->compositor)) ||
        !(p->xdg = xdg_wm_base_get_xdg_surface(s->wm, p->surface)) ||
        !(p->top = xdg_surface_get_toplevel(p->xdg))) {
        close_window(a);
        open_menu(a, SCREEN_HERE);
        return;
    }
    wl_surface_add_listener(p->surface, &surface_listener, p);
    xdg_surface_add_listener(p->xdg, &xdg_listener, p);
    xdg_toplevel_add_listener(p->top, &top_listener, a);
    xdg_toplevel_set_app_id(p->top, "pear-music");
    xdg_toplevel_set_title(p->top, "Pear Music — Now playing");
    xdg_toplevel_set_min_size(p->top, 320, 280);
    if (p->fullscreen) xdg_toplevel_set_fullscreen(p->top, p->target ? p->target->object : NULL);
    wl_surface_commit(p->surface);
}
void screen_present(struct app *a) {
    struct screen_window *p = &a->screen->window;
    if (!p->configured) return;
    int scale = player_scale(p->w, p->h, p->scale);
    if (p->resize) {
        if (!scale || !soft_resize(p->soft, p->w * scale, p->h * scale)) {
            close_window(a);
            open_menu(a, SCREEN_HERE);
            return;
        }
        wl_surface_set_buffer_scale(p->surface, scale);
    }
    // A paused track costs no repaints. Progress changes once per second,
    // even when the main window is hidden or running a fast animation.
    int second = (int)fmin(86400, fmax(0, a->position));
    int duration = (int)fmin(86400, fmax(0, a->duration));
    const struct art *art = a->have_song && *a->current.art ? cover(a, &a->current) : NULL;
    const uint32_t *image = art ? art->pixels : NULL;
    int lines = p->lyrics && a->have_song ? lyrics_count(a) : 0;
    int cue = lines ? lyrics_current(a) : -1;
    int volume = (int)lround(a->volume * 1000);
    const struct preferences *view = &a->controls->view;
    if (!p->resize && p->accent == a->accent && p->contrast == view->contrast &&
        p->ink == a->controls->theme.value[TEXT_INK] && p->diffusion == a->diffusion &&
        p->zoom == view->zoom && p->auto_scale == view->auto_scale &&
        p->glass == a->glass && p->intensity == a->intensity && p->volume == volume && p->shuffle == a->shuffle && p->repeat == a->repeat &&
        p->light == a->controls->theme.light && p->drawn_hot == p->hot && p->drawn_press == p->pressed &&
        p->cue == cue && p->lines == lines && p->second == second && p->duration == duration && p->playing == a->playing &&
        p->have_song == a->have_song && p->image == image && !memcmp(&p->song, &a->current, sizeof p->song))
        return;
    uint32_t *pixels = soft_next(p->soft);
    if (!pixels) return;
    p->resize = false;
    p->cue = cue;
    p->lines = lines;
    p->second = second;
    p->duration = duration;
    p->playing = a->playing;
    p->have_song = a->have_song;
    p->image = image;
    p->accent = a->accent;
    p->contrast = view->contrast;
    p->ink = a->controls->theme.value[TEXT_INK];
    p->diffusion = a->diffusion;
    p->zoom = view->zoom;
    p->auto_scale = view->auto_scale;
    p->glass = a->glass;
    p->intensity = a->intensity;
    p->volume = volume;
    p->shuffle = a->shuffle;
    p->repeat = a->repeat;
    p->light = a->controls->theme.light;
    p->drawn_hot = p->hot;
    p->drawn_press = p->pressed;
    p->song = a->current;
    screen_render(a, &p->layout, pixels, p->w, p->h, scale);
    soft_present(p->soft, p->surface);
}
static void screen_volume(struct app *a, const struct screen_window *p) {
    struct hit b = p->layout.buttons[PS_VOLUME];
    if (!b.w || !p->layout.zoom) return;
    double level = seekbar_fraction(p->x * 100 / p->layout.zoom, b.x, b.w);
    if (level != a->volume) player_action(a, VOLUME, level);
}

void screen_motion(struct app *a, int x, int y) {
    struct screen_window *p = &a->screen->window;
    p->x = x;
    p->y = y;
    p->hot = player_target(&p->layout, x, y).action;
    if (p->pressed == VOLUME) screen_volume(a, p);
}

void screen_button(struct app *a, bool down) {
    struct screen_window *p = &a->screen->window;
    struct hit hit = player_target(&p->layout, p->x, p->y);
    enum action pressed = p->pressed;
    p->pressed = down ? hit.action : NO_ACTION;
    p->hot = p->pointer ? hit.action : NO_ACTION;
    if (down && hit.action == VOLUME) screen_volume(a, p);
    if (down || !pressed || pressed == VOLUME || pressed != hit.action) return;
    if (pressed == DISMISS) close_window(a);
    else if (pressed == SEEK) {
        if (!(a->duration > 0) || !player_seekable(a)) return;
        double f = seekbar_fraction(p->x * 100 / p->layout.zoom, hit.x, hit.w);
        lyrics_ui_seek(a, f * a->duration);
        player_action(a, SEEK, f);
    } else player_action(a, pressed, 0);
}
void screen_key(struct app *a, uint32_t sym) {
    switch (sym) {
    case XKB_KEY_Escape:
        if (a->controls->sheet == SCREEN_HERE && (!a->screen || !a->screen->window.keyboard))
            open_menu(a, HIDDEN);
        else screen_select(a, -1);
        break;
    case XKB_KEY_l:
    case XKB_KEY_L:
    case XKB_KEY_f:
    case XKB_KEY_F:
    case XKB_KEY_F11: {
        if (!a->screen || !a->screen->window.keyboard) break;
        struct screen_window *p = &a->screen->window;
        if (sym == XKB_KEY_l || sym == XKB_KEY_L) {
            p->lyrics = !p->lyrics;
            p->second = -1;
        } else if ((p->fullscreen = !p->fullscreen)) {
            xdg_toplevel_set_fullscreen(p->top, p->target ? p->target->object : NULL);
        } else {
            xdg_toplevel_unset_fullscreen(p->top);
        }
        break;
    }
    case XKB_KEY_s:
    case XKB_KEY_S: player_action(a, SHUFFLE, 0); break;
    case XKB_KEY_r:
    case XKB_KEY_R: player_action(a, REPEAT, 0); break;
    case XKB_KEY_space: player_action(a, PLAY, 0); break;
    case XKB_KEY_Left: player_action(a, PREV, 0); break;
    case XKB_KEY_Right: player_action(a, NEXT, 0); break;
    case XKB_KEY_Up:
    case XKB_KEY_Down:
        player_action(a, VOLUME, a->volume + (sym == XKB_KEY_Up ? 1 : -1) * a->controls->view.volume_step / 100.0);
        break;
    }
}
