// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdlib.h>

// Grow only lists that need it. Indices survive a move, pointers do not.
// Bound untrusted page chains and keep row * stride in signed pixel range.
enum { LIST_MAX = 262144 };
static inline bool list_reserve(struct list *l, size_t need) {
    if (need > LIST_MAX) return false;
    if (need <= (size_t)l->capacity) return true;
    int cap = l->capacity ? l->capacity : CAP;
    while ((size_t)cap < need) cap = cap > LIST_MAX / 2 ? LIST_MAX : 2 * cap;
    // Three independent index vectors for the browser, queue or table.
    // Never allocate them while the view is animating.
    int *work = calloc(3u * cap, sizeof *work);
    if (!work) return false;
    struct song *songs = l->songs ? realloc(l->songs, (size_t)cap * sizeof *songs)
                                 : calloc((size_t)cap, sizeof *songs);
    if (!songs) { free(work); return false; }
    if (l->capacity)
        memset(songs + l->capacity, 0, (size_t)(cap - l->capacity) * sizeof *songs);
    free(l->work);
    l->work = work;
    l->songs = songs;
    l->capacity = cap;
    ++l->revision;
    return true;
}

static inline bool list_copy(struct list *dest, const struct list *src) {
    if (dest == src) return true;
    if (!list_reserve(dest, src->n)) return false;
    memcpy(dest->songs, src->songs, (size_t)src->n * sizeof *src->songs);
    dest->n = src->n;
    dest->selected = src->selected;
    dest->first = src->first;
    ++dest->revision;
    return true;
}

// Publish a larger queue only once all parallel arrays can hold it.
static inline bool queue_reserve(struct app *a, size_t need) {
    struct list *q = &a->tabs[QUEUE];
    if (!list_reserve(q, need)) return false;
    if (a->queue_capacity >= q->capacity) return true;
    int *order = calloc(q->capacity, sizeof *order);
    enum queue_kind *kind = calloc(q->capacity, sizeof *kind);
    if (!order || !kind) { free(order); free(kind); return false; }
    if (q->n) {
        memcpy(order, a->queue_order, (size_t)q->n * sizeof *order);
        memcpy(kind, a->queued, (size_t)q->n * sizeof *kind);
    }
    free(a->queue_order);
    free(a->queued);
    a->queue_order = order;
    a->queued = kind;
    a->queue_capacity = q->capacity;
    return true;
}

static inline void lists_close(struct app *a) {
    for (int i = 0; i < PAGES; i++) {
        free(a->tabs[i].songs);
        free(a->tabs[i].work);
        a->tabs[i] = (struct list){0};
    }
    free(a->queue_order);
    free(a->queued);
    free(a->library_ids);
    a->queue_order = a->library_ids = NULL;
    a->queued = NULL;
    a->queue_capacity = a->library_slots = 0;
}

static inline bool lists_init(struct app *a) {
    for (int i = 0; i < PAGES; i++)
        if (!(i == QUEUE ? queue_reserve(a, CAP) : list_reserve(&a->tabs[i], CAP))) {
            lists_close(a);
            return false;
        }
    return true;
}
