// SPDX-License-Identifier: GPL-3.0-only
// Sing turns the lead vocal down for karaoke. Apple's streams are a finished
// stereo mix with no stems, so the Audio Studio worker estimates the voice as
// what both channels share, only in the voice band, and lowers that.
#pragma once
#include "mix.h"
#include <stdbool.h>
#include <stdint.h>

// One hop is one Studio block. The output trails the input by SING_SIZE
// frames (21 ms at 48 kHz): three hops of overlap and one of peak look-ahead.
enum { SING_SIZE = 1024, SING_HOP = 256, SING_BINS = SING_SIZE / 2 + 1 };
struct sing {
    float window[SING_SIZE], band[SING_BINS];
    struct mix_frame input[SING_SIZE], overlap[SING_SIZE], pending[SING_HOP];
    _Complex float spectrum[SING_SIZE], cross[SING_BINS];
    float left[SING_BINS], right[SING_BINS];
    float target, amount;      // wanted and eased fraction of the centre to remove
    float gain, power_in, power_out, pending_peak;
    float blend;               // 0 plays the input, 1 the processed signal
    int warm;                  // hops until the processed signal is the music
    bool engaged, fresh;
};
void sing_init(struct sing *);
// The level is the Preferences slider, 0 to 100: each step lowers a centred
// voice by 0.4 dB, so the default 15 leaves a guide vocal 6 dB down, 50 takes
// it 20 dB down, and 100 removes the centre in the voice band.
void sing_set(struct sing *, int level);
// The stream was flushed: the next block starts new audio.
void sing_reset(struct sing *);
// Audio thread. Never allocates. Bypassed, it leaves the block untouched.
void sing_run(struct sing *, struct mix_frame block[SING_HOP]);

// The app side. Sing is the vocal reduction switch and level in
// Preferences (cider_vocal_cancel, cider_vocal_level); the microphone beside
// the lyrics and the Audio Studio sheet change the same two settings.
struct app;
void sing_toggle(struct app *);
// The switch changed: start Studio for it, or stop what only it kept.
// A switch that cannot start Studio turns back off; the status says why.
void sing_apply(struct app *);
// Left and Right on the Studio sheet's level row. False elsewhere.
bool sing_nudge(struct app *, int step);
// Drawn procedurally, so the icon atlas stays as it is.
#define ICON_MIC ((enum icon_id)(ICON_COUNT + 1))
