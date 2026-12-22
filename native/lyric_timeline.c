// SPDX-License-Identifier: GPL-3.0-only
// The lyrics editor's state and behaviour, apart from its drawing (in
// lyric_timeline_view.h). Times change only through lyrics.c, which keeps
// lines in order and marks the lyrics as edited until they are saved.
#include "lyric_timeline.h"
#include "controls.h"
#include "lyrics.h"
#include "spicy_lyrics.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static struct lyric_timeline state = {.span = TIMELINE_SPAN, .drag = -1};
struct lyric_timeline *lyric_timeline(void) { return &state; }

static void say(struct app *a, const char *s) {
    COPY(a->status, s);
    if (a->controls) COPY(a->controls->hint, s);
    a->dirty = true;
}
static void hint(struct app *a) {
    if (!a->controls) return;
    const char *s = state.tapping ? "Press Space as each line starts. Backspace goes back a line."
                    : lyrics_time(a, 0) < 0 ? "Start tap sync to time these lines."
                    : "Drag a line or use the arrow keys. Space plays. T starts tap sync.";
    COPY(a->controls->hint, s);
    a->dirty = true;
}
// The sheet obscures the player's status. Keep errors visible by the tools.
static bool timing_result(struct app *a, bool ok) {
    if (ok)
        hint(a);
    else if (a->controls)
        COPY(a->controls->hint, a->status);
    return ok;
}
void lyric_timeline_open(struct app *a) {
    struct lyric_timeline *t = &state;
    t->song = a->play_count;
    t->tapping = t->moved = false;
    t->drag = -1;
    int current = lyrics_current(a);
    t->selected = t->next = current > 0 ? current : 0;
    if (t->span < TIMELINE_MIN_SPAN || t->span > TIMELINE_MAX_SPAN) t->span = TIMELINE_SPAN;
    hint(a);
}
// Another song starts the editor over; lines may have come or gone.
int lyric_timeline_sync(struct app *a) {
    struct lyric_timeline *t = &state;
    if (t->song != a->play_count) lyric_timeline_open(a);
    int n = lyrics_count(a);
    if (t->selected >= n) t->selected = n - 1;
    if (t->next >= n) t->next = n - 1;
    if (t->selected < 0) t->selected = 0;
    if (t->next < 0) t->next = 0;
    if (t->drag >= n) t->drag = -1;
    return n;
}
// Where playback is now, from the last report and the time since, as the
// player keeps playing between reports.
double lyric_timeline_now(const struct app *a) {
    double s = isfinite(a->position) ? a->position : 0;
    if (a->playing && !a->pending && a->position_ns) {
        uint64_t ns = monotonic_now_ns();
        if (ns > a->position_ns && ns - a->position_ns < 5000000000u)
            s += (double)(ns - a->position_ns) / 1e9 * (a->speed > 0 ? a->speed : 1);
    }
    if (a->duration > 0 && s > a->duration) s = a->duration;
    return s < 0 ? 0 : s;
}
// The strip follows the playhead while it plays or taps, and the chosen
// line while paused. A drag holds it still.
double lyric_timeline_left(struct app *a, double now) {
    struct lyric_timeline *t = &state;
    if (t->drag >= 0) return t->left;
    double span = t->span / 1000.0, anchor = now;
    if (!t->tapping && !a->playing && !a->seekbar.dragging && lyrics_time(a, t->selected) >= 0)
        anchor = lyrics_time(a, t->selected);
    double left = anchor - span * TIMELINE_LEAD / 100;
    if (a->duration > span && left > a->duration - span) left = a->duration - span;
    t->left = left < 0 ? 0 : left;
    return t->left;
}
// A line's block runs to its sung end, or else to the next line, at most
// eight seconds on.
double lyric_timeline_end(const struct app *a, int index) {
    double start = lyrics_time(a, index), end = lyrics_end(a, index), next = lyrics_time(a, index + 1);
    if (end <= start) end = next > start ? fmin(next, start + 8) : start + 3;
    return fmax(end, start + .3);
}
int lyric_timeline_x(const struct lyric_timeline *t, double seconds) {
    return t->strip_x + (int)lround((seconds - t->left) * 1000 / t->span * t->strip_w);
}
// Where a dragged line would start: the pointer's travel in song time,
// snapped to the playhead nearby, kept a little apart from its neighbours.
static double lyric_timeline_drop(const struct app *a, int pointer_x) {
    const struct lyric_timeline *t = &state;
    if (t->drag < 0 || t->strip_w <= 0) return t->drag_from;
    double to = t->drag_from + (pointer_x - t->drag_x) * (t->span / 1000.0) / t->strip_w;
    double now = lyric_timeline_now(a);
    if (abs(lyric_timeline_x(t, to) - lyric_timeline_x(t, now)) <= TIMELINE_SNAP) to = now;
    double gap = TIMELINE_GAP / 1000.0;
    double lo = t->drag > 0 ? lyrics_time(a, t->drag - 1) + gap : 0;
    double hi = t->drag + 1 < lyrics_count(a) ? lyrics_time(a, t->drag + 1) - gap : 1e6;
    if (a->duration > 0 && hi > a->duration) hi = a->duration;
    if (lo > hi) return t->drag_from;
    to = fmin(fmax(to, lo), hi);
    return round(to * 1000) / 1000;
}
void lyric_timeline_press(struct app *a, int index, int pointer_x) {
    struct lyric_timeline *t = &state;
    int n = lyric_timeline_sync(a);
    if (index < 0 || index >= n || lyrics_time(a, index) < 0) return;
    t->drag = t->selected = index;
    if (t->tapping) t->next = index;
    t->drag_x = pointer_x;
    t->drag_from = t->drag_to = lyrics_time(a, index);
    t->moved = false;
    a->dirty = true;
}
void lyric_timeline_move(struct app *a, int pointer_x) {
    struct lyric_timeline *t = &state;
    if (t->drag < 0) return;
    if (abs(pointer_x - t->drag_x) > 2) t->moved = true;
    if (!t->moved) return;
    t->drag_to = lyric_timeline_drop(a, pointer_x);
    a->dirty = true;
}
void lyric_timeline_release(struct app *a, bool commit) {
    struct lyric_timeline *t = &state;
    int index = t->drag;
    t->drag = -1;
    a->dirty = true;
    if (index < 0 || !commit || !t->moved || t->song != a->play_count) return;
    if (lyrics_time(a, index) == t->drag_from && fabs(t->drag_to - t->drag_from) >= .0005)
        timing_result(a, lyrics_retime(a, index, t->drag_to));
}
static void seek(struct app *a, double s) {
    if (a->duration <= 0 || !player_seekable(a)) return;
    s = fmin(fmax(s, 0), a->duration);
    lyrics_ui_seek(a, s);
    a->position_ns = monotonic_now_ns();
    player_action(a, SEEK, s / a->duration);
}
static void start_tapping(struct app *a) {
    struct lyric_timeline *t = &state;
    int n = lyric_timeline_sync(a);
    if (!n) {
        say(a, "Load lyrics first.");
        return;
    }
    // Arming tap sync alone must never modify an untimed draft.
    t->next = lyrics_time(a, 0) < 0 ? 0 : t->selected;
    t->selected = t->tapped = t->next;
    t->tapping = true;
    hint(a);
}
// Keep other timestamps intact until a tap overtakes an unstamped line.
// Only then push the remaining lines forward together.
bool lyric_timeline_tap(struct app *a) {
    struct lyric_timeline *t = &state;
    int n = lyric_timeline_sync(a);
    if (!t->tapping || !n) return false;
    double now = lyric_timeline_now(a);
    int at = t->next;
    if (lyrics_time(a, 0) < 0) {
        double end = a->duration > 0 ? a->duration : now + 4.0 * n;
        if (!timing_result(a, lyrics_spread(a, now, end))) return false;
        at = t->next = 0;
    } else {
        bool push = at + 1 < n && at + 1 >= t->tapped &&
                    round(now * 1000) >= round(lyrics_time(a, at + 1) * 1000);
        if (!timing_result(a, push ? lyrics_ripple(a, at, now) : lyrics_retime(a, at, now))) return false;
    }
    t->selected = at;
    if (t->tapped < at + 1) t->tapped = at + 1;
    if (++t->next >= n) {
        t->next = n - 1;
        t->tapping = false;
        say(a, "Tap sync finished. Save the LRC to keep your changes.");
    }
    return true;
}
static void step_back(struct app *a) {
    struct lyric_timeline *t = &state;
    if (t->next > 0) t->next--;
    t->selected = t->next;
    // A little before the line, to hear it come and tap it again.
    if (lyrics_time(a, t->next) >= 0) seek(a, lyrics_time(a, t->next) - 3);
    a->dirty = true;
}
static void nudge(struct app *a, int ms) {
    struct lyric_timeline *t = &state;
    double s = lyrics_time(a, t->selected);
    if (s >= 0) timing_result(a, lyrics_retime(a, t->selected, fmax(0, s + ms / 1000.0)));
}
void lyric_timeline_tool(struct app *a, int tool) {
    struct lyric_timeline *t = &state;
    int n = lyric_timeline_sync(a);
    switch (tool) {
    case TIMELINE_TAP:
        if (t->tapping) {
            t->tapping = false;
            hint(a);
        } else
            start_tapping(a);
        break;
    case TIMELINE_SAVE:
        if (lyrics_time(a, 0) < 0)
            say(a, "Time the lyrics with tap sync before saving.");
        else
            open_menu(a, LYRIC_SAVE);
        break;
    case TIMELINE_ZOOM_IN:
        t->span = t->span * 2 / 3 < TIMELINE_MIN_SPAN ? TIMELINE_MIN_SPAN : t->span * 2 / 3;
        break;
    case TIMELINE_ZOOM_OUT:
        t->span = t->span * 3 / 2 > TIMELINE_MAX_SPAN ? TIMELINE_MAX_SPAN : t->span * 3 / 2;
        break;
    case TIMELINE_PLAY:
        player_action(a, PLAY, 0);
        break;
    case TIMELINE_TO_PLAYHEAD:
        if (t->tapping)
            lyric_timeline_tap(a);
        else if (n)
            timing_result(a, lyrics_retime(a, t->selected, lyric_timeline_now(a)));
        break;
    default:
        if (tool < 0 || tool >= n) break;
        // A line picked from the list: tapping goes on from it, and playback
        // starts just before it.
        t->selected = tool;
        if (t->tapping) t->next = tool;
        if (lyrics_time(a, tool) >= 0) seek(a, lyrics_time(a, tool) - (t->tapping ? 3 : 1));
        break;
    }
    a->dirty = true;
}
static void step_line(struct app *a, int by) {
    struct lyric_timeline *t = &state;
    int n = lyric_timeline_sync(a);
    if (!n || t->drag >= 0) return;
    int *line = t->tapping ? &t->next : &t->selected;
    *line += by;
    if (*line < 0) *line = 0;
    if (*line >= n) *line = n - 1;
    t->selected = *line;
    a->dirty = true;
}
bool lyric_timeline_key(struct app *a, xkb_keysym_t key, unsigned mods) {
    struct lyric_timeline *t = &state;
    lyric_timeline_sync(a);
    if (t->drag >= 0) {
        if (key == XKB_KEY_Escape) lyric_timeline_release(a, false);
        return true;
    }
    if ((mods & 13) && !(mods == 1 && (key == XKB_KEY_s || key == XKB_KEY_S))) return false;
    switch (key) {
    case XKB_KEY_space:
        if (t->tapping && a->playing)
            lyric_timeline_tap(a);
        else
            player_action(a, PLAY, 0);
        break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        lyric_timeline_tool(a, TIMELINE_TO_PLAYHEAD);
        break;
    case XKB_KEY_BackSpace:
        if (!t->tapping) return false;
        step_back(a);
        break;
    case XKB_KEY_Escape:
        if (!t->tapping) return false; // closes the editor
        t->tapping = false;
        hint(a);
        break;
    case XKB_KEY_Up:
    case XKB_KEY_Down:
        step_line(a, key == XKB_KEY_Down ? 1 : -1);
        break;
    case XKB_KEY_Left:
    case XKB_KEY_Right:
        nudge(a, (key == XKB_KEY_Left ? -1 : 1) * (mods & 2 ? TIMELINE_NUDGE / 10 : TIMELINE_NUDGE));
        break;
    case XKB_KEY_t:
    case XKB_KEY_T:
        lyric_timeline_tool(a, TIMELINE_TAP);
        break;
    case XKB_KEY_s:
    case XKB_KEY_S:
        lyric_timeline_tool(a, TIMELINE_SAVE);
        break;
    case XKB_KEY_plus:
    case XKB_KEY_equal:
    case XKB_KEY_KP_Add:
        lyric_timeline_tool(a, TIMELINE_ZOOM_IN);
        break;
    case XKB_KEY_minus:
    case XKB_KEY_KP_Subtract:
        lyric_timeline_tool(a, TIMELINE_ZOOM_OUT);
        break;
    default:
        return false;
    }
    a->dirty = true;
    return true;
}
