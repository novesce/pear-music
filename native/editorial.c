// SPDX-License-Identifier: GPL-3.0-only
#include "editorial.h"
#include "app.h"
#include "controls.h"
#include "download.h"
#include "firefox.h"
#include "studio.h"
#include "page_cache.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const hub_names[HUB_COUNT] = {"home", "new", "radio", "concerts"};

static void seed_live_radio_fallback(struct editorial_hub *h) {
    static const struct {
        const char *id;
        const char *name;
        const char *sub;
        const char *art;
    } live[] = {
        {"ra.978194965", "Apple Music 1", "Live · Worldwide",
         "https://is1-ssl.mzstatic.com/image/thumb/Features/v4/f2/52/f6/f252f692-76bc-379f-25f9-c90d562080d0/source/320x320bb.jpg"},
        {"ra.1498155548", "Apple Music Hits", "Live · Songs You Know",
         "https://is1-ssl.mzstatic.com/image/thumb/Features/v4/40/0f/72/400f722c-f40f-45d2-24f3-0d1f35022fd3/source/320x320bb.jpg"},
        {"ra.1498157166", "Apple Music Country", "Live · Country",
         "https://is1-ssl.mzstatic.com/image/thumb/Features/v4/0e/eb/97/0eeb9799-a080-0d74-3a57-a92ec5017488/source/320x320bb.jpg"},
        {"ra.1740613864", "Apple Música Uno", "Live · Música Latina",
         "https://is1-ssl.mzstatic.com/image/thumb/Features/v4/b0/dc/ef/b0dcef21-7e50-f7fc-9eb4-2135d6c5dc54/source/320x320bb.jpg"},
        {"ra.1740613859", "Apple Music Club", "Live · Dance & DJ Mixes",
         "https://is1-ssl.mzstatic.com/image/thumb/Features/v4/17/34/71/1734711b-828c-fc29-b2c8-9a4b7f6be61e/source/320x320bb.jpg"},
        {"ra.1740614260", "Apple Music Chill", "Live · Relax & Unwind",
         "https://is1-ssl.mzstatic.com/image/thumb/Features/v4/0f/84/79/0f847989-2437-5040-8b2c-16e118df9941/source/320x320bb.jpg"},
    };
    struct editorial_shelf *sh = &h->shelves[0];
    memset(sh, 0, sizeof *sh);
    sh->kind = SHELF_LIVE_RADIO;
    sh->n = (int)LEN(live);
    for (int i = 0; i < sh->n; i++) {
        struct editorial_item *it = &sh->items[i];
        it->kind = ED_ITEM_STATION;
        it->is_live = true;
        COPY(it->id, live[i].id);
        COPY(it->name, live[i].name);
        COPY(it->subtitle, live[i].sub);
        COPY(it->badge, "LIVE");
        COPY(it->art, live[i].art);
    }
    h->n_shelves = 1;
}

struct editorial_state *editorial_open(void) {
    struct editorial_state *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    seed_live_radio_fallback(&e->hubs[HUB_RADIO]);
    return e;
}

void editorial_close(struct editorial_state *e) { free(e); }

int editorial_hub_for_page(int page) {
    switch (page) {
    case DISCOVER: return HUB_HOME;
    case TOP:      return HUB_NEW;
    case RADIO:    return HUB_RADIO;
    case CONCERTS: return HUB_CONCERTS;
    default:       return -1;
    }
}

static enum editorial_item_kind parse_item_kind(const char *type, bool *is_library) {
    *is_library = false;
    if (!type) return ED_ITEM_UNKNOWN;
    if (!strncmp(type, "library-", 8)) {
        *is_library = true;
        type += 8;
    }
    if (!strcmp(type, "songs")) return ED_ITEM_SONG;
    if (!strcmp(type, "albums")) return ED_ITEM_ALBUM;
    if (!strcmp(type, "playlists")) return ED_ITEM_PLAYLIST;
    if (!strcmp(type, "stations")) return ED_ITEM_STATION;
    if (!strcmp(type, "artists")) return ED_ITEM_ARTIST;
    if (!strcmp(type, "music-videos") || !strcmp(type, "uploaded-videos")) return ED_ITEM_VIDEO;
    if (!strcmp(type, "concerts")) return ED_ITEM_CONCERT;
    return ED_ITEM_UNKNOWN;
}

static const char *jstr(const json_t *o, const char *k) {
    const char *s = json_string_value(json_object_get(o, k));
    return s ? s : "";
}

void editorial_parse_hub(struct editorial_hub *h, json_t *data) {
    if (!h) return;
    json_t *shelves = json_is_object(data) ? json_object_get(data, "shelves") : NULL;
    if (!json_is_array(shelves)) return;
    h->n_shelves = 0;
    size_t si;
    json_t *sj;
    json_array_foreach(shelves, si, sj) {
        if (h->n_shelves >= EDITORIAL_MAX_SHELVES || !json_is_object(sj)) break;
        json_t *items = json_object_get(sj, "items");
        if (!json_is_array(items) || !json_array_size(items)) continue;
        struct editorial_shelf *sh = &h->shelves[h->n_shelves];
        memset(sh, 0, sizeof *sh);
        const char *sk = jstr(sj, "kind");
        sh->kind = !strcmp(sk, "live-radio") ? SHELF_LIVE_RADIO
                   : !strcmp(sk, "hero")     ? SHELF_HERO
                   : !strcmp(sk, "concerts") ? SHELF_CONCERTS
                                             : SHELF_CARDS;
        COPY(sh->title, jstr(sj, "title"));
        COPY(sh->subtitle, jstr(sj, "subtitle"));
        size_t ii;
        json_t *ij;
        json_array_foreach(items, ii, ij) {
            if (sh->n >= EDITORIAL_MAX_ITEMS || !json_is_object(ij)) break;
            struct editorial_item *it = &sh->items[sh->n];
            memset(it, 0, sizeof *it);
            it->kind = parse_item_kind(jstr(ij, "type"), &it->is_library);
            COPY(it->id, jstr(ij, "id"));
            COPY(it->catalog_id, jstr(ij, "catalogId"));
            COPY(it->name, jstr(ij, "name"));
            COPY(it->subtitle, jstr(ij, "subtitle"));
            COPY(it->badge, jstr(ij, "badge"));
            COPY(it->art, jstr(ij, "art"));
            it->is_live = json_is_true(json_object_get(ij, "isLive"));
            if (!*it->name) continue;
            sh->n++;
        }
        if (sh->n > 0) h->n_shelves++;
    }
}

static void replace_hub(struct editorial_hub *h, json_t *data) {
    int offsets[EDITORIAL_MAX_SHELVES] = {0};
    for (int i = 0; i < h->n_shelves; i++) offsets[i] = h->shelves[i].scroll_off;
    editorial_parse_hub(h, data);
    for (int i = 0; i < h->n_shelves; i++)
        h->shelves[i].scroll_off = offsets[i] < h->shelves[i].n ? offsets[i] : h->shelves[i].n - 1;
}
void editorial_cached(struct app *a, const char *key) {
    if (!a->editorial) return;
    for (int i = 0; i < HUB_COUNT; i++) {
        struct editorial_hub *h = &a->editorial->hubs[i];
        if (h->loaded || strcmp(key, hub_names[i])) continue;
        json_t *data = snapshot_get(a, key);
        if (data && json_array_size(json_object_get(data, "shelves"))) {
            replace_hub(h, data);
            a->dirty = true;
        }
    }
}
void editorial_forget(struct app *a) {
    if (!a->editorial) return;
    for (int i = 0; i < HUB_COUNT; ++i) {
        struct editorial_hub *h = &a->editorial->hubs[i];
        h->n_shelves = 0;
        h->loaded = h->queued = h->failed = false;
        h->discard = h->loading;
        h->message[0] = 0;
    }
    seed_live_radio_fallback(&a->editorial->hubs[HUB_RADIO]);
    a->dirty = true;
}
static void on_editorial_done(void *opaque, json_t *data) {
    struct editorial_hub *h = opaque;
    struct app *a = h->owner;
    int hub = h - a->editorial->hubs;
    h->loading = false;
    a->dirty = true;
    if (h->discard) return;
    if (json_is_array(json_object_get(data, "shelves"))) {
        replace_hub(h, data);
        h->loaded = true;
        h->refreshed = time(NULL);
        h->failed = false;
        // Clearing the disk cache during a refresh must not cancel the
        // live view or let the in-flight response refill the cache.
        if (h->epoch == a->snapshot_epoch) snapshot_save(a, hub_names[hub], data);
        if (hub == HUB_RADIO && !h->n_shelves) seed_live_radio_fallback(h);
        if (!h->n_shelves && hub == HUB_CONCERTS)
            COPY(h->message, "No upcoming concerts found in your region.");
        else
            h->message[0] = 0;
    } else {
        h->failed = true;
        COPY(h->message, h->n_shelves ? "Could not refresh this page." : "Apple Music did not load this page.");
    }
}
static bool dispatch_hub(struct app *a, int hub) {
    struct editorial_hub *h = &a->editorial->hubs[hub];
    if (h->loading || !h->queued) return false;
    h->owner = a;
    h->epoch = a->snapshot_epoch;
    h->loading = true;
    h->queued = h->failed = h->discard = false;
    a->dirty = true;
    if (firefox_editorial(a->ff, hub_names[hub], on_editorial_done, h)) return true;
    // A synchronous launch failure can already have delivered NULL.
    if (h->loading) {
        h->loading = false;
        h->queued = true;
    }
    return false;
}
void editorial_load(struct app *a, int hub, bool force) {
    if (!a || !a->editorial || hub < 0 || hub >= HUB_COUNT) return;
    struct editorial_hub *h = &a->editorial->hubs[hub];
    if (a->offline || a->guest || !a->ff) {
        COPY(h->message, a->offline ? "Offline mode" : "Sign in to Apple Music to load this page.");
        a->dirty = true;
        return;
    }
    double age = difftime(time(NULL), h->refreshed);
    if (h->loading || h->queued || (!force && h->loaded && age >= 0 && age < 300)) return;
    if (!h->loaded) editorial_cached(a, hub_names[hub]);
    h->queued = true;
    dispatch_hub(a, hub);
}
// A login invalidates the previous profile's data. Refill only the view
// that's still visible when Firefox confirms the new session.
void editorial_after_login(struct app *a) {
    if (a->offline || a->guest || !a->ff) return;
    int hub = editorial_hub_for_page(a->page);
    if (hub >= 0)
        editorial_load(a, hub, true);
    else if (a->page == LIBRARY)
        refresh(a);
    a->dirty = true;
}
void editorial_tick(struct app *a) {
    if (!a || !a->editorial || !a->ff || a->offline || a->guest) return;
    int cur = editorial_hub_for_page(a->page);
    if (cur >= 0) dispatch_hub(a, cur);
    for (int i = 0; i < HUB_COUNT; i++) if (i != cur) dispatch_hub(a, i);
}

void editorial_scroll(struct app *a, int hub, int shelf, int delta) {
    if (!a || !a->editorial || hub < 0 || hub >= HUB_COUNT) return;
    struct editorial_hub *h = &a->editorial->hubs[hub];
    if (shelf < 0 || shelf >= h->n_shelves) return;
    struct editorial_shelf *sh = &h->shelves[shelf];
    int next = sh->scroll_off + delta;
    if (next < 0) next = 0;
    if (next >= sh->n) next = sh->n > 0 ? sh->n - 1 : 0;
    sh->scroll_off = next;
    a->dirty = true;
}

static bool is_digits(const char *s) {
    return s && s[0] >= '1' && s[0] <= '9' && strlen(s) <= 20 && s[strspn(s, "0123456789")] == 0;
}

static void play_direct(struct app *a, const struct editorial_item *it, const char *play_id, bool video) {
    if (a->offline || !a->ff) {
        COPY(a->status, "Apple Music requires an online session");
        a->dirty = true;
        return;
    }
    download_cancel_pending_play(a);
    if (!a->remote) local_stop(a);
    if (a->studio) pear_transition(a, 0);
    a->remote = true;
    bool ok = video ? firefox_video(a->ff, play_id, player_gain(a, a->volume))
                    : firefox_play(a->ff, play_id, player_gain(a, a->volume));
    if (!ok) {
        a->playing = a->pending = a->have_song = false;
        COPY(a->status, firefox_state(a->ff)->message);
        a->dirty = true;
        return;
    }
    struct song s = {0};
    COPY(s.id, play_id);
    COPY(s.name, it->name);
    COPY(s.artist, *it->subtitle ? it->subtitle : (it->is_live ? "Apple Music Radio" : "Apple Music"));
    COPY(s.art, it->art);
    s.video = video;
    a->started = false;
    a->current = s;
    a->queue_index = -1;
    a->position = 0;
    a->position_wall_ms = 0;
    a->position_ns = 0;
    a->duration = 0;
    a->playing = false;
    a->have_song = a->pending = true;
    COPY(a->status, firefox_state(a->ff)->message);
    a->dirty = true;
}

void editorial_activate(struct app *a, int hub, int shelf, int idx) {
    if (!a || !a->editorial || hub < 0 || hub >= HUB_COUNT) return;
    struct editorial_hub *h = &a->editorial->hubs[hub];
    if (shelf < 0 || shelf >= h->n_shelves) return;
    const struct editorial_shelf *sh = &h->shelves[shelf];
    if (idx < 0 || idx >= sh->n) return;
    const struct editorial_item *it = &sh->items[idx];
    char route[176];
    a->dirty = true;

    switch (it->kind) {
    case ED_ITEM_STATION:
        if (!strncmp(it->id, "ra.", 3)) {
            play_direct(a, it, it->id, false);
            return;
        }
        break;
    case ED_ITEM_SONG: {
        const char *sid = is_digits(it->catalog_id) ? it->catalog_id : it->id;
        if (is_digits(sid)) {
            play_direct(a, it, sid, false);
            return;
        }
        break;
    }
    case ED_ITEM_VIDEO: {
        const char *vid = is_digits(it->catalog_id) ? it->catalog_id : it->id;
        if (is_digits(vid)) {
            play_direct(a, it, vid, true);
            return;
        }
        break;
    }
    case ED_ITEM_ALBUM:
        if (it->is_library && !strncmp(it->id, "l.", 2)) {
            snprintf(route, sizeof route, "albums/%s/tracks", it->id);
            catalog_open(a, route, it->name);
            return;
        }
        if (is_digits(it->catalog_id) || is_digits(it->id)) {
            catalog_show(a, is_digits(it->catalog_id) ? it->catalog_id : it->id, CATALOG_ALBUM_ID);
            return;
        }
        break;
    case ED_ITEM_PLAYLIST:
        if (it->is_library && !strncmp(it->id, "p.", 2)) {
            snprintf(route, sizeof route, "playlists/%s/tracks", it->id);
            catalog_open(a, route, it->name);
            return;
        }
        if (!strncmp(it->id, "pl.", 3)) {
            snprintf(route, sizeof route, "catalog/playlists/%s/tracks", it->id);
            catalog_open(a, route, it->name);
            return;
        }
        break;
    case ED_ITEM_ARTIST:
        if (is_digits(it->catalog_id) || is_digits(it->id)) {
            catalog_show(a, is_digits(it->catalog_id) ? it->catalog_id : it->id, CATALOG_ARTIST_ID);
            return;
        }
        break;
    case ED_ITEM_CONCERT:
        if (is_digits(it->catalog_id)) {
            catalog_show(a, it->catalog_id, CATALOG_ARTIST_ID);
            return;
        }
        break;
    default:
        break;
    }

    // Graceful fallback: search the item's title in Apple Music.
    COPY(a->query, it->name);
    a->cider_view.search_artist_off = 0;
    a->cider_view.search_album_off = 0;
    navigate(a, SEARCH);
    a->typing = false;
    refresh(a);
}
