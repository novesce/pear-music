// SPDX-License-Identifier: GPL-3.0-only
#include "apple_api.h"
#include "page_cache.h"
#include "editorial.h"
#include "firefox.h"
#include "library.h"
#include "controls.h"
#include "queue.h"
#include "collection_route.h"
#include "stream_plan.h"
#include <time.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app a;
static int requests, suggestions, continued;
static unsigned suggested_version;
static bool direct, browsing, importing;
static char route_name[176];
static unsigned requested_offset;
static void *callback_arg;
static void (*callback)(void *, json_t *);
static const unsigned char chart[] = "{\"feed\":{\"results\":[{\"id\":\"31\",\"name\":\"Test\"}]}}";
static char dir[PATH_MAX];

void navigate(struct app *app, enum page page) {
    assert(app == &a && (unsigned)page < PAGES);
    if (a.page != page || page == CATALOG) history_push(app, page);
    a.page = page;
}
bool fetch(struct app *app, const char *url, int request, unsigned version) {
    assert(app == &a && request == CATALOG_LOOKUP && version);
    if (strstr(url, "lookup?id=771&")) {
        ++suggestions;
        suggested_version = version;
        return true;
    }
    assert(strstr(url, a.catalog_mode ? "lookup?id=123&entity=song" : "lookup?id=456&entity=song"));
    return true;
}
bool apple_api_fetch(struct app *app, const char *url, int request, unsigned version) {
    assert(app == &a && request == -1 && version && strstr(url, "/us/music/"));
    requests++;
    return true;
}
bool apple_api_enabled(const struct app *app) {
    assert(app == &a);
    return direct;
}
bool apple_api_collection(struct app *app, const char *route, unsigned offset,
                          void (*done)(void *, json_t *), void *arg) {
    // No cold start or cache miss may request a private page.
    assert(browsing && app==&a && arg && done && !callback);
    COPY(route_name,route);
    requested_offset=offset;
    callback_arg=arg;
    callback=done;
    return true;
}
void library_import(struct app *app,json_t *obj) {
    assert(importing && app == &a && json_is_object(obj));
}
void player_action(struct app *app, enum action act, double val) { (void)app; (void)act; (void)val; }
void player_select(struct app *app, int index) { (void)app; (void)index; }
void player_favorite(struct app *app, const char *id, bool on) {
    struct song *matched = NULL;
    for (int page = 0; page < PAGES; ++page) {
        struct list *l = &app->tabs[page];
        for (int i = 0; i < l->n; ++i) {
            if (!l->songs[i].video && !l->songs[i].path && !l->songs[i].collection[0] &&
                !strcmp(l->songs[i].id, id)) {
                l->songs[i].favorite = on;
                if (!matched || !*matched->name) matched = &l->songs[i];
            }
        }
    }
    struct list *fav = &app->tabs[FAVORITES];
    int i = 0;
    while (i < fav->n && (fav->songs[i].video || fav->songs[i].path || fav->songs[i].collection[0] ||
                          strcmp(fav->songs[i].id, id)))
        ++i;
    if (on) {
        if (matched && i == fav->n && list_reserve(fav, i + 1) && *matched->name) {
            fav->songs[fav->n++] = *matched;
            fav->songs[i].favorite = true;
            fav->songs[i].local_favorite = false;
        }
    } else if (i < fav->n && !fav->songs[i].local_favorite) {
        memmove(&fav->songs[i], &fav->songs[i + 1], (size_t)(--fav->n - i) * sizeof *fav->songs);
    }
}
static void start(enum page page) {
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    a.storage = area_new(12 * MIB, false);
    a.ring = ring_open(false);
    assert(a.storage.base && a.ring);
    a.page = page;
    COPY(a.cache, dir);
    COPY(a.root, dir);
    COPY(a.market, "us");
    requests = 0;
    read_cache(&a);
}
static void drain(unsigned count) {
    for (unsigned i=0; i<count; i++) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(a.ring,&tag,&result,&more,true) == 1);
        assert(!more && (tag == CACHE_HISTORY || tag == CACHE_CHART));
        cache_event(&a,tag,result);
    }
}
static void finish(void) {
    ring_close(a.ring);
    area_free(&a.storage);
}
static void reply(const char *route,unsigned offset,const char *data) {
    assert(callback && !strcmp(route_name,route) && requested_offset==offset);
    void (*fn)(void *,json_t *)=callback;
    callback=NULL;
    json_t *obj=json_loads(data,JSON_REJECT_DUPLICATES,NULL);
    assert(obj);
    fn(callback_arg,obj);
    json_decref(obj);
}
static void deliver(const char *route,unsigned offset,const char *data) {
    assert(a.getting_library);
    reply(route, offset, data);
}

// Home can fetch a record without mutating the library or the queue. A
// stale response, invalid row or broken page chain must never enable Play.
static void home_record(void) {
    static struct controls controls;
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    a.controls = &controls;
    a.ff = (struct firefox *)&a;
    a.page = DISCOVER;
    a.editorial = editorial_open();
    assert(a.editorial);
    browsing = true;
    const char *path = "catalog/albums/123/tracks";
    assert(collection_route(path));
    assert(!collection_route("catalog/albums/0/tracks"));
    assert(!collection_route("catalog/albums/01/tracks"));
    assert(!collection_route("catalog/albums/55/tracks?limit=3"));
    assert(!collection_route("catalog/albums/123456789012345678901/tracks"));
    struct editorial_hub *home = &a.editorial->hubs[HUB_HOME];
    struct editorial_item *item = home->shelves[1].items;
    home->n_shelves = 2;
    home->shelves[0].n = home->shelves[1].n = 1;
    *item = (struct editorial_item){.kind=ED_ITEM_ALBUM, .name="Record", .id="123", .art="cover", .subtitle="Artist"};
    COPY(home->shelves[0].title, "Recently Played");
    home->shelves[0].items[0] = *item;
    COPY(home->shelves[0].items[0].id, "111");
    assert(editorial_feature(home) == 64);
    controls.view.hide_hero = true;
    editorial_tick(&a);
    assert(!callback);
    controls.view.hide_hero = false;
    editorial_tick(&a);
    editorial_tick(&a);
    reply(path, 0, "{\"next\":\"?offset=1\",\"data\":[{\"type\":\"songs\",\"id\":\"42\","
                   "\"attributes\":{\"name\":\"First\",\"durationInMillis\":146250,\"releaseDate\":\"2024-01-03\"}}]}");
    assert(!editorial_record(a.editorial));
    editorial_tick(&a);
    const char *last = "{\"data\":[{\"type\":\"songs\",\"id\":\"43\",\"attributes\":{\"name\":\"Last\"}}]}";
    reply(path, 1, last);
    const struct list *l = editorial_record(a.editorial);
    assert(l && l->n == 2 && !a.tabs[QUEUE].n && !a.tabs[LIBRARY].n);
    assert(!strcmp(l->songs[0].year, "2024") && l->songs[0].duration == 146);
    assert(queue_add_record(&a, l) && a.tabs[QUEUE].n == 2 && !strcmp(a.tabs[QUEUE].songs[1].id, "43"));
    assert(queue_undo(&a) && !a.tabs[QUEUE].n);
    assert(queue_can_start_record(&a, l->n));
    queue_start_record(&a, l, 1);
    assert(a.queue_index == 1 && a.tabs[QUEUE].n == 2);
    COPY(item->id, "124");
    assert(!editorial_record(a.editorial));
    editorial_tick(&a);
    COPY(item->id, "125");
    reply("catalog/albums/124/tracks", 0, last);
    assert(!editorial_record(a.editorial));
    editorial_tick(&a);
    reply("catalog/albums/125/tracks", 0, "{\"data\":[{\"type\":\"songs\",\"id\":\"44\","
          "\"attributes\":{\"name\":\"Song\"}}],\"next\":\"?offset=0\"}");
    editorial_tick(&a);
    assert(!editorial_record(a.editorial) && !callback);
    COPY(item->id, "126");
    editorial_tick(&a);
    editorial_forget(&a);
    reply("catalog/albums/126/tracks", 0, last);
    assert(!editorial_record(a.editorial) && !strcmp(a.tabs[QUEUE].songs[1].id, "43"));
    editorial_close(a.editorial);
    a.editorial = NULL;
    puts("Home record pagination, queue order, undo and stale replies passed.");
}
static void collections(void) {
    static struct controls controls;
    lists_close(&a);
    memset(&a,0,sizeof a);
    assert(lists_init(&a));
    a.controls = &controls;
    browsing=true;
    struct list *l=&a.tabs[LIBRARY];
    catalog_open(&a,"favorites/albums","Favorite albums");
    deliver("albums",0,"{\"data\":[{\"id\":\"l.1\",\"type\":\"library-albums\","
        "\"attributes\":{\"name\":\"Other\",\"inFavorites\":false}}],\"next\":\"?offset=50\"}");
    deliver("albums",50,"{\"data\":[{\"id\":\"l.2\",\"type\":\"library-albums\","
        "\"relationships\":{\"catalog\":{\"data\":[{\"attributes\":{\"name\":\"One\","
        "\"artistName\":\"A\",\"inFavorites\":true}}]}}},"
        "{\"id\":\"l.3\",\"type\":\"library-albums\",\"attributes\":{\"name\":\"Unknown\"}}]}");
    assert(l->n==1 && !strcmp(l->songs[0].name,"One") && l->songs[0].favorite && a.library_incomplete);
    assert(catalog_expand(&a,0));
    deliver("albums/l.2/tracks",0,"{\"data\":[{\"id\":\"404\",\"type\":\"songs\","
        "\"attributes\":{\"name\":\"Song\",\"albumName\":\"One\"}},"
        "{\"id\":\"404\",\"type\":\"songs\",\"attributes\":{\"name\":\"Duplicate\","
        "\"albumName\":\"Do not overwrite\"}}]}");
    assert(l->n==1 && !strcmp(l->songs[0].album,"One"));
    catalog_open(&a,"favorites/artists","Favorite artists");
    deliver("artists",0,"{\"data\":[{\"type\":\"library-artists\",\"id\":\"r.artist\","
        "\"attributes\":{\"name\":\"Artist\",\"playParams\":{\"catalogId\":\"123\"},\"inFavorites\":true}}]}");
    assert(l->n==1 && !strcmp(l->songs[0].collection,"r.artist"));
    assert(catalog_expand(&a, 0) && a.page == CATALOG && a.catalog_mode && !strcmp(a.catalog_artist_id, "123"));
    a.catalog_pending = false;
    catalog_open(&a,"favorites/playlists","Favorite playlists");
    deliver("playlists",0,"{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.good\","
        "\"attributes\":{\"name\":\"Good\",\"inFavorites\":true,\"canEdit\":true}}]}");
    assert(l->n==1 && !catalog_editable(&a,0) && !l->songs[0].playlist_editable);
    assert(catalog_expand(&a, 0) && !a.playlist_editable);
    deliver("playlists/p.good/tracks", 0, "{\"data\":[]}");
    assert(!a.playlist_complete);
    catalog_open(&a,"editable","Your Apple playlists");
    deliver("editable",0,"{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.writable\","
        "\"attributes\":{\"name\":\"Saved\",\"canEdit\":true}},"
        "{\"type\":\"library-playlists\",\"id\":\"p.locked\",\"attributes\":{\"name\":\"Read only\","
        "\"canEdit\":false}},{\"type\":\"library-playlists\",\"id\":\"p.bad/../\","
        "\"attributes\":{\"name\":\"Bad path\",\"canEdit\":true}}]}");
    assert(l->n==1 && catalog_editable(&a,0) && !catalog_editable(&a,1));
    catalog_open(&a,"favorites/songs","Favorite Songs");
    deliver("favorite-playlists",0,"{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.fake\","
        "\"attributes\":{\"name\":\"Favorite Songs\",\"canEdit\":true}}],\"next\":\"?offset=100\"}");
    deliver("favorite-playlists",100,"{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.system\","
        "\"attributes\":{\"name\":\"เพลงโปรด\",\"canEdit\":false}}]}");
    deliver("playlists/p.system/tracks",0,"{\"data\":[{\"type\":\"songs\",\"id\":\"101\","
        "\"attributes\":{\"name\":\"Favorite\"}}]}");
    assert(l->n==1 && l->songs[0].favorite && a.tabs[FAVORITES].n==1);
    assert(!a.playlist_editable && !a.playlist_complete);
    catalog_open(&a,"favorites/songs","Favorite Songs");
    deliver("favorite-playlists",0,"{\"data\":[]}");
    deliver("songs",0,"{\"data\":[{\"type\":\"library-songs\",\"attributes\":{\"name\":\"Only\","
        "\"playParams\":{\"catalogId\":\"102\"},\"inFavorites\":true}}]}");
    assert(l->n==1 && !strcmp(l->songs[0].id,"102") && a.tabs[FAVORITES].n==2);
    catalog_open(&a,"favorites/playlists","Sparse");
    for (int i=0;i<6;i++) {
        char value[96];
        snprintf(value,sizeof value,"{\"data\":[],\"next\":\"?offset=%d\"}",(i+1)*50);
        deliver("playlists",i*50,value);
    }
    assert(!callback && !a.getting_library && a.next_offset==300);
    refresh(&a);
    deliver("playlists",300,"{\"data\":[],\"next\":\"?offset=250\"}");
    assert(!callback && !a.next_offset);
    catalog_open(&a, "albums", "Albums");
    deliver("albums", 0, "{\"data\":[{\"id\":\"l.1\",\"type\":\"library-albums\","
                         "\"attributes\":{\"name\":\"First\"}}],\"next\":\"?offset=50\"}");
    deliver("albums", 50, "{\"error\":\"unavailable\"}");
    assert(!callback && l->n == 1 && a.next_offset == 50);
    refresh(&a);
    deliver("albums", 50, "{\"data\":[{\"id\":\"l.1\",\"type\":\"library-albums\","
                          "\"attributes\":{\"name\":\"Overlap\",\"inFavorites\":true}},"
                          "{\"id\":\"l.2\",\"type\":\"library-albums\",\"attributes\":{\"name\":\"Last\"}}],"
                          "\"next\":\"https://invalid.example/?offset=100\"}");
    assert(!callback && !a.next_offset && l->n == 2 && l->songs[0].favorite);
    assert(!strcmp(l->songs[0].name, "First") && !strcmp(l->songs[1].name, "Last"));
    const char *routes[] = {"songs", "artists", "genres", "playlists/p.good/tracks"};
    for (unsigned k = 0; k < LEN(routes); ++k) {
        catalog_open(&a, routes[k], "Large library");
        const char *key = k == 3 ? routes[k] : "songs";
        for (int page = 0; page < 32; ++page) {
            assert(callback && !strcmp(key, route_name) && requested_offset == (unsigned)page * 50);
            json_t *data = json_array();
            for (int j = 0; j < 50; ++j) {
                char id[32];
                snprintf(id, sizeof id, "%d", 1000 + page * 49 + j);
                json_array_append_new(data, json_pack("{s:s,s:s,s:{s:s,s:s}}",
                    "type","songs","id",id,"attributes","name","Song","artistName","North"));
            }
            json_t *reply = json_pack("{s:o}", "data", data);
            if (page < 31) json_object_set_new(reply, "next", json_sprintf("?offset=%d", (page+1)*50));
            void (*done)(void *,json_t *) = callback;
            callback = NULL;
            done(callback_arg, reply);
            json_decref(reply);
        }
        assert(!callback && !a.next_offset && !a.getting_library);
        assert(l->n == (k == 3 ? 1600 : 1569) && !strcmp(l->songs[l->n - 1].id,"2568"));
        assert(!a.playlist_editable && !a.playlist_complete);
    }
}
static void favorite_flags(void) {
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    char desktop[] = "{\"tracks\":{\"31\":{\"title\":\"Legacy\"}},"
                     "\"favorites\":[\"31\"],\"events\":[{\"id\":\"31\"}]}";
    a.library = desktop;
    importing = true;
    cache_event(&a, CACHE_HISTORY, sizeof desktop - 1);
    importing = false;
    struct list *favorites = &a.tabs[FAVORITES];
    assert(favorites->n == 1 && favorites->songs[0].local_favorite && !apple_favorite(&a, "31"));
    received(&a, -1, 0, chart, sizeof chart - 1);
    assert(!a.tabs[DISCOVER].songs[0].favorite);
    catalog_open(&a, "songs", "Songs");
    deliver("songs", 0, "{\"data\":[{\"id\":\"31\",\"type\":\"songs\","
                        "\"attributes\":{\"name\":\"Normal\"}},"
                        "{\"id\":\"31\",\"type\":\"songs\","
                        "\"attributes\":{\"name\":\"Duplicate\",\"inFavorites\":true}}]}");
    assert(favorites->n == 1 && favorites->songs[0].local_favorite && apple_favorite(&a, "31"));
    assert(a.tabs[LIBRARY].n == 1 && a.tabs[LIBRARY].songs[0].favorite);
    assert(a.tabs[DISCOVER].songs[0].favorite && a.tabs[HISTORY].songs[0].favorite);
    received(&a, -1, 0, chart, sizeof chart - 1);
    assert(a.tabs[TOP].songs[0].favorite && a.tabs[DISCOVER].songs[0].favorite);
    static const unsigned char search[] = "{\"results\":[{\"trackId\":31,\"trackName\":\"Track\"}]}";
    received(&a, -2, 0, search, sizeof search - 1);
    received(&a, -3, 0, search, sizeof search - 1);
    assert(a.tabs[SEARCH].songs[0].favorite && !a.tabs[VIDEOS].songs[0].favorite);
    catalog_open(&a, "songs", "Songs");
    deliver("songs", 0, "{\"data\":[{\"id\":\"31\",\"type\":\"songs\","
                        "\"attributes\":{\"name\":\"No flag\"}}]}");
    assert(a.tabs[LIBRARY].songs[0].favorite);
    player_favorite(&a, "31", false);
    assert(favorites->n == 1 && favorites->songs[0].local_favorite && !apple_favorite(&a, "31"));
    assert(!a.tabs[TOP].songs[0].favorite && !a.tabs[SEARCH].songs[0].favorite);
    favorites->songs[favorites->n++] = (struct song){.id = "32", .name = "Cached"};
    catalog_open(&a, "songs", "Songs");
    deliver("songs", 0, "{\"data\":[{\"id\":\"31\",\"type\":\"songs\","
                        "\"attributes\":{\"name\":\"Legacy\",\"inFavorites\":false}},"
                        "{\"id\":\"32\",\"type\":\"songs\","
                        "\"attributes\":{\"name\":\"Cached\",\"inFavorites\":false}}]}");
    assert(favorites->n == 1 && favorites->songs[0].local_favorite);
}
struct hub_reply {
    void (*done)(void *, json_t *);
    void *arg;
};
static const char playlists[] =
    "{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.mine\","
    "\"attributes\":{\"name\":\"Mine\",\"canEdit\":true}},"
    "{\"type\":\"library-playlists\",\"id\":\"p.read\","
    "\"attributes\":{\"name\":\"Read only\",\"canEdit\":false}},"
    "{\"type\":\"library-playlists\",\"id\":\"p.unknown\","
    "\"attributes\":{\"name\":\"Unknown\",\"canEdit\":\"true\"}}]}";

static void navigation(void) {
    static struct controls c;
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    a.controls = &c;
    a.page = SEARCH;
    browsing = true;
    direct = false;
    struct list *l = &a.tabs[LIBRARY];
    const char *songs = "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"One\"}},"
                        "{\"type\":\"songs\",\"id\":\"12\",\"attributes\":{\"name\":\"Two\"}},"
                        "{\"type\":\"songs\",\"id\":\"13\",\"attributes\":{\"name\":\"Three\"}}]}";
    const char *albums = "{\"data\":[{\"type\":\"library-albums\",\"id\":\"l.1\",\"attributes\":{\"name\":\"A\"}},"
                         "{\"type\":\"library-albums\",\"id\":\"l.2\",\"attributes\":{\"name\":\"B\"}}]}";
    const char *first = "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"One\"}}],"
                        "\"next\":\"?offset=1\"}";
    catalog_open(&a, "songs", "All songs");
    deliver("songs", 0, songs);
    a.cider_view.lib_sort = CIDER_SORT_ARTIST;
    a.cider_view.lib_desc = a.cider_view.lib_favs_only = true;
    l->first = 1;
    l->selected = 2;
    catalog_open(&a, "albums", "Albums");
    assert(!a.cider_view.lib_favs_only && c.nav == 2);
    a.cider_view.lib_sort = CIDER_SORT_NAME;
    a.cider_view.lib_desc = false;
    a.cider_view.lib_list_mode = true;
    deliver("albums", 0, albums);
    l->first = 1;
    assert(catalog_expand(&a, 1) && c.nav == 3);
    deliver("albums/l.2/tracks", 0, songs);
    history_go(&a, c.nav - 1);
    deliver("albums", 0, albums);
    assert(l->first == 1 && l->selected == 1 && c.nav == 2 && c.last == 3);
    history_go(&a, c.nav - 1);
    assert(!strcmp(a.library_title, "All songs") && a.cider_view.lib_favs_only &&
           a.cider_view.lib_desc && !a.cider_view.lib_list_mode && a.cider_view.lib_sort == CIDER_SORT_ARTIST);
    deliver("songs", 0, first);
    assert(l->n == 1 && !l->first && !l->selected && c.restoring_rows);
    deliver("songs", 1, "{\"error\":\"interrupted\"}");
    assert(a.next_offset == 1 && !a.getting_library && c.restoring_rows);
    refresh(&a);
    // A new ordering moves the selected ID. The scroll model remains independent.
    deliver("songs", 1, "{\"data\":[{\"type\":\"songs\",\"id\":\"13\",\"attributes\":{\"name\":\"Three\"}},"
                       "{\"type\":\"songs\",\"id\":\"12\",\"attributes\":{\"name\":\"Two\"}}]}");
    assert(l->first == 1 && l->selected == 1 && !c.restoring_rows && !callback);
    history_go(&a, c.nav + 1);
    assert(a.cider_view.lib_list_mode && !a.cider_view.lib_desc && !a.cider_view.lib_favs_only);
    // Forward before the album index arrives. A late reply must not restore its cursor.
    struct hub_reply late = {callback, callback_arg};
    callback = NULL;
    history_go(&a, c.nav + 1);
    json_t *old = json_loads(albums, 0, NULL);
    late.done(late.arg, old);
    json_decref(old);
    assert(c.nav == 3 && !l->n && !strcmp(a.library_title, "B"));
    deliver("albums/l.2/tracks", 0, songs);
    history_go(&a, c.nav - 1);
    deliver("albums", 0, albums);
    assert(l->selected == 1 && l->first == 1);
    catalog_show(&a, "123", CATALOG_ARTIST_ID);
    catalog_show(&a, "456", CATALOG_ALBUM_ID);
    assert(c.nav == 4 && c.last == 4);
    history_go(&a, c.nav - 1);
    assert(a.catalog_mode && !strcmp(a.catalog_artist_id, "123") && c.nav == 3);
    unsigned generation = a.library_generation;
    history_go(&a, c.nav - 1);
    assert(a.page == LIBRARY && l->selected == 1 && l->first == 1 && !callback);
    assert(a.library_generation == generation);
    history_go(&a, c.nav + 1);
    assert(a.catalog_mode && c.nav == 3);
    a.offline = true;
    history_go(&a, c.nav + 1);
    assert(c.nav == 3 && a.catalog_mode && !callback);
    a.offline = false;
    history_go(&a, c.nav + 1);
    assert(!a.catalog_mode && c.nav == 4 && c.last == 4);
    catalog_open(&a, "playlists", "Playlists");
    deliver("playlists", 0, playlists);
    assert(catalog_expand(&a, 0) && a.playlist_editable);
    const char *repeated = "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"First\"}},"
                           "{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"Again\"}}]}";
    deliver("playlists/p.mine/tracks", 0, repeated);
    assert(a.playlist_complete);
    l->selected = 1;
    navigate(&a, QUEUE);
    history_go(&a, c.nav - 1);
    assert(!a.playlist_editable && !a.playlist_complete);
    deliver("playlists/p.mine/tracks", 0, repeated);
    assert(!a.playlist_editable && !a.playlist_complete && l->selected == 1);
    // The account boundary drops private routes in both directions.
    history_go(&a, c.nav - 1);
    deliver("playlists", 0, playlists);
    ++a.snapshot_epoch;
    history_forget_library(&a);
    assert(!*a.library_route && !*a.library_title && c.nav == 3 && c.last == 4);
    history_go(&a, c.nav - 1);
    assert(a.page == CATALOG && !a.catalog_mode && c.nav == 2);
    history_go(&a, c.nav - 1);
    assert(a.catalog_mode && c.nav == 1);
    history_go(&a, c.nav - 1);
    assert(a.page == SEARCH && !c.nav && !callback);

    catalog_open(&a, "favorites/songs", "Favorites");
    deliver("favorite-playlists", 0, "{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.system\","
                                    "\"attributes\":{\"name\":\"Favorite Songs\",\"canEdit\":false}}]}");
    deliver("playlists/p.system/tracks", 0, songs);
    l->selected = l->first = 2;
    catalog_open(&a, "albums", "Albums");
    deliver("albums", 0, albums);
    history_go(&a, c.nav - 1);
    // Resolve the logical favorite collection again instead of replaying p.system.
    deliver("favorite-playlists", 0, "{\"data\":[{\"type\":\"library-playlists\",\"id\":\"p.new\","
                                    "\"attributes\":{\"name\":\"Favorite Songs\",\"canEdit\":false}}]}");
    deliver("playlists/p.new/tracks", 0, "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"One\"}},"
                                       "{\"type\":\"songs\",\"id\":\"12\",\"attributes\":{\"name\":\"Two\"}}],"
                                       "\"next\":\"?offset=2\"}");
    assert(c.restoring_rows && l->n == 2);
    l->first = l->selected = 1; // Manual navigation wins over a pending restoration.
    deliver("playlists/p.new/tracks", 2, "{\"data\":[{\"type\":\"songs\",\"id\":\"13\","
                                       "\"attributes\":{\"name\":\"Three\"}}]}");
    assert(!c.restoring_rows && l->first == 1 && l->selected == 1);
    catalog_open(&a, "editable", "Choose a playlist");
    deliver("editable", 0, playlists);
    navigate(&a, QUEUE);
    assert(c.nav == 2 && c.last == 2);
    ++a.snapshot_epoch; // Also guard a jump before the explicit reset hook.
    history_go(&a, c.nav - 1);
    assert(!c.nav && a.page == SEARCH && !callback);

    // An ordinary Songs view need not wait for the tail of a large library.
    a.cider_view = (struct cider_view_state){0};
    a.tabs[FAVORITES].n = 0;
    a.visible = 1;
    catalog_open(&a, "songs", "Songs");
    deliver("songs", 0, songs);
    l->first = l->selected = 1;
    catalog_open(&a, "podcasts", "Podcasts");
    history_go(&a, c.nav - 1);
    const char *two = "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"One\"}},"
                      "{\"type\":\"songs\",\"id\":\"12\",\"attributes\":{\"name\":\"Two\",\"inFavorites\":true}}],"
                      "\"next\":\"?offset=2\"}";
    const char *third = "{\"data\":[{\"type\":\"songs\",\"id\":\"13\","
                        "\"attributes\":{\"name\":\"Three\",\"inFavorites\":true}}]}";
    deliver("songs", 0, two);
    assert(!c.restoring_rows && l->first == 1 && l->selected == 1 && a.getting_library);
    deliver("songs", 2, third);
    a.cider_view.lib_favs_only = true;
    l->selected = 2;
    catalog_open(&a, "podcasts", "Podcasts");
    history_go(&a, c.nav - 1);
    deliver("songs", 0, two);
    assert(!l->songs[0].favorite && l->songs[1].favorite && c.restoring_rows);
    l->selected = 1; // Songs automatically skips the non-favorite first row.
    deliver("songs", 2, third);
    assert(l->selected == 2 && l->first == 1 && !c.restoring_rows);

    // Keep the most recent 32 locations, including offline browser panes.
    a.offline = true;
    a.tabs[FILES].n = 3;
    for (int i = 0; i < 40; ++i) {
        catalog_open(&a, i % 2 ? "genres" : "artists", "Browse");
        snprintf(a.browser.selected, sizeof a.browser.selected, "Group %d", i);
        COPY(a.browser.filter, "Group");
        a.browser.songs = a.browser.collapsed = true;
        a.browser.offset = i * 40;
        l->first = 1;
        l->selected = 2;
    }
    assert(c.nav == 31 && c.last == 31 && !callback);
    for (int i = 38; i >= 8; --i) {
        history_go(&a, c.nav - 1);
        char expected[32];
        snprintf(expected, sizeof expected, "Group %d", i);
        assert(!strcmp(a.browser.selected, expected) && !strcmp(a.browser.filter, "Group"));
        assert(a.browser.songs && a.browser.collapsed && a.browser.offset == i * 40);
        assert(l->first == 1 && l->selected == 2 && !callback);
    }
    assert(!c.nav);
    puts("Bounded library and catalog history, pagination, account reset and offline navigation passed.");
}

static void playlist_access(void) {
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    browsing = true;
    struct list *l = &a.tabs[LIBRARY];
    const char *route = "playlists/p.mine/tracks";
    const char *one = "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"First\"}}]}";
    direct = true;
    catalog_open(&a, "playlists", "Playlists");
    deliver("playlists", 0, playlists);
    assert(!l->songs[0].playlist_editable);
    direct = false;
    refresh(&a);
    deliver("playlists", 0, playlists);
    assert(l->n == 3 && l->songs[0].playlist_editable && !l->songs[1].playlist_editable &&
           !l->songs[2].playlist_editable && !a.playlist_editable);
    refresh(&a);
    assert(!l->songs[0].playlist_editable);
    deliver("playlists", 0, playlists);
    assert(catalog_expand(&a, 0) && a.playlist_editable && !a.playlist_complete);
    deliver(route, 0, "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"First\"}}],"
                      "\"next\":\"?offset=1\"}");
    assert(a.getting_library && !a.playlist_complete);
    deliver(route, 1, "{\"data\":[{\"type\":\"library-songs\",\"attributes\":{\"name\":\"Repeat\","
                      "\"playParams\":{\"catalogId\":\"11\"}}}]}");
    assert(a.playlist_complete && a.playlist_editable && l->n == 2 &&
           !strcmp(l->songs[0].id, l->songs[1].id) && !strcmp(l->songs[1].name, "Repeat"));

    // Revalidating after an edit keeps permission but invalidates the old sequence.
    ++a.library_generation;
    refresh(&a);
    assert(a.playlist_editable && !a.playlist_complete && l->n == 2);
    deliver(route, 0, "{\"error\":\"failed\"}");
    assert(!a.playlist_complete && l->n == 2);
    refresh(&a);
    deliver(route, 0, "{\"incomplete\":true,\"data\":[{\"type\":\"songs\",\"id\":\"9\","
                      "\"attributes\":{\"name\":\"Nine\"}}],\"next\":\"?offset=1\"}");
    deliver(route, 1, one);
    assert(!a.playlist_complete && a.library_incomplete && l->n == 2);
    refresh(&a);
    deliver(route, 0, "{\"data\":[{\"type\":\"songs\",\"id\":\"11\",\"attributes\":{\"name\":\"First\"}},"
                      "{\"type\":\"library-songs\",\"attributes\":{\"name\":\"No catalog ID\"}},"
                      "{\"type\":\"library-albums\",\"id\":\"l.1\",\"attributes\":{\"name\":\"Wrong type\"}}]}");
    assert(!a.playlist_complete && a.library_incomplete && l->n == 1);
    refresh(&a);
    deliver(route, 0, "{\"data\":[],\"next\":\"?offset=50\"}");
    deliver(route, 50, one);
    assert(!a.playlist_complete && a.library_incomplete);
    refresh(&a);
    deliver(route, 0, "{\"data\":[],\"next\":\"?offset=0\"}");
    assert(!a.playlist_complete && a.library_incomplete);
    refresh(&a);
    deliver(route, 0, one);
    assert(a.playlist_complete && !a.library_incomplete);

    // Revisiting the same route must not adopt an older in-flight refresh.
    refresh(&a);
    struct hub_reply old = {callback, callback_arg};
    callback = NULL;
    catalog_open(&a, "playlists", "Playlists");
    assert(!a.playlist_editable && !a.playlist_complete);
    deliver("playlists", 0, playlists);
    assert(catalog_expand(&a, 0) && callback && a.playlist_editable);
    json_t *late = json_loads(one, 0, NULL);
    old.done(old.arg, late);
    json_decref(late);
    assert(!l->n && !a.playlist_complete && a.getting_library);
    ++a.snapshot_epoch;
    deliver(route, 0, one);
    assert(!l->n && !a.playlist_editable && !a.playlist_complete && !a.getting_library);

    catalog_open(&a, "playlists", "Playlists");
    deliver("playlists", 0, playlists);
    assert(catalog_expand(&a, 0) && a.playlist_editable);
    COPY(a.library_route, "playlists/p.read/tracks");
    deliver(route, 0, one);
    assert(!l->n && !a.playlist_editable && !a.playlist_complete && !a.getting_library);
}
static struct hub_reply replies[HUB_COUNT];
bool firefox_editorial(struct firefox *ff, const char *name, void (*done)(void *, json_t *), void *arg) {
    assert(ff == a.ff);
    int i = !strcmp(name, "home") ? HUB_HOME : !strcmp(name, "new") ? HUB_NEW : HUB_RADIO;
    assert(!replies[i].done);
    replies[i] = (struct hub_reply){done, arg};
    return true;
}
static void hub_done(int hub, const char *title) {
    struct hub_reply r = replies[hub];
    assert(r.done);
    replies[hub] = (struct hub_reply){0};
    json_t *data = title ? json_pack("{s:[{s:s,s:[{s:s,s:s,s:s}]}]}", "shelves", "title", title,
                                     "items", "id", "12", "name", "Song", "type", "songs") : NULL;
    r.done(r.arg, data);
    json_decref(data);
}
static const char *disk_event(void) {
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a.ring,&tag,&result,&more,true) == 1);
    assert(!more && tag >= SNAPSHOT_FIRST && tag < SNAPSHOT_END);
    const char *key = snapshot_event(&a, tag, result);
    if (key) {
        editorial_cached(&a,key);
        if (a.page==LIBRARY) catalog_cached(&a,key);
    }
    return key;
}
static void expect_page(const char *key) {
    const char *loaded = disk_event();
    assert(loaded && !strcmp(loaded, key));
}
static void snapshots(void) {
    lists_close(&a);
    memset(&a,0,sizeof a);
    assert(lists_init(&a));
    a.ring=ring_open(false);
    assert(a.ring);
    a.ff=(struct firefox *)&a;
    COPY(a.cache,dir);
    direct=false;
    browsing=true;
    a.editorial=editorial_open();
    assert(a.editorial);
    snapshots_open(&a,dir,"th");
    assert(a.snapshots);
    json_t *preview = json_loads(playlists, 0, NULL);
    snapshot_save(&a, "playlists", preview);
    json_decref(preview);
    assert(!disk_event());
    snapshots_close(&a);
    snapshots_open(&a,dir,"th");
    catalog_open(&a, "playlists", "Playlists");
    expect_page("playlists");
    assert(a.tabs[LIBRARY].n == 3 && !a.tabs[LIBRARY].songs[0].playlist_editable);
    struct hub_reply pending = {callback, callback_arg};
    callback = NULL;
    assert(catalog_expand(&a, 0) && !a.playlist_editable);
    pending.done(pending.arg, NULL);
    deliver("playlists/p.mine/tracks", 0, "{\"data\":[]}");
    assert(!a.playlist_complete && !a.playlist_editable);
    editorial_load(&a,HUB_HOME,false);
    editorial_load(&a,HUB_HOME,false);
    editorial_load(&a,HUB_NEW,false);
    editorial_load(&a,HUB_RADIO,false);
    hub_done(HUB_RADIO,"Radio");
    hub_done(HUB_NEW,"New");
    hub_done(HUB_HOME,"Home");
    for (int i=0;i<3;++i) assert(!disk_event());
    catalog_open(&a,"songs","Songs");
    struct hub_reply first = {callback,callback_arg};
    callback=NULL;
    catalog_open(&a,"albums","Albums");
    deliver("albums",0,"{\"data\":[{\"type\":\"library-albums\",\"id\":\"l.2\",\"attributes\":{\"name\":\"Album\"}}]}");
    json_t *songs=json_loads("{\"data\":[{\"type\":\"songs\",\"id\":\"42\",\"attributes\":{\"name\":\"First\",\"inFavorites\":true}}]}",0,NULL);
    first.done(first.arg,songs);
    assert(!a.getting_library && !strcmp(a.tabs[LIBRARY].songs[0].name,"Album"));
    assert(!disk_event() && !disk_event());
    struct stat st;
    assert(!stat("pages-v1/songs.json",&st) && !(st.st_mode & 077));
    snapshots_close(&a);
    editorial_forget(&a);
    snapshots_open(&a,dir,"th");
    editorial_load(&a,HUB_HOME,false);
    expect_page("home");
    struct editorial_hub *home=&a.editorial->hubs[HUB_HOME];
    assert(home->loading && !strcmp(home->shelves[0].title,"Home"));
    hub_done(HUB_HOME,NULL);
    assert(home->failed && home->n_shelves==1);
    catalog_open(&a,"songs","Songs");
    expect_page("songs");
    assert(a.getting_library && a.tabs[LIBRARY].n==1 && !a.tabs[FAVORITES].n);
    deliver("songs",0,"{\"data\":[{\"type\":\"songs\",\"id\":\"43\",\"attributes\":{\"name\":\"Fresh\"}}]}");
    assert(!disk_event() && !strcmp(a.tabs[LIBRARY].songs[0].name,"Fresh"));
    snapshots_close(&a);
    char other[PATH_MAX];
    assert(snprintf(other,sizeof other,"%s/other",dir)<PATH_MAX && !mkdir(other,0700));
    snapshots_open(&a,other,"th");
    assert(!snapshot_get(&a,"songs") && !disk_event() && !snapshot_get(&a,"songs"));
    snapshots_close(&a);
    assert(!rmdir(other));
    snapshots_open(&a,dir,"us");
    assert(!snapshot_get(&a,"songs") && !disk_event() && !snapshot_get(&a,"songs"));
    snapshots_close(&a);
    snapshots_open(&a,dir,"th");
    assert(!snapshot_get(&a,"songs"));
    snapshot_save(&a,"songs",songs); // Live result wins a disk race.
    assert(!disk_event() && !disk_event());
    assert(json_equal(snapshot_get(&a,"songs"),songs));
    a.guest=true;
    assert(!snapshot_get(&a,"songs"));
    a.guest=false;
    snapshot_save(&a,"songs",songs);
    editorial_load(&a,HUB_HOME,true);
    clear_cache(&a);
    hub_done(HUB_HOME,"Live");
    assert(home->loaded && !strcmp(home->shelves[0].title,"Live"));
    // Both the pending Songs write and Home read must be ignored.
    assert(!disk_event() && !disk_event());
    assert(access("pages-v1/songs.json",F_OK) && !snapshot_get(&a,"home"));
    // Real io_uring round trip with a full first page. No timing threshold
    // since CI machines have different storage and scheduling latency.
    json_t *full=json_pack("{s:[],s:s}","data","next","?offset=50");
    for (int i=0; i<50; ++i) {
        char id[16];
        snprintf(id,sizeof id,"%d",i+100);
        json_t *row=json_pack("{s:s,s:s,s:{s:s,s:s,s:s,s:i}}","id",id,"type","songs","attributes",
                              "name","Song","artistName","Artist","albumName","Album","durationInMillis",233000);
        assert(row && !json_array_append_new(json_object_get(full,"data"),row));
    }
    snapshot_save(&a,"songs",full);
    assert(!disk_event());
    snapshots_close(&a);
    snapshots_open(&a,dir,"th");
    struct timespec start,end;
    clock_gettime(CLOCK_MONOTONIC,&start);
    catalog_open(&a,"songs","Songs");
    expect_page("songs");
    clock_gettime(CLOCK_MONOTONIC,&end);
    assert(a.getting_library && a.tabs[LIBRARY].n==50 && !a.next_offset);
    printf("50 cached library rows ready in %.3f ms with refresh pending.\n",
           (end.tv_sec-start.tv_sec)*1e3+(end.tv_nsec-start.tv_nsec)*1e-6);
    // A live chain can grow beyond the preview. The first four pages
    // must restore in one disk read without skipping a live offset.
    for (unsigned p = 0; p < 5; ++p) {
        json_t *rows = json_object_get(full, "data");
        for (unsigned j = 0; j < 50; ++j)
            json_object_set_new(json_array_get(rows, j), "id", json_sprintf("%u", 100 + 50 * p + j));
        if (p == 4) json_object_del(full, "next");
        else json_object_set_new(full, "next", json_sprintf("?offset=%u", (p + 1) * 50));
        char *encoded = json_dumps(full, JSON_COMPACT);
        assert(encoded);
        deliver("songs", 50 * p, encoded);
        free(encoded);
        if (!p) {
            assert(!disk_event());
            snapshot_library(&a, "songs", full, a.library_generation - 1, 50, 100);
            snapshot_library(&a, "songs", full, a.library_generation, 100, 150);
            assert(json_array_size(json_object_get(snapshot_get(&a, "songs"), "data")) == 50);
        }
    }
    assert(!disk_event() && a.tabs[LIBRARY].n == 250 && !callback);
    snapshots_close(&a);
    snapshots_open(&a,dir,"th");
    clock_gettime(CLOCK_MONOTONIC,&start);
    catalog_open(&a,"songs","Songs");
    expect_page("songs");
    clock_gettime(CLOCK_MONOTONIC,&end);
    assert(a.getting_library && a.tabs[LIBRARY].n == 200 && !a.next_offset && !requested_offset);
    assert(!strcmp(a.tabs[LIBRARY].songs[199].id, "299"));
    printf("200 cached library rows ready in %.3f ms with refresh pending.\n",
           (end.tv_sec-start.tv_sec)*1e3+(end.tv_nsec-start.tv_nsec)*1e-6);
    // Going back while the first live request is still out can reuse the
    // disk preview and coalesce the read, without consuming the live restore.
    static struct controls prefs;
    a.controls = &prefs;
    prefs.history_epoch = a.snapshot_epoch;
    a.tabs[LIBRARY].first = 130;
    a.tabs[LIBRARY].selected = 185;
    catalog_open(&a, "podcasts", "Podcasts");
    history_go(&a, prefs.nav - 1);
    assert(a.getting_library && prefs.restoring_rows && a.tabs[LIBRARY].n == 200);
    assert(a.tabs[LIBRARY].first == 130 && a.tabs[LIBRARY].selected == 185);
    deliver("songs",0,"{\"data\":[]}");
    assert(!disk_event() && !a.tabs[LIBRARY].n && !prefs.restoring_rows);
    assert(!a.tabs[LIBRARY].first && !a.tabs[LIBRARY].selected);
    json_decref(full);
    snapshots_close(&a);
    prefs.view.no_history=true;
    snapshots_open(&a,dir,"th");
    assert(access("pages-v1/songs.json",F_OK));
    snapshot_save(&a,"songs",songs);
    catalog_open(&a, "songs", "Songs");
    prefs.view.no_history=false;
    deliver("songs", 0, "{\"data\":[{\"id\":\"333\",\"type\":\"songs\",\"attributes\":{\"name\":\"Private\"}}]}");
    assert(a.tabs[LIBRARY].n == 1);
    assert(!snapshot_get(&a,"songs"));
    snapshot_save(&a,"songs",songs);
    assert(!disk_event());
    snapshots_close(&a);
    assert(!chmod("pages-v1/songs.json",0644));
    snapshots_open(&a,dir,"th");
    assert(!snapshot_get(&a,"songs"));
    snapshots_close(&a);
    editorial_forget(&a);
    a.page=DISCOVER;
    editorial_after_login(&a);
    assert(home->loading && !home->n_shelves);
    hub_done(HUB_HOME,"Welcome back");
    assert(home->loaded && home->n_shelves==1);
    a.page=LIBRARY;
    editorial_after_login(&a);
    assert(a.getting_library);
    deliver("songs",0,"{\"data\":[]}");
    a.offline=true;
    clear_cache(&a);
    assert(access("pages-v1/songs.json",F_OK));
    json_decref(songs);
    snapshots_close(&a);
    editorial_close(a.editorial);
    ring_close(a.ring);
    assert(!rmdir("pages-v1"));
    puts("Concurrent hubs, late library pages, private disk previews, revalidation and cache invalidation passed.");
}

void player_continue_autoplay(struct app *app) {
    assert(app == &a && a.tabs[QUEUE].n == 2 && a.queued[1] == Q_AUTO);
    ++continued;
}
static void prepare_suggestions(void) {
    static struct controls prefs;
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    a.controls = &prefs;
    a.have_song = a.started = a.remote = prefs.view.autoplay = true;
    a.speed = 1;
    a.local.automix = MIX_DEFAULTS;
    a.local.automix.enabled = true;
    a.local.automix.skips = false;
    a.current = (struct song){.id="771",.name="Last",.artist_id="771"};
    queue_station(&a, &a.current);
    suggestions = continued = 0;
    catalog_prepare_autoplay(&a);
    catalog_prepare_autoplay(&a);
    assert(suggestions == 1 && a.autoplay.loading && !planned_fade(&a));
}
static void suggestion_reply(void) {
    const unsigned char result[] = "{\"results\":["
        "{\"wrapperType\":\"track\",\"kind\":\"song\",\"trackId\":771,\"trackName\":\"Last\"},"
        "{\"wrapperType\":\"track\",\"kind\":\"song\",\"trackId\":999,\"trackName\":\"Next\"},"
        "{\"wrapperType\":\"track\",\"kind\":\"song\",\"trackId\":999,\"trackName\":\"Next\"}]}";
    catalog_lookup(&a, suggested_version, result, sizeof result-1);
}
static void autoplay(void) {
    prepare_suggestions();
    suggestion_reply();
    assert(!continued && a.tabs[QUEUE].n == 1 && a.autoplay.count == 1);
    assert(planned_fade(&a) == 4000);
    a.local.automix.autoplay = false;
    assert(!planned_fade(&a));
    a.local.automix.autoplay = true;
    a.speed = 2;
    assert(!planned_fade(&a));
    a.speed = 1;
    catalog_autoplay(&a);
    assert(continued == 1 && suggestions == 1 && planned_fade(&a) == 4000);
    suggestion_reply();
    assert(continued == 1);

    prepare_suggestions();
    catalog_autoplay(&a); // natural end before the lookup finishes
    assert(!continued && suggestions == 1);
    suggestion_reply();
    assert(continued == 1);

    for (int i = 0; i < 5; ++i) {
        prepare_suggestions();
        catalog_autoplay(&a);
        if (!i) ++a.snapshot_epoch;
        if (i == 1) ++a.play_count;
        if (i == 2) a.controls->view.autoplay = false;
        if (i == 3) assert(queue_suggest(&a, &(struct song){.id="800",.name="Other"}));
        if (i == 4) forget_autoplay(&a);
        suggestion_reply();
        assert(!continued && a.tabs[QUEUE].n == 1 + (i == 3));
    }
    prepare_suggestions();
    catalog_lookup(&a, suggested_version, NULL, 0);
    catalog_prepare_autoplay(&a);
    assert(suggestions == 1 && !a.autoplay.loading);
    catalog_autoplay(&a);
    assert(suggestions == 2);
    suggestion_reply();
    assert(continued == 1);
    lists_close(&a);
    puts("Autoplay lead, natural end, exclusions and stale request guards passed.");
}
int main(void) {
    const char *tmp = getenv("TMPDIR");
    assert(snprintf(dir, sizeof dir, "%s/pear-chart-XXXXXX", tmp && *tmp == '/' ? tmp : "/tmp") < PATH_MAX);
    assert(mkdtemp(dir) && !chdir(dir));
    const char *path = "native-top-us.json";
    start(DISCOVER);
    assert(requests == 1 && a.load_chart);
    received(&a,-1,1,chart,sizeof chart-1);
    drain(2);
    assert(!a.load_chart && !access(path,F_OK));
    finish();
    start(TOP);
    drain(2);
    assert(!requests && a.tabs[TOP].n == 1 && a.tabs[DISCOVER].n == 1);
    assert(!strcmp(a.tabs[DISCOVER].songs[0].name,"Test"));
    finish();
    struct timespec then[2] = {{1,0},{1,0}};
    assert(!utimensat(AT_FDCWD,path,then,0));
    start(DISCOVER);
    drain(2);
    assert(requests == 1 && a.load_chart && a.tabs[TOP].n == 1);
    finish();
    start(LIBRARY);
    drain(2);
    assert(!requests && a.tabs[TOP].n == 1);
    finish();
    start(TOP);
    COPY(a.market, "th");
    drain(2);
    assert(!a.tabs[TOP].n && !requests);
    finish();
    assert(!rename(path,"top-us.json"));
    start(TOP);
    drain(2);
    assert(a.tabs[TOP].n == 1 && requests == 1);
    direct = true;
    received(&a,-1,1,chart,sizeof chart-1);
    finish();
    assert(access(path,F_OK) && !unlink("top-us.json"));
    snapshots();
    assert(!rmdir(dir));
    a.page = SEARCH;
    a.play_first = true;
    received(&a, -2, 1, (const unsigned char *)"{\"results\":[]}", 14);
    assert(!a.play_first && !a.tabs[SEARCH].n);
    home_record();
    collections();
    navigation();
    playlist_access();
    favorite_flags();
    autoplay();
    puts("Live playlist permissions, duplicate positions, incomplete refresh and stale replies passed.");
    puts("Favorite collections, editable playlists, sparse scans and playlist fallback passed.");
    puts("Public chart cold start, disk hit, stale refresh, region and account isolation passed.");
}
