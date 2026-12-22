// SPDX-License-Identifier: GPL-3.0-only
// Replay in the app: recording plays, the page's state, its sheets and the
// share card. The log and its numbers are in replay.c.
#ifndef PEAR_REPLAY_PANEL_H
#define PEAR_REPLAY_PANEL_H
#include "controls.h"
#include "replay.h"

enum { REPLAY_CARD_W = 1080, REPLAY_CARD_H = 1350 };
// The page's buttons: an action in the low byte, an index above it.
enum replay_button {
    RB_MONTH,
    RB_YEAR,
    RB_ALL,
    RB_MONTHS,
    RB_YEARS,
    RB_EARLIER,
    RB_LATER,
    RB_GOAL,
    RB_SHARE,
    RB_SONG,
    RB_ARTIST,
    RB_ALBUM,
    RB_HISTORY
};
struct replay_state {
    struct replay_log log;
    struct replay_cache cache;
    struct replay_clock clock;
    struct replay_period period;
    char path[PATH_MAX];
    int fd;
    bool loaded, broken, recording;
    char notice[200];
    int goal_entry; // the kind of goal the minutes sheet sets
    int64_t second; // the last wall-clock second seen, and its UTC offset
    int32_t gmtoff;
};

// The user's log in the data folder; snapshots pass their own file.
bool replay_open(struct app *, const char *path);
void replay_close(struct app *);
// Each loop: follow the player. Without `record` nothing is written.
void replay_update(struct app *, bool record);
int32_t replay_today(struct app *);
// The page's numbers for the chosen period, aggregated once and cached.
const struct replay_summary *replay_current(struct app *, struct replay_now *);
void replay_period_name(const struct replay_period *, char *out, size_t n);
void replay_action(struct app *, int data);
void replay_menu(struct app *, enum sheet);
void replay_choose(struct app *, int argument);
void replay_submit(struct app *, enum sheet, const char *text);
// Draw the card and save it as PNG. Reports the path in the status line.
bool replay_card_save(struct app *, const char *path, bool replace);
const char *replay_card_name(struct app *, char *out, size_t n);
// In ui.c: the card at REPLAY_CARD_W x REPLAY_CARD_H, opaque RGBA.
bool replay_card_draw(struct app *, uint32_t *rgba);
#endif
