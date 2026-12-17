// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_FOLDER_H
#define PEAR_FOLDER_H
#include <stdbool.h>
#include <stdint.h>
struct app;
bool folder_open(struct app *, const char *absolute);
void folder_event(struct app *, uint64_t tag, int res, bool more);
void folder_free(struct app *);
#endif
