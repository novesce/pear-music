// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_DEEPLINK_H
#define PEAR_DEEPLINK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct app;

enum deeplink_kind {
    DL_NONE,
    DL_SONG,
    DL_RESUME,
    DL_ALBUM,
    DL_ARTIST,
    DL_PLAYLIST,
    DL_STATION,
    DL_VIDEO,
    DL_SEARCH,
    DL_HOME,
    DL_LIBRARY,
    DL_SETTINGS,
    DL_LYRICS,
    DL_PLAY,
    DL_PAUSE,
    DL_NEXT,
    DL_PREV,
    DL_PLUGIN,
    DL_THEME
};

struct deeplink {
    enum deeplink_kind kind;
    unsigned seconds;
    char market[3];
    char id[128];
    char query[256];
    char target[512];
};

bool deeplink_scheme_supported(const char *url);
bool deeplink_parse(const char *url, struct deeplink *out);
bool deeplink_open(struct app *a, const char *url);
void deeplink_received(struct app *, unsigned, const unsigned char *, size_t);
bool deeplink_format_apple_url(const struct app *a, const char *id, bool video, char *out, size_t cap);

// Single-instance D-Bus forwarding on org.pear.Music.
// Returns true if an existing instance accepted the URL (caller should exit 0).
bool deeplink_forward(const char *url);
// Optional async receiver bound to the session bus via io_uring.
enum { DEEPLINK_TAG_BASE = 15180, DEEPLINK_TAG_COUNT = 8 };
struct deeplink_bus;
struct deeplink_bus *deeplink_bus_open(struct app *a);
bool deeplink_bus_event(struct deeplink_bus *b, uint64_t tag, int res, bool more);
void deeplink_bus_free(struct deeplink_bus *b);
#endif
