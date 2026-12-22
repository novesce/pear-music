// SPDX-License-Identifier: GPL-3.0-only
// Small, private first-page projections. All disk transfers share the app's
// io_uring. A late read cannot replace a network reply or undo Clear Cache.
#include "app.h"
#include "page_cache.h"
#include "cover_cache.h"
#include "controls.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *const keys[] = {"home",   "new",     "radio",     "concerts",      "songs",
                                   "albums", "artists", "playlists", "recently-added"};
_Static_assert(LEN(keys) <= SNAPSHOT_END - SNAPSHOT_FIRST, "snapshot ring tags");
enum { LIMIT = 512 * 1024, MAX_AGE = 7 * 86400 };
struct entry {
    json_t *value;
    bool tried, reading, writing, dirty;
    unsigned epoch, bytes;
    char tmp[PATH_MAX];
    char *buffer;
};
struct page_store {
    struct entry entries[LEN(keys)];
    char dir[PATH_MAX], profile[PATH_MAX], region[3];
    unsigned serial;
};
static bool owned(const char *path, struct stat *st) {
    return !lstat(path, st) && S_ISDIR(st->st_mode) && st->st_uid == getuid() && !(st->st_mode & 0022);
}
static bool allowed(const struct app *a) {
    return a->snapshots && !a->guest && !a->offline && !(a->controls && a->controls->view.no_history);
}
static bool valid_region(const char *s) {
    return s && s[0] >= 'a' && s[0] <= 'z' && s[1] >= 'a' && s[1] <= 'z' && !s[2];
}
static int index_for(const char *key) {
    for (size_t i = 0; key && i < LEN(keys); ++i)
        if (!strcmp(keys[i], key)) return (int)i;
    return -1;
}
static bool path_for(const struct page_store *s, int i, char path[PATH_MAX]) {
    struct stat st;
    return owned(s->dir, &st) && !(st.st_mode & 0077) &&
           snprintf(path, PATH_MAX, "%s/%s.json", s->dir, keys[i]) < PATH_MAX;
}
void snapshots_open(struct app *a, const char *profile, const char *region) {
    struct stat st;
    if (a->snapshots || a->guest || a->offline || !a->ring || !profile || *profile != '/' ||
        strlen(profile) >= PATH_MAX || !valid_region(region) || *a->cache != '/' ||
        (mkdir(a->cache, 0700) && errno != EEXIST) || !owned(a->cache, &st))
        return;
    struct page_store *s = calloc(1, sizeof *s);
    if (!s) return;
    if (snprintf(s->dir, sizeof s->dir, "%s/pages-v1", a->cache) >= PATH_MAX - 64 ||
        (mkdir(s->dir, 0700) && errno != EEXIST) || !owned(s->dir, &st) || (st.st_mode & 0077)) {
        free(s);
        return;
    }
    COPY(s->profile, profile);
    COPY(s->region, region);
    a->snapshots = s;
    if (!allowed(a)) snapshots_clear(a);
}
void snapshots_clear(struct app *a) {
    a->snapshot_epoch++;
    if (!a->guest) cover_store_clear(a->cache);
    struct page_store *s = a->snapshots;
    // Clear cache also works in offline mode, without a Firefox process.
    struct stat st;
    char dir[PATH_MAX];
    if (a->guest || *a->cache != '/' || !owned(a->cache, &st) ||
        snprintf(dir, sizeof dir, "%s/pages-v1", a->cache) >= PATH_MAX || !owned(dir, &st) ||
        (st.st_mode & 0077))
        dir[0] = 0;
    int fd = *dir ? open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW) : -1;
    for (size_t i = 0; i < LEN(keys); i++) {
        if (s) {
            struct entry *e = s->entries + i;
            json_decref(e->value);
            e->value = NULL;
            e->dirty = false;
            e->tried = true;
        }
        if (fd >= 0) {
            char name[64];
            snprintf(name, sizeof name, "%s.json", keys[i]);
            unlinkat(fd, name, 0);
        }
    }
    if (fd >= 0) close(fd);
}
void snapshots_region(struct app *a, const char *region) {
    if (a->snapshots && valid_region(region) && strcmp(region, a->snapshots->region)) {
        snapshots_clear(a);
        COPY(a->snapshots->region, region);
    }
}
void snapshots_close(struct app *a) {
    struct page_store *s = a->snapshots;
    if (!s) return;
    for (size_t i = 0; i < LEN(keys); i++) {
        struct entry *e = s->entries + i;
        if (e->writing) unlink(e->tmp);
        free(e->buffer);
        json_decref(e->value);
    }
    free(s);
    a->snapshots = NULL;
}
static bool owner_key(struct page_store *s, char id[80]) {
    struct stat st;
    if (!owned(s->profile, &st)) return false;
    snprintf(id, 80, "%ju-%ju-%s", (uintmax_t)st.st_dev, (uintmax_t)st.st_ino, s->region);
    return true;
}
static bool shape(int i, json_t *page) {
    json_t *rows = json_object_get(page, i < 4 ? "shelves" : "data");
    return json_is_array(rows) && json_array_size(rows) <= (i < 4 ? 14 : 50);
}
json_t *snapshot_get(struct app *a, const char *key) {
    int i = index_for(key);
    if (i < 0 || !allowed(a)) return NULL;
    struct page_store *s = a->snapshots;
    struct entry *e = s->entries + i;
    if (e->tried) return e->value;
    e->tried = true;
    struct stat st;
    char path[PATH_MAX], id[80];
    if (!owner_key(s, id) || !path_for(s, i, path) || lstat(path, &st) || !S_ISREG(st.st_mode) ||
        st.st_uid != getuid() || (st.st_mode & 0077) || st.st_size <= 0 || st.st_size > LIMIT)
        return NULL;
    e->epoch = a->snapshot_epoch;
    e->buffer = malloc(LIMIT);
    if (e->buffer) {
        e->reading = ring_read_file(a->ring, path, e->buffer, LIMIT, SNAPSHOT_FIRST + i);
        if (!e->reading) {
            free(e->buffer);
            e->buffer = NULL;
        }
    }
    return NULL;
}
static void write_page(struct app *a, int i) {
    struct page_store *s = a->snapshots;
    struct entry *e = s->entries + i;
    if (!e->dirty || e->writing || e->reading || !allowed(a)) return;
    e->dirty = false;
    char id[80], path[PATH_MAX];
    if (!owner_key(s, id) || !path_for(s, i, path)) return;
    json_t *doc = json_pack("{s:s,s:s,s:I,s:O}", "scope", id, "key", keys[i], "saved",
                            (json_int_t)time(NULL), "page", e->value);
    if (!doc) return;
    e->buffer = malloc(LIMIT);
    size_t len = e->buffer ? json_dumpb(doc, e->buffer, LIMIT, JSON_COMPACT) : 0;
    json_decref(doc);
    if (len && len <= LIMIT &&
        snprintf(e->tmp, PATH_MAX, "%s.%ld.%u.tmp", path, (long)getpid(), ++s->serial) < PATH_MAX) {
        e->epoch = a->snapshot_epoch;
        e->bytes = len;
        e->writing = ring_create_file(a->ring, e->tmp, e->buffer, len, SNAPSHOT_FIRST + i);
    }
    if (!e->writing) {
        free(e->buffer);
        e->buffer = NULL;
    }
}
void snapshot_save(struct app *a, const char *key, json_t *page) {
    int i = index_for(key);
    if (i < 0 || !allowed(a) || !shape(i, page)) return;
    struct entry *e = a->snapshots->entries + i;
    // Only Session.js's display projection reaches this boundary. Exclude
    // all envelope fields (headers, errors, unrelated response properties).
    const char *field = i < 4 ? "shelves" : "data";
    json_t *copy = json_pack("{s:O}", field, json_object_get(page, field));
    if (!copy) return;
    if (i >= 4 && json_is_string(json_object_get(page, "next")))
        json_object_set(copy, "next", json_object_get(page, "next"));
    json_decref(e->value);
    e->value = copy;
    e->tried = e->dirty = true;
    write_page(a, i);
}
const char *snapshot_event(struct app *a, unsigned tag, int result) {
    unsigned i = tag - SNAPSHOT_FIRST;
    if (!a->snapshots || i >= LEN(keys)) return NULL;
    struct page_store *s = a->snapshots;
    struct entry *e = s->entries + i;
    bool current = allowed(a) && e->epoch == a->snapshot_epoch && !e->dirty;
    const char *loaded = NULL;
    if (e->writing) {
        e->writing = false;
        char path[PATH_MAX];
        if ((!current || result != (int)e->bytes || !path_for(s, i, path) || rename(e->tmp, path)) &&
            result != -EEXIST)
            unlink(e->tmp);
    } else if (e->reading) {
        e->reading = false;
        if (current && result > 0 && result <= LIMIT) {
            json_t *doc = json_loadb(e->buffer, result, JSON_REJECT_DUPLICATES, NULL);
            json_t *page = json_object_get(doc, "page");
            const char *scope = json_string_value(json_object_get(doc, "scope"));
            const char *key = json_string_value(json_object_get(doc, "key"));
            double age = difftime(time(NULL), (time_t)json_integer_value(json_object_get(doc, "saved")));
            char id[80];
            if (scope && key && !strcmp(key, keys[i]) && owner_key(s, id) && !strcmp(scope, id) &&
                age >= 0 && age <= MAX_AGE && shape(i, page)) {
                e->value = json_incref(page);
                loaded = keys[i];
            }
            json_decref(doc);
        }
    }
    free(e->buffer);
    e->buffer = NULL;
    write_page(a, i);
    return loaded;
}
