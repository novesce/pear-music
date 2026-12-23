// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <jansson.h>

// Opaque ABGR, displayed as #76B900.
#define PORT_PEAR 0xff00b976u

enum paint { ACCENT_INK, WINDOW_FILL, SIDE_FILL, PANEL_FILL, PLAYER_FILL, TEXT_INK, MUTED_INK, PAINTS };
struct colors {
    uint32_t original[PAINTS], value[PAINTS];
    bool light;
};
struct css_theme {
    char identifier[129];
    char name[145];
    char author[129];
    char version[65];
    char stylesheet[256];
    uint32_t colors[PAINTS];
    bool color_set[PAINTS];
    bool has_colors;
    int opacity;   // 0..100, -1 if unset
    int diffusion; // 0..100, -1 if unset
    int intensity; // 0..100, -1 if unset
    int roundness; // 0..100, -1 if unset
    int tint;      // 0..100, -1 if unset
};

struct app;
void theme_apply(struct app *);
void theme_read(struct app *, json_t *);
json_t *theme_save(const struct app *);
const uint32_t *theme_preset_colors(int index);
void theme_menu(struct app *);
void theme_choice(struct app *, int);
bool theme_custom(struct app *, const char *);
enum { THEME_WATCH_TAG = 15350 };
bool theme_watch_open(struct app *);
void theme_watch_event(struct app *, uint64_t tag, int res);
void theme_watch_close(struct app *);
bool theme_select_name(struct app *, const char *name);

// Cider CSS / theme.yml importer & local custom theme management.
bool theme_valid_id(const char *id);
bool theme_parse_css(const char *css, struct css_theme *out);
bool theme_parse_yml(const char *yml, struct css_theme *out);
bool theme_apply_css_struct(struct app *a, const struct css_theme *ct);
bool theme_import_css_string(struct app *a, const char *css, struct css_theme *parsed_out);
bool theme_import_dir(struct app *a, const char *theme_dir, struct css_theme *parsed_out);
json_t *theme_list_json(const struct app *a);
bool theme_create_custom(struct app *a, const char *id, const char *name, const char *css);
bool theme_uninstall_custom(struct app *a, const char *id);
bool theme_request_install_url(struct app *a, const char *url, char *out_id, size_t cap);
