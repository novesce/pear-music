// SPDX-License-Identifier: GPL-3.0-only
#include "queue.h"
#include "library_browser.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct app a;

static void reset(int count) {
    queue_forget_undo(&a);
    lists_close(&a);
    memset(&a, 0, sizeof a);
    assert(lists_init(&a));
    a.visible = 5;
    a.page = TOP;
    a.random_state = 1234567;
    a.tabs[TOP].n = count;
    for (int i = 0; i < count; ++i)
        snprintf(a.tabs[TOP].songs[i].id, sizeof a.tabs[TOP].songs[i].id, "%d", i + 1);
}

static void start(enum page page, int index) {
    assert(queue_can_start(&a, page));
    a.current = a.tabs[page].songs[index];
    queue_start(&a, page, index);
    a.have_song = true;
    assert(!strcmp(a.tabs[QUEUE].songs[a.queue_index].id, a.current.id));
}

static void order(const char *ids) {
    const struct list *q = &a.tabs[QUEUE];
    assert((int)strlen(ids) == q->n);
    assert(q->selected >= 0 && (!q->n || q->selected < q->n));
    for (int i = 0; i < q->n; i++)
        assert(q->songs[i].id[0] == ids[i] && !q->songs[i].id[1]);
    if (a.have_song) assert(!strcmp(q->songs[a.queue_index].id, a.current.id));
}

static void action(enum action kind, double value) {
    assert(queue_control(&a, kind, value));
}

static void no_undo(void) {
    assert(!queue_can_undo(&a) && !queue_undo(&a) && !a.queue_undo);
}

static void undo_edits(void) {
    reset(5);
    action(CLEAR_QUEUE, 0);
    no_undo();
    a.tabs[TOP].songs[0].favorite = true;
    a.tabs[TOP].songs[2].path = "/music/current.flac";
    start(TOP, 2);
    a.playing = true;
    a.position = 17;
    action(PLAY_NEXT, 4);
    action(PLAY_AFTER, 0);
    struct song suggestion = {.name = "Suggestion", .id = "8", .duration = 123};
    assert(queue_suggest(&a, &suggestion));
    action(SHUFFLE, 0);

    // Try every removable position, then clear the whole shuffled snapshot.
    struct list *q = &a.tabs[QUEUE];
    enum { N = 8 };
    struct song songs[N];
    enum queue_kind kinds[N];
    int ranks[N];
    assert(q->n == N);
    memcpy(songs, q->songs, sizeof songs);
    memcpy(kinds, a.queued, sizeof kinds);
    memcpy(ranks, a.queue_order, sizeof ranks);
    q->first = 3;
    q->selected = 7;
    for (int i = 0; i <= N; ++i) {
        if (i == 2) continue;
        unsigned revision = q->revision;
        action(i == N ? CLEAR_QUEUE : DEQUEUE, i);
        assert(q->n == (i == N ? 1 : N - 1) && queue_active(&a));
        assert(a.queue_index == (i == N ? 0 : i < 2 ? 1 : 2));
        assert(q->revision == revision + 1 && queue_can_undo(&a));
        action(DEQUEUE, a.queue_index); // protected row
        action(DEQUEUE, NAN);
        if (i == N) action(CLEAR_QUEUE, 0); // already clear
        q->first = q->selected = 0;
        a.dirty = false;
        assert(queue_undo(&a) && a.dirty && q->revision == revision + 2);
        assert(q->n == N && q->first == 3 && q->selected == 7 && a.shuffle);
        assert(queue_active(&a) && a.queue_index == 2 && a.current.path == songs[2].path);
        assert(a.playing && a.position == 17);
        assert(!memcmp(q->songs, songs, sizeof songs));
        assert(!memcmp(a.queued, kinds, sizeof kinds));
        assert(!memcmp(a.queue_order, ranks, sizeof ranks));
        no_undo();
    }

    // The batch duplicates both source tracks and manual picks. Undo must
    // remove just that range, even with an automatic suggestion at the end.
    const struct {
        enum action action;
        int at;
        enum queue_kind kind;
    } batches[] = {{PLAY_NEXT, 3, Q_REQUEST}, {ENQUEUE, 4, Q_REQUEST}, {PLAY_AFTER, N - 1, Q_AFTER}};
    for (size_t j = 0; j < LEN(batches); ++j) {
        unsigned revision = q->revision;
        int at = batches[j].at;
        assert(queue_batch(&a, batches[j].action) && queue_can_undo(&a));
        assert(!strcmp(a.status, "5 songs added · Undo (Ctrl+Z)"));
        assert(q->n == N + 5 && q->selected == at && q->revision == revision + 1);
        assert(!memcmp(q->songs + at, a.tabs[TOP].songs, 5 * sizeof *songs));
        for (int i = at; i < at + 5; ++i) assert(a.queued[i] == batches[j].kind);
        assert(queue_active(&a) && a.queue_index == 2 && a.playing);
        q->first = q->selected = 0;
        a.position += 1;
        a.dirty = false;
        assert(queue_undo(&a) && a.dirty && q->revision == revision + 2);
        assert(q->n == N && q->first == 3 && q->selected == 7 && a.shuffle);
        assert(queue_active(&a) && a.queue_index == 2 && a.current.path == songs[2].path);
        assert(a.playing && a.position == 18 + j);
        assert(!memcmp(q->songs, songs, sizeof songs));
        assert(!memcmp(a.queued, kinds, sizeof kinds));
        assert(!memcmp(a.queue_order, ranks, sizeof ranks));
        no_undo();
    }
    action(SHUFFLE, 0);
    order("12354518");

    // No playback. Only the last successful edit can be undone, even when
    // it removes the final row or a redundant clear follows.
    reset(2);
    a.queue_index = -1;
    action(PLAY_AFTER, 1);
    action(ENQUEUE, 0);
    action(DEQUEUE, 1);
    action(CLEAR_QUEUE, 0);
    action(CLEAR_QUEUE, 0);
    order("");
    assert(queue_undo(&a) && !a.have_song && a.queue_index == -1 && a.queued[0] == Q_REQUEST);
    order("1");
    no_undo();
    action(DEQUEUE, 0);
    order("");
    assert(queue_undo(&a));
    order("1");
    action(CLEAR_QUEUE, 0);
    // Library restore can populate an empty queue without changing revision.
    q->songs[0] = a.tabs[TOP].songs[1];
    q->n = 1;
    no_undo();
    order("2");
}

static void pending_edit(enum action kind) {
    reset(5);
    start(TOP, 0);
    if (kind == PLAY_NEXT || kind == ENQUEUE || kind == PLAY_AFTER)
        assert(queue_batch(&a, kind));
    else
        action(kind, 4);
    assert(queue_can_undo(&a));
}

static void undo_guards(void) {
    pending_edit(DEQUEUE);
    action(DEQUEUE, 1);
    assert(queue_undo(&a));
    order("1234");
    no_undo();

    pending_edit(DEQUEUE);
    action(MOVE_DOWN, 1);
    action(MOVE_UP, 2);
    no_undo();
    pending_edit(DEQUEUE);
    a.drop.page = QUEUE;
    a.drop.source = 1;
    a.drop.song = a.tabs[QUEUE].songs[1];
    assert(queue_drop(&a, 2) && queue_can_undo(&a)); // same gap
    assert(queue_drop(&a, 3));
    no_undo();
    pending_edit(CLEAR_QUEUE);
    action(SHUFFLE, 0);
    action(SHUFFLE, 0); // no rows to swap
    no_undo();
    pending_edit(CLEAR_QUEUE);
    assert(queue_batch(&a, PLAY_NEXT));
    order("112345");
    assert(queue_undo(&a));
    order("1");
    no_undo();
    pending_edit(CLEAR_QUEUE);
    struct song extra = {.id = "8", .name = "Extra"};
    assert(queue_suggest(&a, &extra));
    no_undo();
    order("18");
    pending_edit(CLEAR_QUEUE);
    assert(queue_request(&a, &extra));
    no_undo();
    order("18");

    pending_edit(DEQUEUE);
    start(QUEUE, 1);
    start(QUEUE, 0); // same index, song and revision as just after removal
    no_undo();
    pending_edit(CLEAR_QUEUE);
    ++a.snapshot_epoch;
    no_undo();
    order("1");
    pending_edit(DEQUEUE);
    ++a.play_count;
    no_undo();
    pending_edit(CLEAR_QUEUE);
    a.have_song = false;
    no_undo();
    pending_edit(DEQUEUE);
    a.current.path = "/music/other.flac";
    no_undo();
    pending_edit(CLEAR_QUEUE);
    ++a.tabs[QUEUE].revision;
    no_undo();
    pending_edit(CLEAR_QUEUE);
    assert(queue_reserve(&a, CAP + 1));
    no_undo();
    pending_edit(DEQUEUE);
    queue_forget_undo(&a);
    no_undo();

    pending_edit(PLAY_NEXT);
    start(QUEUE, 1); // another copy of the same song
    start(QUEUE, 0);
    no_undo();
    order("1123452345");
    pending_edit(PLAY_AFTER);
    COPY(a.current.name, "Next broadcast");
    no_undo();
    pending_edit(PLAY_NEXT);
    ++a.play_count;
    no_undo();
    pending_edit(PLAY_AFTER);
    ++a.tabs[QUEUE].revision;
    no_undo();
    pending_edit(PLAY_NEXT);
    --a.tabs[QUEUE].n;
    no_undo();
    pending_edit(PLAY_AFTER);
    assert(queue_reserve(&a, CAP + 1));
    no_undo();
    order("1234512345");
    pending_edit(PLAY_NEXT);
    --a.queue_capacity;
    no_undo();
    pending_edit(PLAY_NEXT);
    --a.tabs[QUEUE].capacity;
    no_undo();
    pending_edit(ENQUEUE);
    action(ENQUEUE, 1);
    no_undo();
    order("11234522345");
    pending_edit(PLAY_AFTER);
    action(DEQUEUE, 1);
    assert(queue_undo(&a));
    order("1234512345");
    no_undo();
}

static void undo_selection(void) {
    reset(3);
    a.queue_index = -1;
    a.page = LIBRARY;
    struct list *l = &a.tabs[LIBRARY];
    assert(list_copy(l, &a.tabs[TOP]));
    l->songs[0].favorite = l->songs[2].favorite = true;
    a.cider_view.lib_favs_only = a.cider_view.lib_desc = true;
    assert(queue_batch(&a, PLAY_NEXT));
    order("31");
    assert(!strcmp(a.status, "2 songs added · Undo (Ctrl+Z)"));
    a.cider_view.lib_desc = false;
    assert(queue_undo(&a) && !a.have_song && a.queue_index == -1);
    order("");

    // A one-song batch is still a batch, even before playback starts.
    action(ENQUEUE, 0);
    action(PLAY_AFTER, 1);
    l->songs[0].favorite = false;
    ++l->revision;
    assert(queue_batch(&a, PLAY_NEXT));
    assert(!strcmp(a.status, "1 song added · Undo (Ctrl+Z)"));
    order("312");
    assert(queue_undo(&a) && a.queued[0] == Q_REQUEST && a.queued[1] == Q_AFTER);
    order("12");

    // A rejected list must not grow the queue and lose the pending undo.
    reset(CAP);
    start(TOP, 0);
    action(CLEAR_QUEUE, 0);
    COPY(a.tabs[TOP].songs[CAP - 1].collection, "album");
    assert(!queue_batch(&a, PLAY_NEXT));
    order("1");
    assert(queue_undo(&a) && a.tabs[QUEUE].n == CAP);
    assert(!strcmp(a.tabs[QUEUE].songs[CAP - 1].id, a.tabs[TOP].songs[CAP - 1].id));
}

int main(void) {
    undo_edits();
    undo_guards();
    undo_selection();
    reset(5);
    start(TOP, 1);
    action(PLAY_AFTER, 0);
    action(ENQUEUE, 3);
    action(PLAY_NEXT, 4);
    order("12543451");
    assert(a.queued[2] == Q_REQUEST && a.queued[7] == Q_AFTER);
    struct song suggestion = {.name = "Suggestion", .id = "8"};
    assert(queue_suggest(&a, &suggestion));
    action(PLAY_AFTER, 1);
    order("1254345128");
    assert(a.queued[9] == Q_AUTO);
    // Play all later follows both requests, ahead of the source, deferred
    // tracks and automatic suggestion. The earlier copies survive undo.
    assert(queue_batch(&a, ENQUEUE));
    order("125412345345128");
    for (int i = 2; i < 9; ++i) assert(a.queued[i] == Q_REQUEST);
    assert(a.queued[9] == Q_SOURCE && a.queued[12] == Q_AFTER && a.queued[14] == Q_AUTO);
    assert(queue_undo(&a) && queue_active(&a) && a.queue_index == 1);
    order("1254345128");
    no_undo();
    start(TOP, 0);
    order("154234512");
    assert(a.queued[7] == Q_AFTER && a.queued[8] == Q_AFTER);
    a.drop.page = QUEUE;
    a.drop.source = 3;
    a.drop.song = a.tabs[QUEUE].songs[3];
    assert(!queue_drop(&a, 0) && queue_drop(&a, 1));
    order("125434512");
    assert(!queue_drop(&a, 4)); // the old row changed
    a.drop.page = TOP;
    a.drop.source = 2;
    a.drop.song = a.tabs[TOP].songs[2];
    assert(queue_drop(&a, 2));
    order("1235434512");
    reset(3);
    start(TOP, 0);
    assert(queue_suggest(&a, &suggestion));
    assert(queue_batch(&a, PLAY_AFTER));
    order("1231238");
    assert(queue_batch(&a, PLAY_NEXT));
    order("1123231238");
    assert(a.queued[1] == Q_REQUEST && a.queued[6] == Q_AFTER && a.queued[9] == Q_AUTO);
    COPY(a.tabs[TOP].songs[1].collection, "album");
    assert(!queue_batch(&a, PLAY_NEXT));
    order("1123231238");
    assert(queue_undo(&a));
    order("1231238");
    no_undo();
    reset(5);
    action(ENQUEUE, 2);
    action(ENQUEUE, 3);
    action(PLAY_NEXT, 4);
    order("534");
    assert(!a.tabs[QUEUE].selected && !a.have_song);
    start(TOP, 1);
    order("12534345");
    // Starting another song never replaces an explicit request. Browsing a
    // new result set cannot change the snapshot that Next and Previous use.
    a.tabs[TOP].songs[1].id[0] = '9';
    assert(queue_step(&a, 1, false) == 2);
    start(QUEUE, 2);
    order("12534345");
    assert(queue_step(&a, -1, false) == 1);
    start(TOP, 0);
    order("1349345");
    action(MOVE_DOWN, 0);
    order("3149345");
    assert(a.queue_index == 1 && a.tabs[QUEUE].selected == 1);
    action(MOVE_UP, 1);
    order("1349345");
    action(DEQUEUE, 0);
    order("1349345");
    action(DEQUEUE, 1);
    order("149345");
    start(QUEUE, 3);
    action(DEQUEUE, 1);
    order("19345");
    assert(a.queue_index == 2);
    action(CLEAR_QUEUE, 0);
    order("3");
    assert(queue_step(&a, 1, true) == -1);
    action(REPEAT, 0);
    assert(a.repeat == REPEAT_ALL && queue_step(&a, 1, true) == 0);
    a.have_song = false;
    action(CLEAR_QUEUE, 0);
    order("");

    reset(8);
    COPY(a.tabs[TOP].songs[1].collection, "album");
    action(ENQUEUE, 1);
    order("");
    start(TOP, 2);
    order("1345678");
    action(PLAY_NEXT, 6);
    order("13745678");
    action(SHUFFLE, 0);
    assert(a.shuffle && a.queue_index == 1 && !strcmp(a.tabs[QUEUE].songs[2].id,"7"));
    action(SHUFFLE, 0);
    order("13745678");
    action(CLEAR_QUEUE, 0);
    action(SHUFFLE, 0);
    start(TOP, 7);
    assert(a.queue_index == 0 && a.tabs[QUEUE].n == 7);
    int seen = 0;
    for (int i = 0; i < 7; i++) {
        assert(a.queue_index == i);
        seen |= 1 << (a.current.id[0] - '1');
        if (i < 6) start(QUEUE, queue_step(&a, 1, true));
    }
    assert(seen == 0xfd && queue_step(&a, 1, true) == -1);
    action(REPEAT, 0);
    assert(queue_step(&a, 1, true) == 0 && queue_step(&a, 1, false) == 0);
    start(QUEUE, 0);
    assert(queue_step(&a, -1, false) == 6);
    action(REPEAT, 0);
    assert(queue_step(&a, 1, true) == 0 && queue_step(&a, 1, false) == 1);
    // Repeat-one wins over shuffle at track end. Manual skips still work.
    start(QUEUE, 3);
    for (int i = 0; i < 3; ++i) {
        int next = queue_step(&a, 1, true);
        assert(a.repeat == REPEAT_ONE && next == 3);
        start(QUEUE, next);
    }
    assert(queue_step(&a, 1, false) == 4 && queue_step(&a, -1, false) == 2);
    action(REPEAT, 0);
    assert(a.repeat == REPEAT_OFF && queue_step(&a, 1, true) == 4);

    reset(2);
    COPY(a.tabs[TOP].songs[0].id, "ra.123");
    COPY(a.tabs[TOP].songs[0].name, "Radio station");
    start(TOP, 0);
    COPY(a.current.name, "Live song");
    action(CLEAR_QUEUE, 0);
    assert(!strcmp(a.tabs[QUEUE].songs[0].name, "Radio station"));
    assert(queue_undo(&a) && !strcmp(a.current.name, "Live song"));
    action(CLEAR_QUEUE, 0);
    COPY(a.current.name, "Next broadcast");
    no_undo();
    COPY(a.local.second, "/music/second.wav");
    assert(!queue_active(&a) && queue_step(&a, 1, true) == -1);
    action(CLEAR_QUEUE, 0);
    assert(!a.tabs[QUEUE].n && queue_can_undo(&a));
    COPY(a.local.second, "/music/third.wav");
    no_undo();

    reset(CAP);
    start(TOP, CAP - 1);
    for (int i = 0; i < CAP + 20; ++i) action(ENQUEUE, 0);
    assert(a.queue_index == CAP - 1 && a.tabs[QUEUE].n == 2 * CAP + 20);
    assert(!strcmp(a.tabs[QUEUE].songs[a.queue_index].id, a.current.id));
    action(DEQUEUE, NAN);
    action(ENQUEUE, -1);
    action(MOVE_UP, INFINITY);
    action(DEQUEUE, 1.5);
    assert(a.tabs[QUEUE].n == 2 * CAP + 20);
    start(TOP, CAP / 2);
    assert(a.queue_index == CAP / 2 && a.tabs[QUEUE].n == 2 * CAP + 20);
    struct song seed = {.id = "ra.33", .name = "Station · Night Trio"};
    queue_station(&a, &seed);
    assert(a.tabs[QUEUE].n == CAP + 21 && !strcmp(a.tabs[QUEUE].songs[0].id, seed.id));
    reset(3);
    action(SHUFFLE, 0);
    action(ENQUEUE, 1);
    queue_station(&a, &seed);
    a.current = seed;
    a.have_song = true;
    assert(queue_active(&a) && a.tabs[QUEUE].n == 2 && a.queued[1] && !strcmp(a.tabs[QUEUE].songs[1].id, "2"));
    reset(4);
    a.page = LIBRARY;
    assert(list_copy(&a.tabs[LIBRARY], &a.tabs[TOP]));
    struct song *s = a.tabs[LIBRARY].songs;
    strcpy(a.library_route, "artists");
    strcpy(s[0].artist, "Harbour"); strcpy(s[2].artist, "Harbour");
    strcpy(s[1].artist, "Delta"); strcpy(s[3].artist, "Delta");
    strcpy(s[0].album, "One"); strcpy(s[2].album, "One");
    strcpy(s[0].genre, "Pop"); strcpy(s[1].genre, "Pop");
    strcpy(s[2].genre, "Rock"); strcpy(s[3].genre, "Rock");
    int groups[CAP], rows[CAP], albums[CAP];
    assert(browser_indices(&a, groups, true) == 2 && groups[0] == 1 && groups[1] == 0);
    strcpy(a.browser.filter, "arb");
    assert(browser_indices(&a, groups, true) == 1 && groups[0] == 0);
    strcpy(a.browser.selected, "Harbour");
    assert(browser_indices(&a, rows, false) == 2 && rows[0] == 0 && rows[1] == 2);
    assert(browser_albums(&a.tabs[LIBRARY], rows, 2, albums) == 1);
    start(LIBRARY, 2);
    order("13");
    strcpy(a.library_route, "genres");
    strcpy(a.browser.selected, "Rock");
    start(LIBRARY, 2);
    order("34");
    strcpy(a.browser.selected, "Pop");
    assert(queue_batch(&a, PLAY_NEXT));
    order("3124");
    assert(queue_undo(&a));
    order("34");
    reset(0);
    a.page = LIBRARY;
    struct list *big = &a.tabs[LIBRARY];
    assert(list_reserve(big, 4097));
    big->n = 4097;
    for (int i = 0; i < big->n; i++)
        snprintf(big->songs[i].id, sizeof big->songs[i].id, "%d", i + 1);
    start(LIBRARY, 255);
    action(SHUFFLE, 0);
    action(SHUFFLE, 0);
    for (int i = 0; i < big->n; i++) assert(!strcmp(a.tabs[QUEUE].songs[i].id, big->songs[i].id));
    assert(queue_batch(&a, PLAY_AFTER) && a.tabs[QUEUE].n == 8194);
    assert(queue_undo(&a) && a.tabs[QUEUE].n == 4097 && a.queue_index == 255);
    assert(!memcmp(a.tabs[QUEUE].songs, big->songs, big->n * sizeof *big->songs));
    assert(queue_batch(&a, PLAY_AFTER) && a.tabs[QUEUE].n == 8194);
    action(PLAY_NEXT, 4096);
    assert(!strcmp(a.tabs[QUEUE].songs[256].id, "4097"));
    start(QUEUE, 8194);
    assert(!strcmp(a.current.id, "4097"));
    struct list *q = &a.tabs[QUEUE];
    struct song *storage = q->songs;
    action(CLEAR_QUEUE, 0);
    assert(q->songs == storage && q->n == 1 && queue_active(&a));
    assert(queue_undo(&a) && q->songs == storage && q->n == 8195 && a.queue_index == 8194);
    assert(a.queued[256] == Q_REQUEST && a.queued[8193] == Q_AFTER && queue_active(&a));
    assert(!strcmp(q->songs[0].id, "1") && !strcmp(q->songs[8193].id, "4096"));
    strcpy(a.library_route, "artists");
    for (int i = 0; i < big->n; ++i) {
        snprintf(big->songs[i].artist, sizeof big->songs[i].artist, "Artist %04d", i % 1000);
        snprintf(big->songs[i].album, sizeof big->songs[i].album, "Album %d", i);
        strcpy(big->songs[i].genre, "Pop");
    }
    assert(browser_indices(&a, big->work, true) == 1000 && big->work[999] == 999);
    strcpy(a.library_route, "genres");
    strcpy(a.browser.selected, "Pop");
    int *all = big->work + big->capacity;
    assert(browser_indices(&a, all, false) == big->n);
    assert(browser_albums(big, all, big->n, all + big->capacity) == big->n);
    queue_forget_undo(&a);
    lists_close(&a);
    puts("Queue snapshot, undo, manual requests, reorder, shuffle, repeat and capacity checks passed.");
}
