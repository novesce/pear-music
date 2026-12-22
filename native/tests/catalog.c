// SPDX-License-Identifier: GPL-3.0-only
#include "apple_api.h"
#include "library.h"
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
static void (*callback)(void *, json_t *);
static const unsigned char chart[] = "{\"feed\":{\"results\":[{\"id\":\"31\",\"name\":\"Test\"}]}}";
static char dir[PATH_MAX];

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
    assert(browsing && app==&a && arg==&a && done && !callback);
    COPY(route_name,route);
    requested_offset=offset;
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
        if (matched && i == fav->n && i < CAP && *matched->name) {
            fav->songs[fav->n++] = *matched;
            fav->songs[i].favorite = true;
            fav->songs[i].local_favorite = false;
        }
    } else if (i < fav->n && !fav->songs[i].local_favorite) {
        memmove(&fav->songs[i], &fav->songs[i + 1], (size_t)(--fav->n - i) * sizeof *fav->songs);
    }
}
static void start(enum page page) {
    memset(&a, 0, sizeof a);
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
    fn(&a,obj);
    json_decref(obj);
}
static void collections(void) {
    memset(&a,0,sizeof a);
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
        "\"attributes\":{\"name\":\"Artist\",\"inFavorites\":true}}]}");
    assert(l->n==1 && !strcmp(l->songs[0].collection,"r.artist"));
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
}
static void favorite_flags(void) {
    memset(&a, 0, sizeof a);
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
