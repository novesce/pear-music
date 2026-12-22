// SPDX-License-Identifier: GPL-3.0-only
// Invented catalog replies. No player process or network.
#include "songinfo.h"
#include "panels.h"
#include "firefox.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct app app;
static struct controls c;
static void (*callback)(void *, json_t *);
static int reads;
static bool busy;

bool firefox_song_details(struct firefox *f, const char *id, void (*done)(void *, json_t *), void *opaque) {
    assert(f == app.ff && opaque == &app && song_id(id));
    if (busy) return false;
    callback = done;
    reads++;
    return true;
}
void option(struct app *a, enum icon_id icon, const char *title, const char *detail, int op, int arg) {
    assert(a == &app && c.count < (int)LEN(c.items));
    struct choice *o = c.items + c.count++;
    *o = (struct choice){.op = op, .argument = arg, .icon = icon};
    COPY(o->title, title);
    COPY(o->detail, detail);
}
void button(struct app *a, enum icon_id icon, const char *title, int op, int arg) {
    option(a, icon, title, "", op, arg);
}
void open_menu(struct app *a, enum sheet sheet) {
    c.sheet = sheet;
    c.hint[0] = 0;
    c.count = 0;
    songinfo_menu(a);
}
static struct choice *find(const char *title) {
    for (int i = 0; i < c.count; i++)
        if (!strcmp(c.items[i].title, title)) return &c.items[i];
    return NULL;
}
static struct choice *expect(const char *title) {
    struct choice *item = find(title);
    assert(item);
    return item;
}
int main(void) {
    struct songinfo s;
    json_t *d = json_loads(
        "{\"id\":\"11\",\"artistId\":\"33\",\"name\":\"Paper Lantern\",\"artist\":\"Night Trio\","
        "\"album\":\"Night Market\",\"tempo\":117,\"key\":{\"tonic\":\"Ab\",\"mode\":\"major\"},"
        "\"energy\":0,\"danceability\":0.752,\"acousticness\":1.1,\"released\":\"2024-06-07\","
        "\"albumRank\":{\"rank\":2,\"of\":4},\"audioTraits\":[\"atmos\",\"spatial\",\"lossless\",\"hi-res-lossless\"],"
        "\"credits\":[{\"title\":\"PERFORMING ARTISTS\",\"people\":[{},"
        "{\"name\":\"Lead Singer\",\"roles\":[\"Guitar\",1,\"Vocals\"]}]},{\"title\":\"Empty\",\"people\":[{}]}]}", 0, NULL);
    assert(d && !songinfo_parse(d, "12", &s) && !songinfo_parse(NULL, "11", &s));
    assert(songinfo_parse(d, "11", &s) && !strcmp(s.artist_id, "33"));
    assert(!strcmp(s.key, "A♭ major") && !strcmp(s.released, "7 Jun 2024"));
    assert(s.energy == 0 && s.danceability == 75 && s.acousticness == -1);
    assert(!strcmp(s.audio, "Dolby Atmos · Hi-Res Lossless"));
    assert(s.groups_n == 1 && s.people_n == 1 && !strcmp(s.groups[0].title, "Performing artists"));
    assert(!songinfo_key("H", "major", s.key, sizeof s.key));
    assert(!songinfo_date("2020-13-20", s.released, sizeof s.released));

    app.controls = &c;
    c.target = (struct song){.id = "11", .name = "Paper Lantern", .artist = "Night Trio"};
    open_menu(&app, SONG_DETAILS);
    assert(*c.hint && find("Artist") && !reads);
    app.ff = (struct firefox *)&app;
    open_menu(&app, SONG_DETAILS);
    open_menu(&app, SONG_DETAILS);
    assert(reads == 1 && !songinfo_cached("11"));
    callback(&app, d);
    assert(songinfo_cached("11") && !*c.hint);
    assert(!strcmp(expect("Tempo")->detail, "117 BPM") && !strcmp(expect("Key")->detail, "A♭ major"));
    assert(!strcmp(expect("Popularity")->detail, "#2 of 4 on the album"));
    assert(expect("Credits")->argument == SONG_CREDITS);
    assert(expect("Start station from song")->op == CREATE_STATION);
    assert(expect("Start artist station")->argument == 1);
    open_menu(&app, SONG_CREDITS);
    assert(!strcmp(expect("Lead Singer")->detail, "Guitar, Vocals") && reads == 1);
    json_decref(d);

    COPY(c.target.id, "12");
    busy = true;
    open_menu(&app, SONG_DETAILS);
    assert(find("Try again"));
    busy = false;
    open_menu(&app, SONG_DETAILS);
    COPY(c.target.id, "13");
    open_menu(&app, SONG_DETAILS);
    assert(reads == 2);
    callback(&app, NULL);
    assert(reads == 3 && !find("Try again"));
    d = json_loads("{\"id\":\"13\",\"name\":\"Dawn\",\"tempo\":9,\"albumRank\":{\"rank\":4,\"of\":2}}", 0, NULL);
    callback(&app, d);
    assert(!find("Popularity") && !find("Tempo") && !find("Credits"));
    json_decref(d);
    songinfo_forget();
    assert(!songinfo_cached("11"));
    puts("Song details, credits, cache and delayed replies passed.");
}
