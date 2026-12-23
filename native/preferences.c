// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"
#include "stream_plan.h"
#include "style_import.h"
#include "desktop.h"
#include "a11y.h"
#include "popover.h"
#include "discord.h"
#include "updater.h"
#include "rpc.h"
#include "studio.h"
#include "sing.h"
#include "firefox.h"
#include "gecko.h"
#include "page_cache.h"
#include "scroll.h"
#include "lyrics.h"
#include "spicy_lyrics.h"
#include "room.h"
#include "community.h"
#include "vk.h"
#include "glass_math.h"
#include <math.h>
#include <strings.h>
#define PEAR_CIDER_OPTIONS_IMPL
#include "cider_options_gen.h"

bool pear_proxy_valid(const char *url) {
    if (!url || !*url) return true;
    if (strlen(url) > 250) return false;
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8) &&
        strncmp(url, "socks5://", 9) && strncmp(url, "socks5h://", 10))
        return false;
    for (const unsigned char *c = (const unsigned char *)url; *c; c++)
        if (*c <= 32 || *c == 127) return false;
    return true;
}

static int clamp(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }
const char *const glass_styles[] = {"Regular", "Clear", "Frosted", "Vivid", "Crystal"};
const char *const glass_recipes[] = {"Apple 26", "Liquid", "Glass", "Clear Ice", "Prism", "Cider"};
const uint32_t swatches[] = {PORT_PEAR, 0xffd3adff, 0xff99beff, 0xff7fd4f8,
                             0xffbee186, 0xffffce8f, 0xffffacc1};
static const int diffusion[] = {50, 20, 85, 45, 0};
struct glass_recipe_spec {
    int look, intensity, diffusion, roundness;
    int refract, bevel, dispersion, specular, rim_w;
    int caustic, fresnel, outer, shadow, fill, sat, magnify, angle;
};
static const struct glass_recipe_spec glass_recipe_table[GLASS_RECIPE_COUNT] = {
    // 0: Apple 26 (authentic macOS 26 Tahoe 26A434/26B123 baseline, keyAngle = 0 deg -> (0, -1))
    {2, 70, 50, 50, 55, 50, 22, 50, 50, 0, 50, 48, 36, 45, 50, 0, 75},
    // 1: Liquid (wet convex watery lensing, glossy rim, low frost)
    {3, 95, 18, 88, 92, 84, 48, 88, 72, 82, 86, 88, 62, 12, 82, 45, 63},
    // 2: Glass (thick 3D beveled glassmorphism with crisp double-rim caustic)
    {2, 90, 36, 78, 76, 78, 30, 92, 84, 94, 78, 75, 68, 22, 58, 28, 63},
    // 3: Clear Ice (crystal-sharp zero-blur glacial ice with crisp specular wall)
    {3, 94, 4, 56, 82, 70, 44, 98, 64, 92, 88, 72, 54, 8, 62, 38, 61},
    // 4: Prism (vivid high-dispersion crystal rainbow optics)
    {6, 96, 10, 80, 96, 88, 96, 84, 68, 76, 80, 92, 52, 10, 92, 55, 63},
    // 5: Cider (restrained Cider v4 frosted glaze: blur ~24px, subtle rim, low refraction, floating chrome only)
    {4, 46, 62, 52, 18, 24, 4, 34, 28, 0, 24, 26, 38, 68, 64, 0, 75},
};
static void optics_defaults(struct preferences *p) {
    const struct glass_recipe_spec *r = &glass_recipe_table[GLASS_RECIPE_APPLE26];
    p->glass_recipe = GLASS_RECIPE_APPLE26;
    p->cider_glass = false;
    p->glass_refract = r->refract;
    p->glass_bevel = r->bevel;
    p->glass_dispersion = r->dispersion;
    p->glass_specular = r->specular;
    p->glass_rim_w = r->rim_w;
    p->glass_caustic = r->caustic;
    p->glass_fresnel = r->fresnel;
    p->glass_outer = r->outer;
    p->glass_shadow = r->shadow;
    p->glass_fill = r->fill;
    p->glass_sat = r->sat;
    p->glass_magnify = r->magnify;
    p->glass_angle = r->angle;
}
static void apply_glass_recipe(struct app *a, int idx) {
    if (idx < 0 || idx >= GLASS_RECIPE_COUNT) return;
    struct preferences *p = &a->controls->view;
    const struct glass_recipe_spec *r = &glass_recipe_table[idx];
    p->saved_look = a->glass = r->look;
    a->intensity = r->intensity;
    a->diffusion = r->diffusion;
    a->roundness = r->roundness;
    p->glass_recipe = idx;
    p->cider_glass = (idx == GLASS_RECIPE_CIDER);
    p->glass_refract = r->refract;
    p->glass_bevel = r->bevel;
    p->glass_dispersion = r->dispersion;
    p->glass_specular = r->specular;
    p->glass_rim_w = r->rim_w;
    p->glass_caustic = r->caustic;
    p->glass_fresnel = r->fresnel;
    p->glass_outer = r->outer;
    p->glass_shadow = r->shadow;
    p->glass_fill = r->fill;
    p->glass_sat = r->sat;
    p->glass_magnify = r->magnify;
    p->glass_angle = r->angle;
}
void preferences_glass_optics(const struct app *a, struct glass_optics *out) {
    const struct preferences *p = a && a->controls ? &a->controls->view : NULL;
    struct pear_glass_kf kf;
    unsigned dark = (a && a->controls) ? !a->controls->theme.light : 1u;
    unsigned role = PEAR_ROLE_REGULAR;
    if (a && (a->glass == 3 || a->glass == 6)) role = PEAR_ROLE_CLEAR;
    pear_glass_key_fill_26a434(&kf, role, dark);
    if (!p) {
        *out = (struct glass_optics){
            .refraction = 1.f, .dispersion = -1.f, .specular = 1.f, .fresnel = 1.f,
            .key_x = kf.ctrl[0], .key_y = kf.ctrl[1], .saturation = 1.f, .outer_catch = -1.f,
            .shadow = 0.f, .caustic = 0.f, .rim_width = 1.f, .magnify = 0.f};
        memcpy(out->kf_m0, kf.m0, sizeof kf.m0);
        memcpy(out->kf_m1, kf.m1, sizeof kf.m1);
        memcpy(out->kf_m2, kf.m2, sizeof kf.m2);
        memcpy(out->kf_lobe0, kf.lobe0, sizeof kf.lobe0);
        memcpy(out->kf_lobe1, kf.lobe1, sizeof kf.lobe1);
        return;
    }
    float ref = p->glass_refract <= 50 ? p->glass_refract * 0.02f
                                       : 1.0f + (p->glass_refract - 50) * 0.036f;
    float spec = p->glass_specular <= 50 ? p->glass_specular * 0.02f
                                         : 1.0f + (p->glass_specular - 50) * 0.036f;
    float fres = p->glass_fresnel <= 50 ? p->glass_fresnel * 0.02f
                                        : 1.0f + (p->glass_fresnel - 50) * 0.04f;
    float sat = p->glass_sat <= 50 ? p->glass_sat * 0.02f
                                   : 1.0f + (p->glass_sat - 50) * 0.032f;
    float rad = (float)p->glass_angle * 3.6f * (3.14159265f / 180.0f);
    out->refraction = ref;
    out->dispersion = p->glass_dispersion * 0.0095f;
    out->specular = spec;
    out->fresnel = fres;
    out->key_x = cosf(rad);
    out->key_y = sinf(rad);
    out->saturation = sat;
    out->outer_catch = p->glass_outer * 0.01f;
    out->shadow = p->glass_shadow * 0.01f;
    out->caustic = p->glass_caustic * 0.01f;
    out->rim_width = 0.50f + p->glass_rim_w * 0.01f; // 50 -> exact 1.0x (1.0pt sharp / 8.0pt diffuse)
    out->magnify = p->glass_magnify * 0.0014f;
    memcpy(out->kf_m0, kf.m0, sizeof kf.m0);
    memcpy(out->kf_m1, kf.m1, sizeof kf.m1);
    memcpy(out->kf_m2, kf.m2, sizeof kf.m2);
    memcpy(out->kf_lobe0, kf.lobe0, sizeof kf.lobe0);
    memcpy(out->kf_lobe1, kf.lobe1, sizeof kf.lobe1);
}
static int number(json_t *p, const char *k, int low, int high, int fallback) {
    json_t *v = json_object_get(p, k);
    json_int_t n = json_integer_value(v);
    return json_is_integer(v) && n >= low && n <= high ? (int)n : fallback;
}
static void style_select(struct app *a, int look) {
    if (look < 2 || look > 6) return;
    a->controls->view.saved_look = a->glass = look;
    a->diffusion = diffusion[look - 2];
}
static void reset_glass(struct app *a) {
    style_select(a, 2);
    a->intensity = 70;
    a->tint = 0;
    a->roundness = 50;
    optics_defaults(&a->controls->view);
}
bool auto_lyrics(const struct app *a) { return a->controls && !a->controls->view.no_auto_lyrics; }
void preferences_defaults(struct app *a) {
    struct preferences *p = &a->controls->view;
    p->opacity = 84;
    p->zoom = 100;
    p->auto_scale = true;
    p->scroll_speed = SCROLL_DEFAULT;
    p->sidebar = 50;
    p->saved_look = 2;
    p->can_blend = true;
    p->player_round = 74;
    p->lyric_glow = p->lyric_lift = 100;
    p->lyric_size = 1;
    p->lyric_percent = 100;
    p->keep_overlap = true;
    p->fps_limit = 60;
    p->lyric_style = SL_STYLE_SPRING;
    p->backdrop = 50;
    p->remember = true;
    p->volume_step = 5;
    p->early_ms = 250;
    p->motion_covers = true;
    page_layouts_read(p->page_layouts, NULL);
    a->diffusion = 50;
    optics_defaults(p);
    cider_options_defaults(p);
}
void preferences_read(struct app *a, json_t *j, bool initial) {
    struct preferences *p = &a->controls->view;
    if (initial) {
        if (!a->guest && !a->native_test && !json_object_get(j, "savedLook") && style_import(j))
            a->controls->changed = true;
        if (style_upgrade_accents(j)) a->controls->changed = true;
        p->scroll_speed = number(j, "scrollSpeed", SCROLL_MIN, 100, SCROLL_DEFAULT);
        p->remember = !json_is_false(json_object_get(j, "rememberVolume"));
        if (p->remember && json_is_number(json_object_get(j, "volume"))) {
            double v = json_number_value(json_object_get(j, "volume"));
            if (v >= 0 && v <= 1) {
                a->volume = v;
                // Muted profiles also carry the level to restore on unmute.
                double resume = v > 0 ? v : json_number_value(json_object_get(j, "unmuteVolume"));
                if (resume > 0 && resume <= 1) a->controls->resume_volume = resume;
            }
        }
        p->no_history = json_is_false(json_object_get(j, "historyEnabled"));
        p->lyric_offset = sl_offset_snap(number(j, "lyricOffsetMs", -SL_OFFSET_LIMIT_MS, SL_OFFSET_LIMIT_MS, 0));
        json_t *so = json_object_get(j, "songOffsets");
        if (json_is_object(so)) p->song_offsets = json_incref(so);
        p->autoplay = json_is_true(json_object_get(j, "autoplay"));
        p->legacy = json_is_true(json_object_get(j, "legacyRenderer"));
        p->no_auto_lyrics = json_is_false(json_object_get(j, "autoLyrics"));
        p->share_media_keys = json_is_true(json_object_get(j, "shareMediaKeys"));
        p->natural_volume = json_is_true(json_object_get(j, "naturalVolume"));
        p->volume_step = number(j, "volumeStep", 1, 20, 5);
        json_t *profiles = json_object_get(j, "appearanceProfiles");
        if (json_is_array(profiles) && json_array_size(profiles) <= 16)
            p->profiles = json_incref(profiles);
        p->close_to_tray = json_is_true(json_object_get(j, "closeToTray"));
        p->notify_tracks = json_is_true(json_object_get(j, "notifyTracks"));
        p->inhibit_idle = json_is_true(json_object_get(j, "inhibitIdle"));
        p->rpc_enabled = json_is_true(json_object_get(j, "rpcEnabled"));
        const char *tok = json_string_value(json_object_get(j, "rpcToken"));
        // Older versions kept the secret in the settings file. A rotated
        // token in the private file always wins over a stale copy here.
        if (tok && *tok && !a->guest && !a->native_test) {
            char saved[RPC_TOKEN_MAX];
            if (rpc_token_read(a->root, saved) || rpc_token_save(a->root, tok))
                a->controls->changed = true;
            else p->rpc_enabled = false;
        }
        const char *prx = json_string_value(json_object_get(j, "proxyUrl"));
        if (prx && pear_proxy_valid(prx)) COPY(p->proxy_url, prx);
        const char *cid = json_string_value(json_object_get(j, "discordClientId"));
        if (cid && strlen(cid) <= 24 && strspn(cid, "0123456789") == strlen(cid)) COPY(p->discord_client_id, cid);
        p->discord_mode = number(j, "discordMode", 0, 2, 0);
        p->discord_no_timestamps = json_is_false(json_object_get(j, "discordTimestamps"));
        p->discord_buttons = json_is_true(json_object_get(j, "discordButtons"));
        p->follow_system_accent = json_is_true(json_object_get(j, "followSystemAccent"));
        json_t *tm = json_object_get(j, "trayIconMode");
        if (json_is_string(tm)) {
            const char *s = json_string_value(tm);
            p->tray_icon_mode = !strcmp(s, "window") ? 1 : !strcmp(s, "menu") ? 2 : 0;
        } else {
            p->tray_icon_mode = number(j, "trayIconMode", 0, 2, 0);
        }
        json_t *ta = json_object_get(j, "trayAnchor");
        if (json_is_string(ta))
            p->tray_anchor = (int)popover_anchor_from_name(json_string_value(ta));
        else
            p->tray_anchor = number(j, "trayAnchor", 0, 3, 0);
        p->motion_covers = !json_is_false(json_object_get(j, "motionCovers"));
        p->a11y_enabled = json_is_true(json_object_get(j, "a11yBridge"));
        p->update_channel = number(j, "updateChannel", 0, 1, 0);
        const char *relay = json_string_value(json_object_get(j, "roomRelayUrl"));
        if (relay && room_relay_url_valid(relay)) {
            COPY(p->room_relay_url, relay);
            room_set_relay_url(a, p->room_relay_url);
        }
        const char *reg = json_string_value(json_object_get(j, "catalogRegistryUrl"));
        if (reg && community_registry_url_valid(reg)) COPY(p->catalog_registry_url, reg);
        const char *hook = json_string_value(json_object_get(j, "widgetWebhookUrl"));
        if (hook && community_webhook_url_valid(hook)) COPY(p->widget_webhook_url, hook);
        page_layouts_read(p->page_layouts, j);
    }
    p->compact = json_is_true(json_object_get(j, "compact"));
    p->hide_hero = json_is_false(json_object_get(j, "showHero"));
    p->lyrics = json_is_true(json_object_get(j, "lyricsPanel"));
    p->translucent = json_is_true(json_object_get(j, "translucent"));
    p->docked_player = json_is_false(json_object_get(j, "floatingPlayer"));
    p->controls_left = json_is_true(json_object_get(j, "windowControlsLeft"));
    p->compact_side = json_is_true(json_object_get(j, "compactSidebar"));
    p->show_quality = json_is_true(json_object_get(j, "showAudioQuality"));
    p->plain_playlists = json_is_false(json_object_get(j, "playlistArtwork"));
    p->no_atmos = json_is_false(json_object_get(j, "atmosHeadphoneMix"));
    firefox_spatial(a->ff, !p->no_atmos);
    p->start_page = number(j, "startPage", 0, START_COUNT - 1, 0);
    p->last_page = number(j, "lastPage", 0, PAGES - 1, DISCOVER);
    p->hidden_places = (unsigned)number(j, "hiddenSidebarItems", 0, 255, 0);
    p->hidden_widgets = (unsigned)number(j, "hiddenWidgets", 0, 15, 0);
    p->sidebar_collapsed = (unsigned)number(j, "collapsedSidebarSections", 0, 7, 0);
    // Old versions used 50 for the unscaled motion. Preserve that strength
    // when reading a saved theme, including the explicit zero setting.
    bool legacy_motion = !json_is_true(json_object_get(j, "lyricMotionPercent"));
    p->lyric_glow = number(j, "lyricGlow", 0, 100, 100);
    p->lyric_lift = number(j, "lyricLift", 0, 100, 100);
    if (legacy_motion) {
        p->lyric_glow = clamp(p->lyric_glow * 2, 0, 100);
        p->lyric_lift = clamp(p->lyric_lift * 2, 0, 100);
    }
    p->player_round = number(j, "playerRoundness", 0, 100, 74);
    p->small_titles = json_is_false(json_object_get(j, "largeTitles"));
    p->header_right = json_is_true(json_object_get(j, "headerActionsRight"));
    p->plain_menus = json_is_false(json_object_get(j, "menuIcons"));
    p->adaptive = json_is_true(json_object_get(j, "adaptiveAccent"));
    p->lyric_size = number(j, "lyricSize", 0, 3, 1);
    static const int legacy_size[] = {85, 100, 118, 136};
    p->lyric_percent = number(j, "lyricsSize", 60, 200, legacy_size[p->lyric_size]);
    p->drop_sung = json_object_get(j, "keepSungLyrics") ? json_is_false(json_object_get(j, "keepSungLyrics")) :
                   json_is_true(json_object_get(j, "minimalLyricsMode"));
    p->tight_spring = json_is_false(json_object_get(j, "springLineSpacing"));
    p->hide_return = json_is_false(json_object_get(j, "showScrollToActive"));
    p->follow_credit = json_is_true(json_object_get(j, "creditsFollowLastLine"));
    const char *pin = json_string_value(json_object_get(j, "pinnedCredits"));
    p->pin_credit = !pin ? 0 : !strcmp(pin, "full") ? 2 : !strcmp(pin, "noWriters");
    const char *pace = json_string_value(json_object_get(j, "staticAutoScroll"));
    p->static_scroll = pace && (!strcmp(pace, "basic") || !strcmp(pace, "advanced"));
    p->no_times = json_is_false(json_object_get(j, "lyricTimes"));
    p->hide_empty = json_is_true(json_object_get(j, "hideEmptyLyrics"));
    p->backdrop = number(j, "immersiveBrightness", 0, 100, 50);
    p->bold = json_is_true(json_object_get(j, "boldText"));
    p->contrast = json_is_true(json_object_get(j, "highContrast"));
    p->sharp_lyrics = json_is_false(json_object_get(j, "softLyrics"));
    // Spicy Lyrics' options under its own names.
    p->no_hover_box = json_is_false(json_object_get(j, "lineHoverBackground"));
    p->smooth_scroll = json_is_true(json_object_get(j, "smoothScrolling"));
    p->early_scroll = json_is_true(json_object_get(j, "scrollLeadEnabled"));
    p->early_ms = number(j, "scrollLeadMs", 0, 1000, 250);
    p->no_seek_fade = json_is_false(json_object_get(j, "seekFadeCompensation"));
    p->no_duet_inset = json_is_false(json_object_get(j, "duetLinePadding"));
    p->syllable_pace = json_is_true(json_object_get(j, "syllablePace"));
    p->fps_limit = number(j, "animationFpsCap", 15, 240, 60);
    p->fps_cap = json_is_true(json_object_get(j, "animationFpsCapEnabled")) ? p->fps_limit : 0;
    p->join_words = JOIN_OFF;
    for (int i = 0; i < JOIN_COUNT; i++)
        if (json_is_string(json_object_get(j, "syllableMerge")) &&
            !strcmp(json_string_value(json_object_get(j, "syllableMerge")), (const char *[]){"off", "full", "steady", "held"}[i]))
            p->join_words = i;
    json_t *rs = json_object_get(j, "rendererStyle");
    if (!rs) rs = json_object_get(j, "rendererVisualStyle");
    p->lyric_style = (json_is_string(rs) && !strcmp(json_string_value(rs), "bloom")) ? SL_STYLE_BLOOM : SL_STYLE_SPRING;
    json_t *rm = json_object_get(j, "romanizationDisplay");
    p->roman_display = SL_ROMAN_OFF;
    if (json_is_string(rm)) {
        if (!strcmp(json_string_value(rm), "underLine")) p->roman_display = SL_ROMAN_UNDER;
        else if (!strcmp(json_string_value(rm), "replace")) p->roman_display = SL_ROMAN_REPLACE;
    }
    p->no_bg_pop = json_is_false(json_object_get(j, "bgVocalPop"));
    p->keep_overlap = !json_is_false(json_object_get(j, "keepOverlappingLines"));
    if (json_object_get(j, "reduceMotion"))
        p->reduce_motion = json_is_true(json_object_get(j, "reduceMotion"));
    firefox_motion_covers(a->ff, p->motion_covers && !p->reduce_motion);
    p->sidebar = number(j, "sidebarOpacity", 0, 100, 50);
    p->opacity = number(j, "windowOpacity", 55, 100, 84);
    p->zoom = number(j, "scalePercent", 85, 125, 100);
    if (p->zoom % 5) p->zoom = 100;
    p->auto_scale = p->zoom == 100 && !json_is_false(json_object_get(j, "autoScale"));
    a->hide_side = json_is_true(json_object_get(j, "hideSide"));
    a->glass = number(j, "glass", 0, 6, 2);
    p->saved_look = a->glass >= 2 ? a->glass : number(j, "savedLook", 2, 6, 2);
    a->diffusion = number(j, "diffusion", 0, 100, diffusion[p->saved_look - 2]);
    a->intensity = number(j, "intensity", 0, 100, 70);
    a->tint = number(j, "tint", 0, 100, 0);
    a->roundness = number(j, "roundness", 0, 100, 50);
    const struct glass_recipe_spec *dr = &glass_recipe_table[GLASS_RECIPE_APPLE26];
    p->glass_recipe = number(j, "glassRecipe", -1, GLASS_RECIPE_COUNT - 1, GLASS_RECIPE_APPLE26);
    p->cider_glass = json_is_true(json_object_get(j, "ciderGlass")) ||
                     (json_object_get(j, "ciderGlass") == NULL && p->glass_recipe == GLASS_RECIPE_CIDER);
    p->glass_refract = number(j, "glassRefraction", 0, 100, dr->refract);
    p->glass_bevel = number(j, "glassBevel", 0, 100, dr->bevel);
    p->glass_dispersion = number(j, "glassDispersion", 0, 100, dr->dispersion);
    p->glass_specular = number(j, "glassSpecular", 0, 100, dr->specular);
    p->glass_rim_w = number(j, "glassRimWidth", 0, 100, dr->rim_w);
    p->glass_caustic = number(j, "glassCaustic", 0, 100, dr->caustic);
    p->glass_fresnel = number(j, "glassFresnel", 0, 100, dr->fresnel);
    p->glass_outer = number(j, "glassOuterRim", 0, 100, dr->outer);
    p->glass_shadow = number(j, "glassShadow", 0, 100, dr->shadow);
    p->glass_fill = number(j, "glassSurfaceFill", 0, 100, dr->fill);
    p->glass_sat = number(j, "glassSaturation", 0, 100, dr->sat);
    p->glass_magnify = number(j, "glassMagnify", 0, 100, dr->magnify);
    p->glass_angle = number(j, "glassLightAngle", 0, 100, dr->angle);
    json_int_t accent = json_integer_value(json_object_get(j, "accent"));
    a->accent = accent >= 0xff000000LL && accent <= 0xffffffffLL ? (uint32_t)accent : PORT_PEAR;
    theme_read(a, json_object_get(j, "colors"));
    cider_options_read(p, j);
    a->dirty = true;
}
static void snapshot(struct app *a, json_t *j) {
    struct preferences *p = &a->controls->view;
#define NUM(key, value) json_object_set_new(j, key, json_integer(value))
#define FLAG(key, value) json_object_set_new(j, key, json_boolean(value))
    NUM("glass", a->glass);
    NUM("intensity", a->intensity);
    NUM("tint", a->tint);
    NUM("roundness", a->roundness);
    NUM("diffusion", a->diffusion);
    NUM("glassRecipe", p->glass_recipe);
    FLAG("ciderGlass", p->cider_glass);
    NUM("glassRefraction", p->glass_refract);
    NUM("glassBevel", p->glass_bevel);
    NUM("glassDispersion", p->glass_dispersion);
    NUM("glassSpecular", p->glass_specular);
    NUM("glassRimWidth", p->glass_rim_w);
    NUM("glassCaustic", p->glass_caustic);
    NUM("glassFresnel", p->glass_fresnel);
    NUM("glassOuterRim", p->glass_outer);
    NUM("glassShadow", p->glass_shadow);
    NUM("glassSurfaceFill", p->glass_fill);
    NUM("glassSaturation", p->glass_sat);
    NUM("glassMagnify", p->glass_magnify);
    NUM("glassLightAngle", p->glass_angle);
    NUM("savedLook", p->saved_look);
    NUM("accent", a->controls->theme.original[0]);
    json_object_set_new(j, "colors", theme_save(a));
    NUM("scalePercent", p->zoom);
    FLAG("autoScale", p->auto_scale);
    NUM("windowOpacity", p->opacity);
    NUM("sidebarOpacity", p->sidebar);
    FLAG("showHero", !p->hide_hero);
    FLAG("lyricsPanel", p->lyrics);
    FLAG("hideSide", a->hide_side);
    FLAG("translucent", p->translucent);
    FLAG("reduceMotion", p->reduce_motion);
    FLAG("compact", p->compact);
    FLAG("floatingPlayer", !p->docked_player);
    FLAG("windowControlsLeft", p->controls_left);
    FLAG("compactSidebar", p->compact_side);
    FLAG("showAudioQuality", p->show_quality);
    FLAG("playlistArtwork", !p->plain_playlists);
    FLAG("atmosHeadphoneMix", !p->no_atmos);
    NUM("startPage", p->start_page);
    NUM("lastPage", a->page == PREFS_PAGE || a->page == SEARCH || a->page == CATALOG ? p->last_page : (int)a->page);
    NUM("hiddenSidebarItems", (int)p->hidden_places);
    NUM("hiddenWidgets", (int)p->hidden_widgets);
    NUM("collapsedSidebarSections", (int)p->sidebar_collapsed);
    FLAG("lyricMotionPercent", true);
    NUM("lyricGlow", p->lyric_glow);
    NUM("lyricLift", p->lyric_lift);
    NUM("playerRoundness", p->player_round);
    FLAG("largeTitles", !p->small_titles);
    FLAG("headerActionsRight", p->header_right);
    FLAG("menuIcons", !p->plain_menus);
    FLAG("adaptiveAccent", p->adaptive);
    NUM("lyricSize", p->lyric_size);
    NUM("lyricsSize", p->lyric_percent);
    FLAG("springLineSpacing", !p->tight_spring);
    FLAG("showScrollToActive", !p->hide_return);
    FLAG("creditsFollowLastLine", p->follow_credit);
    json_object_set_new(j, "pinnedCredits", json_string((const char *[]){"off","noWriters","full"}[clamp(p->pin_credit,0,2)]));
    json_object_set_new(j, "staticAutoScroll", json_string(p->static_scroll ? "basic" : "off"));
    FLAG("keepSungLyrics", !p->drop_sung);
    FLAG("lyricTimes", !p->no_times);
    FLAG("hideEmptyLyrics", p->hide_empty);
    NUM("immersiveBrightness", p->backdrop);
    FLAG("boldText", p->bold);
    FLAG("highContrast", p->contrast);
    FLAG("softLyrics", !p->sharp_lyrics);
    FLAG("lineHoverBackground", !p->no_hover_box);
    FLAG("smoothScrolling", p->smooth_scroll);
    FLAG("scrollLeadEnabled", p->early_scroll);
    NUM("scrollLeadMs", p->early_ms);
    FLAG("seekFadeCompensation", !p->no_seek_fade);
    FLAG("duetLinePadding", !p->no_duet_inset);
    FLAG("syllablePace", p->syllable_pace);
    FLAG("animationFpsCapEnabled", p->fps_cap > 0);
    NUM("animationFpsCap", p->fps_limit);
    json_object_set_new(j, "syllableMerge", json_string((const char *[]){"off", "full", "steady", "held"}[clamp(p->join_words, 0, JOIN_COUNT - 1)]));
    json_object_set_new(j, "rendererStyle", json_string(p->lyric_style == SL_STYLE_BLOOM ? "bloom" : "spring"));
    json_object_set_new(j, "romanizationDisplay", json_string((const char *[]){"off", "underLine", "replace"}[clamp(p->roman_display, 0, 2)]));
    FLAG("bgVocalPop", !p->no_bg_pop);
    FLAG("keepOverlappingLines", p->keep_overlap);
    cider_options_write(p, j);
#undef NUM
#undef FLAG
}
void preferences_write(struct app *a, json_t *j) {
    struct preferences *p = &a->controls->view;
    snapshot(a, j);
    // An explicit choice of the previous green after upgrading must stick.
    json_object_set_new(j, "pearAccentVersion", json_integer(1));
    json_object_set_new(j, "scrollSpeed", json_integer(p->scroll_speed));
    json_object_set_new(j, "historyEnabled", json_boolean(!p->no_history));
    json_object_set_new(j, "rememberVolume", json_boolean(p->remember));
    json_object_set_new(j, "lyricOffsetMs", json_integer(p->lyric_offset));
    json_object_set_new(j, "autoplay", json_boolean(p->autoplay));
    json_object_set_new(j, "legacyRenderer", json_boolean(p->legacy));
    json_object_set_new(j, "autoLyrics", json_boolean(!p->no_auto_lyrics));
    json_object_set_new(j, "shareMediaKeys", json_boolean(p->share_media_keys));
    json_object_set_new(j, "naturalVolume", json_boolean(p->natural_volume));
    json_object_set_new(j, "volumeStep", json_integer(p->volume_step));
    json_object_set_new(j, "closeToTray", json_boolean(p->close_to_tray));
    json_object_set_new(j, "notifyTracks", json_boolean(p->notify_tracks));
    json_object_set_new(j, "inhibitIdle", json_boolean(p->inhibit_idle));
    json_object_set_new(j, "rpcEnabled", json_boolean(p->rpc_enabled));
    json_object_set_new(j, "proxyUrl", json_string(p->proxy_url));
    json_object_set_new(j, "discordClientId", json_string(p->discord_client_id));
    json_object_set_new(j, "discordMode", json_integer(p->discord_mode));
    json_object_set_new(j, "discordTimestamps", json_boolean(!p->discord_no_timestamps));
    json_object_set_new(j, "discordButtons", json_boolean(p->discord_buttons));
    json_object_set_new(j, "followSystemAccent", json_boolean(p->follow_system_accent));
    json_object_set_new(j, "trayIconMode",
                        json_string((const char *[]){"popover", "window", "menu"}[clamp(p->tray_icon_mode, 0, 2)]));
    json_object_set_new(j, "trayAnchor", json_string(popover_anchor_name((enum popover_anchor)p->tray_anchor)));
    json_object_set_new(j, "motionCovers", json_boolean(p->motion_covers));
    json_object_set_new(j, "a11yBridge", json_boolean(p->a11y_enabled));
    json_object_set_new(j, "updateChannel", json_integer(p->update_channel));
    json_object_set_new(j, "roomRelayUrl", json_string(p->room_relay_url));
    json_object_set_new(j, "catalogRegistryUrl", json_string(p->catalog_registry_url));
    json_object_set_new(j, "widgetWebhookUrl", json_string(p->widget_webhook_url));
    if (p->remember) {
        json_object_set_new(j, "volume", json_real(a->volume));
        if (!a->volume) json_object_set_new(j, "unmuteVolume", json_real(a->controls->resume_volume));
    }
    if (p->profiles) json_object_set(j, "appearanceProfiles", p->profiles);
    if (p->song_offsets) json_object_set(j, "songOffsets", p->song_offsets);
    page_layouts_write(p->page_layouts, j);
}
static const char *song_offset_key(const struct app *a) {
    if (!a || !a->have_song) return NULL;
    if (a->current.id[0]) return a->current.id;
    if (a->current.path && a->current.path[0]) return a->current.path;
    return NULL;
}
int song_offset_ms(const struct app *a) {
    if (!a || !a->controls || !a->controls->view.song_offsets) return 0;
    const char *k = song_offset_key(a);
    if (!k) return 0;
    json_t *v = json_object_get(a->controls->view.song_offsets, k);
    return json_is_integer(v) ? sl_offset_clamp((int)json_integer_value(v)) : 0;
}
void song_offset_set(struct app *a, int ms) {
    if (!a || !a->controls) return;
    const char *k = song_offset_key(a);
    if (!k) return;
    struct preferences *p = &a->controls->view;
    ms = sl_offset_snap(ms);
    if (!ms) {
        if (p->song_offsets) json_object_del(p->song_offsets, k);
        return;
    }
    if (!p->song_offsets) p->song_offsets = json_object();
    if (p->song_offsets) json_object_set_new(p->song_offsets, k, json_integer(ms));
}
void preferences_close(struct app *a) {
    struct controls *c = a->controls;
    if (!c) return;
    json_decref(c->view.profiles);
    json_decref(c->view.desktop_profiles);
    json_decref(c->view.song_offsets);
    c->view.profiles = c->view.desktop_profiles = c->view.song_offsets = NULL;
}
static const char *profile_name(json_t *j) {
    const char *n = json_string_value(json_object_get(j, "name"));
    return n && *n ? n : "Unnamed";
}
void preferences_dialog(struct app *a, int id) {
    struct controls *c = a->controls;
    struct preferences *p = &c->view;
    switch (id) {
    case PREF_PROFILES: {
        COPY(c->title, "Profiles");
        COPY(c->hint, "Save or restore appearance without changing your accounts.");
        button(a, ICON_PLUS, "Save appearance as a profile", OPEN, PREF_NAME);
        if (!a->guest && !a->native_test) {
            button(a, ICON_RELOAD, "Restore C# appearance", APPLY_PREF, PR_DESKTOP);
            json_decref(p->desktop_profiles);
            p->desktop_profiles = style_profiles();
        }
        size_t i;
        json_t *entry;
        json_array_foreach(p->profiles, i, entry)
            option(a, ICON_USER, profile_name(entry), "Manage", APPLY_PREF, PR_PROFILE + (int)i);
        json_array_foreach(p->desktop_profiles, i, entry) {
            if (i >= 50) break;
            option(a, ICON_USER, profile_name(entry), "C# · Apply", APPLY_PREF,
                   PR_DESKTOP_PROFILE + (int)i);
        }
        break;
    }
    case PREF_MANAGE:
        COPY(c->title, profile_name(json_array_get(p->profiles, p->selected)));
        button(a, ICON_CHECK, "Apply appearance", APPLY_PREF, PR_APPLY);
        button(a, ICON_RELOAD, "Update with current appearance", APPLY_PREF, PR_UPDATE);
        button(a, ICON_CLOSE, "Delete profile", OPEN, PREF_DELETE);
        break;
    case PREF_DELETE:
        COPY(c->title, "Delete this profile?");
        button(a, ICON_LEFT, "Cancel", OPEN, PREF_PROFILES);
        button(a, ICON_CLOSE, "Delete profile", APPLY_PREF, PR_CONFIRM_REMOVE);
        break;
    case PREF_RESET:
        COPY(c->title, "Restore defaults?");
        COPY(c->hint, "Resets appearance only. Music, profiles and accounts stay as they are.");
        button(a, ICON_LEFT, "Cancel", OPEN, HIDDEN);
        button(a, ICON_RELOAD, "Restore default appearance", APPLY_PREF, PR_FACTORY);
        break;
    case PREF_NAME:
        text_entry(a, "Save appearance", "Profile name, such as Desk or Travel");
        break;
    case PREF_IMPORT:
        text_entry(a, "Import theme", "Absolute path to a Pear theme file");
        break;
    case PREF_EXPORT:
        text_entry(a, "Export theme", "Absolute path for a new theme file");
        break;
    case PREF_SCALE:
        COPY(c->title, "Interface scale");
        COPY(c->hint, "Automatic fits this window and follows your desktop scale.");
        option(a, ICON_SETTINGS, "Automatic", p->auto_scale ? "Selected" : "", APPLY_PREF, PR_SCALE_AUTO);
        for (int i = 85; i <= 125; i += 5) {
            char value[12];
            snprintf(value, sizeof value, "%d%%", i);
            option(a, ICON_SETTINGS, value, !p->auto_scale && p->zoom == i ? "Selected" : "", APPLY_PREF,
                   PR_SCALE + (i - 85) / 5);
        }
    }
}
static void apply(struct app *a, json_t *style) {
    if (!json_is_object(style)) {
        COPY(a->status, "Could not load this appearance.");
        return;
    }
    preferences_read(a, style, false);
    a->controls->changed = true;
}
void preferences_submit(struct app *a, int id, const char *value) {
    struct preferences *p = &a->controls->view;
    if (id == PREF_NAME) {
        if (!p->profiles) p->profiles = json_array();
        if (strlen(value) > 64 || json_array_size(p->profiles) >= 16) {
            COPY(a->status, "Use a shorter name or remove an old profile.");
            return;
        }
        size_t i;
        json_t *item;
        json_array_foreach(p->profiles, i, item) if (!strcasecmp(value, profile_name(item))) {
            COPY(a->status, "Choose a different profile name.");
            return;
        }
        json_t *style = json_object();
        snapshot(a, style);
        if (!json_array_append_new(p->profiles, json_pack("{s:s,s:o}", "name", value, "style", style)))
            a->controls->changed = true;
        open_menu(a, PREF_PROFILES);
    } else if (id == PREF_EXPORT) {
        json_t *style = json_object();
        snapshot(a, style);
        COPY(a->status, style_write_theme(value, style)
                            ? "Theme exported"
                            : "Choose a new absolute filename in a writable directory.");
        json_decref(style);
    } else if (id == PREF_IMPORT) {
        json_t *style = style_read_theme(value);
        apply(a, style);
        json_decref(style);
    }
}
void preferences_scroll(struct app *a, int delta) {
    struct preferences *p = &a->controls->view;
    int next = clamp(p->scroll + delta, 0, p->maximum);
    if (p->scroll == next) return;
    // Keys glide like the wheel. Preferences scroll in single pixels.
    if (a->page != PREFS_PAGE || !scroll_glide_to(a, next, scroll_clock())) p->scroll = next;
    a->dirty = true;
}
void preferences_adjust(struct app *a, const struct hit *h, int x, int y) {
    struct preferences *p = &a->controls->view;
    if (h->data == PR_SCROLL) {
        int thumb = h->h * h->h / (h->h + p->maximum);
        int span = h->h - clamp(thumb, 28, h->h);
        if (span > 0) p->scroll = clamp(y - h->y - (h->h - span) / 2, 0, span) * p->maximum / span;
        a->dirty = true;
        return;
    }
    // The pointer hit target includes the entire thumb at both endpoints.
    int span = h->w - 16;
    if (span <= 0) return;
    int value = clamp(x - h->x - 8, 0, span);
    int min = h->data == PR_OPACITY ? 55 : h->data == PR_SCROLL_SPEED ? SCROLL_MIN : 0;
    int max = 100;
    bool co_slider = cider_options_is_slider(h->data, &min, &max);
    int step = co_slider || h->data == PR_OPACITY || h->data == PR_SIDEBAR || h->data == PR_PLAYER_ROUND ||
                       (h->data >= PR_OPT_REFRACT && h->data <= PR_OPT_ANGLE)
                   ? 1
                   : 5;
    int n = min + ((max - min) * value + span * step / 2) / (span * step) * step;
    if (co_slider && cider_options_adjust(p, h->data, n)) {
        a->controls->changed = a->dirty = true;
        return;
    }
    switch (h->data) {
    case PR_SCROLL_SPEED:
        p->scroll_speed = n;
        break;
    case PR_OPACITY:
        p->opacity = n;
        break;
    case PR_SIDEBAR:
        p->sidebar = n;
        break;
    case PR_AMOUNT:
        a->intensity = n;
        break;
    case PR_TINT:
        a->tint = n;
        break;
    case PR_ROUND:
        a->roundness = n;
        break;
    case PR_DIFFUSION:
        a->diffusion = n;
        break;
    case PR_PLAYER_ROUND:
        p->player_round = n;
        break;
    case PR_TEXT_PERCENT:
        p->lyric_percent = 60 + 5 * ((28 * value + span / 2) / span);
        break;
    case PR_LEAD_TIME:
        p->early_ms = 10 * ((80 * value + span / 2) / span);
        break;
    case PR_FRAME_LIMIT:
        p->fps_limit = 15 + 5 * ((45 * value + span / 2) / span);
        if (p->fps_cap) p->fps_cap = p->fps_limit;
        break;
    case PR_LYRIC_GLOW:
        p->lyric_glow = n;
        break;
    case PR_LYRIC_LIFT:
        p->lyric_lift = n;
        break;
    case PR_BACKDROP:
        p->backdrop = n;
        break;
    case PR_OPT_REFRACT:
        p->glass_refract = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_BEVEL:
        p->glass_bevel = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_DISPERSION:
        p->glass_dispersion = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_SPECULAR:
        p->glass_specular = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_RIM_W:
        p->glass_rim_w = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_CAUSTIC:
        p->glass_caustic = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_FRESNEL:
        p->glass_fresnel = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_OUTER:
        p->glass_outer = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_SHADOW:
        p->glass_shadow = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_FILL:
        p->glass_fill = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_SAT:
        p->glass_sat = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_MAGNIFY:
        p->glass_magnify = n;
        p->glass_recipe = -1;
        break;
    case PR_OPT_ANGLE:
        p->glass_angle = n;
        p->glass_recipe = -1;
        break;
    default:
        return;
    }
    a->controls->changed = a->dirty = true;
}
const char *const start_names[START_COUNT] = {"Discover", "Top 50", "Apple Library", "Pear favorites",
                                              "History",  "Downloads", "Last page"};
int start_page(const struct app *a) {
    const struct preferences *p = &a->controls->view;
    static const int pages[] = {DISCOVER, TOP, LIBRARY, FAVORITES, HISTORY, FILES};
    if (p->start_page == START_LAST) {
        int last = p->last_page;
        return last == DISCOVER || last == TOP || last == LIBRARY || last == FAVORITES || last == HISTORY ||
                       last == FILES || last == RADIO || last == VIDEOS || last == QUEUE || last == PLAYLISTS ||
                       last == WIDGET_BOARD
                   ? last
                   : -1;
    }
    return p->start_page > 0 && p->start_page < (int)LEN(pages) ? pages[p->start_page] : -1;
}
const char *const join_names[JOIN_COUNT] = {"Off", "All words", "Evenly sung words", "Long held words"};
// Spicy Lyrics' options.
static void spicy_action(struct app *a, int id) {
    struct controls *c = a->controls;
    struct preferences *p = &c->view;
    c->changed = true;
    if (id >= PR_JOIN && id < PR_JOIN + JOIN_COUNT) {
        p->join_words = id - PR_JOIN;
        return;
    }
    if (id >= PR_STYLE && id < PR_STYLE + 2) {
        p->lyric_style = id - PR_STYLE;
        return;
    }
    if (id >= PR_ROMAN && id < PR_ROMAN + 3) {
        p->roman_display = id - PR_ROMAN;
        return;
    }
    switch (id) {
    case PR_SPRING_SPACING: p->tight_spring = !p->tight_spring; break;
    case PR_STATIC_SCROLL: p->static_scroll = !p->static_scroll; break;
    case PR_FRAME_TOGGLE: p->fps_cap = p->fps_cap ? 0 : p->fps_limit; break;
    case PR_ACTIVE_BUTTON: p->hide_return = !p->hide_return; break;
    case PR_FOLLOW_CREDIT: p->follow_credit = !p->follow_credit; break;
    case PR_PIN_CREDIT:
    case PR_PIN_CREDIT + 1:
    case PR_PIN_CREDIT + 2: p->pin_credit = id - PR_PIN_CREDIT; break;
    case PR_BG_POP:
        p->no_bg_pop = !p->no_bg_pop;
        break;
    case PR_KEEP_OVERLAP:
        p->keep_overlap = !p->keep_overlap;
        break;
    case PR_SONG_EARLIER:
    case PR_SONG_LATER:
        song_offset_set(a, song_offset_ms(a) + (id == PR_SONG_EARLIER ? SL_OFFSET_STEP_MS : -SL_OFFSET_STEP_MS));
        break;
    case PR_SONG_ON_TIME:
        song_offset_set(a, 0);
        break;
    case PR_HOVER_BOX:
        p->no_hover_box = !p->no_hover_box;
        break;
    case PR_SMOOTH_SCROLL:
        p->smooth_scroll = !p->smooth_scroll;
        break;
    case PR_EARLY_SCROLL:
        p->early_scroll = !p->early_scroll;
        break;
    case PR_SEEK_FADE:
        p->no_seek_fade = !p->no_seek_fade;
        break;
    case PR_DUET_INSET:
        p->no_duet_inset = !p->no_duet_inset;
        break;
    case PR_SYLLABLE_PACE:
        p->syllable_pace = !p->syllable_pace;
        break;
    case PR_FORGET_LYRICS: {
        c->changed = false;
        int n = lyrics_forget(a);
        snprintf(a->status, sizeof a->status, "Cleared %d saved %s. Looking up this song's again.", n,
                 n == 1 ? "lyric file" : "lyric files");
        break;
    }
    case PR_RELOAD_LYRICS:
        c->changed = false;
        lyrics_reload(a);
        COPY(a->status, "Loading this song's lyrics again…");
        break;
    }
}
static void cider_action(struct app *a, int id) {
    struct controls *c = a->controls;
    struct preferences *p = &c->view;
    switch (id) {
    case PR_CLOSE_TRAY:
        p->close_to_tray = !p->close_to_tray;
        c->changed = true;
        break;
    case PR_NOTIFY_TRACKS:
        p->notify_tracks = !p->notify_tracks;
        c->changed = true;
        break;
    case PR_INHIBIT_IDLE:
        p->inhibit_idle = !p->inhibit_idle;
        c->changed = true;
        break;
    case PR_RPC_SERVER:
        if (rpc_enable(a, !p->rpc_enabled)) {
            p->rpc_enabled = rpc_running(a->rpc);
            c->changed = true;
            COPY(a->status, p->rpc_enabled ? "Control API on for this computer" : "Control API off");
        } else COPY(a->status, "Could not start the API. Check port 10767 and data folder permissions.");
        break;
    case PR_REMOTE_CONTROL:
        open_menu(a, REMOTE_PANEL);
        break;
    case PR_RPC_TOKEN:
        open_menu(a, RPC_TOKEN_EDIT);
        break;
    case PR_PROXY_URL:
        open_menu(a, PROXY_URL_EDIT);
        break;
    case PR_DISCORD_CLIENT_ID:
        open_menu(a, DISCORD_CID_EDIT);
        break;
    case PR_DISCORD_MODE:
        p->discord_mode = (p->discord_mode + 1) % 3;
        c->changed = true;
        discord_update(a);
        break;
    case PR_DISCORD_TIMESTAMPS:
        p->discord_no_timestamps = !p->discord_no_timestamps;
        c->changed = true;
        discord_update(a);
        break;
    case PR_DISCORD_BUTTONS:
        p->discord_buttons = !p->discord_buttons;
        c->changed = true;
        discord_update(a);
        break;
    case PR_PICK_FOLDER:
        if (!desktop_pick_file(a->desktop, PICK_MUSIC_FOLDER))
            COPY(a->status, "Native file picker unavailable on this session");
        break;
    case PR_PICK_LYRICS:
        if (!desktop_pick_file(a->desktop, PICK_LYRICS_FILE))
            COPY(a->status, "Native file picker unavailable on this session");
        break;
    case PR_DIAGNOSTICS:
        open_menu(a, DIAGNOSTICS);
        break;
    case PR_FOLLOW_ACCENT:
        p->follow_system_accent = !p->follow_system_accent;
        c->changed = true;
        theme_apply(a);
        break;
    case PR_TRAY_MODE:
        p->tray_icon_mode = (p->tray_icon_mode + 1) % 3;
        c->changed = true;
        break;
    case PR_TRAY_ANCHOR:
        p->tray_anchor = (p->tray_anchor + 1) % 4;
        c->changed = true;
        popover_update(a->popover);
        break;
    case PR_MOTION_COVERS:
        p->motion_covers = !p->motion_covers;
        c->changed = true;
        firefox_motion_covers(a->ff, p->motion_covers && !p->reduce_motion);
        break;
    case PR_A11Y_BRIDGE:
        p->a11y_enabled = !p->a11y_enabled;
        c->changed = true;
        a11y_update(a->a11y);
        break;
    case PR_CHECK_UPDATES:
        updater_check(a, p->update_channel ? UPDATER_NIGHTLY : UPDATER_STABLE);
        break;
    case PR_UPDATE_CHANNEL:
        p->update_channel = p->update_channel ? 0 : 1;
        c->changed = true;
        COPY(a->status, p->update_channel ? "Update channel set to Nightly" : "Update channel set to Stable");
        break;
    }
}
void preferences_action(struct app *a, int id) {
    struct controls *c = a->controls;
    struct preferences *p = &c->view;
    a->dirty = true;
    a->status[0] = 0;
    if (id >= PR_CIDER_OPT_BASE && id < PR_CIDER_OPT_END) {
        if (cider_options_action(p, id)) {
            if (id >= PR_CO_APPEARANCE && id < PR_CO_APPEARANCE + 3)
                theme_select_name(a, p->cider_appearance == 1 ? "Washi" : "Default");
            if (id == PR_CO_SPEED_EN || (id >= PR_CO_SPEED_RATE && id < PR_CO_SPEED_RATE + 4)) {
                static const double rates[4] = {0.75, 1.0, 1.25, 1.5};
                a->speed = p->cider_speed_enable ? rates[clamp(p->cider_speed_rate, 0, 3)] : 1.0;
            }
            // Sound Check changes the player volume of the playing song.
            if (id == PR_CO_NORM || (id >= PR_CO_NORM_LUFS && id < PR_CO_NORM_LUFS + 3))
                player_action(a, VOLUME, a->volume);
            if (id < PR_CO_TAB || id >= PR_CO_TAB + CIDER_OPT_TABS) c->changed = true;
            if (id == PR_CO_VOCAL_CANCEL) sing_apply(a);
        }
        return;
    }
    if (id >= PR_GLASS_OPTICS && id < PR_GLASS_OPTICS_END) {
        if (id == PR_GLASS_PRO) {
            p->glass_pro = !p->glass_pro;
            return;
        }
        if (id == PR_GLASS_CIDER) {
            if (!p->cider_glass) {
                apply_glass_recipe(a, GLASS_RECIPE_CIDER);
            } else {
                p->cider_glass = false;
                if (p->glass_recipe == GLASS_RECIPE_CIDER) apply_glass_recipe(a, GLASS_RECIPE_APPLE26);
            }
            c->changed = true;
            return;
        }
        if (id >= PR_RECIPE && id < PR_RECIPE_END) {
            apply_glass_recipe(a, id - PR_RECIPE);
            c->changed = true;
            return;
        }
        return;
    }
    if (id >= PR_CIDER && id < PR_CIDER_END) {
        cider_action(a, id);
        return;
    }
    if (id >= PR_SPICY && id < PR_SPICY_END) {
        spicy_action(a, id);
        return;
    }
    if (id >= PR_DESKTOP_PROFILE) {
        apply(a, json_object_get(json_array_get(p->desktop_profiles, id - PR_DESKTOP_PROFILE), "style"));
        return;
    }
    if (id >= PR_PROFILE) {
        p->selected = id - PR_PROFILE;
        open_menu(a, PREF_MANAGE);
        return;
    }
    if (id >= PR_JUMP && id < PR_JUMP_END) {
        // Use the same interruptible glide as a wheel notch.
        int target = clamp(p->anchors[id - PR_JUMP], 0, p->maximum);
        if (!scroll_glide_to(a, target, scroll_clock())) p->scroll = target;
        return;
    }
    if (id >= PR_START && id < PR_START + START_COUNT) {
        p->start_page = id - PR_START;
        c->changed = true;
        return;
    }
    if (id >= PR_PLACE && id < PR_PLACE_END) {
        p->hidden_places ^= 1u << (id - PR_PLACE);
        c->changed = true;
        return;
    }
    if (id >= PR_KEY_DEFAULT) {
        int result = keys_reset(&c->keys, id - PR_KEY_DEFAULT);
        if (result >= 0) {
            COPY(a->status, "That shortcut is already assigned.");
            return;
        }
    } else if (id >= PR_KEY) {
        c->shortcut = id - PR_KEY;
        p->shortcut_here = true;
        open_menu(a, KEY_CAPTURE);
        return;
    } else if (id >= PR_SCALE) {
        p->auto_scale = id == PR_SCALE_AUTO;
        p->zoom = p->auto_scale ? 100 : 85 + 5 * (id - PR_SCALE);
    } else if (id >= PR_COLOR) {
        c->theme.original[0] = swatches[id - PR_COLOR];
        theme_apply(a);
    } else if (id >= PR_LOOK)
        style_select(a, id - PR_LOOK);
    else
        switch (id) {
        case PR_GLASS:
            if (a->glass) {
                if (a->glass > 1) p->saved_look = a->glass;
                a->glass = 0;
            } else
                a->glass = p->saved_look;
            break;
        case PR_RESET:
            reset_glass(a);
            break;
        case PR_FINE:
            p->fine = !p->fine;
            return;
        case PR_FILTER:
            p->filtering = true;
            return;
        case PR_BLEND:
            p->translucent = !p->translucent;
            break;
        case PR_MOTION:
            p->reduce_motion = !p->reduce_motion;
            firefox_motion_covers(a->ff, p->motion_covers && !p->reduce_motion);
            break;
        case PR_COMPACT:
            p->compact = !p->compact;
            break;
        case PR_HERO:
            p->hide_hero = !p->hide_hero;
            break;
        case PR_CONTROLS_LEFT:
            p->controls_left = !p->controls_left;
            break;
        case PR_COMPACT_SIDE:
            p->compact_side = !p->compact_side;
            break;
        case PR_QUALITY:
            p->show_quality = !p->show_quality;
            break;
        case PR_FLOATING:
            p->docked_player = !p->docked_player;
            break;
        case PR_TITLES:
            p->small_titles = !p->small_titles;
            break;
        case PR_HEADER_BELOW:
        case PR_HEADER_RIGHT:
            p->header_right = id == PR_HEADER_RIGHT;
            break;
        case PR_MENU_ICONS:
            p->plain_menus = !p->plain_menus;
            break;
        case PR_ADAPTIVE:
            p->adaptive = !p->adaptive;
            break;
        case PR_EARLIER:
        case PR_LATER:
            p->lyric_offset = sl_offset_clamp(p->lyric_offset + (id == PR_EARLIER ? SL_OFFSET_STEP_MS : -SL_OFFSET_STEP_MS));
            break;
        case PR_ON_TIME:
            p->lyric_offset = 0;
            break;
        case PR_LYRIC_SIZE:
        case PR_LYRIC_SIZE + 1:
        case PR_LYRIC_SIZE + 2:
        case PR_LYRIC_SIZE + 3:
            p->lyric_size = id - PR_LYRIC_SIZE;
            p->lyric_percent = (int[]){85,100,118,136}[p->lyric_size];
            break;
        case PR_SUNG:
            p->drop_sung = !p->drop_sung;
            break;
        case PR_TIMES:
            p->no_times = !p->no_times;
            break;
        case PR_HIDE_EMPTY:
            p->hide_empty = !p->hide_empty;
            break;
        case PR_BOLD:
            p->bold = !p->bold;
            break;
        case PR_CONTRAST:
            p->contrast = !p->contrast;
            break;
        case PR_SOFT_LYRICS:
            p->sharp_lyrics = !p->sharp_lyrics;
            break;
        case PR_EXPORT:
            open_menu(a, SETTINGS_EXPORT);
            return;
        case PR_IMPORT:
            open_menu(a, SETTINGS_IMPORT);
            return;
        case PR_GUIDE:
            open_menu(a, WELCOME);
            return;
        case PR_CLEAR_CACHE:
            clear_cache(a);
            return;
        case PR_SIGN_IN: {
            if (a->offline || !a->ff) return;
            // Check before stopping playback or invalidating the current library.
            // Recheck on every attempt so an install can be used without a restart.
            char profile[PATH_MAX];
            if (!firefox_profile(a->ff, profile)) {
                const char *override = getenv("PEAR_FIREFOX");
                c->sign_in_after_install = (!override || !*override) &&
                                           (gecko_busy(a) || gecko_install(a));
                open_menu(a, GECKO_PANEL);
                return;
            }
            if (!a->snapshots) {
                const char *region = c->playback_region;
                snapshots_open(a, profile, *region ? region : a->market);
            }
            player_action(a, LOGIN, 0);
            return;
        }
        case PR_PLAYLIST_ART:
            p->plain_playlists = !p->plain_playlists;
            break;
        case PR_ATMOS:
            p->no_atmos = !p->no_atmos;
            firefox_spatial(a->ff, !p->no_atmos);
            COPY(a->status, p->no_atmos ? "Dolby Atmos songs play in stereo from the next song"
                                        : "Dolby Atmos songs play as Apple's headphone mix from the next song");
            break;
        case PR_AUTOPLAY:
            p->autoplay = !p->autoplay;
            if (!p->autoplay) forget_autoplay(a);
            break;
        case PR_MEDIA_KEYS:
            p->share_media_keys = !p->share_media_keys;
            break;
        case PR_AUTO_LYRICS:
            p->no_auto_lyrics = !p->no_auto_lyrics;
            if (!p->no_auto_lyrics && a->have_song && !lyrics_count(a)) lyrics_lookup(a, fetch);
            break;
        case PR_LEGACY:
            p->legacy = !p->legacy;
            COPY(a->status, p->legacy == a->legacy ? "" : "Restart Pear to switch the renderer.");
            break;
        case PR_VOLUME_CURVE:
            p->natural_volume = !p->natural_volume;
            player_action(a, VOLUME, a->volume);
            break;
        case PR_VOLUME_STEP:
        case PR_VOLUME_STEP + 1:
        case PR_VOLUME_STEP + 2:
            p->volume_step = (int[]){2, 5, 10}[id - PR_VOLUME_STEP];
            break;
        case PR_ZOOM:
            open_menu(a, PREF_SCALE);
            return;
        case PR_COLORS:
            theme_choice(a, -2);
            return;
        case PR_HISTORY:
            p->no_history = !p->no_history;
            break;
        case PR_REMEMBER:
            p->remember = !p->remember;
            break;
        case PR_RPC:
            a->presence = !a->presence;
            discord_update(a);
            break;
        case PR_EARLY:
            c->early_player = !c->early_player;
            firefox_idle_policy(a->ff, c->early_player);
            if (c->early_player && !a->have_song && !a->offline && !a->guest) firefox_prepare(a->ff);
            break;
        case PR_WAV:
            command(a, CMD_STUDIO);
            open_menu(a, STUDIO_WAVE);
            return;
        case PR_BYPASS:
            command(a, CMD_STUDIO);
            c->draft_impulse[0] = 0;
            studio_apply(a);
            return;
        case PR_FACTORY:
        case PR_DESKTOP: {
            json_t *style = json_object();
            if (id == PR_FACTORY) p->reduce_motion = false;
            if (id == PR_FACTORY || style_restore(style))
                apply(a, style);
            else
                COPY(a->status, "No saved C# appearance was found.");
            json_decref(style);
            return;
        }
        case PR_APPLY:
            apply(a, json_object_get(json_array_get(p->profiles, p->selected), "style"));
            return;
        case PR_UPDATE: {
            json_t *style = json_object();
            snapshot(a, style);
            json_object_set_new(json_array_get(p->profiles, p->selected), "style", style);
            break;
        }
        case PR_CONFIRM_REMOVE:
            json_array_remove(p->profiles, p->selected);
            break;
        default:
            return;
        }
    c->changed = true;
}
bool preferences_key(struct app *a, xkb_keysym_t key, unsigned mods, const char *input) {
    struct preferences *p = &a->controls->view;
    if (p->filtering) {
        if (key == XKB_KEY_Escape || key == XKB_KEY_Return)
            p->filtering = false;
        else if (key == XKB_KEY_BackSpace && *p->filter) {
            size_t n = strlen(p->filter);
            while (n && ((unsigned char)p->filter[--n] & 192) == 128) {
            }
            p->filter[n] = 0;
        } else if (!(mods & 13) && input && (unsigned char)*input >= 32 &&
                   strlen(input) + strlen(p->filter) < sizeof p->filter)
            strcat(p->filter, input);
        a->dirty = true;
        return true;
    }
    if (mods) return false;
    switch (key) {
    case XKB_KEY_Home:
        preferences_scroll(a, -p->maximum);
        break;
    case XKB_KEY_End:
        preferences_scroll(a, p->maximum);
        break;
    case XKB_KEY_Up:
    case XKB_KEY_Down:
        preferences_scroll(a, key == XKB_KEY_Up ? -48 : 48);
        break;
    case XKB_KEY_Page_Up:
    case XKB_KEY_Page_Down:
        preferences_scroll(a, key == XKB_KEY_Page_Up ? -400 : 400);
        break;
    case XKB_KEY_Escape:
        if (a->controls->nav)
            command(a, CMD_BACKPAGE);
        else
            navigate(a, DISCOVER);
        break;
    default:
        return false;
    }
    return true;
}
