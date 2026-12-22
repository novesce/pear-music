// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_REMOTE_H
#define PEAR_REMOTE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The phone remote and the read-only now listening page on the LAN. rpc.c
// owns the socket; this module decides what each request may do.
struct app;
struct choice;
struct http_request;
enum {
    REMOTE_PORT = 10768,
    REMOTE_PHONES = 4,       // paired phones at a time
    REMOTE_TRIES = 5,        // wrong codes allowed per minute
    REMOTE_CODE_TRIES = 20,  // wrong codes before the code changes
    REMOTE_CODE_MS = 5 * 60 * 1000,
    REMOTE_IDLE_MS = 30 * 60 * 1000,
    REMOTE_BODY_MAX = 1024
};
struct remote_phone {
    char key[65];
    uint32_t addr;
    int64_t last_ms;
    bool used;
};
struct remote {
    bool control, listening; // phone remote, now listening page
    char ip[16], origin[32];  // the bound address, for Host and Origin checks
    uint16_t port;
    char fingerprint[65];       // SHA-256 of the temporary TLS certificate
    char code[8];             // 6 digits shown in Pear
    int failures, window_failures;
    int64_t window_ms, expires_ms;
    struct remote_phone phones[REMOTE_PHONES];
    char notice[64];          // a message for Pear's status line
    unsigned revision;        // changes when Pear's panel should redraw
};
struct remote_response {
    int status;
    const char *ctype, *headers, *body;
    size_t len;
};

// State (pure, tested without sockets).
void remote_reset(struct remote *, const char *ip, uint16_t port);
bool remote_new_code(struct remote *, int64_t now_ms);
void remote_expire(struct remote *, int64_t now_ms);
// 200 with a new session key, 403 wrong code, 409 too many phones, 429 locked.
int remote_pair(struct remote *, const char *code, uint32_t addr, int64_t now_ms, char key[65]);
bool remote_key_ok(struct remote *, const char *key, uint32_t peer, int64_t now_ms);
int remote_phone_count(const struct remote *);
void remote_forget(struct remote *);
void remote_art_url(const char *art, char *out, size_t cap);

// Answers one LAN request. out->body is a static page or points into buf.
void remote_handle(struct app *, struct remote *, const struct http_request *,
                   uint32_t peer, int64_t now_ms, char *buf, size_t cap, struct remote_response *out);

// Pear's side.
bool remote_start(struct app *, const char *address, bool control, bool listening);
void remote_set(struct app *, bool control, bool listening);
void remote_changed(struct app *); // after a LAN request changed the state
void remote_menu(struct app *, int sheet);
void remote_choose(struct app *, const struct choice *, int index);
void remote_snapshot(struct app *); // a filled panel for --snapshot, no sockets
#endif
