// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "lyrics.h"
#include "panels.h"
#include "spicy_lyrics.h"
#include "translate.h"
#include <ctype.h>
#include <fontconfig/fontconfig.h>
#include <stdio.h>

static inline double lyric_find_duration(const struct app *a) {
    return !a->pending && player_seekable(a) && isfinite(a->duration) && a->duration > 0
               ? a->duration : 0;
}

// Leave room for the timestamp and label. The splitter keeps combining
// marks together and folds the rest of the line into its final slot.
static inline void lyric_find_original(char *detail, size_t cap, const char *original) {
    struct sl_letter letters[7];
    size_t len = strlen(original);
    int n = sl_split_letters(original, len, letters, LEN(letters));
    size_t bytes = n == (int)LEN(letters) ? letters[n - 1].at : len;
    while (bytes && original[bytes - 1] == ' ') bytes--;
    // RTL runs stay intact, so omit a long one instead of cutting it.
    if (!bytes || bytes > 24) return;
    size_t used = strlen(detail);
    snprintf(detail + used, cap - used, " · %.*s%s", (int)bytes, original, bytes < len ? "…" : "");
}

static inline void lyric_find_row(struct app *a, int line, const char *text, const char *at,
                                  const char *label, const char *original) {
    char excerpt[sizeof a->controls->items[0].title], detail[sizeof a->controls->items[0].detail];
    // Keep the match visible even when the start of a long line won't fit.
    if (at - text > 12 && strlen(text) > 28) {
        const char *start = at - 8;
        while (((unsigned char)*start & 192) == 128) start++;
        size_t prefix = sizeof "…" - 1;
        memcpy(excerpt, "…", prefix);
        copy_text(excerpt + prefix, sizeof excerpt - prefix, start);
        text = excerpt;
    }
    double time = lyrics_time(a, line), duration = a->controls->lyric_duration;
    bool timed = isfinite(time) && time >= 0;
    bool jump = timed && duration > 0 && time <= duration;
    if (timed) {
        int ms = (int)lround(time * 1000);
        snprintf(detail, sizeof detail, "%d:%02d.%03d%s", ms / 60000, ms / 1000 % 60, ms % 1000,
                 !duration ? " · Can't seek" : !jump ? " · Past end" : label);
    } else
        snprintf(detail, sizeof detail, "Untimed%s", label);
    if (original) lyric_find_original(detail, sizeof detail, original);
    option(a, jump ? ICON_PLAY : ICON_MUSIC, text, detail, jump ? LYRIC_JUMP : TEXT_ONLY, line);
}

// Keep one row per cue, showing the words that matched in their original script.
static inline bool lyric_find_match(struct app *a, int line, const char *query, bool display) {
    const char *lead = lyrics_text(a, line), *backing = lyrics_background(a, line);
    const char *source = lyrics_translation(a, line), *local = translated_line(a, line);
    const struct { const char *text, *label, *original; } fields[] = {
        {lead, "", NULL},
        {local, " · Translation", lead},
        {source != local ? source : "", " · Translation", lead},
        {lyrics_romanized(a, line, false), " · Pronunciation", lead},
        {backing, " · Backing vocals", NULL},
        {lyrics_romanized(a, line, true), " · Pronunciation", backing}
    };
    for (size_t i = 0; i < LEN(fields); i++) {
        const char *s = fields[i].text;
        if (!*s) continue;
        const char *at = (const char *)FcStrStrIgnoreCase((const FcChar8 *)s, (const FcChar8 *)query);
        if (!at) continue;
        if (display) lyric_find_row(a, line, s, at, fields[i].label, fields[i].original);
        return true;
    }
    return false;
}

static inline void lyric_find_fill(struct app *a, int page) {
    struct controls *c = a->controls;
    a->nhits = 0;
    a->dirty = true;
    c->count = c->top = c->cursor = 0;
    c->lyric_page = page;
    c->lyric_duration = lyric_find_duration(a);
    char query[sizeof c->input];
    const char *start = c->input;
    while (isspace((unsigned char)*start)) start++;
    COPY(query, start);
    size_t len = strlen(query);
    while (len && isspace((unsigned char)query[len - 1])) query[--len] = 0;

    if (!a->have_song)
        button(a, ICON_MUSIC, "Choose a song first", TEXT_ONLY, 0);
    else if (!c->lyric_generation)
        button(a, ICON_MUSIC, "No lyrics loaded for this song", TEXT_ONLY, 0);
    else if (!len)
        button(a, ICON_SEARCH, lyrics_mode(a) == LYRIC_STATIC ? "These lyrics have no timestamps" :
               !c->lyric_duration ? "Seeking is unavailable for now" :
               "Press Enter or click a match to jump to it", TEXT_ONLY, 0);
    else {
        // Reserve room for both page controls and Back, even for very long lyrics.
        int limit = (int)LEN(c->items) - 3, skip = page * limit;
        for (int i = 0; i < lyrics_count(a); i++) {
            bool display = !skip && c->count < limit;
            if (!lyric_find_match(a, i, query, display)) continue;
            if (skip) skip--;
            else if (!display) {
                button(a, ICON_RIGHT, "More matches", SUBMIT, page + 1);
                break;
            }
        }
        if (!c->count) button(a, ICON_SEARCH, "No matching lyrics", TEXT_ONLY, 0);
        if (page) button(a, ICON_LEFT, "Previous matches", SUBMIT, page - 1);
    }
    option(a, ICON_LEFT, "Back", "Esc", OPEN, c->lyric_return);
}

static inline void lyric_find_open(struct app *a) {
    struct controls *c = a->controls;
    COPY(c->title, "Find in lyrics");
    COPY(c->hint, "Search lyrics, translations or pronunciation");
    c->editing = true;
    c->lyric_song = a->play_count;
    c->lyric_generation = lyrics_generation(a);
    c->lyric_translation = translated_current(a) ? (uintptr_t)a->translated.lines : 0;
    lyric_find_fill(a, 0);
}

// A new track can arrive before play_count increments. The lyric generation
// also checks the current track key and covers same-song timing upgrades.
static inline bool lyric_find_update(struct app *a) {
    struct controls *c = a->controls;
    unsigned generation = lyrics_generation(a);
    uintptr_t translation = translated_current(a) ? (uintptr_t)a->translated.lines : 0;
    bool changed = c->lyric_song != a->play_count;
    bool new_lyrics = generation != c->lyric_generation;
    bool new_translation = translation != c->lyric_translation;
    if (changed || new_lyrics || new_translation) {
        // Keep a query waiting on its first results. Never substitute a
        // different jump under a selected row when translations arrive.
        bool reset = changed || (new_lyrics && c->lyric_generation) ||
                     (new_translation && c->items[0].op == LYRIC_JUMP);
        if (reset) {
            c->input[0] = 0;
            c->paste_page = PAGES;
        }
        lyric_find_open(a);
        if (reset && generation)
            COPY(c->items[0].title, changed ? "Song changed. Search again." : "Lyrics changed. Search again.");
        return true;
    }
    if (c->lyric_duration != lyric_find_duration(a)) {
        int cursor = c->cursor, top = c->top;
        lyric_find_fill(a, c->lyric_page);
        c->cursor = cursor;
        c->top = top;
    }
    return false;
}

// Enter and click use the same original line index. Do not apply the
// normal line-click fade compensation or round-trip the displayed time.
static inline bool lyric_find_choose(struct app *a, int row) {
    struct controls *c = a->controls;
    if (c->sheet != LYRIC_FIND || lyric_find_update(a) || row < 0 || row >= c->count) return false;
    const struct choice *item = &c->items[row];
    if (item->op == SUBMIT) {
        lyric_find_fill(a, item->argument);
        return false;
    }
    if (item->op != LYRIC_JUMP || !c->lyric_generation || !c->lyric_duration) return false;
    double time = lyrics_time(a, item->argument);
    if (!isfinite(time) || time < 0 || time > a->duration) return false;
    lyrics_ui_seek(a, time);
    a->position_ns = monotonic_now_ns();
    player_action(a, SEEK, time / a->duration);
    return true;
}
