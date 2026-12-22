// SPDX-License-Identifier: GPL-3.0-only
// The play log, the listening clock and the aggregation behind Replay. No
// app state, no drawing and no network: tests drive it with made-up logs.
//
// The log is tab-separated text, one record per line, appended as plays end:
//   #pear-replay 1 <created> <gmtoff>     when this computer began the log
//   S <key> <seconds> <title> <artist> <album> <artwork URL>
//   P <start> <gmtoff> <heard> <key>      one listening session
//   G <when> <0 off|1 daily|2 weekly> <minutes>
// A later S line for the same key updates its labels; the last G line wins.
#include "replay.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

enum { LINE = 8192, NONE = UINT32_MAX };
// Plays from before 2000 or after 2100 are damage, not history.
static const int64_t EARLIEST = 946684800, LATEST = 4102444800;

static bool reserve(void **items, uint32_t *cap, uint32_t want, size_t size) {
    if (want <= *cap) return true;
    uint32_t next = *cap ? *cap : 64;
    while (next < want) {
        if (next > UINT32_MAX / 2) return false;
        next *= 2;
    }
    void *grown = realloc(*items, (size_t)next * size);
    if (!grown) return false;
    *items = grown;
    *cap = next;
    return true;
}
static uint32_t intern(struct replay_log *l, const char *s, size_t n) {
    if (!n) return 0;
    if (l->pool_used + n + 1 > l->pool_cap) {
        size_t next = l->pool_cap ? l->pool_cap : 4096;
        while (next < l->pool_used + n + 1) next *= 2;
        if (next > UINT32_MAX) return 0;
        char *grown = realloc(l->pool, next);
        if (!grown) return 0;
        l->pool = grown;
        l->pool_cap = next;
    }
    uint32_t at = (uint32_t)l->pool_used;
    memcpy(l->pool + at, s, n);
    l->pool[at + n] = 0;
    l->pool_used += n + 1;
    return at;
}
void replay_log_init(struct replay_log *l, int64_t created, int32_t gmtoff) {
    *l = (struct replay_log){.created = created, .created_gmtoff = gmtoff};
    l->pool = calloc(1, 4096);
    if (l->pool) {
        l->pool_cap = 4096;
        l->pool_used = 1; // offset 0 is the empty string
    }
}
void replay_log_free(struct replay_log *l) {
    free(l->pool);
    free(l->songs);
    free(l->plays);
    free(l->artists);
    free(l->albums);
    free(l->song_keys.slots);
    free(l->artist_keys.slots);
    free(l->album_keys.slots);
    free(l->count_plays);
    free(l->count_seconds);
    free(l->best);
    *l = (struct replay_log){0};
}

// FNV-1a. Artists and albums match without regard to ASCII case.
static uint32_t hash(uint32_t h, const char *s, bool fold) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned c = *p;
        if (fold && c >= 'A' && c <= 'Z') c += 32;
        h = (h ^ c) * 16777619u;
    }
    return h;
}
enum table { SONGS, ARTISTS, ALBUMS };
static bool same(const struct replay_log *l, enum table t, uint32_t i, const char *a, const char *b) {
    if (t == SONGS) return !strcmp(replay_text(l, l->songs[i].key), a);
    const struct replay_name *n = t == ARTISTS ? l->artists + i : l->albums + i;
    return !strcasecmp(replay_text(l, n->name), a) && (t == ARTISTS || !strcasecmp(replay_text(l, n->artist), b));
}
static struct replay_table *table(struct replay_log *l, enum table t) {
    return t == SONGS ? &l->song_keys : t == ARTISTS ? &l->artist_keys : &l->album_keys;
}
static uint32_t key_hash(enum table t, const char *a, const char *b) {
    uint32_t h = hash(2166136261u, a, t != SONGS);
    return t == ALBUMS ? hash((h ^ 0x1f) * 16777619u, b, true) : h;
}
static int64_t lookup(const struct replay_log *l, enum table t, const char *a, const char *b) {
    const struct replay_table *tab = t == SONGS ? &l->song_keys : t == ARTISTS ? &l->artist_keys : &l->album_keys;
    if (!tab->cap) return -1;
    uint32_t h = key_hash(t, a, b);
    for (uint32_t i = h & (tab->cap - 1);; i = (i + 1) & (tab->cap - 1)) {
        const struct replay_slot *s = tab->slots + i;
        if (!s->index) return -1;
        if (s->hash == h && same(l, t, s->index - 1, a, b)) return s->index - 1;
    }
}
static bool insert(struct replay_log *l, enum table t, uint32_t index, uint32_t h) {
    struct replay_table *tab = table(l, t);
    if ((tab->used + 1) * 4 >= tab->cap * 3) {
        uint32_t cap = tab->cap ? tab->cap * 2 : 256;
        struct replay_slot *slots = calloc(cap, sizeof *slots);
        if (!slots) return false;
        for (uint32_t i = 0; i < tab->cap; i++) {
            struct replay_slot s = tab->slots[i];
            if (!s.index) continue;
            uint32_t j = s.hash & (cap - 1);
            while (slots[j].index) j = (j + 1) & (cap - 1);
            slots[j] = s;
        }
        free(tab->slots);
        tab->slots = slots;
        tab->cap = cap;
    }
    uint32_t j = h & (tab->cap - 1);
    while (tab->slots[j].index) j = (j + 1) & (tab->cap - 1);
    tab->slots[j] = (struct replay_slot){index + 1, h};
    tab->used++;
    return true;
}
// An artist, or an album of an artist, by name. NONE without a name.
static uint32_t name_id(struct replay_log *l, enum table t, const char *name, const char *artist, uint32_t song) {
    if (!*name) return NONE;
    int64_t found = lookup(l, t, name, artist);
    if (found >= 0) return (uint32_t)found;
    struct replay_name **items = t == ARTISTS ? &l->artists : &l->albums;
    uint32_t *n = t == ARTISTS ? &l->nartists : &l->nalbums, *cap = t == ARTISTS ? &l->artists_cap : &l->albums_cap;
    if (!reserve((void **)items, cap, *n + 1, sizeof **items)) return NONE;
    uint32_t at = intern(l, name, strlen(name)), by = t == ALBUMS ? intern(l, artist, strlen(artist)) : 0;
    if (!at || !insert(l, t, *n, key_hash(t, name, artist))) return NONE;
    (*items)[*n] = (struct replay_name){at, by, song};
    return (*n)++;
}
int64_t replay_song_find(const struct replay_log *l, const char *key) { return lookup(l, SONGS, key, ""); }
int64_t replay_song_add(struct replay_log *l, const struct replay_track *t) {
    if (!*t->key || !l->pool) return -1;
    int64_t found = replay_song_find(l, t->key);
    uint32_t i;
    if (found >= 0)
        i = (uint32_t)found;
    else {
        if (!reserve((void **)&l->songs, &l->songs_cap, l->nsongs + 1, sizeof *l->songs)) return -1;
        i = l->nsongs;
        uint32_t key = intern(l, t->key, strlen(t->key));
        if (!key || !insert(l, SONGS, i, key_hash(SONGS, t->key, ""))) return -1;
        l->songs[i] = (struct replay_song){.key = key, .artist = NONE, .album = NONE};
        l->nsongs++;
    }
    struct replay_song *s = l->songs + i;
    // Unchanged labels keep their strings; a log full of repeats stays small.
    if (strcmp(replay_text(l, s->title), t->title)) s->title = intern(l, t->title, strlen(t->title));
    if (strcmp(replay_text(l, s->artist_name), t->artist))
        s->artist_name = intern(l, t->artist, strlen(t->artist));
    if (strcmp(replay_text(l, s->album_name), t->album)) s->album_name = intern(l, t->album, strlen(t->album));
    if (strcmp(replay_text(l, s->art), t->art)) s->art = intern(l, t->art, strlen(t->art));
    if (t->duration > 0) s->duration = t->duration;
    s->artist = name_id(l, ARTISTS, t->artist, "", i);
    s->album = name_id(l, ALBUMS, t->album, t->artist, i);
    l->revision++;
    return i;
}
static bool valid_play(int64_t start, int32_t gmtoff, uint32_t heard) {
    return start >= EARLIEST && start <= LATEST && gmtoff >= -50400 && gmtoff <= 50400 && heard &&
           heard <= 86400;
}
bool replay_play_add(struct replay_log *l, uint32_t song, int64_t start, int32_t gmtoff, uint32_t heard) {
    if (song >= l->nsongs || !valid_play(start, gmtoff, heard) ||
        !reserve((void **)&l->plays, &l->plays_cap, l->nplays + 1, sizeof *l->plays))
        return false;
    // Plays arrive in order; a clock change can put one a little earlier.
    uint32_t at = l->nplays;
    while (at && l->plays[at - 1].start > start) at--;
    memmove(l->plays + at + 1, l->plays + at, (size_t)(l->nplays - at) * sizeof *l->plays);
    l->plays[at] = (struct replay_play){start, gmtoff, heard, song};
    l->nplays++;
    if (start < l->created || !l->created) {
        l->created = start;
        l->created_gmtoff = gmtoff;
    }
    l->revision++;
    return true;
}
void replay_goal_set(struct replay_log *l, int goal, int minutes) {
    if (goal < REPLAY_GOAL_OFF || goal > REPLAY_GOAL_WEEKLY || minutes < 0 || minutes > 10080) return;
    l->goal = minutes ? goal : REPLAY_GOAL_OFF;
    l->goal_minutes = l->goal ? minutes : 0;
    l->revision++;
}

static bool number(const char *s, int64_t low, int64_t high, int64_t *out) {
    if (!*s || strlen(s) > 19) return false;
    char *end;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    if (errno || *end || v < low || v > high) return false;
    *out = v;
    return true;
}
static int split(char *line, char **fields, int max) {
    int n = 0;
    for (char *p = line; n < max;) {
        fields[n++] = p;
        p = strchr(p, '\t');
        if (!p) break;
        *p++ = 0;
    }
    return n;
}
// Copy a label, cut at a whole character if it is too long.
static void label(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)src[n] & 0xc0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}
static bool parse_line(struct replay_log *l, char *line) {
    char *f[8];
    int n = split(line, f, 8);
    int64_t a, b, c;
    if (!strcmp(f[0], "#pear-replay")) {
        if (n < 4 || strcmp(f[1], "1") || !number(f[2], EARLIEST, LATEST, &a) || !number(f[3], -50400, 50400, &b))
            return false;
        if (!l->nplays || a < l->created) {
            l->created = a;
            l->created_gmtoff = (int32_t)b;
        }
        return true;
    }
    if (!strcmp(f[0], "S") && n == 7) {
        struct replay_track t = {0};
        if (!*f[1] || strlen(f[1]) >= sizeof t.key || !number(f[2], 0, 604800, &a)) return false;
        memcpy(t.key, f[1], strlen(f[1]) + 1);
        label(t.title, sizeof t.title, f[3]);
        label(t.artist, sizeof t.artist, f[4]);
        label(t.album, sizeof t.album, f[5]);
        label(t.art, sizeof t.art, f[6]);
        t.duration = (int)a;
        return replay_song_add(l, &t) >= 0;
    }
    if (!strcmp(f[0], "P") && n == 5) {
        if (!number(f[1], EARLIEST, LATEST, &a) || !number(f[2], -50400, 50400, &b) ||
            !number(f[3], 1, 86400, &c) || !*f[4] || strlen(f[4]) >= PATH_MAX)
            return false;
        int64_t song = replay_song_find(l, f[4]);
        if (song < 0) {
            // The labels were lost: keep the time, which still counts.
            struct replay_track t = {0};
            memcpy(t.key, f[4], strlen(f[4]) + 1);
            song = replay_song_add(l, &t);
        }
        return song >= 0 && replay_play_add(l, (uint32_t)song, a, (int32_t)b, (uint32_t)c);
    }
    if (!strcmp(f[0], "G") && n == 4) {
        if (!number(f[1], EARLIEST, LATEST, &a) || !number(f[2], 0, 2, &b) || !number(f[3], 0, 10080, &c))
            return false;
        replay_goal_set(l, (int)b, (int)c);
        return true;
    }
    return false;
}
size_t replay_log_parse(struct replay_log *l, const char *data, size_t n) {
    char line[LINE];
    size_t used = 0;
    for (size_t at = 0; at < n;) {
        const char *end = memchr(data + at, '\n', n - at);
        // An unfinished last line is the write a crash cut short.
        if (!end) break;
        size_t len = (size_t)(end - (data + at));
        if (len && len < sizeof line && !memchr(data + at, 0, len)) {
            memcpy(line, data + at, len);
            line[len] = 0;
            used += parse_line(l, line);
        }
        at += len + 1;
    }
    return used;
}

// Labels lose tabs and control characters and are cut at a character.
static bool put(char **p, char *end, const char *s, size_t limit, bool tab) {
    size_t n = strnlen(s, limit);
    while (n && n < strlen(s) && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    if ((size_t)(end - *p) < n + 2) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        *(*p)++ = c < 32 || c == 127 ? ' ' : (char)c;
    }
    *(*p)++ = tab ? '\t' : '\n';
    return true;
}
size_t replay_line_header(char *out, size_t cap, int64_t created, int32_t gmtoff) {
    int n = snprintf(out, cap, "#pear-replay\t1\t%lld\t%d\n", (long long)created, (int)gmtoff);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
size_t replay_line_song(char *out, size_t cap, const struct replay_track *t) {
    if (!*t->key || strpbrk(t->key, "\t\n")) return 0;
    int n = snprintf(out, cap, "S\t");
    if (n <= 0 || (size_t)n >= cap) return 0;
    char *p = out + n, *end = out + cap;
    char seconds[16];
    snprintf(seconds, sizeof seconds, "%d", t->duration > 0 && t->duration <= 604800 ? t->duration : 0);
    if (!put(&p, end, t->key, sizeof t->key - 1, true) || !put(&p, end, seconds, 15, true) ||
        !put(&p, end, t->title, sizeof t->title - 1, true) || !put(&p, end, t->artist, sizeof t->artist - 1, true) ||
        !put(&p, end, t->album, sizeof t->album - 1, true) || !put(&p, end, t->art, sizeof t->art - 1, false))
        return 0;
    return (size_t)(p - out);
}
size_t replay_line_play(char *out, size_t cap, const char *key, int64_t start, int32_t gmtoff, uint32_t heard) {
    if (!*key || strpbrk(key, "\t\n") || !valid_play(start, gmtoff, heard)) return 0;
    int n = snprintf(out, cap, "P\t%lld\t%d\t%u\t%s\n", (long long)start, (int)gmtoff, heard, key);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
size_t replay_line_goal(char *out, size_t cap, int64_t when, int goal, int minutes) {
    int n = snprintf(out, cap, "G\t%lld\t%d\t%d\n", (long long)when, goal, minutes);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

// Civil dates from day numbers (Howard Hinnant's public domain algorithms).
static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0); }
int32_t replay_day(int64_t unix_time, int32_t gmtoff) { return (int32_t)floor_div(unix_time + gmtoff, 86400); }
int32_t replay_days(int y, int m, int d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
}
void replay_date(int32_t z, int *y, int *m, int *d) {
    z += 719468;
    int era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)yoe + era * 400 + (*m <= 2);
}
int replay_weekday(int32_t day) { return (int)(((int64_t)day + 3) % 7 + 7) % 7; }
bool replay_counts(uint32_t heard, int duration) {
    uint32_t need = REPLAY_PLAY_SECONDS;
    if (duration > 0 && duration < 2 * REPLAY_PLAY_SECONDS) need = ((uint32_t)duration + 1) / 2;
    return heard >= need;
}
static int32_t first_day(const struct replay_log *l) {
    int32_t made = replay_day(l->created, l->created_gmtoff);
    if (l->nplays) {
        int32_t played = replay_day(l->plays[0].start, l->plays[0].gmtoff);
        if (played < made || !l->created) made = played;
    }
    return made;
}
bool replay_range(const struct replay_log *l, struct replay_period p, int32_t today, int32_t *from, int32_t *to) {
    if (p.kind == REPLAY_ALL) {
        *from = first_day(l);
        if (*from > today) *from = today;
        *to = today + 1;
        return true;
    }
    if (p.year < 1971 || p.year > 2999) return false;
    if (p.kind == REPLAY_YEAR) {
        *from = replay_days(p.year, 1, 1);
        *to = replay_days(p.year + 1, 1, 1);
        return true;
    }
    if (p.kind != REPLAY_MONTH || p.month < 1 || p.month > 12) return false;
    *from = replay_days(p.year, p.month, 1);
    *to = p.month == 12 ? replay_days(p.year + 1, 1, 1) : replay_days(p.year, p.month + 1, 1);
    return true;
}
bool replay_earlier(struct replay_period p, struct replay_period *before) {
    *before = p;
    if (p.kind == REPLAY_YEAR) before->year--;
    else if (p.kind == REPLAY_MONTH) {
        before->month = p.month == 1 ? 12 : p.month - 1;
        before->year = p.month == 1 ? p.year - 1 : p.year;
    } else
        return false;
    return before->year >= 1971;
}

// The first play that could fall on `day` anywhere on Earth.
static uint32_t first_play(const struct replay_log *l, int32_t day) {
    int64_t at = (int64_t)day * 86400 - 50400;
    uint32_t lo = 0, hi = l->nplays;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (l->plays[mid].start < at) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}
static bool counters(struct replay_log *l) {
    uint32_t want = l->nsongs + l->nartists + l->nalbums + 1;
    if (want > l->counters_cap) {
        uint32_t *p = realloc(l->count_plays, (size_t)want * sizeof *p), *b;
        if (p) l->count_plays = p;
        uint64_t *s = realloc(l->count_seconds, (size_t)want * sizeof *s);
        if (s) l->count_seconds = s;
        b = realloc(l->best, (size_t)want * sizeof *b);
        if (b) l->best = b;
        if (!p || !s || !b) return false;
        l->counters_cap = want;
    }
    memset(l->count_plays, 0, (size_t)want * sizeof *l->count_plays);
    memset(l->count_seconds, 0, (size_t)want * sizeof *l->count_seconds);
    memset(l->best, 0xff, (size_t)want * sizeof *l->best);
    return true;
}
// Keep the best few by a primary then a secondary measure.
static void rank(struct replay_rank *top, int *n, struct replay_rank r, bool by_time) {
    int at = *n;
    while (at > 0) {
        const struct replay_rank *o = top + at - 1;
        uint64_t a1 = by_time ? r.seconds : r.plays, b1 = by_time ? o->seconds : o->plays;
        uint64_t a2 = by_time ? r.plays : r.seconds, b2 = by_time ? o->plays : o->seconds;
        if (a1 < b1 || (a1 == b1 && a2 <= b2)) break;
        at--;
    }
    if (at >= REPLAY_TOP) return;
    if (*n < REPLAY_TOP) ++*n;
    memmove(top + at + 1, top + at, (size_t)(*n - at - 1) * sizeof *top);
    top[at] = r;
}
// Songs, then their artists and albums, from the counters filled per song.
static void roll_up(struct replay_log *l) {
    uint32_t artists = l->nsongs, albums = artists + l->nartists;
    for (uint32_t i = 0; i < l->nsongs; i++) {
        if (!l->count_seconds[i]) continue;
        const struct replay_song *s = l->songs + i;
        uint32_t ids[2] = {s->artist == NONE ? NONE : artists + s->artist, s->album == NONE ? NONE : albums + s->album};
        for (int k = 0; k < 2; k++) {
            uint32_t at = ids[k];
            if (at == NONE) continue;
            l->count_plays[at] += l->count_plays[i];
            l->count_seconds[at] += l->count_seconds[i];
            uint32_t b = l->best[at];
            if (b == NONE || l->count_plays[i] > l->count_plays[b] ||
                (l->count_plays[i] == l->count_plays[b] && l->count_seconds[i] > l->count_seconds[b]))
                l->best[at] = i;
        }
    }
}
// Sum the plays on days [from, to) into the song counters. Per-day seconds
// and plays land in day_seconds/day_plays from `base` when they are given.
static void scan(struct replay_log *l, int32_t from, int32_t to, struct replay_summary *s, int32_t base,
                 int32_t span, uint64_t *day_seconds, uint32_t *day_plays) {
    int32_t lo = from, hi = to;
    if (day_seconds) {
        lo = base < from ? base : from;
        hi = base + span > to ? base + span : to;
    }
    for (uint32_t i = first_play(l, lo); i < l->nplays && l->plays[i].start < (int64_t)hi * 86400 + 50400; i++) {
        const struct replay_play *p = l->plays + i;
        int32_t day = replay_day(p->start, p->gmtoff);
        bool counted = replay_counts(p->heard, l->songs[p->song].duration);
        if (day_seconds && day >= base && day < base + span) {
            day_seconds[day - base] += p->heard;
            day_plays[day - base] += counted;
        }
        if (day < from || day >= to) continue;
        l->count_plays[p->song] += counted;
        l->count_seconds[p->song] += p->heard;
        if (!s) continue;
        s->seconds += p->heard;
        s->sessions++;
        s->plays += counted;
        s->weekday[replay_weekday(day)] += p->heard;
        s->hour[(int)(((p->start + p->gmtoff) % 86400 + 86400) % 86400 / 3600)] += p->heard;
    }
}
static void goal_progress(struct replay_summary *s, int32_t from, int32_t end, int32_t base, int32_t span,
                          const uint64_t *sec) {
    uint64_t need = (uint64_t)s->goal_minutes * 60;
    if (s->goal == REPLAY_GOAL_DAILY) {
        for (int32_t d = from; d < end; d++) {
            bool met = sec[d - base] >= need;
            // Today still counts only once it is met.
            if (d == s->today && !met) continue;
            s->goal_slots++;
            s->goal_met += met;
        }
    } else if (s->goal == REPLAY_GOAL_WEEKLY) {
        for (int32_t monday = from - replay_weekday(from); monday < end; monday += 7) {
            uint64_t sum = 0;
            for (int32_t d = monday; d < monday + 7; d++)
                if (d >= base && d - base < span) sum += sec[d - base];
            bool met = sum >= need, current = s->today >= monday && s->today < monday + 7;
            if (current && !met) continue;
            s->goal_slots++;
            s->goal_met += met;
        }
    }
}
void replay_summarize(struct replay_log *l, struct replay_period p, int32_t today, struct replay_summary *s) {
    *s = (struct replay_summary){.period = p, .today = today, .before_artist = -1, .goal = l->goal,
                                 .goal_minutes = l->goal_minutes};
    s->first_day = first_day(l);
    if (!replay_range(l, p, today, &s->from, &s->to) || !counters(l)) return;
    int32_t end = s->to < today + 1 ? s->to : today + 1;
    s->days = end > s->from ? (uint32_t)(end - s->from) : 0;
    s->unrecorded = s->from < s->first_day && p.kind != REPLAY_ALL;
    // Per-day sums cover whole weeks around the period, for weekly goals.
    int32_t base = s->from - 6, span = (end > s->from ? end : s->from) - base + 7;
    uint64_t *day_seconds = calloc((size_t)span, sizeof *day_seconds);
    uint32_t *day_plays = calloc((size_t)span, sizeof *day_plays);
    if (!day_seconds || !day_plays) {
        free(day_seconds);
        free(day_plays);
        return;
    }
    scan(l, s->from, end, s, base, span, day_seconds, day_plays);
    roll_up(l);
    for (uint32_t i = 0; i < l->nsongs + l->nartists + l->nalbums; i++) {
        if (!l->count_seconds[i]) continue;
        struct replay_rank r = {.plays = l->count_plays[i], .seconds = l->count_seconds[i]};
        if (i < l->nsongs) {
            r.id = r.song = i;
            s->songs++;
            rank(s->song, &s->nsong, r, false);
        } else if (i < l->nsongs + l->nartists) {
            r.id = i - l->nsongs;
            r.song = l->best[i];
            s->artists++;
            rank(s->artist, &s->nartist, r, true);
        } else {
            r.id = i - l->nsongs - l->nartists;
            r.song = l->best[i];
            s->albums++;
            rank(s->album, &s->nalbum, r, true);
        }
    }
    // Days with at least one counted play, and the longest unbroken run.
    for (int32_t d = s->from, run = 0; d < end; d++) {
        run = day_plays[d - base] ? run + 1 : 0;
        s->days_active += run > 0;
        if (run > (int32_t)s->longest_streak) {
            s->longest_streak = (uint32_t)run;
            s->streak_end = d;
        }
    }
    int32_t counted_from = s->from > s->first_day ? s->from : s->first_day;
    goal_progress(s, counted_from, end, base, span, day_seconds);
    free(day_seconds);
    free(day_plays);
    // The period before: as many days as this one has had, if it is running.
    if (!replay_earlier(p, &s->before) || !replay_range(l, s->before, today, &s->before_from, &s->before_to) ||
        !counters(l))
        return;
    s->previous = true;
    if (today >= s->from && today < s->to && (int32_t)s->days < s->before_to - s->before_from) {
        s->before_to = s->before_from + (int32_t)s->days;
        s->partial = true;
    }
    struct replay_summary before = {0};
    scan(l, s->before_from, s->before_to, &before, 0, 0, NULL, NULL);
    roll_up(l);
    s->before_seconds = before.seconds;
    s->before_plays = before.plays;
    uint64_t most = 0;
    for (uint32_t i = 0; i < l->nartists; i++) {
        uint64_t sec = l->count_seconds[l->nsongs + i];
        if (!sec) continue;
        s->before_artists++;
        if (sec > most) {
            most = sec;
            s->before_artist = i;
        }
    }
}
const struct replay_summary *replay_cached(struct replay_log *l, struct replay_cache *c, struct replay_period p,
                                           int32_t today) {
    if (!c->valid || c->revision != l->revision || c->today != today || c->period.kind != p.kind ||
        c->period.year != p.year || c->period.month != p.month) {
        if (!c->valid || c->revision != l->revision || c->today != today)
            replay_progress(l, today, &c->now);
        replay_summarize(l, p, today, &c->summary);
        c->period = p;
        c->today = today;
        c->revision = l->revision;
        c->valid = true;
        c->computed++;
    }
    return &c->summary;
}
void replay_progress(const struct replay_log *l, int32_t today, struct replay_now *n) {
    *n = (struct replay_now){0};
    int32_t monday = today - replay_weekday(today), want = today;
    // A time zone change can put a play a day out of order: look one further.
    for (uint32_t i = l->nplays; i-- > 0;) {
        const struct replay_play *p = l->plays + i;
        int32_t day = replay_day(p->start, p->gmtoff);
        if (day < monday - 1) break;
        if (day < monday || day > today) continue;
        n->week_seconds += p->heard;
        if (day == today) n->today_seconds += p->heard;
    }
    for (uint32_t i = l->nplays; i-- > 0;) {
        const struct replay_play *p = l->plays + i;
        int32_t day = replay_day(p->start, p->gmtoff);
        if (day > want || !replay_counts(p->heard, l->songs[p->song].duration)) continue;
        if (day == want) {
            n->streak++;
            want--;
        } else if (!n->streak && want == today && day == today - 1) {
            // Nothing yet today: the run up to yesterday still stands.
            n->streak = 1;
            want = today - 2;
        } else
            break;
    }
}
static int collect(const struct replay_log *l, int *out, int cap, bool years) {
    int n = 0;
    for (uint32_t i = l->nplays; i-- > 0 && n < cap;) {
        int y, m, d;
        replay_date(replay_day(l->plays[i].start, l->plays[i].gmtoff), &y, &m, &d);
        int v = years ? y : y * 12 + m - 1, k = 0;
        while (k < n && out[k] != v) k++;
        if (k < n) continue;
        // Keep newest first even when a time zone change put one out of order.
        while (k > 0 && out[k - 1] < v) {
            out[k] = out[k - 1];
            k--;
        }
        out[k] = v;
        n++;
    }
    return n;
}
int replay_months(const struct replay_log *l, int *out, int cap) { return collect(l, out, cap, false); }
int replay_years(const struct replay_log *l, int *out, int cap) { return collect(l, out, cap, true); }

static void finish(struct replay_clock *c, struct replay_listen *done, bool *ended) {
    if (c->active && c->start && c->heard >= REPLAY_MIN_SECONDS) {
        done->track = c->track;
        done->start = c->start;
        done->gmtoff = c->gmtoff;
        done->heard = (uint32_t)lround(fmin(c->heard, 86400));
        *ended = true;
    }
    c->active = false;
}
bool replay_flush(struct replay_clock *c, struct replay_listen *done) {
    bool ended = false;
    finish(c, done, &ended);
    return ended;
}
// The same continuity rule as the scrobbler's clock: only forward motion that
// matches the time passed counts, so seeks, stalls and suspends never do.
bool replay_observe(struct replay_clock *c, const struct replay_track *now, unsigned play, bool playing,
                    double position, double duration, double speed, int64_t tick_ms, int64_t unix_time,
                    int32_t gmtoff, struct replay_listen *done) {
    bool ended = false;
    if (!(speed > 0 && speed <= 4)) speed = 1;
    // Repeat One starts the song over without a new start in the player.
    bool again = c->active && c->duration > 30 && c->position >= c->duration - 2 && position < 1.5 && playing;
    if (c->active && (!now || play != c->play || strcmp(now->key, c->track.key) || again))
        finish(c, done, &ended);
    if (!now || !*now->key) return ended;
    if (!c->active) {
        c->track = *now;
        c->play = play;
        c->start = c->last = 0;
        c->heard = c->position = c->duration = 0;
        c->advancing = false;
        c->active = true;
    }
    if (duration > 0) {
        c->duration = duration;
        if (!c->track.duration && duration <= 604800) c->track.duration = (int)duration;
    }
    if (!playing || !(position >= 0)) {
        c->advancing = false;
        return ended;
    }
    if (!c->start) {
        c->start = unix_time;
        c->gmtoff = gmtoff;
    }
    double elapsed = (tick_ms - c->last) / 1000.0, delta = position - c->position;
    if (c->advancing && delta == 0) return ended;
    bool continuous = c->advancing && elapsed > 0 && elapsed <= 4 && delta > 0 && delta <= elapsed * speed + .85;
    c->position = position;
    c->last = tick_ms;
    c->advancing = true;
    if (continuous) c->heard += fmin(delta, elapsed * speed + .1);
    return ended;
}

bool replay_png(const char *path, const uint32_t *rgba, unsigned width, unsigned height, bool replace) {
    png_image im = {.version = PNG_IMAGE_VERSION, .width = width, .height = height, .format = PNG_FORMAT_RGBA};
    png_alloc_size_t len = 0;
    char part[PATH_MAX];
    if (!path || *path != '/' || (replace && snprintf(part, sizeof part, "%s.part", path) >= (int)sizeof part) ||
        !png_image_write_to_memory(&im, NULL, &len, 0, rgba, 0, NULL))
        return false;
    void *data = malloc(len);
    if (!data || !png_image_write_to_memory(&im, data, &len, 0, rgba, 0, NULL)) {
        free(data);
        return false;
    }
    // A replacement is written beside the old file and renamed over it.
    const char *target = replace ? part : path;
    int fd = open(target, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    bool ok = fd >= 0;
    for (size_t done = 0; ok && done < len;) {
        ssize_t n = write(fd, (const char *)data + done, len - done);
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        done += ok ? (size_t)n : 0;
    }
    if (fd >= 0) {
        int saved = errno;
        if (close(fd) && ok) {
            saved = errno;
            ok = false;
        }
        if (ok && replace && rename(part, path)) {
            saved = errno;
            ok = false;
        }
        if (!ok) unlink(target);
        errno = saved;
    }
    free(data);
    return ok;
}
