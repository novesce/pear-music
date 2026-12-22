// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <string.h>
#include <strings.h>

// Keep the source list intact. Every row, menu and queue operation uses
// the original library index, even when a refresh changes its order.
static inline bool browser_page(const struct app *a) {
    return a->page == LIBRARY && a->library_kind == ALL_ROWS &&
           (!strcmp(a->library_route, "genres") || !strcmp(a->library_route, "artists"));
}
static inline const char *browser_name(const struct app *a, const struct song *s) {
    if (!strcmp(a->library_route, "artists")) return *s->artist ? s->artist : "Unknown Artist";
    return *s->genre ? s->genre : "Music";
}
static inline bool browser_matches(const struct app *a, const struct song *s) {
    return !strcasecmp(a->browser.selected, browser_name(a, s));
}
struct browser_label {
    const char *name, *title;
};
static inline struct browser_label browser_filter(const struct app *a, const struct song *s) {
    const char *name = browser_name(a, s), *filter = a->browser.filter;
    if (!*filter || strcasestr(name, filter)) return (struct browser_label){name, NULL};
    if (!strcmp(a->library_route, "artists")) {
        if (strcasestr(s->album, filter)) return (struct browser_label){name, s->album};
        if (strcasestr(s->name, filter)) return (struct browser_label){name, s->name};
    }
    return (struct browser_label){0};
}
static inline int row_order(const void *a, const void *b) {
    return *(const int *)a - *(const int *)b;
}
static inline int browser_cmp(const void *x, const void *y, void *context) {
    const struct app *a = context;
    const struct song *s = a->tabs[LIBRARY].songs;
    int d = strcasecmp(browser_name(a, &s[*(const int *)x]), browser_name(a, &s[*(const int *)y]));
    return d ? d : row_order(x, y);
}
static inline int browser_indices(struct app *a, int *indices, bool groups) {
    const struct list *l = &a->tabs[LIBRARY];
    int n = 0, direct = 0;
    for (int i = 0; i < l->n; i++) {
        const struct song *s = &l->songs[i];
        if (*s->collection) continue;
        // The filter finds groups. A selection always opens the entire group.
        if (!groups) {
            if (browser_matches(a, s)) indices[n++] = i;
            continue;
        }
        struct browser_label label = browser_filter(a, s);
        if (!label.name) continue;
        // Keep name matches at the front, moving the first title match to the tail.
        if (label.title) indices[n] = i;
        else {
            if (direct < n) indices[n] = indices[direct];
            indices[direct++] = i;
        }
        ++n;
    }
    if (!groups || !n) return n;
    // Within each section the first matching source row supplies the label and artwork.
    qsort_r(indices, direct, sizeof *indices, browser_cmp, a);
    if (direct < n) qsort_r(indices + direct, n - direct, sizeof *indices, browser_cmp, a);
    int out = 1;
    for (int i = 1; i < n; ++i)
        if (strcasecmp(browser_name(a, l->songs + indices[i]), browser_name(a, l->songs + indices[out-1])))
            indices[out++] = indices[i];
    if (!strcmp(a->library_route, "genres")) qsort(indices, out, sizeof *indices, row_order);
    return out;
}
static inline void browser_pick(struct app *a, int i) {
    struct list *l = &a->tabs[LIBRARY];
    if (!browser_page(a) || i < 0 || i >= l->n) return;
    if (!browser_matches(a, &l->songs[i])) {
        a->browser.credit_song[0] = a->browser.artist_id[0] = a->browser.portrait.art[0] = 0;
        a->browser.favorite_known = false;
    }
    COPY(a->browser.selected, browser_name(a, &l->songs[i]));
    if (*a->browser.filter && !strcmp(a->library_route, "artists")) a->browser.songs = true;
    a->browser.editing = false;
    l->first = 0;
    l->selected = i;
    a->dirty = true;
}

// Albums with the same title by different artists remain distinct.
static inline int album_cmp(const void *x, const void *y, void *context) {
    const struct song *s = context, *a = s + *(const int *)x, *b = s + *(const int *)y;
    int d = strcasecmp(a->album, b->album);
    if (!d) d = strcasecmp(a->artist, b->artist);
    return d ? d : row_order(x, y);
}
static inline int browser_albums(const struct list *l, const int *songs, int count, int *albums) {
    memcpy(albums, songs, count * sizeof *albums);
    qsort_r(albums, count, sizeof *albums, album_cmp, l->songs);
    int n = 0;
    for (int i = 0; i < count; i++) {
        const struct song *s = l->songs + albums[i];
        if (n && *s->album) {
            const struct song *other = l->songs + albums[n-1];
            if (!strcasecmp(other->album, s->album) && !strcasecmp(other->artist, s->artist)) continue;
        }
        albums[n++] = albums[i];
    }
    qsort(albums, n, sizeof *albums, row_order);
    return n;
}
