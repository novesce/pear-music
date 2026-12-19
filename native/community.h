// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_COMMUNITY_H
#define PEAR_NATIVE_COMMUNITY_H
#include "app.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    COMMUNITY_TAG_START = 16700,
    COMMUNITY_TAG_END = 16749,
    COMMUNITY_CATALOG_MAX = 64
};

enum community_item_kind {
    COMMUNITY_THEME = 0,
    COMMUNITY_PLUGIN = 1
};

struct community_item {
    char id[65];
    char name[128];
    char author[64];
    char version[32];
    char description[256];
    enum community_item_kind kind;
    char download_url[512];
    char sha256[65];
    char license[32];
    bool bundled;
};

struct community_widget_state {
    char title[240];
    char artist[192];
    char album[192];
    char artwork_url[512];
    char user_name[64];
    char accent_hex[8];
    double position, duration, progress;
    bool playing, have_song;
    int listeners;
};

typedef bool (*community_post_fn)(const char *url, const char *json_body, int *http_status,
                                  void *ctx);

// Open Theme/Plugin Catalog Registry
bool community_registry_url_valid(const char *url);
int community_starter_catalog(struct community_item *out, int max_out);
bool community_catalog_parse(const char *json_text, size_t len, struct community_item *out,
                             int max_out, int *out_count);
bool community_sha256_hex(const unsigned char *data, size_t len, char out_hex[65]);
bool community_verify_sha256(const unsigned char *data, size_t len, const char *expected_hex);
bool community_install_verified(struct app *a, const struct community_item *item,
                                const unsigned char *payload, size_t payload_len,
                                bool user_consented, char *installed_path, size_t path_cap,
                                char *err, size_t err_cap);
bool community_install_bundled(struct app *a, const char *item_id, bool user_consented,
                               char *installed_path, size_t path_cap, char *err, size_t err_cap);
bool community_catalog_fetch(struct app *a, const char *registry_url, struct community_item *out,
                             int max_out, int *out_count, char *err, size_t err_cap);
const char *community_kind_name(enum community_item_kind kind);

// Self-Hosted Discord / OBS Web Now-Playing Widget
void community_widget_capture(const struct app *a, struct community_widget_state *out);
int community_widget_json(const struct app *a, char *out, size_t cap);
int community_widget_svg(const struct app *a, char *out, size_t cap);
int community_widget_html(const struct app *a, char *out, size_t cap);
bool community_webhook_url_valid(const char *url);
bool community_widget_push(const struct app *a, const char *webhook_url, community_post_fn post_fn,
                           void *ctx, char *err, size_t err_cap);
#endif
