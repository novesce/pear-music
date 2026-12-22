// SPDX-License-Identifier: GPL-3.0-only
#include "library.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app app;
static char dir[] = "/tmp/pear-native-library-XXXXXX";
static void start(void)
{
    lists_close(&app);
    memset(&app, 0, sizeof app);
    assert(lists_init(&app));
    COPY(app.root, dir);
    app.ring = ring_open(false);
    assert(app.ring && library_open(&app));
}
static void pump(uint64_t expected)
{
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(app.ring, &tag, &result, &more, true) == 1);
    assert(!more && tag == expected);
    library_event(&app, tag, result);
}
static void finish(void)
{
    ring_close(app.ring);
    library_close(&app);
}
int main(void)
{
    assert(mkdtemp(dir));
    char file[128], desktop[128];
    snprintf(file, sizeof file, "%s/native-library.json", dir);
    snprintf(desktop, sizeof desktop, "%s/library.json", dir);
    const char *fixture =
        "{\"tracks\":{\"8\":{\"id\":\"8\",\"title\":\"Test\",\"duration\":183}},"
        "\"queue\":[\"8\",\"8\"],\"playlists\":[{\"name\":\"Old\",\"tracks\":[\"8\",\"bad\"]}]}";
    json_t *db = json_loads(fixture, 0, NULL);
    assert(db && json_dump_file(db, desktop, 0) == 0);
    start();
    library_import(&app, db);
    pump(LIBRARY_READ);
    assert(app.tabs[QUEUE].n == 2 && app.queued[0] && app.queued[1]);
    assert(app.queue_order[1] == 1 && !strcmp(app.tabs[QUEUE].songs[1].id, "8"));
    app.queued[0] = Q_SOURCE;
    app.queued[1] = Q_AFTER;
    app.tabs[QUEUE].songs[2] = (struct song){.id = "42", .name = "Suggestion"};
    app.tabs[QUEUE].n = 3;
    app.queued[2] = Q_AUTO;
    assert(playlist_count(&app) == 1 && playlist_active(&app) == 0);
    assert(app.tabs[PLAYLISTS].n == 1 && app.tabs[PLAYLISTS].songs[0].duration == 183);
    assert(!playlist_create(&app, "old") && !playlist_create(&app, "\n"));
    assert(playlist_create(&app, "New"));
    struct song file_song = {.name = "A", .path = "/tmp/offline.flac"};
    struct song remote = {.id = "12", .name = "B", .video = true};
    assert(playlist_add(&app, &file_song));
    assert(!playlist_add(&app, &file_song));
    assert(playlist_add(&app, &remote));
    assert(!playlist_remove(&app, 2));
    assert(playlist_select(&app, 1) && !strcmp(playlist_name(&app, 1), "Old"));
    assert(playlist_select(&app, 0) && !playlist_rename(&app, "old"));
    assert(playlist_rename(&app, "夜"));
    app.current = app.tabs[PLAYLISTS].songs[0];
    app.have_song = app.playing = app.pending = true;
    library_played(&app);
    assert(!app.tabs[HISTORY].n);
    app.pending = false;
    library_played(&app);
    library_played(&app);
    assert(app.tabs[HISTORY].n == 1);
    assert(playlist_remove(&app, 0));
    assert(!strcmp(app.current.path, file_song.path));
    app.current = remote;
    app.duration = 215;
    library_played(&app);
    assert(app.tabs[HISTORY].n == 2 && app.tabs[HISTORY].songs[0].duration == 215);
    pump(LIBRARY_WRITE);
    pump(LIBRARY_WRITE);
    app.tabs[FAVORITES].n = 2;
    app.tabs[FAVORITES].songs[0] = (struct song){.id = "8", .name = "Test", .favorite = true};
    app.tabs[FAVORITES].songs[1] = (struct song){.id = "9", .name = "Local", .local_favorite = true};
    assert(playlist_select(&app, 1) && app.tabs[PLAYLISTS].songs[0].favorite);
    finish();

    struct stat st;
    assert(!stat(file, &st) && !(st.st_mode & 0077));
    start();
    pump(LIBRARY_READ);
    library_import(&app, db);
    assert(app.tabs[QUEUE].n == 1 && app.queued[0] == Q_AFTER);
    // Offline titles survive, while the next account must confirm its own flags.
    assert(app.tabs[FAVORITES].n == 1 && !strcmp(app.tabs[FAVORITES].songs[0].id, "8"));
    assert(!app.tabs[FAVORITES].songs[0].favorite && !app.tabs[QUEUE].songs[0].favorite);
    app.tabs[FAVORITES].n = 0;
    app.tabs[QUEUE].n = 0;
    assert(playlist_count(&app) == 2 && !strcmp(playlist_name(&app, 0), "夜"));
    assert(app.tabs[PLAYLISTS].n == 1 && app.tabs[PLAYLISTS].songs[0].video);
    assert(app.tabs[HISTORY].n == 2 && !strcmp(app.tabs[HISTORY].songs[1].path, file_song.path));
    assert(playlist_delete(&app) && playlist_delete(&app));
    assert(!playlist_delete(&app) && playlist_active(&app) == -1);
    finish(); // Test quit with a pending write and a newer unpublished change.
    start();
    pump(LIBRARY_READ);
    library_import(&app, db);
    assert(playlist_count(&app) == 0 && app.tabs[QUEUE].n == 0 && !app.tabs[FAVORITES].n);
    assert(app.tabs[HISTORY].n == 2);
    finish();
    start();
    pump(LIBRARY_READ);
    assert(playlist_create(&app, "Long set"));
    assert(queue_reserve(&app, 550));
    for (int i = 0; i < 550; ++i) {
        struct song s = {.name = "Test"};
        snprintf(s.id, sizeof s.id, "%d", 1000 + i);
        assert(playlist_add(&app, &s));
        app.tabs[QUEUE].songs[i] = s;
        app.queued[i] = Q_AFTER;
    }
    app.tabs[QUEUE].n = 550;
    finish();
    start();
    pump(LIBRARY_READ);
    assert(app.tabs[PLAYLISTS].n == 550 && app.tabs[QUEUE].n == 550);
    assert(!strcmp(app.tabs[PLAYLISTS].songs[549].id, "1549"));
    assert(app.queued[549] == Q_AFTER && app.queue_order[549] == 549);
    finish();
    assert(!unlink(file));
    FILE *broken = fopen(file, "w");
    assert(broken && fputs("{", broken) >= 0 && !fclose(broken));
    start();
    pump(LIBRARY_READ);
    assert(!playlist_create(&app, "do not overwrite"));
    finish();
    assert(!stat(file, &st) && st.st_size == 1);
    json_t *after = json_load_file(desktop, 0, NULL);
    assert(json_equal(db, after));
    json_decref(db);
    json_decref(after);
    assert(!unlink(file) && !unlink(desktop) && !rmdir(dir));
    puts("Native playlists, read-only desktop import, history, immediate quit and corrupt data checks passed.");
}
