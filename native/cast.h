// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CAST_H
#define PEAR_CAST_H
#include "app.h"
enum { CAST_START = 12000, CAST_TIMEOUT, CAST_ROUTE, CAST_END };
bool cast_scan(struct app *);
int cast_count(const struct app *);
const char *cast_name(const struct app *, int index);
const char *cast_address(const struct app *, int index);
bool cast_start(struct app *, const char *address);
bool cast_busy(const struct app *);
bool cast_live(const struct app *);
const char *cast_status(const struct app *);
bool cast_event(struct app *, uint64_t tag, int result, bool more);
void cast_stop(struct app *);
void cast_update_metadata(struct app *);
void cast_close(struct app *);
#endif
