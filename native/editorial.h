// SPDX-License-Identifier: GPL-3.0-only
// Cider-compatible Apple Music editorial hubs (Home, New, Radio, Concerts).
#ifndef PEAR_EDITORIAL_H
#define PEAR_EDITORIAL_H
#include "app.h"
#include <stdbool.h>
#include <jansson.h>

struct app;

enum editorial_hub_id {
    HUB_HOME = 0,
    HUB_NEW = 1,
    HUB_RADIO = 2,
    HUB_CONCERTS = 3,
    HUB_COUNT
};

enum editorial_shelf_kind {
    SHELF_CARDS = 0,
    SHELF_LIVE_RADIO = 1,
    SHELF_HERO = 2,
    SHELF_CONCERTS = 3
};

enum editorial_item_kind {
    ED_ITEM_UNKNOWN = 0,
    ED_ITEM_SONG,
    ED_ITEM_ALBUM,
    ED_ITEM_PLAYLIST,
    ED_ITEM_STATION,
    ED_ITEM_ARTIST,
    ED_ITEM_VIDEO,
    ED_ITEM_CONCERT
};

enum {
    EDITORIAL_MAX_SHELVES = 14,
    EDITORIAL_MAX_ITEMS = 20
};

struct editorial_item {
    enum editorial_item_kind kind;
    char id[96];
    char catalog_id[25];
    char name[192];
    char subtitle[192];
    char badge[64];
    char art[768];
    bool is_live;
    bool is_library;
};

struct editorial_shelf {
    enum editorial_shelf_kind kind;
    char title[128];
    char subtitle[160];
    int n;
    int scroll_off;
    struct editorial_item items[EDITORIAL_MAX_ITEMS];
};

struct editorial_hub {
    struct app *owner;
    unsigned epoch;
    long refreshed;
    int n_shelves;
    bool loading, discard;
    bool loaded;
    bool queued;
    bool failed;
    char message[160];
    struct editorial_shelf shelves[EDITORIAL_MAX_SHELVES];
};

// A separately owned snapshot keeps the featured record independent of
// the open catalog page, the public chart, and the playing queue.
struct home_record {
    char id[25];
    unsigned epoch, queue_revision;
    bool pending, failed, complete;
    struct list tracks;
};

struct editorial_state {
    struct home_record record;
    struct editorial_hub hubs[HUB_COUNT];
    bool new_show_chart; // allow toggling classic Top 50 view on New page
};

struct editorial_state *editorial_open(void);
void editorial_close(struct editorial_state *e);
void editorial_cached(struct app *, const char *key);
void editorial_forget(struct app *);
void editorial_after_login(struct app *a);
void editorial_load(struct app *a, int hub, bool force);
void editorial_tick(struct app *a);
int editorial_feature(const struct editorial_hub *home);
const struct list *editorial_record(const struct editorial_state *e);
void editorial_parse_hub(struct editorial_hub *h, json_t *data);
void editorial_activate(struct app *a, int hub, int shelf, int item);
void editorial_scroll(struct app *a, int hub, int shelf, int delta);
int editorial_hub_for_page(int page);

#endif
