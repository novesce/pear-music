// SPDX-License-Identifier: GPL-3.0-only
#include "queue.h"
#include "library_browser.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct app a;

static void reset(int count) {
    memset(&a, 0, sizeof a);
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

int main(void) {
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
    a.tabs[TOP].n = CAP;
    assert(!queue_batch(&a, PLAY_NEXT));
    order("1123231238");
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

    reset(2);
    COPY(a.tabs[TOP].songs[0].id, "ra.123");
    COPY(a.tabs[TOP].songs[0].name, "Radio station");
    start(TOP, 0);
    COPY(a.current.name, "Live song");
    action(CLEAR_QUEUE, 0);
    assert(!strcmp(a.tabs[QUEUE].songs[0].name, "Radio station"));
    COPY(a.local.second, "/music/second.wav");
    assert(!queue_active(&a) && queue_step(&a, 1, true) == -1);
    action(CLEAR_QUEUE, 0);
    assert(!a.tabs[QUEUE].n);

    reset(CAP);
    start(TOP, CAP - 1);
    for (int i = 0; i < CAP + 20; ++i) action(ENQUEUE, 0);
    assert(a.queue_index == 0 && a.tabs[QUEUE].n == CAP);
    assert(!strcmp(a.tabs[QUEUE].songs[0].id, a.current.id));
    action(DEQUEUE, NAN);
    action(ENQUEUE, -1);
    action(MOVE_UP, INFINITY);
    action(DEQUEUE, 1.5);
    assert(a.tabs[QUEUE].n == CAP);
    start(TOP, CAP / 2);
    assert(a.queue_index == 0 && a.tabs[QUEUE].n == CAP);
    a.have_song = false;
    action(ENQUEUE, 1);
    assert(!queue_can_start(&a, TOP) && queue_can_start(&a, QUEUE));
    struct song seed = {.id = "ra.33", .name = "Station · Night Trio"};
    queue_station(&a, &seed);
    assert(a.tabs[QUEUE].n == CAP && strcmp(a.tabs[QUEUE].songs[0].id, seed.id));
    reset(3);
    action(SHUFFLE, 0);
    action(ENQUEUE, 1);
    queue_station(&a, &seed);
    a.current = seed;
    a.have_song = true;
    assert(queue_active(&a) && a.tabs[QUEUE].n == 2 && a.queued[1] && !strcmp(a.tabs[QUEUE].songs[1].id, "2"));
    reset(4);
    a.page = LIBRARY;
    a.tabs[LIBRARY] = a.tabs[TOP];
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
    puts("Queue snapshot, manual requests, reorder, shuffle, repeat and capacity checks passed.");
}
