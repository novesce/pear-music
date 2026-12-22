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
static inline int browser_indices(const struct app *a, int *indices, bool groups) {
    const struct list *l = &a->tabs[LIBRARY];
    int n = 0;
    for (int i = 0; i < l->n; i++) {
        const struct song *s = &l->songs[i];
        if (*s->collection) continue;
        if (!groups) {
            if (browser_matches(a, s)) indices[n++] = i;
            continue;
        }
        const char *label = browser_name(a, s);
        if (*a->browser.filter && !strcasestr(label, a->browser.filter)) continue;
        int j = 0;
        while (j < n && strcasecmp(label, browser_name(a, &l->songs[indices[j]]))) j++;
        if (j == n) {
            // The artist column is alphabetical. Genres retain library order.
            if (!strcmp(a->library_route, "artists"))
                while (j && strcasecmp(label, browser_name(a, &l->songs[indices[j-1]])) < 0) {
                    indices[j] = indices[j-1];
                    j--;
                }
            indices[j] = i;
            n++;
        }
    }
    return n;
}
static inline void browser_pick(struct app *a, int i) {
    struct list *l = &a->tabs[LIBRARY];
    if (!browser_page(a) || i < 0 || i >= l->n) return;
    if (!browser_matches(a, &l->songs[i])) {
        a->browser.credit_song[0] = a->browser.artist_id[0] = a->browser.portrait.art[0] = 0;
        a->browser.favorite_known = false;
    }
    COPY(a->browser.selected, browser_name(a, &l->songs[i]));
    a->browser.editing = false;
    l->first = 0;
    l->selected = i;
    a->dirty = true;
}

// Albums with the same title by different artists remain distinct.
static inline int browser_albums(const struct list *l, const int *songs, int count, int *albums) {
    int n = 0;
    for (int i = 0; i < count; i++) {
        const struct song *s = &l->songs[songs[i]];
        int j = 0;
        if (*s->album) {
            for (; j < n; j++) {
                const struct song *other = &l->songs[albums[j]];
                if (!strcasecmp(other->album, s->album) && !strcasecmp(other->artist, s->artist)) break;
            }
        } else j = n;
        if (j == n) albums[n++] = songs[i];
    }
    return n;
}
