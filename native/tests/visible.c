// SPDX-License-Identifier: GPL-3.0-only
#include "song_order.h"
#include "queue.h"
#include <assert.h>
#include <stdio.h>

static struct app a;
static struct controls c;
int main(void) {
    a.controls = &c;
    assert(lists_init(&a));
    a.page = LIBRARY;
    struct list *l = &a.tabs[LIBRARY], *q = &a.tabs[QUEUE];
    assert(list_reserve(l, 600));
    l->n = 600;
    for (int i = 0; i < l->n; ++i) {
        snprintf(l->songs[i].name, sizeof l->songs[i].name, "%03d", 599 - i);
        snprintf(l->songs[i].id, sizeof l->songs[i].id, "%d", i);
        l->songs[i].favorite = i % 2 == 0;
    }
    a.cider_view.lib_sort = CIDER_SORT_NAME;
    a.cider_view.lib_favs_only = true;
    assert(song_table_shown(&a) && song_table_rows(&a) == 300);
    assert(song_table_position(&a, 598) == 0 && song_table_position(&a, 599) == -1);
    queue_start(&a, LIBRARY, 599);
    assert(!q->n);
    queue_start(&a, LIBRARY, 596);
    assert(q->n == 300 && a.queue_index == 1 && !strcmp(q->songs[2].id, "594"));
    assert(queue_batch(&a, PLAY_AFTER));
    assert(q->n == 600 && !strcmp(q->songs[300].id,"598"));
    a.cider_view.lib_desc = true;
    queue_start(&a, LIBRARY, 2);
    assert(q->n == 600 && !strcmp(q->songs[2].id,"4") && !strcmp(q->songs[300].id,"598"));
    l->songs[0].favorite = false;
    ++l->revision;
    assert(song_table_rows(&a) == 299 && song_table_position(&a, 0) == -1);
    a.shuffle = true;
    queue_start(&a, LIBRARY, 4);
    assert(!strcmp(q->songs[0].id,"4") && q->n == 599);
    for (int i = 0; i < 299; ++i) assert(q->songs[i].favorite);
    COPY(a.library_route, "albums");
    assert(!song_table_shown(&a));
    lists_close(&a);
    puts("Visible song order, filtering, shuffle and deferred requests passed.");
}
