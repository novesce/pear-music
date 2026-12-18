// SPDX-License-Identifier: GPL-3.0-only
#include "lyrics.h"
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Automatic online lookups stay off in tests.
bool fetch(struct app *a, const char *url, int request, unsigned version) {
    (void)a, (void)url, (void)request, (void)version;
    return false;
}
bool auto_lyrics(const struct app *a) { return (void)a, false; }
static struct app a;
static unsigned request;
static bool fake_get(struct app *app, const char *url, int kind, unsigned version)
{
    assert(app == &a && kind == LRC_LOOKUP && version > request);
    assert(!strcmp(url, "https://lrclib.net/api/get?track_name=A%20%26%20B&artist_name=%E3%81%82"
                        "&album_name=one%2Btwo&duration=90"));
    request = version;
    return true;
}
static void answer(unsigned version, const char *body)
{
    lyrics_received(&a, version, (const unsigned char *)body, strlen(body));
}
static void online(void)
{
    const char *match = "{\"trackName\":\"a & b\",\"artistName\":\"あ\",\"albumName\":\"one+two\","
                        "\"duration\":91.5,\"syncedLyrics\":\"[00:02][00:08]Hi\\n[00:03]Bye\"}";
    a.current = (struct song){.name="A & B", .artist="あ", .album="one+two", .id="777"};
    a.duration = 90;
    a.offline = true;
    assert(!lyrics_lookup(&a, fake_get));
    a.offline = false;
    COPY(a.current.name, "/private/path");
    assert(!lyrics_lookup(&a, fake_get));
    COPY(a.current.name, "A & B");
    assert(!request && lyrics_lookup(&a, fake_get) && !lyrics_lookup(&a, fake_get));
    unsigned stale = request;
    COPY(a.current.id, "778");
    lyrics_track(&a);
    assert(lyrics_lookup(&a, fake_get) && request != stale);
    answer(stale, match);
    assert(!lyrics_count(&a));
    answer(request, "{\"trackName\":\"A & B\",\"artistName\":\"あ\",\"albumName\":\"one+two\","
                    "\"duration\":93,\"syncedLyrics\":\"[00:01]Wrong song\"}");
    assert(!lyrics_count(&a));
    usleep(270000);
    assert(lyrics_lookup(&a, fake_get));
    answer(request, match);
    assert(lyrics_count(&a) == 3 && lyrics_time(&a, 2) == 8);
    assert(!lyrics_edit(&a, -1, "oops") && !lyrics_edit(&a, 1, "[00:04]bad"));
    assert(!lyrics_edit(&a, 0, "Ok | bad\ntext") && !strcmp(lyrics_text(&a, 0), "Hi"));
    assert(lyrics_edit(&a, 0, "Hello | こんにちは"));
    assert(lyrics_edit(&a, 0, lyrics_text(&a, 0)));
    assert(!strcmp(lyrics_text(&a, 0), "Hello  ·  こんにちは") && !strcmp(lyrics_text(&a, 2), "Hi"));
    assert(!lyrics_retime(&a, 0, NAN) && !lyrics_retime(&a, 0, 3.1));
    assert(lyrics_retime(&a, 0, 2.2) && lyrics_time(&a, 0) == 2.2);
    assert(!lyrics_shift(&a, INT_MIN) && !lyrics_shift(&a, INT_MAX));
    assert(lyrics_shift(&a, -2200) && lyrics_time(&a, 0) == 0 && lyrics_time(&a, 1) == .8);
    assert(lyrics_shift(&a, 550) && lyrics_time(&a, 2) == 6.35);
    assert(!lyrics_lookup(&a, fake_get) && strstr(a.status, "Export"));
}
static void pump(uint64_t expected)
{
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
    assert(tag == expected && !more);
    lyrics_event(&a, tag, result);
}
static void put(const char *name, const char *s)
{
    FILE *f = fopen(name, "wx");
    assert(f && fputs(s, f) >= 0 && !fclose(f));
}
int main(void)
{
    char dir[] = "/tmp/pear-native-lyrics-XXXXXX";
    assert(mkdtemp(dir));
    char local[128], sidecar[128], bad[128], exported[128], cache[160], folder[128];
    snprintf(local, sizeof local, "%s/test.flac", dir);
    snprintf(sidecar, sizeof sidecar, "%s/test.lrc", dir);
    snprintf(bad, sizeof bad, "%s/invalid.lrc", dir);
    snprintf(exported, sizeof exported, "%s/exported.lrc", dir);
    snprintf(folder, sizeof folder, "%s/lyrics", dir);
    snprintf(cache, sizeof cache, "%s/lyrics/ebd3573f620bd222ac86aced7d289da1e724987d5d46277ebafe68ab86e44171.lrc", dir);
    assert(!mkdir(folder, 0700));
    put(sidecar, "\xef\xbb\xbf[00:10.05][0:02.5]A\r\n[00:02.500]あ\n[0:04]\n[0:60]bad\n[offset:+250]");
    put(bad, "[00:01.23]bad\xff");
    put(cache, "[offset:-250]\n[00:02.001]cached\n");
    a.ring = ring_open(false);
    assert(a.ring && ring_timeout(a.ring, 5000, 999, false));
    COPY(a.root, dir);
    assert(!lyrics_load(&a, sidecar) && !lyrics_count(&a));
    a.have_song = true;
    a.current.path = local;
    lyrics_track(&a);
    pump(LRC_READ);
    assert(lyrics_count(&a) == 3 && lyrics_current(&a) == -1);
    assert(lyrics_time(&a, 0) == 2.25 && lyrics_time(&a, 2) == 9.80);
    assert(!strcmp(lyrics_text(&a, 0), "A  ·  あ") && !*lyrics_text(&a, 1));
    a.position = 2.25;
    assert(lyrics_current(&a) == 0);
    a.position = 3.75;
    assert(lyrics_current(&a) == 1);
    assert(lyrics_load(&a, bad));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 3); // Failed imports keep the current draft.
    assert(!lyrics_load(&a, "relative.lrc") && !lyrics_save(&a, "relative.lrc"));
    assert(!lyrics_add(&a, "bad\nline") && !lyrics_add(&a, "[0:02]duplicate"));
    a.position = 1.01;
    assert(lyrics_add(&a, "First") && lyrics_count(&a) == 4);
    assert(!strcmp(lyrics_text(&a, 0), "First"));
    assert(lyrics_save(&a, exported) && !lyrics_save(&a, sidecar));
    pump(LRC_WRITE);
    assert(lyrics_save(&a, sidecar));
    pump(LRC_WRITE);
    assert(strstr(a.status, "exists"));
    assert(lyrics_load(&a, exported));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 4 && !strcmp(lyrics_text(&a, 1), "A  ·  あ"));
    assert(lyrics_load(&a, sidecar));
    a.current = (struct song){.id = "123"};
    lyrics_track(&a);
    pump(LRC_READ);
    assert(lyrics_count(&a) == 0); // Previous song completed after a track change.
    pump(LRC_READ);
    assert(lyrics_count(&a) == 1 && !strcmp(lyrics_text(&a, 0), "cached"));
    assert(lyrics_time(&a, 0) == 2.251);
    a.current = (struct song){.path = local};
    lyrics_track(&a);
    pump(LRC_READ);
    assert(lyrics_count(&a) == 3 && lyrics_time(&a, 0) == 2.25);
    assert(!lyrics_lookup(&a, fake_get));
    online();
    a.have_song = false;
    lyrics_track(&a);
    assert(!lyrics_count(&a) && !lyrics_add(&a, "No track"));
    ring_close(a.ring);
    lyrics_close(&a);
    assert(!unlink(bad) && !unlink(exported) && !unlink(sidecar) && !unlink(cache));
    assert(!rmdir(folder) && !rmdir(dir));
    puts("LRC import, translation, draft editing, export, explicit LRCLIB and stale response checks passed.");
}
