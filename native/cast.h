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

// Enhanced Cast receiver protocol (custom namespace, synced lyrics, preload, direct URL/HLS).
void cast_set_receiver(struct app *, const char *app_id, const char *custom_ns);
const char *cast_app_id(const struct app *);
const char *cast_namespace(const struct app *);
void cast_set_direct_mode(struct app *, bool enable);
bool cast_direct_mode(const struct app *);
void cast_set_lyrics_visible(struct app *, bool visible);
bool cast_lyrics_visible(const struct app *);
bool cast_send_command(struct app *, const char *action, double value, bool muted);
size_t cast_serialize_lyrics(const struct app *, const char *play_id, char *out, size_t cap);
size_t cast_serialize_preload(const struct app *, char *out, size_t cap);
#endif
