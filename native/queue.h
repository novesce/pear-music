// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_QUEUE_H
#define PEAR_QUEUE_H
#include "app.h"

// QUEUE owns the playback snapshot. Local paths live in the app arena.
bool queue_can_start_record(struct app *, int count);
void queue_start_record(struct app *, const struct list *, int index);
bool queue_add_record(struct app *, const struct list *);
bool queue_can_start(struct app *, enum page);
bool queue_active(const struct app *);
void queue_start(struct app *, enum page, int index);
void queue_station(struct app *, const struct song *station);
int queue_step(const struct app *, int direction, bool automatic);
bool queue_request(struct app *, const struct song *);
bool queue_suggest(struct app *, const struct song *);
bool queue_batch(struct app *, enum action);
bool queue_drop(struct app *, int before);
bool queue_control(struct app *, enum action, double index);
// One in-memory undo for queue_batch, DEQUEUE or CLEAR_QUEUE. Dispatch
// UNDO_QUEUE to queue_undo. Forget on profile reset, before lists_close,
// and on track changes that bypass queue_start and queue_station.
bool queue_can_undo(const struct app *);
bool queue_undo(struct app *);
void queue_forget_undo(struct app *);
unsigned queue_random(struct app *, unsigned count); // uniform in [0, count)
#endif
