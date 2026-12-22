// SPDX-License-Identifier: GPL-3.0-only
#include "rpc.h"
#include "app.h"
#include "http.h"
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
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rpc_stubs.h"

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

int main(int argc, char **argv) {
    // RFC 6455 Appendix example key -> exact accept token.
    char accept[32] = {0};
    assert(rpc_ws_accept("dGhlIHNhbXBsZSBub25jZQ==", accept));
    assert(!strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));

    // Token checks.
    assert(!rpc_token_ok("", ""));
    assert(rpc_token_ok("secret123", "secret123"));
    assert(!rpc_token_ok("secret123", "secret124"));
    assert(!rpc_token_ok("secret123", ""));

    char tmpdir[] = "./pear-rpc-XXXXXX";
    assert(mkdtemp(tmpdir));

    struct controls ctrl = {0};
    struct app a = {0};
    a.controls = &ctrl;
    assert(realpath(tmpdir, a.root));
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

    // Auth required for /api/*, even when provisioning failed.
    assert(rpc_handle_http(&a, "", "POST", "/api/v1/playback/play", "", "", "", 0, resp, sizeof resp) == 401);
    assert(rpc_handle_http(&a, "tok", "POST", "/api/v1/playback/play?token=tok", "", "", "", 0, resp, sizeof resp) == 401);
    assert(!a.playing);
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

    // --- MCP: version negotiation, notifications, the full tool set ---
    const char *init25 = "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"initialize\",\"params\":"
                         "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{}}}";
    assert(rpc_handle_mcp(&a, init25, strlen(init25), resp, sizeof resp) > 0);
    assert(strstr(resp, "\"protocolVersion\":\"2025-06-18\"") && strstr(resp, "\"tools\""));
    const char *init_new = "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"initialize\",\"params\":"
                           "{\"protocolVersion\":\"2099-01-01\"}}";
    assert(rpc_handle_mcp(&a, init_new, strlen(init_new), resp, sizeof resp) > 0);
    assert(strstr(resp, "\"protocolVersion\":\"2025-11-25\""));
    const char *note = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
    assert(rpc_handle_http(&a, "tok", "POST", "/api/v2/mcp", "Bearer tok", "", note, strlen(note), resp,
                           sizeof resp) == 202);
    assert(!resp[0]);
    assert(rpc_handle_http(&a, "tok", "GET", "/api/v2/mcp", "Bearer tok", "", "", 0, resp, sizeof resp) == 405);
    const char *ping = "{\"jsonrpc\":\"2.0\",\"id\":\"p\",\"method\":\"ping\"}";
    assert(rpc_handle_mcp(&a, ping, strlen(ping), resp, sizeof resp) > 0 && strstr(resp, "\"result\":{}"));
    assert(rpc_handle_mcp(&a, list, strlen(list), resp, sizeof resp) > 0);
    static const char *const tool_names[] = {"now_playing", "\"play\"", "\"pause\"", "\"next\"",
                                             "\"previous\"", "\"seek\"", "set_volume", "queue_list",
                                             "search_and_play", "inputSchema", "readOnlyHint"};
    for (size_t i = 0; i < sizeof tool_names / sizeof *tool_names; i++) assert(strstr(resp, tool_names[i]));
    json_t *listed = json_loads(resp, 0, NULL);
    assert(json_array_size(json_object_get(json_object_get(listed, "result"), "tools")) == 11);
    json_decref(listed);
#define CALL(tool, args) \
    "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"" tool "\",\"arguments\":" args "}}"
    a.playing = false;
    assert(rpc_handle_mcp(&a, CALL("play", "{}"), strlen(CALL("play", "{}")), resp, sizeof resp) > 0);
    assert(a.playing && strstr(resp, "\"isError\":false"));
    assert(rpc_handle_mcp(&a, CALL("play", "{}"), strlen(CALL("play", "{}")), resp, sizeof resp) > 0);
    assert(a.playing); // play while playing keeps playing
    assert(rpc_handle_mcp(&a, CALL("pause", "{}"), strlen(CALL("pause", "{}")), resp, sizeof resp) > 0);
    assert(!a.playing);
    assert(rpc_handle_mcp(&a, CALL("next", "{}"), strlen(CALL("next", "{}")), resp, sizeof resp) > 0);
    assert(last_action == NEXT);
    assert(rpc_handle_mcp(&a, CALL("previous", "{}"), strlen(CALL("previous", "{}")), resp, sizeof resp) > 0);
    assert(last_action == PREV);
    assert(rpc_handle_mcp(&a, CALL("seek", "{\"seconds\":50}"), strlen(CALL("seek", "{\"seconds\":50}")), resp,
                          sizeof resp) > 0);
    assert(last_action == SEEK && a.position == 50.0);
    assert(rpc_handle_mcp(&a, CALL("seek", "{\"seconds\":\"x\"}"), strlen(CALL("seek", "{\"seconds\":\"x\"}")),
                          resp, sizeof resp) > 0);
    assert(strstr(resp, "\"isError\":true"));
    assert(rpc_handle_mcp(&a, CALL("set_volume", "{\"volume\":3}"), strlen(CALL("set_volume", "{\"volume\":3}")),
                          resp, sizeof resp) > 0);
    assert(a.volume == 1.0);
    assert(rpc_handle_mcp(&a, CALL("queue_list", "{}"), strlen(CALL("queue_list", "{}")), resp, sizeof resp) > 0);
    assert(strstr(resp, "queue"));
    a.page = TOP;
    assert(rpc_handle_mcp(&a, CALL("search_and_play", "{\"query\":\"  Night Drive Synth Wave\"}"),
                          strlen(CALL("search_and_play", "{\"query\":\"  Night Drive Synth Wave\"}")), resp,
                          sizeof resp) > 0);
    assert(a.load_search && a.play_first && a.page == SEARCH && !strcmp(a.query, "Night Drive Synth Wave"));
    a.play_first = false;
    assert(rpc_handle_mcp(&a, CALL("search", "{\"query\":\"Neon\"}"), strlen(CALL("search", "{\"query\":\"Neon\"}")),
                          resp, sizeof resp) > 0);
    assert(!a.play_first && !strcmp(a.query, "Neon"));
    assert(rpc_handle_mcp(&a, CALL("search_and_play", "{\"query\":\"   \"}"),
                          strlen(CALL("search_and_play", "{\"query\":\"   \"}")), resp, sizeof resp) > 0);
    assert(strstr(resp, "\"isError\":true"));
    assert(rpc_handle_mcp(&a, CALL("playback_control", "{\"action\":\"toggle_repeat\"}"),
                          strlen(CALL("playback_control", "{\"action\":\"toggle_repeat\"}")), resp, sizeof resp) > 0);
    assert(last_action == REPEAT);
    assert(rpc_handle_mcp(&a, CALL("rm_rf", "{}"), strlen(CALL("rm_rf", "{}")), resp, sizeof resp) > 0);
    assert(strstr(resp, "-32602"));
    // Without a running Pear (the stdio bridge) tools explain how to start it.
    assert(rpc_handle_mcp(NULL, CALL("play", "{}"), strlen(CALL("play", "{}")), resp, sizeof resp) > 0);
    assert(strstr(resp, "\"isError\":true") && strstr(resp, "not running"));
    assert(rpc_handle_mcp(&a, "[1,2]", 5, resp, sizeof resp) > 0 && strstr(resp, "-32600"));
    assert(rpc_handle_mcp(&a, "{nope", 5, resp, sizeof resp) > 0 && strstr(resp, "-32700"));
    a.volume = 0.75;
    a.position = 100.0;

    // --- Access token file in the data dir ---
    char tok1[RPC_TOKEN_MAX], tok2[RPC_TOKEN_MAX], tokpath[PATH_MAX];
    snprintf(tokpath, sizeof tokpath, "%s/api-token", tmpdir);
    assert(rpc_token_load(tmpdir, NULL, tok1) && strlen(tok1) == 64);
    assert(strspn(tok1, "0123456789abcdef") == 64);
    struct stat sb;
    assert(!stat(tokpath, &sb) && (sb.st_mode & 0777) == 0600);
    assert(rpc_token_load(tmpdir, "", tok2) && !strcmp(tok1, tok2)); // stable across restarts
    assert(rpc_token_load(tmpdir, "my-custom-token", tok2) && !strcmp(tok2, "my-custom-token"));
    assert(rpc_token_load(tmpdir, NULL, tok2) && !strcmp(tok2, "my-custom-token")); // the bridge sees it
    int junk = open(tokpath, O_WRONLY | O_TRUNC);
    assert(junk >= 0 && write(junk, "bad token\n", 10) == 10);
    close(junk);
    assert(rpc_token_load(tmpdir, NULL, tok2) && strlen(tok2) == 64); // replaced, never empty
    assert(!rpc_token_valid("") && !rpc_token_valid("a b") && rpc_token_valid("abc"));
    unlink(tokpath);
    assert(!symlink("nonexistent", tokpath));
    assert(rpc_token_load(tmpdir, NULL, tok2) && strlen(tok2) == 64);
    assert(!lstat(tokpath, &sb) && S_ISREG(sb.st_mode)); // the link was replaced, not followed
    unlink(tokpath);

    assert(!mkfifo(tokpath, 0600));
    assert(!rpc_token_read(tmpdir, tok2));
    assert(!rpc_token_save(tmpdir, "x\ry"));
    assert(rpc_set_token(&a, "") && rpc_token_read(tmpdir, tok2) && strlen(tok2) == 64);
    assert(!chmod(tokpath, 0644) && !rpc_token_read(tmpdir, tok1));
    assert(rpc_token_load(tmpdir, NULL, tok1) && strcmp(tok1, tok2));
    unlink(tokpath);

    // --- Host / Origin / Sec-Fetch-Site checks (DNS rebinding, CSRF) ---
    struct rpc_link_state chk;
    rpc_link_init(&chk, 10767, "t");
    struct http_request hr;
    const char *good_req = "GET /api/v1/playback/active HTTP/1.1\r\nHost: 127.0.0.1:10767\r\n\r\n";
    assert(http_parse(good_req, strlen(good_req), 0, &hr) == HTTP_READY && rpc_check_request(&chk, &hr) == 0);
    const char *rebind = "GET / HTTP/1.1\r\nHost: attacker.example:10767\r\n\r\n";
    assert(http_parse(rebind, strlen(rebind), 0, &hr) == HTTP_READY && rpc_check_request(&chk, &hr) == 403);
    const char *cors = "POST / HTTP/1.1\r\nHost: 127.0.0.1:10767\r\nOrigin: https://evil.example\r\n\r\n";
    assert(http_parse(cors, strlen(cors), 0, &hr) == HTTP_READY && rpc_check_request(&chk, &hr) == 403);
    const char *same = "POST / HTTP/1.1\r\nHost: localhost:10767\r\nOrigin: http://localhost:10767\r\n\r\n";
    assert(http_parse(same, strlen(same), 0, &hr) == HTTP_READY && rpc_check_request(&chk, &hr) == 0);
    const char *site = "GET / HTTP/1.1\r\nHost: 127.0.0.1:10767\r\nSec-Fetch-Site: cross-site\r\n\r\n";
    assert(http_parse(site, strlen(site), 0, &hr) == HTTP_READY && rpc_check_request(&chk, &hr) == 403);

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
    // There is no tokenless mode, even for a client holding the token.
    assert(rpc_handle_http_state(&a, &st, "PUT", "/api/v1/link/public-api", "", "initial-secret",
                                 "{\"tokenRequired\":false}", 23, resp, sizeof resp, &ctype) == 403);
    assert(st.token_required);

    assert(rpc_handle_http_state(&a, &st, "POST", "/api/v1/link/public-api/rotate", "", "initial-secret",
                                 "{}", 2, resp, sizeof resp, &ctype) == 200);
    assert(strstr(resp, "\"rotated\":true"));
    assert(strlen(st.token) == 48 && strcmp(st.token, "initial-secret") != 0);
    assert(!strstr(resp, st.token) && !st.ticket[0]);
    assert(rpc_token_load(tmpdir, NULL, tok2) && !strcmp(tok2, st.token)); // saved for the bridge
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

    if (argc == 2 && !strcmp(argv[1], "--offline")) goto cleanup;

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
    ring_close(a.ring);

cleanup:
    cider_close(&a);

    char tbase[PATH_MAX];
    snprintf(tbase, sizeof tbase, "%s/themes", tmpdir);
    rmdir(tbase);
    unlink(tokpath);
    assert(!rmdir(tmpdir));

    (void)last_action;
    (void)last_value;
    puts("rpc: ok");
    return 0;
}
