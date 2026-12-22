// SPDX-License-Identifier: GPL-3.0-only
#include "deeplink.h"
#include "app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Keep networking and playback isolated while exercising the entire lookup.
static unsigned requested, plays;
bool fetch(struct app *a, const char *url, int request, unsigned version) {
    assert(request == RESUME_LOOKUP && !strcmp(a->market, "de"));
    assert(!strcmp(url, "https://itunes.apple.com/lookup?id=42&country=de"));
    requested = version;
    return true;
}
void player_resume(struct app *a, const struct song *song, unsigned seconds) {
    assert(!strcmp(song->id, "42") && !strcmp(song->name, "Track") && seconds == 28);
    a->current = *song;
    ++plays;
}
void catalog_show(struct app *a, const char *id, int how) { (void)a; (void)id; (void)how; }
void catalog_open(struct app *a, const char *route, const char *title) { (void)a; (void)route; (void)title; }
void navigate(struct app *a, enum page page) { a->page = page; }
void player_action(struct app *a, enum action act, double val) { (void)a; (void)act; (void)val; }
bool cider_request_install(struct app *a, const char *s, char *o, size_t c) {
    (void)a; (void)s; (void)o; (void)c; return true;
}
bool theme_select_name(struct app *a, const char *n) { (void)a; (void)n; return false; }
bool theme_request_install_url(struct app *a, const char *u, char *o, size_t c) {
    (void)a; (void)u; (void)o; (void)c; return true;
}

int main(void) {
    struct deeplink dl;

    assert(deeplink_parse("https://music.apple.com/us/album/midnights/1649434004?i=1649434005", &dl));
    assert(dl.kind == DL_SONG && !strcmp(dl.market, "us") && !strcmp(dl.id, "1649434005"));

    assert(deeplink_parse("https://music.apple.com/jp/album/some-album/123456789", &dl));
    assert(dl.kind == DL_ALBUM && !strcmp(dl.market, "jp") && !strcmp(dl.id, "123456789"));

    assert(deeplink_parse("https://music.apple.com/gb/artist/example/987654", &dl));
    assert(dl.kind == DL_ARTIST && !strcmp(dl.market, "gb") && !strcmp(dl.id, "987654"));

    assert(deeplink_parse("https://music.apple.com/us/playlist/favorites/pl.u-abc123", &dl));
    assert(dl.kind == DL_PLAYLIST && !strcmp(dl.id, "pl.u-abc123"));

    assert(deeplink_parse("https://music.apple.com/us/station/pear-hits/ra.978194965", &dl));
    assert(dl.kind == DL_STATION && !strcmp(dl.id, "ra.978194965"));

    assert(deeplink_parse("https://music.apple.com/us/music-video/clip/555666777", &dl));
    assert(dl.kind == DL_VIDEO && !strcmp(dl.id, "555666777"));

    assert(deeplink_parse("https://music.apple.com/us/search?term=city%20pop+vinyl", &dl));
    assert(dl.kind == DL_SEARCH && !strcmp(dl.query, "city pop vinyl"));

    assert(deeplink_parse("pear://song/42", &dl));
    assert(dl.kind == DL_SONG && !strcmp(dl.id, "42"));

    assert(deeplink_parse("cider://album/12345", &dl));
    assert(dl.kind == DL_ALBUM && !strcmp(dl.id, "12345"));

    assert(deeplink_parse("music://music.apple.com/us/song/789", &dl));
    assert(dl.kind == DL_SONG && !strcmp(dl.id, "789"));

    assert(deeplink_parse("itms://music.apple.com/us/artist/321", &dl));
    assert(dl.kind == DL_ARTIST && !strcmp(dl.id, "321"));

    assert(deeplink_parse("itmss://music.apple.com/us/playlist/pl.1234", &dl));
    assert(dl.kind == DL_PLAYLIST && !strcmp(dl.id, "pl.1234"));

    assert(deeplink_parse("itunes://search?q=ambient", &dl));
    assert(dl.kind == DL_SEARCH && !strcmp(dl.query, "ambient"));

    assert(deeplink_parse("pear://play", &dl) && dl.kind == DL_PLAY);
    assert(deeplink_parse("pear://pause", &dl) && dl.kind == DL_PAUSE);
    assert(deeplink_parse("pear://next", &dl) && dl.kind == DL_NEXT);
    assert(deeplink_parse("pear://previous", &dl) && dl.kind == DL_PREV);
    assert(deeplink_parse("pear://settings", &dl) && dl.kind == DL_SETTINGS);
    assert(deeplink_parse("pear://lyrics", &dl) && dl.kind == DL_LYRICS);

    // Custom plugin & theme protocols.
    assert(deeplink_parse("cider-plugin://music.pear.demo/plugin.js", &dl));
    assert(dl.kind == DL_PLUGIN && !strcmp(dl.id, "music.pear.demo"));
    assert(deeplink_parse("plugin://my-plugin", &dl));
    assert(dl.kind == DL_PLUGIN && !strcmp(dl.id, "my-plugin"));
    assert(deeplink_parse("cider-theme://neon-glass/theme.css", &dl));
    assert(dl.kind == DL_THEME && !strcmp(dl.id, "neon-glass"));
    assert(deeplink_parse("theme://Sumi", &dl));
    assert(dl.kind == DL_THEME && !strcmp(dl.id, "Sumi"));

    // Reject path traversal & control chars in plugin/theme URLs.
    assert(!deeplink_parse("cider-plugin://../etc/passwd", &dl));
    assert(!deeplink_parse("plugin://demo/../../secret", &dl));
    assert(!deeplink_parse("cider-theme://%2e%2e/shadow", &dl));
    assert(!deeplink_parse("theme://bad\\path", &dl));

    // Reject unsupported schemes and bad IDs.
    assert(!deeplink_parse("javascript:alert(1)", &dl));
    assert(!deeplink_parse("file:///etc/passwd", &dl));
    assert(!deeplink_parse("https://evil.example.com/us/song/123", &dl));
    assert(!deeplink_parse("pear://song/not-a-number", &dl));

    assert(deeplink_parse("pear://resume/42?at=28", &dl) && dl.kind == DL_RESUME && dl.seconds == 28);
    assert(!deeplink_parse("pear://resume/42?at=86400", &dl));
    assert(!deeplink_parse("pear://resume/0?at=2", &dl));
    assert(!deeplink_parse("pear://resume/42?at=12&at=14", &dl));
    assert(!deeplink_parse("pear://resume/42?at=-1", &dl));
    assert(!deeplink_parse("pear://resume/42?at=", &dl));
    assert(!deeplink_parse("pear://resume/ra.42?at=20", &dl));
    assert(!deeplink_parse("cider://resume/42?at=28", &dl));
    static struct app a;
    COPY(a.market, "de");
    a.ff = (struct firefox *)&a;
    const unsigned char ok[] = "{\"resultCount\":1,\"results\":[{\"trackId\":42,\"wrapperType\":\"track\","
                               "\"kind\":\"song\",\"trackName\":\"Track\",\"artistName\":\"Artist\"}]}";
    assert(deeplink_open(&a, "pear://resume/42?at=28"));
    unsigned first = requested;
    assert(deeplink_open(&a, "pear://resume/42?at=28"));
    deeplink_received(&a, first, ok, sizeof ok - 1);
    assert(!plays);
    COPY(a.resume.id, "43");
    deeplink_received(&a, requested, ok, sizeof ok - 1);
    assert(!plays);
    assert(deeplink_open(&a, "pear://resume/42?at=28"));
    deeplink_received(&a, requested, ok, sizeof ok - 1);
    deeplink_received(&a, requested, ok, sizeof ok - 1);
    assert(plays == 1);
    char out[128];
    assert(deeplink_format_apple_url(&a, "12345", false, out, sizeof out));
    assert(!strcmp(out, "https://music.apple.com/de/song/12345"));
    assert(deeplink_format_apple_url(&a, "99", true, out, sizeof out));
    assert(!strcmp(out, "https://music.apple.com/de/music-video/99"));
    assert(!deeplink_format_apple_url(&a, "abc", false, out, sizeof out));

    puts("deeplink: ok");
    return 0;
}
