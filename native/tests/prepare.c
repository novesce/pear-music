// SPDX-License-Identifier: GPL-3.0-only
// Model replies at the verified BiDi boundary. No browser, account or audio.
#include "../firefox.c"
#include <assert.h>

static bool hold_frame;
static size_t unsent;

CURLcode __wrap_curl_ws_send(CURL *ws, const void *data, size_t len, size_t *sent, curl_off_t size,
                             unsigned flags) {
    (void)ws;
    (void)size;
    assert(flags == CURLWS_TEXT);
    if (hold_frame) {
        hold_frame = false;
        unsent = len;
        *sent = 0;
        return CURLE_AGAIN;
    }
    if (unsent) {
        assert(len == unsent);
        *sent = len > 4096 ? 4096 : len;
        unsent -= *sent;
        return CURLE_OK;
    }
    json_t *cmd = json_loadb(data, len, JSON_REJECT_DUPLICATES, NULL);
    assert(cmd && *text(cmd, "method"));
    json_decref(cmd);
    *sent = len;
    return CURLE_OK;
}

static void receive(struct firefox *f, enum step expected, const char *json) {
    assert(f->step == expected);
    f->busy = false;
    json_t *value = json_loads(json, JSON_DECODE_ANY | JSON_REJECT_DUPLICATES, NULL);
    assert(value && evaluated(f, value));
    json_decref(value);
}

static void page(void *p, json_t *result) {
    assert(json_is_object(result));
    ++*(int *)p;
}

static void no_page(void *p, json_t *result) {
    assert(!result);
    ++*(int *)p;
}
static void library_reply(struct firefox *f, int seq) {
    json_t *response =
        json_pack("{s:i,s:s,s:{s:s,s:{s:s,s:s}}}", "id", seq, "type", "success", "result", "type",
                  "success", "result", "type", "string", "value", "{\"ok\":true,\"data\":{}}");
    assert(response && reply(f, response));
    json_decref(response);
}
static void heart_reply(struct firefox *f, int seq, const char *value) {
    json_t *r = json_pack("{s:i,s:s,s:{s:s,s:{s:s,s:s}}}", "id", seq, "type", "success", "result", "type",
                          "success", "result", "type", "string", "value", value);
    assert(r && reply(f, r));
    json_decref(r);
}

static void event(struct firefox *f, const char *realm, const char *context, const char *payload) {
    json_t *notification =
        json_pack("{s:s,s:s,s:{s:s,s:{s:s,s:s},s:{s:s,s:s}}}", "type", "event", "method",
                  "script.message", "params", "channel", MEDIA_CHANNEL, "source", "context", context,
                  "realm", realm, "data", "type", "string", "value", payload);
    assert(notification && reply(f, notification));
    json_decref(notification);
}

static void login_handoff(void) {
    struct ring *r = ring_open(false);
    struct firefox *f = firefox_new(r, "/tmp/pear-simulated-login", "us");
    assert(r && f && !firefox_take_login(f));
    f->verified = f->watching = true;
    f->step = STATUS;
    f->state.account = FF_CHECKING;
    f->deadline = millis() + 30000;
    f->button_since = millis() - 9000;
    f->guest = true;
    // A restored session can briefly render a guest button before the SDK.
    receive(f, STATUS, "false");
    assert(f->state.account == FF_CHECKING && !firefox_forget_pages(f));
    f->windowed = f->login = f->state.pending = true;
    f->state.account = FF_SIGNING_IN;
    receive(f, STATUS, "{\"authorized\":false}");
    assert(f->state.pending && !firefox_take_login(f));
    // The first authorized sample starts the storefront lookup.
    receive(f, STATUS, "{\"authorized\":true}");
    assert(f->state.pending && f->store_by && !firefox_take_login(f));
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"th\"}");
    assert(!f->state.pending && f->state.account == FF_SIGNED_IN && f->step == CLOSING);
    assert(!f->state.authorized && !f->login);
    assert(!strcmp(firefox_region(f), "th") && firefox_take_login(f) && !firefox_take_login(f));
    int calls = 0;
    assert(firefox_editorial(f, "home", no_page, &calls));
    assert(f->restarting && !f->windowed && !f->login && f->request == EDITORIAL);
    // Model the replacement child at its first status poll. Its queued
    // request cannot use the visible document's authorization.
    finish_child(f);
    f->restarting = false;
    f->verified = f->watching = true;
    f->step = STATUS;
    f->state.account = FF_CHECKING;
    receive(f, STATUS, "{\"authorized\":false}");
    assert(!f->state.authorized && !f->reads[0].seq && !calls);
    // A failed network request must not report an account sign-out.
    fail(f, "Network timeout");
    assert(calls == 1 && !firefox_forget_pages(f) && f->state.account == FF_SIGNED_IN);
    assert(!f->state.authorized && !firefox_take_login(f));
    firefox_free(f);
    ring_close(r);
}

static void login_without_region(void) {
    struct ring *r = ring_open(false);
    struct firefox *f = firefox_new(r, "/tmp/pear-simulated-login", "us");
    assert(r && f);
    strcpy(f->region, "jp");
    f->verified = f->watching = f->login = f->windowed = true;
    f->state.account = FF_SIGNING_IN;
    f->state.pending = true;
    f->step = STATUS;
    receive(f, STATUS, "{\"authorized\":true}");
    assert(f->state.account == FF_SIGNING_IN && !firefox_take_login(f));
    f->store_by = millis() - 1;
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"../\"}");
    assert(f->state.account == FF_SIGNED_IN && !f->state.pending && !f->state.authorized);
    assert(!*firefox_region(f) && firefox_take_login(f) && !firefox_take_login(f));
    firefox_free(f);
    ring_close(r);
}

static void dismissed_login(void) {
    struct ring *r = ring_open(false);
    struct firefox *f = firefox_new(r, "/tmp/pear-simulated-login", "us");
    assert(r && f);
    f->verified = f->watching = f->login = f->windowed = f->fresh = true;
    f->confirmed = FF_SIGNED_OUT;
    f->state.account = FF_SIGNING_IN;
    f->state.pending = true;
    f->step = MEDIA;
    receive(f, MEDIA, "{\"status\":\"dialog\"}");
    receive(f, STATUS, "{\"authorized\":false}");
    assert(strstr(f->state.message, "open in Firefox"));
    assert(tick(f) && strstr(f->tx, ",false,null)"));
    receive(f, MEDIA, "{\"status\":\"guest\"}");
    receive(f, STATUS, "false");
    assert(f->state.pending && !firefox_take_login(f));
    f->button_since = millis() - 12000;
    assert(tick(f) && strstr(f->tx, ",false,null)"));
    receive(f, MEDIA, "{\"status\":\"guest\"}");
    receive(f, STATUS, "{\"authorized\":false}");
    assert(!f->state.pending && !f->state.authorized && !f->login);
    assert(f->state.account == FF_SIGNED_OUT && strstr(f->state.message, "canceled"));
    assert(!firefox_take_login(f) && !firefox_forget_pages(f));
    firefox_free(f);
    ring_close(r);
}

static void interrupted_restore(void) {
    struct ring *r = ring_open(false);
    struct firefox *f = firefox_new(r, "/tmp/pear-simulated-restore", "us");
    assert(r && f);
    f->verified = f->watching = f->warming = true;
    f->step = STATUS;
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"us\"}");
    assert(f->state.authorized && f->step == STANDBY);
    // Loss of the SDK after startup revokes access immediately. The old
    // startup deadline must not force an immediate failure.
    f->deadline = millis() - 1;
    f->step = STATUS;
    receive(f, STATUS, "false");
    assert(!f->state.authorized && f->state.account == FF_CHECKING && f->deadline > millis());
    f->guest = true;
    f->button_since = millis() - 11000;
    receive(f, STATUS, "null");
    assert(f->step == KIT && !f->guest && !f->button_since);
    f->step = MEDIA;
    receive(f, MEDIA, "{\"status\":\"guest\"}");
    receive(f, STATUS, "{\"authorized\":false}");
    assert(f->state.account == FF_CHECKING && !firefox_forget_pages(f));
    f->button_since = millis() - 12000;
    receive(f, STATUS, "false");
    assert(f->state.account == FF_SIGNED_OUT && !f->state.authorized);
    assert(firefox_forget_pages(f) && !firefox_forget_pages(f));
    firefox_free(f);
    ring_close(r);
}

static void check_block(struct firefox *f, unsigned start, unsigned count) {
    json_t *raw = json_loads(f->body, JSON_DECODE_ANY, NULL);
    assert(json_is_string(raw));
    json_t *body = json_loads(json_string_value(raw), 0, NULL);
    json_t *rows = json_object_get(start ? body :
        json_object_get(json_object_get(body, "relationships"), "tracks"), "data");
    assert(json_array_size(rows) == count);
    for (unsigned i = 0; i < count; i++) {
        char id[21];
        snprintf(id, sizeof id, "%u", (i + start) % 83 + 1);
        assert(!strcmp(text(json_array_get(rows, i), "id"), id));
    }
    json_decref(body);
    json_decref(raw);
}

static void playlist_batches(void) {
    struct firefox *f = calloc(1, sizeof *f);
    assert(f);
    f->step = STATUS;
    f->busy = f->state.authorized = true;
    struct playlist_change change;
    json_t *created = json_pack("{s:[{s:s,s:s}]}", "data", "type", "library-playlists", "id", "p.mine");
    json_t *empty = json_object();
    json_t *ids = json_array();
    for (unsigned i = 0; i < 205; ++i) {
        char id[21];
        snprintf(id, sizeof id, "%u", i % 83 + 1);
        assert(!json_array_append_new(ids, json_string(id)));
    }
    assert(!json_array_append_new(ids, json_string("bad")));
    assert(!firefox_playlist(f, "Rejected", ids) && f->request == NONE);
    json_array_remove(ids, 205);
    assert(firefox_playlist(f, "New", ids));
    check_block(f, 0, 100);
    f->submitted = true;
    assert(!request(f)); // An interrupted request cannot be replayed.
    assert(playlist_next(f, created) && !f->submitted && f->request == APPEND);
    assert(!strcmp(f->route, "p.mine"));
    check_block(f, 100, 100);
    assert(playlist_next(f, empty));
    check_block(f, 200, 5);
    assert(!playlist_next(f, empty));
    complete(f, empty);
    assert(firefox_take_playlist(f, &change) && !strcmp(change.id, "p.mine"));
    assert(!firefox_take_playlist(f, &change) && !f->batch.ids);
    assert(firefox_playlist(f, "Bad response", ids));
    assert(!playlist_next(f, empty));
    complete(f, NULL);
    assert(!firefox_take_playlist(f, &change));
    assert(firefox_playlist_add(f, "p.old", ids));
    json_decref(ids);
    assert(playlist_next(f, empty));
    check_block(f, 100, 100);
    f->submitted = true;
    complete(f, NULL);
    assert(f->request == NONE && !f->batch.ids && strstr(f->state.message, "100 of 205"));
    assert(firefox_take_playlist(f, &change) && !strcmp(change.id, "p.old"));
    assert(firefox_playlist_rename(f, "p.old", "Edited"));
    complete(f, empty);
    assert(firefox_take_playlist(f, &change) && !strcmp(change.name, "Edited"));
    json_decref(created);
    json_decref(empty);
    free(f);
}

static void playlist_reorders(void) {
    struct ring *r = ring_open(false);
    struct firefox *f = firefox_new(r, "/tmp/pear-simulated-reorder", "us");
    int pair[2];
    assert(r && f && !socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    f->fd = pair[0];
    f->verified = f->state.authorized = f->busy = true;
    f->step = STATUS;
    json_t *before = json_pack("[s,s]", "42", "i.mine");
    json_t *after = json_pack("[s,s]", "i.mine", "42");
    json_t *bad = json_pack("[s,s]", "42", "42");
    assert(!firefox_playlist_reorder(f, "pl.catalog", before, after));
    assert(!firefox_playlist_reorder(f, "p.mine", NULL, after));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, after));
    assert(!firefox_playlist_reorder(f, "p.mine", before, bad));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, bad));
    assert(!json_array_set_new(bad, 0, json_string("i.other")));
    assert(!firefox_playlist_reorder(f, "p.mine", before, bad));
    assert(!json_array_set_new(bad, 0, json_stringn("i.mine\0x", 8)));
    assert(!firefox_playlist_reorder(f, "p.mine", before, bad));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, after));
    assert(!json_array_set_new(bad, 0, json_integer(42)));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, after));
    assert(!json_array_set_new(bad, 0, json_string("i.bad/id")));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, bad));
    assert(!json_array_set_new(bad, 0, json_sprintf("i.%0127u", 1u)));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, bad));
    assert(!json_array_set_new(bad, 0, json_string("123456789012345678901")));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, bad));
    assert(!json_array_remove(bad, 0));
    assert(!firefox_playlist_reorder(f, "p.mine", before, bad));
    assert(!firefox_playlist_reorder(f, "p.mine", bad, bad));
    json_decref(bad);
    assert(!f->seq && !f->reorder.body && f->request == NONE);

    // Snapshot the caller's order, including 128-byte library IDs, before
    // returning. One blocked frame must outlive both caller-owned arrays.
    json_t *ids = json_array(), *moved = json_array();
    for (unsigned i = 0; i < 1201; ++i) {
        char id[129];
        snprintf(id, sizeof id, i % 2 ? "i.%0126u" : "%u", i + 1);
        assert(!json_array_append_new(ids, json_string(id)));
    }
    for (size_t i = json_array_size(ids); i; --i)
        assert(!json_array_append(moved, json_array_get(ids, i - 1)));
    assert(firefox_playlist_reorder(f, "p.mine", ids, moved));
    json_decref(ids);
    json_decref(moved);
    hold_frame = true;
    receive(f, STATUS, "{\"authorized\":true}");
    assert(f->large_tx && f->len == unsent && unsent > sizeof f->tx && !f->reorder.seq);
    assert(f->submitted && !request(f) && f->seq == 1);
    json_t *cmd = json_loadb(f->large_tx, f->len, JSON_REJECT_DUPLICATES, NULL);
    json_t *params = json_object_get(cmd, "params");
    assert(!strcmp(text(cmd, "method"), "script.callFunction") && yes(params, "awaitPromise"));
    assert(strstr(text(params, "functionDeclaration"), "('PUT','/v1/me/library/playlists/p.mine/tracks',body)"));
    json_t *args = json_object_get(params, "arguments"), *arg = json_array_get(args, 0);
    assert(json_array_size(args) == 1 && !strcmp(text(arg, "type"), "string"));
    json_t *payload = json_loads(text(arg, "value"), JSON_REJECT_DUPLICATES, NULL);
    json_t *rows = json_object_get(payload, "data"), *expected = json_object_get(payload, "expected");
    assert(json_object_size(payload) == 2 && json_array_size(rows) == 1201 && json_array_size(expected) == 1201);
    for (unsigned i = 0; i < 1201; ++i) {
        char id[129];
        snprintf(id, sizeof id, i % 2 ? "i.%0126u" : "%u", i + 1);
        json_t *row = json_array_get(rows, 1200 - i);
        assert(!strcmp(json_string_value(json_array_get(expected, i)), id));
        assert(!strcmp(text(row, "id"), id));
        assert(!strcmp(text(row, "type"), i % 2 ? "library-songs" : "songs"));
    }
    json_decref(payload);
    json_decref(cmd);
    assert(socket_event(f, POLLOUT) && !unsent && !f->large_tx && !f->reorder.body);
    assert(!f->busy && f->reorder.seq == 1 && f->seq == 1 && f->step == STANDBY && !f->timer);
    assert(!firefox_playlist_reorder(f, "p.mine", before, after) && !firefox_login(f));
    assert(!firefox_playlist_remove(f, "p.mine", "42") && !firefox_playlist_rename(f, "p.mine", "Title"));
    // An independent GET can reuse the writer without changing the target.
    int pages = 0;
    assert(firefox_library(f, 0, page, &pages));
    library_reply(f, f->seq);
    assert(pages == 1 && f->reorder.seq == 1);
    library_reply(f, 1);
    struct playlist_change change;
    assert(!f->reorder.seq && firefox_take_playlist(f, &change) && !strcmp(change.id, "p.mine"));
    assert(strstr(f->state.message, "order updated"));

    assert(firefox_playlist_reorder(f, "p.mine", before, after));
    heart_reply(f, f->reorder.seq, "{\"ok\":false,\"status\":409}");
    assert(!strcmp(f->state.message, "Playlist changed. Refresh and try again."));
    assert(firefox_take_playlist(f, &change));
    assert(firefox_playlist_reorder(f, "p.mine", before, after));
    heart_reply(f, f->reorder.seq, "{\"ok\":false,\"status\":502}");
    assert(strstr(f->state.message, "unconfirmed") && firefox_take_playlist(f, &change));
    assert(firefox_playlist_reorder(f, "p.mine", before, after));
    int expired = f->reorder.seq;
    firefox_event(f, REORDER_CLOCK, -ETIME, false);
    assert(strstr(f->state.message, "unconfirmed") && firefox_take_playlist(f, &change));
    library_reply(f, expired);
    assert(f->seq == expired && !f->reorder.seq && !firefox_take_playlist(f, &change));

    // Simulated playback can still take a pause command before readback.
    strcpy(f->song, "42");
    f->state.playing = true;
    assert(firefox_playlist_reorder(f, "p.mine", before, after));
    assert(f->step == MEDIA && f->busy && f->seq != f->reorder.seq);
    firefox_control(f, "pause", 0);
    receive(f, MEDIA, "{\"playing\":true,\"protectedAudio\":true}");
    receive(f, STATUS, "{\"authorized\":true}");
    assert(f->step == ACTION && f->busy && f->reorder.seq && strstr(f->tx, "control('pause'"));
    assert(!firefox_playlist_reorder(f, "p.mine", before, after));
    release_ws(f);
    assert(!f->reorder.seq && f->request == NONE && firefox_take_playlist(f, &change));
    json_decref(before);
    json_decref(after);
    close(pair[0]);
    close(pair[1]);
    firefox_free(f);
    ring_close(r);
}

int main(void) {
    playlist_reorders();
    playlist_batches();
    login_handoff();
    login_without_region();
    dismissed_login();
    interrupted_restore();
    struct ring *r = ring_open(false);
    char root[] = "/tmp/pear-prepare-XXXXXX";
    assert(r && mkdtemp(root));
    struct firefox *f = firefox_new(r, root, "us");
    assert(f && !firefox_prepare(f));
    firefox_idle_policy(f, true);
    assert(setenv("PEAR_FIREFOX", "/bin/false", 1) == 0);
    // Background preparation must never create a profile or ask for login.
    assert(!firefox_prepare(f) && !*f->state.message && !f->child && !f->state.pending);
    assert(!rmdir(root));
    f->watching = f->verified = f->warming = true;
    f->step = STATUS;
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"../\",\"pageStore\":\"us\"}");
    assert(!*firefox_region(f) && f->step == STATUS);
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"jp\",\"pageStore\":\"us\"}");
    assert(f->step == HOME && !f->state.authorized && !strcmp(firefox_region(f), "jp"));
    f->step = STATUS;
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"jp\",\"pageStore\":\"jp\"}");
    assert(f->step == STANDBY && f->timer && !f->warming && !f->state.pending && !f->state.playing);
    assert(!f->song[0] && !f->serial);
    int details = 0;
    assert(!firefox_song_details(f, "123/credits", page, &details));
    assert(firefox_song_details(f, "123", page, &details));
    assert(f->step == STANDBY && strstr(f->tx, "('jp','123')"));
    assert(!firefox_song_details(f, "456", page, &details));
    library_reply(f, f->seq);
    assert(details == 1 && f->step == STANDBY);
    // Simulate a cold login with four GETs queued behind the same status
    // check. All four should be on the wire before the first reply.
    int hubs[4] = {0};
    f->step = STATUS;
    f->busy = true;
    f->state.authorized = false;
    assert(firefox_editorial(f, "home", page, hubs));
    assert(firefox_editorial(f, "new", no_page, hubs + 1));
    assert(firefox_editorial(f, "radio", page, hubs + 2));
    assert(firefox_library(f, 0, page, hubs + 3));
    receive(f, STATUS, "{\"authorized\":true,\"storefront\":\"jp\"}");
    assert(!f->busy && f->step == STANDBY);
    for (int i = 0; i < 4; ++i)
        assert(f->reads[i].seq && !hubs[i] && read_by_id(f, f->reads[i].seq) == f->reads + i);
    int timed = f->reads[1].seq;
    ring_unwatch(r, READ_CLOCK + 1);
    firefox_event(f, READ_CLOCK + 1, -ETIME, false);
    library_reply(f, f->reads[3].seq);
    library_reply(f, f->reads[2].seq);
    assert(!hubs[0] && hubs[1] == 1 && hubs[2] == 1 && hubs[3] == 1);
    assert(firefox_editorial(f, "new", page, hubs + 1));
    library_reply(f, timed);
    assert(hubs[1] == 1);
    library_reply(f, f->reads[1].seq);
    library_reply(f, f->reads[0].seq);
    assert(hubs[1] == 2 && hubs[0] == 1 && !has_reads(f));
    // Slow library I/O, favorite verification and transport can all coexist.
    int loaded = 0;
    assert(firefox_library(f, 0, page, &loaded));
    int library_id = f->seq;
    assert(firefox_favorite(f, "123", true));
    int pending = f->heart_seq;
    assert(pending && pending != library_id && f->reads[0].seq == library_id && !f->busy);
    assert(!firefox_favorite(f, "456", false));
    heart_reply(f, pending, "{\"ok\":true,\"id\":\"456\",\"on\":true}");
    assert(!f->heart_seq && !f->state.favorite_seq && f->state.favorite_result == 1);
    library_reply(f, library_id);
    assert(loaded == 1 && !f->reads[0].seq);
    assert(firefox_favorite(f, "123", true));
    pending = f->heart_seq;
    ring_unwatch(r, HEART_CLOCK);
    firefox_event(f, HEART_CLOCK, -ETIME, false);
    heart_reply(f, pending, "{\"ok\":true,\"id\":\"123\",\"on\":true}");
    assert(f->heart_seq && f->heart_seq != pending && f->heart_recheck && f->state.favorite_result == 1);
    heart_reply(f, f->heart_seq, "{\"ok\":true,\"id\":\"123\",\"on\":false}");
    assert(!f->heart_seq && !f->state.favorite_seq && f->state.favorite_result == 2);
    int first = 0;
    assert(firefox_library(f, 0, page, &first));
    assert(f->step == STANDBY && !f->busy && f->reads[0].seq);
    int read = f->seq;
    assert(firefox_favorite(f, "456", true));
    pending = f->heart_seq;
    assert(firefox_play(f, "123", .3));
    assert(f->step == MEDIA && f->state.pending && f->reads[0].seq == read && f->seq != read);
    assert(pending && f->seq != pending);
    heart_reply(f, pending, "{\"ok\":true,\"id\":\"456\",\"on\":true}");
    assert(f->state.favorite_seq == 1 && f->state.favorite_result == 3 && f->state.favorite_on &&
           !strcmp(f->state.favorite_id, "456") && !strcmp(f->song, "123") && f->busy);
    receive(f, MEDIA, "{}");
    int song_id = f->seq;
    // The independent read finishes between the MEDIA and STATUS replies.
    library_reply(f, read);
    assert(f->busy && f->seq == song_id && !f->reads[0].seq && first == 1 && f->state.pending);
    library_reply(f, read); // late duplicates must not consume the transport response
    assert(f->busy && first == 1);
    int count = 0;
    assert(firefox_library(f, 0, page, &count));
    receive(f, STATUS, "{\"authorized\":true,\"serial\":1,\"phase\":\"loading\"}");
    assert(f->step == STATUS && !f->busy && !count);
    f->signals = true;
    strcpy(f->observer, "sandbox");
    strcpy(f->context, "root");
    event(f, "retired", "root", "");
    event(f, "sandbox", "popup", "");
    event(f, "sandbox", "root", "not empty");
    assert(!f->busy);
    event(f, "sandbox", "root", "");
    assert(f->busy && f->step == MEDIA);
    receive(f, MEDIA, "{\"playing\":true,\"protectedAudio\":true,\"duration\":200}");
    receive(f, STATUS, "{\"authorized\":true,\"serial\":1,\"phase\":\"started\",\"catalogId\":\"123\"}");
    assert(f->state.playing && f->step == MEDIA && f->reads[0].seq && f->busy);
    library_reply(f, f->reads[0].seq);
    firefox_idle_policy(f, false);
    assert(count == 1 && f->state.playing && f->step == MEDIA);
    receive(f, MEDIA, "{\"playing\":true,\"protectedAudio\":true,\"duration\":200}");
    event(f, "sandbox", "root", "");
    event(f, "sandbox", "root", "");
    assert(f->wake && f->step == STATUS && f->busy);
    receive(f, STATUS, "{\"authorized\":true}");
    assert(!f->wake && f->step == MEDIA && f->busy);
    receive(f, MEDIA, "{\"playing\":true,\"protectedAudio\":true,\"duration\":200}");
    receive(f, STATUS, "{\"authorized\":true}");
    int expired = 0;
    assert(firefox_library(f, 50, no_page, &expired));
    assert(f->reads[0].seq && f->busy && f->step == MEDIA);
    read = f->reads[0].seq;
    ring_unwatch(r, READ_CLOCK);
    firefox_event(f, READ_CLOCK, -ETIME, false);
    library_reply(f, read);
    assert(expired == 1 && !f->reads[0].seq && f->busy && f->step == MEDIA && f->state.playing);
    // A click while a background status response is in flight must win.
    f->warming = f->busy = true;
    f->step = STATUS;
    assert(firefox_play(f, "456", .3) && !f->warming);
    receive(f, STATUS, "{\"authorized\":true}");
    assert(f->step == MEDIA && f->sent_serial == 2 && !strcmp(f->song, "456"));
    firefox_control(f, "toggle", 0);
    assert(!f->state.pending && f->cancelling);
    receive(f, MEDIA, "{}");
    assert(f->step == CANCEL && !f->cancelling);
    receive(f, CANCEL, "true");
    assert(f->step == STANDBY && f->state.authorized && !f->song[0]);
    assert(firefox_play(f, "456", .3));
    receive(f, MEDIA, "{\"playing\":true,\"preview\":true}");
    receive(f, STATUS, "{\"authorized\":true,\"serial\":4,\"phase\":\"started\",\"catalogId\":\"456\"}");
    assert(!f->state.playing && !f->state.pending && strstr(f->state.message, "preview"));
    // An on-demand station reports a song container, unlike timed live radio.
    f->step = STANDBY;
    f->state.authorized = f->verified = true;
    assert(firefox_play(f, "ra.33", .3));
    receive(f, MEDIA, "{\"playing\":true,\"protectedAudio\":true,\"duration\":201}");
    receive(f, STATUS, "{\"authorized\":true,\"serial\":5,\"phase\":\"started\",\"catalogId\":\"12\","
                       "\"seeded\":true,\"radioSong\":{\"id\":\"12\",\"title\":\"Harbor\",\"album\":\"Shore\"}}");
    assert(f->state.seeded && !strcmp(f->state.radio_id, "12") && !strcmp(f->state.radio_album, "Shore"));
    firefox_control(f, "next", 0);
    assert(f->step == ACTION && strstr(f->tx, "controlStation(5,'next')"));
    receive(f, ACTION, "true");
    receive(f, MEDIA, "{\"playing\":true}");
    receive(f, STATUS, "{\"authorized\":true,\"radioSong\":{\"title\":\"Live show\"}}");
    assert(!f->state.seeded && !*f->state.radio_id);
    firefox_control(f, "next", 0);
    assert(f->step == STATUS && !f->busy);
    firefox_control(f, "toggle", 0);
    assert(f->step == ACTION && strstr(f->tx, "stopStation()"));
    firefox_free(f);
    ring_close(r);
    puts("Early start, region handoff, media signals, concurrent library reads and preview rejection "
         "passed.");
}
