// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "lyrics.h"

// Only local views see machine translations. The lyric store, exports,
// shared sessions, casting and Apple translations keep their source data.
static inline bool translated_current(const struct app *a) {
    return a->translated.lines && a->translated.epoch == a->snapshot_epoch &&
           a->translated.generation == lyrics_generation(a);
}
static inline const char *translated_line(const struct app *a, int i) {
    if (i >= 0 && i < a->translated.count && translated_current(a) && a->translated.lines[i])
        return a->translated.lines[i];
    return lyrics_translation(a, i);
}

const char *translation_language(int index);
bool translation_start(struct app *a, int language);
bool translation_event(struct app *a, int result);
void translation_cancel(struct app *a);
void translation_update(struct app *a);
void translation_clear(struct app *a);
void translation_stop(struct app *a);
