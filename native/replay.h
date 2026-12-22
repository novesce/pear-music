// SPDX-License-Identifier: GPL-3.0-only
// Replay: listening stats from Pear's own play log on this computer. Nothing
// here talks to a network. The log is append-only text in the data folder.
#ifndef PEAR_REPLAY_H
#define PEAR_REPLAY_H
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A session shorter than MIN_SECONDS is a skip and is not written. A session
// counts as a play after PLAY_SECONDS, or half of a shorter song.
enum { REPLAY_TOP = 5, REPLAY_MIN_SECONDS = 5, REPLAY_PLAY_SECONDS = 30 };
enum replay_kind { REPLAY_MONTH, REPLAY_YEAR, REPLAY_ALL };
enum replay_goal { REPLAY_GOAL_OFF, REPLAY_GOAL_DAILY, REPLAY_GOAL_WEEKLY };

// What is playing: an Apple ID or an absolute local path, and its labels.
struct replay_track {
    char key[PATH_MAX], title[240], artist[192], album[192], art[768];
    int duration;
};
struct replay_song {
    uint32_t key, title, artist_name, album_name, art; // offsets into the pool
    uint32_t artist, album; // interned ids, or UINT32_MAX without a name
    int duration;
};
struct replay_play {
    int64_t start; // unix seconds when listening began
    int32_t gmtoff; // the local offset from UTC then, so hours stay local
    uint32_t heard; // seconds actually listened, without pauses and seeks
    uint32_t song;
};
// An artist or an album, with the first song that named it.
struct replay_name {
    uint32_t name, artist, song;
};
struct replay_slot {
    uint32_t index, hash; // index + 1, 0 is empty
};
struct replay_table {
    struct replay_slot *slots;
    uint32_t cap, used;
};
struct replay_log {
    char *pool;
    size_t pool_used, pool_cap;
    struct replay_song *songs;
    struct replay_play *plays;
    struct replay_name *artists, *albums;
    uint32_t nsongs, songs_cap, nplays, plays_cap, nartists, artists_cap, nalbums, albums_cap;
    struct replay_table song_keys, artist_keys, album_keys;
    int64_t created; // when this computer started keeping the log
    int32_t created_gmtoff;
    int goal, goal_minutes;
    uint64_t revision; // changes with every play or goal
    // Aggregation counters, one per song, artist or album, reused.
    uint32_t *count_plays;
    uint64_t *count_seconds;
    uint32_t *best, counters_cap;
};

struct replay_period {
    int kind, year, month; // month 1 to 12
};
struct replay_rank {
    uint32_t id, song; // the song gives the artwork
    uint32_t plays;
    uint64_t seconds;
};
struct replay_summary {
    struct replay_period period;
    int32_t from, to, today, first_day; // days since 1970-01-01, local; to is exclusive
    uint64_t seconds;
    uint32_t plays, sessions, songs, artists, albums;
    uint64_t weekday[7], hour[24]; // seconds; Monday first, local hours
    uint32_t days, days_active, longest_streak; // days elapsed in the period so far
    int32_t streak_end;
    struct replay_rank song[REPLAY_TOP], artist[REPLAY_TOP], album[REPLAY_TOP];
    int nsong, nartist, nalbum;
    // The period before, over as many days as this one has had so far.
    bool previous, partial;
    struct replay_period before;
    int32_t before_from, before_to;
    uint64_t before_seconds;
    uint32_t before_plays, before_artists;
    int64_t before_artist; // top artist then, or -1
    // Goal progress: days (daily) or weeks (weekly) met, of those counted.
    int goal, goal_minutes;
    uint32_t goal_met, goal_slots;
    bool unrecorded; // the period starts before the log began
};
struct replay_now {
    uint64_t today_seconds, week_seconds;
    uint32_t streak;
};
struct replay_cache {
    struct replay_period period;
    int32_t today;
    uint64_t revision;
    bool valid;
    unsigned computed; // how often it was recomputed, for tests
    struct replay_summary summary;
    struct replay_now now;
};

// The listening clock follows one session: a song from start to the next
// song, a restart or a flush. Pauses, seeks and suspends never count.
struct replay_clock {
    struct replay_track track;
    unsigned play;
    int64_t start, last;
    int32_t gmtoff;
    double heard, position, duration;
    bool active, advancing;
};
struct replay_listen {
    struct replay_track track;
    int64_t start;
    int32_t gmtoff;
    uint32_t heard;
};

void replay_log_init(struct replay_log *, int64_t created, int32_t gmtoff);
void replay_log_free(struct replay_log *);
// Read a whole log. Unknown and damaged lines are skipped, so a crash in the
// middle of a write loses at most that line. Returns the lines used.
size_t replay_log_parse(struct replay_log *, const char *data, size_t n);
int64_t replay_song_add(struct replay_log *, const struct replay_track *);
int64_t replay_song_find(const struct replay_log *, const char *key);
bool replay_play_add(struct replay_log *, uint32_t song, int64_t start, int32_t gmtoff, uint32_t heard);
void replay_goal_set(struct replay_log *, int goal, int minutes);
static inline const char *replay_text(const struct replay_log *l, uint32_t at) { return l->pool + at; }

// Lines to append. Each returns its length, or 0 if it does not fit.
size_t replay_line_header(char *out, size_t cap, int64_t created, int32_t gmtoff);
size_t replay_line_song(char *out, size_t cap, const struct replay_track *);
size_t replay_line_play(char *out, size_t cap, const char *key, int64_t start, int32_t gmtoff, uint32_t heard);
size_t replay_line_goal(char *out, size_t cap, int64_t when, int goal, int minutes);

int32_t replay_day(int64_t unix_time, int32_t gmtoff);
int32_t replay_days(int year, int month, int day);
void replay_date(int32_t day, int *year, int *month, int *mday);
int replay_weekday(int32_t day); // 0 is Monday
bool replay_counts(uint32_t heard, int duration);
bool replay_range(const struct replay_log *, struct replay_period, int32_t today, int32_t *from, int32_t *to);
bool replay_earlier(struct replay_period, struct replay_period *before);

void replay_summarize(struct replay_log *, struct replay_period, int32_t today, struct replay_summary *);
// Aggregate once per period, day and log revision; drawing reads the cache.
const struct replay_summary *replay_cached(struct replay_log *, struct replay_cache *, struct replay_period,
                                           int32_t today);
void replay_progress(const struct replay_log *, int32_t today, struct replay_now *);
// Months and years with plays, newest first. Months are year * 12 + month - 1.
int replay_months(const struct replay_log *, int *out, int cap);
int replay_years(const struct replay_log *, int *out, int cap);

// now is NULL while nothing plays. True when a session ended into *done.
bool replay_observe(struct replay_clock *, const struct replay_track *now, unsigned play, bool playing,
                    double position, double duration, double speed, int64_t tick_ms, int64_t unix_time,
                    int32_t gmtoff, struct replay_listen *done);
bool replay_flush(struct replay_clock *, struct replay_listen *done);

// An opaque RGBA picture to a PNG file, mode 0644. A file already there stays
// unless `replace`, which a file chooser asks only after the user agreed.
bool replay_png(const char *path, const uint32_t *rgba, unsigned width, unsigned height, bool replace);
#endif
