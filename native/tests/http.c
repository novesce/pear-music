// SPDX-License-Identifier: GPL-3.0-only
#include "http.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parse(const char *s, size_t max_body, struct http_request *r) {
    return http_parse(s, strlen(s), max_body, r);
}

int main(void) {
    struct http_request r;

    // A complete POST with a body, odd header case and spacing.
    const char *ok = "POST /api/v2/mcp/?x=1 HTTP/1.1\r\n"
                     "host: 127.0.0.1:10767\r\n"
                     "AUTHORIZATION:   Bearer abc  \r\n"
                     "Content-Length: 4\r\n"
                     "X-Ignored: anything \t goes\r\n\r\nbody";
    assert(parse(ok, 64, &r) == HTTP_READY);
    assert(!strcmp(r.method, "POST") && !strcmp(r.target, "/api/v2/mcp/?x=1"));
    assert(!strcmp(r.path, "/api/v2/mcp") && !strcmp(r.host, "127.0.0.1:10767"));
    assert(!strcmp(r.auth, "Bearer abc") && r.body_len == 4 && !memcmp(r.body, "body", 4));

    // Incomplete headers and bodies wait for more bytes.
    assert(http_parse(ok, 20, 64, &r) == HTTP_MORE);
    assert(http_parse(ok, strlen(ok) - 2, 64, &r) == HTTP_MORE);
    assert(parse("GET / HTTP/1.1\r\nHost: a\r\n", 0, &r) == HTTP_MORE);

    // Bytes after the body are a second request smuggled in: refuse.
    char extra[512];
    snprintf(extra, sizeof extra, "%sGET /", ok);
    assert(parse(extra, 64, &r) == HTTP_BAD);

    // Size limits.
    assert(parse(ok, 3, &r) == HTTP_TOO_LARGE);
    char *huge = malloc(HTTP_HEADER_MAX + 64);
    memset(huge, 'a', HTTP_HEADER_MAX + 63);
    memcpy(huge, "GET / HTTP/1.1\r\nHost: x\r\nX-Big: ", 32);
    huge[HTTP_HEADER_MAX + 63] = 0;
    assert(parse(huge, 0, &r) == HTTP_HEADERS_TOO_LARGE);
    free(huge);
    char longpath[1200] = "GET /";
    memset(longpath + 5, 'p', 1000);
    strcpy(longpath + 1005, " HTTP/1.1\r\nHost: x\r\n\r\n");
    assert(parse(longpath, 0, &r) == HTTP_URI_TOO_LONG);
    char longauth[600] = "GET / HTTP/1.1\r\nHost: x\r\nAuthorization: ";
    size_t at = strlen(longauth);
    memset(longauth + at, 'k', 300);
    strcpy(longauth + at + 300, "\r\n\r\n");
    assert(parse(longauth, 0, &r) == HTTP_HEADERS_TOO_LARGE);

    // Malformed requests.
    assert(parse("get / HTTP/1.1\r\nHost: x\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET http://evil/ HTTP/1.1\r\nHost: x\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET /  HTTP/1.1\r\nHost: x\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/2.0\r\nHost: x\r\n\r\n", 0, &r) == HTTP_UNSUPPORTED);
    assert(parse("GET / SPDY\r\nHost: x\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\n\r\n", 0, &r) == HTTP_BAD);             // no Host
    assert(parse("GET / HTTP/1.0\r\n\r\n", 0, &r) == HTTP_READY);           // 1.0 may omit it
    assert(parse("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\nHost: a\r\nOrigin: x\r\norigin: y\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\nHost: a\r\n folded\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\nHost a\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\nHo st: a\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\nHost: a\x01\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n", 64, &r) ==
           HTTP_UNSUPPORTED);
    assert(parse("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", 64,
                 &r) == HTTP_BAD);
    assert(parse("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: -1\r\n\r\n", 64, &r) == HTTP_BAD);
    assert(parse("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1 2\r\n\r\n", 64, &r) == HTTP_BAD);
    assert(parse("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 99999999999\r\n\r\n", 64, &r) ==
           HTTP_BAD);
    const char nul[] = "GET / HTTP/1.1\r\nHost: a\0b\r\n\r\n";
    assert(http_parse(nul, sizeof nul - 1, 0, &r) == HTTP_BAD);

    assert(parse("GET / HTTP/1.1\r\nHost: x\r\nOrigin: \r\nOrigin: x\r\n\r\n", 0, &r) == HTTP_BAD);
    assert(parse("GET / HTTP/1.1\r\nHost: x\r\nAuthorization: \r\n\r\n", 0, &r) == HTTP_BAD);

    // WebSocket upgrade headers are kept.
    assert(parse("GET /ws?token=t HTTP/1.1\r\nHost: localhost:10767\r\nUpgrade: websocket\r\n"
                 "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                 0, &r) == HTTP_READY);
    assert(!strcmp(r.path, "/ws") && !strcmp(r.upgrade, "websocket") && r.ws_key[0]);

    // Loopback Host and Origin checks (DNS rebinding).
    assert(http_loopback_host("127.0.0.1:10767", 10767));
    assert(http_loopback_host("127.0.0.1", 10767));
    assert(http_loopback_host("LOCALHOST:10767", 10767));
    assert(http_loopback_host("[::1]:10767", 10767));
    assert(!http_loopback_host("127.0.0.1:10768", 10767));
    assert(!http_loopback_host("localhost.evil.example:10767", 10767));
    assert(!http_loopback_host("127.0.0.1.nip.io", 10767));
    assert(!http_loopback_host("evil.example:10767", 10767));
    assert(!http_loopback_host("", 10767) && !http_loopback_host(NULL, 10767));
    assert(!http_loopback_host("127.0.0.1:010767", 10767));
    assert(http_loopback_origin("http://127.0.0.1:10767", 10767));
    assert(http_loopback_origin("http://localhost:10767", 10767));
    assert(!http_loopback_origin("http://localhost", 10767));
    assert(!http_loopback_origin("https://127.0.0.1:10767", 10767));
    assert(!http_loopback_origin("null", 10767));
    assert(!http_loopback_origin("http://evil.example", 10767));

    // LAN pages accept only the exact bound address.
    assert(http_exact_host("192.168.1.20:10768", "192.168.1.20", 10768));
    assert(!http_exact_host("192.168.1.20", "192.168.1.20", 10768));
    assert(!http_exact_host("192.168.1.200:10768", "192.168.1.20", 10768));
    assert(!http_exact_host("192.168.1.2:10768", "192.168.1.20", 10768));
    assert(!http_exact_host("pear.local:10768", "192.168.1.20", 10768));
    assert(http_exact_origin("https://192.168.1.20:10768", "192.168.1.20", 10768));
    assert(!http_exact_origin("http://192.168.1.20:10768", "192.168.1.20", 10768));
    assert(!http_exact_origin("https://192.168.1.20:10769", "192.168.1.20", 10768));
    assert(!http_cross_site(NULL) && !http_cross_site("") && !http_cross_site("same-origin") &&
           !http_cross_site("none"));
    assert(http_cross_site("cross-site") && http_cross_site("same-site"));

    // Rate limits: a burst, then the refill rate, per address.
    struct http_limit table[HTTP_LIMIT_SLOTS] = {0};
    for (int i = 0; i < 5; i++)
        assert(http_limit_take(table, 1, 1000, 2, 5));
    assert(!http_limit_take(table, 1, 1000, 2, 5));
    assert(http_limit_take(table, 2, 1000, 2, 5)); // another peer has its own bucket
    assert(!http_limit_take(table, 1, 1400, 2, 5));
    assert(http_limit_take(table, 1, 1500, 2, 5)); // 2 per second refills one by 1.5 s
    assert(!http_limit_take(table, 1, 1500, 2, 5));
    assert(http_limit_take(table, 1, 60000, 2, 5)); // the bucket caps at the burst
    for (int i = 0; i < 4; i++)
        assert(http_limit_take(table, 1, 60000, 2, 5));
    assert(!http_limit_take(table, 1, 60000, 2, 5));
    // A flood of new addresses recycles the oldest slots rather than growing.
    for (uint32_t ip = 100; ip < 100 + 3 * HTTP_LIMIT_SLOTS; ip++)
        assert(http_limit_take(table, ip, 70000 + ip, 2, 5));

    assert(!strcmp(http_reason(429), "Too Many Requests") && !strcmp(http_reason(202), "Accepted"));
    puts("http: ok");
    return 0;
}
