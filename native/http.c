// SPDX-License-Identifier: GPL-3.0-only
// Strict request parsing for Pear's small HTTP servers. Anything unusual is
// refused rather than guessed, so a request means the same thing to Pear as
// to anything in front of it: one Content-Length, no chunked bodies, no
// folded headers, no bytes after the body.
#include "http.h"
#include <string.h>
#include <strings.h>

static bool tchar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c && strchr("!#$%&'*+-.^_`|~", c));
}

// Copies a header value once. A repeated security header is an attack, not
// a list: two Hosts or two Origins would let parts of a stack disagree.
static int store(char *dst, size_t cap, const char *v, size_t n, bool once) {
    if (once && (!n || *dst)) return HTTP_BAD;
    if (n >= cap) return HTTP_HEADERS_TOO_LARGE;
    memcpy(dst, v, n);
    dst[n] = 0;
    return 0;
}

static int header(struct http_request *out, const char *name, size_t nlen, const char *v,
                  size_t vlen, bool *have_len, bool *have_host) {
#define IS(s) (nlen == sizeof(s) - 1 && !strncasecmp(name, s, nlen))
    if (IS("Host")) {
        if (*have_host) return HTTP_BAD;
        *have_host = true;
        return store(out->host, sizeof out->host, v, vlen, true);
    }
    if (IS("Origin")) return store(out->origin, sizeof out->origin, v, vlen, true);
    if (IS("Sec-Fetch-Site")) return store(out->fetch_site, sizeof out->fetch_site, v, vlen, true);
    if (IS("Authorization")) return store(out->auth, sizeof out->auth, v, vlen, true);
    if (IS("apptoken")) return store(out->apptoken, sizeof out->apptoken, v, vlen, true);
    if (IS("X-Pear-Key")) return store(out->key, sizeof out->key, v, vlen, true);
    if (IS("Upgrade")) return store(out->upgrade, sizeof out->upgrade, v, vlen, true);
    if (IS("Sec-WebSocket-Key")) return store(out->ws_key, sizeof out->ws_key, v, vlen, true);
    if (IS("Transfer-Encoding")) return HTTP_UNSUPPORTED;
    if (IS("Content-Length")) {
        if (*have_len || !vlen || vlen > 9) return HTTP_BAD;
        *have_len = true;
        size_t n = 0;
        for (size_t i = 0; i < vlen; i++) {
            if (v[i] < '0' || v[i] > '9') return HTTP_BAD;
            n = n * 10 + (size_t)(v[i] - '0');
        }
        out->body_len = n;
    }
    return 0;
#undef IS
}

int http_parse(const char *buf, size_t len, size_t max_body, struct http_request *out) {
    memset(out, 0, sizeof *out);
    if (!buf) return HTTP_MORE;
    size_t scan = len < HTTP_HEADER_MAX ? len : HTTP_HEADER_MAX;
    const char *end = memmem(buf, scan, "\r\n\r\n", 4);
    if (!end) return len >= HTTP_HEADER_MAX ? HTTP_HEADERS_TOO_LARGE : HTTP_MORE;
    const size_t head = (size_t)(end - buf) + 4;
    const char *limit = buf + head;
    if (memchr(buf, 0, head)) return HTTP_BAD;

    // Request line: METHOD SP origin-form-target SP HTTP/1.x
    const char *eol = memmem(buf, head, "\r\n", 2);
    size_t m = 0;
    while (buf + m < eol && buf[m] >= 'A' && buf[m] <= 'Z')
        m++;
    if (!m || m >= sizeof out->method || buf[m] != ' ') return HTTP_BAD;
    memcpy(out->method, buf, m);
    const char *t = buf + m + 1, *sp = memchr(t, ' ', (size_t)(eol - t));
    if (!sp || *t != '/') return HTTP_BAD;
    size_t tlen = (size_t)(sp - t);
    for (size_t i = 0; i < tlen; i++)
        if ((unsigned char)t[i] <= 0x20 || (unsigned char)t[i] >= 0x7f) return HTTP_BAD;
    if (tlen >= sizeof out->target) return HTTP_URI_TOO_LONG;
    memcpy(out->target, t, tlen);
    const char *ver = sp + 1;
    size_t vlen = (size_t)(eol - ver);
    bool http11 = vlen == 8 && !memcmp(ver, "HTTP/1.1", 8);
    if (!http11 && !(vlen == 8 && !memcmp(ver, "HTTP/1.0", 8)))
        return vlen > 5 && !memcmp(ver, "HTTP/", 5) ? HTTP_UNSUPPORTED : HTTP_BAD;
    size_t plen = strcspn(out->target, "?");
    if (plen >= sizeof out->path) return HTTP_URI_TOO_LONG;
    memcpy(out->path, out->target, plen);
    while (plen > 1 && out->path[plen - 1] == '/')
        out->path[--plen] = 0;

    bool have_len = false, have_host = false;
    for (const char *p = eol + 2; p < limit;) {
        eol = memmem(p, (size_t)(limit - p), "\r\n", 2);
        if (eol == p) break;
        if (*p == ' ' || *p == '\t') return HTTP_BAD; // obsolete line folding
        const char *colon = p;
        while (colon < eol && tchar((unsigned char)*colon))
            colon++;
        if (colon == p || colon >= eol || *colon != ':') return HTTP_BAD;
        const char *v = colon + 1, *ve = eol;
        while (v < ve && (*v == ' ' || *v == '\t'))
            v++;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t'))
            ve--;
        for (const char *q = v; q < ve; q++) {
            unsigned char ch = (unsigned char)*q;
            if ((ch < 0x20 && ch != '\t') || ch == 0x7f) return HTTP_BAD;
        }
        int st = header(out, p, (size_t)(colon - p), v, (size_t)(ve - v), &have_len, &have_host);
        if (st) return st;
        p = eol + 2;
    }
    if (http11 && !have_host) return HTTP_BAD;
    if (out->body_len > max_body) return HTTP_TOO_LARGE;
    out->header_len = head;
    if (len < head + out->body_len) return HTTP_MORE;
    // One request per connection: trailing bytes would be a smuggled request.
    if (len > head + out->body_len) return HTTP_BAD;
    out->body = buf + head;
    return HTTP_READY;
}

static bool port_ok(const char *s, uint16_t port, bool required) {
    if (!*s) return !required;
    if (*s++ != ':') return false;
    unsigned v = 0;
    size_t n = 0;
    while (n < 5 && s[n] >= '0' && s[n] <= '9')
        v = v * 10 + (unsigned)(s[n++] - '0');
    return n && !s[n] && v == port;
}

static bool loopback_name(const char *h, uint16_t port, bool port_required) {
    static const char *const names[] = {"127.0.0.1", "localhost", "[::1]"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        size_t n = strlen(names[i]);
        if (!strncasecmp(h, names[i], n) && port_ok(h + n, port, port_required)) return true;
    }
    return false;
}

bool http_loopback_host(const char *host, uint16_t port) {
    return host && *host && loopback_name(host, port, false);
}

bool http_loopback_origin(const char *origin, uint16_t port) {
    return origin && !strncmp(origin, "http://", 7) && loopback_name(origin + 7, port, port != 80);
}

bool http_exact_host(const char *host, const char *ip, uint16_t port) {
    if (!host || !ip || !*ip) return false;
    size_t n = strlen(ip);
    return !strncmp(host, ip, n) && port_ok(host + n, port, true);
}

bool http_exact_origin(const char *origin, const char *ip, uint16_t port) {
    return origin && !strncmp(origin, "https://", 8) && http_exact_host(origin + 8, ip, port);
}

bool http_cross_site(const char *site) {
    return site && *site && strcmp(site, "same-origin") && strcmp(site, "none");
}

bool http_limit_take(struct http_limit table[HTTP_LIMIT_SLOTS], uint32_t addr, int64_t now_ms,
                     double per_second, double burst) {
    struct http_limit *slot = NULL;
    for (int i = 0; i < HTTP_LIMIT_SLOTS && !slot; i++)
        if (table[i].used && table[i].addr == addr) slot = &table[i];
    if (!slot) {
        slot = &table[0];
        for (int i = 0; i < HTTP_LIMIT_SLOTS; i++) {
            if (!table[i].used) {
                slot = &table[i];
                break;
            }
            if (table[i].last_ms < slot->last_ms) slot = &table[i];
        }
        *slot = (struct http_limit){.addr = addr, .used = true, .last_ms = now_ms, .tokens = burst};
    }
    if (now_ms > slot->last_ms) {
        slot->tokens += (double)(now_ms - slot->last_ms) * per_second / 1000.0;
        if (slot->tokens > burst) slot->tokens = burst;
    }
    slot->last_ms = now_ms;
    if (slot->tokens < 1.0) return false;
    slot->tokens -= 1.0;
    return true;
}

const char *http_reason(int status) {
    switch (status) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 421: return "Misdirected Request";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}
