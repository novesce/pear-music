// SPDX-License-Identifier: GPL-3.0-only
#include "smart.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct app app;
static struct smart_set set, restored;

static void played(const struct song *s) {
    app.current = *s;
    app.play_count++;
    assert(smart_played(&set, &app));
    assert(!smart_played(&set, &app));
}
int main(void) {
    assert(lists_init(&app));
    struct smart_rule r = smart_default();
    assert(!smart_put(&set, -1, &r));
    COPY(r.name, "  Instrumentals ");
    assert(smart_put(&set, -1, &r) && !strcmp(set.rules[0].name, "Instrumentals"));
    assert(!smart_put(&set, -1, &r));
    COPY(r.name, "🌠");
    assert(smart_put(&set, -1, &r));
    assert(smart_delete(&set, 0) && set.count == 1 && !strcmp(set.rules[0].name, r.name));
    assert(!smart_delete(&set, 1));
    struct list *h = &app.tabs[HISTORY], *f = &app.tabs[FAVORITES], *out = &app.tabs[SMART];
    h->n = 3;
    h->songs[0] = (struct song){
        .id = "101", .name = "Mustard", .artist = "Pear", .album = "Colors", .duration = 200};
    h->songs[1] = (struct song){
        .id = "102", .name = "Amber", .artist = "PEAR", .album = "Colors", .duration = 180};
    h->songs[2] =
        (struct song){.name = "Oasis", .artist = "Desert", .path = "/user/private/Audio.flac"};
    f->n = 4;
    f->songs[0] = h->songs[1];
    f->songs[1] = (struct song){.id = "104", .name = "Blue", .artist = "Sun", .duration = 155};
    f->songs[2] = f->songs[1];
    f->songs[3] = (struct song){.id = "105", .name = "TV", .video = true};
    app.have_song = app.playing = true;
    played(&h->songs[0]);
    played(&h->songs[1]);
    played(&h->songs[2]);
    played(&h->songs[1]);
    app.guest = true;
    app.play_count++;
    assert(!smart_played(&set, &app));
    app.guest = false;
    assert(smart_apply(&set, &app, &r) == 4);
    assert(!strcmp(out->songs[0].name, "Mustard"));
    r.order = SMART_MOST_PLAYED;
    assert(smart_apply(&set, &app, &r) == 4 && !strcmp(out->songs[0].name, "Amber"));
    r.minimum = 2;
    assert(smart_apply(&set, &app, &r) == 1 && !strcmp(out->songs[0].name, "Amber"));
    r.minimum = 0;
    r.source = SMART_FAVORITES;
    assert(smart_apply(&set, &app, &r) == 2);
    r.max_seconds = 160;
    assert(smart_apply(&set, &app, &r) == 1 && !strcmp(out->songs[0].name, "Blue"));
    r.source = SMART_HISTORY;
    r.max_seconds = 200;
    r.order = SMART_TITLE;
    COPY(r.artist, "pear");
    COPY(r.text, "COLOr");
    assert(smart_apply(&set, &app, &r) == 2 && !strcmp(out->songs[0].name, "Amber"));
    r.limit = 1;
    assert(smart_apply(&set, &app, &r) == 1 && out->songs[0].duration == 180);
    assert(smart_put(&set, 0, &r));
    json_t *root = json_object();
    assert(smart_save(&set, root));
    char *text = json_dumps(root, JSON_COMPACT);
    assert(text && !strstr(text, "/user/") && !strstr(text, "Oasis"));
    free(text);
    smart_load(&restored, root);
    json_decref(root);
    assert(restored.recorded == 3 && restored.count == 1 && restored.rules[0].max_seconds == 200);
    struct smart_stats stats;
    smart_stats(&restored, &app, &stats);
    assert(stats.artists == 2 && stats.songs == 3);
    assert(stats.artist[0].plays == 3 && !strcmp(stats.artist[0].name, "Pear"));
    assert(stats.song[0].plays == 2 && !strcmp(stats.song[0].name, "Amber"));
    root =
        json_loads("{\"smartPlaylists\":[{\"Name\":\"Demo\",\"Source\":1,\"Order\":0,\"Artist\":\"\","
                   "\"Minimum\":1,\"Limit\":25},{\"Name\":\"Invalid\",\"Limit\":-1}]}",
                   JSON_REJECT_DUPLICATES, NULL);
    smart_load(&restored, root);
    json_decref(root);
    assert(restored.count == 1 && restored.rules[0].limit == 25);
    assert(smart_apply(&restored, &app, restored.rules) == 3);
    assert(list_reserve(f, 600));
    f->n = 600;
    for (int i = 0; i < f->n; ++i) {
        f->songs[i] = (struct song){.name = "Large collection"};
        snprintf(f->songs[i].id, sizeof f->songs[i].id, "%d", 10000 + i);
    }
    r = smart_default();
    COPY(r.name, "All favorites");
    r.source = SMART_FAVORITES;
    r.limit = 600;
    assert(smart_put(&set, 0, &r));
    assert(smart_apply(&set, &app, &r) == 600 && !strcmp(out->songs[599].id, "10599"));
    lists_close(&app);
    puts("Smart playlist filters, privacy, repeat starts, rankings and desktop profile import passed.");
}
