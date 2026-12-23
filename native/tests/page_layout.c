// SPDX-License-Identifier: GPL-3.0-only
// The album and artist page layout model: defaults, ordering, hiding,
// card styles, top song counts, and saving and loading the settings.
#include "page_layout.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void order_is(const struct page_layout *l, const int *want, int n) {
    assert(l->count == n);
    for (int i = 0; i < n; i++) assert(l->order[i] == want[i]);
}
static void defaults(void) {
    struct page_layout l;
    page_layout_default(&l, PAGE_ARTIST);
    static const int artist[] = {SEC_TOP_SONGS, SEC_LATEST,     SEC_ALBUMS,  SEC_SINGLES, SEC_VIDEOS,
                                 SEC_PLAYLISTS, SEC_APPEARS_ON, SEC_SIMILAR, SEC_ABOUT};
    order_is(&l, artist, 9);
    // A profile starts with a top-five preview and all available shelves.
    assert(page_layout_shown(&l, SEC_TOP_SONGS) && l.top_songs == 5);
    for (int i = 1; i < 9; i++) assert(page_layout_shown(&l, artist[i]));
    assert(page_layout_row(&l, SEC_ALBUMS) && page_layout_row(&l, SEC_SINGLES));
    assert(!page_layout_row(&l, SEC_ABOUT) && !page_layout_row(&l, SEC_TOP_SONGS));
    assert(page_layout_slot(&l, SEC_TRACKS) == -1 && !page_layout_shown(&l, SEC_TRACKS));
    assert(page_layout_is_default(&l, PAGE_ARTIST) && !page_layout_is_default(&l, PAGE_ALBUM));

    page_layout_default(&l, PAGE_ALBUM);
    static const int album[] = {SEC_TRACKS, SEC_MORE_BY, SEC_VERSIONS, SEC_NOTES, SEC_RELEASE};
    order_is(&l, album, 5);
    assert(page_layout_shown(&l, SEC_TRACKS) && page_layout_shown(&l, SEC_RELEASE));
    page_layout_toggle(&l, SEC_RELEASE);
    assert(!page_layout_shown(&l, SEC_RELEASE) && !page_layout_is_default(&l, PAGE_ALBUM));
    assert(page_layout_slot(&l, SEC_TOP_SONGS) == -1);
    assert(!strcmp(page_section_title(SEC_RELEASE), "Credits & release"));
    assert(!strcmp(page_section_key(SEC_SIMILAR), "similarArtists"));
    assert(page_section_cards(SEC_VERSIONS) && !page_section_cards(SEC_NOTES));
}
static void ordering(void) {
    struct page_layout l;
    page_layout_default(&l, PAGE_ALBUM);
    // Down, then up again past the top, which does nothing.
    assert(page_layout_step(&l, SEC_TRACKS, 1));
    order_is(&l, (const int[]){SEC_MORE_BY, SEC_TRACKS, SEC_VERSIONS, SEC_NOTES, SEC_RELEASE}, 5);
    assert(page_layout_step(&l, SEC_MORE_BY, 1) && page_layout_step(&l, SEC_MORE_BY, -1));
    assert(!page_layout_step(&l, SEC_MORE_BY, -1) && !page_layout_step(&l, SEC_RELEASE, 1));
    assert(!page_layout_step(&l, SEC_ALBUMS, 1)); // not on an album page
    // Dragging the last to the first and back, and a few no-ops.
    assert(page_layout_move(&l, 4, 0));
    order_is(&l, (const int[]){SEC_RELEASE, SEC_MORE_BY, SEC_TRACKS, SEC_VERSIONS, SEC_NOTES}, 5);
    assert(page_layout_move(&l, 0, 4));
    order_is(&l, (const int[]){SEC_MORE_BY, SEC_TRACKS, SEC_VERSIONS, SEC_NOTES, SEC_RELEASE}, 5);
    assert(page_layout_move(&l, 1, 3));
    order_is(&l, (const int[]){SEC_MORE_BY, SEC_VERSIONS, SEC_NOTES, SEC_TRACKS, SEC_RELEASE}, 5);
    assert(!page_layout_move(&l, 2, 2) && !page_layout_move(&l, -1, 2) && !page_layout_move(&l, 0, 5));
    assert(!page_layout_is_default(&l, PAGE_ALBUM));
}
static void hiding(void) {
    struct page_layout l;
    page_layout_default(&l, PAGE_ARTIST);
    page_layout_toggle(&l, SEC_ALBUMS);
    page_layout_toggle(&l, SEC_TOP_SONGS);
    assert(!page_layout_shown(&l, SEC_ALBUMS) && !page_layout_shown(&l, SEC_TOP_SONGS));
    page_layout_toggle(&l, SEC_TRACKS); // not on this page
    assert(!page_layout_shown(&l, SEC_TRACKS));
    page_layout_toggle(&l, SEC_ALBUMS);
    page_layout_toggle(&l, SEC_TOP_SONGS);
    assert(page_layout_is_default(&l, PAGE_ARTIST));
    // Hiding keeps the place: a hidden section moves like any other.
    assert(page_layout_step(&l, SEC_ABOUT, -1) && page_layout_slot(&l, SEC_ABOUT) == 7);
    page_layout_set_row(&l, SEC_ALBUMS, true);
    page_layout_set_row(&l, SEC_ABOUT, true); // text has no row style
    assert(page_layout_row(&l, SEC_ALBUMS) && !page_layout_row(&l, SEC_ABOUT));
    assert(page_layout_next_count(0) == 5 && page_layout_next_count(5) == 10 &&
           page_layout_next_count(10) == 20 && page_layout_next_count(20) == 0 &&
           page_layout_next_count(7) == 0);
}
static void saving(void) {
    struct page_layout layouts[PAGE_KINDS], back[PAGE_KINDS];
    for (int k = 0; k < PAGE_KINDS; k++) page_layout_default(&layouts[k], k);
    // Defaults write nothing, and an empty file reads as the defaults.
    json_t *settings = json_object();
    page_layouts_write(layouts, settings);
    assert(json_object_size(settings) == 0);
    page_layouts_read(back, settings);
    for (int k = 0; k < PAGE_KINDS; k++) assert(page_layout_is_default(&back[k], k));

    struct page_layout *artist = &layouts[PAGE_ARTIST];
    page_layout_toggle(artist, SEC_ALBUMS);
    page_layout_toggle(artist, SEC_ABOUT);
    page_layout_set_row(artist, SEC_ALBUMS, true);
    page_layout_set_row(artist, SEC_SIMILAR, false);
    page_layout_move(artist, 8, 0);
    artist->top_songs = 10;
    page_layouts_write(layouts, settings);
    assert(json_object_get(settings, "artistPageLayout") && !json_object_get(settings, "albumPageLayout"));
    char *text = json_dumps(settings, JSON_COMPACT);
    json_t *reread = json_loads(text, 0, NULL);
    free(text);
    page_layouts_read(back, reread);
    assert(back[PAGE_ARTIST].count == artist->count &&
           !memcmp(back[PAGE_ARTIST].order, artist->order, artist->count) &&
           back[PAGE_ARTIST].hidden == artist->hidden && back[PAGE_ARTIST].rows == artist->rows &&
           back[PAGE_ARTIST].top_songs == 10 && page_layout_is_default(&back[PAGE_ALBUM], PAGE_ALBUM));
    assert(!page_layout_shown(&back[PAGE_ARTIST], SEC_ABOUT) && back[PAGE_ARTIST].order[0] == SEC_ABOUT);
    json_decref(reread);

    // Back to the defaults removes the key again.
    page_layout_default(artist, PAGE_ARTIST);
    page_layouts_write(layouts, settings);
    assert(json_object_size(settings) == 0);
    json_decref(settings);
}
static void loading(void) {
    struct page_layout l;
    // Unknown, repeated and other-page names are skipped, sections missing
    // from an older file keep their default place and visibility, and a
    // count Pear does not offer falls back to five.
    json_t *saved = json_loads("{\"sections\":[{\"id\":\"releaseInfo\",\"show\":true},"
                               "{\"id\":\"lyrics\",\"show\":true},{\"id\":\"albums\",\"show\":true},"
                               "{\"id\":\"tracks\",\"show\":false},{\"id\":\"releaseInfo\",\"show\":false},"
                               "{\"id\":\"moreByArtist\",\"style\":\"grid\"},{\"id\":7}],\"topSongs\":7}",
                               0, NULL);
    assert(saved);
    page_layout_load(&l, PAGE_ALBUM, saved);
    order_is(&l, (const int[]){SEC_RELEASE, SEC_TRACKS, SEC_MORE_BY, SEC_VERSIONS, SEC_NOTES}, 5);
    assert(page_layout_shown(&l, SEC_RELEASE) && !page_layout_shown(&l, SEC_TRACKS));
    assert(!page_layout_shown(&l, SEC_MORE_BY) && !page_layout_row(&l, SEC_MORE_BY));
    assert(!page_layout_shown(&l, SEC_VERSIONS) && page_layout_row(&l, SEC_VERSIONS));
    assert(l.top_songs == 0);
    page_layout_load(&l, PAGE_ARTIST, saved);
    assert(l.count == 9 && l.order[2] == SEC_ALBUMS && page_layout_shown(&l, SEC_ALBUMS));
    assert(l.order[0] == SEC_TOP_SONGS && page_layout_shown(&l, SEC_TOP_SONGS) && l.top_songs == 5);
    assert(l.order[1] == SEC_LATEST && l.order[8] == SEC_ABOUT && page_layout_shown(&l, SEC_ABOUT));
    json_decref(saved);
    // Garbage reads as the defaults.
    json_t *junk = json_loads("{\"sections\":\"albums\",\"topSongs\":\"ten\"}", 0, NULL);
    page_layout_load(&l, PAGE_ARTIST, junk);
    assert(page_layout_is_default(&l, PAGE_ARTIST));
    page_layout_load(&l, PAGE_ALBUM, NULL);
    assert(page_layout_is_default(&l, PAGE_ALBUM));
    json_decref(junk);
}
int main(void) {
    defaults();
    ordering();
    hiding();
    saving();
    loading();
    puts("Page layouts: defaults, ordering, hiding, styles, counts, saving and loading.");
    return 0;
}
