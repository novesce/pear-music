// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_ROOM_H
#define PEAR_NATIVE_ROOM_H
#include "app.h"
enum { ROOM_LAN_MAX = 8, ROOM_LOOKUP = ART + 2, ROOM_REQUEST_MAX = 20 };
struct room_request {
    int ticket;
    char id[21], market[3];
    bool checking, verified, failed;
    struct song track;
};
bool room_start(struct app *);
// Enumerate active private IPv4 addresses. LAN sharing requires explicit
// confirmation of a particular address and never binds a wildcard socket.
int room_addresses(char addresses[ROOM_LAN_MAX][16]);
bool room_start_lan(struct app *, const char *address);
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
#endif
