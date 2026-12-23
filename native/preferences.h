// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <jansson.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include "cider_options_gen.h"
#include "page_layout.h"

struct app;
struct hit;
struct glass_optics;
enum { SCROLL_MIN = 10, SCROLL_DEFAULT = 50 };
// The page, its contents and keyboard/snapshot jumps share this order.
enum preference_section {
    PS_ACCOUNT, PS_APPEARANCE, PS_LAYOUT, PS_LYRICS, PS_PLAYBACK, PS_AUDIO,
    PS_ACCESS, PS_KEYS, PS_STORAGE, PS_SERVICES, PS_DESKTOP, PS_ADVANCED, PS_COUNT
};
enum { PREF_GLASS_Y = 326 }; // switch center relative to the Appearance heading
struct preferences {
    int scroll, maximum, scroll_speed, sidebar, opacity, zoom, saved_look, selected;
    bool auto_scale, start_glass;
    bool fine, glass_pro, cider_glass, translucent, can_blend, compact, hide_hero, reduce_motion, lyrics;
    // Full Liquid Glass optics (0..100; recipe 0=Apple 26, 1=Liquid, 2=Glass, 3=Clear Ice, 4=Prism, 5=Cider, -1=Custom).
    int glass_recipe;
    int glass_refract, glass_bevel, glass_dispersion, glass_specular, glass_rim_w;
    int glass_caustic, glass_fresnel, glass_outer, glass_shadow, glass_fill;
    int glass_sat, glass_magnify, glass_angle;
    bool filtering, shortcut_here, remember, no_history;
    // Interface options. Most are stored the other way round so that an
    // empty settings file means the defaults.
    bool docked_player, small_titles, header_right, plain_menus, adaptive;
    bool controls_left, compact_side, show_quality, plain_playlists;
    bool no_atmos; // Dolby Atmos songs in stereo instead of Apple's headphone mix
    int start_page, last_page; // a START_* choice; the page open when Pear closed
    unsigned hidden_places;    // sidebar items turned off, one bit per place
    unsigned hidden_widgets;
    unsigned sidebar_collapsed; // collapsible Cider sidebar sections (bit 0=Apple Music, 1=Library, 2=Playlists)
    int lyric_glow, lyric_lift; // 100% follows the reference curves
    int anchors[PS_COUNT];     // scroll positions below the pinned contents
    bool drop_sung, no_times, hide_empty, bold, contrast, sharp_lyrics;
    int player_round, lyric_offset, lyric_size, backdrop; // offset in ms, size 0-3
    bool autoplay, natural_volume, legacy, no_auto_lyrics, share_media_keys;
    int volume_step; // 2, 5 or 10 percent
    // Spicy Lyrics' options, with its defaults when the file is empty.
    bool no_hover_box, smooth_scroll, early_scroll, no_seek_fade, no_duet_inset, syllable_pace;
    int early_ms, fps_cap, join_words; // ms; 0 for no cap; JOIN_*
    int lyric_style;   // 0 = Spring (default), 1 = Bloom
    int roman_display; // 0 = Off, 1 = Under each line, 2 = Replace line
    bool no_bg_pop;    // Background vocal pop-out (default on)
    bool static_scroll, hide_return, follow_credit, tight_spring;
    int pin_credit, lyric_percent, fps_limit;
    bool keep_overlap; // Keep overlapping lines visible in MinimalLyricsMode
    json_t *song_offsets; // { "<song_key>": offset_ms }
    // Cider parity integrations (PR_CIDER = 970..1099).
    bool close_to_tray, notify_tracks, inhibit_idle, rpc_enabled;
    char proxy_url[256];
    char discord_client_id[32];
    int discord_mode; // 0=Track/Artist, 1=Artist/Track, 2=Track/Album
    bool discord_no_timestamps, discord_buttons;
    // Desktop & UI Polish preferences.
    bool follow_system_accent;
    int tray_icon_mode;  // 0=popover, 1=window, 2=menu
    int tray_anchor;     // 0=top-right, 1=top-left, 2=bottom-right, 3=bottom-left
    bool motion_covers;  // Animated album artwork / motion covers
    bool a11y_enabled;   // Force-enable AT-SPI2 accessibility bridge
    int update_channel;  // 0=Stable, 1=Nightly
    char room_relay_url[256], catalog_registry_url[256], widget_webhook_url[256];
    char filter[96];
    json_t *profiles, *desktop_profiles;
    CIDER_OPT_FIELDS
    struct page_layout page_layouts[PAGE_KINDS]; // Edit page on artist and album pages
};
enum preference_id {
    PR_GLASS,
    PR_FINE,
    PR_RESET,
    PR_TINT,
    PR_DIFFUSION,
    PR_ROUND,
    PR_AMOUNT,
    PR_SIDEBAR,
    PR_OPACITY,
    PR_BLEND,
    PR_COMPACT,
    PR_HERO,
    PR_MOTION,
    PR_ZOOM,
    PR_SCROLL,
    PR_SCROLL_SPEED,
    PR_FILTER,
    PR_RPC,
    PR_COLORS,
    PR_WAV,
    PR_BYPASS,
    PR_EARLY,
    PR_HISTORY,
    PR_REMEMBER,
    PR_FACTORY,
    PR_DESKTOP,
    PR_NEW,
    PR_UPDATE,
    PR_REMOVE,
    PR_CONFIRM_REMOVE,
    PR_APPLY,
    PR_FLOATING,
    PR_PLAYER_ROUND,
    PR_TITLES,
    PR_HEADER_BELOW,
    PR_HEADER_RIGHT,
    PR_MENU_ICONS,
    PR_ADAPTIVE,
    PR_EARLIER,
    PR_LATER,
    PR_ON_TIME,
    PR_LYRIC_SIZE, // four sizes follow
    PR_SUNG = PR_LYRIC_SIZE + 4,
    PR_TIMES,
    PR_HIDE_EMPTY,
    PR_BACKDROP,
    PR_BOLD,
    PR_CONTRAST,
    PR_AUTOPLAY,
    PR_VOLUME_CURVE,
    PR_VOLUME_STEP, // three steps follow
    PR_LEGACY = PR_VOLUME_STEP + 3,
    PR_AUTO_LYRICS,
    PR_MEDIA_KEYS,
    PR_SOFT_LYRICS,
    PR_CONTROLS_LEFT,
    PR_COMPACT_SIDE,
    PR_QUALITY,
    PR_EXPORT,
    PR_IMPORT,
    PR_CLEAR_CACHE,
    PR_GUIDE,
    PR_SIGN_IN,
    PR_PLAYLIST_ART,
    PR_ATMOS,
    PR_LYRIC_GLOW,
    PR_LYRIC_LIFT,
    PR_START, // START_COUNT choices follow
    PR_PLACE = PR_START + 7, // eight sidebar places follow
    PR_PLACE_END = PR_PLACE + 8,
    PR_JUMP = PR_PLACE_END,
    PR_JUMP_END = PR_JUMP + PS_COUNT,
    PR_LOOK = 100,
    PR_COLOR = 110,
    PR_SCALE = 120,
    PR_SCALE_AUTO = 129,
    PR_KEY = 200,
    PR_KEY_DEFAULT = 300,
    PR_PROFILE = 400,
    PR_DESKTOP_PROFILE = 500
};
void preferences_defaults(struct app *);
void preferences_read(struct app *, json_t *, bool);
void preferences_write(struct app *, json_t *);
void preferences_close(struct app *);
void preferences_action(struct app *, int);
void preferences_adjust(struct app *, const struct hit *, int, int);
void preferences_scroll(struct app *, int);
bool preferences_key(struct app *, xkb_keysym_t, unsigned, const char *);
void preferences_dialog(struct app *, int);
void preferences_submit(struct app *, int, const char *);
extern const char *const glass_styles[];
extern const char *const glass_recipes[];
extern const uint32_t swatches[];
void preferences_glass_optics(const struct app *, struct glass_optics *);
_Static_assert(PR_JUMP_END <= PR_LOOK, "Preferences actions overlap the look range");
// Spicy Lyrics' options, past every other range. preferences_action takes
// them first.
enum {
    PR_SPICY = 900,
    PR_HOVER_BOX = PR_SPICY,
    PR_SMOOTH_SCROLL,
    PR_EARLY_SCROLL,
    PR_SEEK_FADE,
    PR_DUET_INSET,
    PR_SYLLABLE_PACE,
    PR_FORGET_LYRICS,
    PR_RELOAD_LYRICS,
    PR_SPRING_SPACING,
    PR_JOIN = 916,                    // JOIN_COUNT follow
    PR_STYLE = PR_JOIN + 4,           // 920: Spring, Bloom (2 choices)
    PR_ROMAN = PR_STYLE + 2,          // 922: Off, Under line, Replace (3 choices)
    PR_BG_POP = PR_ROMAN + 3,         // 925
    PR_KEEP_OVERLAP,                  // 926
    PR_SONG_EARLIER,                  // 927
    PR_SONG_LATER,                    // 928
    PR_SONG_ON_TIME,                  // 929
    PR_TEXT_PERCENT, PR_LEAD_TIME, PR_FRAME_LIMIT, PR_FRAME_TOGGLE,
    PR_STATIC_SCROLL, PR_ACTIVE_BUTTON, PR_FOLLOW_CREDIT, PR_PIN_CREDIT,
    PR_SPICY_END = PR_PIN_CREDIT + 3
};
_Static_assert(PR_SPICY_END <= 940, "Spicy preferences overlap reserved range >= 940");
int song_offset_ms(const struct app *);
void song_offset_set(struct app *, int ms);
enum { JOIN_OFF, JOIN_FULL, JOIN_STEADY, JOIN_HELD, JOIN_COUNT };
extern const char *const join_names[JOIN_COUNT];
// Pages Pear can open at startup, in the order Preferences lists them.
enum { START_DISCOVER, START_TOP, START_LIBRARY, START_FAVORITES, START_HISTORY, START_FILES, START_LAST,
       START_COUNT };
// Cider v4.1.0 parity integration preferences (reserved 970..1099).
enum {
    PR_CIDER = 970,
    PR_CLOSE_TRAY = PR_CIDER,
    PR_NOTIFY_TRACKS,
    PR_INHIBIT_IDLE,
    PR_RPC_SERVER,
    PR_RPC_TOKEN,
    PR_PROXY_URL,
    PR_DISCORD_CLIENT_ID,
    PR_DISCORD_MODE,
    PR_DISCORD_TIMESTAMPS,
    PR_DISCORD_BUTTONS,
    PR_PICK_FOLDER,
    PR_PICK_LYRICS,
    PR_DIAGNOSTICS,
    PR_FOLLOW_ACCENT,
    PR_TRAY_MODE,
    PR_TRAY_ANCHOR,
    PR_MOTION_COVERS,
    PR_A11Y_BRIDGE,
    PR_CHECK_UPDATES,
    PR_UPDATE_CHANNEL,
    PR_REMOTE_CONTROL,
    PR_CIDER_END = 1100
};
// Full Liquid Glass optics & recipes (1100..1139).
enum {
    PR_GLASS_OPTICS = 1100,
    PR_GLASS_PRO = PR_GLASS_OPTICS,
    PR_RECIPE,                    // six recipes follow (Apple 26, Liquid, Glass, Clear Ice, Prism, Cider)
    PR_RECIPE_END = PR_RECIPE + 6,
    PR_GLASS_CIDER = 1109,
    PR_OPT_REFRACT = 1110,
    PR_OPT_BEVEL,
    PR_OPT_DISPERSION,
    PR_OPT_SPECULAR,
    PR_OPT_RIM_W,
    PR_OPT_CAUSTIC,
    PR_OPT_FRESNEL,
    PR_OPT_OUTER,
    PR_OPT_SHADOW,
    PR_OPT_FILL,
    PR_OPT_SAT,
    PR_OPT_MAGNIFY,
    PR_OPT_ANGLE,
    PR_GLASS_OPTICS_END
};
enum { GLASS_RECIPE_APPLE26, GLASS_RECIPE_LIQUID, GLASS_RECIPE_GLASS, GLASS_RECIPE_ICE, GLASS_RECIPE_PRISM,
       GLASS_RECIPE_CIDER, GLASS_RECIPE_COUNT };
bool pear_proxy_valid(const char *url);
extern const char *const start_names[START_COUNT];
int start_page(const struct app *); // the page to open, or -1 for the default
