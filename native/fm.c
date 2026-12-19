// SPDX-License-Identifier: GPL-3.0-only
#include "fm.h"
#include "room.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct fm {
    struct app *app;
    struct fm_station stations[FM_STATION_MAX];
    int count;
    char active_id[65];
    char broadcast_id[65];
    bool broadcasting;
    struct fm_presence presence;
    char store_path[PATH_MAX];
};

static int64_t now_epoch(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME, &t)) return 0;
    return (int64_t)t.tv_sec;
}

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) copy_text(err, cap, msg);
}

static bool has_ctrl_chars(const char *s) {
    if (!s) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        if (*p < 32 || *p == 127) return true;
    return false;
}

static bool valid_station_id(const char *id) {
    if (!id) return false;
    size_t n = strlen(id);
    if (n < 2 || n > 64) return false;
    if (strstr(id, "..")) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

static bool valid_http_url(const char *url, bool require_https) {
    if (!url || !*url) return false;
    size_t n = strlen(url);
    if (n >= 512) return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 32 || *p >= 127 || *p == '\\') return false;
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
    if (require_https && plain_http && strcmp(host, "127.0.0.1") && strcmp(host, "localhost"))
        return false;
    for (const char *p = host; *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return false;
    return true;
}

static bool apple_radio_id(const char *s) {
    return s && !strncmp(s, "ra.", 3) && s[3] >= '1' && s[3] <= '9' && strlen(s) <= 24 &&
           strspn(s + 3, "0123456789") == strlen(s + 3);
}

const char *fm_stream_kind_name(enum fm_stream_kind kind) {
    switch (kind) {
    case FM_STREAM_HLS: return "hls";
    case FM_STREAM_ICECAST: return "icecast";
    case FM_STREAM_SHOUTCAST: return "shoutcast";
    case FM_STREAM_APPLE_RADIO: return "apple";
    default: return "hls";
    }
}

static enum fm_stream_kind parse_kind(const char *s, const char *stream_url) {
    if (s && *s) {
        if (!strcasecmp(s, "hls") || !strcasecmp(s, "m3u8")) return FM_STREAM_HLS;
        if (!strcasecmp(s, "icecast")) return FM_STREAM_ICECAST;
        if (!strcasecmp(s, "shoutcast")) return FM_STREAM_SHOUTCAST;
        if (!strcasecmp(s, "apple") || !strcasecmp(s, "apple_radio")) return FM_STREAM_APPLE_RADIO;
    }
    if (apple_radio_id(stream_url)) return FM_STREAM_APPLE_RADIO;
    if (stream_url && strcasestr(stream_url, ".m3u8")) return FM_STREAM_HLS;
    if (stream_url && strcasestr(stream_url, "shoutcast")) return FM_STREAM_SHOUTCAST;
    return FM_STREAM_ICECAST;
}

bool fm_station_validate(const struct fm_station *st, char *err, size_t err_cap) {
    if (!st) {
        set_err(err, err_cap, "Missing station");
        return false;
    }
    if (!valid_station_id(st->id)) {
        set_err(err, err_cap, "Invalid station ID (use 2-64 alphanumeric, dot, dash, or underscore chars)");
        return false;
    }
    if (!st->name[0] || has_ctrl_chars(st->name)) {
        set_err(err, err_cap, "Station name is required and cannot contain control characters");
        return false;
    }
    if (has_ctrl_chars(st->genre) || has_ctrl_chars(st->description) ||
        has_ctrl_chars(st->host_name) || has_ctrl_chars(st->now_title) ||
        has_ctrl_chars(st->now_artist)) {
        set_err(err, err_cap, "Station metadata contains invalid control characters");
        return false;
    }
    if (st->kind == FM_STREAM_APPLE_RADIO) {
        if (!apple_radio_id(st->stream_url) && !valid_http_url(st->stream_url, true)) {
            set_err(err, err_cap, "Apple Radio station requires ra.<id> or https:// stream URL");
            return false;
        }
    } else {
        if (!valid_http_url(st->stream_url, false)) {
            set_err(err, err_cap, "Stream URL must be a valid http:// or https:// address");
            return false;
        }
    }
    if (st->artwork_url[0] && !valid_http_url(st->artwork_url, true)) {
        set_err(err, err_cap, "Artwork URL must be https:// (or localhost)");
        return false;
    }
    if (st->banner_url[0] && !valid_http_url(st->banner_url, true)) {
        set_err(err, err_cap, "Banner URL must be https:// (or localhost)");
        return false;
    }
    if (st->listeners < 0) {
        set_err(err, err_cap, "Listener count cannot be negative");
        return false;
    }
    return true;
}

static void seed_community_defaults(struct fm *f) {
    static const struct {
        const char *id, *name, *genre, *desc, *url;
        enum fm_stream_kind kind;
    } starters[] = {
        {"fm-groove-salad", "Groove Salad (SomaFM)", "Ambient / Downtempo",
         "A nicely chilled plate of ambient/downtempo beats and grooves.",
         "https://ice2.somafm.com/groovesalad-256-mp3", FM_STREAM_ICECAST},
        {"fm-drone-zone", "Drone Zone (SomaFM)", "Ambient",
         "Served best chilled, safe with most medications. Atmospheric textures.",
         "https://ice2.somafm.com/dronezone-256-mp3", FM_STREAM_ICECAST},
        {"fm-lush", "Lush (SomaFM)", "Electronic / Vocal",
         "Sensuous and mellow female vocals, mostly with an electronic influence.",
         "https://ice2.somafm.com/lush-128-mp3", FM_STREAM_ICECAST},
        {"fm-radio-paradise", "Radio Paradise Main Mix", "Eclectic / Lossless-Ready",
         "Listener-supported eclectic modern & classic rock, world, electronica.",
         "https://stream.radioparadise.com/aac-320", FM_STREAM_ICECAST}
    };
    for (size_t i = 0; i < LEN(starters) && f->count < FM_STATION_MAX; i++) {
        struct fm_station st = {0};
        COPY(st.id, starters[i].id);
        COPY(st.name, starters[i].name);
        COPY(st.genre, starters[i].genre);
        COPY(st.description, starters[i].desc);
        COPY(st.stream_url, starters[i].url);
        COPY(st.host_name, "Community Radio");
        st.kind = starters[i].kind;
        st.custom = false;
        f->stations[f->count++] = st;
    }
}

struct fm *fm_open(struct app *a) {
    struct fm *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->app = a;
    seed_community_defaults(f);
    if (a && a->root[0] && strlen(a->root) < sizeof f->store_path - 32) {
        snprintf(f->store_path, sizeof f->store_path, "%s/fm-stations.json", a->root);
        fm_load(f, f->store_path);
    }
    return f;
}

void fm_close(struct fm *f) { free(f); }

int fm_station_count(const struct fm *f) { return f ? f->count : 0; }

const struct fm_station *fm_station_at(const struct fm *f, int index) {
    return f && index >= 0 && index < f->count ? &f->stations[index] : NULL;
}

static int find_index(const struct fm *f, const char *id) {
    if (!f || !id || !*id) return -1;
    for (int i = 0; i < f->count; i++)
        if (!strcmp(f->stations[i].id, id)) return i;
    return -1;
}

const struct fm_station *fm_station_find(const struct fm *f, const char *id) {
    int idx = find_index(f, id);
    return idx >= 0 ? &f->stations[idx] : NULL;
}

static void maybe_autosave(const struct fm *f) {
    if (f && f->store_path[0]) fm_save(f, f->store_path);
}

bool fm_station_add(struct fm *f, const struct fm_station *st) {
    if (!f || !st || f->count >= FM_STATION_MAX) return false;
    if (!fm_station_validate(st, NULL, 0)) return false;
    if (find_index(f, st->id) >= 0) return false;
    f->stations[f->count++] = *st;
    maybe_autosave(f);
    return true;
}

bool fm_station_update(struct fm *f, const char *id, const struct fm_station *st) {
    if (!f || !id || !st) return false;
    int idx = find_index(f, id);
    if (idx < 0) return false;
    if (!fm_station_validate(st, NULL, 0)) return false;
    if (strcmp(id, st->id) && find_index(f, st->id) >= 0) return false;
    f->stations[idx] = *st;
    maybe_autosave(f);
    return true;
}

bool fm_station_remove(struct fm *f, const char *id) {
    if (!f || !id) return false;
    int idx = find_index(f, id);
    if (idx < 0) return false;
    if (!strcmp(f->active_id, id)) f->active_id[0] = 0;
    if (!strcmp(f->broadcast_id, id)) {
        f->broadcast_id[0] = 0;
        f->broadcasting = false;
    }
    --f->count;
    if (idx < f->count)
        memmove(&f->stations[idx], &f->stations[idx + 1],
                (size_t)(f->count - idx) * sizeof(struct fm_station));
    memset(&f->stations[f->count], 0, sizeof(struct fm_station));
    maybe_autosave(f);
    return true;
}

bool fm_station_set_now_playing(struct fm *f, const char *id, const char *title,
                                const char *artist, int listeners) {
    if (!f || !id || listeners < 0) return false;
    int idx = find_index(f, id);
    if (idx < 0) return false;
    if ((title && has_ctrl_chars(title)) || (artist && has_ctrl_chars(artist))) return false;
    COPY(f->stations[idx].now_title, title ? title : "");
    COPY(f->stations[idx].now_artist, artist ? artist : "");
    f->stations[idx].listeners = listeners;
    return true;
}

bool fm_station_set_broadcast(struct fm *f, const char *station_id, bool broadcasting) {
    if (!f) return false;
    if (!broadcasting) {
        f->broadcasting = false;
        f->broadcast_id[0] = 0;
        return true;
    }
    if (!station_id || find_index(f, station_id) < 0) return false;
    COPY(f->broadcast_id, station_id);
    f->broadcasting = true;
    return true;
}

bool fm_is_broadcasting(const struct fm *f) { return f && f->broadcasting; }

static bool parse_station_obj(json_t *obj, struct fm_station *out) {
    if (!json_is_object(obj) || !out) return false;
    memset(out, 0, sizeof *out);
    const char *id = json_string_value(json_object_get(obj, "id"));
    const char *name = json_string_value(json_object_get(obj, "name"));
    const char *stream = json_string_value(json_object_get(obj, "streamUrl"));
    if (!stream) stream = json_string_value(json_object_get(obj, "stream_url"));
    if (!stream) stream = json_string_value(json_object_get(obj, "url"));
    const char *genre = json_string_value(json_object_get(obj, "genre"));
    const char *desc = json_string_value(json_object_get(obj, "description"));
    const char *art = json_string_value(json_object_get(obj, "artworkUrl"));
    if (!art) art = json_string_value(json_object_get(obj, "artwork_url"));
    const char *banner = json_string_value(json_object_get(obj, "bannerUrl"));
    if (!banner) banner = json_string_value(json_object_get(obj, "banner_url"));
    const char *host = json_string_value(json_object_get(obj, "hostName"));
    if (!host) host = json_string_value(json_object_get(obj, "host"));
    const char *kind_s = json_string_value(json_object_get(obj, "kind"));
    if (!kind_s) kind_s = json_string_value(json_object_get(obj, "format"));

    if (!id || !name || !stream) return false;
    COPY(out->id, id);
    COPY(out->name, name);
    COPY(out->stream_url, stream);
    COPY(out->genre, genre ? genre : "");
    COPY(out->description, desc ? desc : "");
    COPY(out->artwork_url, art ? art : "");
    COPY(out->banner_url, banner ? banner : "");
    COPY(out->host_name, host ? host : "");
    out->kind = parse_kind(kind_s, stream);

    json_t *np = json_object_get(obj, "nowPlaying");
    if (json_is_object(np)) {
        const char *t = json_string_value(json_object_get(np, "title"));
        const char *ar = json_string_value(json_object_get(np, "artist"));
        if (t) COPY(out->now_title, t);
        if (ar) COPY(out->now_artist, ar);
    }
    json_t *ls = json_object_get(obj, "listeners");
    if (json_is_integer(ls)) out->listeners = (int)json_integer_value(ls);
    json_t *cust = json_object_get(obj, "custom");
    out->custom = cust ? json_is_true(cust) : true;
    return fm_station_validate(out, NULL, 0);
}

bool fm_manifest_parse(const char *json_text, size_t len, struct fm_station *out, int max_out,
                       int *out_count) {
    if (out_count) *out_count = 0;
    if (!json_text || !len || len > 512 * 1024 || !out || max_out <= 0) return false;
    json_t *root = json_loadb(json_text, len, JSON_REJECT_DUPLICATES, NULL);
    if (!root) return false;
    int n = 0;
    json_t *arr = NULL;
    if (json_is_array(root)) arr = root;
    else if (json_is_object(root)) {
        json_t *st = json_object_get(root, "stations");
        if (json_is_array(st)) arr = st;
        else {
            if (parse_station_obj(root, &out[0])) n = 1;
            json_decref(root);
            if (out_count) *out_count = n;
            return n == 1;
        }
    }
    if (!arr) {
        json_decref(root);
        return false;
    }
    size_t i;
    json_t *item;
    json_array_foreach(arr, i, item) {
        if (n >= max_out) break;
        if (parse_station_obj(item, &out[n])) ++n;
    }
    json_decref(root);
    if (out_count) *out_count = n;
    return n > 0;
}

bool fm_manifest_import(struct fm *f, const char *json_text, size_t len, int *imported_count) {
    if (imported_count) *imported_count = 0;
    if (!f) return false;
    struct fm_station parsed[FM_STATION_MAX];
    int n = 0;
    if (!fm_manifest_parse(json_text, len, parsed, FM_STATION_MAX, &n)) return false;
    int added = 0;
    for (int i = 0; i < n; i++) {
        parsed[i].custom = true;
        int existing = find_index(f, parsed[i].id);
        if (existing >= 0) {
            f->stations[existing] = parsed[i];
            ++added;
        } else if (f->count < FM_STATION_MAX) {
            f->stations[f->count++] = parsed[i];
            ++added;
        }
    }
    if (added) maybe_autosave(f);
    if (imported_count) *imported_count = added;
    return added > 0;
}

static json_t *station_to_json(const struct fm_station *st) {
    return json_pack("{s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:i,s:b,s:{s:s,s:s}}", "id", st->id,
                     "name", st->name, "genre", st->genre, "description", st->description,
                     "streamUrl", st->stream_url, "artworkUrl", st->artwork_url, "bannerUrl",
                     st->banner_url, "hostName", st->host_name, "kind",
                     fm_stream_kind_name(st->kind), "listeners", st->listeners, "custom",
                     st->custom, "nowPlaying", "title", st->now_title, "artist", st->now_artist);
}

int fm_manifest_export(const struct fm *f, char *out, size_t cap) {
    if (!f || !out || cap < 32) return -1;
    json_t *arr = json_array();
    if (!arr) return -1;
    for (int i = 0; i < f->count; i++) {
        json_t *item = station_to_json(&f->stations[i]);
        if (!item || json_array_append_new(arr, item)) {
            json_decref(arr);
            return -1;
        }
    }
    json_t *root = json_pack("{s:i,s:o}", "version", 1, "stations", arr);
    if (!root) {
        json_decref(arr);
        return -1;
    }
    size_t n = json_dumpb(root, out, cap - 1, JSON_COMPACT);
    json_decref(root);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

bool fm_save(const struct fm *f, const char *path) {
    if (!f || !path || *path != '/') return false;
    json_t *arr = json_array();
    if (!arr) return false;
    for (int i = 0; i < f->count; i++) {
        if (!f->stations[i].custom) continue;
        json_t *item = station_to_json(&f->stations[i]);
        if (!item || json_array_append_new(arr, item)) {
            json_decref(arr);
            return false;
        }
    }
    json_t *root = json_pack("{s:i,s:o}", "version", 1, "stations", arr);
    if (!root) {
        json_decref(arr);
        return false;
    }
    char *dump = json_dumps(root, JSON_INDENT(2));
    json_decref(root);
    if (!dump) return false;
    char tmp[PATH_MAX];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    if (tn < 0 || (size_t)tn >= sizeof tmp) {
        free(dump);
        return false;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        free(dump);
        return false;
    }
    size_t len = strlen(dump), written = 0;
    bool ok = true;
    while (written < len) {
        ssize_t w = write(fd, dump + written, len - written);
        if (w <= 0) {
            ok = false;
            break;
        }
        written += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    free(dump);
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool fm_load(struct fm *f, const char *path) {
    if (!f || !path || *path != '/') return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || st.st_size <= 0 || st.st_size > 512 * 1024) {
        fclose(fp);
        return false;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t n = fread(buf, 1, (size_t)st.st_size, fp);
    fclose(fp);
    buf[n] = 0;
    int imported = 0;
    // Load without triggering immediate re-save loop.
    char saved_path[PATH_MAX];
    COPY(saved_path, f->store_path);
    f->store_path[0] = 0;
    bool ok = fm_manifest_import(f, buf, n, &imported);
    COPY(f->store_path, saved_path);
    free(buf);
    return ok;
}

bool fm_tune(struct app *a, const char *station_id) {
    if (!a || !a->fm || !station_id) return false;
    const struct fm_station *st = fm_station_find(a->fm, station_id);
    if (!st) return false;
    COPY(a->fm->active_id, st->id);
    // Reflect active station metadata in status & current song if not playing Apple DRM.
    snprintf(a->status, sizeof a->status, "Tuned to %s (%s)", st->name,
             st->genre[0] ? st->genre : fm_stream_kind_name(st->kind));
    a->dirty = true;
    fm_update_presence(a);
    return true;
}

const struct fm_station *fm_active_station(const struct fm *f) {
    return f && f->active_id[0] ? fm_station_find(f, f->active_id) : NULL;
}

void fm_sync_radio_tab(struct app *a) {
    if (!a || !a->fm) return;
    struct list *l = &a->tabs[RADIO];
    for (int i = 0; i < a->fm->count && l->n < CAP; i++) {
        const struct fm_station *st = &a->fm->stations[i];
        bool exists = false;
        for (int j = 0; j < l->n; j++) {
            if (!strcmp(l->songs[j].id, st->id) || !strcmp(l->songs[j].name, st->name)) {
                exists = true;
                break;
            }
        }
        if (exists) continue;
        struct song *s = &l->songs[l->n++];
        memset(s, 0, sizeof *s);
        COPY(s->id, st->id);
        COPY(s->name, st->name);
        COPY(s->artist, st->genre[0] ? st->genre : "Community FM");
        COPY(s->album, st->host_name[0] ? st->host_name : "Community Station");
        if (st->artwork_url[0]) COPY(s->art, st->artwork_url);
    }
}

int fm_active_listener_count(const struct app *a) {
    if (!a) return 0;
    int total = room_peer_count(a);
    const struct fm_station *st = a->fm ? fm_active_station(a->fm) : NULL;
    if (st && st->listeners > 0) total += st->listeners;
    return total;
}

void fm_update_presence(struct app *a) {
    if (!a || !a->fm) return;
    struct fm_presence *p = &a->fm->presence;
    memset(p, 0, sizeof *p);
    const struct fm_station *st = fm_active_station(a->fm);
    if (a->fm->broadcasting) p->status = FM_BROADCASTING;
    else if (room_active(a)) p->status = FM_HOSTING;
    else if (a->playing || st) p->status = FM_LISTENING;
    else p->status = FM_OFFLINE;

    if (st) {
        COPY(p->station_id, st->id);
        COPY(p->station_name, st->name);
    }
    if (a->have_song) {
        COPY(p->track_title, a->current.name);
        COPY(p->track_artist, a->current.artist);
        COPY(p->track_album, a->current.album);
        COPY(p->artwork_url, a->current.art);
    } else if (st && st->now_title[0]) {
        COPY(p->track_title, st->now_title);
        COPY(p->track_artist, st->now_artist);
        COPY(p->artwork_url, st->artwork_url);
    }
    p->listener_count = fm_active_listener_count(a);
    p->playing = a->playing || (st != NULL);
    p->position = a->position;
    p->duration = a->duration;
    p->updated_at = now_epoch();
}

void fm_get_presence(const struct app *a, struct fm_presence *out) {
    if (!out) return;
    if (a && a->fm) *out = a->fm->presence;
    else memset(out, 0, sizeof *out);
}

static const char *presence_status_name(enum fm_presence_status s) {
    switch (s) {
    case FM_BROADCASTING: return "broadcasting";
    case FM_HOSTING: return "hosting";
    case FM_LISTENING: return "listening";
    default: return "offline";
    }
}

int fm_json_meta(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 64) return -1;
    int scount = a && a->fm ? a->fm->count : 0;
    bool bcast = a && a->fm ? a->fm->broadcasting : false;
    const char *relay = room_relay_url(a);
    json_t *obj = json_pack("{s:s,s:i,s:b,s:b,s:b,s:i,s:i,s:s}", "service", "pear-fm", "version",
                            1, "open", true, "broadcasting", bcast, "roomActive", room_active(a),
                            "stationCount", scount, "activeListeners", fm_active_listener_count(a),
                            "relayUrl", relay ? relay : "");
    if (!obj) return -1;
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

int fm_json_presence(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 64) return -1;
    struct fm_presence p;
    fm_get_presence(a, &p);
    if (p.updated_at == 0 && a) {
        // Compute live snapshot even if fm_update_presence was not explicitly invoked yet.
        p.status = room_active(a) ? FM_HOSTING : a->playing ? FM_LISTENING : FM_OFFLINE;
        p.listener_count = fm_active_listener_count(a);
        p.playing = a->playing;
        p.position = a->position;
        p.duration = a->duration;
        if (a->have_song) {
            COPY(p.track_title, a->current.name);
            COPY(p.track_artist, a->current.artist);
            COPY(p.track_album, a->current.album);
            COPY(p.artwork_url, a->current.art);
        }
        p.updated_at = now_epoch();
    }
    json_t *obj = json_pack(
        "{s:s,s:b,s:i,s:I,s:{s:s,s:s},s:{s:s,s:s,s:s,s:s,s:f,s:f}}", "status",
        presence_status_name(p.status), "playing", p.playing, "listenerCount", p.listener_count,
        "updatedAt", (json_int_t)p.updated_at, "station", "id", p.station_id, "name",
        p.station_name, "track", "title", p.track_title, "artist", p.track_artist, "album",
        p.track_album, "artworkUrl", p.artwork_url, "position", p.position, "duration",
        p.duration);
    if (!obj) return -1;
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

int fm_json_listeners(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 64) return -1;
    json_t *arr = json_array();
    if (!arr) return -1;
    int room_n = room_peer_count(a);
    for (int i = 0; i < room_n; i++) {
        const struct room_peer *peer = room_peer_at(a, i);
        if (!peer) continue;
        json_t *item = json_pack("{s:s,s:s,s:I,s:I,s:s}", "peerId", peer->peer_id, "name",
                                 peer->name, "joinedAt", (json_int_t)peer->joined_at, "lastSeen",
                                 (json_int_t)peer->last_seen, "source", "listening-room");
        if (!item || json_array_append_new(arr, item)) {
            json_decref(arr);
            return -1;
        }
    }
    json_t *obj = json_pack("{s:i,s:i,s:o}", "count", fm_active_listener_count(a),
                            "roomListeners", room_n, "listeners", arr);
    if (!obj) {
        json_decref(arr);
        return -1;
    }
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

int fm_json_stations_mine(const struct app *a, char *out, size_t cap) {
    if (!out || cap < 64) return -1;
    json_t *arr = json_array();
    if (!arr) return -1;
    if (a && a->fm) {
        for (int i = 0; i < a->fm->count; i++) {
            json_t *item = station_to_json(&a->fm->stations[i]);
            if (!item || json_array_append_new(arr, item)) {
                json_decref(arr);
                return -1;
            }
        }
    }
    json_t *obj = json_pack("{s:o}", "stations", arr);
    if (!obj) {
        json_decref(arr);
        return -1;
    }
    size_t n = json_dumpb(obj, out, cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= cap) return -1;
    out[n] = 0;
    return (int)n;
}

int fm_handle_route(const struct app *a, const char *path, char *out, size_t cap) {
    if (!path || !out || cap < 32) return 400;
    if (!strncmp(path, "/api/v1/fm", 10)) path += 10;
    int n = -1;
    if (!strcmp(path, "/meta")) n = fm_json_meta(a, out, cap);
    else if (!strcmp(path, "/presence")) n = fm_json_presence(a, out, cap);
    else if (!strcmp(path, "/listeners")) n = fm_json_listeners(a, out, cap);
    else if (!strcmp(path, "/stations/mine")) n = fm_json_stations_mine(a, out, cap);
    else {
        copy_text(out, cap, "{\"error\":{\"code\":\"not_found\",\"message\":\"Unknown FM route\"}}");
        return 404;
    }
    return n > 0 ? 200 : 500;
}
