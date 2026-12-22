// SPDX-License-Identifier: GPL-3.0-only
// Included by ui.c. The page and the exported picture use the same ranked
// labels. Neither drawing path requests artwork or sends listening history.
static void replay_minutes(char *out, size_t n, uint64_t seconds) {
    if (seconds && seconds < 60)
        snprintf(out, n, "<1");
    else
        snprintf(out, n, "%llu", (unsigned long long)(seconds / 60));
}

static const char *replay_label(const struct replay_log *l, const struct replay_rank *r, int kind) {
    uint32_t label = kind == RB_ARTIST ? l->artists[r->id].name
                     : kind == RB_ALBUM ? l->albums[r->id].name : l->songs[r->id].title;
    return label ? replay_text(l, label) : "Untitled";
}

static void replay_chip(struct app *a, int x, int y, int w, const char *label, int op, bool selected) {
    box(a, x, y, w, 32, 9, selected ? LIME : FAINT);
    feedback(a, REPLAY_ACTION, op, x, y, w, 32, 9);
    text(a, x + 13, y + 21, w - 18, 13, selected ? on_accent(LIME) : WHITE, label, true);
    reg(a, x, y, w, 32, REPLAY_ACTION, op);
}

static void replay_heading(struct app *a, int x, int end, int y, const struct replay_summary *s) {
    char name[48];
    const struct replay_period *p = &s->period;
    replay_period_name(p, name, sizeof name);
    tool(a, x + 12, y + 17, ICON_LEFT, GRAY, REPLAY_ACTION, RB_HISTORY);
    text(a, x + 34, y + 27, end - x - 240, 30, WHITE, "Replay", true);
    replay_chip(a, end - 209, y, 75, "Month", RB_MONTH, p->kind == REPLAY_MONTH);
    replay_chip(a, end - 128, y, 55, "Year", RB_YEAR, p->kind == REPLAY_YEAR);
    replay_chip(a, end - 67, y, 67, "All time", RB_ALL, p->kind == REPLAY_ALL);
    y += 47;
    if (p->kind != REPLAY_ALL) {
        if (s->from > s->first_day)
            tool(a, x + 14, y + 16, ICON_LEFT, WHITE, REPLAY_ACTION, RB_EARLIER);
        else
            icon(a, x + 14, y + 16, 18, ICON_LEFT, EDGE);
        int op = p->kind == REPLAY_MONTH ? RB_MONTHS : RB_YEARS;
        replay_chip(a, x + 34, y, 164, name, op, false);
        icon(a, x + 181, y + 16, 14, ICON_DOWN, GRAY);
        if (s->to <= s->today)
            tool(a, x + 218, y + 16, ICON_RIGHT, WHITE, REPLAY_ACTION, RB_LATER);
        else
            icon(a, x + 218, y + 16, 18, ICON_RIGHT, EDGE);
    } else
        text(a, x, y + 23, 220, 20, WHITE, name, true);
    int right = end;
    if (s->sessions) {
        replay_chip(a, end - 92, y, 92, "Save card", RB_SHARE, true);
        right -= 100;
    }
    replay_chip(a, right - 85, y, 85, s->goal ? "Edit goal" : "Set goal", RB_GOAL, false);
}

static void replay_totals(struct app *a, int x, int y, int w, const struct replay_summary *s) {
    const char *labels[] = {"Minutes", "Plays", "Artists", "Active days", "Best streak"};
    uint32_t counts[] = {0, s->plays, s->artists, s->days_active, s->longest_streak};
    char value[40], note[240], before[40];
    box(a, x, y, w, 108, 16, FAINT);
    ring(a, x, y, w, 108, 16, 1, RULE_SOFT);
    for (int i = 0; i < 5; i++) {
        int left = x + 16 + i * w / 5, width = w / 5 - 18;
        if (!i)
            replay_minutes(value, sizeof value, s->seconds);
        else
            snprintf(value, sizeof value, "%u", counts[i]);
        int size = clamp(width / (int)strlen(value) * 3 / 2, 15, 32);
        text_tab(a, left, y + 42, width, size, i ? WHITE : LIME, value, true);
        text(a, left, y + 63, width, 12, GRAY, labels[i], false);
    }
    if (s->previous && s->before_from >= s->first_day) {
        replay_period_name(&s->before, before, sizeof before);
        replay_minutes(value, sizeof value, s->before_seconds);
        char span[48] = "";
        if (s->partial) snprintf(span, sizeof span, " · First %u days", s->days);
        snprintf(note, sizeof note, "%s%s   ·   %s min   ·   %u plays   ·   %u artists",
                 before, span, value, s->before_plays, s->before_artists);
    } else {
        int year, month, day;
        replay_date(s->first_day, &year, &month, &day);
        snprintf(note, sizeof note, "Recorded on this computer since %d-%02d-%02d", year, month, day);
    }
    text(a, x + 16, y + 91, w - 32, 13, GRAY, note, false);
}

static void replay_goal_row(struct app *a, int x, int y, int w, const struct replay_summary *s,
                            const struct replay_now *now) {
    char label[180], amount[32];
    bool weekly = s->goal == REPLAY_GOAL_WEEKLY;
    uint64_t seconds = weekly ? now->week_seconds : now->today_seconds;
    replay_minutes(amount, sizeof amount, seconds);
    if (s->goal) {
        uint64_t target = (uint64_t)s->goal_minutes * 60;
        snprintf(label, sizeof label, "%s   ·   %s / %d min", weekly ? "This week" : "Today", amount,
                 s->goal_minutes);
        int track = w / 2 - 12;
        box(a, x, y + 32, track, 5, 2, EDGE);
        int fill = seconds >= target ? track : (int)(seconds * track / target);
        if (fill) box(a, x, y + 32, fill, 5, 2, LIME);
        text(a, x, y + 22, track, 13, WHITE, label, true);
        if (s->goal_slots)
            snprintf(label, sizeof label, "Goal met   ·   %u of %u %s", s->goal_met, s->goal_slots,
                     weekly ? (s->goal_slots == 1 ? "week" : "weeks") : (s->goal_slots == 1 ? "day" : "days"));
        else
            snprintf(label, sizeof label, "No completed %s yet", weekly ? "weeks" : "days");
        text(a, x + w / 2 + 12, y + 22, w / 2 - 12, 13, WHITE, label, true);
    } else {
        snprintf(label, sizeof label, "Today   ·   %s min     /     Current streak   ·   %u %s", amount,
                 now->streak, now->streak == 1 ? "day" : "days");
        text(a, x, y + 25, w, 14, WHITE, label, true);
    }
}

static void replay_list(struct app *a, int x, int y, int w, int kind, const struct replay_rank *r, int n,
                        uint32_t total) {
    if (y + 270 < BAR || y >= a->ui->clip_bottom) return;
    const struct replay_log *l = &a->replay->log;
    char label[96];
    snprintf(label, sizeof label, "Top %s  ·  %u", kind == RB_SONG ? "songs" : kind == RB_ARTIST ? "artists" : "albums",
             total);
    text(a, x, y + 20, w, 18, WHITE, label, true);
    rule_h(a, x, y + 32, w, RULE_SOFT);
    if (!n) text(a, x, y + 64, w, 13, GRAY, "No names recorded", false);
    for (int i = 0; i < n; i++) {
        int top = y + 36 + i * 42;
        if (top + 42 <= BAR || top >= a->ui->clip_bottom) continue;
        const struct replay_song *song = &l->songs[r[i].song];
        int action = kind | (i << 8);
        if (song_id(replay_text(l, song->key)) && !a->offline) {
            feedback(a, REPLAY_ACTION, action, x, top, w, 42, 9);
            reg(a, x, top, w, 42, REPLAY_ACTION, action);
        }
        // Use covers already in memory. Cold entries get a numbered tile.
        const uint32_t *img = NULL;
        if (song->art)
            for (int j = 0; j < ART; j++)
                if (a->covers[j].ready && !strcmp(a->covers[j].url, replay_text(l, song->art))) {
                    img = a->covers[j].pixels;
                    break;
                }
        int tx = x + 42;
        snprintf(label, sizeof label, "%d", i + 1);
        if (img) {
            text_tab(a, x, top + 26, 16, 13, GRAY, label, true);
            tile(a, x + 17, top + 5, 32, 32, 6, 0, img, COVER, 0);
            tx += 17;
        } else {
            box(a, x, top + 5, 32, 32, kind == RB_ARTIST ? 16 : 7, i ? FAINT : LIME);
            text_tab(a, x + 11, top + 26, 18, 14, i ? GRAY : on_accent(LIME), label, true);
        }
        text(a, tx, top + 18, x + w - tx, 14, WHITE, replay_label(l, r + i, kind), true);
        const char *by = kind == RB_ARTIST ? "" : replay_text(l, song->artist_name);
        char detail[280], minutes[32];
        replay_minutes(minutes, sizeof minutes, r[i].seconds);
        if (kind == RB_SONG)
            snprintf(detail, sizeof detail, "%u %s%s%s", r[i].plays, r[i].plays == 1 ? "play" : "plays",
                     *by ? "  ·  " : "", by);
        else if (kind == RB_ARTIST)
            snprintf(detail, sizeof detail, "%s min  ·  %u %s", minutes, r[i].plays, r[i].plays == 1 ? "play" : "plays");
        else
            snprintf(detail, sizeof detail, "%s min%s%s", minutes, *by ? "  ·  " : "", by);
        text(a, tx, top + 35, x + w - tx, 12, GRAY, detail, false);
    }
}

static void replay_bars(struct app *a, int x, int y, int w, const uint64_t *bins, int n) {
    static const char *const days[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    int peak = 0;
    for (int i = 1; i < n; i++) if (bins[i] > bins[peak]) peak = i;
    char title[96], minutes[32];
    replay_minutes(minutes, sizeof minutes, bins[peak]);
    if (n == 7)
        snprintf(title, sizeof title, "Weekdays  ·  %s, %s min", days[peak], minutes);
    else
        snprintf(title, sizeof title, "Local hours  ·  %02d:00, %s min", peak, minutes);
    text(a, x, y + 20, w, 15, WHITE, title, true);
    int step = w / n;
    for (int i = 0; i < n; i++) {
        int h = bins[peak] ? (int)(bins[i] * 57 / bins[peak]) : 0;
        int left = x + i * step;
        box(a, left, y + 90 - h, step - 3, h + 2, 3, i == peak ? LIME : PAINT(TEXT_INK, h ? 105 : 34));
        if (n == 7 || !(i % 4)) {
            char hour[12];
            snprintf(hour, sizeof hour, "%02d", i);
            text(a, left, y + 109, n == 7 ? step : 32, 11, GRAY, n == 7 ? days[i] : hour, false);
        }
    }
}

static void replay_page(struct app *a, int x, int end, int h) {
    struct replay_now now;
    const struct replay_summary *s = replay_current(a, &now);
    int bottom = content_bottom(a, h), w = end - x, height = bottom - BAR;
    if (!s) {
        text(a, x, BAR + 53, w, 22, WHITE, "Replay is unavailable", true);
        text(a, x, BAR + 87, w, 14, GRAY, "Check read access to replay.log in the Pear data folder.", false);
        return;
    }
    bool wide = w >= 790;
    const char *notice = a->replay->notice;
    if (!*notice && a->controls->view.no_history) notice = "Listening history is off. Replay is paused.";
    int heading = *notice ? 110 : 94;
    int body = wide ? 248 : 3 * 254;
    int maximum = clamp((s->sessions ? heading + body + 300 : 350) - height, 0, 2000);
    int offset = scroll_offset(a, maximum, 1, 1), y = BAR + 10 - offset;
    a->ui->clip_top = BAR;
    a->ui->clip_bottom = bottom;
    replay_heading(a, x, end, y, s);
    if (*notice) text(a, x, y + 99, w, 12, GRAY, notice, false);
    y += heading;
    if (s->sessions) {
        replay_totals(a, x, y, w, s);
        replay_goal_row(a, x, y + 113, w, s, &now);
        y += 158;
        int cw = wide ? (w - 44) / 3 : w, dx = wide ? cw + 22 : 0, dy = wide ? 0 : 254;
        replay_list(a, x, y, cw, RB_SONG, s->song, s->nsong, s->songs);
        replay_list(a, x + dx, y + dy, cw, RB_ARTIST, s->artist, s->nartist, s->artists);
        replay_list(a, x + 2 * dx, y + 2 * dy, cw, RB_ALBUM, s->album, s->nalbum, s->albums);
        y += body + 8;
        replay_bars(a, x, y, w * 2 / 5, s->weekday, 7);
        replay_bars(a, x + w * 2 / 5 + 20, y, w * 3 / 5 - 20, s->hour, 24);
    } else {
        box(a, x, y, w, 146, 16, FAINT);
        icon(a, x + 35, y + 34, 28, ICON_CHART, LIME);
        text(a, x + 62, y + 42, w - 76, 21, WHITE, "No listening recorded for this period", true);
        text(a, x + 22, y + 83, w - 44, 14, GRAY, "Replay adds listening time when a song ends or you move on.", false);
        text(a, x + 22, y + 110, w - 44, 14, GRAY, "Earlier history has no dates or listening time.", false);
        replay_goal_row(a, x, y + 159, w, s, &now);
    }
    a->ui->clip_top = a->ui->clip_bottom = 0;
    if (maximum) {
        int thumb = height * height / (height + maximum);
        thumb_bar(a, end + 14, BAR, height, thumb, offset, maximum, 3, GRAY);
    }
}

// Run on demand, between frames. Keep the window's scale, clipping and
// overlay intact and share its font and glyph caches with the PNG.
bool replay_card_draw(struct app *a, uint32_t *rgba) {
    const struct replay_summary *s = replay_current(a, NULL);
    if (!s || !s->sessions || !rgba || !a->ui) return false;
    const struct replay_log *l = &a->replay->log;
    struct graphics *g = a->ui;
    ops_flush(a);
    unsigned width = a->width, height = a->height, scale = a->scale;
    int top = g->clip_top, bottom = g->clip_bottom, zoom = a->controls->view.zoom;
    uint32_t *overlay = a->overlay;
    a->width = REPLAY_CARD_W;
    a->height = REPLAY_CARD_H;
    a->overlay = rgba;
    a->scale = 1;
    a->controls->view.zoom = 100;
    g->clip_top = g->clip_bottom = 0;

    const uint32_t ink = RGBA(246, 249, 238, 255), dim = RGBA(176, 195, 190, 255);
    const uint32_t lime = RGBA(204, 251, 115, 255), ground = RGBA(14, 31, 33, 255);
    const uint32_t mint = RGBA(109, 224, 192, 255), rule = RGBA(57, 76, 73, 255);
    fill_rect(a, 0, 0, REPLAY_CARD_W, REPLAY_CARD_H, ground);
    char period[48], number[48];
    replay_period_name(&s->period, period, sizeof period);
    tile(a, 63, 56, 66, 66, 14, 0, g->logo, 256, 0);
    text(a, 148, 104, 425, 42, ink, "Pear Replay", true);
    int period_w = measure(a, period, period + strlen(period), 34);
    text(a, 1014 - period_w, 102, period_w + 10, 34, dim, period, false);

    // A day's worth of bars is the listener's own pattern, midnight first.
    uint64_t peak = 1;
    for (int i = 0; i < 24; i++) if (s->hour[i] > peak) peak = s->hour[i];
    for (int i = 0; i < 24; i++) {
        int h = 4 + (int)(s->hour[i] * 122 / peak);
        box(a, 65 + 40 * i, 288 - h, 30, h, 10, i < 12 ? mint : lime);
    }
    replay_minutes(number, sizeof number, s->seconds);
    int font = clamp(1110 / (int)strlen(number), 94, 168);
    text_tab(a, 55, 467, 970, font, lime, number, true);
    text(a, 65, 523, 940, 36, ink, "minutes listened", false);
    const char *labels[] = {"Plays", "Artists", "Active days"};
    uint32_t values[] = {s->plays, s->artists, s->days_active};
    for (int i = 0; i < 3; i++) {
        int x = 65 + 323 * i;
        snprintf(number, sizeof number, "%u", values[i]);
        text_tab(a, x, 622, 307, 54, ink, number, true);
        text(a, x, 665, 300, 29, dim, labels[i], false);
    }
    box(a, 65, 712, 950, 2, 0, rule);
    for (int column = 0; column < 2; column++) {
        int x = column ? 556 : 65, n = column ? s->nartist : s->nsong;
        const struct replay_rank *r = column ? s->artist : s->song;
        text(a, x, 789, 450, 39, column ? mint : lime, column ? "Top artists" : "Top songs", true);
        if (!n) text(a, x, 860, 450, 28, dim, "No names recorded", false);
        for (int i = 0; i < n; i++) {
            int y = 854 + i * 84;
            snprintf(number, sizeof number, "%d", i + 1);
            text_tab(a, x, y, 36, 28, column ? mint : lime, number, true);
            text(a, x + 42, y, 405, 32, ink, replay_label(l, r + i, column ? RB_ARTIST : RB_SONG), true);
            if (column) {
                char minutes[32];
                replay_minutes(minutes, sizeof minutes, r[i].seconds);
                snprintf(number, sizeof number, "%s min", minutes);
            } else
                snprintf(number, sizeof number, "%u %s", r[i].plays, r[i].plays == 1 ? "play" : "plays");
            text(a, x + 42, y + 32, 405, 24, dim, number, false);
        }
    }
    box(a, 65, 1252, 950, 2, 0, rule);
    if (s->nalbum) {
        text(a, 65, 1310, 180, 28, mint, "Top album", true);
        text(a, 242, 1310, 771, 28, ink, replay_label(l, s->album, RB_ALBUM), true);
    } else {
        snprintf(number, sizeof number, "Best streak   ·   %u days", s->longest_streak);
        text(a, 65, 1310, 920, 28, mint, number, true);
    }
    ops_flush(a);
    a->overlay = overlay;
    a->width = width;
    a->height = height;
    a->scale = scale;
    a->controls->view.zoom = zoom;
    g->clip_top = top;
    g->clip_bottom = bottom;
    return true;
}
