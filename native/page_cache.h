// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <jansson.h>

struct app;
enum { SNAPSHOT_FIRST = 50, SNAPSHOT_END = 60 };
void snapshots_open(struct app *, const char *profile, const char *region);
void snapshots_close(struct app *); // after the ring has released its buffers
void snapshots_clear(struct app *);
void snapshots_region(struct app *, const char *region);
json_t *snapshot_get(struct app *, const char *key); // borrowed, starts an async read on first use
void snapshot_save(struct app *, const char *key, json_t *page);
const char *snapshot_event(struct app *, unsigned tag, int result);
