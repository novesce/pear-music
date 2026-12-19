// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_UPDATER_H
#define PEAR_UPDATER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct app;

// Assigned disjoint io_uring tag range for OTA updater (within 16400..16599).
enum {
    UPDATER_START = 16400,
    UPDATER_PID = 16401,
    UPDATER_LIMIT = 16402,
    UPDATER_END = 16410
};

enum updater_channel {
    UPDATER_STABLE = 0,
    UPDATER_NIGHTLY = 1
};

struct updater_release {
    char tag[64];
    char version[64];
    char asset_name[128];
    char asset_url[512];
    char sums_url[512];
    char published[32];
    bool prerelease;
    bool valid;
};

#define UPDATER_RELEASES_URL "https://api.github.com/repos/novesce/pear-music/releases"

// Pure helpers exported for unit testing.
const char *updater_current_version(void);
int updater_compare_versions(const char *a, const char *b);
bool updater_url_allowed(const char *url);
bool updater_parse_releases_json(const char *json, size_t len, enum updater_channel channel,
                                 const char *arch, struct updater_release *out);
bool updater_parse_sha256sums(const char *sums_text, const char *asset_name, char hex_out[65]);
bool updater_sha256_bytes(const unsigned char *data, size_t len, char hex_out[65]);
bool updater_sha256_file(const char *path, char hex_out[65]);
bool updater_verify_staged(const char *staged_path, const char *expected_hex,
                           const char *current_ver, const char *candidate_ver);
bool updater_stage_atomic(const char *stage_dir, const char *asset_name,
                          const unsigned char *data, size_t len,
                          const char *expected_hex, const char *current_ver,
                          const char *candidate_ver, char *final_path, size_t cap);

// Opt-in async GitHub Releases checker & verified staged downloader.
bool updater_check(struct app *a, enum updater_channel channel);
bool updater_download(struct app *a);
void updater_cancel(struct app *a);
bool updater_event(struct app *a, uint64_t tag, int res, bool more);
void updater_close(struct app *a);
bool updater_busy(const struct app *a);
bool updater_available(const struct app *a);
const char *updater_status(const struct app *a);
const char *updater_latest_version(const struct app *a);
const char *updater_staged_path(const struct app *a);
#endif
