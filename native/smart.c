// SPDX-License-Identifier: GPL-3.0-only
// Rules are saved, results are rebuilt on demand. Use the original desktop
// preferences format with optional Text and MaxSeconds extensions.
#include "smart.h"
#include <openssl/sha.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { MAX_PLAYS = 10000000 };
struct smart_rule smart_default(void) {
    return (struct smart_rule){.limit = 50};
}

static bool field(const char *s, size_t capacity, unsigned limit) {
    size_t n = strnlen(s, capacity);
    if (n >= capacity) return false;
    json_t *j = json_stringn(s, n);
    if (!j) return false;
    json_decref(j);
    unsigned length = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] < 0xa0) ||
            (*p == 0xe2 && ((p[1] == 0x80 && p[2] >= 0xa8 && p[2] <= 0xae) ||
                            (p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9))))
            return false;
        if ((*p & 0xc0) != 0x80) length += *p >= 0xf0 ? 2 : 1;
    }
    return length <= limit;
}
static bool valid(const struct smart_rule *r) {
    return r && field(r->name, sizeof r->name, 60) && field(r->text, sizeof r->text, 60) &&
           field(r->artist, sizeof r->artist, 120) && r->source >= SMART_BOTH &&
           r->source <= SMART_FAVORITES && r->order >= SMART_LATEST && r->order <= SMART_TITLE &&
           r->limit >= 1 && r->limit <= LIST_MAX && r->minimum >= 0 && r->minimum <= MAX_PLAYS &&
           r->max_seconds >= 0 && r->max_seconds <= 604800;
}
static void trim(char *s) {
    size_t begin = strspn(s, " ");
    if (begin) memmove(s, s + begin, strlen(s + begin) + 1);
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = 0;
}
bool smart_put(struct smart_set *set, int index, const struct smart_rule *rule) {
    if (!valid(rule) || index < -1 || index >= set->count || (index == -1 && set->count == SMART_RULES))
        return false;
    struct smart_rule copy = *rule;
    trim(copy.name);
    trim(copy.artist);
    trim(copy.text);
    if (!*copy.name) return false;
    for (int i = 0; i < set->count; i++)
        if (i != index && !strcasecmp(set->rules[i].name, copy.name)) return false;
    if (index == -1) index = set->count++;
    set->rules[index] = copy;
    return true;
}
bool smart_delete(struct smart_set *set, int index) {
    if (index < 0 || index >= set->count) return false;
    memmove(set->rules + index, set->rules + index + 1,
            (size_t)(--set->count - index) * sizeof set->rules[0]);
    memset(set->rules + set->count, 0, sizeof set->rules[0]);
    return true;
}
static bool string(json_t *source, const char *name, char *dest, size_t capacity) {
    json_t *item = json_object_get(source, name);
    if (!item) return true;
    if (!json_is_string(item) || json_string_length(item) >= capacity) return false;
    memcpy(dest, json_string_value(item), json_string_length(item) + 1);
    return true;
}
static int integer(json_t *item, int fallback) {
    if (!item) return fallback;
    json_int_t num = json_integer_value(item);
    return json_is_integer(item) && num >= 0 && num <= MAX_PLAYS ? (int)num : -1;
}
static int lookup(const struct smart_set *set, const char *key) {
    for (int i = 0; i < set->recorded; i++)
        if (!strcmp(set->starts[i].key, key)) return i;
    return -1;
}
void smart_load(struct smart_set *set, json_t *root) {
    memset(set, 0, sizeof *set);
    json_t *rules = json_object_get(root, "smartPlaylists"),
           *starts = json_object_get(root, "smartStarts");
    for (size_t i = 0; i < SMART_RULES && i < json_array_size(rules); i++) {
        json_t *item = json_array_get(rules, i);
        struct smart_rule r = smart_default();
        if (!string(item, "Name", r.name, sizeof r.name) ||
            !string(item, "Artist", r.artist, sizeof r.artist) ||
            !string(item, "Text", r.text, sizeof r.text))
            continue;
        r.source = integer(json_object_get(item, "Source"), 0);
        r.order = integer(json_object_get(item, "Order"), 0);
        r.minimum = integer(json_object_get(item, "Minimum"), 0);
        r.limit = integer(json_object_get(item, "Limit"), r.limit);
        r.max_seconds = integer(json_object_get(item, "MaxSeconds"), 0);
        smart_put(set, -1, &r);
    }
    for (size_t i = 0; i < CAP && i < json_array_size(starts); i++) {
        json_t *entry = json_array_get(starts, i);
        const char *key = json_string_value(json_array_get(entry, 0));
        int plays = integer(json_array_get(entry, 1), 0);
        if (!key || strlen(key) != 32 || strspn(key, "0123456789abcdef") != 32 || plays <= 0 ||
            lookup(set, key) >= 0)
            continue;
        struct smart_start *row = set->starts + set->recorded++;
        COPY(row->key, key);
        row->plays = (unsigned)plays;
    }
}
bool smart_save(const struct smart_set *set, json_t *root) {
    json_t *rules = json_array(), *starts = json_array();
    if (!rules || !starts) goto fail;
    for (int i = 0; i < set->count; i++) {
        const struct smart_rule *r = set->rules + i;
        json_t *row = json_pack("{s:s,s:s,s:s,s:i,s:i,s:i,s:i,s:i}", "Name", r->name, "Artist",
                                r->artist, "Text", r->text, "Source", r->source, "Order", r->order,
                                "Minimum", r->minimum, "Limit", r->limit, "MaxSeconds", r->max_seconds);
        if (!row || json_array_append_new(rules, row)) goto fail;
    }
    for (int i = 0; i < set->recorded; i++) {
        const struct smart_start *s = set->starts + i;
        if (json_array_append_new(starts, json_pack("[si]", s->key, (int)s->plays))) goto fail;
    }
    bool ok = !json_object_set(root, "smartPlaylists", rules) &&
              !json_object_set(root, "smartStarts", starts);
    json_decref(rules);
    json_decref(starts);
    return ok;
fail:
    json_decref(rules);
    json_decref(starts);
    return false;
}

// No title, artist, local path or stream URL is added to settings. Keep a
// bounded, most-recently-started list of 128-bit digest prefixes and counts.
static bool identify(const struct song *s, char key[33]) {
    if (*s->collection || !*s->name || s->video || !strncmp(s->id, "ra.", 3)) return false;
    const char *identity = s->path ? s->path : s->id;
    if (!*identity) return false;
    unsigned char digest[SHA256_DIGEST_LENGTH];
    if (!SHA256((const unsigned char *)identity, strlen(identity), digest)) return false;
    const char *hex = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        key[i * 2] = hex[digest[i] >> 4];
        key[i * 2 + 1] = hex[digest[i] & 15];
    }
    key[32] = 0;
    return true;
}
bool smart_played(struct smart_set *set, const struct app *a) {
    if (a->guest || !a->have_song || !a->play_count || a->play_count == set->seen || !a->playing ||
        a->pending)
        return false;
    set->seen = a->play_count;
    struct smart_start item = {0};
    if (!identify(&a->current, item.key)) return false;
    int existing = lookup(set, item.key);
    if (existing >= 0)
        item.plays = set->starts[existing].plays;
    else {
        if (set->recorded < CAP) ++set->recorded;
        existing = set->recorded - 1;
    }
    if (item.plays < MAX_PLAYS) ++item.plays;
    memmove(set->starts + 1, set->starts, (size_t)existing * sizeof item);
    set->starts[0] = item;
    return true;
}
struct match {
    const struct song *song;
    char key[33];
    unsigned plays;
    int history;
    bool favorite;
};
static int recent(const void *a, const void *b) {
    const struct match *l = a, *r = b;
    return l->history - r->history;
}
static int most(const void *a, const void *b) {
    const struct match *l = a, *r = b;
    return l->plays != r->plays ? (int)r->plays - (int)l->plays : recent(a, b);
}
static int title(const void *a, const void *b) {
    const struct match *l = a, *r = b;
    int order = strcasecmp(l->song->name, r->song->name);
    return order ? order : recent(a, b);
}
static int by_key(const void *a, const void *b) {
    const struct match *l = a, *r = b;
    int d = strcmp(l->key, r->key);
    return d ? d : recent(a, b);
}
static int collect(const struct smart_set *set, const struct app *a, const struct smart_rule *r,
                   struct match *rows) {
    int n = 0;
    for (int source = 0; source < 2; source++) {
        const struct list *list = a->tabs + (source ? FAVORITES : HISTORY);
        if (source && r->source == SMART_HISTORY) continue;
        for (int i = 0; i < list->n; i++) {
            const struct song *s = list->songs + i;
            char key[33];
            if (!identify(s, key)) continue;
            int at = lookup(set, key);
            rows[n] = (struct match){.song = s,
                                     .history = source ? a->tabs[HISTORY].n + i : i,
                                     .favorite = source != 0,
                                     .plays = at >= 0 ? set->starts[at].plays : source ? 0u : 1u};
            COPY(rows[n].key, key);
            n++;
        }
    }
    // Deduplicate before filtering. Keep the recent play count when a
    // favorite also appears in the listening history.
    qsort(rows, n, sizeof *rows, by_key);
    int unique = 0;
    for (int j = 0; j < n; ++j) {
        if (unique && !strcmp(rows[unique - 1].key, rows[j].key)) {
            if (rows[j].favorite) {
                rows[unique - 1].favorite = true;
                if (r->source == SMART_FAVORITES) rows[unique - 1].song = rows[j].song;
            }
        } else rows[unique++] = rows[j];
    }
    n = unique;
    int matches = 0;
    for (int j = 0; j < n; j++) {
        const struct song *s = rows[j].song;
        if (r->source == SMART_FAVORITES && !rows[j].favorite) continue;
        if ((int)rows[j].plays < r->minimum ||
            (r->max_seconds && (s->duration <= 0 || s->duration > r->max_seconds)) ||
            (*r->artist && !strcasestr(s->artist, r->artist)) ||
            (*r->text && !strcasestr(s->name, r->text) && !strcasestr(s->artist, r->text) &&
             !strcasestr(s->album, r->text)))
            continue;
        rows[matches++] = rows[j];
    }
    qsort(rows, (size_t)matches, sizeof rows[0],
          r->order == SMART_TITLE         ? title
          : r->order == SMART_MOST_PLAYED ? most
                                          : recent);
    return matches;
}
int smart_apply(const struct smart_set *set, struct app *a, const struct smart_rule *rule) {
    if (!valid(rule)) {
        a->tabs[SMART].n = a->tabs[SMART].first = a->tabs[SMART].selected = 0;
        return 0;
    }
    int count = a->tabs[HISTORY].n + (rule->source == SMART_HISTORY ? 0 : a->tabs[FAVORITES].n);
    struct match *rows = count ? malloc((size_t)count * sizeof *rows) : NULL;
    struct list *list = a->tabs + SMART;
    int n = rows ? collect(set, a, rule, rows) : 0;
    if (n > rule->limit) n = rule->limit;
    if ((count && !rows) || !list_reserve(list, n)) {
        COPY(a->status, "Not enough memory to build this smart playlist.");
        n = 0;
    }
    ++list->revision;
    list->n = n;
    list->first = list->selected = 0;
    for (int i = 0; i < n; i++)
        list->songs[i] = *rows[i].song;
    free(rows);
    a->dirty = true;
    return n;
}
static void top(struct smart_rank *out, int *count, const char *name, unsigned plays) {
    int at = 0;
    while (at < *count && out[at].plays >= plays)
        at++;
    if (at == SMART_TOP) return;
    if (*count < SMART_TOP) ++*count;
    memmove(out + at + 1, out + at, (size_t)(*count - at - 1) * sizeof *out);
    COPY(out[at].name, name);
    out[at].plays = plays;
}
void smart_stats(const struct smart_set *set, const struct app *a, struct smart_stats *out) {
    *out = (struct smart_stats){0};
    struct smart_rule r = smart_default();
    r.source = SMART_HISTORY;
    struct match rows[CAP];
    if (a->tabs[HISTORY].n > CAP) return;
    int n = collect(set, a, &r, rows);
    for (int i = 0; i < n; i++) {
        const char *artist = rows[i].song->artist;
        top(out->song, &out->songs, rows[i].song->name, rows[i].plays);
        if (!*artist) continue;
        int j = 0;
        while (j < i && strcasecmp(rows[j].song->artist, artist))
            ++j;
        if (j != i) continue;
        unsigned total = rows[i].plays;
        for (j = i + 1; j < n; j++)
            if (!strcasecmp(rows[j].song->artist, artist)) total += rows[j].plays;
        top(out->artist, &out->artists, artist, total);
    }
}
