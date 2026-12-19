// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CIDER_H
#define PEAR_CIDER_H
#include "plugins.h"
#include <jansson.h>

enum {
    CIDER_START = 780,
    CIDER_END = 790,
    CIDER_LIVE_START = 11000,
    CIDER_LIVE_END = 11500,
    CIDER_MAX_SLOTS = 4,
    // Assigned disjoint io_uring tag range for slots 1..3 (within 16400..16599).
    CIDER_MULTI_TAG_BASE = 16420,
    CIDER_MULTI_TAG_STRIDE = 8,
    CIDER_MULTI_TAG_END = 16460
};
// Loading never runs JavaScript. Static commands are translated to fixed
// native operations and remain available without WebKit or a sandbox.
bool cider_load(struct app *, const char *absolute_path);
bool cider_load_slot(struct app *, int slot, const char *absolute_path);
void cider_event(struct app *, uint64_t tag, int result);
const struct plugin_pack *cider_pack(const struct app *);

struct cider_view {
    char name[145], id[129], version[65], labels[64][193], copy[4096];
    int count;
    bool running, ready, playback, queue, spectrum;
};
const struct cider_view *cider_view(const struct app *);
const struct cider_view *cider_slot_view(const struct app *, int slot);
int cider_slot_count(const struct app *);
int cider_active_slot(const struct app *);
bool cider_select_slot(struct app *, int slot);
int cider_find_slot(const struct app *, const char *id);
bool cider_unload_id(struct app *, const char *id);
bool cider_start(struct app *, bool allow_playback, bool allow_queue);
bool cider_start_granted(struct app *, bool allow_playback, bool allow_queue, bool allow_spectrum);
bool cider_start_slot(struct app *, int slot, bool allow_playback, bool allow_queue, bool allow_spectrum);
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
void cider_stop(struct app *); // before ring_close (active slot)
void cider_stop_slot(struct app *, int slot);
void cider_stop_all(struct app *);
void cider_forget(struct app *);
void cider_forget_slot(struct app *, int slot);
void cider_clear_copy(struct app *);
void cider_update(struct app *);
bool cider_live_event(struct app *, uint64_t tag, int result, bool more);
void cider_close(struct app *); // after ring_close

// Persistent per-plugin config (atomic 0600 JSON under plugin-config/<id>.json).
bool cider_valid_id(const char *id);
bool cider_config_path(const struct app *, const char *plugin_id, char *out, size_t cap);
json_t *cider_config_load(const struct app *, const char *plugin_id);
bool cider_config_save(const struct app *, const char *plugin_id, const json_t *cfg);
bool cider_request_install(struct app *, const char *source, char *out_id, size_t cap);
const char *cider_pending_install(const struct app *);
#endif
