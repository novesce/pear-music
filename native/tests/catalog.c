// SPDX-License-Identifier: GPL-3.0-only
#include "apple_api.h"
#include "page_cache.h"
#include "editorial.h"
#include "firefox.h"
#include "library.h"
#include "controls.h"
#include <time.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app a;
static int requests;
static bool direct, browsing, importing;
static char route_name[176];
static unsigned requested_offset;
static void *callback_arg;
static void (*callback)(void *, json_t *);
static const unsigned char chart[] = "{\"feed\":{\"results\":[{\"id\":\"31\",\"name\":\"Test\"}]}}";
static char dir[PATH_MAX];

void navigate(struct app *app, enum page page) {
    assert(app == &a && page == CATALOG);
    a.page = page;
}
bool fetch(struct app *app, const char *url, int request, unsigned version) {
    assert(app == &a && request == CATALOG_LOOKUP && version && strstr(url, "lookup?id=123&entity=song"));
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
static void deliver(const char *route,unsigned offset,const char *data) {
    assert(callback && a.getting_library && !strcmp(route_name,route) && requested_offset==offset);
    void (*fn)(void *,json_t *)=callback;
    callback=NULL;
    json_t *obj=json_loads(data,JSON_REJECT_DUPLICATES,NULL);
    assert(obj);
    fn(callback_arg,obj);
    json_decref(obj);
}
static void collections(void) {
    lists_close(&a);
    memset(&a,0,sizeof a);
    assert(lists_init(&a));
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
        "\"attributes\":{\"name\":\"Good\",\"inFavorites\":true}}]}");
    assert(l->n==1 && !catalog_editable(&a,0));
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
        assert(l->n == 1569 && !strcmp(l->songs[1568].id,"2568"));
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
    deliver("songs",0,"{\"data\":[]}");
    assert(!disk_event() && !a.tabs[LIBRARY].n);
    json_decref(full);
    snapshots_close(&a);
    static struct controls prefs;
    a.controls=&prefs;
    prefs.view.no_history=true;
    snapshots_open(&a,dir,"th");
    assert(access("pages-v1/songs.json",F_OK));
    snapshot_save(&a,"songs",songs);
    prefs.view.no_history=false;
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
    collections();
    favorite_flags();
    puts("Favorite collections, editable playlists, sparse scans and playlist fallback passed.");
    puts("Public chart cold start, disk hit, stale refresh, region and account isolation passed.");
}
