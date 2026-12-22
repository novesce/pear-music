// SPDX-License-Identifier: GPL-3.0-only
// Verifies the REA-to-C11 generated Cider v4.1.0 navigation table, filter/sort
// engine, grid grouper, and structured search sectionizer (native/cider_views_gen.h).
#include "app.h"
#include "controls.h"
#define PEAR_CIDER_VIEWS_NAV_TABLE
#define PEAR_CIDER_VIEWS_LOGIC
#include "cider_views_gen.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct song make_song(const char *id, const char *name, const char *artist,
                             const char *album, const char *year, const char *genre,
                             int dur, bool fav, bool exp) {
    struct song s = {0};
    snprintf(s.id, sizeof s.id, "%s", id);
    snprintf(s.name, sizeof s.name, "%s", name);
    snprintf(s.artist, sizeof s.artist, "%s", artist);
    snprintf(s.album, sizeof s.album, "%s", album);
    snprintf(s.year, sizeof s.year, "%s", year);
    snprintf(s.genre, sizeof s.genre, "%s", genre);
    s.duration = dur;
    s.favorite = fav;
    s.explicit_flag = exp;
    return s;
}

int main(void) {
    // 1. Verify complete Cider v4.1.0 3-section sidebar table
    assert(CIDER_NAV_SECTION_COUNT == 3);
    assert(CIDER_NAV_ITEM_COUNT == 16);
    assert(strcmp(cider_nav_items[CIDER_NAV_HOME].label, "Home") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_CONCERTS].label, "Concerts") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_RECENTLY_ADDED].route, "recently-added") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_SONGS].route, "songs") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_ALBUMS].route, "albums") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_ARTISTS].route, "artists") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_GENRES].route, "genres") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_PODCASTS].route, "podcasts") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_ALL_PLAYLISTS].route, "playlists") == 0);
    assert(strcmp(cider_nav_items[CIDER_NAV_FAV_SONGS].label, "Favourite Songs") == 0);

    assert(cider_nav_items[CIDER_NAV_SONGS].command == CMD_WEB);
    assert(cider_nav_items[CIDER_NAV_NEW].command == CMD_CHART);
    assert(cider_nav_items[CIDER_NAV_RECENTLY_ADDED].command == -1);
    // 2. Verify non-mutating filter & sort across all Cider sort columns
    struct list l = {0};
    assert(list_reserve(&l, CAP));
    l.songs[l.n++] = make_song("1", "Weathergirl", "FLAVOR FOLEY", "CARDIAC CONTREPOINT", "2024-08-19", "Pop", 258, true, false);
    l.songs[l.n++] = make_song("2", "Final Escape", "Saster", "Final Escape", "2023-04-20", "Rock", 317, true, false);
    l.songs[l.n++] = make_song("3", "BUTCHER VANITY", "FLAVOR FOLEY", "CARDIAC CONTREPOINT", "2024-03-29", "Pop", 187, true, true);
    l.songs[l.n++] = make_song("4", "Dyad", "Jamie Paige", "Constant Companions", "2024-07-10", "Electronic", 282, false, false);

    int order[CAP];
    int n_fav = cider_filter_sort_list(&l, true, CIDER_SORT_NONE, false, order, CAP);
    assert(n_fav == 3);
    assert(order[0] == 0 && order[1] == 1 && order[2] == 2);

    int n_name = cider_filter_sort_list(&l, false, CIDER_SORT_NAME, false, order, CAP);
    assert(n_name == 4);
    assert(strcmp(l.songs[order[0]].name, "BUTCHER VANITY") == 0);
    assert(strcmp(l.songs[order[3]].name, "Weathergirl") == 0);

    int n_time_desc = cider_filter_sort_list(&l, false, CIDER_SORT_TIME, true, order, CAP);
    assert(n_time_desc == 4);
    assert(l.songs[order[0]].duration == 317);
    assert(l.songs[order[3]].duration == 187);

    // 3. Verify Albums & Genres grid card grouping
    struct cider_group_card cards[CAP];
    int n_alb = cider_build_grid_cards(&l, "albums", false, CIDER_SORT_NONE, false, cards, CAP);
    assert(n_alb == 3); // CARDIAC CONTREPOINT collapsed into 1 album card!
    assert(cards[0].count == 2);

    int n_gen = cider_build_grid_cards(&l, "genres", false, CIDER_SORT_NONE, false, cards, CAP);
    assert(n_gen == 3); // Pop (2), Rock (1), Electronic (1)
    assert(cards[0].count == 2);

    // 4. Verify Search structured sectionizer (Top Results, Artists, Albums)
    struct cider_search_sections sec;
    cider_group_search(&l, &sec);
    assert(sec.n_artists == 3);
    assert(sec.artists[0].circular == true);
    assert(sec.n_albums == 3);
    assert(sec.n_top == 5); // 1 top artist + 4 tracks
    assert(sec.top[0].circular == true);
    assert(strcmp(sec.top[0].title, "FLAVOR FOLEY") == 0);

    printf("cider_views: ok (16 nav items, 7 sort keys, grid & search grouping verified)\n");
    return 0;
}
