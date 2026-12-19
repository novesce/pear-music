// SPDX-License-Identifier: GPL-3.0-only
// Google Cast v2 control transport and CastRelay.cs/CastAudio.cs port.
// All blocking operations run in a cancellable child, outside the UI loop.
#include "cast_wire.h"
#include "app.h"
#include "sys.h"
#include <arpa/inet.h>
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
#define APP_ID "CC1AD845"
#define CONNECT "{\"type\":\"CONNECT\",\"origin\":{},\"connType\":0,\"userAgent\":\"Pear Music\"}"
enum { FRAME_LIMIT = 65536 };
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
    char host[32], path[76], sender[48], transport[160];
    bool sent, playing, live;
    json_int_t media_id;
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
            len -= n;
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
    unsigned char out[4096];
    size_t n = cast_encode(out, sizeof out, (struct cast_frame){s->sender, to, space, body});
    return n && tls_io(s, out, n, true);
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
           send_cast(s, "receiver-0", RECEIVER,
                     "{\"type\":\"LAUNCH\",\"requestId\":1,\"appId\":\"" APP_ID "\"}");
}
static const char *field(json_t *obj, const char *key) {
    const char *v = json_string_value(json_object_get(obj, key));
    return v ? v : "";
}
static bool receiver_status(struct session *s, json_t *message) {
    json_t *list = json_object_get(json_object_get(message, "status"), "applications"), *app;
    size_t i;
    json_array_foreach(list, i, app) {
        if (strcmp(field(app, "appId"), APP_ID)) continue;
        const char *id = field(app, "transportId"), *session = field(app, "sessionId");
        if (!*id || strlen(id) >= sizeof s->transport || !*session || strlen(session) > 256)
            return false;
        if (*s->transport) return !strcmp(s->transport, id);
        COPY(s->transport, id);
        char url[160], body[2048];
        snprintf(url, sizeof url, "http://%s%s", s->host, s->path);
        json_t *load = json_pack("{s:s,s:i,s:b,s:s,s:{s:s,s:s,s:s,s:s}}", "type", "LOAD", "requestId", 2,
                                 "autoplay", 1, "sessionId", session, "media", "contentId", url,
                                 "contentUrl", url, "streamType", "LIVE", "contentType", "audio/mpeg");
        if (!load) return false;
        size_t n = json_dumpb(load, body, sizeof body, JSON_COMPACT);
        json_decref(load);
        if (!n || n >= sizeof body) return false;
        body[n] = 0;
        return send_cast(s, id, CONNECTION, CONNECT) && send_cast(s, id, MEDIA, body);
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
    if (!strcmp(frame.space, HEARTBEAT) && !strcmp(type, "PING"))
        ok = send_cast(s, frame.source, HEARTBEAT, "{\"type\":\"PONG\"}");
    else if (!strcmp(frame.space, RECEIVER) && receiver && !strcmp(type, "RECEIVER_STATUS"))
        ok = receiver_status(s, message);
    else if (!strcmp(frame.space, MEDIA) && !receiver && !strcmp(type, "MEDIA_STATUS"))
        ok = media_status(s, message);
    else if (!strcmp(type, "CLOSE") || !strcmp(type, "LAUNCH_ERROR") || !strcmp(type, "LOAD_FAILED") ||
             !strcmp(type, "INVALID_REQUEST") || !strcmp(type, "LOAD_CANCELLED") ||
             !strcmp(type, "ERROR"))
        ok = false;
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
    if (fd < 0 || bind(fd, (void *)&local, sizeof local) || listen(fd, 4) ||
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
            n -= sent;
            continue;
        }
        if (sent < 0 && (errno == EAGAIN || errno == EINTR) && ready(fd, POLLOUT, deadline)) continue;
        return false;
    }
    return true;
}
static int request(int fd, const struct session *s) {
    char data[8193];
    size_t n = 0;
    int64_t deadline = now() + 1200;
    for (;;) {
        if (n >= sizeof data - 1 || !ready(fd, POLLIN, deadline)) return 0;
        ssize_t count = recv(fd, data + n, sizeof data - 1 - n, 0);
        if (count <= 0 || memchr(data + n, 0, (size_t)count)) return 0;
        n += count;
        data[n] = 0;
        char *end = strstr(data, "\r\n\r\n");
        if (end) {
            if (end + 4 != data + n) return 0;
            break;
        }
    }
    char *next = strstr(data, "\r\n");
    *next = 0;
    char *p = data, *method = strsep(&p, " "), *path = strsep(&p, " ");
    if (!p || strcmp(p, "HTTP/1.1") || !path || strcmp(path, s->path)) return 0;
    bool host = false;
    while (*(p = next + 2) != '\r') {
        next = strstr(p, "\r\n");
        if (!next) return 0;
        *next = 0;
        char *key = strsep(&p, ":");
        if (!p || !*key || strpbrk(key, " \t\r\n")) return 0;
        p += strspn(p, " \t");
        if (!strcasecmp(key, "Host")) {
            if (host || strcmp(p, s->host)) return 0;
            host = true;
        } else if (!strcasecmp(key, "Transfer-Encoding") ||
                   (!strcasecmp(key, "Content-Length") && strcmp(p, "0")))
            return 0;
    }
    if (!host) return 0;
    return !strcmp(method, "GET") ? 2 : !strcmp(method, "HEAD") || !strcmp(method, "OPTIONS");
}
static bool accept_http(struct session *s, const char *sink) {
    struct sockaddr_in peer;
    socklen_t n = sizeof peer;
    int fd = accept4(s->listener, (void *)&peer, &n, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0) return errno == EAGAIN || errno == EINTR;
    int mode = peer.sin_addr.s_addr == s->peer.s_addr ? request(fd, s) : 0;
    const char *head =
        mode ? "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nAccept-Ranges: none\r\n"
               "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: Range, Content-Type\r\n"
               "Access-Control-Allow-Methods: GET, HEAD, OPTIONS\r\n"
             : "HTTP/1.1 403 Forbidden\r\n";
    const char *tail = mode == 2 ? "Transfer-Encoding: chunked\r\n" : "Content-Length: 0\r\n";
    char response[768];
    int len = snprintf(response, sizeof response,
                       "%s%sCache-Control: no-store\r\nConnection: close\r\n\r\n", head, tail);
    if (!write_all(fd, response, len) || mode != 2) {
        close(fd);
        return true;
    }
    close(s->listener);
    s->listener = -1;
    s->http = fd;
    return capture(s, sink);
}
static bool audio(struct session *s) {
    char buf[8192], size[32];
    ssize_t n = read(s->audio, buf, sizeof buf);
    if (n <= 0) return false;
    int length = snprintf(size, sizeof size, "%zx\r\n", (size_t)n);
    if (!write_all(s->http, size, length) || !write_all(s->http, buf, n) ||
        !write_all(s->http, "\r\n", 2))
        return false;
    s->sent = true;
    return true;
}
static bool send_cast_meta(struct session *s, const struct cast_meta *m) {
    if (!s->transport[0] || !m || !m->title[0]) return true;
    char url[160], body[2048];
    snprintf(url, sizeof url, "http://%s%s", s->host, s->path);
    json_t *meta = json_pack("{s:i,s:s,s:s,s:s}", "metadataType", 3,
                             "title", m->title, "artist", m->artist, "albumName", m->album);
    if (!meta) return false;
    if (!strncmp(m->artwork, "https://", 8))
        json_object_set_new(meta, "images", json_pack("[{s:s}]", "url", m->artwork));
    json_t *load = json_pack("{s:s,s:i,s:b,s:s,s:{s:s,s:s,s:s,s:s,s:o}}",
                             "type", "LOAD", "requestId", 2, "autoplay", 1,
                             "sessionId", s->transport,
                             "media", "contentId", url, "contentUrl", url,
                             "streamType", "LIVE", "contentType", "audio/mpeg",
                             "metadata", meta);
    if (!load) return false;
    size_t n = json_dumpb(load, body, sizeof body, JSON_COMPACT);
    json_decref(load);
    if (!n || n >= sizeof body) return false;
    body[n] = 0;
    return send_cast(s, s->transport, MEDIA, body);
}
static void relay(struct session *s, int fd, const char *sink) {
    int64_t ping = now() + 5000, expires = now() + 15000, start = now();
    while (alive(s->sink) && now() < expires && (s->live || now() - start < 22000)) {
        if (now() >= ping) {
            if (!send_cast(s, "receiver-0", HEARTBEAT, "{\"type\":\"PING\"}")) return;
            ping = now() + 5000;
        }
        struct pollfd f[] = {{s->control, POLLIN, 0},
                             {s->listener, POLLIN, 0},
                             {s->http, POLLIN, 0},
                             {s->audio, POLLIN, 0},
                             {fd, POLLIN, 0}};
        int n = poll(f, LEN(f), SSL_pending(s->tls) ? 0 : 500);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || f[2].revents) return;
        if (f[4].revents & POLLIN) {
            struct cast_notice msg;
            if (recv(fd, &msg, sizeof msg, MSG_DONTWAIT) == (ssize_t)sizeof msg && msg.code == CAST_META)
                (void)send_cast_meta(s, &msg.meta);
        }
        if (f[0].revents || SSL_pending(s->tls)) {
            if (!receive_cast(s)) return;
            expires = now() + 15000;
        }
        if (f[1].revents && !accept_http(s, sink)) return;
        if (f[3].revents && !audio(s)) return;
        if (s->sent && s->playing && !s->live) {
            report(fd, CAST_READY, NULL);
            s->live = true;
        }
    }
}
void cast_session(int fd, int connected, const char *sink) {
    struct session s = {.control = connected, .listener = -1, .audio = -1, .http = -1};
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
void cast_worker(int report_fd, const struct sockaddr_in *receiver, const char *sink) {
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
        cast_session(report_fd, fd, sink);
        return;
    }
    if (fd >= 0) close(fd);
    report(report_fd, CAST_ERROR, "Could not reach the receiver on a private IPv4 network.");
}
