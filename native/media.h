// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_MEDIA_H
#define PEAR_MEDIA_H
#include <stdint.h>
#include <stdbool.h>
struct app;
struct media;
struct media *media_open(struct app *);
void media_event(struct media *, uint64_t tag, int res, bool more);
void media_publish(struct media *);
void media_free(struct media *);
#endif
