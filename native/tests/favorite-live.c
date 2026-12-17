// SPDX-License-Identifier: GPL-3.0-only
// Manual integration test only. Close Pear first. This uses the existing
// signed-in private profile and temporarily changes ONE Apple favorite.
// Avoid concurrent edits on other devices. Network failure, forced exit or
// a session change can prevent undo. No song identifiers go to the console.
#include "app.h"
#include "firefox.h"
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

enum operation { CHECK, ADD, UNDO };
enum result { UNKNOWN, OFF, ON };
struct test {
    struct ring *ring;
    struct firefox *ff;
    json_t *rows, *local;
    bool replied;
};

// Pear's desktop library stores local favorites separately from Apple.
// An unreadable existing file makes eligibility uncertain, so stop.
static json_t *local_favorites(int root) {
    int fd = openat(root, "library.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? json_array() : NULL;
    struct stat st;
    json_t *db = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() && st.st_size > 0 &&
        st.st_size <= 32 * MIB)
        db = json_loadfd(fd, JSON_REJECT_DUPLICATES, NULL);
    close(fd);
    json_t *ids = json_incref(json_object_get(db, "favorites"));
    json_decref(db);
    if (!json_is_array(ids) || json_array_size(ids) > 500) goto invalid;
    size_t i;
    json_t *id;
    json_array_foreach(ids, i, id) if (!json_is_string(id)) goto invalid;
    return ids;
invalid:
    json_decref(ids);
    return NULL;
}

static void library(void *opaque, json_t *page) {
    struct test *t = opaque;
    t->replied = true;
    t->rows = json_incref(json_object_get(page, "data"));
}

static bool pump(struct test *t, bool reading, unsigned before) {
    if (!ring_timeout(t->ring, 45000, TEST_END, false)) return false;
    const struct ff_state *s = firefox_state(t->ff);
    while (reading ? !t->replied : s->favorite_result == before) {
        uint64_t tag;
        int res;
        bool more;
        if (ring_next(t->ring, &tag, &res, &more, true) != 1 || tag < FF_START || tag >= FF_END)
            return false;
        firefox_event(t->ff, tag, res, more);
    }
    return ring_unwatch(t->ring, TEST_END) && s->authorized && !s->playing;
}

static enum result favorite(struct test *t, const char *id, enum operation op) {
    const struct ff_state *s = firefox_state(t->ff);
    unsigned before = s->favorite_result, success = s->favorite_seq;
    bool queued =
        op == CHECK ? firefox_check_favorite(t->ff, id) : firefox_favorite(t->ff, id, op == ADD);
    if (!queued || !pump(t, false, before) || s->favorite_result != before + 1 ||
        s->favorite_seq != success + 1 || strcmp(s->favorite_id, id)) {
        fprintf(stderr, "Apple %s did not complete. %s\n",
                op == ADD    ? "add"
                : op == UNDO ? "undo"
                             : "read",
                s->message);
        return UNKNOWN;
    }
    return s->favorite_on ? ON : OFF;
}

static const char *field(json_t *row, const char *key) {
    const char *s = json_string_value(json_object_get(row, key));
    return s ? s : "";
}

static const char *candidate(struct test *t, json_t *row, bool prefer_flagged) {
    if (strcmp(field(row, "type"), "library-songs") || !*field(row, "id")) return NULL;
    json_t *rel = json_object_get(row, "relationships");
    json_t *data = json_object_get(json_object_get(rel, "catalog"), "data");
    json_t *catalog = json_array_get(data, 0);
    json_t *attrs = json_object_get(row, "attributes");
    json_t *params = json_object_get(attrs, "playParams");
    if (data && (json_array_size(data) != 1 || strcmp(field(catalog, "type"), "songs"))) return NULL;
    const char *id = catalog ? field(catalog, "id") : field(params, "catalogId");
    if (*id < '1' || *id > '9' || strlen(id) > 20 || id[strspn(id, "0123456789")] ||
        (json_object_get(params, "catalogId") && strcmp(id, field(params, "catalogId"))))
        return NULL;
    json_t *a = json_object_get(attrs, "inFavorites");
    json_t *b = json_object_get(json_object_get(catalog, "attributes"), "inFavorites");
    if ((a && !json_is_false(a)) || (b && !json_is_false(b)) || prefer_flagged != (a || b)) return NULL;
    size_t i;
    json_t *local;
    json_array_foreach(t->local, i, local) if (!strcmp(id, json_string_value(local))) return NULL;
    return id;
}

static int round_trip(struct test *t, const char *id) {
    sigset_t pending;
    if (sigpending(&pending) || sigismember(&pending, SIGINT) || sigismember(&pending, SIGTERM) ||
        sigismember(&pending, SIGHUP)) {
        fputs("Interrupted before any write.\n", stderr);
        return 1;
    }
    fputs("Apple confirmed an unfavorited library song. Testing add and undo now.\n", stderr);
    enum result added = favorite(t, id, ADD);
    enum result after = favorite(t, id, CHECK);
    if (added != ON && after == OFF && firefox_state(t->ff)->favorite_neutral) {
        fputs("Apple confirms no favorite or rating was added. Nothing to undo.\n", stderr);
        return 1;
    }
    // Never repeat ADD. A lost response can hide a successful write.
    // Only remove when at least one verified result shows the change.
    if (added == ON || after == ON) {
        enum result undone = favorite(t, id, UNDO);
        if (favorite(t, id, CHECK) == OFF && firefox_state(t->ff)->favorite_neutral) {
            if (added == ON && after == ON && undone == OFF) {
                puts("Apple confirmed the temporary favorite and its removal.");
                return 0;
            }
            fputs("Round trip incomplete. Apple confirmed the song is unfavorited again.\n", stderr);
            return 1;
        }
    }
    fputs("Could not verify the complete change and undo. Check Apple Favorite Songs manually.\n",
          stderr);
    return 2;
}

static int run(struct test *t) {
    firefox_idle_policy(t->ff, true);
    if (!firefox_prepare(t->ff) || !firefox_library(t->ff, 0, library, t) || !pump(t, true, 0) ||
        !json_is_array(t->rows) || json_array_size(t->rows) > 50) {
        fputs("Existing signed-in library unavailable. No write attempted.\n", stderr);
        return 1;
    }
    // Library rows can omit inFavorites. Always require an independent
    // explicit false from Apple's catalog flags immediately before writing.
    unsigned checked = 0;
    for (int pass = 0; pass < 2 && checked < 5; pass++) {
        size_t i;
        json_t *row;
        json_array_foreach(t->rows, i, row) {
            const char *id = candidate(t, row, pass == 0);
            if (!id) continue;
            enum result current = favorite(t, id, CHECK);
            if (current == UNKNOWN) {
                fputs("Could not verify the initial favorite flag. No write attempted.\n", stderr);
                return 1;
            }
            if (current == OFF && firefox_state(t->ff)->favorite_neutral) return round_trip(t, id);
            if (++checked == 5) break;
        }
    }
    fputs("No eligible unfavorited catalog song on the first library page. No write attempted.\n",
          stderr);
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "--temporary-favorite")) {
        fputs("Requires --temporary-favorite. Changes one real Apple favorite and attempts undo.\n",
              stderr);
        return 1;
    }
    static struct app app;
    struct test t = {0};
    int root = -1, rc = 1;
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGINT);
    sigaddset(&blocked, SIGTERM);
    sigaddset(&blocked, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &blocked, NULL) || !restrict_self() || !data_dirs(&app) ||
        curl_global_init(CURL_GLOBAL_DEFAULT)) {
        fputs("Could not initialize the test. No write attempted.\n", stderr);
        return 1;
    }
    root = open(app.root, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (root < 0 || fstat(root, &st) || st.st_uid != getuid() || (st.st_mode & 0022) ||
        flock(root, LOCK_EX | LOCK_NB) || !(t.local = local_favorites(root)) ||
        !(t.ring = ring_open(false)) || !(t.ff = firefox_new(t.ring, app.root, "us")))
        fputs("Pear is open or its private library is unavailable. No write attempted.\n", stderr);
    else
        rc = run(&t);
    firefox_free(t.ff);
    ring_close(t.ring);
    json_decref(t.rows);
    json_decref(t.local);
    if (root >= 0) close(root);
    curl_global_cleanup();
    return rc;
}
