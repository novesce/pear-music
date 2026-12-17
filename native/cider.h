// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CIDER_H
#define PEAR_CIDER_H
#include "plugins.h"

enum { CIDER_START = 780, CIDER_END = 790, CIDER_LIVE_START = 11000, CIDER_LIVE_END = 11500 };
// Loading never runs JavaScript. Static commands are translated to fixed
// native operations and remain available without WebKit or a sandbox.
bool cider_load(struct app *, const char *absolute_path);
void cider_event(struct app *, uint64_t tag, int result);
const struct plugin_pack *cider_pack(const struct app *);

struct cider_view {
    char name[145], id[129], version[65], labels[64][193], copy[4096];
    int count;
    bool running, ready, playback, queue, spectrum;
};
const struct cider_view *cider_view(const struct app *);
bool cider_start(struct app *, bool allow_playback, bool allow_queue);
bool cider_start_granted(struct app *, bool allow_playback, bool allow_queue, bool allow_spectrum);
enum cider_request {
    CIDER_REQUEST_NONE,
    CIDER_REQUEST_STUDIO,
    CIDER_REQUEST_AIRPLAY,
    CIDER_REQUEST_MINI
};
enum cider_request cider_poll(struct app *);
bool cider_meter(const struct app *);
void cider_feed(struct app *, const uint8_t levels[28]);
void cider_show(struct app *);
void cider_run(struct app *, int index);
void cider_stop(struct app *); // before ring_close
void cider_forget(struct app *);
void cider_clear_copy(struct app *);
void cider_update(struct app *);
bool cider_live_event(struct app *, uint64_t tag, int result, bool more);
void cider_close(struct app *); // after ring_close
#endif
