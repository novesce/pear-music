// SPDX-License-Identifier: GPL-3.0-only
// Song details sheet. SongInfo.js sends only what Apple's catalog has for a
// song; this file shows exactly that and never fills a gap with a guess.
#include "songinfo.h"
#include "controls.h"
#include "firefox.h"
#include "panels.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

// A few recent songs, so reopening a sheet costs no second request.
enum { KEPT = 8 };
static struct {
    struct songinfo entries[KEPT], scratch;
    unsigned used[KEPT], clock;
    char pending[24], failed[24];
    bool asking; // inside firefox_song_details, which can fail synchronously
} memo;

// Display text only: the page already refuses controls, so this is a backstop.
static bool visible(const char *s) {
    if (!s || !*s) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return false;
    return true;
}
static const char *str(json_t *o, const char *key) {
    const char *s = json_string_value(json_object_get(o, key));
    return visible(s) ? s : "";
}
static int whole(json_t *o, const char *key, int max) {
    json_t *v = json_object_get(o, key);
    json_int_t n = json_is_integer(v) ? json_integer_value(v) : 0;
    return n > 0 && n <= max ? (int)n : 0;
}
static int percent(json_t *o, const char *key) {
    json_t *v = json_object_get(o, key);
    double d = json_is_number(v) ? json_number_value(v) : -1;
    return d >= 0 && d <= 1 ? (int)lround(d * 100) : -1;
}
// Append with a separator, never past the buffer.
static void join(char *out, size_t n, const char *sep, const char *s) {
    size_t used = strlen(out);
    if (!*s || used + (used ? strlen(sep) : 0) + strlen(s) >= n) return;
    snprintf(out + used, n - used, "%s%s", used ? sep : "", s);
}

bool songinfo_key(const char *tonic, const char *mode, char *out, size_t n) {
    if (!tonic || !mode || n == 0) return false;
    out[0] = 0;
    size_t len = strlen(tonic);
    if (len < 1 || len > 2 || tonic[0] < 'A' || tonic[0] > 'G' || (len == 2 && tonic[1] != '#' && tonic[1] != 'b') ||
        (strcmp(mode, "major") && strcmp(mode, "minor")))
        return false;
    const char *accidental = len == 1 ? "" : tonic[1] == '#' ? "♯" : "♭";
    int w = snprintf(out, n, "%c%s %s", tonic[0], accidental, mode);
    if (w < 0 || (size_t)w >= n) {
        out[0] = 0;
        return false;
    }
    return true;
}

bool songinfo_date(const char *iso, char *out, size_t n) {
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (!iso || n == 0) return false;
    out[0] = 0;
    size_t len = strlen(iso);
    if ((len != 4 && len != 10) || strspn(iso, "0123456789") != 4) return false;
    int w;
    if (len == 4)
        w = snprintf(out, n, "%s", iso);
    else {
        if (iso[4] != '-' || iso[7] != '-' || strspn(iso + 5, "0123456789") != 2 ||
            strspn(iso + 8, "0123456789") != 2)
            return false;
        int month = (iso[5] - '0') * 10 + iso[6] - '0', day = (iso[8] - '0') * 10 + iso[9] - '0';
        if (month < 1 || month > 12 || day < 1 || day > 31) return false;
        w = snprintf(out, n, "%d %s %.4s", day, months[month - 1], iso);
    }
    if (w < 0 || (size_t)w >= n) {
        out[0] = 0;
        return false;
    }
    return true;
}

void songinfo_title(const char *apple, char *out, size_t n) {
    if (n == 0) return;
    copy_text(out, n, apple);
    if (!*out) return;
    // Only an all-capitals English heading is recased. Anything else is
    // Apple's own spelling, in whatever language the storefront uses.
    bool capitals = true;
    for (const char *p = out; *p; p++)
        if (*p >= 'a' && *p <= 'z') capitals = false;
    for (char *p = out + 1; capitals && *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 'a' - 'A';
}

static void audio(json_t *traits, char *out, size_t n) {
    bool has[4] = {false};
    static const char *const keys[] = {"atmos", "spatial", "hi-res-lossless", "lossless"};
    static const char *const names[] = {"Dolby Atmos", "Spatial Audio", "Hi-Res Lossless", "Lossless"};
    json_t *v;
    size_t i;
    json_array_foreach(traits, i, v) {
        for (int k = 0; k < 4; k++)
            if (json_is_string(v) && !strcmp(json_string_value(v), keys[k])) has[k] = true;
    }
    // Apple's spatial audio is the Atmos mix, and hi-res is lossless too.
    if (has[0]) has[1] = false;
    if (has[2]) has[3] = false;
    out[0] = 0;
    for (int k = 0; k < 4; k++)
        if (has[k]) join(out, n, " · ", names[k]);
}

static void credits(json_t *groups, struct songinfo *out) {
    json_t *g, *p, *r;
    size_t i, j, k;
    json_array_foreach(groups, i, g) {
        if (out->groups_n == SONGINFO_GROUPS) break;
        json_t *people = json_object_get(g, "people");
        if (!*str(g, "title") || !json_array_size(people)) continue;
        struct songinfo_group *group = &out->groups[out->groups_n];
        *group = (struct songinfo_group){0};
        COPY(group->kind, str(g, "kind"));
        songinfo_title(str(g, "title"), group->title, sizeof group->title);
        json_array_foreach(people, j, p) {
            if (out->people_n == SONGINFO_PEOPLE) break;
            if (!*str(p, "name")) continue;
            struct songinfo_person *person = &out->people[out->people_n++];
            *person = (struct songinfo_person){.group = out->groups_n};
            COPY(person->name, str(p, "name"));
            json_array_foreach(json_object_get(p, "roles"), k, r) {
                const char *role = json_string_value(r);
                if (visible(role)) join(person->roles, sizeof person->roles, ", ", role);
            }
            group->count++;
        }
        if (group->count) out->groups_n++;
    }
}

bool songinfo_parse(json_t *d, const char *id, struct songinfo *out) {
    *out = (struct songinfo){.energy = -1, .danceability = -1, .acousticness = -1};
    if (!json_is_object(d) || !song_id(id) || strcmp(str(d, "id"), id) || !*str(d, "name")) return false;
    COPY(out->id, id);
    COPY(out->name, str(d, "name"));
    COPY(out->artist, str(d, "artist"));
    COPY(out->artist_name, str(d, "artistName"));
    COPY(out->album, str(d, "album"));
    COPY(out->composer, str(d, "composer"));
    COPY(out->label, str(d, "label"));
    if (song_id(str(d, "artistId"))) COPY(out->artist_id, str(d, "artistId"));
    const char *isrc = str(d, "isrc");
    if (strlen(isrc) == 12) COPY(out->isrc, isrc);
    json_t *v;
    size_t i;
    json_array_foreach(json_object_get(d, "genres"), i, v) {
        if (visible(json_string_value(v))) join(out->genres, sizeof out->genres, " · ", json_string_value(v));
    }
    songinfo_date(str(d, "released"), out->released, sizeof out->released);
    out->duration_ms = whole(d, "durationInMillis", 86400000);
    out->track = whole(d, "track", 999);
    out->disc = whole(d, "disc", 99);
    audio(json_object_get(d, "audioTraits"), out->audio, sizeof out->audio);
    out->digital_master = json_is_true(json_object_get(d, "digitalMaster"));
    out->tempo = whole(d, "tempo", 400);
    if (out->tempo < 20) out->tempo = 0;
    json_t *key = json_object_get(d, "key");
    songinfo_key(str(key, "tonic"), str(key, "mode"), out->key, sizeof out->key);
    out->energy = percent(d, "energy");
    out->danceability = percent(d, "danceability");
    out->acousticness = percent(d, "acousticness");
    json_t *rank = json_object_get(d, "albumRank");
    out->rank_of = whole(rank, "of", 500);
    out->rank = out->rank_of > 1 ? whole(rank, "rank", out->rank_of) : 0;
    if (!out->rank) out->rank_of = 0;
    credits(json_object_get(d, "credits"), out);
    return true;
}

const struct songinfo *songinfo_cached(const char *id) {
    for (int i = 0; id && *id && i < KEPT; i++)
        if (memo.used[i] && !strcmp(memo.entries[i].id, id)) {
            memo.used[i] = ++memo.clock;
            return &memo.entries[i];
        }
    return NULL;
}
void songinfo_forget(void) { memset(&memo, 0, sizeof memo); }

static void keep(const struct songinfo *s) {
    int slot = 0;
    for (int i = 0; i < KEPT; i++) {
        if (memo.used[i] && !strcmp(memo.entries[i].id, s->id)) {
            slot = i;
            break;
        }
        if (memo.used[i] < memo.used[slot]) slot = i;
    }
    memo.entries[slot] = *s;
    memo.used[slot] = ++memo.clock;
}

static void details_received(void *opaque, json_t *data) {
    struct app *a = opaque;
    char id[24];
    COPY(id, memo.pending);
    memo.pending[0] = 0;
    if (songinfo_parse(data, id, &memo.scratch))
        keep(&memo.scratch);
    else
        COPY(memo.failed, id);
    a->dirty = true;
    // Redraw an open sheet: this song's details, or start the read for a
    // song chosen while another one was loading.
    struct controls *c = a->controls;
    if (!memo.asking && c && c->sheet == SONG_DETAILS) open_menu(a, SONG_DETAILS);
}

static void row(struct app *a, enum icon_id icon, const char *title, const char *detail, int op) {
    if (detail && *detail) option(a, icon, title, detail, op, 0);
}
static void number_row(struct app *a, enum icon_id icon, const char *title, int value, const char *unit) {
    char text[48];
    if (value < 0) return;
    snprintf(text, sizeof text, "%d%s", value, unit);
    option(a, icon, title, text, TEXT_ONLY, 0);
}

// What the list row or the catalog already told us, while Apple answers.
static void basics(struct app *a, const struct song *t) {
    char length[16] = "";
    row(a, ICON_USER, "Artist", t->artist, GO_ARTIST);
    row(a, ICON_LIST, "Album", t->album, GO_ALBUM);
    if (t->duration > 0) snprintf(length, sizeof length, "%d:%02d", t->duration / 60, t->duration % 60);
    row(a, ICON_TIMER, "Length", length, TEXT_ONLY);
}

static void details(struct app *a, const struct songinfo *s) {
    char text[96] = "";
    row(a, ICON_USER, "Artist", s->artist, GO_ARTIST);
    row(a, ICON_LIST, "Album", s->album, GO_ALBUM);
    if (s->people_n) {
        snprintf(text, sizeof text, "%d", s->people_n);
        option(a, ICON_LIST, "Credits", text, OPEN, SONG_CREDITS);
    }
    if (s->rank) {
        snprintf(text, sizeof text, "#%d of %d on the album", s->rank, s->rank_of);
        row(a, ICON_CHART, "Popularity", text, TEXT_ONLY);
    }
    if (s->tempo) number_row(a, ICON_MUSIC, "Tempo", s->tempo, " BPM");
    row(a, ICON_MUSIC, "Key", s->key, TEXT_ONLY);
    button(a, ICON_RADIO, "Start station from song", CREATE_STATION, 0);
    if (*s->artist_id)
        option(a, ICON_RADIO, "Start artist station", *s->artist_name ? s->artist_name : s->artist, CREATE_STATION, 1);
    row(a, ICON_MUSIC, "Composer", s->composer, TEXT_ONLY);
    row(a, ICON_COMPASS, "Genre", s->genres, TEXT_ONLY);
    row(a, ICON_TIMER, "Released", s->released, TEXT_ONLY);
    if (s->duration_ms > 0) {
        int seconds = s->duration_ms / 1000;
        snprintf(text, sizeof text, "%d:%02d", seconds / 60, seconds % 60);
        row(a, ICON_TIMER, "Length", text, TEXT_ONLY);
    }
    if (s->track) {
        if (s->disc > 1)
            snprintf(text, sizeof text, "%d · disc %d", s->track, s->disc);
        else
            snprintf(text, sizeof text, "%d", s->track);
        row(a, ICON_LIST, "Track", text, TEXT_ONLY);
    }
    row(a, ICON_MUSIC, "Label", s->label, TEXT_ONLY);
    number_row(a, ICON_CHART, "Energy", s->energy, "%");
    number_row(a, ICON_CHART, "Danceability", s->danceability, "%");
    number_row(a, ICON_CHART, "Acousticness", s->acousticness, "%");
    row(a, ICON_SOUND, "Audio", s->audio, TEXT_ONLY);
    if (s->digital_master) option(a, ICON_SOUND, "Apple Digital Master", "Yes", TEXT_ONLY, 0);
    row(a, ICON_LINK, "ISRC", s->isrc, TEXT_ONLY);
}
static void show_credits(struct app *a, const struct songinfo *s) {
    struct controls *c = a->controls;
    COPY(c->title, "Credits");
    COPY(c->hint, s->name);
    button(a, ICON_LEFT, "Song details", OPEN, SONG_DETAILS);
    char text[32];
    for (int g = 0; g < s->groups_n; g++) {
        snprintf(text, sizeof text, "%d", s->groups[g].count);
        option(a, ICON_LIST, s->groups[g].title, text, TEXT_ONLY, 0);
        for (int p = 0; p < s->people_n; p++)
            if (s->people[p].group == g) option(a, ICON_USER, s->people[p].name, s->people[p].roles, TEXT_ONLY, 0);
    }
}

void songinfo_menu(struct app *a) {
    struct controls *c = a->controls;
    const struct song *t = &c->target;
    COPY(c->title, *t->name ? t->name : "Song details");
    if (!song_id(t->id) || t->video || t->path || *t->collection) {
        COPY(c->hint, "Song details come from the Apple Music catalog.");
        return;
    }
    const struct songinfo *s = songinfo_cached(t->id);
    if (s && c->sheet == SONG_CREDITS) {
        show_credits(a, s);
        return;
    }
    bool retry = false;
    if (!s && !strcmp(memo.failed, t->id)) {
        // Show the failure once; the next open asks Apple again.
        memo.failed[0] = 0;
        COPY(c->hint, "Apple Music couldn't send details for this song.");
        retry = true;
    } else if (!s && !strcmp(memo.pending, t->id))
        COPY(c->hint, "Loading details from Apple Music…");
    else if (!s && (a->offline || !a->ff))
        COPY(c->hint, "Connect to Apple Music for credits, tempo and key.");
    else if (!s && *memo.pending)
        COPY(c->hint, "Loading details for another song…");
    else if (!s) {
        COPY(memo.pending, t->id);
        memo.asking = true;
        bool asked = firefox_song_details(a->ff, t->id, details_received, a);
        memo.asking = false;
        if (asked && !strcmp(memo.pending, t->id))
            COPY(c->hint, "Loading details from Apple Music…");
        else {
            memo.pending[0] = memo.failed[0] = 0;
            COPY(c->hint, asked ? "Apple Music couldn't send details for this song."
                                : "Apple Music is busy. Try again in a moment.");
            retry = true;
        }
    }
    if (s) {
        COPY(c->title, s->name);
        details(a, s);
    } else
        basics(a, t);
    if (!s && !a->offline && a->ff) button(a, ICON_RADIO, "Start station from song", CREATE_STATION, 0);
    if (retry) button(a, ICON_RELOAD, "Try again", OPEN, SONG_DETAILS);
    button(a, ICON_SOUND, "Audio details", OPEN, INFO);
    button(a, ICON_LINK, "Copy Apple Music link", COPY_APPLE_LINK, 0);
}

// The offscreen renderer accepts the same projection as a catalog reply.
void songinfo_snapshot(struct app *a, const char *fixture, bool show_credits) {
    json_t *d = json_loads(fixture, JSON_REJECT_DUPLICATES, NULL);
    struct songinfo *s = &memo.scratch;
    if (songinfo_parse(d, str(d, "id"), s)) {
        keep(s);
        struct song *t = &a->controls->target;
        *t = (struct song){.duration = s->duration_ms / 1000};
        COPY(t->id, s->id);
        COPY(t->name, s->name);
        COPY(t->artist, s->artist);
        COPY(t->album, s->album);
        open_menu(a, show_credits ? SONG_CREDITS : SONG_DETAILS);
    }
    json_decref(d);
}
