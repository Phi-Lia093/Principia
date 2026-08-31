#ifndef HOTKEY_H
#define HOTKEY_H

#include <SDL2/SDL.h>

/* Rebindable hotkeys.  The defaults are the classic Principia keys; the
 * Settings screen (and the external settings.json "keys" object) lets the
 * player remap them.  Each action stores one SDL_Keycode; a secondary
 * default key (hk_alt_default) also works while the binding is still the
 * default (Right + '>', both Shifts, Left + '<', ...).  Once the player
 * rebinds an action, the old secondary key stops working. */

typedef enum {
    HK_RCS_FWD = 0,     /* W            RCS +forward / +thrust */
    HK_RCS_BACK,        /* S            RCS -forward */
    HK_RCS_LEFT,        /* A            RCS +left */
    HK_RCS_RIGHT,       /* D            RCS +right */
    HK_RCS_UP,          /* Shift        RCS +up / throttle +5% (FIRE mode) */
    HK_RCS_DOWN,        /* Ctrl         RCS -up / throttle -5% (FIRE mode) */
    HK_MODE_TOGGLE,     /* R            FIRE <-> RCS mode */
    HK_WARP_UP,         /* > / Right    warp faster */
    HK_WARP_DOWN,       /* < / Left     warp slower */
    HK_PANEL_MAIN,      /* M            toggle the main control panel */
    HK_PAUSE,           /* Esc          sandbox pause / death reload */
    HK_THROTTLE_MAX,    /* Z            throttle 100% */
    HK_THROTTLE_CUT,    /* X            throttle 0% */
    HK_QUICK_SAVE,      /* F5           quick save (latest savepoint) */
    HK_QUICK_LOAD,      /* F9           save + restart */
    HK_MENU_BACK,       /* Esc          menu screens: back / quit */
    HK_CHAL_PREV,       /* Left / <     campaign modal: previous page */
    HK_CHAL_NEXT,       /* Right / >    campaign modal: next page */
    HK_COUNT
} HotkeyAction;

/* The primary default keycode for an action. */
int hk_default(HotkeyAction a);

/* A secondary default keycode that also works while the binding is still the
 * default (0 = none). */
int hk_alt_default(HotkeyAction a);

/* A short display name for a keycode ("W", "F5", "Esc", ">", ...). */
const char *hk_key_name(int sym);

/* settings.json field name for an action ("rcs_fwd", "warp_up", ...). */
const char *hk_json_name(HotkeyAction a);

/* lang.c key for the Settings-screen label of an action ("hk_rcs_fwd"). */
const char *hk_lang_name(HotkeyAction a);

#endif /* HOTKEY_H */
