// SPDX-License-Identifier: GPL-3.0-only
#include "keys.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    struct pear_keys k = {0}, copy;
    for (int id = 0; id < CMD_COUNT; id++) {
        assert(!strcmp(keys_label(&k, id), shortcuts[id].shortcut));
        assert(keys_match(&k, shortcuts[id].key, shortcuts[id].mods, false) == id);
        assert(keys_reset(&k, id) == KEYS_SET);
        assert(keys_assign(&k, id, XKB_KEY_F24, 8) == KEYS_SET);
        json_t *obj = keys_save(&k);
        assert(json_object_size(obj) == 1);
        keys_load(&copy, obj);
        assert(keys_match(&copy, XKB_KEY_F24, 8, false) == id);
        json_decref(obj);
        assert(keys_reset(&k, id) == KEYS_SET);
    }
    assert(keys_match(&k, XKB_KEY_space, 0, true) == -1);
    assert(keys_match(&k, XKB_KEY_Left, 1, true) == -1);
    assert(keys_match(&k, XKB_KEY_k, 1, true) == CMD_FIND);
    assert(keys_match(&k, XKB_KEY_q, 1, true) == CMD_QUEUE);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_K, 1) == CMD_FIND);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_v, 1) == KEYS_INVALID);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_Q, 3) == KEYS_INVALID);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_F10, 2) == KEYS_INVALID);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_Return, 1) == KEYS_INVALID);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_a, 2) == KEYS_INVALID);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_Control_L, 0) == KEYS_WAIT);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_Escape, 0) == KEYS_CANCEL);
    assert(keys_assign(&k, CMD_NEXT, XKB_KEY_F17, 0) == KEYS_SET);
    assert(keys_assign(&k, CMD_FIND, XKB_KEY_Right, 1) == KEYS_SET);
    assert(keys_reset(&k, CMD_NEXT) == CMD_FIND);
    assert(keys_match(&k, XKB_KEY_Right, 1, false) == CMD_FIND);
    assert(keys_assign(&k, CMD_PREVIOUS, XKB_KEY_XF86AudioPrev, 0) == KEYS_SET);
    assert(keys_assign(&k, CMD_FIND, XKB_KEY_exclam, 3) == KEYS_SET);
    assert(!strcmp(keys_label(&k, CMD_FIND), "Ctrl+Shift+1"));
    assert(keys_match(&k, XKB_KEY_1, 3, false) == CMD_FIND);
    json_t *obj = keys_save(&k);
    assert(json_object_size(obj) == 3);
    assert(!strcmp(json_string_value(json_object_get(obj, "find")), "Ctrl+Shift+D1"));
    keys_load(&copy, obj);
    json_decref(obj);
    assert(keys_match(&copy, XKB_KEY_exclam, 3, false) == CMD_FIND);
    assert(keys_match(&copy, XKB_KEY_XF86AudioPrev, 0, false) == CMD_PREVIOUS);
    obj = json_string("{\"settings\":\"Alt+,\",\"find\":\"Ctrl+Q\",\"queue\":\"Ctrl+K\","
                      "\"commands\":\"Meta+D4\",\"tools\":\"Ctrl+Ctrl+F1\",\"toggle\":\"A\","
                      "\"room\":\"Ctrl+Alt+M\"}");
    keys_load(&k, obj);
    json_decref(obj);
    assert(keys_match(&k, XKB_KEY_comma, 4, false) == CMD_SETTINGS);
    assert(keys_match(&k, XKB_KEY_k, 1, false) == CMD_QUEUE);
    assert(keys_match(&k, XKB_KEY_q, 1, false) == CMD_FIND);
    assert(keys_match(&k, XKB_KEY_4, 8, false) == CMD_COMMANDS);
    assert(keys_match(&k, XKB_KEY_t, 1, false) == CMD_TOOLS);
    assert(keys_match(&k, XKB_KEY_space, 0, false) == CMD_TOGGLE);
    assert(keys_match(&k, XKB_KEY_m, 5, false) == CMD_MIX);
    assert(keys_match(&k, XKB_KEY_R, 3, false) == CMD_ROOM);
    keys_load(&k, NULL);
    obj = keys_save(&k);
    assert(json_is_object(obj) && json_object_size(obj) == 0);
    json_decref(obj);
    puts("Shortcut capture, conflict detection, desktop profile round-trip and typing safeguards "
         "passed.");
}
