// SPDX-License-Identifier: GPL-3.0-only
// Song details: credits, tempo, key and album popularity from the Apple
// Music catalog, read through the hidden player and kept for the session.
#ifndef PEAR_SONGINFO_H
#define PEAR_SONGINFO_H
#include "app.h"
#include <jansson.h>

enum { SONGINFO_GROUPS = 8, SONGINFO_PEOPLE = 160 };
struct songinfo_person {
    char name[96], roles[160];
    int group;
};
struct songinfo_group {
    char kind[40], title[64];
    int count;
};
struct songinfo {
    char id[24], artist_id[24], artist_name[192];
    char name[240], artist[192], album[192], composer[240], genres[200], released[24], isrc[16], label[128];
    char audio[96]; // "Dolby Atmos · Lossless"
    char key[24];   // "F♯ minor"
    int duration_ms, track, disc;
    int tempo;                               // beats per minute, 0 when Apple gives none
    int energy, danceability, acousticness;  // percent, -1 when Apple gives none
    int rank, rank_of;                       // place among the album's tracks by popularity
    bool digital_master;
    int groups_n, people_n;
    struct songinfo_group groups[SONGINFO_GROUPS];
    struct songinfo_person people[SONGINFO_PEOPLE];
};

// Parse SongInfo.js's projection for catalog song `id`. Fields Apple left
// out stay empty, zero or -1. False when the reply is not for that song.
bool songinfo_parse(json_t *data, const char *id, struct songinfo *out);
// "F♯ minor" from Apple's tonic ("F#", "Ab", "E") and mode.
bool songinfo_key(const char *tonic, const char *mode, char *out, size_t n);
// "30 Nov 1982" from "1982-11-30"; a bare year stays as it is.
bool songinfo_date(const char *iso, char *out, size_t n);
// "Performing artists" from Apple's upper-case "PERFORMING ARTISTS".
void songinfo_title(const char *apple, char *out, size_t n);

// Details already read this session, or NULL.
const struct songinfo *songinfo_cached(const char *id);
void songinfo_forget(void);
// Fill the Song details sheet for the controls' target song, starting a
// read through the hidden player when nothing is cached yet.
void songinfo_menu(struct app *);
void songinfo_snapshot(struct app *, const char *fixture, bool show_credits);
#endif
