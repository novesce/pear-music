// SPDX-License-Identifier: GPL-3.0-only
// Replay's app side. Plays are written as they end, to a file only this user
// can read; the log loads the first time Replay or a play needs it. Nothing
// here sends listening data anywhere.
#include "replay_panel.h"
#include "desktop.h"
#include "firefox.h"
#include "panels.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { MAX_LOG = 256 * MIB };
enum choice_kind { RC_MONTH = 1, RC_YEAR, RC_DAILY, RC_WEEKLY, RC_OFF, RC_CUSTOM, RC_PICTURES, RC_CHOOSER, RC_TYPE };
#define CHOICE(kind, value) ((kind) << 20 | (value))
static const char *const months[] = {"January", "February", "March",     "April",   "May",      "June",
                                     "July",    "August",   "September", "October", "November", "December"};

static void say(struct app *a, const char *s) {
    COPY(a->status, s);
    if (a->replay) COPY(a->replay->notice, s);
    a->dirty = true;
}
// Local wall-clock time and its UTC offset, looked up once a second.
static int64_t wall(struct replay_state *st) {
    int64_t now = time(NULL);
    if (now != st->second) {
        struct tm tm;
        time_t t = (time_t)now;
        st->gmtoff = localtime_r(&t, &tm) ? (int32_t)tm.tm_gmtoff : 0;
        st->second = now;
    }
    return now;
}
int32_t replay_today(struct app *a) {
    struct replay_state *st = a->replay;
    if (!st) return replay_day(time(NULL), 0);
    int64_t now = wall(st);
    return replay_day(now, st->gmtoff);
}
static struct replay_period this_period(struct app *a, int kind) {
    int y, m, d;
    replay_date(replay_today(a), &y, &m, &d);
    return (struct replay_period){kind, y, kind == REPLAY_MONTH ? m : 0};
}
bool replay_open(struct app *a, const char *path) {
    if (a->replay || !path || *path != '/' || strlen(path) >= PATH_MAX) return false;
    struct replay_state *st = calloc(1, sizeof *st);
    if (!st) return false;
    st->fd = -1;
    COPY(st->path, path);
    a->replay = st;
    int64_t now = wall(st);
    replay_log_init(&st->log, now, st->gmtoff);
    st->period = this_period(a, REPLAY_MONTH);
    if (st->log.pool) return true;
    replay_close(a);
    return false;
}
// Read the whole log once. A missing file is a new log that begins now.
static bool load(struct replay_state *st) {
    if (st->loaded || st->broken) return st->loaded;
    int fd = open(st->path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat s;
    if (fd < 0) {
        st->loaded = errno == ENOENT;
        st->broken = !st->loaded;
        return st->loaded;
    }
    char *data = NULL;
    bool ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_uid == getuid() && s.st_size <= MAX_LOG &&
              (data = malloc((size_t)s.st_size + 1));
    size_t got = 0;
    while (ok && got < (size_t)s.st_size) {
        ssize_t n = read(fd, data + got, (size_t)s.st_size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    ok = ok && got == (size_t)s.st_size;
    if (ok) {
        // Until first view, log holds only a small directory of labels
        // written this run. Rebuild once from the authoritative file.
        if (st->log.nsongs) {
            int64_t created = st->log.created;
            int32_t offset = st->log.created_gmtoff;
            replay_log_free(&st->log);
            replay_log_init(&st->log, created, offset);
        }
        ok = st->log.pool != NULL;
        if (ok) replay_log_parse(&st->log, data, got);
    }
    free(data);
    st->loaded = ok;
    st->broken = !ok;
    return ok;
}
// One write per session keeps a song and its play together in the file.
static bool append(struct replay_state *st, const char *lines, size_t n) {
    char head[96];
    if (st->broken) return false;
    size_t h = 0;
    if (st->fd < 0) {
        st->fd = open(st->path, O_RDWR | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
        struct stat s;
        if (st->fd >= 0 && (fstat(st->fd, &s) || !S_ISREG(s.st_mode) || s.st_uid != getuid() ||
                            s.st_size > MAX_LOG || (s.st_mode & 077))) {
            close(st->fd);
            st->fd = -1;
        }
        if (st->fd < 0) return false;
        if (!s.st_size)
            h = replay_line_header(head, sizeof head, st->log.created, st->log.created_gmtoff);
        else {
            // Separate a truncated tail from the next complete record.
            char last;
            if (pread(st->fd, &last, 1, s.st_size - 1) == 1 && last != '\n') head[h++] = '\n';
        }
    }
    char *all = malloc(h + n);
    if (!all) return false;
    memcpy(all, head, h);
    memcpy(all + h, lines, n);
    size_t done = 0;
    while (done < h + n) {
        ssize_t w = write(st->fd, all + done, h + n - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        done += (size_t)w;
    }
    free(all);
    return done == h + n;
}
static bool labels_differ(const struct replay_log *l, int64_t i, const struct replay_track *t) {
    if (i < 0) return true;
    const struct replay_song *s = l->songs + i;
    return strcmp(replay_text(l, s->title), t->title) || strcmp(replay_text(l, s->artist_name), t->artist) ||
           strcmp(replay_text(l, s->album_name), t->album) || strcmp(replay_text(l, s->art), t->art) ||
           (t->duration > 0 && t->duration != s->duration);
}
static void record(struct app *a, const struct replay_listen *done) {
    struct replay_state *st = a->replay;
    int64_t known = replay_song_find(&st->log, done->track.key);
    bool labels = labels_differ(&st->log, known, &done->track);
    char lines[sizeof(struct replay_track) + PATH_MAX + 128];
    size_t n = labels ? replay_line_song(lines, sizeof lines, &done->track) : 0;
    if (labels && !n) return;
    size_t p = replay_line_play(lines + n, sizeof lines - n, done->track.key, done->start, done->gmtoff, done->heard);
    if (!p || !append(st, lines, n + p)) {
        say(a, "Replay could not save this play. Check free space and permissions.");
        return;
    }
    int64_t song = labels ? replay_song_add(&st->log, &done->track) : known;
    if (st->loaded && song >= 0)
        replay_play_add(&st->log, (uint32_t)song, done->start, done->gmtoff, done->heard);
    a->dirty |= a->page == REPLAY;
}
// What is playing, as Replay names it. A station counts its current song.
static bool now_playing(struct app *a, struct replay_track *t) {
    const struct song *s = &a->current;
    if (!a->have_song || *s->collection) return false;
    memset(t, 0, sizeof *t);
    if (!strncmp(s->id, "ra.", 3)) {
        const struct ff_state *f = firefox_state(a->ff);
        if (!f || !song_id(f->radio_id) || !*f->radio_title) return false;
        COPY(t->key, f->radio_id);
        COPY(t->title, f->radio_title);
        COPY(t->artist, f->radio_artist);
        COPY(t->art, f->radio_art);
        return true;
    }
    if (s->path) {
        if (*s->path != '/' || strlen(s->path) >= sizeof t->key) return false;
        COPY(t->key, s->path);
    } else if (song_id(s->id))
        COPY(t->key, s->id);
    else
        return false;
    COPY(t->title, s->name);
    COPY(t->artist, s->artist);
    COPY(t->album, s->album);
    COPY(t->art, s->art);
    t->duration = a->duration > 0 && a->duration <= 604800 ? (int)a->duration : s->duration;
    return true;
}
void replay_update(struct app *a, bool record_plays) {
    struct replay_state *st = a->replay;
    if (!st) return;
    if (a->guest) record_plays = false;
    struct replay_clock *c = &st->clock;
    st->recording = record_plays;
    if (!record_plays) {
        c->active = false;
        return;
    }
    bool playing = a->have_song && a->playing && !a->pending;
    if (!c->active && !playing) return;
    // Frames between player samples need no timestamp or metadata copy.
    // A station can change songs without changing the player's play count.
    bool same = a->have_song && c->active && c->play == a->play_count;
    if (same && !strncmp(a->current.id, "ra.", 3)) {
        const struct ff_state *f = firefox_state(a->ff);
        same = f && !strcmp(c->track.key, f->radio_id);
    } else if (same && a->pending)
        same = !strcmp(c->track.key, a->current.path ? a->current.path : a->current.id);
    if (same && playing == c->advancing && (!playing || a->position == c->position)) return;
    struct replay_track track;
    const struct replay_track *t = same ? &c->track : playing && now_playing(a, &track) ? &track : NULL;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t tick = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, now = wall(st);
    struct replay_listen done;
    if (replay_observe(c, t, a->play_count, playing, a->position, a->duration, a->speed, tick, now,
                       st->gmtoff, &done))
        record(a, &done);
}
void replay_close(struct app *a) {
    struct replay_state *st = a->replay;
    if (!st) return;
    struct replay_listen done;
    if (replay_flush(&st->clock, &done) && st->recording && !a->guest &&
        (!a->controls || !a->controls->view.no_history))
        record(a, &done);
    if (st->fd >= 0) close(st->fd);
    replay_log_free(&st->log);
    free(st);
    a->replay = NULL;
}
const struct replay_summary *replay_current(struct app *a, struct replay_now *now) {
    struct replay_state *st = a->replay;
    if (!st || !load(st)) return NULL;
    int32_t today = replay_today(a);
    const struct replay_summary *s = replay_cached(&st->log, &st->cache, st->period, today);
    if (now) *now = st->cache.now;
    return s;
}
void replay_period_name(const struct replay_period *p, char *out, size_t n) {
    if (p->kind == REPLAY_MONTH && p->month >= 1 && p->month <= 12)
        snprintf(out, n, "%s %d", months[p->month - 1], p->year);
    else if (p->kind == REPLAY_YEAR)
        snprintf(out, n, "%d", p->year);
    else
        snprintf(out, n, "All time");
}
static void choose_period(struct app *a, struct replay_period p) {
    struct replay_state *st = a->replay;
    st->period = p;
    a->status[0] = st->notice[0] = 0;
    a->tabs[REPLAY].first = 0; // a new period starts at the top
    a->dirty = true;
}
static void open_song(struct app *a, uint32_t song, int how) {
    struct replay_state *st = a->replay;
    if (song >= st->log.nsongs) return;
    const char *key = replay_text(&st->log, st->log.songs[song].key);
    if (!song_id(key)) {
        say(a, "Local files have no album or artist page.");
        return;
    }
    if (a->offline) {
        say(a, "Connect to Apple Music to open this page.");
        return;
    }
    catalog_show(a, key, how);
}
void replay_action(struct app *a, int data) {
    struct replay_state *st = a->replay;
    if (!st || data < 0) return;
    int what = data & 255, index = data >> 8;
    const struct replay_summary *s = replay_current(a, NULL);
    struct replay_period p = st->period, today = this_period(a, p.kind);
    switch (what) {
    case RB_MONTH:
    case RB_YEAR:
    case RB_ALL:
        choose_period(a, this_period(a, what == RB_MONTH ? REPLAY_MONTH : what == RB_YEAR ? REPLAY_YEAR : REPLAY_ALL));
        break;
    case RB_MONTHS:
        open_menu(a, REPLAY_MONTHS);
        break;
    case RB_YEARS:
        open_menu(a, REPLAY_YEARS);
        break;
    case RB_EARLIER:
        if (s && s->from > s->first_day && replay_earlier(p, &p)) choose_period(a, p);
        break;
    case RB_LATER:
        if (p.kind == REPLAY_MONTH && (p.year < today.year || (p.year == today.year && p.month < today.month))) {
            p.month = p.month % 12 + 1;
            p.year += p.month == 1;
            choose_period(a, p);
        } else if (p.kind == REPLAY_YEAR && p.year < today.year) {
            p.year++;
            choose_period(a, p);
        }
        break;
    case RB_GOAL:
        open_menu(a, REPLAY_GOAL);
        break;
    case RB_SHARE:
        open_menu(a, REPLAY_SHARE);
        break;
    case RB_SONG:
        if (s && index < s->nsong) open_song(a, s->song[index].song, CATALOG_ALBUM_OF);
        break;
    case RB_ARTIST:
        if (s && index < s->nartist) open_song(a, s->artist[index].song, CATALOG_ARTIST_OF);
        break;
    case RB_ALBUM:
        if (s && index < s->nalbum) open_song(a, s->album[index].song, CATALOG_ALBUM_OF);
        break;
    case RB_HISTORY:
        navigate(a, HISTORY);
        break;
    }
}

static void goal_label(char *out, size_t n, int goal, int minutes) {
    if (goal == REPLAY_GOAL_WEEKLY && minutes % 60 == 0)
        snprintf(out, n, "Weekly · %d hr", minutes / 60);
    else
        snprintf(out, n, "%s · %d min", goal == REPLAY_GOAL_WEEKLY ? "Weekly" : "Daily", minutes);
}
void replay_menu(struct app *a, enum sheet type) {
    struct controls *c = a->controls;
    struct replay_state *st = a->replay;
    char label[96], detail[96];
    if (!st || !load(st)) {
        COPY(c->title, "Replay");
        COPY(c->hint, "Replay is not available in this window.");
        return;
    }
    const struct replay_log *l = &st->log;
    switch (type) {
    case REPLAY_MONTHS:
    case REPLAY_YEARS: {
        bool years = type == REPLAY_YEARS;
        COPY(c->title, years ? "Choose a year" : "Choose a month");
        COPY(c->hint, "Periods with listening on this computer.");
        int list[240], n = years ? replay_years(l, list, 60) : replay_months(l, list, 240);
        for (int i = 0; i < n; i++) {
            struct replay_period p = {years ? REPLAY_YEAR : REPLAY_MONTH, years ? list[i] : list[i] / 12,
                                      years ? 0 : list[i] % 12 + 1};
            bool on = p.kind == st->period.kind && p.year == st->period.year && p.month == st->period.month;
            replay_period_name(&p, label, sizeof label);
            option(a, ICON_HISTORY, label, on ? "Selected" : "", REPLAY_CHOICE,
                   CHOICE(years ? RC_YEAR : RC_MONTH, list[i]));
        }
        if (!n) button(a, ICON_HISTORY, "Nothing recorded yet", TEXT_ONLY, 0);
        break;
    }
    case REPLAY_GOAL: {
        COPY(c->title, "Listening goal");
        COPY(c->hint, "Replay shows your progress. The goal stays on this computer.");
        static const int daily[] = {15, 30, 60, 90}, weekly[] = {120, 300, 600, 900};
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < 4; i++) {
                int goal = k ? REPLAY_GOAL_WEEKLY : REPLAY_GOAL_DAILY, minutes = k ? weekly[i] : daily[i];
                goal_label(label, sizeof label, goal, minutes);
                bool on = l->goal == goal && l->goal_minutes == minutes;
                option(a, ICON_TIMER, label, on ? "Selected" : "", REPLAY_CHOICE,
                       CHOICE(k ? RC_WEEKLY : RC_DAILY, minutes));
            }
        button(a, ICON_SETTINGS, "Other daily goal…", REPLAY_CHOICE, CHOICE(RC_CUSTOM, REPLAY_GOAL_DAILY));
        button(a, ICON_SETTINGS, "Other weekly goal…", REPLAY_CHOICE, CHOICE(RC_CUSTOM, REPLAY_GOAL_WEEKLY));
        if (l->goal) button(a, ICON_CLOSE, "Turn off goal", REPLAY_CHOICE, CHOICE(RC_OFF, 0));
        break;
    }
    case REPLAY_GOAL_MINUTES:
        text_entry(a, st->goal_entry == REPLAY_GOAL_WEEKLY ? "Weekly goal" : "Daily goal",
                   st->goal_entry == REPLAY_GOAL_WEEKLY ? "Minutes a week, 1 to 10080" : "Minutes a day, 1 to 1440");
        break;
    case REPLAY_SHARE: {
        replay_period_name(&st->period, label, sizeof label);
        snprintf(c->title, sizeof c->title, "Share %s", label);
        COPY(c->hint, "A 1080 × 1350 picture of this period. It is saved only where you choose.");
        char name[PATH_MAX];
        replay_card_name(a, name, sizeof name);
        const char *slash = strrchr(name, '/');
        snprintf(detail, sizeof detail, "%s", slash ? slash + 1 : name);
        option(a, ICON_DOWNLOAD, "Save to Pictures", detail, REPLAY_CHOICE, CHOICE(RC_PICTURES, 0));
        if (a->desktop) button(a, ICON_OPEN, "Choose where to save…", REPLAY_CHOICE, CHOICE(RC_CHOOSER, 0));
        button(a, ICON_SETTINGS, "Type a file path…", REPLAY_CHOICE, CHOICE(RC_TYPE, 0));
        break;
    }
    case REPLAY_SAVE_PATH:
        text_entry(a, "Save card", "Absolute path to a new .png file");
        replay_card_name(a, c->input, sizeof c->input);
        break;
    default:
        break;
    }
}
static bool set_goal(struct app *a, int goal, int minutes) {
    struct replay_state *st = a->replay;
    char line[64];
    size_t n = replay_line_goal(line, sizeof line, wall(st), goal, minutes);
    if (!load(st) || !n || !append(st, line, n)) {
        say(a, "Could not save the goal. Check free space and permissions.");
        return false;
    }
    replay_goal_set(&st->log, goal, minutes);
    char label[64];
    goal_label(label, sizeof label, goal, minutes);
    if (goal) {
        char message[96];
        snprintf(message, sizeof message, "Goal set: %s", label);
        say(a, message);
    } else
        say(a, "Goal turned off");
    return true;
}
void replay_choose(struct app *a, int argument) {
    struct replay_state *st = a->replay;
    if (!st) return;
    int kind = argument >> 20, value = argument & 0xfffff;
    char path[PATH_MAX];
    switch (kind) {
    case RC_MONTH:
        choose_period(a, (struct replay_period){REPLAY_MONTH, value / 12, value % 12 + 1});
        break;
    case RC_YEAR:
        choose_period(a, (struct replay_period){REPLAY_YEAR, value, 0});
        break;
    case RC_DAILY:
    case RC_WEEKLY:
        set_goal(a, kind == RC_DAILY ? REPLAY_GOAL_DAILY : REPLAY_GOAL_WEEKLY, value);
        break;
    case RC_OFF:
        set_goal(a, REPLAY_GOAL_OFF, 0);
        break;
    case RC_CUSTOM:
        st->goal_entry = value;
        open_menu(a, REPLAY_GOAL_MINUTES);
        break;
    case RC_PICTURES:
        if (!replay_card_name(a, path, sizeof path)[0]) {
            say(a, "No Pictures folder. Type a file path instead.");
            break;
        }
        char *slash = strrchr(path, '/');
        *slash = 0;
        if (mkdir(path, 0755) && errno != EEXIST) {
            say(a, "Could not create the Pictures folder.");
            break;
        }
        *slash = '/';
        replay_card_save(a, path, false);
        break;
    case RC_CHOOSER:
        if (!desktop_pick_file(a->desktop, PICK_REPLAY_CARD)) open_menu(a, REPLAY_SAVE_PATH);
        break;
    case RC_TYPE:
        open_menu(a, REPLAY_SAVE_PATH);
        break;
    }
}
void replay_submit(struct app *a, enum sheet sheet, const char *text) {
    struct replay_state *st = a->replay;
    if (!st) return;
    if (sheet == REPLAY_GOAL_MINUTES) {
        int most = st->goal_entry == REPLAY_GOAL_WEEKLY ? 10080 : 1440;
        char *end;
        long minutes = strtol(text, &end, 10);
        if (*end || minutes < 1 || minutes > most) {
            say(a, most == 1440 ? "Choose 1 to 1440 minutes a day" : "Choose 1 to 10080 minutes a week");
            open_menu(a, REPLAY_GOAL_MINUTES);
            return;
        }
        set_goal(a, st->goal_entry == REPLAY_GOAL_WEEKLY ? REPLAY_GOAL_WEEKLY : REPLAY_GOAL_DAILY, (int)minutes);
    } else if (sheet == REPLAY_SAVE_PATH) {
        size_t n = strlen(text);
        if (*text != '/' || n < 5 || n >= PATH_MAX || strcasecmp(text + n - 4, ".png")) {
            say(a, "Enter an absolute path ending in .png");
            return;
        }
        replay_card_save(a, text, false);
    }
}

// Pictures as the desktop names it in user-dirs.dirs, else ~/Pictures.
static bool pictures(char *out, size_t n) {
    const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
    if (!home || *home != '/') return false;
    char file[PATH_MAX], line[PATH_MAX];
    if (config && *config == '/')
        snprintf(file, sizeof file, "%s/user-dirs.dirs", config);
    else
        snprintf(file, sizeof file, "%s/.config/user-dirs.dirs", home);
    snprintf(out, n, "%s/Pictures", home);
    FILE *f = fopen(file, "re");
    while (f && fgets(line, sizeof line, f)) {
        char *v = strstr(line, "XDG_PICTURES_DIR=\"");
        if (v != line) continue;
        v += 18;
        char *end = strchr(v, '"');
        if (!end) break;
        *end = 0;
        if (!strncmp(v, "$HOME/", 6))
            snprintf(out, n, "%s/%s", home, v + 6);
        else if (*v == '/')
            snprintf(out, n, "%s", v);
        break;
    }
    if (f) fclose(f);
    return true;
}
const char *replay_card_name(struct app *a, char *out, size_t n) {
    struct replay_state *st = a->replay;
    char dir[PATH_MAX], period[48];
    *out = 0;
    if (!st || !pictures(dir, sizeof dir)) return out;
    replay_period_name(&st->period, period, sizeof period);
    if (st->period.kind == REPLAY_ALL) COPY(period, "all time");
    for (int i = 1; i < 100; i++) {
        char suffix[8] = "";
        if (i > 1) snprintf(suffix, sizeof suffix, " (%d)", i);
        int len = snprintf(out, n, "%s/Pear Replay %s%s.png", dir, period, suffix);
        if (len < 0 || (size_t)len >= n) break;
        if (access(out, F_OK)) return out;
    }
    *out = 0;
    return out;
}
bool replay_card_save(struct app *a, const char *path, bool replace) {
    if (!path || *path != '/' || strlen(path) < 5 || strlen(path) >= PATH_MAX ||
        strcasecmp(path + strlen(path) - 4, ".png")) {
        say(a, "Choose a file ending in .png");
        return false;
    }
    errno = 0;
    uint32_t *pixels = malloc((size_t)REPLAY_CARD_W * REPLAY_CARD_H * 4);
    bool ok = pixels && replay_card_draw(a, pixels) &&
              replay_png(path, pixels, REPLAY_CARD_W, REPLAY_CARD_H, replace);
    int error = errno;
    free(pixels);
    char message[sizeof a->status];
    if (!ok && !error) error = EIO;
    if (ok)
        snprintf(message, sizeof message, "Saved Replay card to %s", path);
    else if (error == EEXIST)
        snprintf(message, sizeof message, "%s already exists. Choose another name.", path);
    else
        snprintf(message, sizeof message, "Could not save the card: %s", strerror(error));
    say(a, message);
    return ok;
}
