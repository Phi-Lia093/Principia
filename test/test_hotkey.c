/* test_hotkey.c - unit tests for the rebindable-hotkey module (hotkey.c)
 * and its Settings integration (config.c settings_load/settings_save).
 *
 * Checks: every action has a valid default keycode; the secondary-default
 * key contract (alt works only while the binding is the default); key-name
 * formatting; the settings.json round trip (a custom binding survives
 * save+load, untouched actions keep their defaults); and the JSON field
 * names. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "hotkey.h"

static int g_fail = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);             \
            g_fail++;                                                        \
        }                                                                    \
    } while (0)

int main(void) {
    /* Every action has a usable default key. */
    for (int a = 0; a < HK_COUNT; a++)
        CHECK(hk_default((HotkeyAction)a) != 0,
              "every action needs a default keycode");
    /* Out-of-range guards. */
    CHECK(hk_default((HotkeyAction)-1) == 0, "negative action -> 0");
    CHECK(hk_default((HotkeyAction)HK_COUNT) == 0, "too-large action -> 0");
    CHECK(hk_key_name(0) != NULL, "key name never NULL");
    CHECK(hk_json_name((HotkeyAction)HK_COUNT) != NULL, "json name guard");

    /* Key names: letters uppercase, specials readable. */
    CHECK(strcmp(hk_key_name(SDLK_w), "W") == 0, "letter name uppercased");
    CHECK(strcmp(hk_key_name(SDLK_ESCAPE), "Esc") == 0, "Esc name");
    CHECK(strcmp(hk_key_name(SDLK_F5), "F5") == 0, "F5 name");
    CHECK(strcmp(hk_key_name(SDLK_RIGHT), "Right") == 0, "Right name");
    CHECK(strcmp(hk_key_name(SDLK_LSHIFT), "Shift") == 0, "Shift name");
    CHECK(strcmp(hk_key_name(SDLK_GREATER), ">") == 0, "> name");

    /* Secondary-default contract: the alt key is present for the pairings
     * (Shift, Ctrl, warp >/Right, </Left, chal Left/<, Right/>). */
    CHECK(hk_alt_default(HK_RCS_UP) == SDLK_RSHIFT, "shift alt");
    CHECK(hk_alt_default(HK_RCS_DOWN) == SDLK_RCTRL, "ctrl alt");
    CHECK(hk_alt_default(HK_WARP_UP) == SDLK_RIGHT, "warp up alt");
    CHECK(hk_alt_default(HK_WARP_DOWN) == SDLK_LEFT, "warp down alt");
    CHECK(hk_alt_default(HK_PAUSE) == 0, "pause has no alt");

    /* Settings round trip: default settings, rebind warp_up to P, save,
     * reload into a fresh Settings, check the custom value + defaults. */
    Settings s;
    settings_default(&s);
    CHECK(s.keys[HK_RCS_FWD] == hk_default(HK_RCS_FWD), "default fwd");
    CHECK(s.keys[HK_QUICK_SAVE] == SDLK_F5, "default quick save");

    s.keys[HK_WARP_UP] = SDLK_p;
    const char *path = "/tmp/principia_hotkey_test.json";
    remove(path);
    CHECK(settings_save(path, &s), "save settings");
    Settings s2;
    settings_default(&s2);
    CHECK(settings_load(path, &s2), "load settings");
    CHECK(s2.keys[HK_WARP_UP] == SDLK_p, "custom binding survives");
    CHECK(s2.keys[HK_RCS_FWD] == hk_default(HK_RCS_FWD), "other keeps default");
    CHECK(s2.keys[HK_PAUSE] == hk_default(HK_PAUSE), "pause keeps default");
    remove(path);

    /* JSON field names are stable identifiers. */
    CHECK(strcmp(hk_json_name(HK_RCS_FWD), "rcs_fwd") == 0, "json rcs_fwd");
    CHECK(strcmp(hk_json_name(HK_QUICK_LOAD), "quick_load") == 0,
          "json quick_load");

    if (g_fail == 0)
        printf("TEST-HOTKEY PASS\n");
    else
        printf("TEST-HOTKEY FAIL (%d)\n", g_fail);
    return g_fail ? 1 : 0;
}
