// SPDX-License-Identifier: GPL-3.0-only
// Album and artist page content from invented catalog answers, and the
// Edit page actions on the saved layout.
#include "pages.h"
#include "controls.h"
#include "scroll.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct app a;
static struct controls *c;
static char shown_id[25], opened_route[176];
static int shown_how = -1, selected = -1, page_requests;
static void (*answer)(void *, json_t *);
static void *answer_arg;

bool song_id(const char *s) {
    return s && *s && s[0] != '0' && strlen(s) <= 20 && strspn(s, "0123456789") == strlen(s);
}
void catalog_show(struct app *app, const char *id, int how) {
    (void)app;
    COPY(shown_id, id);
    shown_how = how;
}
void catalog_open(struct app *app, const char *route, const char *title) {
    (void)app;
    (void)title;
    COPY(opened_route, route);
}
void navigate(struct app *app, enum page page) { app->page = page; }
void player_select(struct app *app, int i) {
    assert(app->page == VIDEOS);
    selected = i;
}
bool firefox_page(struct firefox *f, const char *kind, const char *id, void (*done)(void *, json_t *), void *arg) {
    (void)f;
    page_requests++;
    assert(!strcmp(kind, a.catalog_mode ? "artist" : "album") && song_id(id));
    answer = done;
    answer_arg = arg;
    return true;
}

static json_t *parse(const char *text) {
    json_t *j = json_loads(text, 0, NULL);
    assert(j);
    return j;
}
static void open_page(bool artist) {
    a.catalog_ticket++;
    a.catalog_mode = artist;
    a.catalog_title[0] = 0;
    a.page = CATALOG;
    pages_open(&a, artist);
}
static void artist_page(void) {
    open_page(true);
    COPY(a.catalog_artist, "The Paper Lanterns");
    COPY(a.catalog_artist_id, "500");
    struct pages *p = a.pages;
    assert(p && p->kind == PAGE_ARTIST && !strcmp(pages_empty(&a, SEC_ALBUMS), "Loading…"));
    json_t *albums = parse(
        "[{\"wrapperType\":\"artist\",\"artistId\":500},"
        "{\"wrapperType\":\"collection\",\"collectionId\":11,\"collectionName\":\"Harbour Lights\","
        "\"releaseDate\":\"2015-04-03T07:00:00Z\",\"trackCount\":11,\"artworkUrl100\":\"https://is1.mzstatic.com/a/100x100bb.jpg\"},"
        "{\"wrapperType\":\"collection\",\"collectionId\":12,\"collectionName\":\"Small Hours - Single\","
        "\"releaseDate\":\"2023-09-01T07:00:00Z\",\"trackCount\":1},"
        "{\"wrapperType\":\"collection\",\"collectionId\":13,\"collectionName\":\"Tidewater\","
        "\"releaseDate\":\"2019-06-14T07:00:00Z\",\"trackCount\":12},"
        "{\"wrapperType\":\"collection\",\"collectionId\":14,\"collectionName\":\"Field Notes - EP\","
        "\"releaseDate\":\"2017-02-10T08:00:00Z\",\"trackCount\":5},"
        "{\"wrapperType\":\"collection\",\"collectionId\":0,\"collectionName\":\"No id\"}]");
    pages_albums(&a, albums);
    json_decref(albums);
    assert(p->albums.n == 2 && !strcmp(p->albums.items[0].name, "Tidewater") &&
           !strcmp(p->albums.items[0].artist, "2019") && !strcmp(p->albums.items[1].id, "11"));
    assert(p->singles.n == 2 && !strcmp(p->singles.items[0].name, "Small Hours") &&
           !strcmp(p->singles.items[0].artist, "2023 · Single") && !strcmp(p->singles.items[1].artist, "2017 · EP"));
    assert(p->has_latest && !strcmp(p->latest.id, "12") && !strcmp(p->latest.album, "1 September 2023") &&
           !strcmp(p->latest.artist, "Single · 1 song"));
    assert(pages_count(&a, SEC_ALBUMS) == 2 && pages_count(&a, SEC_LATEST) == 1);

    json_t *videos = parse("[{\"wrapperType\":\"track\",\"kind\":\"music-video\",\"trackId\":71,\"trackName\":\"Tidewater\","
                           "\"releaseDate\":\"2019-07-01T07:00:00Z\",\"trackTimeMillis\":201000},"
                           "{\"wrapperType\":\"track\",\"kind\":\"feature-movie\",\"trackId\":72,\"trackName\":\"Live\"},"
                           "{\"wrapperType\":\"track\",\"kind\":\"music-video\",\"trackId\":73,\"trackName\":\"Small Hours\","
                           "\"releaseDate\":\"2023-10-01T07:00:00Z\"}]");
    pages_videos(&a, videos);
    json_decref(videos);
    assert(p->videos.n == 2 && !strcmp(p->videos.items[0].id, "73") && p->videos.items[1].duration == 201 &&
           p->videos.items[0].video);

    // Artist metadata is part of the default header.
    a.ff = (struct firefox *)&a; // any player
    pages_fetch(&a, 2000);
    assert(page_requests == 1 && p->extras == EXTRAS_WAITING && !strcmp(pages_empty(&a, SEC_ABOUT), "Loading…"));
    json_t *extras = parse(
        "{\"about\":\"Formed by the sea.\",\"genre\":\"Soul\",\"portrait\":\"https://is1.mzstatic.com/artist.jpg\",\"origin\":\"Harbour Town\",\"born\":\"2009\","
        "\"playlists\":[{\"id\":\"pl.0123456789abcdef0123456789abcdef\",\"name\":\"Essentials\",\"caption\":\"Apple Music\"},"
        "{\"id\":\"p.private\",\"name\":\"Not catalog\"},{\"id\":\"pl.bad/../\",\"name\":\"Bad\"}],"
        "\"appearsOn\":[{\"id\":\"90\",\"name\":\"Coast Mix\",\"caption\":\"Various · 2020\"}],"
        "\"similar\":[{\"id\":\"600\",\"name\":\"The Rope Swings\",\"caption\":\"Folk\"},{\"id\":\"x\",\"name\":\"Bad\"}]}");
    answer(answer_arg, extras);
    json_decref(extras);
    assert(p->extras == EXTRAS_DONE && !strcmp(p->about, "Formed by the sea.") && pages_count(&a, SEC_ABOUT));
    assert(!strcmp(p->portrait.art, "https://is1.mzstatic.com/artist.jpg") && !strcmp(p->genre, "Soul"));
    assert(p->playlists.n == 1 && !strcmp(p->playlists.items[0].id, "pl.0123456789abcdef0123456789abcdef") && p->appears_on.n == 1 &&
           p->similar.n == 1 && !strcmp(p->similar.items[0].artist, "Folk"));
    pages_fetch(&a, 9000);
    assert(page_requests == 1);

    // Cards open albums and artists, play videos and open playlists.
    pages_item(&a, SEC_SIMILAR << 8 | 0);
    assert(!strcmp(shown_id, "600") && shown_how == CATALOG_ARTIST_ID);
    pages_item(&a, SEC_SINGLES << 8 | 1);
    assert(!strcmp(shown_id, "14") && shown_how == CATALOG_ALBUM_ID);
    pages_item(&a, SEC_LATEST << 8);
    assert(!strcmp(shown_id, "12"));
    pages_item(&a, SEC_PLAYLISTS << 8 | 0);
    assert(!strcmp(opened_route, "catalog/playlists/pl.0123456789abcdef0123456789abcdef/tracks"));
    shown_id[0] = 0;
    pages_item(&a, SEC_ALBUMS << 8 | 9);
    assert(!*shown_id);
    pages_item(&a, SEC_VIDEOS << 8 | 1);
    assert(a.page == VIDEOS && selected == 1 && a.tabs[VIDEOS].n == 2 && a.tabs[VIDEOS].songs[1].video &&
           !strcmp(a.tabs[VIDEOS].songs[1].artist, "The Paper Lanterns"));
    page_layout_default(pages_layout(&a), PAGE_ARTIST);
}
static void album_page(void) {
    open_page(false);
    COPY(a.catalog_title, "Tidewater");
    COPY(a.catalog_artist_id, "500");
    struct pages *p = a.pages;
    json_t *album = parse("{\"wrapperType\":\"collection\",\"collectionId\":13,\"collectionName\":\"Tidewater\","
                          "\"releaseDate\":\"2019-06-14T07:00:00Z\",\"trackCount\":12,\"primaryGenreName\":\"Folk\","
                          "\"copyright\":\"℗ 2019 Lantern Records\"}");
    pages_album(&a, album);
    json_decref(album);
    assert(!strcmp(p->album_id, "13") && !strcmp(p->released, "14 June 2019") && p->track_count == 12 &&
           !strcmp(p->genre, "Folk") && pages_count(&a, SEC_RELEASE));
    // Other versions share the title without edition marks.
    json_t *albums = parse(
        "[{\"wrapperType\":\"collection\",\"collectionId\":13,\"collectionName\":\"Tidewater\",\"releaseDate\":\"2019-06-14\"},"
        "{\"wrapperType\":\"collection\",\"collectionId\":15,\"collectionName\":\"Tidewater (Deluxe Edition) [Live]\","
        "\"releaseDate\":\"2020-01-01\"},"
        "{\"wrapperType\":\"collection\",\"collectionId\":16,\"collectionName\":\"Tidewater - EP\",\"releaseDate\":\"2018-01-01\"},"
        "{\"wrapperType\":\"collection\",\"collectionId\":11,\"collectionName\":\"Harbour Lights\",\"releaseDate\":\"2015-01-01\"},"
        "{\"wrapperType\":\"collection\",\"collectionId\":17,\"collectionName\":\"Tidewaters\",\"releaseDate\":\"2021-01-01\"}]");
    pages_albums(&a, albums);
    assert(p->versions.n == 2 && !strcmp(p->versions.items[0].id, "15") && !strcmp(p->versions.items[1].id, "16"));
    assert(p->more_by.n == 2 && !strcmp(p->more_by.items[0].id, "17") && !strcmp(p->more_by.items[1].id, "11"));
    assert(!p->has_latest && !p->albums.n);
    // Apple's list of other versions replaces the matched titles.
    page_layout_toggle(pages_layout(&a), SEC_NOTES);
    pages_fetch(&a, 50000);
    assert(page_requests == 2);
    json_t *extras = parse("{\"notes\":\"A record about tides.\",\"label\":\"Lantern Records\",\"composers\":\"J. Grey\",\"production\":\"Lee\","
                           "\"versions\":[{\"id\":\"18\",\"name\":\"Tidewater (Anniversary)\",\"caption\":\"2024\"}]}");
    answer(answer_arg, extras);
    json_decref(extras);
    assert(p->versions.n == 1 && !strcmp(p->versions.items[0].id, "18") && !strcmp(p->label, "Lantern Records"));
    assert(!strcmp(p->composers, "J. Grey") && !strcmp(p->production, "Lee"));
    pages_albums(&a, albums); // a late public answer keeps Apple's list
    json_decref(albums);
    assert(p->versions.n == 1 && p->more_by.n == 2);
    // A failed request says why; an answer for an earlier page is dropped.
    open_page(false);
    p = a.pages;
    COPY(p->album_id, "13");
    pages_fetch(&a, 90000);
    assert(page_requests == 3 && p->extras == EXTRAS_WAITING);
    void (*late)(void *, json_t *) = answer;
    open_page(false);
    late(answer_arg, NULL);
    assert(a.pages->extras == EXTRAS_NONE);
    COPY(a.pages->album_id, "13");
    a.ff = NULL;
    pages_fetch(&a, 99000);
    assert(a.pages->extras == EXTRAS_FAILED && !strcmp(pages_empty(&a, SEC_NOTES), "Sign in to Apple Music to see this."));
    page_layout_default(pages_layout(&a), PAGE_ALBUM);
}
static void editing(void) {
    open_page(true);
    struct pages *p = a.pages;
    assert(pages_custom(&a));
    pages_action(&a, PAGE_OP(PA_EDIT, 0));
    assert(p->editing && pages_custom(&a) && !c->changed);
    pages_action(&a, PAGE_OP(PA_SHOW, SEC_ALBUMS));
    assert(c->changed && !page_layout_shown(pages_layout(&a), SEC_ALBUMS));
    pages_action(&a, PAGE_OP(PA_SHOW, SEC_ALBUMS));
    c->changed = false;
    pages_action(&a, PAGE_OP(PA_UP, SEC_ALBUMS));
    pages_action(&a, PAGE_OP(PA_DOWN, SEC_TOP_SONGS));
    struct page_layout *l = pages_layout(&a);
    assert(c->changed && l->order[0] == SEC_ALBUMS && l->order[1] == SEC_TOP_SONGS && l->order[2] == SEC_LATEST);
    pages_action(&a, PAGE_OP(PA_STYLE, SEC_ALBUMS));
    pages_action(&a, PAGE_OP(PA_COUNT, SEC_TOP_SONGS));
    assert(!page_layout_row(l, SEC_ALBUMS) && l->top_songs == 10);
    // Drag the third section to the top, by the middles of the sections.
    for (int i = 0; i < l->count; i++) {
        p->slot_top[i] = 200 + 100 * i;
        p->slot_bottom[i] = 280 + 100 * i;
    }
    pages_drag(&a, 2, 410);
    pages_drag_move(&a, 205);
    assert(p->dragging && p->drop_slot == 0);
    pages_drag_end(&a, true);
    assert(!p->dragging && l->order[0] == SEC_LATEST && l->order[1] == SEC_ALBUMS);
    pages_drag(&a, 0, 210);
    pages_drag_move(&a, 2000);
    assert(p->drop_slot == l->count - 1);
    pages_drag_end(&a, false); // let go off the page: nothing moves
    assert(l->order[0] == SEC_LATEST);
    pages_action(&a, PAGE_OP(PA_RESET, 0));
    assert(page_layout_is_default(l, PAGE_ARTIST));
    pages_action(&a, PAGE_OP(PA_EDIT, 0));
    assert(!p->editing && pages_custom(&a));
    // Track selection on a customized page follows its measured song section,
    // never the pixel position of the cards above it.
    page_layout_toggle(l, SEC_ALBUMS);
    p->section_view = true;
    p->song_count = 5;
    p->song_top = 800;
    p->viewport = 400;
    a.tabs[CATALOG].n = 10;
    assert(scroll_model(&a) == &p->scroll);
    assert(pages_key(&a, XKB_KEY_Down) && p->scroll == 520 && a.tabs[CATALOG].selected == 1);
    for (int i = 0; i < 7; i++) pages_key(&a, XKB_KEY_Down);
    assert(a.tabs[CATALOG].selected == 4 && !a.tabs[CATALOG].first);
    p->scroll = 1300;
    assert(pages_key(&a, XKB_KEY_Up) && p->scroll == 980);
    pages_action(&a, PAGE_OP(PA_EDIT, 0));
    assert(!p->scroll && pages_key(&a, XKB_KEY_Return));
    pages_drag(&a, 0, 210);
    assert(pages_key(&a, XKB_KEY_Escape) && !p->dragging && p->editing);
    assert(pages_key(&a, XKB_KEY_Escape) && !p->editing);
    page_layout_default(l, PAGE_ARTIST);
    // Saved through Preferences under the new keys only when changed.
    json_t *settings = json_object();
    page_layouts_write(c->view.page_layouts, settings);
    assert(!json_object_size(settings));
    page_layout_toggle(l, SEC_ABOUT);
    page_layouts_write(c->view.page_layouts, settings);
    assert(json_object_get(settings, "artistPageLayout"));
    json_decref(settings);
}
int main(void) {
    assert(lists_init(&a));
    a.storage = area_new(16 * MIB, false);
    c = calloc(1, sizeof *c);
    assert(a.storage.base && c);
    a.controls = c;
    page_layouts_read(c->view.page_layouts, NULL);
    artist_page();
    album_page();
    editing();
    area_free(&a.storage);
    free(c);
    puts("Pages: artist and album sections, Apple Music's part, cards and Edit page.");
    return 0;
}
