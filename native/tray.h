// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_TRAY_H
#define PEAR_TRAY_H
#include <stdbool.h>
#include <stdint.h>

struct app;
struct tray;
enum { TRAY_START = 15000, TRAY_END = 15099 };

struct tray *tray_open(struct app *a);
void tray_event(struct tray *t, uint64_t tag, int res, bool more);
void tray_update(struct tray *t);
void tray_close(struct tray *t);
bool tray_active(const struct tray *t);
const char *tray_status(const struct tray *t);
#endif
