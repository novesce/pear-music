// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_APP_H
#define PEAR_APP_H
#include "pear.h"
#include "ring.h"
#include "seekbar.h"
#include <stddef.h>
#include <string.h>
#include <limits.h>
#include <sys/types.h>
#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIB (1024u * 1024u)
enum event {
    DISPLAY = 1,
    SIGNAL,
    FINISHED,
    RETRY,
    WRITABLE,
    AUTOCLOSE,
    CACHE_CHART,
    CACHE_HISTORY,
    MPV_READ,
    MPV_PID,
    MPV_WRITE,
    MPV_EXIT,
    PAUSE_EXPIRE,
    TEST_END,
    SLEEP_END,
    READ_PREFS,
    WRITE_PREFS,
    ART_DONE,
    TRANSLATION_DONE,
    ART_RETRY,
    TIP_TIMER,
    FPS_TIMER, // the frame rate limit lets the next lyric frame through
    POWER_CHANGE,
    POWER_SETTLE,
    GPU_WORK_DONE,
    NET_TIMER = 100,
    NET_START = 110,
    NET_END = 210,
    FF_START = 1000,
    FF_END = 2000
};
enum page {
    TOP,
    SEARCH,
    LIBRARY,
    HISTORY,
    FAVORITES,
    FILES,
    RADIO,
    QUEUE,
    PLAYLISTS,
    DISCOVER,
    VIDEOS,
    SMART,
    PREFS_PAGE,
    CATALOG, // an album or an artist from the public catalog
    CONCERTS, // Cider Apple Music Concerts Hub
    REPLAY,
    WIDGET_BOARD,
    PAGES
};
enum queue_kind { Q_SOURCE, Q_REQUEST, Q_AFTER, Q_AUTO };
enum repeat_mode { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE };
enum action {
    NO_ACTION,
    TAB = 10,
    ROW = 20,
    PLAY,
    PREV,
    NEXT,
    SEEK,
    VOLUME,
    STOP,
    LOGIN,
    QUIT,
    FOCUS,
    FIND,
    GLASS,
    MINIMIZE,
    MAXIMIZE,
    TITLEBAR,
    REFRESH,
    SELECT,
    FAVORITE,
    MORE,
    SHUFFLE,
    REPEAT,
    ENQUEUE,
    PLAY_NEXT,
    DEQUEUE,
    MOVE_UP,
    MOVE_DOWN,
    CLEAR_QUEUE,
    TOOLS,
    COMMANDS,
    PREFERENCES,
    TRACK_MENU,
    MENU_CHOICE,
    DISMISS,
    PLAYLIST_LIST,
    LIBRARY_LIST,
    MARKET,
    NAV_BACK,
    NAV_NEXT,
    COMMAND,
    PANEL_BLOCK,
    LYRICS_LINE,
    FEATURE,
    OPEN_PANEL,
    SHOW_PLAYLIST,
    PREF_ACTION,
    PREF_SLIDER,
    GAIN_SLIDER,
    SAVE_COPY,
    SHUFFLE_PLAY,
    CATALOG_ARTIST,
    SONG_ARTIST, SONG_ALBUM, BROWSE_PICK, BROWSE_SEARCH, BROWSE_LIST, BROWSE_PLAY, BROWSE_MODE, ARTIST_STAR,
    CLEAR_SEARCH,
    SIDE_SECTION,
    SIDE_NAV,
    CIDER_VIEW_OP,
    EDITORIAL_ITEM,
    EDITORIAL_PREV,
    EDITORIAL_NEXT,
    EDITORIAL_TOGGLE_CHART,
    HOME_TRACK, HOME_QUEUE, HOME_HISTORY, HOME_UP_NEXT, HOME_ARTIST,
    LYRIC_TOOL,
    LYRIC_BLOCK,
    PAGE_ACTION, // Edit page on album and artist pages: pages.h page_op
    PAGE_ITEM,   // a card on an album or artist page: section << 8 | index
    PAGE_DRAG,   // a section's handle in Edit page, by slot
    REPLAY_ACTION,
    ARTIST_STATION,
    WIDGET_PLAY, PLAY_AFTER, QUEUE_ROW, QUEUE_END, UNDO_QUEUE, OPEN_PODCASTS
};
// Mouse and touch must capture the same controls until release or cancel.
static inline bool action_drags(enum action action) {
    return action == SEEK || action == VOLUME || action == PREF_SLIDER || action == GAIN_SLIDER ||
           action == LYRIC_BLOCK || action == PAGE_DRAG;
}
struct hit {
    int x, y, w, h;
    enum action action;
    int data;
};
enum library_view { ALL_ROWS, FAVORITE_ROWS, LOCATE_FAVORITES, FAVORITE_TRACKS, EDITABLE_ROWS };
struct song {
    char id[96], name[240], artist[192], album[192], art[768], collection[130];
    char year[12], genre[40], artist_id[24];
    const char *path;
    int duration;
    bool favorite, video, local_favorite, explicit_flag, playlist_editable;
};
// ART cover slots hold a whole chart, so scrolling back never downloads and
// decodes a cover again. Their pixels fault in only as covers arrive.
enum { CAP = 200, ART = 128, COVER = 320, POSTER = 1200, COVER_STREAMS = 16 };
struct list {
    struct song *songs;
    int *work;
    int n, first, selected, capacity;
    unsigned revision;
};
struct art {
    char url[768];
    uint64_t serial;
    uint64_t retry_ns;
    unsigned failures;
    unsigned epoch;
    bool pending, ready, ahead;
    uint32_t *pixels; // COVER x COVER in cover_area, assigned on first use
};
struct area {
    void *base;
    size_t size, used;
};
#include "local.h"
#include "cider_views_gen.h"
struct library_fetch {
    struct app *owner;
    unsigned generation, offset, epoch;
    bool cacheable;
    char route[176];
};
struct library_browser {
    char selected[192], filter[192];
    int list_start, list_end, offset, limit, gallery_row;
    bool editing, collapsed, songs, narrow;
    char credit_song[96], artist_id[24];
    bool favorite_known, favorite;
    struct song portrait;
};
struct translated_lyrics {
    char **lines;
    int count;
    const char *language;
    unsigned generation, epoch;
};
struct app {
    struct library_browser browser;
    struct ring *ring;
    struct folder *folder;
    struct firefox *ff;
    struct network *net;
    struct page_store *snapshots;
    _Atomic unsigned snapshot_epoch;
    struct graphics *ui;
    struct motion *motion;
    struct scroll_motion *scroller, *sheet_scroller;
    struct native_library *library_state;
    struct controls *controls;
    struct download *download;
    struct output *output;
    struct cast *cast;
    struct airplay2 *airplay2;
    struct studio *studio;
    unsigned studio_delay_ms; // Unheard Apple Music frames in the output worker
    struct gecko *gecko;
    struct plugins *plugins;
    struct cider *cider;
    struct apple_api *api;
    struct room *room;
    struct fm *fm;
    struct scrobble *scrobble;
    struct replay_state *replay;
    struct tray *tray;
    struct desktop *desktop;
    struct popover *popover;
    struct player_screen *screen;
    struct a11y *a11y;
    struct motion_cover *motion_cover;
    struct rpc *rpc;
    struct deeplink_bus *deeplink_bus;
    struct updater *updater;
    struct editorial_state *editorial;
    struct pages *pages; // album and artist page sections
    char gpu_summary[220];
    bool mini, market_explicit;
    struct lyrics *lyrics;
    struct translation_job *translating;
    struct translated_lyrics translated;
    struct discord *discord;
    bool presence;
    struct area storage, frame;
    char root[PATH_MAX], cache[PATH_MAX], market[3], query[256], status[200];
    enum page page;
    struct list tabs[PAGES];
    struct song current, favorite_target;
    struct art covers[ART];
    struct area cover_area;
    bool cover_retry_armed;
    // One high-resolution panorama, in a lazy allocation separate from the tile cache.
    struct {
        uint32_t *pixels;
        char url[768];
        unsigned size;
        bool pending;
    } poster;
    struct art_worker *artwork;
    uint64_t clock;
    struct local local;
    struct queue_undo_state *queue_undo;
    int queue_index, visible, glass;
    bool shuffle, started;
    enum repeat_mode repeat;
    unsigned play_count;
    int *queue_order, queue_capacity;
    enum queue_kind *queued;
    int *library_ids, library_slots, library_indexed;
    unsigned library_revision;
    struct {
        bool dragging;
        int x, y, before, source;
        enum page page;
        struct song song;
    } drop;
    uint64_t random_state;
    unsigned next_offset;
    bool getting_library, library_deferred;
    unsigned library_generation;
    struct library_fetch library_reads[10];
    double position, duration, volume, speed;
    double loudness; // Sound Check: LKFS Apple's stream states for the playing song, 0 if unknown
    double position_wall_ms; // CLOCK_REALTIME ms (NTP midpoint / arrival) at which position was true; 0 if unknown
    uint64_t fps_last; bool fps_held; // Limit Frame Rate: last frame, a frame waiting
    uint64_t position_ns; // CLOCK_MONOTONIC ns at which position was true; 0 if unknown
    struct seekbar seekbar;
    int equalizer;
    uint32_t accent;
    int intensity, featured, roundness, tint, diffusion;
    bool backdrop_changed;
    bool hide_side, decorated;
    char library_route[176], library_title[128];
    struct cider_view_state cider_view;
    struct {
        const struct list *source;
        unsigned revision;
        int rows, key, count;
    } song_table;
    // The album or artist page: what it shows and the artist's albums.
    char catalog_title[240], catalog_artist[192], catalog_artist_id[24], catalog_year[8];
    int catalog_mode, catalog_albums_n;
    bool catalog_pending;
    unsigned autoplay_ticket;
    // Catalog suggestions are invisible until natural end. Track identity and
    // profile ownership are checked again before accepting an async reply.
    struct autoplay_plan {
        struct song songs[10];
        char id[96], market[8];
        unsigned play, epoch;
        int count;
        bool loading, waiting;
    } autoplay;
    bool legacy; // drawing and compositing on the CPU
    unsigned catalog_ticket;
    struct {
        unsigned ticket, seconds;
        char id[24], market[3];
        bool seeking;
    } resume;
    struct song catalog_albums[40];
    unsigned library_kind;
    unsigned library_scan;
    bool library_incomplete, playlist_editable, playlist_complete;
    bool dirty, progress_dirty, finished, playing, pending, typing, offline, have_song, native_test,
        guest, focused;
    bool remote, load_chart, load_search, auto_advance;
    bool play_first; // --play: start the first song the search finds
    unsigned generation;
    struct hit hits[256];
    int nhits;
    // The control under the pointer, for tooltips: since when, in monotonic
    // milliseconds, and where the pointer is, for the time bar's preview.
    struct hit tip;
    double tip_since;
    int pointer_x, pointer_y;
    bool tip_drawn;
    void *chart, *library;
    unsigned width, height, scale;
    uint32_t *background, *overlay;
    struct lens lenses[32];
    unsigned count;
};
#include "lists.h"
static inline bool apple_favorite(const struct app *a, const char *id) {
    const struct list *list = &a->tabs[FAVORITES];
    for (int i = 0; i < list->n; ++i)
        if (list->songs[i].favorite && !strcmp(list->songs[i].id, id)) return true;
    return false;
}
int ui_coord(const struct app *, int);
bool ui_top_player(const struct app *);
struct area area_new(size_t bytes, bool private_data);
void *take(struct area *, size_t bytes);
void area_free(struct area *);
void protect_assets(void);
bool restrict_self(void);
bool child_allow_only_music(void);
void copy_text(char *dst, size_t cap, const char *text);
#define COPY(to, s) copy_text((to), sizeof(to), (s))
bool data_dirs(struct app *);
bool start_net(struct app *);
void net_event(struct app *, uint64_t, int, bool);
void end_net(struct app *);
// A finished download whose bytes are being decoded stays reserved.
void net_release(struct app *, int request);
bool fetch(struct app *, const char *url, int request, unsigned version);
void received(struct app *, int request, unsigned version, const unsigned char *data, size_t len);
// Artwork decodes on a background thread. A queued job reads data in place
// until art_event applies it, so the caller keeps the bytes until
// net_release. False means decode synchronously with received().
bool art_queue(struct app *, int request, const unsigned char *data, size_t len);
// The main thread owns pending. Input and output stay private to the
// artwork worker from submission through the matching ART_DONE event.
struct art_render {
    void (*draw)(void *);
    void *ctx;
    bool pending;
};
bool art_render(struct app *, struct art_render *);
void art_event(struct app *, int res);
void art_stop(struct app *);
void read_cache(struct app *);
void cache_event(struct app *, uint64_t, int);
void refresh(struct app *);
void catalog_open(struct app *, const char *, const char *);
enum { CATALOG_ALBUM_OF, CATALOG_ARTIST_OF, CATALOG_ALBUM_ID, CATALOG_ARTIST_ID };
enum { CATALOG_LOOKUP = ART + 3, RESUME_LOOKUP };
void catalog_show(struct app *, const char *id, int how);
void catalog_lookup(struct app *, unsigned version, const unsigned char *data, size_t len);
bool catalog_expand(struct app *, int);
struct art *cover(struct app *, const struct song *);
void prefetch_cover(struct app *, const char *url);
void clear_cache(struct app *);
void catalog_cached(struct app *, const char *key);
const uint32_t *panorama(struct app *, const struct song *, int *size);
bool song_id(const char *);
void add_local(struct app *, const char *);
void player_event(struct app *, uint64_t, int, bool);
void player_favorite(struct app *, const char *, bool);
bool player_flac(struct app *, const struct song *, int);
void player_stop(struct app *);
void player_finish(struct app *);
void player_select(struct app *, int);
void player_station(struct app *, const char *seed, const char *name);
void player_select_record(struct app *, const struct list *, int);
void player_select_from(struct app *, enum page, int);
void player_resume(struct app *, const struct song *, unsigned seconds);
void player_action(struct app *, enum action, double);
double player_gain(const struct app *, double volume);
void ui_flatten(struct app *, uint32_t *dst, bool bgr, const int32_t *damage);
// Persistent Wayland XRGB buffers only. Call ui_resize on replacement.
void ui_flatten_retained(struct app *, uint32_t *dst, const int32_t *damage);
bool ui_menu_damage(const struct app *, int32_t damage[4]);
bool auto_lyrics(const struct app *); // Preferences allow automatic LRCLIB lookups // background and overlay into one opaque frame // the slider through the volume curve
void catalog_prepare_autoplay(struct app *);
void player_continue_autoplay(struct app *);
void catalog_autoplay(struct app *); // queue more of the artist when the music runs out
bool player_seekable(const struct app *);
bool ui_open(struct app *);
void ui_close(struct app *);
void ui_trim_glass(struct app *);
void ui_forget_image(struct app *, const uint32_t *pixels);
bool ui_rim_at(const struct app *, int x, int y);
const struct backdrop_fade *ui_backdrop_fade(const struct app *);
bool ui_resize(struct app *, unsigned, unsigned, unsigned);
bool benchmark_discover(struct app *);
void compose(struct app *);
// Record software drawing for immediate completion by ui_flatten.
void ui_record_frame(struct app *);
bool compose_progress(struct app *, int32_t region[4]);
#endif
