// SPDX-License-Identifier: GPL-3.0-only
// Loopback-only (127.0.0.1:10767) Cider-compatible REST v1/v2, RFC 6455
// WebSocket (/ws), Engine.IO v4 / Socket.IO v4 (/socket.io/), Public API
// link/rotation, OAuth discovery (.well-known), plugin/theme management, and
// MCP JSON-RPC 2.0 (/api/v2/mcp) server on io_uring.
#include "rpc.h"
#include "app.h"
#include "cider.h"
#include "controls.h"
#include "deeplink.h"
#include "theme.h"
#include <arpa/inet.h>
#include <errno.h>
#include <jansson.h>
#include <netinet/in.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

enum {
    RPC_MAX_CLIENTS = 8,
    RPC_RX_CAP = 16384,
    RPC_TX_CAP = 32768,
    RPC_ACCEPT_TAG = RPC_START,
    RPC_CLIENT_BASE = RPC_START + 1, // 4 tags per client (recv, send, spare, spare)
    RPC_STRIDE = 4,
    RPC_MAX_TAG = RPC_CLIENT_BASE + RPC_MAX_CLIENTS * RPC_STRIDE
};

struct rpc_client {
    int fd;
    bool ws, sio, sio_connected, sending;
    char auth[256], apptoken[256], target[512];
    char rx[RPC_RX_CAP];
    size_t rx_used;
    unsigned char tx[RPC_TX_CAP];
    size_t tx_used;
};

struct rpc {
    struct app *a;
    int listen_fd;
    struct rpc_link_state link;
    struct rpc_client clients[RPC_MAX_CLIENTS];
    bool last_playing;
    char last_id[25], last_name[240];
    int last_pos_sec, last_queue_n;
    double last_vol;
};

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool random_hex(size_t nbytes, char *out, size_t cap) {
    if (!out || cap < nbytes * 2 + 1 || nbytes > 64) return false;
    unsigned char raw[64];
    if (RAND_bytes(raw, (int)nbytes) != 1) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; i++) {
        out[i * 2] = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0x0f];
    }
    out[nbytes * 2] = 0;
    return true;
}

void rpc_link_init(struct rpc_link_state *st, uint16_t port, const char *token) {
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->port = port ? port : RPC_DEFAULT_PORT;
    st->public_api_enabled = true;
    if (token && *token) {
        COPY(st->token, token);
        st->token_required = true;
    }
}

bool rpc_ws_accept(const char *client_key, char out[32]) {
    if (!client_key || !*client_key || strlen(client_key) > 128) return false;
    static const char magic[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char combined[192];
    int n = snprintf(combined, sizeof combined, "%s%s", client_key, magic);
    if (n <= 0 || (size_t)n >= sizeof combined) return false;
    unsigned char digest[20];
    unsigned dlen = 0;
    if (!EVP_Digest(combined, (size_t)n, digest, &dlen, EVP_sha1(), NULL) || dlen != 20)
        return false;
    EVP_EncodeBlock((unsigned char *)out, digest, 20);
    return true;
}

bool rpc_token_ok(const char *expected, const char *provided) {
    if (!expected || !*expected) return true;
    if (!provided || !*provided) return false;
    size_t elen = strlen(expected), plen = strlen(provided);
    if (elen != plen) return false;
    return CRYPTO_memcmp(expected, provided, elen) == 0;
}

static bool extract_query_param(const char *target, const char *name, char *out, size_t cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!target || !name) return false;
    const char *q = strchr(target, '?');
    if (!q) return false;
    q++;
    size_t nlen = strlen(name);
    while (*q) {
        const char *amp = strchr(q, '&');
        size_t len = amp ? (size_t)(amp - q) : strlen(q);
        if (len > nlen + 1 && !strncmp(q, name, nlen) && q[nlen] == '=') {
            size_t vlen = len - nlen - 1;
            if (vlen >= cap) return false;
            memcpy(out, q + nlen + 1, vlen);
            out[vlen] = 0;
            return true;
        }
        if (!amp) break;
        q = amp + 1;
    }
    return false;
}

static void strip_query(const char *target, char path[256]) {
    const char *q = strchr(target, '?');
    size_t len = q ? (size_t)(q - target) : strlen(target);
    if (len >= 256) len = 255;
    memcpy(path, target, len);
    path[len] = 0;
    while (len > 1 && path[len - 1] == '/') path[--len] = 0;
}

static bool check_auth_state(const struct rpc_link_state *st, const char *target,
                             const char *auth, const char *apptoken, const char *extra_token) {
    if (!st || !st->token_required || !st->token[0]) return true;
    if (extra_token && *extra_token && rpc_token_ok(st->token, extra_token)) return true;
    if (apptoken && *apptoken && rpc_token_ok(st->token, apptoken)) return true;
    if (auth && !strncasecmp(auth, "Bearer ", 7) && rpc_token_ok(st->token, auth + 7)) return true;
    char qtok[128];
    if (extract_query_param(target, "token", qtok, sizeof qtok) && rpc_token_ok(st->token, qtok))
        return true;
    return false;
}

static json_t *now_playing_json(const struct app *a) {
    json_t *info = json_object();
    if (a && a->have_song) {
        json_object_set_new(info, "name", json_string(a->current.name));
        json_object_set_new(info, "artistName", json_string(a->current.artist));
        json_object_set_new(info, "albumName", json_string(a->current.album));
        json_object_set_new(info, "id", json_string(a->current.id));
        json_object_set_new(info, "durationInMillis", json_integer((json_int_t)(a->duration * 1000.0)));
        json_object_set_new(info, "currentPlaybackTime", json_real(a->position));
        json_object_set_new(info, "currentPlaybackTimeRemaining",
                            json_real(a->duration > a->position ? a->duration - a->position : 0));
        json_object_set_new(info, "artwork", json_pack("{s:s}", "url", a->current.art));
        json_object_set_new(info, "playParams", json_pack("{s:s}", "id", a->current.id));
        json_object_set_new(info, "isPlaying", json_boolean(a->playing));
        json_object_set_new(info, "volume", json_real(a->volume));
        json_object_set_new(info, "shuffleMode", json_integer(a->shuffle ? 1 : 0));
        json_object_set_new(info, "repeatMode", json_integer((int)a->repeat));
    }
    return json_pack("{s:s,s:o}", "status", "ok", "info", a && a->have_song ? info : (json_decref(info), json_null()));
}

static json_t *queue_json(const struct app *a) {
    json_t *arr = json_array();
    if (a) {
        const struct list *q = &a->tabs[QUEUE];
        for (int i = 0; i < q->n; i++) {
            json_array_append_new(arr, json_pack("{s:s,s:s,s:s,s:s,s:i,s:b}",
                                                 "id", q->songs[i].id,
                                                 "name", q->songs[i].name,
                                                 "artistName", q->songs[i].artist,
                                                 "albumName", q->songs[i].album,
                                                 "duration", q->songs[i].duration,
                                                 "current", i == a->queue_index));
        }
    }
    return arr;
}

static int dump_json(json_t *obj, char *resp, size_t cap) {
    if (!obj) return snprintf(resp, cap, "{\"error\":\"oom\"}");
    size_t n = json_dumpb(obj, resp, cap > 0 ? cap - 1 : 0, JSON_COMPACT);
    json_decref(obj);
    if (n >= cap) n = cap > 0 ? cap - 1 : 0;
    if (cap > 0) resp[n] = 0;
    return (int)n;
}

int rpc_format_sio_event(const char *type, json_t *data, char *out, size_t cap) {
    if (!type || !out || cap < 8) {
        json_decref(data);
        return 0;
    }
    json_t *payload = json_pack("[s,{s:s,s:o}]", "API:Playback",
                                "type", type,
                                "data", data ? data : json_null());
    if (!payload) return 0;
    out[0] = '4';
    out[1] = '2';
    size_t n = json_dumpb(payload, out + 2, cap - 3, JSON_COMPACT);
    json_decref(payload);
    if (n >= cap - 3) n = cap - 3;
    out[2 + n] = 0;
    return (int)(2 + n);
}

static void sio_enqueue(struct rpc_sio_session *sess, const char *pkt) {
    if (!sess || !sess->active || !pkt || !*pkt) return;
    if (strlen(pkt) >= sizeof sess->out_q[0]) return;
    if (sess->out_count >= RPC_SIO_QUEUE_MAX) {
        sess->out_head = (sess->out_head + 1) % RPC_SIO_QUEUE_MAX;
        sess->out_count--;
    }
    int idx = (sess->out_head + sess->out_count) % RPC_SIO_QUEUE_MAX;
    COPY(sess->out_q[idx], pkt);
    sess->out_count++;
}

void rpc_sio_enqueue_all(struct rpc_link_state *st, const char *packet) {
    if (!st || !packet || !*packet) return;
    for (int i = 0; i < RPC_SIO_MAX_SESSIONS; i++)
        if (st->sio[i].active && st->sio[i].connected)
            sio_enqueue(&st->sio[i], packet);
}

static struct rpc_sio_session *sio_find(struct rpc_link_state *st, const char *sid) {
    if (!st || !sid || !*sid) return NULL;
    for (int i = 0; i < RPC_SIO_MAX_SESSIONS; i++)
        if (st->sio[i].active && !strcmp(st->sio[i].sid, sid))
            return &st->sio[i];
    return NULL;
}

static struct rpc_sio_session *sio_create(struct rpc_link_state *st) {
    if (!st) return NULL;
    int64_t now = now_ms();
    int pick = -1;
    int64_t oldest = INT64_MAX;
    for (int i = 0; i < RPC_SIO_MAX_SESSIONS; i++) {
        if (!st->sio[i].active) {
            pick = i;
            break;
        }
        if (st->sio[i].last_seen_ms < oldest) {
            oldest = st->sio[i].last_seen_ms;
            pick = i;
        }
    }
    if (pick < 0) return NULL;
    struct rpc_sio_session *s = &st->sio[pick];
    memset(s, 0, sizeof *s);
    if (!random_hex(10, s->sid, sizeof s->sid)) return NULL;
    s->active = true;
    s->created_ms = s->last_seen_ms = now;
    return s;
}

static int sio_format_handshake(const char *sid, bool allow_upgrade, char *out, size_t cap) {
    return snprintf(out, cap,
                    "0{\"sid\":\"%s\",\"upgrades\":[%s],\"pingInterval\":25000,"
                    "\"pingTimeout\":20000,\"maxPayload\":1000000}",
                    sid, allow_upgrade ? "\"websocket\"" : "");
}

static void sio_extract_connect_token(const char *pkt, size_t len, char out[128]) {
    out[0] = 0;
    if (len <= 2 || pkt[2] != '{') return;
    json_t *obj = json_loadb(pkt + 2, len - 2, JSON_REJECT_DUPLICATES, NULL);
    if (json_is_object(obj)) {
        const char *tok = json_string_value(json_object_get(obj, "token"));
        if (!tok) tok = json_string_value(json_object_get(obj, "apptoken"));
        if (tok && *tok) copy_text(out, 128, tok);
    }
    json_decref(obj);
}

int rpc_handle_sio_ws_frame(struct rpc_link_state *st, bool *sio_connected,
                            const char *auth_header, const char *apptoken_header,
                            const char *target, const char *frame, size_t len,
                            char *reply, size_t reply_cap) {
    if (reply && reply_cap) reply[0] = 0;
    if (!frame || !len || !reply || !reply_cap) return 0;
    if (len == 1 && frame[0] == '2')
        return snprintf(reply, reply_cap, "3");
    if (len == 6 && !memcmp(frame, "2probe", 6))
        return snprintf(reply, reply_cap, "3probe");
    if (len == 1 && frame[0] == '5')
        return 0; // Engine.IO upgrade complete
    if (len == 1 && frame[0] == '1') {
        if (sio_connected) *sio_connected = false;
        return -1; // close
    }
    if (len >= 2 && frame[0] == '4' && frame[1] == '0') {
        char tok[128];
        sio_extract_connect_token(frame, len, tok);
        if (!check_auth_state(st, target, auth_header, apptoken_header, tok)) {
            if (sio_connected) *sio_connected = false;
            return snprintf(reply, reply_cap, "44{\"message\":\"unauthorized\"}");
        }
        char nsid[32] = {0};
        if (!random_hex(10, nsid, sizeof nsid)) COPY(nsid, "00000000000000000000");
        if (sio_connected) *sio_connected = true;
        return snprintf(reply, reply_cap, "40{\"sid\":\"%s\"}", nsid);
    }
    if (len >= 2 && frame[0] == '4' && frame[1] == '1') {
        if (sio_connected) *sio_connected = false;
        return 0;
    }
    return 0;
}

static int handle_sio_polling(struct rpc_link_state *st, const char *method,
                              const char *target, const char *auth_header,
                              const char *apptoken_header, const char *body,
                              size_t body_len, char *resp, size_t resp_cap,
                              const char **ctype_out) {
    char eio[16], sid[48];
    if (extract_query_param(target, "EIO", eio, sizeof eio) && strcmp(eio, "4")) {
        if (ctype_out) *ctype_out = "application/json";
        snprintf(resp, resp_cap, "{\"code\":5,\"message\":\"Unsupported protocol version\"}");
        return 400;
    }
    bool has_sid = extract_query_param(target, "sid", sid, sizeof sid);
    if (!strcmp(method, "GET")) {
        if (ctype_out) *ctype_out = "text/plain; charset=UTF-8";
        if (!has_sid) {
            struct rpc_sio_session *s = sio_create(st);
            if (!s) {
                snprintf(resp, resp_cap, "{\"code\":3,\"message\":\"Session full\"}");
                return 503;
            }
            sio_format_handshake(s->sid, true, resp, resp_cap);
            return 200;
        }
        struct rpc_sio_session *s = sio_find(st, sid);
        if (!s) {
            if (ctype_out) *ctype_out = "application/json";
            snprintf(resp, resp_cap, "{\"code\":1,\"message\":\"Session ID unknown\"}");
            return 400;
        }
        s->last_seen_ms = now_ms();
        if (s->out_count == 0) {
            snprintf(resp, resp_cap, "6"); // Engine.IO v4 noop
            return 200;
        }
        size_t pos = 0;
        while (s->out_count > 0) {
            const char *pkt = s->out_q[s->out_head];
            size_t plen = strlen(pkt);
            if (pos + plen + 2 >= resp_cap) break;
            if (pos > 0) resp[pos++] = '\x1e';
            memcpy(resp + pos, pkt, plen);
            pos += plen;
            s->out_head = (s->out_head + 1) % RPC_SIO_QUEUE_MAX;
            s->out_count--;
        }
        resp[pos] = 0;
        return 200;
    }
    if (!strcmp(method, "POST")) {
        if (!has_sid) {
            if (ctype_out) *ctype_out = "application/json";
            snprintf(resp, resp_cap, "{\"code\":1,\"message\":\"Session ID unknown\"}");
            return 400;
        }
        struct rpc_sio_session *s = sio_find(st, sid);
        if (!s) {
            if (ctype_out) *ctype_out = "application/json";
            snprintf(resp, resp_cap, "{\"code\":1,\"message\":\"Session ID unknown\"}");
            return 400;
        }
        s->last_seen_ms = now_ms();
        size_t off = 0;
        while (off < body_len) {
            const char *sep = memchr(body + off, '\x1e', body_len - off);
            size_t plen = sep ? (size_t)(sep - (body + off)) : (body_len - off);
            const char *pkt = body + off;
            if (plen > 0) {
                char rbuf[256];
                int rn = rpc_handle_sio_ws_frame(st, &s->connected, auth_header, apptoken_header,
                                                 target, pkt, plen, rbuf, sizeof rbuf);
                if (rn < 0) {
                    s->active = false;
                    break;
                }
                if (rn > 0) {
                    if (!strncmp(rbuf, "40{", 3)) {
                        json_t *o = json_loadb(rbuf + 2, (size_t)rn - 2, 0, NULL);
                        const char *ns = json_string_value(json_object_get(o, "sid"));
                        if (ns) COPY(s->ns_sid, ns);
                        json_decref(o);
                    }
                    sio_enqueue(s, rbuf);
                }
            }
            if (!sep) break;
            off += plen + 1;
        }
        if (ctype_out) *ctype_out = "text/html; charset=UTF-8";
        snprintf(resp, resp_cap, "ok");
        return 200;
    }
    if (ctype_out) *ctype_out = "application/json";
    snprintf(resp, resp_cap, "{\"error\":\"method_not_allowed\"}");
    return 405;
}

static int mcp_tool_result(json_t *id, json_t *payload, bool is_error, char *resp, size_t cap) {
    char text[8192];
    size_t n = json_dumpb(payload, text, sizeof text - 1, JSON_COMPACT);
    json_decref(payload);
    if (n >= sizeof text) n = sizeof text - 1;
    text[n] = 0;
    json_t *res = json_pack("{s:s,s:O,s:{s:[{s:s,s:s}],s:b}}",
                            "jsonrpc", "2.0",
                            "id", id ? id : json_null(),
                            "result",
                            "content", "type", "text", "text", text,
                            "isError", is_error);
    return dump_json(res, resp, cap);
}

int rpc_handle_mcp(struct app *a, const char *body, size_t body_len, char *resp, size_t resp_cap) {
    json_t *req = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
    if (!json_is_object(req)) {
        json_decref(req);
        return snprintf(resp, resp_cap,
                        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"Parse error\"}}");
    }
    json_t *id = json_object_get(req, "id");
    const char *method = json_string_value(json_object_get(req, "method"));
    json_t *params = json_object_get(req, "params");
    int out = 0;

    if (!method) {
        out = dump_json(json_pack("{s:s,s:O,s:{s:i,s:s}}", "jsonrpc", "2.0", "id",
                                  id ? id : json_null(), "error", "code", -32600, "message", "Invalid Request"),
                        resp, resp_cap);
    } else if (!strcmp(method, "initialize")) {
        out = dump_json(json_pack("{s:s,s:O,s:{s:s,s:{s:s,s:s},s:{s:{}}}}",
                                  "jsonrpc", "2.0",
                                  "id", id ? id : json_null(),
                                  "result",
                                  "protocolVersion", "2024-11-05",
                                  "serverInfo", "name", "pear-music", "version", "1.0",
                                  "capabilities", "tools"),
                        resp, resp_cap);
    } else if (!strcmp(method, "notifications/initialized")) {
        resp[0] = 0;
        out = 0;
    } else if (!strcmp(method, "tools/list")) {
        json_t *tools = json_pack(
            "[{s:s,s:s,s:{s:s,s:{}}},"
            "{s:s,s:s,s:{s:s,s:{s:{s:s,s:s}}}},"
            "{s:s,s:s,s:{s:s,s:{s:{s:s}}}},"
            "{s:s,s:s,s:{s:s,s:{s:{s:s}}}},"
            "{s:s,s:s,s:{s:s,s:{s:{s:s}}}},"
            "{s:s,s:s,s:{s:s,s:{}}}]",
            "name", "now_playing", "description", "Get current track and playback state",
            "inputSchema", "type", "object", "properties",
            "name", "playback_control", "description", "Control playback: play, pause, playpause, stop, next, previous, toggle_shuffle, toggle_repeat",
            "inputSchema", "type", "object", "properties", "action", "type", "string", "description", "Playback action",
            "name", "seek", "description", "Seek to position in seconds",
            "inputSchema", "type", "object", "properties", "seconds", "type", "number",
            "name", "set_volume", "description", "Set volume between 0.0 and 1.0",
            "inputSchema", "type", "object", "properties", "volume", "type", "number",
            "name", "search", "description", "Search catalog in Pear Music",
            "inputSchema", "type", "object", "properties", "query", "type", "string",
            "name", "queue_list", "description", "List queued tracks",
            "inputSchema", "type", "object", "properties");
        out = dump_json(json_pack("{s:s,s:O,s:{s:o}}", "jsonrpc", "2.0", "id",
                                  id ? id : json_null(), "result", "tools", tools),
                        resp, resp_cap);
    } else if (!strcmp(method, "tools/call")) {
        const char *name = json_string_value(json_object_get(params, "name"));
        json_t *args = json_object_get(params, "arguments");
        if (!name) {
            out = mcp_tool_result(id, json_pack("{s:s}", "error", "missing tool name"), true, resp, resp_cap);
        } else if (!strcmp(name, "now_playing")) {
            out = mcp_tool_result(id, now_playing_json(a), false, resp, resp_cap);
        } else if (!strcmp(name, "queue_list")) {
            out = mcp_tool_result(id, json_pack("{s:o}", "queue", queue_json(a)), false, resp, resp_cap);
        } else if (!strcmp(name, "playback_control")) {
            const char *act = json_string_value(json_object_get(args, "action"));
            bool ok = true;
            if (!act) ok = false;
            else if (!strcmp(act, "play")) { if (!a->playing) player_action(a, PLAY, 0); }
            else if (!strcmp(act, "pause")) { if (a->playing) player_action(a, PLAY, 0); }
            else if (!strcmp(act, "playpause")) player_action(a, PLAY, 0);
            else if (!strcmp(act, "stop")) player_action(a, STOP, 0);
            else if (!strcmp(act, "next")) player_action(a, NEXT, 0);
            else if (!strcmp(act, "previous")) player_action(a, PREV, 0);
            else if (!strcmp(act, "toggle_shuffle")) player_action(a, SHUFFLE, 0);
            else if (!strcmp(act, "toggle_repeat")) player_action(a, REPEAT, 0);
            else ok = false;
            out = mcp_tool_result(id, json_pack("{s:b,s:s}", "ok", ok, "action", act ? act : ""), !ok, resp, resp_cap);
        } else if (!strcmp(name, "seek")) {
            json_t *sv = json_object_get(args, "seconds");
            if (json_is_number(sv) && a->duration > 0) {
                double s = json_number_value(sv);
                if (s < 0) s = 0;
                if (s > a->duration) s = a->duration;
                player_action(a, SEEK, s / a->duration);
                out = mcp_tool_result(id, json_pack("{s:b,s:f}", "ok", true, "position", s), false, resp, resp_cap);
            } else {
                out = mcp_tool_result(id, json_pack("{s:s}", "error", "invalid seek"), true, resp, resp_cap);
            }
        } else if (!strcmp(name, "set_volume")) {
            json_t *vv = json_object_get(args, "volume");
            if (json_is_number(vv)) {
                double v = json_number_value(vv);
                if (v < 0) v = 0;
                if (v > 1) v = 1;
                player_action(a, VOLUME, v);
                out = mcp_tool_result(id, json_pack("{s:b,s:f}", "ok", true, "volume", v), false, resp, resp_cap);
            } else {
                out = mcp_tool_result(id, json_pack("{s:s}", "error", "invalid volume"), true, resp, resp_cap);
            }
        } else if (!strcmp(name, "search")) {
            const char *q = json_string_value(json_object_get(args, "query"));
            if (q && *q) {
                COPY(a->query, q);
                a->page = SEARCH;
                a->dirty = true;
                player_action(a, FIND, 0);
                out = mcp_tool_result(id, json_pack("{s:b,s:s}", "ok", true, "query", q), false, resp, resp_cap);
            } else {
                out = mcp_tool_result(id, json_pack("{s:s}", "error", "empty query"), true, resp, resp_cap);
            }
        } else {
            out = dump_json(json_pack("{s:s,s:O,s:{s:i,s:s}}", "jsonrpc", "2.0", "id",
                                      id ? id : json_null(), "error", "code", -32601, "message", "Unknown tool"),
                            resp, resp_cap);
        }
    } else {
        out = dump_json(json_pack("{s:s,s:O,s:{s:i,s:s}}", "jsonrpc", "2.0", "id",
                                  id ? id : json_null(), "error", "code", -32601, "message", "Method not found"),
                        resp, resp_cap);
    }
    json_decref(req);
    return out;
}

static json_t *plugins_list_json(const struct app *a) {
    json_t *arr = json_array();
    int active = cider_active_slot(a);
    for (int i = 0; i < CIDER_MAX_SLOTS; i++) {
        const struct cider_view *v = cider_slot_view(a, i);
        if (!v) continue;
        json_array_append_new(arr, json_pack("{s:s,s:s,s:s,s:b,s:b,s:i,s:b}",
                                             "identifier", v->id,
                                             "name", v->name,
                                             "version", v->version,
                                             "running", v->running,
                                             "ready", v->ready,
                                             "slot", i,
                                             "active", i == active));
    }
    return arr;
}

static int handle_oauth_discovery(const struct rpc_link_state *st, const char *path,
                                  char *resp, size_t resp_cap) {
    uint16_t port = st && st->port ? st->port : RPC_DEFAULT_PORT;
    char issuer[64], mcp[96], authz[96], tok[96], reg[96];
    snprintf(issuer, sizeof issuer, "http://127.0.0.1:%u", port);
    snprintf(mcp, sizeof mcp, "http://127.0.0.1:%u/api/v2/mcp", port);
    snprintf(authz, sizeof authz, "http://127.0.0.1:%u/api/v2/oauth/authorize", port);
    snprintf(tok, sizeof tok, "http://127.0.0.1:%u/api/v2/oauth/token", port);
    snprintf(reg, sizeof reg, "http://127.0.0.1:%u/api/v1/link/ticket", port);

    if (!strcmp(path, "/.well-known/oauth-protected-resource") ||
        !strcmp(path, "/.well-known/oauth-protected-resource/api/v2/mcp")) {
        dump_json(json_pack("{s:s,s:[s],s:[s],s:[s,s,s]}",
                            "resource", mcp,
                            "authorization_servers", issuer,
                            "bearer_methods_supported", "header",
                            "scopes_supported", "playback:read", "playback:control", "mcp"),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/.well-known/oauth-authorization-server")) {
        dump_json(json_pack("{s:s,s:s,s:s,s:s,s:s,s:[s],s:[s],s:[s]}",
                            "issuer", issuer,
                            "authorization_endpoint", authz,
                            "token_endpoint", tok,
                            "registration_endpoint", reg,
                            "resource", mcp,
                            "response_types_supported", "code",
                            "grant_types_supported", "authorization_code",
                            "code_challenge_methods_supported", "S256"),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/.well-known/openid-configuration")) {
        dump_json(json_pack("{s:s,s:s,s:s,s:s,s:s,s:[s],s:[s],s:[s],s:[s]}",
                            "issuer", issuer,
                            "authorization_endpoint", authz,
                            "token_endpoint", tok,
                            "registration_endpoint", reg,
                            "mcp_endpoint", mcp,
                            "response_types_supported", "code",
                            "subject_types_supported", "public",
                            "id_token_signing_alg_values_supported", "RS256",
                            "code_challenge_methods_supported", "S256"),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/api/v2/oauth/metadata")) {
        dump_json(json_pack("{s:s,s:s,s:s,s:s,s:s,s:[s]}",
                            "issuer", issuer,
                            "resource", mcp,
                            "mcp_endpoint", mcp,
                            "authorization_endpoint", authz,
                            "token_endpoint", tok,
                            "bearer_methods_supported", "header"),
                  resp, resp_cap);
        return 200;
    }
    return 0;
}

static void token_preview(const char *tok, char out[16]) {
    out[0] = 0;
    if (!tok || !*tok) return;
    size_t n = strlen(tok);
    if (n <= 4) snprintf(out, 16, "****");
    else snprintf(out, 16, "%.4s...", tok);
}

int rpc_handle_http_state(struct app *a, struct rpc_link_state *st, const char *method,
                          const char *target, const char *auth_header, const char *apptoken_header,
                          const char *body, size_t body_len, char *resp, size_t resp_cap,
                          const char **ctype_out) {
    if (ctype_out) *ctype_out = "application/json";
    if (resp && resp_cap) resp[0] = 0;
    if (!strcmp(method, "OPTIONS")) return 204;

    char path[256];
    strip_query(target, path);

    if (!strcmp(path, "/socket.io")) {
        return handle_sio_polling(st, method, target, auth_header, apptoken_header,
                                  body, body_len, resp, resp_cap, ctype_out);
    }

    if (!strcmp(path, "/healthcheck")) {
        snprintf(resp, resp_cap, "{\"ok\":true}");
        return 200;
    }
    if (!strcmp(path, "/_/config/info")) {
        struct utsname u;
        const char *rel = uname(&u) == 0 ? u.release : "linux";
        dump_json(json_pack("{s:s,s:s,s:s}", "os", "linux", "os_version", rel, "client", "pear"), resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/device/ip")) {
        snprintf(resp, resp_cap, "{\"ip\":\"127.0.0.1\"}");
        return 200;
    }

    int oauth_status = handle_oauth_discovery(st, path, resp, resp_cap);
    if (oauth_status) return oauth_status;

    if (!check_auth_state(st, target, auth_header, apptoken_header, NULL)) {
        snprintf(resp, resp_cap, "{\"error\":\"unauthorized\"}");
        return 401;
    }

    // Public API link / ticket / token rotation endpoints.
    if (!strcmp(path, "/api/v1/link/ticket") && !strcmp(method, "POST")) {
        if (!st || !random_hex(16, st->ticket, sizeof st->ticket)) {
            snprintf(resp, resp_cap, "{\"error\":\"csprng_failed\"}");
            return 500;
        }
        st->ticket_expires_ms = now_ms() + 300000;
        uint16_t port = st->port ? st->port : RPC_DEFAULT_PORT;
        char url[64];
        snprintf(url, sizeof url, "http://127.0.0.1:%u", port);
        dump_json(json_pack("{s:s,s:s,s:i,s:i,s:s}",
                            "status", "ok",
                            "ticket", st->ticket,
                            "expiresIn", 300,
                            "port", (int)port,
                            "url", url),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/api/v1/link/public-api") && !strcmp(method, "GET")) {
        char prev[16];
        token_preview(st ? st->token : "", prev);
        dump_json(json_pack("{s:s,s:b,s:b,s:b,s:i,s:s}",
                            "status", "ok",
                            "enabled", st ? st->public_api_enabled : true,
                            "tokenRequired", st ? st->token_required : false,
                            "hasToken", st && st->token[0] != 0,
                            "port", (int)(st && st->port ? st->port : RPC_DEFAULT_PORT),
                            "tokenPreview", prev),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/api/v1/link/public-api") && !strcmp(method, "PUT")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        json_t *en = json_is_object(obj) ? json_object_get(obj, "enabled") : NULL;
        json_t *tr = json_is_object(obj) ? json_object_get(obj, "tokenRequired") : NULL;
        if (!st || (!json_is_boolean(en) && !json_is_boolean(tr))) {
            json_decref(obj);
            snprintf(resp, resp_cap, "{\"error\":\"bad_request\"}");
            return 400;
        }
        if (json_is_boolean(en)) st->public_api_enabled = json_is_true(en);
        if (json_is_boolean(tr)) st->token_required = json_is_true(tr);
        json_decref(obj);
        dump_json(json_pack("{s:s,s:b,s:b}",
                            "status", "ok",
                            "enabled", st->public_api_enabled,
                            "tokenRequired", st->token_required),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/api/v1/link/public-api/rotate") && !strcmp(method, "POST")) {
        char next_tok[65];
        if (!st || !random_hex(24, next_tok, sizeof next_tok)) {
            snprintf(resp, resp_cap, "{\"error\":\"csprng_failed\"}");
            return 500;
        }
        COPY(st->token, next_tok);
        st->token_required = true;
        if (a && a->controls) {
            COPY(a->controls->view.rpc_token, next_tok);
            a->controls->changed = true;
        }
        dump_json(json_pack("{s:s,s:s,s:b}", "status", "ok", "token", st->token, "rotated", true),
                  resp, resp_cap);
        return 200;
    }

    // Plugin management endpoints (/plugins/*).
    if (!strcmp(path, "/plugins/list") && !strcmp(method, "GET")) {
        dump_json(plugins_list_json(a), resp, resp_cap);
        return 200;
    }
    if (!strncmp(path, "/plugins/info/", 14) && !strcmp(method, "GET")) {
        const char *id = path + 14;
        if (!cider_valid_id(id)) {
            snprintf(resp, resp_cap, "{\"error\":\"invalid_identifier\"}");
            return 400;
        }
        int slot = cider_find_slot(a, id);
        const struct cider_view *v = slot >= 0 ? cider_slot_view(a, slot) : NULL;
        if (!v) {
            snprintf(resp, resp_cap, "{\"error\":\"not_found\"}");
            return 404;
        }
        dump_json(json_pack("{s:s,s:s,s:s,s:b,s:b,s:i,s:i}",
                            "identifier", v->id,
                            "name", v->name,
                            "version", v->version,
                            "running", v->running,
                            "ready", v->ready,
                            "commands", v->count,
                            "slot", slot),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/plugins/uninstall") && !strcmp(method, "POST")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        const char *id = json_is_object(obj) ? json_string_value(json_object_get(obj, "identifier")) : NULL;
        if (!id && json_is_object(obj)) id = json_string_value(json_object_get(obj, "id"));
        char id_copy[129] = {0};
        if (id) COPY(id_copy, id);
        json_decref(obj);
        if (!cider_valid_id(id_copy)) {
            snprintf(resp, resp_cap, "{\"error\":\"invalid_identifier\"}");
            return 400;
        }
        if (!cider_unload_id(a, id_copy)) {
            snprintf(resp, resp_cap, "{\"error\":\"not_found\"}");
            return 404;
        }
        dump_json(json_pack("{s:s,s:s}", "status", "ok", "identifier", id_copy), resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/plugins/install-request") && !strcmp(method, "POST")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        const char *src = json_is_object(obj) ? json_string_value(json_object_get(obj, "url")) : NULL;
        if (!src && json_is_object(obj)) src = json_string_value(json_object_get(obj, "identifier"));
        if (!src && json_is_object(obj)) src = json_string_value(json_object_get(obj, "source"));
        char src_copy[512] = {0};
        if (src) COPY(src_copy, src);
        json_decref(obj);
        char clean_id[129] = {0};
        if (!a || !cider_request_install(a, src_copy, clean_id, sizeof clean_id)) {
            snprintf(resp, resp_cap, "{\"error\":\"invalid_install_request\"}");
            return 400;
        }
        dump_json(json_pack("{s:s,s:b,s:b,s:s}",
                            "status", "pending_consent",
                            "approved", false,
                            "requiresConsent", true,
                            "identifier", clean_id),
                  resp, resp_cap);
        return 200;
    }

    // Theme management endpoints (/themes/*).
    if (!strcmp(path, "/themes/list") && !strcmp(method, "GET")) {
        dump_json(theme_list_json(a), resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/themes/create-new") && !strcmp(method, "POST")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        const char *id = json_is_object(obj) ? json_string_value(json_object_get(obj, "identifier")) : NULL;
        const char *name = json_is_object(obj) ? json_string_value(json_object_get(obj, "name")) : NULL;
        const char *css = json_is_object(obj) ? json_string_value(json_object_get(obj, "css")) : NULL;
        bool ok = id && theme_create_custom(a, id, name, css);
        char id_copy[129] = {0};
        if (id) COPY(id_copy, id);
        json_decref(obj);
        if (!ok) {
            snprintf(resp, resp_cap, "{\"error\":\"invalid_theme\"}");
            return 400;
        }
        dump_json(json_pack("{s:s,s:s}", "status", "ok", "identifier", id_copy), resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/themes/install-url") && !strcmp(method, "POST")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        const char *url = json_is_object(obj) ? json_string_value(json_object_get(obj, "url")) : NULL;
        char clean_id[129] = {0};
        bool ok = url && theme_request_install_url(a, url, clean_id, sizeof clean_id);
        json_decref(obj);
        if (!ok) {
            snprintf(resp, resp_cap, "{\"error\":\"invalid_theme_url\"}");
            return 400;
        }
        dump_json(json_pack("{s:s,s:b,s:s}",
                            "status", "pending_consent",
                            "requiresConsent", true,
                            "identifier", clean_id),
                  resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/themes/process-from-string") && !strcmp(method, "POST")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        const char *content = json_is_object(obj) ? json_string_value(json_object_get(obj, "content")) : NULL;
        bool apply = json_is_object(obj) && json_is_true(json_object_get(obj, "apply"));
        if (!content) {
            json_decref(obj);
            snprintf(resp, resp_cap, "{\"error\":\"missing_content\"}");
            return 400;
        }
        struct css_theme ct;
        memset(&ct, 0, sizeof ct);
        ct.opacity = ct.diffusion = ct.intensity = ct.roundness = ct.tint = -1;
        bool parsed = theme_parse_css(content, &ct);
        if (parsed && apply && a && a->controls) theme_apply_css_struct(a, &ct);
        json_t *pal = json_object();
        static const char *const pnames[PAINTS] = {"accent", "window", "sidebar", "panels",
                                                   "player", "text", "muted"};
        for (int i = 0; i < PAINTS; i++) {
            if (ct.color_set[i]) {
                char hex[10];
                uint32_t c = ct.colors[i];
                snprintf(hex, sizeof hex, "#%02x%02x%02x", c & 255, (c >> 8) & 255, (c >> 16) & 255);
                json_object_set_new(pal, pnames[i], json_string(hex));
            }
        }
        json_t *glass = json_pack("{s:i,s:i,s:i,s:i,s:i}",
                                  "opacity", ct.opacity,
                                  "diffusion", ct.diffusion,
                                  "intensity", ct.intensity,
                                  "roundness", ct.roundness,
                                  "tint", ct.tint);
        json_t *res = json_pack("{s:s,s:s,s:b,s:o,s:o}",
                                "status", "ok",
                                "result", content,
                                "parsed", parsed,
                                "palette", pal,
                                "glass", glass);
        json_decref(obj);
        dump_json(res, resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/themes/uninstall") && !strcmp(method, "POST")) {
        json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
        const char *id = json_is_object(obj) ? json_string_value(json_object_get(obj, "identifier")) : NULL;
        if (!id && json_is_object(obj)) id = json_string_value(json_object_get(obj, "id"));
        char id_copy[129] = {0};
        if (id) COPY(id_copy, id);
        json_decref(obj);
        if (!theme_valid_id(id_copy)) {
            snprintf(resp, resp_cap, "{\"error\":\"invalid_identifier\"}");
            return 400;
        }
        if (!theme_uninstall_custom(a, id_copy)) {
            snprintf(resp, resp_cap, "{\"error\":\"not_found\"}");
            return 404;
        }
        dump_json(json_pack("{s:s,s:s}", "status", "ok", "identifier", id_copy), resp, resp_cap);
        return 200;
    }

    if (!strcmp(path, "/api/v2/mcp") && !strcmp(method, "POST")) {
        int n = rpc_handle_mcp(a, body, body_len, resp, resp_cap);
        return n == 0 ? 204 : 200;
    }
    if (!strcmp(path, "/api/v1/playback/active")) {
        snprintf(resp, resp_cap, "{\"active\":%s}", a && a->have_song ? "true" : "false");
        return 200;
    }
    if (!strcmp(path, "/api/v1/playback/is-playing")) {
        snprintf(resp, resp_cap, "{\"status\":\"ok\",\"is_playing\":%s}", a && a->playing ? "true" : "false");
        return 200;
    }
    if (!strcmp(path, "/api/v1/playback/now-playing")) {
        dump_json(now_playing_json(a), resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/api/v1/playback/queue")) {
        dump_json(json_pack("{s:s,s:o}", "status", "ok", "queue", queue_json(a)), resp, resp_cap);
        return 200;
    }
    if (!strcmp(path, "/api/v1/playback/volume") && !strcmp(method, "GET")) {
        dump_json(json_pack("{s:s,s:f}", "status", "ok", "volume", a ? a->volume : 0.0), resp, resp_cap);
        return 200;
    }
    if (!strcmp(method, "POST")) {
        if (!strcmp(path, "/api/v1/playback/play")) {
            if (a && !a->playing) player_action(a, PLAY, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\"}");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/pause")) {
            if (a && a->playing) player_action(a, PLAY, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\"}");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/playpause")) {
            if (a) player_action(a, PLAY, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\"}");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/stop")) {
            if (a) player_action(a, STOP, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\"}");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/next")) {
            if (a) player_action(a, NEXT, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\"}");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/previous")) {
            if (a) player_action(a, PREV, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\"}");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/toggle-shuffle")) {
            if (a) player_action(a, SHUFFLE, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\",\"shuffle\":%s}", a && a->shuffle ? "true" : "false");
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/toggle-repeat")) {
            if (a) player_action(a, REPEAT, 0);
            snprintf(resp, resp_cap, "{\"status\":\"ok\",\"repeat\":%d}", a ? (int)a->repeat : 0);
            return 200;
        }
        if (!strcmp(path, "/api/v1/playback/seek")) {
            json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
            json_t *pos = json_object_get(obj, "position");
            json_t *pos_ms = json_object_get(obj, "positionMs");
            double sec = json_is_number(pos) ? json_number_value(pos) :
                         json_is_number(pos_ms) ? json_number_value(pos_ms) / 1000.0 : -1;
            json_decref(obj);
            if (sec >= 0 && a && a->duration > 0) {
                if (sec > a->duration) sec = a->duration;
                player_action(a, SEEK, sec / a->duration);
                snprintf(resp, resp_cap, "{\"status\":\"ok\",\"position\":%.3f}", sec);
                return 200;
            }
            snprintf(resp, resp_cap, "{\"error\":\"invalid_position\"}");
            return 400;
        }
        if (!strcmp(path, "/api/v1/playback/volume")) {
            json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
            json_t *v = json_object_get(obj, "volume");
            double vol = json_is_number(v) ? json_number_value(v) : -1;
            json_decref(obj);
            if (vol >= 0 && vol <= 1 && a) {
                player_action(a, VOLUME, vol);
                snprintf(resp, resp_cap, "{\"status\":\"ok\",\"volume\":%.3f}", vol);
                return 200;
            }
            snprintf(resp, resp_cap, "{\"error\":\"invalid_volume\"}");
            return 400;
        }
        if (!strcmp(path, "/api/v1/playback/add-to-rating")) {
            json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
            json_t *v = json_object_get(obj, "value");
            int val = json_is_integer(v) ? (int)json_integer_value(v) : 0;
            json_decref(obj);
            if (a && a->have_song && (val == 1 || val == -1 || val == 0)) {
                player_favorite(a, a->current.id, val == 1);
                snprintf(resp, resp_cap, "{\"status\":\"ok\",\"value\":%d}", val);
                return 200;
            }
            snprintf(resp, resp_cap, "{\"error\":\"invalid_rating\"}");
            return 400;
        }
        if (!strcmp(path, "/api/v1/playback/play-url")) {
            json_t *obj = json_loadb(body, body_len, JSON_REJECT_DUPLICATES, NULL);
            const char *url = json_string_value(json_object_get(obj, "url"));
            bool ok = url && a && deeplink_open(a, url);
            json_decref(obj);
            snprintf(resp, resp_cap, "{\"status\":\"%s\"}", ok ? "ok" : "error");
            return ok ? 200 : 400;
        }
    }
    if (!strcmp(path, "/api/v1/diagnostics")) {
        dump_json(json_pack("{s:b,s:b,s:b,s:s}",
                            "playing", a ? a->playing : false,
                            "have_song", a ? a->have_song : false,
                            "legacy_renderer", a ? a->legacy : false,
                            "market", a ? a->market : "us"),
                  resp, resp_cap);
        return 200;
    }
    snprintf(resp, resp_cap, "{\"error\":\"not_found\"}");
    return 404;
}

int rpc_handle_http(struct app *a, const char *expected_token, const char *method,
                    const char *target, const char *auth_header, const char *apptoken_header,
                    const char *body, size_t body_len, char *resp, size_t resp_cap) {
    struct rpc_link_state st;
    rpc_link_init(&st, RPC_DEFAULT_PORT, expected_token);
    return rpc_handle_http_state(a, &st, method, target, auth_header, apptoken_header,
                                 body, body_len, resp, resp_cap, NULL);
}

static bool queue_tx(struct rpc *r, int slot, const void *data, size_t len) {
    struct rpc_client *c = &r->clients[slot];
    if (c->fd < 0 || len > sizeof c->tx - c->tx_used) return false;
    memcpy(c->tx + c->tx_used, data, len);
    c->tx_used += len;
    if (!c->sending) {
        size_t n = c->tx_used > 4096 ? 4096 : c->tx_used;
        c->sending = ring_send(r->a->ring, c->fd, c->tx, (unsigned)n,
                               RPC_CLIENT_BASE + slot * RPC_STRIDE + 1, false);
    }
    return true;
}

static void drop_client(struct rpc *r, int slot) {
    struct rpc_client *c = &r->clients[slot];
    if (c->fd < 0) return;
    ring_unwatch(r->a->ring, RPC_CLIENT_BASE + slot * RPC_STRIDE);
    ring_unwatch(r->a->ring, RPC_CLIENT_BASE + slot * RPC_STRIDE + 1);
    close(c->fd);
    c->fd = -1;
    c->ws = c->sio = c->sio_connected = c->sending = false;
    c->rx_used = c->tx_used = 0;
}

static void send_http_reply(struct rpc *r, int slot, int status, const char *ctype,
                            const char *body, size_t blen) {
    char head[640];
    const char *reason = status == 200 ? "OK" : status == 204 ? "No Content" :
                         status == 400 ? "Bad Request" : status == 401 ? "Unauthorized" :
                         status == 405 ? "Method Not Allowed" :
                         status == 500 ? "Internal Server Error" :
                         status == 503 ? "Service Unavailable" : "Not Found";
    int hn = snprintf(head, sizeof head,
                      "HTTP/1.1 %d %s\r\n"
                      "Content-Type: %s\r\n"
                      "Content-Length: %zu\r\n"
                      "Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
                      "Access-Control-Allow-Headers: *\r\n"
                      "Connection: close\r\n\r\n",
                      status, reason, ctype ? ctype : "application/json", blen);
    if (hn > 0 && queue_tx(r, slot, head, (size_t)hn) && (!blen || queue_tx(r, slot, body, blen)))
        return;
    drop_client(r, slot);
}

static void ws_send_frame(struct rpc *r, int slot, unsigned opcode, const char *payload, size_t len) {
    unsigned char hdr[10];
    size_t hlen = 0;
    hdr[0] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (len < 126) {
        hdr[1] = (unsigned char)len;
        hlen = 2;
    } else if (len < 65536) {
        hdr[1] = 126;
        hdr[2] = (unsigned char)(len >> 8);
        hdr[3] = (unsigned char)(len & 0xff);
        hlen = 4;
    } else
        return;
    if (!queue_tx(r, slot, hdr, hlen) || (len && !queue_tx(r, slot, payload, len)))
        drop_client(r, slot);
}

static void broadcast_event(struct rpc *r, const char *raw_type, const char *sio_type, json_t *data) {
    char raw_buf[8192];
    json_t *raw_data = data ? json_incref(data) : json_object();
    json_t *msg = json_pack("{s:s,s:o}", "type", raw_type, "data", raw_data);
    int raw_n = dump_json(msg, raw_buf, sizeof raw_buf);

    char sio_buf[8192];
    int sio_n = rpc_format_sio_event(sio_type, data ? data : json_object(), sio_buf, sizeof sio_buf);

    for (int i = 0; i < RPC_MAX_CLIENTS; i++) {
        struct rpc_client *c = &r->clients[i];
        if (c->fd < 0 || !c->ws) continue;
        if (c->sio) {
            if (c->sio_connected && sio_n > 0) ws_send_frame(r, i, 0x1, sio_buf, (size_t)sio_n);
        } else if (raw_n > 0) {
            ws_send_frame(r, i, 0x1, raw_buf, (size_t)raw_n);
        }
    }
    if (sio_n > 0) rpc_sio_enqueue_all(&r->link, sio_buf);
}

static bool extract_header(const char *headers, const char *name, char *out, size_t cap) {
    out[0] = 0;
    size_t nlen = strlen(name);
    const char *p = headers;
    while (*p) {
        const char *eol = strstr(p, "\r\n");
        if (!eol) break;
        if (eol == p) break;
        if ((size_t)(eol - p) > nlen + 1 && !strncasecmp(p, name, nlen) && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            size_t vlen = (size_t)(eol - v);
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, v, vlen);
            out[vlen] = 0;
            return true;
        }
        p = eol + 2;
    }
    return false;
}

static void handle_client_rx(struct rpc *r, int slot) {
    struct rpc_client *c = &r->clients[slot];
    c->rx[c->rx_used] = 0;
    if (c->ws) {
        // Parse complete RFC 6455 client frames.
        while (c->rx_used >= 2) {
            unsigned char b0 = (unsigned char)c->rx[0], b1 = (unsigned char)c->rx[1];
            unsigned opcode = b0 & 0x0f;
            bool masked = (b1 & 0x80) != 0;
            size_t plen = b1 & 0x7f, off = 2;
            if (plen == 126) {
                if (c->rx_used < 4) return;
                plen = ((size_t)(unsigned char)c->rx[2] << 8) | (unsigned char)c->rx[3];
                off = 4;
            } else if (plen == 127) {
                drop_client(r, slot);
                return;
            }
            if (masked) off += 4;
            if (c->rx_used < off + plen) return;
            char payload[4096];
            if (plen < sizeof payload) {
                for (size_t i = 0; i < plen; i++)
                    payload[i] = masked ? (char)(c->rx[off + i] ^ c->rx[off - 4 + (i & 3)]) : c->rx[off + i];
                payload[plen] = 0;
                if (opcode == 0x8) {
                    ws_send_frame(r, slot, 0x8, "", 0);
                    drop_client(r, slot);
                    return;
                }
                if (opcode == 0x9) ws_send_frame(r, slot, 0xA, payload, plen);
                else if (opcode == 0x1 && c->sio) {
                    char reply[256];
                    int rn = rpc_handle_sio_ws_frame(&r->link, &c->sio_connected,
                                                     c->auth, c->apptoken, c->target,
                                                     payload, plen, reply, sizeof reply);
                    if (rn < 0) {
                        ws_send_frame(r, slot, 0x8, "", 0);
                        drop_client(r, slot);
                        return;
                    }
                    if (rn > 0) ws_send_frame(r, slot, 0x1, reply, (size_t)rn);
                }
            }
            size_t consumed = off + plen;
            memmove(c->rx, c->rx + consumed, c->rx_used - consumed);
            c->rx_used -= consumed;
        }
        return;
    }

    char *hdr_end = strstr(c->rx, "\r\n\r\n");
    if (!hdr_end) return;
    size_t hdr_len = (size_t)(hdr_end - c->rx) + 4;
    char clen_s[32];
    size_t content_len = extract_header(c->rx, "Content-Length", clen_s, sizeof clen_s)
                             ? (size_t)strtoul(clen_s, NULL, 10)
                             : 0;
    if (content_len > RPC_RX_CAP) {
        send_http_reply(r, slot, 400, "application/json", "{\"error\":\"too_large\"}", 21);
        return;
    }
    if (c->rx_used < hdr_len + content_len) return;

    char method[16] = {0}, target[512] = {0};
    if (sscanf(c->rx, "%15s %511s", method, target) != 2) {
        send_http_reply(r, slot, 400, "application/json", "{\"error\":\"bad_request\"}", 23);
        return;
    }
    char upgrade[64], ws_key[128], auth[256], apptoken[256];
    extract_header(c->rx, "Upgrade", upgrade, sizeof upgrade);
    extract_header(c->rx, "Sec-WebSocket-Key", ws_key, sizeof ws_key);
    extract_header(c->rx, "Authorization", auth, sizeof auth);
    extract_header(c->rx, "apptoken", apptoken, sizeof apptoken);

    char path[256];
    strip_query(target, path);
    if ((!strcmp(path, "/ws") || !strcmp(path, "/socket.io")) &&
        !strcasecmp(upgrade, "websocket") && ws_key[0]) {
        bool is_sio = !strcmp(path, "/socket.io");
        if (!is_sio && !check_auth_state(&r->link, target, auth, apptoken, NULL)) {
            send_http_reply(r, slot, 401, "application/json", "{\"error\":\"unauthorized\"}", 24);
            return;
        }
        char accept[32];
        if (!rpc_ws_accept(ws_key, accept)) {
            drop_client(r, slot);
            return;
        }
        char reply[256];
        int n = snprintf(reply, sizeof reply,
                         "HTTP/1.1 101 Switching Protocols\r\n"
                         "Upgrade: websocket\r\n"
                         "Connection: Upgrade\r\n"
                         "Sec-WebSocket-Accept: %s\r\n\r\n",
                         accept);
        c->ws = true;
        c->sio = is_sio;
        c->sio_connected = false;
        COPY(c->auth, auth);
        COPY(c->apptoken, apptoken);
        COPY(c->target, target);
        c->rx_used = 0;
        if (!queue_tx(r, slot, reply, (size_t)n)) {
            drop_client(r, slot);
            return;
        }
        if (is_sio) {
            char qsid[48];
            if (extract_query_param(target, "sid", qsid, sizeof qsid)) {
                struct rpc_sio_session *s = sio_find(&r->link, qsid);
                if (s && s->connected) c->sio_connected = true;
            } else {
                char sid[32], hs[256];
                if (!random_hex(10, sid, sizeof sid)) COPY(sid, "00000000000000000000");
                int hn = sio_format_handshake(sid, false, hs, sizeof hs);
                if (hn > 0) ws_send_frame(r, slot, 0x1, hs, (size_t)hn);
            }
        } else {
            ws_send_frame(r, slot, 0x1, "{\"type\":\"hello\",\"data\":{\"client\":\"pear-music\"}}", 47);
        }
        return;
    }

    char body_out[16384];
    const char *ctype = "application/json";
    int status = rpc_handle_http_state(r->a, &r->link, method, target, auth, apptoken,
                                       c->rx + hdr_len, content_len, body_out, sizeof body_out, &ctype);
    send_http_reply(r, slot, status, ctype, body_out, strlen(body_out));
}

struct rpc *rpc_open(struct app *a, uint16_t port, const char *token) {
    if (!a || !a->ring) return NULL;
    if (!port) port = RPC_DEFAULT_PORT;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return NULL;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) || listen(fd, 8)) {
        close(fd);
        return NULL;
    }
    struct rpc *r = mmap(NULL, sizeof *r, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    r->a = a;
    r->listen_fd = fd;
    rpc_link_init(&r->link, port, token);
    for (int i = 0; i < RPC_MAX_CLIENTS; i++) r->clients[i].fd = -1;
    if (!ring_watch(a->ring, fd, POLLIN, RPC_ACCEPT_TAG, false)) {
        rpc_close(r);
        return NULL;
    }
    return r;
}

bool rpc_event(struct rpc *r, uint64_t tag, int res, bool more) {
    if (!r || tag < RPC_START || tag >= RPC_MAX_TAG) return false;
    if (tag == RPC_ACCEPT_TAG) {
        if (res >= 0) {
            for (;;) {
                int cfd = accept4(r->listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (cfd < 0) break;
                int slot = -1;
                for (int i = 0; i < RPC_MAX_CLIENTS; i++)
                    if (r->clients[i].fd < 0) { slot = i; break; }
                if (slot < 0) {
                    close(cfd);
                    continue;
                }
                r->clients[slot] = (struct rpc_client){.fd = cfd};
                ring_recv(r->a->ring, cfd, RPC_CLIENT_BASE + slot * RPC_STRIDE);
            }
        }
        if (!more) ring_watch(r->a->ring, r->listen_fd, POLLIN, RPC_ACCEPT_TAG, false);
        return true;
    }
    int rel = (int)(tag - RPC_CLIENT_BASE);
    int slot = rel / RPC_STRIDE;
    int kind = rel % RPC_STRIDE;
    if (slot < 0 || slot >= RPC_MAX_CLIENTS) return true;
    struct rpc_client *c = &r->clients[slot];
    if (c->fd < 0) return true;
    if (kind == 1) {
        c->sending = false;
        if (res <= 0 || (size_t)res > c->tx_used) {
            drop_client(r, slot);
            return true;
        }
        c->tx_used -= (size_t)res;
        memmove(c->tx, c->tx + res, c->tx_used);
        if (c->tx_used) {
            size_t n = c->tx_used > 4096 ? 4096 : c->tx_used;
            c->sending = ring_send(r->a->ring, c->fd, c->tx, (unsigned)n,
                                   RPC_CLIENT_BASE + slot * RPC_STRIDE + 1, false);
        } else if (!c->ws) {
            drop_client(r, slot);
        }
        return true;
    }
    if (kind == 0) {
        if (res <= 0 && res != -ENOBUFS) {
            drop_client(r, slot);
            return true;
        }
        if (res > 0) {
            size_t n = (size_t)res;
            if (n >= sizeof c->rx - c->rx_used) {
                drop_client(r, slot);
                return true;
            }
            memcpy(c->rx + c->rx_used, ring_data(r->a->ring), n);
            c->rx_used += n;
            handle_client_rx(r, slot);
        }
        if (c->fd >= 0 && !more)
            ring_recv(r->a->ring, c->fd, RPC_CLIENT_BASE + slot * RPC_STRIDE);
    }
    return true;
}

void rpc_update(struct rpc *r) {
    if (!r) return;
    bool has_listener = false;
    for (int i = 0; i < RPC_MAX_CLIENTS; i++)
        if (r->clients[i].fd >= 0 && r->clients[i].ws) { has_listener = true; break; }
    if (!has_listener) {
        for (int i = 0; i < RPC_SIO_MAX_SESSIONS; i++)
            if (r->link.sio[i].active && r->link.sio[i].connected) { has_listener = true; break; }
    }
    if (!has_listener) return;

    struct app *a = r->a;
    if (a->playing != r->last_playing) {
        r->last_playing = a->playing;
        broadcast_event(r, "playbackStateDidChange", "playbackStatus.playbackStateDidChange",
                        json_pack("{s:s}", "state", a->playing ? "playing" : a->have_song ? "paused" : "stopped"));
    }
    if (strcmp(a->current.id, r->last_id) || strcmp(a->current.name, r->last_name)) {
        COPY(r->last_id, a->current.id);
        COPY(r->last_name, a->current.name);
        broadcast_event(r, "nowPlayingItemDidChange", "playbackStatus.nowPlayingItemDidChange",
                        now_playing_json(a));
    }
    int psec = (int)a->position;
    if (psec != r->last_pos_sec && a->playing) {
        r->last_pos_sec = psec;
        broadcast_event(r, "playbackTimeDidChange", "playbackStatus.playbackTimeDidChange",
                        json_pack("{s:f,s:f,s:f,s:b}",
                                  "currentPlaybackTime", a->position,
                                  "currentPlaybackDuration", a->duration,
                                  "currentPlaybackTimeRemaining",
                                  a->duration > a->position ? a->duration - a->position : 0.0,
                                  "isPlaying", a->playing));
    }
    if (a->tabs[QUEUE].n != r->last_queue_n) {
        r->last_queue_n = a->tabs[QUEUE].n;
        broadcast_event(r, "queueDidChange", "playbackStatus.queueDidChange", queue_json(a));
    }
}

bool rpc_running(const struct rpc *r) { return r && r->listen_fd >= 0; }
uint16_t rpc_port(const struct rpc *r) { return r ? r->link.port : 0; }
const char *rpc_status(const struct rpc *r) {
    return rpc_running(r) ? "Listening on 127.0.0.1:10767" : "Off";
}

void rpc_close(struct rpc *r) {
    if (!r) return;
    for (int i = 0; i < RPC_MAX_CLIENTS; i++) drop_client(r, i);
    if (r->listen_fd >= 0) {
        ring_unwatch(r->a->ring, RPC_ACCEPT_TAG);
        close(r->listen_fd);
        r->listen_fd = -1;
    }
    munmap(r, sizeof *r);
}
