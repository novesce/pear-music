// SPDX-License-Identifier: GPL-3.0-only
#include "pages.h"
#include "library_browser.h"
#include "controls.h"
#include "firefox.h"
#include "scroll.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const json_t *get(const json_t *o, const char *k) { return json_object_get(o, k); }
static const char *str(const json_t *o, const char *k) {
    const char *s = json_string_value(json_object_get(o, k));
    return s ? s : "";
}
static void id_of(char out[25], const json_t *o, const char *k) {
    long long n = json_integer_value(json_object_get(o, k));
    if (n > 0)
        snprintf(out, 25, "%lld", n);
    else
        out[0] = 0;
}

struct pages *pages_get(struct app *a) {
    if (!a->pages && (a->pages = take(&a->storage, sizeof *a->pages))) *a->pages = (struct pages){.ticket = ~0u};
    return a->pages;
}
struct page_layout *pages_layout(struct app *a) {
    return &a->controls->view.page_layouts[a->catalog_mode ? PAGE_ARTIST : PAGE_ALBUM];
}
void pages_open(struct app *a, bool artist) {
    struct pages *p = pages_get(a);
    if (!p) return;
    // A request still out for the last page is ignored when it answers.
    unsigned asked = p->extras_ticket;
    *p = (struct pages){.ticket = a->catalog_ticket, .kind = artist ? PAGE_ARTIST : PAGE_ALBUM,
                        .extras_ticket = asked};
}
static struct pages *current(struct app *a) {
    struct pages *p = a->pages;
    return p && p->ticket == a->catalog_ticket ? p : NULL;
}

// "2001-02-06T08:00:00Z" reads "6 February 2001".
static void long_date(char *out, size_t n, const char *iso) {
    static const char *const months[] = {"January", "February", "March",     "April",   "May",      "June",
                                         "July",    "August",   "September", "October", "November", "December"};
    int y, m, d;
    if (sscanf(iso, "%4d-%2d-%2d", &y, &m, &d) == 3 && m >= 1 && m <= 12 && d >= 1 && d <= 31)
        snprintf(out, n, "%d %s %d", d, months[m - 1], y);
    else
        out[0] = 0;
}
void pages_album(struct app *a, const json_t *c) {
    struct pages *p = current(a);
    if (!p) return;
    id_of(p->album_id, c, "collectionId");
    long_date(p->released, sizeof p->released, str(c, "releaseDate"));
    COPY(p->genre, str(c, "primaryGenreName"));
    COPY(p->copyright, str(c, "copyright"));
    json_int_t n = json_integer_value(get(c, "trackCount"));
    p->track_count = n > 0 && n < 1000 ? (int)n : 0;
}

// iTunes names singles and EPs "Title - Single" and "Title - EP".
static int release_type(const char *name, size_t *cut) {
    static const char *const tails[] = {" - Single", " - EP"};
    size_t n = strlen(name);
    for (int i = 0; i < 2; i++) {
        size_t t = strlen(tails[i]);
        if (n > t && !strcmp(name + n - t, tails[i])) {
            *cut = n - t;
            return i + 1;
        }
    }
    *cut = n;
    return 0;
}
// The title without edition marks, to find other versions of an album:
// "Night (Deluxe Edition) [Remastered]" and "Night - EP" are both "night".
static void base_title(char out[192], const char *name) {
    size_t n = strcspn(name, "([");
    const char *dash = strstr(name, " - ");
    if (dash && (size_t)(dash - name) < n) n = (size_t)(dash - name);
    while (n && name[n - 1] == ' ') n--;
    if (n > 191) n = 191;
    for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)name[i]);
    out[n] = 0;
}
static int newest_first(const void *x, const void *y) {
    return strcmp(((const struct song *)y)->album, ((const struct song *)x)->album);
}
static struct song *card(struct page_cards *c) {
    if (c->n >= PAGE_CARDS) return NULL;
    struct song *s = &c->items[c->n++];
    *s = (struct song){0};
    return s;
}
void pages_albums(struct app *a, const json_t *results) {
    struct pages *p = current(a);
    if (!p) return;
    p->albums.n = p->singles.n = p->more_by.n = 0;
    p->has_latest = false;
    bool versions_from_apple = p->extras == EXTRAS_DONE && p->versions.n > 0;
    if (!versions_from_apple) p->versions.n = 0;
    char mine[192];
    base_title(mine, a->catalog_title);
    struct song all[100];
    int count = 0;
    size_t i;
    json_t *v;
    json_array_foreach(results, i, v) {
        if (strcmp(str(v, "wrapperType"), "collection") || count == (int)LEN(all)) continue;
        struct song *s = &all[count];
        *s = (struct song){0};
        id_of(s->id, v, "collectionId");
        const char *name = str(v, "collectionName");
        size_t cut;
        int type = release_type(name, &cut);
        snprintf(s->name, sizeof s->name, "%.*s", (int)(cut < sizeof s->name ? cut : sizeof s->name - 1), name);
        // Sorting key: the release date, newest first.
        COPY(s->album, str(v, "releaseDate"));
        COPY(s->art, str(v, "artworkUrl100"));
        s->duration = (int)json_integer_value(get(v, "trackCount"));
        s->video = type != 0; // marks a single or an EP while sorting
        snprintf(s->artist, sizeof s->artist, "%.4s%s", s->album, type == 1 ? " · Single" : type == 2 ? " · EP" : "");
        if (*s->id && *s->name) count++;
    }
    qsort(all, (size_t)count, sizeof *all, newest_first);
    for (int k = 0; k < count; k++) {
        struct song *s = &all[k];
        bool single = s->video;
        s->video = false;
        if (p->kind == PAGE_ALBUM) {
            if (!strcmp(s->id, p->album_id)) continue;
            char base[192];
            base_title(base, s->name);
            struct page_cards *to = *mine && !strcmp(base, mine) ? &p->versions : &p->more_by;
            if (to == &p->versions && versions_from_apple) continue;
            struct song *c = card(to);
            if (c) *c = *s;
            continue;
        }
        if (!p->has_latest) {
            p->latest = *s;
            p->has_latest = true;
            const char *kind = !single ? "Album" : strstr(s->artist, "· EP") ? "EP" : "Single";
            snprintf(p->latest.artist, sizeof p->latest.artist, "%s · %d %s", kind,
                     s->duration, s->duration == 1 ? "song" : "songs");
            long_date(p->latest.album, sizeof p->latest.album, s->album);
            if (s->duration <= 0) COPY(p->latest.artist, kind);
        }
        struct song *c = card(single ? &p->singles : &p->albums);
        if (c) *c = *s;
    }
    p->have_albums = true;
    a->dirty = true;
}
void pages_videos(struct app *a, const json_t *results) {
    struct pages *p = current(a);
    if (!p) return;
    p->videos.n = 0;
    struct song all[60];
    int count = 0;
    size_t i;
    json_t *v;
    json_array_foreach(results, i, v) {
        if (strcmp(str(v, "wrapperType"), "track") || strcmp(str(v, "kind"), "music-video") ||
            count == (int)LEN(all))
            continue;
        struct song *s = &all[count];
        *s = (struct song){0};
        id_of(s->id, v, "trackId");
        COPY(s->name, str(v, "trackName"));
        COPY(s->album, str(v, "releaseDate"));
        COPY(s->art, str(v, "artworkUrl100"));
        double ms = json_number_value(get(v, "trackTimeMillis"));
        s->duration = ms >= 1000 && ms <= 86400000 ? (int)(ms / 1000) : 0;
        snprintf(s->artist, sizeof s->artist, "%.4s", s->album);
        s->video = true;
        if (song_id(s->id) && *s->name) count++;
    }
    qsort(all, (size_t)count, sizeof *all, newest_first);
    for (int k = 0; k < count; k++) {
        struct song *c = card(&p->videos);
        if (c) *c = all[k];
    }
    p->have_videos = true;
    a->dirty = true;
}

// Cards from Pages.js: {id, name, caption, art}. Album and artist ids are
// catalog numbers; playlist ids are pl. names.
static void cards_from(struct page_cards *to, const json_t *list, bool playlists) {
    to->n = 0;
    size_t i;
    json_t *v;
    json_array_foreach(list, i, v) {
        const char *id = str(v, "id");
        bool ok = playlists ? !strncmp(id, "pl.", 3) && strlen(id) < sizeof to->items[0].id && id[3] &&
                                  !id[3 + strspn(id + 3, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")]
                            : song_id(id);
        if (!ok || !*str(v, "name")) continue;
        struct song *s = card(to);
        if (!s) break;
        COPY(s->id, id);
        COPY(s->name, str(v, "name"));
        COPY(s->artist, str(v, "caption"));
        COPY(s->art, str(v, "art"));
    }
}
void pages_extras(struct app *a, const json_t *d) {
    struct pages *p = current(a);
    if (!p) return;
    a->dirty = true;
    if (!json_is_object(d)) {
        p->extras = EXTRAS_FAILED;
        return;
    }
    p->extras = EXTRAS_DONE;
    COPY(p->about, str(d, "about"));
    p->favorite_known = json_is_boolean(get(d, "favorite"));
    p->favorite = json_is_true(get(d, "favorite"));
    if (*str(d, "portrait")) COPY(p->portrait.art, str(d, "portrait"));
    if (*str(d, "genre")) COPY(p->genre, str(d, "genre"));
    COPY(p->origin, str(d, "origin"));
    COPY(p->born, str(d, "born"));
    COPY(p->notes, str(d, "notes"));
    COPY(p->label, str(d, "label"));
    COPY(p->composers, str(d, "composers"));
    COPY(p->production, str(d, "production"));
    cards_from(&p->playlists, get(d, "playlists"), true);
    cards_from(&p->appears_on, get(d, "appearsOn"), false);
    cards_from(&p->similar, get(d, "similar"), false);
    // Apple's own list of other versions beats matching titles.
    struct page_cards apple;
    cards_from(&apple, get(d, "versions"), false);
    if (apple.n) p->versions = apple;
}
static void extras_done(void *arg, json_t *page) {
    struct app *a = arg;
    struct pages *p = a->pages;
    if (!p || p->extras_ticket != p->ticket || p->extras != EXTRAS_WAITING) return;
    pages_extras(a, page);
}
static bool needs_extras(const struct page_layout *l, enum page_kind kind) {
    static const enum page_section artist[] = {SEC_PLAYLISTS, SEC_APPEARS_ON, SEC_SIMILAR, SEC_ABOUT};
    static const enum page_section album[] = {SEC_VERSIONS, SEC_NOTES, SEC_RELEASE};
    const enum page_section *list = kind == PAGE_ARTIST ? artist : album;
    int n = kind == PAGE_ARTIST ? (int)LEN(artist) : (int)LEN(album);
    for (int i = 0; i < n; i++)
        if (page_layout_shown(l, list[i])) return true;
    return false;
}
// Resolve the credited artist only for the current selection. Ignore late
// replies after a switch, sign-out, or library refresh.
static void credit_done(void *arg, json_t *data) {
    struct app *a = arg;
    struct library_browser *b = &a->browser;
    if (!browser_page(a) || strcmp(a->library_route, "artists") || !*b->credit_song ||
        strcmp(b->credit_song, str(data, "song")) || !song_id(str(data, "artist")) ||
        strcasecmp(b->selected, str(data, "name"))) return;
    COPY(b->artist_id, str(data, "artist"));
    COPY(b->portrait.art, str(data, "portrait"));
    b->favorite_known = json_is_boolean(get(data, "favorite"));
    b->favorite = json_is_true(get(data, "favorite"));
    a->dirty = true;
}
void pages_credit(struct app *a) {
    struct library_browser *b = &a->browser;
    if (*b->credit_song || !*b->selected || !a->ff || a->guest || a->offline ||
        strcmp(a->library_route, "artists")) return;
    const struct list *l = &a->tabs[LIBRARY];
    for (int i = 0; i < l->n; i++) {
        const struct song *s = &l->songs[i];
        if (!song_id(s->id) || !browser_matches(a, s)) continue;
        COPY(b->credit_song, s->id);
        if (!firefox_page(a->ff, "credit", s->id, credit_done, a)) b->credit_song[0] = 0;
        break;
    }
}
void pages_fetch(struct app *a, double now) {
    struct pages *p = current(a);
    if (!p || a->page != CATALOG || p->extras != EXTRAS_NONE) return;
    bool artist = p->kind == PAGE_ARTIST;
    const char *id = artist ? a->catalog_artist_id : p->album_id;
    if (!artist && !needs_extras(pages_layout(a), p->kind)) return;
    if (!song_id(id) && (a->catalog_pending || !*a->catalog_title)) return;
    if (!song_id(id) || !a->ff || a->offline || a->guest) {
        p->extras = EXTRAS_FAILED;
        return;
    }
    // The player answers one request at a time: try again shortly.
    if (p->attempts && now - p->tried_at < 1000) return;
    if (p->attempts >= 30) {
        a->dirty = true;
        p->extras = EXTRAS_FAILED;
        return;
    }
    p->attempts++;
    p->tried_at = now;
    if (firefox_page(a->ff, artist ? "artist" : "album", id, extras_done, a)) {
        p->extras = EXTRAS_WAITING;
        p->extras_ticket = p->ticket;
    }
}

bool pages_custom(struct app *a) {
    // The standard album includes release credits after the last song.
    // Keep the same pixel scroll model when a listener edits the sections.
    return a->page == CATALOG && current(a);
}
static void changed(struct app *a) {
    a->controls->changed = true;
    a->dirty = true;
}
void pages_action(struct app *a, int data) {
    struct pages *p = current(a);
    struct page_layout *l = pages_layout(a);
    if (!p) return;
    enum page_section s = data & 255;
    a->dirty = true;
    switch (data >> 8) {
    case PA_EDIT:
        p->editing = !p->editing;
        p->dragging = false;
        // Leaving Edit page on today's layout goes back to the song list.
        a->tabs[CATALOG].first = p->scroll = 0;
        break;
    case PA_RESET:
        page_layout_default(l, p->kind);
        p->expanded = 0;
        p->scroll = 0;
        changed(a);
        break;
    case PA_SHOW:
        page_layout_toggle(l, s);
        changed(a);
        break;
    case PA_UP:
    case PA_DOWN:
        if (page_layout_step(l, s, data >> 8 == PA_UP ? -1 : 1)) changed(a);
        break;
    case PA_STYLE:
        page_layout_set_row(l, s, !page_layout_row(l, s));
        if (s < SEC_COUNT) p->expanded &= ~(1u << s);
        changed(a);
        break;
    case PA_COUNT:
        l->top_songs = page_layout_next_count(l->top_songs);
        p->expanded &= ~(1u << SEC_TOP_SONGS);
        changed(a);
        break;
    case PA_PREV:
        if (s < SEC_COUNT && p->shelf[s] > 0) --p->shelf[s];
        break;
    case PA_NEXT:
        if (s < SEC_COUNT && p->shelf[s] < PAGE_CARDS - 1) ++p->shelf[s];
        break;
    case PA_MORE:
        if (s < SEC_COUNT) p->expanded ^= 1u << s;
        break;
    }
}
// A section can follow several rows of artwork. Arrow keys must reveal the
// selected song at its measured position, even when that position changes.
bool pages_key(struct app *a, unsigned key) {
    if (!pages_custom(a)) return false;
    struct pages *p = a->pages;
    if (p->editing && key == XKB_KEY_Escape) {
        if (p->dragging)
            pages_drag_end(a, false);
        else
            pages_action(a, PAGE_OP(PA_EDIT, 0));
        return true;
    }
    if (p->editing || !p->song_count) {
        if (key == XKB_KEY_Return || key == XKB_KEY_Menu || key == XKB_KEY_F10) return true;
        if (key != XKB_KEY_Up && key != XKB_KEY_Down) return false;
        scroll_pixels(a, key == XKB_KEY_Up ? -60 : 60, true, scroll_clock());
        return true;
    }
    if (key != XKB_KEY_Up && key != XKB_KEY_Down) return false;
    struct list *l = &a->tabs[CATALOG];
    if (key == XKB_KEY_Up && l->selected > 0) l->selected--;
    if (key == XKB_KEY_Down && l->selected + 1 < p->song_count) l->selected++;
    int stride = a->controls->view.compact ? 48 : 60;
    int y = p->song_top + l->selected * stride;
    int target = y < p->scroll ? y : y + stride - p->viewport;
    if ((y < p->scroll || target > p->scroll) && !scroll_glide_to(a, target, scroll_clock()))
        p->scroll = target;
    return true;
}

const struct page_cards *pages_cards(const struct pages *p, enum page_section s) {
    switch (s) {
    case SEC_ALBUMS: return &p->albums;
    case SEC_SINGLES: return &p->singles;
    case SEC_VIDEOS: return &p->videos;
    case SEC_PLAYLISTS: return &p->playlists;
    case SEC_APPEARS_ON: return &p->appears_on;
    case SEC_SIMILAR: return &p->similar;
    case SEC_MORE_BY: return &p->more_by;
    case SEC_VERSIONS: return &p->versions;
    default: return NULL;
    }
}
// Videos play from Videos, which then lists the artist's other videos.
static void play_video(struct app *a, struct pages *p, int i) {
    struct list *l = &a->tabs[VIDEOS];
    l->n = l->first = l->selected = 0;
    for (int k = 0; k < p->videos.n && k < CAP; k++) {
        l->songs[l->n] = p->videos.items[k];
        COPY(l->songs[l->n].artist, a->catalog_artist);
        l->songs[l->n++].album[0] = 0;
    }
    COPY(a->query, a->catalog_artist);
    navigate(a, VIDEOS);
    player_select(a, i);
}
void pages_item(struct app *a, int data) {
    struct pages *p = current(a);
    if (!p) return;
    enum page_section s = data >> 8;
    int i = data & 255;
    if (s == SEC_LATEST) {
        if (p->has_latest) catalog_show(a, p->latest.id, CATALOG_ALBUM_ID);
        return;
    }
    const struct page_cards *c = pages_cards(p, s);
    if (!c || i < 0 || i >= c->n) return;
    char id[sizeof c->items[i].id];
    COPY(id, c->items[i].id);
    if (s == SEC_SIMILAR) {
        struct song artist = c->items[i];
        unsigned ticket = a->catalog_ticket;
        catalog_show(a, id, CATALOG_ARTIST_ID);
        if (a->catalog_ticket != ticket && a->pages) {
            COPY(a->catalog_title, artist.name);
            COPY(a->pages->portrait.art, artist.art);
        }
    } else if (s == SEC_VIDEOS)
        play_video(a, p, i);
    else if (s == SEC_PLAYLISTS) {
        char route[sizeof a->library_route], name[128];
        snprintf(route, sizeof route, "catalog/playlists/%s/tracks", id);
        COPY(name, c->items[i].name);
        catalog_open(a, route, name);
    } else
        catalog_show(a, id, CATALOG_ALBUM_ID);
}
void pages_drag(struct app *a, int slot, int y) {
    struct pages *p = current(a);
    if (!p || !p->editing || slot < 0 || slot >= pages_layout(a)->count) return;
    p->dragging = true;
    p->drag_slot = p->drop_slot = slot;
    p->drag_grab = y - p->slot_top[slot];
    p->drag_y = y;
    a->dirty = true;
}
void pages_drag_move(struct app *a, int y) {
    struct pages *p = current(a);
    if (!p || !p->dragging) return;
    const struct page_layout *l = pages_layout(a);
    // The drop slot counts the other sections whose middle lies above.
    int target = 0;
    for (int i = 0; i < l->count; i++)
        if (i != p->drag_slot && y > (p->slot_top[i] + p->slot_bottom[i]) / 2) target++;
    if (p->drag_y == y && p->drop_slot == target) return;
    p->drag_y = y;
    p->drop_slot = target;
    a->dirty = true;
}
void pages_drag_end(struct app *a, bool commit) {
    struct pages *p = current(a);
    if (!p || !p->dragging) return;
    p->dragging = false;
    if (commit && page_layout_move(pages_layout(a), p->drag_slot, p->drop_slot)) changed(a);
    a->dirty = true;
}

int pages_count(const struct app *a, enum page_section s) {
    const struct pages *p = a->pages;
    if (!p || p->ticket != a->catalog_ticket) return 0;
    switch (s) {
    case SEC_TOP_SONGS:
    case SEC_TRACKS: return a->tabs[CATALOG].n;
    case SEC_LATEST: return p->has_latest;
    case SEC_ABOUT: return *p->about || *p->origin || *p->born;
    case SEC_NOTES: return *p->notes != 0;
    case SEC_RELEASE:
        return *p->released || *p->genre || p->track_count || *p->copyright || *p->label ||
               *p->composers || *p->production;
    default: {
        const struct page_cards *c = pages_cards(p, s);
        return c ? c->n : 0;
    }
    }
}
const char *pages_empty(const struct app *a, enum page_section s) {
    const struct pages *p = a->pages;
    bool apple = s == SEC_PLAYLISTS || s == SEC_APPEARS_ON || s == SEC_SIMILAR || s == SEC_ABOUT || s == SEC_NOTES;
    bool artist = a->catalog_mode;
    if (a->offline && !a->guest) return "Offline mode";
    if (s == SEC_TOP_SONGS || s == SEC_TRACKS)
        return *a->catalog_title ? "No playable songs in this region." : "Loading…";
    if (apple && p && p->extras == EXTRAS_FAILED)
        return a->ff && !a->guest ? "Apple Music did not answer. Sign in to see this." : "Sign in to Apple Music to see this.";
    if (s == SEC_VERSIONS && p && (p->extras == EXTRAS_NONE || p->extras == EXTRAS_WAITING ||
                                     (!p->have_albums && a->catalog_pending)))
        return "Loading…";
    if (p && !a->catalog_pending && *a->catalog_title && !apple &&
        ((s == SEC_VIDEOS && !p->have_videos) ||
         ((page_section_cards(s) || s == SEC_LATEST) && !p->have_albums)))
        return "Could not load this section.";
    if ((!*a->catalog_title && a->catalog_pending) || (apple && p && p->extras != EXTRAS_DONE) ||
        ((s == SEC_ALBUMS || s == SEC_SINGLES || s == SEC_LATEST || s == SEC_MORE_BY) && p && !p->have_albums) ||
        (s == SEC_VIDEOS && p && !p->have_videos))
        return "Loading…";
    return artist ? "Nothing here for this artist." : "Nothing here for this album.";
}
