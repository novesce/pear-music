// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_ROOM_H
#define PEAR_NATIVE_ROOM_H
#include "app.h"
enum {
    ROOM_LAN_MAX = 8,
    ROOM_LOOKUP = ART + 2,
    ROOM_REQUEST_MAX = 20,
    ROOM_PEER_MAX = 16,
    ROOM_BAN_MAX = 32,
    ROOM_TOKEN_MAX = 8,
    ROOM_TAG_EXTRA_START = 16600,
    ROOM_TAG_EXTRA_END = 16649
};
struct room_request {
    int ticket;
    char id[21], market[3];
    bool checking, verified, failed;
    struct song track;
};
struct room_peer {
    char peer_id[33];
    char name[64];
    uint32_t addr;
    int64_t joined_at;
    int64_t last_seen;
    bool active;
    bool is_host;
};
struct room_settings {
    char title[96];
    int max_listeners;
    bool allow_requests;
    bool auto_approve;
    bool require_approval;
    bool is_private;
    bool unlisted;
};
struct room_invite {
    char room_id[65];
    char host[128];
    uint16_t port;
    char token[65];
    char relay_url[256];
    bool is_cider;
};

bool room_start(struct app *);
// Enumerate active private IPv4 (RFC 1918 + Tailscale/WireGuard CGNAT) addresses.
// LAN sharing requires explicit confirmation of a particular address and never binds a wildcard socket.
int room_addresses(char addresses[ROOM_LAN_MAX][16]);
bool room_start_lan(struct app *, const char *address);
// The same trusted-network rules for other LAN pages (the phone remote).
bool room_lan_address(const char *address, uint32_t *addr, uint32_t *mask);
bool room_lan_peer(uint32_t bound, uint32_t mask, uint32_t peer);
bool room_lan(const struct app *);
bool room_controls(const struct app *);
void room_enable_controls(struct app *, bool);
uint32_t room_revision(const struct app *);
int room_request_count(const struct app *);
// Menu actions must retain the ticket rather than the position or pointer.
const struct room_request *room_request_at(const struct app *, int index);
bool room_verify(struct app *, int ticket, bool (*get)(struct app *, const char *, int, unsigned));
void room_received(struct app *, unsigned version, const unsigned char *data, size_t length);
bool room_approve(struct app *, int ticket, bool (*enqueue)(struct app *, const struct song *));
bool room_reject(struct app *, int ticket);
void room_stop(struct app *);
bool room_active(const struct app *);
// Empty once the one-time invitation has been redeemed or the room closed.
const char *room_url(const struct app *);
void room_event(struct app *, uint64_t tag, int result, bool more);

// Listening Party upgrades: bearer tokens, participant roster, kick/ban, settings, invites & relay.
const char *room_id(const struct app *);
const char *room_host_token(const struct app *);
bool room_mint_token(struct app *, int ttl_seconds, int max_uses, char out[65]);
bool room_revoke_token(struct app *, const char *token);
int room_peer_count(const struct app *);
const struct room_peer *room_peer_at(const struct app *, int index);
bool room_kick(struct app *, const char *peer_id);
bool room_ban(struct app *, const char *peer_id);
bool room_unban(struct app *, const char *peer_id);
int room_ban_count(const struct app *);
bool room_leave(struct app *, const char *peer_id);
void room_get_settings(const struct app *, struct room_settings *out);
bool room_set_settings(struct app *, const struct room_settings *in);
bool room_relay_url_valid(const char *url);
bool room_set_relay_url(struct app *, const char *url);
const char *room_relay_url(const struct app *);
bool room_format_invite(const struct app *, bool cider_scheme, const char *token, char *out,
                        size_t cap);
bool room_parse_invite(const char *uri, struct room_invite *out);
int room_build_relay_payload(const struct app *, char *out, size_t cap);
#endif
