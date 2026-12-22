// SPDX-License-Identifier: GPL-3.0-only
#include "page_layout.h"
#include <string.h>

static const struct {
    const char *key, *title;
    enum page_kind kind;
    bool cards;
} sections[SEC_COUNT] = {
    [SEC_TOP_SONGS] = {"topSongs", "Top songs", PAGE_ARTIST, false},
    [SEC_LATEST] = {"latestRelease", "Latest release", PAGE_ARTIST, false},
    [SEC_ALBUMS] = {"albums", "Albums", PAGE_ARTIST, true},
    [SEC_SINGLES] = {"singles", "Singles and EPs", PAGE_ARTIST, true},
    [SEC_VIDEOS] = {"musicVideos", "Music videos", PAGE_ARTIST, true},
    [SEC_PLAYLISTS] = {"playlists", "Playlists", PAGE_ARTIST, true},
    [SEC_APPEARS_ON] = {"appearsOn", "Appears on", PAGE_ARTIST, true},
    [SEC_SIMILAR] = {"similarArtists", "Similar artists", PAGE_ARTIST, true},
    [SEC_ABOUT] = {"about", "About", PAGE_ARTIST, false},
    [SEC_TRACKS] = {"tracks", "Tracks", PAGE_ALBUM, false},
    [SEC_MORE_BY] = {"moreByArtist", "More by this artist", PAGE_ALBUM, true},
    [SEC_VERSIONS] = {"otherVersions", "Other versions", PAGE_ALBUM, true},
    [SEC_NOTES] = {"editorialNotes", "Editorial notes", PAGE_ALBUM, false},
    [SEC_RELEASE] = {"releaseInfo", "Copyright and release info", PAGE_ALBUM, false},
};
static const int top_counts[] = {0, 5, 10, 20};

bool page_section_cards(enum page_section s) { return (unsigned)s < SEC_COUNT && sections[s].cards; }
const char *page_section_title(enum page_section s) { return (unsigned)s < SEC_COUNT ? sections[s].title : ""; }
const char *page_section_key(enum page_section s) { return (unsigned)s < SEC_COUNT ? sections[s].key : ""; }

// Today's pages: an artist shows all their top songs and an album its
// tracks. The other sections wait, hidden, in Edit page.
void page_layout_default(struct page_layout *l, enum page_kind kind) {
    *l = (struct page_layout){0};
    for (int s = 0; s < SEC_COUNT; s++) {
        if (sections[s].kind != kind) continue;
        l->order[l->count++] = (unsigned char)s;
        if (s != SEC_TOP_SONGS && s != SEC_TRACKS) l->hidden |= 1u << s;
        if (sections[s].cards && s != SEC_ALBUMS) l->rows |= 1u << s;
    }
}
bool page_layout_is_default(const struct page_layout *l, enum page_kind kind) {
    struct page_layout d;
    page_layout_default(&d, kind);
    return l->count == d.count && !memcmp(l->order, d.order, d.count) && l->hidden == d.hidden &&
           l->rows == d.rows && l->top_songs == d.top_songs;
}
int page_layout_slot(const struct page_layout *l, enum page_section s) {
    for (int i = 0; i < l->count && i < PAGE_SLOTS; i++)
        if (l->order[i] == s) return i;
    return -1;
}
bool page_layout_shown(const struct page_layout *l, enum page_section s) {
    return page_layout_slot(l, s) >= 0 && !(l->hidden >> s & 1);
}
void page_layout_toggle(struct page_layout *l, enum page_section s) {
    if (page_layout_slot(l, s) >= 0) l->hidden ^= 1u << s;
}
bool page_layout_move(struct page_layout *l, int from, int to) {
    if (from < 0 || to < 0 || from >= l->count || to >= l->count || from == to) return false;
    unsigned char moving = l->order[from];
    if (from < to)
        memmove(l->order + from, l->order + from + 1, (size_t)(to - from));
    else
        memmove(l->order + to + 1, l->order + to, (size_t)(from - to));
    l->order[to] = moving;
    return true;
}
bool page_layout_step(struct page_layout *l, enum page_section s, int delta) {
    int slot = page_layout_slot(l, s);
    return slot >= 0 && page_layout_move(l, slot, slot + delta);
}
bool page_layout_row(const struct page_layout *l, enum page_section s) {
    return page_section_cards(s) && l->rows >> s & 1;
}
void page_layout_set_row(struct page_layout *l, enum page_section s, bool row) {
    if (!page_section_cards(s)) return;
    if (row)
        l->rows |= 1u << s;
    else
        l->rows &= ~(1u << s);
}
int page_layout_next_count(int top_songs) {
    for (unsigned i = 0; i < sizeof top_counts / sizeof *top_counts; i++)
        if (top_counts[i] == top_songs) return top_counts[(i + 1) % (sizeof top_counts / sizeof *top_counts)];
    return 0;
}
static int section_named(const char *key, enum page_kind kind) {
    for (int s = 0; key && s < SEC_COUNT; s++)
        if (sections[s].kind == kind && !strcmp(sections[s].key, key)) return s;
    return -1;
}

json_t *page_layout_save(const struct page_layout *l, enum page_kind kind) {
    if (page_layout_is_default(l, kind)) return NULL;
    json_t *list = json_array();
    for (int i = 0; list && i < l->count; i++) {
        enum page_section s = l->order[i];
        json_t *entry = json_pack("{s:s,s:b}", "id", sections[s].key, "show", !(l->hidden >> s & 1));
        if (entry && sections[s].cards)
            json_object_set_new(entry, "style", json_string(l->rows >> s & 1 ? "row" : "grid"));
        json_array_append_new(list, entry);
    }
    json_t *out = json_pack("{s:o}", "sections", list);
    if (out && kind == PAGE_ARTIST) json_object_set_new(out, "topSongs", json_integer(l->top_songs));
    return out;
}
void page_layout_load(struct page_layout *l, enum page_kind kind, const json_t *saved) {
    struct page_layout d;
    page_layout_default(&d, kind);
    *l = d;
    json_t *list = json_object_get(saved, "sections");
    if (!json_is_array(list)) return;
    l->count = 0;
    uint32_t seen = 0;
    size_t i;
    json_t *entry;
    json_array_foreach(list, i, entry) {
        int s = section_named(json_string_value(json_object_get(entry, "id")), kind);
        if (s < 0 || seen >> s & 1 || l->count >= PAGE_SLOTS) continue;
        seen |= 1u << s;
        l->order[l->count++] = (unsigned char)s;
        json_t *show = json_object_get(entry, "show");
        if (json_is_boolean(show)) l->hidden = json_is_true(show) ? l->hidden & ~(1u << s) : l->hidden | 1u << s;
        const char *style = json_string_value(json_object_get(entry, "style"));
        if (style && !strcmp(style, "row")) page_layout_set_row(l, s, true);
        if (style && !strcmp(style, "grid")) page_layout_set_row(l, s, false);
    }
    // Sections added after the file was written follow the section they
    // follow by default, or lead if none does.
    for (int k = 0; k < d.count; k++) {
        int s = d.order[k], at = 0;
        if (seen >> s & 1) continue;
        for (int j = k - 1; j >= 0 && !at; j--) at = page_layout_slot(l, d.order[j]) + 1;
        memmove(l->order + at + 1, l->order + at, (size_t)(l->count - at));
        l->order[at] = (unsigned char)s;
        l->count++;
    }
    json_t *top = json_object_get(saved, "topSongs");
    if (kind == PAGE_ARTIST && json_is_integer(top))
        for (unsigned k = 0; k < sizeof top_counts / sizeof *top_counts; k++)
            if (json_integer_value(top) == top_counts[k]) l->top_songs = top_counts[k];
}
static const char *const layout_keys[PAGE_KINDS] = {"artistPageLayout", "albumPageLayout"};
void page_layouts_read(struct page_layout layouts[PAGE_KINDS], const json_t *settings) {
    for (int k = 0; k < PAGE_KINDS; k++) page_layout_load(&layouts[k], k, json_object_get(settings, layout_keys[k]));
}
void page_layouts_write(const struct page_layout layouts[PAGE_KINDS], json_t *settings) {
    for (int k = 0; k < PAGE_KINDS; k++) {
        json_t *saved = page_layout_save(&layouts[k], k);
        if (saved)
            json_object_set_new(settings, layout_keys[k], saved);
        else
            json_object_del(settings, layout_keys[k]);
    }
}
