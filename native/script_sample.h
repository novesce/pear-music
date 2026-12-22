// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"

// Fills the current page with invented songs in Thai, Arabic, Hebrew, Hindi,
// Japanese, Korean and mixed Latin and Thai, and makes the first one current.
void script_sample_songs(struct app *);
// Writes invented lyrics in the same scripts to the cache folder and returns
// the file's path: word-timed TTML, or line-timed LRC when words is false.
const char *script_sample_lyrics(struct app *, bool words);
