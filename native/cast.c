// SPDX-License-Identifier: GPL-3.0-only
// One explicit discovery or Cast session per Pear instance. The worker owns
// the network, its disposable PipeWire sink and the encoder. Its bounded
// status channel carries receiver labels, progress, errors, and live JSON
// metadata / synced lyrics / preload / command packets.
#include "cast.h"
#include "cast_wire.h"
#include "firefox.h"
#include "lyrics.h"
#include "output.h"
#include "sys.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <jansson.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>

enum { RECEIVERS = 32, CAST_CTRL_CAP = 60000 };
struct cast {
    struct cast_device devices[RECEIVERS];
    struct cast_config config;
    int count, fd;
    pid_t pid;
    bool scanning, routed, live;
    bool lyrics_visible, last_lyrics_vis, last_playing;
    int last_lyrics_count;
    enum lyric_mode last_lyrics_mode;
    double last_volume, last_pos;
    unsigned play_seq;
    char message[180], sink[48], address[32];
    char last_meta_id[25], last_meta_name[128], last_preload_id[25], last_preload_name[128];
    char play_id[32];
};

static struct cast *cast_ensure(struct app *a) {
    if (!a->cast) {
        a->cast = take(&a->storage, sizeof *a->cast);
        if (a->cast) {
            COPY(a->cast->config.app_id, CAST_DEFAULT_APP_ID);
            COPY(a->cast->config.custom_ns, CAST_NS_PEAR);
            a->cast->config.fallback_to_default = true;
            a->cast->config.direct_hls = true;
            a->cast->lyrics_visible = true;
            a->cast->last_lyrics_vis = false;
            a->cast->last_lyrics_count = -1;
            a->cast->last_volume = -1.0;
            a->cast->last_pos = -100.0;
        }
    }
    return a->cast;
}

bool cast_endpoint(const char *s, struct sockaddr_in *address) {
    if (!s || !*s || strlen(s) > 21) return false;
    char ip[32];
    COPY(ip, s);
    char *port = strchr(ip, ':');
    int n = 8009;
    if (port) {
        *port++ = 0;
        if (!*port || strlen(port) > 5 || port[strspn(port, "0123456789")]) return false;
        n = atoi(port);
        if (n <= 1024 || n > 65535) return false;
    }
    *address = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons((uint16_t)n)};
    if (inet_pton(AF_INET, ip, &address->sin_addr) != 1) return false;
    uint32_t x = ntohl(address->sin_addr.s_addr);
    return (x >> 24) == 10 || (x >> 20) == 0xac1 || (x >> 16) == 0xc0a8;
}

// Avahi's parsable discovery records use decimal byte escapes for service
// names. Labels are never interpolated into commands, hostnames or URLs.
static bool label(const char *s, char out[128]) {
    unsigned char raw[512] = {0};
    size_t n = 0;
    while (*s && *s != '"' && n < sizeof raw - 4) {
        unsigned v = (unsigned char)*s++;
        if (v == '\\' && strspn(s, "0123456789") >= 3) {
            v = (unsigned)((s[0] - '0') * 100 + (s[1] - '0') * 10 + s[2] - '0');
            s += 3;
            if (v > 255) return false;
        }
        if (v) raw[n++] = (unsigned char)v;
    }
    json_t *valid = json_string((char *)raw);
    if (!valid) return false;
    json_decref(valid);
    unsigned used = 0, chars = 0;
    bool space = false;
    for (unsigned i = 0; i < n && chars < 64;) {
        unsigned char c = raw[i];
        unsigned len = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        uint32_t cp = c < 128 ? c : c & (0x7f >> len);
        for (unsigned j = 1; j < len; ++j)
            cp = (cp << 6) | (raw[i + j] & 63);
        const unsigned char *p = raw + i;
        i += len;
        if (cp <= 32 || (cp >= 127 && cp <= 160)) {
            space = used > 0;
            continue;
        }
        if ((cp >= 0x200b && cp <= 0x200f) || (cp >= 0x2028 && cp <= 0x202e) ||
            (cp >= 0x2060 && cp <= 0x206f) || cp == 0xfeff || cp == 0x61c)
            continue;
        if (used + len + space >= 128 || chars + space >= 64) break;
        if (space) {
            out[used++] = ' ';
            ++chars;
        }
        memcpy(out + used, p, len);
        used += len;
        space = false;
        ++chars;
    }
    out[used] = 0;
    return used > 0;
}
bool cast_service(char *line, struct cast_device *device) {
    char *part[9];
    for (int i = 0; i < 9; i++)
        if (!(part[i] = strsep(&line, ";"))) return false;
    if (strcmp(part[0], "=") || strcmp(part[2], "IPv4") || strcmp(part[4], "_googlecast._tcp") ||
        strcmp(part[5], "local") || strpbrk(part[7], ":/") || !*part[8])
        return false;
    *device = (struct cast_device){0};
    if (snprintf(device->address, sizeof device->address, "%s:%s", part[7], part[8]) >=
        (int)sizeof device->address)
        return false;
    struct sockaddr_in sa;
    if (!cast_endpoint(device->address, &sa)) return false;
    const char *fn = line ? strstr(line, "\"fn=") : NULL;
    return label(fn ? fn + 4 : part[3], device->name);
}

bool cast_busy(const struct app *a) {
    return a->cast && a->cast->pid > 0;
}
bool cast_live(const struct app *a) {
    return a->cast && a->cast->live;
}
const char *cast_status(const struct app *a) {
    return a->cast ? a->cast->message : "";
}
int cast_count(const struct app *a) {
    return a->cast ? a->cast->count : 0;
}
const char *cast_name(const struct app *a, int i) {
    return i >= 0 && i < cast_count(a) ? a->cast->devices[i].name : "";
}
const char *cast_address(const struct app *a, int i) {
    return i >= 0 && i < cast_count(a) ? a->cast->devices[i].address : "";
}

void cast_set_receiver(struct app *a, const char *app_id, const char *custom_ns) {
    struct cast *c = cast_ensure(a);
    if (!c) return;
    if (app_id && cast_app_id_valid(app_id))
        COPY(c->config.app_id, app_id);
    else if (!app_id || !*app_id)
        COPY(c->config.app_id, CAST_DEFAULT_APP_ID);
    if (custom_ns && cast_namespace_valid(custom_ns))
        COPY(c->config.custom_ns, custom_ns);
}

const char *cast_app_id(const struct app *a) {
    return a->cast && a->cast->config.app_id[0] ? a->cast->config.app_id : CAST_DEFAULT_APP_ID;
}

const char *cast_namespace(const struct app *a) {
    return a->cast && a->cast->config.custom_ns[0] ? a->cast->config.custom_ns : CAST_NS_PEAR;
}

void cast_set_direct_mode(struct app *a, bool enable) {
    struct cast *c = cast_ensure(a);
    if (c) c->config.direct_hls = enable;
}

bool cast_direct_mode(const struct app *a) {
    return !a->cast || a->cast->config.direct_hls;
}

static bool send_ctrl(struct cast *c, enum cast_ctrl_kind kind, const char *json_str, size_t len) {
    if (!c || c->pid <= 0 || !c->live || !json_str || len == 0 || len > CAST_CTRL_CAP) return false;
    struct cast_ctrl_hdr hdr = {.magic = CAST_CTRL_MAGIC, .kind = (uint32_t)kind, .len = (uint32_t)len};
    struct iovec iov[2] = {{&hdr, sizeof hdr}, {(void *)json_str, len}};
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 2};
    return sendmsg(c->fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)(sizeof hdr + len);
}

void cast_set_lyrics_visible(struct app *a, bool visible) {
    struct cast *c = cast_ensure(a);
    if (!c) return;
    c->lyrics_visible = visible;
    if (c->live && c->last_lyrics_vis != visible) {
        c->last_lyrics_vis = visible;
        char body[96];
        int n = snprintf(body, sizeof body, "{\"t\":\"lyricsVisibility\",\"enabled\":%s}",
                         visible ? "true" : "false");
        if (n > 0) (void)send_ctrl(c, CAST_CTRL_LYRICS_VIS, body, (size_t)n);
    }
}

bool cast_lyrics_visible(const struct app *a) {
    return !a->cast || a->cast->lyrics_visible;
}

bool cast_send_command(struct app *a, const char *action, double value, bool muted) {
    struct cast *c = a->cast;
    if (!c || !c->live || !action || !*action) return false;
    json_t *obj = json_pack("{s:s,s:s}", "t", "command", "action", action);
    if (!obj) return false;
    if (!strcmp(action, "seek")) {
        json_object_set_new(obj, "timeSec", json_real(value));
    } else if (!strcmp(action, "volume")) {
        double lvl = value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
        json_object_set_new(obj, "level", json_real(lvl));
        json_object_set_new(obj, "muted", json_boolean(muted));
    }
    char body[512];
    size_t n = json_dumpb(obj, body, sizeof body - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= sizeof body) return false;
    body[n] = 0;
    return send_ctrl(c, CAST_CTRL_COMMAND, body, n);
}

size_t cast_serialize_lyrics(const struct app *a, const char *play_id, char *out, size_t cap) {
    if (!a || !out || cap < 64) return 0;
    int count = lyrics_count(a);
    enum lyric_mode mode = lyrics_mode(a);
    const char *mode_s = mode == LYRIC_SYLLABLE ? "syllable" : mode == LYRIC_LINE ? "line" : "static";
    json_t *root = json_pack("{s:s,s:s,s:s}", "t", "lyrics", "playId", play_id ? play_id : "",
                             "mode", mode_s);
    if (!root) return 0;
    json_t *lines = json_array();
    if (!lines) {
        json_decref(root);
        return 0;
    }
    for (int i = 0; i < count; ++i) {
        const char *text = lyrics_text(a, i);
        if (!text) text = "";
        double start_s = lyrics_time(a, i);
        double end_s = lyrics_end(a, i);
        json_int_t start_ms = start_s >= 0.0 ? (json_int_t)llround(start_s * 1000.0) : -1;
        json_int_t end_ms = end_s >= 0.0 ? (json_int_t)llround(end_s * 1000.0) : -1;
        json_t *line = json_pack("{s:I,s:s}", "startMs", start_ms, "text", text);
        if (!line) continue;
        if (end_ms >= 0) json_object_set_new(line, "endMs", json_integer(end_ms));
        if (lyrics_opposite(a, i)) json_object_set_new(line, "opposite", json_true());
        const char *bg = lyrics_background(a, i);
        if (bg && *bg) json_object_set_new(line, "background", json_string(bg));
        const char *tr = lyrics_translation(a, i);
        if (tr && *tr) json_object_set_new(line, "translation", json_string(tr));
        const struct lyric_word *words = NULL;
        int wcount = lyrics_words(a, i, false, &words);
        if (wcount > 0 && words) {
            json_t *warr = json_array();
            size_t tlen = strlen(text);
            for (int w = 0; w < wcount; ++w) {
                if ((size_t)words[w].at + words[w].len > tlen) continue;
                json_t *wobj = json_pack("{s:i,s:i,s:s#,s:b}",
                                         "startMs", words[w].ms,
                                         "endMs", words[w].end,
                                         "text", text + words[w].at, (int)words[w].len,
                                         "space", words[w].space ? 1 : 0);
                if (wobj) json_array_append_new(warr, wobj);
            }
            if (json_array_size(warr) > 0)
                json_object_set_new(line, "words", warr);
            else
                json_decref(warr);
        }
        json_array_append_new(lines, line);
    }
    json_object_set_new(root, "lines", lines);
    size_t limit = cap - 1;
    if (limit > CAST_CTRL_CAP) limit = CAST_CTRL_CAP;
    size_t n = json_dumpb(root, out, limit, JSON_COMPACT);
    if (!n || n > limit) {
        // Fallback if huge song lyrics exceed Cast's 64 KiB frame budget: strip word arrays first.
        size_t idx;
        json_t *ln;
        json_array_foreach(lines, idx, ln) json_object_del(ln, "words");
        n = json_dumpb(root, out, limit, JSON_COMPACT);
        if (!n || n > limit) {
            json_object_set_new(root, "lines", json_null());
            n = json_dumpb(root, out, limit, JSON_COMPACT);
        }
    }
    json_decref(root);
    if (!n || n > limit) return 0;
    out[n] = 0;
    return n;
}

static const struct song *next_queue_song(const struct app *a) {
    const struct list *q = &a->tabs[QUEUE];
    if (q->n <= 0) return NULL;
    int next_idx = a->queue_index + 1;
    if (next_idx < 0 || next_idx >= q->n) {
        if (a->repeat == REPEAT_ALL && q->n > 0)
            next_idx = 0;
        else
            return NULL;
    }
    if (a->shuffle && next_idx < CAP && a->queue_order[next_idx] < (uint16_t)q->n)
        return &q->songs[a->queue_order[next_idx]];
    return &q->songs[next_idx];
}

size_t cast_serialize_preload(const struct app *a, char *out, size_t cap) {
    if (!a || !out || cap < 64) return 0;
    const struct song *next = next_queue_song(a);
    json_t *root;
    if (!next || !next->name[0]) {
        root = json_pack("{s:s,s:n}", "t", "preload", "track");
    } else {
        json_t *tr = json_pack("{s:s,s:s,s:s,s:s,s:i}",
                               "itemId", next->id,
                               "title", next->name,
                               "artistName", next->artist,
                               "albumName", next->album,
                               "durationMs", next->duration > 0 ? next->duration : 0);
        if (!tr) return 0;
        if (!strncmp(next->art, "https://", 8))
            json_object_set_new(tr, "artworkUrl", json_string(next->art));
        if (next->path && !strncmp(next->path, "https://", 8))
            json_object_set_new(tr, "url", json_string(next->path));
        root = json_pack("{s:s,s:o}", "t", "preload", "track", tr);
    }
    if (!root) return 0;
    size_t n = json_dumpb(root, out, cap - 1, JSON_COMPACT);
    json_decref(root);
    if (!n || n >= cap) return 0;
    out[n] = 0;
    return n;
}

static bool status(struct app *a, const char *message) {
    COPY(a->status, message);
    if (a->cast) COPY(a->cast->message, message);
    a->dirty = true;
    return false;
}
static void finish(struct app *a, const char *message) {
    struct cast *c = a->cast;
    if (!c || c->pid <= 0) return;
    ring_unwatch(a->ring, CAST_START);
    ring_unwatch(a->ring, CAST_TIMEOUT);
    ring_unwatch(a->ring, CAST_ROUTE);
    close(c->fd);
    // The unreaped worker is the only possible owner of this process group.
    if (kill(-c->pid, SIGKILL) < 0) kill(c->pid, SIGKILL);
    if (!ring_reap(a->ring, c->pid))
        while (waitpid(c->pid, NULL, 0) < 0 && errno == EINTR) {
        }
    c->pid = 0;
    if (c->routed) output_override(a, NULL, a->ff ? firefox_pid(a->ff) : 0);
    c->live = c->scanning = c->routed = false;
    c->last_meta_id[0] = c->last_meta_name[0] = 0;
    c->last_preload_id[0] = c->last_preload_name[0] = 0;
    c->last_lyrics_count = -1;
    status(a, message);
}

void cast_update_metadata(struct app *a) {
    struct cast *c = a->cast;
    if (!c || c->pid <= 0 || !c->live) return;

    // 1. Track metadata + direct media check
    if (a->have_song && a->current.name[0]) {
        bool track_changed = strcmp(c->last_meta_id, a->current.id) != 0 ||
                             strcmp(c->last_meta_name, a->current.name) != 0;
        if (track_changed) {
            COPY(c->last_meta_id, a->current.id);
            COPY(c->last_meta_name, a->current.name);
            snprintf(c->play_id, sizeof c->play_id, "pear-%u", ++c->play_seq);
            c->last_lyrics_count = -1;

            // Legacy Default Media Receiver metadata update (MP3 relay compatible).
            struct cast_notice msg = {.code = CAST_META};
            COPY(msg.meta.title, a->current.name);
            COPY(msg.meta.artist, a->current.artist);
            COPY(msg.meta.album, a->current.album);
            if (!strncmp(a->current.art, "https://", 8)) COPY(msg.meta.artwork, a->current.art);
            (void)send(c->fd, &msg, sizeof msg, MSG_NOSIGNAL | MSG_DONTWAIT);

            // Extended custom receiver metadata message + /lyrics.json cache.
            json_t *tr = json_pack("{s:s,s:s,s:s,s:s,s:s,s:i}",
                                   "playId", c->play_id,
                                   "itemId", a->current.id,
                                   "title", a->current.name,
                                   "artistName", a->current.artist,
                                   "albumName", a->current.album,
                                   "durationMs", (int)llround(a->duration * 1000.0));
            if (tr) {
                if (!strncmp(a->current.art, "https://", 8))
                    json_object_set_new(tr, "artworkUrl", json_string(a->current.art));
                json_t *wrap = json_pack("{s:s,s:o}", "t", "metadata", "track", tr);
                if (wrap) {
                    char buf[2048];
                    size_t n = json_dumpb(wrap, buf, sizeof buf - 1, JSON_COMPACT);
                    json_decref(wrap);
                    if (n > 0 && n < sizeof buf) (void)send_ctrl(c, CAST_CTRL_METADATA, buf, n);
                }
            }

            // Direct HTTPS audio/HLS pass-through if enabled and track has a direct URL.
            if (c->config.direct_hls && a->current.path && !strncmp(a->current.path, "https://", 8)) {
                char mime[64];
                if (cast_direct_media_info(a->current.path, mime, sizeof mime, NULL)) {
                    json_t *dm = json_pack("{s:s,s:s}", "url", a->current.path, "contentType", mime);
                    if (dm) {
                        char dbuf[768];
                        size_t n = json_dumpb(dm, dbuf, sizeof dbuf - 1, JSON_COMPACT);
                        json_decref(dm);
                        if (n > 0 && n < sizeof dbuf)
                            (void)send_ctrl(c, CAST_CTRL_DIRECT_MEDIA, dbuf, n);
                    }
                }
            }
        }
    }

    // 2. Synced lyrics push when track/lyrics load or mode changes
    int lcount = lyrics_count(a);
    enum lyric_mode lmode = lyrics_mode(a);
    if (lcount != c->last_lyrics_count || lmode != c->last_lyrics_mode) {
        c->last_lyrics_count = lcount;
        c->last_lyrics_mode = lmode;
        char *lbuf = malloc(CAST_CTRL_CAP + 1);
        if (lbuf) {
            size_t n = cast_serialize_lyrics(a, c->play_id, lbuf, CAST_CTRL_CAP + 1);
            if (n > 0) (void)send_ctrl(c, CAST_CTRL_LYRICS, lbuf, n);
            free(lbuf);
        }
    }

    // 3. Lyrics visibility update
    if (c->last_lyrics_vis != c->lyrics_visible) {
        c->last_lyrics_vis = c->lyrics_visible;
        char vbuf[96];
        int vn = snprintf(vbuf, sizeof vbuf, "{\"t\":\"lyricsVisibility\",\"enabled\":%s}",
                          c->lyrics_visible ? "true" : "false");
        if (vn > 0) (void)send_ctrl(c, CAST_CTRL_LYRICS_VIS, vbuf, (size_t)vn);
    }

    // 4. Queue next-track preload
    const struct song *next = next_queue_song(a);
    const char *nid = next ? next->id : "";
    const char *nname = next ? next->name : "";
    if (strcmp(c->last_preload_id, nid) != 0 || strcmp(c->last_preload_name, nname) != 0) {
        COPY(c->last_preload_id, nid);
        COPY(c->last_preload_name, nname);
        char pbuf[2048];
        size_t n = cast_serialize_preload(a, pbuf, sizeof pbuf);
        if (n > 0) (void)send_ctrl(c, CAST_CTRL_PRELOAD, pbuf, n);
    }

    // 5. Playback state sync (playing/paused, seek jump, volume change)
    bool state_changed = (c->last_playing != a->playing) ||
                         (fabs(c->last_volume - a->volume) > 0.02) ||
                         (fabs(c->last_pos - a->position) > 2.5);
    if (state_changed) {
        c->last_playing = a->playing;
        c->last_volume = a->volume;
        c->last_pos = a->position;
        char sbuf[256];
        int sn = snprintf(sbuf, sizeof sbuf,
                          "{\"t\":\"playbackState\",\"state\":\"%s\",\"currentTimeSec\":%.3f,"
                          "\"durationSec\":%.3f,\"volume\":%.3f,\"muted\":%s}",
                          a->playing ? "playing" : "paused",
                          a->position >= 0.0 ? a->position : 0.0,
                          a->duration >= 0.0 ? a->duration : 0.0,
                          a->volume >= 0.0 ? a->volume : 0.0,
                          a->volume <= 0.0005 ? "true" : "false");
        if (sn > 0 && (size_t)sn < sizeof sbuf)
            (void)send_ctrl(c, CAST_CTRL_STATE, sbuf, (size_t)sn);
    }
}

void cast_stop(struct app *a) {
    finish(a, "Google Cast stopped.");
}
void cast_close(struct app *a) {
    cast_stop(a);
    a->cast = NULL;
}

static bool launch(struct app *a, const char *target) {
    if (a->guest || a->offline || !a->ring) return status(a, "Google Cast requires an online session.");
    if (cast_busy(a)) return false;
    struct cast *c = cast_ensure(a);
    if (!c) return status(a, "Not enough room for Google Cast.");
    struct sockaddr_in receiver;
    struct cast_config cfg = c->config;
    if (target) {
        if (!cast_endpoint(target, &receiver))
            return status(a, "Enter a private IPv4 address, optionally followed by :8009.");
        if (output_overridden(a)) return status(a, "Stop Audio Studio or AirPlay 2 before casting.");
        unsigned char nonce[16];
        if (getrandom(nonce, sizeof nonce, 0) != sizeof nonce)
            return status(a, "Could not create a private Cast output.");
        strcpy(c->sink, "pearcast-");
        for (size_t i = 0; i < sizeof nonce; ++i)
            snprintf(c->sink + 9 + 2 * i, 3, "%02x", nonce[i]);
        COPY(c->address, target);
        // Populate initial direct HTTPS/HLS URL if available and enabled.
        cfg.direct_url[0] = 0;
        cfg.direct_content_type[0] = 0;
        if (cfg.direct_hls && a->have_song && a->current.path &&
            !strncmp(a->current.path, "https://", 8)) {
            char mime[64];
            if (cast_direct_media_info(a->current.path, mime, sizeof mime, NULL)) {
                COPY(cfg.direct_url, a->current.path);
                COPY(cfg.direct_content_type, mime);
            }
        }
    } else
        c->count = 0;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return status(a, "Could not create Cast session.");
    int buf_sz = 131072;
    (void)setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof buf_sz);
    (void)setsockopt(pair[1], SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof buf_sz);
    pid_t owner = getpid();
    pid_t pid = fork();
    if (!pid) {
        sigset_t mask;
        sigemptyset(&mask);
        signal(SIGPIPE, SIG_IGN);
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            sigprocmask(SIG_SETMASK, &mask, NULL) || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        ring_pin_worker(a->ring);
        cast_worker_ex(3, target ? &receiver : NULL, c->sink, target ? &cfg : NULL);
        _exit(0);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        return status(a, "Could not start Cast worker.");
    }
    c->pid = pid;
    c->fd = pair[0];
    c->scanning = !target;
    if (!ring_recv(a->ring, c->fd, CAST_START) ||
        !ring_timeout(a->ring, target ? 28000 : 10000, CAST_TIMEOUT, false)) {
        finish(a, "Could not monitor Google Cast.");
        return false;
    }
    status(a, target ? "Connecting to Google Cast…" : "Looking for Cast devices on your network…");
    return true;
}
bool cast_scan(struct app *a) {
    return launch(a, NULL);
}
bool cast_start(struct app *a, const char *address) {
    return address && launch(a, address);
}
static bool route(struct app *a) {
    struct cast *c = a->cast;
    int state = output_override_state(a);
    if (state > 0) {
        char text[128];
        snprintf(text, sizeof text, "Casting to %s", c->address);
        ring_unwatch(a->ring, CAST_TIMEOUT);
        c->live = true;
        status(a, text);
        cast_update_metadata(a);
    } else if (state < 0 || !ring_timeout(a->ring, 80, CAST_ROUTE, false))
        finish(a, "Could not move Pear playback to the Cast output.");
    else
        return false;
    return true;
}
bool cast_event(struct app *a, uint64_t tag, int result, bool more) {
    if (!cast_busy(a)) return false;
    struct cast *c = a->cast;
    if (tag == CAST_TIMEOUT) {
        finish(a, "Google Cast timed out.");
        return true;
    }
    if (tag == CAST_ROUTE) return route(a);
    if (tag != CAST_START) return false;
    struct cast_notice msg;
    if (result != sizeof msg || !ring_data(a->ring)) {
        finish(a, "Google Cast disconnected.");
        return true;
    }
    memcpy(&msg, ring_data(a->ring), sizeof msg);
    if (msg.code == SCAN_DONE && c->scanning) {
        finish(a, c->count ? "Select a receiver. Casting replaces its current playback."
                           : "No Cast devices found.");
        return true;
    }
    if (msg.code == CAST_ERROR) {
        finish(a, msg.device.name);
        return true;
    }
    if (!more && !ring_recv(a->ring, c->fd, CAST_START)) {
        finish(a, "Lost the Cast worker.");
        return true;
    }
    if (msg.code == FOUND_DEVICE && c->scanning && c->count < RECEIVERS) {
        for (int i = 0; i < c->count; ++i)
            if (!strcmp(msg.device.address, c->devices[i].address)) return false;
        c->devices[c->count++] = msg.device;
        return true;
    }
    if (msg.code == CAST_READY && !c->scanning && !c->routed) {
        if (!output_override(a, c->sink, a->ff ? firefox_pid(a->ff) : 0)) {
            finish(a, "Could not route Pear playback. Check your audio output.");
            return true;
        }
        c->routed = true;
        return route(a);
    }
    return false;
}
