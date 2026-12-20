// SPDX-License-Identifier: GPL-3.0-only
// Unit test for REA-generated Cider v4.1.0 UI options (native/cider_options_gen.h).
#include <assert.h>
#include <jansson.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "preferences.h"
#define PEAR_CIDER_OPTIONS_IMPL
#include "cider_options_gen.h"

int main(void) {
    struct preferences p;
    memset(&p, 0, sizeof p);
    cider_options_defaults(&p);
    assert(p.cider_warn_queue == true);
    assert(p.cider_prompt_close == false);
    assert(p.cider_normalization == true);
    assert(p.cider_norm_lufs == 1); // -14 LUFS
    assert(p.cider_crossfade == false);
    assert(p.cider_crossfade_sec == 5);
    assert(p.cider_vocal_level == 15);
    assert(p.cider_aura == true);
    assert(p.cider_sidebar_profile == true);
    assert(p.cider_quick_actions == true);
    assert(p.cider_discord_clear_pause == true);

    // Tab switching, boolean toggle, choice selection, and slider clamping.
    assert(cider_options_action(&p, PR_CO_TAB + 2) && p.cider_opt_tab == 2);
    assert(cider_options_action(&p, PR_CO_CROSSFADE) && p.cider_crossfade == true);
    assert(cider_options_action(&p, PR_CO_APPEARANCE + 1) && p.cider_appearance == 1);
    assert(cider_options_action(&p, PR_CO_BAR_VIS + 3) && p.cider_bar_vis == 3);
    int lo = 0, hi = 0;
    assert(cider_options_is_slider(PR_CO_CROSSFADE_SEC, &lo, &hi) && lo == 1 && hi == 12);
    assert(cider_options_adjust(&p, PR_CO_CROSSFADE_SEC, 99) && p.cider_crossfade_sec == 12);
    assert(cider_options_adjust(&p, PR_CO_CROSSFADE_SEC, -3) && p.cider_crossfade_sec == 1);
    assert(cider_options_adjust(&p, PR_CO_CROSSFADE_SEC, 8) && p.cider_crossfade_sec == 8);
    assert(cider_options_adjust(&p, PR_CO_VOCAL_LEVEL, 65) && p.cider_vocal_level == 65);

    // Flat JSON round-trip.
    json_t *saved = json_object();
    cider_options_write(&p, saved);
    struct preferences q;
    memset(&q, 0, sizeof q);
    cider_options_defaults(&q);
    cider_options_read(&q, saved);
    json_decref(saved);
    assert(q.cider_crossfade == true);
    assert(q.cider_crossfade_sec == 8);
    assert(q.cider_appearance == 1);
    assert(q.cider_bar_vis == 3);
    assert(q.cider_vocal_level == 65);

    // Nested Cider v4.1.0 native config JSON import.
    json_error_t err;
    json_t *cider_cfg = json_loads(
        "{\"audio\":{\"crossfade\":{\"enabled\":true,\"durationSec\":9},"
        "\"normalizationTargetLufs\":-11,\"vocalCancellation\":{\"enabled\":true,\"level\":0.42}},"
        "\"visual\":{\"appearance\":\"light\",\"aura\":false,\"immersive\":{\"backgroundType\":\"spectrum\"}},"
        "\"components\":{\"PlayerBarVisualizer\":{\"Look\":\"wave\"}},"
        "\"casting\":{\"chromecast\":{\"lyrics\":true}}}",
        0, &err);
    assert(cider_cfg != NULL);
    struct preferences r;
    memset(&r, 0, sizeof r);
    cider_options_defaults(&r);
    cider_options_read(&r, cider_cfg);
    json_decref(cider_cfg);
    assert(r.cider_crossfade == true && r.cider_crossfade_sec == 9);
    assert(r.cider_norm_lufs == 2);
    assert(r.cider_vocal_cancel == true && r.cider_vocal_level == 42);
    assert(r.cider_appearance == 1 && r.cider_aura == false);
    assert(r.cider_imm_bg == 3 && r.cider_bar_vis == 2);
    assert(r.cider_cast_lyrics == true);

    printf("cider_options REA-generated C11 test passed (%d options across %d tabs).\n",
           CIDER_OPT_COUNT, CIDER_OPT_TABS);
    return 0;
}
