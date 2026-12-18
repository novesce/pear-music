// SPDX-License-Identifier: GPL-3.0-only
#include "lyrics.h"
#include "tools/desktop.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <jansson.h>
#include <math.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

// Match LyricLine.Parse and LyricStore in src/Listening.cs. Store one
// copy of a line even when it has several timestamps. A separate index
// groups translations, retaining each original for lossless LRC export.
enum {
    MAX_BYTES = 256 * 1024,
    MAX_CUES = 4096,
    MAX_TIME = 600000000,
    MAX_WORDS = 1024,
    JOIN_BYTES = MAX_CUES * (3 * MAX_WORDS + 7)
};
struct cue {
    int ms;
    unsigned offset;
};
static const char join[] = "  ·  ";
struct sheet {
    struct cue lines[MAX_CUES];
    unsigned used;
    int n;
    char words[MAX_BYTES + 1];
};
struct lyrics {
    struct area arena;
    struct sheet *sheet, *temp;
    char key[PATH_MAX + 16], next[PATH_MAX], cache[PATH_MAX];
    char input[MAX_BYTES + 1], output[MAX_BYTES + 1];
    bool reading, stale, manual, writing, pending, edited;
    bool quiet, searched; // an automatic lookup; its search fallback was sent
    struct {
        char title[240], artist[192], album[192];
        int seconds;
    } query;
    int64_t retry;
    unsigned version, revision, exported;
    unsigned bytes;
    int groups, times[MAX_CUES];
    const char *text[MAX_CUES];
    char *joined;
};

static bool note(struct app *a, const char *s) {
    COPY(a->status, s);
    a->dirty = true;
    return false;
}
static bool ensure(struct app *a) {
    if (a->lyrics) return true;
    if (!a->ring || a->guest) return false;
    // Reserve for the largest legal translation group. Only pages used by
    // the loaded song are touched. No allocation on a clock update.
    struct area space =
        area_new(sizeof(struct lyrics) + 2 * sizeof(struct sheet) + JOIN_BYTES + 256, true);
    struct lyrics *l = take(&space, sizeof *l);
    if (!l) return false;
    l->sheet = take(&space, sizeof *l->sheet);
    l->temp = take(&space, sizeof *l->temp);
    l->joined = take(&space, JOIN_BYTES);
    l->arena = space;
    a->lyrics = l;
    return true;
}
static char *trim(char *s) {
    while (isspace((unsigned char)*s))
        ++s;
    size_t end = strlen(s);
    while (end && isspace((unsigned char)s[end - 1]))
        --end;
    s[end] = 0;
    return s;
}
static bool utf8(const char *s, size_t bytes) {
    if (memchr(s, 0, bytes)) return false;
    json_t *check = json_stringn(s, bytes);
    if (!check) return false;
    json_decref(check);
    return true;
}
// Input is valid UTF-8. LyricLine counts UTF-16 units, including two
// units for a supplementary code point, and excludes control characters.
static bool valid_words(const char *s) {
    unsigned count = 0;
    for (const unsigned char *c = (const unsigned char *)s; *c; c++) {
        if (*c < 32 || *c == 127 || (*c == 0xc2 && c[1] < 0xa0)) return false;
        if ((*c & 192) != 128) count += *c >= 0xf0 ? 2 : 1;
        if (count > MAX_WORDS) return false;
    }
    return true;
}
static bool digit(char ch) { return ch >= '0' && ch <= '9'; }
static int stamp(const char **cursor) {
    const char *s = *cursor;
    if (*s++ != '[' || !digit(*s)) return -1;
    int minutes = 0;
    for (int i = 0; i < 4 && digit(*s); ++i)
        minutes = minutes * 10 + (*s++ - '0');
    if (*s++ != ':' || *s < '0' || *s > '5' || !digit(s[1])) return -1;
    int ms = minutes * 60000 + (10 * (s[0] - '0') + (s[1] - '0')) * 1000;
    s += 2;
    if (*s == '.') {
        if (!digit(*++s)) return -1;
        for (int i = 100; i && digit(*s); i /= 10)
            ms += (*s++ - '0') * i;
    }
    if (*s++ != ']') return -1;
    *cursor = s;
    return ms;
}
static bool adjust(const char *s, int *offset) {
    if (strncasecmp(s, "[offset:", 8)) return false;
    s += 8;
    int sign = *s == '-' ? -1 : 1;
    if (*s == '-' || *s == '+') ++s;
    if (!digit(*s)) return false;
    int n = 0;
    for (int i = 0; i < 7 && digit(*s); ++i)
        n = n * 10 + (*s++ - '0');
    if (*s != ']' || s[1]) return false;
    *offset = sign * n;
    return true;
}
static bool store_words(struct sheet *d, const char *text) {
    size_t size = strlen(text) + 1;
    if (size > sizeof d->words - d->used || !valid_words(text)) return false;
    memcpy(d->words + d->used, text, size);
    d->used += (unsigned)size;
    return true;
}
static bool parse(struct sheet *d, char *in, size_t bytes) {
    if (!bytes || bytes > MAX_BYTES || !utf8(in, bytes)) return false;
    in[bytes] = 0;
    if (bytes >= 3 && !memcmp(in, "\xef\xbb\xbf", 3)) in += 3;
    d->n = d->used = 0;
    int offset = 0;
    bool words = false;
    char *line;
    while ((line = strsep(&in, "\r\n"))) {
        const char *cursor = trim(line);
        if (adjust(cursor, &offset)) continue;
        int ms, first = d->n;
        while ((ms = stamp(&cursor)) >= 0) {
            if (d->n == MAX_CUES) return false;
            d->lines[d->n++] = (struct cue){ms, d->used};
        }
        if (d->n == first) continue;
        while (isspace((unsigned char)*cursor))
            ++cursor;
        if (!store_words(d, cursor)) return false;
        words |= *cursor != 0;
    }
    if (!words) return false;
    for (int i = 0; i < d->n; ++i)
        d->lines[i].ms = d->lines[i].ms < offset ? 0 : d->lines[i].ms - offset;
    return true;
}
static int compare(const void *left, const void *right) {
    const struct cue *a = left, *b = right;
    if (a->ms != b->ms) return a->ms - b->ms;
    return (int)a->offset - (int)b->offset;
}
static void index_lines(struct lyrics *l) {
    struct sheet *d = l->sheet;
    qsort(d->lines, d->n, sizeof *d->lines, compare);
    l->groups = 0;
    char *out = l->joined;
    for (int i = 0; i < d->n;) {
        int ms = d->lines[i].ms;
        const char *start = out;
        l->times[l->groups] = ms;
        l->text[l->groups++] = out;
        do {
            const char *words = d->words + d->lines[i++].offset;
            if (!*words) continue;
            if (out != start) {
                memcpy(out, join, sizeof join - 1);
                out += sizeof join - 1;
            }
            size_t n = strlen(words);
            memcpy(out, words, n);
            out += n;
        } while (i < d->n && d->lines[i].ms == ms);
        *out++ = 0;
    }
}
int lyrics_count(const struct app *a) { return a->lyrics ? a->lyrics->groups : 0; }
int lyrics_current(const struct app *a) {
    return a->lyrics ? cue_at(a->lyrics->times, a->lyrics->groups, a->position) : -1;
}
const char *lyrics_text(const struct app *a, int index) {
    return index < 0 || index >= lyrics_count(a) ? "" : a->lyrics->text[index];
}
double lyrics_time(const struct app *a, int index) {
    return index < 0 || index >= lyrics_count(a) ? -1 : a->lyrics->times[index] / 1000.0;
}

static bool lrc_path(const char *path) {
    if (!path || *path != '/') return false;
    size_t n = strnlen(path, PATH_MAX);
    return n > 4 && n < PATH_MAX && !strcasecmp(path + n - 4, ".lrc");
}
static bool schedule(struct app *a, const char *path, bool manual) {
    struct lyrics *l = a->lyrics;
    if (!lrc_path(path)) return false;
    if (l->reading) {
        l->stale = true;
        COPY(l->next, path);
        l->manual = manual;
        return true;
    }
    struct stat st;
    if (lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size > MAX_BYTES) return false;
    l->reading = ring_read_file(a->ring, path, l->input, MAX_BYTES, LRC_READ);
    l->manual = manual;
    return l->reading;
}
static void automatic(struct app *a);
void lyrics_track(struct app *a) {
    if (!a->have_song && !a->lyrics) return;
    if (!ensure(a)) return;
    struct lyrics *l = a->lyrics;
    const struct song *s = &a->current;
    bool catalog = !s->path && *s->id && strspn(s->id, "0123456789") == strlen(s->id);
    const char *value =
        a->have_song && !s->video && (catalog || s->path) ? (catalog ? s->id : s->path) : "";
    if (!strcmp(value, l->key)) return;
    COPY(l->key, value);
    l->pending = l->edited = false;
    ++l->revision;
    l->stale = l->reading;
    l->next[0] = l->cache[0] = 0;
    l->sheet->n = l->groups = l->sheet->used = 0;
    a->dirty = true;
    if (!*value) return;
    char key[PATH_MAX + 16];
    snprintf(key, sizeof key, "%s/%s", catalog ? "catalog" : "source", value);
    unsigned char digest[SHA256_DIGEST_LENGTH];
    if (a->root[0] && SHA256((const unsigned char *)key, strlen(key), digest)) {
        char hex[65];
        for (int i = 0; i < 32; ++i)
            snprintf(hex + i * 2, 3, "%02x", digest[i]);
        int n = snprintf(l->cache, sizeof l->cache, "%s/lyrics/%s.lrc", a->root, hex);
        if (n < 0 || n >= PATH_MAX) l->cache[0] = 0;
    }
    if (s->path) {
        char sidecar[PATH_MAX];
        const char *dot = strrchr(s->path, '.');
        if (dot && dot - s->path < PATH_MAX - 4) {
            memcpy(sidecar, s->path, (size_t)(dot - s->path));
            strcpy(sidecar + (dot - s->path), ".lrc");
            if (schedule(a, sidecar, false)) return;
        }
    }
    bool cached = *l->cache && schedule(a, l->cache, false);
    l->cache[0] = 0;
    if (!cached && catalog) automatic(a);
}

bool lyrics_load(struct app *a, const char *path) {
    if (!ensure(a)) return false;
    lyrics_track(a);
    if (!a->lyrics->key[0]) return note(a, "Choose a song first.");
    if (!schedule(a, path, true))
        return note(a, "Choose a regular .lrc file up to 256 KiB using its absolute path.");
    a->lyrics->pending = false;
    a->lyrics->cache[0] = 0;
    note(a, "Loading lyrics…");
    return true;
}
bool lyrics_add(struct app *a, const char *line) {
    if (!ensure(a)) return false;
    lyrics_track(a);
    struct lyrics *l = a->lyrics;
    if (!*l->key || !isfinite(a->position) || a->position < 0 || a->position * 1000 > MAX_TIME - 1)
        return note(a, "Choose a song and a valid playback position.");
    if (l->reading || l->pending) return note(a, "Wait for lyrics to load first.");
    struct sheet *d = l->sheet;
    unsigned offset = d->used;
    const char *cursor = line;
    if (!line || !*line || d->n >= MAX_CUES || !utf8(line, strlen(line)) || stamp(&cursor) >= 0 ||
        !store_words(d, line))
        return note(a, "Choose a plain lyric line of 1–1,024 characters.");
    d->lines[d->n++] = (struct cue){(int)lround(a->position * 1000), offset};
    l->edited = true;
    ++l->revision;
    index_lines(l);
    note(a, "Added cue. Export before changing tracks.");
    return true;
}
bool lyrics_save(struct app *a, const char *path) {
    struct lyrics *l = a->lyrics;
    if (!l || !l->sheet->n) return note(a, "Add or load timed lyrics first.");
    if (!lrc_path(path)) return note(a, "Enter a new absolute path ending in .lrc.");
    if (l->writing) return note(a, "Wait for the previous export.");
    size_t n = 0;
    for (int i = 0; i < l->sheet->n; ++i) {
        struct cue *c = l->sheet->lines + i;
        int ms = c->ms;
        if (ms >= MAX_TIME) return note(a, "Cue time exceeds the LRC limit.");
        int len = snprintf(l->output + n, sizeof l->output - n, "[%02d:%02d.%03d]%s\n", ms / 60000,
                           ms / 1000 % 60, ms % 1000, l->sheet->words + c->offset);
        if (len < 0 || (size_t)len > MAX_BYTES - n) return note(a, "Lyrics exceed 256 KiB.");
        n += (size_t)len;
    }
    l->bytes = (unsigned)n;
    l->exported = l->revision;
    l->writing = ring_create_file(a->ring, path, l->output, l->bytes, LRC_WRITE);
    if (!l->writing) return note(a, "Could not export lyrics.");
    note(a, "Exporting lyrics…");
    return true;
}
void lyrics_event(struct app *a, uint64_t tag, int result) {
    struct lyrics *l = a->lyrics;
    if (!l) return;
    if (tag == LRC_WRITE && l->writing) {
        l->writing = false;
        if (result == (int)l->bytes && l->revision == l->exported) l->edited = false;
        note(a, result == (int)l->bytes ? "Exported lyrics."
                : result == -EEXIST     ? "That file exists. Choose a new name."
                                        : "Could not export lyrics.");
    } else if (tag == LRC_READ && l->reading) {
        l->reading = false;
        if (l->stale) {
            l->stale = false;
            if (!*l->next) return;
            if (schedule(a, l->next, l->manual)) return;
            if (l->manual) note(a, "Could not open that lyric file.");
        } else if (result > 0 && parse(l->temp, l->input, (size_t)result)) {
            struct sheet *old = l->sheet;
            l->sheet = l->temp;
            l->temp = old;
            index_lines(l);
            l->edited = false;
            a->dirty = true;
            if (l->manual) note(a, "Loaded timed lyrics.");
            return;
        } else if (l->manual) {
            note(a, "Choose UTF-8 lyrics with timestamps such as [00:12.34] Words.");
        }
        bool cached = *l->cache && schedule(a, l->cache, false);
        l->cache[0] = 0;
        if (!cached && !l->manual && !l->sheet->n) automatic(a);
    }
}
void lyrics_close(struct app *a) {
    if (!a->lyrics) return;
    struct area arena = a->lyrics->arena;
    a->lyrics = NULL;
    area_free(&arena);
}

// The same-origin LRCLIB GET is the only way the lyric module sends metadata.
// The HTTP transport receives a URL built solely from public catalog fields.
static bool field(char *dst, size_t cap, const char *s) {
    size_t n = strlen(s);
    if (n >= cap || !utf8(s, n) || !valid_words(s)) return false;
    memcpy(dst, s, n + 1);
    const char *value = trim(dst);
    if (strstr(value, "://") || strchr(value, '\\') || *value == '/' || !strncmp(value, "~/", 2) ||
        !strncasecmp(value, "file:", 5))
        return false;
    memmove(dst, value, strlen(value) + 1);
    return true;
}
static int64_t monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
// Quietly, for songs with no lyric file: the status line stays free.
static bool say(struct app *a, const char *s) {
    if (a->lyrics && a->lyrics->quiet) return false;
    return note(a, s);
}
static bool lookup(struct app *a, bool (*get)(struct app *, const char *, int, unsigned), bool quiet);
static void automatic(struct app *a) {
    if (auto_lyrics(a)) lookup(a, fetch, true);
}
bool lyrics_lookup(struct app *a, bool (*get)(struct app *, const char *, int, unsigned)) {
    return lookup(a, get, false);
}
static bool lookup(struct app *a, bool (*get)(struct app *, const char *, int, unsigned), bool quiet) {
    if (!get || a->offline || a->guest || a->native_test || !ensure(a))
        return quiet ? false : note(a, "Online lyric lookup unavailable.");
    lyrics_track(a);
    struct lyrics *l = a->lyrics;
    l->quiet = quiet;
    l->searched = false;
    const struct song *s = &a->current;
    if (l->pending || l->reading) return say(a, "Wait for lyrics to load first.");
    if (!*l->key || s->path || s->video || s->id[0] == '0' || strlen(s->id) > 20 ||
        !field(l->query.title, sizeof l->query.title, s->name) || !*l->query.title ||
        !field(l->query.artist, sizeof l->query.artist, s->artist) || !*l->query.artist ||
        !field(l->query.album, sizeof l->query.album, s->album))
        return say(a, "Choose an Apple Music catalog song for LRCLIB.");
    if (l->edited) return say(a, "Export your draft before looking up new lyrics.");
    if (monotonic_ms() < l->retry) return say(a, "Please wait before searching LRCLIB again.");
    char url[2048], duration[32] = "";
    double seconds = a->duration > 0 ? a->duration : s->duration;
    l->query.seconds = seconds >= 1 && seconds <= 3600 ? (int)nearbyint(seconds) : 0;
    if (l->query.seconds) snprintf(duration, sizeof duration, "&duration=%d", l->query.seconds);
    char *title = curl_easy_escape(NULL, l->query.title, 0);
    char *artist = curl_easy_escape(NULL, l->query.artist, 0);
    char *album = curl_easy_escape(NULL, l->query.album, 0);
    int n = title && artist && album
                ? snprintf(url, sizeof url,
                           "https://lrclib.net/api/get?track_name=%s&artist_name=%s%s%s%s", title,
                           artist, *album ? "&album_name=" : "", album, duration)
                : -1;
    curl_free(title);
    curl_free(artist);
    curl_free(album);
    if (n < 0 || (size_t)n >= sizeof url || !get(a, url, LRC_LOOKUP, ++l->version))
        return say(a, "Could not start LRCLIB lookup.");
    l->pending = true;
    say(a, "Searching LRCLIB…");
    return true;
}
static bool matches(json_t *obj, const char *key, const char *expected) {
    const char *s = json_string_value(json_object_get(obj, key));
    char value[240];
    return s && field(value, sizeof value, s) && !strcasecmp(expected, value);
}
static json_t *best(json_t *list, const struct lyrics *l);
void lyrics_received(struct app *a, unsigned version, const unsigned char *data, size_t len) {
    struct lyrics *l = a->lyrics;
    if (!l || !l->pending || version != l->version) return;
    lyrics_track(a);
    if (!l->pending) return;
    l->pending = false;
    l->retry = monotonic_ms() + 250;
    if (a->offline || a->guest || a->native_test || l->reading || l->edited) return;
    json_t *root = data && len && len <= MIB
                       ? json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL)
                       : NULL;
    json_t *obj = json_is_array(root) ? best(root, l) : root;
    json_t *instrumental = json_object_get(obj, "instrumental");
    json_t *duration = json_object_get(obj, "duration");
    json_t *lyrics = json_object_get(obj, "syncedLyrics");
    size_t bytes = json_string_length(lyrics);
    bool ok =
        bytes && bytes <= MAX_BYTES && (!instrumental || json_is_false(instrumental)) &&
        matches(obj, "trackName", l->query.title) && matches(obj, "artistName", l->query.artist) &&
        (!*l->query.album || matches(obj, "albumName", l->query.album)) &&
        (!l->query.seconds ||
         (json_is_number(duration) && fabs(json_number_value(duration) - l->query.seconds) <= 2));
    if (l->searched && obj) ok = bytes && bytes <= MAX_BYTES; // checked by best()
    if (ok) {
        memcpy(l->input, json_string_value(lyrics), bytes);
        ok = parse(l->temp, l->input, bytes);
    }
    json_decref(root);
    if (!ok && !l->searched && len) {
        // No exact match: LRCLIB's search finds versions with another album
        // or a slightly different title, checked against the length.
        char url[1024];
        char *title = curl_easy_escape(NULL, l->query.title, 0), *artist = curl_easy_escape(NULL, l->query.artist, 0);
        int n = title && artist ? snprintf(url, sizeof url, "https://lrclib.net/api/search?track_name=%s&artist_name=%s",
                                           title, artist)
                                : -1;
        curl_free(title);
        curl_free(artist);
        l->searched = true;
        if (n > 0 && (size_t)n < sizeof url && fetch(a, url, LRC_LOOKUP, ++l->version)) {
            l->pending = true;
            return;
        }
    }
    if (!ok) {
        say(a, !len ? "LRCLIB unavailable or no matching song." : "No exact timed lyrics on LRCLIB.");
        return;
    }
    struct sheet *old = l->sheet;
    l->sheet = l->temp;
    l->temp = old;
    index_lines(l);
    a->dirty = true;
    say(a, "Loaded LRCLIB lyrics. Export to keep them.");
}
// The best timed result of an LRCLIB search: the same artist, and the
// length within three seconds when both are known.
static json_t *best(json_t *list, const struct lyrics *l) {
    json_t *v;
    size_t i;
    json_array_foreach(list, i, v) {
        json_t *synced = json_object_get(v, "syncedLyrics"), *duration = json_object_get(v, "duration");
        const char *artist = json_string_value(json_object_get(v, "artistName"));
        if (!json_string_length(synced) || json_is_true(json_object_get(v, "instrumental")) || !artist ||
            !strcasestr(artist, l->query.artist))
            continue;
        if (l->query.seconds && (!json_is_number(duration) ||
                                 fabs(json_number_value(duration) - l->query.seconds) > 3))
            continue;
        return v;
    }
    return NULL;
}

static bool editable(struct app *a, int index) {
    lyrics_track(a);
    if (index < 0 || index >= lyrics_count(a)) return note(a, "Choose a timed lyric first.");
    if (a->lyrics->reading || a->lyrics->pending) return note(a, "Wait for lyrics to load first.");
    return true;
}
static bool changed(struct app *a) {
    index_lines(a->lyrics);
    a->lyrics->edited = true;
    ++a->lyrics->revision;
    note(a, "Updated lyrics. Export before changing tracks.");
    return true;
}
bool lyrics_shift(struct app *a, int milliseconds) {
    if (!editable(a, 0)) return false;
    struct lyrics *l = a->lyrics;
    if (milliseconds < -l->times[0] || milliseconds >= MAX_TIME - l->times[l->groups - 1])
        return note(a, "Choose a smaller shift to keep all lyrics on the timeline.");
    for (int i = 0; i < l->sheet->n; i++)
        l->sheet->lines[i].ms += milliseconds;
    return changed(a);
}
bool lyrics_retime(struct app *a, int index, double seconds) {
    if (!editable(a, index)) return false;
    struct lyrics *l = a->lyrics;
    if (!isfinite(seconds) || seconds < 0 || seconds * 1000 > MAX_TIME - 1)
        return note(a, "Choose a valid lyric time.");
    int ms = (int)lround(seconds * 1000);
    if ((index && ms <= l->times[index - 1]) ||
        (index + 1 < l->groups && ms >= l->times[index + 1]))
        return note(a, "Keep the cue between the previous and next lyric.");
    for (int i = 0; i < l->sheet->n; i++)
        if (l->sheet->lines[i].ms == l->times[index]) l->sheet->lines[i].ms = ms;
    return changed(a);
}

static int by_words(const void *left, const void *right) {
    const struct cue *a = left, *b = right;
    return (int)a->offset - (int)b->offset;
}
bool lyrics_edit(struct app *a, int index, const char *line) {
    if (!editable(a, index)) return false;
    struct lyrics *l = a->lyrics;
    struct sheet *src = l->sheet, *dst = l->temp;
    int ms = l->times[index];
    if (!line || !*line || strlen(line) > MAX_BYTES || !utf8(line, strlen(line)))
        return note(a, "Enter valid lyric text.");
    // Repack distinct source strings once, preserving shared multi-timestamp
    // lines. A failed edit leaves the live sheet and all cue indices intact.
    dst->n = dst->used = 0;
    for (int i = 0; i < src->n; i++)
        if (src->lines[i].ms != ms) dst->lines[dst->n++] = src->lines[i];
    qsort(dst->lines, dst->n, sizeof *dst->lines, by_words);
    unsigned last = MAX_BYTES + 1, offset = 0;
    for (int i = 0; i < dst->n; i++) {
        if (dst->lines[i].offset != last) {
            last = dst->lines[i].offset;
            offset = dst->used;
            if (!store_words(dst, src->words + last)) return note(a, "Lyrics exceed 256 KiB.");
        }
        dst->lines[i].offset = offset;
    }
    memcpy(l->input, line, strlen(line) + 1);
    char *part = l->input;
    while (part) {
        char *next = strstr(part, " | ");
        char *display = strstr(part, join);
        size_t width = 3;
        if (display && (!next || display < next)) {
            next = display;
            width = sizeof join - 1;
        }
        if (next) *next = 0;
        const char *words = trim(part), *cursor = words;
        unsigned start = dst->used;
        if (!*words || dst->n >= MAX_CUES || stamp(&cursor) >= 0 || !store_words(dst, words))
            return note(a, "Use plain lyrics of 1–1,024 characters per translation.");
        dst->lines[dst->n++] = (struct cue){ms, start};
        part = next ? next + width : NULL;
    }
    l->sheet = dst;
    l->temp = src;
    return changed(a);
}
