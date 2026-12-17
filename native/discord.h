// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_DISCORD_H
#define PEAR_DISCORD_H
#include <stdbool.h>
#include <stdint.h>

struct app;
enum { DISCORD_START = 640, DISCORD_END = 660 };
void discord_update(struct app *);
void discord_event(struct app *, uint64_t tag, int result, bool more);
void discord_close(struct app *);
const char *discord_status(const struct app *);
#endif
