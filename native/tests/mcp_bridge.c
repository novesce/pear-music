// SPDX-License-Identifier: GPL-3.0-only
#include "mcp_bridge.h"
#include "rpc.h"
#include "rpc_stubs.h"
#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// A missing token forces the in-process fallback. No sockets or user profile.
int main(void) {
    char root[] = "./pear-bridge-XXXXXX";
    assert(mkdtemp(root));
    FILE *in = fdopen(memfd_create("input", 0), "w+");
    FILE *out = fdopen(memfd_create("output", 0), "w+");
    assert(in && out);
    fputs("\n{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}\r\n"
          "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n"
          "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}\n"
          "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"next\"}}\n", in);
    for (int i = 0; i <= MCP_LINE_MAX; ++i) fputc('x', in);
    fputs("\n{bad}\n{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"ping\"}", in);
    rewind(in);
    assert(!mcp_bridge_run(fileno(in), fileno(out), root, 1));
    rewind(out);
    char buf[16384];
    const char *expected[] = {"protocolVersion", "search_and_play", "not running", "too large",
                              "-32700", "\"id\":4"};
    for (size_t i = 0; i < LEN(expected); i++) {
        assert(fgets(buf, sizeof buf, out) && strstr(buf, expected[i]));
        json_t *obj = json_loads(buf, JSON_REJECT_DUPLICATES, NULL);
        assert(json_is_object(obj));
        json_decref(obj);
    }
    assert(!fgets(buf, sizeof buf, out));
    fclose(in);
    fclose(out);
    assert(!rmdir(root));

    const char *body;
    size_t n;
#define RESPONSE(s) mcp_bridge_response(s, sizeof(s) - 1, &body, &n)
    assert(RESPONSE("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}") == 200);
    assert(n == 2 && !memcmp(body, "{}", 2));
    assert(RESPONSE("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n") == 401);
    assert(RESPONSE("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\n{}") < 0);
    assert(RESPONSE("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Length: 2\r\n\r\n{}") < 0);
    assert(RESPONSE("HTTP/1.1 200 OK\r\n\r\n{}") < 0);
    assert(RESPONSE("x") < 0);
    struct sockaddr_un sa;
    assert(mcp_bridge_address(&sa, 1) < sizeof sa && sa.sun_family == AF_UNIX && !sa.sun_path[0]);
    puts("mcp_bridge: ok");
}
