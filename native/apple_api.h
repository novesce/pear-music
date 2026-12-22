// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_APPLE_API_H
#define PEAR_APPLE_API_H
#include "app.h"
#include <jansson.h>

enum { APPLE_START = 870, APPLE_END = 873 };
bool apple_api_toggle(struct app *);
// Explicit Save and connect. Credentials are read from absolute file paths,
// validated against Apple and saved to the shared desktop keyring only.
bool apple_api_import(struct app *, const char *developer_path, const char *team_id, const char *key_id,
                      const char *user_path);
bool apple_api_enabled(const struct app *);
const char *apple_api_status(const struct app *);
bool apple_api_event(struct app *, uint64_t tag, int result, bool more);
void apple_api_close(struct app *);
bool apple_api_collection(struct app *, const char *route, unsigned offset,
                          void (*done)(void *, json_t *), void *opaque);
bool apple_api_fetch(struct app *, const char *public_url, int request, unsigned version);

// Private interface to net.c. GET only. Borrowed headers and the private
// response buffer are owned by the connection until completion/cancellation.
struct curl_slist;
enum { APPLE_LIBRARY = -4, APPLE_MAX = 5 * MIB };
bool apple_api_safe_get(const char *url, int request, bool personal);
bool net_apple_get(struct app *, const char *url, int request, unsigned version,
                   struct curl_slist *headers, unsigned char *library);
void net_apple_cancel(struct app *);
void apple_api_received(struct app *, int request, unsigned version, long status, unsigned char *data,
                        size_t len);

// Validated Apple Music rating ("Suggest Less" = -1, Love = 1, Clear = 0) and
// private cloud playlist editing request builders (strictly scoped allowlist).
bool apple_api_rating_request(const char *song_id, int rating, char *url_out, size_t url_cap,
                              char *method_out, size_t method_cap, char *body_out, size_t body_cap);
bool apple_api_playlist_rename_request(const char *playlist_id, const char *new_name, char *url_out,
                                       size_t url_cap, char *body_out, size_t body_cap);
bool apple_api_playlist_remove_request(const char *playlist_id, const char *track_id, char *url_out,
                                       size_t url_cap);
// Build one complete Apple PUT payload in caller-owned storage (up to LIST_MAX
// unique IDs). The original-order precondition stays local to Session.js.
bool apple_api_playlist_reorder_request(const char *playlist_id, const char *const *track_ids, size_t count,
                                        char *url_out, size_t url_cap, char *body_out, size_t body_cap);
#endif
