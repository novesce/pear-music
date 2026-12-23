// SPDX-License-Identifier: GPL-3.0-only
#include "queue.h"
#include "song_order.h"
#include "library_browser.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// Shuffle only needs a fresh permutation. Seed once without a blocking read.
static unsigned shuffle_index(struct app *a, unsigned count) {
    uint64_t x = a->random_state;
    if (!x) {
        struct timespec t = {0};
        clock_gettime(CLOCK_MONOTONIC, &t);
        x = ((uint64_t)getpid() << 32) ^ (uint64_t)t.tv_nsec ^ 0x9e3779b97f4a7c15ULL;
    }
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    a->random_state = x;
    uint32_t value = (x * UINT64_C(2685821657736338717)) >> 32;
    return (uint64_t)value * count >> 32;
}
unsigned queue_random(struct app *a, unsigned count) { return count ? shuffle_index(a, count) : 0; }

// Clear overwrites only slot zero. The rest of the snapshot stays in the
// unused tail until the next edit. Removal needs just the row shifted out.
// For a batch, row and the change in length identify the entire insertion.
struct queue_undo_state {
    struct song song, current;
    enum queue_kind kind;
    int row, order, n, first, selected, index;
    int n_after, index_after, capacity, queue_capacity;
    unsigned revision, epoch, play_count;
    bool clear, have_song, active, shuffle;
    char second[]; // A local mix has a second track outside the queue.
};

void queue_forget_undo(struct app *a) {
    free(a->queue_undo);
    a->queue_undo = NULL;
}

static void swap(struct app *a, int i, int j) {
    if (i == j) return;
    struct list *q = &a->tabs[QUEUE];
    ++q->revision;
    struct song song = q->songs[i];
    q->songs[i] = q->songs[j];
    q->songs[j] = song;
    int rank = a->queue_order[i];
    a->queue_order[i] = a->queue_order[j];
    a->queue_order[j] = rank;
    enum queue_kind manual = a->queued[i];
    a->queued[i] = a->queued[j];
    a->queued[j] = manual;
}

static void sift(struct app *a, int *slots, int i, int count) {
    while (2 * i + 1 < count) {
        int child = 2 * i + 1;
        if (child + 1 < count && a->queue_order[slots[child+1]] > a->queue_order[slots[child]]) child++;
        if (a->queue_order[slots[child]] <= a->queue_order[slots[i]]) break;
        swap(a, slots[i], slots[child]);
        i = child;
    }
}

static void reorder(struct app *a, int start) {
    // Only move automatic entries. Heap sort restores order in O(n log n)
    // even for a shuffled library, without allocating on the UI thread.
    int *slots = a->tabs[QUEUE].work, count = 0;
    for (int i = start; i < a->tabs[QUEUE].n; ++i)
        if (!a->queued[i]) slots[count++] = i;
    if (!a->shuffle)
        for (int i = count / 2; i > 0; i--) sift(a, slots, i - 1, count);
    for (int i = count - 1; i > 0; --i) {
        swap(a, slots[i], slots[a->shuffle ? (int)shuffle_index(a, i + 1) : 0]);
        if (!a->shuffle) sift(a, slots, 0, i);
    }
}

bool queue_can_start_record(struct app *a, int need) {
    if (need < 1) need = 1;
    for (int i = 0; i < a->tabs[QUEUE].n; i++)
        if (a->queued[i] == Q_REQUEST || a->queued[i] == Q_AFTER) ++need;
    return queue_reserve(a, need);
}

bool queue_can_start(struct app *a, enum page page) {
    if (page == QUEUE) return true;
    return queue_can_start_record(a, page == a->page && song_table_shown(a) ? song_table_rows(a) : a->tabs[page].n);
}

bool queue_active(const struct app *a) {
    int i = a->queue_index;
    if (!a->have_song || a->local.second[0] || i < 0 || i >= a->tabs[QUEUE].n) return false;
    const struct song *s = &a->tabs[QUEUE].songs[i];
    return s->path == a->current.path && !strcmp(s->id, a->current.id);
}

bool queue_can_undo(const struct app *a) {
    const struct queue_undo_state *u = a->queue_undo;
    const struct list *q = &a->tabs[QUEUE];
    // Growth can replace the parallel arrays and copy only the visible rows.
    // A library restore can populate an empty queue without a revision bump.
    if (!u || u->epoch != a->snapshot_epoch || u->revision != q->revision ||
        u->n_after != q->n || u->capacity != q->capacity || u->queue_capacity != a->queue_capacity ||
        u->index_after != a->queue_index || u->shuffle != a->shuffle ||
        u->play_count != a->play_count || u->have_song != a->have_song ||
        u->active != queue_active(a) || strcmp(u->second, a->local.second)) return false;
    if (!a->have_song) return true;
    // Live radio keeps the station ID across different broadcasts.
    const struct song *s = &a->current;
    return s->path == u->current.path && s->video == u->current.video &&
           !strcmp(s->id, u->current.id) && !strcmp(s->name, u->current.name) &&
           !strcmp(s->artist, u->current.artist);
}

static void select_row(struct app *a, int row) {
    struct list *q = &a->tabs[QUEUE];
    q->selected = row;
    if (row < q->first || row >= q->first + a->visible) q->first = row;
}

static void start_source(struct app *a, const struct song *source, int count, int index) {
    struct list *q = &a->tabs[QUEUE];
    queue_forget_undo(a); // Even two identical tracks can occupy different rows.
    if (source != q->songs) {
        // Build a fresh snapshot only on explicit selection from a source list.
        // Retain manual requests across searches and page changes.
        int manual = 0, later = 0;
        // Assign destinations before moving any songs. Each request goes
        // to its final slot once, even when a large queue interleaves
        // explicit requests, automatic entries and deferred tracks.
        for (int i = 0; i < q->n; ++i)
            if (a->queued[i] == Q_REQUEST) ++manual;
        int next = 0;
        for (int i = 0; i < q->n; ++i)
            a->queue_order[i] = a->queued[i] == Q_REQUEST ? next++ :
                                a->queued[i] == Q_AFTER ? manual + later++ : -1;
        for (int i = 0; i < q->n; ++i)
            while (a->queue_order[i] >= 0 && a->queue_order[i] != i)
                swap(a, i, a->queue_order[i]);
        ++q->revision;
        int *tracks = q->work, total = 0, cursor = 0;
        const int *order = NULL;
        if (source == a->tabs[a->page].songs && song_table_shown(a)) {
            count = song_table_rows(a);
            order = a->tabs[a->page].work;
        }
        for (int pos = 0; pos < count; ++pos) {
            int i = order ? order[pos] : pos;
            if (source[i].collection[0]) continue;
            if (source == a->tabs[LIBRARY].songs && browser_page(a) && browser_matches(a, source + index) &&
                !browser_matches(a, source + i)) continue;
            if (i == index) cursor = total;
            tracks[total++] = i;
        }
        int n = total;

        int selected = a->shuffle ? 0 : cursor;
        memmove(q->songs + manual + n, q->songs + manual, (size_t)later * sizeof *q->songs);
        memmove(q->songs + selected + 1, q->songs, (size_t)manual * sizeof(struct song));
        q->n = n + manual + later;
        q->first = 0;
        memset(a->queued, 0, (size_t)q->n * sizeof *a->queued);
        for (int i = 0; i < manual; i++)
            a->queued[selected + 1 + i] = Q_REQUEST;
        for (int i = q->n - later; i < q->n; i++) a->queued[i] = Q_AFTER;
        int j = 0;
        for (int i = 0; i < q->n; i++) {
            a->queue_order[i] = i;
            if (a->queued[i]) continue;
            if (a->shuffle && i == 0)
                q->songs[i] = source[index];
            else {
                if (a->shuffle && j == cursor) ++j;
                q->songs[i] = source[tracks[j++]];
            }
        }
        index = selected;
        if (a->shuffle) reorder(a, index + 1);
    }
    a->queue_index = index;
    a->queued[index] = false;
    select_row(a, index);
}

// Call only after reserving the entire record plus manual requests.
void queue_start_record(struct app *a, const struct list *record, int index) {
    start_source(a, record->songs, record->n, index);
}

void queue_start(struct app *a, enum page page, int index) {
    const struct list *l = &a->tabs[page];
    if (page == a->page && song_table_shown(a) && song_table_position(a, index) < 0) return;
    if (index >= 0 && index < l->n && !l->songs[index].collection[0] && queue_can_start(a, page))
        start_source(a, l->songs, l->n, index);
}

void queue_station(struct app *a, const struct song *station) {
    if (station && !*station->collection && queue_can_start(a, RADIO)) start_source(a, station, 1, 0);
}

int queue_step(const struct app *a, int direction, bool automatic) {
    int i = a->queue_index, n = a->tabs[QUEUE].n;
    if (!queue_active(a)) return -1;
    if (automatic && a->repeat == REPEAT_ONE) return i;
    int next = i + direction;
    if (next >= 0 && next < n) return next;
    if (a->repeat != REPEAT_ALL || (n == 1 && !automatic)) return -1;
    return direction < 0 ? n - 1 : 0;
}

static void move_tail(struct app *a, int to, int from) {
    struct list *q = &a->tabs[QUEUE];
    size_t tail = q->n - from;
    memmove(q->songs + to, q->songs + from, tail * sizeof *q->songs);
    memmove(a->queue_order + to, a->queue_order + from, tail * sizeof *a->queue_order);
    memmove(a->queued + to, a->queued + from, tail * sizeof *a->queued);
}

static struct queue_undo_state *begin_undo(struct app *a, int row) {
    const struct list *q = &a->tabs[QUEUE];
    size_t bytes = strlen(a->local.second) + 1;
    struct queue_undo_state *u = realloc(a->queue_undo, sizeof *u + bytes);
    if (!u) {
        COPY(a->status, "Not enough memory to undo this edit. Queue unchanged.");
        return NULL;
    }
    a->queue_undo = u;
    *u = (struct queue_undo_state){
        .row = row, .n = q->n, .first = q->first, .selected = q->selected, .index = a->queue_index,
        .capacity = q->capacity, .queue_capacity = a->queue_capacity,
        .epoch = a->snapshot_epoch, .shuffle = a->shuffle,
        .have_song = a->have_song, .current = a->current, .play_count = a->play_count
    };
    memcpy(u->second, a->local.second, bytes);
    return u;
}

static void finish_edit(struct app *a) {
    struct list *q = &a->tabs[QUEUE];
    ++q->revision;
    a->dirty = true;
    struct queue_undo_state *u = a->queue_undo;
    if (!u) return;
    u->revision = q->revision;
    u->n_after = q->n;
    u->index_after = a->queue_index;
    u->active = queue_active(a);
}

static void remove_rows(struct app *a, int i, bool clear) {
    struct list *q = &a->tabs[QUEUE];
    bool active = queue_active(a);
    if (clear) {
        if (q->n <= (active ? 1 : 0)) return;
        i = 0;
    } else {
        if (i < 0 || i >= q->n) return;
        if (active && i == a->queue_index) {
            COPY(a->status, "Stop playback to remove the current song.");
            return;
        }
    }

    struct queue_undo_state *u = begin_undo(a, i);
    if (!u) return;
    u->clear = clear;
    u->song = q->songs[i];
    u->kind = a->queued[i];
    u->order = a->queue_order[i];
    if (clear) {
        q->n = active ? 1 : 0;
        if (active) q->songs[0] = q->songs[a->queue_index];
        a->queue_index = q->first = q->selected = 0;
        a->queued[0] = Q_SOURCE;
        a->queue_order[0] = 0;
        COPY(a->status, "Queue cleared");
    } else {
        move_tail(a, i, i + 1);
        --q->n;
        if (active && i < a->queue_index) --a->queue_index;
        if (q->selected > i || (q->selected && q->selected >= q->n)) --q->selected;
        if (q->first && q->first >= q->n) q->first = q->selected;
        COPY(a->status, "Removed from queue");
    }
    finish_edit(a);
}

bool queue_undo(struct app *a) {
    if (!queue_can_undo(a)) {
        queue_forget_undo(a);
        return false;
    }
    const struct queue_undo_state *u = a->queue_undo;
    struct list *q = &a->tabs[QUEUE];
    int added = u->n_after - u->n;
    if (added > 0) {
        move_tail(a, u->row, u->row + added);
    } else {
        if (!u->clear) move_tail(a, u->row + 1, u->row);
        q->songs[u->row] = u->song;
        a->queued[u->row] = u->kind;
        a->queue_order[u->row] = u->order;
    }
    q->n = u->n;
    q->first = u->first;
    q->selected = u->selected;
    a->queue_index = u->index;
    ++q->revision;
    queue_forget_undo(a);
    COPY(a->status, "Queue restored");
    a->dirty = true;
    return true;
}

static void insert_gap(struct app *a, int i, int count, enum queue_kind kind) {
    struct list *q = &a->tabs[QUEUE];
    move_tail(a, i + count, i);
    for (int j = i; j < i + count; j++) {
        a->queued[j] = kind;
        a->queue_order[j] = j;
    }
    q->n += count;
    select_row(a, queue_active(a) ? i : 0);
}

static void place(struct app *a, struct song song, int i, enum queue_kind kind) {
    queue_forget_undo(a);
    insert_gap(a, i, 1, kind);
    a->tabs[QUEUE].songs[i] = song;
    finish_edit(a);
}

static int insertion_index(const struct app *a, enum action action) {
    const struct list *q = &a->tabs[QUEUE];
    int i = queue_active(a) ? a->queue_index + 1 : 0;
    if (action == PLAY_AFTER) {
        while (i < q->n && a->queued[i] != Q_AUTO) ++i;
    } else if (action == ENQUEUE) {
        while (i < q->n && a->queued[i] == Q_REQUEST) ++i;
    }
    return i;
}

static void insert(struct app *a, struct song song, enum action action) {
    if (!queue_reserve(a, a->tabs[QUEUE].n + 1)) {
        COPY(a->status, "Queue full. Remove a song first.");
        return;
    }
    place(a, song, insertion_index(a, action), action == PLAY_AFTER ? Q_AFTER : Q_REQUEST);
    COPY(a->status, action == PLAY_NEXT ? "Playing next" :
                    action == PLAY_AFTER ? "Playing after this list" : "Added to queue");
}

// One gap for the whole loaded list. Never silently enqueue a partial album,
// reverse its order, or evict an existing request to make a batch fit.
static bool insert_list(struct app *a, enum action action, const struct list *source, const int *rows, int count) {
    struct list *q = &a->tabs[QUEUE];
    if (count <= 0 || count > LIST_MAX - q->n) return false;
    for (int j = 0; j < count; j++)
        if (*source->songs[rows ? rows[j] : j].collection) return false;
    if (!queue_reserve(a, q->n + count)) return false;
    int index = insertion_index(a, action);
    if (!begin_undo(a, index)) return false;
    insert_gap(a, index, count, action == PLAY_AFTER ? Q_AFTER : Q_REQUEST);
    for (int j = 0; j < count; j++)
        q->songs[index + j] = source->songs[rows ? rows[j] : j];
    finish_edit(a);
    snprintf(a->status, sizeof a->status, "%d song%s added · Undo (Ctrl+Z)", count, count == 1 ? "" : "s");
    return true;
}

bool queue_add_record(struct app *a, const struct list *record) {
    return insert_list(a, ENQUEUE, record, NULL, record->n);
}

bool queue_batch(struct app *a, enum action action) {
    if (a->page == QUEUE || (action != PLAY_NEXT && action != ENQUEUE && action != PLAY_AFTER)) return false;
    const struct list *source = &a->tabs[a->page];
    if (song_table_shown(a)) return insert_list(a, action, source, source->work, song_table_rows(a));
    if (browser_page(a)) {
        int *rows = source->work + source->capacity;
        return insert_list(a, action, source, rows, browser_indices(a, rows, false));
    }
    return insert_list(a, action, source, NULL, source->n);
}

// A drop targets a gap, including the gap past the last item. Reject stale
// source rows and never discard a track to make room for an exact drop.
bool queue_drop(struct app *a, int before) {
    struct list *q = &a->tabs[QUEUE];
    int start = queue_active(a) ? a->queue_index + 1 : 0;
    int from = a->drop.source;
    enum page page = a->drop.page;
    if ((unsigned)page >= PAGES || from < 0 || from >= a->tabs[page].n ||
        before < start || before > q->n) return false;
    const struct song *s = &a->tabs[page].songs[from];
    if (s->path != a->drop.song.path || strcmp(s->id, a->drop.song.id) || *s->collection) return false;
    if (page == QUEUE) {
        if (from < start) return false;
        if (before > from) --before;
        if (before == from) return true;
        queue_forget_undo(a);
        for (int i = from; i != before;) {
            int to = i + (i < before ? 1 : -1);
            swap(a, i, to);
            i = to;
        }
        a->queued[before] = Q_REQUEST;
        select_row(a, before);
    } else {
        if (!queue_reserve(a, q->n + 1)) return false;
        place(a, *s, before, Q_REQUEST);
    }
    a->dirty = true;
    COPY(a->status, "Queue updated");
    return true;
}

static bool catalog_song_fits(const struct song *s) {
    return s && !s->path && *s->name && !s->video && !*s->collection && *s->id &&
           strspn(s->id, "0123456789") == strlen(s->id);
}

bool queue_suggest(struct app *a, const struct song *s) {
    if (!catalog_song_fits(s)) return false;
    struct song copy = *s;
    if (!queue_reserve(a, a->tabs[QUEUE].n + 1)) return false;
    place(a, copy, a->tabs[QUEUE].n, Q_AUTO);
    return true;
}

bool queue_request(struct app *a, const struct song *s) {
    if (!catalog_song_fits(s)) return false;
    struct song copy = *s;
    if (!queue_reserve(a, a->tabs[QUEUE].n + 1)) return false;
    insert(a, copy, ENQUEUE);
    return true;
}

bool queue_control(struct app *a, enum action action, double value) {
    struct list *q = &a->tabs[QUEUE];
    int i = value >= 0 && value < LIST_MAX && trunc(value) == value ? (int)value : -1;
    switch (action) {
    case SHUFFLE:
        queue_forget_undo(a);
        a->shuffle = !a->shuffle;
        reorder(a, queue_active(a) ? a->queue_index + 1 : 0);
        COPY(a->status, a->shuffle ? "Shuffle on" : "Shuffle off");
        break;
    case REPEAT:
        a->repeat = (a->repeat + 1) % 3;
        COPY(a->status, a->repeat == REPEAT_ONE   ? "Repeat song"
                        : a->repeat == REPEAT_ALL ? "Repeat list"
                                                  : "Repeat off");
        break;
    case ENQUEUE:
    case PLAY_NEXT:
    case PLAY_AFTER:
        if (i >= 0 && i < a->tabs[a->page].n && !a->tabs[a->page].songs[i].collection[0])
            insert(a, a->tabs[a->page].songs[i], action);
        break;
    case DEQUEUE:
    case CLEAR_QUEUE:
        remove_rows(a, i, action == CLEAR_QUEUE);
        break;
    case MOVE_UP:
    case MOVE_DOWN: {
        int other = i + (action == MOVE_UP ? -1 : 1);
        if (i < 0 || i >= q->n || other < 0 || other >= q->n) break;
        queue_forget_undo(a);
        if (queue_active(a)) {
            if (a->queue_index == i)
                a->queue_index = other;
            else if (a->queue_index == other)
                a->queue_index = i;
        }
        swap(a, i, other);
        select_row(a, other);
        a->status[0] = 0;
        break;
    }
    default:
        return false;
    }
    a->dirty = true;
    return true;
}
