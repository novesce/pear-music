// SPDX-License-Identifier: GPL-3.0-only
// Sound Check: Apple's loudness boxes, the bounded song gain and the
// player volume it produces.
#include "../level.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

static bool near(double a, double b) { return fabs(a - b) < 1e-9; }

int main(void) {
    // tlou and alou payloads as Apple's stereo and headphone streams state them.
    assert(near(level_parse("0100000001000000"
                            "2a325a23" "05" "01be23" "03c613" "04cd13" "05ca13" "061713"),
                -10.25));
    assert(near(level_parse("010000000100000028d28c230501a22303af1304bb1305b313061f13"), -17.25));
    assert(near(level_parse("010000000100000028c28c230501c32303ca1304d11305cd13061313"), -9));
    assert(near(level_parse("0100000001000000296296230501a92303b11304be1305b613061600"), -15.5));
    // Upper-case hex and a version 0 box, which has no count or EQ byte.
    assert(near(level_parse("01000000010000002A029E230501B72303BC1304C41305C013061413"), -12));
    assert(near(level_parse("00000000" "0000" "2a325a23" "01" "01c023"), -9.75));
    // Only the plain mix counts: a downmix or DRC entry first is skipped.
    assert(near(level_parse("01000000" "02"
                            "00" "0040" "2a325a23" "01" "01a023"  // downmix 1
                            "00" "0000" "2a325a23" "02" "06171301b423"),
                -12.75));
    assert(isnan(level_parse("01000000" "01" "00" "0001" "2a325a23" "01" "01a023"))); // DRC set 1
    assert(isnan(level_parse("01000000" "01" "03" "0000" "2a325a23" "01" "01a023"))); // EQ set 3
    // A box without programme loudness, or a broken one, states nothing.
    assert(isnan(level_parse("0100000001000000" "2a325a23" "02" "03c613" "061713")));
    assert(isnan(level_parse("0100000001000000" "2a325a23" "05" "01be23")));  // cut short
    assert(isnan(level_parse("0100000001000000" "2a325a")));
    assert(isnan(level_parse("02000000" "0000" "2a325a23" "01" "01c023")));    // unknown version
    assert(isnan(level_parse("00000001" "0000" "2a325a23" "01" "01c023")));    // flags set
    assert(isnan(level_parse("0100000001000000" "2a325a23" "01" "01be2")));    // odd length
    assert(isnan(level_parse("0100000001000000" "2a325a23" "01" "01bg23")));   // not hex
    assert(isnan(level_parse("")) && isnan(level_parse(NULL)) && isnan(level_parse("010000")));
    char huge[600];
    for (int i = 0; i < 599; i++)
        huge[i] = '0';
    huge[599] = 0;
    assert(isnan(level_parse(huge)));
    // A stated loudness at or above 0 LKFS is no real master: 0 means unknown.
    assert(isnan(level_parse("00000000" "0000" "2a325a23" "01" "01e723")));
    assert(near(level_parse("00000000" "0000" "2a325a23" "01" "01e623"), -.25));
    // The three targets Preferences offers: -16, -14 and -11 LKFS.
    assert(level_target(0) == -16 && level_target(1) == -14 && level_target(2) == -11);
    assert(level_target(-5) == -16 && level_target(9) == -11);
    // Every song moves to the target, within -12 and +6 dB.
    assert(near(level_gain_db(-10.25, -16), -5.75));
    assert(near(level_gain_db(-10.25, -14), -3.75));
    assert(near(level_gain_db(-10.25, -11), -.75));
    assert(near(level_gain_db(-17.25, -16), 1.25));
    assert(near(level_gain_db(-16, -16), 0));
    assert(near(level_gain_db(-2, -16), LEVEL_CUT) && near(level_gain_db(-.25, -16), LEVEL_CUT));
    assert(near(level_gain_db(-35, -16), LEVEL_BOOST) && near(level_gain_db(-57.75, -11), LEVEL_BOOST));
    // Unknown loudness (NAN, or 0 as Pear keeps it) leaves the level alone.
    assert(level_gain_db(NAN, -16) == 0 && level_gain_db(INFINITY, -16) == 0);
    assert(level_gain_db(0, -16) == 0 && level_gain_db(3, -14) == 0 && level_gain_db(-9, NAN) == 0);
    // The player volume: the slider times the gain, never above full volume.
    assert(near(level_volume(.7, 0), .7));
    assert(near(level_volume(.7, -6), .7 * pow(10, -.3)));
    assert(near(level_volume(.5, 6), .5 * pow(10, .3)));
    assert(level_volume(1, 6) == 1 && level_volume(.9, 3) == 1);
    assert(near(level_volume(1, -40), pow(10, LEVEL_CUT / 20)));
    assert(near(level_volume(1, 40), 1) && near(level_volume(.25, 40), .25 * pow(10, LEVEL_BOOST / 20)));
    assert(level_volume(0, 6) == 0 && level_volume(-1, 0) == 0 && level_volume(NAN, 0) == 0);
    assert(near(level_volume(.6, NAN), .6));
    // Louder songs always end up quieter than softer ones before levelling.
    double loud = level_volume(.7, level_gain_db(-9, -14)), soft = level_volume(.7, level_gain_db(-17.25, -14));
    assert(loud < soft && soft <= 1);
    puts("level: ok");
    return 0;
}
