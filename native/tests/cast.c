// SPDX-License-Identifier: GPL-3.0-only
// No LAN access or system audio. Production discovery and audio helpers are
// intercepted at link time. Real FFmpeg processes only synthetic PCM.
#include "cast.h"
#include "cast_wire.h"
#include "lyrics.h"
#include "output.h"
#include "firefox.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <jansson.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CONNECTION "urn:x-cast:com.google.cast.tp.connection"
#define RECEIVER "urn:x-cast:com.google.cast.receiver"
#define HEARTBEAT "urn:x-cast:com.google.cast.tp.heartbeat"
#define MEDIA "urn:x-cast:com.google.cast.media"
#define SINK "pearcast-1234567890abcdef1234567890abcdef"
static struct app app;
pid_t firefox_pid(struct firefox *unused) {
    (void)unused;
    return 0;
}
bool fetch(struct app *a, const char *url, int request, unsigned version) {
    (void)a; (void)url; (void)request; (void)version;
    return false;
}
bool auto_lyrics(const struct app *a) { (void)a; return false; }
bool firefox_lyrics(struct firefox *f, const char *id, bool words, void (*done)(void *, json_t *),
                    void *opaque) {
    (void)f; (void)id; (void)words; (void)done; (void)opaque;
    return false;
}
extern int __real_execv(const char *, char *const[]);
__attribute__((used, externally_visible)) int __wrap_execv(const char *path, char *const argv[]) {
    if (!strcmp(path, "/usr/bin/avahi-browse")) {
        assert(!strcmp(argv[1], "-rpt") && !strcmp(argv[2], "_googlecast._tcp") && !argv[3]);
        dprintf(1, "+;eth;IPv4;Device;_googlecast._tcp;local\n"
                   "=;eth;IPv4;Device;_googlecast._tcp;local;example.local;192.168.1.23;8009;\"id=12\" "
                   "\"fn=  Living   room\"\n"
                   "=;eth;IPv4;Duplicate;_googlecast._tcp;local;example.local;192.168.1.23;8009;\n"
                   "=;eth;IPv4;Public;_googlecast._tcp;local;example.local;8.8.8.8;8009;\n"
                   "=;eth;IPv4;Bedroom\\032🎵;_googlecast._tcp;local;example.local;10.0.0.3;30123;\n");
        _exit(0);
    }
    if (!strcmp(path, "/usr/bin/pw-cli")) {
        assert(!strcmp(argv[1], "-m") && !strcmp(argv[2], "create-node") && !strcmp(argv[3], "adapter"));
        assert(strstr(argv[4], "node.name = " SINK " ") && strstr(argv[4], "priority.session = 0") &&
               strstr(argv[4], "object.linger = false") && !argv[5]);
        for (;;)
            pause();
    }
    if (!strcmp(path, "/usr/bin/pactl")) {
        assert(!strcmp(argv[1], "-f") && !strcmp(argv[2], "json") && !strcmp(argv[3], "list") &&
               !strcmp(argv[4], "sinks"));
        dprintf(1, "[{\"name\":\"" SINK "\"}]");
        _exit(0);
    }
    if (!strcmp(path, "/usr/bin/pw-record")) {
        assert(!strcmp(argv[1], "--target=" SINK) && strstr(argv[2], "stream.capture.sink = true") &&
               strstr(argv[2], "node.dont-fallback = true") &&
               strstr(argv[2], "node.dont-reconnect = true"));
        unsigned char pcm[3840] = {0};
        for (;;) {
            if (write(1, pcm, sizeof pcm) != sizeof pcm) _exit(0);
            usleep(15000);
        }
    }
    if (!strcmp(path, "/usr/bin/ffmpeg")) return __real_execv(path, argv);
    _exit(127);
}
static void discovery(void) {
    const char *invalid[] = {"",
                             "https://10.0.0.1",
                             "127.0.0.1",
                             "10.0.0.1:80",
                             "172.32.0.1",
                             "8.8.8.8",
                             "localhost",
                             "10.1.1.1:65536",
                             "192.168.1.3:-1",
                             "10.0.0.3:",
                             "10.0.0.3/path",
                             "10.1.1.1:1:1",
                             "::1"};
    struct sockaddr_in addr;
    for (size_t i = 0; i < LEN(invalid); ++i)
        assert(!cast_endpoint(invalid[i], &addr));
    assert(cast_endpoint("172.31.255.1", &addr) && ntohs(addr.sin_port) == 8009);
    app.offline = true;
    assert(!cast_scan(&app) && !cast_start(&app, "10.0.0.9"));
    app.offline = false;
    assert(!cast_start(&app, "127.0.0.1"));
    assert(cast_scan(&app));
    while (cast_busy(&app)) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(app.ring, &tag, &result, &more, true) == 1);
        assert(tag >= CAST_START && tag < CAST_END);
        cast_event(&app, tag, result, more);
    }
    assert(cast_count(&app) == 2);
    assert(!strcmp(cast_name(&app, 0), "Living room") &&
           !strcmp(cast_address(&app, 0), "192.168.1.23:8009"));
    assert(!strcmp(cast_name(&app, 1), "Bedroom 🎵") &&
           !strcmp(cast_address(&app, 1), "10.0.0.3:30123"));
    assert(cast_scan(&app));
    cast_stop(&app);
    assert(!cast_busy(&app));
    assert(!output_override(&app, "server.monitor", 0));
    assert(output_override(&app, SINK, 0));
    assert(!strcmp(output_selected(), SINK) && output_override_state(&app) == 1);
    assert(!output_override(&app, "pear-studio-aabb", 0));
    assert(output_override(&app, NULL, 0) && !*output_selected());
    assert(output_override(&app, "pear-studio-aabb", 0) && output_override(&app, NULL, 0));
}
static void framing(void) {
    unsigned char buf[256];
    const unsigned char golden[] = {0, 0,   0,  16, 8,   0,  18, 1,  's', 26,
                                    1, 'd', 34, 1,  'n', 40, 0,  50, 1,   'p'};
    size_t n = cast_encode(buf, sizeof buf, (struct cast_frame){"s", "d", "n", "p"});
    assert(n == sizeof golden && !memcmp(buf, golden, n));
    assert(!cast_encode(buf, n - 1, (struct cast_frame){"s", "d", "n", "p"}));
    assert(cast_encode(buf, n, (struct cast_frame){"s", "d", "n", "p"}) == n);
    struct cast_frame f;
    assert(cast_decode(buf + 4, n - 4, &f) && !strcmp(f.payload, "p"));
    for (size_t i = 0; i < n - 4; ++i) {
        memcpy(buf, golden + 4, n - 4);
        assert(!cast_decode(buf, i, &f));
    }
    memcpy(buf, golden + 4, n - 4);
    buf[3] = 255;
    assert(!cast_decode(buf, n - 4, &f));
    memset(buf, 0xff, sizeof buf);
    assert(!cast_decode(buf, sizeof buf, &f));
}
static SSL *server(int fd) {
    SSL_CTX *context = SSL_CTX_new(TLS_server_method());
    EVP_PKEY *key = EVP_RSA_gen(2048);
    X509 *cert = X509_new();
    assert(context && key && cert && X509_set_version(cert, 2) &&
           ASN1_INTEGER_set(X509_get_serialNumber(cert), 1));
    X509_gmtime_adj(X509_getm_notBefore(cert), -60);
    X509_gmtime_adj(X509_getm_notAfter(cert), 600);
    X509_NAME *name = X509_NAME_new();
    assert(name);
    assert(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (unsigned char *)"Cast fixture", -1, -1,
                                      0));
    assert(X509_set_subject_name(cert, name) && X509_set_issuer_name(cert, name) &&
           X509_set_pubkey(cert, key) && X509_sign(cert, key, EVP_sha256()));
    assert(SSL_CTX_use_certificate(context, cert) && SSL_CTX_use_PrivateKey(context, key));
    SSL *tls = SSL_new(context);
    X509_free(cert);
    X509_NAME_free(name);
    EVP_PKEY_free(key);
    SSL_CTX_free(context);
    assert(tls && SSL_set_fd(tls, fd) && SSL_accept(tls) == 1);
    return tls;
}
static void receive_bytes(SSL *tls, void *buf, size_t len) {
    unsigned char *p = buf;
    while (len) {
        int n = SSL_read(tls, p, (int)len);
        assert(n > 0);
        len -= n;
        p += n;
    }
}
static json_t *receive_message(SSL *tls, const char *target, const char *space, const char *type) {
    unsigned char payload[8192];
    uint32_t length;
    receive_bytes(tls, &length, sizeof length);
    length = ntohl(length);
    assert(length <= sizeof payload);
    receive_bytes(tls, payload, length);
    struct cast_frame f;
    assert(cast_decode(payload, length, &f) && !strcmp(f.target, target) && !strcmp(f.space, space));
    json_t *msg = json_loads(f.payload, JSON_REJECT_DUPLICATES, NULL);
    assert(msg && !strcmp(type, json_string_value(json_object_get(msg, "type"))));
    return msg;
}
static void send_message(SSL *tls, const char *source, const char *space, const char *body) {
    unsigned char buf[8192];
    size_t n = cast_encode(buf, sizeof buf, (struct cast_frame){source, "*", space, body});
    assert(n > 0 && SSL_write(tls, buf, 2) == 2 && SSL_write(tls, buf + 2, n - 2) == (int)n - 2);
}
static int get(const char *url, const char *method, bool wrong_host, bool wrong_ip, int status) {
    unsigned port;
    int used = 0;
    assert(sscanf(url, "http://127.0.0.1:%u%n", &port, &used) == 1 && port > 1024 && port < 65536 &&
           used);
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (wrong_ip) {
        struct sockaddr_in other = {.sin_family = AF_INET,
                                    .sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1)};
        assert(!bind(fd, (void *)&other, sizeof other));
    }
    assert(fd >= 0 && !connect(fd, (void *)&addr, sizeof addr));
    dprintf(fd, "%s %s HTTP/1.1\r\nHost: %s:%u\r\n\r\n", method, url + used,
            wrong_host ? "other" : "127.0.0.1", port);
    char header[1024] = {0};
    for (size_t i = 0; i < sizeof header - 1 && !strstr(header, "\r\n\r\n"); ++i)
        assert(read(fd, header + i, 1) == 1);
    int code;
    assert(sscanf(header, "HTTP/1.1 %d", &code) == 1 && code == status);
    if (code == 200)
        assert(strstr(header, "audio/mpeg") && strstr(header, "Access-Control-Allow-Origin: *"));
    if (code == 200 && !strcmp(method, "GET")) return fd;
    close(fd);
    return -1;
}
static void receiver(void) {
    int channel[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel));
    int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof local;
    assert(srv >= 0 && !bind(srv, (void *)&local, n) && !getsockname(srv, (void *)&local, &n) &&
           !listen(srv, 1));
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(channel[0]);
        close(srv);
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        assert(fd >= 0 && !connect(fd, (void *)&local, sizeof local));
        cast_session(channel[1], fd, SINK);
        _exit(0);
    }
    close(channel[1]);
    int client = accept4(srv, NULL, NULL, SOCK_CLOEXEC);
    assert(client >= 0);
    close(srv);
    SSL *tls = server(client);
    json_decref(receive_message(tls, "receiver-0", CONNECTION, "CONNECT"));
    json_t *msg = receive_message(tls, "receiver-0", RECEIVER, "LAUNCH");
    assert(!strcmp(json_string_value(json_object_get(msg, "appId")), "CC1AD845"));
    json_decref(msg);
    send_message(tls, "receiver-0", HEARTBEAT, "{\"type\":\"PING\"}");
    json_decref(receive_message(tls, "receiver-0", HEARTBEAT, "PONG"));
    send_message(tls, "receiver-0", RECEIVER,
                 "{\"type\":\"RECEIVER_STATUS\",\"status\":{\"applications\":["
                 "{\"appId\":\"CC1AD845\",\"transportId\":\"app-1\",\"sessionId\":\"foo\"}]}}");
    json_decref(receive_message(tls, "app-1", CONNECTION, "CONNECT"));
    msg = receive_message(tls, "app-1", MEDIA, "LOAD");
    json_t *media = json_object_get(msg, "media");
    const char *url = json_string_value(json_object_get(media, "contentId"));
    assert(url && !strcmp(url, json_string_value(json_object_get(media, "contentUrl"))));
    assert(!strcmp(json_string_value(json_object_get(media, "contentType")), "audio/mpeg"));
    assert(!strcmp(json_string_value(json_object_get(media, "streamType")), "LIVE"));
    assert(json_object_size(media) == 4);
    char wrong[200];
    snprintf(wrong, sizeof wrong, "%s?q", url);
    get(wrong, "GET", false, false, 403);
    get(url, "GET", true, false, 403);
    get(url, "GET", false, true, 403);
    get(url, "HEAD", false, false, 200);
    get(url, "OPTIONS", false, false, 200);
    int audio = get(url, "GET", false, false, 200);
    json_decref(msg);
    char size[24] = {0};
    for (size_t i = 0; i < sizeof size - 1 && !strstr(size, "\r\n"); ++i)
        assert(read(audio, size + i, 1) == 1);
    unsigned char frame[4];
    assert(strtoul(size, NULL, 16) > 4 && recv(audio, frame, 4, MSG_WAITALL) == 4);
    assert(frame[0] == 255 && frame[1] == 0xfb &&
           (frame[2] & 0xfc) == 0xe4); // MPEG 1 Layer III, 320 kbps, 48 kHz.
    struct cast_notice result;
    assert(recv(channel[0], &result, sizeof result, MSG_DONTWAIT) < 0 && errno == EAGAIN);
    send_message(tls, "app-1", MEDIA,
                 "{\"type\":\"MEDIA_STATUS\",\"requestId\":2,"
                 "\"status\":[{\"mediaSessionId\":19,\"playerState\":\"PLAYING\"}]}");
    assert(recv(channel[0], &result, sizeof result, 0) == sizeof result && result.code == CAST_READY);
    send_message(
        tls, "app-1", MEDIA,
        "{\"type\":\"MEDIA_STATUS\",\"status\":[{\"mediaSessionId\":20,\"playerState\":\"PLAYING\"}]}");
    assert(recv(channel[0], &result, sizeof result, 0) == sizeof result && result.code == CAST_ERROR);
    close(channel[0]);
    close(audio);
    SSL_free(tls);
    close(client);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
}

static void send_ctrl_msg(int fd, enum cast_ctrl_kind kind, const char *json) {
    size_t len = strlen(json);
    struct cast_ctrl_hdr hdr = {.magic = CAST_CTRL_MAGIC, .kind = (uint32_t)kind, .len = (uint32_t)len};
    struct iovec iov[2] = {{&hdr, sizeof hdr}, {(void *)json, len}};
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 2};
    assert(sendmsg(fd, &msg, MSG_NOSIGNAL) == (ssize_t)(sizeof hdr + len));
}

static void fetch_endpoint(unsigned port, const char *path, int expected_code,
                           const char *expected_ct, char *body_out, size_t body_cap) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(fd >= 0 && !connect(fd, (void *)&addr, sizeof addr));
    dprintf(fd, "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", path, port);
    char buf[16384] = {0};
    size_t used = 0;
    while (used + 1 < sizeof buf) {
        ssize_t n = read(fd, buf + used, sizeof buf - 1 - used);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = 0;
    int code = 0;
    assert(sscanf(buf, "HTTP/1.1 %d", &code) == 1 && code == expected_code);
    if (expected_ct) assert(strstr(buf, expected_ct));
    char *sep = strstr(buf, "\r\n\r\n");
    assert(sep);
    if (body_out && body_cap) {
        size_t blen = strlen(sep + 4);
        if (blen >= body_cap) blen = body_cap - 1;
        memcpy(body_out, sep + 4, blen);
        body_out[blen] = 0;
    }
}

static void direct_and_lyrics_helpers(void) {
    char mime[64];
    bool hls = false;
    assert(cast_app_id_valid("CC1AD845") && cast_app_id_valid("5D5BBED7"));
    assert(!cast_app_id_valid("short") && !cast_app_id_valid("ZZZZZZZZ"));
    assert(cast_namespace_valid(CAST_NS_CIDER) && cast_namespace_valid(CAST_NS_PEAR));
    assert(!cast_namespace_valid("http://bad"));

    assert(cast_direct_media_info("https://cdn.example.com/a/master.m3u8?tok=1", mime, sizeof mime, &hls));
    assert(hls && !strcmp(mime, "application/x-mpegURL"));
    assert(cast_direct_media_info("https://cdn.example.com/song.flac", mime, sizeof mime, &hls));
    assert(!hls && !strcmp(mime, "audio/flac"));
    assert(cast_direct_media_info("https://cdn.example.com/song.m4a", mime, sizeof mime, &hls));
    assert(!strcmp(mime, "audio/mp4"));
    assert(!cast_direct_media_info("http://insecure.example.com/song.mp3", mime, sizeof mime, &hls));
    assert(!cast_direct_media_info("/home/user/song.flac", mime, sizeof mime, &hls));

    // Load a real enhanced LRC file (with word timestamps) into Pear's lyrics engine and serialize it for Cast!
    char ldir[] = "/tmp/pear-cast-lrc-XXXXXX";
    assert(mkdtemp(ldir));
    char lrc_path[256];
    snprintf(lrc_path, sizeof lrc_path, "%s/test.lrc", ldir);
    FILE *lf = fopen(lrc_path, "wx");
    assert(lf && fputs("[00:01.50]<00:01.50>Hello <00:02.10>world\n[00:04.00]Second line\n", lf) >= 0 &&
           !fclose(lf));
    app.have_song = true;
    strcpy(app.current.id, "12345");
    strcpy(app.current.name, "Test Track");
    assert(lyrics_load(&app, lrc_path));
    {
        uint64_t ltag;
        int lres;
        bool lmore;
        assert(ring_next(app.ring, &ltag, &lres, &lmore, true) == 1 && ltag == LRC_READ);
        lyrics_event(&app, ltag, lres);
    }
    unlink(lrc_path);
    rmdir(ldir);
    assert(lyrics_count(&app) == 2);

    char ljson[8192];
    size_t ln = cast_serialize_lyrics(&app, "pear-1", ljson, sizeof ljson);
    assert(ln > 0);
    json_t *lj = json_loads(ljson, JSON_REJECT_DUPLICATES, NULL);
    assert(lj && !strcmp(json_string_value(json_object_get(lj, "t")), "lyrics"));
    assert(!strcmp(json_string_value(json_object_get(lj, "playId")), "pear-1"));
    json_t *lines = json_object_get(lj, "lines");
    assert(json_is_array(lines) && json_array_size(lines) == 2);
    json_t *l0 = json_array_get(lines, 0);
    assert(json_integer_value(json_object_get(l0, "startMs")) == 1500);
    json_t *words = json_object_get(l0, "words");
    assert(json_is_array(words) && json_array_size(words) == 2);
    assert(json_integer_value(json_object_get(json_array_get(words, 0), "startMs")) == 1500);
    assert(json_integer_value(json_object_get(json_array_get(words, 1), "startMs")) == 2100);
    json_decref(lj);

    // Queue preload serialization
    app.tabs[QUEUE].n = 2;
    app.queue_index = 0;
    strcpy(app.tabs[QUEUE].songs[0].id, "12345");
    strcpy(app.tabs[QUEUE].songs[0].name, "Test Track");
    strcpy(app.tabs[QUEUE].songs[1].id, "67890");
    strcpy(app.tabs[QUEUE].songs[1].name, "Next Song");
    strcpy(app.tabs[QUEUE].songs[1].artist, "Next Artist");
    strcpy(app.tabs[QUEUE].songs[1].art, "https://cdn.example.com/next.jpg");
    char pjson[1024];
    assert(cast_serialize_preload(&app, pjson, sizeof pjson) > 0);
    json_t *pj = json_loads(pjson, JSON_REJECT_DUPLICATES, NULL);
    assert(pj && !strcmp(json_string_value(json_object_get(pj, "t")), "preload"));
    json_t *ptr = json_object_get(pj, "track");
    assert(ptr && !strcmp(json_string_value(json_object_get(ptr, "title")), "Next Song"));
    json_decref(pj);
    lyrics_close(&app);
}

static void custom_receiver_and_fallback(void) {
    // 1. Custom Cider receiver namespace + direct HLS -> LOAD_FAILED fallback to MP3 +
    //    synced lyrics, preload, visibility, command, and /receiver + /lyrics.json + /artwork HTTP!
    int channel[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel));
    int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof local;
    assert(srv >= 0 && !bind(srv, (void *)&local, n) && !getsockname(srv, (void *)&local, &n) &&
           !listen(srv, 1));
    struct cast_config cfg = {.fallback_to_default = true, .direct_hls = true};
    strcpy(cfg.app_id, CAST_CIDER_APP_ID);
    strcpy(cfg.custom_ns, CAST_NS_CIDER);
    strcpy(cfg.direct_url, "https://cdn.example.com/live/master.m3u8");
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(channel[0]);
        close(srv);
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        assert(fd >= 0 && !connect(fd, (void *)&local, sizeof local));
        cast_session_ex(channel[1], fd, SINK, &cfg);
        _exit(0);
    }
    close(channel[1]);
    int client = accept4(srv, NULL, NULL, SOCK_CLOEXEC);
    assert(client >= 0);
    close(srv);
    SSL *tls = server(client);

    json_decref(receive_message(tls, "receiver-0", CONNECTION, "CONNECT"));
    json_t *msg = receive_message(tls, "receiver-0", RECEIVER, "LAUNCH");
    assert(!strcmp(json_string_value(json_object_get(msg, "appId")), CAST_CIDER_APP_ID));
    json_decref(msg);

    send_message(tls, "receiver-0", RECEIVER,
                 "{\"type\":\"RECEIVER_STATUS\",\"status\":{\"applications\":["
                 "{\"appId\":\"5D5BBED7\",\"transportId\":\"app-cider\",\"sessionId\":\"sess-cider\"}]}}");
    json_decref(receive_message(tls, "app-cider", CONNECTION, "CONNECT"));

    // Custom namespace initial lyricsVisibility frame
    unsigned char raw[8192];
    uint32_t flen;
    receive_bytes(tls, &flen, sizeof flen);
    flen = ntohl(flen);
    receive_bytes(tls, raw, flen);
    struct cast_frame cf;
    assert(cast_decode(raw, flen, &cf) && !strcmp(cf.space, CAST_NS_CIDER));
    json_t *vis = json_loads(cf.payload, JSON_REJECT_DUPLICATES, NULL);
    assert(vis && !strcmp(json_string_value(json_object_get(vis, "t")), "lyricsVisibility") &&
           json_is_true(json_object_get(vis, "enabled")));
    json_decref(vis);

    // Initial LOAD uses direct HLS pass-through
    msg = receive_message(tls, "app-cider", MEDIA, "LOAD");
    json_t *media = json_object_get(msg, "media");
    assert(!strcmp(json_string_value(json_object_get(media, "contentUrl")),
                   "https://cdn.example.com/live/master.m3u8"));
    assert(!strcmp(json_string_value(json_object_get(media, "contentType")),
                   "application/x-mpegURL"));
    assert(!strcmp(json_string_value(json_object_get(media, "streamType")), "BUFFERED"));
    json_decref(msg);

    // Simulate LOAD_FAILED -> automatic fallback to 320 kbps MP3 HTTP relay!
    send_message(tls, "app-cider", MEDIA, "{\"type\":\"LOAD_FAILED\",\"requestId\":2}");
    msg = receive_message(tls, "app-cider", MEDIA, "LOAD");
    media = json_object_get(msg, "media");
    const char *mp3_url = json_string_value(json_object_get(media, "contentUrl"));
    assert(mp3_url && !strcmp(json_string_value(json_object_get(media, "contentType")), "audio/mpeg"));
    unsigned http_port = 0;
    assert(sscanf(mp3_url, "http://127.0.0.1:%u/", &http_port) == 1 && http_port > 1024);

    // Connect MP3 stream & report PLAYING
    int audio = get(mp3_url, "GET", false, false, 200);
    json_decref(msg);
    send_message(tls, "app-cider", MEDIA,
                 "{\"type\":\"MEDIA_STATUS\",\"requestId\":2,"
                 "\"status\":[{\"mediaSessionId\":55,\"playerState\":\"PLAYING\"}]}");
    struct cast_notice ready_ev;
    assert(recv(channel[0], &ready_ev, sizeof ready_ev, 0) == sizeof ready_ev &&
           ready_ev.code == CAST_READY);

    // Push metadata, synced lyrics, preload, playbackState, and command over control channel!
    send_ctrl_msg(channel[0], CAST_CTRL_METADATA,
                  "{\"t\":\"metadata\",\"track\":{\"title\":\"Midnight\",\"artistName\":\"Pear\","
                  "\"artworkUrl\":\"https://cdn.example.com/art.jpg\"}}");
    send_ctrl_msg(channel[0], CAST_CTRL_LYRICS,
                  "{\"t\":\"lyrics\",\"playId\":\"p1\",\"mode\":\"syllable\",\"lines\":["
                  "{\"startMs\":1000,\"text\":\"First line\",\"words\":[{\"startMs\":1000,\"endMs\":1400,\"text\":\"First\",\"space\":true}]}]}");
    send_ctrl_msg(channel[0], CAST_CTRL_PRELOAD,
                  "{\"t\":\"preload\",\"track\":{\"title\":\"Up Next\"}}");
    send_ctrl_msg(channel[0], CAST_CTRL_STATE,
                  "{\"t\":\"playbackState\",\"state\":\"playing\",\"currentTimeSec\":1.2}");
    send_ctrl_msg(channel[0], CAST_CTRL_COMMAND,
                  "{\"t\":\"command\",\"action\":\"seek\",\"timeSec\":12.5}");

    const char *expected_t[5] = {"metadata", "lyrics", "preload", "playbackState", "command"};
    for (int i = 0; i < 5; ++i) {
        receive_bytes(tls, &flen, sizeof flen);
        flen = ntohl(flen);
        receive_bytes(tls, raw, flen);
        assert(cast_decode(raw, flen, &cf) && !strcmp(cf.space, CAST_NS_CIDER));
        json_t *j = json_loads(cf.payload, JSON_REJECT_DUPLICATES, NULL);
        assert(j && !strcmp(json_string_value(json_object_get(j, "t")), expected_t[i]));
        json_decref(j);
    }

    // While audio is streaming, verify /receiver, /lyrics.json, and /artwork HTTP endpoints!
    char body[8192];
    fetch_endpoint(http_port, "/receiver", 200, "text/html", body, sizeof body);
    assert(strstr(body, "Pear Music Cast Receiver") && strstr(body, "urn:x-cast:org.pear.playback"));

    fetch_endpoint(http_port, "/lyrics.json", 200, "application/json", body, sizeof body);
    json_t *snap = json_loads(body, JSON_REJECT_DUPLICATES, NULL);
    assert(snap && json_is_object(json_object_get(snap, "metadata")) &&
           json_is_object(json_object_get(snap, "lyrics")) &&
           json_is_object(json_object_get(snap, "preload")) &&
           json_is_true(json_object_get(snap, "lyricsVisibility")));
    json_decref(snap);

    fetch_endpoint(http_port, "/artwork", 302, "Location: https://cdn.example.com/art.jpg", NULL, 0);

    // Tear down cleanly
    send_message(tls, "app-cider", MEDIA, "{\"type\":\"CLOSE\"}");
    assert(recv(channel[0], &ready_ev, sizeof ready_ev, 0) == sizeof ready_ev &&
           ready_ev.code == CAST_ERROR);
    close(channel[0]);
    close(audio);
    SSL_free(tls);
    close(client);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));

    // 2. Custom appId LAUNCH_ERROR -> automatic fallback to Default Media Receiver CC1AD845
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel));
    srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    local = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    n = sizeof local;
    assert(srv >= 0 && !bind(srv, (void *)&local, n) && !getsockname(srv, (void *)&local, &n) &&
           !listen(srv, 1));
    struct cast_config fb = {.fallback_to_default = true};
    strcpy(fb.app_id, "DEADBEEF");
    strcpy(fb.custom_ns, CAST_NS_PEAR);
    child = fork();
    assert(child >= 0);
    if (!child) {
        close(channel[0]);
        close(srv);
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        assert(fd >= 0 && !connect(fd, (void *)&local, sizeof local));
        cast_session_ex(channel[1], fd, SINK, &fb);
        _exit(0);
    }
    close(channel[1]);
    client = accept4(srv, NULL, NULL, SOCK_CLOEXEC);
    assert(client >= 0);
    close(srv);
    tls = server(client);
    json_decref(receive_message(tls, "receiver-0", CONNECTION, "CONNECT"));
    msg = receive_message(tls, "receiver-0", RECEIVER, "LAUNCH");
    assert(!strcmp(json_string_value(json_object_get(msg, "appId")), "DEADBEEF"));
    json_decref(msg);
    send_message(tls, "receiver-0", RECEIVER, "{\"type\":\"LAUNCH_ERROR\",\"requestId\":1}");
    msg = receive_message(tls, "receiver-0", RECEIVER, "LAUNCH");
    assert(!strcmp(json_string_value(json_object_get(msg, "appId")), CAST_DEFAULT_APP_ID));
    json_decref(msg);
    send_message(tls, "receiver-0", RECEIVER, "{\"type\":\"CLOSE\"}");
    assert(recv(channel[0], &ready_ev, sizeof ready_ev, 0) == sizeof ready_ev &&
           ready_ev.code == CAST_ERROR);
    close(channel[0]);
    SSL_free(tls);
    close(client);
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
}
int main(void) {
    assert(lists_init(&app));
    signal(SIGPIPE, SIG_IGN);
    alarm(22);
    assert(!setenv("PIPEWIRE_REMOTE", "pear-test-disabled", 1));
    assert(!setenv("PULSE_SERVER", "unix:/nonexistent/pear-test", 1));
    app.storage = area_new(3 * MIB, false);
    app.ring = ring_open(false);
    assert(app.ring);
    framing();
    discovery();
    receiver();
    direct_and_lyrics_helpers();
    custom_receiver_and_fallback();
    cast_close(&app);
    output_close(&app);
    ring_close(app.ring);
    area_free(&app.storage);
    puts("Cast discovery, framing, TLS, heartbeat, custom namespace, synced lyrics, preload, direct HLS fallback, /receiver HTTP and MP3 passed.");
}
