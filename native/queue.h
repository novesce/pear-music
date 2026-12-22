// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_QUEUE_H
#define PEAR_QUEUE_H
#include "app.h"

// QUEUE owns the playback snapshot. Local paths live in the app arena.
bool queue_can_start(const struct app *, enum page);
bool queue_active(const struct app *);
void queue_start(struct app *, enum page, int index);
void queue_station(struct app *, const struct song *station);
int queue_step(const struct app *, int direction, bool automatic);
bool queue_request(struct app *, const struct song *);
bool queue_suggest(struct app *, const struct song *);
bool queue_batch(struct app *, enum action);
bool queue_drop(struct app *, int before);
bool queue_control(struct app *, enum action, double index);
unsigned queue_random(struct app *, unsigned count); // uniform in [0, count)
#endif
