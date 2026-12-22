// SPDX-License-Identifier: GPL-3.0-only
// Real cloud menu and confirmation handlers. No account, player or network.
#include "panels.h"
#include "firefox.h"
#include "library.h"
#include <assert.h>
#include <stdio.h>

static struct app a;
static struct controls c;
static struct song tracks[201];
static int requests;
static bool accepted;
static json_t *sent;
static const char playlist[] = "p.Fruit_1-z";

bool song_id(const char *id) {
    return *id && *id != '0' && strlen(id) <= 20 && !id[strspn(id, "0123456789")];
}
void option(struct app *app, enum icon_id icon, const char *title, const char *detail, int op, int x) {
    assert(app == &a && c.count < (int)LEN(c.items));
    struct choice *item = &c.items[c.count++];
    *item = (struct choice){.icon = icon, .op = op, .argument = x};
    COPY(item->title, title);
    COPY(item->detail, detail);
}
void button(struct app *app, enum icon_id icon, const char *title, int op, int x) {
    option(app, icon, title, "", op, x);
}
void text_entry(struct app *app, const char *title, const char *hint) {
    COPY(c.title, title);
    COPY(c.hint, hint);
    button(app, ICON_CHECK, "Confirm", SUBMIT, 0);
}
void open_menu(struct app *app, enum sheet sheet) {
    c.sheet = sheet;
    c.count = 0;
    c.input[0] = 0;
    cloud_menu(app, sheet);
}
static bool has(int op) {
    for (int i = 0; i < c.count; i++)
        if (c.items[i].op == op) return true;
    return false;
}
void catalog_open(struct app *app, const char *route, const char *title) {
    static struct song dest = {.collection = "p.Fruit_1-z", .name = "Fruit"};
    assert(!strcmp(route, "editable") && *title);
    app->library_generation++;
    app->library_kind = EDITABLE_ROWS;
    app->page = LIBRARY;
    app->tabs[LIBRARY] = (struct list){.songs = &dest, .n = 1};
}
bool catalog_editable(const struct app *app, int index) {
    return app->library_kind == EDITABLE_ROWS && index == 0;
}
static bool record(struct firefox *f, const char *id, json_t *songs) {
    assert(f && !strcmp(id, playlist));
    ++requests;
    json_decref(sent);
    sent = json_incref(songs);
    return accepted;
}
bool firefox_playlist_reorder(struct firefox *f, const char *id, json_t *songs) {
    assert(json_array_size(songs) <= 100);
    return record(f, id, songs);
}
bool firefox_playlist_remove(struct firefox *f, const char *id, const char *track) {
    assert(!strcmp(track, "2"));
    return record(f, id, NULL);
}
bool firefox_playlist_rename(struct firefox *f, const char *id, const char *name) {
    assert(!strcmp(name, "Pears"));
    return record(f, id, NULL);
}
bool firefox_playlist(struct firefox *f, const char *name, json_t *songs) {
    assert(!strcmp(name, "Pears"));
    return record(f, playlist, songs);
}
bool firefox_playlist_add(struct firefox *f, const char *id, json_t *songs) {
    return record(f, id, songs);
}
static void reset(int n) {
    requests = 0;
    accepted = true;
    a.controls = &c;
    a.ff = (struct firefox *)&a;
    a.page = LIBRARY;
    a.library_kind = ALL_ROWS;
    a.next_offset = 0;
    a.getting_library = a.offline = a.guest = false;
    COPY(a.library_route, "playlists/p.Fruit_1-z/tracks");
    COPY(a.library_title, "Fruit");
    for (int i = 0; i < (int)LEN(tracks); ++i) {
        tracks[i] = (struct song){.name = "Song"};
        snprintf(tracks[i].id, sizeof tracks[i].id, "%d", i + 1);
    }
    a.tabs[LIBRARY] = (struct list){.songs = tracks, .n = n, .selected = 1};
    a.tabs[QUEUE] = (struct list){.songs = tracks, .n = n};
    a.playlist_editable = a.playlist_complete = true;
    c.row = 1;
    c.target = tracks[1];
    open_menu(&a, TRACK);
}
static void review(int op) {
    assert(has(op));
    cloud_action(&a, TRACK, op, 0);
    assert(c.sheet == CLOUD_EDIT_CONFIRM && c.items[0].op == CLOUD_ABORT && has(op));
    assert(!requests && !strcmp(c.hint, "Fruit"));
}
static void check_edits(void) {
    const char *bad[] = {"playlists/p./tracks", "playlists/p.a/other", "playlists/p.a/tracks?x",
                         "playlists/p.a%2fb/tracks", "playlists/pl.a/tracks", "playlists/p.a/../tracks"};
    reset(3);
    for (size_t i = 0; i < LEN(bad); ++i) {
        COPY(a.library_route, bad[i]);
        open_menu(&a, TRACK);
        assert(!c.count);
        open_menu(&a, CLOUD_RENAME_LIST);
        assert(!has(SUBMIT));
    }
    for (int i = 0; i < 9; ++i) {
        reset(3);
        review(CLOUD_MOVE_DOWN);
        if (i == 0) a.next_offset = 50;
        if (i == 1) a.playlist_complete = false;
        if (i == 2) a.playlist_editable = false;
        if (i == 3) a.tabs[LIBRARY].revision++;
        if (i == 4) a.snapshot_epoch++;
        if (i == 5) a.library_generation++;
        if (i == 6) tracks[2].video = true;
        if (i == 7) COPY(tracks[2].id, "1");
        if (i == 8) COPY(tracks[1].id, "9");
        cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_DOWN, 0);
        assert(!requests);
    }
    reset(3);
    a.library_kind = FAVORITE_TRACKS;
    open_menu(&a, TRACK);
    assert(!c.count);
    reset(3);
    a.offline = true;
    open_menu(&a, TRACK);
    assert(!c.count);
    reset(3);
    review(CLOUD_REMOVE_TRACK);
    a.playlist_complete = false;
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_REMOVE_TRACK, 0);
    assert(!requests);
    reset(3);
    COPY(tracks[2].id, tracks[1].id);
    open_menu(&a, TRACK);
    assert(!has(CLOUD_REMOVE_TRACK));
    reset(101);
    assert(!has(CLOUD_MOVE_UP) && has(CLOUD_RENAME));
    reset(100);
    review(CLOUD_MOVE_UP);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_UP, 0);
    assert(requests == 1 && json_array_size(sent) == 100);
    assert(!strcmp(json_string_value(json_array_get(sent, 0)), "2"));
    assert(!strcmp(json_string_value(json_array_get(sent, 1)), "1"));
    assert(!strcmp(json_string_value(json_array_get(sent, 99)), "100"));
    assert(!strcmp(tracks[0].id, "1") && a.tabs[LIBRARY].selected == 1);
    reset(3);
    review(CLOUD_MOVE_DOWN);
    accepted = false;
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_DOWN, 0);
    assert(requests == 1 && !strcmp(tracks[1].id, "2") && a.tabs[LIBRARY].selected == 1);
    reset(3);
    review(CLOUD_REMOVE_TRACK);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_ABORT, 0);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_REMOVE_TRACK, 0);
    assert(!requests);
    reset(3);
    review(CLOUD_REMOVE_TRACK);
    accepted = false;
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_REMOVE_TRACK, 0);
    assert(requests == 1 && a.tabs[LIBRARY].n == 3 && !strcmp(tracks[1].id, "2"));
    reset(3);
    open_menu(&a, CLOUD_RENAME_LIST);
    assert(!strcmp(c.input, "Fruit"));
    COPY(c.input, "  ");
    assert(!cloud_submit(&a, CLOUD_RENAME_LIST));
    COPY(c.input, "Pears");
    a.library_generation++;
    assert(!cloud_submit(&a, CLOUD_RENAME_LIST) && !requests);
    open_menu(&a, CLOUD_RENAME_LIST);
    COPY(c.input, "Pears");
    assert(cloud_submit(&a, CLOUD_RENAME_LIST) && requests == 1 && !strcmp(a.library_title, "Fruit"));
}
static void check_batches(void) {
    reset(201);
    open_menu(&a, CLOUD_LIST);
    COPY(c.input, "Pears");
    assert(cloud_submit(&a, CLOUD_LIST) && requests == 1 && json_array_size(sent) == 201);
    reset(201);
    cloud_action(&a, ACTIONS, CLOUD_BEGIN, 1);
    assert(cloud_pick(&a, 0) && c.items[0].op == CLOUD_ABORT);
    assert(strstr(c.items[1].title, "201") && strstr(c.items[c.count - 1].title, "101"));
    cloud_action(&a, CLOUD_CONFIRM, CLOUD_ADD, 0);
    assert(requests == 1 && json_array_size(sent) == 201);
    assert(!strcmp(json_string_value(json_array_get(sent, 200)), "201"));
    reset(201);
    cloud_action(&a, ACTIONS, CLOUD_BEGIN, 1);
    assert(cloud_pick(&a, 0));
    ++a.tabs[QUEUE].revision;
    cloud_action(&a, CLOUD_CONFIRM, CLOUD_ADD, 0);
    assert(!requests);
    reset(3);
    cloud_action(&a, TRACK, CLOUD_BEGIN, 0);
    c.target = tracks[2];
    assert(cloud_pick(&a, 0));
    cloud_action(&a, CLOUD_CONFIRM, CLOUD_ADD, 0);
    assert(requests == 1 && json_array_size(sent) == 1);
    assert(!strcmp(json_string_value(json_array_get(sent, 0)), "2"));
    reset(201);
    tracks[200].path = "/local";
    open_menu(&a, CLOUD_LIST);
    assert(!has(SUBMIT));
    cloud_action(&a, ACTIONS, CLOUD_BEGIN, 1);
    assert(!requests && !c.cloud_count && a.library_kind == ALL_ROWS);
}
int main(void) {
    check_edits();
    check_batches();
    json_decref(sent);
    puts("Cloud playlist panels passed");
}
