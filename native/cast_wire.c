// SPDX-License-Identifier: GPL-3.0-only
// Google Cast v2 control transport, custom receiver namespace, scoped HTTP relay
// (/receiver, /lyrics.json, /artwork, /<nonce>.mp3) and direct HTTPS/HLS pass-through.
// All blocking operations run in a cancellable child, outside the UI loop.
#include "cast_wire.h"
#include "cast_receiver.h"
#include "app.h"
#include "sys.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <jansson.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>

#define CONNECTION "urn:x-cast:com.google.cast.tp.connection"
#define HEARTBEAT "urn:x-cast:com.google.cast.tp.heartbeat"
#define RECEIVER "urn:x-cast:com.google.cast.receiver"
#define MEDIA "urn:x-cast:com.google.cast.media"
#define APP_ID CAST_DEFAULT_APP_ID
#define CONNECT "{\"type\":\"CONNECT\",\"origin\":{},\"connType\":0,\"userAgent\":\"Pear Music\"}"
enum { FRAME_LIMIT = 65536, CTRL_PAYLOAD_LIMIT = 60000 };

static int64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
static bool ready(int fd, short events, int64_t deadline) {
    struct pollfd p = {fd, events, 0};
    while (deadline > now()) {
        int ms = (int)(deadline - now());
        if (ms <= 0) return false;
        int n = poll(&p, 1, ms);
        if (n >= 0 || errno != EINTR) return n > 0 && (p.revents & events);
    }
    return false;
}
static void report(int fd, enum cast_message code, const char *text) {
    struct cast_notice msg = {.code = code};
    if (text) COPY(msg.device.name, text);
    send(fd, &msg, sizeof msg, MSG_NOSIGNAL);
}
static bool random_hex(char *s, size_t count) {
    unsigned char raw[32];
    if (count > sizeof raw || getrandom(raw, count, 0) != (ssize_t)count) return false;
    for (size_t i = 0; i < count; ++i)
        snprintf(s + 2 * i, 3, "%02x", raw[i]);
    return true;
}

bool cast_app_id_valid(const char *app_id) {
    if (!app_id || !*app_id) return false;
    size_t n = strlen(app_id);
    if (n != 8) return false;
    for (size_t i = 0; i < n; ++i)
        if (!isxdigit((unsigned char)app_id[i])) return false;
    return true;
}

bool cast_namespace_valid(const char *ns) {
    if (!ns || strncmp(ns, "urn:x-cast:", 11) != 0) return false;
    size_t n = strlen(ns);
    if (n <= 11 || n >= 64) return false;
    for (size_t i = 11; i < n; ++i) {
        unsigned char c = (unsigned char)ns[i];
        if (!isalnum(c) && c != '.' && c != '-' && c != '_' && c != ':') return false;
    }
    return true;
}

bool cast_direct_media_info(const char *url, char *content_type, size_t cap, bool *is_hls) {
    if (is_hls) *is_hls = false;
    if (!url || strncmp(url, "https://", 8) != 0) return false;
    size_t ulen = strlen(url);
    if (ulen > 510) return false;
    for (size_t i = 0; i < ulen; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 32 || c == 127 || c == '"' || c == '<' || c == '>') return false;
    }
    const char *q = strpbrk(url + 8, "?#");
    size_t path_end = q ? (size_t)(q - url) : ulen;
    const char *dot = NULL;
    for (size_t i = path_end; i > 8; --i) {
        if (url[i - 1] == '/') break;
        if (url[i - 1] == '.') {
            dot = url + i - 1;
            break;
        }
    }
    if (!dot) return false;
    size_t ext_len = path_end - (size_t)(dot - url);
    const char *mime = NULL;
    bool hls = false;
    if (ext_len == 5 && !strncasecmp(dot, ".m3u8", 5)) {
        mime = "application/x-mpegURL";
        hls = true;
    } else if (ext_len == 4 && !strncasecmp(dot, ".mp3", 4)) {
        mime = "audio/mpeg";
    } else if (ext_len == 5 && !strncasecmp(dot, ".flac", 5)) {
        mime = "audio/flac";
    } else if ((ext_len == 4 && !strncasecmp(dot, ".m4a", 4)) ||
               (ext_len == 4 && !strncasecmp(dot, ".mp4", 4)) ||
               (ext_len == 4 && !strncasecmp(dot, ".aac", 4))) {
        mime = "audio/mp4";
    } else if ((ext_len == 4 && !strncasecmp(dot, ".ogg", 4)) ||
               (ext_len == 5 && !strncasecmp(dot, ".opus", 5))) {
        mime = "audio/ogg";
    } else if (ext_len == 4 && !strncasecmp(dot, ".wav", 4)) {
        mime = "audio/wav";
    } else {
        return false;
    }
    if (content_type && cap) copy_text(content_type, cap, mime);
    if (is_hls) *is_hls = hls;
    return true;
}

const char *cast_receiver_html(void) {
    return CAST_RECEIVER_HTML;
}

// Helpers inherit neither the relay socket nor Apple session fds. Only the
// disposable sink's monitor may feed the encoder, never the default source.
static pid_t helper(char *const argv[], int input, int output) {
    pid_t owner = getpid(), child = fork();
    if (!child) {
        int nil = open("/dev/null", O_RDWR);
        if (nil < 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            dup2(input < 0 ? nil : input, 0) < 0 || dup2(output < 0 ? nil : output, 1) < 0 ||
            dup2(nil, 2) < 0 || pear_syscall6(SYS_close_range, 3, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        unsetenv("FFREPORT");
        unsetenv("PULSE_SOURCE");
        unsetenv("PIPEWIRE_PROPS");
        setenv("LC_ALL", "C", 1);
        execv(argv[0], argv);
        _exit(127);
    }
    return child;
}
static void terminate(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
    }
}
static bool alive(pid_t pid) {
    siginfo_t info = {0};
    return pid > 0 && !waitid(P_PID, pid, &info, WEXITED | WNOWAIT | WNOHANG) && !info.si_pid;
}
static ssize_t command(char *const argv[], char *data, size_t size, int ms) {
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return -1;
    pid_t pid = helper(argv, -1, p[1]);
    close(p[1]);
    int64_t deadline = now() + ms;
    size_t used = 0;
    bool eof = false;
    while (pid > 0 && used < size - 1 && deadline > now()) {
        struct pollfd f = {p[0], POLLIN, 0};
        if (poll(&f, 1, 100) <= 0) continue;
        ssize_t n = read(p[0], data + used, size - used - 1);
        if (n <= 0) {
            eof = !n;
            break;
        }
        used += (size_t)n;
    }
    close(p[0]);
    data[used] = 0;
    while (eof && alive(pid) && now() < deadline)
        usleep(1000);
    if (eof && pid > 0 && !alive(pid)) {
        int code = 0;
        if (waitpid(pid, &code, 0) == pid && WIFEXITED(code) && !WEXITSTATUS(code)) return (ssize_t)used;
    } else
        terminate(pid);
    return -1;
}
static void discover(int fd) {
    char *args[] = {"/usr/bin/avahi-browse", "-rpt", "_googlecast._tcp", NULL};
    struct area buf = area_new(256 * 1024, false);
    if (!buf.base || command(args, buf.base, buf.size, 8000) < 0) {
        report(fd, CAST_ERROR, "Check avahi-browse and the Avahi daemon, or enter a receiver address.");
    } else {
        char *rest = buf.base, *line;
        unsigned sent = 0;
        while (sent < 64 && (line = strsep(&rest, "\r\n"))) {
            struct cast_notice msg = {.code = FOUND_DEVICE};
            if (cast_service(line, &msg.device)) {
                if (send(fd, &msg, sizeof msg, MSG_NOSIGNAL) != sizeof msg) break;
                ++sent;
            }
        }
        report(fd, SCAN_DONE, NULL);
    }
    area_free(&buf);
}
static pid_t make_sink(const char *sink) {
    char args[384];
    snprintf(
        args, sizeof args,
        "{ factory.name = support.null-audio-sink node.name = %s "
        "node.description = \"Pear Music Cast\" media.class = Audio/Sink audio.position = [ FL FR ] "
        "node.virtual = true priority.session = 0 object.linger = false }",
        sink);
    char *create[] = {"/usr/bin/pw-cli", "-m", "create-node", "adapter", args, NULL};
    char *list[] = {"/usr/bin/pactl", "-f", "json", "list", "sinks", NULL};
    pid_t pid = helper(create, -1, -1);
    int64_t deadline = now() + 3000;
    bool found = false;
    struct area buf = area_new(MIB, false);
    while (buf.base && alive(pid) && !found && now() < deadline) {
        ssize_t n = command(list, buf.base, buf.size, 600);
        if (n > 0) {
            json_t *sinks = json_loadb(buf.base, n, JSON_REJECT_DUPLICATES, NULL), *obj;
            size_t i;
            json_array_foreach(sinks, i, obj) {
                const char *name = json_string_value(json_object_get(obj, "name"));
                if (name && !strcmp(name, sink)) {
                    found = true;
                    break;
                }
            }
            json_decref(sinks);
        }
        if (!found) usleep(80000);
    }
    area_free(&buf);
    if (found && alive(pid)) return pid;
    terminate(pid);
    return -1;
}

struct session {
    int control, listener, http, audio;
    SSL *tls;
    pid_t sink, source, encoder;
    struct in_addr peer;
    char host[32], path[76], sender[48], transport[160], session_id[160];
    char app_id[24], custom_ns[64];
    char direct_url[512], direct_mime[64];
    char artwork_url[512];
    bool custom_active, fallback_to_default, fell_back_default;
    bool direct_hls, direct_active, direct_failed;
    bool sent, playing, live, lyrics_visible;
    json_int_t media_id;
    int next_req_id;
    char *meta_json;
    char *lyrics_json;
    char *preload_json;
    char *state_json;
};

static bool capture(struct session *s, const char *sink) {
    char target[80];
    snprintf(target, sizeof target, "--target=%s", sink);
    char *record[] = {"/usr/bin/pw-record",
                      target,
                      "--properties={ stream.capture.sink = true node.dont-reconnect = true "
                      "node.dont-fallback = true }",
                      "--channels=2",
                      "--rate=48000",
                      "--format=s16",
                      "--raw",
                      "-",
                      NULL};
    char *encode[] = {"/usr/bin/ffmpeg",
                      "-nostdin",
                      "-loglevel",
                      "error",
                      "-f",
                      "s16le",
                      "-ar",
                      "48000",
                      "-ac",
                      "2",
                      "-i",
                      "pipe:0",
                      "-codec:a",
                      "libmp3lame",
                      "-b:a",
                      "320k",
                      "-id3v2_version",
                      "0",
                      "-write_xing",
                      "0",
                      "-flush_packets",
                      "1",
                      "-f",
                      "mp3",
                      "pipe:1",
                      NULL};
    int raw[2], mp3[2];
    if (!alive(s->sink) || pipe2(raw, O_CLOEXEC)) return false;
    if (pipe2(mp3, O_CLOEXEC)) {
        close(raw[0]);
        close(raw[1]);
        return false;
    }
    s->source = helper(record, -1, raw[1]);
    s->encoder = helper(encode, raw[0], mp3[1]);
    close(raw[0]);
    close(raw[1]);
    close(mp3[1]);
    s->audio = mp3[0];
    return s->source > 0 && s->encoder > 0;
}

// The CastMessage envelope has two required zero-valued enums and four
// length-delimited UTF-8 strings. Its outer length is big-endian, not a varint.
static bool varint(const unsigned char *p, size_t size, size_t *at, uint32_t *n) {
    *n = 0;
    for (unsigned shift = 0; shift < 32 && *at < size; shift += 7) {
        unsigned c = p[(*at)++];
        if (shift == 28 && c > 15) return false;
        *n |= (c & 127) << shift;
        if (c < 128) return true;
    }
    return false;
}
size_t cast_encode(unsigned char *buf, size_t cap, struct cast_frame f) {
    const char *values[] = {f.source, f.target, f.space, f.payload};
    if (cap < 20) return 0;
    size_t n = 4;
    buf[n++] = 8;
    buf[n++] = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (!values[i] || cap - n < (i == 3 ? 4u : 2u)) return 0;
        if (i == 3) {
            buf[n++] = 40;
            buf[n++] = 0;
        }
        buf[n++] = (unsigned char)((i == 3 ? 6 : i + 2) * 8 + 2);
        size_t size = strlen(values[i]);
        if (!size || size > FRAME_LIMIT) return 0;
        for (size_t len = size;; len >>= 7) {
            if (n >= cap) return 0;
            buf[n++] = (unsigned char)((len & 127) | (len >= 128 ? 128 : 0));
            if (len < 128) break;
        }
        if (size > cap - n) return 0;
        memcpy(buf + n, values[i], size);
        n += size;
    }
    if (n - 4 > FRAME_LIMIT) return 0;
    uint32_t length = htonl((uint32_t)n - 4);
    memcpy(buf, &length, 4);
    return n;
}
// In-place decode. Compact the fields into the skipped protobuf tags so
// every string has a terminator and cannot hide a second JSON value.
bool cast_decode(unsigned char *p, size_t size, struct cast_frame *f) {
    if (!size || size > FRAME_LIMIT) return false;
    size_t at = 0, out = 0;
    unsigned seen = 0;
    while (at < size) {
        uint32_t key, value;
        if (!varint(p, size, &at, &key) || key < 8) return false;
        unsigned id = key >> 3;
        if (id <= 6) {
            unsigned bit = 1u << id;
            if (seen & bit) return false;
            seen |= bit;
            if ((key & 7) != (id == 1 || id == 5 ? 0 : 2)) return false;
        }
        if (!varint(p, size, &at, &value)) return false;
        if (!(key & 7)) {
            if (id <= 6 && value) return false;
            continue;
        }
        if ((key & 7) != 2 || size - at < value) return false;
        if (id <= 6) {
            if (!value || memchr(p + at, 0, value)) return false;
            memmove(p + out, p + at, value);
            p[out + value] = 0;
            const char *s = (const char *)p + out;
            if (id == 2) f->source = s;
            if (id == 3) f->target = s;
            if (id == 4) f->space = s;
            if (id == 6) f->payload = s;
            out += (size_t)value + 1;
        }
        at += value;
    }
    return seen == 126;
}
static bool tls_io(struct session *s, void *data, size_t len, bool write) {
    int64_t deadline = now() + 2500;
    unsigned char *p = data;
    while (len) {
        int n = write ? SSL_write(s->tls, p, (int)len) : SSL_read(s->tls, p, (int)len);
        if (n > 0) {
            len -= (size_t)n;
            p += n;
            continue;
        }
        int e = SSL_get_error(s->tls, n);
        if ((e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) ||
            !ready(s->control, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, deadline))
            return false;
    }
    return true;
}
static bool send_cast(struct session *s, const char *to, const char *space, const char *body) {
    unsigned char *out = malloc(FRAME_LIMIT + 4);
    if (!out) return false;
    size_t n = cast_encode(out, FRAME_LIMIT + 4, (struct cast_frame){s->sender, to, space, body});
    bool ok = n > 0 && tls_io(s, out, n, true);
    free(out);
    return ok;
}
static bool send_launch(struct session *s, const char *app_id) {
    char body[160];
    snprintf(body, sizeof body, "{\"type\":\"LAUNCH\",\"requestId\":1,\"appId\":\"%s\"}", app_id);
    return send_cast(s, "receiver-0", RECEIVER, body);
}
static bool handshake(struct session *s) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return false;
    // Cast receivers use device certificates, not public Web PKI hostnames.
    // This connection carries only control messages and a one-session LAN
    // capability bound to the selected peer. Never send credentials here.
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    s->tls = SSL_new(ctx);
    SSL_CTX_free(ctx);
    if (!s->tls || !SSL_set_fd(s->tls, s->control)) return false;
    int64_t deadline = now() + 5000;
    for (;;) {
        int rc = SSL_connect(s->tls);
        if (rc == 1) break;
        int e = SSL_get_error(s->tls, rc);
        if ((e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) ||
            !ready(s->control, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, deadline))
            return false;
    }
    strcpy(s->sender, "sender-");
    return random_hex(s->sender + 7, 8) && send_cast(s, "receiver-0", CONNECTION, CONNECT) &&
           send_launch(s, s->app_id);
}
static const char *field(json_t *obj, const char *key) {
    const char *v = json_string_value(json_object_get(obj, key));
    return v ? v : "";
}
static bool send_load_mp3(struct session *s, const char *session_id, const struct cast_meta *m) {
    char url[160], body[2048];
    snprintf(url, sizeof url, "http://%s%s", s->host, s->path);
    json_t *load;
    if (m && m->title[0]) {
        json_t *meta = json_pack("{s:i,s:s,s:s,s:s}", "metadataType", 3,
                                 "title", m->title, "artist", m->artist, "albumName", m->album);
        if (!meta) return false;
        if (!strncmp(m->artwork, "https://", 8))
            json_object_set_new(meta, "images", json_pack("[{s:s}]", "url", m->artwork));
        load = json_pack("{s:s,s:i,s:b,s:s,s:{s:s,s:s,s:s,s:s,s:o}}",
                         "type", "LOAD", "requestId", 2, "autoplay", 1,
                         "sessionId", session_id,
                         "media", "contentId", url, "contentUrl", url,
                         "streamType", "LIVE", "contentType", "audio/mpeg",
                         "metadata", meta);
    } else {
        load = json_pack("{s:s,s:i,s:b,s:s,s:{s:s,s:s,s:s,s:s}}", "type", "LOAD", "requestId", 2,
                         "autoplay", 1, "sessionId", session_id, "media", "contentId", url,
                         "contentUrl", url, "streamType", "LIVE", "contentType", "audio/mpeg");
    }
    if (!load) return false;
    size_t n = json_dumpb(load, body, sizeof body, JSON_COMPACT);
    json_decref(load);
    if (!n || n >= sizeof body) return false;
    body[n] = 0;
    s->direct_active = false;
    return send_cast(s, s->transport, MEDIA, body);
}
static bool send_load_direct(struct session *s, const char *session_id, const char *url,
                             const char *mime) {
    char body[2048];
    json_t *load = json_pack("{s:s,s:i,s:b,s:s,s:{s:s,s:s,s:s,s:s}}", "type", "LOAD", "requestId", 2,
                             "autoplay", 1, "sessionId", session_id, "media", "contentId", url,
                             "contentUrl", url, "streamType", "BUFFERED", "contentType", mime);
    if (!load) return false;
    size_t n = json_dumpb(load, body, sizeof body, JSON_COMPACT);
    json_decref(load);
    if (!n || n >= sizeof body) return false;
    body[n] = 0;
    s->direct_active = true;
    return send_cast(s, s->transport, MEDIA, body);
}
static bool receiver_status(struct session *s, json_t *message) {
    json_t *list = json_object_get(json_object_get(message, "status"), "applications"), *app;
    size_t i;
    json_array_foreach(list, i, app) {
        if (strcmp(field(app, "appId"), s->app_id)) continue;
        const char *id = field(app, "transportId"), *session = field(app, "sessionId");
        if (!*id || strlen(id) >= sizeof s->transport || !*session || strlen(session) >= sizeof s->session_id)
            return false;
        if (*s->transport) return !strcmp(s->transport, id);
        COPY(s->transport, id);
        COPY(s->session_id, session);
        s->custom_active = strcmp(s->app_id, APP_ID) != 0 && s->custom_ns[0] != 0;
        if (!send_cast(s, id, CONNECTION, CONNECT)) return false;
        if (s->custom_active) {
            char vis[96];
            snprintf(vis, sizeof vis, "{\"t\":\"lyricsVisibility\",\"enabled\":%s}",
                     s->lyrics_visible ? "true" : "false");
            if (!send_cast(s, id, s->custom_ns, vis)) return false;
        }
        if (s->direct_hls && s->direct_url[0] && s->direct_mime[0] && !s->direct_failed)
            return send_load_direct(s, session, s->direct_url, s->direct_mime);
        return send_load_mp3(s, session, NULL);
    }
    return !*s->transport;
}
static bool media_status(struct session *s, json_t *message) {
    bool ours = json_integer_value(json_object_get(message, "requestId")) == 2;
    json_t *item = json_array_get(json_object_get(message, "status"), 0);
    if (!item) return !s->playing;
    json_int_t id = json_integer_value(json_object_get(item, "mediaSessionId"));
    if (!s->media_id && !ours) return true;
    if (id <= 0 || (s->media_id && id != s->media_id)) return false;
    s->media_id = id;
    const char *state = field(item, "playerState");
    if (!strcmp(state, "PLAYING") || !strcmp(state, "BUFFERING")) {
        s->playing = true;
        return true;
    }
    return strcmp(state, "IDLE") != 0;
}
static bool receive_cast(struct session *s) {
    uint32_t size;
    unsigned char buf[FRAME_LIMIT];
    struct cast_frame frame = {0};
    if (!tls_io(s, &size, sizeof size, false) || !(size = ntohl(size)) || size > sizeof buf ||
        !tls_io(s, buf, size, false) || !cast_decode(buf, size, &frame))
        return false;
    if (strcmp(frame.target, s->sender) && strcmp(frame.target, "*")) return true;
    bool receiver = !strcmp(frame.source, "receiver-0");
    if (!receiver && (!*s->transport || strcmp(frame.source, s->transport))) return true;
    json_t *message = json_loads(frame.payload, JSON_REJECT_DUPLICATES, NULL);
    const char *type = field(message, "type");
    bool ok = json_is_object(message);
    if (!strcmp(frame.space, HEARTBEAT) && !strcmp(type, "PING")) {
        ok = send_cast(s, frame.source, HEARTBEAT, "{\"type\":\"PONG\"}");
    } else if (!strcmp(frame.space, RECEIVER) && receiver && !strcmp(type, "RECEIVER_STATUS")) {
        ok = receiver_status(s, message);
    } else if (!strcmp(frame.space, MEDIA) && !receiver && !strcmp(type, "MEDIA_STATUS")) {
        ok = media_status(s, message);
    } else if (!strcmp(type, "LAUNCH_ERROR") && s->fallback_to_default &&
               strcmp(s->app_id, APP_ID) != 0 && !s->fell_back_default) {
        // Custom receiver unavailable on this device: fall back to Default Media Receiver.
        s->fell_back_default = true;
        s->custom_active = false;
        COPY(s->app_id, APP_ID);
        ok = send_launch(s, s->app_id);
    } else if (!strcmp(type, "LOAD_FAILED") && s->direct_active && s->fallback_to_default &&
               !s->direct_failed && s->transport[0] && s->session_id[0]) {
        // Direct HTTPS/HLS URL failed on receiver: seamlessly fall back to 320 kbps MP3 relay.
        s->direct_failed = true;
        s->direct_active = false;
        ok = send_load_mp3(s, s->session_id, NULL);
    } else if (!strcmp(type, "CLOSE") || !strcmp(type, "LAUNCH_ERROR") ||
               !strcmp(type, "LOAD_FAILED") || !strcmp(type, "INVALID_REQUEST") ||
               !strcmp(type, "LOAD_CANCELLED") || !strcmp(type, "ERROR")) {
        ok = false;
    }
    json_decref(message);
    return ok;
}
static bool listener(struct session *s) {
    struct sockaddr_in local, remote;
    socklen_t n = sizeof local;
    if (getsockname(s->control, (void *)&local, &n) || local.sin_family != AF_INET ||
        getpeername(s->control, (void *)&remote, &n))
        return false;
    s->peer = remote.sin_addr;
    local.sin_port = 0;
    int fd = s->listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0 || bind(fd, (void *)&local, sizeof local) || listen(fd, 8) ||
        getsockname(fd, (void *)&local, &n))
        return false;
    char ip[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &local.sin_addr, ip, sizeof ip)) return false;
    snprintf(s->host, sizeof s->host, "%s:%u", ip, ntohs(local.sin_port));
    s->path[0] = '/';
    if (!random_hex(s->path + 1, 32)) return false;
    strcat(s->path, ".mp3");
    return true;
}
static bool write_all(int fd, const void *data, size_t n) {
    int64_t deadline = now() + 2500;
    const char *p = data;
    while (n) {
        ssize_t sent = send(fd, p, n, MSG_NOSIGNAL);
        if (sent > 0) {
            p += sent;
            n -= (size_t)sent;
            continue;
        }
        if (sent < 0 && (errno == EAGAIN || errno == EINTR) && ready(fd, POLLOUT, deadline)) continue;
        return false;
    }
    return true;
}

enum http_route {
    ROUTE_FORBIDDEN = 0,
    ROUTE_AUDIO_HEAD = 1,
    ROUTE_AUDIO_GET = 2,
    ROUTE_RECEIVER_GET = 3,
    ROUTE_LYRICS_GET = 4,
    ROUTE_ARTWORK_GET = 5
};

static enum http_route parse_request(int fd, const struct session *s) {
    char data[8193];
    size_t n = 0;
    int64_t deadline = now() + 1200;
    for (;;) {
        if (n >= sizeof data - 1 || !ready(fd, POLLIN, deadline)) return ROUTE_FORBIDDEN;
        ssize_t count = recv(fd, data + n, sizeof data - 1 - n, 0);
        if (count <= 0 || memchr(data + n, 0, (size_t)count)) return ROUTE_FORBIDDEN;
        n += (size_t)count;
        data[n] = 0;
        char *end = strstr(data, "\r\n\r\n");
        if (end) {
            if (end + 4 != data + n) return ROUTE_FORBIDDEN;
            break;
        }
    }
    char *next = strstr(data, "\r\n");
    *next = 0;
    char *p = data, *method = strsep(&p, " "), *path = strsep(&p, " ");
    if (!p || strcmp(p, "HTTP/1.1") || !path) return ROUTE_FORBIDDEN;
    bool host = false;
    while (*(p = next + 2) != '\r') {
        next = strstr(p, "\r\n");
        if (!next) return ROUTE_FORBIDDEN;
        *next = 0;
        char *key = strsep(&p, ":");
        if (!p || !*key || strpbrk(key, " \t\r\n")) return ROUTE_FORBIDDEN;
        p += strspn(p, " \t");
        if (!strcasecmp(key, "Host")) {
            if (host || strcmp(p, s->host)) return ROUTE_FORBIDDEN;
            host = true;
        } else if (!strcasecmp(key, "Transfer-Encoding") ||
                   (!strcasecmp(key, "Content-Length") && strcmp(p, "0")))
            return ROUTE_FORBIDDEN;
    }
    if (!host) return ROUTE_FORBIDDEN;
    if (!strcmp(path, s->path)) {
        if (!strcmp(method, "GET")) return ROUTE_AUDIO_GET;
        if (!strcmp(method, "HEAD") || !strcmp(method, "OPTIONS")) return ROUTE_AUDIO_HEAD;
        return ROUTE_FORBIDDEN;
    }
    if (!strcmp(method, "GET") || !strcmp(method, "HEAD")) {
        if (!strcmp(path, "/receiver")) return ROUTE_RECEIVER_GET;
        if (!strcmp(path, "/lyrics.json")) return ROUTE_LYRICS_GET;
        if (!strcmp(path, "/artwork")) return ROUTE_ARTWORK_GET;
    }
    return ROUTE_FORBIDDEN;
}

static char *build_lyrics_snapshot(const struct session *s) {
    char stream_url[160];
    snprintf(stream_url, sizeof stream_url, "http://%s%s", s->host, s->path);
    json_t *root = json_object();
    if (!root) return NULL;
    json_object_set_new(root, "streamUrl", json_string(stream_url));
    json_object_set_new(root, "appId", json_string(s->app_id));
    json_object_set_new(root, "namespace", json_string(s->custom_ns));
    json_object_set_new(root, "lyricsVisibility", json_boolean(s->lyrics_visible));
    if (s->meta_json) {
        json_t *j = json_loads(s->meta_json, 0, NULL);
        if (j) json_object_set_new(root, "metadata", j);
    }
    if (s->lyrics_json) {
        json_t *j = json_loads(s->lyrics_json, 0, NULL);
        if (j) json_object_set_new(root, "lyrics", j);
    }
    if (s->preload_json) {
        json_t *j = json_loads(s->preload_json, 0, NULL);
        if (j) json_object_set_new(root, "preload", j);
    }
    if (s->state_json) {
        json_t *j = json_loads(s->state_json, 0, NULL);
        if (j) json_object_set_new(root, "playbackState", j);
    }
    char *out = json_dumps(root, JSON_COMPACT);
    json_decref(root);
    return out;
}

static bool accept_http(struct session *s, const char *sink) {
    struct sockaddr_in peer;
    socklen_t n = sizeof peer;
    int fd = accept4(s->listener, (void *)&peer, &n, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0) return errno == EAGAIN || errno == EINTR;
    enum http_route route = peer.sin_addr.s_addr == s->peer.s_addr ? parse_request(fd, s)
                                                                   : ROUTE_FORBIDDEN;
    if (route == ROUTE_RECEIVER_GET) {
        const char *html = cast_receiver_html();
        size_t hlen = strlen(html);
        char hdr[512];
        int len = snprintf(hdr, sizeof hdr,
                           "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                           "Content-Length: %zu\r\nAccess-Control-Allow-Origin: *\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                           hlen);
        if (len > 0 && write_all(fd, hdr, (size_t)len)) (void)write_all(fd, html, hlen);
        close(fd);
        return true;
    }
    if (route == ROUTE_LYRICS_GET) {
        char *snap = build_lyrics_snapshot(s);
        const char *body = snap ? snap : "{}";
        size_t blen = strlen(body);
        char hdr[512];
        int len = snprintf(hdr, sizeof hdr,
                           "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n"
                           "Content-Length: %zu\r\nAccess-Control-Allow-Origin: *\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                           blen);
        if (len > 0 && write_all(fd, hdr, (size_t)len)) (void)write_all(fd, body, blen);
        free(snap);
        close(fd);
        return true;
    }
    if (route == ROUTE_ARTWORK_GET) {
        char hdr[768];
        int len;
        if (!strncmp(s->artwork_url, "https://", 8)) {
            len = snprintf(hdr, sizeof hdr,
                           "HTTP/1.1 302 Found\r\nLocation: %s\r\nContent-Length: 0\r\n"
                           "Access-Control-Allow-Origin: *\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n",
                           s->artwork_url);
        } else {
            len = snprintf(hdr, sizeof hdr,
                           "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n");
        }
        if (len > 0) (void)write_all(fd, hdr, (size_t)len);
        close(fd);
        return true;
    }
    if (route == ROUTE_AUDIO_GET && s->http >= 0) {
        const char *busy = "HTTP/1.1 409 Conflict\r\nContent-Length: 0\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
        (void)write_all(fd, busy, strlen(busy));
        close(fd);
        return true;
    }
    const char *head =
        (route == ROUTE_AUDIO_GET || route == ROUTE_AUDIO_HEAD)
            ? "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nAccept-Ranges: none\r\n"
              "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: Range, Content-Type\r\n"
              "Access-Control-Allow-Methods: GET, HEAD, OPTIONS\r\n"
            : "HTTP/1.1 403 Forbidden\r\n";
    const char *tail = route == ROUTE_AUDIO_GET ? "Transfer-Encoding: chunked\r\n"
                                                : "Content-Length: 0\r\n";
    char response[768];
    int len = snprintf(response, sizeof response,
                       "%s%sCache-Control: no-store\r\nConnection: close\r\n\r\n", head, tail);
    if (!write_all(fd, response, (size_t)len) || route != ROUTE_AUDIO_GET) {
        close(fd);
        return true;
    }
    s->http = fd;
    return capture(s, sink);
}
static bool audio(struct session *s) {
    char buf[8192], size[32];
    ssize_t n = read(s->audio, buf, sizeof buf);
    if (n <= 0) return false;
    int length = snprintf(size, sizeof size, "%zx\r\n", (size_t)n);
    if (!write_all(s->http, size, (size_t)length) || !write_all(s->http, buf, (size_t)n) ||
        !write_all(s->http, "\r\n", 2))
        return false;
    s->sent = true;
    return true;
}

static void replace_str(char **slot, const char *val, size_t len) {
    free(*slot);
    *slot = malloc(len + 1);
    if (*slot) {
        memcpy(*slot, val, len);
        (*slot)[len] = 0;
    }
}

static void handle_ctrl_packet(struct session *s, const struct cast_ctrl_hdr *hdr,
                               const char *payload) {
    switch ((enum cast_ctrl_kind)hdr->kind) {
    case CAST_CTRL_METADATA: {
        replace_str(&s->meta_json, payload, hdr->len);
        json_t *j = json_loadb(payload, hdr->len, 0, NULL);
        if (j) {
            json_t *tr = json_object_get(j, "track");
            const char *art = json_string_value(json_object_get(tr, "artworkUrl"));
            if (art && !strncmp(art, "https://", 8)) COPY(s->artwork_url, art);
            json_decref(j);
        }
        if (s->custom_active && s->transport[0])
            (void)send_cast(s, s->transport, s->custom_ns, payload);
        break;
    }
    case CAST_CTRL_LYRICS:
        replace_str(&s->lyrics_json, payload, hdr->len);
        if (s->custom_active && s->transport[0])
            (void)send_cast(s, s->transport, s->custom_ns, payload);
        break;
    case CAST_CTRL_LYRICS_VIS: {
        json_t *j = json_loadb(payload, hdr->len, 0, NULL);
        if (j) {
            s->lyrics_visible = json_is_true(json_object_get(j, "enabled"));
            json_decref(j);
        }
        if (s->custom_active && s->transport[0])
            (void)send_cast(s, s->transport, s->custom_ns, payload);
        break;
    }
    case CAST_CTRL_PRELOAD:
        replace_str(&s->preload_json, payload, hdr->len);
        if (s->custom_active && s->transport[0])
            (void)send_cast(s, s->transport, s->custom_ns, payload);
        break;
    case CAST_CTRL_STATE:
        replace_str(&s->state_json, payload, hdr->len);
        if (s->custom_active && s->transport[0])
            (void)send_cast(s, s->transport, s->custom_ns, payload);
        break;
    case CAST_CTRL_COMMAND: {
        if (s->custom_active && s->transport[0]) {
            (void)send_cast(s, s->transport, s->custom_ns, payload);
        } else if (s->transport[0] && s->media_id > 0) {
            json_t *j = json_loadb(payload, hdr->len, 0, NULL);
            if (j) {
                const char *act = field(j, "action");
                char body[256];
                if (!strcmp(act, "play") || !strcmp(act, "pause")) {
                    snprintf(body, sizeof body,
                             "{\"type\":\"%s\",\"requestId\":%d,\"mediaSessionId\":%" JSON_INTEGER_FORMAT "}",
                             !strcmp(act, "play") ? "PLAY" : "PAUSE",
                             ++s->next_req_id, s->media_id);
                    (void)send_cast(s, s->transport, MEDIA, body);
                } else if (!strcmp(act, "seek")) {
                    double t = json_number_value(json_object_get(j, "timeSec"));
                    snprintf(body, sizeof body,
                             "{\"type\":\"SEEK\",\"requestId\":%d,\"mediaSessionId\":%" JSON_INTEGER_FORMAT
                             ",\"currentTime\":%.3f}",
                             ++s->next_req_id, s->media_id, t);
                    (void)send_cast(s, s->transport, MEDIA, body);
                } else if (!strcmp(act, "volume")) {
                    double lvl = json_number_value(json_object_get(j, "level"));
                    bool muted = json_is_true(json_object_get(j, "muted"));
                    snprintf(body, sizeof body,
                             "{\"type\":\"SET_VOLUME\",\"requestId\":%d,\"volume\":{\"level\":%.3f,\"muted\":%s}}",
                             ++s->next_req_id, lvl, muted ? "true" : "false");
                    (void)send_cast(s, "receiver-0", RECEIVER, body);
                }
                json_decref(j);
            }
        }
        break;
    }
    case CAST_CTRL_DIRECT_MEDIA: {
        json_t *j = json_loadb(payload, hdr->len, 0, NULL);
        if (j) {
            const char *url = field(j, "url");
            char mime[64];
            if (s->direct_hls && cast_direct_media_info(url, mime, sizeof mime, NULL) &&
                s->transport[0] && s->session_id[0]) {
                COPY(s->direct_url, url);
                COPY(s->direct_mime, mime);
                s->direct_failed = false;
                (void)send_load_direct(s, s->session_id, url, mime);
            }
            json_decref(j);
        }
        break;
    }
    }
}

static void relay(struct session *s, int fd, const char *sink) {
    int64_t ping = now() + 5000, expires = now() + 15000, start = now();
    unsigned char *ctrl_buf = malloc(sizeof(struct cast_ctrl_hdr) + CTRL_PAYLOAD_LIMIT + 1);
    while (alive(s->sink) && now() < expires && (s->live || now() - start < 22000)) {
        if (now() >= ping) {
            if (!send_cast(s, "receiver-0", HEARTBEAT, "{\"type\":\"PING\"}")) break;
            ping = now() + 5000;
        }
        struct pollfd f[] = {{s->control, POLLIN, 0},
                             {s->listener, POLLIN, 0},
                             {s->http, POLLIN, 0},
                             {s->audio, POLLIN, 0},
                             {fd, POLLIN, 0}};
        int n = poll(f, LEN(f), SSL_pending(s->tls) ? 0 : 500);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || f[2].revents) break;
        if (f[4].revents & POLLIN) {
            if (ctrl_buf) {
                ssize_t got = recv(fd, ctrl_buf, sizeof(struct cast_ctrl_hdr) + CTRL_PAYLOAD_LIMIT,
                                   MSG_DONTWAIT);
                if (got >= (ssize_t)sizeof(struct cast_ctrl_hdr)) {
                    struct cast_ctrl_hdr hdr;
                    memcpy(&hdr, ctrl_buf, sizeof hdr);
                    if (hdr.magic == CAST_CTRL_MAGIC && hdr.len <= CTRL_PAYLOAD_LIMIT &&
                        (size_t)got == sizeof hdr + hdr.len) {
                        ctrl_buf[sizeof hdr + hdr.len] = 0;
                        handle_ctrl_packet(s, &hdr, (const char *)(ctrl_buf + sizeof hdr));
                    } else if (got == (ssize_t)sizeof(struct cast_notice)) {
                        struct cast_notice msg;
                        memcpy(&msg, ctrl_buf, sizeof msg);
                        if (msg.code == CAST_META && s->transport[0]) {
                            if (!strncmp(msg.meta.artwork, "https://", 8))
                                COPY(s->artwork_url, msg.meta.artwork);
                            if (!s->direct_active)
                                (void)send_load_mp3(s, s->session_id[0] ? s->session_id : s->transport,
                                                    &msg.meta);
                        }
                    }
                }
            }
        }
        if (f[0].revents || SSL_pending(s->tls)) {
            if (!receive_cast(s)) break;
            expires = now() + 15000;
        }
        if (f[1].revents && !accept_http(s, sink)) break;
        if (f[3].revents && !audio(s)) break;
        if ((s->sent || s->direct_active) && s->playing && !s->live) {
            report(fd, CAST_READY, NULL);
            s->live = true;
        }
    }
    free(ctrl_buf);
}

void cast_session_ex(int fd, int connected, const char *sink, const struct cast_config *cfg) {
    struct session s = {.control = connected,
                        .listener = -1,
                        .audio = -1,
                        .http = -1,
                        .fallback_to_default = true,
                        .lyrics_visible = true,
                        .next_req_id = 10};
    COPY(s.app_id, APP_ID);
    COPY(s.custom_ns, CAST_NS_PEAR);
    if (cfg) {
        if (cast_app_id_valid(cfg->app_id)) COPY(s.app_id, cfg->app_id);
        if (cast_namespace_valid(cfg->custom_ns)) COPY(s.custom_ns, cfg->custom_ns);
        s.fallback_to_default = cfg->fallback_to_default;
        s.direct_hls = cfg->direct_hls;
        if (cfg->direct_hls && cfg->direct_url[0]) {
            char mime[64];
            if (cast_direct_media_info(cfg->direct_url, mime, sizeof mime, NULL)) {
                COPY(s.direct_url, cfg->direct_url);
                COPY(s.direct_mime, cfg->direct_content_type[0] ? cfg->direct_content_type : mime);
            }
        }
    }
    const char *err = "Check the receiver, Wi-Fi and firewall.";
    if (fcntl(connected, F_SETFL, O_NONBLOCK) >= 0 && listener(&s)) {
        s.sink = make_sink(sink);
        if (s.sink < 0)
            err = "Check PipeWire, pw-cli and pactl.";
        else if (handshake(&s)) {
            relay(&s, fd, sink);
            err = s.live ? "Cast receiver disconnected."
                         : "Cast setup failed. Check the receiver, firewall, pw-record and FFmpeg MP3 "
                           "support.";
        }
    }
    free(s.meta_json);
    free(s.lyrics_json);
    free(s.preload_json);
    free(s.state_json);
    if (s.http >= 0) close(s.http);
    if (s.listener >= 0) close(s.listener);
    if (s.audio >= 0) close(s.audio);
    SSL_free(s.tls);
    close(connected);
    terminate(s.source);
    terminate(s.encoder);
    terminate(s.sink);
    report(fd, CAST_ERROR, err);
}

void cast_session(int fd, int connected, const char *sink) {
    cast_session_ex(fd, connected, sink, NULL);
}

void cast_worker_ex(int report_fd, const struct sockaddr_in *receiver, const char *sink,
                    const struct cast_config *cfg) {
    if (!receiver) {
        discover(report_fd);
        return;
    }
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    struct sockaddr_in local, check;
    socklen_t size = sizeof local;
    int error = 0;
    socklen_t error_size = sizeof error;
    char ip[INET_ADDRSTRLEN];
    if (fd >= 0 &&
        (!connect(fd, (void *)receiver, sizeof *receiver) ||
         (errno == EINPROGRESS && ready(fd, POLLOUT, now() + 5000))) &&
        !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) && !error &&
        !getsockname(fd, (void *)&local, &size) && local.sin_addr.s_addr != receiver->sin_addr.s_addr &&
        inet_ntop(AF_INET, &local.sin_addr, ip, sizeof ip) && cast_endpoint(ip, &check)) {
        cast_session_ex(report_fd, fd, sink, cfg);
        return;
    }
    if (fd >= 0) close(fd);
    report(report_fd, CAST_ERROR, "Could not reach the receiver on a private IPv4 network.");
}

void cast_worker(int report_fd, const struct sockaddr_in *receiver, const char *sink) {
    cast_worker_ex(report_fd, receiver, sink, NULL);
}
