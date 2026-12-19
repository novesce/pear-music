// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_MEDIA_H
#define PEAR_MEDIA_H
#include <stdbool.h>
#include <stdint.h>
struct app;
struct media;
struct media *media_open(struct app *);
void media_event(struct media *, uint64_t tag, int result, bool more);
void media_publish(struct media *);
void media_free(struct media *);
// Provided by main.c to raise/hide the Wayland window from MPRIS or the tray.
void pear_window_raise(struct app *);
void pear_window_hide(struct app *);
void pear_window_toggle(struct app *);
bool pear_window_hidden(const struct app *);
#endif
