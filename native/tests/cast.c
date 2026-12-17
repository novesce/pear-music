// SPDX-License-Identifier: GPL-3.0-only
// No LAN access or system audio. Production discovery and audio helpers are
// intercepted at link time. Real FFmpeg processes only synthetic PCM.
#include "cast.h"
#include "cast_wire.h"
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
int main(void) {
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
    cast_close(&app);
    output_close(&app);
    ring_close(app.ring);
    area_free(&app.storage);
    puts("Cast discovery, framing, TLS, heartbeat, scoped HTTP relay, MP3 and teardown passed.");
}
