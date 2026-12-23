// SPDX-License-Identifier: GPL-3.0-only
#include "lyrics.h"
#include "firefox.h"
#include "lyric_language.h"
#include "lyric_timeline.h"
#include "controls.h"
#include <assert.h>
#include <dirent.h>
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
bool firefox_lyrics(struct firefox *f, const char *id, bool words, void (*done)(void *, json_t *), void *opaque) {
    (void)f, (void)id, (void)words, (void)done, (void)opaque;
    return false;
}
static struct app a;
// The timeline uses the real lyric store and a deterministic player.
static struct controls controls;
bool player_seekable(const struct app *app) { return app->have_song; }
void lyrics_ui_seek(struct app *app, double seconds) { app->position = seconds; }
void player_action(struct app *app, enum action op, double value)
{
    if (op == PLAY) app->playing = !app->playing;
    else assert(op == SEEK && fabs(value * app->duration - app->position) < .001);
}
void open_menu(struct app *app, enum sheet sheet) { app->controls->sheet = sheet; }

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
// The system locale picks the language of Apple's translations.
static void language_tags(void)
{
    static const struct { const char *all, *lang, *list, *tag; } cases[] = {
        {"", "pt_BR.UTF-8", "", "pt-BR"},     {"", "de_DE@euro", "", "de-DE"},
        {"ja_JP.UTF-8", "fr_FR.UTF-8", "", "ja-JP"}, {"", "C.UTF-8", "fr", "en"},
        {"", "POSIX", "", "en"},              {"", "", "", "en"},
        {"", "es_419.UTF-8", "", "es-419"},   {"", "en_GB.UTF-8", "th:en", "th"},
        {"", "fil_PH", "", "fil-PH"},         {"", "en_US'x", "", "en"},
        {"", "x", "", "en"},                  {"", "sr_RS@latin", "", "sr-RS"},
        {"", "zh_TW.Big5", "zh_TW", "zh-TW"}, {"", "ko_kr", "", "en"}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        setenv("LC_ALL", cases[i].all, 1);
        unsetenv("LC_MESSAGES");
        setenv("LANG", cases[i].lang, 1);
        setenv("LANGUAGE", cases[i].list, 1);
        char tag[LYRIC_LANGUAGE];
        lyric_language(tag);
        if (strcmp(tag, cases[i].tag)) fprintf(stderr, "case %zu: %s\n", i, tag);
        assert(!strcmp(tag, cases[i].tag));
    }
    unsetenv("LANGUAGE");
    unsetenv("LANG");
    setenv("LC_ALL", "C", 1);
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
// Word timing from Apple-style TTML and enhanced LRC. The text is made up.
static void word_timing(const char *dir)
{
    char ttml[160], lrc[160];
    snprintf(ttml, sizeof ttml, "%s/words.ttml", dir);
    snprintf(lrc, sizeof lrc, "%s/words.lrc", dir);
    put(ttml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Word\">"
              "<head><metadata><iTunesMetadata><songwriters><songwriter>Ada Pear</songwriter>"
              "<songwriter>Bo Quince</songwriter></songwriters></iTunesMetadata></metadata></head>"
              "<body><div><p begin=\"1.5\" end=\"3.2\" ttm:agent=\"v1\">"
              "<span begin=\"1.5\" end=\"1.9\">Pa</span><span begin=\"1.9\" end=\"2.2\">per</span> "
              "<span begin=\"2.2\" end=\"3.2\">lan&amp;terns</span>"
              "<span ttm:role=\"x-bg\"><span begin=\"2.4\" end=\"2.8\">(drift</span> "
              "<span begin=\"2.8\" end=\"3.1\">on)</span></span></p>"
              "<p begin=\"0:04.000\" end=\"0:05.000\" ttm:agent=\"v2\"><span begin=\"4\" end=\"5\">Glow</span></p>"
              "</div></body></tt>");
    put(lrc, "[00:01.00]<00:01.00>Soft <00:01.40>blue <00:02.00>hum<00:02.60>\n[00:03.00]Plain line\n");
    assert(lyrics_load(&a, ttml));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 2 && lyrics_time(&a, 0) == 1.5 && lyrics_end(&a, 0) == 3.2);
    assert(!strcmp(lyrics_text(&a, 0), "Paper lan&terns") && !strcmp(lyrics_background(&a, 0), "drift on"));
    const struct lyric_word *w;
    assert(lyrics_words(&a, 0, false, &w) == 3);
    assert(w[0].ms == 1500 && w[0].at == 0 && w[0].len == 2 && !w[0].space);
    assert(w[1].at == 2 && w[1].len == 3 && w[1].space && w[2].at == 6 && w[2].len == 9 && w[2].end == 3200);
    assert(lyrics_words(&a, 0, true, &w) == 2 && w[0].at == 0 && w[0].len == 5 && w[0].space && w[1].at == 6 && w[1].len == 2);
    assert(!lyrics_opposite(&a, 0) && lyrics_opposite(&a, 1));
    assert(strstr(lyrics_credit(&a), "Written by Ada Pear, Bo Quince"));
    assert(lyrics_ripple(&a, 0, 2) && lyrics_end(&a, 0) == 3.7 && lyrics_time(&a, 1) == 4.5);
    assert(lyrics_words(&a, 0, true, &w) == 2 && w[0].ms == 2900 && w[1].end == 3600);
    assert(!unlink(ttml));
    put(ttml, "<tt itunes:timing='Word'><body><div><p begin='3' end='5'>"
              "<span begin='2.9'>One</span> <span begin='4.1'>more</span>"
              "</p></div></body></tt>");
    assert(lyrics_load(&a, ttml));
    pump(LRC_READ);
    assert(lyrics_words(&a, 0, false, &w) == 2);
    assert(lyrics_time(&a, 0) == 2.9 && w[0].end == 4100 && w[1].end == 5000);
    assert(lyrics_load(&a, lrc));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 2 && !strcmp(lyrics_text(&a, 0), "Soft blue hum"));
    assert(lyrics_words(&a, 0, false, &w) == 3 && w[2].at == 10 && w[2].end == 2600 && w[0].space);
    assert(lyrics_words(&a, 1, false, &w) == 0 && lyrics_end(&a, 1) < 0);
    assert(!unlink(ttml) && !unlink(lrc));

    // Duet agent inheritance from <div>/<body> and v2-first OppositeAligned ordering.
    char dttml[160];
    snprintf(dttml, sizeof dttml, "%s/duet.ttml", dir);
    put(dttml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Word\">"
               "<body ttm:agent=\"v1\">"
               "<div ttm:agent=\"v2\"><p begin=\"1.0\" end=\"2.0\"><span begin=\"1.0\" end=\"2.0\">Guest first</span>"
               "<span ttm:role=\"x-bg\"><span begin=\"1.4\" end=\"1.9\">(Hm-hm)</span></span></p></div>"
               "<div><p begin=\"2.2\" end=\"3.2\"><span begin=\"2.2\" end=\"3.2\">Lead reply</span></p>"
               "<p begin=\"3.4\" end=\"4.4\" ttm:agent=\"v2000\"><span begin=\"3.4\" end=\"4.4\">Duet alt</span></p>"
               "<p begin=\"4.6\" end=\"5.6\" ttm:agent=\"v1000\"><span begin=\"4.6\" end=\"5.6\">Together</span></p>"
               "</div></body></tt>");
    assert(lyrics_load(&a, dttml));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 4);
    assert(lyrics_opposite(&a, 0) && !strcmp(lyrics_background(&a, 0), "Hm-hm"));
    assert(!lyrics_opposite(&a, 1) && lyrics_opposite(&a, 2) && !lyrics_opposite(&a, 3));
    assert(!unlink(dttml));

    // Inline trailing parenthesized background vocals without x-bg (e.g. Weathergirl).
    char bttml[160];
    snprintf(bttml, sizeof bttml, "%s/inline_bg.ttml", dir);
    put(bttml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Word\">"
               "<body><div><p begin=\"38.929\" end=\"46.036\" ttm:agent=\"v1\">"
               "<span begin=\"38.929\" end=\"39.096\">I'll</span> <span begin=\"39.096\" end=\"39.495\">stay</span> "
               "<span begin=\"42.640\" end=\"44.059\">week</span><span begin=\"44.059\" end=\"45.475\">day</span> "
               "<span begin=\"45.475\" end=\"45.675\">(come</span> <span begin=\"45.675\" end=\"46.016\">what</span> "
               "<span begin=\"46.016\" end=\"46.036\">may)</span></p></div></body></tt>");
    assert(lyrics_load(&a, bttml));
    pump(LRC_READ);
    assert(!*lyrics_background(&a, 0) && lyrics_words(&a, 0, false, &w) == 7);
    a.controls = &controls;
    controls.view.cider_parens_bg = true;
    assert(lyrics_load(&a, bttml));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 1);
    assert(!strcmp(lyrics_text(&a, 0), "I'll stay weekday"));
    assert(!strcmp(lyrics_background(&a, 0), "Come what may"));
    assert(lyrics_words(&a, 0, false, &w) == 4 && !w[3].space);
    assert(lyrics_words(&a, 0, true, &w) == 3 && w[0].ms == 45475 && w[0].at == 0 && w[0].len == 4 &&
           w[2].at == 10 && w[2].len == 3);
    controls.view.cider_parens_bg = false;
    a.controls = NULL;
    assert(!unlink(bttml));

    // A parenthesis without word timing belongs to the original line.
    // Neither the number of words nor a long hold should move its end.
    put(bttml, "<tt itunes:timing=\"Line\"><body><div>"
               "<p begin=\"9.180\" end=\"21.950\">Two words (an echo)</p>"
               "<p begin=\"21.950\" end=\"23.650\">Next</p></div></body></tt>");
    assert(lyrics_load(&a, bttml));
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_LINE && lyrics_count(&a) == 2);
    assert(!strcmp(lyrics_text(&a, 0), "Two words (an echo)") && !*lyrics_background(&a, 0));
    assert(lyrics_words(&a, 0, false, &w) == 0);
    assert(lyrics_end(&a, 0) == 21.950 && lyrics_time(&a, 1) == lyrics_end(&a, 0));
    assert(!unlink(bttml));

    // Offline C11 auto-romanization (Korean 1:1 Revised Romanization, Japanese Kana, Cyrillic, Greek)
    // without overwriting Apple <transliterations>.
    char attml[160];
    snprintf(attml, sizeof attml, "%s/autorom.ttml", dir);
    put(attml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Word\">"
               "<body><div>"
               "<p begin=\"1.0\" end=\"3.0\"><span begin=\"1.0\" end=\"2.0\">사랑해</span> "
               "<span begin=\"2.0\" end=\"2.5\">같이</span> <span begin=\"2.5\" end=\"3.0\">먹는</span></p>"
               "<p begin=\"3.5\" end=\"5.5\"><span begin=\"3.5\" end=\"4.5\">ありがとう</span> "
               "<span begin=\"4.5\" end=\"5.0\">しゃしん</span> <span begin=\"5.0\" end=\"5.5\">コーヒー</span></p>"
               "<p begin=\"6.0\" end=\"7.5\"><span begin=\"6.0\" end=\"7.5\">Привет щедрый</span></p>"
               "<p begin=\"8.0\" end=\"9.5\"><span begin=\"8.0\" end=\"9.5\">Καλημέρα</span></p>"
               "</div></body></tt>");
    assert(lyrics_load(&a, attml));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 4);
    assert(!strcmp(lyrics_romanized(&a, 0, false), "saranghae gachi meongneun"));
    assert(lyrics_romanized_words(&a, 0, false, &w) == 3 && w[0].ms == 1000 && w[0].at == 0 && w[0].len == 9 &&
           w[1].at == 10 && w[1].len == 5 && w[2].at == 16 && w[2].len == 9);
    assert(!strcmp(lyrics_romanized(&a, 1, false), "arigatou shashin koohii"));
    assert(!strcmp(lyrics_romanized(&a, 2, false), "Privet shchedryy"));
    assert(!strcmp(lyrics_romanized(&a, 3, false), "Kalimera"));
    assert(lyrics_retime(&a, 0, .75));
    assert(lyrics_romanized_words(&a, 0, false, &w) == 3 && w[0].ms == 750 && w[2].end == 2750);
    assert(lyrics_edit(&a, 1, "しゃしん") && !strcmp(lyrics_romanized(&a, 1, false), "shashin"));
    assert(!unlink(attml));

    // TTML <transliterations>, <translations>, inline x-roman/x-translation, and itunes:timing modes.
    char rttml[160];
    snprintf(rttml, sizeof rttml, "%s/roman.ttml", dir);
    put(rttml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Word\">"
               "<head><metadata><iTunesMetadata>"
               "<transliterations><transliteration><text for=\"L1\">"
               "<span begin=\"0.5\" end=\"1.0\">Ko</span><span begin=\"1.0\" end=\"1.5\">ko</span>"
               "</text></transliteration></transliterations>"
               "<translations><translation><text for=\"L1\">Here</text></translation></translations>"
               "</iTunesMetadata></metadata></head>"
               "<body><div>"
               "<p begin=\"0.5\" end=\"1.5\" itunes:key=\"L1\">"
               "<span begin=\"0.5\" end=\"1.0\">こ</span><span begin=\"1.0\" end=\"1.5\">こ</span></p>"
               "<p begin=\"2.0\" end=\"3.0\">"
               "<span begin=\"2.0\" end=\"3.0\">世界</span>"
               "<span ttm:role=\"x-roman\">sekai</span>"
               "<span ttm:role=\"x-translation\">world</span></p>"
               "</div></body></tt>");
    assert(lyrics_load(&a, rttml));
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_SYLLABLE);
    assert(!strcmp(lyrics_romanized(&a, 0, false), "Koko"));
    assert(lyrics_romanized_words(&a, 0, false, &w) == 2 && w[0].ms == 500 && w[1].ms == 1000);
    assert(!strcmp(lyrics_translation(&a, 0), "Here"));
    assert(!strcmp(lyrics_romanized(&a, 1, false), "sekai"));
    assert(!strcmp(lyrics_translation(&a, 1), "world"));
    assert(!unlink(rttml));

    put(rttml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Line\">"
               "<body><div><p begin=\"1.0\" end=\"2.0\">Line one</p></div></body></tt>");
    assert(lyrics_load(&a, rttml));
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_LINE);
    assert(!unlink(rttml));
}
static bool fake_lp_get(struct app *app, const char *url, int kind, unsigned version)
{
    assert(app == &a && kind == LRC_LOOKUP && version > request);
    assert(!strcmp(url, "https://lyricsplus.binimum.org/v1/ttml/get?title=Weathergirl"
                        "&artist=FLAVOR%20FOLEY&album=Weathergirl%20-%20Single&duration=259"));
    request = version;
    return true;
}
// Apple's localized TTML, shaped as /syllable-lyrics answers with
// extend=ttmlLocalizations: a translation and a timed transliteration per
// line key in the head. The words are made up.
static void apple_localizations(const char *dir)
{
    char path[160], plain[160];
    snprintf(path, sizeof path, "%s/localized.ttml", dir);
    snprintf(plain, sizeof plain, "%s/unlocalized.ttml", dir);
    static const char ns[] = "xmlns=\"http://www.w3.org/ns/ttml\"";
    char doc[4096];
    snprintf(doc, sizeof doc,
             "<tt %s xmlns:itunes=\"http://music.apple.com/lyric-ttml-internal\" itunes:timing=\"Word\" xml:lang=\"ko\">"
             "<head><metadata><ttm:agent type=\"person\" xml:id=\"v1\"/>"
             "<iTunesMetadata xmlns=\"http://music.apple.com/lyric-ttml-internal\" leadingSilence=\"0.5\">"
             "<translations><translation type=\"subtitle\" xml:lang=\"en-US\">"
             "<text for=\"L1\">Paper boats</text><text for=\"L2\">Drift &amp; spin</text></translation></translations>"
             "<songwriters><songwriter>Ida Plum</songwriter></songwriters>"
             "<transliterations><transliteration xml:lang=\"ko-Latn\">"
             "<text for=\"L1\"><span begin=\"1.0\" end=\"1.4\" %s>jong</span><span begin=\"1.4\" end=\"2.0\" %s>ibae</span></text>"
             "<text for=\"L2\"><span begin=\"3\" end=\"4\" %s>bing</span></text>"
             "</transliteration></transliterations></iTunesMetadata></metadata></head>"
             "<body><div>"
             "<p begin=\"1.0\" end=\"2.0\" itunes:key=\"L1\" ttm:agent=\"v1\"><span begin=\"1.0\" end=\"1.4\">qa</span>"
             "<span begin=\"1.4\" end=\"2.0\">ze</span></p>"
             "<p begin=\"3\" end=\"4\" itunes:key=\"L2\" ttm:agent=\"v1\"><span begin=\"3\" end=\"4\">vo</span></p>"
             "<p begin=\"5\" end=\"6\" itunes:key=\"L3\" ttm:agent=\"v1\"><span begin=\"5\" end=\"6\">lu</span></p>"
             "</div></body></tt>",
             ns, ns, ns, ns);
    put(path, doc);
    assert(lyrics_load(&a, path));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 3 && lyrics_mode(&a) == LYRIC_SYLLABLE);
    assert(!strcmp(lyrics_text(&a, 0), "qaze") && !strcmp(lyrics_translation(&a, 0), "Paper boats"));
    assert(!strcmp(lyrics_translation(&a, 1), "Drift & spin") && !*lyrics_translation(&a, 2));
    const struct lyric_word *w;
    assert(!strcmp(lyrics_romanized(&a, 0, false), "jongibae"));
    assert(lyrics_romanized_words(&a, 0, false, &w) == 2 && w[0].ms == 1000 && w[1].ms == 1400 && w[1].end == 2000);
    assert(!strcmp(lyrics_romanized(&a, 1, false), "bing") && !*lyrics_romanized(&a, 2, false));
    assert(strstr(lyrics_credit(&a), "Ida Plum"));
    // Editing a line keeps the other lines' translations and transliterations.
    assert(lyrics_edit(&a, 2, "lu la"));
    assert(!strcmp(lyrics_translation(&a, 0), "Paper boats") && !strcmp(lyrics_translation(&a, 1), "Drift & spin"));
    assert(!strcmp(lyrics_romanized(&a, 0, false), "jongibae") && !strcmp(lyrics_romanized(&a, 1, false), "bing"));
    assert(lyrics_romanized_words(&a, 0, false, &w) == 2 && w[0].ms == 1000);
    assert(lyrics_edit(&a, 0, "qa ze"));
    assert(!*lyrics_translation(&a, 0) && !*lyrics_romanized(&a, 0, false));
    assert(!strcmp(lyrics_translation(&a, 1), "Drift & spin") && !strcmp(lyrics_text(&a, 2), "lu la"));
    // Without localizations, as the line route answers, nothing extra shows.
    put(plain, "<tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Line\"><head><metadata><iTunesMetadata>"
               "<translations/></iTunesMetadata></metadata></head><body><div>"
               "<p begin=\"1\" end=\"2\" itunes:key=\"L1\">qaze</p></div></body></tt>");
    assert(lyrics_load(&a, plain));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 1 && !*lyrics_translation(&a, 0) && !*lyrics_romanized(&a, 0, false));
    assert(!unlink(path) && !unlink(plain));
}
static void timeline(const char *dir)
{
    char source[160], saved[160];
    snprintf(source, sizeof source, "%s/timeline.ttml", dir);
    snprintf(saved, sizeof saved, "%s/timeline.lrc", dir);
    put(source, "<tt itunes:timing=\"Word\"><body><div>"
                "<p begin=\"1\" end=\"2\"><span begin=\"1\" end=\"2\">Moss</span>"
                "<span ttm:role=\"x-roman\"><span begin=\"1\" end=\"2\" ttm:role=\"x-roman\">mos</span></span>"
                "<span ttm:role=\"x-translation\">Foam</span></p>"
                "<p begin=\"5\" end=\"6\">Slate</p><p begin=\"8\" end=\"9\">Quartz</p></div></body></tt>");
    assert(lyrics_load(&a, source));
    pump(LRC_READ);
    a.controls = &controls;
    a.duration = 20;
    a.position = 2;
    lyric_timeline_open(&a);
    struct lyric_timeline *t = lyric_timeline();
    t->strip_w = 1000;
    lyric_timeline_press(&a, 0, 50);
    lyric_timeline_move(&a, 102);
    assert(t->drag_to == 2 && lyrics_time(&a, 0) == 1); // preview snaps to playhead
    lyric_timeline_release(&a, true);
    const struct lyric_word *w;
    assert(lyrics_time(&a, 0) == 2 && lyrics_end(&a, 0) == 3);
    assert(lyrics_words(&a, 0, false, &w) == 1 && w[0].ms == 2000 && w[0].end == 3000);
    assert(lyrics_romanized_words(&a, 0, false, &w) == 1 && w[0].ms == 2000 && w[0].end == 3000);
    assert(!strcmp(lyrics_translation(&a, 0), "Foam"));
    lyric_timeline_press(&a, 1, 250);
    lyric_timeline_move(&a, 900);
    assert(t->drag_to == 7.95);
    lyric_timeline_move(&a, 0);
    assert(t->drag_to == 2.05);
    assert(lyric_timeline_key(&a, XKB_KEY_Escape, 0));
    lyric_timeline_release(&a, true);
    assert(lyrics_time(&a, 1) == 5);
    assert(lyric_timeline_key(&a, XKB_KEY_Right, 2) && lyrics_time(&a, 1) == 5.01);
    assert(lyric_timeline_key(&a, XKB_KEY_t, 0) && t->tapping && t->next == 1);
    assert(lyric_timeline_key(&a, XKB_KEY_space, 0) && a.playing && t->next == 1);
    a.position = 1;
    assert(!lyric_timeline_tap(&a) && t->next == 1); // cannot cross earlier line
    a.position = 5.25;
    assert(lyric_timeline_key(&a, XKB_KEY_space, 0) && t->next == 2);
    assert(lyrics_time(&a, 1) == 5.25 && lyrics_time(&a, 2) == 8);
    assert(lyric_timeline_key(&a, XKB_KEY_BackSpace, 0) && t->next == 1 && a.position == 2.25);
    a.position_ns = 0;
    a.position = 8.25;
    lyric_timeline_tool(&a, TIMELINE_TO_PLAYHEAD);
    assert(lyrics_time(&a, 1) == 8.25 && lyrics_time(&a, 2) == 11 && t->next == 2);
    a.position = 10;
    assert(lyric_timeline_tap(&a) && !t->tapping);
    assert(lyric_timeline_key(&a, XKB_KEY_s, 1) && controls.sheet == LYRIC_SAVE);
    assert(!lyrics_save(&a, source) && lyrics_save(&a, saved));
    pump(LRC_WRITE);
    assert(lyrics_load(&a, saved));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 3 && lyrics_time(&a, 1) == 8.25 && lyrics_time(&a, 2) == 10);
    assert(lyrics_words(&a, 0, false, &w) == 1 && w[0].ms == 2000 && w[0].end == 3000);
    lyric_timeline_press(&a, 0, 100);
    lyric_timeline_move(&a, 200);
    ++a.play_count;
    lyric_timeline_release(&a, true);
    assert(lyrics_time(&a, 0) == 2);

    assert(!unlink(source));
    put(source, "<tt itunes:timing=\"None\"><body><p>Pin</p><p>Dot</p></body></tt>");
    assert(lyrics_load(&a, source));
    pump(LRC_READ);
    lyric_timeline_open(&a);
    lyric_timeline_tool(&a, TIMELINE_TAP);
    assert(t->tapping && lyrics_time(&a, 0) < 0 && lyrics_mode(&a) == LYRIC_STATIC);
    a.position = 4;
    assert(lyric_timeline_tap(&a) && lyrics_time(&a, 0) == 4 && lyrics_time(&a, 1) == 12);
    a.position = 6;
    assert(lyric_timeline_tap(&a) && lyrics_time(&a, 1) == 6 && !t->tapping);
    assert(!unlink(source) && !unlink(saved));
    a.playing = false;
    a.controls = NULL;
}

static void lyricsplus_upgrade(const char *dir)
{
    char line_ttml[160], folder[160];
    snprintf(line_ttml, sizeof line_ttml, "%s/line.ttml", dir);
    snprintf(folder, sizeof folder, "%s/lyrics", dir);
    put(line_ttml, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\" itunes:timing=\"Line\">"
                   "<body><div><p begin=\"00:06.035\" end=\"00:09.855\">That morning, just me</p></div></body></tt>");

    a.have_song = true;
    a.offline = false;
    a.guest = false;
    a.current = (struct song){.name = "Weathergirl", .artist = "FLAVOR FOLEY",
                              .album = "Weathergirl - Single", .id = "1878491870"};
    a.duration = 259;
    lyrics_track(&a);
    assert(lyrics_load(&a, line_ttml));
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_LINE && lyrics_count(&a) == 1);

    // 1. Stale version reply is discarded.
    assert(lyrics_lookup_syllables(&a, fake_lp_get));
    unsigned stale = request;
    const char *word_ttml =
        "{\"processingTime\":{\"selectedSongMetadata\":{"
        "\"title\":\"Weathergirl\",\"artist\":\"FLAVOR FOLEY\","
        "\"album\":\"CARDIAC CONTREPOINT\",\"duration\":258.949}},"
        "\"ttml\":\"<?xml version=\\\"1.0\\\"?><tt xmlns=\\\"http://www.w3.org/ns/ttml\\\" itunes:timing=\\\"Word\\\">"
        "<head><metadata><iTunesMetadata><songwriters><songwriter>Vane Lily</songwriter></songwriters>"
        "</iTunesMetadata></metadata></head>"
        "<body><div><p begin=\\\"00:06.035\\\" end=\\\"00:06.795\\\" ttm:agent=\\\"v1\\\">"
        "<span begin=\\\"00:06.035\\\" end=\\\"00:06.283\\\">That</span> "
        "<span begin=\\\"00:06.283\\\" end=\\\"00:06.615\\\">morn</span>"
        "<span begin=\\\"00:06.615\\\" end=\\\"00:06.795\\\">ing,</span>"
        "</p></div></body></tt>\"}";
    answer(stale - 1, word_ttml);
    assert(lyrics_mode(&a) == LYRIC_LINE);

    // 2. Reject duration mismatch (> 5s off).
    answer(request, "{\"processingTime\":{\"selectedSongMetadata\":{"
                    "\"title\":\"Weathergirl\",\"artist\":\"FLAVOR FOLEY\",\"duration\":246}},"
                    "\"ttml\":\"<?xml version=\\\"1.0\\\"?><tt xmlns=\\\"http://www.w3.org/ns/ttml\\\" itunes:timing=\\\"Word\\\">"
                    "<body><div><p begin=\\\"1.0\\\" end=\\\"2.0\\\"><span begin=\\\"1.0\\\" end=\\\"2.0\\\">Wrong</span></p></div></body></tt>\"}");
    assert(lyrics_mode(&a) == LYRIC_LINE);

    // 3. Reject artist mismatch.
    assert(lyrics_lookup_syllables(&a, fake_lp_get));
    answer(request, "{\"processingTime\":{\"selectedSongMetadata\":{"
                    "\"title\":\"Weathergirl\",\"artist\":\"Jam!e\",\"duration\":259}},"
                    "\"ttml\":\"<?xml version=\\\"1.0\\\"?><tt xmlns=\\\"http://www.w3.org/ns/ttml\\\" itunes:timing=\\\"Word\\\">"
                    "<body><div><p begin=\\\"1.0\\\" end=\\\"2.0\\\"><span begin=\\\"1.0\\\" end=\\\"2.0\\\">Wrong</span></p></div></body></tt>\"}");
    assert(lyrics_mode(&a) == LYRIC_LINE);

    // 4. Do not downgrade LYRIC_LINE -> LYRIC_STATIC.
    assert(lyrics_lookup_syllables(&a, fake_lp_get));
    answer(request, "{\"processingTime\":{\"selectedSongMetadata\":{"
                    "\"title\":\"Weathergirl\",\"artist\":\"FLAVOR FOLEY\",\"duration\":259}},"
                    "\"ttml\":\"<?xml version=\\\"1.0\\\"?><tt xmlns=\\\"http://www.w3.org/ns/ttml\\\" itunes:timing=\\\"None\\\">"
                    "<body><div><p>Untimed line</p></div></body></tt>\"}");
    assert(lyrics_mode(&a) == LYRIC_LINE && strcmp(lyrics_text(&a, 0), "Untimed line"));

    // 5. Upgrade LYRIC_LINE -> LYRIC_SYLLABLE even with different album name, and persist .ttml copy.
    assert(lyrics_lookup_syllables(&a, fake_lp_get));
    answer(request, word_ttml);
    assert(lyrics_mode(&a) == LYRIC_SYLLABLE && lyrics_count(&a) == 1);
    assert(!strcmp(lyrics_text(&a, 0), "That morning,"));
    const struct lyric_word *w = NULL;
    assert(lyrics_words(&a, 0, false, &w) == 3);
    assert(w[0].space && !w[1].space && !w[2].space);
    assert(strstr(lyrics_credit(&a), "Lyrics from LyricsPlus"));
    assert(strstr(lyrics_credit(&a), "Written by Vane Lily"));

    // Verify upgraded .ttml copy was written and remove it for clean teardown.
    bool saw_ttml = false;
    DIR *dp = opendir(folder);
    assert(dp);
    for (struct dirent *e; (e = readdir(dp));) {
        size_t n = strlen(e->d_name);
        if (n > 5 && !strcmp(e->d_name + n - 5, ".ttml")) {
            char path[PATH_MAX];
            snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
            FILE *f = fopen(path, "r");
            assert(f);
            char buf[512] = {0};
            size_t got = fread(buf, 1, sizeof buf - 1, f);
            assert(got > 0 && strstr(buf, "itunes:timing=\"Word\""));
            assert(!fclose(f) && !unlink(path));
            saw_ttml = true;
        }
    }
    assert(!closedir(dp) && saw_ttml);
    assert(!unlink(line_ttml));
}
// Four made-up lines, one each four seconds from 1 s, timed word by word
// from shift ms after each line, as a LyricsPlus TTML.
static const char *const harbor[][5] = {
    {"Paper", "lanterns", "drift", NULL},
    {"over", "the", "quiet", "harbor", NULL},
    {"counting", "every", "light", NULL},
    {"until", "the", "morning", NULL},
};
static void harbor_ttml(char *out, size_t cap, int shift, bool marker)
{
    size_t n = (size_t)snprintf(out, cap, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\"%s"
                                          " itunes:timing=\"Word\"><body><div>",
                                marker ? " xmlns:lyricsplus=\"urn:test:lyricsplus\"" : "");
    for (int i = 0; i < 4; ++i) {
        int ms = 1000 + 4000 * i + shift, end = ms;
        for (int j = 0; harbor[i][j]; ++j) end += 400;
        n += (size_t)snprintf(out + n, cap - n, "<p begin=\"%d.%03d\" end=\"%d.%03d\">", ms / 1000, ms % 1000,
                              end / 1000, end % 1000);
        for (int j = 0; harbor[i][j]; ++j, ms += 400)
            n += (size_t)snprintf(out + n, cap - n, "%s<span begin=\"%d.%03d\" end=\"%d.%03d\">%s</span>",
                                  j ? " " : "", ms / 1000, ms % 1000, (ms + 400) / 1000, (ms + 400) % 1000,
                                  harbor[i][j]);
        n += (size_t)snprintf(out + n, cap - n, "</p>");
    }
    snprintf(out + n, cap - n, "</div></body></tt>");
}
static char *harbor_reply(int shift)
{
    char ttml[4096];
    harbor_ttml(ttml, sizeof ttml, shift, false);
    json_t *r = json_pack("{s:{s:{s:s,s:s,s:f}},s:s}", "processingTime", "selectedSongMetadata", "title",
                          "Harbor Lights", "artist", "Invented Band", "duration", 60.0, "ttml", ttml);
    char *out = json_dumps(r, 0);
    json_decref(r);
    assert(out);
    return out;
}
static bool any_lp_get(struct app *app, const char *url, int kind, unsigned version)
{
    assert(app == &a && kind == LRC_LOOKUP && version > request);
    assert(!strncmp(url, "https://lyricsplus.binimum.org/v1/ttml/get?", 43));
    request = version;
    return true;
}
// LyricsPlus words that start far from the lines they would replace are
// refused. Words in time replace them and are kept apart from Apple's copy,
// and a LyricsPlus copy once kept as Apple's is dropped.
static void lyricsplus_check(const char *dir)
{
    char lines[160], lp_copy[256], apple_copy[256], unlocalized[256], body[1024], legacy[4096];
    snprintf(lines, sizeof lines, "%s/harbor.ttml", dir);
    snprintf(lp_copy, sizeof lp_copy, "%s/lyrics/18c4419eec42d8a96f647782349cdf2e3c4191f1d3a6fc2d2e71405ce341a64a.ttml", dir);
    // Apple's copy is kept per song and language ("apple/1900000001/en").
    snprintf(apple_copy, sizeof apple_copy, "%s/lyrics/782719bf9ea3c3c745ab35c03072d4fc89ee64b08a1c8063324e78a9887d8d20.ttml", dir);
    snprintf(unlocalized, sizeof unlocalized, "%s/lyrics/2a7018bf8f09d8f654e51884d24ba32d726fecaa9304c1fee47c5ad4895926c0.ttml", dir);
    size_t n = (size_t)snprintf(body, sizeof body, "<?xml version=\"1.0\"?><tt xmlns=\"http://www.w3.org/ns/ttml\""
                                                   " itunes:timing=\"Line\"><body><div>");
    for (int i = 0; i < 4; ++i) {
        n += (size_t)snprintf(body + n, sizeof body - n, "<p begin=\"%d.000\" end=\"%d.500\">", 1 + 4 * i, 3 + 4 * i);
        for (int j = 0; harbor[i][j]; ++j) n += (size_t)snprintf(body + n, sizeof body - n, "%s%s", j ? " " : "", harbor[i][j]);
        n += (size_t)snprintf(body + n, sizeof body - n, "</p>");
    }
    snprintf(body + n, sizeof body - n, "</div></body></tt>");
    put(lines, body);
    const struct song song = {.name = "Harbor Lights", .artist = "Invented Band",
                              .album = "Harbor Lights - Single", .id = "1900000001"};
    a.have_song = true;
    a.current = song;
    a.duration = 60;
    // Offline, a localized copy wins. An older build's copy is the fallback.
    a.offline = true;
    put(unlocalized, "<tt><body><p begin=\"1\"><span begin=\"1\" end=\"2\">Old copy</span></p></body></tt>");
    put(apple_copy, "<tt><body><p begin=\"1\">Localized</p></body></tt>");
    lyrics_track(&a);
    pump(LRC_READ);
    assert(!strcmp(lyrics_text(&a, 0), "Localized"));
    assert(!unlink(apple_copy));
    lyrics_reload(&a);
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_SYLLABLE && !strcmp(lyrics_text(&a, 0), "Old copy"));
    assert(!unlink(unlocalized));
    a.offline = false;
    assert(lyrics_load(&a, lines));
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_LINE && lyrics_count(&a) == 4);

    char *late = harbor_reply(8000), *close = harbor_reply(250);
    assert(lyrics_lookup_syllables(&a, any_lp_get));
    answer(request, late);
    assert(lyrics_mode(&a) == LYRIC_LINE && lyrics_time(&a, 1) == 5);
    assert(strstr(a.status, "does not match"));
    assert(access(lp_copy, F_OK) && access(apple_copy, F_OK));

    assert(lyrics_lookup_syllables(&a, any_lp_get));
    answer(request, close);
    assert(lyrics_mode(&a) == LYRIC_SYLLABLE && lyrics_count(&a) == 4);
    assert(!access(lp_copy, F_OK) && access(apple_copy, F_OK));
    free(late);
    free(close);

    // The kept LyricsPlus copy comes back, credited to LyricsPlus.
    a.current = (struct song){.id = "1900000002"};
    lyrics_track(&a);
    assert(!lyrics_count(&a));
    a.current = song;
    lyrics_track(&a);
    pump(LRC_READ);
    assert(lyrics_mode(&a) == LYRIC_SYLLABLE && strstr(lyrics_credit(&a), "Lyrics from LyricsPlus"));

    // An unchecked LyricsPlus copy kept as Apple's is removed, not shown.
    assert(!unlink(lp_copy));
    harbor_ttml(legacy, sizeof legacy, 8000, true);
    put(apple_copy, legacy);
    a.current = (struct song){.id = "1900000002"};
    lyrics_track(&a);
    a.current = song;
    lyrics_track(&a);
    pump(LRC_READ);
    assert(!lyrics_count(&a) && access(apple_copy, F_OK));
    assert(!unlink(lines));
}
struct mock_lrclib_state {
    int calls;
    char prefix[64];
    char target[65];
    char received_token[128];
    char received_body[4096];
};

static bool mock_lrclib_post(const char *url, const char *publish_token, const char *json_body,
                             char *resp_buf, size_t resp_cap, int *http_status, void *ctx)
{
    struct mock_lrclib_state *st = ctx;
    st->calls++;
    if (strstr(url, "/api/request-challenge")) {
        assert(!publish_token);
        snprintf(resp_buf, resp_cap, "{\"prefix\":\"%s\",\"target\":\"%s\"}", st->prefix, st->target);
        *http_status = 200;
        return true;
    }
    if (strstr(url, "/api/publish")) {
        assert(publish_token && *publish_token);
        COPY(st->received_token, publish_token);
        COPY(st->received_body, json_body ? json_body : "");
        // Verify the solved PoW token matches prefix:nonce and passes SHA-256 target check.
        const char *colon = strchr(publish_token, ':');
        assert(colon && (size_t)(colon - publish_token) == strlen(st->prefix) &&
               !strncmp(publish_token, st->prefix, strlen(st->prefix)));
        uint64_t nonce = strtoull(colon + 1, NULL, 10);
        assert(lyrics_lrclib_verify_token(st->prefix, st->target, nonce));
        snprintf(resp_buf, resp_cap, "{\"ok\":true}");
        *http_status = 201;
        return true;
    }
    *http_status = 404;
    return false;
}

static void community_lyrics_tests(const char *dir)
{
    // 1. LRCLIB PoW solver & verification (fast 1-byte leading zero target: 00ff...)
    const char *prefix = "pear-test-prefix";
    const char *target = "00ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
    uint64_t nonce = 0;
    char token[128] = {0};
    assert(lyrics_lrclib_solve_challenge(prefix, target, 100000, &nonce, token, sizeof token));
    assert(lyrics_lrclib_verify_token(prefix, target, nonce));
    assert(strstr(token, "pear-test-prefix:"));
    assert(!lyrics_lrclib_solve_challenge("", target, 100, &nonce, token, sizeof token));
    assert(!lyrics_lrclib_solve_challenge(prefix, "badhex", 100, &nonce, token, sizeof token));

    // Load a clean timed draft for publish + variation store tests.
    char sample_lrc[160];
    snprintf(sample_lrc, sizeof sample_lrc, "%s/community.lrc", dir);
    put(sample_lrc, "[00:01.00]First line\n[00:05.50]Second line\n");
    a.have_song = true;
    a.offline = false;
    a.guest = false;
    a.current = (struct song){.id = "99001", .name = "Starlight", .artist = "Pear Band", .album = "Orbit"};
    a.duration = 185.0;
    lyrics_track(&a);
    assert(lyrics_load(&a, sample_lrc));
    pump(LRC_READ);
    assert(lyrics_count(&a) == 2);

    // 2. LRCLIB publish flow requires explicit user confirmation
    struct mock_lrclib_state mock = {.calls = 0};
    COPY(mock.prefix, prefix);
    COPY(mock.target, target);
    char err[160] = {0};
    assert(!lyrics_lrclib_publish_with_transport(&a, "https://lrclib.example", false,
                                                 mock_lrclib_post, &mock, err, sizeof err));
    assert(mock.calls == 0 && strstr(err, "confirmation"));
    assert(lyrics_lrclib_publish_with_transport(&a, "https://lrclib.example", true,
                                                mock_lrclib_post, &mock, err, sizeof err));
    assert(mock.calls == 2 && strstr(mock.received_body, "\"trackName\":\"Starlight\"") &&
           strstr(mock.received_body, "[00:01.00] First line"));

    // 3. Variation store create / list / suggestion submit / accept / reject / apply
    char vid[33] = {0};
    assert(lyrics_variation_create(&a, "Community JP/EN", "en", "translation", "alice", vid));
    assert(strlen(vid) == 32);
    struct lyric_variation vars[8];
    assert(lyrics_variation_list(&a, vars, 8) == 1 && !strcmp(vars[0].id, vid) &&
           vars[0].line_count == 2);

    char sid_acc[33] = {0}, sid_rej[33] = {0};
    assert(lyrics_suggestion_submit(&a, vid, 0, 1250, "First line (fixed)", "bob", "fix timing",
                                    sid_acc));
    assert(lyrics_suggestion_submit(&a, vid, 1, 5600, "Bad edit", "mallory", "nope", sid_rej));
    struct lyric_suggestion sugs[8];
    assert(lyrics_suggestion_list(&a, vid, sugs, 8) == 2);
    assert(sugs[0].status == LYRIC_SUG_PENDING && sugs[1].status == LYRIC_SUG_PENDING);

    assert(lyrics_suggestion_accept(&a, sid_acc));
    assert(!lyrics_suggestion_accept(&a, sid_acc)); // cannot double-accept
    assert(lyrics_suggestion_reject(&a, sid_rej));
    assert(lyrics_suggestion_list(&a, vid, sugs, 8) == 2);
    assert(sugs[0].status == LYRIC_SUG_ACCEPTED && sugs[1].status == LYRIC_SUG_REJECTED);

    // Apply variation as local override and verify accepted edit took effect (and rejected did not)
    assert(lyrics_variation_apply(&a, vid));
    assert(lyrics_count(&a) == 2);
    assert(!strcmp(lyrics_text(&a, 0), "First line (fixed)") && fabs(lyrics_time(&a, 0) - 1.25) < 1e-6);
    assert(!strcmp(lyrics_text(&a, 1), "Second line"));

    // 4. Bundle export (.json, .lrc, .ttml) and import back into store
    char exp_json[160], exp_lrc[160], exp_ttml[160];
    snprintf(exp_json, sizeof exp_json, "%s/bundle.json", dir);
    snprintf(exp_lrc, sizeof exp_lrc, "%s/bundle.lrc", dir);
    snprintf(exp_ttml, sizeof exp_ttml, "%s/bundle.ttml", dir);
    assert(lyrics_bundle_export(&a, vid, "json", exp_json));
    assert(lyrics_bundle_export(&a, vid, "lrc", exp_lrc));
    assert(lyrics_bundle_export(&a, vid, "ttml", exp_ttml));

    char imp_json_id[33] = {0}, imp_ttml_id[33] = {0};
    assert(lyrics_bundle_import(&a, exp_json, imp_json_id) && strlen(imp_json_id) == 32);
    assert(lyrics_bundle_import(&a, exp_ttml, imp_ttml_id) && strlen(imp_ttml_id) == 32);
    assert(lyrics_variation_list(&a, vars, 8) == 3);
    assert(lyrics_variation_delete(&a, imp_ttml_id) && lyrics_variation_list(&a, vars, 8) == 2);

    // Clean up temporary files and lyrics-community store dir
    char comm_dir[PATH_MAX], comm_key[65], comm_file[PATH_MAX];
    assert(lyrics_community_track_key(&a.current, comm_key));
    snprintf(comm_dir, sizeof comm_dir, "%s/lyrics-community", dir);
    snprintf(comm_file, sizeof comm_file, "%s/%s.json", comm_dir, comm_key);
    assert(!unlink(comm_file) && !rmdir(comm_dir));
    assert(!unlink(sample_lrc) && !unlink(exp_json) && !unlink(exp_lrc) && !unlink(exp_ttml));
}

int main(void)
{
    setenv("LC_ALL", "C", 1); // kept Apple copies are named for English
    language_tags();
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
    word_timing(dir);
    apple_localizations(dir);
    timeline(dir);
    lyricsplus_upgrade(dir);
    lyricsplus_check(dir);
    community_lyrics_tests(dir);
    a.have_song = false;
    lyrics_track(&a);
    assert(!lyrics_count(&a) && !lyrics_add(&a, "No track"));
    ring_close(a.ring);
    lyrics_close(&a);
    assert(!unlink(bad) && !unlink(exported) && !unlink(sidecar) && !unlink(cache));
    assert(!rmdir(folder) && !rmdir(dir));
    puts("LRC import, translation, draft editing, export, explicit LRCLIB and stale response checks passed.");
}
