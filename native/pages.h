// SPDX-License-Identifier: GPL-3.0-only
// What album and artist pages show beyond their songs, and Edit page. The
// public catalog lookup fills albums, singles, videos and release details;
// the signed-in Apple Music player adds playlists, appearances, similar
// artists, the artist's story and an album's notes. Their order and
// visibility are page_layout.h, kept in Preferences.
#pragma once
#include "app.h"
#include "page_layout.h"
#include <jansson.h>

enum { PAGE_CARDS = 30 };
struct page_cards {
    struct song items[PAGE_CARDS]; // id, name, artist (the caption) and art
    int n;
};
enum page_extras { EXTRAS_NONE, EXTRAS_WAITING, EXTRAS_DONE, EXTRAS_FAILED };
struct pages {
    unsigned ticket; // the catalog page this content belongs to
    enum page_kind kind;
    bool editing;
    // Public catalog lookup.
    struct page_cards albums, singles, videos, more_by, versions;
    struct song portrait;
    bool favorite_known, favorite;
    int shelf[SEC_COUNT];
    struct song latest; // album holds its date, artist its kind and length
    bool has_latest, have_albums, have_videos;
    char album_id[25], released[40], genre[64], copyright[256];
    int track_count;
    // Apple Music, through the signed-in player.
    struct page_cards playlists, appears_on, similar;
    char about[3000], origin[128], born[64], notes[3000], label[160], composers[1024], production[1024];
    enum page_extras extras;
    unsigned extras_ticket;
    int attempts;
    double tried_at;
    // Edit page and the view.
    uint32_t expanded; // sections showing every card or all of their text
    bool dragging;
    int drag_slot, drag_y, drag_grab, drop_slot;
    int slot_top[PAGE_SLOTS], slot_bottom[PAGE_SLOTS]; // last frame, for dropping
    // Keep pixel scrolling separate from the player's song index.
    bool section_view;
    int scroll, song_top, song_count, viewport;
};
// The data of PAGE_ACTION: an operation, and for most a section.
enum page_op { PA_EDIT, PA_RESET, PA_SHOW, PA_UP, PA_DOWN, PA_STYLE, PA_COUNT, PA_MORE, PA_PREV, PA_NEXT };
#define PAGE_OP(op, section) ((op) << 8 | (section))

struct pages *pages_get(struct app *);
struct page_layout *pages_layout(struct app *);
// The catalog page opened a new album or artist: forget the last one.
void pages_open(struct app *, bool artist);
bool pages_snapshot(struct app *, json_t *fixture);
// Public lookup results: the album itself, the artist's albums, their videos.
void pages_album(struct app *, const json_t *collection);
void pages_albums(struct app *, const json_t *results);
void pages_videos(struct app *, const json_t *results);
// Apple Music's part, as Pages.js projects it. NULL when it failed.
void pages_extras(struct app *, const json_t *data);
// Asks the player for Apple Music's part once a section needs it.
void pages_fetch(struct app *, double now_ms);
void pages_credit(struct app *);
// Whether the page draws with sections rather than as today's song list.
bool pages_custom(struct app *);
void pages_action(struct app *, int data);
void pages_item(struct app *, int data);
const struct page_cards *pages_cards(const struct pages *, enum page_section);
bool pages_key(struct app *, unsigned key);
// Dragging a section by its handle in Edit page, in page coordinates.
void pages_drag(struct app *, int slot, int y);
void pages_drag_move(struct app *, int y);
void pages_drag_end(struct app *, bool commit);
// Sections that would show nothing yet, and why.
int pages_count(const struct app *, enum page_section);
const char *pages_empty(const struct app *, enum page_section);
