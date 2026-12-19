// SPDX-License-Identifier: GPL-3.0-only
#include "community.h"
#include "room.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) copy_text(err, cap, msg);
}

static bool has_ctrl(const char *s) {
    if (!s) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        if (*p < 32 || *p == 127) return true;
    return false;
}

static bool valid_slug(const char *id) {
    if (!id) return false;
    size_t n = strlen(id);
    if (n < 2 || n > 64 || strstr(id, "..")) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

static bool valid_https_or_loopback(const char *url, bool allow_empty) {
    if (!url || !*url) return allow_empty;
    size_t len = strlen(url);
    if (len >= 512) return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 32 || *p >= 127 || *p == '\\' || *p == '#') return false;
    const char *rest = NULL;
    bool plain_http = false;
    if (!strncmp(url, "https://", 8)) rest = url + 8;
    else if (!strncmp(url, "http://", 7)) {
        rest = url + 7;
        plain_http = true;
    } else return false;
    if (!*rest || *rest == '/') return false;
    const char *slash = strchr(rest, '/');
    size_t auth_len = slash ? (size_t)(slash - rest) : strlen(rest);
    if (!auth_len || auth_len > 128 || memchr(rest, '@', auth_len)) return false;
    char host[129];
    memcpy(host, rest, auth_len);
    host[auth_len] = 0;
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon++ = 0;
        if (!*colon || strlen(colon) > 5 || strspn(colon, "0123456789") != strlen(colon))
            return false;
        unsigned long port = strtoul(colon, NULL, 10);
        if (port < 1 || port > 65535) return false;
    }
    if (!*host) return false;
    if (plain_http && strcmp(host, "127.0.0.1") && strcmp(host, "localhost")) return false;
    for (const char *p = host; *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return false;
    return true;
}

bool community_registry_url_valid(const char *url) { return valid_https_or_loopback(url, true); }
bool community_webhook_url_valid(const char *url) { return valid_https_or_loopback(url, true); }

const char *community_kind_name(enum community_item_kind kind) {
    return kind == COMMUNITY_PLUGIN ? "plugin" : "theme";
}

bool community_sha256_hex(const unsigned char *data, size_t len, char out_hex[65]) {
    if (!out_hex || (!data && len)) return false;
    unsigned char digest[32];
    unsigned int dlen = 0;
    if (EVP_Digest(data ? data : (const unsigned char *)"", len, digest, &dlen, EVP_sha256(),
                   NULL) != 1 ||
        dlen != 32)
        return false;
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[2 * i] = digits[digest[i] >> 4];
        out_hex[2 * i + 1] = digits[digest[i] & 15];
    }
    out_hex[64] = 0;
    return true;
}

bool community_verify_sha256(const unsigned char *data, size_t len, const char *expected_hex) {
    if (!expected_hex || strlen(expected_hex) != 64) return false;
    char norm[65];
    for (int i = 0; i < 64; i++) {
        unsigned char c = (unsigned char)expected_hex[i];
        if (!isxdigit(c)) return false;
        norm[i] = (char)tolower(c);
    }
    norm[64] = 0;
    char actual[65];
    if (!community_sha256_hex(data, len, actual)) return false;
    return CRYPTO_memcmp(actual, norm, 64) == 0;
}

struct starter_entry {
    const char *id;
    const char *name;
    const char *author;
    const char *version;
    const char *description;
    enum community_item_kind kind;
    const char *license;
    const char *payload;
};

static const struct starter_entry starter_entries[] = {
    {"pear-midnight-glass", "Midnight Glass", "Pear Editorial", "1.0.0",
     "Deep obsidian backdrop with electric lime accent and frosted liquid glass.",
     COMMUNITY_THEME, "GPL-3.0-only",
     "{\"format\":4,\"name\":\"Midnight Glass\",\"accent\":\"#dafa67\","
     "\"window\":\"#0d1117\",\"side\":\"#11161f\",\"panel\":\"#171d28\","
     "\"player\":\"#131820\",\"text\":\"#f5f7fa\",\"muted\":\"#9aa4b2\",\"light\":false}"},
    {"pear-warm-amber", "Warm Analog Amber", "Pear Editorial", "1.0.0",
     "Studio tape warmth with amber highlights and low-glare charcoal panels.",
     COMMUNITY_THEME, "GPL-3.0-only",
     "{\"format\":4,\"name\":\"Warm Analog Amber\",\"accent\":\"#f5b041\","
     "\"window\":\"#161210\",\"side\":\"#1d1714\",\"panel\":\"#251e19\","
     "\"player\":\"#1a1512\",\"text\":\"#faf3e8\",\"muted\":\"#b8a99a\",\"light\":false}"},
    {"pear-emerald-studio", "Emerald Studio", "Pear Editorial", "1.0.0",
     "Clean conifer greens paired with crisp neutral glass surfaces.",
     COMMUNITY_THEME, "GPL-3.0-only",
     "{\"format\":4,\"name\":\"Emerald Studio\",\"accent\":\"#34d399\","
     "\"window\":\"#0b1613\",\"side\":\"#10201c\",\"panel\":\"#152923\","
     "\"player\":\"#0f1c18\",\"text\":\"#ecfdf5\",\"muted\":\"#8fb3a5\",\"light\":false}"},
    {"pear-obs-overlay", "OBS Now-Playing Helper", "Pear Community", "1.0.0",
     "Quick commands for copying now-playing metadata and OBS widget snippets.",
     COMMUNITY_PLUGIN, "GPL-3.0-only",
     "{\"format\":1,\"id\":\"pear-obs-overlay\",\"name\":\"OBS Now-Playing Helper\","
     "\"description\":\"Copy formatted now-playing text for streams and widgets.\","
     "\"commands\":[{\"title\":\"Copy OBS track banner\",\"action\":\"copy\","
     "\"text\":\"Now Playing: {title} — {artist}\"},"
     "{\"title\":\"Copy track & album\",\"action\":\"copy\","
     "\"text\":\"{title} · {artist} ({album})\"}]}"},
    {"pear-rehearsal-pro", "Practice Loop Toolkit", "Pear Community", "1.0.0",
     "Extended speed presets and phrase-loop shortcuts for musicians.",
     COMMUNITY_PLUGIN, "GPL-3.0-only",
     "{\"format\":1,\"id\":\"pear-rehearsal-pro\",\"name\":\"Practice Loop Toolkit\","
     "\"description\":\"Half-speed, 75%, 90%, and instant 10-second rewind shortcuts.\","
     "\"commands\":[{\"title\":\"Half speed (0.5x)\",\"action\":\"speed\",\"value\":0.5},"
     "{\"title\":\"Slow practice (0.75x)\",\"action\":\"speed\",\"value\":0.75},"
     "{\"title\":\"Near tempo (0.9x)\",\"action\":\"speed\",\"value\":0.9},"
     "{\"title\":\"Rewind 10 seconds\",\"action\":\"seek\",\"value\":-10}]}"}
};

int community_starter_catalog(struct community_item *out, int max_out) {
    if (!out || max_out <= 0) return 0;
    int n = 0;
    for (size_t i = 0; i < LEN(starter_entries) && n < max_out; i++) {
        const struct starter_entry *e = &starter_entries[i];
        struct community_item *dst = &out[n++];
        memset(dst, 0, sizeof *dst);
        COPY(dst->id, e->id);
        COPY(dst->name, e->name);
        COPY(dst->author, e->author);
        COPY(dst->version, e->version);
        COPY(dst->description, e->description);
        dst->kind = e->kind;
        COPY(dst->license, e->license);
        dst->bundled = true;
        community_sha256_hex((const unsigned char *)e->payload, strlen(e->payload), dst->sha256);
    }
    return n;
}

static bool parse_catalog_item(json_t *obj, struct community_item *out) {
    if (!json_is_object(obj) || !out) return false;
    memset(out, 0, sizeof *out);
    const char *id = json_string_value(json_object_get(obj, "id"));
    const char *name = json_string_value(json_object_get(obj, "name"));
    const char *kind_s = json_string_value(json_object_get(obj, "kind"));
    const char *version = json_string_value(json_object_get(obj, "version"));
    const char *sha = json_string_value(json_object_get(obj, "sha256"));
    const char *url = json_string_value(json_object_get(obj, "downloadUrl"));
    if (!url) url = json_string_value(json_object_get(obj, "url"));
    const char *author = json_string_value(json_object_get(obj, "author"));
    const char *desc = json_string_value(json_object_get(obj, "description"));
    const char *lic = json_string_value(json_object_get(obj, "license"));

    if (!valid_slug(id) || !name || !*name || has_ctrl(name) || !kind_s || !version || !*version ||
        has_ctrl(version) || !sha || strlen(sha) != 64)
        return false;
    for (int i = 0; i < 64; i++)
        if (!isxdigit((unsigned char)sha[i])) return false;
    if (!strcasecmp(kind_s, "theme")) out->kind = COMMUNITY_THEME;
    else if (!strcasecmp(kind_s, "plugin")) out->kind = COMMUNITY_PLUGIN;
    else return false;
    if (!url || !valid_https_or_loopback(url, false)) return false;
    if ((author && has_ctrl(author)) || (desc && has_ctrl(desc)) || (lic && has_ctrl(lic)))
        return false;

    COPY(out->id, id);
    COPY(out->name, name);
    COPY(out->version, version);
    for (int i = 0; i < 64; i++)
        out->sha256[i] = (char)tolower((unsigned char)sha[i]);
    out->sha256[64] = 0;
    COPY(out->download_url, url);
    COPY(out->author, author ? author : "Community");
    COPY(out->description, desc ? desc : "");
    COPY(out->license, lic ? lic : "Unknown");
    out->bundled = false;
    return true;
}

bool community_catalog_parse(const char *json_text, size_t len, struct community_item *out,
                             int max_out, int *out_count) {
    if (out_count) *out_count = 0;
    if (!json_text || !len || len > 512 * 1024 || !out || max_out <= 0) return false;
    json_t *root = json_loadb(json_text, len, JSON_REJECT_DUPLICATES, NULL);
    if (!root) return false;
    json_t *arr = json_is_array(root) ? root : json_object_get(root, "items");
    if (!json_is_array(arr)) {
        json_decref(root);
        return false;
    }
    int n = 0;
    size_t i;
    json_t *entry;
    json_array_foreach(arr, i, entry) {
        if (n >= max_out) break;
        if (parse_catalog_item(entry, &out[n])) ++n;
    }
    json_decref(root);
    if (out_count) *out_count = n;
    return n > 0;
}

static bool write_atomic_bytes(const char *path, const unsigned char *data, size_t len) {
    if (!path || *path != '/' || !data || !len) return false;
    char tmp[PATH_MAX];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof tmp) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t written = 0;
    bool ok = true;
    while (written < len) {
        ssize_t w = write(fd, data + written, len - written);
        if (w <= 0) {
            ok = false;
            break;
        }
        written += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool community_install_verified(struct app *a, const struct community_item *item,
                                const unsigned char *payload, size_t payload_len,
                                bool user_consented, char *installed_path, size_t path_cap,
                                char *err, size_t err_cap) {
    if (!user_consented) {
        set_err(err, err_cap, "Explicit user install consent is required");
        return false;
    }
    if (!a || !a->root[0] || !item || !payload || !payload_len || payload_len > 256 * 1024) {
        set_err(err, err_cap, "Invalid catalog item or payload");
        return false;
    }
    if (!valid_slug(item->id)) {
        set_err(err, err_cap, "Unsafe catalog item ID");
        return false;
    }
    if (!community_verify_sha256(payload, payload_len, item->sha256)) {
        set_err(err, err_cap, "SHA-256 integrity verification failed (hash mismatch)");
        return false;
    }
    // Validate JSON payload structure before unpacking to disk.
    json_t *parsed = json_loadb((const char *)payload, payload_len, JSON_REJECT_DUPLICATES, NULL);
    if (!parsed || !json_is_object(parsed)) {
        json_decref(parsed);
        set_err(err, err_cap, "Catalog payload is not a valid JSON object");
        return false;
    }
    json_decref(parsed);

    const char *subdir = item->kind == COMMUNITY_PLUGIN ? "plugins" : "themes";
    char dir[PATH_MAX], dest[PATH_MAX];
    int dn = snprintf(dir, sizeof dir, "%s/%s", a->root, subdir);
    if (dn <= 0 || (size_t)dn >= sizeof dir) {
        set_err(err, err_cap, "Install directory path too long");
        return false;
    }
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        set_err(err, err_cap, "Could not create destination directory");
        return false;
    }
    int pn = snprintf(dest, sizeof dest, "%s/%s.json", dir, item->id);
    if (pn <= 0 || (size_t)pn >= sizeof dest) {
        set_err(err, err_cap, "Install file path too long");
        return false;
    }
    if (!write_atomic_bytes(dest, payload, payload_len)) {
        set_err(err, err_cap, "Could not write verified catalog package");
        return false;
    }
    if (installed_path && path_cap) copy_text(installed_path, path_cap, dest);
    snprintf(a->status, sizeof a->status, "Installed %s (%s)", item->name,
             community_kind_name(item->kind));
    a->dirty = true;
    return true;
}

bool community_install_bundled(struct app *a, const char *item_id, bool user_consented,
                               char *installed_path, size_t path_cap, char *err, size_t err_cap) {
    if (!item_id || !*item_id) {
        set_err(err, err_cap, "Missing starter item ID");
        return false;
    }
    for (size_t i = 0; i < LEN(starter_entries); i++) {
        const struct starter_entry *e = &starter_entries[i];
        if (strcmp(e->id, item_id)) continue;
        struct community_item item = {0};
        COPY(item.id, e->id);
        COPY(item.name, e->name);
        COPY(item.author, e->author);
        COPY(item.version, e->version);
        COPY(item.description, e->description);
        item.kind = e->kind;
        COPY(item.license, e->license);
        item.bundled = true;
        community_sha256_hex((const unsigned char *)e->payload, strlen(e->payload), item.sha256);
        return community_install_verified(a, &item, (const unsigned char *)e->payload,
                                          strlen(e->payload), user_consented, installed_path,
                                          path_cap, err, err_cap);
    }
    set_err(err, err_cap, "Starter catalog item not found");
    return false;
}

struct fetch_buf {
    char *data;
    size_t used, cap;
};

static size_t fetch_write(char *ptr, size_t size, size_t nmemb, void *ud) {
    struct fetch_buf *b = ud;
    size_t bytes = size * nmemb;
    if (!bytes || b->used + bytes >= b->cap) return 0;
    memcpy(b->data + b->used, ptr, bytes);
    b->used += bytes;
    b->data[b->used] = 0;
    return bytes;
}

bool community_catalog_fetch(struct app *a, const char *registry_url, struct community_item *out,
                             int max_out, int *out_count, char *err, size_t err_cap) {
    if (out_count) *out_count = 0;
    if (!out || max_out <= 0) return false;
    if (!registry_url || !*registry_url || (a && (a->offline || a->guest))) {
        int n = community_starter_catalog(out, max_out);
        if (out_count) *out_count = n;
        return n > 0;
    }
    if (!community_registry_url_valid(registry_url)) {
        set_err(err, err_cap, "Registry URL must use https:// (or localhost)");
        return false;
    }
    CURL *eh = curl_easy_init();
    if (!eh) {
        set_err(err, err_cap, "Could not initialize HTTP client");
        return false;
    }
    size_t cap = 256 * 1024;
    char *mem = malloc(cap);
    if (!mem) {
        curl_easy_cleanup(eh);
        return false;
    }
    mem[0] = 0;
    struct fetch_buf fb = {.data = mem, .used = 0, .cap = cap};
    curl_easy_setopt(eh, CURLOPT_URL, registry_url);
    curl_easy_setopt(eh, CURLOPT_WRITEFUNCTION, fetch_write);
    curl_easy_setopt(eh, CURLOPT_WRITEDATA, &fb);
    curl_easy_setopt(eh, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(eh, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(eh, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(eh, CURLOPT_USERAGENT, "Pear Music");
    CURLcode rc = curl_easy_perform(eh);
    long code = 0;
    curl_easy_getinfo(eh, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(eh);
    bool ok = rc == CURLE_OK && code >= 200 && code < 300 &&
              community_catalog_parse(mem, fb.used, out, max_out, out_count);
    free(mem);
    if (!ok) set_err(err, err_cap, "Could not fetch or validate community catalog");
    return ok;
}

// ============================================================================
// Self-Hosted Discord / OBS Web Now-Playing Widget
// ============================================================================

void community_widget_capture(const struct app *a, struct community_widget_state *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    COPY(out->user_name, "Pear Listener");
    COPY(out->accent_hex, "#dafa67");
    if (!a) return;
    if (a->accent) {
        unsigned r = a->accent & 0xffu;
        unsigned g = (a->accent >> 8) & 0xffu;
        unsigned b = (a->accent >> 16) & 0xffu;
        snprintf(out->accent_hex, sizeof out->accent_hex, "#%02x%02x%02x", r, g, b);
    }
    out->have_song = a->have_song;
    out->playing = a->playing;
    out->position = a->position >= 0 ? a->position : 0.0;
    out->duration = a->duration > 0 ? a->duration : (double)a->current.duration;
    out->progress = out->duration > 0 ? out->position / out->duration : 0.0;
    if (out->progress < 0.0) out->progress = 0.0;
    if (out->progress > 1.0) out->progress = 1.0;
    out->listeners = room_peer_count(a);
    if (a->have_song) {
        COPY(out->title, a->current.name);
        COPY(out->artist, a->current.artist);
        COPY(out->album, a->current.album);
        COPY(out->artwork_url, a->current.art);
    }
}

int community_widget_json(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 128) return -1;
    struct community_widget_state st;
    community_widget_capture(a, &st);
    time_t now = time(NULL);
    struct tm tm_buf;
    char date_str[32] = "2026-01-01", month_str[32] = "January";
    if (gmtime_r(&now, &tm_buf)) {
        strftime(date_str, sizeof date_str, "%Y-%m-%d", &tm_buf);
        strftime(month_str, sizeof month_str, "%B", &tm_buf);
    }
    char vanity[64], replay_time[32];
    snprintf(vanity, sizeof vanity, "%d listener%s", st.listeners, st.listeners == 1 ? "" : "s");
    int mins = (int)(st.position / 60.0);
    int secs = (int)st.position % 60;
    snprintf(replay_time, sizeof replay_time, "%d:%02d", mins, secs);

    json_t *albums = json_array();
    if (!albums) return -1;
    json_t *album_entry = json_pack("{s:s,s:s,s:s}", "title",
                                    st.album[0] ? st.album : (st.title[0] ? st.title : "Idle"),
                                    "artist", st.artist[0] ? st.artist : "Pear Music", "artUrl",
                                    st.artwork_url);
    if (!album_entry || json_array_append_new(albums, album_entry)) {
        json_decref(albums);
        return -1;
    }

    json_t *obj = json_pack(
        "{s:s,s:s,s:s,s:s,s:s,s:f,s:f,s:f,s:b,s:s,s:i,s:s,s:s,s:s,s:s,s:s,s:o}", "source",
        "pear-music", "title", st.title, "artist", st.artist, "album", st.album, "artworkUrl",
        st.artwork_url, "progress", st.progress, "position", st.position, "duration", st.duration,
        "playing", st.playing, "accentColor", st.accent_hex, "listeners", st.listeners, "userName",
        st.user_name, "replayDate", date_str, "vanityStat", vanity, "replayTime", replay_time,
        "replayMonth", month_str, "albums", albums);
    if (!obj) {
        json_decref(albums);
        return -1;
    }
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

static void escape_xml(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    size_t pos = 0;
    for (const char *p = src; p && *p && pos + 8 < cap; ++p) {
        const char *rep = NULL;
        if (*p == '&') rep = "&amp;";
        else if (*p == '<') rep = "&lt;";
        else if (*p == '>') rep = "&gt;";
        else if (*p == '"') rep = "&quot;";
        else if (*p == '\'') rep = "&#39;";
        if (rep) {
            size_t rl = strlen(rep);
            memcpy(dst + pos, rep, rl);
            pos += rl;
        } else {
            dst[pos++] = *p;
        }
    }
    dst[pos] = 0;
}

int community_widget_svg(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 256) return -1;
    struct community_widget_state st;
    community_widget_capture(a, &st);
    char e_title[512], e_artist[384], e_album[384];
    escape_xml(st.have_song && st.title[0] ? st.title : "Nothing Playing", e_title, sizeof e_title);
    escape_xml(st.have_song && st.artist[0] ? st.artist : "Pear Music", e_artist, sizeof e_artist);
    escape_xml(st.have_song ? st.album : "", e_album, sizeof e_album);
    int bar_w = (int)(st.progress * 320.0 + 0.5);
    if (bar_w < 0) bar_w = 0;
    if (bar_w > 320) bar_w = 320;
    const char *state_label = st.playing ? "PLAYING" : st.have_song ? "PAUSED" : "READY";
    int n = snprintf(
        out, cap,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"440\" height=\"120\" "
        "viewBox=\"0 0 440 120\" role=\"img\" aria-label=\"Pear Music Now Playing\">"
        "<defs><linearGradient id=\"bg\" x1=\"0\" y1=\"0\" x2=\"1\" y2=\"1\">"
        "<stop offset=\"0%%\" stop-color=\"#151c24\"/>"
        "<stop offset=\"100%%\" stop-color=\"#0e1118\"/></linearGradient></defs>"
        "<rect x=\"1\" y=\"1\" width=\"438\" height=\"118\" rx=\"18\" fill=\"url(#bg)\" "
        "stroke=\"#ffffff26\" stroke-width=\"1.5\"/>"
        "<rect x=\"18\" y=\"18\" width=\"6\" height=\"84\" rx=\"3\" fill=\"%s\"/>"
        "<text x=\"36\" y=\"34\" fill=\"%s\" font-family=\"system-ui,sans-serif\" "
        "font-size=\"10\" font-weight=\"700\" letter-spacing=\"1.5\">PEAR MUSIC · %s%s</text>"
        "<text x=\"36\" y=\"60\" fill=\"#fafaff\" font-family=\"system-ui,sans-serif\" "
        "font-size=\"18\" font-weight=\"700\">%s</text>"
        "<text x=\"36\" y=\"80\" fill=\"#bfc3cb\" font-family=\"system-ui,sans-serif\" "
        "font-size=\"13\">%s%s%s</text>"
        "<rect x=\"36\" y=\"94\" width=\"320\" height=\"6\" rx=\"3\" fill=\"#ffffff20\"/>"
        "<rect x=\"36\" y=\"94\" width=\"%d\" height=\"6\" rx=\"3\" fill=\"%s\"/>"
        "<text x=\"420\" y=\"100\" text-anchor=\"end\" fill=\"#9aa4b2\" "
        "font-family=\"system-ui,sans-serif\" font-size=\"11\">%d listening</text>"
        "</svg>",
        st.accent_hex, st.accent_hex, state_label, st.listeners > 0 ? " · LIVE" : "", e_title,
        e_artist, e_album[0] ? " · " : "", e_album, bar_w, st.accent_hex, st.listeners);
    return (n > 0 && (size_t)n < cap) ? n : -1;
}

int community_widget_html(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 512) return -1;
    struct community_widget_state st;
    community_widget_capture(a, &st);
    char e_title[512], e_artist[384], e_album[384];
    escape_xml(st.have_song && st.title[0] ? st.title : "Nothing Playing", e_title, sizeof e_title);
    escape_xml(st.have_song && st.artist[0] ? st.artist : "Pear Music", e_artist, sizeof e_artist);
    escape_xml(st.have_song ? st.album : "", e_album, sizeof e_album);
    int pct = (int)(st.progress * 100.0 + 0.5);
    int n = snprintf(
        out, cap,
        "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\">"
        "<title>Pear Music Widget</title><style>"
        "body{margin:0;background:transparent;font:14px system-ui,sans-serif;color:#fafaff}"
        ".card{width:420px;padding:16px 20px;border-radius:18px;background:rgba(18,22,30,.86);"
        "border:1px solid rgba(255,255,255,.16);backdrop-filter:blur(14px)}"
        ".tag{font-size:10px;font-weight:700;letter-spacing:1.4px;color:%s}"
        ".t{font-size:18px;font-weight:700;margin:6px 0 2px;white-space:nowrap;overflow:hidden;"
        "text-overflow:ellipsis}.sub{color:#bfc3cb;font-size:13px;white-space:nowrap;"
        "overflow:hidden;text-overflow:ellipsis}.bar{height:5px;border-radius:3px;"
        "background:rgba(255,255,255,.14);margin-top:12px;overflow:hidden}"
        ".fill{height:100%%;width:%d%%;background:%s}</style>"
        "<div class=\"card\"><div class=\"tag\">PEAR MUSIC · %s · %d LISTENING</div>"
        "<div class=\"t\">%s</div><div class=\"sub\">%s%s%s</div>"
        "<div class=\"bar\"><div class=\"fill\"></div></div></div></html>",
        st.accent_hex, pct, st.accent_hex, st.playing ? "PLAYING" : "PAUSED", st.listeners, e_title,
        e_artist, e_album[0] ? " · " : "", e_album);
    return (n > 0 && (size_t)n < cap) ? n : -1;
}

static bool curl_webhook_post(const char *url, const char *json_body, int *http_status, void *ctx) {
    (void)ctx;
    CURL *eh = curl_easy_init();
    if (!eh) return false;
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    hdrs = curl_slist_append(hdrs, "User-Agent: Pear Music");
    curl_easy_setopt(eh, CURLOPT_URL, url);
    curl_easy_setopt(eh, CURLOPT_POST, 1L);
    curl_easy_setopt(eh, CURLOPT_POSTFIELDS, json_body ? json_body : "{}");
    curl_easy_setopt(eh, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(eh, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(eh, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(eh, CURLOPT_CONNECTTIMEOUT, 4L);
    CURLcode rc = curl_easy_perform(eh);
    long code = 0;
    curl_easy_getinfo(eh, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(eh);
    if (http_status) *http_status = (int)code;
    return rc == CURLE_OK;
}

bool community_widget_push(const struct app *a, const char *webhook_url, community_post_fn post_fn,
                           void *ctx, char *err, size_t err_cap) {
    if (!webhook_url || !*webhook_url) {
        set_err(err, err_cap, "No widget webhook URL configured");
        return false;
    }
    if (!community_webhook_url_valid(webhook_url)) {
        set_err(err, err_cap, "Webhook URL must use https:// (or localhost)");
        return false;
    }
    if (a && (a->offline || a->guest)) {
        set_err(err, err_cap, "Widget webhook push unavailable offline or in guest mode");
        return false;
    }
    char payload[4096];
    if (community_widget_json(a, payload, sizeof payload) <= 0) {
        set_err(err, err_cap, "Could not serialize widget payload");
        return false;
    }
    community_post_fn fn = post_fn ? post_fn : curl_webhook_post;
    int status = 0;
    if (!fn(webhook_url, payload, &status, ctx) || status < 200 || status >= 300) {
        set_err(err, err_cap, "Widget webhook endpoint rejected payload");
        return false;
    }
    return true;
}
