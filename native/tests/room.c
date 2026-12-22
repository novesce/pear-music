// SPDX-License-Identifier: GPL-3.0-only
// Private loopback socket, mock actions and generated metadata only.
#include "app.h"
#include "room.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <jansson.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/syscall.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

// Simulate interfaces and peers without reading the host network or opening
// any external socket. The kernel sees only 127.0.0.1, even for LAN tests.
static const char *mock_host = "192.168.8.10", *mock_peer = "192.168.8.33";
static bool lan;
static struct ifaddrs interfaces[8];
static struct sockaddr_in ip[8], mask;
int getifaddrs(struct ifaddrs **result) {
    const char *items[] = {"127.0.0.1", "0.0.0.0",    "203.0.113.5", "172.15.2.3",
                           mock_host,   "172.16.1.2", "10.0.0.2",    mock_host};
    mask = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(0xffffff00u)};
    for (int i = 0; i < 8; i++) {
        ip[i].sin_family = AF_INET;
        assert(inet_pton(AF_INET, items[i], &ip[i].sin_addr) == 1);
        interfaces[i] = (struct ifaddrs){.ifa_flags = IFF_UP,
                                         .ifa_addr = (struct sockaddr *)&ip[i],
                                         .ifa_netmask = (struct sockaddr *)&mask,
                                         .ifa_next = i == 7 ? NULL : interfaces + i + 1};
    }
    *result = interfaces;
    return 0;
}
void freeifaddrs(struct ifaddrs *list) { assert(list == interfaces); }
int bind(int fd, const struct sockaddr *addr, socklen_t len) {
    assert(len == sizeof(struct sockaddr_in) && addr->sa_family == AF_INET);
    struct sockaddr_in safe = *(const struct sockaddr_in *)addr;
    assert(safe.sin_addr.s_addr == (lan ? inet_addr(mock_host) : htonl(INADDR_LOOPBACK)));
    safe.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return (int)syscall(SYS_bind, fd, &safe, len);
}
int getpeername(int fd, struct sockaddr *addr, socklen_t *len) {
    int rc = (int)syscall(SYS_getpeername, fd, addr, len);
    if (!rc && lan) {
        assert(*len == sizeof(struct sockaddr_in));
        assert(inet_pton(AF_INET, mock_peer, &((struct sockaddr_in *)addr)->sin_addr) == 1);
    }
    return rc;
}
static int calls;
static enum action last;
void player_action(struct app *a, enum action action, double position) {
    if (action == DEQUEUE) {
        assert(position == 0);
        a->tabs[QUEUE].n--;
    }
    if (action == SEEK) assert(position == .5);
    last = action;
    calls++;
}
static struct app a;
static unsigned port;
static char reply[16384];
static void pump(void) {
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a.ring, &tag, &result, &more, true) == 1 && tag >= 720 && tag < 750);
    room_event(&a, tag, result, more);
}
static int request(const char *what, const char *key, const char *extra) {
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    assert(fd >= 0 && !connect(fd, (void *)&addr, sizeof addr));
    char query[1024];
    int length = snprintf(query, sizeof query,
                          "%s HTTP/1.1\r\nHost: %s:%u\r\n"
                          "%s%s%s%s\r\n",
                          what, lan ? mock_host : "127.0.0.1", port, key ? "X-Pear-Key: " : "",
                          key ? key : "", key ? "\r\n" : "", extra);
    assert(length > 7 && length < (int)sizeof query);
    assert(send(fd, query, 7, MSG_NOSIGNAL) == 7);
    pump(); // accept
    pump(); // incomplete request
    assert(send(fd, query + 7, length - 7, MSG_NOSIGNAL) == length - 7);
    size_t used = 0;
    for (;;) {
        ssize_t n = recv(fd, reply + used, sizeof reply - used - 1, MSG_DONTWAIT);
        if (!n) break;
        if (n < 0) {
            assert(errno == EAGAIN);
            pump();
        } else used += (size_t)n;
    }
    close(fd);
    reply[used] = 0;
    int code = 0;
    assert(sscanf(reply, "HTTP/1.1 %d", &code) == 1);
    return code;
}
static json_t *body(void) {
    char *text = strstr(reply, "\r\n\r\n");
    assert(text);
    json_t *obj = json_loads(text + 4, JSON_REJECT_DUPLICATES, NULL);
    assert(obj);
    return obj;
}
static void reject_peer(const char *peer) {
    mock_peer = peer;
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    assert(fd >= 0 && !connect(fd, (void *)&addr, sizeof addr));
    pump();
    char one;
    assert(recv(fd, &one, 1, MSG_DONTWAIT) == 0);
    close(fd);
    mock_peer = "192.168.8.33";
}
static unsigned lookups, approvals;
static bool full;
static unsigned version;
static bool public_lookup(struct app *app, const char *url, int action, unsigned ticket) {
    assert(app == &a && action == ROOM_LOOKUP && ticket > 0);
    assert(!strcmp(url, "https://itunes.apple.com/lookup?id=13579&country=us") ||
           !strcmp(url, "https://itunes.apple.com/lookup?id=22222&country=us"));
    version = ticket;
    ++lookups;
    return true;
}
static bool host_queue(struct app *app, const struct song *song) {
    assert(app == &a && !song->path && !song->video && !*song->collection);
    assert(!strcmp(song->id, "13579") && !strcmp(song->name, "Verified track") &&
           !strcmp(song->artist, "Artist") && !strcmp(song->album, "Album") &&
           song->duration == 123 && !*song->art);
    if (full) return false;
    ++approvals;
    return true;
}
static void lookup_response(unsigned tag, const char *text) {
    room_received(&a, tag, (const unsigned char *)text, strlen(text));
}
static int suggest(const char *origin, const char *token, const char *song) {
    char extra[660];
    snprintf(extra, sizeof extra, "%sX-Pear-Song: %s\r\n", origin, song);
    return request("POST /suggest", token, extra);
}
static const char *verified =
    "{\"resultCount\":1,\"results\":[{\"kind\":\"song\","
    "\"wrapperType\":\"track\",\"trackId\":13579,\"trackName\":\"Verified track\","
    "\"artistName\":\"Artist\",\"collectionName\":\"Album\",\"trackTimeMillis\":123400,"
    "\"artworkUrl100\":\"https://other.invalid/private\"}]}";
static void requests(const char *origin, const char *token) {
    int controls = calls;
    uint32_t rev = room_revision(&a);
    assert(!room_controls(&a) && !room_request_count(&a));
    assert(!room_request_at(&a, -1) && !room_request_at(&a, 0));
    assert(request("POST /toggle", token, origin) == 403);
    assert(request("POST /approve", token, origin) == 403);
    assert(request("GET /suggest", token, origin) == 403);
    assert(suggest("", token, "13579") == 403 && suggest(origin, "bad", "13579") == 403);
    const char *bad[] = {"0",
                         "012",
                         "12a",
                         "100000000000000000000",
                         "http://music.apple.com/song/13579",
                         "https://music.apple.com.evil/song/13579",
                         "https://user@music.apple.com/song/13579",
                         "https://music.apple.com/album/12345",
                         "https://music.apple.com/us/album/name/123?i=222&i=333",
                         "https://music.apple.com/jp/song/123?i=222",
                         "https://music.apple.com/us/music-video/a/123",
                         "https://music.apple.com/us/playlist/test/123?i=13579",
                         "file:///tmp/private"};
    for (size_t i = 0; i < LEN(bad); ++i)
        assert(suggest(origin, token, bad[i]) == 400);
    assert(!room_request_count(&a) && room_revision(&a) == rev);
    assert(suggest(origin, token, "https://music.apple.com/us/album/a/123?i=13579&at=private") ==
           200);
    assert(suggest(origin, token, "13579") == 409);
    assert(suggest(origin, token, "https://music.apple.com/jp/song/title/22222/") == 200);
    assert(!lookups && !approvals && calls == controls && room_request_count(&a) == 2);
    assert(request("GET /state", token, "") == 200 && strstr(reply, "\"controls\":false") &&
           strstr(reply, "\"suggestions\":[\"13579\",\"22222\"]") && !strstr(reply, "at=private"));
    int first = room_request_at(&a, 0)->ticket, second = room_request_at(&a, 1)->ticket;
    assert(first != second && room_revision(&a) != rev);
    assert(!room_approve(&a, first, host_queue));
    COPY(a.market, "us");
    a.offline = true;
    assert(!room_verify(&a, first, public_lookup));
    a.offline = false;
    assert(room_verify(&a, second, public_lookup) && !room_verify(&a, first, public_lookup));
    assert(room_request_at(&a, 1)->checking);
    unsigned stale = version;
    assert(room_reject(&a, second) && !room_reject(&a, second));
    assert(room_verify(&a, first, public_lookup));
    lookup_response(stale, verified);
    assert(room_request_at(&a, 0)->checking && !room_approve(&a, first, host_queue));
    lookup_response(version, "{\"resultCount\":1,\"results\":[{\"kind\":\"song\","
                             "\"wrapperType\":\"track\",\"trackId\":224,\"artistName\":\"Bad\","
                             "\"trackName\":\"Wrong ID\"}]}");
    assert(room_request_at(&a, 0)->failed && !room_approve(&a, first, host_queue));
    assert(room_verify(&a, first, public_lookup));
    lookup_response(version, "{\"resultCount\":1,\"results\":[{\"kind\":\"music-video\","
                             "\"wrapperType\":\"track\",\"trackId\":13579,\"artistName\":\"Bad\","
                             "\"trackName\":\"Video\"}]}");
    assert(!room_approve(&a, first, host_queue));
    assert(room_verify(&a, first, public_lookup));
    lookup_response(version, verified);
    assert(room_request_at(&a, 0)->verified && !approvals);
    COPY(a.market, "jp");
    assert(!room_approve(&a, first, host_queue));
    COPY(a.market, "us");
    assert(room_verify(&a, first, public_lookup));
    lookup_response(version, verified);
    full = true;
    assert(!room_approve(&a, first, host_queue) && room_request_count(&a) == 1);
    full = false;
    assert(room_approve(&a, first, host_queue) && !room_request_count(&a));
    assert(!room_approve(&a, first, host_queue) && approvals == 1);
    assert(suggest(origin, token, "13579") == 200 && suggest(origin, token, "44444") == 200);
    assert(suggest(origin, token, "55555") == 429 && calls == controls);
    assert(room_verify(&a, room_request_at(&a, 0)->ticket, public_lookup));
    assert(room_request_at(&a, 0)->ticket != first && !room_reject(&a, first));
}
static void lan_only(void) {
    char list[ROOM_LAN_MAX][16], origin[128], key[65], token[65];
    assert(room_addresses(list) == 3 && !strcmp(list[0], mock_host));
    assert(!room_start_lan(&a, "0.0.0.0") && !room_start_lan(&a, "127.0.0.1") &&
           !room_start_lan(&a, "10.0.0.10") && !room_start_lan(&a, "203.0.113.5"));
    a.guest = true;
    assert(!room_start_lan(&a, mock_host));
    a.guest = false;
    lan = true;
    assert(room_start_lan(&a, mock_host) && room_lan(&a));
    assert(sscanf(room_url(&a), "http://192.168.8.10:%u/#%64s", &port, key) == 2);
    snprintf(origin, sizeof origin, "Origin: http://%s:%u\r\n", mock_host, port);
    reject_peer("192.168.7.99");
    reject_peer("203.0.113.5");
    assert(request("POST /join", key, origin) == 200);
    json_t *join = body();
    COPY(token, json_string_value(json_object_get(join, "key")));
    json_decref(join);
    assert(strlen(token) == 64 && !*room_url(&a));
    reject_peer("192.168.8.44");
    assert(request("GET /state", token, "") == 200 && !strstr(reply, "title\\") &&
           !strstr(reply, "Test &") && strstr(reply, "Private track") &&
           strstr(reply, "\"edit\":false"));
    assert(request("POST /remove", token, origin) == 403 &&
           request("POST /volume", token, origin) == 403);
    requests(origin, token);
    room_enable_controls(&a, true);
    assert(room_controls(&a) && request("POST /remove", token, origin) == 403);
    a.remote = true;
    a.current.path = NULL;
    COPY(a.current.id, "12345");
    COPY(a.current.name, "Catalog track");
    assert(request("GET /state", token, "") == 200 && strstr(reply, "Catalog track"));
    char slider[210];
    snprintf(slider, sizeof slider, "%sX-Pear-Index: 150\r\nX-Pear-Song: 99999\r\n", origin);
    assert(request("POST /seek", token, slider) == 409);
    snprintf(slider, sizeof slider, "%sX-Pear-Index: 150\r\nX-Pear-Song: 12345\r\n", origin);
    assert(request("POST /seek", token, slider) == 200 && last == SEEK);
    room_stop(&a);
    lookup_response(version, verified);
    assert(!room_lan(&a) && !room_controls(&a) && !room_request_count(&a));
    assert(approvals == 1);
    lan = false;
}
static int request_body(const char *what, const char *key, const char *extra, const char *payload) {
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    assert(fd >= 0 && !connect(fd, (void *)&addr, sizeof addr));
    char query[2048];
    size_t blen = payload ? strlen(payload) : 0;
    char cl[64] = "";
    if (blen) snprintf(cl, sizeof cl, "Content-Type: application/json\r\nContent-Length: %zu\r\n", blen);
    int length = snprintf(query, sizeof query,
                          "%s HTTP/1.1\r\nHost: %s:%u\r\n"
                          "%s%s%s%s%s\r\n%s",
                          what, lan ? mock_host : "127.0.0.1", port, key ? "X-Pear-Key: " : "",
                          key ? key : "", key ? "\r\n" : "", extra, cl, payload ? payload : "");
    assert(length > 7 && length < (int)sizeof query);
    assert(send(fd, query, 7, MSG_NOSIGNAL) == 7);
    pump(); // accept
    pump(); // incomplete request
    assert(send(fd, query + 7, (size_t)(length - 7), MSG_NOSIGNAL) == length - 7);
    size_t used = 0;
    for (;;) {
        ssize_t n = recv(fd, reply + used, sizeof reply - used - 1, MSG_DONTWAIT);
        if (!n) break;
        if (n < 0) {
            assert(errno == EAGAIN);
            pump();
        } else used += (size_t)n;
    }
    close(fd);
    reply[used] = 0;
    int code = 0;
    assert(sscanf(reply, "HTTP/1.1 %d", &code) == 1);
    return code;
}

static void listening_party_upgrades(void) {
    // Relay URL validation
    assert(room_relay_url_valid(""));
    assert(room_relay_url_valid("https://relay.example.org/pear"));
    assert(room_relay_url_valid("wss://relay.example.org:8443/ws"));
    assert(room_relay_url_valid("http://127.0.0.1:9000/relay"));
    assert(room_relay_url_valid("ws://localhost:9000/ws"));
    assert(!room_relay_url_valid("http://relay.example.org/insecure"));
    assert(!room_relay_url_valid("ws://relay.example.org/insecure"));
    assert(!room_relay_url_valid("https://user:pass@relay.example.org/"));
    assert(!room_relay_url_valid("https://relay.example.org/a b"));
    assert(!room_relay_url_valid("ftp://relay.example.org/"));
    assert(!room_set_relay_url(&a, "http://evil.invalid"));
    assert(room_set_relay_url(&a, "https://relay.pear.example/v1"));
    assert(!strcmp(room_relay_url(&a), "https://relay.pear.example/v1"));

    lan = true;
    assert(room_start_lan(&a, mock_host) && room_lan(&a));
    assert(strlen(room_id(&a)) == 32 && strlen(room_host_token(&a)) == 64);
    char key[65], origin[128];
    assert(sscanf(room_url(&a), "http://192.168.8.10:%u/#%64s", &port, key) == 2);
    snprintf(origin, sizeof origin, "Origin: http://%s:%u\r\n", mock_host, port);

    // Format and parse pear://room/... and cider://party/... invite links
    char pear_uri[512], cider_uri[512];
    assert(room_format_invite(&a, false, key, pear_uri, sizeof pear_uri));
    assert(room_format_invite(&a, true, key, cider_uri, sizeof cider_uri));
    assert(!strncmp(pear_uri, "pear://room/", 12) && strstr(pear_uri, "relay=https://relay.pear.example/v1"));
    assert(!strncmp(cider_uri, "cider://party/", 14));
    struct room_invite inv;
    assert(room_parse_invite(pear_uri, &inv) && !inv.is_cider);
    assert(!strcmp(inv.room_id, room_id(&a)) && !strcmp(inv.host, mock_host) && inv.port == port &&
           !strcmp(inv.token, key) && !strcmp(inv.relay_url, "https://relay.pear.example/v1"));
    assert(room_parse_invite(cider_uri, &inv) && inv.is_cider && !strcmp(inv.token, key));
    assert(!room_parse_invite("https://evil.example/room/abc?token=0123456789abcdef", &inv));
    assert(!room_parse_invite("pear://room/../etc?host=127.0.0.1:80&token=0123456789abcdef", &inv));
    assert(!room_parse_invite("pear://room/abcd1234?host=127.0.0.1:80&token=short", &inv));

    // Update settings via POST /settings using host bearer token
    const char *host_tok = room_host_token(&a);
    char bearer[128];
    snprintf(bearer, sizeof bearer, "%sAuthorization: Bearer %s\r\n", origin, host_tok);
    assert(request_body("POST /settings", NULL, bearer,
                        "{\"title\":\"Friday Synth Night\",\"maxListeners\":3,"
                        "\"allowRequests\":true,\"autoApprove\":false,"
                        "\"requireApproval\":true,\"private\":false,\"unlisted\":true}") == 200);
    struct room_settings st;
    room_get_settings(&a, &st);
    assert(!strcmp(st.title, "Friday Synth Night") && st.max_listeners == 3 && !st.is_private &&
           st.unlisted && st.allow_requests);

    // Mint a multi-use guest join token via POST /token
    assert(request_body("POST /token", NULL, bearer, "{\"ttl\":600,\"maxUses\":4}") == 200);
    json_t *tj = body();
    char guest_tok[65];
    COPY(guest_tok, json_string_value(json_object_get(tj, "token")));
    assert(strlen(guest_tok) == 64);
    assert(strstr(json_string_value(json_object_get(tj, "inviteUrl")), "pear://room/"));
    assert(strstr(json_string_value(json_object_get(tj, "ciderUrl")), "cider://party/"));
    json_decref(tj);

    // Join Guest 1 (Alice) from .33, Guest 2 (Bob) from .44, and Guest 3 (Cara) from .55
    mock_peer = "192.168.8.33";
    assert(request_body("POST /join", guest_tok, origin, "{\"name\":\"Alice\"}") == 200);
    json_t *j1 = body();
    char tok1[65], pid1[33];
    COPY(tok1, json_string_value(json_object_get(j1, "key")));
    COPY(pid1, json_string_value(json_object_get(j1, "peerId")));
    json_decref(j1);

    mock_peer = "192.168.8.44";
    assert(request_body("POST /join", guest_tok, origin, "{\"name\":\"Bob\"}") == 200);
    json_t *j2 = body();
    char tok2[65], pid2[33];
    COPY(tok2, json_string_value(json_object_get(j2, "key")));
    COPY(pid2, json_string_value(json_object_get(j2, "peerId")));
    json_decref(j2);

    mock_peer = "192.168.8.55";
    assert(request_body("POST /join", guest_tok, origin, "{\"name\":\"Cara\"}") == 200);
    json_t *j3 = body();
    char tok3[65], pid3[33];
    COPY(tok3, json_string_value(json_object_get(j3, "key")));
    COPY(pid3, json_string_value(json_object_get(j3, "peerId")));
    json_decref(j3);

    // 4th guest hits maxListeners=3 capacity limit (429)
    mock_peer = "192.168.8.66";
    assert(request_body("POST /join", guest_tok, origin, "{\"name\":\"Dan\"}") == 429);

    assert(room_peer_count(&a) == 3);
    assert(!strcmp(room_peer_at(&a, 0)->name, "Alice"));
    assert(!strcmp(room_peer_at(&a, 1)->name, "Bob"));
    assert(!strcmp(room_peer_at(&a, 2)->name, "Cara"));
    assert(room_peer_at(&a, 0)->joined_at > 0 && room_peer_at(&a, 0)->last_seen > 0);

    // Members can read GET /settings
    mock_peer = "192.168.8.33";
    assert(request("GET /settings", tok1, "") == 200 && strstr(reply, "Friday Synth Night"));

    // Host kicks Guest 3 (Cara) via POST /kick and Cara immediately gets 403
    char kick_body[96];
    snprintf(kick_body, sizeof kick_body, "{\"peerId\":\"%s\"}", pid3);
    mock_peer = "192.168.8.10";
    assert(request_body("POST /kick", NULL, bearer, kick_body) == 200);
    assert(room_peer_count(&a) == 2);
    mock_peer = "192.168.8.55";
    assert(request("GET /state", tok3, "") == 403);

    // Guests cannot call host admin endpoints
    assert(request_body("POST /kick", tok1, origin, "{\"peerId\":\"fake\"}") == 403);
    assert(request_body("POST /settings", tok1, origin, "{\"maxListeners\":1}") == 403);

    // Relay JSON payload includes participants and settings
    char relay_json[4096];
    assert(room_build_relay_payload(&a, relay_json, sizeof relay_json) > 0);
    assert(strstr(relay_json, "Friday Synth Night") && strstr(relay_json, "Alice") &&
           strstr(relay_json, "Bob"));

    // Disable guest requests via settings and confirm /suggest is rejected
    assert(request_body("POST /settings", NULL, bearer, "{\"allowRequests\":false}") == 200);
    mock_peer = "192.168.8.33";
    assert(suggest(origin, tok1, "13579") == 403);

    // Guest 1 leaves gracefully via POST /leave
    assert(request("POST /leave", tok1, origin) == 200);
    assert(room_peer_count(&a) == 1);
    assert(request("GET /state", tok1, "") == 403);

    // Host kicks/bans Guest 2 via POST /ban
    char ban_body[96];
    snprintf(ban_body, sizeof ban_body, "{\"peerId\":\"%s\"}", pid2);
    mock_peer = "192.168.8.10";
    assert(request_body("POST /ban", NULL, bearer, ban_body) == 200);
    assert(room_peer_count(&a) == 0 && room_ban_count(&a) == 1);
    // Banned IP .44 is rejected immediately
    reject_peer("192.168.8.44");
    assert(room_unban(&a, pid2) && room_ban_count(&a) == 0);

    // Revoke token and verify join fails
    assert(room_revoke_token(&a, guest_tok));
    mock_peer = "192.168.8.44";
    assert(request_body("POST /join", guest_tok, origin, "{\"name\":\"Bob\"}") == 403);

    room_stop(&a);
    // Relay URL persists across room_stop
    assert(!strcmp(room_relay_url(&a), "https://relay.pear.example/v1"));
    assert(room_set_relay_url(&a, ""));
    lan = false;
}

int main(void) {
    assert(lists_init(&a));
    assert(restrict_self());
    a.storage = area_new(1024 * 1024, true);
    a.ring = ring_open(false);
    assert(a.ring && ring_timeout(a.ring, 8000, TEST_END, false));
    assert(!room_active(&a) && !*room_url(&a));
    assert(room_start(&a) && room_active(&a) && !room_start(&a));
    char key[65], session[65], origin[96];
    assert(sscanf(room_url(&a), "http://127.0.0.1:%u/#%64s", &port, key) == 2);
    assert(port > 0 && port <= 65535 && strlen(key) == 64);
    snprintf(origin, sizeof origin, "Origin: http://127.0.0.1:%u\r\n", port);
    assert(request("GET /", NULL, "") == 200 && strstr(reply, "Listening room") &&
           strstr(reply, "Request a song") && !strstr(reply, key));
    assert(request("GET /state", NULL, "") == 403);
    assert(request("POST /join", key, "Origin: https://example.invalid\r\n") == 403);
    assert(request("POST /join", key, origin) == 200 && !*room_url(&a));
    json_t *joined = body();
    COPY(session, json_string_value(json_object_get(joined, "key")));
    json_decref(joined);
    assert(strlen(session) == 64 && strcmp(session, key));
    assert(request("POST /join", key, origin) == 403);
    assert(request("GET /state", key, "") == 403);
    assert(request("POST /toggle", session, "") == 403);
    assert(request("POST /volume", session, origin) == 403 && calls == 0);
    a.have_song = a.playing = true;
    a.duration = 300;
    a.position = 75;
    a.current.path = "/music/private-path";
    COPY(a.current.name, "Test & \"title\"");
    a.tabs[QUEUE].n = 12;
    for (int i = 0; i < 12; i++)
        a.tabs[QUEUE].songs[i] = a.current;
    assert(request("GET /state?from=8", session, "") == 200 && !strstr(reply, "private-path"));
    json_t *s = body();
    assert(json_is_true(json_object_get(s, "playing")));
    assert(json_real_value(json_object_get(s, "progress")) == .25);
    assert(json_array_size(json_object_get(s, "queue")) == 4);
    int revision = (int)json_integer_value(json_object_get(s, "revision"));
    json_decref(s);
    char edit[200];
    snprintf(edit, sizeof edit, "%sX-Pear-Index: 0\r\nX-Pear-Revision: %d\r\n", origin, revision);
    room_enable_controls(&a, false);
    assert(request("POST /remove", session, edit) == 403 &&
           request("POST /stop", session, origin) == 403);
    room_enable_controls(&a, true);
    assert(request("POST /remove", session, edit) == 409);
    assert(request("GET /state", session, "") == 200);
    s = body();
    revision = (int)json_integer_value(json_object_get(s, "revision"));
    json_decref(s);
    snprintf(edit, sizeof edit, "%sX-Pear-Index: 0\r\nX-Pear-Revision: %d\r\n", origin, revision);
    assert(request("POST /remove", session, edit) == 200 && calls == 1 && last == DEQUEUE);
    assert(request("POST /remove", session, edit) == 409 && calls == 1);
    usleep(270000);
    assert(request("POST /toggle", session, origin) == 200 && last == PLAY);
    room_stop(&a);
    assert(!room_active(&a) && !*room_url(&a));
    assert(room_start(&a) && !strstr(room_url(&a), key));
    assert(sscanf(room_url(&a), "http://127.0.0.1:%u/", &port) == 1);
    assert(request("GET /state", session, "") == 403);
    room_event(&a, 721, -ETIME, false);
    assert(!room_active(&a));
    room_stop(&a);
    lan_only();
    listening_party_upgrades();
    ring_close(a.ring);
    area_free(&a.storage);
    puts("Listening room loopback, simulated LAN, one-use invitation, moderated song requests, queue "
         "and expiry "
         "passed.");
}
