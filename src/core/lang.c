#include "lang.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vfs.h"

/* ------------------------------------------------------------------ */
/* Built-in English table: the default language, and the canonical key */
/* list.  lang/en_us.lang mirrors it (a text file translators can edit */
/* instead of C).                                                      */
/* ------------------------------------------------------------------ */
typedef struct { const char *key; const char *text; } LangEntry;

static const LangEntry en_us[] = {
    { "title_main",      "Principia" },
    { "lbl_warp",        "WARP %s" },
    { "lbl_pred_ship",   "SHIP PRED %s" },
    { "lbl_body_pred",   "BODY PRED %s" },
    { "lbl_history",     "SHIP HISTORY" },
    { "lbl_orbit_labels", "ORBIT LABELS" },
    { "lbl_orbit_labels_on", "on" },
    { "lbl_orbit_labels_off", "off" },
    { "lbl_burn_offset", "BURN OFFSET" },
    { "lbl_fire_predict", "FIRE PREDICT" },
    { "lbl_burn_plot",   "BURN PLOT %s ▾" },
    { "fire_frame_warn", "⚠ Burn directions are in %s, but the view is in %s." },
    { "lbl_plan_nodes",  "NODES" },
    { "st_node_detail",  "Node %d - T+%.0fs, |Δv| %.0f m/s%s" },
    { "st_node_anom",    " (anomalous)" },
    { "st_no_nodes",     "no nodes" },
    { "btn_save",        "SAVE" },
    { "btn_load",        "LOAD" },
    { "msg_saved",       "Saved to saves/quick.json" },
    { "msg_loaded",      "Loaded (restarting)" },
    { "btn_insert_node", "INSERT NODE" },
    { "btn_del_node",    "DELETE NODE" },
    { "btn_auto_burn",   "AUTO BURN" },
    { "st_auto_burn_warp", "Auto burn: warping to node…" },
    { "st_auto_burn_fire", "Auto burn: burning" },
    { "msg_auto_burn_arm", "Auto burn armed (warping to node)" },
    { "msg_auto_burn_na",  "No maneuver node to execute" },
    { "msg_auto_burn_done","Auto burn complete" },
    { "msg_node_inserted", "Node inserted at T+%.0fs" },
    { "msg_node_deleted",  "Node deleted" },
    { "lbl_opt_target", "OPTIMIZE (%s)" },
    { "lbl_opt_target_body", "target: %s" },
    { "opt_body_auto",   "auto (parent)" },
    { "st_opt_pe_now",  "Current Pe: %.0f km" },
    { "st_opt_inc_now", "Current inclination: %.1f deg" },
    { "st_opt_na",      "no analysis" },
    { "btn_opt_pe", "Periapsis alt." },
    { "btn_opt_inc", "Inclination" },
    { "lbl_opt_alt", "Target periapsis altitude" },
    { "lbl_opt_inc_deg", "Target inclination" },
    { "btn_opt_go", "OPTIMIZE" },
    { "btn_opt_cancel", "CANCEL" },
    { "msg_opt_started", "Optimizing node..." },
    { "msg_opt_done", "Optimization done" },
    { "msg_opt_no_improve", "Optimization found no improvement" },
    { "lbl_plot_frame",  "Burn-plot frame (Δv axes)" },
    { "lbl_dv_axes_hint","Δv: T prograde / N / B (right-handed)" },
    { "lbl_dv_t",        "\xCE\x94v tangent" },
    { "lbl_dv_n",        "\xCE\x94v normal" },
    { "lbl_dv_b",        "\xCE\x94v binormal" },
    { "lbl_reference_frame", "Reference frame" },
    { "btn_firing",      "MANEUVER" },
    { "btn_frame",       "FRAME" },
    { "btn_ok",          "OK" },
    { "btn_cancel",      "Cancel" },
    { "btn_yes",         "Yes" },
    { "btn_no",          "No" },
    { "btn_rename",      "Rename" },
    { "btn_delete",      "Delete" },
    { "sp_save_title",   "Save savepoint" },
    { "sp_name_hint",    "savepoint name..." },
    { "sp_load_title",   "Load savepoint" },
    { "dlg_rename_title","Rename world:" },
    { "dlg_del_title",   "Delete world \"%s\"?" },
    { "msg_burns_count", "burns executed: %d" },
    { "msg_warp_arrived", "Warp target reached" },
    { "msg_warp_cancelled", "Warp cancelled" },
    { "msg_warp_na", "No reachable warp target (open orbit / no maneuver)" },
    { "fmt_clock",       "T+%02dd %02dh %02dm %02ds" },
    { "fmt_rel_time",    "%s%dd %02d:%02d:%02d" },
    { "unit_s",          "s" },
    { "unit_ms",         "m/s" },
    { "unit_ms_speed",   "%.1f m/s" },
    { "unit_kms",        "%.2f km/s" },
    { "unit_m",          "%.0f m" },
    { "unit_m_lbl",      "m" },
    { "unit_km",         "%.1f km" },
    { "unit_mm",         "%.1f Mm" },
    { "unit_gm",         "%.2f Gm" },
    { "unit_year",       "%.0f y" },
    { "unit_month",      "%.0f mo" },
    { "unit_day",        "%.0f d" },
    { "unit_hour",       "%.0f h" },
    { "unit_min",        "%.0f m" },
    { "unit_sec",        "%.0f s" },
    { "lbl_ap",          "Ap" },
    { "lbl_pe",          "Pe" },
    { "lbl_an",          "AN" },
    { "lbl_dn",          "DN" },
    { "lbl_alt",         "alt  %s" },
    { "lbl_rel_time",    "t    %s" },
    { "lbl_speed",       "|v|  %s" },
    { "lbl_sim_clock",   "at   %s" },
    { "lbl_ecliptic",    "Ecliptic" },
    { "lbl_node_angle",  "inc  %s" },
    { "lbl_node_vn",     "vN   %s" },
    /* Panel / OS-window titles (title_orbit must match lang/en_us.lang). */
    { "title_orbit",     "Orbit analysis" },
    { "title_firing",    "Maneuver" },
    { "title_frame",     "Frame" },
    { "title_ass",       "A.S.S." },
    { "title_warp",      "Warp" },
    /* A.S.S. panel (manual-burn steering). */
    { "lbl_ass_hint",    "SAS targets - the reaction wheel steers the nose" },
    { "st_ass_steer",    "Steering: %s" },
    /* A.S.S. panel: SAS targets + manual-burn steering. */
    { "lbl_sas_hint",    "The reaction wheel steers the nose; thrust follows it" },
    /* WARP panel (smart "warp to"). */
    { "lbl_warp_target", "Warp to" },
    { "lbl_warp_pe",     "Periapsis (PE)" },
    { "lbl_warp_ap",     "Apoapsis (AP)" },
    { "lbl_warp_an",     "Ascending node (AN)" },
    { "lbl_warp_dn",     "Descending node (DN)" },
    { "lbl_warp_node",   "Maneuver node" },
    { "st_warp_to",      "Warping to %s" },
    { "st_warp_eta",     "ETA %s" },
    { "st_warp_rate",    "rate x%.0f" },
    { "st_warp_idle",    "Standby" },
    /* HUD readouts (render.c). */
    { "hud_ap",          "Ap %s" },
    { "hud_pe",          "Pe %s" },
    { "hud_inc",         "Inc %.1f°" },
    { "hud_vel_ci",      "%s-CI %s" },
    { "hud_vel_fix",     "%s-CxF %s" },
    { "unit_hud_gm",     "%.2f Gm" },
    { "unit_hud_mm",     "%.0f Mm" },
    { "unit_hud_km",     "%.0f km" },
    /* Reference-frame names (frame.c frame_name), shown in the HUD + UI.
     * Reference (the KSP adapter) style: xCI = "<Name>-Centred Inertial",
     * xCO = "<Name>\u2013<Parent>\u2013Orbit", xCxF = "<Name>-Centred
     * <Name>-Fixed" (ECEF), Lagrange = "<Parent>\u2013<Name> Lagrange". */
    { "fmt_frame_hci",   "HCI - Sun-centred inertial" },
    { "fmt_frame_bci",   "%sCI - %s-Centred Inertial" },
    { "fmt_frame_orb",   "%s%sO - %s\xE2\x80\x93%s\xE2\x80\x93Orbit" },
    { "fmt_frame_orb_none", "ORB - orbital (no parent)" },
    { "fmt_frame_lpoint", "%s%sL%d - %s\xE2\x80\x93%s Lagrange %d" },
    { "fmt_frame_lpoint_none", "L%d (synodic)" },
    { "fmt_frame_fixed", "%sC%sF - %s-Centred %s-Fixed" },
    /* Readout fallbacks and unit formats (ui.cpp). */
    { "lbl_na",          "n/a" },
    { "fmt_dur_d",       "%dd %02d:%02d:%02d" },
    { "unit_kms3",       "%.3f km/s" },
    { "fmt_vec_m",       "(%.2e, %.2e, %.2e) m" },
    { "fmt_vec_ms",      "(%.2e, %.2e, %.2e) m/s" },
    /* Orbit analysis panel (en_us.lang mirrors these). */
    { "btn_orbit",       "ORBIT" },
    { "btn_ass",         "A.S.S." },
    { "btn_warp",        "WARP" },
    { "btn_refresh",     "REFRESH" },
    { "btn_auto",        "AUTO" },
    { "btn_warp_go",     "Warp To" },
    { "btn_warp_cancel", "Cancel" },
    { "lbl_orbit_body",  "Body" },
    { "lbl_orbit_center", "Centre" },
    { "opt_frame_center", "Current frame centre" },
    { "st_orbit_pending", "Choose a body and press REFRESH" },
    { "st_orbit_none",   "No orbit at this state" },
    { "st_orbit_elliptic", "Elliptical orbit" },
    { "st_orbit_circular", "Circular orbit" },
    { "st_orbit_hyperbolic", "Hyperbolic (unbound)" },
    { "lbl_orbit_a",     "Semi-major axis" },
    { "lbl_orbit_e",     "Eccentricity" },
    { "lbl_orbit_i",     "Inclination" },
    { "lbl_orbit_raan",  "RAAN" },
    { "lbl_orbit_argp",  "Arg. of periapsis" },
    { "lbl_orbit_lop",   "Long. of periapsis" },
    { "lbl_orbit_u",     "Arg. of latitude" },
    { "lbl_orbit_pe",    "Periapsis" },
    { "lbl_orbit_ap",    "Apoapsis" },
    { "lbl_orbit_period", "Period" },
    { "lbl_orbit_nu",    "True anomaly" },
    { "lbl_orbit_E",     "Eccentric anomaly" },
    { "lbl_orbit_M",     "Mean anomaly" },
    { "lbl_orbit_tpe",   "Time to periapsis" },
    { "lbl_orbit_tap",   "Time to apoapsis" },
    { "lbl_orbit_h",     "Ang. momentum" },
    { "lbl_orbit_energy", "Specific energy" },
    { "lbl_orbit_speed", "Speed" },
    { "lbl_orbit_vr",    "Radial speed" },
    { "lbl_orbit_vt",    "Tangential speed" },
    { "lbl_orbit_gamma", "Flight-path angle" },
    { "lbl_orbit_r",     "Relative position" },
    { "lbl_orbit_v",     "Relative velocity" },
    { "lbl_orbit_mu",    "Gravitational parameter" },
    { "unit_deg",        "\xC2\xB0" },
    { "unit_m2s",        "m\xC2\xB2/s" },
    { "unit_m3s2",       "m\xC2\xB3/s\xC2\xB2" },
    { "unit_jkg",        "J/kg" },
    /* Engine readouts (single-stage rocket: unlimited propellant, Δv used). */
    { "lbl_burn_dir",    "Burn direction" },
    { "lbl_dir_prograde", "Prograde" },
    { "lbl_dir_retrograde", "Retrograde" },
    { "lbl_dir_normal",  "Normal" },
    { "lbl_dir_antinormal", "Anti-normal" },
    { "lbl_dir_radial_in", "Radial in" },
    { "lbl_dir_radial_out", "Radial out" },
    { "lbl_dir_node",    "Maneuver node" },
    { "msg_burn_complete", "BURN complete: \xCE\x94v delivered" },
    { "hud_burning",     "BURN" },
    /* Main menu / launch / settings screens. */
    { "menu_title",      "PRINCIPIA" },
    { "menu_subtitle",   "n-body spaceflight" },
    { "menu_sandbox",    "Sandbox" },
    { "menu_settings",   "Settings" },
    { "menu_quit",       "Quit" },
    { "launch_title",    "Launch Ship" },
    { "lbl_launch_hint", "Choose the ship's Earth orbit, then launch" },
    { "btn_launch",      "LAUNCH" },
    { "btn_back",        "Back" },
    { "settings_title",  "Settings" },
    { "settings_language", "Language" },
    { "settings_controls", "Controls" },
    { "settings_capture", "press a key..." },
    { "settings_reset_keys", "Reset keys" },
    { "hk_rcs_fwd", "RCS forward" },
    { "hk_rcs_back", "RCS backward" },
    { "hk_rcs_left", "RCS left" },
    { "hk_rcs_right", "RCS right" },
    { "hk_rcs_up", "RCS up / throttle +" },
    { "hk_rcs_down", "RCS down / throttle -" },
    { "hk_mode_toggle", "Mode (FIRE/RCS)" },
    { "hk_warp_up", "Warp faster" },
    { "hk_warp_down", "Warp slower" },
    { "hk_panel_main", "Main panel" },
    { "hk_pause", "Pause menu" },
    { "hk_throttle_max", "Throttle 100%" },
    { "hk_throttle_cut", "Throttle 0%" },
    { "hk_quick_save", "Quick save" },
    { "hk_quick_load", "Save + restart" },
    { "hk_menu_back", "Back (menu)" },
    { "hk_chal_prev", "Prev page (challenge)" },
    { "hk_chal_next", "Next page (challenge)" },
    /* HUD readouts (render.c). */
    { "hud_dv_used",     "\xCE\x94v used %.1f m/s" },
    { "hud_engine_kn",   "%.1f kN" },
    { "hud_radar_alt",   "ALT %s" },
    { "hud_mode_fire",   "MODE FIRE" },
    { "hud_mode_rcs",    "MODE RCS" },
    { "hud_temp",        "TEMP %.0f K" },
    { "hud_overheat",    "OVERHEAT!" },
    /* World menu + load screen + launch options + pause menu. */
    { "world_title",     "Sandbox" },
    { "world_subtitle",  "Choose a world to fly in" },
    { "world_new",       "Create New World" },
    { "world_load",      "Load World" },
    { "load_title",      "Load World" },
    { "load_subtitle",   "Pick a save to resume (a world snapshot)" },
    { "load_empty",      "No saved worlds yet — start a new one" },
    { "fmt_save_line",   "%s · %d ship(s)" },
    { "gen_name",        "World name" },
    { "gen_name_hint",   "World" },
    { "gen_center",      "Centre body" },
    { "gen_date",        "Mission start" },
    { "gen_a",           "Semi-major a" },
    { "gen_e",           "Eccentricity e" },
    { "gen_inc",         "Inclination" },
    { "gen_raan",        "RAAN" },
    { "gen_argp",        "Arg. of periapsis" },
    { "gen_nu",          "True anomaly" },
    { "gen_lan",         "LAN" },
    { "pause_title",     "PAUSED" },
    { "pause_resume",    "Resume" },
    { "pause_save",      "Save World" },
    { "pause_load",      "Load World…" },
    { "pause_revert",    "Revert to Mission Start" },
    { "pause_title_screen", "Title Screen" },
    { "msg_paused",      "Paused — Esc to resume" },
    { "msg_crashed",     "Vessel destroyed: impact" },
    { "msg_overheated",  "Vessel destroyed: overheated" },
    { "msg_rcs_mode",    "RCS mode (WASD + Shift/Ctrl = fine-tune thrusters)" },
    { "msg_fire_mode",   "Fire mode (Z/X/Shift/Ctrl = throttle)" },
    { "death_title",     "VESSEL DESTROYED" },
    { "death_crash",     "Impact with %s" },
    { "death_heat",      "Thermal overload" },
    { "death_load_save", "Load previous save" },
    { "death_title_screen", "Exit to main menu" },
    { "lbl_impact",      "IMPACT" },
    /* Challenge campaign. */
    { "menu_campaign",   "Campaign" },
    { "camp_title",      "Campaign" },
    { "camp_subtitle",   "Choose a challenge level" },
    { "lbl_locked",      "Locked - complete the previous level" },
    { "lbl_center",      "Centre body" },
    { "lbl_fixed",       "(fixed)" },
    { "btn_close",       "Close" },
    { "ch_result_title", "LEVEL COMPLETE" },
    { "ch_lbl_stats",    "Time %s     Δv %s" },
    { "btn_next_level",  "Next level" },
    { "btn_replay",      "Replay" },
    { "ch_failed_title", "LEVEL FAILED" },
    { "btn_retry",       "Retry" },
    /* Sample campaign levels (config/campaign.json). */
    { "ch_lv1_title",    "Reach Low Earth Orbit" },
    { "ch_lv1_desc",     "Adjust your orbit to the target elements around Earth." },
    { "ch_lv1_msg1",     "Well done - you reached the target orbit!" },
    { "ch_lv1_msg2",     "Try to finish faster and with less Δv for more stars." },
    { "ch_lv2_title",    "Lunar Flyby" },
    { "ch_lv2_desc",     "Cross into the Moon's sphere of influence." },
    { "ch_lv2_msg1",     "The Moon's gravity now dominates your trajectory." },
    { "ch_lv2_msg2",     "You are on a lunar flyby!" },
    { "ch_lv3_title",    "Plane Change" },
    { "ch_lv3_desc",     "Raise your orbit's inclination to 60 degrees." },
    { "ch_lv3_msg",      "Target inclination reached." },
    { "ch_lv3_fb",       "More than 200 m/s of Δv used." },
    { "ch_lv4_title",    "Aerobrake Probe" },
    { "ch_lv4_desc",     "Dive to 70 km altitude without burning up." },
    { "ch_lv4_msg",      "You are in the upper atmosphere.  Careful!" },
};

/* ------------------------------------------------------------------ */
/* Loaded table (from lang/<code>.lang).                               */
/* ------------------------------------------------------------------ */
#define LANG_MAX_ENTRIES 512
#define LANG_MAX_KEY 63
#define LANG_MAX_TEXT 191

static char g_keys[LANG_MAX_ENTRIES][LANG_MAX_KEY + 1];
static char g_texts[LANG_MAX_ENTRIES][LANG_MAX_TEXT + 1];
static int  g_n = 0;
static char g_code[16] = "";

void lang_load(const char *path) {
    g_n = 0;
    g_code[0] = 0;
    /* Language tables are static data: read through the VFS (packed in
     * res00.dat when present, disk otherwise). */
    unsigned char *buf = NULL;
    size_t len = 0;
    if (!vfs_read(path, &buf, &len)) {
        fprintf(stderr, "lang: cannot open %s (using built-in English)\n",
                path);
        return;
    }
    char *save = NULL;
    char *line = strtok_r((char *)buf, "\n", &save);
    while (line && g_n < LANG_MAX_ENTRIES) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == 0) {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        char *colon = strchr(p, ':');
        if (!colon) {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        *colon = 0;
        char *ke = colon;
        while (ke > p && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        *ke = 0;
        char *m = colon + 1;
        while (*m == ' ' || *m == '\t') m++;
        size_t ml = strlen(m);
        while (ml > 0 && (m[ml - 1] == ' ' || m[ml - 1] == '\t')) m[--ml] = 0;
        if (*p != 0 && *m != 0) {
            size_t kl = strlen(p);
            if (kl >= sizeof(g_keys[g_n])) kl = sizeof(g_keys[g_n]) - 1;
            if (ml >= sizeof(g_texts[g_n])) ml = sizeof(g_texts[g_n]) - 1;
            memcpy(g_keys[g_n], p, kl);
            g_keys[g_n][kl] = 0;
            memcpy(g_texts[g_n], m, ml);
            g_texts[g_n][ml] = 0;
            g_n++;
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(buf);
    if (g_n == 0) {
        fprintf(stderr, "lang: %s has no entries (using built-in English)\n",
                path);
        return;
    }
    /* Language code from the file name: lang/<code>.lang */
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strchr(base, '.');
    size_t cl = dot ? (size_t)(dot - base) : strlen(base);
    if (cl > sizeof(g_code) - 1) cl = sizeof(g_code) - 1;
    memcpy(g_code, base, cl);
    g_code[cl] = 0;
}

const char *lang_code(void) { return g_code; }

const char *T(const char *key) {
    if (key) {
        for (int i = 0; i < g_n; i++)
            if (strcmp(g_keys[i], key) == 0) return g_texts[i];
        for (size_t i = 0; i < sizeof(en_us) / sizeof(en_us[0]); i++)
            if (strcmp(en_us[i].key, key) == 0) return en_us[i].text;
    }
    return key;
}
