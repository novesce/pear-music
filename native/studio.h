// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>
struct app;
void pear_transition(struct app *a, int milliseconds, bool adaptive, int tempo, int loudness,
                     bool energy);
bool studio_apply(struct app *);
bool studio_sync(struct app *);
// Sends the Sing amount live, starting or stopping Studio when only Sing needs it.
bool studio_sing(struct app *);
// The song plays as Apple's headphone mix, which the headphone scene must not process again.
bool studio_binaural(const struct app *);
void studio_close(struct app *);
void studio_update(struct app *);
bool studio_event(struct app *, uint64_t, int, bool);
const char *studio_status(const struct app *);
enum { STUDIO_NOTICE = 14000, STUDIO_WATCHDOG, STUDIO_END };
