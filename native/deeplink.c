// SPDX-License-Identifier: GPL-3.0-only
#include "deeplink.h"
#include "app.h"
#include "catalog_song.h"
#include "cider.h"
#include "controls.h"
#include "theme.h"
#include <ctype.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>

#ifdef PEAR_DBUS
#include <dbus/dbus.h>
#define DL_SERVICE "org.pear.Music"
#define DL_PATH "/org/pear/Music"
#define DL_IFACE "org.pear.Music"
#endif

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, size_t len, char *dst, size_t cap) {
    if (!cap) return;
    size_t out = 0;
    for (size_t i = 0; i < len && out + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '+')
            dst[out++] = ' ';
        else if (c == '%' && i + 2 < len) {
            int hi = hexval(src[i + 1]), lo = hexval(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                char decoded = (char)((hi << 4) | lo);
                if ((unsigned char)decoded >= 32 && decoded != 127) dst[out++] = decoded;
                i += 2;
            }
        } else if (c >= 32 && c != 127)
            dst[out++] = (char)c;
    }
    dst[out] = 0;
}

static bool valid_id(const char *s, bool numeric_only) {
    if (!s || !*s || strlen(s) > 120) return false;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (numeric_only) {
            if (!isdigit(c)) return false;
        } else if (!(isalnum(c) || c == '.' || c == '-' || c == '_'))
            return false;
    }
    return true;
}

static bool query_param(const char *query, const char *name, char *out, size_t cap) {
    if (!query || !*query || !name) return false;
    size_t nlen = strlen(name);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t part = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', part);
        if (eq && (size_t)(eq - p) == nlen && !strncasecmp(p, name, nlen)) {
            url_decode(eq + 1, part - nlen - 1, out, cap);
            return out[0] != 0;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

bool deeplink_scheme_supported(const char *url) {
    if (!url || !*url) return false;
    static const char *const prefixes[] = {
        "pear://", "cider://", "music://", "itms://", "itmss://", "itunes://",
        "cider-plugin://", "plugin://", "cider-theme://", "theme://",
        "https://music.apple.com/", "http://music.apple.com/",
    };
    for (size_t i = 0; i < LEN(prefixes); i++)
        if (!strncasecmp(url, prefixes[i], strlen(prefixes[i]))) return true;
    return false;
}

bool deeplink_format_apple_url(const struct app *a, const char *id, bool video, char *out, size_t cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!id || !*id || strlen(id) > 24 || strspn(id, "0123456789") != strlen(id)) return false;
    const char *market = (a && strlen(a->market) == 2 &&
                          strspn(a->market, "abcdefghijklmnopqrstuvwxyz") == 2)
                             ? a->market
                             : "us";
    int n = snprintf(out, cap, "https://music.apple.com/%s/%s/%s", market,
                     video ? "music-video" : "song", id);
    return n > 0 && (size_t)n < cap;
}

static bool extract_last_segment_id(const char *path, char *out, size_t cap) {
    if (!path || !*path) return false;
    const char *last = strrchr(path, '/');
    const char *seg = last ? last + 1 : path;
    if (!*seg) return false;
    url_decode(seg, strlen(seg), out, cap);
    return out[0] != 0;
}

static bool is_market(const char *seg, size_t len) {
    return len == 2 && islower((unsigned char)seg[0]) && islower((unsigned char)seg[1]);
}

static void parse_segments(const char *path, const char *query, struct deeplink *out) {
    char clean[512];
    size_t plen = strlen(path);
    if (plen >= sizeof clean) plen = sizeof clean - 1;
    memcpy(clean, path, plen);
    clean[plen] = 0;
    while (plen > 0 && clean[plen - 1] == '/') clean[--plen] = 0;

    const char *p = clean;
    while (*p == '/') p++;

    // Split up to 6 path segments.
    const char *segs[6];
    size_t slen[6];
    int nseg = 0;
    while (*p && nseg < 6) {
        const char *slash = strchr(p, '/');
        segs[nseg] = p;
        slen[nseg] = slash ? (size_t)(slash - p) : strlen(p);
        nseg++;
        if (!slash) break;
        p = slash + 1;
        while (*p == '/') p++;
    }
    if (!nseg) {
        out->kind = DL_HOME;
        return;
    }

    int idx = 0;
    if (is_market(segs[0], slen[0]) && nseg > 1) {
        out->market[0] = segs[0][0];
        out->market[1] = segs[0][1];
        out->market[2] = 0;
        idx = 1;
    } else if (nseg == 1 && is_market(segs[0], slen[0])) {
        out->market[0] = segs[0][0];
        out->market[1] = segs[0][1];
        out->market[2] = 0;
        out->kind = DL_HOME;
        return;
    }

    char head[64] = {0};
    size_t hlen = slen[idx] < sizeof head - 1 ? slen[idx] : sizeof head - 1;
    memcpy(head, segs[idx], hlen);
    for (size_t i = 0; i < hlen; i++) head[i] = (char)tolower((unsigned char)head[i]);

    // Check song query parameter ?i=12345 on album URLs (standard Apple Music song link).
    char qi[64] = {0};
    if (query_param(query, "i", qi, sizeof qi) && valid_id(qi, true)) {
        out->kind = DL_SONG;
        COPY(out->id, qi);
        return;
    }

    if (!strcmp(head, "song") || !strcmp(head, "track")) {
        char id[128] = {0};
        if (idx + 1 < nseg && extract_last_segment_id(segs[nseg - 1], id, sizeof id) &&
            valid_id(id, true)) {
            out->kind = DL_SONG;
            COPY(out->id, id);
        }
        return;
    }
    if (!strcmp(head, "album")) {
        char id[128] = {0};
        if (idx + 1 < nseg && extract_last_segment_id(segs[nseg - 1], id, sizeof id) &&
            valid_id(id, true)) {
            out->kind = DL_ALBUM;
            COPY(out->id, id);
        }
        return;
    }
    if (!strcmp(head, "artist")) {
        char id[128] = {0};
        if (idx + 1 < nseg && extract_last_segment_id(segs[nseg - 1], id, sizeof id) &&
            valid_id(id, true)) {
            out->kind = DL_ARTIST;
            COPY(out->id, id);
        }
        return;
    }
    if (!strcmp(head, "playlist")) {
        char id[128] = {0};
        if (idx + 1 < nseg && extract_last_segment_id(segs[nseg - 1], id, sizeof id) &&
            valid_id(id, false)) {
            out->kind = DL_PLAYLIST;
            COPY(out->id, id);
        }
        return;
    }
    if (!strcmp(head, "station") || !strcmp(head, "radio")) {
        char id[128] = {0};
        if (idx + 1 < nseg && extract_last_segment_id(segs[nseg - 1], id, sizeof id) &&
            valid_id(id, false)) {
            out->kind = DL_STATION;
            COPY(out->id, id);
        }
        return;
    }
    if (!strcmp(head, "music-video") || !strcmp(head, "video")) {
        char id[128] = {0};
        if (idx + 1 < nseg && extract_last_segment_id(segs[nseg - 1], id, sizeof id) &&
            valid_id(id, true)) {
            out->kind = DL_VIDEO;
            COPY(out->id, id);
        }
        return;
    }
    if (!strcmp(head, "search")) {
        char q[256] = {0};
        if (query_param(query, "term", q, sizeof q) || query_param(query, "q", q, sizeof q) ||
            query_param(query, "query", q, sizeof q)) {
            out->kind = DL_SEARCH;
            COPY(out->query, q);
        } else if (idx + 1 < nseg) {
            url_decode(segs[idx + 1], slen[idx + 1], out->query, sizeof out->query);
            out->kind = out->query[0] ? DL_SEARCH : DL_NONE;
        } else {
            out->kind = DL_SEARCH;
        }
        return;
    }
    if (!strcmp(head, "home") || !strcmp(head, "discover") || !strcmp(head, "listen-now")) {
        out->kind = DL_HOME;
    } else if (!strcmp(head, "library")) {
        out->kind = DL_LIBRARY;
    } else if (!strcmp(head, "settings") || !strcmp(head, "preferences")) {
        out->kind = DL_SETTINGS;
    } else if (!strcmp(head, "lyrics")) {
        out->kind = DL_LYRICS;
    } else if (!strcmp(head, "play")) {
        out->kind = DL_PLAY;
    } else if (!strcmp(head, "pause")) {
        out->kind = DL_PAUSE;
    } else if (!strcmp(head, "next")) {
        out->kind = DL_NEXT;
    } else if (!strcmp(head, "previous") || !strcmp(head, "prev")) {
        out->kind = DL_PREV;
    }
}

bool deeplink_parse(const char *url, struct deeplink *out) {
    if (!out) return false;
    *out = (struct deeplink){0};
    if (!url || !*url || strlen(url) > 1024 || !deeplink_scheme_supported(url)) return false;

    const char *scheme_end = strstr(url, "://");
    if (!scheme_end) return false;
    size_t slen = (size_t)(scheme_end - url);
    char scheme[16] = {0};
    if (slen >= sizeof scheme) return false;
    for (size_t i = 0; i < slen; i++) scheme[i] = (char)tolower((unsigned char)url[i]);

    const char *after = scheme_end + 3;
    char body[1024];
    COPY(body, after);

    // Strip fragment.
    char *hash = strchr(body, '#');
    if (hash) *hash = 0;

    char *query = strchr(body, '?');
    if (query) *query++ = 0;
    else query = "";

    if (!strcmp(scheme, "cider-plugin") || !strcmp(scheme, "plugin") ||
        !strcmp(scheme, "cider-theme") || !strcmp(scheme, "theme")) {
        // Strict safety validation: no path traversal, backslashes, or control characters.
        if (!body[0] || strstr(body, "..") || strchr(body, '\\')) return false;
        for (const unsigned char *q = (const unsigned char *)body; *q; q++)
            if (*q < 32 || *q == 127) return false;
        char decoded[512];
        url_decode(body, strlen(body), decoded, sizeof decoded);
        if (!decoded[0] || strstr(decoded, "..") || strchr(decoded, '\\')) return false;
        const char *seg = decoded;
        while (*seg == '/') seg++;
        size_t idlen = strcspn(seg, "/");
        if (!idlen || idlen >= sizeof out->id) return false;
        memcpy(out->id, seg, idlen);
        out->id[idlen] = 0;
        if (!valid_id(out->id, false) || out->id[0] == '.' || out->id[idlen - 1] == '.') return false;
        COPY(out->target, seg);
        if (*query) url_decode(query, strlen(query), out->query, sizeof out->query);
        out->kind = (!strcmp(scheme, "cider-plugin") || !strcmp(scheme, "plugin")) ? DL_PLUGIN : DL_THEME;
        return true;
    }

    if (!strncmp(body, "resume/", 7)) {
        const char *id = body + 7;
        if (strcmp(scheme, "pear") || hash || !valid_id(id, true) || *id == '0' || strlen(id) > 19 ||
            strncmp(query, "at=", 3) || !query[3] || strlen(query + 3) > 5 ||
            strspn(query + 3, "0123456789") != strlen(query + 3)) return false;
        out->seconds = (unsigned)strtoul(query + 3, NULL, 10);
        if (out->seconds >= 86400) return false;
        COPY(out->id, id);
        out->kind = DL_RESUME;
        return true;
    }

    const char *path = body;
    if (!strcmp(scheme, "https") || !strcmp(scheme, "http")) {
        char *slash = strchr(body, '/');
        if (!slash) {
            out->kind = DL_HOME;
            return true;
        }
        path = slash;
    } else {
        // For pear://, cider://, music://, itms://, itmss://, itunes://,
        // the host part may be either "music.apple.com" or an action name like "song" / "album" / "search".
        char *slash = strchr(body, '/');
        size_t host_len = slash ? (size_t)(slash - body) : strlen(body);
        if (host_len == 15 && !strncasecmp(body, "music.apple.com", 15))
            path = slash ? slash : "/";
        else if (host_len > 0 && !strncasecmp(body, "itunes.apple.com", 16 < host_len ? 16 : host_len))
            path = slash ? slash : "/";
        else if (host_len > 0)
            path = body;
    }

    parse_segments(path, query, out);
    return out->kind != DL_NONE;
}

void deeplink_received(struct app *a, unsigned version, const unsigned char *data, size_t size) {
    if (version != a->resume.ticket || !*a->resume.id || a->resume.seeking) return;
    json_t *root = data && size && size <= 256 * 1024
                       ? json_loadb((const char *)data, size, JSON_REJECT_DUPLICATES, NULL)
                       : NULL;
    struct song song;
    bool ok = !strcmp(a->resume.market, a->market) &&
              catalog_lookup_song(a->resume.id, root, &song);
    json_decref(root);
    a->resume.id[0] = 0;
    if (ok) player_resume(a, &song, a->resume.seconds);
    else COPY(a->status, "This song is unavailable in your Apple Music region.");
    a->dirty = true;
}

bool deeplink_open(struct app *a, const char *url) {
    if (!a || !url) return false;
    struct deeplink dl;
    if (!deeplink_parse(url, &dl)) {
        COPY(a->status, "Unsupported music link");
        a->dirty = true;
        return false;
    }
    if (dl.market[0] && !a->market_explicit) {
        COPY(a->market, dl.market);
    }
    switch (dl.kind) {
    case DL_SONG:
    case DL_RESUME: {
        // Use a public lookup, never a search for the first similar result.
        a->dirty = true;
        if (a->offline || !a->ff || strlen(dl.id) > 19 || *dl.id == '0') {
            COPY(a->status, "Open a valid song link in an online Pear session.");
            return false;
        }
        char lookup[160];
        snprintf(lookup, sizeof lookup, "https://itunes.apple.com/lookup?id=%.19s&country=%.2s",
                 dl.id, a->market);
        a->resume.seeking = false;
        a->resume.seconds = dl.seconds;
        COPY(a->resume.id, dl.id);
        COPY(a->resume.market, a->market);
        if (!fetch(a, lookup, RESUME_LOOKUP, ++a->resume.ticket)) {
            a->resume.id[0] = 0;
            COPY(a->status, "Could not look up that song. Try again.");
            return false;
        }
        COPY(a->status, "Looking up the song…");
        return true;
    }
    case DL_VIDEO: {
        COPY(a->query, dl.id);
        a->play_first = true;
        a->page = SEARCH;
        a->dirty = true;
        snprintf(a->status, sizeof a->status, "Opening %s %s…",
                 dl.kind == DL_VIDEO ? "video" : "song", dl.id);
        player_action(a, FIND, 0);
        return true;
    }
    case DL_ALBUM:
        catalog_show(a, dl.id, CATALOG_ALBUM_ID);
        snprintf(a->status, sizeof a->status, "Opening album %s…", dl.id);
        a->dirty = true;
        return true;
    case DL_ARTIST:
        catalog_show(a, dl.id, CATALOG_ARTIST_ID);
        snprintf(a->status, sizeof a->status, "Opening artist %s…", dl.id);
        a->dirty = true;
        return true;
    case DL_PLAYLIST:
        if (a->controls) {
            char route[176];
            snprintf(route, sizeof route, "playlists/%s", dl.id);
            catalog_open(a, route, "Playlist");
        }
        return true;
    case DL_STATION:
        navigate(a, RADIO);
        snprintf(a->status, sizeof a->status, "Radio station %s", dl.id);
        a->dirty = true;
        return true;
    case DL_SEARCH:
        COPY(a->query, dl.query);
        a->page = SEARCH;
        a->dirty = true;
        if (dl.query[0]) player_action(a, FIND, 0);
        return true;
    case DL_HOME:
        navigate(a, DISCOVER);
        return true;
    case DL_LIBRARY:
        navigate(a, LIBRARY);
        return true;
    case DL_SETTINGS:
        navigate(a, PREFS_PAGE);
        return true;
    case DL_LYRICS:
        if (a->controls) {
            a->controls->view.lyrics = true;
            a->dirty = true;
        }
        return true;
    case DL_PLAY:
        if (!a->playing && !a->pending) player_action(a, PLAY, 0);
        return true;
    case DL_PAUSE:
        if (a->playing && !a->pending) player_action(a, PLAY, 0);
        return true;
    case DL_NEXT:
        player_action(a, NEXT, 0);
        return true;
    case DL_PREV:
        player_action(a, PREV, 0);
        return true;
    case DL_PLUGIN:
        return cider_request_install(a, url, NULL, 0);
    case DL_THEME:
        if (theme_select_name(a, dl.id)) return true;
        return theme_request_install_url(a, url, NULL, 0);
    default:
        return false;
    }
}

#ifdef PEAR_DBUS
bool deeplink_forward(const char *url) {
    if (!url || !deeplink_scheme_supported(url)) return false;
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!address || strncmp(address, "unix:", 5) || strchr(address, ';')) return false;
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *bus = dbus_connection_open_private(address, &err);
    if (!bus) {
        dbus_error_free(&err);
        return false;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    bool forwarded = false;
    if (dbus_bus_register(bus, &err)) {
        DBusMessage *msg = dbus_message_new_method_call(DL_SERVICE, DL_PATH, DL_IFACE, "OpenUri");
        if (msg) {
            if (dbus_message_append_args(msg, DBUS_TYPE_STRING, &url, DBUS_TYPE_INVALID)) {
                DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, msg, 1500, &err);
                if (reply) {
                    forwarded = dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN;
                    dbus_message_unref(reply);
                }
            }
            dbus_message_unref(msg);
        }
    }
    dbus_error_free(&err);
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    return forwarded;
}

struct dl_watch {
    DBusWatch *watch;
    bool armed;
};
struct deeplink_bus {
    struct app *a;
    DBusConnection *bus;
    struct dl_watch watches[DEEPLINK_TAG_COUNT];
    dbus_uint32_t hello, claim;
    bool ready, failed;
};

static bool dl_send(struct deeplink_bus *b, DBusMessage *msg, dbus_uint32_t *serial) {
    if (!msg) return false;
    bool ok = dbus_connection_send(b->bus, msg, serial);
    dbus_message_unref(msg);
    return ok;
}

static bool dl_watch_update(struct deeplink_bus *b, unsigned slot) {
    struct dl_watch *w = b->watches + slot;
    uint64_t tag = DEEPLINK_TAG_BASE + slot;
    if (w->armed && !dbus_watch_get_enabled(w->watch)) {
        ring_unwatch(b->a->ring, tag);
        w->armed = false;
    } else if (!w->armed && dbus_watch_get_enabled(w->watch)) {
        unsigned flags = dbus_watch_get_flags(w->watch), mask = 0;
        if (flags & DBUS_WATCH_READABLE) mask |= POLLIN;
        if (flags & DBUS_WATCH_WRITABLE) mask |= POLLOUT;
        w->armed = ring_watch(b->a->ring, dbus_watch_get_unix_fd(w->watch), mask, tag, !(mask & POLLOUT));
        if (!w->armed) return false;
    }
    return true;
}

static dbus_bool_t dl_watch_add(DBusWatch *watch, void *data) {
    struct deeplink_bus *b = data;
    for (unsigned i = 0; i < DEEPLINK_TAG_COUNT; i++)
        if (!b->watches[i].watch) {
            b->watches[i].watch = watch;
            if (dl_watch_update(b, i)) return TRUE;
            b->watches[i].watch = NULL;
            break;
        }
    return FALSE;
}

static void dl_watch_remove(DBusWatch *watch, void *data) {
    struct deeplink_bus *b = data;
    for (unsigned i = 0; i < DEEPLINK_TAG_COUNT; i++)
        if (b->watches[i].watch == watch) {
            if (b->watches[i].armed) ring_unwatch(b->a->ring, DEEPLINK_TAG_BASE + i);
            b->watches[i] = (struct dl_watch){0};
            return;
        }
}

static void dl_watch_toggle(DBusWatch *watch, void *data) {
    struct deeplink_bus *b = data;
    for (unsigned i = 0; i < DEEPLINK_TAG_COUNT; i++)
        if (b->watches[i].watch == watch && !dl_watch_update(b, i)) b->failed = true;
}

static void dl_detach(struct deeplink_bus *b) {
    if (!b->bus) return;
    dbus_connection_set_watch_functions(b->bus, NULL, NULL, NULL, NULL, NULL);
    dbus_connection_close(b->bus);
    dbus_connection_unref(b->bus);
    b->bus = NULL;
}

static void dl_dispatch(struct deeplink_bus *b, DBusMessage *msg) {
    if (!b->ready) {
        dbus_uint32_t serial = dbus_message_get_reply_serial(msg);
        if (!serial || !dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) return;
        if (serial == b->hello) {
            const char *name;
            DBusMessage *req = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                            DBUS_INTERFACE_DBUS, "RequestName");
            const char *svc = DL_SERVICE;
            dbus_uint32_t flags = DBUS_NAME_FLAG_DO_NOT_QUEUE;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
                !dbus_bus_set_unique_name(b->bus, name) || !req ||
                !dbus_message_append_args(req, DBUS_TYPE_STRING, &svc, DBUS_TYPE_UINT32, &flags,
                                          DBUS_TYPE_INVALID) ||
                !dl_send(b, req, &b->claim)) {
                if (req) dbus_message_unref(req);
                b->failed = true;
            }
        } else if (serial == b->claim) {
            dbus_uint32_t result = 0;
            b->ready = dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &result, DBUS_TYPE_INVALID) &&
                       result == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER;
        }
        return;
    }
    if (dbus_message_is_method_call(msg, DL_IFACE, "OpenUri")) {
        const char *uri = NULL;
        DBusMessage *reply;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &uri, DBUS_TYPE_INVALID) && uri &&
            deeplink_open(b->a, uri)) {
            reply = dbus_message_new_method_return(msg);
        } else {
            reply = dbus_message_new_error(msg, DBUS_ERROR_INVALID_ARGS, "Unsupported URI");
        }
        if (reply && !dbus_message_get_no_reply(msg)) dl_send(b, reply, NULL);
        else if (reply) dbus_message_unref(reply);
    }
}

struct deeplink_bus *deeplink_bus_open(struct app *a) {
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!a || !a->ring || !address || strncmp(address, "unix:", 5) || strchr(address, ';')) return NULL;
    struct deeplink_bus *b = mmap(NULL, sizeof *b, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED) return NULL;
    b->a = a;
    b->bus = dbus_connection_open_private(address, NULL);
    if (b->bus) {
        dbus_connection_set_exit_on_disconnect(b->bus, FALSE);
        dbus_connection_set_max_message_size(b->bus, 16384);
        if (dbus_connection_set_watch_functions(b->bus, dl_watch_add, dl_watch_remove, dl_watch_toggle, b, NULL) &&
            dl_send(b, dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                    DBUS_INTERFACE_DBUS, "Hello"), &b->hello))
            return b;
    }
    deeplink_bus_free(b);
    return NULL;
}

bool deeplink_bus_event(struct deeplink_bus *b, uint64_t tag, int res, bool more) {
    if (!b || !b->bus || tag < DEEPLINK_TAG_BASE || tag >= DEEPLINK_TAG_BASE + DEEPLINK_TAG_COUNT)
        return false;
    unsigned i = (unsigned)(tag - DEEPLINK_TAG_BASE);
    struct dl_watch *w = b->watches + i;
    if (!w->watch || !w->armed) return true;
    if (!more) w->armed = false;
    if (res < 0)
        b->failed = true;
    else {
        unsigned flags = 0;
        if (res & POLLIN) flags |= DBUS_WATCH_READABLE;
        if (res & POLLOUT) flags |= DBUS_WATCH_WRITABLE;
        if (res & POLLERR) flags |= DBUS_WATCH_ERROR;
        if (res & POLLHUP) flags |= DBUS_WATCH_HANGUP;
        if (!dbus_watch_handle(w->watch, flags)) b->failed = true;
        DBusMessage *msg;
        while (!b->failed && (msg = dbus_connection_pop_message(b->bus))) {
            dl_dispatch(b, msg);
            dbus_message_unref(msg);
        }
        if (!dbus_connection_get_is_connected(b->bus) || (w->watch && !dl_watch_update(b, i)))
            b->failed = true;
    }
    if (b->failed) dl_detach(b);
    return true;
}

void deeplink_bus_free(struct deeplink_bus *b) {
    if (!b) return;
    dl_detach(b);
    munmap(b, sizeof *b);
}
#else
bool deeplink_forward(const char *url) { (void)url; return false; }
struct deeplink_bus *deeplink_bus_open(struct app *a) { (void)a; return NULL; }
bool deeplink_bus_event(struct deeplink_bus *b, uint64_t tag, int res, bool more) {
    (void)b; (void)tag; (void)res; (void)more; return false;
}
void deeplink_bus_free(struct deeplink_bus *b) { (void)b; }
#endif
