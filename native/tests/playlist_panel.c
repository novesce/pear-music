// SPDX-License-Identifier: GPL-3.0-only
// Real cloud menu and confirmation handlers. No account, player or network.
#include "panels.h"
#include "apple_api.h"
#include "firefox.h"
#include "library.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static struct app a;
static struct controls c;
static struct song *tracks;
static struct ff_state state;
static int requests;
static bool accepted, direct_api;
static json_t *sent;
static const char playlist[] = "p.Fruit_1-z";

const struct ff_state *firefox_state(struct firefox *f) {
    assert(f == a.ff);
    return &state;
}
bool apple_api_enabled(const struct app *app) {
    assert(app == &a);
    return direct_api;
}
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
    c.editing = true;
    button(app, ICON_CHECK, "Confirm", SUBMIT, 0);
}
void open_menu(struct app *app, enum sheet sheet) {
    c.sheet = sheet;
    c.editing = false;
    c.count = c.cursor = 0;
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
bool firefox_playlist_reorder(struct firefox *f, const char *id, json_t *original, json_t *desired) {
    int count = a.tabs[LIBRARY].n;
    assert(original != desired && count >= 2 && count <= LIST_MAX);
    assert(json_array_size(original) == (size_t)count && json_array_size(desired) == (size_t)count);
    for (int i = 0; i < count; ++i) {
        assert(json_is_string(json_array_get(original, i)) && json_is_string(json_array_get(desired, i)));
        assert(!strcmp(json_string_value(json_array_get(original, i)), tracks[i].id));
    }
    return record(f, id, desired);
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
static void select_track(int row) {
    c.row = a.tabs[LIBRARY].selected = row;
    c.target = tracks[row];
    open_menu(&a, TRACK);
}
static void reset(int n) {
    requests = 0;
    accepted = true;
    direct_api = false;
    state = (struct ff_state){.account = FF_SIGNED_IN, .authorized = true};
    a.controls = &c;
    a.ff = (struct firefox *)&a;
    a.page = LIBRARY;
    a.library_kind = ALL_ROWS;
    a.next_offset = 0;
    a.getting_library = a.offline = a.guest = false;
    a.library_incomplete = a.library_deferred = false;
    COPY(a.library_route, "playlists/p.Fruit_1-z/tracks");
    COPY(a.library_title, "Fruit");
    free(tracks);
    tracks = calloc(n, sizeof *tracks);
    assert(tracks);
    for (int i = 0; i < n; ++i) {
        COPY(tracks[i].name, "Song");
        snprintf(tracks[i].id, sizeof tracks[i].id, "%d", i + 1);
    }
    a.tabs[LIBRARY] = (struct list){.songs = tracks, .n = n, .capacity = n};
    a.tabs[QUEUE] = (struct list){.songs = tracks, .n = n};
    a.playlist_editable = a.playlist_complete = true;
    select_track(n > 1 ? 1 : 0);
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
    select_track(100);
    assert(has(CLOUD_MOVE_UP) && !has(CLOUD_MOVE_DOWN) && has(CLOUD_MOVE_TO));
    review(CLOUD_MOVE_UP);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_UP, 0);
    assert(requests == 1 && !strcmp(json_string_value(json_array_get(sent, 99)), "101"));
    assert(!strcmp(json_string_value(json_array_get(sent, 100)), "100"));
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
static void prompt_move(void) {
    assert(has(CLOUD_MOVE_TO));
    cloud_action(&a, TRACK, CLOUD_MOVE_TO, 0);
    assert(c.sheet == CLOUD_POSITION && c.editing && !*c.input && has(CLOUD_ABORT));
    assert(c.items[c.cursor].op == CLOUD_MOVE_TO && !requests);
}
static void review_position(int position) {
    prompt_move();
    snprintf(c.input, sizeof c.input, "%d", position);
    cloud_action(&a, CLOUD_POSITION, c.items[c.cursor].op, 0);
    assert(!requests && c.sheet == CLOUD_EDIT_CONFIRM && !c.editing && !strcmp(c.hint, "Fruit"));
    assert(c.items[c.cursor].op == CLOUD_ABORT && c.items[1].op == CLOUD_MOVE_TO);
    char label[96];
    snprintf(label, sizeof label, "Move track %d to position %d of %d", c.row + 1, position, a.tabs[LIBRARY].n);
    assert(!strcmp(c.items[1].title, label));
}
static void check_move(int n, int from, int to) {
    reset(n);
    select_track(from - 1);
    review_position(to);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_TO, 0);
    assert(requests == 1 && a.tabs[LIBRARY].selected == from - 1 && a.tabs[LIBRARY].n == n);
    // Read back every ID, skipping the moved song once in the source.
    int next = 1;
    for (int i = 1; i <= n; ++i) {
        if (next == from) ++next;
        char id[24];
        snprintf(id, sizeof id, "%d", i);
        assert(!strcmp(tracks[i - 1].id, id));
        snprintf(id, sizeof id, "%d", i == to ? from : next++);
        assert(!strcmp(json_string_value(json_array_get(sent, i - 1)), id));
    }
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_TO, 0);
    assert(requests == 1);
}
static void check_positions(void) {
    check_move(101, 1, 101);
    check_move(201, 201, 1);
    check_move(10001, 8521, 101);
    check_move(10001, 102, 8521);
    reset(201);
    prompt_move();
    const char *bad[] = {"", "0", "2", "-1", "+3", " 3", "3.0", "3x", "202", "18446744073709551617"};
    for (size_t i = 0; i < LEN(bad); ++i) {
        COPY(c.input, bad[i]);
        cloud_action(&a, CLOUD_POSITION, CLOUD_MOVE_TO, 0);
        assert(!requests && c.sheet == CLOUD_POSITION && c.editing && !*c.input);
        assert(strstr(c.hint, !strcmp(bad[i], "2") ? "Already here" : "Invalid position"));
    }
    cloud_action(&a, CLOUD_POSITION, CLOUD_ABORT, 0);
    COPY(c.input, "150");
    cloud_action(&a, CLOUD_POSITION, CLOUD_MOVE_TO, 0);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_TO, 0);
    assert(!requests);
    reset(201);
    review_position(150);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_ABORT, 0);
    cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_TO, 0);
    assert(!requests);
}
static void check_guards(void) {
    reset(1);
    assert(!has(CLOUD_MOVE_TO));
    reset(201);
    COPY(tracks[200].id, tracks[0].id);
    open_menu(&a, TRACK);
    assert(!has(CLOUD_MOVE_TO) && !has(CLOUD_MOVE_UP) && !has(CLOUD_MOVE_DOWN));
    a.tabs[LIBRARY].n = LIST_MAX + 1;
    open_menu(&a, TRACK);
    assert(!has(CLOUD_MOVE_TO));
    reset(201);
    prompt_move();
    ++a.snapshot_epoch;
    COPY(c.input, "150");
    cloud_action(&a, CLOUD_POSITION, CLOUD_MOVE_TO, 0);
    assert(!requests && c.sheet != CLOUD_EDIT_CONFIRM);
    for (int i = 0; i < 15; ++i) {
        reset(201);
        review_position(150);
        if (i == 0) a.library_incomplete = true;
        if (i == 1) a.getting_library = true;
        if (i == 2) a.library_deferred = true;
        if (i == 3) a.guest = true;
        if (i == 4) direct_api = true;
        if (i == 5) state.account = FF_SIGNING_IN;
        if (i == 6) COPY(a.library_route, "playlists/p.Other/tracks");
        if (i == 7) COPY(a.library_title, "Pears");
        if (i == 8) COPY(tracks[200].id, tracks[0].id);
        if (i == 9) COPY(tracks[200].id, "999");
        if (i == 10) COPY(tracks[200].id, "i.not_catalog");
        if (i == 11) tracks[200].path = "/local";
        if (i == 12) COPY(tracks[200].collection, "p.Other");
        if (i == 13) --a.tabs[LIBRARY].n;
        if (i == 14) ++a.tabs[LIBRARY].n;
        cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_TO, 0);
        assert(!requests);
    }
}
static int allocation_budget;
static void *limited_alloc(size_t bytes) {
    return allocation_budget-- > 0 ? malloc(bytes) : NULL;
}
static void check_allocation_failure(void) {
    // Exhaust the budget at each point while constructing the two arrays.
    // The transport stub checks both lengths on every call.
    for (int budget = 0; budget < 256; ++budget) {
        reset(17);
        review_position(17);
        allocation_budget = budget;
        json_set_alloc_funcs(limited_alloc, free);
        cloud_action(&a, CLOUD_EDIT_CONFIRM, CLOUD_MOVE_TO, 0);
        json_set_alloc_funcs(malloc, free);
        assert(!strcmp(tracks[1].id, "2") && a.tabs[LIBRARY].selected == 1);
        if (requests) {
            assert(requests == 1 && allocation_budget >= 0);
            return;
        }
        assert(allocation_budget < 0);
    }
    assert(0 && "reorder never completed");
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
int main(int argc, char **argv) {
    check_edits();
    check_positions();
    check_guards();
    check_allocation_failure();
    check_batches();
    // Opt in to the full-size fixture (over 400 MiB of song metadata).
    if (argc == 2 && !strcmp(argv[1], "--max")) check_move(LIST_MAX, 1, LIST_MAX);
    free(tracks);
    json_decref(sent);
    puts("Cloud playlist panels passed");
}
