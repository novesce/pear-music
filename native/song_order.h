// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controls.h"
#include <stdlib.h>
#include <string.h>
#define PEAR_SONG_ORDER
#include "cider_views_gen.h"
#undef PEAR_SONG_ORDER

static inline bool song_table_shown(const struct app *a) {
    if (a->page == LIBRARY) return !*a->library_route || !strcmp(a->library_route, "songs");
    return a->page == FAVORITES && a->controls && a->controls->view.cider_player_layout == 2 && !a->mini;
}

// first is a display row. selected, hit data, and song identities are source indices.
// Keep both mappings in the list's existing workspace. No sort per keypress or frame.
static inline int song_table_rows(struct app *a) {
    struct list *l = &a->tabs[a->page];
    const struct cider_view_state *v = &a->cider_view;
    int key = v->lib_sort * 4 + v->lib_desc * 2 + v->lib_favs_only;
    if (a->song_table.source == l && a->song_table.revision == l->revision &&
        a->song_table.rows == l->n && a->song_table.key == key) return a->song_table.count;
    int n = cider_filter_sort_list(l, v->lib_favs_only, v->lib_sort, v->lib_desc, l->work, l->n);
    if (l->work) {
        int *inverse = l->work + 2 * l->capacity;
        for (int i = 0; i < l->n; ++i) inverse[i] = -1;
        for (int i = 0; i < n; ++i) inverse[l->work[i]] = i;
        if (n && (l->selected < 0 || l->selected >= l->n || inverse[l->selected] < 0))
            l->selected = l->work[0];
    }
    a->song_table.source = l;
    a->song_table.revision = l->revision;
    a->song_table.rows = l->n;
    a->song_table.key = key;
    a->song_table.count = n;
    return n;
}

static inline int song_table_position(struct app *a, int source) {
    const struct list *l = &a->tabs[a->page];
    if (source < 0 || source >= l->n || !song_table_rows(a)) return -1;
    return l->work[2 * l->capacity + source];
}
