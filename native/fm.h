// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_FM_H
#define PEAR_NATIVE_FM_H
#include "app.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    FM_TAG_START = 16650,
    FM_TAG_END = 16699,
    FM_STATION_MAX = 64
};

enum fm_stream_kind {
    FM_STREAM_HLS = 0,
    FM_STREAM_ICECAST = 1,
    FM_STREAM_SHOUTCAST = 2,
    FM_STREAM_APPLE_RADIO = 3
};

struct fm_station {
    char id[65];
    char name[128];
    char genre[64];
    char description[256];
    char stream_url[512];
    char artwork_url[512];
    char banner_url[512];
    char host_name[64];
    char now_title[160];
    char now_artist[160];
    enum fm_stream_kind kind;
    int listeners;
    bool custom;
};

enum fm_presence_status {
    FM_OFFLINE = 0,
    FM_LISTENING = 1,
    FM_HOSTING = 2,
    FM_BROADCASTING = 3
};

struct fm_presence {
    enum fm_presence_status status;
    char station_id[65];
    char station_name[128];
    char track_title[240];
    char track_artist[192];
    char track_album[192];
    char artwork_url[512];
    int listener_count;
    bool playing;
    double position, duration;
    int64_t updated_at;
};

struct fm;

struct fm *fm_open(struct app *a);
void fm_close(struct fm *f);
int fm_station_count(const struct fm *f);
const struct fm_station *fm_station_at(const struct fm *f, int index);
const struct fm_station *fm_station_find(const struct fm *f, const char *id);

bool fm_station_validate(const struct fm_station *st, char *err, size_t err_cap);
bool fm_station_add(struct fm *f, const struct fm_station *st);
bool fm_station_update(struct fm *f, const char *id, const struct fm_station *st);
bool fm_station_remove(struct fm *f, const char *id);
bool fm_station_set_now_playing(struct fm *f, const char *id, const char *title,
                                const char *artist, int listeners);
bool fm_station_set_broadcast(struct fm *f, const char *station_id, bool broadcasting);
bool fm_is_broadcasting(const struct fm *f);

bool fm_manifest_parse(const char *json_text, size_t len, struct fm_station *out, int max_out,
                       int *out_count);
bool fm_manifest_import(struct fm *f, const char *json_text, size_t len, int *imported_count);
int fm_manifest_export(const struct fm *f, char *out, size_t cap);
bool fm_save(const struct fm *f, const char *path);
bool fm_load(struct fm *f, const char *path);

bool fm_tune(struct app *a, const char *station_id);
const struct fm_station *fm_active_station(const struct fm *f);
void fm_sync_radio_tab(struct app *a);

// Live listener presence & Cider-compatible JSON state snapshots.
void fm_update_presence(struct app *a);
void fm_get_presence(const struct app *a, struct fm_presence *out);
int fm_active_listener_count(const struct app *a);
int fm_json_meta(const struct app *a, char *out, size_t cap);
int fm_json_presence(const struct app *a, char *out, size_t cap);
int fm_json_listeners(const struct app *a, char *out, size_t cap);
int fm_json_stations_mine(const struct app *a, char *out, size_t cap);
int fm_handle_route(const struct app *a, const char *path, char *out, size_t cap);
const char *fm_stream_kind_name(enum fm_stream_kind kind);
#endif
