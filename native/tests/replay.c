// SPDX-License-Identifier: GPL-3.0-only
// Replay aggregation on made-up listening logs. Titles and names are invented.
#include "replay.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char text[1 << 16];
static size_t used;

static int32_t day(int y, int m, int d) { return replay_days(y, m, d); }
static int64_t at(int y, int m, int d, int hh, int mm, int32_t gmtoff) {
    return (int64_t)day(y, m, d) * 86400 + hh * 3600 + mm * 60 - gmtoff;
}
static struct replay_track track(const char *key, const char *title, const char *artist, const char *album,
                                 int duration) {
    struct replay_track t = {.duration = duration};
    snprintf(t.key, sizeof t.key, "%s", key);
    snprintf(t.title, sizeof t.title, "%s", title);
    snprintf(t.artist, sizeof t.artist, "%s", artist);
    snprintf(t.album, sizeof t.album, "%s", album);
    snprintf(t.art, sizeof t.art, "https://example.invalid/%s.jpg", key);
    return t;
}
static void song(const struct replay_track *t) {
    size_t n = replay_line_song(text + used, sizeof text - used, t);
    assert(n);
    used += n;
}
static void play(const char *key, int y, int m, int d, int hh, int mm, int32_t gmtoff, uint32_t heard) {
    size_t n = replay_line_play(text + used, sizeof text - used, key, at(y, m, d, hh, mm, gmtoff), gmtoff, heard);
    assert(n);
    used += n;
}
static const char *name(const struct replay_log *l, uint32_t at) { return replay_text(l, at); }

static void dates(void) {
    assert(replay_days(1970, 1, 1) == 0 && replay_days(2000, 3, 1) == 11017);
    for (int32_t d = -800; d < 80000; d += 13) {
        int y, m, dd;
        replay_date(d, &y, &m, &dd);
        assert(replay_days(y, m, dd) == d);
    }
    int y, m, d;
    replay_date(day(2024, 2, 29) + 1, &y, &m, &d);
    assert(y == 2024 && m == 3 && d == 1);
    assert(replay_weekday(day(2026, 12, 20)) == 6 && replay_weekday(day(2026, 12, 14)) == 0);
    assert(replay_weekday(0) == 3); // a Thursday
    // 23:30 in Paris is the same local day; 00:30 the next.
    assert(replay_day(at(2026, 12, 3, 23, 30, 3600), 3600) == day(2026, 12, 3));
    assert(replay_day(at(2026, 12, 4, 0, 30, 3600), 3600) == day(2026, 12, 4));
    assert(!replay_counts(19, 39) && replay_counts(20, 39));
    assert(replay_counts(30, 200) && !replay_counts(29, 200) && replay_counts(20, 40) && !replay_counts(19, 40));
}

// December 2026 so far, with November and a little of 2025 to compare.
static void build(struct replay_log *l) {
    struct replay_track a1 = track("1001", "Alpha One", "Ash", "First Light", 200),
                        a2 = track("1002", "Alpha Two", "ash", "First Light", 180),
                        b1 = track("2001", "Bravo", "Birch", "Bark", 240),
                        c1 = track("3001", "Short\tTake\n", "Cedar", "", 40),
                        local = track("/music/Home tape.flac", "Home Tape", "Ash", "Home", 100);
    used = replay_line_header(text, sizeof text, at(2026, 10, 1, 12, 0, 3600), 3600);
    replay_line_goal(text + used, sizeof text - used, at(2026, 10, 1, 12, 0, 3600), REPLAY_GOAL_DAILY, 3);
    used += strlen(text + used);
    song(&a1), song(&a2), song(&b1), song(&c1), song(&local);
    play("1001", 2025, 12, 25, 10, 0, 3600, 200);
    play("2001", 2026, 11, 2, 9, 0, 3600, 240);
    play("2001", 2026, 11, 3, 9, 0, 3600, 240);
    play("2001", 2026, 11, 4, 9, 0, 3600, 240);
    play("1001", 2026, 11, 25, 9, 0, 3600, 200);
    play("1001", 2026, 12, 1, 8, 10, 3600, 200);
    play("1002", 2026, 12, 1, 8, 14, 3600, 10); // a skip: minutes, not a play
    play("2001", 2026, 12, 2, 21, 0, 3600, 240);
    play("2001", 2026, 12, 3, 23, 30, 3600, 240);
    for (int d = 5; d <= 8; d++) play("1001", 2026, 12, d, 7, 0, 3600, 200);
    play("1002", 2026, 12, 10, 1, 0, -18000, 180); // 1 am in New York
    play("3001", 2026, 12, 19, 18, 0, 3600, 25);
    play("/music/Home tape.flac", 2026, 12, 19, 18, 2, 3600, 3); // under the minimum, still parsed
    // A damaged line, an unknown record and a cut-off final write.
    const char *noise = "P\tnot-a-time\t0\t10\t1001\nX\tsomething\nS\t\t0\t\t\t\t\nP\t1796000000\t0\t9";
    memcpy(text + used, noise, strlen(noise));
    used += strlen(noise);
    replay_log_init(l, at(2026, 12, 20, 9, 0, 3600), 3600);
    size_t lines = replay_log_parse(l, text, used);
    assert(lines == 1 + 1 + 5 + 16);
}

static void month(struct replay_log *l) {
    int32_t today = day(2026, 12, 20);
    struct replay_summary s;
    replay_summarize(l, (struct replay_period){REPLAY_MONTH, 2026, 12}, today, &s);
    assert(s.from == day(2026, 12, 1) && s.to == day(2027, 1, 1) && s.days == 20);
    assert(s.seconds == 200 + 10 + 240 + 240 + 800 + 180 + 25 + 3);
    assert(s.sessions == 11 && s.plays == 9);
    assert(s.songs == 5 && s.artists == 3 && s.albums == 3);
    assert(s.nsong == 5 && !strcmp(name(l, l->songs[s.song[0].id].title), "Alpha One") && s.song[0].plays == 5);
    assert(!strcmp(name(l, l->songs[s.song[1].id].title), "Bravo") && s.song[1].plays == 2);
    assert(!strcmp(name(l, l->songs[s.song[2].id].title), "Alpha Two") && s.song[2].seconds == 190);
    // Tabs and line breaks in labels became spaces when written.
    assert(!strcmp(name(l, l->songs[s.song[3].id].title), "Short Take "));
    // Artists rank by time, ignoring case; the artwork is their top song's.
    assert(s.nartist == 3 && !strcmp(name(l, l->artists[s.artist[0].id].name), "Ash"));
    assert(s.artist[0].seconds == 1193 && s.artist[0].plays == 6 && s.artist[0].song == s.song[0].id);
    assert(!strcmp(name(l, l->artists[s.artist[1].id].name), "Birch") && s.artist[2].seconds == 25);
    assert(s.nalbum == 3 && !strcmp(name(l, l->albums[s.album[0].id].name), "First Light"));
    assert(s.album[0].seconds == 1190 && s.album[1].seconds == 480);
    // Tuesday the 1st; 23:30 stays at 23, 1 am in New York at 1.
    assert(s.weekday[1] == 210 + 200 && s.weekday[0] == 200 && s.hour[23] == 240 && s.hour[1] == 180);
    uint64_t total = 0;
    for (int h = 0; h < 24; h++) total += s.hour[h];
    assert(total == s.seconds);
    assert(s.days_active == 9 && s.longest_streak == 4 && s.streak_end == day(2026, 12, 8));
    // November 1 to 20 against December 1 to 20.
    assert(s.previous && s.partial && s.before_from == day(2026, 11, 1) && s.before_to == day(2026, 11, 21));
    assert(s.before_seconds == 720 && s.before_plays == 3 && s.before_artists == 1);
    assert(!strcmp(name(l, l->artists[s.before_artist].name), "Birch"));
    // Three minutes a day: met on 8 of the 19 finished days.
    assert(s.goal == REPLAY_GOAL_DAILY && s.goal_minutes == 3 && s.goal_met == 8 && s.goal_slots == 19);
    assert(!s.unrecorded);

    replay_goal_set(l, REPLAY_GOAL_WEEKLY, 10);
    replay_summarize(l, (struct replay_period){REPLAY_MONTH, 2026, 12}, today, &s);
    assert(s.goal_met == 1 && s.goal_slots == 2);
    // A past month compares with the whole month before it.
    replay_summarize(l, (struct replay_period){REPLAY_MONTH, 2026, 11}, today, &s);
    assert(!s.partial && s.days == 30 && s.seconds == 920 && s.plays == 4 && s.before_seconds == 0);
    assert(s.longest_streak == 3 && s.days_active == 4);
}

static void years(struct replay_log *l) {
    int32_t today = day(2026, 12, 20);
    struct replay_summary s, all;
    replay_summarize(l, (struct replay_period){REPLAY_YEAR, 2026, 0}, today, &s);
    assert(s.days == 354 && s.partial && s.before_seconds == 0 && !s.unrecorded);
    replay_summarize(l, (struct replay_period){REPLAY_YEAR, 2025, 0}, today, &s);
    assert(s.days == 365 && !s.partial && s.seconds == 200 && s.unrecorded);
    replay_summarize(l, (struct replay_period){REPLAY_ALL, 0, 0}, today, &all);
    assert(!all.previous && all.from == day(2025, 12, 25) && all.first_day == all.from && !all.unrecorded);
    assert(all.seconds == 200 + 920 + 1698);
    int list[8];
    assert(replay_years(l, list, 8) == 2 && list[0] == 2026 && list[1] == 2025);
    assert(replay_months(l, list, 8) == 3 && list[0] == 2026 * 12 + 11 && list[2] == 2025 * 12 + 11);
    struct replay_now now;
    replay_progress(l, today, &now);
    assert(now.today_seconds == 0 && now.week_seconds == 28 && now.streak == 1);
    assert(replay_song_add(l, &(struct replay_track){.key = "2001", .title = "Bravo", .artist = "Birch",
                                                     .album = "Bark", .duration = 240}) >= 0);
    assert(replay_play_add(l, (uint32_t)replay_song_find(l, "2001"), at(2026, 12, 20, 9, 0, 3600), 3600, 300));
    replay_progress(l, today, &now);
    assert(now.today_seconds == 300 && now.week_seconds == 328 && now.streak == 2);
    replay_progress(l, today + 2, &now);
    assert(now.streak == 0 && now.week_seconds == 0);
    struct replay_period none;
    assert(!replay_earlier((struct replay_period){REPLAY_ALL, 0, 0}, &none));
    int32_t from, to;
    assert(!replay_range(l, (struct replay_period){REPLAY_MONTH, 2026, 13}, today, &from, &to));
}

static void cache(struct replay_log *l) {
    int32_t today = day(2026, 12, 20);
    struct replay_cache c = {0};
    struct replay_period p = {REPLAY_MONTH, 2026, 12};
    const struct replay_summary *s = replay_cached(l, &c, p, today);
    uint64_t seconds = s->seconds;
    for (int i = 0; i < 100; i++) assert(replay_cached(l, &c, p, today)->seconds == seconds);
    assert(c.computed == 1 && c.now.today_seconds == 300 && c.now.streak == 2);
    assert(replay_play_add(l, 0, at(2026, 12, 20, 10, 0, 3600), 3600, 100));
    assert(replay_cached(l, &c, p, today)->seconds == seconds + 100 && c.computed == 2);
    replay_cached(l, &c, (struct replay_period){REPLAY_YEAR, 2026, 0}, today);
    replay_cached(l, &c, (struct replay_period){REPLAY_YEAR, 2026, 0}, today);
    assert(c.computed == 3 && c.now.today_seconds == 400);
    replay_cached(l, &c, (struct replay_period){REPLAY_YEAR, 2026, 0}, today + 1);
    assert(c.computed == 4 && c.now.today_seconds == 0);
}

static void clock_rules(void) {
    struct replay_clock c = {0};
    struct replay_listen out;
    struct replay_track one = track("101", "One", "A", "B", 200), two = track("102", "Two", "A", "B", 100);
    int64_t unix_time = at(2026, 12, 20, 9, 0, 3600);
    assert(!replay_observe(&c, &one, 1, false, 0, 200, 1, 0, unix_time, 3600, &out));
    for (int i = 0; i <= 60; i++)
        assert(!replay_observe(&c, &one, 1, true, i, 200, 1, 1000 + i * 1000, unix_time + 1 + i, 3600, &out));
    // Frames between position updates add nothing.
    assert(!replay_observe(&c, &one, 1, true, 60, 200, 1, 61500, unix_time, 3600, &out));
    assert(c.heard > 59.9 && c.heard < 60.1);
    // A pause, then playing on: the time away never counts.
    assert(!replay_observe(&c, &one, 1, false, 60, 200, 1, 70000, unix_time, 3600, &out));
    assert(!replay_observe(&c, &one, 1, true, 60, 200, 1, 400000, unix_time, 3600, &out));
    assert(!replay_observe(&c, &one, 1, true, 61, 200, 1, 401000, unix_time, 3600, &out));
    // A seek forward is not listening.
    assert(!replay_observe(&c, &one, 1, true, 150, 200, 1, 402000, unix_time, 3600, &out));
    assert(!replay_observe(&c, &one, 1, true, 151, 200, 1, 403000, unix_time, 3600, &out));
    assert(c.heard > 61.9 && c.heard < 62.1);
    // Double speed counts song time.
    assert(!replay_observe(&c, &one, 1, true, 153, 200, 2, 404000, unix_time, 3600, &out));
    assert(c.heard > 63.9 && c.heard < 64.1);
    // The next song ends the session.
    assert(replay_observe(&c, &two, 2, false, 0, 100, 1, 405000, unix_time, 3600, &out));
    assert(!strcmp(out.track.key, "101") && out.heard == 64 && out.start == unix_time + 1 && out.gmtoff == 3600);
    // Three seconds of it is a skip and is not reported.
    for (int i = 0; i <= 3; i++)
        assert(!replay_observe(&c, &two, 2, true, i, 100, 1, 500000 + i * 1000, unix_time, 3600, &out));
    assert(!replay_observe(&c, NULL, 2, false, 0, 0, 1, 600000, unix_time, 3600, &out));
    // Repeat One: the same song again from the top is a new session.
    for (int i = 0; i <= 99; i++)
        assert(!replay_observe(&c, &two, 3, true, i, 100, 1, 700000 + i * 1000, unix_time, 3600, &out));
    assert(replay_observe(&c, &two, 3, true, .5, 100, 1, 800000, unix_time + 100, 3600, &out) && out.heard == 99);
    for (int i = 1; i <= 10; i++)
        assert(!replay_observe(&c, &two, 3, true, i, 100, 1, 800000 + i * 1000, unix_time, 3600, &out));
    assert(replay_flush(&c, &out) && out.heard >= 9 && out.heard <= 10 && out.start == unix_time + 100);
    assert(!replay_flush(&c, &out));
    two.duration = 0;
    assert(!replay_observe(&c, &two, 4, true, 0, 0, 1, 900000, unix_time, 0, &out));
    assert(!c.duration);
    assert(!replay_observe(&c, &two, 4, true, 1, 39, 1, 901000, unix_time, 0, &out));
    assert(c.track.duration == 39);
}

// Six years of made-up listening, checked for consistency and speed.
static double ms_since(struct timespec t0) {
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) * 1e-6;
}
static void large(void) {
    struct replay_log l;
    replay_log_init(&l, at(2021, 1, 1, 0, 0, 0), 0);
    enum { SONGS = 20000, PLAYS = 250000 };
    uint64_t seed = 42, heard_total = 0;
    for (int i = 0; i < SONGS; i++) {
        char key[16], title[32], artist[32], album[32];
        snprintf(key, sizeof key, "%d", 100000 + i);
        snprintf(title, sizeof title, "Song %d", i);
        snprintf(artist, sizeof artist, "Artist %d", i % 2500);
        snprintf(album, sizeof album, "Album %d", i % 6000);
        struct replay_track t = track(key, title, artist, album, 120 + i % 240);
        assert(replay_song_add(&l, &t) == i);
    }
    // Plays come with a write per line: format and read them all back.
    size_t cap = (size_t)PLAYS * 48 + (size_t)SONGS * 160, n = 0;
    char *log = malloc(cap);
    assert(log);
    for (uint32_t i = 0; i < l.nsongs; i++) {
        struct replay_track t = track(replay_text(&l, l.songs[i].key), replay_text(&l, l.songs[i].title),
                                      replay_text(&l, l.songs[i].artist_name),
                                      replay_text(&l, l.songs[i].album_name), l.songs[i].duration);
        n += replay_line_song(log + n, cap - n, &t);
    }
    int64_t t = at(2021, 1, 1, 0, 0, 0);
    for (int i = 0; i < PLAYS; i++) {
        seed = seed * 6364136223846793005u + 1442695040888963407u;
        t += 200 + (int64_t)(seed >> 33) % 1000;
        // Skewed choice: a few songs dominate, as in real listening.
        uint32_t r = (uint32_t)(seed >> 40) % SONGS, s = r % 7 ? r : r % 50;
        uint32_t heard = 3 + (uint32_t)(seed >> 20) % 300;
        int32_t gmtoff = i % 97 ? 3600 : -18000;
        char key[16];
        snprintf(key, sizeof key, "%u", 100000 + s);
        if (heard >= REPLAY_MIN_SECONDS) {
            n += replay_line_play(log + n, cap - n, key, t, gmtoff, heard);
            heard_total += heard;
        }
    }
    struct replay_log read;
    replay_log_init(&read, 0, 0);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    size_t lines = replay_log_parse(&read, log, n);
    double parse_ms = ms_since(t0);
    assert(read.nsongs == SONGS && lines == SONGS + read.nplays && read.nplays > PLAYS * 98 / 100);
    int32_t today = replay_day(t, 3600);
    int y, m, d;
    replay_date(today, &y, &m, &d);
    struct replay_summary all, year, part;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    replay_summarize(&read, (struct replay_period){REPLAY_ALL, 0, 0}, today, &all);
    double all_ms = ms_since(t0);
    assert(all.seconds == heard_total && all.songs <= SONGS && all.nsong == REPLAY_TOP);
    assert(all.song[0].plays >= all.song[1].plays && all.artist[0].seconds >= all.artist[1].seconds);
    uint64_t years_total = 0;
    uint32_t plays_total = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int first_year;
    replay_date(all.from, &first_year, &m, &d);
    for (int yy = first_year; yy <= y; yy++) {
        replay_summarize(&read, (struct replay_period){REPLAY_YEAR, yy, 0}, today, &year);
        uint64_t months = 0;
        for (int mm = 1; mm <= 12; mm++) {
            replay_summarize(&read, (struct replay_period){REPLAY_MONTH, yy, mm}, today, &part);
            months += part.seconds;
            uint64_t week = 0;
            for (int k = 0; k < 7; k++) week += part.weekday[k];
            assert(week == part.seconds && part.days_active <= part.days);
        }
        assert(months == year.seconds);
        years_total += year.seconds;
        plays_total += year.plays;
    }
    double periods_ms = ms_since(t0);
    assert(years_total == all.seconds && plays_total == all.plays);
    fprintf(stderr, "Replay: %u plays, %zu KiB log: parse %.1f ms, all time %.1f ms, %d years and months %.1f ms\n",
            read.nplays, n / 1024, parse_ms, all_ms, y - first_year + 1, periods_ms);
    // Generous bounds: a slow CI machine still passes, a rescan per frame not.
    assert(all_ms < 250 && parse_ms < 2000);
    free(log);
    replay_log_free(&read);
    replay_log_free(&l);
}

static void picture(void) {
    char dir[] = "/tmp/pear-replay-XXXXXX", path[64];
    assert(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/card.png", dir);
    uint32_t rgba[6] = {0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xffffffffu, 0xff000000u, 0xff808080u};
    assert(replay_png(path, rgba, 3, 2, false));
    assert(!replay_png(path, rgba, 3, 2, false)); // never replaces a file unasked
    assert(!replay_png("relative.png", rgba, 3, 2, false));
    assert(replay_png(path, rgba, 2, 3, true));
    FILE *f = fopen(path, "rb");
    unsigned char head[8] = {0};
    unsigned char ihdr[16];
    assert(f && fread(head, 1, 8, f) == 8 && !memcmp(head, "\x89PNG\r\n\x1a\n", 8));
    assert(fread(ihdr, 1, 16, f) == 16 && ihdr[11] == 2 && ihdr[15] == 3); // 2 x 3 now
    fclose(f);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0644);
    snprintf(path + strlen(path), sizeof path - strlen(path), ".part");
    assert(access(path, F_OK));
    path[strlen(path) - 5] = 0;
    assert(!unlink(path) && !rmdir(dir));
}

int main(void) {
    dates();
    struct replay_log l;
    build(&l);
    assert(l.goal == REPLAY_GOAL_DAILY && l.created == at(2025, 12, 25, 10, 0, 3600));
    // The cut-off line names a song nobody defined; it was never read.
    assert(l.nsongs == 5 && replay_song_find(&l, "3001") == 3);
    month(&l);
    years(&l);
    cache(&l);
    replay_log_free(&l);
    clock_rules();
    large();
    picture();
    puts("Replay tests passed");
    return 0;
}
