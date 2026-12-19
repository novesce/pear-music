// SPDX-License-Identifier: GPL-3.0-only
#include "rpc.h"
#include "app.h"
#include "deeplink.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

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
bool deeplink_open(struct app *a, const char *url) {
    (void)a;
    return url && !strncmp(url, "pear://", 7);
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

    struct app a = {0};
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

    (void)last_action;
    (void)last_value;
    puts("rpc: ok");
    return 0;
}
