// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_RPC_H
#define PEAR_RPC_H
#include <jansson.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct app;
struct rpc;
enum {
    RPC_START = 15200,
    RPC_END = 15349,
    RPC_DEFAULT_PORT = 10767,
    RPC_SIO_MAX_SESSIONS = 8,
    RPC_SIO_QUEUE_MAX = 16
};

struct rpc_sio_session {
    bool active, connected;
    char sid[32];
    char ns_sid[32];
    int64_t created_ms, last_seen_ms;
    char out_q[RPC_SIO_QUEUE_MAX][2048];
    int out_head, out_count;
};

struct rpc_link_state {
    uint16_t port;
    bool public_api_enabled;
    bool token_required;
    char token[128];
    char ticket[65];
    int64_t ticket_expires_ms;
    struct rpc_sio_session sio[RPC_SIO_MAX_SESSIONS];
};

struct rpc *rpc_open(struct app *a, uint16_t port, const char *token);
bool rpc_event(struct rpc *r, uint64_t tag, int res, bool more);
void rpc_update(struct rpc *r);
void rpc_close(struct rpc *r);
bool rpc_running(const struct rpc *r);
uint16_t rpc_port(const struct rpc *r);
const char *rpc_status(const struct rpc *r);

// Pure helpers exported for unit tests.
void rpc_link_init(struct rpc_link_state *st, uint16_t port, const char *token);
bool rpc_ws_accept(const char *client_key, char out[32]);
bool rpc_token_ok(const char *expected, const char *provided);
int rpc_format_sio_event(const char *type, json_t *data, char *out, size_t cap);
void rpc_sio_enqueue_all(struct rpc_link_state *st, const char *packet);
int rpc_handle_sio_ws_frame(struct rpc_link_state *st, bool *sio_connected,
                            const char *auth_header, const char *apptoken_header,
                            const char *target, const char *frame, size_t len,
                            char *reply, size_t reply_cap);
int rpc_handle_http_state(struct app *a, struct rpc_link_state *st, const char *method,
                          const char *target, const char *auth_header, const char *apptoken_header,
                          const char *body, size_t body_len, char *resp, size_t resp_cap,
                          const char **ctype_out);
int rpc_handle_http(struct app *a, const char *expected_token, const char *method,
                    const char *target, const char *auth_header, const char *apptoken_header,
                    const char *body, size_t body_len, char *resp, size_t resp_cap);
int rpc_handle_mcp(struct app *a, const char *body, size_t body_len, char *resp, size_t resp_cap);
#endif
