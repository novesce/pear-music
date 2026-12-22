// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "apple_api.h"
#include "library.h"
#include "controls.h"
#include "library_browser.h"
#include "queue.h"
#include "stream_plan.h"
#include "firefox.h"
#include "pages.h"
#include "page_cache.h"
#include "cover_cache.h"
#include <stdio.h>
#include <unistd.h>
#include <curl/curl.h>
#include <jansson.h>
#include <jpeglib.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <dirent.h>
#include <time.h>
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <sys/resource.h>
#include <sys/syscall.h>

static json_t *get(const json_t *obj, const char *field) { return json_object_get(obj, field); }
static const char *str(const json_t *obj, const char *field) {
    const char *s = json_string_value(get(obj, field));
    return s ? s : "";
}
bool song_id(const char *s) {
    return s && *s && s[0] != '0' && strlen(s) <= 20 && strspn(s, "0123456789") == strlen(s);
}
static int seconds(json_t *ms) {
    double d = json_number_value(ms);
    return d >= 1000 && d <= 86400000 ? (int)(d / 1000) : 0;
}
// A growing library gets an open-addressed index. Values are row + 1,
// so zero-initialized slots are empty. Collection IDs use distinct prefixes.
static const char *row_key(const struct song *s) {
    return *s->collection ? s->collection : s->id;
}
static int *id_slot(struct app *a, const char *id) {
    unsigned hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)id; *p; ++p)
        hash = (hash ^ *p) * 16777619u;
    unsigned mask = a->library_slots - 1, i = hash & mask;
    while (a->library_ids[i] &&
           strcmp(id, row_key(&a->tabs[LIBRARY].songs[a->library_ids[i] - 1])))
        i = (i + 1) & mask;
    return &a->library_ids[i];
}
static bool library_space(struct app *a, size_t count) {
    struct list *l = a->tabs + LIBRARY;
    if (!list_reserve(l, count)) return false;
    int slots = 512;
    while (slots < 2 * l->capacity) slots *= 2;
    if (a->library_slots != slots || a->library_revision != l->revision ||
        a->library_indexed != l->n || !l->n) {
        if (a->library_slots != slots) {
            int *table = calloc(slots, sizeof *table);
            if (!table) return false;
            free(a->library_ids);
            a->library_ids = table;
            a->library_slots = slots;
        } else memset(a->library_ids, 0, (size_t)slots * sizeof(int));
        for (int i = 0; i < l->n; ++i) {
            const char *key = row_key(l->songs + i);
            if (*key) *id_slot(a, key) = i + 1;
        }
    }
    return true;
}

static bool playlist_tracks(const struct app *a) {
    return a->library_kind == ALL_ROWS &&
           (!strncmp(a->library_route, "playlists/p.", 12) ||
            !strncmp(a->library_route, "catalog/playlists/pl.", 21));
}
static bool playlist_session(const struct app *a) {
    // Edits are submitted through Firefox. Direct API reads can belong
    // to another account, even when they describe the same playlist ID.
    return !a->offline && !a->guest && !apple_api_enabled(a);
}
static struct song *add(struct app *a, struct list *l, const char *id, const char *name, const char *artist,
                        const char *art, int duration, bool favorite) {
    if (!song_id(id) || !*name) return NULL;
    int *slot = l == a->tabs + LIBRARY ? id_slot(a, id) : NULL;
    // A playlist is an ordered sequence. Repeated catalog IDs are distinct
    // positions, including when two occurrences straddle a page boundary.
    if (slot && *slot && !playlist_tracks(a)) {
        struct song *old = l->songs + *slot - 1;
        old->favorite |= favorite;
        return old;
    }
    if (!slot)
        for (int i = 0; i < l->n; i++)
            if (!strcmp(id, l->songs[i].id)) {
                l->songs[i].favorite |= favorite;
                return &l->songs[i];
            }
    if (l->n >= l->capacity) return NULL;
    struct song *s = &l->songs[l->n++];
    if (slot) *slot = l->n;
    *s = (struct song){0};
    COPY(s->id, id);
    COPY(s->name, name);
    COPY(s->artist, artist);
    COPY(s->art, art);
    s->favorite = favorite;
    s->duration = duration;
    return s;
}
static void from_history(struct app *a, json_t *obj) {
    json_t *tracks = get(obj, "tracks");
    for (int k = 0; k < 2; k++) {
        struct list *l = &a->tabs[k ? FAVORITES : HISTORY];
        json_t *array = get(obj, k ? "favorites" : "events");
        size_t n = json_array_size(array);
        for (size_t i = 0; i < n && l->n < CAP; i++) {
            json_t *item = json_array_get(array, i);
            const char *id = k ? json_string_value(item) : str(item, "id");
            if (!song_id(id)) continue;
            json_t *s = get(tracks, id);
            // Pear's local library stores seconds. Apple returns milliseconds.
            double duration = json_number_value(get(s, "duration"));
            struct song *entry = add(a, l, id, str(s, "title"), str(s, "artist"), str(s, "artwork"),
                                     duration > 0 && duration <= 604800 ? (int)duration : 0,
                                     apple_favorite(a, id));
            if (entry && k) entry->local_favorite = true;
        }
    }
}
// Public charts use one reusable buffer, separate from private page
// previews. Leave the desktop client's chart and all search results alone.
struct chart_cache {
    char market[3], path[PATH_MAX], tmp[PATH_MAX];
    bool loading, fresh, writing;
    size_t bytes;
    unsigned char data[2 * MIB];
};
static bool charts(const struct app *a) {
    return a->page == TOP || a->page == DISCOVER;
}
static bool cache_directory(const char *path) {
    struct stat st;
    return path[0] == '/' && !lstat(path, &st) && S_ISDIR(st.st_mode) &&
           st.st_uid == getuid() && !(st.st_mode & 0022);
}
static bool chart_file(const char *path, struct stat *st) {
    return !lstat(path, st) && S_ISREG(st->st_mode) && st->st_uid == getuid() &&
           st->st_size > 0 && st->st_size <= 2 * MIB;
}
// Invalidate in-flight previews and artwork before dropping the RAM cache.
void clear_cache(struct app *a) {
    snapshots_clear(a);
    int removed = 0;
    DIR *d = cache_directory(a->cache) ? opendir(a->cache) : NULL;
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (n > 16 && !strncmp(e->d_name, "native-top-", 11) && !strcmp(e->d_name + n - 5, ".json") &&
            e->d_type != DT_DIR && !unlinkat(dirfd(d), e->d_name, 0))
            removed++;
    }
    if (d) closedir(d);
    int freed = 0;
    for (unsigned i = 0; i < ART; i++) {
        struct art *c = a->covers + i;
        if (c->pending || !*c->url) continue;
        c->url[0] = 0;
        c->ready = false;
        c->serial = 0;
        freed++;
    }
    snprintf(a->status, sizeof a->status, "Cleared page snapshots, %d %s and %d %s.", removed,
             removed == 1 ? "chart" : "charts", freed, freed == 1 ? "cover" : "covers");
    a->dirty = true;
}
static bool load_chart(struct app *a, struct chart_cache *c) {
    if (!c || !cache_directory(a->cache)) return false;
    char desktop[PATH_MAX];
    if (snprintf(c->path, sizeof c->path, "%s/native-top-%s.json", a->cache, a->market) >= PATH_MAX ||
        snprintf(desktop, sizeof desktop, "%s/top-%s.json", a->cache, a->market) >= PATH_MAX)
        return false;
    struct stat st, other;
    bool native = chart_file(c->path, &st);
    if (chart_file(desktop, &other) && (!native || st.st_mtime < other.st_mtime)) {
        st = other;
        COPY(c->path, desktop);
    } else if (!native) return false;
    COPY(c->market, a->market);
    time_t now = time(NULL);
    c->fresh = now >= st.st_mtime && difftime(now, st.st_mtime) < 7200;
    c->loading = ring_read_file(a->ring, c->path, c->data, sizeof c->data, CACHE_CHART);
    return c->loading;
}
static void save_chart(struct app *a, const unsigned char *data, size_t len) {
    struct chart_cache *c = a->chart;
    if (!c || c->loading || c->writing || a->guest || a->offline || !a->ring || !len ||
        len > sizeof c->data || apple_api_enabled(a) || a->cache[0] != '/' ||
        (mkdir(a->cache, 0700) && errno != EEXIST) || !cache_directory(a->cache))
        return;
    if (snprintf(c->path, sizeof c->path, "%s/native-top-%s.json", a->cache, a->market) >= PATH_MAX ||
        snprintf(c->tmp, sizeof c->tmp, "%s.%ld.%u.tmp", c->path, (long)getpid(), a->generation) >= PATH_MAX)
        return;
    struct stat st;
    if (lstat(c->path, &st) ? errno != ENOENT : !S_ISREG(st.st_mode) || st.st_uid != getuid()) return;
    memcpy(c->data, data, len);
    c->bytes = len;
    c->writing = ring_create_file(a->ring, c->tmp, c->data, (unsigned)len, CACHE_CHART);
}
void read_cache(struct app *a) {
    if (!a->guest) {
        char p[PATH_MAX + 64];
        a->chart = take(&a->storage, sizeof(struct chart_cache));
        // Start the small chart read or public request before importing the
        // larger desktop history. A missing file never delays networking.
        if (!load_chart(a, a->chart) && charts(a) && !a->offline && !a->load_chart) refresh(a);
        a->library = take(&a->storage, 8 * MIB);
        snprintf(p, sizeof p, "%s/library.json", a->root);
        if (a->library) ring_read_file(a->ring, p, a->library, 8 * MIB, CACHE_HISTORY);
    }
    static const char *const stations[][2] = {
        {"ra.978194965", "Apple Music 1"},        {"ra.1498155548", "Apple Music Hits"},
        {"ra.1498157166", "Apple Music Country"}, {"ra.1740613859", "Apple Music Club"},
        {"ra.1740614260", "Apple Music Chill"},   {"ra.1740613864", "Apple Música Uno"}};
    struct list *l = &a->tabs[RADIO];
    for (unsigned i = 0; i < LEN(stations); i++) {
        struct song *s = &l->songs[l->n++];
        COPY(s->id, stations[i][0]);
        COPY(s->name, stations[i][1]);
        COPY(s->artist, "Apple Music Radio");
    }
}
void cache_event(struct app *a, uint64_t tag, int len) {
    if (tag == CACHE_HISTORY) {
        if (len <= 0) return;
        json_t *obj = json_loadb(a->library, (size_t)len, JSON_REJECT_DUPLICATES, NULL);
        from_history(a, obj);
        library_import(a, obj);
        json_decref(obj);
        memset(a->library, 0, len);
    } else if (tag == CACHE_CHART && a->chart) {
        struct chart_cache *c = a->chart;
        if (c->writing) {
            c->writing = false;
            if ((len != (int)c->bytes || rename(c->tmp, c->path)) && len != -EEXIST) unlink(c->tmp);
            return;
        }
        if (!c->loading) return;
        c->loading = false;
        if (strcmp(c->market, a->market) || a->tabs[TOP].n) return;
        if (len > 0) received(a, -1, 0, c->data, (size_t)len);
        if ((!a->tabs[TOP].n || !c->fresh) && charts(a) && !a->load_chart && !a->offline)
            refresh(a);
    }
    a->dirty = true;
}
static bool collection_id(const char *id, const char *prefix) {
    return !strncmp(id,prefix,2) && id[2] && strlen(id)<=128 &&
        !id[2+strspn(id+2,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}
bool catalog_editable(const struct app *a, int index) {
    return !a->getting_library && a->library_kind==EDITABLE_ROWS &&
           !strcmp(a->library_route,"editable") && index>=0 && index<a->tabs[LIBRARY].n &&
           collection_id(a->tabs[LIBRARY].songs[index].collection,"p.");
}
static const char *label(json_t *a, json_t *other, const char *key) {
    const char *s=str(a,key);
    return *s?s:str(other,key);
}
static unsigned next_page(json_t *page,unsigned start) {
    // The API and Firefox projection produce only a normalized offset.
    // Never follow an opaque server-supplied URL from the app.
    const char *v=str(page,"next");
    if (strncmp(v,"?offset=",8)) return 0;
    v+=8;
    if (!*v || strlen(v)>10 || v[strspn(v,"0123456789")]) return 0;
    unsigned long n=strtoul(v,NULL,10);
    return n>start && n<=INT_MAX?(unsigned)n:0;
}
static bool favorite_list(json_t *item) {
    json_t *d=get(item,"attributes");
    const char *name=str(d,"name");
    if (!json_is_false(get(d,"canEdit")) || strcmp(str(item,"type"),"library-playlists") ||
        !collection_id(str(item,"id"),"p.")) return false;
    return !strcasecmp(name,"Favorite Songs") || !strcasecmp(name,"Favourite Songs") ||
           !strcmp(name,"เพลงโปรด") || !strcmp(name,"เพลงที่ชื่นชอบ") || !strcmp(name,"お気に入りの曲");
}
static void library_page(void *, json_t *);
static const char *library_key(struct app *a) {
    if (!*a->library_route || !strcmp(a->library_route, "genres") ||
        (a->library_kind == ALL_ROWS && !strcmp(a->library_route, "artists"))) return "songs";
    return a->library_route;
}
// The Favorites resolver can replace its route twice. History stores the
// user's collection, never the resolved account-specific playlist.
static const char *library_destination(const struct app *a) {
    if (a->library_kind == LOCATE_FAVORITES || a->library_kind == FAVORITE_TRACKS)
        return "favorites/songs";
    if (a->library_kind == FAVORITE_ROWS) {
        if (!strcmp(a->library_route, "albums")) return "favorites/albums";
        if (!strcmp(a->library_route, "artists")) return "favorites/artists";
        if (!strcmp(a->library_route, "playlists")) return "favorites/playlists";
        return "favorites/songs";
    }
    return *a->library_route ? a->library_route : "songs";
}

// Drop private entries on either side of the cursor without breaking
// Back/Forward between public artist and album pages.
static void prune_library_history(struct app *a) {
    struct controls *c = a->controls;
    if (!c) return;
    int out = 0, cursor = c->nav;
    for (int i = 0; i <= c->last; ++i) {
        if (i != cursor && c->pages[i] == LIBRARY) continue;
        if (i == cursor) c->nav = out;
        c->pages[out] = c->pages[i];
        c->catalog_history[out++] = c->catalog_history[i];
    }
    c->last = out - 1;
    memset(c->library_history, 0, sizeof c->library_history);
    c->restoring_rows = false;
    c->history_epoch = a->snapshot_epoch;
}

void history_forget_library(struct app *a) {
    prune_library_history(a);
    // A login can immediately refresh the visible page. Never send the
    // previous account's playlist ID with that request.
    if (a->controls) a->controls->cloud_count = 0;
    a->tabs[LIBRARY].n = a->tabs[LIBRARY].first = a->tabs[LIBRARY].selected = 0;
    a->library_route[0] = a->library_title[0] = 0;
    a->library_kind = ALL_ROWS;
    a->browser = (struct library_browser){0};
    a->playlist_editable = a->playlist_complete = a->library_incomplete = false;
    a->next_offset = 0;
    a->dirty = true;
}

static bool restoring_rows(const struct app *a) {
    const struct controls *c = a->controls;
    return c && c->restoring_rows && a->page == LIBRARY &&
           c->restore_generation == a->library_generation && c->history_epoch == a->snapshot_epoch;
}

// A user can move in the preview, or pick a different group, before the
// next network response. Do not pull them back on a later page.
static bool still_waiting(const struct app *a) {
    if (!restoring_rows(a)) return false;
    const struct controls *c = a->controls;
    const struct library_location *loc = &c->library_history[c->nav];
    const struct list *l = &a->tabs[LIBRARY];
    // The Songs table moves a hidden selection to the first visible
    // favorite as pages arrive. This adjustment is not a user choice.
    bool hidden = loc->favorites && !strcmp(a->library_route, "songs") &&
                  c->restore_selected >= 0 && c->restore_selected < l->n &&
                  !l->songs[c->restore_selected].favorite && !l->songs[c->restore_selected].local_favorite;
    return l->first == c->restore_first && (l->selected == c->restore_selected || hidden) &&
           loc->sort == a->cider_view.lib_sort && loc->descending == a->cider_view.lib_desc &&
           loc->favorites == a->cider_view.lib_favs_only && loc->list == a->cider_view.lib_list_mode &&
           (!browser_page(a) || (a->browser.offset == c->restore_offset &&
            a->browser.songs == loc->songs && !strcmp(a->browser.selected, loc->group) &&
            !strcmp(a->browser.filter, loc->filter)));
}

static void remember_page(struct app *a) {
    struct controls *c = a->controls;
    c->pages[c->nav] = a->page;
    if (a->page != LIBRARY || a->library_kind == EDITABLE_ROWS) return;
    struct library_location *loc = &c->library_history[c->nav];
    const struct list *l = &a->tabs[LIBRARY];
    // Rapid Back/Forward through a page still loading must not replace its
    // destination with the temporary empty list or a short disk preview.
    if (!still_waiting(a)) {
        loc->first = l->first;
        loc->selected = l->selected;
        loc->count = l->n;
        // In an unfiltered, unsorted Songs view a new page only appends.
        // Restore as soon as the old viewport and selection are available.
        if (!strcmp(library_destination(a), "songs") && !a->cider_view.lib_sort &&
            !a->cider_view.lib_desc && !a->cider_view.lib_favs_only && a->visible > 0) {
            int needed = l->first + a->visible;
            if (needed <= l->selected) needed = l->selected + 1;
            if (needed < l->n) loc->count = needed;
        }
        loc->key[0] = 0;
        if (l->selected >= 0 && l->selected < l->n)
            COPY(loc->key, row_key(&l->songs[l->selected]));
        loc->offset = browser_page(a) ? a->browser.offset : 0;
    }
    loc->generation = a->library_generation;
    COPY(loc->route, library_destination(a));
    COPY(loc->title, a->library_title);
    loc->sort = a->cider_view.lib_sort;
    loc->descending = a->cider_view.lib_desc;
    loc->favorites = a->cider_view.lib_favs_only;
    loc->list = a->cider_view.lib_list_mode;
    if (browser_page(a)) {
        COPY(loc->group, a->browser.selected);
        COPY(loc->filter, a->browser.filter);
        loc->songs = a->browser.songs;
        loc->collapsed = a->browser.collapsed;
    }
}

void history_push(struct app *a, enum page page) {
    struct controls *c = a->controls;
    if (!c || c->restoring_history) return;
    if (c->history_epoch != a->snapshot_epoch) history_forget_library(a);
    remember_page(a);
    c->restoring_rows = false;
    bool picker = a->page == LIBRARY && a->library_kind == EDITABLE_ROWS;
    if (!picker && c->nav == (int)LEN(c->pages) - 1) {
        memmove(c->pages, c->pages + 1, c->nav * sizeof *c->pages);
        memmove(c->catalog_history, c->catalog_history + 1, c->nav * sizeof *c->catalog_history);
        memmove(c->library_history, c->library_history + 1, c->nav * sizeof *c->library_history);
        --c->nav;
    }
    // A one-time playlist picker is replaced by the next destination.
    if (!picker) ++c->nav;
    if (c->nav < c->last)
        memset(c->library_history + c->nav + 1, 0, (c->last - c->nav) * sizeof *c->library_history);
    c->last = c->nav;
    c->pages[c->nav] = page;
    c->catalog_history[c->nav] = (struct catalog_location){0};
    c->library_history[c->nav] = (struct library_location){0};
}

static void restore_rows(struct app *a, bool preview) {
    if (!restoring_rows(a)) return;
    struct controls *c = a->controls;
    const struct library_location *loc = &c->library_history[c->nav];
    struct list *l = &a->tabs[LIBRARY];
    // The UI clamps offsets against each partial result. Wait for the
    // previous extent (including filtered/grid rows), or a shorter final page.
    bool missing = *loc->key && a->library_ids && a->library_indexed == l->n &&
                   a->library_revision == l->revision && !*id_slot(a, loc->key);
    if ((preview || a->next_offset || a->getting_library) && (l->n < loc->count || missing)) {
        // A shorter live first page can replace a full preview. Avoid
        // mistaking a layout clamp against that shorter list for input.
        if (!preview && l->n < loc->count) {
            l->first = 0;
            if (browser_page(a)) a->browser.offset = 0;
        }
        c->restore_first = l->first;
        c->restore_selected = l->selected;
        c->restore_offset = browser_page(a) ? a->browser.offset : 0;
        return;
    }
    if (l->n) {
        l->first = loc->first < 0 ? 0 : loc->first < l->n ? loc->first : l->n - 1;
        l->selected = loc->selected < 0 ? 0 : loc->selected < l->n ? loc->selected : l->n - 1;
        // Keep repeated playlist occurrences at their original position.
        if (*loc->key && strcmp(loc->key, row_key(&l->songs[l->selected]))) {
            for (int i = 0; i < l->n; ++i)
                if (!strcmp(loc->key, row_key(&l->songs[i]))) {
                    l->selected = i;
                    break;
                }
        }
        if (browser_page(a)) a->browser.offset = loc->offset;
    }
    // The first live page replaces the preview, even if it is shorter.
    c->restoring_rows = preview;
    c->restore_first = l->first;
    c->restore_selected = l->selected;
    c->restore_offset = loc->offset;
}
void catalog_cached(struct app *a, const char *key);

static void fetch_library(struct app *a) {
    if (a->getting_library || a->offline) return;
    const char *route = library_key(a);
    unsigned offset = a->next_offset;
    bool cacheable = a->library_kind == ALL_ROWS && !apple_api_enabled(a) &&
                     !a->guest && !(a->controls && a->controls->view.no_history);
    if (!offset && cacheable) catalog_cached(a, route);
    struct library_fetch *slot = NULL;
    bool others = false;
    for (unsigned i = 0; i < LEN(a->library_reads); i++) {
        struct library_fetch *q = a->library_reads + i;
        if (!q->owner) { if (!slot) slot = q; continue; }
        others = true;
        // Never promote a response from a previous visit into fresh edit
        // rights or a verified track list for a newly opened playlist.
        if (q->generation != a->library_generation &&
            (!strcmp(route, "playlists") || !strcmp(route, "editable") ||
             !strncmp(route, "playlists/", 10))) continue;
        if (q->epoch == a->snapshot_epoch && q->offset == offset && !strcmp(q->route,route) &&
            q->cacheable == cacheable) {
            q->generation = a->library_generation;
            a->getting_library = true;
            return;
        }
    }
    a->getting_library = true;
    if (!a->tabs[LIBRARY].n) COPY(a->status,"Opening Apple Library…");
    if (!slot) { a->library_deferred = true; return; }
    *slot = (struct library_fetch){.owner=a, .generation=a->library_generation, .offset=offset,
                                   .epoch=a->snapshot_epoch, .cacheable=cacheable};
    COPY(slot->route,route);
    if (apple_api_collection(a, route, offset, library_page, slot) || !slot->owner) return;
    slot->owner = NULL;
    // Direct REST has one response buffer. Retry the newest tab after
    // that read completes, without stalling navigation or changing accounts.
    if (others) { a->library_deferred = true; return; }
    a->getting_library = false;
    COPY(a->status,a->tabs[LIBRARY].n ? "Showing saved library." : "Could not start the library request. Try Refresh.");
}
static void locate_favorites(struct app *a,json_t *items,unsigned next) {
    // The automatic playlist includes favorites missing from Library Songs.
    size_t i;
    json_t *item;
    json_array_foreach(items,i,item) if (favorite_list(item)) {
        snprintf(a->library_route,sizeof a->library_route,"playlists/%s/tracks",str(item,"id"));
        a->library_kind=FAVORITE_TRACKS;
        break;
    }
    if (a->library_kind==LOCATE_FAVORITES) {
        if (next && a->library_scan<8) {
            a->next_offset=next;
            fetch_library(a);
            return;
        }
        COPY(a->library_route,"songs");
        a->library_kind=FAVORITE_ROWS;
    }
    a->library_scan=a->next_offset=0;
    fetch_library(a);
}

static void fill_meta(struct song *s, json_t *d, json_t *related) {
    if (!s) return;
    const char *rel = label(d, related, "releaseDate");
    if (*rel) {
        size_t n = strlen(rel);
        if (n >= 10 && rel[4] == '-' && rel[7] == '-')
            snprintf(s->year, sizeof s->year, "%.10s", rel);
        else
            snprintf(s->year, sizeof s->year, "%.4s", rel);
    }
    json_t *gn = get(d, "genreNames");
    if (!json_is_array(gn)) gn = get(related, "genreNames");
    const char *genre = json_is_array(gn) ? json_string_value(json_array_get(gn, 0)) : NULL;
    if (!genre || !*genre) genre = label(d, related, "primaryGenreName");
    if (genre && *genre) COPY(s->genre, genre);
    const char *cr = label(d, related, "contentRating");
    const char *ex = label(d, related, "trackExplicitness");
    if (!strcasecmp(cr, "explicit") || !strcasecmp(ex, "explicit")) s->explicit_flag = true;
}

static void apply_library(struct app *a, json_t *page, bool cached) {
    a->dirty = true;
    json_t *items=get(page,"data");
    if (!json_is_array(items)) {
        COPY(a->status, a->next_offset ? "Could not load the next page. Try Load more." :
             a->tabs[LIBRARY].n ? "Showing saved library." : "Could not load Apple Library. Try Refresh.");
        return;
    }
    struct list *l = &a->tabs[LIBRARY];
    if (!a->next_offset) l->n = l->first = l->selected = 0;
    unsigned next=next_page(page,a->next_offset);
    if (!cached) ++a->library_scan;
    if (a->library_kind==LOCATE_FAVORITES) {
        locate_favorites(a,items,next);
        return;
    }
    if (!library_space(a, l->n + json_array_size(items))) {
        COPY(a->status, "Library too large or out of memory. Loaded songs are still available.");
        return;
    }
    int previous=l->n;
    bool tracks = playlist_tracks(a);
    bool live_playlists = !cached && a->library_kind == ALL_ROWS &&
                          !strcmp(a->library_route, "playlists") && playlist_session(a);
    json_t *item;
    size_t i;
    json_array_foreach(items,i,item) {
        json_t *d=get(item,"attributes");
        const char *type=str(item,"type"), *cid=str(item,"id");
        if (tracks && strcmp(type, "songs") && strcmp(type, "library-songs")) continue;
        json_t *cat = !strcmp(type,"songs") ? item :
            json_array_get(get(get(get(item,"relationships"),"catalog"),"data"),0);
        json_t *related=get(cat,"attributes");
        json_t *flag=get(d,"inFavorites");
        if (!json_is_boolean(flag)) flag=get(related,"inFavorites");
        bool fav=a->library_kind==FAVORITE_TRACKS || json_is_true(flag);
        const char *id = str(cat, "id");
        if (!song_id(id)) id = str(get(d, "playParams"), "catalogId");
        // A stale offline title can be removed by an explicit negative flag.
        // Missing flags and older pages must not undo a confirmed heart.
        if (!cached && !fav && json_is_false(flag) && song_id(id) &&
            (!strcmp(type, "songs") || !strcmp(type, "library-songs"))) {
            const struct list *cached = &a->tabs[FAVORITES];
            for (int j = 0; j < cached->n; ++j)
                if (!cached->songs[j].favorite && !cached->songs[j].local_favorite &&
                    !strcmp(cached->songs[j].id, id)) {
                    player_favorite(a, id, false);
                    break;
                }
        }
        if (a->library_kind==FAVORITE_ROWS) {
            if (!json_is_boolean(flag)) a->library_incomplete=true;
            if (!fav) continue;
        }
        if (a->library_kind==EDITABLE_ROWS &&
            (strcmp(type,"library-playlists") || !json_is_true(get(d,"canEdit")))) continue;
        const char *name=label(d,related,"name");
        const char *artist=label(d,related,"artistName");
        const char *art=label(get(d,"artwork"),get(related,"artwork"),"url");
        if (!*name) continue;
        const char *prefix = !strcmp(type,"library-albums") ? "l." :
                             !strcmp(type,"library-artists") ? "r." :
                             !strcmp(type,"library-playlists") ? "p." : NULL;
        if (prefix) {
            if (!collection_id(cid,prefix)) continue;
            if (a->library_kind==FAVORITE_ROWS && strcmp(type+8,a->library_route)) continue;
            bool editable = live_playlists && *prefix == 'p' && json_is_true(get(d, "canEdit"));
            int *slot = id_slot(a, cid);
            if (*slot) {
                l->songs[*slot - 1].favorite |= fav;
                l->songs[*slot - 1].playlist_editable &= editable;
                continue;
            }
            struct song *entry=&l->songs[l->n++];
            *slot = l->n;
            *entry=(struct song){.favorite=fav, .playlist_editable=editable};
            COPY(entry->collection,cid);
            if (*prefix == 'r' && song_id(id)) COPY(entry->artist_id, id);
            COPY(entry->name,name);
            COPY(entry->artist,*artist?artist:label(d,related,"curatorName"));
            COPY(entry->art,art);
            fill_meta(entry, d, related);
            continue;
        }
        if (strcmp(type,"songs") && strcmp(type,"library-songs")) continue;
        if (a->library_kind==FAVORITE_ROWS && strcmp(a->library_route,"songs")) continue;
        int duration=seconds(get(d,"durationInMillis"));
        if (!duration) duration=seconds(get(related,"durationInMillis"));
        struct song *entry = add(a, l, id, name, artist, art, duration, fav || apple_favorite(a, id));
        if (!entry) continue;
        if (!*entry->album) COPY(entry->album, label(d, related, "albumName"));
        fill_meta(entry, d, related);
        // A later duplicate may be the first row with an Apple favorite flag.
        if (!cached && fav) player_favorite(a, id, true);
    }
    a->library_indexed = l->n;
    a->library_revision = ++l->revision;
    if (cached) return;
    if (tracks) {
        // A PUT replaces the entire sequence. Check the source projection,
        // local filtering and offset continuity independently on every page.
        json_t *filtered = get(page, "incomplete"), *cursor = get(page, "next");
        if ((filtered && !json_is_false(filtered)) ||
            (cursor && !json_is_null(cursor) && !next) ||
            (unsigned)previous != a->next_offset ||
            (size_t)(l->n - previous) != json_array_size(items) ||
            (next && next != (unsigned)l->n) || (a->next_offset && previous == l->n))
            a->library_incomplete = true;
        a->playlist_complete = a->playlist_editable && !a->library_incomplete && !next;
    }
    a->next_offset = next;
    // A valid page resets the empty-page watchdog. Keep exactly one
    // request outstanding and stop on navigation or non-advancing offsets.
    if (l->n > previous) a->library_scan = 0;
    if (next && a->library_scan < 6 && a->page == LIBRARY) {
        fetch_library(a);
        return;
    }
    if (tracks && a->library_incomplete)
        COPY(a->status,"Some playlist tracks could not be loaded. Refresh before reordering.");
    else if (a->library_incomplete)
        COPY(a->status,"Some favorite flags were unavailable. This list may be incomplete.");
    else if (a->library_kind==FAVORITE_ROWS && !strcmp(a->library_route,"songs"))
        COPY(a->status,"Showing favorites in Library Songs. Favorite Songs playlist unavailable.");
    else if (!l->n)
        COPY(a->status,a->next_offset?"No matching items yet. Load more to continue.":
             a->library_kind==EDITABLE_ROWS?"No editable Apple playlists found.":
             a->library_kind==FAVORITE_ROWS?"No matching Apple favorites.":"No playable items in this collection.");
    else a->status[0]=0;
}

void catalog_cached(struct app *a, const char *key) {
    if (a->library_kind != ALL_ROWS || a->next_offset || a->tabs[LIBRARY].n ||
        strcmp(library_key(a),key) || apple_api_enabled(a)) return;
    json_t *page = snapshot_get(a,key);
    if (page) {
        apply_library(a,page,true);
        restore_rows(a, true);
    }
}
static void library_page(void *arg, json_t *page) {
    struct library_fetch request = *(struct library_fetch *)arg;
    ((struct library_fetch *)arg)->owner = NULL;
    struct app *a = request.owner;
    bool current = request.generation == a->library_generation;
    bool matches = request.epoch == a->snapshot_epoch && request.offset == a->next_offset &&
                   !strcmp(request.route, library_key(a));
    if (request.epoch == a->snapshot_epoch && request.cacheable && !apple_api_enabled(a) &&
        (current ? matches : (!request.offset && strcmp(request.route,library_key(a)))))
        snapshot_library(a, request.route, page, request.generation, request.offset,
                         next_page(page, request.offset));
    if (a->library_deferred) {
        a->library_deferred = a->getting_library = false;
        fetch_library(a);
        return;
    }
    if (!current) return;
    a->getting_library = false;
    if (!matches) {
        a->playlist_editable = a->playlist_complete = false;
        return;
    }
    if (a->playlist_editable && !playlist_session(a))
        a->playlist_editable = a->playlist_complete = false;
    // The initial storefront can resolve while a read is in flight. The
    // matching reply belongs to the new epoch, unlike older locations.
    if (a->controls && a->controls->history_epoch != request.epoch) prune_library_history(a);
    if (restoring_rows(a) && !still_waiting(a)) a->controls->restoring_rows = false;
    struct list *l = a->tabs + LIBRARY;
    int first = l->first, selected = l->selected;
    char status[sizeof a->status];
    COPY(status, a->status);
    apply_library(a, page, false);
    if (a->page != LIBRARY) COPY(a->status, status);
    if (l->n && !request.offset) {
        l->first = first < l->n ? first : l->n - 1;
        l->selected = selected < l->n ? selected : l->n - 1;
    }
    if (json_is_array(get(page, "data")) && a->library_kind != LOCATE_FAVORITES)
        restore_rows(a, false);
}
static void library_view(struct app *a, const struct library_location *loc) {
    a->cider_view.lib_favs_only = loc && loc->favorites;
    if (loc) {
        a->cider_view.lib_sort = loc->sort;
        a->cider_view.lib_desc = loc->descending;
        a->cider_view.lib_list_mode = loc->list;
    }
}
static void open_library(struct app *a, const char *route, const char *title, bool editable) {
    struct controls *c = a->controls;
    const struct library_location *loc = c && c->restoring_history ? &c->library_history[c->nav] : NULL;
    if (!loc && (a->page != LIBRARY || strcmp(route, library_destination(a))))
        history_push(a, LIBRARY);
    ++a->library_generation;
    if (c) {
        c->restoring_rows = loc && loc->count;
        c->restore_generation = a->library_generation;
        c->restore_first = c->restore_selected = c->restore_offset = 0;
    }
    library_view(a, loc);
    a->typing = a->mini = false;
    a->dirty = true;
    a->playlist_editable = editable;
    a->playlist_complete = false;
    a->getting_library = a->library_deferred = false;
    a->status[0] = 0;
    COPY(a->library_title, title);
    a->library_kind=ALL_ROWS;
    if (!strcmp(route,"favorites/songs")) {
        route="favorite-playlists";
        a->library_kind=LOCATE_FAVORITES;
    } else if (!strcmp(route,"favorites/albums") || !strcmp(route,"favorites/artists") ||
               !strcmp(route,"favorites/playlists")) {
        route+=10;
        a->library_kind=FAVORITE_ROWS;
    } else if (!strcmp(route,"editable")) a->library_kind=EDITABLE_ROWS;
    a->library_incomplete=false;
    COPY(a->library_route, route);
    a->next_offset = 0;
    struct list *l = &a->tabs[LIBRARY];
    l->n = l->first = l->selected = 0;
    a->page = LIBRARY;
    // Both panes browse the same library songs, so switching between
    // albums and tracks never needs a network request.
    if (a->library_kind == ALL_ROWS && (!strcmp(route, "genres") || !strcmp(route, "artists"))) {
        a->browser = (struct library_browser){0};
        if (loc) {
            COPY(a->browser.selected, loc->group);
            COPY(a->browser.filter, loc->filter);
            a->browser.songs = loc->songs;
            a->browser.collapsed = loc->collapsed;
        }
        if (a->offline || a->guest) {
            const struct list *src = a->tabs[FILES].n ? &a->tabs[FILES] : &a->tabs[TOP];
            if (!list_copy(l, src)) { COPY(a->status, "Could not load this list."); return; }
            COPY(a->status, l->n ? "" : "No tracks available to group by genre.");
            a->dirty = true;
            return;
        }
        a->library_scan = 0;
        fetch_library(a);
        if (!a->getting_library && !l->n) {
            const struct list *src = a->tabs[TOP].n ? &a->tabs[TOP] : &a->tabs[FAVORITES];
            if (!list_copy(l, src)) { COPY(a->status, "Could not load this list."); return; }
            COPY(a->status, l->n ? "Showing catalog music (sign in for your library)" : "Sign in to load your library");
        }
        return;
    }
    if (!strcmp(route, "podcasts")) {
        COPY(a->status, "Podcasts — use Search or Apple Podcasts links");
        a->dirty = true;
        return;
    }
    if (!strcmp(route, "recently-added") && (a->offline || a->guest)) {
        const struct list *src = a->tabs[HISTORY].n ? &a->tabs[HISTORY] :
                                 a->tabs[FILES].n ? &a->tabs[FILES] : &a->tabs[TOP];
        if (!list_copy(l, src)) { COPY(a->status, "Could not load this list."); return; }
        COPY(a->status, "");
        a->dirty = true;
        return;
    }
    refresh(a);
}
void catalog_open(struct app *a, const char *route, const char *title) {
    open_library(a, route, title, false);
}

void history_go(struct app *a, int slot) {
    struct controls *c = a->controls;
    int step = slot > c->nav ? 1 : -1;
    if (c->history_epoch != a->snapshot_epoch) {
        history_forget_library(a);
        slot = c->nav + step;
    }
    // The editable playlist picker belongs to a one-time write operation.
    // Never reopen it or resurrect the operation from history.
    while (slot >= 0 && slot <= c->last && c->pages[slot] == LIBRARY && !*c->library_history[slot].route)
        slot += step;
    if (slot < 0 || slot > c->last) return;
    enum page page = c->pages[slot];
    const struct catalog_location *catalog = &c->catalog_history[slot];
    const struct library_location *library = &c->library_history[slot];
    // An artist or album detour leaves the live library untouched. Use it
    // directly when complete. Revalidate both playlist indices and tracks.
    bool reuse = page == LIBRARY && library->generation == a->library_generation &&
                 !strcmp(library->route, library_destination(a)) && a->tabs[LIBRARY].n &&
                 !a->next_offset && !a->getting_library && !a->library_deferred &&
                 !playlist_tracks(a) && strcmp(a->library_route, "playlists");
    if (a->offline && ((page == CATALOG && *catalog->id) ||
                       (page == LIBRARY && !reuse && strcmp(library->route, "artists") &&
                        strcmp(library->route, "genres") && strcmp(library->route, "recently-added") &&
                        strcmp(library->route, "podcasts")))) {
        COPY(a->status, "Offline mode");
        a->dirty = true;
        return;
    }
    remember_page(a);
    if (a->page == LIBRARY && a->library_kind == EDITABLE_ROWS && c->last == c->nav) --c->last;
    c->restoring_rows = false;
    c->nav = slot;
    c->restoring_history = true;
    if (page == CATALOG && *catalog->id) {
        catalog_show(a, catalog->id, catalog->how);
    } else if (reuse) {
        library_view(a, library);
        navigate(a, LIBRARY);
    } else if (page == LIBRARY) {
        // Restore through the ordinary read-only path. Only a fresh click
        // in a live playlist index can grant edit rights.
        catalog_open(a, library->route, library->title);
        if (!a->getting_library && a->tabs[LIBRARY].n)
            restore_rows(a, false);
    } else {
        navigate(a, page);
    }
    c->restoring_history = false;
}
// Album and artist pages come from the public catalog lookup, which needs
// no account: a song's id gives its album and artist ids, and those give
// the album's tracks or the artist's songs and albums.
enum { STEP_RESOLVE_ALBUM, STEP_RESOLVE_ARTIST, STEP_ALBUM_SONGS, STEP_ARTIST_SONGS, STEP_ARTIST_ALBUMS,
       STEP_ARTIST_VIDEOS, STEP_AUTO_RESOLVE, STEP_AUTO_SONGS };
static bool lookup(struct app *a, const char *id, const char *entity, int limit, int step) {
    if (a->offline) return false;
    char url[256];
    if (entity)
        snprintf(url, sizeof url, "https://itunes.apple.com/lookup?id=%s&entity=%s&limit=%d&country=%s", id,
                 entity, limit, a->market);
    else
        snprintf(url, sizeof url, "https://itunes.apple.com/lookup?id=%s&country=%s", id, a->market);
    if (step >= STEP_AUTO_RESOLVE) return fetch(a, url, CATALOG_LOOKUP, a->autoplay_ticket * 8 + step);
    return a->catalog_pending = fetch(a, url, CATALOG_LOOKUP, a->catalog_ticket * 8 + step);
}
// Resolve the next songs while the final track still has time to build
// a crossfade. No change to the visible queue until natural end.
static void autoplay_failed(struct app *a) {
    struct autoplay_plan *p = &a->autoplay;
    p->loading = false;
    if (p->waiting) {
        COPY(a->status, "Autoplay found nothing new to play.");
        p->waiting = false;
        a->dirty = true;
    }
}
static void autoplay_begin(struct app *a, bool waiting) {
    forget_autoplay(a);
    struct autoplay_plan *p = &a->autoplay;
    COPY(p->id, a->current.id);
    COPY(p->market, a->market);
    p->play = a->play_count;
    p->epoch = a->snapshot_epoch;
    p->waiting = waiting;
    if (!autoplay_current(a) || !song_id(p->id)) return;
    // Catalog pages sometimes already have the artist's numeric ID.
    bool known = song_id(a->current.artist_id);
    p->loading = known ? lookup(a, a->current.artist_id, "song", 50, STEP_AUTO_SONGS)
                       : lookup(a, p->id, NULL, 0, STEP_AUTO_RESOLVE);
    if (!p->loading) autoplay_failed(a);
}
void catalog_prepare_autoplay(struct app *a) {
    // A failed speculative request gets just one retry, at natural end.
    if (!autoplay_current(a) && !a->offline) autoplay_begin(a, false);
}
static void autoplay_commit(struct app *a) {
    struct autoplay_plan *p = &a->autoplay;
    if (!autoplay_current(a) || !p->waiting) return;
    int added = 0;
    for (int i = 0; i < p->count; ++i)
        if (queue_suggest(a, p->songs + i)) ++added;
    forget_autoplay(a);
    if (!added) {
        COPY(a->status, "Autoplay found nothing new to play.");
        return;
    }
    a->status[0] = 0;
    player_continue_autoplay(a);
}
void catalog_autoplay(struct app *a) {
    if (!queue_active(a) || a->offline) return;
    a->dirty = true;
    struct autoplay_plan *p = &a->autoplay;
    if (autoplay_current(a) && p->count) {
        p->waiting = true;
        autoplay_commit(a);
        return;
    }
    COPY(a->status, "Finding more music…");
    if (autoplay_current(a) && p->loading)
        p->waiting = true;
    else
        autoplay_begin(a, true);
}
static void autoplay_songs(struct app *a, json_t *items) {
    struct song pool[60];
    int n = 0;
    json_t *v;
    size_t i;
    json_array_foreach(items, i, v) {
        if (n == (int)LEN(pool) || strcmp(str(v, "wrapperType"), "track") || strcmp(str(v, "kind"), "song")) continue;
        struct song *s = &pool[n];
        *s = (struct song){0};
        snprintf(s->id, sizeof s->id, "%lld", (long long)json_integer_value(get(v, "trackId")));
        if (!song_id(s->id) || !strcmp(s->id, a->current.id)) continue;
        bool queued = false;
        for (int k = 0; k < a->tabs[QUEUE].n && !queued; k++) queued = !strcmp(a->tabs[QUEUE].songs[k].id, s->id);
        for (int k = 0; k < n && !queued; ++k) queued = !strcmp(pool[k].id, s->id);
        if (queued) continue;
        COPY(s->name, str(v, "trackName"));
        COPY(s->artist, str(v, "artistName"));
        COPY(s->album, str(v, "collectionName"));
        COPY(s->art, str(v, "artworkUrl100"));
        s->duration = seconds(get(v, "trackTimeMillis"));
        if (*s->name) n++;
    }
    struct autoplay_plan *p = &a->autoplay;
    p->loading = false;
    while (n && p->count < (int)LEN(p->songs)) {
        int k = (int)queue_random(a, (unsigned)n);
        p->songs[p->count++] = pool[k];
        pool[k] = pool[--n];
    }
    if (!p->count)
        autoplay_failed(a);
    else if (p->waiting)
        autoplay_commit(a);
}
void catalog_show(struct app *a, const char *id, int how) {
    if (!song_id(id)) {
        COPY(a->status, "This isn't in the Apple catalog.");
        a->dirty = true;
        return;
    }
    if (a->offline) {
        COPY(a->status, "Offline mode");
        a->dirty = true;
        return;
    }
    char copy[24];
    COPY(copy, id);
    a->catalog_ticket++;
    navigate(a, CATALOG);
    if (a->controls) {
        struct catalog_location *loc = &a->controls->catalog_history[a->controls->nav];
        COPY(loc->id, copy);
        loc->how = how;
    }
    struct list *l = &a->tabs[CATALOG];
    l->n = l->first = l->selected = 0;
    a->catalog_albums_n = 0;
    a->catalog_title[0] = a->catalog_artist[0] = a->catalog_year[0] = 0;
    bool artist = how == CATALOG_ARTIST_OF || how == CATALOG_ARTIST_ID;
    a->catalog_mode = artist;
    pages_open(a, artist);
    a->catalog_artist_id[0] = 0;
    if (how == CATALOG_ARTIST_ID) COPY(a->catalog_artist_id, copy);
    static const int steps[] = {STEP_RESOLVE_ALBUM, STEP_RESOLVE_ARTIST, STEP_ALBUM_SONGS, STEP_ARTIST_SONGS};
    bool ok = how >= CATALOG_ALBUM_ID ? lookup(a, copy, "song", artist ? 30 : 200, steps[how])
                                      : lookup(a, copy, NULL, 0, steps[how]);
    COPY(a->status, !ok ? "Could not reach the Apple catalog." : artist ? "Loading artist…" : "Loading album…");
    a->dirty = true;
}
static void id_of(char out[24], const json_t *item, const char *field) {
    long long n = json_integer_value(get(item, field));
    if (n > 0)
        snprintf(out, 24, "%lld", n);
    else
        out[0] = 0;
}
static void lookup_results(struct app *, int step, json_t *items);
void catalog_lookup(struct app *a, unsigned version, const unsigned char *data, size_t len) {
    int step = (int)(version % 8);
    if (version / 8 != (step >= STEP_AUTO_RESOLVE ? a->autoplay_ticket : a->catalog_ticket)) return;
    a->dirty = true;
    if (step >= STEP_AUTO_RESOLVE && (!a->autoplay.loading || !autoplay_current(a))) {
        forget_autoplay(a);
        return;
    }
    if (step < STEP_AUTO_RESOLVE) a->catalog_pending = false;
    json_t *root = len ? json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL) : NULL;
    lookup_results(a, step, get(root, "results"));
    json_decref(root);
}
static void lookup_results(struct app *a, int step, json_t *items) {
    json_t *first = json_array_get(items, 0);
    if (!json_is_object(first)) {
        if (step >= STEP_AUTO_RESOLVE) return autoplay_failed(a);
        // An artist without albums or videos is no error: the page says so.
        if (step == STEP_ARTIST_ALBUMS) {
            pages_albums(a, NULL);
            if (a->catalog_mode) lookup(a, a->catalog_artist_id, "musicVideo", 50, STEP_ARTIST_VIDEOS);
        } else if (step == STEP_ARTIST_VIDEOS)
            pages_videos(a, NULL);
        else
            COPY(a->status, "Not found in the Apple catalog for this region.");
        return;
    }
    char id[24];
    struct list *l = &a->tabs[CATALOG];
    json_t *v;
    size_t i;
    switch (step) {
    case STEP_RESOLVE_ALBUM:
    case STEP_RESOLVE_ARTIST:
        id_of(id, first, step == STEP_RESOLVE_ALBUM ? "collectionId" : "artistId");
        if (step == STEP_RESOLVE_ARTIST) COPY(a->catalog_artist_id, id);
        if (!*id || !lookup(a, id, "song", step == STEP_RESOLVE_ALBUM ? 200 : 30,
                            step == STEP_RESOLVE_ALBUM ? STEP_ALBUM_SONGS : STEP_ARTIST_SONGS))
            COPY(a->status, "Not found in the Apple catalog for this region.");
        break;
    case STEP_ALBUM_SONGS:
    case STEP_ARTIST_SONGS:
        l->n = l->first = l->selected = 0;
        COPY(a->catalog_artist, str(first, "artistName"));
        COPY(a->catalog_title, step == STEP_ALBUM_SONGS ? str(first, "collectionName") : str(first, "artistName"));
        snprintf(a->catalog_year, sizeof a->catalog_year, "%.4s", str(first, "releaseDate"));
        id_of(id, first, "artistId");
        if (*id) COPY(a->catalog_artist_id, id);
        if (step == STEP_ARTIST_SONGS && a->pages && !*a->pages->genre)
            COPY(a->pages->genre, str(first, "primaryGenreName"));
        json_array_foreach(items, i, v) {
            if (strcmp(str(v, "wrapperType"), "track") || strcmp(str(v, "kind"), "song")) continue;
            id_of(id, v, "trackId");
            struct song *s = add(a, l, id, str(v, "trackName"), str(v, "artistName"), str(v, "artworkUrl100"),
                                 seconds(get(v, "trackTimeMillis")), apple_favorite(a, id));
            if (s) {
                COPY(s->album, str(v, "collectionName"));
                fill_meta(s, v, NULL);
                id_of(s->artist_id, v, "artistId");
            }
        }
        a->status[0] = 0;
        if (!l->n) COPY(a->status, "No playable songs in the Apple catalog for this region.");
        if (step == STEP_ALBUM_SONGS) pages_album(a, first);
        // Both pages list the artist's albums: the artist's own, or more by them.
        if (*a->catalog_artist_id) lookup(a, a->catalog_artist_id, "album", 100, STEP_ARTIST_ALBUMS);
        break;
    case STEP_AUTO_RESOLVE:
        id_of(id, first, "artistId");
        if (!*id || !lookup(a, id, "song", 50, STEP_AUTO_SONGS)) autoplay_failed(a);
        break;
    case STEP_AUTO_SONGS:
        autoplay_songs(a, items);
        break;
    case STEP_ARTIST_ALBUMS:
        a->catalog_albums_n = 0;
        json_array_foreach(items, i, v) {
            if (strcmp(str(v, "wrapperType"), "collection") || a->catalog_albums_n == (int)LEN(a->catalog_albums))
                continue;
            struct song *s = &a->catalog_albums[a->catalog_albums_n];
            *s = (struct song){0};
            id_of(s->id, v, "collectionId");
            COPY(s->name, str(v, "collectionName"));
            COPY(s->art, str(v, "artworkUrl100"));
            snprintf(s->artist, sizeof s->artist, "%.4s", str(v, "releaseDate"));
            if (*s->id && *s->name) a->catalog_albums_n++;
        }
        pages_albums(a, items);
        if (a->catalog_mode) lookup(a, a->catalog_artist_id, "musicVideo", 50, STEP_ARTIST_VIDEOS);
        break;
    case STEP_ARTIST_VIDEOS:
        pages_videos(a, items);
        break;
    }
}

// Feed offscreen fixtures through the same parsers as live catalog replies.
// The first result is the artist or album, followed by its song rows.
bool pages_snapshot(struct app *a, json_t *fixture) {
    const char *kind = str(fixture, "kind");
    bool artist = !strcmp(kind, "artist");
    if (!a->guest || !a->offline || (!artist && strcmp(kind, "album"))) return false;
    a->page = CATALOG;
    a->catalog_mode = artist;
    a->catalog_ticket++;
    pages_open(a, artist);
    if (!a->pages) return false;
    lookup_results(a, artist ? STEP_ARTIST_SONGS : STEP_ALBUM_SONGS, get(fixture, "results"));
    lookup_results(a, STEP_ARTIST_ALBUMS, get(fixture, "albums"));
    if (artist) pages_videos(a, get(fixture, "videos"));
    pages_extras(a, get(fixture, "extras"));
    page_layouts_read(a->controls->view.page_layouts, fixture);
    return *a->catalog_title != 0;
}
bool catalog_expand(struct app *a, int i) {
    if (a->page != LIBRARY || i < 0 || i >= a->tabs[LIBRARY].n) return false;
    const struct song *s = &a->tabs[LIBRARY].songs[i];
    if (!s->collection[0]) return false;
    a->tabs[LIBRARY].selected = i;
    if (*s->collection == 'r' && song_id(s->artist_id) && !a->offline) {
        catalog_show(a, s->artist_id, CATALOG_ARTIST_ID);
        COPY(a->catalog_title, s->name);
        if (a->pages) COPY(a->pages->portrait.art, s->art);
        return true;
    }
    char route[176];
    if (s->collection[0] == 'r')
        snprintf(route, sizeof route, "artists/%s/albums", s->collection);
    else if (s->collection[0] == 'p')
        snprintf(route, sizeof route, "playlists/%s/tracks", s->collection);
    else
        snprintf(route, sizeof route, "albums/%s/tracks", s->collection);
    bool editable = s->playlist_editable && a->library_kind == ALL_ROWS &&
                    !strcmp(a->library_route, "playlists") && collection_id(s->collection, "p.") &&
                    playlist_session(a);
    open_library(a, route, s->name, editable);
    return true;
}

void refresh(struct app *a) {
    char url[1280];
    a->dirty = true;
    if (a->page == LIBRARY) {
        a->playlist_complete = false;
        if (a->library_kind != ALL_ROWS || strncmp(a->library_route, "playlists/p.", 12) ||
            !playlist_session(a))
            a->playlist_editable = false;
    }
    if (a->offline) {
        COPY(a->status, "Offline mode");
        return;
    }
    if (a->page == LIBRARY) {
        if (!a->getting_library) {
            a->library_scan=0;
            if (!a->next_offset) {
                a->library_incomplete = false;
                if (!strcmp(a->library_route, "playlists"))
                    for (int i = 0; i < a->tabs[LIBRARY].n; ++i)
                        a->tabs[LIBRARY].songs[i].playlist_editable = false;
            }
            fetch_library(a);
        }
    } else if (a->page == TOP || a->page == DISCOVER) {
        snprintf(url, sizeof url,
                 "https://rss.marketingtools.apple.com/api/v2/%s/music/most-played/50/songs.json",
                 a->market);
        a->load_chart = apple_api_fetch(a, url, -1, ++a->generation);
        COPY(a->status, a->load_chart ? "Updating chart…" : "Could not request chart");
    } else if ((a->page == SEARCH || a->page == VIDEOS) && *a->query) {
        char *term = curl_easy_escape(NULL, a->query, 0);
        if (!term) return;
        snprintf(url, sizeof url,
                 "https://itunes.apple.com/search?media=%s&entity=%s&country=%s&limit=50&term=%s",
                 a->page == VIDEOS ? "musicVideo" : "music", a->page == VIDEOS ? "musicVideo" : "song",
                 a->market, term);
        curl_free(term);
        a->load_search = apple_api_fetch(a, url, a->page == VIDEOS ? -3 : -2, ++a->generation);
        COPY(a->status, a->load_search ? "Searching Apple Music…" : "Could not start search");
    }
}

struct decode_error {
    struct jpeg_error_mgr ops;
    jmp_buf error;
};
static void corrupt(j_common_ptr c) { longjmp(((struct decode_error *)c->err)->error, 1); }
static bool decode(uint32_t *out, unsigned edge, const unsigned char *src, size_t size) {
    struct jpeg_decompress_struct c = {0};
    struct decode_error err;
    c.err = jpeg_std_error(&err.ops);
    err.ops.error_exit = corrupt;
    if (setjmp(err.error)) {
        jpeg_destroy_decompress(&c);
        return false;
    }
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, src, size);
    jpeg_read_header(&c, TRUE);
    if (c.image_width < 1 || c.image_height < 1 || c.image_width > POSTER || c.image_height > POSTER) {
        jpeg_destroy_decompress(&c);
        return false;
    }
    c.out_color_space = JCS_EXT_RGBA;
    jpeg_start_decompress(&c);
    unsigned row[POSTER];
    JSAMPROW p = (JSAMPROW)row;
    unsigned y = 0;
    while (c.output_scanline < c.output_height) {
        if (jpeg_read_scanlines(&c, &p, 1) != 1) {
            jpeg_destroy_decompress(&c);
            return false;
        }
        while (y < edge && y * c.output_height / edge < c.output_scanline) {
            if (c.output_width == edge)
                memcpy(out + y * edge, row, edge * sizeof *row);
            else
                for (unsigned x = 0; x < edge; x++)
                    out[y * edge + x] = row[x * c.output_width / edge];
            y++;
        }
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    return true;
}
// No authenticated requests or redirects. Only Apple cover CDN paths.
static bool cover_url(const char *url) {
    if (strncmp(url, "https://", 8)) return false;
    const char *host = url + 8, *path = strchr(host, '/');
    if (!path || path - host < 14 || strncmp(path - 13, ".mzstatic.com", 13)) return false;
    return strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") ==
           (size_t)(path - host);
}
enum { ART_LOOKUPS = 24, ART_QUEUE = ART_LOOKUPS + COVER_STREAMS + 2 };
static bool art_lookup(struct app *, struct art *);
static bool cache_covers(const struct app *a) {
    return *a->cache == '/' && !a->guest && !a->offline && a->ring &&
           !(a->controls && a->controls->view.no_history);
}
static bool download_cover(struct app *, struct art *);
// One wakeup for all visible misses. Recheck visibility and account epoch
// at redraw instead of retaining URLs or cache-slot pointers in the timer.
static void cover_wakeup(struct app *a, unsigned ms) {
    if (a->ring && !a->cover_retry_armed)
        a->cover_retry_armed = ring_timeout(a->ring, ms, ART_RETRY, false);
}
static struct art *load_cover(struct app *a, const char *url, bool ahead) {
    if (a->offline || !cover_url(url)) return NULL;
    // Key both caches by the JPEG actually requested. Chart, library and
    // station templates can all name the same thumbnail.
    char normalized[sizeof a->covers[0].url];
    const char *tail = strrchr(url, '/');
    if (strstr(tail, "{w}") || !strcmp(tail, "/100x100bb.jpg") ||
        !strcmp(tail, "/320x320AM.RSMA04.jpg")) {
        size_t prefix = tail - url;
        if (prefix + sizeof "/320x320bb.jpg" > sizeof normalized) return NULL;
        memcpy(normalized, url, prefix);
        memcpy(normalized + prefix, "/320x320bb.jpg", sizeof "/320x320bb.jpg");
        url = normalized;
    } else if (strlen(url) >= sizeof normalized) return NULL;
    struct art *slot = NULL;
    unsigned pending = 0, speculative = 0;
    unsigned epoch = a->snapshot_epoch;
    for (unsigned i = 0; i < ART; i++) {
        struct art *c = a->covers + i;
        if (c->epoch == epoch && !strcmp(c->url, url)) {
            if (!ahead) {
                c->serial = ++a->clock;
                c->ahead = false;
            }
            if (c->ready) return c;
            if (c->pending || ahead) return NULL;
            uint64_t now = monotonic_now_ns();
            if (c->retry_ns > now) {
                if (c->failures < 3) cover_wakeup(a, (c->retry_ns - now + 999999) / 1000000);
                return NULL;
            }
            // A disk miss may have found every download slot busy.
            c->pending = download_cover(a, c);
            if (!c->pending) cover_wakeup(a, 250);
            return NULL;
        }
        if (c->pending) {
            pending++;
            speculative += c->ahead;
        } else if (!slot || c->serial < slot->serial) slot = c;
    }
    // Leave four transfers available to the next visible row even mid-fling.
    if (!slot || pending >= ART_LOOKUPS ||
        (ahead && (pending >= COVER_STREAMS - 4 || speculative >= 5))) return NULL;
    if (!a->cover_area.base && !(a->cover_area = area_new((size_t)ART * COVER * COVER * 4, false)).base)
        return NULL;
    uint32_t *pixels = (uint32_t *)a->cover_area.base + (size_t)(slot - a->covers) * COVER * COVER;
    *slot = (struct art){.pixels = pixels, .serial = ++a->clock, .epoch = epoch,
                         .pending = true, .ahead = ahead};
    COPY(slot->url, url);
    if (!cache_covers(a) || !art_lookup(a, slot)) slot->pending = download_cover(a, slot);
    if (!slot->pending && !ahead) cover_wakeup(a, 250);
    return NULL;
}
struct art *cover(struct app *a, const struct song *s) {
    return load_cover(a, s->art, false);
}
void prefetch_cover(struct app *a, const char *url) {
    if (cache_covers(a)) load_cover(a, url, true);
}
const uint32_t *panorama(struct app *a, const struct song *s, int *size) {
    bool same = !strcmp(a->poster.url, s->art);
    if (same && a->poster.size && !a->poster.pending) {
        *size = a->poster.size;
        return a->poster.pixels;
    }
    // Prioritize the small cover while the high-resolution banner loads.
    // The cached thumbnail also serves the queue and the player.
    struct art *im = cover(a, s);
    if (!a->offline && !same && !a->poster.pending && cover_url(s->art)) {
        char url[900];
        COPY(url, s->art);
        char *tail = strrchr(url, '/');
        if (tail && (strstr(tail, "{w}") || strstr(tail, "bb.jpg"))) {
            strcpy(tail, "/1200x1200bb.jpg");
            if (!a->poster.pixels) a->poster.pixels = take(&a->storage, POSTER * POSTER * 4);
            if (a->poster.pixels && fetch(a, url, ART, 0)) {
                COPY(a->poster.url, s->art);
                a->poster.size = 0;
                a->poster.pending = true;
            }
        }
    }
    *size = COVER;
    return im ? im->pixels : NULL;
}

static uint32_t *art_pixels(struct app *a, int request, unsigned *edge) {
    *edge = request == ART ? POSTER : COVER;
    return request == ART ? a->poster.pixels : a->covers[request].pixels;
}
// Publishes a decoded cover or banner. Until then it stays pending, so no
// frame reads pixels the decoder is writing and no new download reuses them.
static void art_done(struct app *a, int request, bool ok) {
    if (request == ART || !a->covers[request].ahead) a->dirty = true;
    if (request < ART && a->covers[request].epoch != a->snapshot_epoch) {
        struct art *c = a->covers + request;
        *c = (struct art){0};
        return;
    }
    unsigned edge;
    ui_forget_image(a, art_pixels(a, request, &edge));
    if (request == ART) {
        a->poster.pending = false;
        if (ok) a->poster.size = POSTER;
    } else {
        struct art *c = a->covers + request;
        c->pending = false;
        c->ready = ok;
        // Two automatic retries. After that require another user-driven
        // redraw after the cooldown, so dead URLs cannot keep Pear awake.
        if (ok) c->failures = 0;
        else if (c->failures < 3) ++c->failures;
        unsigned seconds = c->failures == 1 ? 1 : c->failures == 2 ? 4 : 30;
        c->retry_ns = ok ? 0 : monotonic_now_ns() + seconds * 1000000000ULL;
    }
}

// Decoding runs on one background thread. On the UI thread a 1200 px
// banner took 2.5 ms and each cover 0.2 ms, enough to make the frame that
// received them late while scrolling. Jobs read the downloaded bytes in
// place; completions wake the UI through an io_uring futex wait.
struct art_job {
    struct art_render *render;
    const unsigned char *src;
    size_t len;
    uint32_t *dst;
    unsigned edge;
    int request;
    bool ok, lookup;
    const char *url;
    unsigned epoch;
};
struct art_worker {
    _Atomic uint32_t queued; // jobs submitted, written by the UI thread
    _Atomic uint32_t done;   // jobs decoded, written by the worker
    _Atomic uint32_t bell;   // changes whenever the worker should look again
    _Atomic bool quit;
    uint32_t taken;          // completions the UI thread has applied
    bool running, armed, polling;
    bool may_save[ART];      // UI only, set when a thumbnail transfer starts
    struct ring *ring;
    pthread_t thread;
    struct art_job jobs[ART_QUEUE];
    struct cover_store store;
    const _Atomic unsigned *epoch;
    char directory[PATH_MAX];
};

static bool download_cover(struct app *a, struct art *slot) {
    int request = (int)(slot - a->covers);
    // Cacheable requests already started the worker for disk lookup. A
    // private download must stay private if history is enabled mid-flight.
    if (a->artwork) a->artwork->may_save[request] = cache_covers(a);
    return fetch(a, slot->url, request, 0);
}

static void *art_main(void *arg) {
    struct art_worker *w = arg;
    // Off the UI core and its sibling, below interactive work.
    ring_pin_worker(w->ring);
    struct sched_param batch = {0};
    sched_setscheduler(0, SCHED_BATCH, &batch);
    setpriority(PRIO_PROCESS, 0, 5);
    uint32_t next = 0, hinted = 0;
    bool opened = false;
    for (;;) {
        uint32_t bell = atomic_load_explicit(&w->bell, memory_order_acquire);
        if (next == atomic_load_explicit(&w->queued, memory_order_acquire)) {
            if (atomic_load_explicit(&w->quit, memory_order_acquire)) return NULL;
            syscall(SYS_futex, &w->bell, FUTEX_WAIT_PRIVATE, bell, NULL, NULL, 0);
            continue;
        }
        // Read ahead the compressed bytes of the whole queued shelf while
        // decoding the first hit. Never perform file I/O in the frame loop.
        uint32_t end = atomic_load_explicit(&w->queued, memory_order_acquire);
        for (; hinted != end; hinted++) {
            const struct art_job *h = &w->jobs[hinted % ART_QUEUE];
            if (!h->url || h->epoch != *w->epoch) continue;
            if (!opened || w->store.epoch != h->epoch) {
                cover_store_open(&w->store, w->directory, h->epoch);
                opened = true;
            }
            if (h->lookup) cover_store_hint(&w->store, h->url);
        }
        struct art_job *j = &w->jobs[next % ART_QUEUE];
        bool current = j->url && j->epoch == *w->epoch && j->epoch == w->store.epoch;
        if (j->render) j->render->draw(j->render->ctx);
        else if (j->lookup) {
            size_t n = current ? cover_store_read(&w->store, j->url) : 0;
            j->ok = n && decode(j->dst, j->edge, w->store.jpeg, n);
        } else {
            j->ok = decode(j->dst, j->edge, j->src, j->len);
            if (current && j->ok) cover_store_save(&w->store, j->url, j->src, j->len);
        }
        atomic_store_explicit(&w->done, ++next, memory_order_release);
        // io_uring futex waits are shared, so this wake is too.
        syscall(SYS_futex, &w->done, FUTEX_WAKE, 1, NULL, NULL, 0);
    }
}

static void art_take(struct app *a) {
    struct art_worker *w = a->artwork;
    uint32_t done = atomic_load_explicit(&w->done, memory_order_acquire);
    struct art *misses[ART_QUEUE];
    unsigned count = 0;
    for (; w->taken != done; w->taken++) {
        const struct art_job *j = &w->jobs[w->taken % ART_QUEUE];
        if (j->render) {
            j->render->pending = false;
            a->dirty = true;
            continue;
        }
        if (!j->lookup) net_release(a, j->request);
        if (j->lookup && !j->ok && j->epoch == a->snapshot_epoch) {
            misses[count++] = a->covers + j->request;
            continue;
        }
        art_done(a, j->request, j->ok);
    }
    // Release all decoded transfers first. A shelf of speculative misses
    // must not consume the last free streams ahead of visible artwork.
    for (unsigned ahead = 0; ahead < 2; ++ahead)
        for (unsigned i = 0; i < count; ++i) {
            struct art *c = misses[i];
            if (c->ahead != ahead) continue;
            c->pending = w->running && download_cover(a, c);
            if (!c->pending && !ahead) a->dirty = true;
        }
}

static void art_arm(struct app *a) {
    struct art_worker *w = a->artwork;
    if (w->armed || w->taken == atomic_load_explicit(&w->queued, memory_order_relaxed)) return;
    // The wait completes at once if a job finished after taken was read.
    if (!w->polling) w->armed = ring_futex_wait(a->ring, &w->done, w->taken, ART_DONE);
    if (!w->armed) w->armed = ring_timeout(a->ring, 1, ART_DONE, false);
}

static bool art_begin(struct app *a) {
    struct art_worker *w = take(&a->storage, sizeof *w);
    if (!w) return false;
    *w = (struct art_worker){.ring = a->ring, .store.fd = -1, .epoch = &a->snapshot_epoch};
    COPY(w->directory, a->cache);
    a->artwork = w;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) return false;
    pthread_attr_setstacksize(&attr, 256 * 1024);
    w->running = !pthread_create(&w->thread, &attr, art_main, w);
    pthread_attr_destroy(&attr);
    if (w->running) pthread_setname_np(w->thread, "pear:art");
    return w->running;
}

static bool art_submit(struct app *a, struct art_job job) {
    struct art_worker *w = a->artwork;
    if (!w ? !art_begin(a) : !w->running) return false;
    w = a->artwork;
    uint32_t queued = atomic_load_explicit(&w->queued, memory_order_relaxed);
    // Leave room for the one full-size backdrop even in a burst of covers.
    // Rendering it synchronously can cost many refresh periods on battery.
    unsigned limit = job.lookup ? ART_LOOKUPS : job.render ? ART_QUEUE : ART_QUEUE - 1;
    if (queued - w->taken >= limit) return false;
    w->jobs[queued % ART_QUEUE] = job;
    if (job.render) job.render->pending = true;
    atomic_store_explicit(&w->queued, queued + 1, memory_order_release);
    atomic_fetch_add_explicit(&w->bell, 1, memory_order_release);
    syscall(SYS_futex, &w->bell, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    art_arm(a);
    if (!w->armed) {
        // A full ring cannot report completion: wait here rather than lose it.
        uint32_t done;
        while ((done = atomic_load_explicit(&w->done, memory_order_acquire)) != queued + 1)
            syscall(SYS_futex, &w->done, FUTEX_WAIT, done, NULL, NULL, 0);
        art_take(a);
    }
    return true;
}

bool art_render(struct app *a, struct art_render *render) {
    return a->ring && !render->pending && art_submit(a, (struct art_job){.render = render});
}

static bool art_lookup(struct app *a, struct art *slot) {
    return art_submit(a, (struct art_job){.lookup = true, .url = slot->url, .epoch = slot->epoch,
                                         .dst = slot->pixels, .edge = COVER,
                                         .request = (int)(slot - a->covers)});
}
bool art_queue(struct app *a, int request, const unsigned char *data, size_t len) {
    if (request < 0 || request > ART || !len || !a->ring) return false;
    unsigned edge;
    uint32_t *dst = art_pixels(a, request, &edge);
    if (!dst) return false;
    const struct art *c = request < ART && a->artwork && a->artwork->may_save[request] &&
                          cache_covers(a) ? a->covers + request : NULL;
    return art_submit(a, (struct art_job){.src = data, .len = len, .dst = dst,
                                         .edge = edge, .request = request,
                                         .url = c ? c->url : NULL, .epoch = c ? c->epoch : 0});
}

void art_event(struct app *a, int res) {
    struct art_worker *w = a->artwork;
    if (!w) return;
    w->armed = false;
    if (res == -ECANCELED) return;
    // Kernels without io_uring futex waits fall back to a 1 ms poll.
    if (res < 0 && res != -EAGAIN && res != -ETIME && res != -EINTR) w->polling = true;
    art_take(a);
    art_arm(a);
}

void art_stop(struct app *a) {
    struct art_worker *w = a->artwork;
    if (!w || !w->running) return;
    atomic_store_explicit(&w->quit, true, memory_order_release);
    atomic_fetch_add_explicit(&w->bell, 1, memory_order_release);
    syscall(SYS_futex, &w->bell, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    pthread_join(w->thread, NULL);
    if (w->store.fd >= 0) close(w->store.fd);
    w->running = false;
    art_take(a);
}

void received(struct app *a, int request, unsigned version, const unsigned char *data, size_t len) {
    a->dirty = true;
    if (request > ART) return;
    if (request >= 0) {
        unsigned edge;
        uint32_t *dst = art_pixels(a, request, &edge);
        art_done(a, request, len && dst && decode(dst, edge, data, len));
        return;
    }
    bool search = request == -2 || request == -3;
    // Consume one-shot autoplay even when the catalog returns no results.
    bool start = request == -2 && version && a->play_first;
    if (start) a->play_first = false;
    if (version) {
        if (search)
            a->load_search = false;
        else
            a->load_chart = false;
    }
    struct list *l = &a->tabs[request == -3 ? VIDEOS : search ? SEARCH : TOP];
    json_t *root = len ? json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL) : NULL;
    json_t *items = get(search ? root : get(root, "feed"), "results");
    if (!json_is_array(items) || (!search && !json_array_size(items))) {
        if (version) COPY(a->status, "Apple catalog unavailable. Try again.");
        json_decref(root);
        return;
    }
    l->n = l->first = l->selected = 0;
    json_t *v;
    size_t i;
    json_array_foreach(items, i, v) {
        if (i >= 100 || l->n == CAP) break;
        char id[25];
        if (search)
            snprintf(id, sizeof id, "%lld", (long long)json_integer_value(get(v, "trackId")));
        else
            COPY(id, str(v, "id"));
        int count = l->n;
        add(a, l, id, str(v, search ? "trackName" : "name"), str(v, "artistName"), str(v, "artworkUrl100"),
            seconds(get(v, "trackTimeMillis")), request != -3 && apple_favorite(a, id));
        if (l->n > count) {
            COPY(l->songs[count].album, str(v, "collectionName"));
            fill_meta(&l->songs[count], v, NULL);
            id_of(l->songs[count].artist_id, v, "artistId");
            if (!search && song_id(str(v, "artistId"))) COPY(l->songs[count].artist_id, str(v, "artistId"));
            if (!*l->songs[count].genre)
                COPY(l->songs[count].genre, str(json_array_get(get(v, "genres"), 0), "name"));
        }
    }
    if (request == -3)
        for (int j = 0; j < l->n; j++)
            l->songs[j].video = true;
    if (request == -1) {
        struct list *discover = &a->tabs[DISCOVER];
        discover->first = discover->selected = 0;
        discover->n = l->n;
        memcpy(discover->songs, l->songs, (size_t)l->n * sizeof *l->songs);
        if (version && l->n) save_chart(a, data, len);
    }
    if (version) COPY(a->status, l->n ? "" : "No matching tracks");
    json_decref(root);
    // --play starts the best match once the search is in.
    if (start && a->page == SEARCH && l->n) {
        player_select(a, 0);
    }
}
void add_local(struct app *a, const char *path) {
    struct list *l = a->tabs + FILES;
    if (!path || !*path || !list_reserve(l, l->n + 1)) return;
    char cwd[PATH_MAX];
    if (path[0] != '/' && !getcwd(cwd, sizeof cwd)) return;
    size_t prefix = path[0] == '/' ? 0 : strlen(cwd) + 1;
    size_t n = strlen(path) + 1 + prefix;
    if (n > PATH_MAX) return;
    char *p = take(&a->storage, n);
    if (!p) return;
    if (prefix) {
        memcpy(p, cwd, prefix - 1);
        p[prefix - 1] = '/';
    }
    memcpy(p + prefix, path, n - prefix);
    struct song *s = &l->songs[l->n++];
    *s = (struct song){.path = p};
    COPY(s->artist, "Local audio");
    COPY(s->name, strrchr(p, '/') + 1);
    char *ext = strrchr(s->name, '.');
    if (ext && ext != s->name) *ext = 0;
}
