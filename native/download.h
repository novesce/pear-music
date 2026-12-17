// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_DOWNLOAD_H
#define PEAR_DOWNLOAD_H
#include <stdbool.h>
#include <stdint.h>
struct app;
struct song;
enum download_kind { DOWNLOAD_AUDIO, DOWNLOAD_FLAC, DOWNLOAD_ATMOS_HEADPHONES, DOWNLOAD_ATMOS_SPEAKERS };
bool download_start(struct app *, enum download_kind kind, const char *source);
// Set both sources together. NULL inherits a desktop default, "" disables
// the source. Paths are copied. A running job keeps its original inputs.
bool download_sources(struct app *, const char *folder, const char *manifest);
bool download_song(struct app *, const struct song *);
// The playback callback borrows an identified FLAC file or forward-only pipe.
typedef bool (*flac_player)(struct app *, const struct song *, int fd);
bool download_lossless(struct app *, const struct song *, flac_player);
void download_cancel_pending_play(struct app *);
void download_event(struct app *, uint64_t tag, int res, bool more);
void download_cancel(struct app *);
void download_free(struct app *);
bool download_active(const struct app *);
const char *download_status(const struct app *);
bool download_atmos_available(void);
bool download_url_supported(const char *url);
#endif
