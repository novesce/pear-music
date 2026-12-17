// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_LYRICS_H
#define PEAR_NATIVE_LYRICS_H
#include "app.h"

enum { LRC_READ = 620, LRC_WRITE, LRC_END, LRC_LOOKUP = ART + 1 };
// Track changes load local files only and discard stale I/O completions.
void lyrics_track(struct app *);
void lyrics_event(struct app *, uint64_t tag, int result);
void lyrics_close(struct app *); // after ring_close
bool lyrics_load(struct app *, const char *absolute_path);
bool lyrics_save(struct app *, const char *absolute_path);
bool lyrics_add(struct app *, const char *line);
bool lyrics_shift(struct app *, int milliseconds); // positive delays all cues
bool lyrics_retime(struct app *, int index, double seconds);
bool lyrics_edit(struct app *, int index, const char *line);
// Explicit lookup only. Use fetch (public HTTPS, no Apple auth or redirects).
bool lyrics_lookup(struct app *, bool (*get)(struct app *, const char *, int, unsigned));
void lyrics_received(struct app *, unsigned version, const unsigned char *data, size_t len);
int lyrics_count(const struct app *);
int lyrics_current(const struct app *); // -1 before the first cue
const char *lyrics_text(const struct app *, int index);
double lyrics_time(const struct app *, int index); // seconds, -1 if absent
#endif
