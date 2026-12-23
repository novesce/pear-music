// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "library_browser.h"
#include "pages.h"
#include "controls.h"
#include "firefox.h"
#include "queue.h"
#include "stream_plan.h"
#include "song_order.h"
#include "studio.h"
#include "download.h"
#include "spicy_lyrics.h"
#include <math.h>
#include <string.h>

static bool playlist(const struct app *a, enum page p) {
    return p == QUEUE ? a->local.mix_playlist
                      : p == PLAYLISTS || (p == LIBRARY && !strncmp(a->library_route, "playlists/", 10));
}
static bool overlap(const struct app *a, const struct song *next, bool automatic) {
    return a->repeat != REPEAT_ONE && next->path && a->current.path &&
           strcmp(next->path, a->current.path) &&
           mix_allows(a->local.automix, automatic, a->local.mix_playlist, a->current.album, next->album);
}
static void cancel_resume(struct app *a) {
    a->resume.id[0] = 0;
    a->resume.seeking = false;
}

static void play_item(struct app *a, enum page p, int i, bool automatic, const struct song *s, const struct list *record) {
    cancel_resume(a);
    a->dirty = true;
    a->auto_advance = false;
    if (s->collection[0]) {
        COPY(a->status, "Open this collection to choose a track.");
        return;
    }
    int row = p == a->page && song_table_shown(a) ? song_table_position(a, i) : i;
    if (i >= 0 && row < 0) return;
    if (!(record ? queue_can_start_record(a, record->n) : queue_can_start(a, p))) {
        COPY(a->status, "Queue full. Remove a song first.");
        return;
    }
    if (!s->path && (a->offline || !a->ff)) {
        COPY(a->status, "Apple Music requires an online session");
        return;
    }
    download_cancel_pending_play(a);
    bool list = playlist(a, p);
    if (s->path) {
        if (!automatic && !a->remote && p == QUEUE && queue_active(a) && overlap(a, s, false) &&
            local_skip(a, i))
            return;
        if (a->studio) pear_transition(a, 0);
        if (a->remote) firefox_control(a->ff, "stop", 0);
        a->remote = false;
        if (!local_play(a, s->path)) {
            a->have_song = false;
            return;
        }
    } else {
        bool ready = a->remote && a->have_song && a->started && (a->playing || automatic) &&
                     !a->pending && firefox_state(a->ff)->authorized;
        bool suggested = p == QUEUE && i >= 0 && a->queued[i] == Q_AUTO;
        int ms = ready ? apple_mix_ms(a, s, automatic, list, suggested) : 0;
        if (!a->remote) local_stop(a);
        pear_transition(a, ms);
        a->remote = true;
        a->loudness = 0;
        bool ok =
            s->video ? firefox_video(a->ff, s->id, player_gain(a, a->volume))
                     : firefox_play(a->ff, s->id, player_gain(a, a->volume));
        if (!ok) {
            if (ms) pear_transition(a, 0);
            a->playing = a->pending = a->have_song = false;
            COPY(a->status, firefox_state(a->ff)->message);
            return;
        }
    }
    forget_autoplay(a);
    a->local.mix_playlist = list;
    if (record) {
        queue_start_record(a, record, i);
    } else if (i < 0) {
        // A single linked track or station leaves the browsed list alone.
        queue_station(a, s);
    } else {
        struct list *l = a->tabs + p;
        queue_start(a, p, i);
        l->selected = i;
        if (!(p == LIBRARY && browser_page(a)) && (row < l->first || row >= l->first + a->visible))
            l->first = row;
    }
    a->started = false;
    a->current = *s;
    a->position = 0;
    a->position_wall_ms = 0;
    a->position_ns = 0;
    a->duration = s->duration;
    a->playing = false;
    a->have_song = a->pending = true;
    COPY(a->status, s->path ? "Opening local audio…" : firefox_state(a->ff)->message);
}
static void play(struct app *a, enum page p, int i, bool automatic) {
    struct list *l = a->tabs + p;
    if (i >= 0 && i < l->n) play_item(a, p, i, automatic, l->songs + i, NULL);
}
void player_continue_autoplay(struct app *a) {
    int i = queue_step(a, 1, true);
    if (i >= 0 && a->queued[i] == Q_AUTO) play(a, QUEUE, i, true);
}
void player_resume(struct app *a, const struct song *song, unsigned seconds) {
    // The linked song is its own source. The browser reports its actual
    // duration asynchronously, often after several pending events.
    if (!song || !song_id(song->id) || song->path || song->video || *song->collection ||
        !a->ff || a->offline || !queue_can_start(a, RADIO)) {
        COPY(a->status, "Cannot open that song. Check the queue and connection.");
        return;
    }
    play_item(a, RADIO, -1, false, song, NULL);
    if (a->have_song && a->remote && seconds && !strcmp(a->current.id, song->id)) {
        COPY(a->resume.id, song->id);
        a->resume.seconds = seconds;
        a->resume.seeking = true;
    }
}

void player_station(struct app *a, const char *seed, const char *name) {
    if (!song_id(seed)) {
        COPY(a->status, "This station needs a catalog song or artist.");
        a->dirty = true;
        return;
    }
    struct song station = {.id = "ra.", .artist = "Apple Music Radio", .name = "Station · "};
    copy_text(station.id + 3, sizeof station.id - 3, seed);
    size_t n = strlen(station.name);
    copy_text(station.name + n, sizeof station.name - n, name && *name ? name : seed);
    play_item(a, RADIO, -1, false, &station, NULL);
}
void player_select_record(struct app *a, const struct list *record, int i) {
    if (record && i >= 0 && i < record->n) play_item(a, DISCOVER, i, false, record->songs + i, record);
}
void player_select_from(struct app *a, enum page p, int i) {
    if ((unsigned)p < PAGES) play(a, p, i, false);
}
void player_select(struct app *a, int i) { player_select_from(a, a->page, i); }
bool player_flac(struct app *a, const struct song *song, int fd) {
    cancel_resume(a);
    forget_autoplay(a);
    struct song snapshot = *song;
    if (a->remote) firefox_control(a->ff, "stop", 0);
    if (a->studio) pear_transition(a, 0);
    a->remote = false;
    if (!local_play_flac(a, fd)) {
        a->have_song = false;
        return false;
    }
    queue_forget_undo(a);
    a->current = snapshot;
    a->duration = snapshot.duration;
    a->started = false;
    a->pending = a->have_song = true;
    a->queue_index = -1;
    return true;
}
void player_stop(struct app *a) {
    forget_autoplay(a);
    queue_forget_undo(a);
    cancel_resume(a);
    download_cancel_pending_play(a);
    if (a->studio) pear_transition(a, 0);
    local_stop(a);
    firefox_control(a->ff, "stop", 0);
    a->remote = a->playing = a->pending = a->have_song = a->auto_advance = false;
    a->started = false;
    a->queue_index = -1;
    a->current = (struct song){0};
    a->position = a->duration = 0;
    a->position_wall_ms = 0;
    a->position_ns = 0;
    a->dirty = true;
    a->status[0] = 0;
}
void player_finish(struct app *a) {
    local_free(a);
    firefox_free(a->ff);
    a->ff = NULL;
}
// Live radio, an Auto Mix overlap and a piped lossless stream cannot seek.
bool player_seekable(const struct app *a) {
    return a->have_song && !a->local.second[0] && !a->local.lossless_pipe &&
           strncmp(a->current.id, "ra.", 3);
}
void player_action(struct app *a, enum action action, double value) {
    a->dirty = true;
    if (queue_control(a, action, value)) return;
    if (action == NEXT || action == PREV || action == SEEK || action == LOGIN) cancel_resume(a);
    if (a->autoplay.waiting && (action == PLAY || action == SEEK || action == NEXT || action == PREV))
        forget_autoplay(a);
    if (action == STOP) {
        player_stop(a);
        return;
    }
    if (action == LOGIN) {
        if (a->offline) return;
        if (a->have_song && a->remote) player_stop(a);
        bool ok = firefox_login(a->ff);
        const struct ff_state *account = firefox_state(a->ff);
        COPY(a->status, ok ? "Opening Apple sign-in…" :
             account && *account->message ? account->message : "Apple Music is busy. Try again shortly.");
        return;
    }
    if (action == PREV && a->position >= 3 && a->duration > 0 && player_seekable(a)) {
        // Reflect the rewind before the player acknowledges it, so two
        // quick presses still go back to the previous song.
        a->position = 0;
        a->position_ns = monotonic_now_ns();
        a->position_wall_ms = sl_now_ms();
        a->seekbar = (struct seekbar){0};
        seekbar_release(&a->seekbar, a->duration, seekbar_now());
        player_action(a, SEEK, 0);
        return;
    }
    if (action == NEXT || action == PREV) {
        int i = queue_step(a, action == NEXT ? 1 : -1, false);
        if (a->remote && a->have_song && a->ff && firefox_state(a->ff)->seeded &&
            (action == PREV || i < 0 || !a->queued[i]))
            firefox_control(a->ff, action == NEXT ? "next" : "previous", 0);
        else
            play(a, QUEUE, i, false);
        return;
    }
    if (action != VOLUME && action != PLAY && action != SEEK) return;
    if (action == VOLUME) {
        value = fmax(0, fmin(value, 1));
        if (a->controls && a->volume != value) {
            if (value > 0) a->controls->resume_volume = value;
            if (a->controls->view.remember) a->controls->changed = true;
        }
        a->volume = value;
    }
    if (!a->have_song) {
        if (action == PLAY) {
            if (a->tabs[QUEUE].n)
                play(a, QUEUE, a->tabs[QUEUE].selected, false);
            else
                player_select(a, a->tabs[a->page].selected);
        }
        return;
    }
    if (action == PLAY &&
        ((!a->remote && a->local.pid <= 0 && !a->local.opening) ||
         (a->remote && (firefox_state(a->ff)->ended ||
                        (!a->playing && !a->pending && !firefox_state(a->ff)->duration &&
                         strncmp(a->current.id, "ra.", 3)))))) {
        if (queue_active(a)) play(a, QUEUE, a->queue_index, false);
        return;
    }
    if (action == SEEK && !player_seekable(a)) return;
    if (action == SEEK && a->studio) pear_transition(a, 0);
    const char *cmd = action == PLAY ? "toggle" : action == VOLUME ? "volume" : "seek";
    if (action == VOLUME) value = player_gain(a, value);
    if (action == SEEK) value = a->duration * fmax(0, fmin(1, value));
    if (a->remote) {
        firefox_control(a->ff, cmd, value);
        // Publish a cancelled load now. An immediate second press of Play
        // must reselect the track even before Firefox acknowledges Pause.
        const struct ff_state *s = firefox_state(a->ff);
        if (action == PLAY && a->pending && !s->pending) {
            a->pending = false;
            a->playing = s->playing;
            COPY(a->status, s->message);
        }
    } else
        local_control(a, cmd, value);
}
static void radio_metadata(struct app *a, const struct ff_state *s) {
    if (!queue_active(a) || strncmp(a->current.id, "ra.", 3)) return;
    // Leave the station id and queue entry untouched. A catalog match
    // identifies the playing song only for the lifetime of its broadcast.
    const struct song *station = &a->tabs[QUEUE].songs[a->queue_index];
    bool live = (s->playing || s->seeded) && s->radio_title[0];
    const char *title = live ? s->radio_title : station->name;
    const char *artist = live ? (*s->radio_artist ? s->radio_artist : station->name) : station->artist;
    const char *album = live ? s->radio_album : station->album;
    const char *art = live && *s->radio_art ? s->radio_art : station->art;
    bool favorite = live && *s->radio_id && apple_favorite(a, s->radio_id);
    if (!strcmp(a->current.name, title) && !strcmp(a->current.artist, artist) &&
        !strcmp(a->current.album, album) && !strcmp(a->current.art, art) && a->current.favorite == favorite)
        return;
    COPY(a->current.name, title);
    COPY(a->current.artist, artist);
    COPY(a->current.album, album);
    COPY(a->current.art, art);
    a->current.favorite = favorite;
    a->dirty = true;
}

static bool same_song(const struct song *s, const char *id) {
    return !s->video && !s->path && !s->collection[0] && !strcmp(s->id, id);
}
static void update_favorite_list(struct list *l, const struct song *song, bool on, bool combined) {
    int i = 0;
    while (i < l->n && !same_song(&l->songs[i], song->id)) ++i;
    if (on) {
        if (i == l->n && *song->name && list_reserve(l, i + 1)) {
            l->songs[l->n++] = *song;
            l->songs[i].local_favorite = false;
        }
        return;
    }
    // The combined tab can also contain a user's independent desktop copy.
    if (i == l->n || (combined && l->songs[i].local_favorite)) return;
    memmove(l->songs + i, l->songs + i + 1, (size_t)(--l->n - i) * sizeof *song);
    if (l->selected > i || (l->selected && l->selected >= l->n)) --l->selected;
    if (l->first > i || (l->first && l->first >= l->n)) --l->first;
}

void player_favorite(struct app *a, const char *id, bool on) {
    if (!id || !*id) return;
    // Snapshot before editing either list. Search results and the radio title
    // can both change between clicking the heart and Apple's reply.
    struct song *matched = NULL;
    if (same_song(&a->favorite_target, id)) matched = &a->favorite_target;
    if (a->controls && same_song(&a->controls->target, id)) {
        a->controls->target.favorite = on;
        if (!matched) matched = &a->controls->target;
    }
    if (a->have_song && same_song(&a->current, id)) {
        a->current.favorite = on;
        if (!matched) matched = &a->current;
    }
    for (int page = 0; page < PAGES; ++page) {
        struct list *l = &a->tabs[page];
        for (int i = 0; i < l->n; ++i) {
            struct song *s = &l->songs[i];
            if (!same_song(s, id)) continue;
            if (s->favorite != on) ++l->revision;
            s->favorite = on;
            if (!matched || !*matched->name) matched = s;
        }
    }
    if (!matched) return;
    struct song copy = *matched;
    copy.favorite = on;
    update_favorite_list(&a->tabs[FAVORITES], &copy, on, true);
    if (a->library_kind == FAVORITE_TRACKS ||
        (a->library_kind == FAVORITE_ROWS && !strcmp(a->library_route, "songs")))
        update_favorite_list(&a->tabs[LIBRARY], &copy, on, false);
    a->dirty = true;
}

// A pipe can contain decoded audio ahead of the playback clock. Promote a
// queued song on its first audible frame, not when the decoder opens it.
static void continuous(struct app *a) {
    struct local *p = &a->local;
    struct list *q = &a->tabs[QUEUE];
    if (p->cue && (p->stream_time + .025 >= p->next.start || (p->want && !p->loaded))) {
        int i = p->next_index;
        if (i < 0 || i >= q->n || q->songs[i].path != p->next_path) {
            for (i = 0; i < q->n && q->songs[i].path != p->next_path; i++) {
            }
            if (i == q->n) {
                // An explicit queue edit removed the pending file.
                int next = queue_step(a, 1, true);
                if (next >= 0)
                    play(a, QUEUE, next, true);
                else
                    player_stop(a);
                return;
            }
        }
        queue_start(a, QUEUE, i);
        a->current = q->songs[i];
        p->base = p->next.start;
        p->seek = 0;
        a->position = fmax(0, p->stream_time - p->base);
        a->position_wall_ms = sl_now_ms();
        a->position_ns = monotonic_now_ns();
        a->duration = p->next.duration > 0 ? p->next.duration : a->current.duration;
        p->next_path = NULL;
        p->cue = false;
        a->started = false;
        a->dirty = true;
    }
    if (!p->want || p->cue) return;
    bool automatic = p->skip_index < 0;
    int next = automatic ? queue_step(a, 1, true) : p->skip_index;
    if (!p->automix.enabled || next < 0 || next >= q->n || !q->songs[next].path ||
        (automatic && a->repeat == REPEAT_ONE))
        local_target(a, -1, false);
    else
        local_target(a, next, overlap(a, q->songs + next, automatic));
}
// Where a page sample (performance.timeOrigin + performance.now(), in ms)
// falls on CLOCK_MONOTONIC. The page's clock ticks with the kernel's but from
// its own origin, which a suspend or a wall clock change moves away from ours,
// so wall time can't place it. The smallest gap between a sample and its
// arrival over the last several seconds is the quickest trip, and samples are
// placed by that gap. A gap a second away from it is a new page: start again.
static uint64_t page_sample_ns(double page_ms) {
    static double least, older; // smallest gaps (ms), this window and the last
    static uint64_t window;     // when this window began
    uint64_t now = monotonic_now_ns();
    if (!(page_ms > 0)) return now;
    double gap = (double)now * 1e-6 - page_ms;
    if (!window || fabs(gap - fmin(least, older)) > 1000) {
        least = older = gap;
        window = now;
    } else if (now - window > 4000000000u) {
        older = least;
        least = gap;
        window = now;
    } else if (gap < least)
        least = gap;
    double at = page_ms + fmin(least, older);
    uint64_t ns = at > 0 ? (uint64_t)(at * 1e6) : now;
    return ns < now ? ns : now;
}
void player_event(struct app *a, uint64_t tag, int res, bool more) {
    if (tag >= FF_START && tag < FF_END) {
        if (!a->ff) return;
        struct ff_state old = *firefox_state(a->ff);
        firefox_event(a->ff, tag, res, more);
        const struct ff_state *s = firefox_state(a->ff);
        if (s->favorite_seq != old.favorite_seq) {
            if (s->favorite_artist) {
                if (a->pages && a->catalog_mode && !strcmp(a->catalog_artist_id, s->favorite_id))
                    a->pages->favorite = s->favorite_on;
                if (!strcmp(a->browser.artist_id, s->favorite_id)) a->browser.favorite = s->favorite_on;
            } else player_favorite(a, s->favorite_id, s->favorite_on);
        }
        if (s->favorite_result != old.favorite_result) a->favorite_target = (struct song){0};
        if (s->favorite_result != old.favorite_result || strcmp(old.message, s->message)) {
            COPY(a->status, s->message);
            a->dirty = true;
        }
        if (old.authorized != s->authorized || old.account != s->account) a->dirty = true;
        if (s->loudness != a->loudness) {
            a->loudness = s->loudness;
            if (a->remote && a->have_song && a->controls && a->controls->view.cider_normalization)
                player_action(a, VOLUME, a->volume);
        }
        if (a->remote && a->have_song) {
            radio_metadata(a, s);
            bool station = !strncmp(a->current.id, "ra.", 3);
            double duration = station && !s->seeded ? 0 : s->duration;
            if (a->playing != s->playing || a->pending != s->pending ||
                ((station || duration > 0) && a->duration != duration))
                a->dirty = true;
            double heard = fmax(0, s->position - .001 * a->studio_delay_ms * a->speed);
            if ((int)a->position != (int)heard) a->progress_dirty = true;
            a->playing = s->playing;
            a->pending = s->pending;
            // Only a new sample from the page moves the position: the
            // state is read again on every Firefox event, and stamping an old
            // sample afresh would set the lyrics back.
            if (s->sampled_wall_ms != old.sampled_wall_ms || s->sampled != old.sampled ||
                s->position != old.position || !a->position_wall_ms) {
                a->position = heard;
                a->position_wall_ms = s->sampled_wall_ms > 0 ? s->sampled_wall_ms : sl_now_ms();
                a->position_ns = page_sample_ns(s->sampled);
            }
            if (station || duration > 0) a->duration = duration;
            if (a->resume.seeking && !s->pending && s->playing && duration > 0 && !s->ended &&
                !strcmp(a->resume.id, a->current.id)) {
                double at = fmin(a->resume.seconds, fmax(0, duration - .5));
                cancel_resume(a);
                player_action(a, SEEK, at / duration);
            }
            if (!old.ended && s->ended) a->auto_advance = true;
        }
    } else
        local_event(a, tag, res, more);
    if (a->local.continuous && !a->remote) continuous(a);
    if (a->have_song && a->playing && !a->pending && !a->started) {
        a->started = true;
        ++a->play_count;
    }
    if (a->remote && a->playing && a->started && !a->pending && !a->auto_advance &&
        a->controls && a->controls->view.autoplay && a->local.automix.enabled &&
        a->local.automix.apple && a->local.automix.autoplay && queue_active(a) &&
        queue_step(a, 1, true) < 0 && !a->current.video && song_id(a->current.id))
        catalog_prepare_autoplay(a);
    if (a->auto_advance) {
        a->auto_advance = false;
        int next = queue_step(a, 1, true);
        // At the end of the music, Autoplay queues more from the artist.
        if (next < 0 && a->controls && a->controls->view.autoplay && song_id(a->current.id) && !a->current.video)
            catalog_autoplay(a);
        else
            play(a, QUEUE, next, true);
    }
}
