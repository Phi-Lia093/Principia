#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>

#include "physics.h"
#include "hotkey.h"

/* App-level settings: the static part (window, camera, trails, ui, debug,
 * default_config) is packed in res00.dat as config/static.json; the external,
 * editable part lives in settings.json (cwd, generated on first run): the
 * language item + the hotkey bindings.  Env overrides win:
 * PRINCIPIA_LANG / PRINCIPIA_DEBUG / PRINCIPIA_BENCH / PRINCIPIA_WARP_RATE. */
typedef struct {
    /* game window */
    char window_title[64];
    int window_w, window_h;
    /* camera (initial pose + clamps) */
    double cam_fovy_deg;
    double cam_yaw, cam_pitch;
    double cam_dist_min, cam_dist_max;
    /* trail point budgets (0 = built-in defaults) */
    int history_trail_cap;      /* live ship-history trail, points per body */
    int prediction_cap_total;   /* prediction trail budget shared by all bodies */
    int prediction_cap_min;     /* per-body floor for the prediction cap */
    /* UI defaults (0 = built-in defaults) */
    double ui_history_seconds;      /* ship history window */
    double ui_fire_predict_seconds; /* "fire" prediction horizon */
    bool   ui_show_orbit_labels;    /* Ap/Pe/AN/DN markers + labels shown */
    /* i18n: language code ("" = built-in English); PRINCIPIA_LANG overrides */
    char language[16];
    /* rebindable hotkeys: one SDL_Keycode per HotkeyAction (settings.json) */
    int keys[HK_COUNT];
    /* debug / benchmark (PRINCIPIA_DEBUG / PRINCIPIA_BENCH override) */
    bool debug;
    bool bench;
    double bench_warp_rate;   /* 0 = unset (PRINCIPIA_WARP_RATE overrides) */
    /* default scenario config (--config overrides) */
    char default_config[256];
} Settings;

/* Fill s with the built-in defaults. */
void settings_default(Settings *s);

/* Load config/static.json (static settings) + the external settings.json
 * language item over the defaults.  A missing file is not an error. */
bool settings_load(const char *path, Settings *s);

/* Write the current settings back to `path` (used by the Settings screen).
 * Returns false on error. */
bool settings_save(const char *path, const Settings *s);

typedef struct {
    double horizon_seconds;
    /* The prediction is computed over horizon x this multiple and cached;
     * the display window slides inside the cache while warping, so the
     * prediction line never waits on a recompute.  4x default. */
    double prediction_cache_mult;
    /* Animated time-warp rate ladder, sim-seconds per realtime second.
     * 0 = time frozen; each notch multiplies by ten (10, 100, ...). */
    double warp_rates[16];
    int n_warp_rates;
    double dv_increment;
    /* initial reference frame: body name ("" or "HCI" = Sun-centered) */
    char default_frame[64];
    /* i18n: language code selecting lang/<code>.lang ("" = English) */
    char language[16];
    /* input / camera controls (tunable in the "input" config section) */
    bool orbit_invert_x;       /* drag right -> scene rotates right */
    bool orbit_invert_y;       /* drag up -> scene rotates up */
    double orbit_sensitivity;  /* radians of yaw/pitch per mouse pixel */
    double wheel_zoom_factor;  /* per-notch dolly factor (>1 zooms in) */
    /* maximum animated warp rate (sim-s per real s) during a finite burn
     * (default 10; the burn always runs at >= 1x so it stays visible). */
    double burn_warp_max;
    /* launch altitude above the primary body's surface, m (the sandbox
     * launch screen places launched vehicles in a circular orbit here). */
    double ship_leo_altitude;
} ViewConfig;

/* Load solar_system.json into sys. On success owns bodies + anchor inside sys.
 * Returns false and prints an error on failure. */
bool config_load(const char *path, System *sys, ViewConfig *view);

/* Re-attach spherical-harmonic gravity models to sys->bodies by name (after
 * save_read, whose bodies carry no model pointers).  Bodies without a
 * registered model stay point masses. */
void gravity_models_attach(System *sys);

#endif
