// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <jansson.h>
#include <stdio.h>
#include <string.h>

// Both the listening room and resume links take an ID from another device.
// Only catalog metadata for that exact song can enter playback.
static inline const char *lookup_field(json_t *item, const char *field) {
    const char *s = json_string_value(json_object_get(item, field));
    if (!s) return "";
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        if (*p < 32 || *p == 127) return "";
    return s;
}

static inline bool catalog_lookup_song(const char *expected, json_t *data, struct song *out) {
    json_t *items = json_object_get(data, "results");
    if (json_integer_value(json_object_get(data, "resultCount")) != 1 || json_array_size(items) != 1)
        return false;
    json_t *item = json_array_get(items, 0);
    char id[24];
    snprintf(id, sizeof id, "%lld", (long long)json_integer_value(json_object_get(item, "trackId")));
    const char *name = lookup_field(item, "trackName"), *artist = lookup_field(item, "artistName");
    if (strcmp(id, expected) || strcmp(lookup_field(item, "wrapperType"), "track") ||
        strcmp(lookup_field(item, "kind"), "song") || !*name || !*artist)
        return false;
    struct song track = {0};
    COPY(track.id, id);
    COPY(track.name, name);
    COPY(track.artist, artist);
    COPY(track.album, lookup_field(item, "collectionName"));
    const char *art = lookup_field(item, "artworkUrl100");
    if (!strncmp(art, "https://", 8) && strlen(art) < sizeof track.art) {
        const char *host = art + 8, *path = strchr(host, '/');
        if (path && path - host > 13 && !strncmp(path - 13, ".mzstatic.com", 13) &&
            strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") ==
                (size_t)(path - host))
            COPY(track.art, art);
    }
    json_int_t ms = json_integer_value(json_object_get(item, "trackTimeMillis"));
    if (ms >= 1000 && ms <= 86400000) track.duration = (int)(ms / 1000);
    *out = track;
    return true;
}
