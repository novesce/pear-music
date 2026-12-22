// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"
#include "songinfo.h"
#include "airplay2.h"
#include "cast.h"
#include "cast_wire.h"
#include "cider.h"
#include "deeplink.h"
#include "desktop.h"
#include "a11y.h"
#include "popover.h"
#include "discord.h"
#include "remote.h"
#include "rpc.h"
#include "scrobble.h"
#include "studio.h"
#include "sing.h"
#include "gecko.h"
#include "library.h"
#include "room.h"
#include "fm.h"
#include "community.h"
#include "lyrics.h"
#include "firefox.h"
#include "tray.h"
#include "updater.h"
#include <fontconfig/fontconfig.h>
#include <fribidi.h>
#include <hb.h>
#include <stdio.h>
#include <string.h>

static const char *const presets[] = {"Flat", "Warm", "Clarity", "Deep bass", "Vocal"};
static const int8_t gains[][10] = {{0},
                                   {3, 3, 2, 1, 0, 0, 0, 0, -1, -1},
                                   {0, 0, -1, -2, 0, 1, 2, 2, 1, 0},
                                   {6, 5, 3, 0, -1, 0, 1, 0, 0, 0},
                                   {-3, -2, -1, 0, 2, 3, 3, 1, 0, -1}};
static const char *toggle(bool on) { return on ? "On" : "Off"; }
static const char *const frequency[] = {"31 Hz", "63 Hz", "125 Hz", "250 Hz", "500 Hz",
                                        "1 kHz", "2 kHz", "4 kHz",  "8 kHz",  "16 kHz"};

static bool *mix_switch(struct mix_options *m, int index) {
    bool *field[] = {&m->enabled, &m->apple,     &m->adaptive, &m->energy, &m->skips,
                     &m->albums,  &m->playlists, &m->live,     &m->dj};
    return field[index];
}
static void mix_settings(struct app *a, enum sheet page) {
    struct controls *c = a->controls;
    struct mix_options *m = &c->draft;
    const char *labels[] = {"Auto Mix",     "Apple Music crossfade", "Beat detection",
                            "Energy boost", "Mix on skip",           "Within an album",
                            "Playlists",    "Live albums",           "DJ mixes"};
    char value[48];
    if (page == MIX_EXCLUSIONS) {
        COPY(c->title, "When to mix");
        COPY(c->hint, "Choose which transitions can overlap.");
        for (int i = 4; i <= 8; i++)
            option(a, ICON_MUSIC, labels[i], toggle(*mix_switch(m, i)), MIX_TOGGLE, i);
        button(a, ICON_LEFT, "Back to Auto Mix", OPEN, AUTO_MIX);
    } else if (page == AUTO_MIX) {
        COPY(c->title, "Auto Mix");
        COPY(c->hint, "Apple Music uses the available ending, up to 10 seconds.");
        option(a, ICON_CHECK, "Apply settings", "Next transition", MIX_SAVE, 0);
        for (int i = 0; i < 4; i++)
            option(a, ICON_SOUND, labels[i], toggle(*mix_switch(m, i)), MIX_TOGGLE, i);
        snprintf(value, sizeof value, "%d s", m->seconds);
        option(a, ICON_TIMER, "Transition length", value, OPEN, MIX_DURATION_PANEL);
        snprintf(value, sizeof value, "%d%%", m->tempo);
        option(a, ICON_MUSIC, "Tempo sensitivity", value, OPEN, MIX_TEMPO);
        snprintf(value, sizeof value, "%d%%", m->loudness);
        option(a, ICON_SOUND, "Loudness matching", value, OPEN, MIX_LEVEL);
        button(a, ICON_LIST, "When to mix", OPEN, MIX_EXCLUSIONS);
        button(a, ICON_OPEN, "Import Cider Auto Mix settings", OPEN, MIX_IMPORT);
        button(a, ICON_RELOAD, "Reset settings", MIX_RESET, 0);
        button(a, ICON_PLAY, "Preview selected local pair", RUN_MIX, 0);
        button(a, ICON_OPEN, "Choose local tracks", GO, FILES);
    } else {
        bool seconds = page == MIX_DURATION_PANEL;
        COPY(c->title, seconds             ? "Transition length"
                       : page == MIX_TEMPO ? "Tempo sensitivity"
                                           : "Loudness matching");
        int selected = seconds ? m->seconds : page == MIX_TEMPO ? m->tempo : m->loudness;
        for (int i = seconds ? 1 : 0; i <= 10; i++) {
            int amount = seconds ? i : i * 10;
            snprintf(value, sizeof value, seconds ? "%d seconds" : "%d%%", amount);
            option(a, ICON_SOUND, value, amount == selected ? "Selected" : "", MIX_SET, amount);
        }
    }
}
void cider_commands(struct app *a, const char *query) {
    const struct cider_view *v = cider_view(a);
    if (!v || !v->ready) return;
    for (int i = 0; i < v->count; i++) {
        if (query && *query && !strcasestr(v->labels[i], query) && !strcasestr(v->name, query)) continue;
        option(a, ICON_COMMAND, v->labels[i], v->name, CIDER_INVOKE, i);
    }
}
// Show the exact clipboard payload in short chunks. Escape controls, backslashes
// and non-ASCII bytes so hidden line breaks and directional overrides are visible.
static void preview(struct app *a) {
    struct controls *c = a->controls;
    COPY(c->title, "Review plugin text");
    COPY(c->hint, "Escaped bytes are shown as backslash and hex digits.");
    const unsigned char *data = (const unsigned char *)c->copy_review;
    char line[25];
    int n = 0;
    button(a, ICON_CLOSE, "Discard", CIDER_DISCARD, 0);
    for (; *data; data++) {
        if (n > 19) {
            line[n] = 0;
            button(a, ICON_MUSIC, line, TEXT_ONLY, 0);
            n = 0;
        }
        if (*data < 32 || *data >= 127 || *data == 92)
            n += snprintf(line + n, sizeof line - n, "\\x%02x", *data);
        else
            line[n++] = *data;
        if (c->count + 2 >= (int)LEN(c->items)) {
            button(a, ICON_CLOSE, "Text too long to review safely", TEXT_ONLY, 0);
            return;
        }
    }
    line[n] = 0;
    if (n) button(a, ICON_MUSIC, line, TEXT_ONLY, 0);
    button(a, ICON_CHECK, "Copy original text", CIDER_WRITE, 0);
}
void panel_menu(struct app *a, enum sheet page) {
    struct controls *c = a->controls;
    const struct cider_view *v = cider_view(a);
    char label[80];
    switch (page) {
    case MIX_IMPORT:
        text_entry(a, "Import Auto Mix", "Paste Cider settings JSON with Ctrl+V");
        break;
    case AUTO_MIX:
    case MIX_EXCLUSIONS:
    case MIX_DURATION_PANEL:
    case MIX_TEMPO:
    case MIX_LEVEL:
        mix_settings(a, page);
        break;
    case CAST_PANEL:
        COPY(c->title, "Google Cast");
        COPY(c->hint, *cast_status(a) ? cast_status(a) : "Choose a receiver on your trusted network.");
        if (cast_busy(a)) {
            button(a, ICON_CLOSE, cast_live(a) ? "Stop casting" : "Cancel", CAST_DISCONNECT, 0);
            option(a, ICON_MUSIC, "Synced receiver lyrics", toggle(cast_lyrics_visible(a)),
                   CAST_TOGGLE_LYRICS, 0);
        } else {
            button(a, ICON_RADIO, "Find receivers", CAST_SEARCH, 0);
            button(a, ICON_LINK, "Connect by address", OPEN, CAST_ADDRESS);
            option(a, ICON_MUSIC, "Synced receiver lyrics", toggle(cast_lyrics_visible(a)),
                   CAST_TOGGLE_LYRICS, 0);
            option(a, ICON_GLOBE, "Direct HTTPS/HLS pass-through", toggle(cast_direct_mode(a)),
                   CAST_TOGGLE_DIRECT, 0);
            option(a, ICON_SETTINGS, "Receiver App ID", cast_app_id(a), OPEN, CAST_APP_ID);
            for (int i = 0; i < cast_count(a); i++)
                option(a, ICON_SOUND, cast_name(a, i), cast_address(a, i), CAST_CHOOSE, i);
        }
        if (a->studio) button(a, ICON_CLOSE, "Stop Audio Studio and stream effects", STUDIO_OFF, 0);
        break;
    case CAST_APP_ID:
        text_entry(a, "Cast Receiver App ID",
                   "8-hex App ID (CC1AD845 default, 5D5BBED7 Cider; empty resets)");
        break;
    case AIRPLAY2_PANEL: {
        char info[160];
        COPY(c->title, "AirPlay 2 (Native HAP/PTP)");
        COPY(c->hint, *airplay2_status(a) ? airplay2_status(a)
                                          : "Discover _airplay._tcp speakers with PIN pairing & PTP.");
        if (airplay2_busy(a)) {
            button(a, ICON_CLOSE, airplay2_live(a) ? "Disconnect AirPlay 2" : "Cancel",
                   AP2_DISCONNECT, 0);
            if (airplay2_live(a)) {
                airplay2_status_summary(a, info, sizeof info);
                option(a, ICON_CHART, "Telemetry", info, TEXT_ONLY, 0);
            }
            if (airplay2_pairing(a))
                button(a, ICON_LINK, "Enter 4-digit PIN", OPEN, AIRPLAY2_PIN);
        } else {
            button(a, ICON_RADIO, "Scan AirPlay 2 speakers", AP2_SCAN, 0);
            button(a, ICON_LINK, "Connect by address", OPEN, AIRPLAY2_ADDRESS);
            option(a, ICON_TIMER, "Clock timing mode",
                   airplay2_timing_name(airplay2_timing_pref(a)), AP2_TIMING, 0);
            for (int i = 0; i < airplay2_count(a); i++) {
                const struct ap2_device *d = airplay2_device(a, i);
                if (!d) continue;
                snprintf(info, sizeof info, "%s · %s", d->address,
                         d->paired ? "Paired" : d->requires_pin ? "PIN" : "Open");
                option(a, ICON_SOUND, d->name, info, AP2_CONNECT, i);
                if (!d->paired)
                    option(a, ICON_LINK, "Pair with PIN", d->name, AP2_PAIR, i);
            }
        }
        button(a, ICON_LEFT, "Back to Audio output", OPEN, AUDIO_OUTPUTS);
        break;
    }
    case AIRPLAY2_PIN:
        text_entry(a, "AirPlay 2 Pairing PIN", "Enter the 4-digit code shown on the speaker");
        break;
    case AIRPLAY2_ADDRESS:
        text_entry(a, "AirPlay 2 Speaker Address", "Private IPv4 address, optionally followed by :7000");
        break;
    case CAST_ADDRESS:
        text_entry(a, "Receiver address", "IPv4 address, optionally followed by :8009");
        break;
    case CAST_CONFIRM:
        COPY(c->title, "Start casting?");
        COPY(c->hint, "Trusted LAN only · 320 kbps MP3 over HTTP");
        button(a, ICON_RADIO, c->address, TEXT_ONLY, 0);
        button(a, ICON_MUSIC, "Replaces playback on this receiver", TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Cancel", OPEN, CAST_PANEL);
        button(a, ICON_PLAY, "Cast Pear audio", CAST_CONNECT, 0);
        break;
    case CIDER_COMMANDS:
        button(a, ICON_OPEN, "Import plugin or commands", OPEN, CIDER_PATH);
        if (cider_slot_count(a) > 1) {
            int active = cider_active_slot(a);
            for (int s = 0; s < CIDER_MAX_SLOTS; s++) {
                const struct cider_view *sv = cider_slot_view(a, s);
                if (!sv) continue;
                char sdetail[64];
                snprintf(sdetail, sizeof sdetail, "Slot %d · %s%s", s + 1,
                         sv->running ? "Running" : "Stopped", s == active ? " · Active" : "");
                option(a, ICON_COMMAND, sv->name[0] ? sv->name : sv->id, sdetail, CIDER_SLOT_SELECT, s);
            }
        }
        if (v) {
            COPY(c->hint, v->name);
            option(a, ICON_LINK, v->id, v->version, TEXT_ONLY, 0);
            if (v->running) {
                button(a, ICON_CLOSE, "Stop plugin", CIDER_EXIT, 0);
                if (v->ready) button(a, ICON_OPEN, "Show plugin", CIDER_SHOW, 0);
                if (*v->copy) button(a, ICON_COMMAND, "Review clipboard request", CIDER_PREVIEW, 0);
                cider_commands(a, NULL);
            } else {
                button(a, ICON_SETTINGS, "Review permissions and run", CIDER_PERMISSIONS, 0);
                button(a, ICON_CLOSE, "Unload plugin and clear settings", CIDER_UNLOAD, 0);
            }
        }
        break;
    case CIDER_REVIEW:
        if (!v) break;
        COPY(c->title, "Plugin permissions");
        COPY(c->hint, v->name);
        button(a, ICON_MUSIC, "Shares track details, playback state and lyrics", TEXT_ONLY, 0);
        option(a, ICON_PLAY, "Playback controls", toggle(c->playback_access), CIDER_PLAY, 0);
        option(a, ICON_QUEUE, "Queue access", toggle(c->queue_access), CIDER_QUEUE, 0);
        option(a, ICON_CHART, "Audio Studio spectrum", toggle(c->meter_access), CIDER_VISUAL, 0);
        button(a, ICON_OPEN, "Run in isolated WebKit window", CIDER_RUN, 0);
        break;
    case CIDER_COPY:
        preview(a);
        break;
    case CLOUD_CONFIRM:
        COPY(c->title, "Add to Apple playlist?");
        COPY(c->hint, c->cloud_name);
        button(a, ICON_LEFT, "Cancel", CLOUD_ABORT, 0);
        snprintf(label, sizeof label, "Add %d song%s to this playlist", c->cloud_count,
                 c->cloud_count == 1 ? "" : "s");
        button(a, ICON_PLUS, label, CLOUD_ADD, 0);
        for (int i = 0; i < c->cloud_count; i++)
            button(a, ICON_MUSIC, c->cloud_titles[i], TEXT_ONLY, 0);
        break;
    case GECKO_PANEL: {
        COPY(c->title, "Private Firefox");
        COPY(c->hint, *gecko_status(a) ? gecko_status(a) : "Nightly runs on demand for Apple Music.");
        const char *build = gecko_build(a);
        option(a, ICON_GLOBE, "Installed build", *build ? build : "None", TEXT_ONLY, 0);
        option(a, ICON_TIMER, "Prepare Apple Music on launch", c->early_player ? "On · 2 min idle" : "Off",
               GECKO_EARLY, 0);
        if (gecko_busy(a))
            button(a, ICON_CLOSE, "Cancel update", GECKO_CANCEL, 0);
        else if (!a->offline)
            button(a, ICON_DOWNLOAD, *build ? "Check and update Nightly" : "Install Firefox Nightly",
                   GECKO_INSTALL, 0);
        option(a, ICON_TIMER, "Monthly updates",
               gecko_managed(a) ? "Managed by systemd" : toggle(gecko_monthly(a)),
               gecko_managed(a) ? TEXT_ONLY : GECKO_SCHEDULE, 0);
        break;
    }
    case LAN_CHOOSE: {
        COPY(c->title, "Share on a trusted network");
        COPY(c->hint, "Choose the local address a guest can reach.");
        char addresses[ROOM_LAN_MAX][16];
        int n = room_addresses(addresses);
        for (int i = 0; i < n; i++)
            button(a, ICON_RADIO, addresses[i], LAN_SELECT, 0);
        if (!n) button(a, ICON_CLOSE, "No private IPv4 addresses available", TEXT_ONLY, 0);
        break;
    }
    case LAN_CONFIRM:
        COPY(c->title, "Open a listening room?");
        COPY(c->hint, "Unencrypted HTTP · share only with someone you trust.");
        button(a, ICON_LEFT, "Cancel", OPEN, ROOM_PANEL);
        button(a, ICON_USER, "One guest can see catalog titles and request songs", TEXT_ONLY, 0);
        option(a, ICON_RADIO, "Start room", c->address, LAN_START, 0);
        break;
    case STUDIO_WAVE:
        text_entry(a, "Stereo impulse response", "Absolute path to a stereo WAV, up to 4 seconds");
        break;
    case STUDIO_SPECTRUM:
        COPY(c->title, "Live spectrum");
        COPY(c->hint,
             a->studio ? "31 Hz to 16 kHz · Pear input" : "Apply an effect in Audio Studio first.");
        break;
    case STUDIO_PRESETS:
        COPY(c->title, "Equalizer presets");
        for (size_t i = 0; i < LEN(presets); i++)
            option(a, ICON_SOUND, presets[i],
                   !memcmp(c->draft_bands, gains[i], 10) && !*c->draft_impulse ? "Selected" : "",
                   STUDIO_PRESET, i);
        break;
    case STUDIO:
        COPY(c->title, "Audio studio");
        COPY(c->hint, studio_status(a));
        button(a, ICON_CHECK, "Apply to Pear playback", STUDIO_SAVE, 0);
        option(a, ICON_SOUND, "Headphone scene", toggle(c->scene_draft), STUDIO_SCENE, 0);
        // Sing applies at once, like the microphone beside the lyrics. Both
        // rows are the Preferences switch and slider for vocal reduction.
        option(a, ICON_MIC, "Sing (vocal reduction)", toggle(c->view.cider_vocal_cancel), STUDIO_SING, 0);
        snprintf(label, sizeof label, "%d%%", c->view.cider_vocal_level);
        option(a, ICON_MIC, "Vocal reduction level", label, STUDIO_SING_LEVEL, 0);
        button(a, ICON_SOUND, "Equalizer presets", OPEN, STUDIO_PRESETS);
        option(a, ICON_OPEN, "Stereo WAV effect", *c->draft_impulse ? "Loaded" : "Choose file", OPEN,
               STUDIO_WAVE);
        if (a->studio) button(a, ICON_CHART, "Live spectrum", OPEN, STUDIO_SPECTRUM);
        button(a, ICON_RELOAD, "Reset EQ and WAV effect", STUDIO_RESET, 0);
        button(a, ICON_SETTINGS, "Adjust individual bands", OPEN, STUDIO_BANDS);
        button(a, ICON_MUSIC, "Local player presets", OPEN, LOCAL_EQ);
        if (a->studio) button(a, ICON_CLOSE, "Stop studio and stream effects", STUDIO_OFF, 0);
        break;
    case STUDIO_BANDS:
        COPY(c->title, "Equalizer bands");
        button(a, ICON_LEFT, "Back to Audio Studio", OPEN, STUDIO);
        for (size_t i = 0; i < LEN(frequency); i++) {
            snprintf(label, sizeof label, "%+d dB", c->draft_bands[i]);
            option(a, ICON_SOUND, frequency[i], label, STUDIO_PICK, i);
        }
        break;
    case STUDIO_BAND:
        COPY(c->title, frequency[c->band]);
        for (int n = 9; n >= -9; n--) {
            snprintf(label, sizeof label, "%+d dB", n);
            option(a, ICON_SOUND, label, c->draft_bands[c->band] == n ? "Selected" : "", STUDIO_GAIN, n);
        }
        move_choice(a, 9 - c->draft_bands[c->band]);
        break;
    case DIAGNOSTICS: {
        char buf[220];
        COPY(c->title, "Diagnostics & GPU Info");
        COPY(c->hint, "Runtime status, renderer, audio, shaping libraries, and desktop bridges.");
        option(a, ICON_SETTINGS, "Renderer", a->legacy ? "Legacy CPU" : "Vulkan GPU", TEXT_ONLY, 0);
        option(a, ICON_SETTINGS, "Vulkan GPU", a->gpu_summary[0] ? a->gpu_summary : "Unknown", TEXT_ONLY, 0);
        option(a, ICON_SOUND, "Audio backend",
               a->studio         ? "Audio Studio (PipeWire)"
               : airplay2_live(a) ? "AirPlay 2 (Native HAP/PTP)"
               : cast_live(a)     ? "Google Cast"
                                  : "PipeWire / mpv",
               TEXT_ONLY, 0);
        airplay2_status_summary(a, buf, sizeof buf);
        option(a, ICON_RADIO, "AirPlay 2 (HAP/PTP)", buf, TEXT_ONLY, 0);
        snprintf(buf, sizeof buf, "%s · App %s · Lyrics %s",
                 cast_live(a) ? "Live" : "Idle", cast_app_id(a), toggle(cast_lyrics_visible(a)));
        option(a, ICON_RADIO, "Google Cast", buf, TEXT_ONLY, 0);
        snprintf(buf, sizeof buf, "HarfBuzz %s · Fontconfig %d.%d.%d · FriBidi %s",
                 hb_version_string(), FC_MAJOR, FC_MINOR, FC_REVISION, fribidi_version_info);
        option(a, ICON_LIST, "Text shaping", buf, TEXT_ONLY, 0);
        option(a, ICON_LINK, "System tray", tray_status(a->tray), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Desktop portals", desktop_status(a->desktop), TEXT_ONLY, 0);
        int scheme = desktop_color_scheme(a->desktop);
        option(a, ICON_SETTINGS, "OS color scheme",
               scheme == 1 ? "Prefer dark" : scheme == 2 ? "Prefer light" : "No preference", TEXT_ONLY, 0);
        uint32_t sys_acc = 0;
        if (desktop_accent_color(a->desktop, &sys_acc))
            snprintf(buf, sizeof buf, "#%02X%02X%02X (%s)", (sys_acc >> 16) & 255u,
                     (sys_acc >> 8) & 255u, sys_acc & 255u,
                     c->view.follow_system_accent ? "following" : "available");
        else
            COPY(buf, "Not reported by portal");
        option(a, ICON_SETTINGS, "OS accent color", buf, TEXT_ONLY, 0);
        option(a, ICON_SETTINGS, "Tray mini popover",
               popover_available(a->popover) ? "Wayland layer-shell ready" : "Mini-player fallback",
               TEXT_ONLY, 0);
        option(a, ICON_SETTINGS, "Accessibility (AT-SPI2)", a11y_status(a->a11y), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Local RPC (127.0.0.1:10767)", rpc_status(a->rpc), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Discord RPC", discord_status(a), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Proxy", c->view.proxy_url[0] ? c->view.proxy_url : "None (direct)", TEXT_ONLY, 0);
        option(a, ICON_DOWNLOAD, "App updates", updater_status(a), TEXT_ONLY, 0);
        option(a, ICON_TIMER, "Update channel",
               c->view.update_channel ? "Nightly (GitHub Releases)" : "Stable (GitHub Releases)",
               UPDATER_CHANNEL, 0);
        if (updater_busy(a))
            button(a, ICON_CLOSE, "Cancel update check", UPDATER_CANCEL, 0);
        else {
            button(a, ICON_DOWNLOAD, "Check for updates", UPDATER_CHECK, 0);
            if (updater_available(a))
                option(a, ICON_DOWNLOAD, "Download & verify update", updater_latest_version(a),
                       UPDATER_DOWNLOAD, 0);
        }
        button(a, ICON_LEFT, "Back to Preferences", GO, PREFS_PAGE);
        break;
    }
    case RPC_TOKEN_EDIT:
        text_entry(a, "Change API token", "Paste a new token or leave blank to generate one");
        break;
    case PROXY_URL_EDIT:
        text_entry(a, "Proxy URL", "http://, https://, socks5:// or socks5h:// (empty for direct)");
        break;
    case DISCORD_CID_EDIT:
        text_entry(a, "Discord Client ID", "Numeric Discord Application ID (empty for Pear default)");
        break;
    case CLOUD_RENAME_LIST:
        text_entry(a, "Rename Apple playlist", "New private playlist name");
        break;
    case ROOM_RELAY_EDIT:
        text_entry(a, "Listening room relay URL",
                   "Optional https:// or wss:// self-hosted relay (empty for local/LAN only)");
        COPY(c->input, room_relay_url(a));
        break;
    case FM_PANEL: {
        COPY(c->title, "Community FM & Radio");
        int listeners = fm_active_listener_count(a);
        const struct fm_station *active = a->fm ? fm_active_station(a->fm) : NULL;
        snprintf(c->hint, sizeof c->hint, "%d active listener%s%s%s", listeners,
                 listeners == 1 ? "" : "s", active ? " · Tuned: " : "",
                 active ? active->name : "");
        button(a, ICON_PLUS, "Add custom FM station", OPEN, FM_ADD_STATION);
        if (active) {
            option(a, ICON_RADIO,
                   fm_is_broadcasting(a->fm) ? "Stop FM broadcast presence"
                                             : "Broadcast live FM presence",
                   active->name, FM_BROADCAST, 0);
        }
        int n = a->fm ? fm_station_count(a->fm) : 0;
        for (int i = 0; i < n; i++) {
            const struct fm_station *st = fm_station_at(a->fm, i);
            if (!st) continue;
            char sub[96];
            snprintf(sub, sizeof sub, "%s · %s%s", st->genre[0] ? st->genre : "Radio",
                     fm_stream_kind_name(st->kind),
                     active && !strcmp(active->id, st->id) ? " · Active" : "");
            option(a, ICON_RADIO, st->name, sub, FM_TUNE, i);
        }
        button(a, ICON_RADIO, "Open Radio tab", GO, RADIO);
        break;
    }
    case FM_ADD_STATION:
        text_entry(a, "Add FM station",
                   "Paste station JSON manifest or Name|https://stream-url");
        break;
    case COMMUNITY_PANEL: {
        COPY(c->title, "Community Catalog & Widget");
        COPY(c->hint, "Verified starter themes/plugins & self-hosted Discord/OBS widgets.");
        button(a, ICON_LINK, "Copy Discord/OBS widget JSON", WIDGET_COPY_JSON, 0);
        button(a, ICON_LINK, "Copy OBS now-playing SVG badge", WIDGET_COPY_SVG, 0);
        struct community_item items[16];
        int n = community_starter_catalog(items, 16);
        for (int i = 0; i < n; i++) {
            char detail[96];
            snprintf(detail, sizeof detail, "%s · v%s · %s",
                     community_kind_name(items[i].kind), items[i].version, items[i].author);
            option(a, items[i].kind == COMMUNITY_THEME ? ICON_SETTINGS : ICON_LINK, items[i].name,
                   detail, COMMUNITY_PICK, i);
        }
        break;
    }
    case COMMUNITY_CONFIRM: {
        COPY(c->title, "Install verified package?");
        struct community_item items[16];
        int n = community_starter_catalog(items, 16);
        const struct community_item *found = NULL;
        for (int i = 0; i < n; i++)
            if (!strcmp(items[i].id, c->community_install_id)) found = &items[i];
        if (!found) {
            button(a, ICON_LEFT, "Back to catalog", OPEN, COMMUNITY_PANEL);
            break;
        }
        COPY(c->hint, found->description);
        option(a, ICON_LIST, "Package", found->name, TEXT_ONLY, 0);
        option(a, ICON_USER, "Author & license", found->license, TEXT_ONLY, 0);
        char fp[32];
        snprintf(fp, sizeof fp, "%.16s…", found->sha256);
        option(a, ICON_CHECK, "SHA-256", fp, TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Cancel", OPEN, COMMUNITY_PANEL);
        button(a, ICON_DOWNLOAD, "Verify SHA-256 and install", COMMUNITY_INSTALL, 0);
        break;
    }
    case LYRIC_PUBLISH_CONFIRM:
        COPY(c->title, "Publish lyrics to LRCLIB?");
        COPY(c->hint, "Solves LRCLIB proof-of-work and submits track metadata & lyrics publicly.");
        button(a, ICON_LEFT, "Cancel", OPEN, LYRIC_MENU);
        button(a, ICON_GLOBE, "Confirm and publish to LRCLIB", LYRIC_PUBLISH, 0);
        break;
    case REMOTE_PANEL:
    case REMOTE_ADDRESS:
        remote_menu(a, page);
        break;
    default:
        break;
    }
}
void sing_apply(struct app *a) {
    if (studio_sing(a)) return;
    a->controls->view.cider_vocal_cancel = false;
    if (a->guest) COPY(a->status, "Vocal reduction needs an audio session.");
}
void sing_toggle(struct app *a) {
    preferences_action(a, PR_CO_VOCAL_CANCEL);
}
bool sing_nudge(struct app *a, int step) {
    struct controls *c = a->controls;
    if (c->sheet != STUDIO || c->cursor < 0 || c->cursor >= c->count ||
        c->items[c->cursor].op != STUDIO_SING_LEVEL) return false;
    int n = c->view.cider_vocal_level + step;
    c->view.cider_vocal_level = n < 0 ? 0 : n > 100 ? 100 : n;
    c->changed = true;
    return true;
}
static void after_edit(struct app *a, enum sheet sheet, int index) {
    int top = a->controls->top;
    open_menu(a, sheet);
    a->controls->top = top;
    move_choice(a, index);
}
void panel_choose(struct app *a, const struct choice *choice, enum sheet origin, int index) {
    struct controls *c = a->controls;
    int x = choice->argument;
    const struct cider_view *v = cider_view(a);
    switch (choice->op) {
    case MIX_TOGGLE: {
        bool *field = mix_switch(&c->draft, x);
        *field = !*field;
        after_edit(a, origin, index);
        break;
    }
    case MIX_SET:
        if (origin == MIX_DURATION_PANEL)
            c->draft.seconds = x;
        else if (origin == MIX_TEMPO)
            c->draft.tempo = x;
        else
            c->draft.loudness = x;
        open_menu(a, AUTO_MIX);
        break;
    case MIX_SAVE:
        local_apply_mix(a, c->draft);
        c->changed = true;
        COPY(a->status, c->draft.enabled ? "Auto Mix enabled for new tracks" : "Auto Mix off");
        studio_sync(a);
        break;
    case MIX_RESET:
        c->draft = MIX_DEFAULTS;
        open_menu(a, AUTO_MIX);
        break;
    case CAST_SEARCH:
        cast_scan(a);
        open_menu(a, CAST_PANEL);
        break;
    case CAST_CHOOSE:
        if (x < cast_count(a) && !strcmp(choice->detail, cast_address(a, x))) {
            COPY(c->address, choice->detail);
            open_menu(a, CAST_CONFIRM);
        } else
            open_menu(a, CAST_PANEL);
        break;
    case CAST_CONNECT:
        if (a->studio) {
            COPY(a->status, "Stop Audio Studio before casting");
            break;
        }
        cast_start(a, c->address);
        open_menu(a, CAST_PANEL);
        break;
    case CAST_DISCONNECT:
        cast_stop(a);
        open_menu(a, CAST_PANEL);
        break;
    case CAST_TOGGLE_LYRICS:
        cast_set_lyrics_visible(a, !cast_lyrics_visible(a));
        open_menu(a, CAST_PANEL);
        break;
    case CAST_TOGGLE_DIRECT:
        cast_set_direct_mode(a, !cast_direct_mode(a));
        open_menu(a, CAST_PANEL);
        break;
    case AP2_SCAN:
        airplay2_scan(a);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_CONNECT:
        if (a->studio) {
            COPY(a->status, "Stop Audio Studio before connecting AirPlay 2");
            break;
        }
        airplay2_connect(a, x, airplay2_timing_pref(a));
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_PAIR:
        airplay2_pair_begin(a, x);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_DISCONNECT:
        if (airplay2_pairing(a))
            airplay2_pair_abort(a);
        else
            airplay2_disconnect(a);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_TIMING: {
        enum ap2_timing_mode next = (enum ap2_timing_mode)((airplay2_timing_pref(a) + 1) % 4);
        airplay2_set_timing_pref(a, next);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    }
    case CIDER_PERMISSIONS:
        c->playback_access = c->queue_access = c->meter_access = false;
        open_menu(a, CIDER_REVIEW);
        break;
    case CIDER_PLAY:
    case CIDER_QUEUE:
    case CIDER_VISUAL:
        if (choice->op == CIDER_PLAY)
            c->playback_access = !c->playback_access;
        else if (choice->op == CIDER_QUEUE)
            c->queue_access = !c->queue_access;
        else
            c->meter_access = !c->meter_access;
        after_edit(a, origin, index);
        break;
    case CIDER_RUN:
        if (cider_start_granted(a, c->playback_access, c->queue_access, c->meter_access))
            open_menu(a, CIDER_COMMANDS);
        c->playback_access = c->queue_access = c->meter_access = false;
        break;
    case CIDER_EXIT:
        cider_stop(a);
        open_menu(a, CIDER_COMMANDS);
        break;
    case CIDER_SHOW:
        cider_show(a);
        break;
    case CIDER_INVOKE:
        if (v && v->ready && x < v->count) cider_run(a, x);
        break;
    case CIDER_UNLOAD:
        cider_forget(a);
        open_menu(a, CIDER_COMMANDS);
        break;
    case CIDER_PREVIEW:
        if (v && *v->copy) {
            COPY(c->copy_review, v->copy);
            open_menu(a, CIDER_COPY);
        }
        break;
    case CIDER_WRITE:
        if (v && !strcmp(v->copy, c->copy_review))
            COPY(a->status, clipboard_copy(a, c->copy_review) ? "Text copied" : "Clipboard unavailable");
        else
            COPY(a->status, "Plugin text changed. Review the request again.");
        // fall through
    case CIDER_DISCARD:
        if (v && !strcmp(v->copy, c->copy_review)) cider_clear_copy(a);
        memset(c->copy_review, 0, sizeof c->copy_review);
        break;
    case GECKO_INSTALL:
        gecko_install(a);
        open_menu(a, GECKO_PANEL);
        break;
    case GECKO_CANCEL:
        gecko_cancel(a);
        open_menu(a, GECKO_PANEL);
        break;
    case GECKO_SCHEDULE:
        gecko_schedule(a, !gecko_monthly(a));
        open_menu(a, GECKO_PANEL);
        break;
    case GECKO_EARLY:
        c->early_player = !c->early_player;
        c->changed = true;
        firefox_idle_policy(a->ff, c->early_player);
        if (c->early_player && !a->have_song && !a->offline && !a->guest) firefox_prepare(a->ff);
        open_menu(a, GECKO_PANEL);
        break;
    case LAN_SELECT:
        COPY(c->address, choice->title);
        open_menu(a, LAN_CONFIRM);
        break;
    case LAN_START:
        if (room_start_lan(a, c->address))
            open_menu(a, ROOM_PANEL);
        else
            COPY(a->status, "Listening room could not bind to this address");
        break;
    case CLOUD_BEGIN: {
        if (!a->ff || a->offline || a->getting_library) {
            COPY(a->status, "Wait for Apple Music to connect");
            break;
        }
        int count = x ? a->tabs[QUEUE].n : 1;
        c->cloud_count = 0;
        if (!count || count > 100) {
            COPY(a->status, "Choose 1 to 100 Apple Music songs");
            break;
        }
        for (int i = 0; i < count; i++) {
            const struct song *song = x ? &a->tabs[QUEUE].songs[i] : &c->target;
            if (!song_id(song->id) || song->video || song->path) {
                COPY(a->status, "Only Apple Music catalog songs can be added");
                return;
            }
            COPY(c->cloud_songs[i], song->id);
            COPY(c->cloud_titles[i], song->name);
        }
        c->cloud_count = count;
        catalog_open(a, "editable", "Choose an Apple playlist");
        break;
    }
    case CLOUD_ABORT:
        c->cloud_count = 0;
        break;
    case CLOUD_ADD: {
        if (!c->cloud_count || !a->ff || !catalog_editable(a, c->row) ||
            strcmp(c->cloud_id, a->tabs[LIBRARY].songs[c->row].collection)) {
            COPY(a->status, "Playlist changed. Choose the playlist again.");
            break;
        }
        json_t *songs = json_array();
        for (int i = 0; i < c->cloud_count; i++)
            if (json_array_append_new(songs, json_string(c->cloud_songs[i]))) break;
        bool ok = json_array_size(songs) == (size_t)c->cloud_count &&
                  firefox_playlist_add(a->ff, c->cloud_id, songs);
        json_decref(songs);
        c->cloud_count = 0;
        COPY(a->status, ok ? "Adding songs to Apple playlist…" : "Could not start playlist update.");
        break;
    }
    case STUDIO_PRESET:
        c->draft_impulse[0] = 0;
        memcpy(c->draft_bands, gains[x], sizeof c->draft_bands);
        open_menu(a, STUDIO);
        break;
    case STUDIO_SCENE:
        c->scene_draft = !c->scene_draft;
        after_edit(a, origin, index);
        break;
    case STUDIO_SING:
        sing_toggle(a);
        after_edit(a, origin, index);
        break;
    case STUDIO_SING_LEVEL:
        // The slider sets it; Left and Right step it from the keyboard.
        after_edit(a, origin, index);
        break;
    case STUDIO_PICK:
        c->band = x;
        open_menu(a, STUDIO_BAND);
        break;
    case STUDIO_GAIN:
        c->draft_impulse[0] = 0;
        c->draft_bands[c->band] = x;
        open_menu(a, STUDIO);
        break;
    case STUDIO_RESET:
        c->draft_impulse[0] = 0;
        memset(c->draft_bands, 0, sizeof c->draft_bands);
        open_menu(a, STUDIO);
        break;
    case STUDIO_SAVE:
        studio_apply(a);
        break;
    case STUDIO_OFF:
        c->impulse[0] = c->draft_impulse[0] = 0;
        c->scene = c->scene_draft = c->view.cider_vocal_cancel = false;
        memset(c->bands, 0, sizeof c->bands);
        memset(c->draft_bands, 0, sizeof c->draft_bands);
        a->local.automix.apple = false;
        c->changed = true;
        studio_close(a);
        open_menu(a, origin);
        break;
    case COPY_APPLE_LINK: {
        char url[128];
        extern bool deeplink_format_apple_url(const struct app *, const char *, bool, char *, size_t);
        if (deeplink_format_apple_url(a, c->target.id, c->target.video, url, sizeof url))
            COPY(a->status, clipboard_copy(a, url) ? "Copied Apple Music link" : "Clipboard unavailable");
        else
            COPY(a->status, "No Apple Music link for this track");
        break;
    }
    case CLOUD_RENAME:
        open_menu(a, CLOUD_RENAME_LIST);
        break;
    case CLOUD_REMOVE_TRACK:
    case CLOUD_MOVE_UP:
    case CLOUD_MOVE_DOWN: {
        char pid[130] = {0};
        if (a->page == LIBRARY && !strncmp(a->library_route, "playlists/p.", 12)) {
            const char *p = a->library_route + 10;
            const char *slash = strchr(p, '/');
            size_t len = slash ? (size_t)(slash - p) : strlen(p);
            if (len > 2 && len < sizeof pid) {
                memcpy(pid, p, len);
                pid[len] = 0;
            }
        }
        struct list *l = &a->tabs[LIBRARY];
        if (!pid[0] || c->row < 0 || c->row >= l->n) {
            COPY(a->status, "Open an editable Apple playlist first");
            break;
        }
        if (choice->op == CLOUD_REMOVE_TRACK) {
            const char *tid = l->songs[c->row].id;
            if (firefox_playlist_remove(a->ff, pid, tid)) {
                memmove(&l->songs[c->row], &l->songs[c->row + 1],
                        (size_t)(l->n - c->row - 1) * sizeof l->songs[0]);
                l->n--;
                if (l->selected >= l->n && l->n > 0) l->selected = l->n - 1;
                COPY(a->status, "Removing track from Apple playlist…");
            } else {
                COPY(a->status, "Sign in to Apple Music to remove tracks");
            }
        } else {
            int other = choice->op == CLOUD_MOVE_UP ? c->row - 1 : c->row + 1;
            if (other < 0 || other >= l->n) break;
            struct song tmp = l->songs[c->row];
            l->songs[c->row] = l->songs[other];
            l->songs[other] = tmp;
            l->selected = other;
            json_t *ids = json_array();
            bool ok = ids != NULL;
            for (int i = 0; ok && i < l->n && i < 100; i++)
                if (!l->songs[i].id[0] || json_array_append_new(ids, json_string(l->songs[i].id))) ok = false;
            if (ok && firefox_playlist_reorder(a->ff, pid, ids))
                COPY(a->status, "Updating Apple playlist order…");
            else
                COPY(a->status, "Unable to reorder Apple playlist tracks");
            json_decref(ids);
        }
        a->dirty = true;
        break;
    }
    case SUGGEST_LESS:
        if (!song_id(c->target.id) || c->target.video || c->target.path)
            COPY(a->status, "Choose an Apple Music song to rate");
        else if (a->offline || !a->ff)
            COPY(a->status, "Connect to Apple Music to rate songs");
        else if (firefox_rate(a->ff, c->target.id, -1)) {
            a->favorite_target = c->target;
            COPY(a->status, "Marking Suggest Less on Apple Music…");
        } else
            COPY(a->status, "Sign in or wait for the previous rating to finish");
        break;
    case CLEAR_RATING:
        if (!song_id(c->target.id) || c->target.video || c->target.path)
            COPY(a->status, "Choose an Apple Music song to clear rating");
        else if (a->offline || !a->ff)
            COPY(a->status, "Connect to Apple Music to clear ratings");
        else if (firefox_rate(a->ff, c->target.id, 0)) {
            a->favorite_target = c->target;
            COPY(a->status, "Clearing Apple Music rating…");
        } else
            COPY(a->status, "Sign in or wait for the previous rating to finish");
        break;
    case ADD_APPLE_LIB:
        COPY(a->status, firefox_save(a->ff, c->target.id, c->target.video)
                            ? "Adding to Apple Library…"
                            : "Sign in to Apple Music to add to library");
        break;
    case CREATE_STATION:
        if (x) {
            const struct songinfo *s = songinfo_cached(c->target.id);
            if (s) player_station(a, s->artist_id, *s->artist_name ? s->artist_name : s->artist);
        } else if (!c->target.video && !c->target.path && !*c->target.collection)
            player_station(a, c->target.id, c->target.name);
        break;
    case SC_OAUTH_LOGIN:
        if (scrobble_oauth_start(a, x))
            COPY(a->status, scrobble_oauth_status(a));
        else
            COPY(a->status, "Browser OAuth unavailable for this service");
        open_menu(a, origin);
        break;
    case CIDER_SLOT_SELECT:
        cider_select_slot(a, x);
        open_menu(a, CIDER_COMMANDS);
        break;
    case UPDATER_CHECK:
        updater_check(a, c->view.update_channel ? UPDATER_NIGHTLY : UPDATER_STABLE);
        open_menu(a, DIAGNOSTICS);
        break;
    case UPDATER_DOWNLOAD:
        updater_download(a);
        open_menu(a, DIAGNOSTICS);
        break;
    case UPDATER_CHANNEL:
        c->view.update_channel = c->view.update_channel ? 0 : 1;
        c->changed = true;
        open_menu(a, DIAGNOSTICS);
        break;
    case UPDATER_CANCEL:
        updater_cancel(a);
        open_menu(a, DIAGNOSTICS);
        break;
    case FM_TUNE: {
        const struct fm_station *st = a->fm ? fm_station_at(a->fm, x) : NULL;
        if (st && fm_tune(a, st->id)) open_menu(a, FM_PANEL);
        break;
    }
    case FM_BROADCAST: {
        const struct fm_station *st = a->fm ? fm_active_station(a->fm) : NULL;
        if (st) {
            bool on = !fm_is_broadcasting(a->fm);
            fm_station_set_broadcast(a->fm, st->id, on);
            fm_update_presence(a);
            COPY(a->status, on ? "FM broadcast presence active" : "FM broadcast presence stopped");
        }
        open_menu(a, FM_PANEL);
        break;
    }
    case ROOM_MINT_INVITE: {
        struct room_settings st;
        room_get_settings(a, &st);
        if (st.max_listeners < 4) {
            st.max_listeners = 8;
            room_set_settings(a, &st);
        }
        char tok[65], uri[512];
        if (room_mint_token(a, 3600, 4, tok) && room_format_invite(a, false, tok, uri, sizeof uri))
            COPY(a->status, clipboard_copy(a, uri) ? "Copied pear://room invite link"
                                                   : "Guest invite minted (clipboard unavailable)");
        else
            COPY(a->status, "Could not mint guest invite token");
        open_menu(a, ROOM_PANEL);
        break;
    }
    case ROOM_KICK_PEER: {
        const struct room_peer *p = room_peer_at(a, x);
        if (p && room_kick(a, p->peer_id)) COPY(a->status, "Removed participant from room");
        open_menu(a, ROOM_PANEL);
        break;
    }
    case ROOM_BAN_PEER: {
        const struct room_peer *p = room_peer_at(a, x);
        if (p && room_ban(a, p->peer_id)) COPY(a->status, "Banned participant from room");
        open_menu(a, ROOM_PANEL);
        break;
    }
    case COMMUNITY_PICK: {
        struct community_item items[16];
        int n = community_starter_catalog(items, 16);
        if (x >= 0 && x < n) {
            COPY(c->community_install_id, items[x].id);
            open_menu(a, COMMUNITY_CONFIRM);
        }
        break;
    }
    case COMMUNITY_INSTALL: {
        char path[PATH_MAX], err[160] = {0};
        if (community_install_bundled(a, c->community_install_id, true, path, sizeof path, err,
                                      sizeof err))
            open_menu(a, COMMUNITY_PANEL);
        else
            COPY(a->status, err[0] ? err : "Install failed");
        break;
    }
    case WIDGET_COPY_JSON: {
        char buf[4096];
        if (community_widget_json(a, buf, sizeof buf) > 0)
            COPY(a->status, clipboard_copy(a, buf) ? "Copied Discord/OBS widget JSON"
                                                   : "Clipboard unavailable");
        break;
    }
    case WIDGET_COPY_SVG: {
        char buf[4096];
        if (community_widget_svg(a, buf, sizeof buf) > 0)
            COPY(a->status, clipboard_copy(a, buf) ? "Copied OBS now-playing SVG"
                                                   : "Clipboard unavailable");
        break;
    }
    case LYRIC_VAR_SAVE: {
        char vid[33];
        if (lyrics_variation_create(a, "Local override", "und", "override", "local", vid))
            COPY(a->status, "Saved lyric variation to local community store");
        else
            COPY(a->status, "Load or edit lyrics before saving a variation");
        open_menu(a, LYRIC_MENU);
        break;
    }
    case LYRIC_PUBLISH: {
        char err[160] = {0};
        if (!lyrics_lrclib_publish(a, true, err, sizeof err))
            COPY(a->status, err[0] ? err : "LRCLIB publish failed");
        open_menu(a, LYRIC_MENU);
        break;
    }
    case REMOTE_API:
    case REMOTE_TOGGLE:
    case REMOTE_LISTEN:
    case REMOTE_PICK:
    case REMOTE_NEW_CODE:
    case REMOTE_FORGET:
    case REMOTE_COPY:
    case REMOTE_COPY_MCP:
        remote_choose(a, choice, index);
        break;
    }
}

bool cloud_pick(struct app *a, int index) {
    struct controls *c = a->controls;
    if (!c->cloud_count || a->page != LIBRARY || !catalog_editable(a, index)) return false;
    const struct song *list = a->tabs[LIBRARY].songs + index;
    c->row = index;
    COPY(c->cloud_id, list->collection);
    COPY(c->cloud_name, list->name);
    open_menu(a, CLOUD_CONFIRM);
    return true;
}
