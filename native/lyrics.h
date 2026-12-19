// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_LYRICS_H
#define PEAR_NATIVE_LYRICS_H
#include "app.h"

enum { LRC_READ = 620, LRC_WRITE, LRC_END, LRC_LOOKUP = ART + 1 };
// Track changes load local files only and discard stale I/O completions.
void lyrics_track(struct app *);
void lyrics_event(struct app *, uint64_t tag, int result);
void lyrics_close(struct app *); // after ring_close
int lyrics_forget(struct app *);  // deletes kept lyrics, reloads the song's; returns files removed
void lyrics_reload(struct app *); // looks up the song's lyrics again
bool lyrics_load(struct app *, const char *absolute_path);
bool lyrics_save(struct app *, const char *absolute_path);
bool lyrics_add(struct app *, const char *line);
bool lyrics_shift(struct app *, int milliseconds); // positive delays all cues
bool lyrics_retime(struct app *, int index, double seconds);
bool lyrics_edit(struct app *, int index, const char *line);
// Explicit lookup only. Use fetch (public HTTPS, no Apple auth or redirects).
bool lyrics_lookup(struct app *, bool (*get)(struct app *, const char *, int, unsigned));
bool lyrics_lookup_syllables(struct app *, bool (*get)(struct app *, const char *, int, unsigned));
void lyrics_received(struct app *, unsigned version, const unsigned char *data, size_t len);
// A sung piece of a line: bytes [at, at + len) of its text, sung from ms to
// end. space: a word ends after it.
struct lyric_word {
    int ms, end;
    unsigned short at, len;
    bool space;
};
enum lyric_mode { LYRIC_STATIC = 0, LYRIC_LINE = 1, LYRIC_SYLLABLE = 2 };
// Word timing for a line, or for its background vocals; 0 when unknown.
int lyrics_words(const struct app *, int index, bool background, const struct lyric_word **);
const char *lyrics_background(const struct app *, int index); // "" without background vocals
const char *lyrics_romanized(const struct app *, int index, bool background);
int lyrics_romanized_words(const struct app *, int index, bool background, const struct lyric_word **);
const char *lyrics_translation(const struct app *, int index);
enum lyric_mode lyrics_mode(const struct app *);
double lyrics_end(const struct app *, int index);              // seconds, -1 if unknown
bool lyrics_opposite(const struct app *, int index);           // sung by the second voice of a duet
const char *lyrics_credit(const struct app *);                 // source and songwriters, or ""
int lyrics_count(const struct app *);
int lyrics_current(const struct app *); // -1 before the first cue
const char *lyrics_text(const struct app *, int index);
double lyrics_time(const struct app *, int index); // seconds, -1 if absent
#endif
