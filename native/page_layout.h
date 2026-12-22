// SPDX-License-Identifier: GPL-3.0-only
// Album and artist pages the listener can rearrange: which sections show,
// in what order, and how lists of albums are laid out. Pure data, saved in
// native-settings.json; a file without these keys gives today's pages.
#pragma once
#include <jansson.h>
#include <stdbool.h>
#include <stdint.h>

enum page_kind { PAGE_ARTIST, PAGE_ALBUM, PAGE_KINDS };
// Section ids are stored by name, so this order can grow at the end.
enum page_section {
    SEC_TOP_SONGS,
    SEC_LATEST,
    SEC_ALBUMS,
    SEC_SINGLES,
    SEC_VIDEOS,
    SEC_PLAYLISTS,
    SEC_APPEARS_ON,
    SEC_SIMILAR,
    SEC_ABOUT,
    SEC_TRACKS,
    SEC_MORE_BY,
    SEC_VERSIONS,
    SEC_NOTES,
    SEC_RELEASE,
    SEC_COUNT
};
enum { PAGE_SLOTS = 9 };
struct page_layout {
    unsigned char order[PAGE_SLOTS]; // sections in the order they show
    unsigned char count;             // how many sections this kind of page has
    uint32_t hidden;                 // 1 << section for each hidden section
    uint32_t rows;                   // card sections drawn as one row, not a grid
    int top_songs;                   // top songs shown; 0 shows all of them
};

void page_layout_default(struct page_layout *, enum page_kind);
bool page_layout_is_default(const struct page_layout *, enum page_kind);
// The slot a section has on this page, or -1 if the page has none.
int page_layout_slot(const struct page_layout *, enum page_section);
bool page_layout_shown(const struct page_layout *, enum page_section);
void page_layout_toggle(struct page_layout *, enum page_section);
// Moves the section in slot `from` to slot `to`, shifting those between.
bool page_layout_move(struct page_layout *, int from, int to);
// One slot up (-1) or down (+1).
bool page_layout_step(struct page_layout *, enum page_section, int delta);
bool page_layout_row(const struct page_layout *, enum page_section);
void page_layout_set_row(struct page_layout *, enum page_section, bool row);
// All, 5, 10 and 20 top songs, in turn.
int page_layout_next_count(int top_songs);

// Sections that list albums, artists, playlists or videos as cards.
bool page_section_cards(enum page_section);
const char *page_section_title(enum page_section);
const char *page_section_key(enum page_section);

// NULL when the layout is the default, so nothing is written for it.
json_t *page_layout_save(const struct page_layout *, enum page_kind);
// Unknown or repeated names are skipped; missing sections keep their
// default place and visibility.
void page_layout_load(struct page_layout *, enum page_kind, const json_t *);
// Both page kinds under artistPageLayout and albumPageLayout.
void page_layouts_read(struct page_layout layouts[PAGE_KINDS], const json_t *settings);
void page_layouts_write(const struct page_layout layouts[PAGE_KINDS], json_t *settings);
