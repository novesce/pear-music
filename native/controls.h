// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <xkbcommon/xkbcommon.h>
#include "tools/desktop.h"
#include "keys.h"
#include "preferences.h"
#include "theme.h"
#include "smart.h"

enum sheet {
    HIDDEN,
    PALETTE,
    SETTINGS,
    ACTIONS,
    TRACK,
    PLAYLIST_PICK,
    COLLECTIONS,
    NEW_LIST,
    RENAME_LIST,
    DELETE_LIST,
    ADD_LIST,
    CLOUD_LIST,
    REGIONS,
    SPEEDS,
    STUDIO,
    AUTO_MIX,
    TIMER,
    ACCENT,
    CUSTOM_COLOR,
    SMART_LISTS,
    RULE_PANEL,
    RULE_NAME,
    RULE_ARTIST,
    RULE_TEXT,
    RULE_LIMIT,
    RULE_MAX,
    RULE_MIN,
    RULE_DELETE,
    STATS,
    REHEARSAL,
    WORDS,
    LYRIC_MENU,
    LYRIC_LOAD,
    LYRIC_ADD,
    LYRIC_SAVE,
    INFO,
    FILE_URL,
    FILE_MENU,
    AUDIO_OUTPUTS,
    FAVORITE_CHECK,
    SCROBBLES,
    SC_ACCOUNT,
    SC_FILE,
    SOURCE_SETTINGS,
    SOURCE_MANIFEST,
    SOURCE_MUSIC,
    ROOM_PANEL,
    ATMOS_MODE,
    ATMOS_PATH,
    ORIGINAL_URL,
    GLASS_LEVEL,
    CIDER_PATH,
    API_PANEL,
    CIDER_COMMANDS,
    CAST_PANEL,
    CAST_ADDRESS,
    CAST_CONFIRM,
    MIX_IMPORT,
    MIX_DURATION_PANEL,
    MIX_TEMPO,
    MIX_LEVEL,
    MIX_EXCLUSIONS,
    CIDER_REVIEW,
    CIDER_COPY,
    STUDIO_BANDS,
    STUDIO_BAND,
    LOCAL_EQ,
    STUDIO_WAVE,
    STUDIO_SPECTRUM,
    STUDIO_PRESETS,
    GECKO_PANEL,
    LAN_CHOOSE,
    LAN_CONFIRM,
    CLOUD_CONFIRM,
    THEME_PANEL,
    THEME_INPUT,
    KEY_PANEL,
    KEY_CAPTURE,
    IMMERSIVE,
    LYRIC_EDIT,
    LYRIC_CONFIRM,
    API_SETUP,
    API_DEVELOPER,
    API_TEAM,
    API_KEY,
    API_USER,
    API_CONFIRM,
    GLASS_STYLES,
    PREF_PROFILES,
    PREF_NAME,
    PREF_MANAGE,
    PREF_DELETE,
    PREF_IMPORT,
    PREF_EXPORT,
    PREF_RESET,
    PREF_SCALE,
    ARTIST_ALBUMS,
    SETTINGS_EXPORT,
    SETTINGS_IMPORT,
    WELCOME,
    START_PICK,
    SIDEBAR_ITEMS,
    DIAGNOSTICS,
    RPC_TOKEN_EDIT,
    PROXY_URL_EDIT,
    DISCORD_CID_EDIT,
    AIRPLAY2_PANEL,
    AIRPLAY2_PIN,
    AIRPLAY2_ADDRESS,
    CAST_APP_ID,
    CLOUD_RENAME_LIST,
    FM_PANEL,
    FM_ADD_STATION,
    COMMUNITY_PANEL,
    COMMUNITY_CONFIRM,
    ROOM_RELAY_EDIT,
    LYRIC_PUBLISH_CONFIRM,
    LYRIC_TIMELINE,
    LYRIC_FIND,
    LYRIC_TRANSLATE,
    SONG_DETAILS,
    SONG_CREDITS,
    SCREEN_PICK,
    SCREEN_HERE,
    REPLAY_MONTHS,
    REPLAY_YEARS,
    REPLAY_GOAL,
    REPLAY_GOAL_MINUTES,
    REPLAY_SHARE,
    REPLAY_SAVE_PATH,
    REMOTE_PANEL,
    REMOTE_ADDRESS,
    WIDGET_EDIT,
    BROWSER_OPTIONS,
    CLOUD_EDIT_CONFIRM,
    CLOUD_POSITION,
    MUSIC_INDEX
};
struct choice {
    char title[132], detail[128];
    enum icon_id icon;
    int op, argument;
};
// Only navigation state. Rows, portraits, edit permissions and fetch cursors
// belong to the live library. A location never owns or points at those.
struct library_location {
    char route[176], title[128], key[130];
    unsigned generation;
    int first, selected, count, sort;
    bool descending, favorites, list;
    char group[192], filter[192];
    int offset;
    bool songs, collapsed;
};
struct controls {
    enum sheet sheet;
    char title[200], input[8193], hint[220];
    bool editing, adding, sign_in_after_install;
    struct choice items[CMD_COUNT + 15 * 12 + 85];
    int count, top, cursor, shown;
    struct song target;
    char cloud_id[130], cloud_name[240];
    unsigned cloud_generation, cloud_epoch, cloud_revision, cloud_queue_revision;
    int cloud_count, cloud_op, cloud_to;
    uint64_t cloud_order;
    bool cloud_queue;
    struct song cloud_song;

    int row, cue;
    enum page batch_page;
    unsigned batch_revision, batch_epoch;
    enum page pages[32];
    struct catalog_location { char id[24]; int how; } catalog_history[32];
    struct library_location library_history[32];
    unsigned history_epoch, restore_generation;
    int restore_first, restore_selected, restore_offset;
    bool restoring_rows, restoring_history;
    int nav, last;
    int sleep;
    double mark, until, resume_volume;
    unsigned last_play;
    bool loop_seek, changed, restored;
    bool first_run; // no settings were saved yet
    bool early_player;
    char playback_region[3];
    char prefs[131072];
    struct smart_set smart;
    struct smart_rule draft_rule;
    int rule_index;
    struct pear_keys keys;
    struct preferences view;
    struct colors theme;
    uint32_t paint[PAINTS];
    int swatch, shortcut, edit_line, service;
    char source_dir[PATH_MAX], source_manifest[PATH_MAX];
    bool meter_access;
    uint32_t room_version;
    unsigned lyric_song;
    unsigned lyric_generation;
    uintptr_t lyric_translation;
    enum sheet lyric_return;
    int lyric_page;
    double lyric_duration;
    char developer[PATH_MAX], user_token[PATH_MAX], team[11], key_id[11];
    struct mix_options draft;
    bool scene_draft, playback_access, queue_access;
    char copy_review[4096], address[64], community_install_id[65];
    int band, decoder;
    int8_t bands[10], draft_bands[10];
    bool scene, scene_paused; // paused: sitting out Apple's headphone mix of an Atmos song
    char impulse[PATH_MAX], draft_impulse[PATH_MAX];
    uint8_t spectrum[28];
    enum sheet paste_sheet;
    enum page paste_page;
};
bool controls_open(struct app *a);
void controls_close(struct app *a);
void controls_export(struct app *a, const char *path); // a new .json file
void controls_import(struct app *a, const char *path);
void controls_update(struct app *a);
void controls_event(struct app *a, uint64_t tag, int res);
void navigate(struct app *a, enum page page);
void history_push(struct app *, enum page);
void history_go(struct app *, int slot);
void history_forget_library(struct app *);
void open_destination(struct app *, int);
void open_menu(struct app *a, enum sheet type);
void choose(struct app *a, int i);
void plugin_controls_updated(struct app *a);
void move_choice(struct app *a, int by);
bool menu_key(struct app *a, xkb_keysym_t key, unsigned mods, const char *utf8);
void command(struct app *a, int id);
void menu_track(struct app *a, int index);
void heart(struct app *, const struct song *);
bool cloud_pick(struct app *, int);
void cloud_menu(struct app *, enum sheet);
bool cloud_submit(struct app *, enum sheet);
void cloud_action(struct app *, enum sheet, int op, int argument);
bool controls_check(struct app *a);
