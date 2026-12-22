// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "fm.h"
#include "room.h"
#include <assert.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void player_action(struct app *a, enum action action, double position) {
    (void)a;
    (void)action;
    (void)position;
}

int main(void) {
    char dir[] = "/tmp/pear-fm-test-XXXXXX";
    assert(mkdtemp(dir));

    struct app a = {0};
    assert(lists_init(&a));
    COPY(a.root, dir);
    a.storage = area_new(512 * 1024, true);
    a.ring = ring_open(false);
    assert(a.ring);

    a.fm = fm_open(&a);
    assert(a.fm && fm_station_count(a.fm) >= 4);

    // 1. Validation tests (accept valid HLS/Icecast/Shoutcast/Apple Radio, reject bad URLs/IDs)
    struct fm_station bad = {0};
    char err[160] = {0};
    assert(!fm_station_validate(&bad, err, sizeof err) && err[0]);
    COPY(bad.id, "../escape");
    COPY(bad.name, "Bad");
    COPY(bad.stream_url, "https://radio.example/stream.m3u8");
    assert(!fm_station_validate(&bad, err, sizeof err));

    COPY(bad.id, "good-id");
    COPY(bad.stream_url, "file:///etc/passwd");
    assert(!fm_station_validate(&bad, err, sizeof err));

    COPY(bad.stream_url, "https://user:pass@radio.example/live");
    assert(!fm_station_validate(&bad, err, sizeof err));

    COPY(bad.stream_url, "https://radio.example/live.m3u8");
    COPY(bad.artwork_url, "http://insecure.example/art.png");
    assert(!fm_station_validate(&bad, err, sizeof err));

    // 2. CRUD: add, find, update, now-playing, broadcast, remove
    struct fm_station st = {0};
    COPY(st.id, "pl.u-synthwave-fm");
    COPY(st.name, "Midnight Synth FM");
    COPY(st.genre, "Synthwave");
    COPY(st.description, "Community-curated retro synths");
    COPY(st.stream_url, "https://stream.example.org/synth.m3u8");
    COPY(st.artwork_url, "https://cdn.example.org/synth-art.jpg");
    COPY(st.banner_url, "https://cdn.example.org/synth-banner.jpg");
    COPY(st.host_name, "DJ Nova");
    st.kind = FM_STREAM_HLS;
    st.listeners = 12;
    st.custom = true;
    assert(fm_station_validate(&st, err, sizeof err));
    assert(fm_station_add(a.fm, &st));
    assert(!fm_station_add(a.fm, &st)); // duplicate ID rejected
    assert(fm_station_find(a.fm, "pl.u-synthwave-fm") != NULL);

    COPY(st.genre, "Outrun / Synthwave");
    assert(fm_station_update(a.fm, "pl.u-synthwave-fm", &st));
    assert(!strcmp(fm_station_find(a.fm, "pl.u-synthwave-fm")->genre, "Outrun / Synthwave"));
    assert(fm_station_set_now_playing(a.fm, "pl.u-synthwave-fm", "Nightcall", "Kavinsky", 19));
    assert(fm_station_find(a.fm, "pl.u-synthwave-fm")->listeners == 19);

    // 3. Manifest parse / import / export / disk persistence
    const char *manifest =
        "{\"stations\":["
        "{\"id\":\"ice-lofi\",\"name\":\"Lo-Fi Study\",\"genre\":\"Lo-Fi\","
        "\"streamUrl\":\"https://ice.example.org/lofi.mp3\",\"kind\":\"icecast\","
        "\"listeners\":7,\"nowPlaying\":{\"title\":\"Rainy Desk\",\"artist\":\"Beats\"}},"
        "{\"id\":\"apple-hits\",\"name\":\"Apple Hits\",\"streamUrl\":\"ra.1498155548\","
        "\"kind\":\"apple\"}"
        "]}";
    struct fm_station parsed[4];
    int parsed_n = 0;
    assert(fm_manifest_parse(manifest, strlen(manifest), parsed, 4, &parsed_n) && parsed_n == 2);
    assert(parsed[0].kind == FM_STREAM_ICECAST && parsed[1].kind == FM_STREAM_APPLE_RADIO);

    int imported = 0;
    assert(fm_manifest_import(a.fm, manifest, strlen(manifest), &imported) && imported == 2);
    assert(fm_station_find(a.fm, "ice-lofi") != NULL);
    assert(fm_station_find(a.fm, "apple-hits") != NULL);

    char exported[16384];
    assert(fm_manifest_export(a.fm, exported, sizeof exported) > 0);
    assert(strstr(exported, "pl.u-synthwave-fm") && strstr(exported, "ice-lofi"));

    // Reload from persisted fm-stations.json in a fresh fm instance
    struct fm *reloaded = fm_open(&a);
    assert(reloaded && fm_station_find(reloaded, "pl.u-synthwave-fm") != NULL);
    assert(fm_station_find(reloaded, "ice-lofi") != NULL);
    fm_close(reloaded);

    // 4. Sync to RADIO tab & Tune
    fm_sync_radio_tab(&a);
    assert(a.tabs[RADIO].n >= 6);
    assert(fm_tune(&a, "pl.u-synthwave-fm"));
    assert(fm_active_station(a.fm) && !strcmp(fm_active_station(a.fm)->id, "pl.u-synthwave-fm"));

    // 5. Live Listener Presence + Cider-compatible /meta, /presence, /listeners, /stations/mine
    a.have_song = a.playing = true;
    COPY(a.current.name, "Sunset Drive");
    COPY(a.current.artist, "FM-84");
    COPY(a.current.album, "Atlas");
    a.position = 42.5;
    a.duration = 210.0;
    assert(fm_station_set_broadcast(a.fm, "pl.u-synthwave-fm", true));
    assert(fm_is_broadcasting(a.fm));
    fm_update_presence(&a);
    struct fm_presence pres;
    fm_get_presence(&a, &pres);
    assert(pres.status == FM_BROADCASTING && pres.listener_count == 19 &&
           !strcmp(pres.track_title, "Sunset Drive"));

    char json_buf[16384];
    assert(fm_handle_route(&a, "/api/v1/fm/meta", json_buf, sizeof json_buf) == 200);
    json_t *j = json_loads(json_buf, JSON_REJECT_DUPLICATES, NULL);
    assert(j && json_is_true(json_object_get(j, "broadcasting")) &&
           json_integer_value(json_object_get(j, "activeListeners")) == 19);
    json_decref(j);

    assert(fm_handle_route(&a, "/presence", json_buf, sizeof json_buf) == 200);
    j = json_loads(json_buf, JSON_REJECT_DUPLICATES, NULL);
    assert(j && !strcmp(json_string_value(json_object_get(j, "status")), "broadcasting"));
    assert(!strcmp(json_string_value(json_object_get(json_object_get(j, "track"), "title")),
                   "Sunset Drive"));
    json_decref(j);

    assert(fm_handle_route(&a, "/api/v1/fm/listeners", json_buf, sizeof json_buf) == 200);
    j = json_loads(json_buf, JSON_REJECT_DUPLICATES, NULL);
    assert(j && json_integer_value(json_object_get(j, "count")) == 19);
    json_decref(j);

    assert(fm_handle_route(&a, "/stations/mine", json_buf, sizeof json_buf) == 200);
    j = json_loads(json_buf, JSON_REJECT_DUPLICATES, NULL);
    assert(j && json_array_size(json_object_get(j, "stations")) >= 7);
    json_decref(j);

    assert(fm_handle_route(&a, "/api/v1/fm/unknown", json_buf, sizeof json_buf) == 404);

    // Remove station cleanly
    assert(fm_station_remove(a.fm, "pl.u-synthwave-fm"));
    assert(!fm_station_find(a.fm, "pl.u-synthwave-fm") && !fm_is_broadcasting(a.fm));

    fm_close(a.fm);
    ring_close(a.ring);
    area_free(&a.storage);

    char store_file[PATH_MAX];
    snprintf(store_file, sizeof store_file, "%s/fm-stations.json", dir);
    unlink(store_file);
    rmdir(dir);
    puts("Community FM station validation, manifest CRUD, persistence, presence and Cider-compatible "
         "JSON snapshots passed.");
    return 0;
}
