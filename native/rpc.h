// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_RPC_H
#define PEAR_RPC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct app;
struct rpc;
enum { RPC_START = 15200, RPC_END = 15349, RPC_DEFAULT_PORT = 10767 };

struct rpc *rpc_open(struct app *a, uint16_t port, const char *token);
bool rpc_event(struct rpc *r, uint64_t tag, int res, bool more);
void rpc_update(struct rpc *r);
void rpc_close(struct rpc *r);
bool rpc_running(const struct rpc *r);
uint16_t rpc_port(const struct rpc *r);
const char *rpc_status(const struct rpc *r);

// Pure helpers exported for unit tests.
bool rpc_ws_accept(const char *client_key, char out[32]);
bool rpc_token_ok(const char *expected, const char *provided);
int rpc_handle_http(struct app *a, const char *expected_token, const char *method,
                    const char *target, const char *auth_header, const char *apptoken_header,
                    const char *body, size_t body_len, char *resp, size_t resp_cap);
int rpc_handle_mcp(struct app *a, const char *body, size_t body_len, char *resp, size_t resp_cap);
#endif
