// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "controls.h"
#include "replay_panel.h"
#include "cider_views_gen.h"
#include "motion.h"
#include "frame_clock.h"
#include "raster.h"
#include <spawn.h>
#include "frame_stats.h"
#include "scroll.h"
#include <time.h>
#include "library.h"
#include "lyrics.h"
#include "translate.h"
#include "lyric_timeline.h"
#include "spicy_lyrics.h"
#include "songinfo.h"
#include "queue.h"
#include "song_order.h"
#include "queue_drawer.h"
#include "shm.h"
#include "x11.h"
#include "discord.h"
#include "download.h"
#include "output.h"
#include "cast.h"
#include "airplay2.h"
#include "studio.h"
#include "gecko.h"
#include "plugins.h"
#include "cider.h"
#include "apple_api.h"
#include "room.h"
#include "fm.h"
#include "editorial.h"
#include "page_cache.h"
#include "pages.h"
#include "library_browser.h"
#include "scrobble.h"
#include "deeplink.h"
#include "desktop.h"
#include "popover.h"
#include "a11y.h"
#include "motion_cover.h"
#include "mcp_bridge.h"
#include "remote.h"
#include "rpc.h"
#include "tray.h"
#include "updater.h"
#include "script_sample.h"
#include "touch.h"
#include "player_screen.h"
#include "widget_board.h"
#ifdef PEAR_DBUS
#include "media.h"
#endif
#include "vk.h"
#include "gpu_policy.h"
#include <pthread.h>
#include <sys/eventfd.h>
#include "firefox.h"
#include "folder.h"
#include "xdg-shell-client-protocol.h"
#include "cursor-shape.h"
#include "decoration.h"
#include "presentation-time.h"
#include "pointer-gestures.h"
#include "scanout.h"
#include <sys/resource.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <linux/input-event-codes.h>
#include <curl/curl.h>
#include <signal.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/signalfd.h>
#include <sys/mman.h>
#include <unistd.h>

struct axis_frame {
    int64_t distance, ticks;
    uint32_t time, stop_time; // compositor milliseconds of the motion and the lift
    bool wheel, stop;
};
struct scroll_input {
    struct axis_frame frame;
    int64_t remainder;
    int unit, speed;
    enum page page;
    enum sheet sheet;
    struct queue_drawer *drawer; // owner of fractional input and the eventual finger lift
    struct scroll_history history; // recent finger motion, for the fling on lift
    bool holding, scrolled;        // fingers rest on the touchpad; they moved since
};
struct gpu_monitor {
    int fd, done;
    bool timer, switching;
    unsigned width, height;
    enum gpu_source last, target;
    pthread_t thread;
    struct pear_gpu *ready, *previous;
};
struct view {
    struct app *a;
#ifdef PEAR_DBUS
    struct media *media;
#endif
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wp_cursor_shape_manager_v1 *cursor_manager;
    struct wp_cursor_shape_device_v1 *cursor_device;
    struct zwp_pointer_gestures_v1 *gestures;
    struct zwp_pointer_gesture_hold_v1 *hold;
    uint32_t enter_serial, cursor_shape, manager_name, gestures_name;
    struct hit pressed; // acts on release over the same control
    bool inside, legacy_axis, pointer_in_popover, keyboard_in_popover;
    struct scroll_input scroll;
    struct scroll_motion scroller, sheet_scroller;
    struct frame_clock frame_time;
    // Scanout feedback: animations sample the predicted scanout instant.
    struct wp_presentation *presentation;
    struct scanout scanout;
    double animation_ms;   // last animation time, kept monotonic across clocks
    uint64_t input_ns;     // first scroll input not yet drawn, for statistics
    long faults;           // page faults at the previous frame, for statistics
    bool monotonic;        // feedback uses CLOCK_MONOTONIC like input does
    struct feedback {
        struct view *view;
        struct wp_presentation_feedback *object;
        uint64_t input_ns;
        bool animating;
    } feedback[8];
    struct motion motion;
    struct hit fader;
    struct player_screen screen;
    struct touch_seat touch; // the touchscreen and the finger on it
    struct wl_keyboard *keyboard;
    struct wl_surface *surface;
    struct wl_callback *sync, *frame;
    struct xdg_wm_base *wm;
    struct xdg_surface *xdg;
    struct xdg_toplevel *top;
    struct zxdg_decoration_manager_v1 *decorations;
    struct zxdg_toplevel_decoration_v1 *decoration;
    bool server_frame, hidden;
    struct xkb_context *keys;
    struct xkb_state *state;
    struct pear_gpu *gpu;
    struct gpu_monitor power;
    struct x11 *x11;
    bool exposed;
    bool force_x11, renderer_ready;
    struct shm_out *soft; // legacy mode
    struct wl_shm *shm;
    const char *device;
    int x, y, sync_file;
    unsigned w, h, scale, round, frames, old_w, old_h;
    unsigned probe_frames;
    bool scroll_probe, screen_probe, bench, fling_bench, boost;
    struct frame_stats *stats;
    bool mini;
    bool direct, configured, resize, waiting, retry, uploaded, maximized;
};
static void adjust_fader(struct view *v) {
    struct controls *c = v->a->controls;
    struct app *a = v->a;
    if (v->fader.action == LYRIC_BLOCK && c->sheet == LYRIC_TIMELINE) {
        lyric_timeline_move(a, ui_coord(a, v->x));
        return;
    }
    if (v->fader.action == PAGE_DRAG) {
        pages_drag_move(a, ui_coord(a, v->y));
        return;
    }
    // Drag anywhere along the time or volume bar, as with a native slider.
    // Volume follows live. Time previews until release (release_fader).
    if (v->fader.action == SEEK || v->fader.action == VOLUME) {
        double f = seekbar_fraction(ui_coord(a, v->x), v->fader.x, v->fader.w);
        if (v->fader.action == SEEK) {
            if (a->seekbar.dragging && a->seekbar.scrub != f) {
                a->seekbar.scrub = f;
                a->dirty = true;
            }
        } else if (f != a->volume && (fabs(a->volume - f) >= .005 || f == 0 || f == 1)) {
            player_action(a, VOLUME, f);
            a->dirty = true;
        }
        return;
    }
    if (v->fader.action == PREF_SLIDER &&
        ((v->a->page == PREFS_PAGE && c->sheet == HIDDEN) ||
         (c->sheet == STUDIO && v->fader.data == PR_CO_VOCAL_LEVEL))) {
        preferences_adjust(v->a, &v->fader, ui_coord(v->a, v->x), ui_coord(v->a, v->y));
        return;
    }
    if (c->sheet != STUDIO || v->fader.action != GAIN_SLIDER) return;
    int band = v->fader.data;
    int y = ui_coord(v->a, v->y) - v->fader.y - 8;
    int gain = y <= 0 ? 9 : y >= 108 ? -9 : 9 - (y + 3) / 6;
    if (c->draft_bands[band] == gain) return;
    c->draft_bands[band] = gain;
    c->draft_impulse[0] = 0;
    v->a->dirty = true;
}
static void action(struct view *v, struct hit h, uint32_t serial) {
    struct app *a = v->a;
    a->typing = false;
    a->browser.editing = false;
    a->controls->paste_page = PAGES;
    a->dirty = true;
    a->controls->view.filtering = false;
    switch (h.action) {
    case REPLAY_ACTION:
        replay_action(a, h.data);
        break;
    case PREF_ACTION:
        preferences_action(a, h.data);
        break;
    case PREF_SLIDER:
    case GAIN_SLIDER:
        v->fader = h;
        adjust_fader(v);
        break;
    case SEEK:
        if (a->duration <= 0 || !player_seekable(a)) break;
        v->fader = h;
        a->seekbar.dragging = true;
        a->seekbar.scrub = -1;
        adjust_fader(v);
        break;
    case VOLUME:
        v->fader = h;
        player_action(a, VOLUME, seekbar_fraction(ui_coord(a, v->x), h.x, h.w));
        break;
    case QUIT:
        a->finished = true;
        break;
    case TITLEBAR:
        if (v->top) xdg_toplevel_move(v->top, v->seat, serial);
        break;
    case MAXIMIZE:
        if (!v->top) break;
        if (v->maximized)
            xdg_toplevel_unset_maximized(v->top);
        else
            xdg_toplevel_set_maximized(v->top);
        break;
    case MINIMIZE:
        ui_trim_glass(a);
        if (v->x11) x11_visible(v->x11, false);
        else if (v->top) xdg_toplevel_set_minimized(v->top);
        break;
    case QUEUE_ROW:
        player_select_from(a, QUEUE, h.data);
        break;
    case UNDO_QUEUE:
        if (queue_can_undo(a)) queue_undo(a);
        break;
    case QUEUE_END:
        navigate(a, QUEUE);
        break;
    case WIDGET_PLAY:
        if (a->page == WIDGET_BOARD && (unsigned)h.data < W_COUNT * CAP)
            player_select_from(a, widget_page(h.data / CAP), h.data % CAP);
        break;
    case ROW:
        if (!cloud_pick(a, h.data) && !catalog_expand(a, h.data)) player_select(a, h.data);
        break;
    case SHUFFLE_PLAY: {
        bool table = song_table_shown(a);
        int count = table ? song_table_rows(a) : a->tabs[a->page].n;
        if (count <= 0) break;
        if (!a->shuffle) player_action(a, SHUFFLE, 0);
        int i = (int)queue_random(a, (unsigned)count);
        if (table) i = a->tabs[a->page].work[i];
        if (!cloud_pick(a, i) && !catalog_expand(a, i)) player_select(a, i);
        break;
    }
    case FEATURE: {
        int count = a->tabs[DISCOVER].n;
        if (count > 5) count = 5;
        if (count > 0) a->featured = (a->featured + h.data + count) % count;
        a->tabs[DISCOVER].selected = a->featured;
        break;
    }
    case OPEN_PANEL:
        open_menu(a, h.data);
        break;
    case LOGIN:
        if (a->controls->sheet == MUSIC_INDEX) open_menu(a, HIDDEN);
        // The sidebar, Home and Preferences use the same setup as the welcome guide.
        preferences_action(a, PR_SIGN_IN);
        break;
    case SHOW_PLAYLIST:
        if (playlist_select(a, h.data)) navigate(a, PLAYLISTS);
        break;
    case SAVE_COPY: {
        struct list *list = a->tabs + a->page;
        if (h.data >= 0 && h.data < list->n) download_song(a, list->songs + h.data);
        break;
    }
    case ENQUEUE:
        player_action(a, ENQUEUE, h.data);
        break;
    case TAB:
        navigate(a, h.data);
        break;
    case FOCUS:
        navigate(a, a->page == VIDEOS ? VIDEOS : SEARCH);
        break;
    case PANEL_BLOCK:
        break;
    case DISMISS:
        open_menu(a, HIDDEN);
        break;
    case TOOLS:
        open_menu(a, ACTIONS);
        break;
    case PREFERENCES:
        open_menu(a, SETTINGS);
        break;
    case COMMANDS:
        open_menu(a, PALETTE);
        break;
    case MENU_CHOICE:
        choose(a, h.data);
        break;
    case LIBRARY_LIST:
        open_menu(a, COLLECTIONS);
        break;
    case PLAYLIST_LIST:
        open_menu(a, PLAYLIST_PICK);
        break;
    case MARKET:
        open_menu(a, REGIONS);
        break;
    case NAV_BACK:
        command(a, CMD_BACKPAGE);
        break;
    case NAV_NEXT:
        command(a, CMD_NEXTPAGE);
        break;
    case COMMAND:
        command(a, h.data);
        break;
    case TRACK_MENU:
        menu_track(a, h.data);
        break;
    case CLEAR_SEARCH:
        a->query[0] = 0;
        a->cider_view.search_artist_off = 0;
        a->cider_view.search_album_off = 0;
        navigate(a, a->page == VIDEOS ? VIDEOS : SEARCH);
        a->dirty = true;
        break;
    case SIDE_SECTION:
        if (h.data >= 0 && h.data < CIDER_NAV_SECTION_COUNT) {
            a->controls->view.sidebar_collapsed ^= (1u << h.data);
            a->controls->changed = true;
        }
        break;
    case SIDE_NAV:
        open_destination(a, h.data);
        break;
    case OPEN_PODCASTS: {
        pid_t pid;
        char *argv[] = {"xdg-open", "https://podcasts.apple.com/", NULL};
        if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ))
            COPY(a->status, "Open podcasts.apple.com in your browser.");
        else
            (void)ring_reap(a->ring, pid);
        break;
    }
    case CIDER_VIEW_OP:
        switch (h.data) {
        case 0:
            a->cider_view.lib_favs_only = !a->cider_view.lib_favs_only;
            break;
        case 1:
            a->cider_view.lib_list_mode = !a->cider_view.lib_list_mode;
            break;
        case 2:
            a->cider_view.lib_sort = (a->cider_view.lib_sort + 1) % CIDER_SORT_COUNT;
            snprintf(a->status, sizeof a->status, "Sorted by %s (%s)",
                     cider_sort_names[a->cider_view.lib_sort], a->cider_view.lib_desc ? "desc" : "asc");
            break;
        case 3:
            a->cider_view.lib_desc = !a->cider_view.lib_desc;
            break;
        case 20:
            if (a->cider_view.search_artist_off > 0) a->cider_view.search_artist_off--;
            break;
        case 21:
            a->cider_view.search_artist_off++;
            break;
        case 22:
            if (a->cider_view.search_album_off > 0) a->cider_view.search_album_off--;
            break;
        case 23:
            a->cider_view.search_album_off++;
            break;
        default:
            if (h.data >= 10 && h.data < 10 + CIDER_SORT_COUNT) {
                int k = h.data - 10;
                if (a->cider_view.lib_sort == k)
                    a->cider_view.lib_desc = !a->cider_view.lib_desc;
                else {
                    a->cider_view.lib_sort = k;
                    a->cider_view.lib_desc = false;
                }
            }
            break;
        }
        if (h.data < 20 && song_table_shown(a)) {
            struct list *table = &a->tabs[a->page];
            table->selected = song_table_rows(a) ? table->work[0] : 0;
            table->first = 0;
            if (a->scroller) *a->scroller = (struct scroll_motion){0};
        }
        break;
    case HOME_TRACK:
        if (a->page == DISCOVER) player_select_record(a, editorial_record(a->editorial), h.data);
        break;
    case HOME_ARTIST: {
        const struct list *record = editorial_record(a->editorial);
        if (a->page == DISCOVER && record)
            catalog_show(a, record->songs[0].id, CATALOG_ARTIST_OF);
        break;
    }
    case HOME_QUEUE: {
        const struct list *record = editorial_record(a->editorial);
        if (a->page != DISCOVER || !record) break;
        if (queue_add_record(a, record))
            a->editorial->record.queue_revision = a->tabs[QUEUE].revision;
        else
            COPY(a->status, "Cannot add this album to the queue.");
        break;
    }
    case HOME_HISTORY:
        if (a->page == DISCOVER) player_select_from(a, HISTORY, h.data);
        break;
    case HOME_UP_NEXT:
        if (a->page == DISCOVER) player_select_from(a, QUEUE, h.data);
        break;
    case EDITORIAL_ITEM:
        editorial_activate(a, (h.data >> 12) & 0xF, (h.data >> 6) & 0x3F, h.data & 0x3F);
        break;
    case EDITORIAL_PREV:
        editorial_scroll(a, (h.data >> 8) & 0xF, h.data & 0xFF, -3);
        break;
    case EDITORIAL_NEXT:
        editorial_scroll(a, (h.data >> 8) & 0xF, h.data & 0xFF, 3);
        break;
    case EDITORIAL_TOGGLE_CHART:
        if (a->editorial) a->editorial->new_show_chart = !a->editorial->new_show_chart;
        break;
    case PAGE_ACTION:
        pages_action(a, h.data);
        break;
    case PAGE_ITEM:
        pages_item(a, h.data);
        break;
    case PAGE_DRAG:
        v->fader = h;
        pages_drag(a, h.data, ui_coord(a, v->y));
        break;
    case ARTIST_STATION:
        if (a->page == CATALOG && a->catalog_mode)
            player_station(a, a->catalog_artist_id, a->catalog_title);
        break;
    case BROWSE_MODE:
        a->browser.songs = h.data != 0;
        a->tabs[LIBRARY].first = 0;
        if (a->scroller) a->scroller->page = PAGES;
        break;
    case BROWSE_LIST:
        if (a->browser.narrow || h.data == 1) {
            a->browser.selected[0] = 0;
            a->browser.collapsed = false;
            a->tabs[LIBRARY].first = a->browser.gallery_row;
            if (a->scroller) a->scroller->page = PAGES;
        } else a->browser.collapsed = !a->browser.collapsed;
        break;
    case BROWSE_PICK:
        browser_pick(a, h.data);
        if (a->scroller) a->scroller->page = PAGES;
        break;
    case BROWSE_SEARCH:
        if (h.data) a->browser.filter[0] = 0;
        a->browser.offset = a->browser.gallery_row = 0;
        if (!*a->browser.selected) a->tabs[LIBRARY].first = 0;
        a->browser.editing = true;
        break;
    case BROWSE_PLAY: {
        int *rows = a->tabs[LIBRARY].work + a->tabs[LIBRARY].capacity;
        int n = browser_indices(a, rows, false);
        if (!browser_page(a) || !n) break;
        if (a->shuffle != !!h.data) player_action(a, SHUFFLE, 0);
        player_select(a, rows[h.data ? queue_random(a, (unsigned)n) : 0]);
        break;
    }
    case ARTIST_STAR: {
        bool profile = a->page == CATALOG && a->catalog_mode && a->pages;
        if (profile ? !a->pages->favorite_known : !browser_page(a) || !a->browser.favorite_known) break;
        const char *id = profile ? a->catalog_artist_id : a->browser.artist_id;
        bool on = profile ? a->pages->favorite : a->browser.favorite;
        bool sent = firefox_artist_favorite(a->ff, id, !on);
        COPY(a->status, sent ? "Updating artist favorite…" : "Could not start artist favorite. Try again.");
        break;
    }
    case SONG_ARTIST:
    case SONG_ALBUM: {
        const struct list *list = &a->tabs[a->page];
        const struct song *song = h.data == -1 && a->have_song ? &a->current :
                                  (unsigned)h.data < (unsigned)list->n ? list->songs + h.data : NULL;
        if (!song) break;
        char artist[sizeof song->artist];
        COPY(artist, song->artist);
        unsigned ticket = a->catalog_ticket;
        if (h.action == SONG_ARTIST && browser_page(a) && !strcmp(a->library_route, "artists") &&
            browser_matches(a, song) && song_id(a->browser.artist_id))
            catalog_show(a, a->browser.artist_id, CATALOG_ARTIST_ID);
        else if (h.action == SONG_ARTIST && song_id(song->artist_id))
            catalog_show(a, song->artist_id, CATALOG_ARTIST_ID);
        else
            catalog_show(a, song->id, h.action == SONG_ARTIST ? CATALOG_ARTIST_OF : CATALOG_ALBUM_OF);
        if (ticket != a->catalog_ticket && a->catalog_mode) {
            COPY(a->catalog_title, artist);
            if (a->pages && !strcmp(a->catalog_artist_id, a->browser.artist_id) && *a->catalog_artist_id)
                COPY(a->pages->portrait.art, a->browser.portrait.art);
        }
        break;
    }
    case CATALOG_ARTIST:
        catalog_show(a, a->catalog_artist_id, CATALOG_ARTIST_ID);
        break;
    case LYRIC_TOOL:
        if (a->controls->sheet == LYRIC_TIMELINE) lyric_timeline_tool(a, h.data);
        break;
    case LYRIC_BLOCK:
        v->fader = h;
        lyric_timeline_press(a, h.data, ui_coord(a, v->x));
        break;
    case LYRICS_LINE:
        if (h.data == -1) {
            lyrics_ui_scroll_active();
            a->dirty = true;
            break;
        }
        // Seek Fade-in Compensation: 0.3 s early, so the fade-in after a
        // seek does not swallow the line's first syllable.
        if (a->duration > 0) {
            double target_s = fmax(0, lyrics_time(a, h.data) - (a->controls->view.no_seek_fade ? 0 : .3));
            lyrics_ui_seek(a, target_s);
            player_action(a, SEEK, target_s / a->duration);
        }
        break;
    case GLASS:
        a->controls->changed = true;
        preferences_action(a, PR_GLASS);
        break;
    case REFRESH: {
        int hub = editorial_hub_for_page(a->page);
        if (hub >= 0 && a->editorial) editorial_load(a, hub, true);
        refresh(a);
        break;
    }
    case FAVORITE: {
        struct list *l = a->tabs + a->page;
        if (h.data < 0 || h.data >= l->n) break;
        heart(a, l->songs + h.data);
        break;
    }
    default:
        player_action(a, h.action, (ui_coord(a, v->x) - h.x) / (double)h.w);
        break;
    }
}
// Use the same geometry for pointer feedback, dragging, resizing and clicks.
static struct hit hit_at(const struct view *v) {
    const struct app *a = v->a;
    int x = ui_coord(a, v->x), y = ui_coord(a, v->y);
    for (int i = a->nhits - 1; i >= 0; i--) {
        struct hit h = a->hits[i];
        if ((unsigned)(x - h.x) < (unsigned)h.w && (unsigned)(y - h.y) < (unsigned)h.h) return h;
    }
    return (struct hit){.action = a->controls->sheet == HIDDEN ? TITLEBAR : PANEL_BLOCK};
}
static unsigned window_edge(int x, int y, int w, int h) {
    if (x < 0 || y < 0) return 0;
    unsigned horizontal = x < 6 ? XDG_TOPLEVEL_RESIZE_EDGE_LEFT
                          : x + 6 >= w ? XDG_TOPLEVEL_RESIZE_EDGE_RIGHT : 0;
    unsigned vertical = y < 6 ? XDG_TOPLEVEL_RESIZE_EDGE_TOP
                        : y + 6 >= h ? XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM : 0;
    return horizontal | vertical;
}
static unsigned resize_edge(const struct view *v) {
    if (v->a->decorated || v->maximized || v->mini) return 0;
    return window_edge(v->x, v->y, v->w, v->h);
}
// Input and animation share CLOCK_MONOTONIC in fractional milliseconds.
static double motion_ms(void) { return scroll_clock(); }
static uint64_t monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
enum { TIP_DELAY = 600 };
static void hover(struct view *v) {
    struct app *a = v->a;
    struct hit h = v->inside && !resize_edge(v) ? hit_at(v) : (struct hit){0};
    if (a->motion) motion_point(a->motion, h, motion_ms());
    int old_x = a->pointer_x, old_y = a->pointer_y;
    a->pointer_x = v->x < 0 ? -1 : ui_coord(a, v->x);
    a->pointer_y = v->y < 0 ? -1 : ui_coord(a, v->y);
    if ((old_x != a->pointer_x || old_y != a->pointer_y) &&
        (ui_rim_at(a, old_x, old_y) || ui_rim_at(a, a->pointer_x, a->pointer_y))) a->dirty = true;
    // A tooltip waits for the pointer to rest on one control. The kernel
    // timer wakes the loop to draw it; moving to another control restarts it.
    if (h.action != a->tip.action || h.data != a->tip.data || h.x != a->tip.x || h.y != a->tip.y) {
        a->dirty |= a->tip_drawn;
        a->tip = h;
        a->tip_since = motion_ms();
        if (h.action && h.action != TITLEBAR && h.action != PANEL_BLOCK)
            ring_timeout(a->ring, TIP_DELAY, TIP_TIMER, false);
    }
    // The time bar and volume follow the pointer at once.
    if (h.action == SEEK || h.action == VOLUME) a->dirty = true;
}
static uint32_t pointer_shape(const struct view *v) {
    switch (resize_edge(v)) {
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP:
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT:
    case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT:
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT:
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE;
    }
    struct hit h = hit_at(v);
    if (h.action == LYRIC_BLOCK || v->fader.action == LYRIC_BLOCK)
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE;
    if (v->fader.action == PAGE_DRAG) return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING;
    if (h.action == PAGE_DRAG) return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB;
    if (h.action == PREF_ACTION && h.data == PR_FILTER) return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
    if ((h.action == FOCUS && h.data == 1) || (h.action == PANEL_BLOCK && h.data == 1))
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
    return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
}
static void update_pointer(struct view *v) {
    if (!v->inside || !v->cursor_device) return;
    uint32_t shape = pointer_shape(v);
    if (v->cursor_shape == shape) return;
    wp_cursor_shape_device_v1_set_shape(v->cursor_device, v->enter_serial, shape);
    v->cursor_shape = shape;
}
static void bind_cursor(struct view *v) {
    if (v->cursor_manager && v->pointer && !v->cursor_device) {
        v->cursor_device = wp_cursor_shape_manager_v1_get_pointer(v->cursor_manager, v->pointer);
        update_pointer(v);
    }
}
static void clear_cursor(struct view *v) {
    if (v->cursor_device) wp_cursor_shape_device_v1_destroy(v->cursor_device);
    v->cursor_device = NULL;
    v->cursor_shape = 0;
}
static struct queue_drawer *pointer_drawer(const struct view *v) {
    const struct app *a = v->a;
    return v->inside ? queue_drawer_at(a, ui_coord(a, v->x), ui_coord(a, v->y)) : NULL;
}
static int queue_gap(const struct view *v) {
    const struct app *a = v->a;
    if (!v->inside || a->controls->sheet != HIDDEN ||
        (a->drop.page != QUEUE && a->drop.page != a->page)) return -1;
    struct hit h = hit_at(v);
    int gap;
    if (h.action == QUEUE_ROW) {
        struct queue_drawer *drawer = pointer_drawer(v);
        if (!drawer) return -1;
        gap = queue_drawer_gap(drawer, h, ui_coord(a, v->y));
    } else if (a->page == QUEUE && h.action == ROW)
        gap = h.data + (ui_coord(a, v->y) >= h.y + h.h / 2);
    else if (h.action == QUEUE_END || (h.action == TAB && h.data == QUEUE))
        gap = a->tabs[QUEUE].n;
    else
        return -1;
    return queue_active(a) && gap <= a->queue_index ? -1 : gap;
}

static void point(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p;
    (void)t;
    struct view *v = d;
    if (v->screen.window.pointer) {
        if (!v->screen.window.touching) {
            v->screen.window.x = wl_fixed_to_int(x);
            v->screen.window.y = wl_fixed_to_int(y);
        }
        return;
    }
    if (v->pointer_in_popover) {
        popover_pointer_motion(v->a->popover, wl_fixed_to_int(x), wl_fixed_to_int(y));
        return;
    }
    v->x = wl_fixed_to_int(x);
    v->y = wl_fixed_to_int(y);
    adjust_fader(v);
    struct app *a = v->a;
    if ((v->pressed.action == ROW || v->pressed.action == QUEUE_ROW) &&
        a->drop.source >= 0 && (a->drop.page == QUEUE || a->drop.page == a->page)) {
        int x = ui_coord(a, v->x), y = ui_coord(a, v->y);
        if (!a->drop.dragging && (abs(x - a->drop.x) >= 9 || abs(y - a->drop.y) >= 9))
            a->drop.dragging = true;
        if (a->drop.dragging) {
            a->drop.before = queue_gap(v);
            a->drop.x = x;
            a->drop.y = y;
            a->dirty = true;
        }
    }
    hover(v);
    update_pointer(v);
}
static void enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x,
                  wl_fixed_t y) {
    struct view *v = d;
    if (s && s == v->screen.window.surface) {
        v->inside = false;
        v->screen.window.pointer = true;
        point(d, p, serial, x, y);
        return;
    }
    if (v->a->popover && s && s == popover_surface(v->a->popover)) {
        v->pointer_in_popover = true;
        v->inside = false;
        popover_pointer_enter(v->a->popover, wl_fixed_to_int(x), wl_fixed_to_int(y));
        return;
    }
    if (s != v->surface) return;
    v->pointer_in_popover = false;
    v->inside = true;
    v->enter_serial = serial;
    v->cursor_shape = 0;
    point(d, p, serial, x, y);
}
// Seek once, where the time bar was released. Losing the pointer cancels.
static void release_fader(struct view *v, bool commit) {
    struct app *a = v->a;
    if (v->fader.action == LYRIC_BLOCK)
        lyric_timeline_release(a, commit && a->controls->sheet == LYRIC_TIMELINE);
    if (v->fader.action == PAGE_DRAG)
        pages_drag_end(a, commit && a->page == CATALOG && a->controls->sheet == HIDDEN);
    if (v->fader.action == SEEK && a->seekbar.dragging) {
        if (commit && a->duration > 0 && a->seekbar.scrub >= 0) {
            seekbar_release(&a->seekbar, a->duration, seekbar_now());
            lyrics_ui_seek(a, a->seekbar.scrub * a->duration);
            player_action(a, SEEK, a->seekbar.scrub);
        }
        a->seekbar.dragging = false;
        a->dirty = true;
    }
    v->fader.action = NO_ACTION;
}
static void leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)p;
    (void)serial;
    struct view *v = d;
    if (v->screen.window.pointer) {
        v->screen.window.pointer = false;
        if (!v->screen.window.touching) v->screen.window.pressed = NO_ACTION;
        return;
    }
    if (v->pointer_in_popover || (v->a->popover && s && s == popover_surface(v->a->popover))) {
        v->pointer_in_popover = false;
        popover_pointer_leave(v->a->popover);
        return;
    }
    v->inside = false;
    v->scroll = (struct scroll_input){0};
    if (v->a->drop.dragging) v->a->dirty = true;
    v->a->drop.dragging = false;
    v->pressed = (struct hit){0};
    release_fader(v, false);
    v->x = v->y = -1;
    motion_button(v->a->motion, (struct hit){0}, false, motion_ms());
    hover(v);
}
// Drags, text fields and the window act on press. Everything else acts on
// release over the control that was pressed, so sliding off cancels it.
static bool acts_on_press(enum action act) {
    return action_drags(act) || act == TITLEBAR || act == FOCUS || act == PANEL_BLOCK || act == DISMISS;
}
static void click(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button,
                  uint32_t state) {
    (void)p;
    (void)time;
    struct view *v = d;
    if (v->screen.window.pointer) {
        struct screen_window *win = &v->screen.window;
        if (button != BTN_LEFT || win->touching) return;
        if (!win->fullscreen && state == WL_POINTER_BUTTON_STATE_PRESSED) {
            unsigned edge = window_edge(win->x, win->y, win->w, win->h);
            if (edge) {
                xdg_toplevel_resize(win->top, v->seat, serial, edge);
                return;
            }
            if (!player_target(&win->layout, win->x, win->y).action) {
                xdg_toplevel_move(win->top, v->seat, serial);
                return;
            }
        }
        screen_button(v->a, state == WL_POINTER_BUTTON_STATE_PRESSED);
        return;
    }
    if (v->pointer_in_popover) {
        popover_pointer_button(v->a->popover, button, state == WL_POINTER_BUTTON_STATE_PRESSED);
        return;
    }
    if (button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_RELEASED) {
        release_fader(v, true);
        motion_button(v->a->motion, (struct hit){0}, false, motion_ms());
        struct hit pressed = v->pressed;
        v->pressed = (struct hit){0};
        if (v->a->drop.dragging) {
            struct app *a = v->a;
            a->drop.dragging = false;
            // A wheel gesture or track change may have moved the gap.
            if (a->drop.before >= 0 && (queue_gap(v) != a->drop.before || !queue_drop(a, a->drop.before)))
                COPY(a->status, "Queue changed or full. Try again.");
            a->dirty = true;
            return;
        }
        if (pressed.action && v->inside) {
            struct hit h = hit_at(v);
            if (h.action == pressed.action && h.data == pressed.data) action(v, h, serial);
        }
    }
    if ((button != BTN_LEFT && button != BTN_RIGHT) || state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (!v->inside) return;
    plugins_serial(v->a, v->seat, serial);
    unsigned edge = resize_edge(v);
    if (edge && v->top && button == BTN_LEFT) {
        xdg_toplevel_resize(v->top, v->seat, serial, edge);
        return;
    }
    // A press while a list coasts only stops it: the row under the pointer
    // is moving and was not the one aimed at.
    struct queue_drawer *drawer = pointer_drawer(v);
    if (drawer ? scroll_catch(&drawer->scroll, &drawer->model, motion_ms()) : scroll_press(v->a, motion_ms())) {
        v->pressed = (struct hit){0};
        v->a->dirty = true;
        return;
    }
    struct hit h = hit_at(v);
    if (button == BTN_RIGHT) {
        if (h.action == BROWSE_PICK) {
            browser_pick(v->a, h.data);
            open_menu(v->a, BROWSER_OPTIONS);
        } else if (h.action == ROW || h.action == SAVE_COPY || h.action == TRACK_MENU || h.action == FAVORITE ||
                   ((h.action == SONG_ALBUM || h.action == SONG_ARTIST) && h.data >= 0))
            menu_track(v->a, h.data);
        return;
    }
    if (h.action == ROW || h.action == QUEUE_ROW) {
        struct app *a = v->a;
        a->drop.x = ui_coord(a, v->x);
        a->drop.y = ui_coord(a, v->y);
        a->drop.page = h.action == QUEUE_ROW ? QUEUE : a->page;
        a->drop.source = -1;
        if (h.data >= 0 && h.data < a->tabs[a->drop.page].n) {
            a->drop.song = a->tabs[a->drop.page].songs[h.data];
            if (!*a->drop.song.collection &&
                (a->drop.page != QUEUE || !queue_active(a) || h.data > a->queue_index))
                a->drop.source = h.data;
        }
    }
    motion_button(v->a->motion, h, true, motion_ms());
    if (acts_on_press(h.action)) {
        v->pressed = (struct hit){0};
        action(v, h, serial);
    } else
        v->pressed = h;
}
static void axis_lift(struct view *v, double velocity) {
    struct queue_drawer *drawer = v->scroll.drawer;
    if (drawer)
        queue_drawer_lift(drawer, v->a, velocity, motion_ms());
    else
        scroll_lift(v->a, velocity, motion_ms());
}
// Changing columns ends finger tracking without transferring momentum or
// partial wheel detents between the page and Playing Next.
static void axis_target(struct view *v) {
    struct scroll_input *s = &v->scroll;
    struct queue_drawer *drawer = pointer_drawer(v);
    if (s->drawer == drawer) return;
    if (s->history.n || s->holding) axis_lift(v, 0);
    s->drawer = drawer;
    s->history.n = 0;
    s->remainder = 0;
}
// One wheel detent may arrive as several high-resolution events. Each also
// carries a regular axis distance. Resolve the pair once, at wl_pointer.frame.
static void axis_frame(void *d, struct wl_pointer *p) {
    (void)p;
    struct view *v = d;
    struct scroll_input *s = &v->scroll;
    struct axis_frame f = s->frame;
    s->frame = (struct axis_frame){0};
    if (v->inside && (f.ticks || f.distance)) {
        struct app *a = v->a;
        struct controls *c = a->controls;
        axis_target(v);
        // The wheel over the volume slider turns the volume, a key step a notch.
        if ((f.ticks || f.wheel || v->legacy_axis) && c->sheet == HIDDEN && hit_at(v).action == VOLUME) {
            int notches = f.ticks / 120;
            if (!notches) notches = (f.ticks ? f.ticks : f.distance) > 0 ? 1 : -1;
            for (int i = 0; i < abs(notches) && i < 10; i++) command(a, notches > 0 ? CMD_DOWN : CMD_UP);
            return;
        }
        bool menu = c->sheet != HIDDEN;
        bool wheel = f.ticks || f.wheel || v->legacy_axis;
        int speed = c->view.scroll_speed, unit;
        int64_t amount;
        if (wheel) {
            // v4 has no frame, source or detent information. Treat ten
            // surface units as one notch and retain fractional movements.
            unit = (f.ticks ? 120 : wl_fixed_from_int(10)) * SCROLL_DEFAULT;
            // One notch moves one row of the list under the pointer.
            int increment = s->drawer ? DRAWER_ROW : menu ? 48 : a->page == PREFS_PAGE ? 26 :
                            c->view.compact ? 48 : 60;
            amount = (f.ticks ? f.ticks : f.distance) * speed * increment;
        } else {
            // Touchpad distance is in surface units, already independent of
            // monitor scale. Apply UI zoom before rounding to pixels or rows.
            unit = wl_fixed_from_int(1) * 100;
            int limit = wl_fixed_from_int(8192);
            int raw = f.distance < -limit ? -limit : f.distance > limit ? limit : (int)f.distance;
            amount = (int64_t)ui_coord(a, raw) * speed;
        }
        if (s->page != a->page || s->sheet != c->sheet || s->unit != unit || s->speed != speed ||
            (amount < 0) != (s->remainder < 0))
            s->remainder = 0;
        s->page = a->page;
        s->sheet = c->sheet;
        s->unit = unit;
        s->speed = speed;
        amount += s->remainder;
        int64_t steps = amount / unit;
        s->remainder = amount % unit;
        if (wheel)
            s->history.n = 0;
        else {
            scroll_sample(&s->history, f.time, (double)amount / unit);
            s->scrolled = true;
        }
        if (steps) {
            if (v->stats && !v->input_ns) v->input_ns = monotonic_ns();
            int by = steps < -8192 ? -8192 : steps > 8192 ? 8192 : (int)steps;
            if (s->drawer)
                queue_drawer_scroll(s->drawer, a, by, wheel, motion_ms());
            else if (lyrics_ui_contains(a, ui_coord(a, v->x), ui_coord(a, v->y))) {
                lyrics_ui_wheel((double)by);
                a->dirty = true;
            } else if (!menu && browser_page(a) && !a->browser.collapsed &&
                       ui_coord(a, v->x) >= a->browser.list_start &&
                       ui_coord(a, v->x) < a->browser.list_end && ui_coord(a, v->y) >= 78) {
                int offset = a->browser.offset + by;
                a->browser.offset = offset < 0 ? 0 : offset > a->browser.limit ? a->browser.limit : offset;
                s->history.n = 0;
                a->dirty = true;
            } else if (menu)
                sheet_scroll(a, by, wheel, motion_ms());
            else
                scroll_pixels(a, by, wheel, motion_ms());
        }
    }
    if (f.stop) {
        s->remainder = 0;
        // Fingers lifted: their velocity carries the view on.
        if (v->inside) axis_lift(v, scroll_velocity(&s->history, f.stop_time));
        s->history.n = 0;
    }
}
static void axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t which, wl_fixed_t value) {
    if (which != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    struct view *v = d;
    if (v->pointer_in_popover) {
        popover_pointer_scroll(v->a->popover, wl_fixed_to_double(value));
        return;
    }
    v->scroll.frame.distance += value;
    v->scroll.frame.time = t;
    if (v->legacy_axis) axis_frame(d, p);
}
static void axis_source(void *d, struct wl_pointer *p, uint32_t source) {
    (void)p;
    ((struct view *)d)->scroll.frame.wheel =
        source == WL_POINTER_AXIS_SOURCE_WHEEL || source == WL_POINTER_AXIS_SOURCE_WHEEL_TILT;
}
static void axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t which) {
    (void)p;
    if (which != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    struct axis_frame *f = &((struct view *)d)->scroll.frame;
    f->stop = true;
    f->stop_time = t;
}
// Two or more fingers resting on the touchpad hold a coasting list where it
// is. Lifting them without scrolling lets a stretched page spring back.
static void hold_begin(void *d, struct zwp_pointer_gesture_hold_v1 *g, uint32_t serial, uint32_t time,
                       struct wl_surface *surface, uint32_t fingers) {
    (void)g;
    (void)serial;
    (void)time;
    struct view *v = d;
    if (surface != v->surface || fingers < 2) return;
    axis_target(v);
    v->scroll.holding = true;
    v->scroll.scrolled = false;
    v->scroll.history.n = 0;
    struct queue_drawer *drawer = v->scroll.drawer;
    if (!drawer)
        scroll_hold(v->a, motion_ms());
    else if (drawer->scroll.phase == SCROLL_FLING)
        queue_drawer_scroll(drawer, v->a, 0, false, motion_ms());
}
static void hold_end(void *d, struct zwp_pointer_gesture_hold_v1 *g, uint32_t serial, uint32_t time,
                     int32_t cancelled) {
    (void)g;
    (void)serial;
    (void)time;
    (void)cancelled;
    struct view *v = d;
    if (!v->scroll.holding) return;
    v->scroll.holding = false;
    if (!v->scroll.scrolled) axis_lift(v, 0);
}
static const struct zwp_pointer_gesture_hold_v1_listener hold_listen = {.begin = hold_begin,
                                                                         .end = hold_end};
static void bind_gestures(struct view *v) {
    if (v->gestures && v->pointer && !v->hold &&
        zwp_pointer_gestures_v1_get_version(v->gestures) >= ZWP_POINTER_GESTURES_V1_GET_HOLD_GESTURE_SINCE_VERSION) {
        v->hold = zwp_pointer_gestures_v1_get_hold_gesture(v->gestures, v->pointer);
        zwp_pointer_gesture_hold_v1_add_listener(v->hold, &hold_listen, v);
    }
}
static void clear_gestures(struct view *v) {
    if (v->hold) zwp_pointer_gesture_hold_v1_destroy(v->hold);
    v->hold = NULL;
}
static void axis_discrete(void *d, struct wl_pointer *p, uint32_t which, int32_t value) {
    (void)p;
    if (which == WL_POINTER_AXIS_VERTICAL_SCROLL)
        ((struct view *)d)->scroll.frame.ticks = (int64_t)value * 120;
}
static void axis_value120(void *d, struct wl_pointer *p, uint32_t which, int32_t value) {
    (void)p;
    if (which == WL_POINTER_AXIS_VERTICAL_SCROLL) ((struct view *)d)->scroll.frame.ticks += value;
}
static const struct wl_pointer_listener mouse = {
    .enter = enter, .leave = leave, .motion = point, .button = click, .axis = axis,
    .frame = axis_frame, .axis_source = axis_source, .axis_stop = axis_stop,
    .axis_discrete = axis_discrete, .axis_value120 = axis_value120};
#include "touch_view.h"
static void keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int fd, uint32_t size) {
    (void)k;
    struct view *v = d;
    char *data = fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0 && size <= 8 * MIB
                     ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0)
                     : MAP_FAILED;
    close(fd);
    if (data == MAP_FAILED) return;
    struct xkb_keymap *map = xkb_keymap_new_from_buffer(
        v->keys, data, size - 1, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(data, size);
    if (!map) return;
    xkb_state_unref(v->state);
    v->state = xkb_state_new(map);
    xkb_keymap_unref(map);
}
static void focus(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *surface,
                  struct wl_array *keys) {
    (void)k;
    (void)s;
    (void)keys;
    struct view *v = d;
    v->screen.window.keyboard = surface && surface == v->screen.window.surface;
    if (v->a->popover && surface && surface == popover_surface(v->a->popover)) {
        v->keyboard_in_popover = true;
    } else {
        v->keyboard_in_popover = false;
        v->a->focused = (surface == v->surface);
    }
}
static void blur(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *surface) {
    (void)k;
    (void)s;
    struct view *v = d;
    v->screen.window.keyboard = false;
    if (v->keyboard_in_popover || (v->a->popover && surface && surface == popover_surface(v->a->popover))) {
        v->keyboard_in_popover = false;
        popover_keyboard_leave(v->a->popover);
    } else if (surface == v->surface) {
        v->a->focused = false;
    }
}
static void modifiers(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t latch,
                      uint32_t lock, uint32_t group) {
    (void)k;
    (void)s;
    struct view *v = d;
    if (v->state) xkb_state_update_mask(v->state, dep, latch, lock, 0, 0, group);
}
static bool browser_key(struct app *a, unsigned sym, unsigned mods, const char *utf) {
    struct library_browser *g = &a->browser;
    struct list *library = a->tabs + LIBRARY;
    int *rows = library->work, step = sym == XKB_KEY_Down ? 1 : sym == XKB_KEY_Up ? -1 : 0;
    if (g->editing) {
        size_t n = strlen(g->filter), bytes = strlen(utf);
        if (sym == XKB_KEY_Escape) {
            g->editing = false;
            g->filter[0] = 0;
        } else if (sym == XKB_KEY_Return || step) {
            int count = browser_indices(a, rows, true);
            if (count) browser_pick(a, rows[step < 0 ? count - 1 : 0]);
        } else if (sym == XKB_KEY_BackSpace && n) {
            while (n && ((unsigned char)g->filter[--n] & 192) == 128) {}
            g->filter[n] = 0;
        } else if (!(mods & ~2u) && bytes && (unsigned char)*utf >= 32 && n + bytes < sizeof g->filter)
            memcpy(g->filter + n, utf, bytes + 1);
        g->offset = g->gallery_row = 0;
        if (!*g->selected) library->first = 0;
        return true;
    }
    if (mods || (!step && sym != XKB_KEY_Return)) return false;
    if ((!*g->selected || !g->songs) && step) {
        int count = browser_indices(a, rows, true);
        int i = 0;
        while (i < count && !browser_matches(a, &a->tabs[LIBRARY].songs[rows[i]])) i++;
        if (i == count) i = step < 0 ? count - 1 : 0;
        else if (i + step >= 0 && i + step < count) i += step;
        if (count) {
            browser_pick(a, rows[i]);
            int stride = !strcmp(a->library_route, "artists") ? 56 : 40;
            int visible = count * stride - g->limit;
            if (g->offset > i * stride) g->offset = i * stride;
            if ((i + 1) * stride - visible > g->offset) g->offset = (i + 1) * stride - visible;
        }
        return true;
    }
    struct list *l = &a->tabs[LIBRARY];
    rows += library->capacity;
    int n = browser_indices(a, rows, false);
    if (!n) return true;
    int at = 0;
    while (at < n && rows[at] != l->selected) at++;
    if (at == n) at = 0;
    if (!step) player_select(a, rows[at]);
    else {
        if (at + step >= 0 && at + step < n) at += step;
        l->selected = rows[at];
        if (at < l->first) scroll_glide_to(a, at, motion_ms());
        if (at >= l->first + a->visible) scroll_glide_to(a, at - a->visible + 1, motion_ms());
    }
    return true;
}
static void dispatch_key(struct view *v, xkb_keysym_t sym, unsigned mods, const char *utf);
static void key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t when, uint32_t code,
                uint32_t state) {
    (void)k;
    (void)serial;
    (void)when;
    struct view *v = d;
    if (!v->state || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    plugins_serial(v->a, v->seat, serial);
    code += 8;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(v->state, code);
    if (v->screen.window.keyboard) {
        screen_key(v->a, sym);
        return;
    }
    if (v->keyboard_in_popover) {
        popover_key(v->a->popover, sym);
        return;
    }
    bool ctrl = xkb_state_mod_name_is_active(v->state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    unsigned mods = ctrl;
    if (xkb_state_mod_name_is_active(v->state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= 2;
    if (xkb_state_mod_name_is_active(v->state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 4;
    if (xkb_state_mod_name_is_active(v->state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= 8;
    char utf[16] = {0};
    int nbytes = xkb_state_key_get_utf8(v->state, code, utf, sizeof utf);
    if (nbytes < 0 || (size_t)nbytes >= sizeof utf) utf[0] = 0;
    dispatch_key(v, sym, mods, utf);
}
static void dispatch_key(struct view *v, xkb_keysym_t sym, unsigned mods, const char *utf) {
    struct app *a = v->a;
    struct list *l = a->tabs + a->page;
    bool ctrl = mods & 1;
    a->dirty = true;
    if (browser_page(a) && a->controls->sheet == HIDDEN && browser_key(a, sym, mods, utf)) return;
    if (menu_key(a, sym, mods, utf)) return;
    // Keep text editing and any customized shortcut ahead of queue history.
    if (mods == 1 && xkb_keysym_to_lower(sym) == XKB_KEY_z && !a->typing &&
        !a->browser.editing && !a->controls->view.filtering && a->controls->sheet == HIDDEN &&
        !a->drop.dragging && queue_can_undo(a)) {
        queue_undo(a);
        return;
    }
    if (a->page == CATALOG && !a->typing && pages_key(a, sym)) return;
    if (mods == 3 && xkb_keysym_to_lower(sym) == XKB_KEY_q)
        a->finished = true;
    else if (sym == XKB_KEY_Escape) {
        a->typing = false;
        a->controls->paste_page = PAGES;
    } else if (a->typing) {
        size_t n = strlen(a->query);
        if (sym == XKB_KEY_Return) {
            a->typing = false;
            refresh(a);
        } else if (sym == XKB_KEY_BackSpace && n) {
            while (n && ((unsigned char)a->query[--n] & 192) == 128) {
            }
            a->query[n] = 0;
        } else if (!ctrl) {
            size_t count = strlen(utf);
            if (n + count < sizeof a->query && (unsigned char)utf[0] >= 32)
                memcpy(a->query + n, utf, count + 1);
        }
    } else if (song_table_shown(a) &&
               (sym == XKB_KEY_Up || sym == XKB_KEY_Down || sym == XKB_KEY_Home || sym == XKB_KEY_End ||
                sym == XKB_KEY_Page_Up || sym == XKB_KEY_Page_Down || sym == XKB_KEY_Return ||
                sym == XKB_KEY_Menu || (sym == XKB_KEY_F10 && (mods & 2)))) {
        int n = song_table_rows(a);
        if (!n) return;
        int row = song_table_position(a, l->selected);
        if (row < 0) row = 0;
        int visible = a->visible > 0 ? a->visible : 1;
        switch (sym) {
        case XKB_KEY_Return: player_select(a, l->work[row]); return;
        case XKB_KEY_Menu: case XKB_KEY_F10: menu_track(a, l->work[row]); return;
        case XKB_KEY_Home: row = 0; break;
        case XKB_KEY_End: row = n - 1; break;
        case XKB_KEY_Page_Up: row -= visible; break;
        case XKB_KEY_Page_Down: row += visible; break;
        case XKB_KEY_Up: --row; break;
        case XKB_KEY_Down: ++row; break;
        }
        row = row < 0 ? 0 : row >= n ? n - 1 : row;
        l->selected = l->work[row];
        int first = l->first;
        if (row < first) first = row;
        if (row >= first + visible) first = row - visible + 1;
        if (first != l->first && !scroll_glide_to(a, first, motion_ms())) l->first = first;
    } else if (sym == XKB_KEY_Up || sym == XKB_KEY_Down) {
        if (sym == XKB_KEY_Up && l->selected > 0) l->selected--;
        if (sym == XKB_KEY_Down && l->selected + 1 < l->n) l->selected++;
        int first = l->first;
        if (a->page == DISCOVER && l->selected < 5) {
            a->featured = l->selected;
            first = 0;
        }
        if (l->selected < first) first = l->selected;
        if (l->selected >= first + a->visible) first = l->selected - a->visible + 1;
        // Glide to keep the selection in view, as a wheel notch would.
        if (first != l->first && !scroll_glide_to(a, first, motion_ms())) l->first = first;
    } else if (sym == XKB_KEY_Return) {
        if (!cloud_pick(a, l->selected) && !catalog_expand(a, l->selected)) player_select(a, l->selected);
    } else if (sym == XKB_KEY_Menu || (sym == XKB_KEY_F10 && (mods & 2)))
        menu_track(a, l->selected);
    else if (!mods && sym == XKB_KEY_Right)
        player_action(a, NEXT, 0);
    else if (!mods && sym == XKB_KEY_Left)
        player_action(a, PREV, 0);
    else if (!mods && sym == XKB_KEY_s)
        player_stop(a);
    else if (!mods && sym == XKB_KEY_g) {
        preferences_action(a, PR_GLASS);
        a->controls->changed = true;
    } else if (mods == 1 && sym == XKB_KEY_1) {
        catalog_open(a, "recently-added", "Recently Added");
    } else if (mods == 1 && sym == XKB_KEY_2) {
        catalog_open(a, "songs", "Songs");
    } else if (mods == 1 && sym == XKB_KEY_3) {
        catalog_open(a, "albums", "Albums");
    } else if (mods == 1 && sym == XKB_KEY_4) {
        catalog_open(a, "artists", "Artists");
    } else if (mods == 1 && xkb_keysym_to_lower(sym) == XKB_KEY_h) {
        navigate(a, DISCOVER);
    } else if (mods == 1 && xkb_keysym_to_lower(sym) == XKB_KEY_n) {
        navigate(a, TOP);
    } else if (mods == 1 && xkb_keysym_to_lower(sym) == XKB_KEY_p) {
        command(a, CMD_IMMERSIVE);
    }
}
static void repeat(void *d, struct wl_keyboard *k, int rate, int delay) {
    (void)d;
    (void)k;
    (void)rate;
    (void)delay;
}
static const struct wl_keyboard_listener keyboard = {.keymap = keymap,
                                                     .enter = focus,
                                                     .leave = blur,
                                                     .key = key,
                                                     .modifiers = modifiers,
                                                     .repeat_info = repeat};
static void capabilities(void *d, struct wl_seat *seat, uint32_t caps) {
    struct view *v = d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !v->pointer) {
        v->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(v->pointer, &mouse, v);
        bind_cursor(v);
        bind_gestures(v);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && v->pointer) {
        v->inside = v->screen.window.pointer = false;
        v->scroll = (struct scroll_input){0};
        v->pressed = (struct hit){0};
        if (v->a->drop.dragging) v->a->dirty = true;
        v->a->drop.dragging = false;
        release_fader(v, false);
        motion_button(v->a->motion, (struct hit){0}, false, motion_ms());
        hover(v);
        clear_cursor(v);
        clear_gestures(v);
        wl_pointer_release(v->pointer);
        v->pointer = NULL;
    }
    touch_capabilities(v, seat, caps);
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !v->keyboard) {
        v->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(v->keyboard, &keyboard, v);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && v->keyboard) {
        v->screen.window.keyboard = false;
        wl_keyboard_release(v->keyboard);
        v->keyboard = NULL;
    }
}
static void seatname(void *d, struct wl_seat *seat, const char *name) {
    (void)d;
    (void)seat;
    (void)name;
}
static const struct wl_seat_listener seat_listen = {.capabilities = capabilities, .name = seatname};
static void pong(void *d, struct xdg_wm_base *wm, uint32_t serial) {
    (void)d;
    xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener wm_listen = {.ping = pong};
static void clock_used(void *d, struct wp_presentation *p, uint32_t clock) {
    (void)p;
    ((struct view *)d)->monotonic = clock == CLOCK_MONOTONIC;
}
static const struct wp_presentation_listener presentation_listen = {.clock_id = clock_used};
static void feedback_done(struct feedback *f) {
    wp_presentation_feedback_destroy(f->object);
    f->object = NULL;
}
static void feedback_output(void *d, struct wp_presentation_feedback *f, struct wl_output *o) {
    (void)d, (void)f, (void)o;
}
static void feedback_presented(void *d, struct wp_presentation_feedback *fb, uint32_t sec_hi,
                               uint32_t sec_lo, uint32_t nsec, uint32_t refresh, uint32_t seq_hi,
                               uint32_t seq_lo, uint32_t flags) {
    (void)fb, (void)seq_hi, (void)seq_lo, (void)flags;
    struct feedback *f = d;
    struct view *v = f->view;
    uint64_t ns = (((uint64_t)sec_hi << 32) | sec_lo) * 1000000000u + nsec;
    if (v->monotonic) {
        scanout_presented(&v->scanout, ns, refresh);
        stats_presented(v->stats, f->animating, ns, refresh);
        if (v->stats && f->input_ns && ns > f->input_ns)
            stats_add(v->stats, STAT_LATENCY, ns - f->input_ns);
    }
    feedback_done(f);
}
static void feedback_discarded(void *d, struct wp_presentation_feedback *f) {
    (void)f;
    feedback_done(d);
}
static const struct wp_presentation_feedback_listener feedback_listen = {
    .sync_output = feedback_output, .presented = feedback_presented, .discarded = feedback_discarded};
// Ask for this commit's scanout time. A few frames can be in flight; with
// every slot taken, the frame goes unmeasured and the grid still holds.
static struct feedback *request_feedback(struct view *v) {
    if (!v->presentation) return NULL;
    for (unsigned i = 0; i < LEN(v->feedback); i++) {
        struct feedback *f = &v->feedback[i];
        if (f->object) continue;
        f->view = v;
        f->object = wp_presentation_feedback(v->presentation, v->surface);
        f->input_ns = 0;
        f->animating = false;
        wp_presentation_feedback_add_listener(f->object, &feedback_listen, f);
        return f;
    }
    return NULL;
}
// Sample animation at the predicted scanout of this frame, or without
// feedback at the frame callback's time, and never move backwards.
static double animation_time(struct view *v) {
    double t;
    if (!v->monotonic || !scanout_sample(&v->scanout, monotonic_ns(), &t))
        t = (double)frame_sample(&v->frame_time, (uint64_t)motion_ms());
    if (t < v->animation_ms) t = v->animation_ms;
    return v->animation_ms = t;
}
static void global(void *d, struct wl_registry *r, uint32_t name, const char *type, uint32_t version) {
    struct view *v = d;
    if (!strcmp(type, "wl_compositor") && version >= 4 && !v->compositor) {
        v->compositor = wl_registry_bind(r, name, &wl_compositor_interface, version >= 6 ? 6 : 4);
        popover_set_wayland(v->a->popover, v->compositor, v->shm);
    } else if (!strcmp(type, "wl_output")) {
        screen_global(&v->screen, r, name, version);
    } else if (!strcmp(type, "wl_shm") && !v->shm) {
        v->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
        popover_set_wayland(v->a->popover, v->compositor, v->shm);
    } else if (!strcmp(type, "xdg_wm_base") && !v->wm) {
        v->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(v->wm, &wm_listen, v);
    } else if (!strcmp(type, zxdg_decoration_manager_v1_interface.name) && !v->decorations) {
        v->decorations = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(type, wp_cursor_shape_manager_v1_interface.name) && !v->cursor_manager) {
        v->cursor_manager = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
        v->manager_name = name;
        bind_cursor(v);
    } else if (!strcmp(type, zwp_pointer_gestures_v1_interface.name) && !v->gestures) {
        v->gestures = wl_registry_bind(r, name, &zwp_pointer_gestures_v1_interface, version < 3 ? version : 3);
        v->gestures_name = name;
        bind_gestures(v);
    } else if (!strcmp(type, wp_presentation_interface.name) && !v->presentation) {
        v->presentation = wl_registry_bind(r, name, &wp_presentation_interface, 1);
        wp_presentation_add_listener(v->presentation, &presentation_listen, v);
    } else if (!strcmp(type, "wl_seat") && version >= 4 && !v->seat) {
        v->legacy_axis = version < WL_POINTER_FRAME_SINCE_VERSION;
        v->seat = wl_registry_bind(r, name, &wl_seat_interface, version < 8 ? version : 8);
        wl_seat_add_listener(v->seat, &seat_listen, v);
    }
    v->screen.compositor = v->compositor;
    v->screen.wm = v->wm;
    v->screen.shm = v->shm;
    plugins_global(v->a, r, name, type, version);
    popover_global(v->a->popover, r, name, type, version);
    if (v->direct) gpu_global(r, name, type, version);
}
static void unglobal(void *d, struct wl_registry *r, uint32_t n) {
    (void)r;
    struct view *v = d;
    screen_remove(v->a, n);
    popover_global_remove(v->a->popover, n);
    if (v->cursor_manager && n == v->manager_name) {
        clear_cursor(v);
        wp_cursor_shape_manager_v1_destroy(v->cursor_manager);
        v->cursor_manager = NULL;
    }
    if (v->gestures && n == v->gestures_name) {
        clear_gestures(v);
        zwp_pointer_gestures_v1_destroy(v->gestures);
        v->gestures = NULL;
    }
}
static const struct wl_registry_listener registry_listen = {.global = global, .global_remove = unglobal};
static void decoration_mode(void *d, struct zxdg_toplevel_decoration_v1 *decoration, uint32_t mode) {
    (void)decoration;
    struct view *v = d;
    // Apply together with the next xdg_surface.configure.
    v->server_frame = mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}
static const struct zxdg_toplevel_decoration_v1_listener decoration_events = {.configure =
                                                                                  decoration_mode};
static void configure(void *d, struct xdg_surface *s, uint32_t id) {
    struct view *v = d;
    xdg_surface_ack_configure(s, id);
    v->a->decorated = v->server_frame;
    v->configured = true;
    v->a->dirty = true;
}
static void resized(void *d, struct xdg_toplevel *top, int w, int h, struct wl_array *states) {
    (void)top;
    struct view *v = d;
    if (w > 0 && h > 0 && (v->w != (unsigned)w || v->h != (unsigned)h)) {
        v->w = w;
        v->h = h;
        v->resize = true;
    }
    v->maximized = false;
    uint32_t *item;
    wl_array_for_each(item, states) if (*item == XDG_TOPLEVEL_STATE_MAXIMIZED) v->maximized = true;
}
static struct view *active_view;
void pear_window_raise(struct app *a) {
    (void)a;
    if (!active_view) return;
    if (active_view->x11) x11_visible(active_view->x11, true);
    else if (!active_view->surface) return;
    active_view->hidden = false;
    active_view->a->dirty = true;
    if (active_view->top) wl_surface_commit(active_view->surface);
}
void pear_window_hide(struct app *a) {
    (void)a;
    if (!active_view || (!active_view->top && !active_view->x11)) return;
    active_view->hidden = true;
    ui_trim_glass(active_view->a);
    if (active_view->x11) x11_visible(active_view->x11, false);
    else xdg_toplevel_set_minimized(active_view->top);
}
void pear_window_toggle(struct app *a) {
    if (pear_window_hidden(a)) pear_window_raise(a);
    else pear_window_hide(a);
}
bool pear_window_hidden(const struct app *a) {
    (void)a;
    return active_view && active_view->hidden;
}
static void closed(void *d, struct xdg_toplevel *t) {
    (void)t;
    struct view *v = d;
    if (v->a->controls && v->a->controls->view.close_to_tray && tray_active(v->a->tray)) {
        pear_window_hide(v->a);
        return;
    }
    v->a->finished = true;
}
static const struct xdg_surface_listener configure_listen = {.configure = configure};
static const struct xdg_toplevel_listener top_listen = {.configure = resized, .close = closed};
static void output_enter(void *d, struct wl_surface *s, struct wl_output *o) {
    (void)s;
    struct player_screen *p = &((struct view *)d)->screen;
    for (unsigned i = 0; i < LEN(p->outputs); i++)
        if (p->outputs[i].object == o) p->outputs[i].here = true;
}
static void output_leave(void *d, struct wl_surface *s, struct wl_output *o) {
    (void)s;
    struct player_screen *p = &((struct view *)d)->screen;
    for (unsigned i = 0; i < LEN(p->outputs); i++)
        if (p->outputs[i].object == o) p->outputs[i].here = false;
}
static void scaled(void *d, struct wl_surface *s, int32_t scale) {
    (void)s;
    struct view *v = d;
    if (scale > 0 && scale <= 4 && v->scale != (unsigned)scale) {
        v->scale = scale;
        v->a->dirty = v->resize = true;
    }
}
static void transformed(void *d, struct wl_surface *s, uint32_t t) {
    (void)d;
    (void)s;
    (void)t;
}
static const struct wl_surface_listener surface_listen = {.enter = output_enter,
                                                          .leave = output_leave,
                                                          .preferred_buffer_scale = scaled,
                                                          .preferred_buffer_transform = transformed};
static void ready(void *d, struct wl_callback *cb, uint32_t id);
static const struct wl_callback_listener wake = {.done = ready};
static void sync_display(struct view *v) {
    v->sync = wl_display_sync(v->display);
    wl_callback_add_listener(v->sync, &wake, v);
}
static void frame_ready(struct view *v, uint32_t id) {
    frame_tick(&v->frame_time, id, (uint64_t)motion_ms());
    v->frame = NULL;
    if (v->stats) v->stats->callback = stats_ns();
    if (v->scroll_probe && v->frames == 1)
        scroll_pixels(v->a, 78, true, v->frame_time.mapped);
    // PEAR_BENCH_SCROLL: glide between the ends of the page for the
    // whole smoke run, so PEAR_FRAME_STATS has animation to measure.
    bool menu = v->a->controls->sheet != HIDDEN;
    struct scroll_motion *s = menu ? &v->sheet_scroller : &v->scroller;
    bool still = s->phase == SCROLL_GLIDE && s->position == s->target;
    if (v->bench && v->frames > 1 && s->limit > 0 && still) {
        int toward = s->target > s->limit / 2 ? -1 : 1;
        // Simulate a wheel glide or a finger drag followed by a fling.
        double now = motion_ms();
        int by = v->fling_bench ? 24 * toward : toward * s->limit;
        for (int i = 0; i < (v->fling_bench ? 4 : 1); i++) {
            if (menu) sheet_scroll(v->a, by, !v->fling_bench, now);
            else scroll_pixels(v->a, by, !v->fling_bench, now);
        }
        if (v->fling_bench) scroll_lift(v->a, 6000.0 * toward, now);
    }
}
static void ready(void *d, struct wl_callback *cb, uint32_t id) {
    struct view *v = d;
    wl_callback_destroy(cb);
    if (cb == v->frame) {
        frame_ready(v, id);
        return;
    }
    v->sync = NULL;
    if (++v->round < 2) {
        sync_display(v);
        return;
    }
    if (!v->wm || !v->compositor) {
        fprintf(stderr, "Wayland needs wl_compositor v4 and xdg-shell\n");
        v->a->finished = true;
        return;
    }
    if (v->seat) plugins_serial(v->a, v->seat, 0);
    v->surface = wl_compositor_create_surface(v->compositor);
    wl_surface_add_listener(v->surface, &surface_listen, v);
    v->xdg = xdg_wm_base_get_xdg_surface(v->wm, v->surface);
    xdg_surface_add_listener(v->xdg, &configure_listen, v);
    v->top = xdg_surface_get_toplevel(v->xdg);
    xdg_toplevel_add_listener(v->top, &top_listen, v);
    xdg_toplevel_set_app_id(v->top, "pear-music");
    xdg_toplevel_set_title(v->top, "Pear Music");
    if (v->decorations) {
        v->decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(v->decorations, v->top);
        zxdg_toplevel_decoration_v1_add_listener(v->decoration, &decoration_events, v);
        zxdg_toplevel_decoration_v1_set_mode(v->decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    xdg_toplevel_set_min_size(v->top, 680, 476);
    wl_surface_commit(v->surface);
    v->resize = true;
}
// Listen only on hybrid, automatically selected Wayland renderers. The
// io_uring watch sleeps until Linux announces a power supply change.
static void power_timer(struct view *v, unsigned ms) {
    if (!v->power.timer)
        v->power.timer = ring_timeout(v->a->ring, ms, POWER_SETTLE, false);
}

static void power_open(struct view *v) {
    if (!gpu_hybrid(v->gpu)) return;
    struct gpu_monitor *m = &v->power;
    m->fd = gpu_power_listen();
    if (m->fd >= 0 && !ring_watch(v->a->ring, m->fd, POLLIN, POWER_CHANGE, true)) {
        close(m->fd);
        m->fd = -1;
    }
    // Close the race between initial device selection and subscribing.
    power_timer(v, 300);
}

// Preparation can overlap drawing. Only after the last frame fence has
// signalled does the worker take ownership of both devices and the window
// buffers. Wayland input and playback events continue on the main thread.
static struct pear_gpu *replace_renderer(struct gpu_monitor *m) {
    struct pear_gpu *gpu = m->previous;
    if (gpu_switch(&gpu, m->ready, m->width, m->height)) return gpu;
    gpu_close(m->ready);
    return NULL;
}

static void *gpu_worker(void *arg) {
    struct view *v = arg;
    struct gpu_monitor *m = &v->power;
    pthread_setname_np(pthread_self(), "pear:gpu");
    ring_pin_worker(v->a->ring);
    struct pear_gpu *result = m->switching ? replace_renderer(m) :
        gpu_prepare_switch(v->display, v->surface, m->target == GPU_BATTERY);
    while (eventfd_write(m->done, 1) && errno == EINTR) {}
    return result;
}

static void power_switched(struct view *v, struct pear_gpu *result) {
    struct gpu_monitor *m = &v->power;
    struct app *a = v->a;
    v->gpu = result ? result : m->previous;
    m->previous = m->ready = NULL;
    m->switching = false;
    v->uploaded = false;
    v->resize = a->dirty = true;
    if (!result) {
        fprintf(stderr, "Pear: GPU switch failed, restoring previous renderer\n");
        return;
    }
    gpu_info_summary(v->gpu, a->gpu_summary, sizeof a->gpu_summary);
    fprintf(stderr, "Pear GPU switched on %s: %s\n", m->target == GPU_BATTERY ? "battery" : "AC", a->gpu_summary);
}

static void power_finish(struct view *v) {
    struct gpu_monitor *m = &v->power;
    void *result = NULL;
    pthread_join(m->thread, &result);
    close(m->done);
    m->done = -1;
    if (m->switching) power_switched(v, result);
    else {
        m->ready = result;
        if (!result) fprintf(stderr, "Pear: GPU preparation failed, keeping current renderer\n");
    }
}

static void power_work(struct view *v) {
    struct gpu_monitor *m = &v->power;
    // Direct presentation owns wl_buffer callbacks on the main queue.
    if (m->switching && v->direct) {
        power_switched(v, replace_renderer(m));
        return;
    }
    m->done = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (m->done < 0 || pthread_create(&m->thread, NULL, gpu_worker, v)) {
        if (m->done >= 0) close(m->done);
        m->done = -1;
        if (m->switching) power_switched(v, replace_renderer(m));
        else {
            m->last = GPU_UNKNOWN;
            power_timer(v, 5000);
        }
        return;
    }
    if (!ring_watch(v->a->ring, m->done, POLLIN, GPU_WORK_DONE, false)) power_finish(v);
}

static void power_close(struct view *v) {
    struct gpu_monitor *m = &v->power;
    if (m->fd >= 0) {
        ring_unwatch(v->a->ring, POWER_CHANGE);
        close(m->fd);
        m->fd = -1;
    }
    if (m->timer) {
        ring_unwatch(v->a->ring, POWER_SETTLE);
        m->timer = false;
    }
    if (m->done >= 0) {
        ring_unwatch(v->a->ring, GPU_WORK_DONE);
        power_finish(v);
    }
    gpu_close(m->ready);
    m->ready = NULL;
}

static void power_event(struct view *v, uint64_t tag, int res, bool more) {
    struct gpu_monitor *m = &v->power;
    struct ring *ring = v->a->ring;
    if (!v->gpu && !m->switching) return;
    if (tag == GPU_WORK_DONE) {
        if (m->done < 0) return;
        power_finish(v);
        // Recheck a power event that settled while the worker was busy.
        if (!m->ready) power_timer(v, 300);
        return;
    }
    if (tag == POWER_CHANGE) {
        int changed = res < 0 || (res & POLLHUP) ? -1 : gpu_power_drain(m->fd);
        if (changed < 0 || (!more && !ring_watch(ring, m->fd, POLLIN, POWER_CHANGE, true))) {
            if (more) ring_unwatch(ring, POWER_CHANGE);
            close(m->fd);
            m->fd = -1;
        }
        if (changed || m->fd < 0) power_timer(v, 300);
        return;
    }
    m->timer = false;
    // Some sandboxes block the kernel event socket. Only those machines
    // need a low-frequency timer while running on hybrid hardware.
    if (m->fd < 0) power_timer(v, 5000);
    enum gpu_source source = gpu_power_read();
    if (source == GPU_UNKNOWN || source == m->last || m->done >= 0 || m->ready) return;
    m->last = source;
    if ((source == GPU_BATTERY) == gpu_integrated(v->gpu)) return;
    m->target = source;
    power_work(v);
}

static void power_commit(struct view *v) {
    struct gpu_monitor *m = &v->power;
    // A second plug/unplug can arrive while the driver compiles shaders.
    enum gpu_source source = gpu_power_read();
    if (source != m->target) {
        gpu_close(m->ready);
        m->ready = NULL;
        m->last = source;
        if (source == GPU_UNKNOWN) power_timer(v, 1000);
        return;
    }
    // Detach the mapped overlay before the worker can release its memory.
    v->a->overlay = v->a->frame.base;
    m->width = v->a->width;
    m->height = v->a->height;
    m->previous = v->gpu;
    v->gpu = NULL;
    m->switching = true;
    power_work(v);
}

static bool present(struct view *v) {
    if (!v->power.switching && v->power.ready && v->sync_file < 0) power_commit(v);
    if (v->power.switching) return true;
    struct app *a = v->a;
    // The compositor throttles animation via wl_surface_frame. A visual-only
    // redraw must not publish media state or invalidate the audio timeline.
    bool animate = a->motion && a->motion->next;
    // A slow finger lift can stop tracking without requesting another frame.
    // Release the floor even on that idle pass through the event loop.
    if (v->boost && !animate) {
        int *model;
        struct scroll_motion *s = scroll_active(a, &model);
        if (!v->inside || !s || s->phase != SCROLL_TRACK) raster_motion(false);
    }
    firefox_fast_poll(a->ff, a->remote && a->playing &&
                      (lyrics_ui_visible(a) || (v->screen.window.lyrics && lyrics_count(a))));
    if ((!a->dirty && !a->progress_dirty && !animate) || !v->configured || v->frame ||
        v->sync_file >= 0 || v->retry)
        return true;
    // Limit Frame Rate: an animation-only frame waits for its turn on a
    // kernel timer (an io_uring timeout) instead of the next refresh.
    int cap = a->controls->view.fps_cap;
    if (cap > 0 && animate && !a->dirty && !a->progress_dirty) {
        uint64_t gap = 1000000000ull / (unsigned)cap, now = monotonic_ns();
        if (a->fps_held) return true;
        if (now - a->fps_last < gap && scanout_needs_timer(&v->scanout, now, (unsigned)cap)) {
            unsigned wait = (unsigned)((gap - (now - a->fps_last)) / 1000000) + 1;
            a->fps_held = ring_timeout(a->ring, wait, FPS_TIMER, false);
            if (a->fps_held) return true;
        }
    }
    a->fps_last = monotonic_ns();
    // Start browser IPC and socket work before blocking this thread on the frame.
    if (a->dirty && !ring_flush(a->ring)) return false;
    if (!v->renderer_ready) {
        if (v->direct) gpu_direct(true);
        bool workers = ring_pin_worker(a->ring) == 0;
        // Legacy mode, or no usable Vulkan: the CPU draws whole frames.
        a->legacy |= !v->device && a->controls->view.legacy;
        if (!a->legacy) {
            unsigned sc = player_scale(v->w, v->h, v->scale);
            if (!sc) return false;
            v->gpu = gpu_open(v->display, v->surface, v->device, v->w * sc, v->h * sc);
        }
        gpu_info_summary(v->gpu, a->gpu_summary, sizeof a->gpu_summary);
        if (!v->gpu) {
            if (!a->legacy) fprintf(stderr, "Pear: Vulkan unavailable, drawing in legacy mode\n");
            a->legacy = true;
            if (!v->x11) v->soft = soft_open(v->shm);
            v->resize = true;
        }
        // Still on the worker CPUs, so raster helpers inherit that mask and
        // stay off the UI's core. The UI thread and helpers ask the kernel
        // for a CFS boost just below PipeWire's; KWin's real-time thread and
        // audio still come first, and children start again at nice 0.
        v->boost = !getenv("PEAR_NO_BOOST");
        if (v->boost) raster_priority(-10);
        const char *forced = getenv("PEAR_RASTER_THREADS");
        int count = forced ? atoi(forced) : 0;
        unsigned helpers = forced ? raster_start(count > 0 ? (unsigned)count : 0)
                                  : raster_start_auto(workers ? ring_worker_cores(a->ring) : 0);
        if (v->stats) fprintf(stderr, "Raster helpers: %u%s\n", helpers, forced ? " (override)" : "");
        ring_pin_ui(a->ring);
        if (!v->gpu && !v->soft && !v->x11) return false;
        v->renderer_ready = true;
        power_open(v);
    }
    if (v->mini != a->mini) {
        v->mini = a->mini;
        if (a->mini) {
            if (v->maximized) xdg_toplevel_unset_maximized(v->top);
            v->old_w = v->w;
            v->old_h = v->h;
            v->w = 820;
            v->h = 210;
        } else {
            v->w = v->old_w;
            v->h = v->old_h;
        }
        if (v->x11) x11_size(v->x11, v->w, v->h, v->mini);
        else {
            xdg_toplevel_set_min_size(v->top, v->mini ? 820 : 680, v->mini ? 210 : 476);
            xdg_toplevel_set_max_size(v->top, v->mini ? 820 : 0, v->mini ? 210 : 0);
        }
        v->resize = true;
    }
    if (v->resize) {
        // Keep the preferred scale so a smaller window can return to it.
        unsigned sc = player_scale(v->w, v->h, v->scale);
        if (!sc) return false;
        if (!ui_resize(a, v->w * sc, v->h * sc, sc)) return false;
        if (v->gpu && !gpu_resize(v->gpu, a->width, a->height)) {
            // Device creation can succeed even when the compositor cannot
            // import the swapchain or there is too little memory for it.
            // The old overlay may point into the retiring staging buffer.
            a->overlay = a->frame.base;
            power_close(v);
            gpu_close(v->gpu);
            v->gpu = NULL;
            v->soft = soft_open(v->shm);
            if (!v->soft) return false;
            fprintf(stderr, "Pear: Vulkan window buffers unavailable, using software rendering\n");
            a->legacy = true;
            gpu_info_summary(NULL, a->gpu_summary, sizeof a->gpu_summary);
        }
        if (v->soft && !soft_resize(v->soft, a->width, a->height)) return false;
        if (v->surface) wl_surface_set_buffer_scale(v->surface, (int)sc);
        v->resize = v->uploaded = false;
    }
    // Draw straight into the GPU's upload memory when the CPU caches it: the
    // overlay is then never copied. Compose only runs with no draw in flight.
    uint32_t *resident = v->gpu ? gpu_ui_memory(v->gpu) : NULL;
    if (resident && a->overlay != resident) {
        a->overlay = resident;
        v->uploaded = false;
    }
    // Both shared buffers may still be with the compositor. Its release
    // event wakes the existing io_uring multishot watch on the Wayland fd.
    // Keep the dirty flags and skip composition instead of retrying by timer.
    uint32_t *software = v->soft ? soft_next(v->soft) : NULL;
    if (v->soft && !software) return true;
    uint64_t start = v->stats ? stats_ns() : 0;
    if (v->stats && v->stats->callback) {
        stats_add(v->stats, STAT_DISPATCH, start - v->stats->callback);
        v->stats->callback = 0;
    }
    int32_t damage[4];
    bool partial = v->uploaded && !a->dirty && !animate && compose_progress(a, damage);
    if (!partial) {
        if (v->boost && animate) raster_motion(true);
        motion_begin(a->motion, animation_time(v), a->page, a->controls->sheet,
                     a->controls->view.reduce_motion, !v->uploaded);
        // Each core paints and composites its band in one cache pass.
        // ui_flatten below finishes the recorded work before presentation.
        if (a->legacy) ui_record_frame(a);
        else compose(a);
        hover(v);
        update_pointer(v);
    }
    const int32_t *region = (partial || ui_menu_damage(a, damage)) ? damage : NULL;
    uint64_t composed = v->stats ? stats_ns() : 0;
    if (v->stats && !partial) stats_add(v->stats, STAT_COMPOSE, composed - start);
    if (v->surface) {
        v->frame = wl_surface_frame(v->surface);
        wl_callback_add_listener(v->frame, &wake, v);
    }
    // Requested before the swapchain's commit inside gpu_draw_region.
    struct feedback *feedback = request_feedback(v);
    struct preferences *prefs = &a->controls->view;
    int fd = -4;
    if (v->x11) {
        prefs->can_blend = false;
        if (v->exposed) region = NULL;
        v->exposed = false;
        uint32_t *frame = x11_pixels(v->x11, a->width, a->height);
        if (!frame) return false;
        ui_flatten(a, frame, true, region);
        x11_present(v->x11, region);
        // XPutImage has no Wayland frame callback. Only schedule ticks
        // for active frames and the initial scroll probe.
        if (a->motion->next || v->bench || (v->scroll_probe && !v->frames)) {
            uint64_t cost = (monotonic_ns() - a->fps_last) / 1000000;
            v->retry = ring_timeout(a->ring, cost >= 16 ? 1 : 16 - cost, RETRY, false);
            if (!v->retry) return false;
        }
        fd = -1;
    } else if (v->soft) {
        prefs->can_blend = false;
        const int32_t *repaint = soft_repaint(v->soft, region);
        ui_flatten_retained(a, software, repaint);
        soft_present(v->soft, v->surface);
        fd = -1;
    } else {
        struct glass_optics optics;
        preferences_glass_optics(a, &optics);
        gpu_glass_optics(v->gpu, &optics);
        gpu_glass(v->gpu, a->glass, a->diffusion, a->intensity, a->scale);
        prefs->can_blend = gpu_translucency(v->gpu, prefs->translucent ? prefs->opacity : 100);
        fd = gpu_draw_region(v->gpu, (v->uploaded && !a->backdrop_changed) ? NULL : a->background,
                             a->overlay, a->lenses, a->count, region, ui_backdrop_fade(a));
    }
    if (v->stats && fd == -4) v->stats->skipped++;
    if (fd < -1) {
        wl_callback_destroy(v->frame);
        v->frame = NULL;
        if (feedback) feedback_done(feedback);
        if (animate) a->motion->next = true;
        if (fd == -2) return false;
        if (fd == -3) v->resize = true;
        // A 12 ms backoff on temporary image exhaustion skips a whole
        // refresh at 120 Hz. Keep the longer delay for swapchain rebuilds.
        unsigned wait = fd == -4 && animate && scanout_known(&v->scanout, monotonic_ns()) ? 1 : 12;
        v->retry = ring_timeout(a->ring, wait, RETRY, false);
        return v->retry;
    }
    a->backdrop_changed = false;
    v->uploaded = true;
    v->frames++;
    if (v->stats) {
        struct frame_stats *st = v->stats;
        st->submitted = stats_ns();
        stats_add(st, STAT_DRAW, st->submitted - composed);
        if (animate && st->animating) stats_add(st, STAT_INTERVAL, start - st->last_present);
        if (feedback) {
            feedback->animating = animate;
            if (!partial) feedback->input_ns = v->input_ns;
        }
        if (!partial) v->input_ns = 0;
        struct rusage use;
        if (!getrusage(RUSAGE_SELF, &use)) {
            long faults = use.ru_minflt + use.ru_majflt;
            if (animate && st->animating) stats_add(st, STAT_FAULTS, (uint64_t)(faults - v->faults) * 1000000);
            v->faults = faults;
        }
        st->last_present = start;
        st->animating = animate;
        st->presented++;
    }
    if (v->scroll_probe && v->scroller.position > 0 && v->scroller.position < 78)
        v->probe_frames++;
    a->dirty = a->progress_dirty = false;
    if (fd >= 0) {
        v->sync_file = fd;
        if (!ring_watch(a->ring, fd, POLLIN, FINISHED, false)) return false;
    }
    return true;
}
static void dispose(struct view *v) {
    if (v->a->popover) {
        popover_close(v->a->popover);
        v->a->popover = NULL;
    }
    if (v->a->plugins) plugins_wayland_close(v->a);
    if (v->sync_file >= 0) close(v->sync_file);
    if (v->frame) wl_callback_destroy(v->frame);
    if (v->sync) wl_callback_destroy(v->sync);
    for (unsigned i = 0; i < LEN(v->feedback); i++)
        if (v->feedback[i].object) feedback_done(&v->feedback[i]);
    if (v->presentation) wp_presentation_destroy(v->presentation);
    power_close(v);
    raster_stop();
    if (v->gpu) gpu_close(v->gpu);
    screen_dispose(v->a);
    soft_close(v->soft);
    x11_close(v->x11);
    if (v->shm) wl_shm_destroy(v->shm);
    gpu_globals_close();
    if (v->keyboard) wl_keyboard_release(v->keyboard);
    clear_cursor(v);
    if (v->cursor_manager) wp_cursor_shape_manager_v1_destroy(v->cursor_manager);
    clear_gestures(v);
    if (v->gestures) zwp_pointer_gestures_v1_destroy(v->gestures);
    if (v->pointer) wl_pointer_release(v->pointer);
    touch_dispose(v);
    if (v->seat) wl_seat_destroy(v->seat);
    if (v->decoration) zxdg_toplevel_decoration_v1_destroy(v->decoration);
    if (v->decorations) zxdg_decoration_manager_v1_destroy(v->decorations);
    if (v->top) xdg_toplevel_destroy(v->top);
    if (v->xdg) xdg_surface_destroy(v->xdg);
    if (v->surface) wl_surface_destroy(v->surface);
    if (v->wm) xdg_wm_base_destroy(v->wm);
    if (v->compositor) wl_compositor_destroy(v->compositor);
    if (v->registry) wl_registry_destroy(v->registry);
    xkb_state_unref(v->state);
    xkb_context_unref(v->keys);
    if (v->display) wl_display_disconnect(v->display);
}
static void event(struct app *a, uint64_t tag, int res, bool more) {
    if (tag >= LIBRARY_READ && tag < LIBRARY_END)
        library_event(a, tag, res);
    else if (tag >= LRC_READ && tag < LRC_END) {
        lyrics_event(a, tag, res);
        if (tag == LRC_WRITE && a->controls->sheet == LYRIC_TIMELINE)
            COPY(a->controls->hint, a->status);
    } else if (tag >= DISCORD_START && tag < DISCORD_END)
        discord_event(a, tag, res, more);
    else if (tag >= PLUGINS_START && tag < PLUGINS_END) {
        plugins_event(a, tag, res);
        if (tag < PLUGINS_START + 2) plugin_controls_updated(a);
    } else if (tag >= APPLE_START && tag < APPLE_END) {
        if (apple_api_event(a, tag, res, more) && a->controls->sheet == API_PANEL)
            open_menu(a, API_PANEL);
    } else if ((tag >= CIDER_LIVE_START && tag < CIDER_LIVE_END) ||
               (tag >= CIDER_MULTI_TAG_BASE && tag < CIDER_MULTI_TAG_END)) {
        if (cider_live_event(a, tag, res, more)) plugin_controls_updated(a);
        enum cider_request request = cider_poll(a);
        if (!a->typing && !a->controls->editing &&
            (a->controls->sheet == HIDDEN || a->controls->sheet == CIDER_COMMANDS)) {
            if (request == CIDER_REQUEST_STUDIO) command(a, CMD_STUDIO);
            if (request == CIDER_REQUEST_AIRPLAY) command(a, CMD_OUTPUTS);
            if (request == CIDER_REQUEST_MINI) command(a, CMD_MINI);
        }
    } else if (tag >= GECKO_START && tag < GECKO_END) {
        if (gecko_event(a, tag, res, more) && a->controls->sheet == GECKO_PANEL) {
            // Only a sign-in click may open a browser. Closing the panel
            // withdraws that intent, even if the download finishes later.
            bool login = a->controls->sign_in_after_install && !gecko_busy(a) && *gecko_build(a);
            if (!gecko_busy(a)) a->controls->sign_in_after_install = false;
            open_menu(a, login ? HIDDEN : GECKO_PANEL);
            if (login) preferences_action(a, PR_SIGN_IN);
        }
    } else if (tag >= CAST_START && tag < CAST_END) {
        if (cast_event(a, tag, res, more) &&
            (a->controls->sheet == CAST_PANEL || a->controls->sheet == AUDIO_OUTPUTS))
            open_menu(a, a->controls->sheet);
    } else if (tag >= AIRPLAY2_START && tag < AIRPLAY2_END) {
        if (airplay2_event(a, tag, res, more)) {
            if (airplay2_pairing(a) && strstr(airplay2_status(a), "PIN"))
                open_menu(a, AIRPLAY2_PIN);
            else if (a->controls->sheet == AIRPLAY2_PANEL || a->controls->sheet == AUDIO_OUTPUTS)
                open_menu(a, a->controls->sheet);
        }
    } else if (tag >= STUDIO_NOTICE && tag < STUDIO_END) {
        if (studio_event(a, tag, res, more) && a->controls->sheet == STUDIO) open_menu(a, STUDIO);
    } else if (tag >= CIDER_START && tag < CIDER_END) {
        cider_event(a, tag, res);
        if (a->controls->sheet == HIDDEN && (cider_view(a) || cider_pack(a)))
            open_menu(a, CIDER_COMMANDS);
        plugin_controls_updated(a);
    } else if (tag >= 720 && tag < 750)
        room_event(a, tag, res, more);
    else if (tag >= SC_START && tag < SC_END) {
        if (scrobble_event(a, tag, res, more) &&
            (a->controls->sheet == SCROBBLES || a->controls->sheet == SC_ACCOUNT))
            open_menu(a, a->controls->sheet);
    } else if (tag >= SC_OAUTH_START && tag < SC_OAUTH_END) {
        if (scrobble_event(a, tag, res, more) &&
            (a->controls->sheet == SCROBBLES || a->controls->sheet == SC_ACCOUNT))
            open_menu(a, a->controls->sheet);
    } else if (tag >= TRAY_START && tag < TRAY_END)
        tray_event(a->tray, tag, res, more);
    else if (tag >= DESKTOP_START && tag < DESKTOP_END)
        desktop_event(a->desktop, tag, res, more);
    else if (tag >= A11Y_START && tag < A11Y_END)
        a11y_event(a->a11y, tag, res, more);
    else if (tag >= POPOVER_START && tag < POPOVER_END)
        popover_event(a->popover, tag, res);
    else if (tag >= MOTION_COVER_START && tag < MOTION_COVER_END)
        motion_cover_event(a->motion_cover, tag, res, more);
    else if (tag >= DEEPLINK_TAG_BASE && tag < DEEPLINK_TAG_BASE + DEEPLINK_TAG_COUNT)
        deeplink_bus_event(a->deeplink_bus, tag, res, more);
    else if (tag >= RPC_START && tag < RPC_END)
        rpc_event(a->rpc, tag, res, more);
    else if (tag >= UPDATER_START && tag < UPDATER_END) {
        if (updater_event(a, tag, res, more) && a->controls->sheet == DIAGNOSTICS)
            open_menu(a, DIAGNOSTICS);
    }
    else if (tag >= 660 && tag < 680)
        download_event(a, tag, res, more);
    else if (tag >= 680 && tag < 700) {
        if (output_event(a, tag, res, more) && a->controls->sheet == AUDIO_OUTPUTS)
            open_menu(a, AUDIO_OUTPUTS);
    } else if (tag == FPS_TIMER) {
        a->fps_held = false;
    } else if (tag == TIP_TIMER) {
        a->dirty |= a->tip.action != NO_ACTION;
    } else if (tag == TOUCH_HOLD) {
        touch_timer(active_view);
    } else if (tag == SLEEP_END || tag == READ_PREFS)
        controls_event(a, tag, res);
    else if (tag == THEME_WATCH_TAG)
        theme_watch_event(a, tag, res);
    else if (tag >= SNAPSHOT_FIRST && tag < SNAPSHOT_END) {
        const char *key = snapshot_event(a, tag, res);
        if (key) {
            editorial_cached(a, key);
            if (a->page == LIBRARY) catalog_cached(a, key);
        }
    } else if (tag == CACHE_CHART || tag == CACHE_HISTORY)
        cache_event(a, tag, res);
    else if (tag == TRANSLATION_DONE) {
        bool applied = translation_event(a, res);
        if (a->controls->sheet == LYRIC_TRANSLATE) {
            if (applied)
                open_menu(a, a->controls->view.lyrics ? HIDDEN : WORDS);
            else {
                open_menu(a, LYRIC_TRANSLATE);
                COPY(a->controls->hint, a->status);
            }
        }
    } else if (tag == ART_DONE)
        art_event(a, res);
    else if (tag == ART_RETRY) {
        a->cover_retry_armed = false;
        a->dirty = true;
    } else if (tag == NET_TIMER || (tag >= NET_START && tag < NET_END))
        net_event(a, tag, res, more);
    else if (tag >= 300 && tag < 400)
        folder_event(a, tag, res, more);
    else if (tag == SIGNAL || tag == AUTOCLOSE)
        a->finished = true;
    else
        player_event(a, tag, res, more);
}
static void xevents(struct view *v) {
    struct xevent e;
    while (x11_next(v->x11, &e)) {
        switch (e.kind) {
        case X_REDRAW: v->exposed = v->a->dirty = true; break;
        case X_RESIZE:
            if (v->w != (unsigned)e.x || v->h != (unsigned)e.y) {
                v->w = e.x;
                v->h = e.y;
                v->a->dirty = v->resize = true;
            }
            break;
        case X_POINT:
        case X_BUTTON:
            v->inside = e.x >= 0 && e.y >= 0 && (unsigned)e.x < v->w && (unsigned)e.y < v->h;
            point(v, NULL, 0, wl_fixed_from_int(e.x), wl_fixed_from_int(e.y));
            if (e.kind == X_POINT) break;
            if ((e.button == 4 || e.button == 5) && e.down) {
                v->scroll.frame.ticks = e.button == 4 ? -120 : 120;
                axis_frame(v, NULL);
            } else if (e.button == 1 || e.button == 3) {
                click(v, NULL, 0, 0, e.button == 1 ? BTN_LEFT : BTN_RIGHT,
                      e.down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
            }
            break;
        case X_LEAVE: leave(v, NULL, 0, NULL); break;
        case X_FOCUS:
            v->a->focused = e.down;
            if (!e.down) leave(v, NULL, 0, NULL);
            break;
        case X_CLOSE: closed(v, NULL); break;
        case X_KEY: {
            char utf[16] = {0};
            if (xkb_keysym_to_utf8(e.sym, utf, sizeof utf) <= 0) utf[0] = 0;
            dispatch_key(v, e.sym, e.mods, utf);
            break;
        }
        }
    }
}
static bool run(struct view *v) {
    struct app *a = v->a;
    active_view = v;
    a->screen = &v->screen;
    a->motion = &v->motion;
    a->scroller = &v->scroller;
    a->sheet_scroller = &v->sheet_scroller;
    int fd = -1;
    const char *session = getenv("XDG_SESSION_TYPE");
    bool native_x = session && !strcmp(session, "x11") && getenv("DISPLAY") &&
                    !getenv("WAYLAND_DISPLAY") && !getenv("WAYLAND_SOCKET");
    if (!v->force_x11 && !native_x) v->display = wl_display_connect(NULL);
    if (v->display) fd = wl_display_get_fd(v->display);
    else if (getenv("DISPLAY") && (v->x11 = x11_open(v->w, v->h, &fd))) {
        a->legacy = a->decorated = v->configured = v->resize = a->dirty = true;
        fprintf(stderr, "Pear: X11 software renderer\n");
    } else {
        fprintf(stderr, "Pear could not open a Wayland or X11 display. Check the desktop session.\n");
        return false;
    }
    if (!ring_watch(a->ring, fd, POLLIN, DISPLAY, true)) return false;
    v->keys = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!v->keys) return false;
#ifdef PEAR_DBUS
    if (!a->guest) {
        v->media = media_open(a);
        a->tray = tray_open(a);
        a->desktop = desktop_open(a);
        a->a11y = a11y_open(a);
        a->deeplink_bus = deeplink_bus_open(a);
    }
#endif
    if (!a->guest) {
        if (v->display) a->popover = popover_open(a);
        a->motion_cover = motion_cover_open(a);
    }
    if (!a->guest && !a->native_test && a->controls && a->controls->view.rpc_enabled &&
        !rpc_enable(a, true)) {
        a->controls->view.rpc_enabled = false;
        COPY(a->status, "Control API unavailable. Check port 10767 and data folder permissions.");
    }
    if (!a->guest) {
        a->fm = fm_open(a);
        fm_sync_radio_tab(a);
    }
    a->editorial = editorial_open();
    if (a->editorial && !a->guest && !a->offline) {
        int init_hub = editorial_hub_for_page(a->page);
        if (init_hub >= 0) editorial_load(a, init_hub, false);
    }
    if (v->display) {
        v->registry = wl_display_get_registry(v->display);
        wl_registry_add_listener(v->registry, &registry_listen, v);
        sync_display(v);
    }
    bool private_mode = a->controls->view.no_history;
    while (!a->finished) {
        if (v->x11) xevents(v);
        else if (wl_display_dispatch_pending(v->display) < 0) return false;
        if (a->finished) break;
        bool reset = firefox_forget_pages(a->ff);
        bool privacy = a->controls->view.no_history;
        unsigned epoch = a->snapshot_epoch;
        if (reset || (privacy && !private_mode)) snapshots_clear(a);
        private_mode = privacy;
        snapshots_region(a, firefox_region(a->ff));
        if (epoch != a->snapshot_epoch) {
            editorial_forget(a);
            a->browser = (struct library_browser){0};
            a->playlist_editable = a->playlist_complete = false;
            queue_forget_undo(a);
            if (a->pages) a->pages->favorite_known = false;
            a->tabs[LIBRARY].n = a->tabs[LIBRARY].first = a->tabs[LIBRARY].selected = 0;
            a->next_offset = 0;
            a->song_table.source = NULL;
            if (reset) {
                history_forget_library(a);
                ++a->library_generation;
                a->getting_library = a->library_deferred = false;
            } else {
                // A storefront resolved during cold startup. Requests still
                // in Gecko belong to the new region, unlike the disk preview.
                for (int i = 0; a->editorial && i < HUB_COUNT; ++i) {
                    struct editorial_hub *h = &a->editorial->hubs[i];
                    if (h->loading && h->epoch == epoch) {
                        h->epoch = a->snapshot_epoch;
                        h->discard = false;
                    }
                }
                for (unsigned i = 0; i < LEN(a->library_reads); ++i) {
                    struct library_fetch *q = &a->library_reads[i];
                    if (q->owner && q->epoch == epoch && q->generation == a->library_generation)
                        q->epoch = a->snapshot_epoch;
                }
            }
        }
        if (firefox_take_login(a->ff)) editorial_after_login(a);
        struct playlist_change change;
        if (firefox_take_playlist(a->ff, &change) && !reset && a->page == LIBRARY) {
            char route[176];
            snprintf(route, sizeof route, "playlists/%s/tracks", change.id);
            bool tracks = !strcmp(a->library_route, route);
            if (tracks || !strcmp(a->library_route, "playlists") || !strcmp(a->library_route, "editable")) {
                if (tracks && *change.name) COPY(a->library_title, change.name);
                ++a->library_generation;
                a->getting_library = a->library_deferred = a->playlist_complete = false;
                a->next_offset = 0;
                refresh(a);
            }
        }
        translation_update(a);
        controls_update(a);
        if (!a->guest) scrobble_update(a);
        if (a->tray) tray_update(a->tray);
        if (a->desktop) desktop_update(a->desktop);
        if (a->popover) popover_update(a->popover);
        if (a->a11y) a11y_update(a->a11y);
        if (a->motion_cover) motion_cover_update(a->motion_cover);
        if (a->rpc) rpc_update(a->rpc);
        if (a->fm && a->dirty) fm_update_presence(a);
        if (a->editorial) editorial_tick(a);
        if (a->page == CATALOG) pages_fetch(a, motion_ms());
        if (browser_page(a)) pages_credit(a);
        if (a->cast) cast_update_metadata(a);
        if (a->airplay2) airplay2_update_playback(a);
#ifdef PEAR_DBUS
        if (v->media && a->dirty) media_publish(v->media);
#endif
        if (v->screen_probe && v->configured && !v->screen.window.surface) {
            screen_select(a, SCREEN_LYRICS);
            if (!v->screen.window.surface) return false;
        }
        screen_present(a);
        if (!present(v)) return false;
        if (v->display && wl_display_prepare_read(v->display) != 0) continue;
        if (v->display && wl_display_flush(v->display) < 0) {
            if (errno != EAGAIN || (!v->waiting && !ring_watch(a->ring, fd, POLLOUT, WRITABLE, false))) {
                if (v->display) wl_display_cancel_read(v->display);
                return false;
            }
            v->waiting = true;
        }
        uint64_t tag;
        int res;
        bool more;
        int got = ring_next(a->ring, &tag, &res, &more, true);
        if (got != 1) {
            if (v->display) wl_display_cancel_read(v->display);
            return false;
        }
        if (tag == DISPLAY) {
            if (res < 0 || res & (POLLERR | POLLHUP)) {
                if (v->display) wl_display_cancel_read(v->display);
                return false;
            }
            if (v->display && wl_display_read_events(v->display) < 0) return false;
            if (!more && !ring_watch(a->ring, fd, POLLIN, DISPLAY, true)) return false;
            continue;
        }
        if (v->display) wl_display_cancel_read(v->display);
        if (tag == POWER_CHANGE || tag == POWER_SETTLE || tag == GPU_WORK_DONE) {
            power_event(v, tag, res, more);
        } else if (tag == FINISHED) {
            if (v->stats) stats_add(v->stats, STAT_GPU, stats_ns() - v->stats->submitted);
            if (!ring_close_fd(a->ring, v->sync_file)) close(v->sync_file);
            v->sync_file = -1;
            if (res < 0) return false;
        } else if (tag == RETRY) {
            v->retry = false;
            if (v->x11) frame_ready(v, (uint32_t)(uint64_t)motion_ms());
        } else if (tag == WRITABLE)
            v->waiting = false;
#ifdef PEAR_DBUS
        else if (v->media && tag >= 400 && tag < 600)
            media_event(v->media, tag, res, more);
#endif
        else
            event(a, tag, res, more);
    }
    return v->frames > 0;
}
#include <png.h>
static bool snapshot(struct app *a, const uint32_t *pixels, unsigned w, unsigned h) {
    png_image im = {
        .version = PNG_IMAGE_VERSION, .width = w, .height = h, .format = PNG_FORMAT_RGBA};
    size_t len = 0;
    if (!png_image_write_to_memory(&im, NULL, &len, 0, pixels, 0, NULL)) return false;
    unsigned char *data = take(&a->storage, len);
    if (!data || !png_image_write_to_memory(&im, data, &len, 0, pixels, 0, NULL)) return false;
    for (size_t done = 0; done < len;) {
        unsigned n = (unsigned)(len - done);
        if (!ring_write_fd(a->ring, STDOUT_FILENO, data + done, n, 800)) return false;
        uint64_t tag;
        int res;
        bool more;
        do {
            if (ring_next(a->ring, &tag, &res, &more, true) != 1) return false;
            if (tag != 800) event(a, tag, res, more);
        } while (tag != 800);
        if (res <= 0) return false;
        done += (size_t)res;
    }
    return true;
}
static bool check_scroll(struct app *a) {
    struct preferences *p = &a->controls->view;
    struct view v = {.a = a, .inside = true};
    const int vert = WL_POINTER_AXIS_VERTICAL_SCROLL;
    if (p->scroll_speed != 50) return false;
    p->scroll = 700;
    compose(a);
    struct hit slider = {0};
    for (int i = 0; i < a->nhits; i++)
        if (a->hits[i].action == PREF_SLIDER && a->hits[i].data == PR_SCROLL_SPEED)
            slider = a->hits[i];
    if (!slider.w) return false;
    preferences_adjust(a, &slider, slider.x, slider.y);
    if (p->scroll_speed != SCROLL_MIN) return false;
    json_t *saved = json_object();
    preferences_write(a, saved);
    preferences_adjust(a, &slider, slider.x + slider.w - 1, slider.y);
    preferences_read(a, saved, false);
    bool independent = p->scroll_speed == 100;
    preferences_read(a, saved, true);
    json_decref(saved);
    if (!independent || p->scroll_speed != SCROLL_MIN) return false;
    p->scroll_speed = SCROLL_DEFAULT;
    p->scroll = 0;
    a->scroller = &v.scroller;
    a->sheet_scroller = &v.sheet_scroller;
    a->motion = &v.motion;
    motion_begin(a->motion, 1000, PREFS_PAGE, HIDDEN, false, false);
    compose(a);
    axis_discrete(&v, NULL, vert, 1);
    axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL);
    axis(&v, NULL, 0, vert, wl_fixed_from_int(15));
    if (p->scroll) return false;
    axis_frame(&v, NULL);
    if (p->scroll != 26) return false;
    // A high-resolution wheel sends an axis event with each partial detent.
    for (int i = 0; i < 4; i++) {
        axis_value120(&v, NULL, vert, -30);
        axis(&v, NULL, 0, vert, wl_fixed_from_int(-3));
        axis_frame(&v, NULL);
    }
    if (p->scroll) return false;
    for (int i = 0; i < 8; i++) {
        axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_FINGER);
        axis(&v, NULL, 0, vert, wl_fixed_from_double(.25));
        axis_frame(&v, NULL);
        if (p->scroll != (i == 7)) return false;
    }
    p->zoom = 85;
    axis(&v, NULL, 0, vert, wl_fixed_from_int(17));
    axis_stop(&v, NULL, 0, vert);
    axis_frame(&v, NULL);
    if (p->scroll != 11) return false;
    p->zoom = 100;
    v.legacy_axis = true;
    axis(&v, NULL, 0, vert, wl_fixed_from_int(10));
    if (p->scroll != 37) return false;
    p->scroll = 0;
    v.legacy_axis = false;
    a->page = TOP;
    int total = a->tabs[TOP].n;
    a->tabs[TOP].n = CAP;
    compose(a);
    for (int i = 1; i <= 4; i++) {
        axis_value120(&v, NULL, vert, 30);
        axis(&v, NULL, 0, vert, wl_fixed_from_int(3));
        axis_frame(&v, NULL);
        if (a->tabs[TOP].first != i / 4 || v.scroller.target != 15 * i) return false;
    }
    axis(&v, NULL, 0, vert, wl_fixed_from_int(100));
    axis_stop(&v, NULL, 0, vert);
    axis_frame(&v, NULL);
    axis(&v, NULL, 0, vert, wl_fixed_from_int(20));
    axis_frame(&v, NULL);
    if (a->tabs[TOP].first != 2 || v.scroller.position != 120) return false;
    axis(&v, NULL, 0, vert, wl_fixed_from_int(100));
    axis_frame(&v, NULL);
    if (a->tabs[TOP].first != 2 || v.scroller.position != 170) return false;
    p->scroll_speed = 25;
    for (int i = 1; i <= 2; i++) {
        axis_discrete(&v, NULL, vert, -1);
        axis(&v, NULL, 0, vert, wl_fixed_from_int(-10));
        axis_frame(&v, NULL);
        if (a->tabs[TOP].first != 2 - i / 2) return false;
    }
    p->scroll_speed = 100;
    axis_value120(&v, NULL, vert, 120);
    axis(&v, NULL, 0, vert, wl_fixed_from_int(10));
    axis_frame(&v, NULL);
    if (a->tabs[TOP].first != 3) return false;
    a->scroller = a->sheet_scroller = NULL;
    a->motion = NULL;
    p->scroll_speed = SCROLL_DEFAULT;
    a->tabs[TOP].n = total;
    a->tabs[TOP].first = 0;
    a->page = PREFS_PAGE;
    return true;
}
// A section must stay reachable both before and after the contents
// pins, even with a short window, enlarged labels or a custom zoom.
static bool check_contents(struct app *a) {
    struct preferences *p = &a->controls->view;
    int width = ui_coord(a, a->width / a->scale), height = ui_coord(a, a->height / a->scale);
    unsigned seen = 0;
    for (int i = 0; i < a->nhits; i++) {
        struct hit b = a->hits[i];
        if (b.action != PREF_ACTION || b.data < PR_JUMP || b.data >= PR_JUMP_END) continue;
        int index = b.data - PR_JUMP;
        if ((seen & (1u << index)) || b.w < 60 || b.h < 24 || b.x < 0 || b.y < 78 ||
            b.x + b.w > width || b.y + b.h > height - 112 ||
            (index && p->anchors[index] <= p->anchors[index - 1]) || p->anchors[index] > p->maximum)
            return false;
        seen |= 1u << index;
    }
    return seen == (1u << PS_COUNT) - 1;
}
static bool check_preferences(struct app *a) {
    struct preferences *p = &a->controls->view;
    int old = a->glass;
    preferences_action(a, PR_FINE);
    preferences_action(a, PR_LOOK + 6);
    preferences_action(a, PR_GLASS);
    if (a->glass) return false;
    preferences_action(a, PR_GLASS);
    if (a->glass != 6 || a->diffusion != 0) return false;
    for (int z = 85; z <= 125; z += 20) {
        p->zoom = z;
        p->scroll = 0;
        compose(a);
        if (!check_contents(a)) return false;
        for (int i = 0; i < PS_COUNT; ++i) {
            preferences_action(a, PR_JUMP + i);
            if (p->scroll != p->anchors[i]) return false;
        }
        // Check the order and the hit areas, even on a short viewport.
        p->scroll = p->anchors[PS_APPEARANCE] + 100;
        compose(a);
        struct hit swatch = {0}, artwork = {0}, system_accent = {0}, colors = {0};
        for (int i = 0; i < a->nhits; ++i) {
            struct hit b = a->hits[i];
            if (b.action != PREF_ACTION) continue;
            if (b.data == PR_COLOR) swatch = b;
            if (b.data == PR_ADAPTIVE) artwork = b;
            if (b.data == PR_FOLLOW_ACCENT) system_accent = b;
            if (b.data == PR_COLORS) colors = b;
        }
        if (!swatch.h || !artwork.h || !system_accent.h || !colors.h ||
            swatch.y + swatch.h > artwork.y || artwork.y + artwork.h > system_accent.y ||
            system_accent.y + system_accent.h > colors.y)
            return false;
        // Bring the four glass sliders into view relative to the switch.
        p->scroll = p->anchors[PS_APPEARANCE] + PREF_GLASS_Y + 66;
        compose(a);
        if (!check_contents(a)) return false;
        int found = 0;
        for (int i = 0; i < a->nhits; i++) {
            struct hit slider = a->hits[i];
            if (slider.action != PREF_SLIDER || slider.data == PR_SCROLL) continue;
            int *value = slider.data == PR_AMOUNT      ? &a->intensity
                         : slider.data == PR_TINT      ? &a->tint
                         : slider.data == PR_DIFFUSION ? &a->diffusion
                         : slider.data == PR_ROUND     ? &a->roundness
                                                       : NULL;
            if (!value) continue;
            if (slider.y < 78 || slider.y + slider.h > ui_coord(a, a->height / a->scale) - 125)
                return false;
            preferences_adjust(a, &slider, slider.x, slider.y);
            if (*value != 0) return false;
            preferences_adjust(a, &slider, slider.x + slider.w / 2, slider.y);
            if (*value != 50) return false;
            preferences_adjust(a, &slider, slider.x + slider.w - 1, slider.y);
            if (*value != 100) return false;
            found++;
        }
        if (found != 4) return false;
    }
    p->scroll = 0;
    p->zoom = 100;
    p->fine = false;
    // Verify Less Liquid Glass (Cider) scopes lenses to floating controls only.
    enum page saved_page = a->page;
    a->page = DISCOVER;
    compose(a);
    unsigned full_lenses = a->count;
    preferences_action(a, PR_GLASS_CIDER);
    if (!p->cider_glass || p->glass_recipe != GLASS_RECIPE_CIDER) return false;
    compose(a);
    unsigned cider_lenses = a->count;
    if (!cider_lenses || cider_lenses >= full_lenses) return false;
    a->page = saved_page;
    preferences_action(a, PR_RESET);
    if (a->glass != 2 || a->intensity != 70 || a->tint || a->diffusion != 50 || a->roundness != 50 ||
        p->cider_glass || p->glass_recipe != GLASS_RECIPE_APPLE26)
        return false;
    a->glass = old;
    return true;
}
// Synthetic frame times leave snapshots and benchmarks completely static.
static bool check_motion(struct app *a, uint32_t *saved) {
    struct motion m = {0};
    struct hit play = {100, 100, 46, 46, PLAY, 0};
    motion_begin(&m, 1000, DISCOVER, HIDDEN, false, false);
    if (m.next || motion_switch(&m, PR_GLASS, false)) return false;
    motion_point(&m, play, 1010);
    motion_button(&m, play, true, 1010);
    motion_begin(&m, 1040, DISCOVER, HIDDEN, false, false);
    if (!m.next || m.hover <= 0 || m.hover >= 1 || m.pressure != 1 ||
        motion_switch(&m, PR_GLASS, true) != 0) return false;
    motion_begin(&m, 1080, DISCOVER, HIDDEN, false, false);
    float in_flight = motion_switch(&m, PR_GLASS, true);
    if (in_flight <= 0 || in_flight >= 1 || motion_switch(&m, PR_GLASS, false) != in_flight)
        return false;
    motion_button(&m, play, false, 1080);
    motion_point(&m, (struct hit){0}, 1080);
    motion_begin(&m, 1100, TOP, ACTIONS, false, false);
    if (!m.next || !m.lift || !m.shift || m.shade >= 1 || m.pressure <= 0) return false;
    motion_begin(&m, 1420, TOP, ACTIONS, false, false);
    if (m.next || m.lift || m.shift || m.shade != 1 || m.pressure) return false;
    motion_begin(&m, 1430, TOP, HIDDEN, false, false);
    if (!m.next || !m.shade) return false;
    motion_begin(&m, 1440, DISCOVER, HIDDEN, true, false);
    if (m.next || m.shift || m.shade || motion_switch(&m, PR_GLASS, true) != 1) return false;

    size_t bytes = (size_t)a->width * a->height * sizeof *saved;
    compose(a);
    memcpy(saved, a->overlay, bytes);
    a->motion = &m;
    motion_begin(&m, 1500, DISCOVER, HIDDEN, false, false);
    motion_begin(&m, 1510, TOP, HIDDEN, false, false);
    compose(a);
    bool moved = m.next && memcmp(saved, a->overlay, bytes);
    motion_begin(&m, 1800, TOP, HIDDEN, false, false);
    compose(a);
    a->motion = NULL;
    return moved && !m.next && !memcmp(saved, a->overlay, bytes);
}

// Raster helpers split rows across cores. Not one pixel may change.
// At the compact width the masthead's Commands button contains only
// the note. Reuse the same cached mask with two different text colours.
static bool check_note_ink(struct app *a) {
    uint32_t saved = a->controls->theme.value[TEXT_INK];
    const uint32_t inks[] = {0xff925cd3u, 0xff46312cu};
    bool ok = true;
    for (size_t i = 0; i < LEN(inks); i++) {
        a->controls->theme.value[TEXT_INK] = inks[i];
        compose(a);
        int painted = 0;
        for (int j = 0; j < a->nhits; j++) {
            struct hit b = a->hits[j];
            if (b.action != COMMANDS || b.w != 40) continue;
            int sc = (int)a->scale;
            for (int y = b.y * sc; y < (b.y + b.h) * sc; ++y)
                for (int x = b.x * sc; x < (b.x + b.w) * sc; ++x)
                    painted += a->overlay[y * a->width + x] == inks[i];
        }
        if (painted < 100) ok = false;
    }
    a->controls->theme.value[TEXT_INK] = saved;
    return ok;
}
static bool check_parallel(struct app *a) {
    static const enum page pages[] = {TOP, DISCOVER, PREFS_PAGE, WIDGET_BOARD};
    size_t n = (size_t)a->width * a->height;
    uint32_t *serial = malloc(n * sizeof *serial);
    if (!serial) return false;
    bool same = true;
    for (unsigned i = 0; i < 2 * LEN(pages) && same; i++) {
        a->page = pages[i % LEN(pages)];
        open_menu(a, i < LEN(pages) ? HIDDEN : ACTIONS);
        compose(a);
        memcpy(serial, a->overlay, n * sizeof *serial);
        if (!raster_start(3)) break; // no threads, nothing to compare
        compose(a);
        raster_stop();
        same = !memcmp(serial, a->overlay, n * sizeof *serial);
        if (!same) fprintf(stderr, "Parallel raster differs on page %d, sheet %d\n", a->page, a->controls->sheet);
    }
    open_menu(a, HIDDEN);
    a->page = TOP;
    free(serial);
    return same;
}
// Compare a partially scrolled menu over retained glass to a full redraw
// at the same fractional-row offset. Hit targets must move with the text.
static bool check_menu_scroll(struct app *a, uint32_t *saved, enum sheet which) {
    struct motion motion = {0};
    struct scroll_motion menu = {0};
    struct hit hits[LEN(a->hits)];
    struct lens lenses[LEN(a->lenses)];
    size_t bytes = (size_t)a->width * a->height * sizeof *saved;
    a->motion = &motion;
    a->sheet_scroller = &menu;
    open_menu(a, which);
    motion_begin(&motion, 1000, a->page, which, false, true);
    compose(a);
    int32_t damage[4];
    if (ui_menu_damage(a, damage)) return false;
    // Paint into two buffers in a non-alternating order. Neither buffer
    // may keep the lettering of an older scroll position.
    uint32_t *extra = malloc(2 * bytes);
    if (!extra) return false;
    uint32_t *full = extra + bytes / sizeof *extra;
    ui_flatten(a, saved, true, NULL);
    memcpy(extra, saved, bytes);
    static const int steps[] = {19, 34, -16, 13, -7, 30};
    bool repainted = true;
    for (unsigned i = 0; i < LEN(steps); ++i) {
        sheet_scroll(a, steps[i], false, 1003 + 8 * i);
        motion_begin(&motion, 1008 + 8 * i, a->page, which, false, false);
        if (i % 2) ui_record_frame(a);
        else compose(a);
        if (!ui_menu_damage(a, damage)) {
            repainted = false;
            break;
        }
        uint32_t *dst = i % 3 == 1 ? extra : saved;
        ui_flatten(a, dst, true, damage);
        ui_flatten(a, full, true, NULL);
        if (memcmp(dst, full, bytes)) {
            repainted = false;
            break;
        }
    }
    free(extra);
    int nhits = a->nhits;
    unsigned count = a->count;
    memcpy(saved, a->overlay, bytes);
    memcpy(hits, a->hits, nhits * sizeof *hits);
    memcpy(lenses, a->lenses, count * sizeof *lenses);
    bool tracked = menu.phase == SCROLL_TRACK && menu.position == 73;
    scroll_lift(a, 0, motion.now + 1);
    compose(a);
    bool same = repainted && tracked && nhits == a->nhits && count == a->count &&
        !memcmp(saved, a->overlay, bytes) && !memcmp(hits, a->hits, nhits * sizeof *hits) &&
        !memcmp(lenses, a->lenses, count * sizeof *lenses);
    a->motion = NULL;
    a->sheet_scroller = NULL;
    open_menu(a, HIDDEN);
    if (!same) fprintf(stderr, "Scrolled menu differs on sheet %d at %ux\n", which, a->scale);
    return same;
}
static bool check_progress(struct app *a) {
    a->duration = 601;
    for (unsigned sc = 1; sc <= 2; sc++) {
        if (!ui_resize(a, 821 * sc, 633 * sc, sc)) return false;
        size_t bytes = (size_t)a->width * a->height * 4;
        uint32_t *saved = take(&a->storage, bytes);
        if (!saved || !check_motion(a, saved)) return false;
        a->glass = 2;
        if (!check_menu_scroll(a, saved, ACTIONS) || !check_menu_scroll(a, saved, PALETTE)) return false;
        for (int mode = 0; mode < 7; mode++) {
            a->glass = mode;
            a->position = 600;
            compose(a);
            memcpy(saved, a->overlay, bytes);
            int hits = a->nhits;
            int32_t r[4];
            a->position = 5;
            if (!compose_progress(a, r) || hits != a->nhits || r[0] < 0 || r[1] < 0 ||
                r[2] > (int)a->width || r[3] > (int)a->height)
                return false;
            for (int y = r[1]; y < r[3]; y++) {
                size_t offset = (size_t)y * a->width + r[0];
                memcpy(saved + offset, a->overlay + offset, (size_t)(r[2] - r[0]) * 4);
            }
            compose(a);
            if (memcmp(saved, a->overlay, bytes)) return false;
        }
    }
    return true;
}
#include "tests/pages_view.h"
#include "tests/views.h"
static bool offscreen(struct view *v, bool picture) {
    struct app *a = v->a;
    // Replay snapshots use only replay.log under the requested XDG data root.
    const char *replay = picture ? getenv("PEAR_SNAPSHOT_REPLAY") : NULL;
    if (replay && !strcmp(replay, "card")) {
        uint32_t *card = take(&a->storage, REPLAY_CARD_W * REPLAY_CARD_H * sizeof *card);
        return card && replay_card_draw(a, card) && snapshot(a, card, REPLAY_CARD_W, REPLAY_CARD_H);
    }
    float rect[] = {10, 20, 100, 60}, style[] = {10, 8, .9f, 1};
    struct lens lens;
    pear_pack_lens(&lens, rect, style);
    struct push p = {.src = 17, .count = 123, .dx = .5, .lenses = 0x12340000}, q;
    pear_pack_push(&q, &p);
    int32_t dirty[] = {10, 20, 110, 80};
    pear_expand(dirty, dirty, 8);
    if (dirty[0] != 2 || dirty[1] != 12 || dirty[2] != 118 || dirty[3] != 88 ||
        memcmp(&p, &q, sizeof p) || lens.cx != 60 || lens.cy != 50 || lens.hw != 50 || lens.hh != 30 ||
        lens.opacity != 1)
        return false;
    if (!song_id("1234") || song_id("-1") || song_id("1e4") || song_id("01")) return false;
    if (!picture) {
        static const unsigned char test[] = "{\"feed\":{\"results\":[{\"id\":\"1\",\"name\":\"First "
                                            "song\",\"artistName\":\"Artist\"},{\"id\":\"1\",\"name\":"
                                            "\"Duplicate\"},{\"id\":\"bla\",\"name\":\"Invalid\"}]}}";
        received(a, -1, 0, test, sizeof test - 1);
        if (a->tabs[TOP].n != 1 || !controls_check(a)) return false;
        char cache[] = "{\"tracks\":{\"1\":{\"title\":\"Song\",\"duration\":214}},"
                       "\"events\":[{\"id\":\"1\"}],\"favorites\":[\"1\"]}";
        a->library = cache;
        cache_event(a, CACHE_HISTORY, sizeof cache - 1);
        a->library = NULL;
        if (a->tabs[HISTORY].songs[0].duration != 214 || a->tabs[FAVORITES].songs[0].duration != 214)
            return false;
    }
    unsigned w = picture ? 1240 * v->scale : 929, h = picture ? 860 * v->scale : 667;
    if (!a->legacy) {
        v->gpu = gpu_open(NULL, NULL, v->device, w, h);
        if (!v->gpu) return false;
    }
    if (!ui_resize(a, w, h, picture ? v->scale : 1)) return false;
    const char *fixture = picture ? getenv("PEAR_SNAPSHOT_PAGE") : NULL;
    if (fixture) {
        json_t *j = json_load_file(fixture, JSON_REJECT_DUPLICATES, NULL);
        bool loaded = pages_snapshot(a, j);
        json_decref(j);
        if (!loaded) {
            fprintf(stderr, "Invalid catalog page fixture\n");
            return false;
        }
        if (getenv("PEAR_SNAPSHOT_PAGE_EDIT")) pages_action(a, PAGE_OP(PA_EDIT, 0));
        if (getenv("PEAR_SNAPSHOT_PAGE_AT")) a->pages->scroll = atoi(getenv("PEAR_SNAPSHOT_PAGE_AT"));
    } else if (picture) {
        if (a->page == SEARCH || a->page == TOP || a->page == DISCOVER) refresh(a);
        if (!ring_timeout(a->ring, 19000, TEST_END, false)) return false;
        for (;;) {
            compose(a);
            bool waiting = a->load_search || a->load_chart || a->poster.pending;
            for (int i = 0; i < ART; i++)
                waiting |= a->covers[i].pending;
            if (!waiting) break;
            uint64_t tag;
            int res;
            bool more;
            if (ring_next(a->ring, &tag, &res, &more, true) != 1) return false;
            if (tag == TEST_END) break;
            event(a, tag, res, more);
        }
        if (a->page != PREFS_PAGE && !a->offline && a->tabs[a->page].n == 0) {
            fprintf(stderr, "Catalog is empty. %s\n", a->status);
            return false;
        }
    }
    // PEAR_SNAPSHOT_LYRICS=seconds plays the first track there with sample
    // timed lyrics and the lyrics column open; PEAR_SNAPSHOT_IMMERSIVE=1
    // shows them full-window.
    // PEAR_SNAPSHOT_FAVORITES=1 fills Pear favorites with the chart to show
    // a collection page.
    // PEAR_SNAPSHOT_STYLE='{"boldText":true}' applies appearance settings
    // and PEAR_SNAPSHOT_PREFS_AT=px scrolls Preferences, to check options.
    // PEAR_SNAPSHOT_TYPING=1 shows the search field being typed in.
    if (picture && getenv("PEAR_SNAPSHOT_TYPING")) a->typing = true;
    const char *look = picture ? getenv("PEAR_SNAPSHOT_STYLE") : NULL;
    if (look) {
        json_t *j = json_loads(look, 0, NULL);
        if (json_is_object(j)) preferences_read(a, j, false);
        json_decref(j);
    }
    if (picture && getenv("PEAR_SNAPSHOT_PREFS_AT")) {
        a->controls->view.start_glass = false;
        a->controls->view.scroll = atoi(getenv("PEAR_SNAPSHOT_PREFS_AT"));
    }
    const char *browse = picture ? getenv("PEAR_SNAPSHOT_LIBRARY") : NULL;
    // PEAR_SNAPSHOT_CATALOG=0 opens the first song's album, 1 its artist.
    const char *open = picture ? getenv("PEAR_SNAPSHOT_CATALOG") : NULL;
    if ((open || browse) && a->tabs[a->page].n && !a->offline) {
        ring_timeout(a->ring, 19000, TEST_END, false);
        if (browse) preview_browser(a, browse);
        else catalog_show(a, a->tabs[a->page].songs[0].id, atoi(open) ? CATALOG_ARTIST_OF : CATALOG_ALBUM_OF);
        for (;;) {
            compose(a);
            bool waiting = a->catalog_pending || a->poster.pending;
            for (int i = 0; i < ART; i++)
                waiting |= a->covers[i].pending;
            if (!waiting) break;
            uint64_t tag;
            int res;
            bool more;
            if (ring_next(a->ring, &tag, &res, &more, true) != 1 || tag == TEST_END) break;
            event(a, tag, res, more);
        }
        if (!browse)
            fprintf(stderr, "Catalog page: %d songs, %d albums. %s\n", a->tabs[CATALOG].n, a->catalog_albums_n, a->status);
        if (getenv("PEAR_SNAPSHOT_ALBUMS")) open_menu(a, ARTIST_ALBUMS);
    }
    // PEAR_SNAPSHOT_SCRIPTS=1 shows invented titles and word-timed lyrics in
    // Thai, Arabic, Hebrew, Hindi, Japanese and Korean; =lines times lines only.
    const char *scripts = picture ? getenv("PEAR_SNAPSHOT_SCRIPTS") : NULL;
    if (scripts) script_sample_songs(a);
    if (picture && getenv("PEAR_SNAPSHOT_FAVORITES") && a->tabs[a->page].n) {
        if (!list_copy(&a->tabs[FAVORITES], &a->tabs[a->page])) return false;
        a->tabs[FAVORITES].first = a->tabs[FAVORITES].selected = 0;
        a->page = FAVORITES;
    }
    if (browse && a->offline) preview_browser(a, browse);
    if (picture && getenv("PEAR_SNAPSHOT_WELCOME")) open_menu(a, WELCOME);
    // PEAR_SNAPSHOT_REMOTE=1 opens Remote control; =on shows it serving.
    const char *remote = picture ? getenv("PEAR_SNAPSHOT_REMOTE") : NULL;
    if (remote && !strcmp(remote, "on")) remote_snapshot(a);
    else if (remote) open_menu(a, REMOTE_PANEL);
    const char *at = picture ? getenv("PEAR_SNAPSHOT_LYRICS") : NULL;
    if (at && (a->tabs[a->page].n || a->offline)) {
        static const char *const sample[] = {
            "Streetlights hum a quiet tune", "", "We walked until the city slept",
            "Counting windows like the stars", "Every one a story kept",
            "Hold the night a little longer", "Before the morning finds us here",
            "Every word I meant to tell you", "Falls like rain and disappears"};
        static const double times[] = {12, 15.5, 22, 25.5, 29, 32.5, 36, 39.5, 43};
        a->current = a->tabs[a->page].n ? a->tabs[a->page].songs[0]
                                           : (struct song){.id = "42", .name = "Sample track"};
        a->have_song = a->playing = true;
        a->duration = 200;
        a->guest = false; // lyrics keep no storage for guests
        a->controls->view.no_auto_lyrics = true; // no online lookup for the sample
        for (size_t i = 0; i < LEN(sample); i++) {
            a->position = times[i];
            if (*sample[i] && !lyrics_add(a, sample[i])) {
                fprintf(stderr, "Sample lyrics: %s\n", a->status);
                return false;
            }
        }
        // PEAR_SNAPSHOT_LYRIC_FILE=/path.ttml|.lrc shows that file instead.
        const char *file = getenv("PEAR_SNAPSHOT_LYRIC_FILE");
        if (!file && scripts) file = script_sample_lyrics(a, strcmp(scripts, "lines"));
        if (file && lyrics_load(a, file)) {
            uint64_t tag;
            int result;
            bool more;
            while (ring_next(a->ring, &tag, &result, &more, true) == 1) {
                lyrics_event(a, tag, result);
                if (tag == LRC_READ) break;
            }
            fprintf(stderr, "Lyric file: %d lines\n", lyrics_count(a));
        }
        // Explicit integration probe for the invented lyrics only. Never send
        // a supplied lyric file, an account's metadata, or the currently playing track.
        const char *language = getenv("PEAR_SNAPSHOT_TRANSLATE");
        if (language && !file && a->offline) {
            int i = 0;
            while (translation_language(i) && strcasecmp(language, translation_language(i))) ++i;
            if (!translation_start(a, i)) return false;
            uint64_t tag;
            int res;
            bool more;
            while (ring_next(a->ring, &tag, &res, &more, true) == 1) {
                if (tag != TRANSLATION_DONE) continue;
                if (!translation_event(a, res)) {
                    fprintf(stderr, "Translation: %s\n", a->status);
                    return false;
                }
                break;
            }
            if (!translated_current(a)) return false;
            fprintf(stderr, "Local translation: %d lines in %s\n", lyrics_count(a), language);
        }
        a->guest = true;
        a->position = atof(at);
        a->controls->view.lyrics = true;
        const char *style = getenv("PEAR_SNAPSHOT_LYRIC_TIMES");
        if (a->offline && style) {
            struct preferences *pv = &a->controls->view;
            pv->lyric_style = !strcmp(style, "bloom") ? SL_STYLE_BLOOM : SL_STYLE_SPRING;
            const char *join = getenv("PEAR_SNAPSHOT_JOIN");
            pv->join_words = join && !strcmp(join, "full") ? JOIN_FULL : join && !strcmp(join, "steady") ?
                             JOIN_STEADY : join && !strcmp(join, "held") ? JOIN_HELD : JOIN_OFF;
            pv->syllable_pace = getenv("PEAR_SNAPSHOT_PACE") != NULL;
            pv->drop_sung = getenv("PEAR_SNAPSHOT_MINIMAL") != NULL;
        }
        // PEAR_SNAPSHOT_CODEC=mp3 draws the quality label for a local file.
        const char *codec = getenv("PEAR_SNAPSHOT_CODEC");
        if (codec && strlen(codec) < sizeof a->local.codec) {
            a->current.path = "/snapshot/sample";
            COPY(a->local.codec, codec);
            a->local.rate = 44100;
            a->local.kbps = 320;
        }
        if (getenv("PEAR_SNAPSHOT_IMMERSIVE")) open_menu(a, IMMERSIVE);
        const char *editor = getenv("PEAR_SNAPSHOT_TIMELINE");
        if (editor) {
            open_menu(a, LYRIC_TIMELINE);
            if (!strcmp(editor, "tap")) lyric_timeline_tool(a, TIMELINE_TAP);
        }
        if (getenv("PEAR_BENCH_LYRICS")) {
            // Redraw through two lines' worth of fill, 120 frames a second.
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (int i = 0; i < 240; i++) {
                a->position = atof(at) + i / 120.0;
                compose(a);
            }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) * 1e-6;
            fprintf(stderr, "Lyrics %ux%u: %.3f ms per redraw\n", w, h, ms / 240);
            a->position = atof(at);
        }
    }
    if (picture && getenv("PEAR_SNAPSHOT_BOARD")) {
        navigate(a, WIDGET_BOARD);
        if (a->offline && !strcmp(getenv("PEAR_SNAPSHOT_BOARD"), "sample")) {
            static const char *const titles[] = {"Amber sky", "Window seat", "Slow orbit", "Night train"};
            for (int card = 0; card < W_COUNT; card++) {
                int page = widget_page(card);
                if (page < 0) continue;
                struct list *list = &a->tabs[page];
                list->n = LEN(titles);
                for (int j = 0; j < list->n; j++) {
                    COPY(list->songs[j].name, titles[(j + card) % LEN(titles)]);
                    COPY(list->songs[j].artist, j % 2 ? "The Night Ferries" : "North shore");
                }
            }
        }
    }
    if (picture && a->offline && getenv("PEAR_SNAPSHOT_QUEUE")) {
        struct list *q = &a->tabs[QUEUE];
        a->controls->view.lyrics = false;
        a->controls->view.cider_queue_drawer = true;
        const struct song songs[] = {
            {.id="1", .name="Tail lights", .artist="Carrie Lee", .duration=251},
            {.id="2", .name="Slow orbit", .artist="The Night Ferries", .duration=218},
            {.id="3", .name="Weekend", .artist="Night bus", .duration=306},
            {.id="4", .name="Only the moon", .artist="Rosa", .duration=304},
            {.id="5", .name="Skyline", .artist="Goldleaf", .duration=192}};
        memcpy(q->songs, songs, sizeof songs);
        q->n = LEN(songs);
        a->queued[0] = Q_REQUEST;
        a->queued[3] = Q_AFTER;
        a->queued[4] = Q_AUTO;
    }
    if (picture && getenv("PEAR_SNAPSHOT_SCREEN")) {
        if (a->offline && !strcmp(getenv("PEAR_SNAPSHOT_SCREEN"), "playing")) {
            COPY(a->current.name, "Slow orbit");
            COPY(a->current.artist, "The Night Ferries");
            COPY(a->current.album, "Northern skies");
            a->have_song = a->playing = true;
            a->position = 81;
            a->duration = 218;
        }
        open_menu(a, SCREEN_HERE);
    }
    // PEAR_SNAPSHOT_TIP=x,y rests the pointer there long enough for a tooltip.
    int tx, ty;
    if (picture && getenv("PEAR_SNAPSHOT_TIP") && sscanf(getenv("PEAR_SNAPSHOT_TIP"), "%d,%d", &tx, &ty) == 2) {
        compose(a); // the controls as the hooks above left them
        for (int i = a->nhits - 1; i >= 0; i--) {
            struct hit h = a->hits[i];
            if ((unsigned)(tx - h.x) < (unsigned)h.w && (unsigned)(ty - h.y) < (unsigned)h.h) {
                a->tip = h;
                break;
            }
        }
        a->tip_since = -1e9;
        a->pointer_x = tx;
        a->pointer_y = ty;
    }
    if (picture && a->offline && getenv("PEAR_SNAPSHOT_SONGINFO"))
        songinfo_snapshot(a, getenv("PEAR_SNAPSHOT_SONGINFO"), getenv("PEAR_SNAPSHOT_CREDITS") != NULL);
    // PEAR_SNAPSHOT_THEME=Sumi|Washi selects a built-in palette for snapshots.
    if (picture && getenv("PEAR_SNAPSHOT_THEME"))
        theme_select_name(a, getenv("PEAR_SNAPSHOT_THEME"));
    // PEAR_SNAPSHOT_RECIPE=0..5 selects a Liquid Glass recipe; ROUNDNESS=r,pr overrides corners.
    if (picture && getenv("PEAR_SNAPSHOT_RECIPE"))
        preferences_action(a, PR_RECIPE + abs(atoi(getenv("PEAR_SNAPSHOT_RECIPE"))) % GLASS_RECIPE_COUNT);
    int sr, spr;
    if (picture && getenv("PEAR_SNAPSHOT_ROUNDNESS") &&
        sscanf(getenv("PEAR_SNAPSHOT_ROUNDNESS"), "%d,%d", &sr, &spr) == 2) {
        a->roundness = sr < 0 ? 0 : sr > 100 ? 100 : sr;
        a->controls->view.player_round = spr < 0 ? 0 : spr > 100 ? 100 : spr;
    }
    if (picture && getenv("PEAR_SNAPSHOT_PRO")) {
        a->controls->view.fine = true;
        a->controls->view.glass_pro = true;
    }
    if (picture && getenv("PEAR_SNAPSHOT_MOJAVE")) a->controls->view.cider_player_layout = 1;
    if (picture && getenv("PEAR_SNAPSHOT_STAGE")) a->controls->view.cider_player_layout = 2;
    if (picture && getenv("PEAR_SNAPSHOT_BENTO")) a->controls->view.cider_home_layout = 1;
    if (picture && getenv("PEAR_SNAPSHOT_VIS"))
        a->controls->view.cider_bar_vis = abs(atoi(getenv("PEAR_SNAPSHOT_VIS"))) % 4;
    if (picture && getenv("PEAR_SNAPSHOT_IMM_BG"))
        a->controls->view.cider_imm_bg = abs(atoi(getenv("PEAR_SNAPSHOT_IMM_BG"))) % 4;
    // PEAR_SNAPSHOT_JUMP=n follows the nth entry in the Preferences contents.
    if (picture && getenv("PEAR_SNAPSHOT_JUMP")) {
        compose(a);
        preferences_action(a, PR_JUMP + abs(atoi(getenv("PEAR_SNAPSHOT_JUMP"))) % PS_COUNT);
        // PEAR_SNAPSHOT_PREFS_AT=px then scrolls on from that chapter.
        if (getenv("PEAR_SNAPSHOT_PREFS_AT")) {
            struct preferences *p = &a->controls->view;
            int target = p->anchors[abs(atoi(getenv("PEAR_SNAPSHOT_JUMP"))) % PS_COUNT] + atoi(getenv("PEAR_SNAPSHOT_PREFS_AT"));
            target = target < 0 ? 0 : target > p->maximum ? p->maximum : target;
            if (!scroll_glide_to(a, target, scroll_clock())) p->scroll = target;
        }
    }
    uint32_t *pixels = take(&a->storage, (size_t)w * h * 4);
    if (!pixels) return false;
    // Force a complete menu rebuild over the same page on each iteration.
    // Exclude startup, PNG encoding, flattening and compositor pacing.
    if (picture && getenv("PEAR_BENCH_GLASS")) {
        open_menu(a, ACTIONS);
        uint32_t us[61];
        for (int i = -3; i < (int)LEN(us); ++i) {
            uint64_t start = stats_ns();
            compose(a);
            if (i >= 0) us[i] = (stats_ns() - start) / 1000;
        }
        qsort(us, LEN(us), sizeof *us, stats_order);
        fprintf(stderr, "Menu compose %ux%u recipe %d, p50 %.3f ms, p95 %.3f ms\n",
                w, h, a->controls->view.glass_recipe, us[30] * .001, us[57] * .001);
    }
    static const enum sheet views[] = {
        PALETTE,        ACTIONS,     SETTINGS,    PLAYLIST_PICK, STUDIO,     AUTO_MIX,
        STUDIO_BANDS,   KEY_PANEL,   THEME_PANEL, SMART_LISTS,   STATS,      CAST_PANEL,
        CIDER_COMMANDS, GECKO_PANEL, SCROBBLES,   API_SETUP,     ROOM_PANEL, STUDIO_SPECTRUM};
    for (int n = 0; n < (picture ? 1 : PAGES + (int)LEN(views)); n++) {
        if (!picture) {
            a->page = n % PAGES;
            a->glass = n % 7;
            if (n >= PAGES) open_menu(a, views[n - PAGES]);
            if (n == CATALOG && !check_pages_view(a)) {
                fprintf(stderr, "Catalog page controls failed\n");
                return false;
            }
            if (n == PREFS_PAGE && !check_scroll(a)) {
                fprintf(stderr, "Scroll handling failed\n");
                return false;
            }
            if (n == PREFS_PAGE && !check_preference_frames(a)) {
                fprintf(stderr, "Retained Preferences pixels differ from a fresh render\n");
                return false;
            }
            if (n == PREFS_PAGE && !check_preferences(a)) {
                fprintf(stderr, "Glass controls failed\n");
                return false;
            }
        }
        compose(a);
        bool lensed = a->glass != 0;
        if (!a->nhits || a->count > 12 || (!lensed && a->count) ||
            (lensed && !a->count && a->controls->sheet != IMMERSIVE && a->controls->sheet != SCREEN_HERE)) return false;
        if (!picture && a->controls->sheet == STUDIO) {
            int faders = 0;
            for (int i = 0; i < a->nhits; i++)
                if (a->hits[i].action == GAIN_SLIDER) {
                    struct hit slider = a->hits[i];
                    struct view test = {.a = a, .fader = slider, .y = slider.y + 8};
                    adjust_fader(&test);
                    if (a->controls->draft_bands[faders] != 9) return false;
                    test.y += 108;
                    adjust_fader(&test);
                    if (a->controls->draft_bands[faders] != -9) return false;
                    test.y -= 54;
                    adjust_fader(&test);
                    if (a->controls->draft_bands[faders++]) return false;
                }
            if (faders != 10) return false;
        }
        struct glass_optics optics;
        preferences_glass_optics(a, &optics);
        gpu_glass_optics(v->gpu, &optics);
        gpu_glass(v->gpu, a->glass, a->diffusion, a->intensity, a->scale);
        int fd = -1;
        bool ok = true;
        if (a->legacy)
            ui_flatten(a, pixels, false, NULL);
        else {
            fd = gpu_draw(v->gpu, n && !a->backdrop_changed ? NULL : a->background, a->overlay, a->lenses,
                          a->count);
            if (fd < -1) return false;
            ok = gpu_readback(v->gpu, pixels);
        }
        if (fd >= 0) close(fd);
        if (!ok) return false;
        size_t foreground = 0;
        for (size_t i = 0; i < (size_t)w * h; i++) {
            if ((pixels[i] >> 24) != 255) return false;
            if ((a->overlay[i] >> 24) == 255) {
                foreground++;
                if (a->overlay[i] != pixels[i]) return false;
            }
        }
        if (foreground < 500) return false;
    }
    if (picture) {
        if (getenv("PEAR_BENCH_DISCOVER") && !benchmark_discover(a)) return false;
        if (at && a->offline && getenv("PEAR_SNAPSHOT_LYRIC_TIMES"))
            return lyrics_ui_timing();
        return snapshot(a, pixels, w, h);
    }
    if (!check_views(a, pixels)) {
        fprintf(stderr, "Player surface or widget controls failed\n");
        return false;
    }
    // Check responsive Discover panels before bringing up the real session.
    struct list *discover = &a->tabs[DISCOVER];
    for (int i = 1; i < 32; i++)
        discover->songs[i] = discover->songs[0];
    discover->n = 32;
    a->page = DISCOVER;
    open_menu(a, HIDDEN);
    for (int sc = 1; sc <= 2; sc++) {
        if (!ui_resize(a, 820 * sc, 632 * sc, sc)) return false;
        if (!check_note_ink(a)) {
            fprintf(stderr, "Masthead note did not follow text colour at %dx\n", sc);
            return false;
        }
        for (int first = 0; first <= 1; first++) {
            discover->first = first;
            compose(a);
            struct view cursor = {.a = a, .w = 820, .h = 632, .x = 450, .y = 10};
            if (hit_at(&cursor).action != TITLEBAR ||
                pointer_shape(&cursor) != WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT)
                return false;
            cursor.x = 216;
            cursor.y = 100;
            if (hit_at(&cursor).action != TITLEBAR) return false;
            cursor.x = 1;
            cursor.y = 1;
            if (resize_edge(&cursor) != XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT) return false;
            cursor.maximized = true;
            if (resize_edge(&cursor)) return false;
            bool search_cursor = false;
            for (int k = 0; k < a->nhits; k++)
                if (a->hits[k].action == FOCUS) {
                    cursor.x = a->hits[k].x + 8;
                    cursor.y = a->hits[k].y + 9;
                    search_cursor = pointer_shape(&cursor) == WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
                }
            if (!search_cursor) return false;
            bool track = false, download = false;
            for (int i = 0; i < a->nhits; i++) {
                struct hit b = a->hits[i];
                if (b.action == ROW && b.data >= 0 && b.data < discover->n) track = true;
                if (b.action == SAVE_COPY && b.y < 528) download = true;
            }
            if (!track || !download) return false;
        }
    }
    discover->first = 0;
    a->page = TOP;
    open_menu(a, HIDDEN);
    if (!check_progress(a)) {
        fprintf(stderr, "Motion or progress damage did not match a full redraw\n");
        return false;
    }
    if (!touch_check(a)) {
        fprintf(stderr, "Touch input did not act as expected\n");
        return false;
    }
    if (!check_parallel(a)) {
        fprintf(stderr, "Raster helpers drew different pixels from one thread\n");
        return false;
    }
    if (!check_library_browser(a)) {
        fprintf(stderr, "Artist and genre navigation failed\n");
        return false;
    }
    if (!check_queue_drag(a)) {
        fprintf(stderr, "Queue drag did not match the rendered drop target\n");
        return false;
    }
    if (!check_responsive_home(a)) {
        fprintf(stderr, "Responsive Home controls or shelf geometry failed\n");
        return false;
    }
    if (!check_transports(a)) {
        fprintf(stderr, "Repeat controls or persistent navigation failed\n");
        return false;
    }
    if (!check_music_index(a)) {
        fprintf(stderr, "Music index routes or hit regions failed\n");
        return false;
    }
    fprintf(stderr, "Native checks passed. CPU packing, catalog validation, native views and command "
                    "menus, wheel and touchpad scrolling, glass controls at three "
                    "scales, plain controls, motion, 1x/2x progress damage and parallel raster.\n");
    return true;
}
static void usage(void) {
    fprintf(stderr, "Usage: pear-native [--market us] [--search TERM] [--play TERM] [--folder PATH] [--offline] "
                    "[--gpu NAME] [--legacy] [--x11] [--dmabuf] [--sqpoll] [--] [TRACK...]\n"
                    "Runtime: --install-gecko, --scheduled-gecko, --mcp (MCP over stdio for AI apps).\n"
                    "Views: --preferences, --glass, --top, --tools, --mix, --studio, --plugins, --cast. "
                    "Tests: --test, "
                    "--snapshot [--scale 2] (PNG to stdout), --smoke "
                    "(isolated window, 3 seconds)\n");
}
int main(int argc, char **argv) {
    if (argc == 2 && (!strcmp(argv[1], "--install-gecko") || !strcmp(argv[1], "--scheduled-gecko")))
        return gecko_cli(!strcmp(argv[1], "--scheduled-gecko"));
    if (argc == 2 && !strcmp(argv[1], "--mcp")) return mcp_bridge_main();
    int code = 1, signal_fd = -1;
    int startup = -1;
    // Defer ring work to the event loop by default. With frequent GPU
    // completions a dedicated SQPOLL kernel thread can spin between frames.
    bool enable_sq = false, smoke = false, picture = false, use_curl = false;
    struct area storage = area_new(80 * MIB, false);
    struct app *a = take(&storage, sizeof(*a));
    if (!a || !lists_init(a)) { area_free(&storage); return 1; }
    a->storage = storage;
    local_init(a);
    a->glass = 2;
    a->page = DISCOVER;
    COPY(a->market, "us");
    struct view v = {.a = a, .sync_file = -1, .w = 1240, .h = 860, .scale = 1,
                     .power = {.fd = -1, .done = -1}};
    bool positional = false, tools = false;
    const char *folder = NULL, *startup_url = NULL;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!positional && !strcmp(arg, "--"))
            positional = true;
        else if (positional || arg[0] != '-') {
            if (deeplink_scheme_supported(arg)) {
                if (deeplink_forward(arg)) {
                    code = 0;
                    goto out;
                }
                startup_url = arg;
            } else {
                add_local(a, arg);
            }
        }
        else if (!strcmp(arg, "--preferences"))
            startup = CMD_SETTINGS;
        else if (!strcmp(arg, "--glass"))
            startup = CMD_COUNT;
        else if (!strcmp(arg, "--sqpoll"))
            enable_sq = true;
        else if (!strcmp(arg, "--no-sqpoll"))
            enable_sq = false;
        else if (!strcmp(arg, "--gpu") && i + 1 < argc)
            v.device = argv[++i];
        else if (!strcmp(arg, "--dmabuf"))
            v.direct = true;
        else if (!strcmp(arg, "--x11"))
            v.force_x11 = true;
        else if (!strcmp(arg, "--legacy"))
            a->legacy = true;
        else if (!strcmp(arg, "--offline"))
            a->offline = true;
        else if (!strcmp(arg, "--folder") && i + 1 < argc && argv[i + 1][0] == '/')
            folder = argv[++i];
        else if ((!strcmp(arg, "--search") || !strcmp(arg, "--play")) && i + 1 < argc) {
            a->play_first = !strcmp(arg, "--play");
            COPY(a->query, argv[++i]);
            a->page = SEARCH;
        } else if (!strcmp(arg, "--market") && i + 1 < argc && strlen(argv[i + 1]) == 2 &&
                   strspn(argv[i + 1], "abcdefghijklmnopqrstuvwxyz") == 2) {
            COPY(a->market, argv[++i]);
            a->market_explicit = true;
        } else if (!strcmp(arg, "--test")) {
            a->native_test = a->guest = a->offline = true;
            a->page = TOP;
        } else if (!strcmp(arg, "--tools"))
            tools = true;
        else if (!strcmp(arg, "--mix"))
            startup = CMD_MIX;
        else if (!strcmp(arg, "--studio"))
            startup = CMD_STUDIO;
        else if (!strcmp(arg, "--plugins"))
            startup = CMD_PLUGINS;
        else if (!strcmp(arg, "--cast"))
            startup = CMD_OUTPUTS;
        else if (!strcmp(arg, "--top"))
            a->page = TOP;
        else if (!strcmp(arg, "--scale") && i + 1 < argc && !strcmp(argv[i + 1], "2")) {
            i++;
            v.scale = 2;
        } else if (!strcmp(arg, "--smoke"))
            smoke = a->guest = a->offline = true;
        else if (!strcmp(arg, "--snapshot"))
            picture = a->guest = true;
        else {
            usage();
            code = strcmp(arg, "--help") ? 2 : 0;
            goto out;
        }
    }
    if (picture && getenv("PEAR_SNAPSHOT_PAGE")) a->offline = true;
    if (a->tabs[FILES].n || folder) a->page = FILES;
    if (getenv("PEAR_FRAME_STATS")) v.stats = calloc(1, sizeof *v.stats);
    const char *bench = smoke ? getenv("PEAR_BENCH_SCROLL") : NULL;
    if (bench) {
        // PEAR_BENCH_SCROLL=discover measures the home page online as a
        // guest, so real artwork downloads and decodes while it scrolls.
        // "tools" and "commands" exercise the floating menus offline.
        // The default is Preferences.
        v.bench = true;
        v.fling_bench = getenv("PEAR_BENCH_FLING") != NULL;
        if (!strcmp(bench, "discover"))
            a->offline = false;
        else if (!strcmp(bench, "tools")) tools = true;
        else if (!strcmp(bench, "commands")) startup = CMD_COMMANDS;
        else startup = CMD_SETTINGS;
    }
    if (smoke && getenv("PEAR_TEST_SCROLL")) {
        v.scroll_probe = true;
        startup = CMD_SETTINGS;
    }
    if (((picture || a->native_test) && v.direct) || (!picture && v.scale != 1)) {
        usage();
        goto out;
    }
    if (!data_dirs(a) || !restrict_self()) {
        perror("Native security setup");
        goto out;
    }
    protect_assets();
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    if (sigprocmask(SIG_BLOCK, &signals, NULL) < 0) goto out;
    signal_fd = signalfd(-1, &signals, SFD_NONBLOCK | SFD_CLOEXEC);
    if (signal_fd < 0 || !(a->ring = ring_open(enable_sq)) || !controls_open(a) ||
        !ring_watch(a->ring, signal_fd, POLLIN, SIGNAL, false)) {
        perror("Native io_uring startup");
        goto out;
    }
    const char *replay_view = picture ? getenv("PEAR_SNAPSHOT_REPLAY") : NULL;
    if (!a->guest || replay_view) {
        char path[PATH_MAX + 16];
        snprintf(path, sizeof path, "%s/replay.log", a->root);
        replay_open(a, path);
    }
    if (!plugins_open(a)) goto out;
    if (tools)
        open_menu(a, ACTIONS);
    else if (a->controls->first_run && !a->guest && startup < 0) {
        // The guide shows once: closing Pear saves settings, so the next
        // launch is no longer the first.
        open_menu(a, WELCOME);
        a->controls->changed = true;
    }
    if (startup == CMD_OUTPUTS)
        open_menu(a, CAST_PANEL);
    else if (startup == CMD_COUNT) {
        command(a, CMD_SETTINGS);
        a->controls->view.fine = true;
        a->controls->view.start_glass = true;
    } else if (startup >= 0)
        command(a, startup);
    if (replay_view) {
        a->offline = true;
        navigate(a, REPLAY);
        if (!strcmp(replay_view, "year")) replay_action(a, RB_YEAR);
        if (!strcmp(replay_view, "all")) replay_action(a, RB_ALL);
        if (!strcmp(replay_view, "months")) replay_action(a, RB_MONTHS);
        if (!strcmp(replay_view, "years")) replay_action(a, RB_YEARS);
        if (!strcmp(replay_view, "goal")) replay_action(a, RB_GOAL);
        if (!strcmp(replay_view, "share")) replay_action(a, RB_SHARE);
    }
    // The optional on-device translator also works for offline LRC files.
    use_curl = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    if (!use_curl) goto out;
    if (!a->offline) {
        if (!start_net(a)) goto out;
        // The public charts and the subscription may be in different
        // countries. The hint is only a starting URL. MusicKit rechecks it.
        const char *region = a->controls->playback_region;
        if (!a->guest && !(a->ff = firefox_new(a->ring, a->root, *region ? region : a->market))) goto out;
        char profile[PATH_MAX];
        if (firefox_profile(a->ff, profile))
            snapshots_open(a, profile, *region ? region : a->market);
        firefox_idle_policy(a->ff, a->controls->early_player);
        firefox_spatial(a->ff, !a->controls->view.no_atmos);
    }
    if (a->ff) {
        firefox_control(a->ff, "volume", player_gain(a, a->volume));
        firefox_control(a->ff, "speed", a->speed);
    }
    // The page chosen in Preferences, unless the command line chose one.
    int first = a->guest || startup >= 0 || a->page != DISCOVER ? -1 : start_page(a);
    if (first >= 0) {
        a->page = first;
        a->controls->pages[a->controls->nav] = first;
        if (first == LIBRARY || first == TOP) refresh(a);
    }
    // Overlap opt-in Gecko startup with font, artwork and desktop setup.
    // Local files, offline mode and isolated views remain browser-free.
    if (a->ff && a->page != FILES && a->controls->early_player) firefox_prepare(a->ff);
    if (!ui_open(a)) {
        fprintf(stderr, "Could not initialize the Pear font or artwork\n");
        goto out;
    }
    if (a->native_test || picture) {
        code = offscreen(&v, picture) ? 0 : 1;
        goto out;
    }
    if (!a->guest) {
        theme_watch_open(a);
        gecko_open(a);
        library_open(a);
        studio_sync(a);
    }
    read_cache(a);
    // Guests have no chart cache: the online benchmark asks for the chart.
    if (a->page == SEARCH || (v.bench && a->guest && !a->offline)) refresh(a);
    char music[PATH_MAX + 32];
    if (!a->guest) {
        const char *home = getenv("HOME");
        if (!folder && home && strlen(home) < PATH_MAX) {
            snprintf(music, sizeof music, "%s/Music/Pear Music", home);
            folder = music;
        }
        if (folder) folder_open(a, folder);
    }
    if (startup_url) deeplink_open(a, startup_url);
    const char *smoke_ms = getenv("PEAR_SMOKE_MS");
    int linger = smoke_ms ? atoi(smoke_ms) : 0;
    if (smoke && !ring_timeout(a->ring, linger > 0 && linger <= 60000 ? linger : 3000, AUTOCLOSE, false))
        goto out;
    v.screen_probe = smoke && getenv("PEAR_TEST_SCREEN");
    code = run(&v) ? 0 : 1;
    if (v.screen_probe) {
        struct screen_window *win = &v.screen.window;
        if (!win->configured || !win->layout.zoom || win->fullscreen || !win->lyrics) code = 1;
        fprintf(stderr, "Second player window %d x %d with scale %d\n", win->w, win->h, win->scale);
    }
    if (v.scroll_probe) {
        fprintf(stderr, "Scroll test drew %u intermediate frames, stopped at %.1f px\n",
                v.probe_frames, v.scroller.position);
        if (!v.probe_frames || v.scroller.position != 78 || v.motion.next) code = 1;
    }
    if (smoke) fprintf(stderr, "%s smoke test drew %u frames\n", v.x11 ? "X11" : "Wayland", v.frames);
    stats_print(v.stats, a->width, a->height);
    if (v.stats)
        fprintf(stderr, "Animation clock: %s\n",
                v.monotonic && v.scanout.refresh_ns ? "predicted scanout from presentation feedback"
                                                    : "frame callbacks (no presentation feedback)");
    if (v.stats && v.scanout.refresh_ns)
        fprintf(stderr, "Display refresh: %.3f ms\n", v.scanout.refresh_ns / 1e6);
out:
    free(v.stats);
#ifdef PEAR_DBUS
    if (v.media) media_free(v.media);
    if (a->tray) tray_close(a->tray);
    if (a->desktop) desktop_close(a->desktop);
    if (a->a11y) a11y_close(a->a11y);
    if (a->deeplink_bus) deeplink_bus_free(a->deeplink_bus);
#endif
    if (a->motion_cover) motion_cover_close(a->motion_cover);
    if (a->rpc) rpc_close(a->rpc);
    if (a->fm) fm_close(a->fm);
    if (a->editorial) {
        editorial_close(a->editorial);
        a->editorial = NULL;
    }
    active_view = NULL;
    dispose(&v);
    if (a->ring) {
        room_stop(a);
        replay_close(a);
        scrobble_close(a);
        discord_close(a);
        gecko_close(a);
        updater_close(a);
        cider_stop_all(a);
        studio_close(a);
        cast_close(a);
        airplay2_close(a);
        output_close(a);
        download_free(a);
        folder_free(a);
        const char *region = firefox_region(a->ff);
        if (*region && strcmp(region, a->controls->playback_region)) {
            COPY(a->controls->playback_region, region);
            a->controls->changed = true;
        }
        player_finish(a);
        apple_api_close(a);
        translation_stop(a);
        art_stop(a);
        end_net(a);
        theme_watch_close(a);
        ring_close(a->ring);
        snapshots_close(a);
        cider_close(a);
        plugins_close(a);
        library_close(a);
        lyrics_close(a);
        controls_close(a);
        preferences_close(a);
    }
    if (use_curl) curl_global_cleanup();
    if (signal_fd >= 0) close(signal_fd);
    ui_close(a);
    area_free(&a->cover_area);
    area_free(&a->frame);
    queue_forget_undo(a);
    lists_close(a);
    area_free(&storage);
    return code;
}
