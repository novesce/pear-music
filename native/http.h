// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_HTTP_H
#define PEAR_HTTP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A small, strict HTTP/1.1 request reader shared by the loopback control API
// and the LAN phone pages. One request per connection, no chunked bodies.
enum {
    HTTP_HEADER_MAX = 8192,
    HTTP_LIMIT_SLOTS = 16,
    HTTP_MORE = 0,  // the request is not complete yet
    HTTP_READY = 1, // one whole request is in the buffer
    HTTP_BAD = 400,
    HTTP_TOO_LARGE = 413,
    HTTP_URI_TOO_LONG = 414,
    HTTP_HEADERS_TOO_LARGE = 431,
    HTTP_UNSUPPORTED = 501
};

struct http_request {
    char method[8], target[512], path[256];
    char host[128], origin[128], fetch_site[24];
    char auth[256], apptoken[256], key[72]; // key: X-Pear-Key
    char upgrade[24], ws_key[64];
    size_t header_len, body_len;
    const char *body; // points into the parsed buffer
};

// Returns HTTP_MORE, HTTP_READY or the status code to answer with.
int http_parse(const char *buf, size_t len, size_t max_body, struct http_request *out);

// Host and Origin checks that stop DNS rebinding and cross-site requests.
bool http_loopback_host(const char *host, uint16_t port);   // 127.0.0.1, localhost, [::1]
bool http_loopback_origin(const char *origin, uint16_t port);
bool http_exact_host(const char *host, const char *ip, uint16_t port);
bool http_exact_origin(const char *origin, const char *ip, uint16_t port);
bool http_cross_site(const char *fetch_site); // Sec-Fetch-Site other than same-origin/none

// Token bucket per peer address. The table forgets the least recent peer.
struct http_limit {
    uint32_t addr;
    bool used;
    int64_t last_ms;
    double tokens;
};
bool http_limit_take(struct http_limit table[HTTP_LIMIT_SLOTS], uint32_t addr, int64_t now_ms,
                     double per_second, double burst);

const char *http_reason(int status);
#endif
