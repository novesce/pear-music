// SPDX-License-Identifier: GPL-3.0-only
// Sound Check: even out loudness between songs, as Apple does. Apple's
// stream states each song's programme loudness in its init segment: an
// ISO/IEC 14496-12 LoudnessBaseBox (tlou for the track, alou for the album)
// under moov/trak/udta/ludt. Pear turns that into one gain per song on the
// ordinary player volume. The audio itself is never processed.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>

// Whatever a song states, it is cut by at most 12 dB and raised by at most 6.
#define LEVEL_CUT (-12.0)
#define LEVEL_BOOST 6.0

static inline int level_nibble(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                          : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// Programme loudness in LKFS of a tlou or alou box, given as the hex of its
// payload (the box without its 8-byte header). Only the entry for the plain
// mix counts: no EQ, downmix or DRC set. NAN when there is none. No master
// reaches 0 LKFS, so callers can keep 0 for "not known".
static inline double level_parse(const char *hex) {
    uint8_t b[128];
    size_t n = 0, p = 4;
    if (!hex) return NAN;
    for (; hex[0] && hex[1] && n < sizeof b; hex += 2) {
        int high = level_nibble(hex[0]), low = level_nibble(hex[1]);
        if (high < 0 || low < 0) return NAN;
        b[n++] = (uint8_t)(high << 4 | low);
    }
    // A FullBox header, then version 0 or 1 of the box. Flags must be 0.
    if (*hex || n < 4 || b[0] > 1 || b[1] || b[2] || b[3]) return NAN;
    int version = b[0], count = 1;
    if (version && p < n) count = b[p++] & 0x3f;
    for (int i = 0; i < count; i++) {
        int eq = 0;
        if (version) {
            if (p >= n) return NAN;
            eq = b[p++] & 0x3f;
        }
        // 3 reserved bits, downmix_ID (7), DRC_set_ID (6), sample and true
        // peak (12 + 12), true peak system and reliability, then the count.
        if (p + 7 > n) return NAN;
        int ids = b[p] << 8 | b[p + 1], measurements = b[p + 6];
        p += 7;
        if (p + 3 * (size_t)measurements > n) return NAN;
        for (int k = 0; k < measurements; k++, p += 3)
            // Method 1 is programme loudness: -57.75 LKFS in steps of 0.25.
            if (!eq && !(ids & 0x1fff) && b[p] == 1 && b[p + 1] < 231) return -57.75 + b[p + 1] * .25;
    }
    return NAN;
}

// The normalization targets Preferences offers, in LKFS (the same as LUFS).
static inline double level_target(int choice) {
    return choice <= 0 ? -16 : choice == 1 ? -14 : -11;
}

// The gain in dB that brings a song of this loudness to the target. A song
// without a stated loudness (NAN or 0) keeps its level.
static inline double level_gain_db(double lkfs, double target) {
    if (!isfinite(lkfs) || lkfs >= 0 || !isfinite(target)) return 0;
    return fmax(LEVEL_CUT, fmin(target - lkfs, LEVEL_BOOST));
}

// The volume for the player: the slider's level times the song's gain. The
// page cannot play above full volume, so a boost stops there and never clips.
static inline double level_volume(double volume, double gain_db) {
    if (!isfinite(volume) || volume <= 0) return 0;
    if (!isfinite(gain_db)) gain_db = 0;
    gain_db = fmax(LEVEL_CUT, fmin(gain_db, LEVEL_BOOST));
    return fmin(1, volume * pow(10, gain_db / 20));
}
