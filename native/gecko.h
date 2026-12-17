// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_GECKO_H
#define PEAR_GECKO_H
#include "app.h"
enum { GECKO_START = 12440, GECKO_PID, GECKO_LIMIT, GECKO_END };
bool gecko_open(struct app *);
bool gecko_install(struct app *);
void gecko_cancel(struct app *);
void gecko_close(struct app *);
bool gecko_event(struct app *, uint64_t tag, int result, bool more);
bool gecko_busy(const struct app *);
bool gecko_monthly(const struct app *);
bool gecko_managed(const struct app *);
bool gecko_schedule(struct app *, bool enable);
const char *gecko_build(const struct app *);
const char *gecko_status(const struct app *);
int gecko_cli(bool scheduled);
#endif
