// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_FIREFOX_H
#define PEAR_FIREFOX_H
#include <stdbool.h>
#include <sys/types.h>
#include <stdint.h>
#include <jansson.h>
struct ring;
struct firefox;
// Display state belongs to the profile. Only authorized, checked on the
// current document, permits transport or account operations.
enum ff_account { FF_UNKNOWN, FF_CHECKING, FF_SIGNING_IN, FF_SIGNED_IN, FF_SIGNED_OUT };
// MusicKit can be present but still restoring a returning profile. Only a
// continuously visible sign-in prompt is evidence of a signed-out account.
static inline bool ff_guest_confirmed(bool guest, bool fresh, int64_t since, int64_t now) {
    return guest && (fresh || (since > 0 && now - since >= 12000));
}
struct ff_state {
    enum ff_account account;
    bool playing, pending, authorized, ended;
    double position, duration;
    double sampled;         // page performance clock ms the page read position, 0 if unknown
    double sampled_wall_ms; // CLOCK_REALTIME ms NTP midpoint of the MEDIA read, 0 if unknown
    char message[160], favorite_id[24];
    bool favorite_on, favorite_neutral, favorite_artist;
    char radio_title[240], radio_artist[192], radio_id[24], radio_art[768];
    char radio_album[192];
    bool seeded; // A station with a skippable MusicKit queue of songs.
    char motion_url[768], motion_poster[768];
    unsigned favorite_seq, favorite_result;
    int favorite_rating; // -1=suggest less, 0=none, 1=favorite
    int bitrate; // kbps of the AAC stream, when MusicKit reports it
    bool spatial; // the song plays as Apple's headphone mix of its Dolby Atmos master
    double loudness; // LKFS Apple's stream states for the playing song, kept until the next one's; 0 if none
};

// Construction never starts a child. Only sign-in and explicit videos need a visible player.
struct firefox *firefox_new(struct ring *, const char *data_root, const char *market);
// Preparation requires an existing private profile, never queues a track
// and gives way to explicit requests. Disabling it leaves playback alone.
// Profile directory only. No cookie or account contents leave Gecko.
bool firefox_profile(const struct firefox *, char *path);
bool firefox_forget_pages(struct firefox *);
bool firefox_take_login(struct firefox *);
struct playlist_change { char id[130], name[121]; };
bool firefox_take_playlist(struct firefox *, struct playlist_change *);
bool firefox_prepare(struct firefox *);
void firefox_idle_policy(struct firefox *, bool quick);
// Dolby Atmos songs as Apple's headphone mix, from the next song on.
void firefox_spatial(struct firefox *, bool on);
// Extract Apple editorial motion cover URL/poster when enabled (off under reduced motion).
void firefox_motion_covers(struct firefox *, bool on);
// Poll audio.currentTime every 60 ms while lyrics are visible and playing.
void firefox_fast_poll(struct firefox *, bool active);
const char *firefox_region(const struct firefox *);
bool firefox_play(struct firefox *, const char *id, double volume); // Song or ra.<digits>
bool firefox_video(struct firefox *, const char *id, double volume);
bool firefox_collection(struct firefox *, const char *route, unsigned offset,
                        void (*done)(void *, json_t *), void *opaque);
bool firefox_save(struct firefox *, const char *id, bool video);
bool firefox_playlist(struct firefox *, const char *name, json_t *songs);
bool firefox_playlist_add(struct firefox *, const char *playlist_id, json_t *songs);
bool firefox_playlist_rename(struct firefox *, const char *playlist_id, const char *new_name);
bool firefox_playlist_remove(struct firefox *, const char *playlist_id, const char *track_id);
// Borrow both complete arrays of string IDs. Session.js checks the original
// order against Apple before replacing it with the desired permutation.
bool firefox_playlist_reorder(struct firefox *, const char *playlist_id, json_t *original, json_t *desired);
bool firefox_song_details(struct firefox *, const char *id, void (*done)(void *, json_t *), void *opaque);
bool firefox_variants(struct firefox *, const char *id, void (*done)(void *, json_t *), void *opaque);
// Apple's TTML lyrics for a catalog song: {ttml} or NULL. words asks for
// word-by-word timing; otherwise lines.
bool firefox_lyrics(struct firefox *, const char *id, bool words, void (*done)(void *, json_t *), void *opaque);
// Cider-compatible Apple Music editorial hubs: "home", "new", "radio", or "concerts".
bool firefox_editorial(struct firefox *, const char *hub, void (*done)(void *, json_t *), void *opaque);
// Apple Music's part of an album or artist page (Pages.js): kind is "artist"
// or "album". The data is borrowed for the callback; NULL on failure.
bool firefox_page(struct firefox *, const char *kind, const char *id, void (*done)(void *, json_t *),
                  void *opaque);
bool firefox_login(struct firefox *);
void firefox_control(struct firefox *, const char *command, double value);
// Session.js projects a 50-song page with data and optional next fields.
// The result is borrowed for the callback only. NULL indicates failure.
bool firefox_library(struct firefox *, unsigned offset, void (*done)(void *, json_t *page), void *opaque);
bool firefox_artist_favorite(struct firefox *, const char *id, bool on);
bool firefox_favorite(struct firefox *, const char *id, bool on);
// Rate an Apple Music catalog song: 1 = Favorite/Love, -1 = Suggest Less, 0 = Clear rating.
bool firefox_rate(struct firefox *, const char *id, int rating);
bool firefox_check_favorite(struct firefox *, const char *id);
void firefox_event(struct firefox *, uint64_t tag, int res, bool more);
const struct ff_state *firefox_state(struct firefox *);
pid_t firefox_pid(struct firefox *);
void firefox_free(struct firefox *);
#endif
