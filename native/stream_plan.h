// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_STREAM_PLAN_H
#define PEAR_STREAM_PLAN_H

#include "app.h"
#include "controls.h"
#include "queue.h"
#include <string.h>

static inline void forget_autoplay(struct app *a) {
    ++a->autoplay_ticket;
    a->autoplay.id[0] = 0;
    a->autoplay.loading = a->autoplay.waiting = false;
    a->autoplay.count = 0;
}

static inline bool autoplay_current(const struct app *a) {
    const struct autoplay_plan *p = &a->autoplay;
    return a->have_song && !a->offline && a->controls && a->controls->view.autoplay &&
           *p->id && p->play == a->play_count && p->epoch == a->snapshot_epoch &&
           !strcmp(p->id, a->current.id) && !strcmp(p->market, a->market) &&
           queue_active(a) && queue_step(a, 1, true) < 0;
}

// Use the same policy for building a lead and consuming it on track change.
static inline int apple_mix_ms(const struct app *a, const struct song *next,
                               bool automatic, bool list, bool suggested) {
    struct mix_options o = a->local.automix;
    if (!next || next->video || next->path || *next->collection || a->current.video ||
        a->current.path || a->speed != 1 || a->repeat == REPEAT_ONE ||
        (suggested && !o.autoplay)) return 0;
    return mix_stream_ms(o, mix_allows(o, automatic, list, a->current.album, next->album),
                         a->current.id, next->id);
}

static inline int planned_fade(const struct app *a) {
    if (!a->local.automix.enabled || !a->local.automix.apple) return 0;
    int i = queue_step(a, 1, true);
    if (i >= 0)
        return apple_mix_ms(a, a->tabs[QUEUE].songs + i, true, a->local.mix_playlist,
                            a->queued && a->queued[i] == Q_AUTO);
    return a->autoplay.count && autoplay_current(a)
               ? apple_mix_ms(a, a->autoplay.songs, true, a->local.mix_playlist, true)
               : 0;
}
#endif
