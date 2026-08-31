#include "hotkey.h"

#include <stdio.h>

/* Defaults: primary key, secondary key (0 = none).  The secondary key only
 * works while the binding is still the default (hk_alt_default's contract). */
static const struct { int def; int alt; } k_def[HK_COUNT] = {
    [HK_RCS_FWD]  = { SDLK_w,          0 },
    [HK_RCS_BACK] = { SDLK_s,          0 },
    [HK_RCS_LEFT] = { SDLK_a,          0 },
    [HK_RCS_RIGHT]= { SDLK_d,          0 },
    [HK_RCS_UP]   = { SDLK_LSHIFT,     SDLK_RSHIFT },
    [HK_RCS_DOWN] = { SDLK_LCTRL,      SDLK_RCTRL },
    [HK_MODE_TOGGLE] = { SDLK_r,       0 },
    [HK_WARP_UP]  = { SDLK_GREATER,    SDLK_RIGHT },
    [HK_WARP_DOWN]= { SDLK_LESS,       SDLK_LEFT },
    [HK_PANEL_MAIN] = { SDLK_m,        0 },
    [HK_PAUSE]    = { SDLK_ESCAPE,     0 },
    [HK_THROTTLE_MAX] = { SDLK_z,      0 },
    [HK_THROTTLE_CUT] = { SDLK_x,      0 },
    [HK_QUICK_SAVE] = { SDLK_F5,       0 },
    [HK_QUICK_LOAD] = { SDLK_F9,       0 },
    [HK_MENU_BACK]= { SDLK_ESCAPE,     0 },
    [HK_CHAL_PREV]= { SDLK_LEFT,       SDLK_LESS },
    [HK_CHAL_NEXT]= { SDLK_RIGHT,      SDLK_GREATER },
};

static const char *const k_json[HK_COUNT] = {
    "rcs_fwd", "rcs_back", "rcs_left", "rcs_right", "rcs_up", "rcs_down",
    "mode_toggle", "warp_up", "warp_down", "panel_main",
    "pause", "throttle_max", "throttle_cut",
    "quick_save", "quick_load", "menu_back", "chal_prev", "chal_next",
};

static const char *const k_lang[HK_COUNT] = {
    "hk_rcs_fwd", "hk_rcs_back", "hk_rcs_left", "hk_rcs_right", "hk_rcs_up",
    "hk_rcs_down", "hk_mode_toggle", "hk_warp_up", "hk_warp_down",
    "hk_panel_main", "hk_pause",
    "hk_throttle_max", "hk_throttle_cut", "hk_quick_save", "hk_quick_load",
    "hk_menu_back", "hk_chal_prev", "hk_chal_next",
};

int hk_default(HotkeyAction a) {
    if (a < 0 || a >= HK_COUNT) return 0;
    return k_def[a].def;
}

int hk_alt_default(HotkeyAction a) {
    if (a < 0 || a >= HK_COUNT) return 0;
    return k_def[a].alt;
}

const char *hk_json_name(HotkeyAction a) {
    if (a < 0 || a >= HK_COUNT) return "?";
    return k_json[a];
}

const char *hk_lang_name(HotkeyAction a) {
    if (a < 0 || a >= HK_COUNT) return "?";
    return k_lang[a];
}

/* A small internal key-name table (no SDL_GetKeyName call: hotkey.c links
 * into the headless test binaries, which do not link the SDL library). */
static const struct { int sym; const char *name; } k_names[] = {
    { SDLK_ESCAPE, "Esc" },      { SDLK_RETURN, "Enter" },
    { SDLK_KP_ENTER, "Enter" },  { SDLK_SPACE, "Space" },
    { SDLK_TAB, "Tab" },         { SDLK_BACKSPACE, "Backspace" },
    { SDLK_LSHIFT, "Shift" },    { SDLK_RSHIFT, "Shift" },
    { SDLK_LCTRL, "Ctrl" },      { SDLK_RCTRL, "Ctrl" },
    { SDLK_LALT, "Alt" },        { SDLK_RALT, "Alt" },
    { SDLK_UP, "Up" },           { SDLK_DOWN, "Down" },
    { SDLK_LEFT, "Left" },       { SDLK_RIGHT, "Right" },
    { SDLK_INSERT, "Insert" },   { SDLK_DELETE, "Del" },
    { SDLK_HOME, "Home" },       { SDLK_END, "End" },
    { SDLK_PAGEUP, "PgUp" },     { SDLK_PAGEDOWN, "PgDn" },
    { SDLK_LESS, "<" },          { SDLK_GREATER, ">" },
    { SDLK_MINUS, "-" },         { SDLK_EQUALS, "=" },
    { SDLK_COMMA, "," },         { SDLK_PERIOD, "." },
    { SDLK_SLASH, "/" },         { SDLK_BACKSLASH, "\\" },
    { SDLK_SEMICOLON, ";" },     { SDLK_QUOTE, "'" },
    { SDLK_LEFTBRACKET, "[" },   { SDLK_RIGHTBRACKET, "]" },
    { SDLK_BACKQUOTE, "`" },
    { SDLK_F1, "F1" },           { SDLK_F2, "F2" },
    { SDLK_F3, "F3" },           { SDLK_F4, "F4" },
    { SDLK_F5, "F5" },           { SDLK_F6, "F6" },
    { SDLK_F7, "F7" },           { SDLK_F8, "F8" },
    { SDLK_F9, "F9" },           { SDLK_F10, "F10" },
    { SDLK_F11, "F11" },         { SDLK_F12, "F12" },
};

const char *hk_key_name(int sym) {
    if (sym < 0) return "?";
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++)
        if (k_names[i].sym == sym) return k_names[i].name;
    /* Printable ASCII keys (SDL2 keycodes == ASCII for these). */
    if (sym >= 'a' && sym <= 'z') {
        static char buf[2];
        buf[0] = (char)(sym - 'a' + 'A');
        buf[1] = 0;
        return buf;
    }
    if (sym >= 32 && sym <= 126) {
        static char buf[2];
        buf[0] = (char)sym;
        buf[1] = 0;
        return buf;
    }
    static char fallback[16];
    snprintf(fallback, sizeof(fallback), "Key%d", sym);
    return fallback;
}
