// SPDX-License-Identifier: GPL-3.0-only
// Use the real lyric store with synthetic sheets and a recording player.
#include "lyric_find.h"
#include "firefox.h"
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>

static struct app a;
static struct controls c;
static int seeks, previews;
static bool seekable = true;
void option(struct app *app, enum icon_id icon, const char *title, const char *detail, int op, int arg) {
    assert(app == &a && c.count < (int)LEN(c.items));
    struct choice *item = &c.items[c.count++];
    *item = (struct choice){.icon = icon, .op = op, .argument = arg};
    COPY(item->title, title);
    COPY(item->detail, detail);
}
void button(struct app *app, enum icon_id icon, const char *title, int op, int arg) {
    option(app, icon, title, "", op, arg);
}
bool player_seekable(const struct app *app) { return seekable && app->have_song; }
void lyrics_ui_seek(struct app *app, double seconds) {
    previews++;
    app->position = seconds;
}
void player_action(struct app *app, enum action op, double fraction) {
    seeks++;
    assert(op == SEEK && previews == seeks && app->position_ns);
    assert(fraction == app->position / app->duration);
}
bool auto_lyrics(const struct app *app) { return (void)app, false; }
bool fetch(struct app *app, const char *url, int request, unsigned version) {
    (void)app, (void)url, (void)request, (void)version;
    abort();
}
bool firefox_lyrics(struct firefox *f, const char *id, bool words, void (*done)(void *, json_t *), void *ctx) {
    (void)f, (void)id, (void)words, (void)done, (void)ctx;
    abort();
}

static void load(const char *text) {
    unsigned old = lyrics_generation(&a);
    char file[] = "find-XXXXXX.ttml", path[PATH_MAX];
    int fd = mkstemps(file, 5);
    assert(fd >= 0 && realpath(file, path));
    assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text) && !close(fd));
    assert(lyrics_load(&a, path));
    uint64_t tag;
    int res;
    bool more;
    assert(ring_next(a.ring, &tag, &res, &more, true) == 1 && tag == LRC_READ && res > 0);
    assert(!unlink(file));
    lyrics_event(&a, tag, res);
    assert(lyrics_generation(&a) && old != lyrics_generation(&a));
}
static void find(const char *query) {
    a.nhits = 1;
    a.dirty = false;
    COPY(c.input, query);
    lyric_find_fill(&a, 0);
    assert(!a.nhits && a.dirty && !c.cursor && !c.top);
    assert(c.count >= 2 && c.count <= (int)LEN(c.items));
    const struct choice *back = &c.items[c.count - 1];
    assert(back->op == OPEN && back->argument == WORDS);
}
static void blocked(int row) {
    int before = seeks;
    double at = a.position;
    assert(!lyric_find_choose(&a, row));
    assert(seeks == before && previews == before && a.position == at);
}
static void matches(void) {
    lyric_find_open(&a);
    assert(c.editing && !strcmp(c.title, "Find in lyrics") && c.items[0].op == TEXT_ONLY);
    blocked(0);
    a.have_song = true;
    a.current = (struct song){.id = "101"};
    a.duration = 90;
    find("night");
    assert(strstr(c.items[0].title, "No lyrics"));
    blocked(0);
    load("<tt itunes:timing=\"Line\"><body><div>"
         "<p begin=\"0\" end=\"1\">Morning</p>"
         "<p begin=\"2.345\" end=\"3\">Night mist</p>"
         "<p begin=\"5\" end=\"7\">星空<span ttm:role=\"x-translation\">Night sky</span>"
         "<span ttm:role=\"x-roman\">Hoshizora</span></p>"
         "<p begin=\"61.009\" end=\"63\">NIGHT mist<span ttm:role=\"x-translation\">night</span></p>"
         "<p begin=\"66\" end=\"69\">Étoile<span ttm:role=\"x-bg\">(echo)</span></p>"
         "</div></body></tt>");
    assert(lyric_find_update(&a) && c.count == 4);
    find(" \tIgHT  ");
    assert(c.count == 4 && c.items[0].argument == 1 && c.items[1].argument == 2);
    assert(!strcmp(c.items[1].title, "Night sky"));
    assert(!strcmp(c.items[1].detail, "0:05.000 · Translation · 星空"));
    assert(c.items[2].argument == 3 && !strcmp(c.items[2].detail, "1:01.009"));
    c.top = 1;
    c.cursor = 2;
    assert(lyric_find_choose(&a, c.cursor) && a.position == 61.009);
    find("night m");
    assert(c.count == 3 && lyric_find_choose(&a, 0) && a.position == 2.345);
    find("空");
    assert(!strcmp(c.items[0].title, "星空"));
    find("SHIzo");
    assert(!strcmp(c.items[0].title, "Hoshizora"));
    assert(!strcmp(c.items[0].detail, "0:05.000 · Pronunciation · 星空"));
    assert(lyric_find_choose(&a, 0) && a.position == 5);
    find("éTO");
    assert(!strcmp(c.items[0].title, "Étoile"));
    find("echo");
    assert(c.items[0].argument == 4 && strstr(c.items[0].detail, "Backing"));
    find("   ");
    blocked(0);
    find("absent");
    assert(c.items[0].op == TEXT_ONLY && strstr(c.items[0].title, "No matching"));
    blocked(0);
    find("Morn");
    assert(lyric_find_choose(&a, 0) && a.position == 0);
}
static void translations(void) {
    char *lines[] = {NULL, NULL, "Ciel nocturne"};
    find("nocturne");
    assert(c.items[0].op == TEXT_ONLY);
    a.translated = (struct translated_lyrics){.lines = lines, .count = LEN(lines),
                                             .generation = lyrics_generation(&a), .epoch = a.snapshot_epoch};
    assert(lyric_find_update(&a) && !strcmp(c.items[0].title, "Ciel nocturne"));
    assert(!strcmp(c.items[0].detail, "0:05.000 · Translation · 星空"));
    assert(lyric_find_choose(&a, 0) && a.position == 5);
    find("sky");
    assert(!strcmp(c.items[0].title, "Night sky"));
    find("ciel");
    a.snapshot_epoch++;
    blocked(0);
    find("ciel");
    assert(c.items[0].op == TEXT_ONLY);
    a.translated = (struct translated_lyrics){0};
}
static void safety(void) {
    find("night");
    blocked(-1);
    blocked(c.count);
    c.sheet = HIDDEN;
    blocked(0);
    c.sheet = LYRIC_FIND;
    seekable = false;
    blocked(0);
    assert(c.items[0].op == TEXT_ONLY && strstr(c.items[0].detail, "Can't seek"));
    seekable = true;
    a.pending = true;
    blocked(0);
    a.pending = false;
    a.duration = NAN;
    blocked(0);
    a.duration = 0;
    blocked(0);
    a.duration = 4;
    blocked(1);
    assert(c.items[0].op == LYRIC_JUMP && strstr(c.items[1].detail, "Past end"));
    a.duration = 100;
    assert(lyric_find_choose(&a, 1) && a.position == 5);
    assert(lyrics_retime(&a, 1, 2.75));
    c.paste_page = a.page;
    blocked(0);
    assert(!*c.input && c.paste_page == PAGES);
    find("night");
    a.play_count++;
    blocked(0);
    assert(!*c.input);
    find("night");
    COPY(a.current.id, "102"); // before play_count or lyrics_track catches up
    blocked(0);
    assert(!lyrics_generation(&a));
    load("<tt itunes:timing=\"None\"><body><p>Night sky</p></body></tt>");
    lyric_find_open(&a);
    find("sky");
    assert(c.items[0].op == TEXT_ONLY && strstr(c.items[0].detail, "Untimed"));
    blocked(0);
    load("[00:01.005]Night sky");
    blocked(0);
    find("sky");
    assert(c.items[0].op == LYRIC_JUMP);
    load("[00:03.123]Other sky"); // replacement with unchanged track and line count
    blocked(0);
    find("sky");
    assert(lyric_find_choose(&a, 0) && a.position == 3.123);
    a.have_song = false;
    blocked(0);
}
static void long_lyrics(void) {
    a.have_song = true;
    char text[32768];
    int n = 0;
    for (int i = 0; i < (int)LEN(c.items) + 3; i++)
        n += snprintf(text + n, sizeof text - n, "[%02d:%02d]Repeated\n", i / 60, i % 60);
    n += snprintf(text + n, sizeof text - n, "[09:00]");
    for (int i = 0; i < 60; i++) n += snprintf(text + n, sizeof text - n, "雪");
    strcpy(text + n, "Marker");
    load(text);
    a.duration = 600;
    lyric_find_open(&a);
    find("peat");
    int more = c.count - 2;
    assert(c.items[more].op == SUBMIT);
    blocked(more);
    assert(c.items[0].argument == more && c.items[c.count - 2].op == SUBMIT);
    assert(lyric_find_choose(&a, 0) && a.position == more);
    blocked(c.count - 2);
    assert(c.items[0].argument == 0);
    find("marker");
    assert(!strcmp(c.items[0].title, "…雪雪Marker"));
    load("<tt itunes:timing=\"Line\"><body><p begin=\"29.300\" end=\"31\">雪のひかりに踊る"
         "<span ttm:role=\"x-translation\">Snowlight</span></p></body></tt>");
    lyric_find_open(&a);
    find("snow");
    assert(!strcmp(c.items[0].detail, "0:29.300 · Translation · 雪のひかりに…"));
    char detail[128] = "Pronunciation";
    lyric_find_original(detail, sizeof detail, "12345e\u0301cho");
    assert(!strcmp(detail, "Pronunciation · 12345e\u0301…"));
    COPY(detail, "Translation");
    lyric_find_original(detail, sizeof detail, "هذا سطر طويل للغاية");
    assert(!strcmp(detail, "Translation")); // keep the cursive run intact
}
int main(void) {
    a.controls = &c;
    c.sheet = LYRIC_FIND;
    c.lyric_return = WORDS;
    a.native_test = a.offline = true;
    a.ring = ring_open(false);
    assert(a.ring);
    matches();
    translations();
    safety();
    long_lyrics();
    ring_close(a.ring);
    lyrics_close(&a);
    puts("Find in lyrics passed.");
}
