// SPDX-License-Identifier: GPL-3.0-only
#define PEAR_CONTROL_TABLE
#include "controls.h"
#define PEAR_CIDER_VIEWS_NAV_TABLE
#include "cider_views_gen.h"
#include "library_browser.h"
#include "replay_panel.h"
#include "library.h"
#include "lyrics.h"
#include "lyric_find.h"
#include "translate.h"
#include "lyric_timeline.h"
#include "discord.h"
#include "download.h"
#include "firefox.h"
#include "mix.h"
#include "plugins.h"
#include "cider.h"
#include "apple_api.h"
#include "room.h"
#include "rpc.h"
#include "fm.h"
#include "editorial.h"
#include "queue.h"
#include "pages.h"
#include "scrobble.h"
#include "output.h"
#include "panels.h"
#include "songinfo.h"
#include "player_screen.h"
#include "widget_board.h"
#include "studio.h"
#include "sing.h"
#include "cast.h"
#include "cast_wire.h"
#include "airplay2.h"
#include <stdio.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>

static void show(struct app *a, const char *s) {
    COPY(a->status, s);
    a->dirty = true;
}
static void close_menu(struct app *a) {
    a->nhits = 0;
    a->controls->paste_page = PAGES;
    if (a->controls->sheet == CLOUD_LIST) a->controls->cloud_count = 0;
    a->controls->sheet = HIDDEN;
    a->controls->sign_in_after_install = false;
    a->controls->editing = a->typing = false;
    a->dirty = true;
}
void option(struct app *a, enum icon_id icon, const char *title, const char *detail, int op, int arg) {
    struct controls *c = a->controls;
    if (c->count >= (int)LEN(c->items)) return;
    struct choice *o = c->items + c->count++;
    COPY(o->title, title);
    COPY(o->detail, detail);
    o->icon = icon;
    o->op = op;
    o->argument = arg;
}
void button(struct app *a, enum icon_id icon, const char *title, int op, int arg) {
    option(a, icon, title, "", op, arg);
}
static void cmd(struct app *a, enum icon_id icon, enum command_id id) {
    option(a, icon, shortcuts[id].name, keys_label(&a->controls->keys, id), EXEC, id);
}
static void go(struct app *a, enum page page) {
    close_menu(a);
    a->mini = false;
    if (page != a->page) a->controls->view.filtering = false;
    a->page = page;
    a->typing = page == SEARCH || page == VIDEOS;
    a->status[0] = 0;
    if (page == LIBRARY && !a->tabs[page].n) refresh(a);
    if ((page == TOP || page == DISCOVER) && !a->tabs[TOP].n && !a->load_chart && !a->offline) refresh(a);
    int hub = editorial_hub_for_page(page);
    if (hub >= 0 && a->editorial) editorial_load(a, hub, false);
}
void navigate(struct app *a, enum page page) {
    if ((unsigned)page >= PAGES) return;
    if (a->page != page || page == CATALOG) history_push(a, page);
    go(a, page);
}
static bool current_song(struct app *a, struct song *out) {
    if (!a->have_song) {
        show(a, "Choose a song first");
        return false;
    }
    *out = a->current;
    if (!strncmp(out->id, "ra.", 3)) {
        const struct ff_state *s = firefox_state(a->ff);
        if (!s || !*s->radio_id) {
            show(a, "Waiting for a catalog match on this station");
            return false;
        }
        COPY(out->id, s->radio_id);
        COPY(out->name, s->radio_title);
        COPY(out->artist, s->radio_artist);
        COPY(out->art, s->radio_art);
        out->favorite = apple_favorite(a, out->id);
    }
    return true;
}
void heart(struct app *a, const struct song *s) {
    if (s->video || s->path || *s->collection || !song_id(s->id)) {
        show(a, "Choose an Apple Music song to favorite");
        return;
    }
    if (a->offline || !a->ff) {
        show(a, "Connect to Apple Music to update favorites.");
        return;
    }
    bool on = !(s->favorite || apple_favorite(a, s->id));
    if (!firefox_favorite(a->ff, s->id, on)) {
        show(a, "Finish sign-in or wait for the previous favorite to finish.");
        return;
    }
    a->favorite_target = *s;
    show(a, "Updating Apple favorites…");
}
static bool available(const struct app *a, int id) {
    if (id >= CMD_PLUGIN_REHEARSAL_0 && id <= CMD_PLUGIN_REHEARSAL_2) {
        const struct plugin_pack *p = plugins_get(a, 0);
        return p && p->enabled;
    }
    return id >= 0 && id < CMD_COUNT;
}
static void collection(struct app *a, int i) {
    static const char *routes[] = {
        "songs",           "albums",           "artists",           "playlists",
        "favorites/songs", "favorites/albums", "favorites/artists", "favorites/playlists"};
    static const char *names[] = {
        "Songs",          "Albums",          "Artists",          "Apple playlists",
        "Favorite songs", "Favorite albums", "Favorite artists", "Favorite playlists"};
    if ((unsigned)i >= LEN(routes)) return;
    close_menu(a);
    catalog_open(a, routes[i], names[i]);
}
static void detail(struct app *a) {
    struct controls *c = a->controls;
    if (a->have_song && current_song(a, &c->target))
        open_menu(a, song_id(c->target.id) && !c->target.video && !c->target.path ? SONG_DETAILS : INFO);
    else if (!a->have_song)
        show(a, "Choose a song to inspect");
}
void command(struct app *a, int id) {
    struct controls *c = a->controls;
    if (id < 0 || id >= CMD_COUNT) return;
    close_menu(a);
    int page = shortcut_page(id);
    if (page >= 0) {
        if (id == CMD_DOWNLOADS)
            open_menu(a, FILE_MENU);
        else
            navigate(a, page);
        return;
    }
    switch (id) {
    case CMD_FIND:
        navigate(a, a->page == VIDEOS ? VIDEOS : SEARCH);
        break;
    case CMD_COMMANDS:
        open_menu(a, PALETTE);
        break;
    case CMD_SETTINGS:
        open_menu(a, SETTINGS);
        break;
    case CMD_API:
        open_menu(a, API_PANEL);
        break;
    case CMD_CIDER:
        open_menu(a, CIDER_COMMANDS);
        break;
    case CMD_ATMOS:
        open_menu(a, ATMOS_MODE);
        break;
    case CMD_ROOM:
        open_menu(a, ROOM_PANEL);
        break;
    case CMD_OUTPUTS:
        if (!output_overridden(a)) output_refresh(a);
        open_menu(a, AUDIO_OUTPUTS);
        break;
    case CMD_LASTFM:
        open_menu(a, SCROBBLES);
        break;
    case CMD_TOOLS:
        open_menu(a, ACTIONS);
        break;
    case CMD_STUDIO:
        memcpy(c->draft_bands, c->bands, sizeof c->bands);
        c->scene_draft = c->scene;
        COPY(c->draft_impulse, c->impulse);
        open_menu(a, STUDIO);
        break;
    case CMD_MIX:
        c->draft = a->local.automix;
        open_menu(a, AUTO_MIX);
        break;
    case CMD_LYRICEDITOR:
        open_menu(a, LYRIC_MENU);
        break;
    case CMD_LYRICS:
        // Lyrics live in a column beside the page, as a toggle, not a sheet.
        c->view.lyrics = !c->view.lyrics;
        c->changed = true;
        if (c->sheet == WORDS) open_menu(a, HIDDEN);
        break;
    case CMD_IMMERSIVE:
        open_menu(a, lyrics_count(a) ? IMMERSIVE : LYRIC_MENU);
        break;
    case CMD_SMART:
        open_menu(a, SMART_LISTS);
        break;
    case CMD_STATS:
        open_menu(a, STATS);
        break;
    case CMD_DETAILS:
        detail(a);
        break;
    case CMD_TOGGLE:
        player_action(a, PLAY, 0);
        break;
    case CMD_PREVIOUS:
        player_action(a, PREV, 0);
        break;
    case CMD_NEXT:
        player_action(a, NEXT, 0);
        break;
    case CMD_FORWARD:
    case CMD_REWIND:
        if (a->duration > 0)
            player_action(a, SEEK,
                          (a->position + (id == CMD_FORWARD ? STEP_FORWARD : STEP_REWIND)) / a->duration);
        break;
    case CMD_UP:
    case CMD_DOWN:
        player_action(a, VOLUME, a->volume + (id == CMD_UP ? 1 : -1) * c->view.volume_step / 100.0);
        break;
    case CMD_MUTE:
        player_action(a, VOLUME, a->volume > 0 ? 0 : c->resume_volume);
        break;
    case CMD_SHUFFLE:
        player_action(a, SHUFFLE, 0);
        break;
    case CMD_REPEAT:
        player_action(a, REPEAT, 0);
        break;
    case CMD_HEART:
        if (current_song(a, &c->target)) heart(a, &c->target);
        break;
    case CMD_ADD:
        c->adding = false;
        open_menu(a, NEW_LIST);
        break;
    case CMD_SIDE:
        a->hide_side = !a->hide_side;
        c->changed = true;
        break;
    case CMD_MINI:
        a->mini = !a->mini;
        break;
    case CMD_BACKPAGE:
        if (c->nav > 0) history_go(a, c->nav - 1);
        break;
    case CMD_NEXTPAGE:
        if (c->nav < c->last) history_go(a, c->nav + 1);
        break;
    case CMD_ALBUMS:
        collection(a, 1);
        break;
    case CMD_ARTISTS:
        collection(a, 2);
        break;
    case CMD_APPLELISTS:
        collection(a, 3);
        break;
    case CMD_WEB:
        collection(a, 0);
        break;
    case CMD_SAVEPLAYLIST:
        open_menu(a, CLOUD_LIST);
        break;
    case CMD_PLUGINS:
        open_menu(a, REHEARSAL);
        break;
    case CMD_PLUGIN_REHEARSAL_0:
        if (!a->have_song || !a->duration) {
            show(a, "Play a seekable song first");
            break;
        }
        c->mark = a->position;
        c->until = -1;
        show(a, "Loop start marked");
        break;
    case CMD_PLUGIN_REHEARSAL_1:
        if (c->mark < 0 || a->position <= c->mark + .5 || !a->duration) {
            show(a, "Set a start at least half a second earlier");
            break;
        }
        c->until = a->position;
        c->loop_seek = true;
        player_action(a, SEEK, c->mark / a->duration);
        show(a, "Rehearsal loop active");
        break;
    case CMD_PLUGIN_REHEARSAL_2:
        c->mark = c->until = -1;
        show(a, "Loop off");
        break;
    }
}
static void pack_options(struct app *a, const struct plugin_pack *p, int base, const char *q) {
    if (!p || !p->enabled) return;
    for (int j = 0; j < p->count; j++) {
        if (q && *q && !strcasestr(p->name, q) && !strcasestr(p->commands[j].title, q)) continue;
        if (q && !base && j < 3) continue; // Shortcuts already cover the bundled rehearsal actions.
        option(a, ICON_COMMAND, p->commands[j].title, p->name, PLUGIN_ACTION, base + j);
    }
}
static void fill_commands(struct app *a) {
    a->nhits = 0;
    struct controls *c = a->controls;
    c->count = c->top = c->cursor = 0;
    for (int i = 0; i < CMD_COUNT; i++) {
        if (!available(a, i) || i == CMD_COMMANDS || i == CMD_APPLEFAVORITES) continue;
        if (*c->input && !strcasestr(shortcuts[i].name, c->input) &&
            !strcasestr(keys_label(&c->keys, i), c->input))
            continue;
        cmd(a, ICON_COMMAND, i);
    }
    for (int i = 0; i < plugins_count(a); i++)
        pack_options(a, plugins_get(a, i), 12 * i, c->input);
    pack_options(a, cider_pack(a), 12000, c->input);
    cider_commands(a, c->input);
    if (!*c->input || strcasestr("Private Firefox Gecko", c->input))
        button(a, ICON_GLOBE, "Private Firefox", OPEN, GECKO_PANEL);
    if (!*c->input || strcasestr("Google Chromecast", c->input))
        button(a, ICON_RADIO, "Google Cast", OPEN, CAST_PANEL);
}
void plugin_controls_updated(struct app *a) {
    enum sheet sheet = a->controls->sheet;
    if (sheet == REHEARSAL || sheet == CIDER_COMMANDS) open_menu(a, sheet);
    if (sheet == PALETTE) {
        fill_commands(a);
        a->dirty = true;
    }
}
void text_entry(struct app *a, const char *title, const char *hint) {
    struct controls *c = a->controls;
    COPY(c->title, title);
    COPY(c->hint, hint);
    c->editing = true;
    button(a, ICON_CHECK, "Confirm", SUBMIT, 0);
}
void menu_track(struct app *a, int index) {
    struct list *l = &a->tabs[a->page];
    if (index < 0 || index >= l->n) return;
    if (cloud_pick(a, index) || catalog_expand(a, index)) return;
    a->controls->target = l->songs[index];
    a->controls->row = index;
    open_menu(a, TRACK);
}
static const char *const looks[] = {"Off", "Soft", "Default", "Clear", "Frosted", "Vivid", "Crystal"};
// The guide stays open during sign-in. Update its first row in place so
// an authorization change does not reset keyboard selection or scrolling.
static void welcome_account(struct app *a) {
    struct choice *item = &a->controls->items[0];
    const struct ff_state *s = firefox_state(a->ff);
    enum ff_account account = s ? s->account : FF_UNKNOWN;
    COPY(item->detail, a->offline ? "Offline" : account == FF_SIGNED_IN ? "Signed in" :
         account == FF_SIGNING_IN ? "Signing in…" : account == FF_CHECKING ? "Checking…" :
         account == FF_SIGNED_OUT ? "Sign in" : "Open account");
    item->op = account == FF_SIGNED_IN || account == FF_SIGNING_IN || a->offline ? TEXT_ONLY : APPLY_PREF;
}
static bool batch_loading(const struct app *a) {
    return a->page == LIBRARY && (a->getting_library || a->library_deferred || a->next_offset);
}

static void batch_choices(struct app *a, int count, bool group) {
    struct controls *c = a->controls;
    if (batch_loading(a)) {
        button(a, ICON_QUEUE, "Load the full list to queue it together", TEXT_ONLY, 0);
        return;
    }
    bool partial = (a->page == LIBRARY && a->library_incomplete) ||
                   (a->page == CATALOG && a->pages && a->pages->track_count > count);
    c->batch_page = a->page;
    c->batch_revision = a->tabs[a->page].revision;
    c->batch_epoch = a->snapshot_epoch;
    char note[64];
    snprintf(note, sizeof note, "%d %s%s", count, partial ? "available " : "", count == 1 ? "song" : "songs");
    option(a, ICON_NEXT, group ? "Play next" : partial ? "Play available tracks next" : "Play all next",
           note, QUEUE_BATCH, count);
    option(a, ICON_QUEUE, group ? "Play later" : partial ? "Play available tracks later" : "Play all later",
           note, QUEUE_BATCH_LATER, count);
    option(a, ICON_LIST, group ? "Play after this list" : partial ? "Play available tracks after this list" :
           "Play all after this list", note, QUEUE_BATCH, -count);
}

// The permanent index and the compact contents sheet share one set of
// destinations. Keep route changes on the regular navigation/history path.
void open_destination(struct app *a, int id) {
    if ((unsigned)id >= CIDER_NAV_ITEM_COUNT) return;
    const struct cider_nav_spec *item = &cider_nav_items[id];
    switch (item->kind) {
    case CIDER_NAV_TAB: navigate(a, item->target); break;
    case CIDER_NAV_LIBRARY: catalog_open(a, item->route, item->label); break;
    case CIDER_NAV_COMMAND: command(a, item->target); break;
    case CIDER_NAV_QUERY:
        COPY(a->query, item->route);
        a->cider_view.search_artist_off = a->cider_view.search_album_off = 0;
        navigate(a, SEARCH);
        a->typing = false;
        refresh(a);
        break;
    }
}

void open_menu(struct app *a, enum sheet type) {
    struct controls *c = a->controls;
    if (type == LYRIC_FIND && c->sheet != LYRIC_FIND) c->lyric_return = c->sheet;
    a->nhits = 0;
    c->paste_page = PAGES;
    if (type != KEY_CAPTURE) c->view.shortcut_here = false;
    if (type != HIDDEN) a->mini = false;
    if (c->sheet == CLOUD_LIST || (c->sheet == CLOUD_CONFIRM && type != CLOUD_CONFIRM))
        c->cloud_count = 0;
    if (type != GECKO_PANEL) c->sign_in_after_install = false;
    c->sheet = type;
    c->editing = a->typing = false;
    c->count = c->cursor = c->top = 0;
    c->input[0] = c->hint[0] = 0;
    a->dirty = true;
    char label[96], detail[80];
    switch (type) {
    case PALETTE:
        COPY(c->title, "Commands");
        COPY(c->hint, "Search commands and shortcuts");
        c->editing = true;
        fill_commands(a);
        break;
    case KEY_PANEL:
        COPY(c->title, "Keyboard shortcuts");
        for (int i = 0; i < CMD_COUNT; i++)
            option(a, ICON_COMMAND, shortcuts[i].name, keys_label(&c->keys, i), KEY_CHOOSE, i);
        button(a, ICON_RELOAD, "Restore all default shortcuts", KEY_RESET, 0);
        break;
    case KEY_CAPTURE:
        COPY(c->title, shortcuts[c->shortcut].name);
        COPY(c->hint, "Press a new shortcut. Esc cancels.");
        option(a, ICON_COMMAND, "Current shortcut", keys_label(&c->keys, c->shortcut), TEXT_ONLY, 0);
        option(a, ICON_RELOAD, "Restore default", shortcuts[c->shortcut].shortcut, KEY_DEFAULT,
               c->shortcut);
        break;
    case THEME_PANEL:
        theme_menu(a);
        break;
    case THEME_INPUT:
        text_entry(a, "Custom color", "Enter a six-digit hex color");
        break;
    case SETTINGS:
        if (a->page == PREFS_PAGE) c->view.scroll = 0;
        navigate(a, PREFS_PAGE);
        break;
    case PREF_PROFILES:
    case PREF_NAME:
    case PREF_MANAGE:
    case PREF_DELETE:
    case PREF_IMPORT:
    case PREF_EXPORT:
    case PREF_RESET:
    case PREF_SCALE:
        preferences_dialog(a, type);
        break;
    case WIDGET_EDIT: {
        static const char *const labels[W_COUNT] = {"Up next", "Quick controls", "Recently played", "Favorites"};
        COPY(c->title, "Edit widgets");
        COPY(c->hint, "Choose which widgets to show. Press Esc when done.");
        for (int i = 0; i < W_COUNT; i++) {
            bool hidden = c->view.hidden_widgets & (1u << i);
            option(a, hidden ? ICON_PLUS : ICON_CHECK, labels[i], hidden ? "Hidden" : "Visible", WIDGET_TOGGLE, i);
        }
        button(a, ICON_CLOSE, "Done", GO, WIDGET_BOARD);
        break;
    }
    case SCREEN_PICK:
        screen_menu(a);
        break;
    case SCREEN_HERE:
        break;
    case ACTIONS:
        COPY(c->title, "Music tools");
        button(a, ICON_VIDEO, "Player window and full screen", OPEN, SCREEN_PICK);
        button(a, ICON_COMMAND, "Widget board", GO, WIDGET_BOARD);
        cmd(a, ICON_MUSIC, CMD_LYRICS);
        cmd(a, ICON_SOUND, CMD_MIX);
        cmd(a, ICON_LINK, CMD_CIDER);
        cmd(a, ICON_MUSIC, CMD_ATMOS);
        cmd(a, ICON_SETTINGS, CMD_STUDIO);
        cmd(a, ICON_SOUND, CMD_OUTPUTS);
        option(a, ICON_RADIO, "Google Cast", cast_busy(a) ? cast_status(a) : "Chromecast", OPEN,
               CAST_PANEL);
        cmd(a, ICON_LINK, CMD_ROOM);
        {
            int fm_n = fm_active_listener_count(a);
            snprintf(detail, sizeof detail, "%d listener%s", fm_n, fm_n == 1 ? "" : "s");
            option(a, ICON_RADIO, "Community FM & Radio", detail, OPEN, FM_PANEL);
        }
        option(a, ICON_GLOBE, "Community catalog & widget", "Themes, plugins, Discord/OBS", OPEN,
               COMMUNITY_PANEL);
        cmd(a, ICON_CHART, CMD_LASTFM);
        option(a, ICON_PLAY, "Playback speed", "Songs & videos", OPEN, SPEEDS);
        option(a, ICON_TIMER, "Sleep timer", c->sleep ? "On" : "Off", OPEN, TIMER);
        cmd(a, ICON_DOWNLOAD, CMD_DOWNLOADS);
        cmd(a, ICON_VIDEO, CMD_VIDEOS);
        cmd(a, ICON_HEART, CMD_HEART);
        cmd(a, ICON_LIST, CMD_SMART);
        cmd(a, ICON_CHART, CMD_STATS);
        cmd(a, ICON_MUSIC, CMD_LYRICEDITOR);
        cmd(a, ICON_LIST, CMD_SAVEPLAYLIST);
        button(a, ICON_PLUS, "Add queue to Apple playlist", CLOUD_BEGIN, 1);
        cmd(a, ICON_SOUND, CMD_DETAILS);
        option(a, ICON_SETTINGS, "Diagnostics & GPU info", "Vulkan, audio, shaping, D-Bus", OPEN, DIAGNOSTICS);
        cmd(a, ICON_REPEAT, CMD_PLUGINS);
        cmd(a, ICON_COMMAND, CMD_COMMANDS);
        cmd(a, ICON_SETTINGS, CMD_SETTINGS);
        break;
    case TRACK:
        COPY(c->title, c->target.name);
        if (a->page == QUEUE) {
            button(a, ICON_UP, "Move up", QUEUE_OP, MOVE_UP);
            button(a, ICON_DOWN, "Move down", QUEUE_OP, MOVE_DOWN);
            button(a, ICON_CLOSE, "Remove from queue", QUEUE_OP, DEQUEUE);
        } else {
            button(a, ICON_NEXT, "Play next", QUEUE_OP, PLAY_NEXT);
            button(a, ICON_QUEUE, "Play later", QUEUE_OP, ENQUEUE);
            button(a, ICON_LIST, "Play after this list", QUEUE_OP, PLAY_AFTER);
            int count = a->tabs[a->page].n;
            if (count > 1 && ((a->page == CATALOG && !a->catalog_mode) || a->page == PLAYLISTS ||
                              (a->page == LIBRARY && !strncmp(a->library_route, "playlists/", 10)))) {
                batch_choices(a, count, false);
            }
        }
        if (song_id(c->target.id) && !c->target.video && !c->target.path) {
            button(a, ICON_MUSIC, "Song details", OPEN, SONG_DETAILS);
            button(a, ICON_RADIO, "Start station from song", CREATE_STATION, 0);
            if (a->page != CATALOG || a->catalog_mode) button(a, ICON_MUSIC, "Go to album", GO_ALBUM, 0);
            if (a->page != CATALOG || !a->catalog_mode) button(a, ICON_USER, "Go to artist", GO_ARTIST, 0);
        }
        if (strncmp(c->target.id, "ra.", 3)) {
            button(a, ICON_PLUS, "Add to playlist", OPEN, ADD_LIST);
            if (a->page == PLAYLISTS) button(a, ICON_CLOSE, "Remove from playlist", REMOVE_TRACK, 0);
            if (a->page == LIBRARY) cloud_menu(a, TRACK);
            if (!c->target.path) {
                if (!c->target.video)
                    button(a, ICON_HEART,
                           c->target.favorite ? "Remove from Apple favorites" : "Add to Apple favorites",
                           FAVORITE_SONG, 0);
                if (!c->target.video && song_id(c->target.id)) {
                    option(a, ICON_DOWNLOAD, "Download FLAC", "Match an unprotected source",
                           DOWNLOAD_TRACK, 0);
                    button(a, ICON_PLUS, "Add to Apple Library", ADD_APPLE_LIB, 0);
                    button(a, ICON_CLOSE, "Suggest Less", SUGGEST_LESS, 0);
                    button(a, ICON_RELOAD, "Clear rating", CLEAR_RATING, 0);
                    button(a, ICON_LINK, "Copy Apple Music link", COPY_APPLE_LINK, 0);
                }
                if (!c->target.video && song_id(c->target.id))
                    option(a, ICON_PLAY, "Play lossless FLAC", "Your music sources", PLAY_FLAC, 0);
                if (!c->target.video && song_id(c->target.id))
                    button(a, ICON_PLUS, "Add to Apple playlist", CLOUD_BEGIN, 0);
                button(a, ICON_MUSIC, "Save to Apple Library", SAVE_SONG, 0);
            } else
                button(a, ICON_DOWNLOAD, "Save a FLAC copy", CONVERT_LOCAL, 0);
            button(a, ICON_SOUND, "Audio details", OPEN, INFO);
        }
        break;
    case MUSIC_INDEX:
        COPY(c->title, "Index");
        for (int i = 0; i < CIDER_NAV_ITEM_COUNT; ++i) {
            const struct cider_nav_spec *item = cider_nav_items + i;
            button(a, item->icon, item->label, OPEN_DESTINATION, item->id);
        }
        button(a, ICON_LIST, "Manage playlists", OPEN, PLAYLIST_PICK);
        button(a, ICON_HEART, "Collections", OPEN, COLLECTIONS);
        button(a, ICON_COMPASS, "Widgets", GO, WIDGET_BOARD);
        button(a, ICON_GLOBE, "Region", OPEN, REGIONS);
        button(a, ICON_SOUND, "Music tools", OPEN, ACTIONS);
        break;
    case COLLECTIONS:
        COPY(c->title, "Apple Library");
        button(a, ICON_MUSIC, "Songs", PICK_LIST, 0);
        button(a, ICON_LIST, "Albums", PICK_LIST, 1);
        button(a, ICON_USER, "Artists", PICK_LIST, 2);
        button(a, ICON_QUEUE, "Apple playlists", PICK_LIST, 3);
        button(a, ICON_HEART, "Favorite songs", PICK_LIST, 4);
        button(a, ICON_HEART, "Favorite albums", PICK_LIST, 5);
        button(a, ICON_HEART, "Favorite artists", PICK_LIST, 6);
        button(a, ICON_HEART, "Favorite playlists", PICK_LIST, 7);
        break;
    case PLAYLIST_PICK:
    case ADD_LIST:
        COPY(c->title, type == ADD_LIST ? "Add to playlist" : "Playlists");
        c->adding = type == ADD_LIST;
        button(a, ICON_PLUS, "New playlist", OPEN, NEW_LIST);
        if (type == PLAYLIST_PICK && playlist_active(a) >= 0) {
            button(a, ICON_MUSIC, "Rename current playlist", OPEN, RENAME_LIST);
            button(a, ICON_CLOSE, "Delete current playlist", OPEN, DELETE_LIST);
        }
        for (int i = 0; i < playlist_count(a); i++)
            button(a, ICON_LIST, playlist_name(a, i), ADD_TO_LIST, i);
        break;
    case NEW_LIST:
        text_entry(a, "New playlist", "Playlist name");
        break;
    case RENAME_LIST:
        text_entry(a, "Rename playlist", "New name");
        break;
    case DELETE_LIST:
        COPY(c->title, "Delete native playlist?");
        button(a, ICON_LEFT, "Cancel", OPEN, PLAYLIST_PICK);
        button(a, ICON_CLOSE, "Delete playlist", DELETE, 0);
        break;
    case CLOUD_LIST:
    case CLOUD_RENAME_LIST:
    case CLOUD_CONFIRM:
    case CLOUD_EDIT_CONFIRM:
        cloud_menu(a, type);
        break;
    case REGIONS:
        COPY(c->title, "Catalog region");
        for (size_t i = 0; i < LEN(markets); i++)
            option(a, ICON_GLOBE, markets[i].name, markets[i].code, PICK_REGION, (int)i);
        break;
    case SPEEDS:
        COPY(c->title, "Playback speed");
        for (size_t i = 0; i < LEN(playback_rates); i++) {
            snprintf(label, sizeof label, "%g×", playback_rates[i]);
            option(a, ICON_PLAY, label, a->speed == playback_rates[i] ? "Selected" : "", PICK_SPEED, i);
        }
        break;
    case LOCAL_EQ: {
        COPY(c->title, "Local equalizer");
        static const char *eq[] = {"Off", "Warm", "Vocals", "Bass"};
        for (unsigned i = 0; i < LEN(eq); i++)
            option(a, ICON_SOUND, eq[i], (int)i == a->equalizer ? "Selected" : "", PICK_EQ, i);
        break;
    }
    case TIMER: {
        COPY(c->title, "Sleep timer");
        static const int minutes[] = {0, 5, 15, 30, 45, 60, 90, 120};
        for (unsigned i = 0; i < LEN(minutes); i++) {
            snprintf(label, sizeof label, "%d minutes", minutes[i]);
            option(a, ICON_TIMER, i ? label : "Off", minutes[i] == c->sleep ? "Selected" : "", SET_SLEEP,
                   minutes[i]);
        }
        break;
    }
    case ACCENT: {
        COPY(c->title, "Accent color");
        static const char *names[] = {"Pear", "Rose", "Sky", "Apricot", "Lilac"};
        static const uint32_t colors[] = {PORT_PEAR, PORT_ROSE, 0xffffcf84, 0xff8cc4ff, 0xffffaeca};
        for (size_t i = 0; i < LEN(names); i++)
            option(a, ICON_COUNT, names[i], a->accent == colors[i] ? "Selected" : "", PICK_COLOR,
                   (int)colors[i]);
        button(a, ICON_SETTINGS, "Custom color", OPEN, CUSTOM_COLOR);
        break;
    }
    case CUSTOM_COLOR:
        text_entry(a, "Custom accent", "Hex color, e.g. #76B900");
        break;
    case SMART_LISTS:
        COPY(c->title, "Smart playlists");
        button(a, ICON_PLUS, "New smart playlist", RULE_CHOOSE, -1);
        for (int i = 0; i < c->smart.count; i++)
            option(a, ICON_LIST, c->smart.rules[i].name, "Saved rule", RULE_CHOOSE, i);
        button(a, ICON_HISTORY, "Recently played", LOAD_SMART, 0);
        button(a, ICON_HEART, "Recent favorites", LOAD_SMART, 1);
        button(a, ICON_MUSIC, "Under three minutes", LOAD_SMART, 2);
        button(a, ICON_LIST, "History by title", LOAD_SMART, 3);
        break;
    case RULE_PANEL: {
        const char *sources[] = {"History and favorites", "History", "Favorites"};
        const char *orders[] = {"Recent first", "Most played", "Title"};
        struct smart_rule *r = &c->draft_rule;
        COPY(c->title, *r->name ? r->name : "Smart playlist");
        button(a, ICON_PLAY, "Show matching tracks", RULE_APPLY, 0);
        button(a, ICON_CHECK, "Save rule", RULE_SAVE, 0);
        option(a, ICON_SETTINGS, "Playlist name", r->name, OPEN, RULE_NAME);
        option(a, ICON_LIST, "Source", sources[r->source], RULE_SOURCE, 0);
        option(a, ICON_USER, "Artist contains", *r->artist ? r->artist : "Any", OPEN, RULE_ARTIST);
        option(a, ICON_SEARCH, "Search text", *r->text ? r->text : "Any", OPEN, RULE_TEXT);
        option(a, ICON_HISTORY, "Sort", orders[r->order], RULE_ORDER, 0);
        snprintf(label, sizeof label, "%d", r->limit);
        option(a, ICON_LIST, "Track limit", label, OPEN, RULE_LIMIT);
        snprintf(label, sizeof label, "%d", r->minimum);
        option(a, ICON_CHART, "Minimum plays", label, OPEN, RULE_MIN);
        snprintf(label, sizeof label, "%d seconds", r->max_seconds);
        option(a, ICON_TIMER, "Maximum duration", r->max_seconds ? label : "Any", OPEN, RULE_MAX);
        button(a, ICON_RELOAD, "Clear filters", RULE_CLEAR, 0);
        if (c->rule_index >= 0) button(a, ICON_CLOSE, "Delete rule", OPEN, RULE_DELETE);
        break;
    }
    case RULE_NAME:
        text_entry(a, "Playlist name", "Up to 60 characters");
        break;
    case RULE_ARTIST:
        text_entry(a, "Artist contains", "Up to 120 characters");
        break;
    case RULE_TEXT:
        text_entry(a, "Search text", "Up to 60 characters");
        break;
    case RULE_MAX:
        text_entry(a, "Maximum duration", "Seconds, or 0 for any duration");
        break;
    case RULE_MIN:
        text_entry(a, "Minimum plays", "0 or more");
        break;
    case RULE_LIMIT:
        text_entry(a, "Track limit", "1 to 262144 tracks");
        break;
    case RULE_DELETE:
        COPY(c->title, "Delete this smart playlist?");
        COPY(c->hint, c->draft_rule.name);
        button(a, ICON_LEFT, "Cancel", OPEN, RULE_PANEL);
        button(a, ICON_CLOSE, "Delete rule", RULE_REMOVE, 0);
        break;
    case REPLAY_MONTHS:
    case REPLAY_YEARS:
    case REPLAY_GOAL:
    case REPLAY_GOAL_MINUTES:
    case REPLAY_SHARE:
    case REPLAY_SAVE_PATH:
        replay_menu(a, type);
        break;
    case STATS: {
        COPY(c->title, "Listening stats");
        if (a->replay) option(a, ICON_CHART, "Replay", "Listening by month and year", GO, REPLAY);
        int artists = 0, seconds = 0;
        struct list *l = &a->tabs[HISTORY];
        for (int i = 0; i < l->n; i++) {
            const struct song *s = l->songs + i;
            seconds += s->duration;
            if (!*s->artist) continue;
            int j = 0;
            while (j < i && strcasecmp(s->artist, l->songs[j].artist))
                j++;
            if (j == i) artists++;
        }
        int values[] = {a->play_count,    l->n, artists, seconds / 60, a->tabs[FAVORITES].n,
                        playlist_count(a)};
        const char *names[] = {"Starts this session",         "Songs in history", "Artists in history",
                               "Minutes of music in history", "Favorites loaded", "Local playlists"};
        for (size_t j = 0; j < LEN(values); j++) {
            snprintf(detail, sizeof detail, "%d", values[j]);
            option(a, ICON_CHART, names[j], detail, TEXT_ONLY, 0);
        }
        struct smart_stats stats;
        smart_stats(&c->smart, a, &stats);
        for (int i = 0; i < stats.artists; i++) {
            snprintf(detail, sizeof detail, "%u plays", stats.artist[i].plays);
            option(a, ICON_USER, stats.artist[i].name, detail, TEXT_ONLY, 0);
        }
        for (int i = 0; i < stats.songs; i++) {
            snprintf(detail, sizeof detail, "%u plays", stats.song[i].plays);
            option(a, ICON_MUSIC, stats.song[i].name, detail, TEXT_ONLY, 0);
        }
        break;
    }
    case GLASS_STYLES:
        COPY(c->title, "Liquid Glass");
        for (size_t i = 0; i < LEN(looks); i++)
            option(a, ICON_SETTINGS, looks[i], (int)i == a->glass ? "Selected" : "", PICK_LOOK, i);
        snprintf(detail, sizeof detail, "%d%%", a->roundness);
        option(a, ICON_SETTINGS, "Corner roundness", detail, ROUNDNESS, 0);
        snprintf(detail, sizeof detail, "%d%%", a->tint);
        option(a, ICON_SETTINGS, "Accent tint", detail, TINT, 0);
        break;
    case GLASS_LEVEL:
        COPY(c->title, "Background intensity");
        for (int i = 0; i <= 100; i += 10) {
            snprintf(label, sizeof label, "%d%%", i);
            option(a, ICON_SETTINGS, label,
                   a->intensity == i ? "Selected"
                   : i == 70         ? "Default"
                                     : "",
                   PICK_LEVEL, i);
        }
        break;
    case SCROBBLES:
        COPY(c->title, "Scrobbling");
        for (int i = 0; i < SC_SERVICES; i++)
            option(a, scrobble_enabled(a, i) ? ICON_CHECK : ICON_MUSIC, scrobble_name(i),
                   scrobble_status(a, i), SC_CHOOSE, i);
        break;
    case SC_ACCOUNT: {
        int i = c->service;
        COPY(c->title, scrobble_name(i));
        COPY(c->hint, scrobble_status(a, i));
        if (scrobble_ready(a, i)) {
            button(a, ICON_LINK, scrobble_destination(a, i), TEXT_ONLY, 0);
            option(a, ICON_CHART, "Scrobble played songs", scrobble_history(a, i) ? "On" : "Off",
                   SC_HISTORY, i);
            if (i != SC_MALOJA)
                option(a, ICON_RADIO, "Share Now Playing", scrobble_live(a, i) ? "On" : "Off", SC_NOW, i);
        }
        if (scrobble_enabled(a, i))
            button(a, ICON_CLOSE, "Disconnect for this session", SET_SCROBBLE, i);
        else {
            button(a, ICON_USER, "Use saved desktop sharing settings", SET_SCROBBLE, i);
            if (i != SC_MALOJA)
                button(a, ICON_GLOBE, "Sign in via browser (OAuth)", SC_OAUTH_LOGIN, i);
            button(a, ICON_OPEN, "Load private account file for this session", OPEN, SC_FILE);
        }
        break;
    }
    case SC_FILE:
        text_entry(a, "Import scrobbling account",
                   "Absolute path to private JSON, permissions 0600 or 0400");
        break;
    case SOURCE_SETTINGS:
        COPY(c->title, "Music sources");
        COPY(c->hint, "Match unprotected audio to play or save from track menus.");
        option(a, ICON_OPEN, "Music folder", *c->source_dir ? c->source_dir : "Desktop setting", OPEN,
               SOURCE_MUSIC);
        option(a, ICON_LINK, "Direct links JSON",
               *c->source_manifest ? c->source_manifest : "Desktop setting", OPEN, SOURCE_MANIFEST);
        button(a, ICON_RELOAD, "Return to desktop settings", SOURCES_CLEAR, 0);
        break;
    case SOURCE_MUSIC:
    case SOURCE_MANIFEST:
        text_entry(a, type == SOURCE_MUSIC ? "Music folder" : "Links manifest",
                   type == SOURCE_MUSIC ? "Absolute path to your personal music folder"
                                        : "Absolute path to your JSON file");
        break;
    case ROOM_PANEL:
        COPY(c->title, "Listening room");
        c->room_version = room_revision(a);
        option(a, ICON_LINK, room_active(a) ? "Close listening room" : "Start listening room",
               room_lan(a) ? "Trusted LAN" : "This computer only", TOGGLE_ROOM, 0);
        if (!room_active(a)) button(a, ICON_RADIO, "Invite on a trusted network", OPEN, LAN_CHOOSE);
        if (room_active(a) && *room_url(a))
            button(a, ICON_LINK, "Copy one-time invitation", COPY_ROOM, 0);
        if (room_active(a)) {
            option(a, ICON_PLAY, "Guest playback controls", room_controls(a) ? "On" : "Off",
                   GUEST_CONTROL, 0);
            button(a, ICON_LINK, "Mint guest invite link (pear://room)", ROOM_MINT_INVITE, 0);
            int peers = room_peer_count(a);
            if (peers > 0) {
                snprintf(detail, sizeof detail, "%d connected", peers);
                option(a, ICON_USER, "Participants", detail, TEXT_ONLY, 0);
                for (int i = 0; i < peers; i++) {
                    const struct room_peer *p = room_peer_at(a, i);
                    if (!p) continue;
                    option(a, ICON_USER, p->name, "Kick participant", ROOM_KICK_PEER, i);
                    option(a, ICON_CLOSE, p->name, "Ban participant", ROOM_BAN_PEER, i);
                }
            }
            int n = room_request_count(a);
            if (!n) button(a, ICON_QUEUE, "No pending song requests", TEXT_ONLY, 0);
            for (int i = 0; i < n; i++) {
                const struct room_request *r = room_request_at(a, i);
                if (!r) continue;
                if (r->verified) {
                    option(a, ICON_MUSIC, r->track.name, r->track.artist, TEXT_ONLY, 0);
                    button(a, ICON_CHECK, "Approve and queue", ACCEPT_REQUEST, r->ticket);
                } else
                    option(a, ICON_SEARCH,
                           r->checking ? "Checking…"
                           : r->failed ? "Retry catalog check"
                                       : "Check Apple Music ID",
                           r->id, r->checking ? TEXT_ONLY : VERIFY_REQUEST, r->ticket);
                button(a, ICON_CLOSE, "Decline request", DECLINE_REQUEST, r->ticket);
            }
        }
        option(a, ICON_GLOBE, "Custom relay URL",
               *room_relay_url(a) ? room_relay_url(a) : "Local / LAN only", OPEN, ROOM_RELAY_EDIT);
        break;
    case AUDIO_OUTPUTS:
        COPY(c->title, "Audio output");
        option(a, ICON_RADIO, "Google Cast", cast_busy(a) ? cast_status(a) : "Chromecast", OPEN,
               CAST_PANEL);
        option(a, ICON_RADIO, "AirPlay 2 (Native HAP/PTP)",
               airplay2_busy(a) ? airplay2_status(a) : "PIN pairing · PTP · metadata", OPEN,
               AIRPLAY2_PANEL);
        if (a->studio) button(a, ICON_CLOSE, "Stop Audio Studio and stream effects", STUDIO_OFF, 0);
        option(a, ICON_RADIO,
               output_discovering(a) ? "Stop AirPlay discovery" : "Discover AirPlay speakers",
               "Trusted Wi-Fi · temporary sinks", TOGGLE_AIRPLAY, 0);
        for (int i = 0; i < output_count(a); i++)
            option(a, ICON_SOUND, output_name(a, i), output_active(a) == i ? "Selected" : "", PICK_OUTPUT,
                   i);
        button(a, ICON_RELOAD, "Refresh devices", EXEC, CMD_OUTPUTS);
        break;
    case ATMOS_MODE:
        COPY(c->title, "Local Atmos");
        if (download_atmos_available()) {
            button(a, ICON_MUSIC, "Render for headphones", ATMOS_START, DOWNLOAD_ATMOS_HEADPHONES);
            button(a, ICON_SOUND, "Render for speakers", ATMOS_START, DOWNLOAD_ATMOS_SPEAKERS);
        } else
            button(a, ICON_SOUND, "Install the pear-atmos helper to render local files", TEXT_ONLY, 0);
        break;
    case ATMOS_PATH:
        text_entry(a, "Local Atmos", "Absolute path to an unprotected Atmos track");
        break;
    case API_PANEL:
        COPY(c->title, "Apple Music API");
        option(a, ICON_USER,
               apple_api_enabled(a) ? "Disconnect for this session"
                                    : "Use saved Pear credentials for this session",
               apple_api_status(a), SET_API, 0);
        button(a, ICON_GLOBE, "Protected playback uses private Firefox", TEXT_ONLY, 0);
        button(a, ICON_SETTINGS, "Set up API access from files", OPEN, API_SETUP);
        break;
    case API_SETUP:
        COPY(c->title, "Apple Music API setup");
        COPY(c->hint, "Choose local files. Never paste passwords or raw tokens.");
        option(a, ICON_OPEN, "Developer token or .p8", *c->developer ? "Selected" : "Required", OPEN,
               API_DEVELOPER);
        option(a, ICON_USER, "Team ID", *c->team ? c->team : "For .p8", OPEN, API_TEAM);
        option(a, ICON_LINK, "Key ID", *c->key_id ? c->key_id : "For .p8", OPEN, API_KEY);
        option(a, ICON_OPEN, "Music User Token file", *c->user_token ? "Selected" : "Optional", OPEN,
               API_USER);
        button(a, ICON_CLOSE, "Clear form", API_CLEAR, 0);
        if (*c->developer) button(a, ICON_CHECK, "Review and connect", OPEN, API_CONFIRM);
        break;
    case API_CONFIRM:
        COPY(c->title, "Save API credentials?");
        COPY(c->hint, "After Apple validates, replaces the saved keyring entry.");
        option(a, ICON_GLOBE, "Access", *c->user_token ? "Catalog and library" : "Catalog only",
               TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Go back", OPEN, API_SETUP);
        button(a, ICON_CHECK, "Verify, save and connect", API_CONNECT, 0);
        break;
    case API_USER:
    case API_DEVELOPER:
        text_entry(a, type == API_USER ? "Music User Token file" : "Developer token or .p8",
                   "Absolute path to a private file you own");
        break;
    case API_TEAM:
    case API_KEY:
        text_entry(a, type == API_TEAM ? "Apple Team ID" : "MusicKit Key ID",
                   "10 uppercase letters or digits");
        break;
    case CIDER_PATH:
        text_entry(a, "Import Cider plugin", "Path to a plugin folder, ZIP or bundled JavaScript");
        break;
    case CIDER_COMMANDS: {
        COPY(c->title, "Cider plugins");
        panel_menu(a, type);
        pack_options(a, cider_pack(a), 12000, NULL);
        break;
    }
    case REHEARSAL:
        COPY(c->title, "Plugins");
        cmd(a, ICON_LINK, CMD_CIDER);
        for (int i = 0; i < plugins_count(a); i++)
            pack_options(a, plugins_get(a, i), i * 12, NULL);
        break;
    case LYRIC_TIMELINE:
        COPY(c->title, "Edit timestamps");
        c->cursor = -1;
        lyric_timeline_open(a);
        break;
    case LYRIC_FIND:
        lyric_find_open(a);
        break;
    case LYRIC_TRANSLATE:
        COPY(c->title, "Translate lyrics");
        c->lyric_generation = lyrics_generation(a);
        c->lyric_song = a->play_count;
        if (a->translating) {
            COPY(c->hint, "Local Ollama is translating this song. You can keep listening.");
            button(a, ICON_CLOSE, "Cancel translation", TRANSLATE_TO, -1);
            button(a, ICON_MUSIC, "Show synced lyrics", OPEN, WORDS);
        } else if (c->lyric_generation) {
            COPY(c->hint, "Sends lyric lines to local Ollama for this song only.");
            if (translated_current(a))
                option(a, ICON_LEFT, "Restore original lyrics", a->translated.language, TRANSLATE_TO, -2);
            for (int i = 0; translation_language(i); ++i)
                button(a, ICON_GLOBE, translation_language(i), TRANSLATE_TO, i);
        } else button(a, ICON_MUSIC, "Load lyrics to translate this song", TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Back", OPEN, LYRIC_MENU);
        break;
    case LYRIC_MENU:
        COPY(c->title, "Synced lyrics");
        option(a, ICON_SEARCH, "Find in lyrics", "Ctrl+F", OPEN, LYRIC_FIND);
        if (lyrics_count(a)) {
            option(a, ICON_GLOBE, "Translate lyrics", a->translating ? "Translating…" :
                   translated_current(a) ? a->translated.language : "Local Ollama", OPEN, LYRIC_TRANSLATE);
            button(a, ICON_TIMER, "Edit timestamps", OPEN, LYRIC_TIMELINE);
            button(a, ICON_MUSIC, "Show synced lyrics", OPEN, WORDS);
        }
        button(a, ICON_OPEN, "Load LRC file", OPEN, LYRIC_LOAD);
        if (!a->offline) button(a, ICON_GLOBE, "Find timed lyrics on LRCLIB", OPEN, LYRIC_CONFIRM);
        button(a, ICON_RELOAD, "Reload lyrics", APPLY_PREF, PR_RELOAD_LYRICS);
        if (lyrics_count(a)) {
            button(a, ICON_MUSIC, "Immersive lyrics", OPEN, IMMERSIVE);
            button(a, ICON_LEFT, "All lyrics 100 ms earlier", LYRIC_OFFSET, -100);
            button(a, ICON_RIGHT, "All lyrics 100 ms later", LYRIC_OFFSET, 100);
            if (lyrics_current(a) >= 0) {
                button(a, ICON_SETTINGS, "Edit current line", LYRIC_CHANGE, 0);
                button(a, ICON_TIMER, "Move current line to playhead", LYRIC_TIME, 0);
            }
        }
        button(a, ICON_PLUS, "Time a new line", OPEN, LYRIC_ADD);
        button(a, ICON_DOWNLOAD, "Save LRC as…", OPEN, LYRIC_SAVE);
        if (lyrics_count(a)) {
            button(a, ICON_LIST, "Save community variation", LYRIC_VAR_SAVE, 0);
            if (!a->offline)
                button(a, ICON_GLOBE, "Publish to LRCLIB…", OPEN, LYRIC_PUBLISH_CONFIRM);
        }
        break;
    case LYRIC_CONFIRM:
        COPY(c->title, "Look up timed lyrics?");
        COPY(c->hint, "Sends title, artist, album and duration to LRCLIB.");
        button(a, ICON_LEFT, "Cancel", OPEN, LYRIC_MENU);
        button(a, ICON_GLOBE, "Search LRCLIB for the current song", LYRIC_NET, 0);
        break;
    case LYRIC_EDIT:
        text_entry(a, "Edit line", "Enter lyrics");
        COPY(c->input, lyrics_text(a, c->edit_line));
        break;
    case LYRIC_LOAD:
        text_entry(a, "Load timed lyrics", "Absolute path to an .lrc or .ttml file");
        break;
    case SETTINGS_EXPORT: {
        text_entry(a, "Export settings", "New .json file path");
        const char *home = getenv("HOME");
        if (home && *home == '/' && strlen(home) < PATH_MAX - 64)
            snprintf(c->input, sizeof c->input, "%s/pear-music-settings.json", home);
        break;
    }
    case SETTINGS_IMPORT:
        text_entry(a, "Import settings", "Absolute path to a Pear settings export");
        break;
    case LYRIC_ADD:
        text_entry(a, "Time a line", "Press Enter at the start of this line");
        break;
    case LYRIC_SAVE:
        c->lyric_song = a->play_count;
        text_entry(a, "Save lyrics", "Absolute path to a new .lrc file");
        break;
    case WORDS:
        COPY(c->title, "Synced lyrics");
        if (translated_current(a))
            snprintf(c->hint, sizeof c->hint, "%s · Local Ollama     Ctrl+F to search", a->translated.language);
        else COPY(c->hint, "Ctrl+F to find in lyrics");
        break;
    case SONG_DETAILS:
    case SONG_CREDITS:
        songinfo_menu(a);
        break;
    case INFO:
        COPY(c->title, c->target.name);
        option(a, ICON_USER, "Artist", c->target.artist, TEXT_ONLY, 0);
        option(a, ICON_MUSIC, "Source",
               a->local.lossless && !strcmp(a->current.id, c->target.id) ? a->local.flac_info
               : c->target.path                                          ? "Local file"
               : c->target.video                                         ? "Music video"
                                                                         : "Apple Music",
               TEXT_ONLY, 0);
        if (c->target.duration > 0) {
            snprintf(detail, sizeof detail, "%d:%02d", c->target.duration / 60, c->target.duration % 60);
            option(a, ICON_TIMER, "Length", detail, TEXT_ONLY, 0);
        }
        if (song_id(c->target.id) && !c->target.video) {
            option(a, ICON_LIST, "Album", c->target.album[0] ? c->target.album : "Single", TEXT_ONLY, 0);
            option(a, ICON_LINK, "Apple Music ID", c->target.id, TEXT_ONLY, 0);
            button(a, ICON_LINK, "Copy Apple Music link", COPY_APPLE_LINK, 0);
            button(a, ICON_MUSIC, "Go to album", GO_ALBUM, 0);
            button(a, ICON_USER, "Go to artist", GO_ARTIST, 0);
            button(a, ICON_RADIO, "Start station from song", CREATE_STATION, 0);
            button(a, ICON_SOUND, "Check available catalog formats", ASK_FORMATS, 0);
        }
        option(a, ICON_SOUND, "Auto Mix", a->local.automix.enabled ? "On" : "Off", EXEC, CMD_MIX);
        option(a, ICON_SOUND, "Audio studio", a->studio ? studio_status(a) : "Off", EXEC, CMD_STUDIO);
        break;
    case WELCOME: {
        // The first-run guide: the few choices worth making before listening.
        COPY(c->title, "Welcome to Pear");
        COPY(c->hint, "Set up the basics. Everything here is also in Preferences.");
        option(a, ICON_USER, "Apple Music account", "", APPLY_PREF, PR_SIGN_IN);
        welcome_account(a);
        option(a, ICON_OPEN, "Music folder", *c->source_dir ? c->source_dir : "Choose", OPEN, SOURCE_SETTINGS);
        option(a, ICON_HEART, "Accent color", "Choose", OPEN, ACCENT);
        option(a, ICON_LIST, "Sidebar", c->view.compact_side ? "Compact" : "Full", APPLY_PREF, PR_COMPACT_SIDE);
        option(a, ICON_MUSIC, "Find lyrics online", c->view.no_auto_lyrics ? "Off" : "On", APPLY_PREF,
               PR_AUTO_LYRICS);
        option(a, ICON_SETTINGS, "Drawing", c->view.legacy ? "Legacy, without the GPU" : "GPU", APPLY_PREF,
               PR_LEGACY);
        option(a, ICON_RELOAD, "Settings from another Pear", "Import", OPEN, SETTINGS_IMPORT);
        option(a, ICON_COMMAND, "All commands", keys_label(&c->keys, CMD_COMMANDS), OPEN, PALETTE);
        button(a, ICON_RIGHT, "Start listening", GO, DISCOVER);
        break;
    }
    case START_PICK:
        COPY(c->title, "Open at startup");
        COPY(c->hint, "The page Pear shows when it opens.");
        for (int i = 0; i < START_COUNT; i++)
            option(a, i == c->view.start_page ? ICON_CHECK : ICON_COMPASS, start_names[i],
                   i == c->view.start_page ? "Selected" : "", APPLY_PREF, PR_START + i);
        break;
    case SIDEBAR_ITEMS: {
        COPY(c->title, "Sidebar items");
        COPY(c->hint, "Choose what the sidebar lists. All destinations remain in Index.");
        static const char *const places[] = {"Home",          "New",            "Radio",   "Videos",
                                             "Apple Library", "Pear favorites", "History", "Downloads"};
        for (int i = 0; i < 8; i++)
            option(a, c->view.hidden_places >> i & 1 ? ICON_PLUS : ICON_CHECK, places[i],
                   c->view.hidden_places >> i & 1 ? "Hidden" : "Shown", APPLY_PREF, PR_PLACE + i);
        break;
    }
    case BROWSER_OPTIONS: {
        COPY(c->title, a->browser.selected);
        int *songs = a->tabs[LIBRARY].work + a->tabs[LIBRARY].capacity;
        int n = browser_indices(a, songs, false);
        if (!browser_page(a) || !n) break;
        c->row = songs[0];
        c->target = a->tabs[LIBRARY].songs[c->row];
        if (!strcmp(a->library_route, "artists") && !a->offline && song_id(c->target.id))
            button(a, ICON_USER, "Go to artist", GO_ARTIST, 0);
        batch_choices(a, n, true);
        break;
    }
    case ARTIST_ALBUMS:
        COPY(c->title, *a->catalog_artist ? a->catalog_artist : "Albums");
        for (int i = 0; i < a->catalog_albums_n; i++)
            option(a, ICON_MUSIC, a->catalog_albums[i].name, a->catalog_albums[i].artist, OPEN_ALBUM, i);
        break;
    case FILE_MENU:
        COPY(c->title, "Downloads");
        button(a, ICON_OPEN, "Local music", GO, FILES);
        button(a, ICON_SETTINGS, "Music sources", OPEN, SOURCE_SETTINGS);
        button(a, ICON_LINK, "Save a direct audio link as FLAC", OPEN, FILE_URL);
        button(a, ICON_DOWNLOAD, "Save the original audio file", OPEN, ORIGINAL_URL);
        cmd(a, ICON_MUSIC, CMD_ATMOS);
        button(a, ICON_CLOSE, "Cancel current download", CANCEL_FILE, 0);
        break;
    case ORIGINAL_URL:
        text_entry(a, "Save original", "Direct HTTPS link to unprotected audio");
        break;
    case FILE_URL:
        text_entry(a, "Save as FLAC", "Direct HTTPS link to unprotected audio");
        break;
    default:
        panel_menu(a, type);
        break;
    }
}

static int by_title(const void *left, const void *right) {
    const struct song *a = left, *b = right;
    return strcasecmp(a->name, b->name);
}
static void smart(struct app *a, int kind) {
    struct list *l = &a->tabs[SMART], *h = &a->tabs[HISTORY], *f = &a->tabs[FAVORITES];
    l->n = l->first = l->selected = 0;
    for (int i = 0; i < h->n; i++) {
        const struct song *s = &h->songs[i];
        if (kind == 1) {
            int j = 0;
            while (j < f->n && (!*s->id || strcmp(f->songs[j].id, s->id)))
                j++;
            if (j == f->n) continue;
        }
        if (kind == 2 && (s->duration <= 0 || s->duration >= 180)) continue;
        l->songs[l->n++] = *s;
    }
    if (kind == 3) qsort(l->songs, l->n, sizeof(*l->songs), by_title);
    navigate(a, SMART);
}
static void formats(void *data, json_t *page) {
    struct app *a = data;
    json_t *song = json_array_get(json_object_get(page, "data"), 0);
    json_t *values = json_object_get(json_object_get(song, "attributes"), "audioVariants");
    if (!json_array_size(values)) {
        show(a, "No catalog formats available");
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < json_array_size(values); i++) {
        const char *v = json_string_value(json_array_get(values, i));
        if (!v) continue;
        int z = snprintf(a->status + n, sizeof a->status - n, "%s%s", n ? "  ·  " : "Catalog offers ", v);
        if (z < 0 || (size_t)z >= sizeof a->status - n) break;
        n += z;
    }
    a->dirty = true;
}
static void submit(struct app *a, enum sheet sheet) {
    struct controls *c = a->controls;
    const char *s = c->input;
    if (!*s && sheet != RPC_TOKEN_EDIT) {
        show(a, "Enter a value first");
        return;
    }
    switch (sheet) {
    case REPLAY_GOAL_MINUTES:
    case REPLAY_SAVE_PATH:
        replay_submit(a, sheet, s);
        break;
    case PREF_NAME:
    case PREF_EXPORT:
    case PREF_IMPORT:
        preferences_submit(a, sheet, s);
        break;
    case NEW_LIST:
        if (playlist_create(a, s)) {
            bool add = c->adding;
            c->adding = false;
            navigate(a, PLAYLISTS);
            if (add) playlist_add(a, &c->target);
        }
        break;
    case RULE_NAME:
    case RULE_ARTIST:
    case RULE_TEXT:
        if (strlen(s) >=
            (sheet == RULE_ARTIST ? sizeof c->draft_rule.artist : sizeof c->draft_rule.text)) {
            show(a, "Filter text is too long");
            break;
        }
        if (sheet == RULE_NAME) COPY(c->draft_rule.name, s);
        if (sheet == RULE_ARTIST) COPY(c->draft_rule.artist, s);
        if (sheet == RULE_TEXT) COPY(c->draft_rule.text, s);
        open_menu(a, RULE_PANEL);
        break;
    case RULE_MIN:
    case RULE_MAX:
    case RULE_LIMIT: {
        long n = strtol(s, NULL, 10);
        if (strspn(s, "0123456789") != strlen(s) || n > 604800 ||
            (sheet == RULE_LIMIT && (n < 1 || n > LIST_MAX))) {
            show(a, "Choose a number in range");
            break;
        }
        if (sheet == RULE_MAX)
            c->draft_rule.max_seconds = n;
        else if (sheet == RULE_MIN)
            c->draft_rule.minimum = n;
        else
            c->draft_rule.limit = n;
        open_menu(a, RULE_PANEL);
        break;
    }
    case RENAME_LIST:
        playlist_rename(a, s);
        break;
    case SC_FILE:
        if (scrobble_import(a, c->service, s)) open_menu(a, SC_ACCOUNT);
        break;
    case SOURCE_MUSIC:
    case SOURCE_MANIFEST: {
        const char *dir = sheet == SOURCE_MUSIC ? s : c->source_dir;
        const char *manifest = sheet == SOURCE_MANIFEST ? s : c->source_manifest;
        if (download_sources(a, *dir ? dir : NULL, *manifest ? manifest : NULL)) {
            if (sheet == SOURCE_MUSIC)
                COPY(c->source_dir, s);
            else
                COPY(c->source_manifest, s);
            c->changed = true;
            open_menu(a, SOURCE_SETTINGS);
        }
        break;
    }
    case API_TEAM:
    case API_KEY:
        if (strlen(s) != 10 || strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 10) {
            show(a, "Use a ten-character Apple ID");
            break;
        }
        if (sheet == API_TEAM)
            COPY(c->team, s);
        else
            COPY(c->key_id, s);
        open_menu(a, API_SETUP);
        break;
    case API_DEVELOPER:
    case API_USER:
        if (*s != '/' || strlen(s) >= PATH_MAX) {
            show(a, "Enter the absolute file path only");
            break;
        }
        if (sheet == API_USER)
            COPY(c->user_token, s);
        else
            COPY(c->developer, s);
        open_menu(a, API_SETUP);
        break;
    case THEME_INPUT:
        if (!theme_custom(a, s)) show(a, "Enter a six-digit hex color");
        break;
    case LYRIC_EDIT:
        if (a->play_count == c->lyric_song)
            lyrics_edit(a, c->edit_line, s);
        else
            show(a, "Song changed. Select the line again.");
        break;
    case LYRIC_LOAD:
        lyrics_load(a, s);
        break;
    case SETTINGS_EXPORT:
        controls_export(a, s);
        break;
    case SETTINGS_IMPORT:
        controls_import(a, s);
        break;
    case RPC_TOKEN_EDIT:
        if (*s && (!rpc_token_valid(s) || strlen(s) < 24))
            show(a, "Use 24–127 printable ASCII characters without spaces");
        else
            show(a, rpc_set_token(a, s) ? "API token changed. Update your scripts." : "Could not save token");
        break;
    case PROXY_URL_EDIT:
        if (!pear_proxy_valid(s)) {
            show(a, "Use http://, https://, socks5:// or socks5h:// (no spaces)");
            break;
        }
        COPY(c->view.proxy_url, s);
        c->changed = true;
        show(a, *s ? "Proxy updated (loopback stays direct)" : "Proxy disabled (direct)");
        break;
    case DISCORD_CID_EDIT:
        if (*s && (strlen(s) < 15 || strlen(s) > 24 || strspn(s, "0123456789") != strlen(s))) {
            show(a, "Enter a numeric Discord Application ID or leave blank");
            break;
        }
        COPY(c->view.discord_client_id, s);
        c->changed = true;
        discord_update(a);
        show(a, *s ? "Custom Discord Client ID saved" : "Using default Discord Client ID");
        break;
    case ROOM_RELAY_EDIT:
        if (!room_relay_url_valid(s)) {
            show(a, "Use https:// or wss:// (or empty for local/LAN only)");
            break;
        }
        COPY(c->view.room_relay_url, s);
        room_set_relay_url(a, s);
        c->changed = true;
        show(a, *s ? "Listening room relay URL saved" : "Listening room set to local/LAN only");
        open_menu(a, ROOM_PANEL);
        break;
    case FM_ADD_STATION: {
        if (!a->fm) break;
        int imported = 0;
        if (*s == '{' || *s == '[') {
            if (fm_manifest_import(a->fm, s, strlen(s), &imported)) {
                fm_sync_radio_tab(a);
                show(a, "Imported custom FM station manifest");
                open_menu(a, FM_PANEL);
            } else
                show(a, "Invalid FM station manifest JSON");
        } else {
            const char *sep = strchr(s, '|');
            struct fm_station st = {0};
            if (sep && sep > s && sep[1]) {
                size_t nlen = (size_t)(sep - s);
                if (nlen >= sizeof st.name) nlen = sizeof st.name - 1;
                memcpy(st.name, s, nlen);
                st.name[nlen] = 0;
                COPY(st.stream_url, sep + 1);
            } else {
                COPY(st.name, "Custom FM Station");
                COPY(st.stream_url, s);
            }
            snprintf(st.id, sizeof st.id, "fm-user-%ld", (long)time(NULL));
            COPY(st.genre, "Custom");
            st.kind = strcasestr(st.stream_url, ".m3u8") ? FM_STREAM_HLS : FM_STREAM_ICECAST;
            st.custom = true;
            char err[128] = {0};
            if (fm_station_validate(&st, err, sizeof err) && fm_station_add(a->fm, &st)) {
                fm_sync_radio_tab(a);
                show(a, "Added custom FM station");
                open_menu(a, FM_PANEL);
            } else
                show(a, err[0] ? err : "Invalid FM station URL");
        }
        break;
    }
    case LYRIC_ADD:
        lyrics_add(a, s);
        break;
    case CUSTOM_COLOR: {
        if (*s == '#') s++;
        unsigned r, g, b;
        if (strlen(s) != 6 || strspn(s, "0123456789abcdefABCDEF") != 6 ||
            sscanf(s, "%2x%2x%2x", &r, &g, &b) != 3) {
            show(a, "Enter a six-digit hex color");
            break;
        }
        c->theme.original[0] = r | (g << 8) | (b << 16) | 0xff000000u;
        theme_apply(a);
        c->changed = true;
        break;
    }
    case STUDIO_WAVE:
        if (*s != '/' || strlen(s) >= sizeof c->draft_impulse) {
            show(a, "Enter an absolute stereo WAV path");
            break;
        }
        COPY(c->draft_impulse, s);
        memset(c->draft_bands, 0, sizeof c->draft_bands);
        open_menu(a, STUDIO);
        break;
    case MIX_IMPORT:
        if (mix_import(&c->draft, s)) {
            open_menu(a, AUTO_MIX);
            COPY(c->hint, "Imported Cider settings. Review before applying.");
        } else
            show(a, "Could not read these Auto Mix settings");
        break;
    case CAST_ADDRESS:
        if (strlen(s) >= sizeof c->address) {
            show(a, "Enter an IPv4 address and optional port");
            break;
        }
        COPY(c->address, s);
        open_menu(a, CAST_CONFIRM);
        break;
    case CAST_APP_ID:
        if (!*s) {
            cast_set_receiver(a, CAST_DEFAULT_APP_ID, CAST_NS_PEAR);
            show(a, "Reset Cast receiver to Default Media Receiver (CC1AD845)");
        } else if (cast_app_id_valid(s)) {
            const char *ns = !strcasecmp(s, CAST_CIDER_APP_ID) ? CAST_NS_CIDER : CAST_NS_PEAR;
            cast_set_receiver(a, s, ns);
            show(a, "Updated Cast receiver App ID");
        } else {
            show(a, "App ID must be 8 hexadecimal characters");
        }
        open_menu(a, CAST_PANEL);
        break;
    case AIRPLAY2_PIN:
        if (!airplay2_pair_finish(a, s)) show(a, "Could not submit AirPlay 2 PIN");
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AIRPLAY2_ADDRESS:
        airplay2_connect_address(a, s, airplay2_timing_pref(a));
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case CIDER_PATH:
        cider_load(a, s);
        break;
    case ORIGINAL_URL:
        download_start(a, DOWNLOAD_AUDIO, s);
        break;
    case ATMOS_PATH:
        download_start(a, c->decoder, s);
        break;
    case FILE_URL:
        download_start(a, DOWNLOAD_FLAC, s);
        break;
    default:
        break;
    }
    memset(c->input, 0, sizeof c->input);
}
static void run_mix(struct app *a) {
    struct list *l = &a->tabs[FILES];
    int i = l->selected;
    if (i < 0 || i + 1 >= l->n) {
        show(a, "Select a local song that has another song after it");
        return;
    }
    struct mix_options options = a->controls->draft;
    player_stop(a);
    if (local_mix(a, l->songs[i].path, l->songs[i + 1].path, options)) {
        a->current = l->songs[i];
        COPY(a->current.artist, "Auto Mix");
        a->have_song = true;
        a->pending = true;
        a->queue_index = -1;
        show(a, "Mixing two local tracks");
    }
}
static bool same_song(const struct song *s, const struct song *t) {
    return s->path == t->path && !strcmp(s->id, t->id) && s->video == t->video;
}
static void set_timer(struct app *a, int x) {
    struct controls *c = a->controls;
    if (c->sleep) ring_unwatch(a->ring, SLEEP_END);
    c->sleep = 0;
    if (!x)
        show(a, "Sleep timer off");
    else if (ring_timeout(a->ring, (unsigned)x * 60000, SLEEP_END, false)) {
        c->sleep = x;
        show(a, "Sleep timer set");
    } else
        show(a, "Could not set sleep timer");
}
static void run_plugin(struct app *a, int x) {
    const struct plugin_pack *pack = x >= 12000 ? cider_pack(a) : plugins_get(a, x / 12);
    if (!pack || !pack->enabled || x % 12 >= pack->count) return;
    const struct plugin_item *item = &pack->commands[x % 12];
    const char *op = item->action;
    if (!strcmp(op, "toggle") || (!strcmp(op, "play") && !a->playing) ||
        (!strcmp(op, "pause") && a->playing))
        player_action(a, PLAY, 0);
    else if (!strcmp(op, "next"))
        player_action(a, NEXT, 0);
    else if (!strcmp(op, "prev"))
        player_action(a, PREV, 0);
    else if (!strcmp(op, "copy"))
        show(a, plugin_copy(a, item) ? "Copied to clipboard" : "Choose a song to copy");
    else if (!strcmp(op, "mark"))
        command(a, CMD_PLUGIN_REHEARSAL_0);
    else if (!strcmp(op, "loop"))
        command(a, CMD_PLUGIN_REHEARSAL_1);
    else if (!strcmp(op, "clear"))
        command(a, CMD_PLUGIN_REHEARSAL_2);
    else if (!strcmp(op, "sleep"))
        set_timer(a, (int)item->value);
    else if (!strcmp(op, "speed")) {
        a->speed = item->value;
        local_control(a, "speed", a->speed);
        firefox_control(a->ff, "speed", a->speed);
    } else if (!strcmp(op, "seek") && a->duration > 0)
        player_action(a, SEEK, (a->position + item->value) / a->duration);
    else if (!strcmp(op, "album") || !strcmp(op, "artist")) {
        const char *q = !strcmp(op, "album") ? a->current.album : a->current.artist;
        if (!a->have_song || !*q) {
            show(a, "No matching metadata");
            return;
        }
        COPY(a->query, q);
        navigate(a, SEARCH);
        a->typing = false;
        refresh(a);
    }
}
void choose(struct app *a, int i) {
    struct controls *c = a->controls;
    if (i < 0 || i >= c->count) return;
    const struct choice item = c->items[i];
    enum sheet origin = c->sheet;
    int x = item.argument;
    if (item.op == OPEN && x == LYRIC_FIND) {
        open_menu(a, LYRIC_FIND); // remember which lyrics view to return to
        return;
    }
    if (origin == LYRIC_FIND && item.op != OPEN) {
        if (lyric_find_choose(a, i))
            open_menu(a, c->lyric_return == LYRIC_MENU ? HIDDEN : c->lyric_return);
        return;
    }
    if (item.op == TEXT_ONLY) return;
    if (item.op == SUBMIT && (origin == CLOUD_LIST || origin == CLOUD_RENAME_LIST)) {
        if (cloud_submit(a, origin))
            close_menu(a);
        else {
            COPY(c->items[i].detail, a->status);
            a->dirty = true;
        }
        return;
    }
    // Keep the path editable on a validation error. The write completes
    // asynchronously, with its result shown back in the timestamp editor.
    if (origin == LYRIC_SAVE && item.op == SUBMIT) {
        if (a->play_count != c->lyric_song)
            show(a, "The song changed. Choose lyrics to save again.");
        else if (lyrics_save(a, c->input)) {
            open_menu(a, LYRIC_TIMELINE);
            COPY(c->hint, a->status);
            return;
        }
        COPY(c->items[i].title, a->status);
        return;
    }
    close_menu(a);
    switch (item.op) {
    case APPLY_PREF:
        preferences_action(a, x);
        // The guide stays open while its choices change.
        if ((origin == WELCOME || origin == SIDEBAR_ITEMS || origin == START_PICK) && c->sheet == HIDDEN)
            open_menu(a, origin);
        break;
    case WIDGET_TOGGLE:
        if ((unsigned)x >= W_COUNT) break;
        c->view.hidden_widgets ^= 1u << x;
        c->changed = true;
        open_menu(a, WIDGET_EDIT);
        move_choice(a, x);
        break;
    case PICK_SCREEN:
        screen_select(a, x);
        break;
    case OPEN:
        open_menu(a, x);
        break;
    case OPEN_DESTINATION:
        open_destination(a, x);
        break;
    case EXEC:
        command(a, x);
        break;
    case REPLAY_CHOICE:
        replay_choose(a, x);
        break;
    case GO:
        navigate(a, x);
        break;
    case GO_ALBUM:
    case GO_ARTIST:
        catalog_show(a, c->target.id, item.op == GO_ALBUM ? CATALOG_ALBUM_OF : CATALOG_ARTIST_OF);
        break;
    case OPEN_ALBUM:
        if (x >= 0 && x < a->catalog_albums_n) catalog_show(a, a->catalog_albums[x].id, CATALOG_ALBUM_ID);
        break;
    case PICK_LIST:
        collection(a, x);
        break;
    case QUEUE_BATCH:
    case QUEUE_BATCH_LATER:
    case QUEUE_OP:
    case REMOVE_TRACK: {
        struct list *l = &a->tabs[a->page];
        if (c->row < 0 || c->row >= l->n || !same_song(&l->songs[c->row], &c->target)) {
            show(a, "Track list changed. Choose the song again.");
            break;
        }
        if (item.op == QUEUE_BATCH || item.op == QUEUE_BATCH_LATER) {
            int *rows = a->tabs[LIBRARY].work + a->tabs[LIBRARY].capacity;
            int n = origin == BROWSER_OPTIONS ? browser_indices(a, rows, false) : l->n;
            enum action where = item.op == QUEUE_BATCH_LATER ? ENQUEUE : x > 0 ? PLAY_NEXT : PLAY_AFTER;
            if (n != abs(x) || c->batch_page != a->page || c->batch_revision != l->revision ||
                c->batch_epoch != a->snapshot_epoch || batch_loading(a))
                show(a, "Track list changed. Choose the list again.");
            else if (!queue_batch(a, where))
                show(a, "The list did not fit. The queue is unchanged.");
        } else if (item.op == QUEUE_OP)
            player_action(a, x, c->row);
        else
            playlist_remove(a, c->row);
        break;
    }
    case ADD_TO_LIST:
        if (playlist_select(a, x)) {
            if (origin == ADD_LIST)
                playlist_add(a, &c->target);
            else
                navigate(a, PLAYLISTS);
        }
        break;
    case DELETE:
        playlist_delete(a);
        break;
    case SAVE_SONG:
        show(a, firefox_save(a->ff, c->target.id, c->target.video) ? "Saving to library…"
                                                                   : "Unable to save to Apple Music");
        break;
    case FAVORITE_SONG:
        heart(a, &c->target);
        break;
    case ASK_FORMATS:
        show(a, firefox_variants(a->ff, c->target.id, formats, a) ? "Checking catalog…"
                                                                  : "Catalog formats unavailable");
        break;
    case PICK_REGION:
        COPY(a->market, markets[x].code);
        c->changed = true;
        a->tabs[TOP].n = a->tabs[SEARCH].n = a->tabs[VIDEOS].n = a->tabs[DISCOVER].n = 0;
        if (a->page != SEARCH && a->page != VIDEOS) a->page = TOP;
        refresh(a);
        break;
    case PICK_SPEED:
        a->speed = playback_rates[x];
        c->changed = true;
        local_control(a, "speed", a->speed);
        firefox_control(a->ff, "speed", a->speed);
        break;
    case RULE_CHOOSE:
        c->rule_index = x;
        c->draft_rule = x < 0 ? smart_default() : c->smart.rules[x];
        open_menu(a, RULE_PANEL);
        break;
    case RULE_SAVE:
        if (!smart_put(&c->smart, c->rule_index, &c->draft_rule)) {
            open_menu(a, RULE_PANEL);
            COPY(c->hint, "Check the name, filters and playlist limit.");
            break;
        }
        c->changed = true;
        open_menu(a, SMART_LISTS);
        break;
    case RULE_APPLY:
        smart_apply(&c->smart, a, &c->draft_rule);
        navigate(a, SMART);
        break;
    case RULE_SOURCE:
        c->draft_rule.source = (c->draft_rule.source + 1) % 3;
        open_menu(a, RULE_PANEL);
        break;
    case RULE_ORDER:
        c->draft_rule.order = (c->draft_rule.order + 1) % 3;
        open_menu(a, RULE_PANEL);
        break;
    case RULE_CLEAR:
        c->draft_rule.text[0] = c->draft_rule.artist[0] = 0;
        c->draft_rule.minimum = c->draft_rule.max_seconds = 0;
        open_menu(a, RULE_PANEL);
        break;
    case RULE_REMOVE:
        if (smart_delete(&c->smart, c->rule_index)) c->changed = true;
        open_menu(a, SMART_LISTS);
        break;
    case THEME_SELECT:
        theme_choice(a, x);
        break;
    case KEY_RESET:
        keys_load(&c->keys, NULL);
        c->changed = true;
        open_menu(a, KEY_PANEL);
        break;
    case KEY_CHOOSE:
        c->shortcut = x;
        open_menu(a, KEY_CAPTURE);
        break;
    case KEY_DEFAULT: {
        bool inline_edit = c->view.shortcut_here;
        c->view.shortcut_here = false;
        int r = keys_reset(&c->keys, x);
        if (r == KEYS_SET) {
            c->changed = true;
            if (!inline_edit) {
                open_menu(a, KEY_PANEL);
                move_choice(a, x);
            }
        } else
            show(a, "Default shortcut is already assigned.");
        break;
    }
    case LYRIC_NET:
        lyrics_lookup(a, fetch);
        break;
    case LYRIC_OFFSET:
        if (lyrics_shift(a, x)) open_menu(a, LYRIC_MENU);
        break;
    case LYRIC_CHANGE:
        c->edit_line = lyrics_current(a);
        c->lyric_song = a->play_count;
        if (c->edit_line >= 0 && strlen(lyrics_text(a, c->edit_line)) < sizeof c->input)
            open_menu(a, LYRIC_EDIT);
        break;
    case TRANSLATE_TO:
        if (x == -1) {
            translation_cancel(a);
            show(a, "Translation cancelled");
            open_menu(a, c->view.lyrics ? HIDDEN : WORDS);
        } else if (c->lyric_song != a->play_count || c->lyric_generation != lyrics_generation(a)) {
            open_menu(a, LYRIC_MENU);
            COPY(c->hint, "The song or its lyrics changed. Choose again.");
        } else if (x == -2) {
            translation_clear(a);
            open_menu(a, c->view.lyrics ? HIDDEN : WORDS);
        } else if (translation_start(a, x)) {
            open_menu(a, LYRIC_TRANSLATE);
        } else {
            open_menu(a, LYRIC_TRANSLATE);
            COPY(c->hint, "Could not start translation. Check your local Ollama settings.");
        }
        break;
    case LYRIC_TIME:
        lyrics_retime(a, lyrics_current(a), a->position);
        break;
    case PICK_EQ:
        a->equalizer = x;
        c->changed = true;
        local_control(a, "eq", x);
        if (a->remote) {
            show(a, "Equalizer applies to local files");
        }
        break;
    case PICK_COLOR:
        c->theme.original[0] = (uint32_t)x;
        theme_apply(a);
        c->changed = true;
        break;
    case API_CLEAR:
    case API_CONNECT:
        if (item.op == API_CONNECT) apple_api_import(a, c->developer, c->team, c->key_id, c->user_token);
        memset(c->developer, 0, sizeof c->developer);
        memset(c->user_token, 0, sizeof c->user_token);
        memset(c->key_id, 0, sizeof c->key_id);
        memset(c->team, 0, sizeof c->team);
        open_menu(a, item.op == API_CLEAR ? API_SETUP : API_PANEL);
        break;
    case SET_API:
        apple_api_toggle(a);
        open_menu(a, API_PANEL);
        break;
    case SET_SLEEP:
        set_timer(a, x);
        break;
    case PICK_LOOK:
        a->glass = x;
        c->changed = true;
        break;
    case ROUNDNESS:
        a->roundness = (a->roundness + 10) % 110;
        c->changed = true;
        open_menu(a, GLASS_STYLES);
        break;
    case TINT:
        a->tint = (a->tint + 10) % 110;
        c->changed = true;
        open_menu(a, GLASS_STYLES);
        break;
    case PICK_LEVEL:
        a->intensity = x;
        c->changed = true;
        break;
    case ATMOS_START:
        c->decoder = x;
        open_menu(a, ATMOS_PATH);
        break;
    case PLAY_FLAC:
        download_lossless(a, &c->target, player_flac);
        break;
    case DOWNLOAD_TRACK:
        download_song(a, &c->target);
        break;
    case TOGGLE_AIRPLAY:
        output_discover(a, !output_discovering(a));
        open_menu(a, AUDIO_OUTPUTS);
        break;
    case PICK_OUTPUT:
        output_select(a, x, firefox_pid(a->ff));
        break;
    case PLUGIN_ACTION:
        run_plugin(a, x);
        break;
    case SOURCES_CLEAR:
        if (download_sources(a, NULL, NULL)) {
            c->source_dir[0] = c->source_manifest[0] = 0;
            c->changed = true;
        }
        open_menu(a, SOURCE_SETTINGS);
        break;
    case SC_CHOOSE:
        c->service = x;
        open_menu(a, SC_ACCOUNT);
        break;
    case SC_HISTORY:
    case SC_NOW:
        scrobble_set(a, x, scrobble_history(a, x) ^ (item.op == SC_HISTORY),
                     scrobble_live(a, x) ^ (item.op == SC_NOW));
        open_menu(a, SC_ACCOUNT);
        break;
    case SET_SCROBBLE:
        scrobble_toggle(a, x);
        open_menu(a, SC_ACCOUNT);
        break;
    case TOGGLE_ROOM:
        if (room_active(a))
            room_stop(a);
        else if (!room_start(a)) {
            show(a, "Could not open a listening room");
            break;
        }
        open_menu(a, ROOM_PANEL);
        break;
    case GUEST_CONTROL:
        room_enable_controls(a, !room_controls(a));
        open_menu(a, ROOM_PANEL);
        break;
    case VERIFY_REQUEST:
        room_verify(a, x, fetch);
        open_menu(a, ROOM_PANEL);
        break;
    case ACCEPT_REQUEST:
        room_approve(a, x, queue_request);
        open_menu(a, ROOM_PANEL);
        break;
    case DECLINE_REQUEST:
        room_reject(a, x);
        open_menu(a, ROOM_PANEL);
        break;
    case COPY_ROOM:
        show(a, clipboard_copy(a, room_url(a)) ? "Invitation copied" : "Invitation unavailable");
        break;
    case RUN_MIX:
        run_mix(a);
        break;
    case SET_GLASS:
        a->glass = (a->glass + 1) % 3;
        c->changed = true;
        open_menu(a, SETTINGS);
        break;
    case SET_RPC:
        a->presence = !a->presence;
        c->changed = true;
        discord_update(a);
        open_menu(a, SETTINGS);
        break;
    case LOAD_SMART:
        smart(a, x);
        break;
    case CONVERT_LOCAL:
        download_start(a, DOWNLOAD_FLAC, c->target.path);
        break;
    case CANCEL_FILE:
        download_cancel(a);
        break;
    case SUBMIT:
        submit(a, origin);
        break;
    default:
        panel_choose(a, &item, origin, i);
        break;
    }
}
void move_choice(struct app *a, int by) {
    struct controls *c = a->controls;
    if (!c->count) return;
    c->cursor += by;
    if (c->cursor < 0) c->cursor = 0;
    if (c->cursor >= c->count) c->cursor = c->count - 1;
    if (c->top > c->cursor) c->top = c->cursor;
    if (c->shown > 0 && c->cursor >= c->top + c->shown) c->top = c->cursor - c->shown + 1;
    a->dirty = true;
}
static void paste_text(struct app *a, const char *value) {
    struct controls *c = a->controls;
    if (!value || c->paste_page != a->page || c->paste_sheet != c->sheet) return;
    if (c->editing || a->typing) {
        char *dst = c->editing ? c->input : a->query;
        size_t cap = c->editing ? sizeof c->input : sizeof a->query;
        size_t used = strlen(dst), n = strcspn(value, "\r\n");
        if (n >= cap - used) {
            show(a, "Pasted text is too long");
            return;
        }
        memcpy(dst + used, value, n);
        dst[used + n] = 0;
        if (c->sheet == PALETTE) fill_commands(a);
        if (c->sheet == LYRIC_FIND) lyric_find_fill(a, 0);
        if (c->sheet == CLOUD_LIST || c->sheet == CLOUD_RENAME_LIST) c->items[0].detail[0] = 0;
        a->dirty = true;
    }
}
bool menu_key(struct app *a, xkb_keysym_t key, unsigned mods, const char *utf8) {
    struct controls *c = a->controls;
    bool find = mods == 1 && xkb_keysym_to_lower(key) == XKB_KEY_f;
    if (find && (c->sheet == LYRIC_MENU || c->sheet == WORDS || c->sheet == IMMERSIVE)) {
        open_menu(a, LYRIC_FIND);
        return true;
    }
    if (c->sheet == LYRIC_FIND && key == XKB_KEY_Escape) {
        open_menu(a, c->lyric_return);
        return true;
    }
    if (c->sheet == LYRIC_TIMELINE && lyric_timeline_key(a, key, mods)) return true;
    if (c->sheet == SCREEN_HERE) {
        screen_key(a, key);
        return true;
    }
    if (c->sheet == KEY_CAPTURE) {
        int result = keys_assign(&c->keys, c->shortcut, key, mods);
        if (result == KEYS_SET || result == KEYS_CANCEL) {
            c->changed |= result == KEYS_SET;
            if (c->view.shortcut_here) {
                c->view.shortcut_here = false;
                close_menu(a);
            } else {
                open_menu(a, KEY_PANEL);
                move_choice(a, c->shortcut);
            }
        } else if (result >= 0)
            snprintf(c->hint, sizeof c->hint, "Already assigned to %s", shortcuts[result].name);
        else if (result != KEYS_WAIT)
            COPY(c->hint, "Choose another shortcut. Esc cancels.");
        a->dirty = true;
        return true;
    }
    if (mods == 1 && xkb_keysym_to_lower(key) == XKB_KEY_v && (c->editing || a->typing)) {
        if ((c->sheet == MIX_IMPORT ? plugin_paste_json : plugin_paste)(a, paste_text)) {
            c->paste_sheet = c->sheet;
            c->paste_page = a->page;
        } else
            show(a, "Clipboard text unavailable");
        return true;
    }
    if (c->sheet != HIDDEN) {
        if (key == XKB_KEY_Escape) {
            if (c->sheet == CLOUD_CONFIRM) c->cloud_count = 0;
            close_menu(a);
        } else if (c->sheet == MUSIC_INDEX && (key == XKB_KEY_Left || key == XKB_KEY_Right)) {
            const int starts[] = {0, CIDER_NAV_RECENTLY_ADDED, CIDER_NAV_CREATE_PL, c->count};
            int column = c->cursor >= starts[2] ? 2 : c->cursor >= starts[1] ? 1 : 0;
            int next = column + (key == XKB_KEY_Right ? 1 : -1);
            if (next >= 0 && next < CIDER_NAV_SECTION_COUNT) {
                int target = starts[next] + c->cursor - starts[column];
                if (target >= starts[next + 1]) target = starts[next + 1] - 1;
                move_choice(a, target - c->cursor);
            }
        } else if (key == XKB_KEY_Down || key == XKB_KEY_Up)
            move_choice(a, key == XKB_KEY_Down ? 1 : -1);
        else if ((key == XKB_KEY_Left || key == XKB_KEY_Right) && sing_nudge(a, key == XKB_KEY_Right ? 5 : -5))
            a->dirty = true;
        else if (key == XKB_KEY_Return || key == XKB_KEY_KP_Enter)
            choose(a, c->cursor);
        else if (c->editing) {
            size_t len = strlen(c->input);
            if (key == XKB_KEY_BackSpace && len) {
                while (len && ((unsigned char)c->input[--len] & 192) == 128) {
                }
                c->input[len] = 0;
            } else if (!(mods & 5) && utf8 && (unsigned char)*utf8 >= 32 &&
                       len + strlen(utf8) < sizeof c->input)
                strcpy(c->input + len, utf8);
            if (c->sheet == PALETTE) fill_commands(a);
            if (c->sheet == LYRIC_FIND && (key == XKB_KEY_BackSpace || c->input[len]))
                lyric_find_fill(a, 0);
            if (c->sheet == CLOUD_LIST || c->sheet == CLOUD_RENAME_LIST) c->items[0].detail[0] = 0;
        }
        return true;
    }
    if (a->page == PREFS_PAGE && preferences_key(a, key, mods, utf8)) return true;
    int id = keys_match(&c->keys, key, mods, a->typing);
    if (id >= 0 && available(a, id)) {
        command(a, id);
        return true;
    }
    // Give custom shortcuts priority outside a sheet. Match words_shown()
    // so an enabled column hidden by the window size doesn't take Ctrl+F.
    if (find && c->view.lyrics && !a->typing && !a->mini && !a->browser.editing && !c->view.filtering &&
        (!c->view.hide_empty || (a->have_song && lyrics_count(a))) && a->scale &&
        ui_coord(a, a->width / a->scale) >= 800 && ui_coord(a, a->height / a->scale) >= 560) {
        open_menu(a, LYRIC_FIND);
        return true;
    }
    return false;
}
void controls_update(struct app *a) {
    struct controls *c = a->controls;
    if (c->sheet == WELCOME && a->dirty) welcome_account(a);
    if (c->sheet != CLOUD_LIST && c->cloud_count &&
        (a->page != LIBRARY || a->library_kind != EDITABLE_ROWS ||
         a->library_generation != c->cloud_generation || a->snapshot_epoch != c->cloud_epoch))
        c->cloud_count = 0;
    if (!a->guest) {
        if (a->play_count != c->last_play) {
            c->mark = c->until = -1;
            c->last_play = a->play_count;
        }
        if (c->sheet == ROOM_PANEL && c->room_version != room_revision(a)) open_menu(a, ROOM_PANEL);
        cider_update(a);
        output_update(a, firefox_pid(a->ff));
        studio_update(a);
        replay_update(a, !c->view.no_history);
        if (!c->view.no_history) {
            if (smart_played(&c->smart, a)) c->changed = true;
            library_played(a);
        }
        lyrics_track(a);
        if (a->dirty || a->progress_dirty) discord_update(a);
    }
    if (c->sheet == LYRIC_FIND) lyric_find_update(a);
    if ((c->sheet == WORDS || c->sheet == IMMERSIVE || c->sheet == LYRIC_TIMELINE || c->view.lyrics) &&
        (a->progress_dirty || c->cue != lyrics_current(a))) {
        c->cue = lyrics_current(a);
        a->dirty = true;
    }
    if (c->until >= 0 && a->playing && a->duration > 0) {
        if (a->position < c->until)
            c->loop_seek = false;
        else if (!c->loop_seek) {
            c->loop_seek = true;
            player_action(a, SEEK, c->mark / a->duration);
        }
    }
}
static void apply_settings(struct app *a, json_t *p);
static void read_settings(struct app *a, int res) {
    struct controls *c = a->controls;
    if (c->changed || (res < 1 && res != -ENOENT)) return;
    // No settings yet: the first run, which shows the welcome guide.
    c->first_run = res == -ENOENT;
    json_t *p =
        res == -ENOENT ? json_object() : json_loadb(c->prefs, (size_t)res, JSON_REJECT_DUPLICATES, NULL);
    if (!json_is_object(p)) {
        json_decref(p);
        return;
    }
    apply_settings(a, p);
    json_decref(p);
}
static void apply_settings(struct app *a, json_t *p) {
    struct controls *c = a->controls;
    preferences_read(a, p, true);
    keys_load(&c->keys, json_object_get(p, "keys"));
    smart_load(&c->smart, p);
    const char *folder = json_string_value(json_object_get(p, "musicFolder"));
    const char *links = json_string_value(json_object_get(p, "sourceManifest"));
    if ((folder || links) && download_sources(a, folder, links)) {
        if (folder) COPY(c->source_dir, folder);
        if (links) COPY(c->source_manifest, links);
    }
    double rate = json_number_value(json_object_get(p, "rate"));
    for (size_t i = 0; i < LEN(playback_rates); i++)
        if (rate == playback_rates[i]) a->speed = rate;
    int eq = json_integer_value(json_object_get(p, "eq"));
    if (eq >= 0 && eq <= 3) a->equalizer = eq;
    mix_load(&a->local.automix, json_object_get(p, "mix"));
    const char *impulse = json_string_value(json_object_get(p, "impulse"));
    if (impulse && *impulse == '/' && strlen(impulse) < sizeof c->impulse) COPY(c->impulse, impulse);
    c->scene = json_is_true(json_object_get(p, "headphones"));
    json_t *gain = json_object_get(p, "bands");
    if (json_array_size(gain) == LEN(c->bands)) {
        for (size_t i = 0; i < LEN(c->bands); i++) {
            json_int_t db = json_integer_value(json_array_get(gain, i));
            if (db >= -9 && db <= 9) c->bands[i] = db;
        }
    }
    a->presence = json_is_true(json_object_get(p, "presence"));
    c->early_player = json_is_true(json_object_get(p, "earlyPlayer"));
    const char *region = json_string_value(json_object_get(p, "playbackRegion"));
    if (region && strlen(region) == 2 && strspn(region, "abcdefghijklmnopqrstuvwxyz") == 2)
        COPY(c->playback_region, region);
    const char *market = json_string_value(json_object_get(p, "market"));
    if (market && !a->market_explicit && strlen(market) == 2 &&
        strspn(market, "abcdefghijklmnopqrstuvwxyz") == 2) {
        COPY(a->market, market);
    }
    a->dirty = true;
}
void controls_event(struct app *a, uint64_t tag, int res) {
    if (tag == READ_PREFS) read_settings(a, res);
    if (tag == SLEEP_END) {
        a->controls->sleep = 0;
        if (a->playing || a->pending) player_stop(a);
        show(a, "Sleep timer finished");
    }
}
bool controls_open(struct app *a) {
    struct controls *c = a->controls = take(&a->storage, sizeof *c);
    if (!c) return false;
    a->volume = c->resume_volume = 1.0;
    c->mark = c->until = -1;
    preferences_defaults(a);
    a->roundness = 50;
    a->intensity = 70;
    a->accent = PORT_PEAR;
    theme_read(a, NULL);
    a->speed = 1;
    if (!a->guest) {
        char file[PATH_MAX + 42];
        snprintf(file, sizeof file, "%s/native-settings.json", a->root);
        if (ring_read_file(a->ring, file, c->prefs, sizeof c->prefs, READ_PREFS)) {
            uint64_t tag;
            int res;
            bool more;
            if (ring_next(a->ring, &tag, &res, &more, true) != 1 || tag != READ_PREFS) return false;
            read_settings(a, res);
        }
    }
    return true;
}
static json_t *settings_object(struct app *a) {
    struct controls *c = a->controls;
    json_t *p = json_pack("{s:I,s:f,s:i,s:i,s:b,s:b,s:s}", "accent", (json_int_t)a->accent, "rate",
                          a->speed, "eq", a->equalizer, "glass", a->glass, "hideSide", a->hide_side,
                          "presence", a->presence, "market", a->market);
    if (!p) return NULL;
    json_object_set_new(p, "earlyPlayer", json_boolean(c->early_player));
    if (*c->playback_region) json_object_set_new(p, "playbackRegion", json_string(c->playback_region));
    if (*c->source_dir) json_object_set_new(p, "musicFolder", json_string(c->source_dir));
    if (*c->source_manifest) json_object_set_new(p, "sourceManifest", json_string(c->source_manifest));
    if (!smart_save(&c->smart, p)) {
        json_decref(p);
        return NULL;
    }
    preferences_write(a, p);
    json_object_set_new(p, "keys", keys_save(&c->keys));
    json_object_set_new(p, "mix", mix_save(a->local.automix));
    json_object_set_new(p, "impulse", json_string(c->impulse));
    json_object_set_new(p, "headphones", json_boolean(c->scene));
    json_t *bands = json_array();
    for (size_t i = 0; i < LEN(c->bands); i++)
        json_array_append_new(bands, json_integer(c->bands[i]));
    json_object_set_new(p, "bands", bands);
    return p;
}
// Writes every setting to path: atomically over the profile, or as a new
// file for an export, which never replaces one that exists.
static int save_settings(struct app *a, const char *path, bool export) {
    struct controls *c = a->controls;
    char temp[PATH_MAX + 80];
    snprintf(temp, sizeof temp, "%s.%ld.new", path, (long)getpid());
    json_t *p = settings_object(a);
    if (!p) return -ENOMEM;
    if (export) json_object_del(p, "rpcEnabled");
    size_t size = json_dumpb(p, c->prefs, sizeof c->prefs, export ? JSON_INDENT(2) : JSON_COMPACT);
    json_decref(p);
    if (!size || size > sizeof c->prefs) return -E2BIG;
    struct ring *r = ring_open(false);
    if (!r) return -ENOMEM;
    uint64_t tag;
    int res = -EIO;
    bool more;
    const char *target = export ? path : temp;
    if (ring_create_file(r, target, c->prefs, size, WRITE_PREFS) &&
        ring_next(r, &tag, &res, &more, true) == 1 && tag == WRITE_PREFS && res >= 0) {
        if ((size_t)res != size || (!export && rename(temp, path))) {
            if (!export) unlink(temp);
            res = -EIO;
        }
    }
    ring_close(r);
    return res < 0 ? res : 0;
}
void controls_close(struct app *a) {
    struct controls *c = a->controls;
    if (!c || !c->changed || a->guest) return;
    char path[PATH_MAX + 48];
    snprintf(path, sizeof path, "%s/native-settings.json", a->root);
    save_settings(a, path, false);
}
static bool json_path(const char *s) {
    size_t n = strlen(s);
    return *s == '/' && n > 5 && n < PATH_MAX && !strcasecmp(s + n - 5, ".json");
}
void controls_export(struct app *a, const char *path) {
    if (!json_path(path)) return show(a, "Enter a new absolute path ending in .json");
    int res = save_settings(a, path, true);
    show(a, !res ? "Exported settings." : res == -EEXIST ? "That file exists. Choose a new name."
                                                       : "Could not export settings.");
}
// Takes in settings from an export. Anything unknown is ignored, and the
// profile is written when Pear closes, as after any change.
void controls_import(struct app *a, const char *path) {
    struct controls *c = a->controls;
    struct stat st;
    if (!json_path(path) || lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (size_t)st.st_size >= sizeof c->prefs)
        return show(a, "Choose a Pear settings export (.json).");
    struct ring *r = ring_open(false);
    uint64_t tag;
    int res = -EIO;
    bool more;
    if (r && ring_read_file(r, path, c->prefs, sizeof c->prefs, READ_PREFS) &&
        ring_next(r, &tag, &res, &more, true) == 1 && tag == READ_PREFS) {
    }
    if (r) ring_close(r);
    json_t *p = res > 0 ? json_loadb(c->prefs, (size_t)res, JSON_REJECT_DUPLICATES, NULL) : NULL;
    if (!json_is_object(p) || !json_object_get(p, "glass") || !json_object_get(p, "accent")) {
        json_decref(p);
        return show(a, "That file is not a Pear settings export.");
    }
    json_object_del(p, "rpcToken");
    json_object_set_new(p, "rpcEnabled", json_boolean(c->view.rpc_enabled));
    apply_settings(a, p);
    json_decref(p);
    c->changed = true;
    show(a, "Imported settings.");
}
// Exercise the same draft, menu and atomic preferences path as the Wayland UI.
// Never read or overwrite a normal Pear profile.
static bool settings_check(void) {
    char root[] = "/tmp/pear-settings-XXXXXX";
    if (!mkdtemp(root)) return false;
    bool ok = true;
    for (int pass = 0; pass < 4 && ok; pass++) {
        struct area mem = area_new(sizeof(struct app) + 2 * MIB, false);
        struct app *a = take(&mem, sizeof *a);
        if (!a) {
            area_free(&mem);
            ok = false;
            break;
        }
        a->storage = mem;
        a->native_test = true;
        COPY(a->root, root);
        a->ring = ring_open(false);
        local_init(a);
        if (!a->ring || !controls_open(a))
            ok = false;
        else {
            struct controls *c = a->controls;
            if (!pass) {
                command(a, CMD_MIX);
                choose(a, 1);
                ok = c->draft.enabled && !a->local.automix.enabled && c->view.remember && a->volume == 1;
                menu_key(a, XKB_KEY_Escape, 0, NULL);
                command(a, CMD_MIX);
                ok &= !c->draft.enabled;
                open_menu(a, MIX_IMPORT);
                COPY(c->input, "{\"enabled\":true,\"durationSec\":7,\"skipEnabled\":false}");
                choose(a, 0);
                ok &= c->sheet == AUTO_MIX && c->draft.seconds == 7 && !a->local.automix.enabled;
                choose(a, 2); // Keep the test on the local-only path.
                if (ok && !c->draft.apple)
                    choose(a, 0);
                else
                    ok = false;
                ok &= !a->studio && a->local.automix.enabled;
                command(a, CMD_STUDIO);
                open_menu(a, STUDIO_PRESETS);
                choose(a, 3);
                ok &= c->draft_bands[0] == 6 && !c->bands[0];
                menu_key(a, XKB_KEY_Escape, 0, NULL);
                command(a, CMD_STUDIO);
                ok &= !c->draft_bands[0];
                theme_choice(a, PAINTS + 4);
                choose(a, 0);
                ok &= c->theme.light;
                struct smart_rule rule = smart_default();
                COPY(rule.name, "Test selection");
                rule.max_seconds = 231;
                ok &= smart_put(&c->smart, -1, &rule);
                ok &= keys_assign(&c->keys, CMD_STUDIO, XKB_KEY_F12, 5) == KEYS_SET;
                ok &= !c->early_player;
                preferences_action(a, PR_LOOK + 6);
                preferences_action(a, PR_GLASS);
                preferences_action(a, PR_GLASS);
                ok &= a->glass == 6 && !a->diffusion;
                c->view.sidebar = 68;
                preferences_submit(a, PREF_NAME, "Desk");
                preferences_action(a, PR_RESET);
                preferences_action(a, PR_APPLY);
                c->early_player = true;
                COPY(c->playback_region, "jp");
                COPY(a->market, "us");
                c->view.compact_side = true;
                ok &= c->first_run;
                player_action(a, VOLUME, .03);
                char file[96];
                snprintf(file, sizeof file, "%s/export.json", root);
                controls_export(a, file);
                ok &= !strcmp(a->status, "Exported settings.");
                controls_export(a, file); // never replaces a file
                ok &= !strncmp(a->status, "That file exists", 16);
                controls_close(a);
            } else if (pass == 1) {
                char file[96];
                snprintf(file, sizeof file, "%s/export.json", root);
                ok = !c->first_run && c->view.compact_side && c->view.remember && a->volume == .03;
                c->view.compact_side = false;
                c->early_player = false;
                controls_import(a, file);
                ok &= !strcmp(a->status, "Imported settings.") && c->view.compact_side && c->early_player;
                controls_import(a, "/proc/self/status");
                ok &= !strncmp(a->status, "Choose a Pear settings export", 29);
                if (!ok) fprintf(stderr, "Settings export and import failed\n");
                ok = ok && c->theme.light && a->local.automix.enabled && !a->local.automix.apple &&
                     !a->local.automix.skips && a->local.automix.seconds == 7 && !c->bands[0] &&
                     c->smart.count == 1 && c->smart.rules[0].max_seconds == 231 &&
                     keys_match(&c->keys, XKB_KEY_F12, 5, false) == CMD_STUDIO && a->glass == 6 &&
                     !a->diffusion && c->view.sidebar == 68 && json_array_size(c->view.profiles) == 1 &&
                     c->early_player && !strcmp(c->playback_region, "jp") && !strcmp(a->market, "us");
                c->changed = false; // A volume-only change must survive a restart.
                command(a, CMD_MUTE);
                controls_close(a);
            } else if (pass == 2) {
                ok = c->view.remember && a->volume == 0;
                command(a, CMD_MUTE);
                ok &= a->volume == .03;
                preferences_action(a, PR_REMEMBER);
                controls_close(a);
            } else {
                ok = !c->view.remember && a->volume == 1;
            }
        }
        preferences_close(a);
        if (a->ring) ring_close(a->ring);
        area_free(&mem);
    }
    char file[128];
    snprintf(file, sizeof file, "%s/native-settings.json", root);
    unlink(file);
    snprintf(file, sizeof file, "%s/export.json", root);
    unlink(file);
    rmdir(root);
    return ok;
}
bool controls_check(struct app *a) {
    if (!settings_check()) {
        fprintf(stderr, "Native settings round-trip failed\n");
        return false;
    }
    if (playback_rates[3] != 1 || cue_at((int[]){0, 250, 1250}, 3, 1.249) != 1) return false;
    open_menu(a, PALETTE);
    if (a->controls->count < 30) return false;
    menu_key(a, XKB_KEY_s, 0, "shuffle");
    if (a->controls->count != 1) return false;
    menu_key(a, XKB_KEY_Return, 0, NULL);
    if (!a->shuffle) return false;
    command(a, CMD_SHUFFLE);
    command(a, CMD_MUTE);
    if (a->volume != 0) return false;
    command(a, CMD_MUTE);
    if (a->volume != 1) return false;
    command(a, CMD_REPEAT);
    if (a->repeat != REPEAT_ALL) return false;
    a->repeat = REPEAT_OFF;
    command(a, CMD_QUEUE);
    if (a->page != QUEUE) return false;
    command(a, CMD_BACKPAGE);
    if (a->page != TOP) return false;
    navigate(a, VIDEOS);
    if (!menu_key(a, XKB_KEY_k, 1, NULL) || a->page != VIDEOS || !a->typing) return false;
    if (!menu_key(a, XKB_KEY_q, 1, NULL) || a->page != QUEUE) return false;
    navigate(a, TOP);
    open_menu(a, PALETTE);
    menu_key(a, XKB_KEY_c, 0, "copy track credit");
    if (a->controls->count != 1 || a->controls->items[0].op != PLUGIN_ACTION) return false;
    a->nhits = 5;
    open_menu(a, GLASS_STYLES);
    if (a->nhits || a->controls->count != (int)LEN(looks) + 2) return false;
    choose(a, 2);
    if (a->glass != 2 || a->controls->sheet != HIDDEN) return false;
    return true;
}
