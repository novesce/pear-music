// SPDX-License-Identifier: GPL-3.0-only
#include "rpc.h"
#include "app.h"
#include "cider.h"
#include "controls.h"
#include "deeplink.h"
#include "panels.h"
#include "theme.h"
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int last_action;
static double last_value;
static int last_fav;
void player_action(struct app *a, enum action act, double val) {
    last_action = (int)act;
    last_value = val;
    if (act == PLAY) a->playing = !a->playing;
    else if (act == STOP) a->playing = false;
    else if (act == SHUFFLE) a->shuffle = !a->shuffle;
    else if (act == REPEAT) a->repeat = (a->repeat + 1) % 3;
    else if (act == VOLUME) a->volume = val;
    else if (act == SEEK) a->position = val * a->duration;
}
void player_favorite(struct app *a, const char *id, bool on) {
    (void)a; (void)id;
    last_fav = on ? 1 : -1;
}
void player_select(struct app *a, int index) { (void)a; (void)index; }
void firefox_control(struct firefox *f, const char *cmd, double val) { (void)f; (void)cmd; (void)val; }
void local_control(struct app *a, const char *cmd, double val) { (void)a; (void)cmd; (void)val; }
bool fetch(struct app *a, const char *u, int r, unsigned v) { (void)a; (void)u; (void)r; (void)v; return false; }
bool auto_lyrics(const struct app *a) { (void)a; return false; }
bool firefox_lyrics(struct firefox *f, const char *id, bool w, void (*d)(void *, json_t *), void *o) {
    (void)f; (void)id; (void)w; (void)d; (void)o; return false;
}
bool deeplink_open(struct app *a, const char *url) {
    (void)a;
    return url && !strncmp(url, "pear://", 7);
}
void open_menu(struct app *a, enum sheet s) { (void)a; (void)s; }
void button(struct app *a, enum icon_id ic, const char *t, int op, int arg) {
    (void)a; (void)ic; (void)t; (void)op; (void)arg;
}
void option(struct app *a, enum icon_id ic, const char *t, const char *d, int op, int arg) {
    (void)a; (void)ic; (void)t; (void)d; (void)op; (void)arg;
}

static void ws_send_masked_text(int fd, const char *msg) {
    size_t len = strlen(msg);
    unsigned char buf[512];
    unsigned char mask[4] = {0x37, 0xfa, 0x21, 0x3d};
    assert(len < 126);
    buf[0] = 0x81;
    buf[1] = (unsigned char)(0x80 | len);
    memcpy(buf + 2, mask, 4);
    for (size_t i = 0; i < len; i++) buf[6 + i] = (unsigned char)msg[i] ^ mask[i & 3];
    assert(send(fd, buf, 6 + len, 0) == (ssize_t)(6 + len));
}

static size_t pump_and_recv(struct rpc *r, struct ring *ring, int fd, char *buf, size_t cap,
                            const char *expect) {
    size_t used = 0;
    buf[0] = 0;
    for (int iter = 0; iter < 100; iter++) {
        for (int i = 0; i < 32; i++) {
            uint64_t tag;
            int res;
            bool more;
            int got = ring_next(ring, &tag, &res, &more, false);
            if (got <= 0) break;
            rpc_event(r, tag, res, more);
        }
        for (;;) {
            ssize_t n = recv(fd, buf + used, cap - 1 - used, MSG_DONTWAIT);
            if (n <= 0) break;
            used += (size_t)n;
            buf[used] = 0;
            if (used >= cap - 1) break;
        }
        if (expect && memmem(buf, used, expect, strlen(expect))) return used;
        usleep(5000);
    }
    return used;
}

int main(void) {
    // RFC 6455 Appendix example key -> exact accept token.
    char accept[32] = {0};
    assert(rpc_ws_accept("dGhlIHNhbXBsZSBub25jZQ==", accept));
    assert(!strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));

    // Token checks.
    assert(rpc_token_ok("", ""));
    assert(rpc_token_ok("secret123", "secret123"));
    assert(!rpc_token_ok("secret123", "secret124"));
    assert(!rpc_token_ok("secret123", ""));

    char tmpdir[] = "/tmp/pear-rpc-XXXXXX";
    assert(mkdtemp(tmpdir));

    struct controls ctrl = {0};
    struct app a = {0};
    a.controls = &ctrl;
    COPY(a.root, tmpdir);
    a.have_song = true;
    a.playing = false;
    a.duration = 200.0;
    a.position = 42.0;
    a.volume = 0.5;
    COPY(a.current.id, "123456");
    COPY(a.current.name, "Night Drive");
    COPY(a.current.artist, "Synth Wave");
    COPY(a.current.album, "Neon");
    COPY(a.market, "us");

    char resp[8192];
    assert(rpc_handle_http(&a, "tok", "GET", "/healthcheck", "", "", "", 0, resp, sizeof resp) == 200);
    assert(strstr(resp, "\"ok\":true"));

    // Auth required for /api/*
    assert(rpc_handle_http(&a, "tok", "GET", "/api/v1/playback/active", "", "", "", 0, resp, sizeof resp) == 401);
    assert(rpc_handle_http(&a, "tok", "GET", "/api/v1/playback/active", "Bearer tok", "", "", 0, resp, sizeof resp) == 200);
    assert(rpc_handle_http(&a, "tok", "GET", "/api/v1/playback/now-playing", "", "tok", "", 0, resp, sizeof resp) == 200);
    assert(strstr(resp, "Night Drive"));

    assert(rpc_handle_http(&a, "tok", "POST", "/api/v1/playback/play", "", "tok", "", 0, resp, sizeof resp) == 200);
    assert(a.playing);

    assert(rpc_handle_http(&a, "tok", "POST", "/api/v1/playback/volume", "", "tok",
                           "{\"volume\":0.75}", 15, resp, sizeof resp) == 200);
    assert(a.volume == 0.75);

    assert(rpc_handle_http(&a, "tok", "POST", "/api/v1/playback/seek", "", "tok",
                           "{\"position\":100}", 16, resp, sizeof resp) == 200);
    assert(a.position == 100.0);

    assert(rpc_handle_http(&a, "tok", "POST", "/api/v1/playback/toggle-shuffle", "", "tok", "", 0, resp, sizeof resp) == 200);
    assert(a.shuffle);

    assert(rpc_handle_http(&a, "tok", "POST", "/api/v1/playback/add-to-rating", "", "tok",
                           "{\"value\":1}", 11, resp, sizeof resp) == 200);
    assert(last_fav == 1);

    // MCP JSON-RPC 2.0 tests.
    const char *init = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}";
    assert(rpc_handle_http(&a, "tok", "POST", "/api/v2/mcp", "", "tok", init, strlen(init), resp, sizeof resp) == 200);
    assert(strstr(resp, "protocolVersion") && strstr(resp, "pear-music"));

    const char *list = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}";
    assert(rpc_handle_http(&a, "tok", "POST", "/api/v2/mcp", "", "tok", list, strlen(list), resp, sizeof resp) == 200);
    assert(strstr(resp, "now_playing") && strstr(resp, "playback_control"));

    const char *call = "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"now_playing\"}}";
    assert(rpc_handle_http(&a, "tok", "POST", "/api/v2/mcp", "", "tok", call, strlen(call), resp, sizeof resp) == 200);
    assert(strstr(resp, "Night Drive"));

    // --- OAuth .well-known & metadata discovery (publicly accessible, uses configured port) ---
    struct rpc_link_state st;
    rpc_link_init(&st, 19876, "initial-secret");
    const char *ctype = NULL;

    assert(rpc_handle_http_state(&a, &st, "GET", "/.well-known/oauth-protected-resource", "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "http://127.0.0.1:19876/api/v2/mcp") && strstr(resp, "authorization_servers"));

    assert(rpc_handle_http_state(&a, &st, "GET", "/.well-known/oauth-authorization-server", "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "http://127.0.0.1:19876/api/v2/mcp") && strstr(resp, "token_endpoint"));

    assert(rpc_handle_http_state(&a, &st, "GET", "/.well-known/openid-configuration", "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "http://127.0.0.1:19876/api/v2/mcp") && strstr(resp, "subject_types_supported"));

    assert(rpc_handle_http_state(&a, &st, "GET", "/api/v2/oauth/metadata", "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "http://127.0.0.1:19876/api/v2/mcp"));

    // --- Public API link ticket, inspect/update & CSPRNG rotation ---
    assert(rpc_handle_http_state(&a, &st, "POST", "/api/v1/link/ticket", "", "initial-secret", "{}", 2, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"ticket\":\"") && strstr(resp, "\"expiresIn\":300"));
    assert(strlen(st.ticket) == 32);

    assert(rpc_handle_http_state(&a, &st, "GET", "/api/v1/link/public-api", "", "initial-secret", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"enabled\":true") && strstr(resp, "\"tokenRequired\":true"));

    assert(rpc_handle_http_state(&a, &st, "PUT", "/api/v1/link/public-api", "", "initial-secret",
                                 "{\"enabled\":false}", 17, resp, sizeof resp, &ctype) == 200);
    assert(!st.public_api_enabled);

    assert(rpc_handle_http_state(&a, &st, "POST", "/api/v1/link/public-api/rotate", "", "initial-secret",
                                 "{}", 2, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"rotated\":true"));
    assert(strlen(st.token) == 48 && strcmp(st.token, "initial-secret") != 0);
    assert(!strcmp(ctrl.view.rpc_token, st.token));
    // Old token must now be rejected, new token accepted.
    assert(rpc_handle_http_state(&a, &st, "GET", "/api/v1/playback/active", "", "initial-secret", "", 0, resp, sizeof resp, &ctype) == 401);
    assert(rpc_handle_http_state(&a, &st, "GET", "/api/v1/playback/active", "", st.token, "", 0, resp, sizeof resp, &ctype) == 200);

    // --- Engine.IO v4 + Socket.IO v4 HTTP Long-Polling ---
    assert(rpc_handle_http_state(&a, &st, "GET", "/socket.io/?EIO=4&transport=polling", "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(resp[0] == '0' && strstr(resp, "\"upgrades\":[\"websocket\"]") && strstr(resp, "\"pingInterval\":25000"));
    json_t *hs = json_loads(resp + 1, 0, NULL);
    assert(json_is_object(hs));
    const char *sid_s = json_string_value(json_object_get(hs, "sid"));
    assert(sid_s && strlen(sid_s) == 20);
    char sid[32];
    COPY(sid, sid_s);
    json_decref(hs);

    char poll_url[128];
    snprintf(poll_url, sizeof poll_url, "/socket.io/?EIO=4&transport=polling&sid=%s", sid);

    // Unauthorized namespace connect -> 44{"message":"unauthorized"}
    const char *bad_conn = "40{\"token\":\"wrong\"}";
    assert(rpc_handle_http_state(&a, &st, "POST", poll_url, "", "", bad_conn, strlen(bad_conn), resp, sizeof resp, &ctype) == 200);
    assert(rpc_handle_http_state(&a, &st, "GET", poll_url, "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(!strncmp(resp, "44{", 3) && strstr(resp, "unauthorized"));

    // Valid namespace connect + ping batched with Engine.IO \x1e separator.
    char good_batch[256];
    snprintf(good_batch, sizeof good_batch, "40{\"token\":\"%s\"}\x1e""2", st.token);
    assert(rpc_handle_http_state(&a, &st, "POST", poll_url, "", "", good_batch, strlen(good_batch), resp, sizeof resp, &ctype) == 200);
    assert(!strcmp(resp, "ok"));
    assert(rpc_handle_http_state(&a, &st, "GET", poll_url, "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(!strncmp(resp, "40{\"sid\":\"", 10) && strstr(resp, "\x1e""3"));

    // API:Playback event formatting & polling delivery.
    char ev_pkt[512];
    int ev_n = rpc_format_sio_event("playbackStatus.playbackStateDidChange",
                                    json_pack("{s:s}", "state", "playing"), ev_pkt, sizeof ev_pkt);
    assert(ev_n > 0 && !strncmp(ev_pkt, "42[\"API:Playback\",", 18));
    assert(strstr(ev_pkt, "playbackStatus.playbackStateDidChange"));
    rpc_sio_enqueue_all(&st, ev_pkt);
    assert(rpc_handle_http_state(&a, &st, "GET", poll_url, "", "", "", 0, resp, sizeof resp, &ctype) == 200);
    assert(!strcmp(resp, ev_pkt));

    // --- Socket.IO v4 WebSocket frame handler ---
    bool ws_conn = false;
    char ws_reply[256];
    assert(rpc_handle_sio_ws_frame(&st, &ws_conn, "", "", "/socket.io/?EIO=4&transport=websocket", "2probe", 6, ws_reply, sizeof ws_reply) > 0);
    assert(!strcmp(ws_reply, "3probe"));
    assert(rpc_handle_sio_ws_frame(&st, &ws_conn, "", "", "/socket.io/?EIO=4&transport=websocket", "2", 1, ws_reply, sizeof ws_reply) > 0);
    assert(!strcmp(ws_reply, "3"));
    assert(rpc_handle_sio_ws_frame(&st, &ws_conn, "", st.token, "/socket.io/?EIO=4&transport=websocket", "40", 2, ws_reply, sizeof ws_reply) > 0);
    assert(ws_conn && !strncmp(ws_reply, "40{\"sid\":\"", 10));

    // --- /plugins/* and /themes/* HTTP endpoints ---
    assert(rpc_handle_http_state(&a, &st, "GET", "/plugins/list", "", st.token, "", 0, resp, sizeof resp, &ctype) == 200);
    assert(!strcmp(resp, "[]"));
    assert(rpc_handle_http_state(&a, &st, "GET", "/plugins/info/..bad", "", st.token, "", 0, resp, sizeof resp, &ctype) == 400);
    const char *pinst = "{\"url\":\"cider-plugin://music.pear.demo/plugin.js\"}";
    assert(rpc_handle_http_state(&a, &st, "POST", "/plugins/install-request", "", st.token, pinst, strlen(pinst), resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"pending_consent\"") && strstr(resp, "\"approved\":false"));
    const char *pbad = "{\"url\":\"javascript:alert(1)\"}";
    assert(rpc_handle_http_state(&a, &st, "POST", "/plugins/install-request", "", st.token, pbad, strlen(pbad), resp, sizeof resp, &ctype) == 400);

    const char *tnew = "{\"identifier\":\"rpc-neon\",\"name\":\"RPC Neon\",\"css\":\":root{--accent:#11eeaa;--blur:20px;}\"}";
    assert(rpc_handle_http_state(&a, &st, "POST", "/themes/create-new", "", st.token, tnew, strlen(tnew), resp, sizeof resp, &ctype) == 200);
    assert(rpc_handle_http_state(&a, &st, "GET", "/themes/list", "", st.token, "", 0, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "rpc-neon"));
    const char *tproc = "{\"content\":\":root{--accent:#2288ff;--glassOpacity:0.8;}\",\"apply\":true}";
    assert(rpc_handle_http_state(&a, &st, "POST", "/themes/process-from-string", "", st.token, tproc, strlen(tproc), resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"parsed\":true") && strstr(resp, "#2288ff") && ctrl.view.opacity == 80);
    const char *turl = "{\"url\":\"cider-theme://aurora/theme.css\"}";
    assert(rpc_handle_http_state(&a, &st, "POST", "/themes/install-url", "", st.token, turl, strlen(turl), resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"pending_consent\""));
    const char *tun = "{\"identifier\":\"rpc-neon\"}";
    assert(rpc_handle_http_state(&a, &st, "POST", "/themes/uninstall", "", st.token, tun, strlen(tun), resp, sizeof resp, &ctype) == 200);

    // --- Live loopback Socket.IO WebSocket upgrade + API:Playback broadcast test ---
    a.ring = ring_open(false);
    assert(a.ring);
    uint16_t live_port = 18767;
    struct rpc *srv = rpc_open(&a, live_port, "ws-secret");
    if (!srv) { live_port = 19767; srv = rpc_open(&a, live_port, "ws-secret"); }
    assert(srv && rpc_running(srv));

    int cfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(cfd >= 0);
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(live_port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(connect(cfd, (struct sockaddr *)&sa, sizeof sa) == 0);
    const char *upgrade_req =
        "GET /socket.io/?EIO=4&transport=websocket HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    assert(send(cfd, upgrade_req, strlen(upgrade_req), 0) == (ssize_t)strlen(upgrade_req));

    char wire[2048] = {0};
    size_t got = pump_and_recv(srv, a.ring, cfd, wire, sizeof wire, "\"pingInterval\":25000");
    assert(got > 0 && memmem(wire, got, "101 Switching Protocols", 23) != NULL);
    assert(memmem(wire, got, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", 28) != NULL);
    assert(memmem(wire, got, "0{\"sid\":\"", 9) != NULL);

    // Send Socket.IO 40 connect with token over WebSocket.
    ws_send_masked_text(cfd, "40{\"token\":\"ws-secret\"}");
    got = pump_and_recv(srv, a.ring, cfd, wire, sizeof wire, "40{\"sid\":\"");
    assert(got > 2 && memmem(wire, got, "40{\"sid\":\"", 10) != NULL);

    // Trigger playback change and verify 42["API:Playback",...] arrives on WS client.
    a.playing = !a.playing;
    rpc_update(srv);
    got = pump_and_recv(srv, a.ring, cfd, wire, sizeof wire, "42[\"API:Playback\"");
    assert(got > 2 && memmem(wire, got, "42[\"API:Playback\"", 16) != NULL);

    close(cfd);
    rpc_close(srv);
    cider_close(&a);
    ring_close(a.ring);

    char tbase[PATH_MAX];
    snprintf(tbase, sizeof tbase, "%s/themes", tmpdir);
    rmdir(tbase);
    rmdir(tmpdir);

    (void)last_action;
    (void)last_value;
    puts("rpc: ok");
    return 0;
}
