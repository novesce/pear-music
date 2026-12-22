// SPDX-License-Identifier: GPL-3.0-only
#include "queue.h"
#include <math.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// Shuffle only needs a fresh permutation. Seed once without a blocking read.
static unsigned choose(struct app *a, unsigned count) {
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
unsigned queue_random(struct app *a, unsigned count) { return count ? choose(a, count) : 0; }

static void swap(struct app *a, int i, int j) {
    if (i == j) return;
    struct list *q = &a->tabs[QUEUE];
    struct song song = q->songs[i];
    q->songs[i] = q->songs[j];
    q->songs[j] = song;
    uint16_t rank = a->queue_order[i];
    a->queue_order[i] = a->queue_order[j];
    a->queue_order[j] = rank;
    bool manual = a->queued[i];
    a->queued[i] = a->queued[j];
    a->queued[j] = manual;
}

static void reorder(struct app *a, int start) {
    // Explicitly queued entries keep their positions and take precedence over
    // automatic suggestions. Leave the played prefix alone for Previous.
    int slots[CAP], count = 0;
    for (int i = start; i < a->tabs[QUEUE].n; ++i)
        if (!a->queued[i]) slots[count++] = i;
    for (int i = count - 1; i > 0; --i) {
        int target;
        if (a->shuffle)
            target = (int)choose(a, i + 1);
        else {
            // Restore ascending source order. At most one song copy per slot.
            target = i;
            for (int j = 0; j < i; ++j)
                if (a->queue_order[slots[j]] > a->queue_order[slots[target]]) target = j;
        }
        swap(a, slots[i], slots[target]);
    }
}

bool queue_can_start(const struct app *a, enum page page) {
    if (page == QUEUE || a->tabs[QUEUE].n < CAP) return true;
    for (int i = 0; i < CAP; i++)
        if (!a->queued[i]) return true;
    return false;
}

bool queue_active(const struct app *a) {
    int i = a->queue_index;
    if (!a->have_song || a->local.second[0] || i < 0 || i >= a->tabs[QUEUE].n) return false;
    const struct song *s = &a->tabs[QUEUE].songs[i];
    return s->path == a->current.path && !strcmp(s->id, a->current.id);
}

static void select_row(struct app *a, int row) {
    struct list *q = &a->tabs[QUEUE];
    q->selected = row;
    if (row < q->first || row >= q->first + a->visible) q->first = row;
}

static void start_source(struct app *a, const struct song *source, int count, int index) {
    struct list *q = &a->tabs[QUEUE];
    if (source != q->songs) {
        // Build a fresh snapshot only on explicit selection from a source list.
        // Retain manual requests across searches and page changes.
        int manual = 0;
        for (int i = 0; i < q->n; i++)
            if (a->queued[i]) q->songs[manual++] = q->songs[i];
        int tracks[CAP] = {0}, total = 0, cursor = 0;
        for (int i = 0; i < count; ++i) {
            if (source[i].collection[0]) continue;
            if (i == index) cursor = total;
            tracks[total++] = i;
        }
        int n = total < CAP - manual ? total : CAP - manual;
        int start = cursor + n > total ? total - n : cursor;
        int selected = a->shuffle ? 0 : cursor - start;
        memmove(q->songs + selected + 1, q->songs, (size_t)manual * sizeof(struct song));
        q->n = n + manual;
        q->first = 0;
        memset(a->queued, 0, sizeof a->queued);
        for (int i = 0; i < manual; i++)
            a->queued[selected + 1 + i] = true;
        int j = 0;
        for (int i = 0; i < q->n; i++) {
            a->queue_order[i] = i;
            if (a->queued[i]) continue;
            if (a->shuffle && i == 0)
                q->songs[i] = source[index];
            else {
                if (a->shuffle && start + j == cursor) ++j;
                q->songs[i] = source[tracks[start + j++]];
            }
        }
        index = selected;
        if (a->shuffle) reorder(a, index + 1);
    }
    a->queue_index = index;
    a->queued[index] = false;
    select_row(a, index);
}

void queue_start(struct app *a, enum page page, int index) {
    const struct list *l = &a->tabs[page];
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

static void remove_at(struct app *a, int i) {
    struct list *q = &a->tabs[QUEUE];
    bool active = queue_active(a);
    size_t tail = --q->n - i;
    memmove(q->songs + i, q->songs + i + 1, tail * sizeof(struct song));
    memmove(a->queue_order + i, a->queue_order + i + 1, tail * sizeof(*a->queue_order));
    memmove(a->queued + i, a->queued + i + 1, tail * sizeof(*a->queued));
    if (active && i < a->queue_index) --a->queue_index;
    if (q->selected > i || (q->selected && q->selected >= q->n)) --q->selected;
    if (q->first && q->first >= q->n) q->first = q->selected;
}

static bool make_room(struct app *a) {
    struct list *q = &a->tabs[QUEUE];
    if (q->n < CAP) return true;
    bool active = queue_active(a);
    // Evict a past track first, or trim the tail of the automatic list.
    for (int i = 0; active && i < a->queue_index; i++)
        if (!a->queued[i]) {
            remove_at(a, i);
            return true;
        }
    for (int i = q->n - 1; i >= 0; i--)
        if (!a->queued[i] && (!active || i != a->queue_index)) {
            remove_at(a, i);
            return true;
        }
    return false;
}

static void insert(struct app *a, struct song song, bool next) {
    if (!make_room(a)) {
        COPY(a->status, "Queue full. Remove a song first.");
        return;
    }
    struct list *q = &a->tabs[QUEUE];
    bool active = queue_active(a);
    int i = active ? a->queue_index + 1 : 0;
    if (!next)
        while (i < q->n && a->queued[i])
            ++i;
    size_t tail = q->n - i;
    memmove(q->songs + i + 1, q->songs + i, tail * sizeof(struct song));
    memmove(a->queued + i + 1, a->queued + i, tail * sizeof(*a->queued));
    memmove(a->queue_order + i + 1, a->queue_order + i, tail * sizeof(*a->queue_order));
    q->songs[i] = song;
    a->queued[i] = true;
    a->queue_order[i] = i;
    ++q->n;
    select_row(a, active ? i : 0);
    COPY(a->status, next ? "Playing next" : "Added to queue");
}

bool queue_request(struct app *a, const struct song *s) {
    if (!s || s->path || !*s->name || s->video || *s->collection || !*s->id ||
        strspn(s->id, "0123456789") != strlen(s->id) || a->tabs[QUEUE].n >= CAP)
        return false;
    insert(a, *s, false);
    a->dirty = true;
    return true;
}

bool queue_control(struct app *a, enum action action, double value) {
    struct list *q = &a->tabs[QUEUE];
    int i = value >= 0 && value < CAP && trunc(value) == value ? (int)value : -1;
    switch (action) {
    case SHUFFLE:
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
        if (i >= 0 && i < a->tabs[a->page].n && !a->tabs[a->page].songs[i].collection[0])
            insert(a, a->tabs[a->page].songs[i], action == PLAY_NEXT);
        break;
    case DEQUEUE:
        if (i < 0 || i >= q->n) break;
        if (queue_active(a) && i == a->queue_index) {
            COPY(a->status, "Stop playback to remove the current song.");
            break;
        }
        remove_at(a, i);
        COPY(a->status, "Removed from queue");
        break;
    case MOVE_UP:
    case MOVE_DOWN: {
        int other = i + (action == MOVE_UP ? -1 : 1);
        if (i < 0 || i >= q->n || other < 0 || other >= q->n) break;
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
    case CLEAR_QUEUE:
        q->n = queue_active(a) ? 1 : 0;
        if (q->n) q->songs[0] = q->songs[a->queue_index];
        a->queue_index = q->first = q->selected = 0;
        a->queued[0] = false;
        a->queue_order[0] = 0;
        COPY(a->status, "Queue cleared");
        break;
    default:
        return false;
    }
    a->dirty = true;
    return true;
}
