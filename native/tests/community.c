// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "community.h"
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

struct mock_webhook {
    int calls;
    char url[256];
    char body[4096];
};

static bool mock_post(const char *url, const char *json_body, int *http_status, void *ctx) {
    struct mock_webhook *m = ctx;
    m->calls++;
    COPY(m->url, url);
    COPY(m->body, json_body);
    *http_status = 200;
    return true;
}

int main(void) {
    char dir[] = "/tmp/pear-community-test-XXXXXX";
    assert(mkdtemp(dir));

    struct app a = {0};
    COPY(a.root, dir);
    a.storage = area_new(256 * 1024, true);

    // 1. Registry & webhook URL validation
    assert(community_registry_url_valid(""));
    assert(community_registry_url_valid("https://catalog.pear.example/index.json"));
    assert(community_registry_url_valid("http://127.0.0.1:8080/catalog.json"));
    assert(!community_registry_url_valid("http://evil.example/catalog.json"));
    assert(!community_registry_url_valid("https://user:pass@catalog.example/index.json"));
    assert(!community_webhook_url_valid("ftp://bad.example/hook"));

    // 2. Bundled offline starter catalog & SHA-256 verification
    struct community_item starter[16];
    int sn = community_starter_catalog(starter, 16);
    assert(sn >= 5);
    assert(starter[0].bundled && strlen(starter[0].sha256) == 64);

    // Compute & verify SHA-256 directly
    const unsigned char sample[] = "{\"format\":4,\"name\":\"Custom Glass\",\"accent\":\"#44ccff\"}";
    char good_hash[65] = {0};
    assert(community_sha256_hex(sample, sizeof sample - 1, good_hash));
    assert(community_verify_sha256(sample, sizeof sample - 1, good_hash));
    char bad_hash[65];
    COPY(bad_hash, good_hash);
    bad_hash[0] = bad_hash[0] == '0' ? '1' : '0';
    assert(!community_verify_sha256(sample, sizeof sample - 1, bad_hash));

    // 3. Parse remote-style catalog JSON (accept valid entries, reject unsafe/bad entries)
    char catalog_json[2048];
    snprintf(catalog_json, sizeof catalog_json,
             "{\"items\":["
             "{\"id\":\"ocean-glass\",\"name\":\"Ocean Glass\",\"author\":\"Community\","
             "\"version\":\"1.2.0\",\"kind\":\"theme\",\"license\":\"MIT\","
             "\"downloadUrl\":\"https://catalog.example.org/ocean-glass.json\","
             "\"sha256\":\"%s\"},"
             "{\"id\":\"../escape\",\"name\":\"Evil\",\"version\":\"1.0\","
             "\"kind\":\"theme\",\"downloadUrl\":\"https://catalog.example.org/x.json\","
             "\"sha256\":\"%s\"},"
             "{\"id\":\"insecure-http\",\"name\":\"Bad URL\",\"version\":\"1.0\","
             "\"kind\":\"plugin\",\"downloadUrl\":\"http://catalog.example.org/x.json\","
             "\"sha256\":\"%s\"},"
             "{\"id\":\"short-hash\",\"name\":\"Bad Hash\",\"version\":\"1.0\","
             "\"kind\":\"plugin\",\"downloadUrl\":\"https://catalog.example.org/x.json\","
             "\"sha256\":\"1234\"}"
             "]}",
             good_hash, good_hash, good_hash);
    struct community_item parsed[8];
    int pn = 0;
    assert(community_catalog_parse(catalog_json, strlen(catalog_json), parsed, 8, &pn));
    assert(pn == 1 && !strcmp(parsed[0].id, "ocean-glass") && parsed[0].kind == COMMUNITY_THEME);

    // 4. Verified install requires explicit consent AND matching SHA-256 hash
    char installed[PATH_MAX] = {0}, err[160] = {0};
    assert(!community_install_verified(&a, &parsed[0], sample, sizeof sample - 1, false, installed,
                                       sizeof installed, err, sizeof err));
    assert(strstr(err, "consent"));

    // Bad hash rejected even with consent
    struct community_item tampered = parsed[0];
    COPY(tampered.sha256, bad_hash);
    assert(!community_install_verified(&a, &tampered, sample, sizeof sample - 1, true, installed,
                                       sizeof installed, err, sizeof err));
    assert(strstr(err, "SHA-256"));

    // Valid hash + consent installs atomically into <root>/themes/ocean-glass.json
    assert(community_install_verified(&a, &parsed[0], sample, sizeof sample - 1, true, installed,
                                      sizeof installed, err, sizeof err));
    assert(strstr(installed, "/themes/ocean-glass.json") && access(installed, R_OK) == 0);

    // Install bundled starter plugin into <root>/plugins/pear-obs-overlay.json
    char plugin_path[PATH_MAX] = {0};
    assert(!community_install_bundled(&a, "pear-obs-overlay", false, plugin_path, sizeof plugin_path,
                                      err, sizeof err));
    assert(community_install_bundled(&a, "pear-obs-overlay", true, plugin_path, sizeof plugin_path,
                                     err, sizeof err));
    assert(strstr(plugin_path, "/plugins/pear-obs-overlay.json") && access(plugin_path, R_OK) == 0);

    // Offline fetch gracefully returns bundled starter catalog
    a.offline = true;
    int fn = 0;
    assert(community_catalog_fetch(&a, "", parsed, 8, &fn, err, sizeof err) && fn >= 5);
    a.offline = false;

    // 5. Discord / OBS Web Now-Playing Widget JSON, SVG & HTML + XML escaping
    a.have_song = a.playing = true;
    a.position = 65.0;
    a.duration = 200.0;
    a.accent = 0xff33cc88u; // R=0x88, G=0xcc, B=0x33 -> #88cc33
    COPY(a.current.name, "Neon <Dreams> & \"Echoes\"");
    COPY(a.current.artist, "Synth & Co");
    COPY(a.current.album, "Night/Drive");
    COPY(a.current.art, "https://is1-ssl.mzstatic.com/image/thumb/cover.jpg");

    char wjson[4096], wsvg[4096], whtml[4096];
    assert(community_widget_json(&a, wjson, sizeof wjson) > 0);
    json_t *wj = json_loads(wjson, JSON_REJECT_DUPLICATES, NULL);
    assert(wj && json_is_true(json_object_get(wj, "playing")));
    assert(!strcmp(json_string_value(json_object_get(wj, "accentColor")), "#88cc33"));
    assert(!strcmp(json_string_value(json_object_get(wj, "title")), "Neon <Dreams> & \"Echoes\""));
    assert(json_array_size(json_object_get(wj, "albums")) == 1);
    json_decref(wj);

    assert(community_widget_svg(&a, wsvg, sizeof wsvg) > 0);
    assert(strstr(wsvg, "<svg ") && strstr(wsvg, "#88cc33") &&
           strstr(wsvg, "Neon &lt;Dreams&gt; &amp; &quot;Echoes&quot;") &&
           !strstr(wsvg, "<Dreams>"));

    assert(community_widget_html(&a, whtml, sizeof whtml) > 0);
    assert(strstr(whtml, "<!doctype html>") && strstr(whtml, "Neon &lt;Dreams&gt;"));

    // 6. Optional webhook push (opt-in only)
    struct mock_webhook hook = {0};
    assert(!community_widget_push(&a, "", mock_post, &hook, err, sizeof err) && hook.calls == 0);
    assert(!community_widget_push(&a, "http://public.evil/hook", mock_post, &hook, err, sizeof err) &&
           hook.calls == 0);
    assert(community_widget_push(&a, "https://widget.example.org/api/v1/discord-widget/payload",
                                 mock_post, &hook, err, sizeof err));
    assert(hook.calls == 1 && strstr(hook.body, "\"source\":\"pear-music\""));

    area_free(&a.storage);

    // Clean up temporary directory
    char themes_dir[PATH_MAX], plugins_dir[PATH_MAX];
    snprintf(themes_dir, sizeof themes_dir, "%s/themes", dir);
    snprintf(plugins_dir, sizeof plugins_dir, "%s/plugins", dir);
    assert(!unlink(installed) && !rmdir(themes_dir));
    assert(!unlink(plugin_path) && !rmdir(plugins_dir));
    assert(!rmdir(dir));
    puts("Community catalog parsing, SHA-256 verification, consent gates, and Discord/OBS widget "
         "JSON/SVG/HTML checks passed.");
    return 0;
}
