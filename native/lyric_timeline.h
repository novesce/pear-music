// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <xkbcommon/xkbcommon.h>

// The lyrics editor: the lines in a list, and a strip of time under them
// where each line is a block to drag. Tap sync stamps the next line at the
// playback position on each key press.
enum {
    TIMELINE_SPAN = 20000, // ms of song across the strip
    TIMELINE_MIN_SPAN = 6000,
    TIMELINE_MAX_SPAN = 60000,
    TIMELINE_GAP = 50,  // ms a dragged line keeps from its neighbours
    TIMELINE_SNAP = 8,  // px within which a dragged line meets the playhead
    TIMELINE_NUDGE = 100,
    TIMELINE_LEAD = 30, // percent of the strip before the playhead
};
// Buttons of the editor, for LYRIC_TOOL. A row's index selects that line.
enum timeline_tool {
    TIMELINE_TAP = -1,
    TIMELINE_SAVE = -2,
    TIMELINE_ZOOM_IN = -3,
    TIMELINE_ZOOM_OUT = -4,
    TIMELINE_PLAY = -5,
    TIMELINE_TO_PLAYHEAD = -6,
};
struct lyric_timeline {
    bool tapping;     // tap sync is on
    int next;         // the line the next tap stamps
    int tapped;       // lines before this were stamped in this pass
    int selected;     // the line the arrows and the playhead button move
    int span;         // ms across the strip
    double left;      // s at the strip's left edge, held while dragging
    int strip_x, strip_w; // where the strip was last drawn, logical px
    // A drag of a line's block: from where, and where it would land.
    int drag, drag_x;
    double drag_from, drag_to;
    bool moved;
    unsigned song; // play_count when opened
};
struct lyric_timeline *lyric_timeline(void);
void lyric_timeline_open(struct app *);
int lyric_timeline_sync(struct app *); // refresh selection, return line count
double lyric_timeline_now(const struct app *); // playback position estimate, s
double lyric_timeline_left(struct app *, double now); // strip's left edge, s
double lyric_timeline_end(const struct app *, int index); // where a line's block ends, s
int lyric_timeline_x(const struct lyric_timeline *, double seconds);
void lyric_timeline_press(struct app *, int index, int pointer_x);
void lyric_timeline_move(struct app *, int pointer_x);
void lyric_timeline_release(struct app *, bool commit);
void lyric_timeline_tool(struct app *, int tool);
bool lyric_timeline_tap(struct app *); // stamps the next line now
bool lyric_timeline_key(struct app *, xkb_keysym_t, unsigned mods);
