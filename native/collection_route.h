// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <string.h>

// Only these collection paths may reach the REST client or browser bridge.
// Keep in sync with the route check in src/Apple/Session.js.
static inline bool collection_route(const char *route) {
    if (!route) return false;
    if (!strncmp(route, "catalog/albums/", 15)) {
        const char *id = route + 15;
        size_t digits = strspn(id, "0123456789");
        return digits && digits <= 20 && *id != '0' && !strcmp(id + digits, "/tracks");
    }
    static const char *const roots[] = {"songs",     "albums",   "artists",
                                        "playlists", "editable", "favorite-playlists",
                                        "recently-added"};
    for (size_t i = 0; i < sizeof roots / sizeof *roots; ++i)
        if (!strcmp(route, roots[i])) return true;
    const char *tail = "/tracks";
    if (!strncmp(route, "albums/l.", 9))
        route += 9;
    else if (!strncmp(route, "playlists/p.", 12))
        route += 12;
    else if (!strncmp(route, "catalog/playlists/pl.", 21))
        route += 21;
    else if (!strncmp(route, "artists/r.", 10)) {
        route += 10;
        tail = "/albums";
    } else
        return false;
    size_t n = strspn(route, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
    return n && n <= 126 && !strcmp(route + n, tail);
}
