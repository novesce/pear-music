// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_LIBRARY_H
#define PEAR_NATIVE_LIBRARY_H
#include "app.h"
#include <jansson.h>

enum { LIBRARY_READ = 600, LIBRARY_WRITE, LIBRARY_END };
// Only a row returned with canEdit=true in the editable list is eligible.
bool catalog_editable(const struct app *, int index);
bool library_open(struct app *);
void library_import(struct app *, json_t *desktop);
void library_event(struct app *, uint64_t tag, int result);
void library_played(struct app *);
// Call after ring_close. The write arena must survive submitted file jobs.
void library_close(struct app *);

int playlist_count(const struct app *);
int playlist_active(const struct app *);
const char *playlist_name(const struct app *, int index);
const char *playlist_art(const struct app *, int index); // the first song's artwork URL, or ""
bool playlist_select(struct app *, int index);
bool playlist_create(struct app *, const char *name);
bool playlist_rename(struct app *, const char *name);
bool playlist_delete(struct app *);
bool playlist_add(struct app *, const struct song *);
bool playlist_remove(struct app *, int index);

#endif
