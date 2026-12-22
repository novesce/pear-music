// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_OUTPUT_H
#define PEAR_OUTPUT_H
#include "app.h"

enum {
    OUTPUT_DATA = 680,
    OUTPUT_PID,
    OUTPUT_TIMEOUT,
    OUTPUT_PARENT,
    OUTPUT_RECHECK,
    OUTPUT_RAOP_DATA,
    OUTPUT_RAOP_PID,
    OUTPUT_RAOP_REFRESH,
    OUTPUT_END
};
bool output_refresh(struct app *);
bool output_discover(struct app *, bool enable);
bool output_discovering(const struct app *);
int output_count(const struct app *);
const char *output_name(const struct app *, int index);
int output_active(const struct app *);
bool output_select(struct app *, int index, pid_t firefox_child);
const char *output_selected(void);
uint64_t output_revision(const struct app *);
bool output_overridden(const struct app *);
int output_override_state(const struct app *);
bool output_override(struct app *, const char *name, pid_t firefox_child);
// Release a vanished private sink without moving streams on the server.
bool output_lost(struct app *, const char *name);
void output_update(struct app *, pid_t firefox_child);
bool output_event(struct app *, uint64_t tag, int result, bool more);
bool output_child(void);         // only in the player child immediately before execv
void output_close(struct app *); // before ring_close
#endif
