// SPDX-License-Identifier: GPL-3.0-only
// The stdio bridge never hands the token to an arbitrary process occupying
// the loopback port. Both ends check the Unix peer before any data flows.
#include "mcp_bridge.h"
#include "rpc.h"
#include <openssl/crypto.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { RESPONSE_MAX = 65536, WAIT_SECONDS = 15 };

static bool write_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

static void emit(int out, const char *json, size_t n) {
    if (n && write_all(out, json, n)) write_all(out, "\n", 1);
}

// Answers with a JSON-RPC error, unless the message was a notification.
static void fail(int out, const char *line, size_t len, int code, const char *message) {
    json_t *req = json_loadb(line, len, 0, NULL);
    json_t *id = json_is_object(req) ? json_object_get(req, "id") : NULL;
    if (!json_is_object(req) || id) {
        json_t *err = json_pack("{s:s,s:O,s:{s:i,s:s}}", "jsonrpc", "2.0", "id", id ? id : json_null(),
                                "error", "code", code, "message", message);
        char *text = err ? json_dumps(err, JSON_COMPACT) : NULL;
        if (text) emit(out, text, strlen(text));
        free(text);
        json_decref(err);
    }
    json_decref(req);
}

socklen_t mcp_bridge_address(struct sockaddr_un *sa, uint16_t port) {
    *sa = (struct sockaddr_un){.sun_family = AF_UNIX};
    int n = snprintf(sa->sun_path + 1, sizeof sa->sun_path - 1, "pear-music.mcp.%u.%u",
                     (unsigned)geteuid(), port);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

bool mcp_bridge_peer(int fd) {
    struct ucred peer;
    socklen_t len = sizeof peer;
    return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) && len == sizeof peer &&
           peer.uid == geteuid();
}

int mcp_bridge_response(const char *buf, size_t len, const char **body, size_t *body_len) {
    *body = NULL;
    *body_len = 0;
    const char *end = buf ? memmem(buf, len, "\r\n\r\n", 4) : NULL;
    if (!end || len < 13 || memcmp(buf, "HTTP/1.1 ", 9) || buf[12] != ' ') return -1;
    int status = 0;
    for (int i = 9; i < 12; i++) {
        if (buf[i] < '0' || buf[i] > '9') return -1;
        status = status * 10 + buf[i] - '0';
    }
    *body = end + 4;
    *body_len = len - (size_t)(*body - buf);
    bool have_length = false;
    for (const char *p = buf; p < end;) {
        const char *eol = memmem(p, (size_t)(end + 2 - p), "\r\n", 2);
        if (!eol) break;
        if (eol - p > 15 && !strncasecmp(p, "Content-Length:", 15)) {
            const char *v = p + 15;
            while (v < eol && *v == ' ') v++;
            if (v == eol || have_length) return -1;
            size_t n = 0;
            for (; v < eol; ++v) {
                if (*v < '0' || *v > '9' || n > RESPONSE_MAX) return -1;
                n = 10 * n + (size_t)(*v - '0');
            }
            if (n != *body_len) return -1;
            have_length = true;
        }
        p = eol + 2;
    }
    return have_length ? status : -1;
}

// Posts one message. Returns the HTTP status, 0 if Pear could not be reached.
static int post(uint16_t port, const char *token, const char *line, size_t len, char *resp,
                size_t *resp_len) {
    *resp_len = 0;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    struct timeval tv = {.tv_sec = WAIT_SECONDS};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_un sa;
    socklen_t sl = mcp_bridge_address(&sa, port);
    if (connect(fd, (struct sockaddr *)&sa, sl) || !mcp_bridge_peer(fd)) {
        close(fd);
        return 0;
    }
    char head[512];
    int hn = snprintf(head, sizeof head,
                      "POST /api/v2/mcp HTTP/1.1\r\n"
                      "Host: 127.0.0.1:%u\r\n"
                      "Authorization: Bearer %s\r\n"
                      "Content-Type: application/json\r\n"
                      "Accept: application/json, text/event-stream\r\n"
                      "Content-Length: %zu\r\n"
                      "Connection: close\r\n\r\n",
                      port, token, len);
    bool sent = hn > 0 && (size_t)hn < sizeof head && write_all(fd, head, (size_t)hn) &&
                write_all(fd, line, len);
    OPENSSL_cleanse(head, sizeof head);
    size_t used = 0;
    while (sent && used < RESPONSE_MAX - 1) {
        ssize_t n = recv(fd, resp + used, RESPONSE_MAX - 1 - used, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    resp[used] = 0;
    *resp_len = used;
    const char *body;
    size_t blen;
    int status = sent ? mcp_bridge_response(resp, used, &body, &blen) : -1;
    if (status < 0) return -1;
    memmove(resp, body, blen);
    resp[blen] = 0;
    *resp_len = blen;
    return status;
}

static void handle_line(int out, const char *root, uint16_t port, char *line, size_t len) {
    while (len && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
        len--;
    if (!len) return;
    line[len] = 0;
    static char resp[RESPONSE_MAX];
    size_t n = 0;
    char token[RPC_TOKEN_MAX];
    // Discovery, ping and notifications never need the player.
    json_t *req = json_loadb(line, len, JSON_REJECT_DUPLICATES, NULL);
    const char *method = json_string_value(json_object_get(req, "method"));
    bool call = method && !strcmp(method, "tools/call") && json_object_get(req, "id");
    json_decref(req);
    int status = call && rpc_token_read(root, token) ? post(port, token, line, len, resp, &n) : 0;
    OPENSSL_cleanse(token, sizeof token);
    if (status == 0) {
        // Pear is closed or its API is off: answer from the same tables.
        int w = rpc_handle_mcp(NULL, line, len, resp, sizeof resp);
        if (w > 0) emit(out, resp, (size_t)w);
    } else if (status == 200) {
        json_t *obj = json_loadb(resp, n, JSON_REJECT_DUPLICATES, NULL);
        char *compact = json_is_object(obj) ? json_dumps(obj, JSON_COMPACT) : NULL;
        if (compact) emit(out, compact, strlen(compact));
        else fail(out, line, len, -32603, "Invalid reply from Pear");
        free(compact);
        json_decref(obj);
    } else if (status == 401) {
        fail(out, line, len, -32001, "Pear did not accept the token in its data folder (api-token)");
    } else if (status != 202 && status != 204) {
        fail(out, line, len, -32603, status == 429 ? "Pear is busy; try again in a moment"
                                                   : "Pear could not answer this request");
    }
}

int mcp_bridge_run(int in, int out, const char *root, uint16_t port) {
    static char line[MCP_LINE_MAX + 1];
    char chunk[4096];
    size_t used = 0;
    bool skipping = false;
    for (;;) {
        ssize_t n = read(in, chunk, sizeof chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; i++) {
            if (chunk[i] == '\n') {
                if (skipping) fail(out, "", 0, -32600, "Message too large");
                else handle_line(out, root, port, line, used);
                used = 0;
                skipping = false;
            } else if (!skipping && used < MCP_LINE_MAX) {
                line[used++] = chunk[i];
            } else {
                skipping = true;
            }
        }
    }
    if (skipping) fail(out, "", 0, -32600, "Message too large");
    else if (used) handle_line(out, root, port, line, used);
    return 0;
}

int mcp_bridge_main(void) {
    signal(SIGPIPE, SIG_IGN);
    const char *home = getenv("HOME"), *data = getenv("XDG_DATA_HOME");
    char root[PATH_MAX];
    int m = data && *data == '/' ? snprintf(root, sizeof root, "%s/pear-music", data)
          : home && *home == '/' ? snprintf(root, sizeof root, "%s/.local/share/pear-music", home)
                                 : -1;
    if (m <= 0 || m >= (int)sizeof root) {
        fprintf(stderr, "pear-native --mcp: set HOME or XDG_DATA_HOME\n");
        return 1;
    }
    return mcp_bridge_run(STDIN_FILENO, STDOUT_FILENO, root, RPC_DEFAULT_PORT);
}
