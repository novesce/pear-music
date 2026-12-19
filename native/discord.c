// SPDX-License-Identifier: GPL-3.0-only
// DiscordPresence.cs desktop RPC. No TCP transport, tokens or remote commands.
#include "app.h"
#include "controls.h"
#include "discord.h"
#include <errno.h>
#include <jansson.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum { RECEIVE = DISCORD_START, SENT, DEADLINE, MAX_BODY = 65536 };
enum stage { IDLE, BACKOFF, HELLO, ACK, SHARING, CLEAR };
struct activity {
    char id[25], title[129], artist[129], image[513], url[96];
    int64_t start, end;
    double rate;
};
struct discord {
    struct area storage;
    struct activity sent;
    enum stage stage;
    int fd;
    unsigned serial;
    char nonce[40];
    bool timer, writing;
    size_t received, remaining;
    unsigned char rx[MAX_BODY + 8], tx[MAX_BODY + 8192];
};

static bool enabled(const struct app *a) {
    return a->presence && !a->offline && !a->guest && !a->native_test;
}

static bool eligible(const struct app *a) {
    return enabled(a) && a->have_song && a->playing && !a->pending && a->remote && !a->current.path &&
           !a->current.collection[0] && a->current.name[0];
}

const char *discord_status(const struct app *a) {
    if (!enabled(a)) return "Off";
    if (a->have_song && (!a->remote || a->current.path)) return "Local playback is private";
    if (!eligible(a)) return "Waiting for playback";
    if (!a->discord || a->discord->stage == BACKOFF) return "Discord unavailable. Retrying";
    return a->discord->stage == SHARING ? "Sharing now playing" : "Connecting to Discord";
}

// Peer credentials are checked after connect, even if the pathname was
// replaced between lstat and connect. Only the user's runtime tree is tried.
static int connect_local(void) {
    const char *root = getenv("XDG_RUNTIME_DIR");
    struct stat st;
    if (!root || *root != '/' || lstat(root, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 0077))
        return -1;
    static const char *const sub[] = {"", "/app/com.discordapp.Discord", "/snap.discord"};
    for (size_t i = 0; i < LEN(sub); ++i) {
        for (int n = 0; n < 10; ++n) {
            struct sockaddr_un address = {.sun_family = AF_UNIX};
            int len = snprintf(address.sun_path, sizeof address.sun_path, "%s%s/discord-ipc-%d", root,
                               sub[i], n);
            if (len < 0 || (size_t)len >= sizeof address.sun_path) break;
            if (lstat(address.sun_path, &st) || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) continue;
            int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            if (fd < 0) return -1;
            struct ucred peer;
            socklen_t size = sizeof peer;
            if (!connect(fd, (const struct sockaddr *)&address, sizeof address) &&
                !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) && size == sizeof peer &&
                peer.uid == geteuid())
                return fd;
            close(fd);
        }
    }
    return -1;
}

static void stage(struct app *a, enum stage next) {
    struct discord *d = a->discord;
    if (d->timer) ring_unwatch(a->ring, DEADLINE);
    d->timer = false;
    d->stage = next;
    a->dirty = true;
}

static bool timeout(struct app *a, unsigned ms) {
    return a->discord->timer = ring_timeout(a->ring, ms, DEADLINE, false);
}

static void disconnect(struct app *a, bool retry) {
    struct discord *d = a->discord;
    if (d->fd >= 0) {
        ring_unwatch(a->ring, RECEIVE);
        if (d->writing) ring_unwatch(a->ring, SENT);
        shutdown(d->fd, SHUT_RDWR);
        close(d->fd);
        d->fd = -1;
    }
    d->received = d->remaining = 0;
    d->writing = false;
    memset(&d->sent, 0, sizeof d->sent);
    stage(a, retry ? BACKOFF : IDLE);
    if (retry) timeout(a, 15000);
}

static bool flush(struct app *a) {
    struct discord *d = a->discord;
    if (d->writing || !d->remaining) return true;
    // ring_send owns a copy of every chunk, including during cancellation.
    unsigned n = d->remaining > 4096 ? 4096 : (unsigned)d->remaining;
    d->writing = ring_send(a->ring, d->fd, d->tx, n, SENT, false);
    return d->writing;
}

static uint32_t read32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void write32(unsigned char *p, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        p[i] = v >> (8 * i);
}

static bool packet(struct app *a, unsigned code, const void *data, size_t len) {
    struct discord *d = a->discord;
    if (len > MAX_BODY || len + 8 > sizeof d->tx - d->remaining) return false;
    unsigned char *p = d->tx + d->remaining;
    write32(p, code);
    write32(p + 4, (uint32_t)len);
    memcpy(p + 8, data, len);
    d->remaining += 8 + len;
    return flush(a);
}

static void artwork(char out[513], const char *s) {
    if (strncmp(s, "https://", 8)) return;
    const char *host = s + 8, *path = strchr(host, '/');
    if (!path || path - host <= 13 || strncmp(path - 13, ".mzstatic.com", 13) ||
        strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.") !=
            (size_t)(path - host) ||
        strlen(s) > 512 || strpbrk(path, "?#\\ \r\n\t"))
        return;
    const char *last = strrchr(path, '/');
    if (strstr(last, "{w}")) {
        if (last - s + sizeof "/512x512bb.jpg" > 513) return;
        memcpy(out, s, last - s);
        strcpy(out + (last - s), "/512x512bb.jpg");
    } else
        strcpy(out, s);
}

static struct activity now(const struct app *a) {
    struct activity t = {0};
    const struct song *s = &a->current;
    COPY(t.id, s->id);
    if (strlen(s->name) < 2)
        snprintf(t.title, sizeof t.title, "♫ %c", s->name[0]);
    else
        COPY(t.title, s->name);
    COPY(t.artist, strlen(s->artist) < 2 ? "Pear Music" : s->artist);
    artwork(t.image, s->art);
    bool station = !strncmp(s->id, "ra.", 3);
    if (!station && *s->id && strspn(s->id, "0123456789") == strlen(s->id) && strlen(a->market) == 2 &&
        strspn(a->market, "abcdefghijklmnopqrstuvwxyz") == 2)
        snprintf(t.url, sizeof t.url, "https://music.apple.com/%s/%s/%s", a->market,
                 s->video ? "music-video" : "song", s->id);
    t.rate = !station && a->speed >= .5 && a->speed <= 2 ? a->speed : 1;
    double position = a->position > 0 && a->position <= 1e9 ? a->position : 0;
    t.start = (int64_t)time(NULL) - llround(position / t.rate);
    if (a->duration > 0 && a->duration <= 1e9) t.end = t.start + llround(a->duration / t.rate);
    return t;
}

static bool unchanged(const struct activity *x, const struct activity *y) {
    return !strcmp(x->id, y->id) && !strcmp(x->title, y->title) && !strcmp(x->artist, y->artist) &&
           !strcmp(x->image, y->image) && !strcmp(x->url, y->url) && x->rate == y->rate &&
           (!strncmp(x->id, "ra.", 3) || (llabs(x->start - y->start) < 3 && llabs(x->end - y->end) < 3));
}

static bool publish(struct app *a, const struct activity *t) {
    struct discord *d = a->discord;
    json_t *data = json_null();
    if (t) {
        int mode = a->controls ? a->controls->view.discord_mode : 0;
        bool show_ts = !a->controls || !a->controls->view.discord_no_timestamps;
        bool show_btn = a->controls && a->controls->view.discord_buttons;
        const char *details = mode == 1 ? t->artist : t->title;
        const char *state = mode == 1 ? t->title : (mode == 2 && a->current.album[0] ? a->current.album : t->artist);
        data = json_pack("{s:i,s:s,s:s}", "type", 2, "details", details, "state", state);
        if (!data) return false;
        if (show_ts) {
            json_t *ts = json_pack("{s:I}", "start", (json_int_t)t->start);
            if (t->end > t->start) json_object_set_new(ts, "end", json_integer(t->end));
            json_object_set_new(data, "timestamps", ts);
        }
        if (*t->image)
            json_object_set_new(data, "assets",
                                json_pack("{s:s,s:s}", "large_image", t->image, "large_text", t->title));
        if (*t->url) json_object_set_new(data, "details_url", json_string(t->url));
        if (show_btn) {
            json_t *buttons = json_array();
            if (*t->url)
                json_array_append_new(buttons, json_pack("{s:s,s:s}", "label", "Open in Apple Music", "url", t->url));
            json_array_append_new(buttons, json_pack("{s:s,s:s}", "label", "Pear Music",
                                                     "url", "https://github.com/novesce/pear-music"));
            json_object_set_new(data, "buttons", buttons);
        }
    }
    snprintf(d->nonce, sizeof d->nonce, "%ld-%u", (long)getpid(), ++d->serial);
    json_t *msg = json_pack("{s:s,s:s,s:{s:i,s:o}}", "cmd", "SET_ACTIVITY", "nonce", d->nonce, "args",
                            "pid", (int)getpid(), "activity", data);
    if (!msg) return false;
    char body[4096];
    size_t size = json_dumpb(msg, body, sizeof body, JSON_COMPACT);
    json_decref(msg);
    if (!size || size > sizeof body || !packet(a, 1, body, size)) return false;
    if (t) d->sent = *t;
    stage(a, t ? ACK : CLEAR);
    return timeout(a, t ? 5000 : 300);
}

void discord_update(struct app *a) {
    struct discord *d = a->discord;
    if (!eligible(a)) {
        if (!d || d->stage == CLEAR || d->stage == IDLE) return;
        if ((d->stage == SHARING || d->stage == ACK) && publish(a, NULL)) return;
        disconnect(a, false);
        return;
    }
    if (!d) {
        struct area area = area_new(sizeof *d, true);
        if (!area.base) return;
        a->discord = d = area.base;
        d->storage = area;
        d->fd = -1;
    }
    if (d->stage == IDLE) {
        d->fd = connect_local();
        char hello[96];
        const char *cid = (a->controls && a->controls->view.discord_client_id[0] &&
                           strlen(a->controls->view.discord_client_id) >= 15 &&
                           strspn(a->controls->view.discord_client_id, "0123456789") ==
                               strlen(a->controls->view.discord_client_id))
                              ? a->controls->view.discord_client_id
                              : "1582405750058254399";
        int hlen = snprintf(hello, sizeof hello, "{\"v\":1,\"client_id\":\"%s\"}", cid);
        stage(a, HELLO);
        if (d->fd < 0 || hlen <= 0 || !ring_recv(a->ring, d->fd, RECEIVE) ||
            !packet(a, 0, hello, (size_t)hlen) || !timeout(a, 5000))
            disconnect(a, true);
    } else if (d->stage == SHARING) {
        struct activity t = now(a);
        if (!unchanged(&t, &d->sent) && !publish(a, &t)) disconnect(a, true);
    }
}

static const char *text(json_t *msg, const char *key) {
    const char *s = json_string_value(json_object_get(msg, key));
    return s ? s : "";
}

static bool receive(struct app *a, uint32_t op, const unsigned char *body, size_t size) {
    struct discord *d = a->discord;
    if (op == 3) return packet(a, 4, body, size);
    if (op == 4) return true;
    if (op != 1) return false;
    json_t *obj = json_loadb((const char *)body, size, JSON_REJECT_DUPLICATES, NULL);
    bool ok = json_is_object(obj) && strcmp(text(obj, "evt"), "ERROR");
    if (ok && d->stage == HELLO && !strcmp(text(obj, "evt"), "READY")) {
        struct activity t = now(a);
        ok = eligible(a) && publish(a, &t);
    } else if (ok && !strcmp(text(obj, "cmd"), "SET_ACTIVITY") && !strcmp(text(obj, "nonce"), d->nonce)) {
        if (d->stage == CLEAR) {
            json_decref(obj);
            disconnect(a, false);
            return true;
        }
        if (d->stage == ACK) stage(a, SHARING);
    }
    json_decref(obj);
    return ok;
}

static bool consume(struct app *a, const unsigned char *data, size_t len) {
    struct discord *d = a->discord;
    while (len) {
        size_t size = d->received < 8 ? 8 : 8 + (size_t)read32(d->rx + 4);
        if (size > sizeof d->rx) return false;
        size_t n = size - d->received;
        if (n > len) n = len;
        memcpy(d->rx + d->received, data, n);
        d->received += n;
        data += n;
        len -= n;
        if (d->received < 8) continue;
        uint32_t payload = read32(d->rx + 4);
        if (payload > MAX_BODY) return false;
        if (d->received < 8 + payload) continue;
        if (!receive(a, read32(d->rx), d->rx + 8, payload)) return false;
        if (d->fd < 0) return true;
        d->received = 0;
    }
    return true;
}

void discord_event(struct app *a, uint64_t tag, int result, bool more) {
    struct discord *d = a->discord;
    if (!d || d->stage == IDLE) return;
    if (tag == DEADLINE) {
        bool retry = d->stage != BACKOFF && d->stage != CLEAR;
        d->timer = false;
        disconnect(a, retry && eligible(a));
    } else if (tag == SENT) {
        d->writing = false;
        if (result <= 0 || (size_t)result > d->remaining) {
            disconnect(a, eligible(a));
            return;
        }
        d->remaining -= result;
        memmove(d->tx, d->tx + result, d->remaining);
        if (!flush(a)) disconnect(a, eligible(a));
    } else if (tag == RECEIVE) {
        if ((result <= 0 && result != -ENOBUFS) ||
            (result > 0 && !consume(a, ring_data(a->ring), result)) ||
            (d->fd >= 0 && !more && !ring_recv(a->ring, d->fd, RECEIVE)))
            disconnect(a, eligible(a));
    }
}

void discord_close(struct app *a) {
    if (!a->discord) return;
    // Discord drops activity when the private IPC connection goes away.
    disconnect(a, false);
    struct area storage = a->discord->storage;
    a->discord = NULL;
    area_free(&storage);
}
