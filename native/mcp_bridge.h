// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_MCP_BRIDGE_H
#define PEAR_MCP_BRIDGE_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <sys/un.h>

// `pear-native --mcp`: MCP over stdio for AI apps that start a local process
// (Claude Desktop, or Claude Code's stdio transport). Each JSON-RPC line is
// posted to the running Pear's /api/v2/mcp via a same-user Unix socket with the token from
// Pear's data dir, and Pear's answer is written back as one line. When Pear
// is not running, initialize and tools/list are answered here so the app can
// still start, and tool calls say how to turn Pear's API on.
enum { MCP_LINE_MAX = 12288 };
socklen_t mcp_bridge_address(struct sockaddr_un *, uint16_t port);
bool mcp_bridge_peer(int fd);
int mcp_bridge_main(void);
int mcp_bridge_run(int in, int out, const char *root, uint16_t port);
// The status of an HTTP response, or -1. body points into buf.
int mcp_bridge_response(const char *buf, size_t len, const char **body, size_t *body_len);
#endif
