// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_SCROBBLE_H
#define PEAR_SCROBBLE_H
#include "app.h"

enum { SC_LASTFM, SC_LIBREFM, SC_MALOJA, SC_LISTENBRAINZ, SC_SERVICES };
enum { SC_START = 750, SC_END = 795, SC_OAUTH_START = 15400, SC_OAUTH_END = 15499 };
const char *scrobble_name(int index);
const char *scrobble_status(const struct app *, int index);
bool scrobble_enabled(const struct app *, int index);
bool scrobble_toggle(struct app *, int index);
// Import a private JSON account for this session, initially sharing nothing.
bool scrobble_import(struct app *, int index, const char *absolute_path);
bool scrobble_ready(const struct app *, int index);
bool scrobble_history(const struct app *, int index);
bool scrobble_live(const struct app *, int index);
const char *scrobble_destination(const struct app *, int index);
bool scrobble_set(struct app *, int index, bool history, bool live);
bool scrobble_oauth_start(struct app *, int index);
const char *scrobble_oauth_status(const struct app *);
void scrobble_update(struct app *);
bool scrobble_event(struct app *, uint64_t tag, int res, bool more);
void scrobble_close(struct app *);

// Pure, separately testable listening clock. No account data is stored here.
struct listening_clock {
    char id[25];
    int64_t start, last;
    double heard, position;
    bool advancing, announced, submitted;
};
enum report_kind { REPORT_NONE, REPORT_LIVE, REPORT_LISTEN };
enum report_kind scrobble_observe(struct listening_clock *, const struct app *, int64_t tick_ms,
                                  int64_t unix_time, bool history, bool live);
bool scrobble_check(void);
#endif
