// SPDX-License-Identifier: GPL-3.0-only
#include "library.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Native edits never write the Avalonia library, which contains independent
// queue, favorites and synchronization metadata. Snapshot its playlists once.
enum { MAX_LISTS = 64, MAX_ENTRIES = LIST_MAX, MAX_NAME = 128, SNAPSHOT = 128 * MIB };
struct native_library {
    struct area arena;
    int lock, active;
    char path[PATH_MAX], tmp[PATH_MAX];
    char *data;
    unsigned bytes, serial;
    bool loaded, writing, changed, disabled, imported;
    json_t *db, *desktop, *paths;
};

static bool report(struct app *a, const char *s) {
    COPY(a->status, s);
    a->dirty = true;
    return false;
}
static const char *text(json_t *item, const char *key) {
    const char *p = json_string_value(json_object_get(item, key));
    return p ? p : "";
}
static json_t *lists(const struct app *a) {
    return a->library_state ? json_object_get(a->library_state->db, "playlists") : NULL;
}
static json_t *tracks(const struct app *a, int index) {
    return json_object_get(json_array_get(lists(a), index), "tracks");
}
int playlist_count(const struct app *a) { return (int)json_array_size(lists(a)); }
int playlist_active(const struct app *a) { return a->library_state ? a->library_state->active : -1; }
const char *playlist_name(const struct app *a, int index) {
    return text(json_array_get(lists(a), index), "name");
}
const char *playlist_art(const struct app *a, int index) {
    json_t *list = tracks(a, index), *song;
    size_t i;
    json_array_foreach(list, i, song) {
        const char *art = text(song, "artwork");
        if (*art) return art;
        if (i >= 24) break;
    }
    return "";
}
static bool valid_name(const char *name) {
    if (!name || !*name || strlen(name) > MAX_NAME) return false;
    bool nonspace = false;
    for (const unsigned char *c = (const unsigned char *)name; *c; ++c) {
        if (*c < 32 || *c == 127) return false;
        nonspace |= *c != ' ';
    }
    return nonspace;
}
static bool playable(const struct song *s) {
    return s && *s->name && (s->path ? *s->path == '/' && local_supported(s->path) : song_id(s->id));
}
static json_t *encode(const struct song *s) {
    if (!playable(s)) return NULL;
    return json_pack("{s:s,s:s,s:s,s:s,s:s,s:i,s:b}", s->path ? "path" : "id", s->path ? s->path : s->id,
                     "title", s->name, "artist", s->artist, "album", s->album, "artwork", s->art,
                     "duration", s->duration, "video", s->video);
}
static bool decode(struct native_library *lib, json_t *obj, struct song *s) {
    const char *path = text(obj, "path"), *id = text(obj, "id");
    if (!*text(obj, "title")) return false;
    *s = (struct song){0};
    if (*path) {
        if (*id || *path != '/' || !local_supported(path)) return false;
        // Queue and current song keep shallow copies. Retain the immutable
        // path even when the last playlist referencing it gets deleted.
        if (!json_object_get(lib->paths, path) &&
            json_object_set(lib->paths, path, json_object_get(obj, "path")))
            return false;
        s->path = json_string_value(json_object_get(lib->paths, path));
    } else {
        if (!song_id(id)) return false;
        COPY(s->id, id);
    }
    s->video = !s->path && json_is_true(json_object_get(obj, "video"));
    COPY(s->name, text(obj, "title"));
    COPY(s->artist, text(obj, "artist"));
    COPY(s->album, text(obj, "album"));
    COPY(s->art, text(obj, "artwork"));
    double d = json_number_value(json_object_get(obj, "duration"));
    if (d > 0 && d <= 604800) s->duration = (int)d;
    return true;
}
// A playlist or history snapshot stores metadata, not account state. Reuse
// only the favorite flags confirmed during this session.
static bool restore_song(struct app *a, json_t *obj, struct song *s) {
    if (!decode(a->library_state, obj, s)) return false;
    s->favorite = !s->path && !s->video && apple_favorite(a, s->id);
    return true;
}
static bool valid(struct native_library *lib) {
    json_t *db = lib->db, *p = json_object_get(db, "playlists"), *h = json_object_get(db, "history");
    if (json_integer_value(json_object_get(db, "version")) != 1 || !json_is_array(p) ||
        json_array_size(p) > MAX_LISTS || !json_is_array(h) || json_array_size(h) > CAP)
        return false;
    size_t entries = 0;
    struct song s;
    json_t *q = json_object_get(db, "queue");
    if (q && (!json_is_array(q) || json_array_size(q) > LIST_MAX)) return false;
    for (size_t i = 0; i < json_array_size(q); ++i)
        if (!decode(lib, json_array_get(q, i), &s)) return false;
    for (size_t i = 0; i <= json_array_size(p); i++) {
        json_t *array = h;
        if (i) {
            json_t *list = json_array_get(p, i - 1);
            if (!valid_name(text(list, "name"))) return false;
            array = json_object_get(list, "tracks");
            entries += json_array_size(array);
            if (!json_is_array(array) || entries > MAX_ENTRIES)
                return false;
        }
        for (size_t j = 0; j < json_array_size(array); ++j)
            if (!decode(lib, json_array_get(array, j), &s)) return false;
    }
    return true;
}

static void prepend(struct list *l, const struct song *s) {
    int end = 0;
    while (end < l->n) {
        const struct song *old = l->songs + end;
        if (s->path ? old->path && !strcmp(old->path, s->path) : !strcmp(old->id, s->id)) break;
        end++;
    }
    if (end == l->n && l->n < CAP) l->n++;
    if (end == CAP) end--;
    memmove(l->songs + 1, l->songs, (size_t)end * sizeof *s);
    l->songs[0] = *s;
}

static void show(struct app *a, int index) {
    struct native_library *lib = a->library_state;
    struct list *l = a->tabs + PLAYLISTS;
    lib->active = index;
    l->first = l->selected = l->n = 0;
    json_t *array = tracks(a, index);
    if (!list_reserve(l, json_array_size(array))) {
        lib->active = -1;
        report(a, "Not enough memory for this playlist.");
        return;
    }
    for (size_t i = 0; i < json_array_size(array); ++i)
        if (restore_song(a, json_array_get(array, i), l->songs + l->n)) l->n++;
    a->dirty = true;
}

static void restore_queue(struct app *a) {
    struct native_library *lib = a->library_state;
    struct list *q = a->tabs + QUEUE;
    json_t *stored = json_object_get(lib->db, "queue");
    if (q->n) return;
    if (!queue_reserve(a, json_array_size(stored))) {
        report(a, "Not enough memory to restore the queue.");
        lib->disabled = true;
        return;
    }
    for (size_t i = 0; i < json_array_size(stored); ++i) {
        if (!restore_song(a, json_array_get(stored, i), q->songs + q->n)) continue;
        a->queued[q->n] = json_is_true(json_object_get(json_array_get(stored, i), "afterList"))
                              ? Q_AFTER : Q_REQUEST;
        a->queue_order[q->n] = q->n;
        ++q->n;
    }
    if (q->n) a->dirty = true;
}

// Persist only explicit queue entries and the Apple rows of the combined tab.
// Legacy hearts still belong to the desktop library.
static void snapshot(struct app *a, enum page page) {
    struct native_library *lib = a->library_state;
    const struct list *l = a->tabs + page;
    const char *key = page == FAVORITES ? "appleFavorites" : "queue";
    json_t *stored = json_object_get(lib->db, key);
    json_t *updated = json_array();
    if (!updated) return;
    for (int i = 0; i < l->n; ++i) {
        const struct song *s = l->songs + i;
        if (page == QUEUE && (a->queued[i] == Q_SOURCE || a->queued[i] == Q_AUTO)) continue;
        if (page == FAVORITES && (s->path || s->video || (s->local_favorite && !s->favorite)))
            continue;
        if (!playable(s)) continue;
        json_t *entry = encode(s);
        if (entry && page == QUEUE && a->queued[i] == Q_AFTER)
            json_object_set_new(entry, "afterList", json_true());
        if (json_array_append_new(updated, entry)) {
            json_decref(updated);
            return;
        }
    }
    if (json_equal(stored, updated) || (!stored && !json_array_size(updated)))
        json_decref(updated);
    else if (!json_object_set_new(lib->db, key, updated))
        lib->changed = true;
}

static void restore_favorites(struct app *a) {
    struct native_library *lib = a->library_state;
    struct list *l = &a->tabs[FAVORITES];
    json_t *stored = json_object_get(lib->db, "appleFavorites");
    if (!list_reserve(l, l->n + json_array_size(stored))) {
        report(a, "Not enough memory to restore favorites.");
        lib->disabled = true;
        return;
    }
    for (size_t i = 0; i < json_array_size(stored); ++i) {
        struct song s;
        json_t *item = json_array_get(stored, i);
        if (json_object_get(item, "path") || !decode(lib, item, &s) || s.video) continue;
        int j = 0;
        while (j < l->n && strcmp(l->songs[j].id, s.id)) ++j;
        // Keep the cached title visible offline, but never infer a DELETE
        // from a previous account or overwrite a newer, verified flag.
        if (j == l->n) l->songs[l->n++] = s;
    }
}

static void import_lists(struct app *a) {
    struct native_library *lib = a->library_state;
    if (!lib->desktop || !lib->loaded) return;
    json_t *source = json_object_get(lib->desktop, "playlists");
    json_t *songs = json_object_get(lib->desktop, "tracks");
    if (!lib->imported && !a->tabs[QUEUE].n) {
        json_t *pending = json_object_get(lib->desktop, "queue");
        json_t *queue = json_array();
        for (size_t i = 0; i < json_array_size(pending) && json_array_size(queue) < LIST_MAX; ++i) {
            const char *id = json_string_value(json_array_get(pending, i));
            if (!song_id(id)) continue;
            json_t *item = json_object_get(songs, id);
            if (strcmp(text(item, "id"), id) || json_object_get(item, "path")) continue;
            struct song s;
            if (decode(lib, item, &s)) json_array_append_new(queue, encode(&s));
        }
        json_object_set_new(lib->db, "queue", queue);
        restore_queue(a);
    }
    if (!lib->imported && !playlist_count(a) && json_is_array(source)) {
        unsigned entries = 0;
        for (size_t i = 0; i < json_array_size(source) && i < MAX_LISTS; i++) {
            json_t *in = json_array_get(source, i), *ids = json_object_get(in, "tracks");
            const char *name = text(in, "name");
            if (!valid_name(name) || !json_is_array(ids)) continue;
            json_t *out = json_pack("{s:s,s:[]}", "name", name, "tracks");
            if (!out || json_array_append_new(lists(a), out)) break;
            json_t *array = json_object_get(out, "tracks");
            for (size_t j = 0;
                 j < json_array_size(ids) && entries < MAX_ENTRIES; ++j) {
                const char *id = json_string_value(json_array_get(ids, j));
                if (!song_id(id)) continue;
                json_t *item = json_object_get(songs, id);
                if (strcmp(text(item, "id"), id) || json_object_get(item, "path")) continue;
                struct song s;
                if (decode(lib, item, &s) && !json_array_append_new(array, encode(&s))) entries++;
            }
        }
        if (playlist_count(a)) show(a, 0);
    }
    lib->imported = true;
    json_decref(lib->desktop);
    lib->desktop = NULL;
}
void library_import(struct app *a, json_t *desktop) {
    struct native_library *lib = a->library_state;
    if (!lib || lib->disabled || lib->imported || !desktop) return;
    json_decref(lib->desktop);
    lib->desktop = json_incref(desktop);
    import_lists(a);
}

static bool editable(struct app *a) {
    struct native_library *lib = a->library_state;
    if (!lib || lib->disabled)
        return report(a, "Native library unavailable. Check its file and permissions.");
    if (!lib->loaded) return report(a, "Library is still loading.");
    return true;
}
static bool save(struct app *a, struct ring *ring) {
    struct native_library *lib = a->library_state;
    lib->changed = true;
    if (lib->writing) return true;
    size_t n = json_dumpb(lib->db, lib->data, SNAPSHOT, JSON_COMPACT);
    if (!n || n > SNAPSHOT) return report(a, "Native library is too large to save.");
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return false;
    int len = snprintf(lib->tmp, sizeof lib->tmp, "%s/.native-%u-%lx-%x.tmp", a->root, (unsigned)getpid(),
                       (unsigned long)ts.tv_nsec, ++lib->serial);
    if (len < 0 || len >= PATH_MAX ||
        !ring_create_file(ring, lib->tmp, lib->data, (unsigned)n, LIBRARY_WRITE))
        return report(a, "Could not start saving the native library.");
    lib->bytes = (unsigned)n;
    lib->writing = true;
    lib->changed = false;
    return true;
}
static bool changed(struct app *a, const char *message) {
    report(a, message);
    return save(a, a->ring);
}
bool library_open(struct app *a) {
    if (a->guest || !a->ring || a->library_state || a->root[0] != '/') return false;
    struct area arena = area_new(SNAPSHOT + sizeof(struct native_library) + 64, true);
    struct native_library *lib = take(&arena, sizeof *lib);
    if (!lib) return false;
    lib->arena = arena;
    lib->active = lib->lock = -1;
    lib->data = take(&lib->arena, SNAPSHOT);
    lib->paths = json_object();
    a->library_state = lib;
    struct stat st;
    int n = snprintf(lib->path, sizeof lib->path, "%s/native-library.json", a->root);
    if (!lib->paths || n < 0 || n >= PATH_MAX || (mkdir(a->root, 0700) && errno != EEXIST) ||
        (lib->lock = open(a->root, O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW | O_RDONLY)) < 0 ||
        fstat(lib->lock, &st) || st.st_uid != getuid() || (st.st_mode & 0022) ||
        flock(lib->lock, LOCK_EX | LOCK_NB) ||
        (lstat(lib->path, &st) ? errno != ENOENT : !S_ISREG(st.st_mode) || st.st_uid != getuid()) ||
        !ring_read_file(a->ring, lib->path, lib->data, SNAPSHOT, LIBRARY_READ)) {
        lib->disabled = true;
        return report(
            a, "Native library unavailable. Close other native Pear windows and check permissions.");
    }
    return true;
}

void library_event(struct app *a, uint64_t tag, int result) {
    struct native_library *lib = a->library_state;
    if (!lib || lib->disabled) return;
    if (tag == LIBRARY_READ) {
        if (result == -ENOENT)
            lib->db = json_pack("{s:i,s:[],s:[]}", "version", 1, "playlists", "history");
        else if (result > 0) {
            lib->db = json_loadb(lib->data, (size_t)result, JSON_REJECT_DUPLICATES, NULL);
            lib->imported = true;
        }
        if (!lib->db || !valid(lib)) {
            json_decref(lib->db);
            lib->db = NULL;
            lib->disabled = true;
            report(a, "Native library could not be read. Its original file is untouched.");
            return;
        }
        lib->loaded = true;
        restore_favorites(a);
        restore_queue(a);
        import_lists(a);
        if (playlist_count(a)) show(a, 0);
        json_t *h = json_object_get(lib->db, "history");
        for (size_t i = json_array_size(h); i > 0; --i) {
            struct song s;
            if (restore_song(a, json_array_get(h, i - 1), &s)) prepend(a->tabs + HISTORY, &s);
        }
        a->dirty = true;
    } else if (tag == LIBRARY_WRITE && lib->writing) {
        lib->writing = false;
        if (result != (int)lib->bytes || rename(lib->tmp, lib->path)) {
            if (result != -EEXIST) unlink(lib->tmp);
            lib->changed = true;
            report(a, "Native library could not be saved. Check free space and permissions.");
        } else if (lib->changed)
            save(a, a->ring);
    }
}

void library_close(struct app *a) {
    struct native_library *lib = a->library_state;
    if (!lib) return;
    if (lib->loaded && !lib->disabled) {
        snapshot(a, QUEUE);
        snapshot(a, FAVORITES);
    }
    // On instant exit the main ring may have drained a temp write without
    // delivering its completion. Regenerate the latest snapshot independently.
    if (lib->writing || lib->changed) {
        if (lib->writing) unlink(lib->tmp);
        lib->writing = false;
        struct ring *ring = ring_open(false);
        uint64_t tag;
        int result;
        bool more;
        if (ring && save(a, ring) && ring_next(ring, &tag, &result, &more, true) == 1)
            library_event(a, tag, result);
        if (lib->changed || lib->writing)
            fprintf(stderr, "Pear could not save native library changes on exit.\n");
        ring_close(ring);
    }
    json_decref(lib->db);
    json_decref(lib->paths);
    json_decref(lib->desktop);
    if (lib->lock >= 0) close(lib->lock);
    struct area arena = lib->arena;
    a->library_state = NULL;
    area_free(&arena);
}

static int position(json_t *array, const struct song *s) {
    const char *key = s->path ? "path" : "id", *val = s->path ? s->path : s->id;
    for (size_t i = 0; i < json_array_size(array); ++i)
        if (!strcmp(text(json_array_get(array, i), key), val)) return (int)i;
    return -1;
}
void library_played(struct app *a) {
    struct native_library *lib = a->library_state;
    if (!lib || !lib->loaded || !a->playing || !a->have_song || a->pending) return;
    struct song s = a->current;
    if (!playable(&s)) return;
    json_t *h = json_object_get(lib->db, "history");
    if (!strcmp(text(json_array_get(h, 0), s.path ? "path" : "id"), s.path ? s.path : s.id)) return;
    if (a->duration > 0 && a->duration <= 604800) s.duration = (int)a->duration;
    int old = position(h, &s);
    if (json_array_insert_new(h, 0, encode(&s))) return;
    if (old >= 0) json_array_remove(h, old + 1);
    if (json_array_size(h) > CAP) json_array_remove(h, CAP);
    prepend(a->tabs + HISTORY, &s);
    a->dirty = true;
    save(a, a->ring);
}
bool playlist_select(struct app *a, int index) {
    if (!editable(a)) return false;
    if (index < 0 || index >= playlist_count(a)) return report(a, "Choose a playlist.");
    show(a, index);
    if (a->library_state->active != index) return false;
    a->status[0] = 0;
    return true;
}
static bool name_ok(struct app *a, const char *name, int except) {
    if (!valid_name(name)) return report(a, "Choose a playlist name of up to 128 bytes.");
    for (int i = 0; i < playlist_count(a); i++)
        if (except != i && !strcasecmp(playlist_name(a, i), name))
            return report(a, "A playlist with this name already exists.");
    return true;
}
bool playlist_create(struct app *a, const char *name) {
    if (!editable(a) || !name_ok(a, name, -1)) return false;
    if (playlist_count(a) >= MAX_LISTS) return report(a, "The limit is 64 playlists.");
    json_t *item = json_pack("{s:s,s:[]}", "name", name, "tracks");
    if (!item || json_array_insert_new(lists(a), 0, item)) return report(a, "Could not create playlist.");
    show(a, 0);
    return changed(a, "Created playlist.");
}
bool playlist_rename(struct app *a, const char *name) {
    int index = playlist_active(a);
    if (!editable(a) || !name_ok(a, name, index)) return false;
    if (index < 0) return report(a, "Choose a playlist to rename.");
    if (json_object_set_new(json_array_get(lists(a), index), "name", json_string(name)))
        return report(a, "Could not rename playlist.");
    return changed(a, "Renamed playlist.");
}
bool playlist_delete(struct app *a) {
    if (!editable(a)) return false;
    int index = playlist_active(a);
    if (index < 0 || json_array_remove(lists(a), index)) return report(a, "Choose a playlist to delete.");
    show(a, index < playlist_count(a) ? index : index - 1);
    return changed(a, "Deleted native playlist.");
}
bool playlist_add(struct app *a, const struct song *s) {
    if (!editable(a)) return false;
    int index = playlist_active(a);
    if (index < 0) return report(a, "Create a playlist first.");
    if (!playable(s)) return report(a, "Choose a track to add.");
    json_t *array = tracks(a, index);
    if (position(array, s) >= 0) return report(a, "That track is already in this playlist.");
    unsigned total = 0;
    for (int i = 0; i < playlist_count(a); i++)
        total += json_array_size(tracks(a, i));
    if (total >= MAX_ENTRIES) return report(a, "Playlists have reached the library size limit.");
    json_t *item = encode(s);
    if (!item || json_array_append_new(array, item)) return report(a, "Could not add track.");
    struct list *l = a->tabs + PLAYLISTS;
    if (!list_reserve(l, l->n + 1) || !restore_song(a, item, l->songs + l->n)) {
        json_array_remove(array, json_array_size(array) - 1);
        return report(a, "Could not add track.");
    }
    ++l->n;
    char msg[180];
    snprintf(msg, sizeof msg, "Added to %s.", playlist_name(a, index));
    return changed(a, msg);
}
bool playlist_remove(struct app *a, int index) {
    if (!editable(a)) return false;
    struct list *l = a->tabs + PLAYLISTS;
    if (index < 0 || index >= l->n || json_array_remove(tracks(a, playlist_active(a)), index))
        return report(a, "Choose a track to remove.");
    memmove(l->songs + index, l->songs + index + 1, (size_t)(--l->n - index) * sizeof(struct song));
    if (l->selected > index || (l->selected >= l->n && l->selected)) l->selected--;
    return changed(a, "Removed track from playlist.");
}
