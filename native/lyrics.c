// SPDX-License-Identifier: GPL-3.0-only
#include "lyrics.h"
#include "controls.h"
#include "romanize.h"
#include "firefox.h"
#include "lyric_language.h"
#include "tools/desktop.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <jansson.h>
#include <math.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

// Match LyricLine.Parse and LyricStore in src/Listening.cs. Store one
// copy of a line even when it has several timestamps. A separate index
// groups translations, retaining each original for lossless LRC export.
enum {
    MAX_BYTES = 256 * 1024,
    MAX_CUES = 4096,
    MAX_TIME = 600000000,
    MAX_WORDS = 1024,
    MAX_MARKS = 16384,
    LINE_BYTES = 4 * MAX_WORDS + 8,
    JOIN_BYTES = MAX_CUES * (3 * MAX_WORDS + 7)
};
struct cue {
    int ms;
    unsigned offset;
    int end;                    // ms the singing ends, 0 if unknown
    unsigned first, count;      // word marks of the line
    unsigned bg;                // offset + 1 of background vocals, 0 if none
    unsigned bg_first, bg_count;
    unsigned roman;             // offset + 1 of romanized lead text, 0 if none
    unsigned roman_first, roman_count;
    unsigned roman_bg;          // offset + 1 of romanized background text, 0 if none
    unsigned roman_bg_first, roman_bg_count;
    unsigned trans;             // offset + 1 of translation text, 0 if none
    char key[16];               // itunes:key attribute for head transliteration/translation matching
    bool opposite;
};
static const char join[] = "  ·  ";
struct lyric_sheet {
    struct cue lines[MAX_CUES];
    unsigned used, marked;
    int n;
    bool untimed; // static lyrics, shown without times
    enum lyric_mode mode;
    char credit[200];
    char words[MAX_BYTES + 1];
    struct lyric_word marks[MAX_MARKS];
    // Sparse exceptions to integer milliseconds. Clock-form TTML sums
    // seconds and minutes before converting to ms. A round trip through
    // integer ms can flip the comparison on the exact transition frame.
    unsigned precise_count;
    double precise[MAX_MARKS];
};
struct lyrics {
    struct area arena;
    struct lyric_sheet *sheet, *temp;
    char key[PATH_MAX + 16], next[PATH_MAX], cache[PATH_MAX];
    char input[MAX_BYTES + 1], output[MAX_BYTES + 1];
    bool reading, stale, manual, writing, pending, edited;
    bool quiet, searched; // an automatic lookup; its search fallback was sent
    bool lyricsplus, lp_tried;
    bool apple, apple_words; // Apple's lyrics are on their way, word timing first
    unsigned char from_copy; // which kept copy is being read: KEPT_APPLE or KEPT_LP
    unsigned char find;      // the next place to look for this song's lyrics
    unsigned apple_revision;
    char apple_id[24], source[32], copy[PATH_MAX], lp_copy[PATH_MAX];
    int head[MAX_CUES]; // the first cue of each shown line
    struct {
        char title[240], artist[192], album[192];
        int seconds;
    } query;
    int64_t retry;
    unsigned version, revision, exported, generation;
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
        area_new(sizeof(struct lyrics) + 2 * sizeof(struct lyric_sheet) + JOIN_BYTES + 256, true);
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
static int clock_at(const char **cursor, char open, char close) {
    const char *s = *cursor;
    if (*s++ != open || !digit(*s)) return -1;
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
    if (*s++ != close) return -1;
    *cursor = s;
    return ms;
}
static int stamp(const char **cursor) { return clock_at(cursor, '[', ']'); }
static bool store_words(struct lyric_sheet *d, const char *text);
static void clear(struct lyric_sheet *d) {
    d->n = d->used = d->marked = d->precise_count = 0;
    d->untimed = false;
    d->mode = LYRIC_STATIC;
    d->credit[0] = 0;
}
// Ends a word mark at the text written so far: spaces around it are not
// sung, and one after it ends the word.
static bool close_mark(struct lyric_word *w, const char *text, size_t n) {
    size_t at = w->at;
    while (at < n && text[at] == ' ') at++;
    size_t end = n;
    while (end > at && text[end - 1] == ' ') end--, w->space = true;
    if (end == at || end - at > 0xffff) return false;
    w->at = (unsigned short)at;
    w->len = (unsigned short)(end - at);
    return true;
}
static bool keep_marks(struct lyric_sheet *d, const struct lyric_word *w, unsigned n, unsigned *first, unsigned *count) {
    if (n > MAX_MARKS - d->marked) return false;
    memcpy(d->marks + d->marked, w, n * sizeof *w);
    *first = d->marked;
    *count = n;
    d->marked += n;
    return true;
}
// Enhanced LRC times each word or syllable with <mm:ss.xx> before it, and
// may close the line with a last stamp.
static bool store_marked(struct lyric_sheet *d, struct cue *c, const char *text) {
    char clean[LINE_BYTES];
    struct lyric_word w[MAX_WORDS];
    size_t n = 0;
    unsigned count = 0;
    bool open = false;
    for (const char *s = text; *s;) {
        const char *q = s;
        int ms = *s == '<' ? clock_at(&q, '<', '>') : -1;
        if (ms >= 0) {
            if (open) {
                w[count].end = ms;
                count += close_mark(&w[count], clean, n);
            }
            open = count < MAX_WORDS;
            if (open) w[count] = (struct lyric_word){ms, 0, (unsigned short)n, 0, false};
            s = q;
            continue;
        }
        if (n + 1 >= sizeof clean) return false;
        clean[n++] = *s++;
    }
    if (open) {
        w[count].end = 0;
        if (close_mark(&w[count], clean, n)) {
            int guess = w[count].len * 90;
            w[count].end = w[count].ms + (guess < 250 ? 250 : guess > 1200 ? 1200 : guess);
            count++;
        }
    }
    while (n && clean[n - 1] == ' ') n--;
    clean[n] = 0;
    c->offset = d->used;
    if (!store_words(d, clean)) return false;
    if (count && keep_marks(d, w, count, &c->first, &c->count)) c->end = w[count - 1].end;
    return true;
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
static bool store_words(struct lyric_sheet *d, const char *text) {
    size_t size = strlen(text) + 1;
    if (size > sizeof d->words - d->used || !valid_words(text)) return false;
    memcpy(d->words + d->used, text, size);
    d->used += (unsigned)size;
    return true;
}
static void auto_romanize_sheet(struct lyric_sheet *d);
static bool parse(struct lyric_sheet *d, char *in, size_t bytes) {
    if (!bytes || bytes > MAX_BYTES || !utf8(in, bytes)) return false;
    in[bytes] = 0;
    if (bytes >= 3 && !memcmp(in, "\xef\xbb\xbf", 3)) in += 3;
    clear(d);
    int offset = 0;
    bool words = false;
    char *line;
    while ((line = strsep(&in, "\r\n"))) {
        const char *cursor = trim(line);
        if (adjust(cursor, &offset)) continue;
        int ms, first = d->n;
        while ((ms = stamp(&cursor)) >= 0) {
            if (d->n == MAX_CUES) return false;
            d->lines[d->n++] = (struct cue){.ms = ms, .offset = d->used};
        }
        if (d->n == first) continue;
        while (isspace((unsigned char)*cursor))
            ++cursor;
        if (d->n == first + 1 && strchr(cursor, '<')) {
            if (!store_marked(d, &d->lines[first], cursor)) return false;
        } else {
            for (int i = first; i < d->n; i++)
                d->lines[i].offset = d->used;
            if (!store_words(d, cursor)) return false;
        }
        words |= *cursor != 0;
    }
    if (!words) return false;
    for (int i = 0; i < d->n; ++i) {
        struct cue *c = &d->lines[i];
        c->ms = c->ms < offset ? 0 : c->ms - offset;
        if (c->end) c->end = c->end < offset ? 0 : c->end - offset;
    }
    for (unsigned i = 0; i < d->marked; i++) {
        struct lyric_word *w = &d->marks[i];
        w->ms = w->ms < offset ? 0 : w->ms - offset;
        w->end = w->end < offset ? 0 : w->end - offset;
    }
    auto_romanize_sheet(d);
    return true;
}
static void auto_romanize_sheet(struct lyric_sheet *d) {
    char buf[LINE_BYTES];
    struct lyric_word rw[MAX_WORDS];
    for (int i = 0; i < d->n; i++) {
        struct cue *c = &d->lines[i];
        if (!c->roman) {
            const char *src = d->words + c->offset;
            unsigned rn = 0;
            if (pear_romanize_line(src, buf, sizeof buf, c->count ? d->marks + c->first : NULL, c->count, rw, &rn,
                                   MAX_WORDS)) {
                unsigned off = d->used;
                if (store_words(d, buf)) {
                    c->roman = off + 1;
                    if (rn) keep_marks(d, rw, rn, &c->roman_first, &c->roman_count);
                }
            }
        }
        if (c->bg && !c->roman_bg) {
            const char *src = d->words + c->bg - 1;
            unsigned rn = 0;
            if (pear_romanize_line(src, buf, sizeof buf, c->bg_count ? d->marks + c->bg_first : NULL, c->bg_count, rw,
                                   &rn, MAX_WORDS)) {
                unsigned off = d->used;
                if (store_words(d, buf)) {
                    c->roman_bg = off + 1;
                    if (rn) keep_marks(d, rw, rn, &c->roman_bg_first, &c->roman_bg_count);
                }
            }
        }
    }
}
// Static lyrics: plain lines without times, shown as they are.
static bool parse_plain(struct lyric_sheet *d, char *in, size_t bytes) {
    if (!bytes || bytes > MAX_BYTES || !utf8(in, bytes)) return false;
    in[bytes] = 0;
    clear(d);
    d->untimed = true;
    char *line;
    bool words = false;
    while ((line = strsep(&in, "\r\n")) && d->n < MAX_CUES) {
        const char *text = trim(line);
        unsigned offset = d->used;
        if (!store_words(d, text)) continue;
        d->lines[d->n++] = (struct cue){.ms = -1, .offset = offset};
        words |= *text != 0;
    }
    if (!words) return false;
    auto_romanize_sheet(d);
    return true;
}

// Apple's TTML: <p begin end ttm:agent> lines of <span begin end>
// syllables, <span ttm:role="x-bg"> background vocals, and songwriters in
// the head. Only what is shown is kept.
static size_t attribute(const char *tag, const char *end, const char *name, const char **value) {
    size_t n = strlen(name);
    for (const char *p = tag; p + n + 2 < end; p++) {
        if (!isspace((unsigned char)p[-1]) || strncmp(p, name, n) || p[n] != '=' || (p[n + 1] != '"' && p[n + 1] != '\''))
            continue;
        const char *v = p + n + 2, *q = memchr(v, p[n + 1], (size_t)(end - v));
        if (!q) return 0;
        *value = v;
        return (size_t)(q - v);
    }
    return 0;
}
// [[h:]m:]s[.fff], as Apple writes it, in milliseconds.
static int ttml_time(const char *v, size_t n) {
    double total = 0, part = 0, scale = 0;
    for (size_t i = 0; i < n; i++) {
        char ch = v[i];
        if (digit(ch)) {
            if (scale) {
                part += (ch - '0') * scale;
                scale /= 10;
            } else
                part = part * 10 + (ch - '0');
        } else if (ch == '.' && !scale)
            scale = .1;
        else if (ch == ':' && !scale) {
            total = (total + part) * 60;
            part = 0;
        } else if (ch == 's' && i + 1 == n)
            break;
        else
            return -1;
    }
    total += part;
    return n && total * 1000 < MAX_TIME ? (int)lround(total * 1000) : -1;
}
static int tag_time(struct lyric_sheet *d, const char *tag, const char *end, const char *name) {
    const char *v;
    size_t n = attribute(tag, end, name, &v);
    int ms = n ? ttml_time(v, n) : -1;
    if (ms >= 60000 && memchr(v, ':', n) && d->precise_count < MAX_MARKS) {
        double seconds = ms % 60000 / 1000.0 + (ms / 60000 % 60) * 60 + (ms / 3600000) * 3600;
        if (seconds != ms / 1000.0) d->precise[d->precise_count++] = seconds;
    }
    return ms;
}
static int time_order(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
double lyrics_render_ms(const struct app *a, int ms) {
    const struct lyric_sheet *d = a->lyrics->sheet;
    unsigned lo = 0, hi = d->precise_count;
    while (lo < hi) {
        unsigned i = lo + (hi - lo) / 2;
        double exact = d->precise[i] * 1000.0;
        long tick = lround(exact);
        if (tick == ms) return exact;
        if (tick < ms) lo = i + 1;
        else hi = i;
    }
    return (ms / 1000.0) * 1000.0;
}
// Appends decoded XML text with whitespace folded to single spaces.
static void append_text(char *dst, size_t *n, const char *s, const char *end) {
    while (s < end) {
        unsigned c = (unsigned char)*s++;
        if (c == '&') {
            const char *semi = memchr(s, ';', (size_t)(end - s) < 12 ? (size_t)(end - s) : 12);
            c = '&';
            if (semi) {
                size_t k = (size_t)(semi - s);
                if (k == 3 && !strncmp(s, "amp", 3)) c = '&';
                else if (k == 2 && !strncmp(s, "lt", 2)) c = '<';
                else if (k == 2 && !strncmp(s, "gt", 2)) c = '>';
                else if (k == 4 && !strncmp(s, "quot", 4)) c = '"';
                else if (k == 4 && !strncmp(s, "apos", 4)) c = '\'';
                else if (k > 1 && *s == '#') c = (unsigned)strtoul(s + 1 + (s[1] == 'x'), NULL, s[1] == 'x' ? 16 : 10);
                s = semi + 1;
            }
            if (c < 32 || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) c = ' ';
        } else if (c < 32)
            c = ' ';
        if (c == ' ' && (!*n || dst[*n - 1] == ' ')) continue;
        if (*n + 5 >= LINE_BYTES) return;
        if (c < 0x80)
            dst[(*n)++] = (char)c;
        else if (c >= 0x80 && c < 0x800 && s[-1] == ';') {
            dst[(*n)++] = (char)(0xc0 | c >> 6);
            dst[(*n)++] = (char)(0x80 | (c & 63));
        } else if (s[-1] == ';' && c < 0x10000) {
            dst[(*n)++] = (char)(0xe0 | c >> 12);
            dst[(*n)++] = (char)(0x80 | (c >> 6 & 63));
            dst[(*n)++] = (char)(0x80 | (c & 63));
        } else if (s[-1] == ';') {
            dst[(*n)++] = (char)(0xf0 | c >> 18);
            dst[(*n)++] = (char)(0x80 | (c >> 12 & 63));
            dst[(*n)++] = (char)(0x80 | (c >> 6 & 63));
            dst[(*n)++] = (char)(0x80 | (c & 63));
        } else
            dst[(*n)++] = (char)c; // a raw UTF-8 byte, copied as it is
    }
}
static bool is_tag(const char *s, const char *name) {
    size_t n = strlen(name);
    return !strncmp(s, name, n) && (isspace((unsigned char)s[n]) || s[n] == '>' || s[n] == '/');
}
struct voice {
    char text[LINE_BYTES];
    size_t n;
    struct lyric_word w[MAX_WORDS];
    unsigned count;
};
static void strip_bg_parens(struct voice *v) {
    while (v->n && v->text[v->n - 1] == ' ') v->n--;
    size_t open_len = 0, close_len = 0;
    if (v->n >= 2 && v->text[0] == '(' && v->text[v->n - 1] == ')') {
        open_len = 1;
        close_len = 1;
    } else if (v->n >= 6 && (unsigned char)v->text[0] == 0xef && (unsigned char)v->text[1] == 0xbc &&
               (unsigned char)v->text[2] == 0x88 && (unsigned char)v->text[v->n - 3] == 0xef &&
               (unsigned char)v->text[v->n - 2] == 0xbc && (unsigned char)v->text[v->n - 1] == 0x89) {
        open_len = 3;
        close_len = 3;
    }
    if (!open_len) return;
    v->n -= close_len;
    while (v->n > open_len && v->text[v->n - 1] == ' ') v->n--;
    size_t drop = open_len;
    while (drop < v->n && v->text[drop] == ' ') drop++;
    if (drop >= v->n) return;
    v->n -= drop;
    memmove(v->text, v->text + drop, v->n);
    v->text[v->n] = 0;
    unsigned out = 0;
    for (unsigned i = 0; i < v->count; i++) {
        struct lyric_word w = v->w[i];
        size_t s = w.at, e = (size_t)w.at + w.len;
        if (e <= drop) continue;
        s = s > drop ? s - drop : 0;
        e -= drop;
        if (e > v->n) e = v->n;
        if (e <= s) continue;
        w.at = (unsigned short)s;
        w.len = (unsigned short)(e - s);
        v->w[out++] = w;
    }
    v->count = out;
}
// Split a trailing inline parenthesized background vocal (e.g.
// "I'll stay afraid in weekday (come what may)") out of lead into bg when the
// TTML omitted <span ttm:role="x-bg">, preserving exact word timestamps.
static void split_trailing_bg(struct voice *lead, struct voice *bg) {
    if (!lead->n || bg->n) return;
    while (lead->n && lead->text[lead->n - 1] == ' ') lead->n--;
    if (lead->n < 5) return;
    size_t end = lead->n;
    bool cjk = false;
    if (lead->text[end - 1] == ')') {
        cjk = false;
    } else if (end >= 6 && (unsigned char)lead->text[end - 3] == 0xef &&
               (unsigned char)lead->text[end - 2] == 0xbc && (unsigned char)lead->text[end - 1] == 0x89) {
        cjk = true;
    } else {
        return;
    }
    int depth = 0;
    size_t open_pos = 0;
    bool found = false;
    if (!cjk) {
        for (size_t i = end; i-- > 0;) {
            if (lead->text[i] == ')')
                depth++;
            else if (lead->text[i] == '(') {
                if (--depth == 0) {
                    open_pos = i;
                    found = true;
                    break;
                }
            }
        }
    } else {
        for (size_t i = end; i >= 3;) {
            if ((unsigned char)lead->text[i - 3] == 0xef && (unsigned char)lead->text[i - 2] == 0xbc &&
                (unsigned char)lead->text[i - 1] == 0x89) {
                depth++;
                i -= 3;
            } else if ((unsigned char)lead->text[i - 3] == 0xef && (unsigned char)lead->text[i - 2] == 0xbc &&
                       (unsigned char)lead->text[i - 1] == 0x88) {
                if (--depth == 0) {
                    open_pos = i - 3;
                    found = true;
                    break;
                }
                i -= 3;
            } else {
                i--;
            }
        }
    }
    // Require real lead text + space before the trailing (...) group.
    if (!found || open_pos < 2 || lead->text[open_pos - 1] != ' ') return;
    if (!lead->count || lead->w[lead->count - 1].at < open_pos) return;
    size_t bglen = end - open_pos;
    if (bglen >= LINE_BYTES) return;
    memcpy(bg->text, lead->text + open_pos, bglen);
    bg->n = bglen;
    bg->text[bg->n] = 0;
    bg->count = 0;
    unsigned kept = 0;
    for (unsigned i = 0; i < lead->count; i++) {
        struct lyric_word w = lead->w[i];
        if ((size_t)w.at >= open_pos) {
            if (bg->count < MAX_WORDS) {
                w.at = (unsigned short)(w.at - open_pos);
                bg->w[bg->count++] = w;
            }
        } else {
            if ((size_t)w.at + w.len > open_pos) w.len = (unsigned short)(open_pos - w.at);
            lead->w[kept++] = w;
        }
    }
    lead->count = kept;
    lead->n = open_pos;
    while (lead->n && lead->text[lead->n - 1] == ' ') lead->n--;
    lead->text[lead->n] = 0;
    if (lead->count) lead->w[lead->count - 1].space = false;
    strip_bg_parens(bg);
    if (bg->n && bg->text[0] >= 'a' && bg->text[0] <= 'z') bg->text[0] = (char)(bg->text[0] - 'a' + 'A');
}
static bool finish_voice(struct lyric_sheet *d, struct voice *v, unsigned *offset, unsigned *first, unsigned *count) {
    while (v->n && v->text[v->n - 1] == ' ') v->n--;
    v->text[v->n] = 0;
    if (!v->n) return false;
    *offset = d->used;
    if (!store_words(d, v->text)) return false;
    if (v->count) keep_marks(d, v->w, v->count, first, count);
    return true;
}
static bool parse_ttml(const struct app *a, struct lyric_sheet *d, char *in, size_t bytes) {
    if (!bytes || bytes > MAX_BYTES || !utf8(in, bytes)) return false;
    in[bytes] = 0;
    clear(d);
    enum { ROLE_NONE = 0, ROLE_BG = 1, ROLE_ROMAN = 2, ROLE_TRANS = 3 };
    // A translation and a transliteration for each of up to 512 lines.
    enum { HEAD_TEXT_MAX = 1024 };
    struct head_entry {
        char for_key[16];
        bool is_trans;
        char text[LINE_BYTES / 2];
        size_t len;
        struct lyric_word w[64];
        unsigned count;
    };
    static struct head_entry head_entries[HEAD_TEXT_MAX];
    int head_n = 0;

    static struct voice voice[2], roman_v[2], trans_v;
    char lead[16] = "", body_agent[16] = "", div_agent[16] = "", writers[160] = "", p_key[16] = "";
    char timing_attr[16] = "";
    size_t written = 0;
    bool in_p = false, in_head = false, writer = false, timed_doc = true;
    bool in_translits = false, in_trans_block = false;
    int cur_head = -1, head_mark = -1;
    bool head_bg = false;
    int p_begin = -1, p_end = -1;
    bool opposite = false;
    bool any_word_marks = false;
    // Open spans: role (lead/bg/roman/trans), bg context, and mark index.
    struct { unsigned char role; bool bg; int mark; } stack[16];
    int depth = 0;
    const char *s = in;
    while (*s) {
        if (*s != '<') {
            const char *e = strchr(s, '<');
            if (!e) e = s + strlen(s);
            if (in_p) {
                unsigned char role = depth ? stack[depth - 1].role : ROLE_NONE;
                bool bg = depth ? stack[depth - 1].bg : false;
                if (role == ROLE_ROMAN) {
                    struct voice *v = &roman_v[bg];
                    size_t before = v->n;
                    append_text(v->text, &v->n, s, e);
                    if (v->n == before + 1 && v->text[before] == ' ' && v->count && stack[depth - 1].mark < 0)
                        v->w[v->count - 1].space = true;
                } else if (role == ROLE_TRANS) {
                    append_text(trans_v.text, &trans_v.n, s, e);
                } else {
                    struct voice *v = &voice[bg];
                    size_t before = v->n;
                    append_text(v->text, &v->n, s, e);
                    // A space between timed spans ends the word before it.
                    if (v->n == before + 1 && v->text[before] == ' ' && v->count && (!depth || stack[depth - 1].mark < 0))
                        v->w[v->count - 1].space = true;
                }
            } else if (cur_head >= 0 && !head_bg) {
                struct head_entry *he = &head_entries[cur_head];
                size_t before = he->len;
                char tmp[LINE_BYTES];
                size_t tn = 0;
                append_text(tmp, &tn, s, e);
                if (he->len + tn < sizeof he->text) {
                    memcpy(he->text + he->len, tmp, tn);
                    he->len += tn;
                    he->text[he->len] = 0;
                }
                if (tn == 1 && tmp[0] == ' ' && before > 0 && he->count && head_mark < 0)
                    he->w[he->count - 1].space = true;
            } else if (writer && written + 3 < sizeof writers) {
                if (written) written += (size_t)snprintf(writers + written, sizeof writers - written, ", ");
                size_t at = written;
                char name[LINE_BYTES];
                size_t n = 0;
                append_text(name, &n, s, e);
                name[n] = 0;
                written = at + (size_t)snprintf(writers + at, sizeof writers - at, "%s", trim(name));
                if (written >= sizeof writers) written = sizeof writers - 1;
            }
            s = e;
            continue;
        }
        const char *e = strchr(s, '>');
        if (!e) break;
        const char *tag = s + 1;
        if (*tag == '/') {
            tag++;
            if (is_tag(tag, "head"))
                in_head = in_translits = in_trans_block = false, cur_head = -1;
            else if (is_tag(tag, "transliterations"))
                in_translits = false, cur_head = -1;
            else if (is_tag(tag, "translations"))
                in_trans_block = false, cur_head = -1;
            else if (is_tag(tag, "text") && cur_head >= 0) {
                struct head_entry *he = &head_entries[cur_head];
                while (he->len && he->text[he->len - 1] == ' ') he->len--;
                he->text[he->len] = 0;
                cur_head = -1;
                head_mark = -1;
                head_bg = false;
            } else if (is_tag(tag, "span") && cur_head >= 0) {
                if (head_mark >= 0 && !head_bg) {
                    struct head_entry *he = &head_entries[cur_head];
                    if ((unsigned)head_mark == he->count && he->count < 64) {
                        if (close_mark(&he->w[head_mark], he->text, he->len)) he->count++;
                    }
                    head_mark = -1;
                }
                head_bg = false;
            } else if (is_tag(tag, "songwriter"))
                writer = false;
            else if (in_p && is_tag(tag, "span") && depth) {
                depth--;
                int m = stack[depth].mark;
                unsigned char role = stack[depth].role;
                bool bg = stack[depth].bg;
                if (role == ROLE_ROMAN) {
                    struct voice *v = &roman_v[bg];
                    if (m >= 0 && (unsigned)m + 1 == v->count + 1 && close_mark(&v->w[m], v->text, v->n))
                        v->count++;
                } else if (role != ROLE_TRANS) {
                    struct voice *v = &voice[bg];
                    if (m >= 0 && (unsigned)m + 1 == v->count + 1 && close_mark(&v->w[m], v->text, v->n))
                        v->count++;
                }
            } else if (is_tag(tag, "div") && !in_head) {
                div_agent[0] = 0;
            } else if (is_tag(tag, "body")) {
                body_agent[0] = 0;
            } else if (in_p && is_tag(tag, "p")) {
                in_p = false;
                struct cue c = {.ms = p_begin};
                // An open word runs to the next syllable in its own voice.
                // Resolve it before folding or separating backing vocals.
                for (int k = 0; k < 4; k++) {
                    struct voice *v = k < 2 ? &voice[k] : &roman_v[k - 2];
                    for (unsigned i = 0; i < v->count; ++i) {
                        struct lyric_word *word = &v->w[i];
                        int until = i + 1 < v->count ? v->w[i + 1].ms : p_end;
                        if (word->end < 0) word->end = until >= 0 ? until : word->ms + 300;
                        if (word->end < word->ms) word->end = word->ms;
                    }
                }
                strip_bg_parens(&voice[1]);
                // In a line-synced document parentheses are part of the line.
                // Only separate an implicit backing voice when it has timing.
                if (a->controls && a->controls->view.cider_parens_bg && voice[0].count && strcasecmp(timing_attr, "Line"))
                    split_trailing_bg(&voice[0], &voice[1]);
                if (!finish_voice(d, &voice[0], &c.offset, &c.first, &c.count)) {
                    // A line of only background vocals takes the lead.
                    voice[0] = voice[1];
                    voice[1].n = voice[1].count = 0;
                    if (!finish_voice(d, &voice[0], &c.offset, &c.first, &c.count)) goto next;
                }
                unsigned off;
                if (finish_voice(d, &voice[1], &off, &c.bg_first, &c.bg_count)) c.bg = off + 1;
                if (finish_voice(d, &roman_v[0], &off, &c.roman_first, &c.roman_count)) c.roman = off + 1;
                if (finish_voice(d, &roman_v[1], &off, &c.roman_bg_first, &c.roman_bg_count)) c.roman_bg = off + 1;
                if (finish_voice(d, &trans_v, &off, NULL, NULL)) c.trans = off + 1;
                if (c.count || c.bg_count) any_word_marks = true;
                COPY(c.key, p_key);
                if (c.ms < 0 && c.count) c.ms = d->marks[c.first].ms;
                c.end = p_end > 0 ? p_end : c.count ? d->marks[c.first + c.count - 1].end : 0;
                // Widen the cue before indexing or inserting rests. A backing
                // voice may begin before the lead or finish after it.
                for (int side = 0; side < 2; ++side) {
                    unsigned first = side ? c.bg_first : c.first, count = side ? c.bg_count : c.count;
                    for (unsigned j = 0; j < count; j++) {
                        const struct lyric_word *word = &d->marks[first + j];
                        if (c.ms < 0 || word->ms < c.ms) c.ms = word->ms;
                        if (word->end > c.end) c.end = word->end;
                    }
                }
                c.opposite = opposite;
                if (c.ms < 0) timed_doc = false;
                if (d->n < MAX_CUES) d->lines[d->n++] = c;
            }
        } else if (*tag == '?' || *tag == '!') {
        } else if (is_tag(tag, "tt")) {
            const char *tv;
            size_t tn = attribute(tag, e, "itunes:timing", &tv);
            if (tn && tn < sizeof timing_attr) memcpy(timing_attr, tv, tn), timing_attr[tn] = 0;
        } else if (is_tag(tag, "head")) {
            in_head = e[-1] != '/';
        } else if (in_head && is_tag(tag, "transliterations")) {
            in_translits = e[-1] != '/';
        } else if (in_head && is_tag(tag, "translations")) {
            in_trans_block = e[-1] != '/';
        } else if (in_head && (in_translits || in_trans_block) && is_tag(tag, "text") && e[-1] != '/' &&
                   head_n < HEAD_TEXT_MAX) {
            const char *fk;
            size_t fn = attribute(tag, e, "for", &fk);
            if (fn && fn < sizeof head_entries[0].for_key) {
                struct head_entry *he = &head_entries[head_n];
                memset(he, 0, sizeof *he);
                memcpy(he->for_key, fk, fn);
                he->is_trans = in_trans_block;
                cur_head = head_n++;
                head_mark = -1;
                head_bg = false;
            }
        } else if (cur_head >= 0 && is_tag(tag, "span") && e[-1] != '/') {
            const char *role;
            size_t rn = attribute(tag, e, "ttm:role", &role);
            if (rn == 4 && !strncmp(role, "x-bg", 4)) {
                head_bg = true;
            } else if (!head_bg && !head_entries[cur_head].is_trans) {
                int begin = tag_time(d, tag, e, "begin"), end = tag_time(d, tag, e, "end");
                struct head_entry *he = &head_entries[cur_head];
                if (begin >= 0 && he->count < 64) {
                    head_mark = (int)he->count;
                    he->w[head_mark] = (struct lyric_word){begin, end > begin ? end : begin + 300,
                                                           (unsigned short)he->len, 0, false};
                }
            }
        } else if (in_head && is_tag(tag, "songwriter")) {
            writer = e[-1] != '/';
        } else if (is_tag(tag, "body") && !in_head) {
            const char *agent;
            size_t n = attribute(tag, e, "ttm:agent", &agent);
            if (n && n < sizeof body_agent) memcpy(body_agent, agent, n), body_agent[n] = 0;
            else body_agent[0] = 0;
        } else if (is_tag(tag, "div") && !in_head) {
            const char *agent;
            size_t n = attribute(tag, e, "ttm:agent", &agent);
            if (n && n < sizeof div_agent) memcpy(div_agent, agent, n), div_agent[n] = 0;
            else div_agent[0] = 0;
        } else if (is_tag(tag, "p") && !in_head) {
            in_p = e[-1] != '/';
            depth = 0;
            voice[0].n = voice[0].count = voice[1].n = voice[1].count = 0;
            roman_v[0].n = roman_v[0].count = roman_v[1].n = roman_v[1].count = 0;
            trans_v.n = trans_v.count = 0;
            p_begin = tag_time(d, tag, e, "begin");
            p_end = tag_time(d, tag, e, "end");
            const char *kv;
            size_t kn = attribute(tag, e, "itunes:key", &kv);
            if (kn && kn < sizeof p_key)
                memcpy(p_key, kv, kn), p_key[kn] = 0;
            else
                p_key[0] = 0;
            const char *agent;
            size_t n = attribute(tag, e, "ttm:agent", &agent);
            char who[16] = "";
            if (n && n < sizeof who) memcpy(who, agent, n), who[n] = 0;
            else if (*div_agent) COPY(who, div_agent);
            else if (*body_agent) COPY(who, body_agent);
            // Match Spicy Lyrics ttml/parser.ts: v1/v1000 stay lead, v2/v2000 are
            // always OppositeAligned even when v2 sings first.
            if (!strcmp(who, "v1") || !strcmp(who, "v1000")) {
                if (!strcmp(who, "v1")) COPY(lead, "v1");
                opposite = false;
            } else if (!strcmp(who, "v2") || !strcmp(who, "v2000")) {
                opposite = true;
            } else if (*who) {
                if (!*lead) COPY(lead, who);
                opposite = strcmp(who, lead) != 0;
            } else {
                opposite = false;
            }
        } else if (in_p && is_tag(tag, "span") && e[-1] != '/' && depth < 16) {
            const char *role;
            size_t n = attribute(tag, e, "ttm:role", &role);
            unsigned char parent_role = depth ? stack[depth - 1].role : ROLE_NONE;
            bool bg = (depth && stack[depth - 1].bg) || (n == 4 && !strncmp(role, "x-bg", 4));
            unsigned char r = parent_role;
            if (n == 7 && !strncmp(role, "x-roman", 7))
                r = ROLE_ROMAN;
            else if (n == 13 && !strncmp(role, "x-translation", 13))
                r = ROLE_TRANS;
            else if (n == 4 && !strncmp(role, "x-bg", 4))
                r = ROLE_BG;
            int begin = tag_time(d, tag, e, "begin"), end = tag_time(d, tag, e, "end");
            int mark = -1;
            if (r == ROLE_ROMAN) {
                struct voice *v = &roman_v[bg];
                if (begin >= 0 && v->count < MAX_WORDS) {
                    mark = (int)v->count;
                    v->w[mark] = (struct lyric_word){begin, end,
                                                      (unsigned short)v->n, 0, false};
                }
            } else if (r != ROLE_TRANS) {
                struct voice *v = &voice[bg];
                if (begin >= 0 && v->count < MAX_WORDS) {
                    mark = (int)v->count;
                    v->w[mark] = (struct lyric_word){begin, end,
                                                      (unsigned short)v->n, 0, false};
                }
            }
            stack[depth].role = r;
            stack[depth].bg = bg;
            stack[depth++].mark = mark;
        }
    next:
        s = e + 1;
    }
    if (!d->n) return false;

    // Attach <head> transliterations / translations matched by itunes:key.
    for (int i = 0; i < head_n; i++) {
        const struct head_entry *he = &head_entries[i];
        if (!he->len) continue;
        for (int j = 0; j < d->n; j++) {
            struct cue *c = &d->lines[j];
            if (!c->key[0] || strcmp(c->key, he->for_key)) continue;
            if (he->is_trans && !c->trans) {
                unsigned off = d->used;
                if (store_words(d, he->text)) c->trans = off + 1;
            } else if (!he->is_trans && !c->roman) {
                unsigned off = d->used;
                if (store_words(d, he->text)) {
                    c->roman = off + 1;
                    if (he->count) keep_marks(d, he->w, he->count, &c->roman_first, &c->roman_count);
                }
            }
            break;
        }
    }

    if (!strcasecmp(timing_attr, "None") || !timed_doc) {
        // Untimed documents are static lyrics.
        d->untimed = true;
        d->mode = LYRIC_STATIC;
        for (int i = 0; i < d->n; i++) d->lines[i].ms = -1;
        d->marked = 0;
        for (int i = 0; i < d->n; i++) {
            d->lines[i].count = d->lines[i].bg_count = 0;
            d->lines[i].roman_count = d->lines[i].roman_bg_count = 0;
        }
    } else if (!strcasecmp(timing_attr, "Word") || (timing_attr[0] == 0 && any_word_marks)) {
        d->mode = LYRIC_SYLLABLE;
    } else {
        d->mode = LYRIC_LINE;
    }
    qsort(d->precise, d->precise_count, sizeof *d->precise, time_order);
    if (*writers) snprintf(d->credit, sizeof d->credit, "Written by %s", writers);
    auto_romanize_sheet(d);
    return true;
}
static int compare(const void *left, const void *right) {
    const struct cue *a = left, *b = right;
    if (a->ms != b->ms) return a->ms - b->ms;
    return (int)a->offset - (int)b->offset;
}
static void index_lines(struct lyrics *l) {
    // Automatic upgrades and replacement files can also change every line
    // without changing the edit revision or even the number of lines.
    ++l->generation;
    struct lyric_sheet *d = l->sheet;
    qsort(d->lines, d->n, sizeof *d->lines, compare);
    l->groups = 0;
    char *out = l->joined;
    for (int i = 0; i < d->n;) {
        int ms = d->lines[i].ms;
        const char *start = out;
        l->head[l->groups] = i;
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
        } while (i < d->n && d->lines[i].ms == ms && !d->untimed);
        *out++ = 0;
    }
}
int lyrics_count(const struct app *a) { return a->lyrics ? a->lyrics->groups : 0; }
int lyrics_current(const struct app *a) {
    return a->lyrics && !a->lyrics->sheet->untimed ? cue_at(a->lyrics->times, a->lyrics->groups, a->position)
                                                   : -1;
}
static const struct cue *line_cue(const struct app *a, int index) {
    return index < 0 || index >= lyrics_count(a) ? NULL : &a->lyrics->sheet->lines[a->lyrics->head[index]];
}
int lyrics_words(const struct app *a, int index, bool background, const struct lyric_word **out) {
    const struct cue *c = line_cue(a, index);
    unsigned n = !c ? 0 : background ? c->bg_count : c->count;
    *out = n ? a->lyrics->sheet->marks + (background ? c->bg_first : c->first) : NULL;
    return (int)n;
}
const char *lyrics_background(const struct app *a, int index) {
    const struct cue *c = line_cue(a, index);
    return c && c->bg ? a->lyrics->sheet->words + c->bg - 1 : "";
}
const char *lyrics_romanized(const struct app *a, int index, bool background) {
    const struct cue *c = line_cue(a, index);
    unsigned off = !c ? 0 : background ? c->roman_bg : c->roman;
    return off ? a->lyrics->sheet->words + off - 1 : "";
}
int lyrics_romanized_words(const struct app *a, int index, bool background, const struct lyric_word **out) {
    const struct cue *c = line_cue(a, index);
    unsigned n = !c ? 0 : background ? c->roman_bg_count : c->roman_count;
    *out = n ? a->lyrics->sheet->marks + (background ? c->roman_bg_first : c->roman_first) : NULL;
    return (int)n;
}
const char *lyrics_translation(const struct app *a, int index) {
    const struct cue *c = line_cue(a, index);
    return c && c->trans ? a->lyrics->sheet->words + c->trans - 1 : "";
}
enum lyric_mode lyrics_mode(const struct app *a) {
    if (!a->lyrics || !a->lyrics->groups) return LYRIC_STATIC;
    const struct lyric_sheet *s = a->lyrics->sheet;
    if (s->untimed) return LYRIC_STATIC;
    if (s->mode != LYRIC_STATIC) return s->mode;
    return s->marked ? LYRIC_SYLLABLE : LYRIC_LINE;
}
double lyrics_end(const struct app *a, int index) {
    const struct cue *c = line_cue(a, index);
    return c && c->end > c->ms ? c->end / 1000.0 : -1;
}
bool lyrics_opposite(const struct app *a, int index) {
    const struct cue *c = line_cue(a, index);
    return c && c->opposite;
}
const char *lyrics_provider(const struct app *a) {
    return a->lyrics && a->lyrics->groups ? a->lyrics->source : "";
}
const char *lyrics_writers(const struct app *a) {
    return a->lyrics && a->lyrics->groups ? a->lyrics->sheet->credit : "";
}
const char *lyrics_credit(const struct app *a) {
    static char credit[256];
    const struct lyrics *l = a->lyrics;
    if (!l || !l->groups) return "";
    const char *by = l->sheet->credit;
    if (*l->source)
        snprintf(credit, sizeof credit, "Lyrics from %s%s%s", l->source, *by ? " · " : "", by);
    else
        snprintf(credit, sizeof credit, "%s", by);
    return credit;
}
const char *lyrics_text(const struct app *a, int index) {
    return index < 0 || index >= lyrics_count(a) ? "" : a->lyrics->text[index];
}
double lyrics_time(const struct app *a, int index) {
    return index < 0 || index >= lyrics_count(a) || a->lyrics->times[index] < 0 ? -1
                                                                               : a->lyrics->times[index] / 1000.0;
}

static bool lrc_path(const char *path) {
    if (!path || *path != '/') return false;
    size_t n = strnlen(path, PATH_MAX);
    return n > 5 && n < PATH_MAX && (!strcasecmp(path + n - 4, ".lrc") || !strcasecmp(path + n - 5, ".ttml"));
}
// TTML starts with markup; LRC with a time or a tag in brackets.
static bool read_any(const struct app *a, struct lyric_sheet *d, char *in, size_t bytes) {
    size_t i = bytes >= 3 && !memcmp(in, "\xef\xbb\xbf", 3) ? 3 : 0;
    while (i < bytes && isspace((unsigned char)in[i])) i++;
    return i < bytes && in[i] == '<' ? parse_ttml(a, d, in + i, bytes - i) : parse(d, in, bytes);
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
// Where a song's lyrics come from, best first. A kept copy of LyricsPlus
// word timing comes first: it was kept only after it matched Apple's lines,
// or when Apple had none. Apple Music's own lyrics win over anything else:
// a kept copy of them, then Apple itself, word by word before line by line.
// Only when Apple has none do a file beside the song, an older saved copy,
// LyricsPlus and LRCLIB follow. When a kept or Apple copy is line-synced or
// static, LyricsPlus is still tried to upgrade it.
enum { FIND_LP_COPY, FIND_COPY, FIND_APPLE, FIND_LEGACY, FIND_LRC, FIND_TTML, FIND_SAVED,
       FIND_LYRICSPLUS, FIND_LRCLIB, FIND_DONE };
enum { KEPT_APPLE = 1, KEPT_LP };
// Apple's lyrics are kept three days, as Spicy Lyrics keeps them.
enum { COPY_SECONDS = 3 * 24 * 3600 };
static bool apple_start(struct app *a);
static bool lyricsplus_start(struct app *a, bool (*get)(struct app *, const char *, int, unsigned), bool quiet);
static bool lookup(struct app *a, bool (*get)(struct app *, const char *, int, unsigned), bool quiet);
static bool apple_song(const struct song *s) {
    return !s->video && *s->id && s->id[0] != '0' && strspn(s->id, "0123456789") == strlen(s->id) &&
           strlen(s->id) < 21;
}
static bool sidecar(struct app *a, const char *ext) {
    const char *path = a->current.path, *dot = path ? strrchr(path, '.') : NULL;
    char name[PATH_MAX];
    if (!dot || dot - path >= PATH_MAX - 6) return false;
    memcpy(name, path, (size_t)(dot - path));
    strcpy(name + (dot - path), ext);
    return schedule(a, name, false);
}
// Reads a kept copy younger than three days; an older one is removed.
static bool kept(struct app *a, const char *path, unsigned char kind) {
    struct stat st;
    if (!*path || lstat(path, &st) || !S_ISREG(st.st_mode)) return false;
    if (time(NULL) - st.st_mtime > COPY_SECONDS) {
        unlink(path);
        return false;
    }
    if (!schedule(a, path, false)) return false;
    a->lyrics->from_copy = kind;
    return true;
}
static void kept_path(struct app *, char *, size_t, const char *, const char *, const char *);
static void find_next(struct app *a) {
    struct lyrics *l = a->lyrics;
    if (!l || !*l->key || l->edited || l->sheet->n) return;
    const struct song *s = &a->current;
    while (l->find < FIND_DONE) {
        switch (l->find++) {
        case FIND_LP_COPY:
            if (kept(a, l->lp_copy, KEPT_LP)) return;
            break;
        case FIND_COPY:
            if (kept(a, l->copy, KEPT_APPLE)) return;
            break;
        case FIND_APPLE:
            if (apple_start(a)) return;
            break;
        case FIND_LEGACY:
            // While offline or if Apple has no result, a still-fresh copy
            // from before localization can preserve the original word timing.
            if (apple_song(s)) {
                kept_path(a, l->copy, sizeof l->copy, "apple", s->id, ".ttml");
                if (kept(a, l->copy, KEPT_APPLE)) return;
            }
            break;
        case FIND_LRC:
            if (s->path && sidecar(a, ".lrc")) return;
            break;
        case FIND_TTML:
            if (s->path && sidecar(a, ".ttml")) return;
            break;
        case FIND_SAVED:
            if (*l->cache && schedule(a, l->cache, false)) return;
            break;
        case FIND_LYRICSPLUS:
            if (auto_lyrics(a) && !s->path && !l->lp_tried && lyricsplus_start(a, fetch, true)) return;
            break;
        case FIND_LRCLIB:
            if (auto_lyrics(a) && !s->path && lookup(a, fetch, true)) return;
            break;
        }
    }
}
static void kept_path(struct app *a, char *out, size_t cap, const char *kind, const char *value, const char *ext) {
    char key[PATH_MAX + 16];
    unsigned char digest[SHA256_DIGEST_LENGTH];
    *out = 0;
    snprintf(key, sizeof key, "%s/%s", kind, value);
    if (!a->root[0] || !SHA256((const unsigned char *)key, strlen(key), digest)) return;
    char hex[65];
    for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    int n = snprintf(out, cap, "%s/lyrics/%s%s", a->root, hex, ext);
    if (n < 0 || (size_t)n >= cap) *out = 0;
}
static const char *lyric_track_key(const struct app *a) {
    const struct song *s = &a->current;
    if (!a->have_song || s->video) return "";
    if (s->path) return s->path;
    return strspn(s->id, "0123456789") == strlen(s->id) ? s->id : "";
}
unsigned lyrics_generation(const struct app *a) {
    const struct lyrics *l = a->lyrics;
    return l && l->groups && *l->key && !strcmp(l->key, lyric_track_key(a)) ? l->generation : 0;
}
void lyrics_track(struct app *a) {
    if (!a->have_song && !a->lyrics) return;
    if (!ensure(a)) return;
    struct lyrics *l = a->lyrics;
    const struct song *s = &a->current;
    const char *value = lyric_track_key(a);
    if (!strcmp(value, l->key)) return;
    COPY(l->key, value);
    l->pending = l->edited = l->lyricsplus = l->lp_tried = false;
    l->from_copy = 0;
    ++l->revision;
    l->stale = l->reading;
    l->next[0] = l->cache[0] = l->copy[0] = l->lp_copy[0] = l->source[0] = 0;
    l->find = FIND_LP_COPY;
    clear(l->sheet);
    l->groups = 0;
    a->dirty = true;
    if (!*value) return;
    kept_path(a, l->cache, sizeof l->cache, s->path ? "source" : "catalog", value, ".lrc");
    if (apple_song(s)) {
        // Apple's copy holds translations into the system's language, so a
        // change of language asks Apple again.
        char language[LYRIC_LANGUAGE], localized[sizeof s->id + LYRIC_LANGUAGE + 1];
        lyric_language(language);
        snprintf(localized, sizeof localized, "%s/%s", s->id, language);
        kept_path(a, l->copy, sizeof l->copy, "apple", localized, ".ttml");
        kept_path(a, l->lp_copy, sizeof l->lp_copy, "lyricsplus", s->id, ".ttml");
    }
    find_next(a);
}
// Keeps lyrics for the song, written whole before they replace an older
// copy, so a reader never sees half a file.
static void keep_copy(struct app *a, const char *path, const char *ttml, size_t n) {
    if (!*path) return;
    char dir[PATH_MAX], temp[PATH_MAX + 8];
    if (snprintf(dir, sizeof dir, "%s/lyrics", a->root) >= (int)sizeof dir) return;
    mkdir(dir, 0700);
    if (snprintf(temp, sizeof temp, "%s.part", path) >= (int)sizeof temp) return;
    FILE *f = fopen(temp, "wx");
    if (!f) return;
    bool ok = fwrite(ttml, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (!ok || rename(temp, path)) unlink(temp);
}
// Removes every kept copy of lyrics and looks up the song in play again.
int lyrics_forget(struct app *a) {
    char dir[PATH_MAX];
    int removed = 0;
    if (a->root[0] && snprintf(dir, sizeof dir, "%s/lyrics", a->root) < (int)sizeof dir) {
        DIR *d = opendir(dir);
        for (struct dirent *e; d && (e = readdir(d));) {
            size_t n = strlen(e->d_name);
            bool kept = n == 68 && !strcmp(e->d_name + 64, ".lrc");
            kept |= (n == 69 && !strcmp(e->d_name + 64, ".ttml")) || (n == 74 && !strcmp(e->d_name + 64, ".ttml.part"));
            if (kept && e->d_type != DT_DIR && !unlinkat(dirfd(d), e->d_name, 0)) removed++;
        }
        if (d) closedir(d);
    }
    lyrics_reload(a);
    return removed;
}
// Drops the song's lyrics from memory so they load again.
void lyrics_reload(struct app *a) {
    struct lyrics *l = a->lyrics;
    if (!l || l->edited) return;
    l->key[0] = 0;
    l->apple = false;
    lyrics_track(a);
}

bool lyrics_load(struct app *a, const char *path) {
    if (!ensure(a)) return false;
    lyrics_track(a);
    if (!a->lyrics->key[0]) return note(a, "Choose a song first.");
    if (!schedule(a, path, true))
        return note(a, "Choose a regular .lrc file up to 256 KiB using its absolute path.");
    a->lyrics->pending = false;
    a->lyrics->lyricsplus = false;
    a->lyrics->lp_tried = true;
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
    struct lyric_sheet *d = l->sheet;
    if (d->untimed && d->n) return note(a, "These lyrics have no times. Load timed lyrics to add cues.");
    d->untimed = false;
    unsigned offset = d->used;
    const char *cursor = line;
    if (!line || !*line || d->n >= MAX_CUES || !utf8(line, strlen(line)) || stamp(&cursor) >= 0 ||
        !store_words(d, line))
        return note(a, "Choose a plain lyric line of 1–1,024 characters.");
    d->lines[d->n++] = (struct cue){.ms = (int)lround(a->position * 1000), .offset = offset};
    l->edited = true;
    ++l->revision;
    index_lines(l);
    note(a, "Added cue. Export before changing tracks.");
    return true;
}
bool lyrics_save(struct app *a, const char *path) {
    struct lyrics *l = a->lyrics;
    if (!l || !l->sheet->n || l->sheet->untimed) return note(a, "Add or load timed lyrics first.");
    if (!lrc_path(path) || strcasecmp(path + strlen(path) - 4, ".lrc"))
        return note(a, "Enter a new absolute path ending in .lrc.");
    if (l->writing) return note(a, "Wait for the previous export.");
    size_t n = 0;
    for (int i = 0; i < l->sheet->n; ++i) {
        struct cue *c = l->sheet->lines + i;
        int ms = c->ms;
        if (ms >= MAX_TIME) return note(a, "Cue time exceeds the LRC limit.");
        const char *words = l->sheet->words + c->offset;
        int len = snprintf(l->output + n, sizeof l->output - n, "[%02d:%02d.%03d]", ms / 60000, ms / 1000 % 60,
                           ms % 1000);
        if (len < 0 || (size_t)len > MAX_BYTES - n) return note(a, "Lyrics exceed 256 KiB.");
        n += (size_t)len;
        // Word timing goes out as enhanced LRC: <mm:ss.xxx> before each word
        // and after the last.
        size_t at = 0, size = strlen(words);
        for (unsigned k = 0; k <= c->count; k++) {
            const struct lyric_word *w = l->sheet->marks + c->first + k;
            size_t upto = k < c->count ? w->at : size;
            int stamp_ms = k < c->count ? w->ms : c->count ? w[-1].end : -1;
            len = snprintf(l->output + n, sizeof l->output - n, "%.*s", (int)(upto - at), words + at);
            if (len < 0 || (size_t)len > MAX_BYTES - n) return note(a, "Lyrics exceed 256 KiB.");
            n += (size_t)len;
            at = upto;
            if (stamp_ms < 0 || stamp_ms >= MAX_TIME) continue;
            len = snprintf(l->output + n, sizeof l->output - n, "<%02d:%02d.%03d>", stamp_ms / 60000,
                           stamp_ms / 1000 % 60, stamp_ms % 1000);
            if (len < 0 || (size_t)len > MAX_BYTES - n) return note(a, "Lyrics exceed 256 KiB.");
            n += (size_t)len;
        }
        if (n + 1 > MAX_BYTES) return note(a, "Lyrics exceed 256 KiB.");
        l->output[n++] = '\n';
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
        } else if (result > 0 && l->from_copy == KEPT_APPLE &&
                   memmem(l->input, (size_t)result, "lyricsplus", 10)) {
            // LyricsPlus words were once kept as Apple's, unchecked: such a
            // copy is dropped and Apple asked again.
            unlink(l->copy);
        } else if (result > 0 && read_any(a, l->temp, l->input, (size_t)result)) {
            struct lyric_sheet *old = l->sheet;
            l->sheet = l->temp;
            l->temp = old;
            index_lines(l);
            l->edited = false;
            unsigned char was_copy = l->from_copy;
            if (was_copy) COPY(l->source, was_copy == KEPT_LP ? "LyricsPlus" : "Apple Music");
            else l->source[0] = 0;
            l->from_copy = 0;
            a->dirty = true;
            if (l->manual) {
                note(a, "Loaded timed lyrics.");
            } else if (was_copy) {
                l->find = FIND_DONE;
                if (l->sheet->mode != LYRIC_SYLLABLE && auto_lyrics(a) && !l->lp_tried)
                    lyricsplus_start(a, fetch, true);
            }
            return;
        } else if (l->manual) {
            note(a, "Choose UTF-8 lyrics with timestamps such as [00:12.34] Words.");
            return;
        }
        l->from_copy = 0;
        find_next(a);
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
// Apple's own lyrics: word by word, then by line. The rest follow only
// when Apple has none.
static void apple_done(void *opaque, json_t *page) {
    struct app *a = opaque;
    struct lyrics *l = a->lyrics;
    if (!l || !l->apple) return;
    l->apple = false;
    if (l->apple_revision != l->revision || l->reading || l->edited || l->sheet->n) return;
    json_t *value = json_object_get(page, "ttml");
    size_t n = json_string_length(value);
    if (n && n <= MAX_BYTES) {
        memcpy(l->input, json_string_value(value), n);
        if (parse_ttml(a, l->temp, l->input, n)) {
            struct lyric_sheet *old = l->sheet;
            l->sheet = l->temp;
            l->temp = old;
            index_lines(l);
            COPY(l->source, "Apple Music");
            keep_copy(a, l->copy, json_string_value(value), n);
            a->dirty = true;
            if (l->sheet->mode != LYRIC_SYLLABLE && auto_lyrics(a) && !l->lp_tried)
                lyricsplus_start(a, fetch, true);
            return;
        }
    }
    if (l->apple_words && a->ff && firefox_lyrics(a->ff, l->apple_id, false, apple_done, a)) {
        l->apple = true;
        l->apple_words = false;
        return;
    }
    find_next(a);
}
static bool apple_start(struct app *a) {
    struct lyrics *l = a->lyrics;
    const struct song *s = &a->current;
    if (!auto_lyrics(a) || !a->ff || a->offline || a->native_test || l->apple || !apple_song(s) ||
        strlen(s->id) >= sizeof l->apple_id || !firefox_lyrics(a->ff, s->id, true, apple_done, a))
        return false;
    l->apple = l->apple_words = true;
    l->apple_revision = l->revision;
    COPY(l->apple_id, s->id);
    return true;
}
bool lyrics_lookup(struct app *a, bool (*get)(struct app *, const char *, int, unsigned)) {
    return lookup(a, get, false);
}
bool lyrics_lookup_syllables(struct app *a, bool (*get)(struct app *, const char *, int, unsigned)) {
    return lyricsplus_start(a, get, false);
}
static bool lyricsplus_start(struct app *a, bool (*get)(struct app *, const char *, int, unsigned), bool quiet) {
    if (!get || a->offline || a->guest || a->native_test || !ensure(a))
        return quiet ? false : note(a, "Online syllable lyric lookup unavailable.");
    lyrics_track(a);
    struct lyrics *l = a->lyrics;
    const struct song *s = &a->current;
    if (l->pending || l->reading || l->edited) return false;
    if (!*l->key || s->path || s->video || s->id[0] == '0' || strlen(s->id) > 20 ||
        !field(l->query.title, sizeof l->query.title, s->name) || !*l->query.title ||
        !field(l->query.artist, sizeof l->query.artist, s->artist) || !*l->query.artist ||
        !field(l->query.album, sizeof l->query.album, s->album))
        return quiet ? false : note(a, "Choose an Apple Music catalog song for LyricsPlus.");
    double seconds = a->duration > 0 ? a->duration : s->duration;
    l->query.seconds = seconds >= 1 && seconds <= 3600 ? (int)nearbyint(seconds) : 0;
    char url[2048], duration[32] = "";
    if (l->query.seconds) snprintf(duration, sizeof duration, "&duration=%d", l->query.seconds);
    char *title = curl_easy_escape(NULL, l->query.title, 0);
    char *artist = curl_easy_escape(NULL, l->query.artist, 0);
    char *album = curl_easy_escape(NULL, l->query.album, 0);
    int n = title && artist && album
                ? snprintf(url, sizeof url,
                           "https://lyricsplus.binimum.org/v1/ttml/get?title=%s&artist=%s%s%s%s", title,
                           artist, *album ? "&album=" : "", album, duration)
                : -1;
    curl_free(title);
    curl_free(artist);
    curl_free(album);
    l->lp_tried = true;
    if (n < 0 || (size_t)n >= sizeof url || !get(a, url, LRC_LOOKUP, ++l->version))
        return quiet ? false : note(a, "Could not start LyricsPlus lookup.");
    l->pending = true;
    l->lyricsplus = true;
    l->quiet = quiet;
    l->searched = false;
    if (!quiet) note(a, "Searching LyricsPlus…");
    return true;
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
    l->lyricsplus = false;
    say(a, "Searching LRCLIB…");
    return true;
}
static bool matches(json_t *obj, const char *key, const char *expected) {
    const char *s = json_string_value(json_object_get(obj, key));
    char value[240];
    return s && field(value, sizeof value, s) && !strcasecmp(expected, value);
}
static json_t *best(json_t *list, const struct lyrics *l);
// LyricsPlus may take a song's word timing from another source than the
// lines it would replace, and some are far off. Its words replace timed
// lines only when they agree: the opening letters of each line are found
// among the words, in order, and four in five of those start within a
// second of the line. Letters and digits are compared, lower case, with
// other UTF-8 bytes as they are, so spacing and punctuation do not count.
enum { FOLD_BYTES = 65536, NEEDLE = 16, LOOK_AHEAD = 1024, AGREE_MS = 1000 };
static size_t fold(char *out, size_t cap, const char *s, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n && k < cap; ++i) {
        unsigned char ch = (unsigned char)s[i];
        if (ch >= 0x80 || isalnum(ch)) out[k++] = (char)(ch < 0x80 ? tolower(ch) : ch);
    }
    return k;
}
static bool agrees(const struct lyric_sheet *lines, const struct lyric_sheet *words) {
    char *text = malloc(FOLD_BYTES);
    int *ms = malloc(FOLD_BYTES * sizeof *ms);
    bool ok = false;
    if (!text || !ms) goto done;
    size_t n = 0;
    for (int i = 0; i < words->n; ++i) {
        const struct cue *c = &words->lines[i];
        for (unsigned j = 0; j < c->count; ++j) {
            const struct lyric_word *w = &words->marks[c->first + j];
            size_t k = fold(text + n, FOLD_BYTES - n, words->words + c->offset + w->at, w->len);
            for (size_t m = 0; m < k; ++m) ms[n + m] = w->ms;
            n += k;
        }
    }
    int tried = 0, found = 0, close = 0;
    size_t from = 0;
    for (int i = 0; i < lines->n; ++i) {
        const struct cue *c = &lines->lines[i];
        if (i && c->ms == lines->lines[i - 1].ms) continue; // a translation of the line before
        const char *s = lines->words + c->offset;
        char needle[NEEDLE];
        size_t k = fold(needle, sizeof needle, s, strlen(s));
        if (k < 4) continue;
        ++tried;
        size_t span = n - from < LOOK_AHEAD ? n - from : LOOK_AHEAD;
        const char *hit = memmem(text + from, span, needle, k);
        if (!hit) continue;
        size_t at = (size_t)(hit - text);
        ++found;
        close += abs(ms[at] - c->ms) <= AGREE_MS;
        from = at + k;
    }
    ok = tried < 3 || (found * 2 >= tried && close * 5 >= found * 4);
done:
    free(text);
    free(ms);
    return ok;
}
void lyrics_received(struct app *a, unsigned version, const unsigned char *data, size_t len) {
    struct lyrics *l = a->lyrics;
    if (!l || !l->pending || version != l->version) return;
    lyrics_track(a);
    if (!l->pending) return;
    l->pending = false;
    bool from_lp = l->lyricsplus;
    l->lyricsplus = false;
    if (from_lp) {
        if (a->offline || a->guest || a->native_test || l->reading || l->edited) return;
        json_t *root = data && len && len <= MIB
                           ? json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL)
                           : NULL;
        json_t *ttml = json_object_get(root, "ttml");
        size_t bytes = json_string_length(ttml);
        json_t *meta = json_object_get(json_object_get(root, "processingTime"), "selectedSongMetadata");
        bool valid = bytes > 0 && bytes <= MAX_BYTES;
        if (valid && json_is_object(meta)) {
            json_t *dur = json_object_get(meta, "duration");
            if (l->query.seconds > 0 && json_is_number(dur) &&
                fabs(json_number_value(dur) - l->query.seconds) > 5.0)
                valid = false;
            const char *artist = json_string_value(json_object_get(meta, "artist"));
            if (valid && artist && *artist && *l->query.artist &&
                !strcasestr(artist, l->query.artist) && !strcasestr(l->query.artist, artist))
                valid = false;
            const char *title = json_string_value(json_object_get(meta, "title"));
            if (valid && title && *title && *l->query.title &&
                !strcasestr(title, l->query.title) && !strcasestr(l->query.title, title))
                valid = false;
        }
        bool ok = false;
        if (valid) {
            memcpy(l->input, json_string_value(ttml), bytes);
            ok = parse_ttml(a, l->temp, l->input, bytes);
        }
        bool accept = ok && l->temp->n > 0 &&
                      (!l->sheet->n ||
                       (l->temp->mode == LYRIC_SYLLABLE && l->sheet->mode != LYRIC_SYLLABLE) ||
                       (l->temp->mode == LYRIC_LINE && l->sheet->mode == LYRIC_STATIC));
        if (accept && l->sheet->n && l->sheet->mode == LYRIC_LINE) {
            qsort(l->temp->lines, l->temp->n, sizeof *l->temp->lines, compare);
            if (!agrees(l->sheet, l->temp)) {
                accept = false;
                say(a, "LyricsPlus word timing does not match these lyrics. Kept them.");
            }
        }
        if (accept) {
            struct lyric_sheet *old = l->sheet;
            l->sheet = l->temp;
            l->temp = old;
            index_lines(l);
            COPY(l->source, "LyricsPlus");
            if (l->sheet->mode == LYRIC_SYLLABLE) keep_copy(a, l->lp_copy, json_string_value(ttml), bytes);
            a->dirty = true;
            say(a, "Loaded LyricsPlus syllable lyrics.");
        }
        json_decref(root);
        if (!accept && !l->sheet->n) find_next(a);
        return;
    }
    l->retry = monotonic_ms() + 250;
    if (a->offline || a->guest || a->native_test || l->reading || l->edited) return;
    json_t *root = data && len && len <= MIB
                       ? json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL)
                       : NULL;
    json_t *obj = json_is_array(root) ? best(root, l) : root;
    json_t *instrumental = json_object_get(obj, "instrumental");
    json_t *duration = json_object_get(obj, "duration");
    json_t *lyrics = json_object_get(obj, "syncedLyrics");
    bool plain = !json_string_length(lyrics);
    if (plain) lyrics = json_object_get(obj, "plainLyrics");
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
        ok = plain ? parse_plain(l->temp, l->input, bytes) : parse(l->temp, l->input, bytes);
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
    struct lyric_sheet *old = l->sheet;
    l->sheet = l->temp;
    l->temp = old;
    index_lines(l);
    COPY(l->source, "LRCLIB");
    a->dirty = true;
    say(a, "Loaded LRCLIB lyrics. Export to keep them.");
}
// The best timed result of an LRCLIB search: the same artist, and the
// length within three seconds when both are known.
// Timed lyrics win; plain ones are shown when nothing else matches.
static json_t *best(json_t *list, const struct lyrics *l) {
    json_t *v;
    size_t i;
    for (int pass = 0; pass < 2; pass++)
        json_array_foreach(list, i, v) {
            json_t *duration = json_object_get(v, "duration");
            const char *artist = json_string_value(json_object_get(v, "artistName"));
            if (!json_string_length(json_object_get(v, pass ? "plainLyrics" : "syncedLyrics")) ||
                json_is_true(json_object_get(v, "instrumental")) || !artist || !strcasestr(artist, l->query.artist))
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
    if (a->lyrics->sheet->untimed) return note(a, "These lyrics have no times to change.");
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
    for (int i = 0; i < l->sheet->n; i++) {
        l->sheet->lines[i].ms += milliseconds;
        if (l->sheet->lines[i].end) l->sheet->lines[i].end += milliseconds;
    }
    for (unsigned i = 0; i < l->sheet->marked; i++) {
        l->sheet->marks[i].ms += milliseconds;
        l->sheet->marks[i].end += milliseconds;
    }
    return changed(a);
}
// Moves a cue, its end and its words, sung and romanized, by delta ms.
static void move_cue(struct lyric_sheet *d, struct cue *c, int delta) {
    c->ms += delta;
    if (c->end) c->end += delta;
    const unsigned first[] = {c->first, c->bg_first, c->roman_first, c->roman_bg_first};
    const unsigned count[] = {c->count, c->bg_count, c->roman_count, c->roman_bg_count};
    for (int r = 0; r < 4; r++)
        for (unsigned k = 0; k < count[r]; k++) d->marks[first[r] + k].ms += delta, d->marks[first[r] + k].end += delta;
}
static bool valid_time(struct app *a, double seconds, int *ms) {
    if (!isfinite(seconds) || seconds < 0 || seconds * 1000 > MAX_TIME - 1)
        return note(a, "Choose a valid lyric time.");
    *ms = (int)lround(seconds * 1000);
    return true;
}
bool lyrics_retime(struct app *a, int index, double seconds) {
    int ms;
    if (!editable(a, index) || !valid_time(a, seconds, &ms)) return false;
    struct lyrics *l = a->lyrics;
    if ((index && ms <= l->times[index - 1]) ||
        (index + 1 < l->groups && ms >= l->times[index + 1]))
        return note(a, "Keep the cue between the previous and next lyric.");
    int from = l->times[index];
    for (int i = 0; i < l->sheet->n; i++)
        if (l->sheet->lines[i].ms == from) move_cue(l->sheet, &l->sheet->lines[i], ms - from);
    return changed(a);
}
// Moves a line to a time and every later line by as much: lines not yet
// tapped keep their spacing and stay after the one just tapped.
bool lyrics_ripple(struct app *a, int index, double seconds) {
    int ms;
    if (!editable(a, index) || !valid_time(a, seconds, &ms)) return false;
    struct lyrics *l = a->lyrics;
    if (index && ms <= l->times[index - 1]) return note(a, "Keep the cue after the previous lyric.");
    int from = l->times[index], delta = ms - from;
    if (l->times[l->groups - 1] + delta > MAX_TIME - 1)
        return note(a, "Choose a smaller shift to keep all lyrics on the timeline.");
    for (int i = 0; i < l->sheet->n; i++)
        if (l->sheet->lines[i].ms >= from) move_cue(l->sheet, &l->sheet->lines[i], delta);
    return changed(a);
}
// Gives lyrics without times evenly spaced times from start to end, in
// their order, so they can be tapped in time line by line.
bool lyrics_spread(struct app *a, double start, double end) {
    if (!ensure(a)) return false;
    lyrics_track(a);
    struct lyrics *l = a->lyrics;
    struct lyric_sheet *d = l->sheet;
    if (!d->n) return note(a, "Load lyrics first.");
    if (!d->untimed) return note(a, "These lyrics are timed already.");
    if (l->reading || l->pending) return note(a, "Wait for lyrics to load first.");
    int from, to;
    if (!valid_time(a, start, &from) || !valid_time(a, end, &to)) return false;
    if (to - from < d->n) return note(a, "Leave more of the song for these lyrics.");
    for (int i = 0; i < d->n; i++) {
        d->lines[i].ms = from + (int)((int64_t)(to - from) * i / d->n);
        d->lines[i].end = 0;
    }
    d->untimed = false;
    d->mode = LYRIC_LINE;
    return changed(a);
}

// Copies text kept at offset + 1 in one sheet into another, 0 for none.
static unsigned moved_text(struct lyric_sheet *dst, const struct lyric_sheet *src, unsigned kept) {
    unsigned at = dst->used;
    return kept && store_words(dst, src->words + kept - 1) ? at + 1 : 0;
}
static int by_words(const void *left, const void *right) {
    const struct cue *a = left, *b = right;
    return (int)a->offset - (int)b->offset;
}
bool lyrics_edit(struct app *a, int index, const char *line) {
    if (!editable(a, index)) return false;
    struct lyrics *l = a->lyrics;
    struct lyric_sheet *src = l->sheet, *dst = l->temp;
    int ms = l->times[index];
    if (!line || !*line || strlen(line) > MAX_BYTES || !utf8(line, strlen(line)))
        return note(a, "Enter valid lyric text.");
    // Repack distinct source strings once, preserving shared multi-timestamp
    // lines. A failed edit leaves the live sheet and all cue indices intact.
    dst->n = dst->used = 0;
    for (int i = 0; i < src->n; i++)
        if (src->lines[i].ms != ms) dst->lines[dst->n++] = src->lines[i];
    qsort(dst->lines, dst->n, sizeof *dst->lines, by_words);
    dst->marked = 0;
    dst->untimed = src->untimed;
    dst->mode = src->mode;
    COPY(dst->credit, src->credit);
    unsigned last = MAX_BYTES + 1, offset = 0;
    for (int i = 0; i < dst->n; i++) {
        struct cue *c = &dst->lines[i];
        if (c->offset != last) {
            last = c->offset;
            offset = dst->used;
            if (!store_words(dst, src->words + last)) return note(a, "Lyrics exceed 256 KiB.");
        }
        c->offset = offset;
        c->bg = moved_text(dst, src, c->bg);
        if (!keep_marks(dst, src->marks + c->first, c->count, &c->first, &c->count)) c->count = 0;
        if (!c->bg || !keep_marks(dst, src->marks + c->bg_first, c->bg_count, &c->bg_first, &c->bg_count))
            c->bg_count = 0;
        // Translations and transliterations stay with the lines not edited.
        c->trans = moved_text(dst, src, c->trans);
        c->roman = moved_text(dst, src, c->roman);
        c->roman_bg = moved_text(dst, src, c->roman_bg);
        if (!c->roman || !keep_marks(dst, src->marks + c->roman_first, c->roman_count, &c->roman_first,
                                     &c->roman_count))
            c->roman_count = 0;
        if (!c->roman_bg || !keep_marks(dst, src->marks + c->roman_bg_first, c->roman_bg_count,
                                        &c->roman_bg_first, &c->roman_bg_count))
            c->roman_bg_count = 0;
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
        dst->lines[dst->n++] = (struct cue){.ms = ms, .offset = start}; // new words: timed by line
        part = next ? next + width : NULL;
    }
    auto_romanize_sheet(dst);
    l->sheet = dst;
    l->temp = src;
    return changed(a);
}

// ============================================================================
// Community Lyrics Publishing (LRCLIB PoW) & Local Variations / Suggestions
// ============================================================================

static void lrc_set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) copy_text(err, cap, msg);
}

static bool hex_decode_32(const char *hex, unsigned char out[32]) {
    if (!hex || strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        unsigned char hi = (unsigned char)hex[2 * i], lo = (unsigned char)hex[2 * i + 1];
        int hv = hi >= '0' && hi <= '9' ? hi - '0'
               : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10
               : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10
                                        : -1;
        int lv = lo >= '0' && lo <= '9' ? lo - '0'
               : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10
               : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10
                                        : -1;
        if (hv < 0 || lv < 0) return false;
        out[i] = (unsigned char)((hv << 4) | lv);
    }
    return true;
}

static bool sha256_bytes(const void *data, size_t len, unsigned char out[32]) {
    unsigned int out_len = 0;
    return EVP_Digest(data, len, out, &out_len, EVP_sha256(), NULL) == 1 && out_len == 32;
}

static void hex_encode(const unsigned char *in, size_t len, char *out) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[2 * i] = digits[in[i] >> 4];
        out[2 * i + 1] = digits[in[i] & 15];
    }
    out[2 * len] = 0;
}

static bool random_id16(char out[33]) {
    unsigned char raw[16];
    if (RAND_bytes(raw, sizeof raw) != 1) return false;
    hex_encode(raw, sizeof raw, out);
    return true;
}

bool lyrics_lrclib_verify_token(const char *prefix, const char *target_hex, uint64_t nonce) {
    unsigned char target[32], digest[32];
    if (!prefix || !*prefix || strlen(prefix) > 128 || !hex_decode_32(target_hex, target))
        return false;
    char candidate[192];
    int n = snprintf(candidate, sizeof candidate, "%s%llu", prefix, (unsigned long long)nonce);
    if (n <= 0 || (size_t)n >= sizeof candidate) return false;
    if (!sha256_bytes(candidate, (size_t)n, digest)) return false;
    return memcmp(digest, target, 32) <= 0;
}

bool lyrics_lrclib_solve_challenge(const char *prefix, const char *target_hex,
                                   uint64_t max_iterations, uint64_t *out_nonce, char *out_token,
                                   size_t token_cap) {
    unsigned char target[32], digest[32];
    if (!prefix || !*prefix || strlen(prefix) > 128 || !hex_decode_32(target_hex, target))
        return false;
    size_t plen = strlen(prefix);
    char buf[192];
    memcpy(buf, prefix, plen);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return false;
    const EVP_MD *md = EVP_sha256();
    uint64_t limit = max_iterations ? max_iterations : 50000000ULL;
    bool found = false;
    for (uint64_t nonce = 0; nonce < limit; nonce++) {
        int dlen = snprintf(buf + plen, sizeof buf - plen, "%llu", (unsigned long long)nonce);
        if (dlen <= 0 || plen + (size_t)dlen >= sizeof buf) break;
        unsigned int md_len = 0;
        if (EVP_DigestInit_ex(ctx, md, NULL) != 1 ||
            EVP_DigestUpdate(ctx, buf, plen + (size_t)dlen) != 1 ||
            EVP_DigestFinal_ex(ctx, digest, &md_len) != 1)
            break;
        if (memcmp(digest, target, 32) <= 0) {
            if (out_nonce) *out_nonce = nonce;
            if (out_token && token_cap) {
                int tn = snprintf(out_token, token_cap, "%s:%llu", prefix,
                                  (unsigned long long)nonce);
                if (tn <= 0 || (size_t)tn >= token_cap) {
                    EVP_MD_CTX_free(ctx);
                    return false;
                }
            }
            found = true;
            break;
        }
    }
    EVP_MD_CTX_free(ctx);
    return found;
}

int lyrics_lrclib_build_publish_payload(const struct app *a, char *out, size_t cap) {
    if (!a || !a->lyrics || !a->lyrics->sheet || !a->lyrics->sheet->n || !out || cap < 128)
        return -1;
    const struct song *s = &a->current;
    if (!s->name[0] || !s->artist[0]) return -1;
    double dur = a->duration > 0 ? a->duration : (double)s->duration;
    if (dur < 1.0 || dur > 86400.0) return -1;
    const struct lyric_sheet *sh = a->lyrics->sheet;
    char *synced = malloc(MAX_BYTES + 1);
    char *plain = malloc(MAX_BYTES + 1);
    if (!synced || !plain) {
        free(synced);
        free(plain);
        return -1;
    }
    size_t sn = 0, pn = 0;
    synced[0] = plain[0] = 0;
    for (int i = 0; i < sh->n; i++) {
        const struct cue *c = &sh->lines[i];
        const char *words = sh->words + c->offset;
        if (!sh->untimed) {
            int ms = c->ms >= 0 ? c->ms : 0;
            int w = snprintf(synced + sn, MAX_BYTES - sn, "[%02d:%02d.%02d] %s\n", ms / 60000,
                             (ms / 1000) % 60, (ms % 1000) / 10, words);
            if (w < 0 || (size_t)w >= MAX_BYTES - sn) {
                free(synced);
                free(plain);
                return -1;
            }
            sn += (size_t)w;
        }
        int pw = snprintf(plain + pn, MAX_BYTES - pn, "%s\n", words);
        if (pw < 0 || (size_t)pw >= MAX_BYTES - pn) {
            free(synced);
            free(plain);
            return -1;
        }
        pn += (size_t)pw;
    }
    while (sn > 0 && synced[sn - 1] == '\n') synced[--sn] = 0;
    while (pn > 0 && plain[pn - 1] == '\n') plain[--pn] = 0;
    json_t *obj = json_pack("{s:s,s:s,s:s,s:i,s:s,s:s}", "trackName", s->name, "artistName",
                            s->artist, "albumName", s->album, "duration", (int)llround(dur),
                            "plainLyrics", plain, "syncedLyrics", sh->untimed ? "" : synced);
    free(synced);
    free(plain);
    if (!obj) return -1;
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

struct curl_buf {
    char *data;
    size_t used, cap;
};

static size_t curl_collect(char *ptr, size_t size, size_t nmemb, void *ud) {
    struct curl_buf *b = ud;
    size_t bytes = size * nmemb;
    if (!bytes || b->used + bytes >= b->cap) return 0;
    memcpy(b->data + b->used, ptr, bytes);
    b->used += bytes;
    b->data[b->used] = 0;
    return bytes;
}

static bool curl_post_json(const char *url, const char *publish_token, const char *json_body,
                           char *resp_buf, size_t resp_cap, int *http_status, void *ctx) {
    (void)ctx;
    CURL *eh = curl_easy_init();
    if (!eh) return false;
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    hdrs = curl_slist_append(hdrs, "User-Agent: Pear Music (https://github.com/novesce/pear-music)");
    if (publish_token && *publish_token) {
        char tok_hdr[256];
        snprintf(tok_hdr, sizeof tok_hdr, "X-Publish-Token: %s", publish_token);
        hdrs = curl_slist_append(hdrs, tok_hdr);
    }
    struct curl_buf buf = {.data = resp_buf, .used = 0, .cap = resp_cap};
    if (resp_buf && resp_cap) resp_buf[0] = 0;
    curl_easy_setopt(eh, CURLOPT_URL, url);
    curl_easy_setopt(eh, CURLOPT_POST, 1L);
    curl_easy_setopt(eh, CURLOPT_POSTFIELDS, json_body ? json_body : "");
    curl_easy_setopt(eh, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(eh, CURLOPT_WRITEFUNCTION, curl_collect);
    curl_easy_setopt(eh, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(eh, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(eh, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(eh, CURLOPT_CONNECTTIMEOUT, 5L);
    CURLcode rc = curl_easy_perform(eh);
    long code = 0;
    curl_easy_getinfo(eh, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(eh);
    if (http_status) *http_status = (int)code;
    return rc == CURLE_OK;
}

bool lyrics_lrclib_publish_with_transport(struct app *a, const char *base_url, bool user_confirmed,
                                          lyrics_http_post_fn post_fn, void *ctx, char *err,
                                          size_t err_cap) {
    if (!user_confirmed) {
        lrc_set_err(err, err_cap, "Publishing to LRCLIB requires explicit user confirmation");
        return false;
    }
    if (!a || a->offline || a->guest) {
        lrc_set_err(err, err_cap, "LRCLIB publishing is unavailable offline or in guest mode");
        return false;
    }
    const char *base = (base_url && *base_url) ? base_url : "https://lrclib.net";
    if (strncmp(base, "https://", 8) && strncmp(base, "http://127.0.0.1", 16) &&
        strncmp(base, "http://localhost", 16)) {
        lrc_set_err(err, err_cap, "LRCLIB base URL must use https://");
        return false;
    }
    char *payload = malloc(MAX_BYTES + 4096);
    if (!payload) return false;
    int plen = lyrics_lrclib_build_publish_payload(a, payload, MAX_BYTES + 4096);
    if (plen <= 0) {
        free(payload);
        lrc_set_err(err, err_cap, "Load or edit lyrics for a track with valid metadata first");
        return false;
    }
    lyrics_http_post_fn transport = post_fn ? post_fn : curl_post_json;
    char url[512], resp[4096];
    int status = 0;
    snprintf(url, sizeof url, "%s/api/request-challenge", base);
    if (!transport(url, NULL, "", resp, sizeof resp, &status, ctx) || status < 200 ||
        status >= 300) {
        free(payload);
        lrc_set_err(err, err_cap, "Failed to request LRCLIB publish challenge");
        return false;
    }
    json_t *ch = json_loads(resp, JSON_REJECT_DUPLICATES, NULL);
    const char *prefix = ch ? json_string_value(json_object_get(ch, "prefix")) : NULL;
    const char *target = ch ? json_string_value(json_object_get(ch, "target")) : NULL;
    char token[192] = {0};
    uint64_t nonce = 0;
    bool solved = prefix && target &&
                  lyrics_lrclib_solve_challenge(prefix, target, 25000000ULL, &nonce, token,
                                                sizeof token);
    json_decref(ch);
    if (!solved) {
        free(payload);
        lrc_set_err(err, err_cap, "Could not solve LRCLIB publish challenge");
        return false;
    }
    snprintf(url, sizeof url, "%s/api/publish", base);
    status = 0;
    bool ok = transport(url, token, payload, resp, sizeof resp, &status, ctx) &&
              (status == 200 || status == 201);
    free(payload);
    if (!ok) {
        lrc_set_err(err, err_cap, "LRCLIB rejected publish request");
        return false;
    }
    note(a, "Published lyrics to LRCLIB.");
    return true;
}

bool lyrics_lrclib_publish(struct app *a, bool user_confirmed, char *err, size_t err_cap) {
    return lyrics_lrclib_publish_with_transport(a, "https://lrclib.net", user_confirmed, NULL, NULL,
                                                err, err_cap);
}

bool lyrics_community_track_key(const struct song *s, char out[65]) {
    if (!s || !out) return false;
    char raw[768];
    int n = 0;
    if (s->id[0]) {
        n = snprintf(raw, sizeof raw, "id:%s", s->id);
    } else if (s->name[0] && s->artist[0]) {
        n = snprintf(raw, sizeof raw, "meta:%s|%s|%s", s->artist, s->album, s->name);
    } else return false;
    if (n <= 0 || (size_t)n >= sizeof raw) return false;
    unsigned char digest[32];
    if (!sha256_bytes(raw, (size_t)n, digest)) return false;
    hex_encode(digest, 32, out);
    return true;
}

static bool community_store_path(const struct app *a, char out[PATH_MAX]) {
    if (!a || !a->root[0]) return false;
    char key[65];
    if (!lyrics_community_track_key(&a->current, key)) return false;
    char dir[PATH_MAX];
    int dn = snprintf(dir, sizeof dir, "%s/lyrics-community", a->root);
    if (dn <= 0 || (size_t)dn >= sizeof dir) return false;
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return false;
    int pn = snprintf(out, PATH_MAX, "%s/%s.json", dir, key);
    return pn > 0 && (size_t)pn < PATH_MAX;
}

static json_t *community_load_store(const struct app *a) {
    char path[PATH_MAX];
    if (!community_store_path(a, path)) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        json_t *fresh = json_pack("{s:i,s:{s:s,s:s,s:s,s:s},s:[],s:[]}", "version", 1, "track",
                                  "id", a->current.id, "title", a->current.name, "artist",
                                  a->current.artist, "album", a->current.album, "variations",
                                  "suggestions");
        return fresh;
    }
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || st.st_size <= 0 || st.st_size > 2 * 1024 * 1024) {
        fclose(fp);
        return NULL;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)st.st_size, fp);
    fclose(fp);
    buf[n] = 0;
    json_t *root = json_loadb(buf, n, JSON_REJECT_DUPLICATES, NULL);
    free(buf);
    if (!root || !json_is_object(root)) {
        json_decref(root);
        return NULL;
    }
    if (!json_is_array(json_object_get(root, "variations")))
        json_object_set_new(root, "variations", json_array());
    if (!json_is_array(json_object_get(root, "suggestions")))
        json_object_set_new(root, "suggestions", json_array());
    return root;
}

static bool write_atomic_file(const char *path, const char *data, size_t len) {
    if (!path || *path != '/' || !data) return false;
    char tmp[PATH_MAX];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof tmp) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t written = 0;
    bool ok = true;
    while (written < len) {
        ssize_t w = write(fd, data + written, len - written);
        if (w <= 0) {
            ok = false;
            break;
        }
        written += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static bool community_save_store(const struct app *a, json_t *root) {
    char path[PATH_MAX];
    if (!community_store_path(a, path) || !root) return false;
    char *dump = json_dumps(root, JSON_INDENT(2));
    if (!dump) return false;
    bool ok = write_atomic_file(path, dump, strlen(dump));
    free(dump);
    return ok;
}

static int64_t lrc_now_epoch(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME, &t)) return 0;
    return (int64_t)t.tv_sec;
}

static json_t *find_variation_json(json_t *root, const char *variation_id, size_t *out_idx) {
    json_t *vars = json_object_get(root, "variations");
    if (!json_is_array(vars) || !variation_id || !*variation_id) return NULL;
    size_t i;
    json_t *v;
    json_array_foreach(vars, i, v) {
        const char *id = json_string_value(json_object_get(v, "id"));
        if (id && !strcmp(id, variation_id)) {
            if (out_idx) *out_idx = i;
            return v;
        }
    }
    return NULL;
}

bool lyrics_variation_create(struct app *a, const char *name, const char *language,
                             const char *kind, const char *author, char out_id[33]) {
    if (!a || !a->lyrics || !a->lyrics->sheet || !a->lyrics->sheet->n || !name || !*name)
        return false;
    json_t *root = community_load_store(a);
    if (!root) return false;
    json_t *vars = json_object_get(root, "variations");
    if (json_array_size(vars) >= LRC_VARIATION_MAX) {
        json_decref(root);
        return false;
    }
    char vid[33];
    if (!random_id16(vid)) {
        json_decref(root);
        return false;
    }
    json_t *lines = json_array();
    if (!lines) {
        json_decref(root);
        return false;
    }
    const struct lyric_sheet *sh = a->lyrics->sheet;
    for (int i = 0; i < sh->n; i++) {
        const struct cue *c = &sh->lines[i];
        const char *txt = sh->words + c->offset;
        const char *tr = c->trans ? sh->words + c->trans - 1 : "";
        const char *rm = c->roman ? sh->words + c->roman - 1 : "";
        json_t *line = json_pack("{s:i,s:i,s:s,s:s,s:s}", "ms", c->ms, "endMs", c->end, "text",
                                 txt, "translation", tr, "romanization", rm);
        if (!line || json_array_append_new(lines, line)) {
            json_decref(lines);
            json_decref(root);
            return false;
        }
    }
    json_t *var = json_pack("{s:s,s:s,s:s,s:s,s:s,s:b,s:I,s:o}", "id", vid, "name", name,
                            "language", (language && *language) ? language : "und", "kind",
                            (kind && *kind) ? kind : "synced", "author",
                            (author && *author) ? author : "local", "untimed", sh->untimed,
                            "updatedAt", (json_int_t)lrc_now_epoch(), "lines", lines);
    if (!var || json_array_append_new(vars, var)) {
        json_decref(var);
        json_decref(root);
        return false;
    }
    bool ok = community_save_store(a, root);
    json_decref(root);
    if (ok && out_id) copy_text(out_id, 33, vid);
    return ok;
}

int lyrics_variation_list(struct app *a, struct lyric_variation *out, int max_out) {
    if (!a || !out || max_out <= 0) return 0;
    json_t *root = community_load_store(a);
    if (!root) return 0;
    json_t *vars = json_object_get(root, "variations");
    int count = 0;
    size_t i;
    json_t *v;
    json_array_foreach(vars, i, v) {
        if (count >= max_out) break;
        struct lyric_variation *dst = &out[count++];
        memset(dst, 0, sizeof *dst);
        const char *s;
        if ((s = json_string_value(json_object_get(v, "id")))) COPY(dst->id, s);
        if ((s = json_string_value(json_object_get(v, "name")))) COPY(dst->name, s);
        if ((s = json_string_value(json_object_get(v, "language")))) COPY(dst->language, s);
        if ((s = json_string_value(json_object_get(v, "kind")))) COPY(dst->kind, s);
        if ((s = json_string_value(json_object_get(v, "author")))) COPY(dst->author, s);
        dst->line_count = (int)json_array_size(json_object_get(v, "lines"));
        dst->updated_at = (int64_t)json_integer_value(json_object_get(v, "updatedAt"));
    }
    json_decref(root);
    return count;
}

bool lyrics_variation_apply(struct app *a, const char *variation_id) {
    if (!a || !variation_id || !ensure(a)) return false;
    json_t *root = community_load_store(a);
    if (!root) return false;
    json_t *var = find_variation_json(root, variation_id, NULL);
    json_t *lines = var ? json_object_get(var, "lines") : NULL;
    if (!var || !json_is_array(lines) || !json_array_size(lines)) {
        json_decref(root);
        return false;
    }
    struct lyrics *l = a->lyrics;
    struct lyric_sheet *dst = l->temp;
    clear(dst);
    dst->untimed = json_is_true(json_object_get(var, "untimed"));
    dst->mode = dst->untimed ? LYRIC_STATIC : LYRIC_LINE;
    const char *vname = json_string_value(json_object_get(var, "name"));
    snprintf(dst->credit, sizeof dst->credit, "Community variation: %s", vname ? vname : "");
    size_t i;
    json_t *item;
    json_array_foreach(lines, i, item) {
        if (dst->n >= MAX_CUES) break;
        const char *txt = json_string_value(json_object_get(item, "text"));
        if (!txt || !*txt) continue;
        unsigned off = dst->used;
        if (!store_words(dst, txt)) {
            json_decref(root);
            return false;
        }
        struct cue c = {.ms = (int)json_integer_value(json_object_get(item, "ms")),
                        .end = (int)json_integer_value(json_object_get(item, "endMs")),
                        .offset = off};
        const char *tr = json_string_value(json_object_get(item, "translation"));
        if (tr && *tr) {
            unsigned at = dst->used;
            if (store_words(dst, tr)) c.trans = at + 1;
        }
        const char *rm = json_string_value(json_object_get(item, "romanization"));
        if (rm && *rm) {
            unsigned at = dst->used;
            if (store_words(dst, rm)) c.roman = at + 1;
        }
        dst->lines[dst->n++] = c;
    }
    json_decref(root);
    if (!dst->n) return false;
    struct lyric_sheet *old = l->sheet;
    l->sheet = dst;
    l->temp = old;
    index_lines(l);
    COPY(l->source, "Community Variation");
    a->dirty = true;
    return true;
}

bool lyrics_variation_delete(struct app *a, const char *variation_id) {
    if (!a || !variation_id) return false;
    json_t *root = community_load_store(a);
    if (!root) return false;
    size_t idx = 0;
    if (!find_variation_json(root, variation_id, &idx)) {
        json_decref(root);
        return false;
    }
    json_array_remove(json_object_get(root, "variations"), idx);
    bool ok = community_save_store(a, root);
    json_decref(root);
    return ok;
}

static enum lyric_suggestion_status parse_sug_status(const char *s) {
    if (s && !strcmp(s, "accepted")) return LYRIC_SUG_ACCEPTED;
    if (s && !strcmp(s, "rejected")) return LYRIC_SUG_REJECTED;
    return LYRIC_SUG_PENDING;
}

bool lyrics_suggestion_submit(struct app *a, const char *variation_id, int line_index,
                              int proposed_ms, const char *proposed_text, const char *author,
                              const char *note_text, char out_id[33]) {
    if (!a || !variation_id || line_index < 0 || !proposed_text || !*proposed_text ||
        !utf8(proposed_text, strlen(proposed_text)) || !valid_words(proposed_text))
        return false;
    json_t *root = community_load_store(a);
    if (!root) return false;
    json_t *var = find_variation_json(root, variation_id, NULL);
    json_t *lines = var ? json_object_get(var, "lines") : NULL;
    json_t *sugs = json_object_get(root, "suggestions");
    if (!var || !json_is_array(lines) || (size_t)line_index >= json_array_size(lines) ||
        json_array_size(sugs) >= LRC_SUGGESTION_MAX) {
        json_decref(root);
        return false;
    }
    char sid[33];
    if (!random_id16(sid)) {
        json_decref(root);
        return false;
    }
    json_t *sug = json_pack("{s:s,s:s,s:s,s:i,s:i,s:s,s:s,s:s,s:I}", "id", sid, "variationId",
                            variation_id, "author", (author && *author) ? author : "community",
                            "lineIndex", line_index, "proposedMs", proposed_ms, "proposedText",
                            proposed_text, "note", note_text ? note_text : "", "status", "pending",
                            "createdAt", (json_int_t)lrc_now_epoch());
    if (!sug || json_array_append_new(sugs, sug)) {
        json_decref(sug);
        json_decref(root);
        return false;
    }
    bool ok = community_save_store(a, root);
    json_decref(root);
    if (ok && out_id) copy_text(out_id, 33, sid);
    return ok;
}

int lyrics_suggestion_list(struct app *a, const char *variation_id, struct lyric_suggestion *out,
                           int max_out) {
    if (!a || !out || max_out <= 0) return 0;
    json_t *root = community_load_store(a);
    if (!root) return 0;
    json_t *sugs = json_object_get(root, "suggestions");
    int count = 0;
    size_t i;
    json_t *v;
    json_array_foreach(sugs, i, v) {
        if (count >= max_out) break;
        const char *vid = json_string_value(json_object_get(v, "variationId"));
        if (variation_id && *variation_id && (!vid || strcmp(vid, variation_id))) continue;
        struct lyric_suggestion *dst = &out[count++];
        memset(dst, 0, sizeof *dst);
        const char *s;
        if ((s = json_string_value(json_object_get(v, "id")))) COPY(dst->id, s);
        if (vid) COPY(dst->variation_id, vid);
        if ((s = json_string_value(json_object_get(v, "author")))) COPY(dst->author, s);
        dst->line_index = (int)json_integer_value(json_object_get(v, "lineIndex"));
        dst->proposed_ms = (int)json_integer_value(json_object_get(v, "proposedMs"));
        if ((s = json_string_value(json_object_get(v, "proposedText")))) COPY(dst->proposed_text, s);
        if ((s = json_string_value(json_object_get(v, "note")))) COPY(dst->note, s);
        dst->status = parse_sug_status(json_string_value(json_object_get(v, "status")));
        dst->created_at = (int64_t)json_integer_value(json_object_get(v, "createdAt"));
    }
    json_decref(root);
    return count;
}

static bool resolve_suggestion(struct app *a, const char *suggestion_id, bool accept) {
    if (!a || !suggestion_id || !*suggestion_id) return false;
    json_t *root = community_load_store(a);
    if (!root) return false;
    json_t *sugs = json_object_get(root, "suggestions");
    json_t *target = NULL;
    size_t i;
    json_t *v;
    json_array_foreach(sugs, i, v) {
        const char *id = json_string_value(json_object_get(v, "id"));
        if (id && !strcmp(id, suggestion_id)) {
            target = v;
            break;
        }
    }
    if (!target) {
        json_decref(root);
        return false;
    }
    const char *cur = json_string_value(json_object_get(target, "status"));
    if (cur && strcmp(cur, "pending")) {
        json_decref(root);
        return false;
    }
    if (accept) {
        const char *vid = json_string_value(json_object_get(target, "variationId"));
        json_t *var = find_variation_json(root, vid, NULL);
        json_t *lines = var ? json_object_get(var, "lines") : NULL;
        int line_idx = (int)json_integer_value(json_object_get(target, "lineIndex"));
        json_t *line =
            (lines && line_idx >= 0) ? json_array_get(lines, (size_t)line_idx) : NULL;
        if (!line) {
            json_decref(root);
            return false;
        }
        const char *pt = json_string_value(json_object_get(target, "proposedText"));
        int pms = (int)json_integer_value(json_object_get(target, "proposedMs"));
        if (pt && *pt) json_object_set_new(line, "text", json_string(pt));
        if (pms >= 0) json_object_set_new(line, "ms", json_integer(pms));
        json_object_set_new(var, "updatedAt", json_integer(lrc_now_epoch()));
        json_object_set_new(target, "status", json_string("accepted"));
    } else {
        json_object_set_new(target, "status", json_string("rejected"));
    }
    bool ok = community_save_store(a, root);
    json_decref(root);
    return ok;
}

bool lyrics_suggestion_accept(struct app *a, const char *suggestion_id) {
    return resolve_suggestion(a, suggestion_id, true);
}

bool lyrics_suggestion_reject(struct app *a, const char *suggestion_id) {
    return resolve_suggestion(a, suggestion_id, false);
}

static void xml_escape_append(char *dst, size_t cap, size_t *pos, const char *src) {
    for (const char *p = src; p && *p && *pos + 8 < cap; ++p) {
        const char *rep = NULL;
        if (*p == '&') rep = "&amp;";
        else if (*p == '<') rep = "&lt;";
        else if (*p == '>') rep = "&gt;";
        else if (*p == '"') rep = "&quot;";
        if (rep) {
            size_t rl = strlen(rep);
            memcpy(dst + *pos, rep, rl);
            *pos += rl;
        } else {
            dst[(*pos)++] = *p;
        }
    }
    dst[*pos] = 0;
}

bool lyrics_bundle_export(struct app *a, const char *variation_id, const char *format,
                          const char *dest_path) {
    if (!a || !variation_id || !format || !dest_path || *dest_path != '/') return false;
    json_t *root = community_load_store(a);
    if (!root) return false;
    json_t *var = find_variation_json(root, variation_id, NULL);
    if (!var) {
        json_decref(root);
        return false;
    }
    bool ok = false;
    if (!strcasecmp(format, "json")) {
        json_t *bundle = json_pack("{s:i,s:O,s:O}", "version", 1, "track",
                                   json_object_get(root, "track"), "variation", var);
        if (bundle) {
            char *dump = json_dumps(bundle, JSON_INDENT(2));
            json_decref(bundle);
            if (dump) {
                ok = write_atomic_file(dest_path, dump, strlen(dump));
                free(dump);
            }
        }
    } else if (!strcasecmp(format, "lrc") || !strcasecmp(format, "ttml")) {
        char *buf = malloc(MAX_BYTES + 1);
        if (buf) {
            size_t pos = 0;
            buf[0] = 0;
            json_t *lines = json_object_get(var, "lines");
            if (!strcasecmp(format, "ttml")) {
                pos += (size_t)snprintf(
                    buf + pos, MAX_BYTES - pos,
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<tt xmlns=\"http://www.w3.org/ns/ttml\" "
                    "xmlns:ttm=\"http://www.w3.org/ns/ttml#metadata\" "
                    "xmlns:itunes=\"http://music.apple.com/lyric-ttml-internal\" "
                    "itunes:timing=\"Line\">\n<body><div>\n");
            }
            size_t i;
            json_t *item;
            json_array_foreach(lines, i, item) {
                int ms = (int)json_integer_value(json_object_get(item, "ms"));
                int end_ms = (int)json_integer_value(json_object_get(item, "endMs"));
                const char *txt = json_string_value(json_object_get(item, "text"));
                const char *tr = json_string_value(json_object_get(item, "translation"));
                const char *rm = json_string_value(json_object_get(item, "romanization"));
                if (!txt) continue;
                if (!strcasecmp(format, "lrc")) {
                    pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos, "[%02d:%02d.%03d]%s\n",
                                            ms / 60000, (ms / 1000) % 60, ms % 1000, txt);
                } else {
                    if (end_ms <= ms) end_ms = ms + 3000;
                    pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos,
                                            "<p begin=\"%d.%03d\" end=\"%d.%03d\">", ms / 1000,
                                            ms % 1000, end_ms / 1000, end_ms % 1000);
                    xml_escape_append(buf, MAX_BYTES, &pos, txt);
                    if (rm && *rm) {
                        pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos,
                                                "<span ttm:role=\"x-roman\">");
                        xml_escape_append(buf, MAX_BYTES, &pos, rm);
                        pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos, "</span>");
                    }
                    if (tr && *tr) {
                        pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos,
                                                "<span ttm:role=\"x-translation\">");
                        xml_escape_append(buf, MAX_BYTES, &pos, tr);
                        pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos, "</span>");
                    }
                    pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos, "</p>\n");
                }
                if (pos + 256 >= MAX_BYTES) break;
            }
            if (!strcasecmp(format, "ttml")) {
                pos += (size_t)snprintf(buf + pos, MAX_BYTES - pos, "</div></body></tt>\n");
            }
            ok = write_atomic_file(dest_path, buf, pos);
            free(buf);
        }
    }
    json_decref(root);
    return ok;
}

bool lyrics_bundle_import(struct app *a, const char *src_path, char out_variation_id[33]) {
    if (!a || !src_path || *src_path != '/' || !ensure(a)) return false;
    FILE *fp = fopen(src_path, "rb");
    if (!fp) return false;
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || st.st_size <= 0 || st.st_size > MAX_BYTES) {
        fclose(fp);
        return false;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t n = fread(buf, 1, (size_t)st.st_size, fp);
    fclose(fp);
    buf[n] = 0;

    // 1. Try JSON variation bundle first.
    json_t *j = json_loadb(buf, n, JSON_REJECT_DUPLICATES, NULL);
    if (j && json_is_object(j)) {
        json_t *var = json_object_get(j, "variation");
        if (!json_is_object(var)) var = j;
        json_t *lines = json_object_get(var, "lines");
        if (json_is_array(lines) && json_array_size(lines) > 0) {
            json_t *store = community_load_store(a);
            if (!store) {
                json_decref(j);
                free(buf);
                return false;
            }
            json_t *vars = json_object_get(store, "variations");
            if (json_array_size(vars) >= LRC_VARIATION_MAX) {
                json_decref(store);
                json_decref(j);
                free(buf);
                return false;
            }
            char vid[33];
            if (!random_id16(vid)) {
                json_decref(store);
                json_decref(j);
                free(buf);
                return false;
            }
            json_t *copy = json_deep_copy(var);
            json_object_set_new(copy, "id", json_string(vid));
            json_object_set_new(copy, "updatedAt", json_integer(lrc_now_epoch()));
            if (!json_string_value(json_object_get(copy, "name")))
                json_object_set_new(copy, "name", json_string("Imported variation"));
            json_array_append_new(vars, copy);
            bool ok = community_save_store(a, store);
            json_decref(store);
            json_decref(j);
            free(buf);
            if (ok && out_variation_id) copy_text(out_variation_id, 33, vid);
            return ok;
        }
        json_decref(j);
    }

    // 2. Otherwise parse as TTML or LRC into temp sheet and snapshot as a variation.
    struct lyrics *l = a->lyrics;
    struct lyric_sheet *tmp = l->temp;
    bool parsed = false;
    if (strstr(buf, "<tt")) parsed = parse_ttml(a, tmp, buf, n);
    else parsed = parse(tmp, buf, n);
    free(buf);
    if (!parsed || !tmp->n) return false;
    struct lyric_sheet *prev = l->sheet;
    l->sheet = tmp;
    l->temp = prev;
    bool ok = lyrics_variation_create(a, "Imported file", "und", "override", "import",
                                      out_variation_id);
    // Restore live sheet so import only adds to the store unless explicitly applied.
    l->temp = l->sheet;
    l->sheet = prev;
    return ok;
}
