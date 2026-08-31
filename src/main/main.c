#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#if defined(__unix__) && !defined(_WIN32)
#include <X11/Xlib.h>
#endif

#include "apsides.h"
#include "build.h"
#include "camera.h"
#include "challenge.h"
#include "config.h"
#include "frame.h"
#include "gl.h"
#include "lang.h"
#include "orbit.h"
#include "physics.h"
#include "planopt.h"
#include "platform.h"
#include "prediction.h"
#include "predworker.h"
#include "render.h"
#include "save.h"
#include "tex.h"
#include "ui.h"
#include "vfs.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#if PRINCIPIA_DEV
/* Dev-only teardown tracing (PRINCIPIA_DEBUG_TEARDOWN=1).  Compiled out of
 * release builds. */
#define TEARDOWN_TRACE(...) \
    do { if (getenv("PRINCIPIA_DEBUG_TEARDOWN")) fprintf(stderr, __VA_ARGS__); } \
    while (0)
#else
#define TEARDOWN_TRACE(...) do { } while (0)
#endif

static int body_index(const System *sys, const char *name) {
    for (int i = 0; i < sys->count; i++)
        if (strcmp(sys->bodies[i].def.name, name) == 0) return i;
    return -1;
}

/* The world being played: display name + sanitized archive id.  Set when a
 * world is created or loaded; used to write the auto-maintained "latest"
 * savepoint and to target pause-menu save/load.  Declared here (top of file)
 * because the savepoint-dialog drawing helpers use them. */
static char g_world_name[128] = "";
static char g_world_id[128] = "";

/* World / savepoint helpers (defined near the save-listing code). */
static void sanitize_id(const char *name, char *out, size_t n);
static void world_archive_path(char *buf, size_t n, const char *id);

/* Throttle helpers: the game thread owns the Z/X/Shift/Ctrl keys, so it
 * writes both the authoritative active ship's throttle and the UI's copy
 * (under lock, with a version bump so the firing-panel slider follows). */
static void set_throttle(UIState *ui, System *sys, double t) {
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    ShipState *sh = system_active_ship(sys);
    if (sh) sh->throttle = t;
    if (ui) {
        SDL_LockMutex(ui->mutex);
        if (fabs(ui->throttle - t) > 1e-6) {
            ui->throttle = t;
            ui->version++;
        }
        SDL_UnlockMutex(ui->mutex);
    }
}
static void adjust_throttle(UIState *ui, System *sys, double d) {
    ShipState *sh = system_active_ship(sys);
    double cur = sh ? sh->throttle : 0.0;
    set_throttle(ui, sys, cur + d);
}

/* Engine telemetry for the firing panel (see UIState).  `burn_state`:
 * 0 idle, 1 burning, 2 burn completed.  All reads are of the ACTIVE ship. */
static void engine_telemetry(const System *sys, double *fuel, double *dry,
                             double *thrust, double *isp, double *burn_duration,
                             double *dv_used, double *twr, int *burn_state,
                             bool *solid) {
    const ShipState *sh = system_active_ship_c(sys);
    double t, i, d;
    int si = system_ship_index(sys);
    *fuel = *dry = *thrust = *isp = *burn_duration = *dv_used = *twr = 0.0;
    *solid = false;
    *burn_state = (sh && sh->burning) ? 1
                 : (sh && sh->burn_result == 1) ? 2 : 0;
    if (si < 0 || !system_ship_engine(sys, &t, &i, &d, NULL, solid)) return;
    *thrust = t;
    *isp = i;
    *dry = d;
    /* Propellant is unlimited: the fuel remaining is always the full tank. */
    *fuel = sys->bodies[si].mass - d;
    *dv_used = sh ? sh->dv_used : 0.0;
    const FlightPlan *pl = plan_selected_c(sys);
    int fk = pl && pl->focus >= 0 && pl->focus < pl->n ? pl->focus
            : (pl ? plan_first_unexecuted(pl) : -1);
    if (fk < 0 && pl && pl->n > 0) fk = pl->n - 1;
    if (fk >= 0) {
        double dv = v3_len(pl->m[fk].dv_tnb);
        if (!pl->m[fk].executed && dv > 0.0)
            *burn_duration = system_burn_duration(sys, dv);
    }
    double gloc = v3_len(system_gravity_at(sys, sys->bodies[si].pos));
    if (gloc > 1e-12 && sys->bodies[si].mass > 0.0)
        *twr = t / (sys->bodies[si].mass * gloc);
}

/* Live (current-time) frame transform; falls back to world space if the
 * frame cannot be built. */
static vec3 apply_live(const Frame *frame, const System *sys, vec3 world) {
    FrameData fd;
    vec3 out;
    if (frame_data_init(&fd, frame, sys, NULL)) {
        out = frame_apply(&fd, sys, world);
        frame_data_free(&fd);
        return out;
    }
    return world;
}

/* Compute the absolute sim time of the WARP panel's target for the ship:
 * the next periapsis / apoapsis / node crossing of its two-body orbit
 * around the parent, or the armed maneuver's burn time.  The AN/DN nodes
 * use the same equatorial plane of the ship's parent as the on-map AN/DN
 * markers (the parent's orbit normal about its own parent, or the ecliptic
 * pole for the Sun).  Returns false when the target does not exist (open
 * orbit, no parent, no armed maneuver, orbit coplanar with the equator). */
static double wrap2pi_angle(double a) {
    a = fmod(a, 2.0 * M_PI);
    if (a < 0.0) a += 2.0 * M_PI;
    return a;
}

static bool warp_to_engage_time(const System *sys, int target,
                                double *target_time) {
    int si = system_ship_index(sys);
    if (si < 0) return false;
    if (target == WARP_TO_NODE) {
        const FlightPlan *pl = plan_selected_c(sys);
        int k = plan_first_unexecuted(pl);
        if (k < 0 || pl->m[k].anomalous) return false;
        *target_time = pl->m[k].burn_time;
        return true;
    }
    int parent = frame_find_parent(sys, si);
    if (parent < 0) return false;
    vec3 rel = v3_sub(sys->bodies[si].pos, sys->bodies[parent].pos);
    vec3 v = v3_sub(sys->bodies[si].vel, sys->bodies[parent].vel);
    double mu = system_body_mu(sys, parent) + system_body_mu(sys, si);
    OrbitElements el;
    orbit_elements(rel, v, mu, &el);
    if (!el.valid || el.e >= 1.0) return false;   /* open orbit: no return */

    if (target == WARP_TO_PE) {
        *target_time = sys->sim_time + orbit_time_to_anomaly(&el, 0.0);
        return *target_time >= sys->sim_time;
    }
    if (target == WARP_TO_AP) {
        *target_time = sys->sim_time + orbit_time_to_anomaly(&el, M_PI);
        return *target_time >= sys->sim_time;
    }

    /* AN / DN: the orbit's crossings of the parent's equatorial plane. */
    vec3 n = v3(0, 0, 1);                        /* ecliptic pole */
    int gp = system_find_parent(sys, parent);
    if (gp >= 0) {
        vec3 rp = v3_sub(sys->bodies[parent].pos, sys->bodies[gp].pos);
        vec3 vp = v3_sub(sys->bodies[parent].vel, sys->bodies[gp].vel);
        vec3 hp = v3_cross(rp, vp);
        if (v3_len(hp) > 1e-9) n = v3_norm(hp);
    }
    vec3 h = v3_cross(rel, v);                   /* orbit plane normal */
    double hl = v3_len(h);
    if (hl < 1e-9) return false;
    vec3 hhat = v3_scale(h, 1.0 / hl);
    vec3 N = v3_cross(hhat, n);                  /* line of nodes, in-plane */
    double Nl = v3_len(N);
    if (Nl < 1e-9) return false;                 /* coplanar: no nodes */
    vec3 Nhat = v3_scale(N, 1.0 / Nl);
    vec3 uhat = v3_scale(rel, 1.0 / v3_len(rel));
    /* Signed angle from the current position to the node direction Nhat,
     * along the orbit (duhat/dnu = hhat x uhat).  The +Nhat crossing is the
     * descending node, -Nhat the ascending one (v.n = -v_t|N| at +Nhat). */
    double psi = atan2(v3_dot(v3_cross(hhat, uhat), Nhat), v3_dot(uhat, Nhat));
    double t_an, t_dn;
    if (fabs(el.e) < ORBIT_E_NEAR_ZERO) {
        double n_mean = 2.0 * M_PI / el.period;
        t_dn = wrap2pi_angle(psi) / n_mean;
        t_an = wrap2pi_angle(psi + M_PI) / n_mean;
    } else {
        t_dn = orbit_time_to_anomaly(&el, wrap2pi_angle(el.nu + psi));
        t_an = orbit_time_to_anomaly(&el, wrap2pi_angle(el.nu + psi + M_PI));
    }
    double dt = (target == WARP_TO_AN) ? t_an : t_dn;
    if (dt != dt || dt < 0.0) return false;
    *target_time = sys->sim_time + dt;
    return true;
}

/* Does frame f answer to the config name `want`? Accepts the full HUD name,
 * a bare body name (BCI), "ORB" (orbital), or "<P1>-<P2> L<n>". */
static bool frame_matches(const Frame *f, const System *sys, const char *want) {
    char buf[192];
    frame_name(f, sys, buf, sizeof(buf));
    if (strcmp(buf, want) == 0) return true;
    if (f->kind == FRAME_BCI && f->center_body >= 0 &&
        strcmp(sys->bodies[f->center_body].def.name, want) == 0)
        return true;
    if (f->kind == FRAME_ORBITAL && strcmp(want, "ORB") == 0) return true;
    if (f->kind == FRAME_LPOINT && f->primary1 >= 0) {
        snprintf(buf, sizeof(buf), "%s-%s L%d", sys->bodies[f->primary1].def.name,
                 sys->bodies[f->primary2].def.name, f->lpoint);
        if (strcmp(buf, want) == 0) return true;
    }
    return false;
}

/* Append the subtree of `body` to the reference-frame tree rows: a fold
 * header, then the body's reference frame set - xCI (centred inertial, none
 * for the root body whose frame is HCI), xCO (orbit), xCxF (body-fixed) and
 * the L1..L5 Lagrange frames of its (parent, body) pair - then each child
 * body recursively.  Returns the new row count. */
static int emit_body_rows(const System *sys, const Frame *slots, int body,
                          int depth, const int *bci_slot, const int *orb_slot,
                          const int *fixed_slot, const int (*lp_slot)[5],
                          UIFrameRow *rows, int n) {
    if (n >= UI_MAX_FRAME_ROWS) return n;
    rows[n].slot = -1;
    rows[n].depth = depth;
    rows[n].expand_key = body;
    snprintf(rows[n].label, sizeof(rows[n].label), "%.47s",
             sys->bodies[body].def.name);
    n++;

    const int row_slots[8] = {bci_slot[body], orb_slot[body], fixed_slot[body],
                              lp_slot[body][0], lp_slot[body][1],
                              lp_slot[body][2], lp_slot[body][3],
                              lp_slot[body][4]};
    for (int i = 0; i < 8 && n < UI_MAX_FRAME_ROWS; i++) {
        int s = row_slots[i];
        if (s < 0) continue;
        rows[n].slot = s;
        rows[n].depth = depth + 1;
        rows[n].expand_key = -1;
        frame_name(&slots[s], sys, rows[n].label, sizeof(rows[n].label));
        n++;
    }
    for (int i = 0; i < sys->count; i++) {
        if (i == body) continue;
        if (frame_find_parent(sys, i) != body) continue;
        n = emit_body_rows(sys, slots, i, depth + 1, bci_slot, orb_slot,
                           fixed_slot, lp_slot, rows, n);
    }
    return n;
}

static const char *find_font(void) {
    /* The bundled languages need Latin + Cyrillic coverage (ru_ru); DejaVu
     * Sans and Liberation Sans both include Cyrillic.  A future language with
     * extra glyphs can probe additional fonts here.  The bundled font is
     * shipped in the Windows bundle (third_party/fonts/). */
    static const char *paths[] = {
        "third_party/fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
#if defined(_WIN32)
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\calibri.ttf",
#endif
        NULL,
    };
    for (int i = 0; paths[i]; i++)
        if (plat_file_exists(paths[i])) return paths[i];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Rebindable hotkeys                                                  */
/*                                                                     */
/* Every key-driven game action goes through the Settings->keys table  */
/* (defaults from hotkey.c, edited on the Settings screen, persisted in */
/* the external settings.json).  hk_hit() answers "does this key event  */
/* trigger action a?", including the secondary default key while the   */
/* binding is still the default (Shift+Ctrl, Right+>, Left+<, ...).    */
/* ------------------------------------------------------------------ */

static bool hk_hit(const Settings *s, HotkeyAction a, SDL_Keycode k) {
    if (!s) return false;
    if (k == s->keys[a]) return true;
    int alt = hk_alt_default(a);
    return alt && s->keys[a] == hk_default(a) && k == alt;
}

/* A held-key (SDL_GetKeyboardState) variant of hk_hit: converts the bound
 * keycode to a scancode and also honours the secondary default key. */
static bool hk_held(const Settings *s, HotkeyAction a, const Uint8 *ks) {
    if (!s) return false;
    SDL_Scancode sc = SDL_GetScancodeFromKey(s->keys[a]);
    if (sc != SDL_SCANCODE_UNKNOWN && ks[sc]) return true;
    int alt = hk_alt_default(a);
    if (alt && s->keys[a] == hk_default(a)) {
        SDL_Scancode ac = SDL_GetScancodeFromKey(alt);
        if (ac != SDL_SCANCODE_UNKNOWN && ks[ac]) return true;
    }
    return false;
}


/* ------------------------------------------------------------------ */
/* Game modes: MENU -> LAUNCH / SETTINGS -> SANDBOX                  */
/*                                                                     */
/* The main menu, the launch screen and the settings screen are drawn  */
/* in the game window with the GL 2D overlay (the game thread never    */
/* touches ImGui).  The sim runs only in SANDBOX mode, which is        */
/* entered by launching the single sandbox ship.                       */
/* ------------------------------------------------------------------ */

typedef enum {
    MODE_MENU = 0,
    MODE_WORLD,      /* sandbox submenu: new world / load world */
    MODE_CAMPAIGN,   /* challenge level list */
    MODE_LEVEL_SETUP,/* one level's editable-orbit setup screen */
    MODE_LOAD,       /* world save list -> pick one to load */
    MODE_LAUNCH,     /* launch the single ship: Earth LEO inc/LAN */
    MODE_SETTINGS,
    MODE_SANDBOX,    /* the flight sim */
} GameMode;

/* Interactive sessions start with NO ships in orbit: the player launches the
 * single sandbox ship from the launch screen.  Remove any BODY_SHIP the
 * scenario config defined (its BodyDef was captured into `default_rocket`
 * first, so the launch screen can materialise a fresh ship from it). */
static void strip_config_ships(System *sys) {
    int k = 0;
    for (int i = 0; i < sys->count; i++) {
        if (sys->bodies[i].def.type == BODY_SHIP) continue;
        sys->bodies[k++] = sys->bodies[i];
    }
    if (k == sys->count) return;
    sys->count = k;
    free(sys->anchor);
    sys->anchor = (Body *)malloc(sizeof(Body) * (size_t)sys->count);
    memcpy(sys->anchor, sys->bodies, sizeof(Body) * (size_t)sys->count);
    sys->anchor_time = 0.0;
    system_setup_ships(sys);
}

/* The one launchable rocket: the scenario config's ship BodyDef (mass/radius/
 * colour/engine/torque).  Captured before strip_config_ships drops the ship
 * from the interactive world. */
static BodyDef default_rocket;

/* Save the config's ship as the launch template (no-op without one). */
static void capture_default_rocket(const System *sys) {
    memset(&default_rocket, 0, sizeof(default_rocket));
    for (int i = 0; i < sys->count; i++) {
        if (sys->bodies[i].def.type != BODY_SHIP) continue;
        default_rocket = sys->bodies[i].def;
        break;
    }
}

/* Materialise the single sandbox ship in a circular Earth LEO with the given
 * inclination (0-180 deg vs the ecliptic) and LAN (0-355 deg).  The orbit
 * plane normal is tilted by `inc` from the ecliptic pole about the ascending
 * node at `lan`; the ship starts at the node, nose prograde, SAS prograde.
 * The config ship's pos/vel are ignored - every new world launches a fresh
 * ship from this screen.  Returns false when there is no Earth or no template. */
/* Place the one sandbox ship on an orbit around `center` given the six
 * classical elements (a in m, angles in radians, ecliptic reference plane).
 * The ship starts at the given true anomaly; the nose points prograde and the
 * default SAS mode is prograde. */
static bool launch_ship_orbit(System *sys, int center, double a, double e,
                              double inc, double raan, double argp, double nu) {
    if (!sys || default_rocket.mass <= 0.0) return false;
    if (center < 0 || center >= sys->count) return false;
    const Body *cb = &sys->bodies[center];
    if (cb->def.type == BODY_SHIP) return false;

    vec3 r, v;
    if (!orbit_state_from_elements(system_body_mu(sys, center), a, e, inc,
                                   raan, argp, nu, &r, &v))
        return false;
    vec3 pos = v3_add(cb->pos, r);
    vec3 vel = v3_add(cb->vel, v);

    int old = sys->count;
    Body *nb = (Body *)realloc(sys->bodies, sizeof(Body) * (size_t)(old + 1));
    if (!nb) return false;
    sys->bodies = nb;
    Body *b = &sys->bodies[old];
    memset(b, 0, sizeof(*b));
    b->def = default_rocket;
    b->def.type = BODY_SHIP;
    b->pos = pos;
    b->vel = vel;
    b->mass = b->def.mass;
    sys->count = old + 1;

    /* The one ship state (plans, attitude, burn state). */
    if (system_setup_ships(sys) < 1) return false;
    /* Nose along the prograde direction; default SAS prograde. */
    system_set_attitude(sys, old, vel, v3(0, 0, 1));
    sys->ships[0].burn_direction = BURN_DIR_PROGRADE;

    Body *na = (Body *)realloc(sys->anchor, sizeof(Body) * (size_t)sys->count);
    if (na) {
        sys->anchor = na;
        sys->anchor[old] = *b;
        sys->anchor_time = 0.0;
    }
    printf("launched %s in orbit around %s (a %.0f km, e %.3f, i %.1f, "
           "RAAN %.1f, w %.1f, nu %.1f): 1 vessel\n",
           default_rocket.name, cb->def.name, a / 1000.0, e,
           inc * 180.0 / M_PI, raan * 180.0 / M_PI, argp * 180.0 / M_PI,
           nu * 180.0 / M_PI);
    return true;
}

#if PRINCIPIA_DEV
/* Default circular Earth LEO (the headless-test / autolaunch path, dev-only). */
static bool launch_ship_leo(System *sys, double leo_alt, double inc_deg,
                            double lan_deg) {
    int earth = -1;
    for (int i = 0; i < sys->count; i++)
        if (strcmp(sys->bodies[i].def.name, "Earth") == 0) { earth = i; break; }
    if (earth < 0) return false;
    double R = sys->bodies[earth].def.radius +
               (leo_alt > 0.0 ? leo_alt : 400000.0);
    return launch_ship_orbit(sys, earth, R, 0.0, inc_deg * M_PI / 180.0,
                             lan_deg * M_PI / 180.0, 0.0, 0.0);
}
#endif /* PRINCIPIA_DEV */


/* Centred vertical-list item rect for the 2D screens. */
static void item_rect(int winw, int winh, int index, int count, int w, int h,
                      int gap, SDL_Rect *r) {
    int total = count * h + (count - 1) * gap;
    r->x = winw / 2 - w / 2;
    r->y = winh / 2 - total / 2 + index * (h + gap);
    r->w = w;
    r->h = h;
}

/* Ink-centring offset for a single ASCII glyph button.  TTF advance-width
 * centring leaves '-' and '+' off-centre (their left/right side bearings are
 * asymmetric), so align the INK with the button centre instead.  Returns the
 * x offset to add to the advance-centred position; 0 for multi-char strings. */
static int glyph_ink_offset(TTF_Font *font, const char *s) {
    if (!font || !s || s[0] == 0 || s[1] != 0) return 0;
    int minx = 0, maxx = 0, miny = 0, maxy = 0, advance = 0;
    if (TTF_GlyphMetrics(font, (Uint16)(unsigned char)s[0], &minx, &maxx,
                         &miny, &maxy, &advance) == 0 && advance > 0)
        return advance / 2 - (minx + maxx) / 2;
    return 0;
}

/* Shorten `s` to render within `maxw` pixels: the longest whole-codepoint
 * UTF-8 prefix that fits, plus a trailing "…".  Used so a long world /
 * savepoint name or a "T+ …" second line never spills past the button edges. */
static void fit_label(TTF_Font *font, const char *s, int maxw, char *out,
                      size_t outn) {
    out[0] = 0;
    if (!s || !s[0] || outn < 2) return;
    if (maxw < 1) maxw = 1;
    int tw = 0, th = 0;
    if (!font || TTF_SizeUTF8(font, s, &tw, &th) != 0 || tw <= maxw) {
        snprintf(out, outn, "%s", s);
        return;
    }
    const char ell[4] = "\xE2\x80\xA6";   /* … */
    int ew = 0;
    TTF_SizeUTF8(font, ell, &ew, &th);
    if (ew <= 0 || ew >= maxw) {
        /* No room even for the ellipsis: keep the first codepoint. */
        unsigned char c = (unsigned char)s[0];
        size_t adv = c < 0x80 ? 1 : (c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4));
        if (adv >= outn) adv = outn - 1;
        memcpy(out, s, adv);
        out[adv] = 0;
        return;
    }
    int budget = maxw - ew;
    size_t len = strlen(s), cut = 0;
    while (cut < len) {
        unsigned char c = (unsigned char)s[cut];
        size_t adv = c < 0x80 ? 1 : (c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4));
        if (cut + adv > len) break;
        char tmp[160];
        if (cut + adv >= sizeof(tmp)) break;
        memcpy(tmp, s, cut + adv);
        tmp[cut + adv] = 0;
        int w = 0;
        if (TTF_SizeUTF8(font, tmp, &w, &th) != 0 || w > budget) break;
        cut += adv;
    }
    if (cut >= outn - 1) cut = outn - 2;
    memcpy(out, s, cut);
    out[cut] = 0;
    strncat(out, ell, outn - strlen(out) - 1);
}

/* Vertical ink metrics of `s` relative to the baseline: `above` = ink above
 * the baseline (cap/ascender heights), `below` = ink below it (descenders),
 * from TTF_GlyphMetrics.  Used for TRUE visual centring: the TTF line box
 * carries internal leading, so centring the em box sits the glyph ink a
 * couple of pixels high.  SDL_ttf reports glyph metrics in y-UP coordinates
 * (maxy = top above the baseline, miny = bottom, negative below it). */
static void text_ink(TTF_Font *font, const char *s, int *above, int *below) {
    *above = 0;
    *below = 0;
    if (!font || !s || !s[0]) return;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        Uint32 cp;
        size_t adv;
        if (*p < 0x80) {
            cp = *p;
            adv = 1;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((Uint32)(*p & 0x1F) << 6) | (p[1] & 0x3F);
            adv = 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((Uint32)(*p & 0x0F) << 12) | ((Uint32)(p[1] & 0x3F) << 6) |
                 (p[2] & 0x3F);
            adv = 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((Uint32)(*p & 0x07) << 18) | ((Uint32)(p[1] & 0x3F) << 12) |
                 ((Uint32)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            adv = 4;
        } else {
            cp = *p;
            adv = 1;
        }
        int minx = 0, maxx = 0, miny = 0, maxy = 0, advance = 0;
        if (TTF_GlyphMetrics(font, cp, &minx, &maxx, &miny, &maxy,
                             &advance) == 0) {
            if (maxy > *above) *above = maxy;    /* glyph top above baseline */
            if (-miny > *below) *below = -miny;  /* glyph bottom below it */
        }
        p += adv;
    }
}

/* A smaller point size used by draw_item when a label (e.g. "+10", "+1",
 * "Rename") does not fit its button at the regular size - so the label shows
 * in full instead of being replaced by "…".  Opened lazily from the same
 * face as the main font (find_font) and closed at exit. */
static TTF_Font *g_small_btn_font = NULL;

static TTF_Font *small_btn_font(void) {
    if (!g_small_btn_font) {
        const char *fp = find_font();
        if (fp) g_small_btn_font = TTF_OpenFont(fp, 12);
    }
    return g_small_btn_font;
}

/* Pick the font that lets `s` fit within `maxw`: the regular font if it
 * already fits, otherwise the smaller one, else the regular font again (and
 * the caller's fit_label falls back to "…" for genuinely long text). */
static TTF_Font *pick_fit_font(TTF_Font *font, const char *s, int maxw) {
    int tw = 0, th = 0;
    if (s && font && TTF_SizeUTF8(font, s, &tw, &th) == 0 && tw <= maxw)
        return font;
    TTF_Font *sf = small_btn_font();
    if (sf && s && TTF_SizeUTF8(sf, s, &tw, &th) == 0 && tw <= maxw)
        return sf;
    return font;
}

/* One list item: a dark panel, hover glow, one or two lines centred on BOTH
 * axes.  Both lines are fitted inside the box horizontally (long names used
 * to spill past the button edges) and the pair is laid out as one block
 * (line1, 8 px, line2) so the second line can never stick out the bottom.
 * Text is centred on its glyph INK, not its em box (TTF leading would sit
 * single-line text a couple of pixels high). */
static void draw_item(GLRenderer *glr, TTF_Font *font, const SDL_Rect *r,
                      const char *line1, const char *line2, bool hover) {
    SDL_Color fc = hover ? (SDL_Color){255, 214, 92, 255}
                         : (SDL_Color){212, 220, 228, 255};
    if (hover)
        glr_rect2(glr, (float)r->x - 2, (float)r->y - 2, (float)r->w + 4,
                  (float)r->h + 4,
                  44.0f / 255.0f, 60.0f / 255.0f, 87.0f / 255.0f, 1.0f);
    glr_rect2(glr, (float)r->x, (float)r->y, (float)r->w, (float)r->h,
              18.0f / 255.0f, 28.0f / 255.0f, 44.0f / 255.0f,
              235.0f / 255.0f);
    if (!font) return;
    int maxw = r->w - 10;
    if (maxw < 1) maxw = 1;
    char b1[192], b2[192];
    /* Use a smaller font when the label does not fit at the regular size,
     * so short labels ("+10", "+1", "Rename") never get "…"-truncated. */
    TTF_Font *f1 = pick_fit_font(font, line1, maxw);
    TTF_Font *f2 = pick_fit_font(font, line2, maxw);
    fit_label(f1, line1, maxw, b1, sizeof(b1));
    fit_label(f2, line2, maxw, b2, sizeof(b2));
    int h1 = 0, h2 = 0;
    TTF_SizeUTF8(f1, b1, NULL, &h1);
    TTF_SizeUTF8(f2, b2, NULL, &h2);
    int a1 = 0, d1 = 0, a2 = 0, d2 = 0;
    text_ink(f1, b1, &a1, &d1);
    text_ink(f2, b2, &a2, &d2);
    int ascent = TTF_FontAscent(f1);
    int cy = r->y + r->h / 2;
    int y1, y2 = 0;
    if (b1[0] && b2[0]) {
        /* Both lines as one block; centre the block's ink span. */
        int gap = 8;
        y1 = cy - (2 * ascent + h1 + gap + d2 - a1) / 2;
        y2 = y1 + h1 + gap;
    } else {
        /* One line: centre its ink on the box centre. */
        y1 = cy - ascent - (d1 - a1) / 2;
    }
    if (y1 < r->y) y1 = r->y;   /* box shorter than the text: pin to the top */
    if (b2[0] && y2 + h2 > r->y + r->h) y2 = r->y + r->h - h2;
    if (b1[0]) {
        int tw = 0;
        TTF_SizeUTF8(f1, b1, &tw, NULL);
        int cx = r->x + (r->w - tw) / 2 + glyph_ink_offset(f1, b1);
        glr_text(glr, f1, cx, y1, fc, "%s", b1);
    }
    if (b2[0]) {
        int tw = 0;
        TTF_SizeUTF8(f2, b2, &tw, NULL);
        glr_text(glr, f2, r->x + (r->w - tw) / 2, y2,
                 (SDL_Color){150, 162, 175, 255}, "%s", b2);
    }
}

/* Draw `s` centred on BOTH axes at the given point (the glyph ink is
 * centred, not the em box - TTF leading would sit it a little high). */
static void text_at(GLRenderer *glr, TTF_Font *font, int x, int y, SDL_Color c,
                    const char *s) {
    int tw = 0, th = 0;
    if (font && s && TTF_SizeUTF8(font, s, &tw, &th) == 0) {
        int a = 0, d = 0;
        text_ink(font, s, &a, &d);
        glr_text(glr, font, x - tw / 2,
                 y - TTF_FontAscent(font) - (d - a) / 2, c, "%s", s);
    }
}

/* ---- Launch (create-world) screen state -------------------------------
 * gen_name / gen_center / gen_el / gen_name_focus live here (file scope) so
 * the shared numeric-field helpers below can touch them.  gen_el_focus/buf
 * hold the orbit-element EDITOR state (which element is being typed + the raw
 * display-unit text); camp_el_focus/buf do the same on the campaign setup
 * screen. */

/* UI language choices shown on the Settings screen.  Adding a language =
 * drop a lang/<code>.lang file (translating lang/en_us.lang's keys) and add
 * one entry here; the settings list, font picking and check_lang.py pick it
 * up automatically.  "" is the built-in English table. */
static const struct { const char *code; const char *label; } k_langs[] = {
    { "",      "English" },
    { "ru_ru", "Русский" },
};
static char   gen_name[128] = "";
static int    gen_center = 0;            /* index into the centre-body list */
static double gen_el[6] = {0, 0, 0, 0, 0, 0};
static bool   gen_name_focus = false;    /* the world-name box owns the keys */
static int    gen_cc = -1;               /* current centre body (for clamps) */
static double gen_el_min_a = 0.0;        /* periapsis floor: radius*1.02 */
static int    gen_el_focus = -1;         /* element being typed, or -1 */
static char   gen_el_buf[64] = "";       /* typed value, in display units */
static int    gen_date_y = 2000;         /* mission start date (yyyy mm dd) */
static int    gen_date_m = 1;
static int    gen_date_d = 1;
static int    gen_date_focus = -1;       /* 0=y, 1=m, 2=d being typed, or -1 */
static char   gen_date_buf[16] = "";     /* typed value for the focused field */
static int    camp_el_focus = -1;        /* campaign setup: element being typed */
static char   camp_el_buf[64] = "";      /* ... its display-unit buffer */
static double campaign_editable[6];      /* campaign setup: player's choices */
                                     /* (angles stored in rad; deg for display) */
static int    hk_capture = -1;           /* settings: action being rebound, or -1 */

/* Days in month (Gregorian, no year-2100 leap confusion: 2100 is skipped but
 * the launch screen clamps to 2099). */
static int days_in_month(int y, int m) {
    static const int dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 30;
    if (m == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) return 29;
    return dm[m - 1];
}

/* Clamp the mission-start date into [1950-01-01, 2099-12-31]. */
static void gen_date_clamp(void) {
    if (gen_date_y < 1950) gen_date_y = 1950;
    if (gen_date_y > 2099) gen_date_y = 2099;
    if (gen_date_m < 1) gen_date_m = 1;
    if (gen_date_m > 12) gen_date_m = 12;
    int dm = days_in_month(gen_date_y, gen_date_m);
    if (gen_date_d < 1) gen_date_d = 1;
    if (gen_date_d > dm) gen_date_d = dm;
}

/* Commit the launch screen's focused mission-date field (Enter / blur). */
static void gen_date_commit(void) {
    if (gen_date_focus < 0 || gen_date_focus > 2) return;
    int v = atoi(gen_date_buf);
    if (gen_date_focus == 0) gen_date_y = v;
    else if (gen_date_focus == 1) gen_date_m = v;
    else gen_date_d = v;
    gen_date_clamp();
    gen_date_focus = -1;
    SDL_StopTextInput();
}

/* Format element `e` (0 = semi-major axis in m, 1 = eccentricity, else an
 * angle in rad) into `buf` in its display unit (km / raw / degrees). */
static void num_field_format(int e, double v, char *buf, size_t n) {
    if (e == 0) snprintf(buf, n, "%.0f", v / 1000.0);
    else if (e == 1) snprintf(buf, n, "%.3f", v);
    else snprintf(buf, n, "%.1f", v * 180.0 / M_PI);
}

/* Parse a typed display-unit value back to the internal unit (m / raw / rad). */
static double num_field_parse(int e, const char *s) {
    double v = atof(s);
    if (e == 0) v *= 1000.0;
    else if (e >= 2) v *= M_PI / 180.0;
    return v;
}

/* Clamp a parsed value to the element's valid range.  `min_a` is the
 * periapsis floor: launch passes the centre body's radius*1.02, campaign 1e6 m. */
static void el_clamp(int e, double *v, double min_a) {
    if (e == 0) { if (*v < min_a) *v = min_a; }
    else if (e == 1) { if (*v < 0.0) *v = 0.0; else if (*v > 0.98) *v = 0.98; }
    else if (e == 2) { if (*v < 0.0) *v = 0.0; else if (*v > M_PI) *v = M_PI; }
    else { *v = fmod(*v, 2.0 * M_PI); if (*v < 0.0) *v += 2.0 * M_PI; }
}

/* Commit the launch screen's typed element value (Enter / focus change). */
static void gen_el_commit(void) {
    if (gen_el_focus < 0 || gen_el_focus > 5) return;   /* no active edit */
    double v = num_field_parse(gen_el_focus, gen_el_buf);
    el_clamp(gen_el_focus, &v, 0.0);
    /* The periapsis floor needs the centre body's radius; sys isn't passed,
     * so enforce it here via the cached value refreshed each frame. */
    if (gen_el_focus == 0 && gen_el_min_a > 0.0 && v < gen_el_min_a)
        v = gen_el_min_a;
    gen_el[gen_el_focus] = v;
    gen_el_focus = -1;
    SDL_StopTextInput();
}

/* Commit the campaign setup screen's typed element value. */
static void camp_el_commit(void) {
    if (camp_el_focus < 0 || camp_el_focus > 5) return;  /* no active edit */
    double v = num_field_parse(camp_el_focus, camp_el_buf);
    el_clamp(camp_el_focus, &v, 1.0e6);   /* campaign a floor: 1000 km */
    campaign_editable[camp_el_focus] = v;
    camp_el_focus = -1;
    SDL_StopTextInput();
}

/* Centred screen heading + optional sub-line. */
static void draw_screen_title(GLRenderer *glr, TTF_Font *font, int winw,
                              const char *title, const char *sub) {
    int tw = 0, th = 0;
    if (font && title && TTF_SizeUTF8(font, title, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, 80,
                 (SDL_Color){235, 240, 245, 255}, "%s", title);
    if (font && sub && TTF_SizeUTF8(font, sub, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, 80 + th + 10,
                 (SDL_Color){150, 160, 172, 255}, "%s", sub);
}

/* True when the mouse is inside the rect. */
static bool in_rect(const SDL_Rect *r, int mx, int my) {
    return mx >= r->x && mx < r->x + r->w && my >= r->y && my < r->y + r->h;
}

/* Refresh the game-window cursor position from the OS.  SDL_GetMouseState is
 * authoritative even without a motion event - the previous code assumed the
 * cursor sat at the window CENTRE until the first SDL_MOUSEMOTION arrived,
 * so a menu button under the (wrong) assumed position stayed highlighted
 * "always", even while the real cursor was on the desktop or over another
 * window.  When the cursor is NOT over the game window the position is
 * cleared so no button can appear hovered. */
static void refresh_mouse_from_os(SDL_Window *win, int *mx, int *my) {
    if (SDL_GetMouseFocus() == win) {
        int x = 0, y = 0;
        SDL_GetMouseState(&x, &y);
        *mx = x;
        *my = y;
    } else {
        *mx = *my = -10000;   /* outside every button */
    }
}

/* Bottom-anchored Back button rect for the 2D screens. */
static void back_rect(int winw, int winh, SDL_Rect *r) {
    r->w = 160;
    r->h = 40;
    r->x = winw / 2 - r->w / 2;
    r->y = winh - r->h - 32;
}

/* A small click-to-edit value box (the mission-start date fields): a dark
 * face with a light border (accent when being edited) and a centred value. */
static void draw_date_box(GLRenderer *glr, TTF_Font *font, const SDL_Rect *b,
                          bool editing, const char *val) {
    glr_rect2(glr, (float)b->x - 1, (float)b->y - 1, (float)b->w + 2,
              (float)b->h + 2,
              editing ? 70.0f / 255.0f : 40.0f / 255.0f,
              editing ? 100.0f / 255.0f : 60.0f / 255.0f,
              140.0f / 255.0f, 1.0f);
    glr_rect2(glr, (float)b->x, (float)b->y, (float)b->w, (float)b->h,
              10.0f / 255.0f, 16.0f / 255.0f, 26.0f / 255.0f, 1.0f);
    text_at(glr, font, b->x + b->w / 2, b->y + b->h / 2,
            editing ? (SDL_Color){255, 214, 92, 255}
                    : (SDL_Color){235, 240, 245, 255}, val);
}

/* In-session pause menu (Esc overlay): a centred panel of actions. */
#define PAUSE_N_ITEMS 6   /* Resume, Save, Load, Revert, Title, Quit */
static void pause_rects(int winw, int winh, SDL_Rect *panel, SDL_Rect *items) {
    panel->w = 340;
    panel->h = 44 + PAUSE_N_ITEMS * 50 + (PAUSE_N_ITEMS - 1) * 12 + 24;
    panel->x = winw / 2 - panel->w / 2;
    panel->y = winh / 2 - panel->h / 2;
    int y = panel->y + 44;
    for (int i = 0; i < PAUSE_N_ITEMS; i++) {
        items[i].x = panel->x + 20;
        items[i].w = panel->w - 40;
        items[i].y = y;
        items[i].h = 50;
        y += 50 + 12;
    }
}

static void draw_pause_menu(GLRenderer *glr, TTF_Font *font, int winw,
                            int winh, int mx, int my) {
    glr_rect2(glr, 0, 0, (float)winw, (float)winh, 0.0f, 0.0f, 0.0f,
              170.0f / 255.0f);
    SDL_Rect panel, items[PAUSE_N_ITEMS];
    pause_rects(winw, winh, &panel, items);
    glr_rect2(glr, (float)panel.x, (float)panel.y, (float)panel.w,
              (float)panel.h, 18.0f / 255.0f, 28.0f / 255.0f,
              44.0f / 255.0f, 250.0f / 255.0f);
    int tw = 0, th = 0;
    if (font && TTF_SizeUTF8(font, T("pause_title"), &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, panel.y + 12,
                 (SDL_Color){235, 240, 245, 255}, "%s", T("pause_title"));
    const char *labels[PAUSE_N_ITEMS];
    labels[0] = T("pause_resume");
    labels[1] = T("pause_save");
    labels[2] = T("pause_load");
    labels[3] = T("pause_revert");
    labels[4] = T("pause_title_screen");
    labels[5] = T("menu_quit");
    for (int i = 0; i < PAUSE_N_ITEMS; i++)
        draw_item(glr, font, &items[i], labels[i], NULL,
                  in_rect(&items[i], mx, my));
}

static int pause_item_hit(int winw, int winh, int x, int y) {
    SDL_Rect panel, items[PAUSE_N_ITEMS];
    pause_rects(winw, winh, &panel, items);
    for (int i = 0; i < PAUSE_N_ITEMS; i++)
        if (in_rect(&items[i], x, y)) return i;
    return -1;
}

/* Pause-menu savepoint-name dialog: a text box + Save / Cancel buttons. */
static void sp_dialog_rects(int winw, int winh, SDL_Rect *box, SDL_Rect *save,
                            SDL_Rect *cancel) {
    box->w = 420;
    box->h = 40;
    box->x = winw / 2 - box->w / 2;
    box->y = winh / 2 - 70;
    save->w = 120;
    save->h = 40;
    save->x = winw / 2 - 130;
    save->y = box->y + box->h + 18;
    cancel->w = 120;
    cancel->h = 40;
    cancel->x = winw / 2 + 10;
    cancel->y = save->y;
}

/* Draw the savepoint-name dialog over a frozen sim. */
static void draw_savepoint_dialog(GLRenderer *glr, TTF_Font *font, int winw,
                                  int winh, int mx, int my,
                                  const char *buf) {
    glr_rect2(glr, 0, 0, (float)winw, (float)winh, 0.0f, 0.0f, 0.0f,
              170.0f / 255.0f);
    SDL_Rect box, save, cancel;
    sp_dialog_rects(winw, winh, &box, &save, &cancel);
    int tw = 0, th = 0;
    if (font && TTF_SizeUTF8(font, T("sp_save_title"), &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, box.y - th - 16,
                 (SDL_Color){235, 240, 245, 255}, "%s", T("sp_save_title"));
    /* Text box (focused: light border; the game window owns text input). */
    glr_rect2(glr, (float)box.x - 1, (float)box.y - 1, (float)box.w + 2,
              (float)box.h + 2, 60.0f / 255.0f, 90.0f / 255.0f,
              130.0f / 255.0f, 1.0f);
    glr_rect2(glr, (float)box.x, (float)box.y, (float)box.w, (float)box.h,
              10.0f / 255.0f, 16.0f / 255.0f, 26.0f / 255.0f, 1.0f);
    if (font) {
        int tw2 = 0, th2 = 0;
        if (buf[0]) {
            if (TTF_SizeUTF8(font, buf, &tw2, &th2) == 0)
                glr_text(glr, font, box.x + 10, box.y + (box.h - th2) / 2 - 4,
                         (SDL_Color){235, 240, 245, 255}, "%s", buf);
        } else {
            if (TTF_SizeUTF8(font, T("sp_name_hint"), &tw2, &th2) == 0)
                glr_text(glr, font, box.x + 10, box.y + (box.h - th2) / 2 - 4,
                         (SDL_Color){120, 130, 140, 255}, "%s",
                         T("sp_name_hint"));
        }
        /* caret after the typed text */
        glr_text(glr, font, box.x + 12 + tw2, box.y + (box.h - th2) / 2 - 4,
                 (SDL_Color){255, 255, 255, 255}, "|");
    }
    draw_item(glr, font, &save, T("btn_ok"), NULL, in_rect(&save, mx, my));
    draw_item(glr, font, &cancel, T("btn_cancel"), NULL,
              in_rect(&cancel, mx, my));
}

/* Savepoint picker (pause Load): a list of slots + Back. */
static void sp_picker_rects(int winw, int winh, SDL_Rect *panel, SDL_Rect *items,
                            int shown) {
    panel->w = 460;
    panel->h = 44 + shown * 46 + (shown - 1) * 8 + 20;
    panel->x = winw / 2 - panel->w / 2;
    panel->y = winh / 2 - panel->h / 2;
    int y = panel->y + 44;
    for (int i = 0; i < shown; i++) {
        items[i].x = panel->x + 24;
        items[i].w = panel->w - 48;
        items[i].y = y;
        items[i].h = 44;
        y += 44 + 8;
    }
}

static void draw_savepoint_picker(GLRenderer *glr, TTF_Font *font, int winw,
                                  int winh, int mx, int my, int n,
                                  char list[][128]) {
    glr_rect2(glr, 0, 0, (float)winw, (float)winh, 0.0f, 0.0f, 0.0f,
              170.0f / 255.0f);
    int shown = n < 8 ? n : 8;
    SDL_Rect panel, items[8];
    sp_picker_rects(winw, winh, &panel, items, shown);
    glr_rect2(glr, (float)panel.x, (float)panel.y, (float)panel.w,
              (float)panel.h, 18.0f / 255.0f, 28.0f / 255.0f,
              44.0f / 255.0f, 250.0f / 255.0f);
    int tw = 0, th = 0;
    if (font && TTF_SizeUTF8(font, T("sp_load_title"), &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, panel.y + 12,
                 (SDL_Color){235, 240, 245, 255}, "%s", T("sp_load_title"));
    for (int i = 0; i < shown; i++) {
        char lp[300];
        world_archive_path(lp, sizeof(lp), g_world_id);
        double st = 0.0;
        int ns = 0;
        save_probe(lp, list[i], &st, &ns, NULL, 0, NULL, 0);
        char tbuf[40];
        format_time(st, tbuf, sizeof(tbuf));
        draw_item(glr, font, &items[i], list[i], tbuf,
                  in_rect(&items[i], mx, my));
    }
    SDL_Rect back = {winw / 2 - 80, panel.y + panel.h + 16, 160, 40};
    draw_item(glr, font, &back, T("btn_back"), NULL, in_rect(&back, mx, my));
}

/* Death overlay (VESSEL DESTROYED): shown when the ship crashed into a body
 * or overheated in an atmosphere.  The sim is frozen; the only actions are
 * Load previous save and Exit to main menu. */
#define DEATH_N_ITEMS 2   /* Load previous save, Exit to main menu */
static void death_rects(int winw, int winh, SDL_Rect *panel, SDL_Rect *items) {
    panel->w = 380;
    panel->h = 74 + DEATH_N_ITEMS * 50 + (DEATH_N_ITEMS - 1) * 12 + 24;
    panel->x = winw / 2 - panel->w / 2;
    panel->y = winh / 2 - panel->h / 2;
    int y = panel->y + 74;
    for (int i = 0; i < DEATH_N_ITEMS; i++) {
        items[i].x = panel->x + 20;
        items[i].w = panel->w - 40;
        items[i].y = y;
        items[i].h = 50;
        y += 50 + 12;
    }
}

static void draw_death_menu(GLRenderer *glr, TTF_Font *font, int winw, int winh,
                            int mx, int my, bool crashed, const char *body_name) {
    glr_rect2(glr, 0, 0, (float)winw, (float)winh,
              34.0f / 255.0f, 0.0f, 0.0f, 200.0f / 255.0f);
    SDL_Rect panel, items[DEATH_N_ITEMS];
    death_rects(winw, winh, &panel, items);
    glr_rect2(glr, (float)panel.x, (float)panel.y, (float)panel.w,
              (float)panel.h, 18.0f / 255.0f, 28.0f / 255.0f,
              44.0f / 255.0f, 250.0f / 255.0f);
    char title[128], cause[192];
    snprintf(title, sizeof(title), "%s", T("death_title"));
    if (crashed)
        snprintf(cause, sizeof(cause), T("death_crash"),
                 body_name ? body_name : "?");
    else
        snprintf(cause, sizeof(cause), "%s", T("death_heat"));
    int tw = 0, th = 0;
    if (font && TTF_SizeUTF8(font, title, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, panel.y + 12,
                 (SDL_Color){255, 100, 100, 255}, "%s", title);
    if (font && TTF_SizeUTF8(font, cause, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, panel.y + 40,
                 (SDL_Color){190, 200, 212, 255}, "%s", cause);
    const char *labels[DEATH_N_ITEMS];
    labels[0] = T("death_load_save");
    labels[1] = T("death_title_screen");
    for (int i = 0; i < DEATH_N_ITEMS; i++)
        draw_item(glr, font, &items[i], labels[i], NULL,
                  in_rect(&items[i], mx, my));
}

static int death_item_hit(int winw, int winh, int x, int y) {
    SDL_Rect panel, items[DEATH_N_ITEMS];
    death_rects(winw, winh, &panel, items);
    for (int i = 0; i < DEATH_N_ITEMS; i++)
        if (in_rect(&items[i], x, y)) return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Challenge overlays (campaign message / result / failed).            */
/* ------------------------------------------------------------------ */

/* Simple word-wrap: split `text` into lines that fit `max_w` px.  Returns
 * the line count (capped). */
static int wrap_lines(TTF_Font *font, const char *text, int max_w,
                      char lines[][192], int max_lines) {
    int n = 0;
    if (!font || !text || !text[0]) return 0;
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", text);
    char *p = buf;
    while (*p && n < max_lines) {
        int run = 0, last_space = -1;
        while (p[run] && p[run] != '\n') {
            int cl = 1;
            while ((p[run + cl] & 0xC0) == 0x80) cl++;
            char tmp = p[run + cl];
            p[run + cl] = 0;
            int tw = 0;
            bool over = TTF_SizeUTF8(font, p, &tw, NULL) != 0 || tw > max_w;
            p[run + cl] = tmp;
            if (over) break;
            if (p[run] == ' ') last_space = run + cl - 1;
            run += cl;
        }
        int cut = (last_space > 0) ? last_space : run;
        if (cut <= 0) cut = (run > 0 ? run : 1);
        char c = p[cut];
        p[cut] = 0;
        int ln = (int)strlen(p);
        if (ln > 191) ln = 191;
        memcpy(lines[n], p, (size_t)ln);
        lines[n][ln] = 0;
        n++;
        p[cut] = c;
        if (p[cut] == '\n' || p[cut] == ' ') cut++;
        p += cut;
    }
    if (n < max_lines && *p) {
        int ln = (int)strlen(p);
        if (ln > 191) ln = 191;
        memcpy(lines[n], p, (size_t)ln);
        lines[n][ln] = 0;
        n++;
    }
    return n;
}


/* The paged campaign message overlay. */
static void challenge_message_rects(int winw, int winh, SDL_Rect *panel,
                                    SDL_Rect *prev, SDL_Rect *next,
                                    SDL_Rect *close, int *title_y) {
    panel->w = 640;
    panel->h = 280;
    panel->x = winw / 2 - panel->w / 2;
    panel->y = winh / 2 - panel->h / 2;
    *title_y = panel->y + 14;
    prev->w = 80; prev->h = 34; prev->x = panel->x + 24;
    prev->y = panel->y + panel->h - 52;
    next->w = 80; next->h = 34; next->x = panel->x + 112;
    next->y = prev->y;
    close->w = 120; close->h = 36; close->x = panel->x + panel->w - 120 - 24;
    close->y = prev->y;
}

static void draw_challenge_message(GLRenderer *glr, TTF_Font *font, int winw,
                                   int winh, int mx, int my,
                                   const ChallengeState *st,
                                   const ChallengeCampaign *camp) {
    if (!st->modal_open) return;
    glr_rect2(glr, 0, 0, (float)winw, (float)winh, 0.0f, 0.0f, 0.0f,
              170.0f / 255.0f);
    SDL_Rect panel, prev, next, close;
    int title_y;
    challenge_message_rects(winw, winh, &panel, &prev, &next, &close,
                            &title_y);
    glr_rect2(glr, (float)panel.x, (float)panel.y, (float)panel.w,
              (float)panel.h, 18.0f / 255.0f, 28.0f / 255.0f,
              44.0f / 255.0f, 250.0f / 255.0f);
    const ChallengeLevel *lv = &camp->levels[st->level];
    const char *title = challenge_resolve_text(lv->title);
    int tw = 0, th = 0;
    if (font && title && TTF_SizeUTF8(font, title, &tw, &th) == 0)
        glr_text(glr, font, panel.x + 20, title_y,
                 (SDL_Color){235, 210, 110, 255}, "%s", title);
    const char *txt = challenge_msg_text(st, camp);
    char lines[8][192];
    int n = wrap_lines(font, txt ? txt : "", panel.w - 80, lines, 8);
    int ly = title_y + 34;
    for (int i = 0; i < n; i++) {
        glr_text(glr, font, panel.x + 40, ly,
                 (SDL_Color){212, 220, 228, 255}, "%s", lines[i]);
        ly += 22;
    }
    char pgbuf[48];
    snprintf(pgbuf, sizeof(pgbuf), "%d / %d", st->page + 1, st->n_pages);
    if (font && TTF_SizeUTF8(font, pgbuf, &tw, &th) == 0)
        glr_text(glr, font, panel.x + 210, prev.y + 8,
                 (SDL_Color){150, 160, 172, 255}, "%s", pgbuf);
    draw_item(glr, font, &prev, "<", NULL, in_rect(&prev, mx, my));
    draw_item(glr, font, &next, ">", NULL, in_rect(&next, mx, my));
    draw_item(glr, font, &close, T("btn_close"), NULL, in_rect(&close, mx, my));
}


/* Result overlay (level complete): stars, time, Δv, [Next][Replay][Menu]. */
#define CH_RESULT_N_ITEMS 3
static void challenge_result_rects(int winw, int winh, SDL_Rect *panel,
                                   SDL_Rect *items, int *title_y) {
    panel->w = 420;
    panel->h = 96 + CH_RESULT_N_ITEMS * 44 + (CH_RESULT_N_ITEMS - 1) * 10 + 24;
    panel->x = winw / 2 - panel->w / 2;
    panel->y = winh / 2 - panel->h / 2;
    *title_y = panel->y + 14;
    int y = panel->y + 92;
    for (int i = 0; i < CH_RESULT_N_ITEMS; i++) {
        items[i].x = panel->x + 24;
        items[i].w = panel->w - 48;
        items[i].y = y;
        items[i].h = 44;
        y += 44 + 10;
    }
}

static void draw_challenge_result(GLRenderer *glr, TTF_Font *font, int winw,
                                  int winh, int mx, int my,
                                  const ChallengeState *st,
                                  const ChallengeCampaign *camp,
                                  bool can_next) {
    (void)camp;
    (void)can_next;
    glr_rect2(glr, 0, 0, (float)winw, (float)winh, 0.0f, 0.0f, 0.0f,
              170.0f / 255.0f);
    SDL_Rect panel, items[CH_RESULT_N_ITEMS];
    int title_y;
    challenge_result_rects(winw, winh, &panel, items, &title_y);
    glr_rect2(glr, (float)panel.x, (float)panel.y, (float)panel.w,
              (float)panel.h, 18.0f / 255.0f, 28.0f / 255.0f,
              44.0f / 255.0f, 250.0f / 255.0f);
    int tw = 0, th = 0;
    if (font && TTF_SizeUTF8(font, T("ch_result_title"), &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, title_y,
                 (SDL_Color){110, 235, 130, 255}, "%s", T("ch_result_title"));
    /* Stars: ★★★ / ★★☆ / ★☆☆ / ☆☆☆. */
    char starstr[16] = {0};
    for (int i = 0; i < 3; i++) {
        if (i < st->stars) strcat(starstr, "\xE2\x98\x85");
        else strcat(starstr, "\xE2\x98\x86");
    }
    if (font && TTF_SizeUTF8(font, starstr, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, title_y + 26,
                 (SDL_Color){255, 205, 70, 255}, "%s", starstr);
    char tbuf[48], dvbuf[64];
    format_time(st->used_time, tbuf, sizeof(tbuf));
    snprintf(dvbuf, sizeof(dvbuf), "%.1f m/s", st->used_dv);
    char stat[192];
    snprintf(stat, sizeof(stat), T("ch_lbl_stats"), tbuf, dvbuf);
    if (font && TTF_SizeUTF8(font, stat, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, title_y + 54,
                 (SDL_Color){190, 200, 212, 255}, "%s", stat);
    const char *labels[CH_RESULT_N_ITEMS];
    labels[0] = T("btn_next_level");
    labels[1] = T("btn_replay");
    labels[2] = T("death_title_screen");
    for (int i = 0; i < CH_RESULT_N_ITEMS; i++)
        draw_item(glr, font, &items[i], labels[i], NULL,
                  in_rect(&items[i], mx, my));
}

static int challenge_result_item_hit(int winw, int winh, int x, int y) {
    SDL_Rect panel, items[CH_RESULT_N_ITEMS];
    int title_y;
    challenge_result_rects(winw, winh, &panel, items, &title_y);
    for (int i = 0; i < CH_RESULT_N_ITEMS; i++)
        if (in_rect(&items[i], x, y)) return i;
    return -1;
}


/* Failed-level overlay (replaces the death menu while a level is active and
 * fail_on_death is set). */
#define CH_FAIL_N_ITEMS 2
static void challenge_failed_rects(int winw, int winh, SDL_Rect *panel,
                                   SDL_Rect *items, int *title_y) {
    panel->w = 380;
    panel->h = 74 + CH_FAIL_N_ITEMS * 50 + (CH_FAIL_N_ITEMS - 1) * 12 + 24;
    panel->x = winw / 2 - panel->w / 2;
    panel->y = winh / 2 - panel->h / 2;
    *title_y = panel->y + 14;
    int y = panel->y + 74;
    for (int i = 0; i < CH_FAIL_N_ITEMS; i++) {
        items[i].x = panel->x + 20;
        items[i].w = panel->w - 40;
        items[i].y = y;
        items[i].h = 50;
        y += 50 + 12;
    }
}

static void draw_challenge_failed(GLRenderer *glr, TTF_Font *font, int winw,
                                  int winh, int mx, int my,
                                  const ChallengeState *st,
                                  const ChallengeCampaign *camp) {
    glr_rect2(glr, 0, 0, (float)winw, (float)winh,
              34.0f / 255.0f, 0.0f, 0.0f, 200.0f / 255.0f);
    SDL_Rect panel, items[CH_FAIL_N_ITEMS];
    int title_y;
    challenge_failed_rects(winw, winh, &panel, items, &title_y);
    glr_rect2(glr, (float)panel.x, (float)panel.y, (float)panel.w,
              (float)panel.h, 18.0f / 255.0f, 28.0f / 255.0f,
              44.0f / 255.0f, 250.0f / 255.0f);
    const ChallengeLevel *lv = &camp->levels[st->level];
    int tw = 0, th = 0;
    if (font && TTF_SizeUTF8(font, T("ch_failed_title"), &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, title_y,
                 (SDL_Color){255, 100, 100, 255}, "%s", T("ch_failed_title"));
    const char *cause = challenge_resolve_text(lv->title);
    if (font && cause && TTF_SizeUTF8(font, cause, &tw, &th) == 0)
        glr_text(glr, font, winw / 2 - tw / 2, title_y + 28,
                 (SDL_Color){190, 200, 212, 255}, "%s", cause);
    const char *labels[CH_FAIL_N_ITEMS];
    labels[0] = T("btn_retry");
    labels[1] = T("death_title_screen");
    for (int i = 0; i < CH_FAIL_N_ITEMS; i++)
        draw_item(glr, font, &items[i], labels[i], NULL,
                  in_rect(&items[i], mx, my));
}

static int challenge_failed_item_hit(int winw, int winh, int x, int y) {
    SDL_Rect panel, items[CH_FAIL_N_ITEMS];
    int title_y;
    challenge_failed_rects(winw, winh, &panel, items, &title_y);
    for (int i = 0; i < CH_FAIL_N_ITEMS; i++)
        if (in_rect(&items[i], x, y)) return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Headless flow-test harness (--test-flow).                          */
/*                                                                     */
/* Runs the real menu / world / launch / pause logic without any X     */
/* server or input device: scripted SDL events are pushed in-process   */
/* with SDL_PushEvent (so the game's own event loop sees them), and    */
/* the harness asserts the resulting mode transitions + side effects.  */
/* Launch with SDL_VIDEODRIVER=offscreen for a fully headless run.     */
/* ------------------------------------------------------------------ */
typedef struct {
    char id[128];      /* world archive id under saves/ (saves/<id>.pwz) */
    char name[128];    /* display name from meta.name (not the filename) */
    char path[320];    /* probe path: saves/<id>.pwz */
    double sim_time;
    int n_ships;
} WorldEntry;
static int list_world_saves(WorldEntry *out, int cap);

/* Sanitize a world/savepoint name into a safe archive id:
 * lowercase, spaces -> '_', strip anything else; empty -> "world". */
static void sanitize_id(const char *name, char *out, size_t n) {
    size_t j = 0;
    if (!name) name = "";
    for (size_t i = 0; name[i] && j + 1 < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c == ' ') { out[j++] = '_'; }
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out[j++] = (char)c;
        else if (c >= 'A' && c <= 'Z')
            out[j++] = (char)(c - 'A' + 'a');
        else if (c == '-' || c == '_' || c == '.')
            out[j++] = (char)c;
        /* other characters (including utf-8 tails) are dropped */
    }
    out[j] = 0;
    if (j == 0) snprintf(out, n, "world");
}

/* saves/<id>.pwz - one PRAAR archive per world, holding every savepoint. */
static void world_archive_path(char *buf, size_t n, const char *id) {
    char sid[128];
    sanitize_id(id, sid, sizeof(sid));
    snprintf(buf, n, "saves/%s.pwz", sid);
}

/* Rename a world: re-tag every savepoint's display name; when the sanitized
 * id changes the archive moves to saves/<newid>.pwz.  Returns false on a
 * name collision or IO failure. */
static bool world_rename(const WorldEntry *we, const char *new_name) {
    char nid[128];
    sanitize_id(new_name, nid, sizeof(nid));
    if (!new_name[0] || strcmp(nid, we->id) == 0)
        return save_rename(we->path, we->path, new_name);
    char newpath[320];
    world_archive_path(newpath, sizeof(newpath), nid);
    if (plat_file_exists(newpath)) return false;   /* collision */
    return save_rename(we->path, newpath, new_name);
}

/* Savepoint slots in a world archive ("latest" first, then alphabetical). */
static int list_savepoints(const char *world_id, char out[][128], int cap) {
    char path[320];
    world_archive_path(path, sizeof(path), world_id);
    return save_list_savepoints(path, out, cap);
}

#if PRINCIPIA_DEV
/* ------------------------------------------------------------------ */
/* Dev-only headless test harness.  Compiled out of release builds    */
/* (see build.h): the --test-* CLI switches are not parsed, so the    */
/* g_test_* state below can never be set, and the harness functions   */
/* below are removed entirely.                                        */
/* ------------------------------------------------------------------ */
static bool g_test_active = false;   /* --test-flow given */
static bool g_test_drag = false;     /* --test-drag given */
static bool g_test_fire = false;     /* --test-fire given (load-phase) */
static bool g_test_fire_save = false; /* --test-fire-save given */
static bool g_test_reentry = false;  /* --test-reentry given */
static bool g_test_plan = false;     /* --test-plan given */
static bool g_test_death = false;    /* --test-death given */
static bool g_test_rcs = false;      /* --test-rcs given */
static bool g_test_autoburn = false; /* --test-autoburn given */
static bool g_test_campaign = false; /* --test-campaign given */
static bool g_test_finished = false;
/* True while ANY scripted test is driving the event loop. */
static bool test_mode(void) {
    return g_test_active || g_test_drag || g_test_fire ||
           g_test_fire_save || g_test_reentry || g_test_plan ||
           g_test_death || g_test_rcs || g_test_autoburn ||
           g_test_campaign;
}
static int g_test_consumed = 0;
static int g_test_total = 0;
static double g_test_yaw0 = 0.0, g_test_pitch0 = 0.0;   /* drag test */
static vec3 g_test_fire_dv0 = {0, 0, 0};       /* fire test: node dv_tnb */
static vec3 g_test_fire_dv_res0 = {0, 0, 0};   /* fire test: resolved impulse */
static bool g_test_fire_edited = false;
static int g_test_fire_frames = 0;             /* frames since the edit */
static bool g_test_reentry_s2 = false;         /* reentry: second session */
static int g_test_reentry_frame = 0;           /* reentry: session-2 frames */
static int g_test_plan_frame = 0;              /* plan probe frame counter */
/* Death test (--test-death): launch, quicksave, deorbit the ship, warp to the
 * crash, then drive the death overlay's Exit-to-main-menu action. */
static int g_test_death_frame = 0;
static bool g_test_death_dampened = false;     /* ship put on a crash course */
static bool g_test_death_died = false;         /* the death overlay came up */
static bool g_test_death_clicked = false;      /* Exit clicked once */
static bool g_test_death_done = false;         /* back on the title screen */
/* RCS test (--test-rcs): launch, toggle RCS mode, HOLD W (KEYDOWN without a
 * matching KEYUP) so the sim must advance at 1x from the frozen 0 notch; the
 * thruster's delta-v proves the orbit actually changed. */
static int g_test_rcs_frame = 0;
static bool g_test_rcs_down = false;           /* W held */
static bool g_test_rcs_done = false;           /* verdict printed */
static double g_test_rcs_t0 = 0.0;             /* dv_used at hold start */
static double g_test_rcs_time0 = 0.0;          /* sim time at hold start */
static vec3 g_test_rcs_vel0 = {0, 0, 0};       /* ship velocity at hold start */
/* Auto-burn test (--test-autoburn): insert a node, press AUTO BURN, and
 * verify the whole chain - warp-to the node, the scheduled burn executes,
 * the warp hits x10 for a long burn, the burn completes and the state
 * returns to idle with the node's Δv delivered. */
static int g_test_autoburn_frame = 0;
static bool g_test_autoburn_done = false;
static bool g_test_autoburn_armed = false;     /* saw the warp-to engage */
static bool g_test_autoburn_burn_seen = false; /* saw burn_kind==1 */
static bool g_test_autoburn_x10 = false;       /* warp was x10 during the burn */
static double g_test_autoburn_dv0 = 0.0;       /* dv_used before the burn */
/* Phantom-node regression phase: after the burn completes, simulate the firing
 * panel re-anchoring its editor to the executed node (matching offset, then a
 * stale one) and verify the game does NOT auto-create a duplicate node. */
static int g_test_autoburn_phase = 0;          /* 1=wait burn, 2=phantom check,
                                                  3=node-drift check,
                                                  4=second auto-burn */
static int g_test_autoburn_p2_frames = 0;
static bool g_test_autoburn_phantom = false;
static double g_test_autoburn_node_off = 0.0;
static vec3 g_test_autoburn_node_dv = {0, 0, 0};
static double g_test_autoburn_node2_bt = 0.0;  /* node 2's fixed burn time */
static int g_test_autoburn_p3_frames = 0;
static double g_test_autoburn_dv1 = 0.0;       /* dv_used before the 2nd burn */
static int g_test_autoburn_p4_frames = 0;
static bool g_test_burn_fail = false;          /* plan probe: predicted burn missing */
static GameMode g_logged_mode = (GameMode)-1;
/* Tag on scripted events (the SDL `which` field is unused by the game's
 * handlers), so the harness counts ONLY its own events - the UI thread
 * keeps pushing wake-up events into the SDL queue, so "queue empty" is
 * never a reliable completion signal. */
#define TEST_MARKER 0x7E5711u

static void test_push_event(const SDL_Event *e) {
    SDL_PushEvent((SDL_Event *)e);
    g_test_total++;
}

static void test_click(int x, int y, Uint32 window_id) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEMOTION;
    e.motion.windowID = window_id;
    e.motion.x = x;
    e.motion.y = y;
    e.motion.which = TEST_MARKER;
    test_push_event(&e);
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEBUTTONDOWN;
    e.button.windowID = window_id;
    e.button.x = x;
    e.button.y = y;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.state = SDL_PRESSED;
    e.button.which = TEST_MARKER;
    test_push_event(&e);
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEBUTTONUP;
    e.button.windowID = window_id;
    e.button.x = x;
    e.button.y = y;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.state = SDL_RELEASED;
    e.button.which = TEST_MARKER;
    test_push_event(&e);
}

static void test_key(SDL_Keycode k) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_KEYDOWN;
    e.key.keysym.sym = k;
    /* SDL_KeyboardEvent has no `which`; tag the unused scancode. */
    e.key.keysym.scancode = (SDL_Scancode)TEST_MARKER;
    test_push_event(&e);
    memset(&e, 0, sizeof(e));
    e.type = SDL_KEYUP;
    e.key.keysym.sym = k;
    e.key.keysym.scancode = (SDL_Scancode)TEST_MARKER;
    test_push_event(&e);
}

/* Push ONLY a KEYDOWN (or KEYUP) so the RCS harness can hold a key across
 * frames: the game's RCS input tracks held axes from KEYDOWN/KEYUP. */
static void test_key_hold(SDL_Keycode k, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.sym = k;
    e.key.keysym.scancode = (SDL_Scancode)TEST_MARKER;
    test_push_event(&e);
}

/* The scripted flow.  Positions are the 1280x800 window's coordinates
 * (settings.window_w / window_h). */
static void test_launch_click(Uint32 window_id) {
    /* Create-world screen -> the LAUNCH button (centred, at the bottom of
     * the 9-row panel: oy 130 + oh 412 + 16 = y 558..606). */
    test_click(640, 582, window_id);
}

/* Push a scripted SDL_TEXTINPUT (for the savepoint-name / world-name boxes). */
static void test_text(const char *s) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_TEXTINPUT;
    snprintf(e.text.text, sizeof(e.text.text), "%s", s);
    test_push_event(&e);
}

static void test_build_script(Uint32 window_id) {
    /* 1. Main menu -> Sandbox item (y 297..355, the first of three). */
    test_click(640, 289, window_id);
    /* 2. World menu -> "Create New World" (y 334..392). */
    test_click(640, 363, window_id);
    /* 3. Launch screen -> LAUNCH button (creates the world + latest.pwz). */
    test_launch_click(window_id);
    /* 4. In the sandbox: Esc opens the pause menu. */
    test_key(SDLK_ESCAPE);
    /* 5. Pause menu -> "Save" (item 1) opens the savepoint-name dialog. */
    test_click(640, 317, window_id);
    /* 6. Type a savepoint name and click OK (dialog Save button). */
    test_text("test");
    test_click(570, 408, window_id);
    /* 7. Esc reopens the pause menu. */
    test_key(SDLK_ESCAPE);
    /* 8. Pause menu -> "Title Screen" (item 4, y 478..528). */
    test_click(640, 503, window_id);
    /* 9. Back at the main menu: Sandbox again. */
    test_click(640, 289, window_id);
    /* 10. World menu -> "Load World" (y 408..466): the world list must show
     * the world (with the savepoint written in step 6). */
    test_click(640, 437, window_id);
}

/* RCS fine-tune test: launch into LEO (warp 0, frozen).  The per-frame harness
 * then toggles RCS mode, holds W, and after ~1 s of 1x advance checks that the
 * thruster delivered real delta-v (proving the sim advanced from the frozen 0
 * notch and the RCS thrust changed the orbit). */
static void test_rcs_script(Uint32 window_id) {
    test_click(640, 289, window_id);   /* menu: sandbox */
    test_click(640, 363, window_id);   /* world: create new world */
    test_launch_click(window_id);      /* launch: LAUNCH button */
}

/* AUTO BURN test: same launch; the per-frame harness then inserts a node and
 * presses the AUTO BURN request through the UI state. */
static void test_autoburn_script(Uint32 window_id) {
    test_click(640, 289, window_id);   /* menu: sandbox */
    test_click(640, 363, window_id);   /* world: create new world */
    test_launch_click(window_id);      /* launch: LAUNCH button */
}

/* Campaign test (--test-campaign): menu -> Campaign -> level 0 -> LAUNCH.
 * Level 0 ("reach_leo") starts on the target orbit, so the ORBIT trigger
 * completes on the first advanced frame; the per-frame harness verifies the
 * completion overlay + progress record and exits with its verdict. */
static void test_campaign_script(Uint32 window_id) {
    test_click(640, 363, window_id);   /* menu: campaign (item 1 of 4) */
    test_click(640, 316, window_id);   /* campaign: level 0 row */
    test_click(640, 470, window_id);   /* level setup: LAUNCH button */
}

/* Re-entry cycle: launch -> pause -> Title Screen -> launch again, then the
 * whole cycle a second time (a SECOND teardown is where resource leaks from
 * the first would surface).  Each new session starts from a clean world. */
static void test_reentry_script(Uint32 window_id) {
    for (int cycle = 0; cycle < 2; cycle++) {
        test_click(640, 289, window_id);   /* menu: sandbox */
        test_click(640, 363, window_id);   /* world: create new world */
        test_launch_click(window_id);      /* launch: LAUNCH button */
        test_key(SDLK_ESCAPE);             /* pause */
        test_click(640, 503, window_id);   /* pause: title screen (item 4) */
    }
    test_click(640, 289, window_id);   /* menu: sandbox (final session) */
    test_click(640, 363, window_id);   /* world: create new world */
    test_launch_click(window_id);      /* launch: LAUNCH button */
}

/* Death cycle: launch -> F5 quicksave (the "previous save" the death menu can
 * restore) -> warp up.  The per-frame harness then dampens the ship's orbital
 * velocity so it deorbits and crashes; the death overlay's Exit-to-main-menu
 * item is clicked by the harness once the death is observed. */
static void test_death_script(Uint32 window_id) {
    test_click(640, 289, window_id);   /* menu: sandbox */
    test_click(640, 363, window_id);   /* world: create new world */
    test_launch_click(window_id);      /* launch: LAUNCH button */
    test_key(SDLK_F5);                 /* quicksave -> saves/quick.json */
    test_key(SDLK_GREATER);            /* warp x10 */
    test_key(SDLK_GREATER);            /* warp x100 */
    test_key(SDLK_GREATER);            /* warp x1000: crash within ~2 s */
}

/* Right-button orbit drag: down, four motion steps with xrel/yrel, up.
 * Starts away from the centre so it cannot hit a burn/node marker (those
 * project near the tracked ship). */
static void test_drag_script(Uint32 window_id) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEBUTTONDOWN;
    e.button.windowID = window_id;
    e.button.x = 300;
    e.button.y = 650;
    e.button.button = SDL_BUTTON_RIGHT;
    e.button.state = SDL_PRESSED;
    e.button.which = TEST_MARKER;
    test_push_event(&e);
    for (int i = 0; i < 4; i++) {
        memset(&e, 0, sizeof(e));
        e.type = SDL_MOUSEMOTION;
        e.motion.windowID = window_id;
        e.motion.x = 300 + (i + 1) * 8;
        e.motion.y = 650 + (i & 1) * 6;
        e.motion.xrel = 8;
        e.motion.yrel = (i & 1) ? 6 : 0;
        e.motion.which = TEST_MARKER;
        test_push_event(&e);
    }
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEBUTTONUP;
    e.button.windowID = window_id;
    e.button.x = 300 + 32;
    e.button.y = 650 + 12;
    e.button.button = SDL_BUTTON_RIGHT;
    e.button.state = SDL_RELEASED;
    e.button.which = TEST_MARKER;
    test_push_event(&e);
}

static const char *mode_name(GameMode m) {
    switch (m) {
    case MODE_MENU: return "menu";
    case MODE_WORLD: return "world";
    case MODE_CAMPAIGN: return "campaign";
    case MODE_LEVEL_SETUP: return "level_setup";
    case MODE_LOAD: return "load";
    case MODE_LAUNCH: return "launch";
    case MODE_SETTINGS: return "settings";
    case MODE_SANDBOX: return "sandbox";
    default: return "?";
    }
}

static void test_log_mode(GameMode m) {
    if (m == g_logged_mode) return;
    g_logged_mode = m;
    if (g_test_active || g_test_drag || g_test_fire ||
        g_test_reentry || g_test_plan || g_test_death || g_test_campaign)
        fprintf(stderr, "TEST: mode -> %d (%s)\n", (int)m, mode_name(m));
}

static void test_finish(GameMode mode, const System *sys, const Camera *cam,
                        const Prediction *pred) {
    if (g_test_reentry) {
        /* Session 2: a clean world (1 ship, no phantom node), and a node
         * typed into the panel must have been inserted AND re-resolved by
         * the fire prediction (dv_tnb 100 -> 150). */
        FlightPlan *tpl = plan_selected((System *)sys);
        bool node_ok = false;
        if (tpl && tpl->n == 1) {
            node_ok = fabs(tpl->m[0].dv_tnb.x - 150.0) < 1e-6 &&
                      fabs(tpl->m[0].dv_tnb.y) < 1e-6 &&
                      fabs(tpl->m[0].dv_tnb.z) < 1e-6;
        }
        bool fire_ok = pred && pred->has_maneuver &&
                       v3_len(pred->dv) > 100.0 && v3_len(pred->dv) < 200.0;
        bool ok = mode == MODE_SANDBOX && sys->n_ships == 1 &&
                  node_ok && fire_ok;
        fprintf(stderr,
                "TEST-REENTRY %s (ships=%d, nodes=%d, dv=%.0f, fire=%.0f m/s, "
                "ev %d/%d)\\n",
                ok ? "PASS" : "FAIL", sys->n_ships, tpl ? tpl->n : -1,
                (tpl && tpl->n > 0) ? tpl->m[0].dv_tnb.x : -1.0,
                pred ? v3_len(pred->dv) : -1.0, g_test_consumed,
                g_test_total);
        exit(ok ? 0 : 1);
    }
    if (g_test_fire) {
        /* The simulated +50 m/s T edit must have been applied to the live
         * node and the fire prediction re-resolved. */
        FlightPlan *tpl = plan_selected((System *)sys);
        vec3 dvv = {0, 0, 0};
        bool ok = false;
        if (tpl && tpl->n > 0) {
            int tf = (tpl->focus >= 0 && tpl->focus < tpl->n) ? tpl->focus : 0;
            dvv = tpl->m[tf].dv_tnb;
            ok = fabs(dvv.x - (g_test_fire_dv0.x + 50.0)) < 1e-6 &&
                 v3_len(v3_sub(dvv, g_test_fire_dv0)) > 1.0;
        }
        bool fire_moved = pred && pred->has_maneuver &&
                          v3_len(v3_sub(pred->dv, g_test_fire_dv_res0)) > 1.0;
        fprintf(stderr,
                "TEST-FIRE %s (dv_tnb %.0f,%.0f,%.0f -> %.0f,%.0f,%.0f, "
                "resolved %.0f -> %.0f)\n",
                (ok && fire_moved) ? "PASS" : "FAIL",
                g_test_fire_dv0.x, g_test_fire_dv0.y, g_test_fire_dv0.z,
                dvv.x, dvv.y, dvv.z,
                v3_len(g_test_fire_dv_res0), pred ? v3_len(pred->dv) : 0.0);
        exit(ok && fire_moved ? 0 : 1);
    }
    if (g_test_drag) {
        /* A right-button drag must have rotated the camera. */
        bool moved = fabs(cam->yaw - g_test_yaw0) > 1e-9 ||
                     fabs(cam->pitch - g_test_pitch0) > 1e-9;
        fprintf(stderr, "TEST-DRAG %s (yaw %.6f -> %.6f, pitch %.6f -> %.6f)\n",
                moved ? "PASS" : "FAIL", g_test_yaw0, cam->yaw,
                g_test_pitch0, cam->pitch);
        exit(moved ? 0 : 1);
    }
    if (g_test_death) {
        /* The ship died (crash/overheat), the death overlay appeared, and the
         * harness clicked Exit to main menu -> we are back on the title.  The
         * world's latest savepoint (F5 target) must exist. */
        bool ok = g_test_death_died && mode == MODE_MENU;
        char lp[300];
        world_archive_path(lp, sizeof(lp), g_world_id);
        double dst = 0.0;
        int dns = 0;
        fprintf(stderr,
                "TEST-DEATH %s (died=%d, latest=%s, mode=%d %s)\n",
                ok ? "PASS" : "FAIL", (int)g_test_death_died,
                save_probe(lp, NULL, &dst, &dns, NULL, 0, NULL, 0) ? "yes"
                                                                   : "no",
                (int)mode, mode_name(mode));
        exit(ok ? 0 : 1);
    }
    bool ok = (mode == MODE_LOAD);
    WorldEntry worlds[16];
    int n = list_world_saves(worlds, 16);
    if (n < 1) ok = false;               /* step 5 wrote a world save */
    /* step 3 launched a ship; the Title Screen then cleared the world (the
     * save file is the record of the launch). */
    fprintf(stderr, "TEST-FLOW %s (mode=%d %s, saves=%d, ships=%d)\n",
            ok ? "PASS" : "FAIL", (int)mode, mode_name(mode), n,
            sys ? sys->n_ships : -1);
    exit(ok ? 0 : 1);
}

/* True when the event is one the harness itself pushed (tagged). */
static bool test_is_script(const SDL_Event *e) {
    switch (e->type) {
    case SDL_MOUSEMOTION: return e->motion.which == TEST_MARKER;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: return e->button.which == TEST_MARKER;
    case SDL_KEYDOWN:
    case SDL_KEYUP: return e->key.keysym.scancode == (SDL_Scancode)TEST_MARKER;
    default: return false;
    }
}

/* Replace SDL_PollEvent while testing (counts consumed script events). */
static bool test_poll_event(SDL_Event *ev) {
    if (!g_test_active && !g_test_drag && !g_test_fire &&
        !g_test_reentry && !g_test_plan)
        return SDL_PollEvent(ev);
    bool got = SDL_PollEvent(ev);
    if (got && test_is_script(ev)) g_test_consumed++;
    return got;
}

#else /* !PRINCIPIA_DEV: release build */

/* Release builds compile the scripted-test harness OUT entirely.  The state
 * below (and the two always-false / passthrough functions) exist only so the
 * (inert) driver blocks embedded in the main loop still compile: the --test-*
 * switches are not parsed, so every flag stays false and no harness can ever
 * run.  The harness itself - script builders, event tagging, the PASS/FAIL
 * reporters - does not exist in a release binary.  Only the state actually
 * referenced by the ungated (inert) blocks is kept; the death/rcs/campaign
 * drivers are compiled out together with their state. */
static bool g_test_active = false, g_test_drag = false;
static bool g_test_fire = false, g_test_fire_save = false;
static bool g_test_reentry = false, g_test_plan = false;
static bool g_test_death = false, g_test_rcs = false;
static bool g_test_autoburn = false, g_test_campaign = false;
static bool g_test_finished = false;
static vec3 g_test_fire_dv0 = {0, 0, 0}, g_test_fire_dv_res0 = {0, 0, 0};
static bool g_test_fire_edited = false;
static bool g_test_reentry_s2 = false;
static int g_test_reentry_frame = 0;
static int g_test_plan_frame = 0;
static int g_test_autoburn_frame = 0;
static bool g_test_autoburn_done = false, g_test_autoburn_armed = false;
static bool g_test_autoburn_burn_seen = false, g_test_autoburn_x10 = false;
static double g_test_autoburn_dv0 = 0.0;
static int g_test_autoburn_phase = 0, g_test_autoburn_p2_frames = 0;
static bool g_test_autoburn_phantom = false;
static double g_test_autoburn_node_off = 0.0;
static vec3 g_test_autoburn_node_dv = {0, 0, 0};
static double g_test_autoburn_node2_bt = 0.0;
static int g_test_autoburn_p3_frames = 0, g_test_autoburn_p4_frames = 0;
static double g_test_autoburn_dv1 = 0.0;
static bool g_test_burn_fail = false;

static bool test_mode(void) { return false; }

static bool test_poll_event(SDL_Event *ev) { return SDL_PollEvent(ev); }

#endif /* PRINCIPIA_DEV */

/* World list: every saves/<id>.pwz archive is a world (probed through its
 * "latest" savepoint; display names come from the state JSON meta.name, not
 * the filenames).  Newest (highest sim time) first.  Returns the number
 * listed. */
static int list_world_saves(WorldEntry *out, int cap) {
    char names[128][300];
    int nf = plat_list_dir("saves", names, 128);
    if (nf <= 0) return 0;
    int n = 0;
    for (int i = 0; i < nf && n < cap; i++) {
        const char *nm = names[i];
        size_t len = strlen(nm);
        if (len < 4 || strcmp(nm + len - 4, ".pwz") != 0) continue;
        char full[300];
        /* nm is at most 300 bytes; cap the prefix copy so saves/ + name fits. */
        size_t ncap = len < sizeof(full) - 7 ? len : sizeof(full) - 7;
        snprintf(full, sizeof(full), "saves/%.*s", (int)ncap, nm);
        WorldEntry we;
        memset(&we, 0, sizeof(we));
        if (!save_probe(full, NULL, &we.sim_time, &we.n_ships, NULL, 0,
                        we.name, sizeof(we.name)))
            continue;
        if (!we.name[0]) snprintf(we.name, sizeof(we.name), "%.*s",
                                  (int)(len - 4), nm);
        snprintf(we.id, sizeof(we.id), "%.*s", (int)(len - 4), nm);
        /* we.path (300) == "saves/" + nm: cap nm so it always fits. */
        size_t ncap2 = len < sizeof(we.path) - 7 ? len : sizeof(we.path) - 7;
        snprintf(we.path, sizeof(we.path), "saves/%.*s", (int)ncap2, nm);
        out[n++] = we;
    }
    /* Newest (highest sim time) first. */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (out[j].sim_time > out[i].sim_time) {
                WorldEntry t = out[i];
                out[i] = out[j];
                out[j] = t;
            }
    return n;
}

/* argv[0] for the death-reload re-exec (set in main). */
static const char *g_argv0 = NULL;

/* "Load previous save" from the death overlay: re-exec into --load with the
 * current world's latest savepoint when one exists, else the newest world's
 * latest savepoint.  A full re-init restarts the kernel / frames / UI
 * consistently (the same path F9 uses). */
static void death_reload_previous(void) {
    static char pathbuf[320];
    const char *path = NULL;
    char lp[300];
    world_archive_path(lp, sizeof(lp), g_world_id);
    double st = 0.0;
    int ns = 0;
    if (g_world_id[0] && save_probe(lp, NULL, &st, &ns, NULL, 0, NULL, 0)) {
        path = lp;
    } else {
        WorldEntry worlds[16];
        int n = list_world_saves(worlds, 16);
        if (n > 0) {
            snprintf(pathbuf, sizeof(pathbuf), "%s", worlds[0].path);
            path = pathbuf;
        }
    }
    if (!path) return;   /* no previous save: stay on the death screen */
    /* Flush before the process is replaced. */
    SDL_Delay(200);
    plat_restart(g_argv0, path);
}
/* The prediction worker computes the unperturbed trajectory over the DISPLAY
 * horizon x cache_mult (default 4): the display window slides inside this
 * long cache while warping, so the prediction line never waits on a
 * recompute (the live ship follows the same deterministic trajectory). */
static double prediction_cache_horizon(const ViewConfig *view, double horizon) {
    double m = view->prediction_cache_mult > 0.0
                   ? view->prediction_cache_mult : 4.0;
    return horizon * m;
}

/* Click selects a body for the camera to follow; click again to release.
 * Returns true if the click landed on a body. */
static bool handle_body_select(System *sys, Camera *cam, const Frame *frame,
                               double mx, double my, int *selected) {
    FrameData fd;
    bool ok = frame_data_init(&fd, frame, sys, NULL); /* live transforms only */
    int best = -1;
    double best_d = 1e18;
    for (int i = 0; i < sys->count; i++) {
        vec3 fp = frame_apply(ok ? &fd : NULL, sys, sys->bodies[i].pos);
        double depth;
        vec2 s = cam_project(cam, fp, &depth);
        if (depth <= 1e-6) continue;
        double dx = s.x - mx, dy = s.y - my;
        double d = sqrt(dx * dx + dy * dy);
        double rad = cam_project_radius(cam, fp, sys->bodies[i].def.radius);
        if (rad < 14) rad = 14;
        if (d < rad && d < best_d) {
            best_d = d;
            best = i;
        }
    }
    frame_data_free(&fd);
    if (best < 0) return false;
    if (*selected == best) {
        *selected = -1;         /* click again: release */
        cam->track_body = -1;
    } else {
        *selected = best;
        cam->track_body = best;
    }
    return true;
}

static int g_bench_req = 0;   /* PRINCIPIA_BENCH: prediction recomputes */

/* Flight-plan optimizer job: runs plan_optimize on a dedicated thread against
 * a deep copy of the system (the reference runs it off the main thread too,
 * with a progress callback and a cancel).  On completion the optimised node
 * is adopted back into the live plan. */
typedef struct {
    SDL_Thread *th;
    System sys;             /* deep copy (bodies + vessels) */
    Body *bodies;
    ShipState *ships;
    int node, kind, center; /* center: reference body (-1 = parent) */
    double target;
    volatile bool cancel;
    volatile bool done;
    volatile double progress;
    volatile bool success;
} OptJob;

static int opt_job_main(void *arg) {
    OptJob *j = (OptJob *)arg;
    j->success = plan_optimize(&j->sys, j->node, j->kind, j->target, j->center,
                               &j->cancel, (double *)&j->progress);
    j->done = true;
    return 0;
}

static void opt_job_start(OptJob *j, const System *sys, int node, int kind,
                          double target, int center) {
    memset(j, 0, sizeof(*j));
    j->bodies = (Body *)malloc(sizeof(Body) * (size_t)sys->count);
    memcpy(j->bodies, sys->bodies, sizeof(Body) * (size_t)sys->count);
    if (sys->n_ships > 0) {
        j->ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)sys->n_ships);
        memcpy(j->ships, sys->ships, sizeof(ShipState) * (size_t)sys->n_ships);
        /* Deep-copy the plan sets: the optimizer thread reads/rewrites the
         * plan, and a live plan_insert could realloc the shared arrays while
         * the job runs. */
        for (int i = 0; i < sys->n_ships; i++) {
            memset(&j->ships[i].plan_set, 0, sizeof(FlightPlans));
            plan_set_copy_into(&j->ships[i].plan_set,
                               &sys->ships[i].plan_set);
        }
    }
    j->sys = *sys;
    j->sys.bodies = j->bodies;
    j->sys.ships = j->ships;
    j->sys.work = NULL;
    j->sys.anchor = NULL;
    j->node = node;
    j->kind = kind;
    j->target = target;
    j->center = center;
    j->th = SDL_CreateThread(opt_job_main, "opt", j);
}

/* Adopt a finished job's optimised node into the live plan (node index, plan
 * selection AND active ship must still match); returns true when changed. */
static bool opt_job_take(OptJob *j, System *sys) {
    if (!j->done) return false;
    bool changed = false;
    FlightPlan *live_pl = plan_selected(sys);
    FlightPlan *job_pl = plan_selected(&j->sys);
    if (j->success && live_pl && job_pl && j->node >= 0 &&
        j->node < live_pl->n) {
        const Manoeuvre *o = &job_pl->m[j->node];
        Manoeuvre *live = &live_pl->m[j->node];
        if (!live->executed &&
            (fabs(o->dv_tnb.x - live->dv_tnb.x) > 1e-9 ||
             fabs(o->dv_tnb.y - live->dv_tnb.y) > 1e-9 ||
             fabs(o->dv_tnb.z - live->dv_tnb.z) > 1e-9 ||
             fabs(o->burn_time - live->burn_time) > 1e-6)) {
            live->dv_tnb = o->dv_tnb;
            live->burn_time = o->burn_time;
            changed = true;
        }
    }
    if (j->th) SDL_WaitThread(j->th, NULL);
    j->th = NULL;
    if (j->ships) {
        for (int i = 0; i < j->sys.n_ships; i++)
            plan_set_free(&j->ships[i].plan_set);
    }
    free(j->bodies);
    j->bodies = NULL;
    free(j->ships);
    j->ships = NULL;
    return changed;
}

static void opt_job_cancel_join(OptJob *j) {
    if (!j->th) return;
    j->cancel = true;
    SDL_WaitThread(j->th, NULL);
    j->th = NULL;
    if (j->ships) {
        for (int i = 0; i < j->sys.n_ships; i++)
            plan_set_free(&j->ships[i].plan_set);
    }
    free(j->bodies);
    j->bodies = NULL;
    free(j->ships);
    j->ships = NULL;
}

/* Back-to-menu world reset: erase EVERYTHING from the finished session - the
 * system state, ships, flight plans, burn state, ephemeris positions, sim
 * clock and integrator scratch - and rebuild a fresh session from the scenario
 * config.  This is "start a new game" but warm: the window, GL context and UI
 * thread stay alive, so re-entering sandbox behaves exactly like the first
 * session instead of inheriting stale state (an old sim_time, stale body
 * positions, a stale anchor, a dead plan, stuck RCS keys, a high warp notch).
 * The sequence mirrors the startup code (config_load -> strip the template
 * ship -> open the kernel set -> refresh), so a second entry is identical. */
static void sandbox_reset_world(System *sys, ViewConfig *view, SpkSet *spk,
                                const char *config_path, bool interactive,
                                bool rcs_held[7], const Settings *settings) {
TEARDOWN_TRACE("teardown: reset world\n");
    memset(rcs_held, 0, 7 * sizeof(bool));   /* no stuck thruster keys */
    system_free(sys);                        /* drop the old world entirely */
    if (!config_load(config_path, sys, view)) {
        fprintf(stderr, "teardown: could not reload %s\n", config_path);
        return;
    }
    /* App-settings trail budgets override the config defaults (as startup). */
    if (settings) {
        sys->icfg.trail_cap_total = settings->prediction_cap_total;
        sys->icfg.trail_cap_min = settings->prediction_cap_min;
    }
    /* Interactive sessions fly no template ship: the launch screen creates
     * the one sandbox vessel from the freshly captured rocket. */
    if (interactive) {
        capture_default_rocket(sys);
        strip_config_ships(sys);
    }
    /* Re-open the kernel set from the (re-read) config list and re-apply the
     * missing-kernel / out-of-coverage fallback: bodies whose kernels are
     * gone or do not cover the epoch are demoted to the integrator again,
     * starting from their stored J2000 states.  Always free the previous
     * session's set first (the config may have changed between sessions). */
    system_ephemeris_close(sys, spk);
    bool need_ephem = false;
    for (int i = 0; i < sys->count; i++)
        if (sys->bodies[i].def.ephemeris) { need_ephem = true; break; }
    if (need_ephem) {
        system_ephemeris_open(sys, spk);
        system_refresh_ephemeris(sys);
    }
}

/* Full sandbox-session teardown (pause menu's Title screen, Load world, level
 * result / death overlays): stop the prediction worker, free the history
 * trails, cancel the optimizer, hide the UI panel windows (the thread stays
 * alive - a mid-X11-render destroy is the freeze risk), then ERASE the whole
 * session and rebuild a fresh one from the scenario config (see
 * sandbox_reset_world), so the next sandbox entry starts from a brand-new
 * game session instead of inheriting stale state. */
static void sandbox_teardown(PredWorker *pw, System *sys, Trail **live_history,
                             OptJob *optjob, UIState *ui, bool *ui_started,
                             int *frame_slot, Frame *frame,
                             const Frame *slots, Camera *cam,
                             bool *firing_center_locked, bool *sandbox_ready,
                             bool *just_launched, Prediction **pred,
                             double *gen_last_off, double *gen_last_dv,
                             const char *config_path, ViewConfig *view,
                             SpkSet *spk, bool interactive, int *warp_idx,
                             bool rcs_held[7], const Settings *settings) {
TEARDOWN_TRACE("teardown: start\n");
    pred_worker_stop(pw);
TEARDOWN_TRACE("teardown: pred worker stopped\n");
    if (*live_history) {
        for (int i = 0; i < sys->count; i++)
            trail_free(&(*live_history)[i]);
        free(*live_history);
        *live_history = NULL;
    }
    opt_job_cancel_join(optjob);
TEARDOWN_TRACE("teardown: opt joined\n");
    *sandbox_ready = false;
    *just_launched = false;
    *pred = NULL;
    if (*ui_started) {
        /* Keep the UI thread + panel windows ALIVE across the Title Screen /
         * Load World: stopping the thread (SDL_WaitThread) and destroying the
         * panel windows from the game thread while the UI thread is mid-X11
         * render is the freeze risk.  Instead hide every panel so the menu /
         * load screen is clean, and reset the one-shot request fields so the
         * next sandbox entry starts fresh (its init re-pushes frames / bodies
         * / vessels to the same thread and re-shows the main panel).  The
         * thread and windows are torn down once, at final quit. */
        SDL_LockMutex(ui->mutex);
        for (int i = 0; i < 6; i++) ui->panel_want[i] = false;   /* 6 panels */
        ui->focus_node_request = -1;
        ui->firing_frame_request = -1;
        ui->frame_request = -1;
        ui->warp_to_request = WARP_TO_NOREQ;
        ui->node_insert = false;
        ui->node_delete = false;
        ui->opt_request = false;
        ui->opt_cancel = false;
        ui->version++;
        SDL_UnlockMutex(ui->mutex);
        ui_sync_panel_windows(ui);
    }
TEARDOWN_TRACE("teardown: ui hidden\n");
    /* ERASE the whole finished session and rebuild a fresh one from the
     * scenario config (a new game session, warm - the window / GL / UI thread
     * stay alive).  The new session starts with a clean sim clock, pristine
     * J2000 ephemeris states, no ships / plans / burn state, and re-applied
     * kernel fallback; a re-entry then behaves exactly like the first one. */
    sandbox_reset_world(sys, view, spk, config_path, interactive, rcs_held,
                        settings);
    *warp_idx = 0;               /* a new session starts frozen, like the first */
    *frame_slot = 0;
    *frame = slots[0];               /* back to HCI */
    cam->track_body = -1;
    cam_look(cam, v3(0, 0, 0));
    *firing_center_locked = false;
    /* Reset the panel-edit sentinel so the first frame of the next session
     * cannot insert a phantom zero-Δv node. */
    *gen_last_off = 3600.0;
    gen_last_dv[0] = gen_last_dv[1] = gen_last_dv[2] = 0.0;
}

/* Build the game-level SaveContext and write the current state to `path`. */
static bool write_save_file(const System *sys, const Camera *cam,
                            int frame_slot, int n_firing,
                            const int firing_center_of[64], int pred_exp,
                            int body_pred_exp,
                            double history_window, double fire_horizon,
                            const char *scenario, const char *path,
                            const Trail *live_history,
                            const ChallengeState *chst,
                            const char *world_name, const char *savepoint) {
    SaveContext sc = {0};
    sc.cam_yaw = cam->yaw;
    sc.cam_pitch = cam->pitch;
    sc.cam_dist = cam->dist;
    sc.cam_focus = v3(cam->fx, cam->fy, cam->fz);
    sc.cam_track = cam->track_body;
    sc.frame_slot = frame_slot;
    sc.firing_frame_slot = -1;
    const ShipState *ash = system_active_ship_c(sys);
    for (int i = 0; i < n_firing; i++)
        if (ash && firing_center_of[i] == ash->firing_center) {
            sc.firing_frame_slot = i;
            break;
        }
    sc.pred_exp = pred_exp;
    sc.body_pred_exp = body_pred_exp;
    sc.history_seconds = history_window;
    sc.fire_predict_seconds = fire_horizon;
    snprintf(sc.scenario, sizeof(sc.scenario), "%s", scenario);
    snprintf(sc.name, sizeof(sc.name), "%s",
             world_name && world_name[0] ? world_name : "");
    snprintf(sc.savepoint, sizeof(sc.savepoint), "%s",
             savepoint && savepoint[0] ? savepoint : "");
    /* Challenge/campaign context. */
    sc.level = chst && chst->active ? chst->level : -1;
    sc.level_start_time = chst ? chst->start_time : 0.0;
    sc.level_start_dv = chst ? chst->start_dv : 0.0;
    for (int i = 0; i < 6; i++)
        sc.editable[i] = chst ? chst->editable[i] : NAN;
    /* The ship's full flight-history trail (delta-coded into the archive's
     * "<savepoint>.hist" entry). */
    sc.history = NULL;
    if (live_history) {
        int si = system_ship_index(sys);
        if (si >= 0 && si < sys->count && live_history[si].count > 0)
            sc.history = &live_history[si];
    }
    return save_write(sys, &sc, path);
}
int main(int argc, char **argv) {
    g_argv0 = argv[0];
    /* The dashboard runs on its own thread with a second SDL window, and
     * SDL2's X11 video driver is not thread-safe (both threads share the
     * same display connection). XInitThreads() serialises Xlib calls so the
     * two windows can't corrupt each other's X protocol. Must run before
     * any SDL_Init video work.  (Windows' Win32 driver has its own locks;
     * nothing to do there.) */
#if defined(__unix__) && !defined(_WIN32)
    XInitThreads();
#endif

    const char *config_path = NULL;
    const char *settings_path = "settings.json";   /* cwd, external (language only) */
    const char *screenshot_path = NULL;
    const char *track_name = NULL;
#if PRINCIPIA_DEV
    const char *save_path_cli = NULL;   /* --save <path>: save and exit (dev-only) */
#endif
    const char *load_path_cli = NULL;   /* --load <path>: start from a save
                                         * (used by the game's own savepoint
                                         * picker / death-reload to restart
                                         * into a world; internal handoff) */
    double zoom_mult = 1.0;
    double pitch_override = 0.0, yaw_override = 0.0, dist_override = 0.0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--load") && i + 1 < argc) load_path_cli = argv[++i];
#if PRINCIPIA_DEV
        else if (!strcmp(argv[i], "--config") && i + 1 < argc) config_path = argv[++i];
        else if (!strcmp(argv[i], "--settings") && i + 1 < argc) settings_path = argv[++i];
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) screenshot_path = argv[++i];
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) save_path_cli = argv[++i];
        else if (!strcmp(argv[i], "--track") && i + 1 < argc) track_name = argv[++i];
        else if (!strcmp(argv[i], "--zoom") && i + 1 < argc) zoom_mult = atof(argv[++i]);
        else if (!strcmp(argv[i], "--pitch") && i + 1 < argc) pitch_override = atof(argv[++i]);
        else if (!strcmp(argv[i], "--yaw") && i + 1 < argc) yaw_override = atof(argv[++i]);
        else if (!strcmp(argv[i], "--dist") && i + 1 < argc) dist_override = atof(argv[++i]);
        else if (!strcmp(argv[i], "--test-flow")) g_test_active = true;
        else if (!strcmp(argv[i], "--test-drag")) g_test_drag = true;
        else if (!strcmp(argv[i], "--test-fire")) g_test_fire = true;
        else if (!strcmp(argv[i], "--test-fire-save")) g_test_fire_save = true;
        else if (!strcmp(argv[i], "--test-reentry")) g_test_reentry = true;
        else if (!strcmp(argv[i], "--test-plan")) g_test_plan = true;
        else if (!strcmp(argv[i], "--test-death")) g_test_death = true;
        else if (!strcmp(argv[i], "--test-rcs")) g_test_rcs = true;
        else if (!strcmp(argv[i], "--test-autoburn")) g_test_autoburn = true;
        else if (!strcmp(argv[i], "--test-campaign")) g_test_campaign = true;
#endif
    }

    /* App-level settings (window, camera, trails, language, debug/bench).
     * Precedence: CLI > PRINCIPIA_* env > settings.json > built-in defaults.
     * The static settings live in the packed res00.dat (config/static.json);
     * the EXTERNAL settings.json (cwd) carries only the language item and is
     * generated on first run (default: English). */
    {
        /* Mount the packed resource archive (res00.dat): PRINCIPIA_DATA, then
         * res00.dat next to the executable, then ./res00.dat.  Missing/corrupt
         * is not fatal - the VFS falls back to the loose files on disk. */
        static char exe_dat[512];
        exe_dat[0] = 0;
        const char *gd = NULL;
#if PRINCIPIA_DEV
        gd = getenv("PRINCIPIA_DATA");
#endif
        if (gd && gd[0]) {
            exe_dat[0] = 0;   /* keep the exact env path */
            snprintf(exe_dat, sizeof(exe_dat), "%s", gd);
        } else {
            /* res00.dat next to the executable (exe-dir via the platform
             * layer - /proc/self/exe on Linux, GetModuleFileName on Windows;
             * both handle an argv[0] that is relative, has spaces, or uses
             * backslashes). */
            char edir[512];
            plat_exe_dir(edir, sizeof(edir));
            if (edir[0] && strlen(edir) + 12 < sizeof(exe_dat))
                snprintf(exe_dat, sizeof(exe_dat), "%sres00.dat", edir);
            else
                snprintf(exe_dat, sizeof(exe_dat), "res00.dat");
            gd = exe_dat;
        }
        bool mounted = vfs_init(gd);
        const char *mounted_path = mounted ? gd : NULL;
        if (!mounted && strcmp(gd, "res00.dat") != 0 &&
            plat_file_readable("res00.dat") && vfs_init("res00.dat")) {
            mounted = true;
            mounted_path = "res00.dat";
        }
        if (mounted) {
            printf("data: %s (packed, %d resource entries)\n", mounted_path,
                   vfs_entry_count());
        } else {
            printf("data: %s not found - running with loose config files\n",
                   gd);
        }

        /* Planet/moon surface textures: res01.dat (DDS, XOR-only pack).
         * Missing is fine - the renderer then keeps the flat colours. */
        static char exe_tex[512];
        exe_tex[0] = 0;
        const char *tp = NULL;
#if PRINCIPIA_DEV
        tp = getenv("PRINCIPIA_TEX");
#endif
        if (tp && tp[0]) {
            snprintf(exe_tex, sizeof(exe_tex), "%s", tp);
        } else {
            char edir[512];
            plat_exe_dir(edir, sizeof(edir));
            if (edir[0] && strlen(edir) + 12 < sizeof(exe_tex))
                snprintf(exe_tex, sizeof(exe_tex), "%sres01.dat", edir);
            else
                snprintf(exe_tex, sizeof(exe_tex), "res01.dat");
            tp = exe_tex;
        }
        if (!tex_init(tp) && strcmp(tp, "res01.dat") != 0 &&
            plat_file_readable("res01.dat")) {
            tex_init("res01.dat");
        }
    }
    Settings settings;
    settings_load(settings_path, &settings);
    /* First run: generate the external settings.json (language only, default
     * English = ""). */
    if (!vfs_file_exists(settings_path)) {
        if (settings_save(settings_path, &settings))
            printf("settings: wrote %s (language %s)\n", settings_path,
                   settings.language[0] ? settings.language : "en");
    }
#if PRINCIPIA_DEV
    bool dbg = settings.debug || getenv("PRINCIPIA_DEBUG") != NULL;
    bool bench = settings.bench || getenv("PRINCIPIA_BENCH") != NULL;
#else
    /* Release: no debug dumps, no benchmark mode. */
    bool dbg = false;
    bool bench = false;
#endif
    if (!config_path) config_path = settings.default_config;

    /* Interactive sessions (no one-shot CLI mode) start at the main menu;
     * --screenshot / --save (dev) / --load / bench go straight into the sim. */
#if PRINCIPIA_DEV
    bool interactive = (screenshot_path == NULL) && !save_path_cli &&
                       !load_path_cli && !bench;
#else
    bool interactive = (screenshot_path == NULL) && !load_path_cli && !bench;
#endif

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    if (TTF_Init() != 0) {
        fprintf(stderr, "TTF_Init: %s\n", TTF_GetError());
    }

    /* The game window needs a GL 3.3 core context; the attribute hints must
     * be set before the window is created. */
    if (!glr_prepare()) {
        fprintf(stderr, "GL: could not request a 3.3 core context\n");
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow(settings.window_title, SDL_WINDOWPOS_CENTERED,
                                       SDL_WINDOWPOS_CENTERED, settings.window_w,
                                       settings.window_h,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL);
    if (!win) {
        fprintf(stderr, "CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    /* The launch screen has no text field anymore, but SDL's text-input
     * pipeline stays warm for future use. */
    if (interactive) SDL_StartTextInput();
    GLRenderer glr;
    if (!glr_init(&glr, win)) {
        fprintf(stderr, "GL: renderer init failed (OpenGL 3.3 required)\n");
        return 1;
    }

    System sys;
    ViewConfig view;
    SaveContext save_ctx = {0};   /* camera/frame/etc. from --load, if any */
    bool from_save = false;
    /* The config always runs first: it supplies the ViewConfig (orbit drag
     * sensitivity, warp rates, launch altitude, Δv increment, ...) and the
     * base solar system / integrator constants.  A save snapshot then
     * overwrites the system with the saved world but leaves the view. */
    if (!config_load(config_path, &sys, &view)) return 1;

    /* Challenge campaign (config/campaign.json).  Optional: a missing or
     * broken campaign file disables the Campaign menu item. */
    ChallengeCampaign campaign;
    ChallengeState chstate;
    memset(&campaign, 0, sizeof(campaign));
    memset(&chstate, 0, sizeof(chstate));
    int campaign_progress[CH_MAX_LEVELS];
    memset(campaign_progress, 0, sizeof(campaign_progress));
    int campaign_sel = -1;                 /* level index on the setup screen */
    /* campaign_editable is a file-scope static (the numeric-field helpers use
     * it); seed it with NAN so a loaded save's NaN entries fall back to the
     * level defaults below. */
    for (int i = 0; i < 6; i++) campaign_editable[i] = NAN;
    bool campaign_loaded = challenge_load("config/campaign.json", &campaign);
    if (campaign_loaded)
        challenge_progress_load("saves/progress.json", &campaign,
                                campaign_progress, CH_MAX_LEVELS);
    if (load_path_cli) {
        /* Start from a world archive instead of the scenario config.  The
         * path may carry a savepoint slot: "saves/<id>.pwz@<savepoint>"
         * (no suffix = "latest"). */
        char load_archive[320], load_slot[128];
        snprintf(load_archive, sizeof(load_archive), "%s", load_path_cli);
        snprintf(load_slot, sizeof(load_slot), "latest");
        char *at = strrchr(load_archive, '@');
        if (at) {
            *at = 0;
            snprintf(load_slot, sizeof(load_slot), "%s", at + 1);
        }
        if (!save_read(load_archive, load_slot, &sys, &save_ctx)) return 1;
        from_save = true;
        printf("loaded save %s@%s: %d bodies at t=%.0f s\n", load_archive,
               load_slot, sys.count, sys.sim_time);
        /* Re-establish the world identity: the display name from the state
         * JSON, the archive id from the path (saves/<id>.pwz). */
        if (save_ctx.name[0])
            snprintf(g_world_name, sizeof(g_world_name), "%s", save_ctx.name);
        else {
            const char *base = strrchr(load_archive, '/');
            const char *stem = (base ? base + 1 : load_archive);
            char tmp[128];
            snprintf(tmp, sizeof(tmp), "%.100s", stem);
            char *dot = strrchr(tmp, '.');
            if (dot) *dot = 0;
            snprintf(g_world_name, sizeof(g_world_name), "%s", tmp);
        }
        char idbuf[128];
        const char *rel = strstr(load_archive, "saves/");
        const char *id_start = rel ? rel + 6 : load_archive;
        char tmp[128];
        snprintf(tmp, sizeof(tmp), "%.100s", id_start);
        char *dot = strrchr(tmp, '.');
        if (dot) *dot = 0;
        snprintf(idbuf, sizeof(idbuf), "%s", tmp);
        sanitize_id(idbuf, g_world_id, sizeof(g_world_id));
        /* Restore the campaign context (level + baselines + editable
         * choices) so a mid-level quicksave/F9 resumes the same challenge. */
        if (campaign_loaded && save_ctx.level >= 0 &&
            save_ctx.level < campaign.n_levels) {
            challenge_start(&chstate, save_ctx.level, &sys);
            chstate.start_time = save_ctx.level_start_time;
            chstate.start_dv = save_ctx.level_start_dv;
            for (int e = 0; e < 6; e++)
                if (!isnan(save_ctx.editable[e]))
                    chstate.editable[e] = save_ctx.editable[e];
            campaign_sel = save_ctx.level;
            for (int e = 0; e < 6; e++)
                campaign_editable[e] =
                    !isnan(save_ctx.editable[e])
                        ? save_ctx.editable[e]
                        : campaign.levels[save_ctx.level].el_value[e];
        }
    } else {
        printf("loaded %s: %d bodies\n", config_path, sys.count);
    }
    /* Interactive sessions start empty: capture the config ship as the launch
     * template, then strip it from the world so the player launches the one
     * sandbox ship from the launch screen. */
    if (interactive) {
        capture_default_rocket(&sys);
        if (!from_save) strip_config_ships(&sys);
    }

    /* App settings override the prediction trail budgets (0 = defaults). */
    sys.icfg.trail_cap_total = settings.prediction_cap_total;
    sys.icfg.trail_cap_min = settings.prediction_cap_min;

    /* JPL ephemeris mode: open the kernel SET (the config's "kernels" list,
     * or the legacy single ephemeris_file) if any body is an ephemeris body,
     * then re-query every one of them at the epoch (their config positions
     * are not used once the kernel is attached). */
    SpkSet spk;
    bool need_ephem = false;
    for (int i = 0; i < sys.count; i++)
        if (sys.bodies[i].def.ephemeris) { need_ephem = true; break; }
    if (need_ephem) {
        if (!system_ephemeris_open(&sys, &spk)) return 1;
        system_refresh_ephemeris(&sys);
        printf("ephemeris: %d kernel(s) (epoch JD %.1f)\n", spk.n,
               sys.epoch_jd);
        for (int i = 0; i < spk.n; i++)
            printf("  kernel %d: %s (%d segments)\n", i,
                   sys.ephemeris_files[i][0] ? sys.ephemeris_files[i]
                                             : sys.ephemeris_file,
                   spk.k[i].nseg);
    } else {
        sys.ephem = NULL;
    }

    /* i18n: lang/<code>.lang, code from PRINCIPIA_LANG (dev), the app settings
     * or the scenario config (in that order). */
    {
        const char *lc = NULL;
#if PRINCIPIA_DEV
        lc = getenv("PRINCIPIA_LANG");
#endif
        if (!lc || !lc[0]) lc = settings.language[0] ? settings.language : NULL;
        if (!lc || !lc[0]) lc = view.language[0] ? view.language : NULL;
        if (lc && lc[0]) {
            char langfile[160];
            snprintf(langfile, sizeof(langfile), "lang/%s.lang", lc);
            lang_load(langfile);
        }
    }

    /* The font is picked AFTER the language is known (find_font only needs
     * Latin + Cyrillic for the bundled languages). */
    const char *font_path = find_font();
    TTF_Font *font = NULL;
    if (font_path) font = TTF_OpenFont(font_path, 14);
    if (!font) fprintf(stderr, "warning: no TTF font found; text disabled\n");

    /* Default burn-plot frame for the active ship: its parent body (ECI for a
     * ship around Earth); HCI (-1) if the ship has no parent. */
    {
        ShipState *sh = system_active_ship(&sys);
        int si = system_ship_index(&sys);
        if (sh && si >= 0) sh->firing_center = frame_find_parent(&sys, si);
    }

    /* Build the reference-frame list: HCI, then for every body its reference
     * frame set - xCI (centred inertial; none for the root, whose HCI frame
     * covers it), xCO (orbit around the parent), xCxF (body-fixed, rotating
     * with the sidereal spin) and L1..L5 of its (parent, body) pair. */
#define MAX_FRAME_SLOTS 320
    Frame slots[MAX_FRAME_SLOTS];
    int n_slots = 0;
    int root_body = -1;
    for (int i = 0; i < sys.count; i++)
        if (frame_find_parent(&sys, i) < 0) { root_body = i; break; }
    int ship_i = system_ship_index(&sys);

    /* Per-body slot indices for the tree builder. */
    int bci_slot[64], orb_slot[64], fixed_slot[64], lp_slot[64][5];
    for (int i = 0; i < 64; i++) {
        bci_slot[i] = orb_slot[i] = fixed_slot[i] = -1;
        for (int j = 0; j < 5; j++) lp_slot[i][j] = -1;
    }

    slots[n_slots++] = (Frame){FRAME_HCI, 0, 0, 0, 0, 0};
    for (int i = 0; i < sys.count && n_slots < MAX_FRAME_SLOTS; i++) {
        int parent = frame_find_parent(&sys, i);
        if (i != root_body) {
            bci_slot[i] = n_slots;
            slots[n_slots++] = (Frame){FRAME_BCI, i, 0, 0, 0, 0};
            if (parent >= 0) {
                orb_slot[i] = n_slots;
                slots[n_slots++] = (Frame){FRAME_ORBITAL, 0, i, 0, 0, 0};
            }
        }
        fixed_slot[i] = n_slots;
        slots[n_slots++] = (Frame){FRAME_BODYFIXED, i, 0, 0, 0, 0};
        if (i != root_body && i != ship_i && parent >= 0)
            for (int l = 1; l <= 5 && n_slots < MAX_FRAME_SLOTS; l++) {
                lp_slot[i][l - 1] = n_slots;
                slots[n_slots++] = (Frame){FRAME_LPOINT, 0, 0, parent, i, l};
            }
    }

    /* Flatten the slots into the reference-frame tree shown in the Frame
     * panel (a la the KSP adapter's selector): HCI root, then each body as a
     * foldable subtree holding its xCI / xCO / xCxF / Lagrange rows, and its
     * moons. */
    UIFrameRow ui_rows[UI_MAX_FRAME_ROWS];
    int n_ui_rows = 0;
    {
        /* HCI root row. */
        ui_rows[n_ui_rows].slot = 0;
        ui_rows[n_ui_rows].depth = 0;
        ui_rows[n_ui_rows].expand_key = -1;
        frame_name(&slots[0], &sys, ui_rows[n_ui_rows].label,
                   sizeof(ui_rows[n_ui_rows].label));
        n_ui_rows++;
    }
    if (n_ui_rows < UI_MAX_FRAME_ROWS && root_body >= 0)
        n_ui_rows = emit_body_rows(&sys, slots, root_body, 0, bci_slot,
                                   orb_slot, fixed_slot, lp_slot,
                                   ui_rows, n_ui_rows);

    /* Burn-plot (xxCI) frame list for the firing panel: HCI plus every
     * body-centred-inertial frame, with the centre body each maps to. */
    char firing_names[64][40];
    int firing_center_of[64];
    int n_firing = 0;
    for (int i = 0; i < n_slots && n_firing < 64; i++) {
        int c;
        if (slots[i].kind == FRAME_HCI) c = -1;
        else if (slots[i].kind == FRAME_BCI) c = slots[i].center_body;
        else continue;
        frame_name(&slots[i], &sys, firing_names[n_firing], 40);
        firing_center_of[n_firing] = c;
        n_firing++;
    }

    /* The burn-plot frame (and therefore the manual-burn directions) defaults
     * to the ship's parent body, so prograde/radial/normal are relative to
     * what the ship actually orbits (KSP behaviour); the user can pick a
     * different frame in the panel, which locks the choice. */
    if (ship_i >= 0) {
        ShipState *sh = system_active_ship(&sys);
        int parent = frame_find_parent(&sys, ship_i);
        if (sh && parent >= 0) sh->firing_center = parent;
    }
    bool firing_center_locked = false;

    /* Initial frame from config (body name, "ORB", or "<P1>-<P2> L<n>"). */
    Frame frame = slots[0];
    int frame_slot = 0;
    if (view.default_frame[0] && strcmp(view.default_frame, "HCI") != 0) {
        for (int i = 0; i < n_slots; i++) {
            if (frame_matches(&slots[i], &sys, view.default_frame)) {
                /* "ORB" now names every body's own orbit frame; the default
                 * starts on the ship's (the old tracked-body behaviour). */
                if (strcmp(view.default_frame, "ORB") == 0 &&
                    slots[i].kind == FRAME_ORBITAL && ship_i >= 0 &&
                    slots[i].focus_body != ship_i)
                    continue;
                frame_slot = i;
                frame = slots[i];
                break;
            }
        }
    }
    /* A loaded save restores the reference-frame slot and the camera pose. */
    if (from_save && save_ctx.frame_slot >= 0 &&
        save_ctx.frame_slot < n_slots) {
        frame_slot = save_ctx.frame_slot;
        frame = slots[frame_slot];
    }

    int winw, winh;
    SDL_GetWindowSize(win, &winw, &winh);
    Camera cam = {0};
    cam.winw = winw;
    cam.winh = winh;
    cam_fit(&cam, &sys, winw, winh);
    /* app settings: camera pose + clamps (overrides cam_fit's defaults). */
    cam.fovy_deg = settings.cam_fovy_deg;
    cam.yaw = settings.cam_yaw;
    cam.pitch = settings.cam_pitch;
    cam.dist_min = settings.cam_dist_min;
    cam.dist_max = settings.cam_dist_max;
    if (frame.kind != FRAME_HCI) {
        /* Refit around the frame origin using frame-relative extent. */
        cam.fx = cam.fy = cam.fz = 0.0;
        double maxr = 1e6;
        for (int i = 0; i < sys.count; i++) {
            double r = v3_len(apply_live(&frame, &sys, sys.bodies[i].pos));
            if (r > maxr) maxr = r;
        }
        double t = tan(cam.fovy_deg * 3.14159265358979323846 / 360.0);
        cam.dist = maxr * 1.4 / t;
    }
    cam.dist /= (zoom_mult > 0.01 ? zoom_mult : 1.0);
    if (pitch_override != 0.0) cam.pitch = pitch_override;
    if (yaw_override != 0.0) cam.yaw = yaw_override;
    if (dist_override > 0.0) cam.dist = dist_override;
    if (track_name) {
        int ti = body_index(&sys, track_name);
        if (ti >= 0) {
            cam.track_body = ti;
            vec3 fp = apply_live(&frame, &sys, sys.bodies[ti].pos);
            cam.fx = fp.x;
            cam.fy = fp.y;
            cam.fz = fp.z;
        }
    }
    if (cam.track_body < 0) cam_look(&cam, v3(0, 0, 0));
    /* A loaded save restores the camera pose (overrides the defaults). */
    if (from_save) {
        cam.yaw = save_ctx.cam_yaw;
        cam.pitch = save_ctx.cam_pitch;
        if (save_ctx.cam_dist > 0.0) cam.dist = save_ctx.cam_dist;
        cam.fx = save_ctx.cam_focus.x;
        cam.fy = save_ctx.cam_focus.y;
        cam.fz = save_ctx.cam_focus.z;
        if (save_ctx.cam_track >= 0) cam.track_body = save_ctx.cam_track;
    }

    /* Predict-step: the unperturbed-prediction horizon is a power of two
     * (2^n seconds) adjusted from the main panel; the perturbed ("fire")
     * prediction and the ship-history window are adjustable times with the
     * defaults below.  In one-shot screenshot mode there is no UI, so the
     * config horizon is used as-is. */
    bool ui_enabled = (screenshot_path == NULL);
    int pred_exp = 0;
    int body_pred_exp = 0;
    double pred_horizon = view.horizon_seconds;
    double body_pred_horizon = view.horizon_seconds;
    double fire_horizon = view.horizon_seconds;
    double history_window = settings.ui_history_seconds > 0.0
                                ? settings.ui_history_seconds
                                : UI_HISTORY_DEFAULT_SECONDS;
    bool show_orbit_labels = settings.ui_show_orbit_labels;
    if (ui_enabled) {
        pred_exp = (int)lround(log2(view.horizon_seconds > 1.0
                                        ? view.horizon_seconds : 86400.0));
        if (pred_exp < UI_PRED_EXP_MIN) pred_exp = UI_PRED_EXP_MIN;
        if (pred_exp > UI_PRED_EXP_MAX) pred_exp = UI_PRED_EXP_MAX;
        pred_horizon = ldexp(1.0, pred_exp);
        /* BODY PRED defaults to the ship PRED; the user can extend it to a
         * cheap decades-long body line with the separate panel control. */
        body_pred_exp = pred_exp;
        body_pred_horizon = ldexp(1.0, body_pred_exp);
        fire_horizon = settings.ui_fire_predict_seconds > 0.0
                           ? settings.ui_fire_predict_seconds
                           : UI_FIRE_PREDICT_DEFAULT_SECONDS;
    }
    /* A loaded save restores the prediction windows. */
    if (from_save) {
        if (save_ctx.pred_exp >= UI_PRED_EXP_MIN &&
            save_ctx.pred_exp <= UI_PRED_EXP_MAX)
            pred_exp = save_ctx.pred_exp;
        pred_horizon = ldexp(1.0, pred_exp);
        if (save_ctx.body_pred_exp >= UI_PRED_EXP_MIN &&
            save_ctx.body_pred_exp <= UI_PRED_EXP_MAX) {
            body_pred_exp = save_ctx.body_pred_exp;
            body_pred_horizon = ldexp(1.0, body_pred_exp);
        } else {
            /* Old save without the field: keep the default in sync. */
            body_pred_exp = pred_exp;
            body_pred_horizon = pred_horizon;
        }
        if (save_ctx.history_seconds > 0.0) history_window = save_ctx.history_seconds;
        if (save_ctx.fire_predict_seconds > 0.0) fire_horizon = save_ctx.fire_predict_seconds;
    }

    /* Game-mode state.  Interactive sessions start at the main menu; the
     * sandbox session (UI thread, prediction worker, history trails) is
     * created when the ship is launched. */
    GameMode mode = interactive ? MODE_MENU : MODE_SANDBOX;
    bool sandbox_ready = false;
    bool just_launched = false;   /* point the camera at the new ship */
    bool ui_started = false;      /* the UI thread + panel windows are up */

#if PRINCIPIA_DEV
    /* Dev hook: PRINCIPIA_AUTOLAUNCH=1 skips the menu and launches the one
     * sandbox ship in a default (equatorial) Earth LEO - the headless test
     * harnesses exercise orbital flight mechanics deterministically. */
    if (interactive && getenv("PRINCIPIA_AUTOLAUNCH") != NULL) {
        if (launch_ship_leo(&sys, view.ship_leo_altitude, 0.0, 0.0)) {
            mode = MODE_SANDBOX;
            just_launched = true;
        }
    } else if (g_test_fire_save) {
        /* Fire-line harness (phase 1): a single ship for the test save. */
        launch_ship_leo(&sys, view.ship_leo_altitude, 0.0, 0.0);
        mode = MODE_SANDBOX;
        just_launched = true;
    } else if (g_test_drag && !from_save) {
        /* Drag harness without --load: a plain single-ship sandbox. */
        launch_ship_leo(&sys, view.ship_leo_altitude, 0.0, 0.0);
        mode = MODE_SANDBOX;
        just_launched = true;
    } else if (g_test_plan) {
        /* Plan-before-first-fire harness: a plain single-ship sandbox. */
        launch_ship_leo(&sys, view.ship_leo_altitude, 0.0, 0.0);
        mode = MODE_SANDBOX;
        just_launched = true;
    }
#endif /* PRINCIPIA_DEV */

    /* Sandbox session state (the body of the init is inside the main loop,
     * so it runs exactly once, on the first sandbox frame). */
    PredWorker pw = {0};
    Prediction pred_local = {0};
    Prediction *pred = NULL;
    bool pred_dirty = false;
    bool pred_fire_dirty = false;   /* maneuver-only change: fire trail only */
    Trail *live_history = NULL;
    UIState ui = {0};
    uint64_t ui_version_seen = 0;

    if (dbg) {
        for (int i = 0; i < sys.count; i++) {
            double depth;
            vec3 fp = apply_live(&frame, &sys, sys.bodies[i].pos);
            vec2 s = cam_project(&cam, fp, &depth);
            fprintf(stderr, "body %d %-8s pos=(%.3e,%.3e,%.3e) screen=(%.0f,%.0f) depth=%.3e\n", i,
                    sys.bodies[i].def.name, sys.bodies[i].pos.x, sys.bodies[i].pos.y,
                    sys.bodies[i].pos.z, s.x, s.y, depth);
        }
        fprintf(stderr, "cam dist=%.3e focus=(%.3e,%.3e,%.3e) yaw=%.2f pitch=%.2f track=%d\n",
                cam.dist, cam.fx, cam.fy, cam.fz, cam.yaw, cam.pitch, cam.track_body);
    }

    /* frame_changed: render on demand. Time is frozen when no input arrives,
     * so an idle frame is identical to the last one - we skip re-rendering
     * (and block in SDL_WaitEventTimeout) until something actually changes. */
    bool quit = false;
    bool orbiting = false;
    int warp_idx = 0; /* warp-rate ladder index; 0 = time frozen ('>' '<') */
    /* WARP panel "warp to" state: target kind and absolute target sim time. */
    int warp_to_active = WARP_TO_NONE;
    double warp_to_time = 0.0;
    int prev_warp_to_request = WARP_TO_NOREQ;
    /* AUTO BURN (firing panel): warp to the node's burn start, then let the
     * scheduled node burn execute (x10 warp while it burns if it is long),
     * and shut down when the node's Δv is delivered.  Phase -1 = idle,
     * 0 = warping to the node, 1 = burning, 2 = finished. */
    int    auto_burn_phase = -1;
    bool   auto_burn_armed = false;
    double auto_burn_start = 0.0;   /* burn-start sim time to warp to */
    double auto_burn_dv = 0.0;      /* target |dv| of the node */
    bool   prev_auto_burn_request = false;
    {
#if PRINCIPIA_DEV
        /* PRINCIPIA_WARP_RATE=<sim-sec/realtime-sec> (or settings debug.warp_rate)
         * forces the closest warp notch (used with PRINCIPIA_BENCH / bench=true
         * to measure high-warp fps). */
        const char *warp_env = getenv("PRINCIPIA_WARP_RATE");
        double want = warp_env ? atof(warp_env) : settings.bench_warp_rate;
        if (warp_env || settings.bench_warp_rate > 0.0) {
            int best = 0;
            double bestd = 1e300;
            for (int i = 0; i < view.n_warp_rates; i++) {
                double d = fabs(view.warp_rates[i] - want);
                if (d < bestd) { bestd = d; best = i; }
            }
            warp_idx = best;
        }
#endif
    }
    int selected = cam.track_body;
    bool frame_changed = true; /* draw the first frame */
    int mouse_x = -10000, mouse_y = -10000; /* game-window cursor: unknown
                                             * until the OS reports it, so no
                                             * button hovers by default */
    RenderOut rout = {0};                       /* what the last frame drew */
    OptJob optjob = {0};                        /* flight-plan optimizer run */
    Uint64 warp_tick = SDL_GetPerformanceCounter(); /* realtime clock (animated warp) */

    /* UI state snapshot + "what the game last applied" tracking. */
    UIState ui_snap = {0};
    int prev_burn_result = 0;

    /* Pause menu (in-session Esc overlay) + launch-screen ship-gen options. */
    bool pause_menu = false;
    /* Pause-menu sub-dialogs: Save asks for a savepoint name, Load lists the
     * world's savepoints.  Both freeze the sim exactly like the pause menu
     * itself (they gate the same loops below). */
    bool sp_save_open = false;          /* savepoint-name dialog */
    bool sp_load_open = false;          /* savepoint picker */
    char sp_save_buf[128] = "";         /* name being typed in the dialog */
    char sp_load_list[16][128] = {{0}}; /* savepoints shown by the picker */
    int  sp_load_n = 0;
    /* Held RCS keys (W/S/A/D/Shift/Ctrl/R), tracked from KEYDOWN/KEYUP so RCS
     * works from held keys even if SDL's global keyboard state is unreliable,
     * and cleared on FOCUS_LOST / teardown so a key-up lost to a UI panel
     * never leaves a thruster stuck on.  Index 6 is the RCS-mode toggle R. */
    bool rcs_held[7] = {false, false, false, false, false, false, false};
    /* Death overlay: the ship crashed into a body or overheated.  The sim is
     * frozen and the only actions are Load previous save / Exit to main menu.
     * `game_over_crashed` picks the cause line; `game_over_body` is the body
     * the ship hit (for the crash message). */
    bool game_over = false;
    bool game_over_crashed = false;
    int  game_over_body = -1;
    GameMode launch_back = MODE_WORLD;   /* where the launch screen's Back goes */
    /* gen_name / gen_center / gen_el / gen_name_focus are file-scope statics
     * (the shared numeric-field helpers use them); same for campaign_editable.
     * The element-editor state lives in gen_el_focus/buf + camp_el_focus/buf. */
    /* Load-world screen state: which world's savepoints are shown (empty =
     * the world list), and the rename / delete-confirm dialogs. */
    char   load_world_id[128] = "";
    char   load_rename[128] = "";
    int    load_rename_idx = -1;
    int    load_del_idx = -1;
    bool   load_name_focus = false;
    /* Last applied node edit (T/N/B + offset) from the panel, so the game
     * only rewrites a node when the USER actually changed something (the UI
     * pushes the current focus values every frame).  Session-scoped: the
     * Title Screen resets them, otherwise a re-entry would see a phantom
     * "edit" and insert a zero-Δv node. */
    double gen_last_off = 3600.0;
    double gen_last_dv[3] = {0, 0, 0};

    /* Adaptive long-cache prefetch: how long the worker's cache recompute
     * takes (smoothed), so the cache-exhaustion trigger fires early enough
     * for the next cache to be ready before the window reaches the end. */
    double cache_compute_s = 2.0;
    Uint64 last_take_tick = 0;

    if (g_test_fire_save) {
        /* Phase 1: build a world that has one flight-plan node, save it. */
        FlightPlan *pl = plan_selected(&sys);
        if (pl) {
            ShipState *ash = system_active_ship(&sys);
            int fc = ash ? ash->firing_center : 0;
            int idx = plan_insert_manoeuvre(pl, 0, sys.sim_time + 3600.0,
                                            v3(100, 0, 0), fc);
            if (idx >= 0) pl->focus = idx;
            bool ok = write_save_file(&sys, &cam, frame_slot, n_firing,
                                      firing_center_of, pred_exp, body_pred_exp,
                                      history_window, fire_horizon,
                                      config_path,
                                      "/tmp/principia_fire_test.pwz",
                                      NULL, &chstate, g_world_name, "test");
            fprintf(stderr, "TEST-FIRE-SAVE %s (node=%d)\n",
                    ok ? "PASS" : "FAIL", idx);
            exit(ok ? 0 : 1);
        }
        fprintf(stderr, "TEST-FIRE-SAVE FAIL (no plan)\n");
        exit(1);
    }

#if PRINCIPIA_DEV
    if (g_test_active || g_test_drag || g_test_fire ||
        g_test_reentry || g_test_plan || g_test_death || g_test_rcs ||
        g_test_autoburn || g_test_campaign) {
        /* Shorten the prediction horizon: the default 90-day line over the
         * whole solar system is too heavy for a headless smoke test (the
         * tests only need the node/launch flow, not the long-cache cost).
         * Set PRINCIPIA_TEST_FULL_HORIZON=1 to keep the real horizon. */
        if (!getenv("PRINCIPIA_TEST_FULL_HORIZON"))
            view.horizon_seconds = 3600.0;
        /* Inject the scripted click/key flow; the game's own event loop
         * consumes it exactly like real input. */
        if (g_test_reentry)
            test_reentry_script(SDL_GetWindowID(win));
        else if (g_test_drag) {
            g_test_yaw0 = cam.yaw;
            g_test_pitch0 = cam.pitch;
            test_drag_script(SDL_GetWindowID(win));
        } else if (g_test_death)
            test_death_script(SDL_GetWindowID(win));
        else if (g_test_rcs)
            test_rcs_script(SDL_GetWindowID(win));
        else if (g_test_autoburn)
            test_autoburn_script(SDL_GetWindowID(win));
        else if (g_test_campaign)
            test_campaign_script(SDL_GetWindowID(win));
        else if (!g_test_fire && !g_test_plan)
            test_build_script(SDL_GetWindowID(win));
    }
#endif /* PRINCIPIA_DEV */

    while (!quit) {
#if PRINCIPIA_DEV
        /* Headless flow test: log mode transitions and finish when the
         * scripted events are consumed. */
        /* Fire-line harness: the edit (if any) needs a few frames to flow
         * through ui_poll -> pred_fire_dirty -> recompute_fire. */
        if (g_test_fire && g_test_fire_edited) g_test_fire_frames++;
        if (g_test_active || g_test_drag || g_test_fire ||
            g_test_reentry || g_test_plan || g_test_death || g_test_rcs ||
            g_test_autoburn || g_test_campaign) {
            test_log_mode(mode);
            bool done;
            if (g_test_fire)
                done = g_test_fire_edited && g_test_fire_frames > 20;
            else if (g_test_reentry)
                done = g_test_reentry_s2 && g_test_reentry_frame > 30 &&
                       g_test_consumed >= g_test_total;
            else if (g_test_plan)
                done = false;   /* the probe drives test_finish itself */
            else if (g_test_death)
                done = g_test_death_died && mode == MODE_MENU;
            else if (g_test_rcs || g_test_autoburn || g_test_campaign)
                done = false;   /* these harnesses exit with their own verdict */
            else if (g_test_active)
                /* Flow test: finish once the world list is up and the load
                 * click has been processed.  A trailing mouse-up can be
                 * dropped by the offscreen SDL driver around the savepoint
                 * dialog's text-input start/stop cycle, so allow a small
                 * slack instead of demanding every pushed event was consumed. */
                done = g_test_consumed >= g_test_total ||
                       (mode == MODE_LOAD && g_test_consumed >= g_test_total - 2);
            else
                done = g_test_consumed >= g_test_total;
            if (!g_test_finished && done) {
                g_test_finished = true;
                test_finish(mode, &sys, &cam, pred);
            }
        }
#endif /* PRINCIPIA_DEV */
        /* ---- Menu / launch / settings / build screens (no sim running) ---- */
        if (mode != MODE_SANDBOX) {
            SDL_GetWindowSize(win, &winw, &winh);
            cam.winw = winw;
            cam.winh = winh;
            int mx = mouse_x, my = mouse_y;
            bool click = false;
            int click_x = mx, click_y = my;   /* position of the button-DOWN */
            bool key_back = false;
            SDL_Event ev;
            while (test_poll_event(&ev)) {
                /* When testing, one event per frame so each click's hit-test
                 * runs with the correct (single) click position. */
                /* Route panel-window events to the UI thread (same policy as
                 * the sandbox loop).  While the BUILD designer is up, input
                 * inside its OS window must reach ImGui - never be mistaken
                 * for a game-window click (its coordinates are relative to
                 * the panel, not the game window).  A panel close is also
                 * forwarded so the UI hides that panel instead of quitting. */
                if (ui_started && ui_enabled) {
                    bool ui_ev = false;
                    if (ev.type == SDL_WINDOWEVENT) {
                        ui_ev = ui_has_window(&ui, ev.window.windowID);
                    } else if (ev.type == SDL_MOUSEMOTION) {
                        ui_ev = ui_has_window(&ui, ev.motion.windowID);
                    } else if (ev.type == SDL_MOUSEWHEEL) {
                        ui_ev = ui_has_window(&ui, ev.wheel.windowID);
                    } else if (ev.type == SDL_MOUSEBUTTONDOWN ||
                               ev.type == SDL_MOUSEBUTTONUP) {
                        ui_ev = ui_has_window(&ui, ev.button.windowID);
                    } else if (ev.type == SDL_KEYDOWN ||
                               ev.type == SDL_KEYUP ||
                               ev.type == SDL_TEXTINPUT) {
                        SDL_Window *fw = SDL_GetKeyboardFocus();
                        /* Only forward keys while the focused panel is VISIBLE:
                         * a hidden/being-torn-down panel must not steal the
                         * game's keys.  Scripted tests always target the game. */
                        ui_ev = fw && !test_mode() &&
                                (SDL_GetWindowFlags(fw) & SDL_WINDOW_SHOWN) &&
                                ui_has_window(&ui, SDL_GetWindowID(fw));
                    }
                    if (ui_ev) { ui_forward_event(&ev); continue; }
                }
                if (ev.type == SDL_QUIT) {
                    if (g_test_active) fprintf(stderr, "TEST: SDL_QUIT\n");
                    quit = true;
                } else if (ev.type == SDL_WINDOWEVENT &&
                           ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                    if (g_test_active)
                        fprintf(stderr, "TEST: WINDOWEVENT_CLOSE\n");
                    quit = true;
                } else if (ev.type == SDL_MOUSEMOTION) {
                    mx = ev.motion.x;
                    my = ev.motion.y;
                } else if (ev.type == SDL_MOUSEBUTTONDOWN &&
                           ev.button.button == SDL_BUTTON_LEFT) {
                    click = true;
                    click_x = ev.button.x;   /* hit-test the CLICK, not the
                                              * last hover position */
                    click_y = ev.button.y;
                } else if (ev.type == SDL_KEYDOWN) {
                    SDL_Keycode k = ev.key.keysym.sym;
                    if (mode == MODE_SETTINGS && hk_capture >= 0) {
                        /* The Settings hotkey editor is capturing the next
                         * keypress: Esc cancels, anything else rebinds. */
                        if (k == SDLK_ESCAPE) {
                            hk_capture = -1;
                        } else if (!ev.key.repeat && k != SDLK_RETURN &&
                                   k != SDLK_KP_ENTER) {
                            settings.keys[hk_capture] = (int)k;
                            hk_capture = -1;
                            settings_save(settings_path, &settings);
                        }
                    } else if (mode == MODE_LAUNCH && gen_el_focus >= 0) {
                        /* Orbit-element editor owns the keyboard. */
                        if (k == SDLK_BACKSPACE && !ev.key.repeat) {
                            size_t l = strlen(gen_el_buf);
                            if (l > 0) gen_el_buf[l - 1] = 0;
                        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) &&
                                   !ev.key.repeat) {
                            gen_el_commit();
                        } else if (k == SDLK_ESCAPE) {
                            gen_el_focus = -1;   /* cancel the edit */
                            SDL_StopTextInput();
                        }
                    } else if (mode == MODE_LEVEL_SETUP && camp_el_focus >= 0) {
                        /* Campaign element editor owns the keyboard. */
                        if (k == SDLK_BACKSPACE && !ev.key.repeat) {
                            size_t l = strlen(camp_el_buf);
                            if (l > 0) camp_el_buf[l - 1] = 0;
                        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) &&
                                   !ev.key.repeat) {
                            camp_el_commit();
                        } else if (k == SDLK_ESCAPE) {
                            camp_el_focus = -1;   /* cancel the edit */
                            SDL_StopTextInput();
                        }
                    } else if (mode == MODE_LAUNCH && gen_name_focus) {
                        /* The world-name box owns the keyboard. */
                        if (k == SDLK_BACKSPACE && !ev.key.repeat) {
                            size_t l = strlen(gen_name);
                            while (l > 0 &&
                                   ((unsigned char)gen_name[l - 1] & 0xC0) == 0x80)
                                l--;
                            if (l > 0) gen_name[l - 1] = 0;
                        } else if (k == SDLK_ESCAPE) {
                            gen_name_focus = false;
                            SDL_StopTextInput();
                        }
                    } else if (mode == MODE_LAUNCH && gen_date_focus >= 0) {
                        /* Mission-start date field owns the keyboard. */
                        if (k == SDLK_BACKSPACE && !ev.key.repeat) {
                            size_t l = strlen(gen_date_buf);
                            if (l > 0) gen_date_buf[l - 1] = 0;
                        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) &&
                                   !ev.key.repeat) {
                            gen_date_commit();
                        } else if (k == SDLK_ESCAPE) {
                            gen_date_focus = -1;   /* cancel the edit */
                            SDL_StopTextInput();
                        }
                    } else if (mode == MODE_LOAD && load_name_focus) {
                        /* Rename dialog: type / Enter = OK / Esc = cancel. */
                        if (k == SDLK_BACKSPACE && !ev.key.repeat) {
                            size_t l = strlen(load_rename);
                            while (l > 0 &&
                                   ((unsigned char)load_rename[l - 1] & 0xC0) == 0x80)
                                l--;
                            if (l > 0) load_rename[l - 1] = 0;
                        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) &&
                                   !ev.key.repeat) {
                            if (load_rename_idx >= 0) {
                                WorldEntry ws2[16];
                                int n2 = list_world_saves(ws2, 16);
                                if (load_rename_idx < n2)
                                    world_rename(&ws2[load_rename_idx],
                                                 load_rename);
                            }
                            if (load_name_focus) SDL_StopTextInput();
                            load_name_focus = false;
                            load_rename_idx = -1;
                        } else if (k == SDLK_ESCAPE) {
                            if (load_name_focus) SDL_StopTextInput();
                            load_name_focus = false;
                            load_rename_idx = -1;
                        }
                    } else if (hk_hit(&settings, HK_MENU_BACK, k)) {
                        if (mode == MODE_MENU)
                            quit = true;
                        else
                            key_back = true;
                    }
                } else if (ev.type == SDL_TEXTINPUT) {
                    /* Orbit-element editor: accept only numeric characters. */
                    if (mode == MODE_LAUNCH && gen_el_focus >= 0) {
                        for (const char *p = ev.text.text; *p; p++) {
                            if (strchr("0123456789.+-eE", *p)) {
                                size_t l = strlen(gen_el_buf);
                                if (l + 1 < sizeof(gen_el_buf)) {
                                    gen_el_buf[l] = *p;
                                    gen_el_buf[l + 1] = 0;
                                }
                            }
                        }
                    } else if (mode == MODE_LEVEL_SETUP && camp_el_focus >= 0) {
                        for (const char *p = ev.text.text; *p; p++) {
                            if (strchr("0123456789.+-eE", *p)) {
                                size_t l = strlen(camp_el_buf);
                                if (l + 1 < sizeof(camp_el_buf)) {
                                    camp_el_buf[l] = *p;
                                    camp_el_buf[l + 1] = 0;
                                }
                            }
                        }
                    } else if (mode == MODE_LAUNCH && gen_name_focus) {
                        /* World-name box on the launch screen. */
                        size_t l = strlen(gen_name);
                        size_t add = strlen(ev.text.text);
                        if (l + add < sizeof(gen_name) - 1) {
                            memcpy(gen_name + l, ev.text.text, add + 1);
                        }
                    } else if (mode == MODE_LAUNCH && gen_date_focus >= 0) {
                        /* Mission-start date field: digits only. */
                        for (const char *p = ev.text.text; *p; p++) {
                            if (*p >= '0' && *p <= '9') {
                                size_t l = strlen(gen_date_buf);
                                if (l + 1 < sizeof(gen_date_buf)) {
                                    gen_date_buf[l] = *p;
                                    gen_date_buf[l + 1] = 0;
                                }
                            }
                        }
                    } else if (mode == MODE_LOAD && load_name_focus) {
                        size_t l = strlen(load_rename);
                        size_t add = strlen(ev.text.text);
                        if (l + add < sizeof(load_rename) - 1) {
                            memcpy(load_rename + l, ev.text.text, add + 1);
                        }
                    }
                }
                if (g_test_active || g_test_drag || g_test_fire ||
                    g_test_reentry || g_test_plan || g_test_death ||
                    g_test_rcs || g_test_autoburn || g_test_campaign)
                    break;   /* one scripted event per frame */
            }
            /* The OS cursor position is authoritative (and cheap to query):
             * a cursor parked over a button at startup, or moved while the
             * pointer left the window, must update the hover state even
             * without a motion event.  Also write back so the transition
             * into the sandbox inherits the true position. */
            refresh_mouse_from_os(win, &mx, &my);
            mouse_x = mx;
            mouse_y = my;
            GLrCam gcam;
            glr_cam_build(&gcam, &cam);
            glr_begin_3d(&glr, &gcam);   /* clears the framebuffer */

            if (mode == MODE_MENU) {
                /* Main menu: Sandbox / Campaign / Settings / Quit. */
                int n_items = campaign_loaded ? 4 : 3;
                const char *labels[4] = {T("menu_sandbox"),
                                         T("menu_campaign"),
                                         T("menu_settings"), T("menu_quit")};
                draw_screen_title(&glr, font, winw, T("menu_title"),
                                  T("menu_subtitle"));
                SDL_Rect r;
                for (int i = 0; i < n_items; i++) {
                    item_rect(winw, winh, i, n_items, 340, 58, 16, &r);
                    draw_item(&glr, font, &r, labels[i], NULL, in_rect(&r, mx, my));
                    if (click && in_rect(&r, click_x, click_y)) {
                        if (i == 0) mode = MODE_WORLD;
                        else if (i == 1 && campaign_loaded) mode = MODE_CAMPAIGN;
                        else if (i == (campaign_loaded ? 2 : 1)) mode = MODE_SETTINGS;
                        else quit = true;
                    }
                }
            } else if (mode == MODE_WORLD) {
                /* Sandbox world menu: start a fresh world or load a save. */
                draw_screen_title(&glr, font, winw, T("world_title"),
                                  T("world_subtitle"));
                SDL_Rect r;
                const char *labels[2] = {T("world_new"), T("world_load")};
                for (int i = 0; i < 2; i++) {
                    item_rect(winw, winh, i, 2, 380, 58, 16, &r);
                    draw_item(&glr, font, &r, labels[i], NULL,
                              in_rect(&r, mx, my));
                    if (click && in_rect(&r, click_x, click_y)) {
                        if (i == 0) {
                            launch_back = MODE_WORLD;
                            /* Default centre: Earth (fall back to body 0). */
                            gen_center = 0;
                            for (int bi = 0; bi < sys.count; bi++)
                                if (strcmp(sys.bodies[bi].def.name,
                                           "Earth") == 0) {
                                    gen_center = bi;
                                    break;
                                }
                            gen_el[0] = 0.0;   /* re-default to the centre */
                            gen_el[1] = 0.0;
                            gen_el[2] = 0.0;
                            gen_el[3] = 0.0;
                            gen_el[4] = 0.0;
                            gen_el[5] = 0.0;
                            gen_name[0] = 0;
                            gen_name_focus = false;
                            gen_date_y = 2000;   /* mission start: J2000 */
                            gen_date_m = 1;
                            gen_date_d = 1;
                            if (gen_date_focus >= 0) {
                                gen_date_focus = -1;
                                SDL_StopTextInput();
                            }
                            if (gen_el_focus >= 0) {   /* drop any stale edit */
                                gen_el_focus = -1;
                                gen_el_buf[0] = 0;
                                SDL_StopTextInput();
                            }
                            mode = MODE_LAUNCH;
                        } else {
                            /* Load world: reset the picker/rename/delete state. */
                            load_world_id[0] = 0;
                            load_rename_idx = -1;
                            load_del_idx = -1;
                            if (load_name_focus) SDL_StopTextInput();
                            load_name_focus = false;
                            mode = MODE_LOAD;
                        }
                    }
                }
                back_rect(winw, winh, &r);
                draw_item(&glr, font, &r, T("btn_back"), NULL,
                          in_rect(&r, mx, my));
                if ((click && in_rect(&r, click_x, click_y)) || key_back)
                    mode = MODE_MENU;
            } else if (mode == MODE_CAMPAIGN) {
                /* Campaign: the challenge level list with best stars. */
                draw_screen_title(&glr, font, winw, T("camp_title"),
                                  T("camp_subtitle"));
                int shown = campaign.n_levels < 8 ? campaign.n_levels : 8;
                SDL_Rect r;
                for (int i = 0; i < shown; i++) {
                    const ChallengeLevel *lv = &campaign.levels[i];
                    bool locked = campaign.unlock_sequential && i > 0 &&
                                  campaign_progress[i - 1] <= 0;
                    char line[128];
                    if (locked)
                        snprintf(line, sizeof(line), "%s", T("lbl_locked"));
                    else {
                        char starstr[16] = {0};
                        for (int s = 0; s < 3; s++) {
                            if (s < campaign_progress[i])
                                strcat(starstr, "\xE2\x98\x85");
                            else
                                strcat(starstr, "\xE2\x98\x86");
                        }
                        snprintf(line, sizeof(line), "%s", starstr);
                    }
                    item_rect(winw, winh, i, shown, 560, 46, 10, &r);
                    draw_item(&glr, font, &r,
                              challenge_resolve_text(lv->title), line,
                              in_rect(&r, mx, my));
                    if (click && in_rect(&r, click_x, click_y) && !locked) {
                        campaign_sel = i;
                        for (int e = 0; e < 6; e++)
                            campaign_editable[e] = lv->el_value[e];
                        camp_el_focus = -1;      /* drop any stale edit */
                        camp_el_buf[0] = 0;
                        mode = MODE_LEVEL_SETUP;
                    }
                }
                back_rect(winw, winh, &r);
                draw_item(&glr, font, &r, T("btn_back"), NULL,
                          in_rect(&r, mx, my));
                if ((click && in_rect(&r, click_x, click_y)) || key_back)
                    mode = MODE_MENU;
            } else if (mode == MODE_LEVEL_SETUP) {

                /* One level's setup: the editable orbit elements. */
                const ChallengeLevel *lv =
                    (campaign_sel >= 0 && campaign_sel < campaign.n_levels)
                        ? &campaign.levels[campaign_sel] : NULL;
                if (!lv) mode = MODE_CAMPAIGN;
                else {
                    draw_screen_title(&glr, font, winw,
                                      challenge_resolve_text(lv->title),
                                      challenge_resolve_text(lv->desc));
                    char sub[192];
                    snprintf(sub, sizeof(sub), "%s: %s", T("lbl_center"),
                             lv->center);
                    int tw = 0, th = 0;
                    if (font && TTF_SizeUTF8(font, sub, &tw, &th) == 0)
                        glr_text(&glr, font, winw / 2 - tw / 2, 80 + th + 24,
                                 (SDL_Color){150, 160, 172, 255}, "%s", sub);
                    SDL_Rect r;
                    const int ox = winw / 2 - 280;
                    const int oy = 170, oh = 6 * 40 + 16;
                    static const char *el_names[6] = {
                        "a", "e", "inc", "RAAN", "\xCF\x89", "\xCE\xBD"};
                    /* Same row geometry as the launch screen: label | - |
                     * value box | +, with the value optically centred between
                     * the step buttons. */
                    const int bx = ox + 216, bw = 166;
                    const int decx = ox + 170, incx = ox + 390, sw = 38;
                    for (int e = 0; e < 6; e++) {
                        int ey = oy + 8 + e * 40;
                        text_at(&glr, font, ox + 16, ey + 23,
                                (SDL_Color){170, 180, 190, 255}, el_names[e]);
                        char vbuf[48];
                        if (e == 0)
                            snprintf(vbuf, sizeof(vbuf), "%.0f km",
                                     campaign_editable[e] / 1000.0);
                        else if (e == 1)
                            snprintf(vbuf, sizeof(vbuf), "%.3f",
                                     campaign_editable[e]);
                        else
                            snprintf(vbuf, sizeof(vbuf), "%.1f\xC2\xB0",
                                     campaign_editable[e] * 180.0 / M_PI);
                        SDL_Rect vb = {bx, ey + 8, bw, 30};
                        if (lv->el_editable[e]) {
                            SDL_Rect dec = {decx, ey + 8, sw, 30};
                            SDL_Rect inc = {incx, ey + 8, sw, 30};
                            draw_item(&glr, font, &dec, "-", NULL,
                                      in_rect(&dec, mx, my));
                            draw_item(&glr, font, &inc, "+", NULL,
                                      in_rect(&inc, mx, my));
                            const bool el_editing = (camp_el_focus == e);
                            glr_rect2(&glr, (float)vb.x - 1, (float)vb.y - 1,
                                      (float)vb.w + 2, (float)vb.h + 2,
                                      el_editing ? 70.0f / 255.0f
                                                 : 40.0f / 255.0f,
                                      el_editing ? 100.0f / 255.0f
                                                 : 60.0f / 255.0f,
                                      140.0f / 255.0f, 1.0f);
                            glr_rect2(&glr, (float)vb.x, (float)vb.y,
                                      (float)vb.w, (float)vb.h,
                                      10.0f / 255.0f, 16.0f / 255.0f,
                                      26.0f / 255.0f, 1.0f);
                            text_at(&glr, font, vb.x + vb.w / 2,
                                    vb.y + vb.h / 2,
                                    el_editing ? (SDL_Color){255, 214, 92, 255}
                                               : (SDL_Color){235, 240, 245, 255},
                                    el_editing ? camp_el_buf : vbuf);
                            if (click && in_rect(&vb, click_x, click_y)) {
                                if (camp_el_focus != e) {
                                    if (camp_el_focus >= 0) camp_el_commit();
                                    camp_el_focus = e;
                                    num_field_format(e, campaign_editable[e],
                                                     camp_el_buf,
                                                     sizeof(camp_el_buf));
                                    SDL_StartTextInput();
                                }
                            } else if (click && in_rect(&dec, click_x,
                                                        click_y)) {
                                if (camp_el_focus >= 0) camp_el_commit();
                                campaign_editable[e] -= lv->el_step[e];
                            } else if (click && in_rect(&inc, click_x,
                                                        click_y)) {
                                if (camp_el_focus >= 0) camp_el_commit();
                                campaign_editable[e] += lv->el_step[e];
                            }
                            if (e == 0 && campaign_editable[e] < 1000.0)
                                campaign_editable[e] = 1000.0;
                            if (e == 1 && campaign_editable[e] < 0.0)
                                campaign_editable[e] = 0.0;
                            if (e == 1 && campaign_editable[e] >= 1.0)
                                campaign_editable[e] = 0.99;
                            if (e >= 2) {
                                double d = campaign_editable[e] * 180.0 / M_PI;
                                if (d < 0.0) d += 360.0;
                                if (d >= 360.0) d -= 360.0;
                                campaign_editable[e] = d * M_PI / 180.0;
                            }
                        } else {
                            /* Fixed value: centred, dim, with a "fixed" tag. */
                            text_at(&glr, font, vb.x + vb.w / 2,
                                    vb.y + vb.h / 2,
                                    (SDL_Color){150, 160, 172, 255}, vbuf);
                            text_at(&glr, font, incx + 19, ey + 23,
                                    (SDL_Color){120, 130, 140, 255},
                                    T("lbl_fixed"));
                        }
                    }
                    SDL_Rect lr = {winw / 2 - 120, oy + oh + 20, 240, 48};
                    draw_item(&glr, font, &lr, T("btn_launch"), NULL,
                              in_rect(&lr, mx, my));
                    if (click && in_rect(&lr, click_x, click_y)) {
                        if (camp_el_focus >= 0) camp_el_commit();  /* commit the edit */
                        double el[6];
                        for (int e = 0; e < 6; e++)
                            el[e] = campaign_editable[e];
                        if (challenge_launch(lv, &sys, &default_rocket, el)) {
                            challenge_start(&chstate, campaign_sel, &sys);
                            for (int e = 0; e < 6; e++)
                                chstate.editable[e] = campaign_editable[e];
                            if (sys.ephem) system_refresh_ephemeris(&sys);
                            mode = MODE_SANDBOX;
                            just_launched = true;
                        } else {
                            fprintf(stderr, "campaign: level launch failed\n");
                        }
                    }
                    back_rect(winw, winh, &r);
                    draw_item(&glr, font, &r, T("btn_back"), NULL,
                              in_rect(&r, mx, my));
                    if ((click && in_rect(&r, click_x, click_y)) || key_back) {
                        if (camp_el_focus >= 0) { camp_el_focus = -1; SDL_StopTextInput(); }
                        mode = MODE_CAMPAIGN;
                    }
                }
            } else if (mode == MODE_LOAD) {
                /* Load World: pick a save to resume (a snapshot of a world:
                 * every orbiting ship + body state + flight plans). */
                draw_screen_title(&glr, font, winw, T("load_title"),
                                  T("load_subtitle"));
                SDL_Rect r;
                WorldEntry worlds[16];
                int n_w = list_world_saves(worlds, 16);
                bool dlg_active = load_del_idx >= 0 || load_rename_idx >= 0;
                bool in_picker = load_world_id[0] && !dlg_active;
                if (load_del_idx >= 0 && load_del_idx < n_w) {
                    /* Confirm-delete overlay. */
                    glr_rect2(&glr, 0, 0, (float)winw, (float)winh,
                              0.0f, 0.0f, 0.0f, 170.0f / 255.0f);
                    char msg[256];
                    snprintf(msg, sizeof(msg), T("dlg_del_title"),
                             worlds[load_del_idx].name);
                    int tw = 0, th = 0;
                    if (font && TTF_SizeUTF8(font, msg, &tw, &th) == 0)
                        glr_text(&glr, font, winw / 2 - tw / 2, winh / 2 - 40,
                                 (SDL_Color){235, 240, 245, 255}, "%s", msg);
                    SDL_Rect yes = {winw / 2 - 130, winh / 2 + 10, 120, 40};
                    SDL_Rect no = {winw / 2 + 10, winh / 2 + 10, 120, 40};
                    draw_item(&glr, font, &yes, T("btn_yes"), NULL,
                              in_rect(&yes, mx, my));
                    draw_item(&glr, font, &no, T("btn_no"), NULL,
                              in_rect(&no, mx, my));
                    if (click && in_rect(&yes, click_x, click_y)) {
                        remove(worlds[load_del_idx].path);
                        load_del_idx = -1;
                    } else if (click && in_rect(&no, click_x, click_y)) {
                        load_del_idx = -1;
                    }
                } else if (load_rename_idx >= 0 && load_rename_idx < n_w) {
                    /* Rename dialog: text box + OK / Cancel. */
                    glr_rect2(&glr, 0, 0, (float)winw, (float)winh,
                              0.0f, 0.0f, 0.0f, 170.0f / 255.0f);
                    int tw = 0, th = 0;
                    if (font && TTF_SizeUTF8(font, T("dlg_rename_title"),
                                             &tw, &th) == 0)
                        glr_text(&glr, font, winw / 2 - tw / 2, winh / 2 - 70,
                                 (SDL_Color){235, 240, 245, 255}, "%s",
                                 T("dlg_rename_title"));
                    SDL_Rect nb = {winw / 2 - 210, winh / 2 - 40, 420, 40};
                    glr_rect2(&glr, (float)nb.x - 1, (float)nb.y - 1,
                              (float)nb.w + 2, (float)nb.h + 2,
                              load_name_focus ? 70.0f / 255.0f
                                              : 40.0f / 255.0f,
                              load_name_focus ? 100.0f / 255.0f
                                              : 60.0f / 255.0f,
                              140.0f / 255.0f, 1.0f);
                    glr_rect2(&glr, (float)nb.x, (float)nb.y, (float)nb.w,
                              (float)nb.h, 10.0f / 255.0f, 16.0f / 255.0f,
                              26.0f / 255.0f, 1.0f);
                    {
                        int na = 0, nd = 0;
                        text_ink(font, load_rename, &na, &nd);
                        glr_text(&glr, font, nb.x + 10,
                                 nb.y + nb.h / 2 - TTF_FontAscent(font) -
                                     (nd - na) / 2,
                                 (SDL_Color){235, 240, 245, 255}, "%s",
                                 load_rename);
                    }
                    SDL_Rect ok = {winw / 2 - 130, winh / 2 + 14, 120, 40};
                    SDL_Rect no = {winw / 2 + 10, winh / 2 + 14, 120, 40};
                    draw_item(&glr, font, &ok, T("btn_ok"), NULL,
                              in_rect(&ok, mx, my));
                    draw_item(&glr, font, &no, T("btn_cancel"), NULL,
                              in_rect(&no, mx, my));
                    if (click && in_rect(&ok, click_x, click_y)) {
                        world_rename(&worlds[load_rename_idx], load_rename);
                        if (load_name_focus) SDL_StopTextInput();
                        load_name_focus = false;
                        load_rename_idx = -1;
                    } else if (click && in_rect(&no, click_x, click_y)) {
                        if (load_name_focus) SDL_StopTextInput();
                        load_name_focus = false;
                        load_rename_idx = -1;
                    }
                } else if (in_picker) {
                    /* A world is selected: pick the savepoint to enter. */
                    char sps[16][128];
                    int nsp = 0;
                    char lp[320];
                    world_archive_path(lp, sizeof(lp), load_world_id);
                    nsp = save_list_savepoints(lp, sps, 16);
                    int shown = nsp < 7 ? nsp : 7;
                    for (int i = 0; i < shown; i++) {
                        char line[128], tbuf[48];
                        double st2 = 0.0;
                        int ns2 = 0;
                        save_probe(lp, sps[i], &st2, &ns2, NULL, 0, NULL, 0);
                        format_time(st2, tbuf, sizeof(tbuf));
                        snprintf(line, sizeof(line), "%s   (%d ship)", tbuf,
                                 ns2);
                        item_rect(winw, winh, i, shown, 520, 46, 10, &r);
                        draw_item(&glr, font, &r, sps[i], line,
                                  in_rect(&r, mx, my));
                        if (click && in_rect(&r, click_x, click_y)) {
                            char pp[340];
                            snprintf(pp, sizeof(pp), "%s@%s", lp, sps[i]);
                            printf("loading world savepoint %s\n", pp);
                            plat_restart(argv[0], pp);
                        }
                    }
                    if (nsp == 0)
                        glr_text(&glr, font, winw / 2 - 120, winh / 2,
                                 (SDL_Color){150, 160, 172, 255},
                                 T("load_empty"));
                } else {
                    /* The world list: name from the archive + Rename/Delete. */
                    int shown = n_w < 6 ? n_w : 6;
                    for (int i = 0; i < shown; i++) {
                        char line[128], tbuf[48];
                        format_time(worlds[i].sim_time, tbuf, sizeof(tbuf));
                        char sp2[16][128];
                        int nsp = list_savepoints(worlds[i].id, sp2, 16);
                        snprintf(line, sizeof(line), "%s   %d savepoint%s",
                                 tbuf, nsp, nsp == 1 ? "" : "s");
                        item_rect(winw, winh, i, shown, 600, 48, 10, &r);
                        draw_item(&glr, font, &r, worlds[i].name, line,
                                  in_rect(&r, mx, my));
                        SDL_Rect rn = {r.x + r.w - 150, r.y + 6, 68, 36};
                        SDL_Rect dl = {r.x + r.w - 76, r.y + 6, 68, 36};
                        draw_item(&glr, font, &rn, T("btn_rename"), NULL,
                                  in_rect(&rn, mx, my));
                        draw_item(&glr, font, &dl, T("btn_delete"), NULL,
                                  in_rect(&dl, mx, my));
                        if (click && in_rect(&rn, click_x, click_y)) {
                            load_rename_idx = i;
                            snprintf(load_rename, sizeof(load_rename), "%s",
                                     worlds[i].name);
                            load_name_focus = true;
                            SDL_StartTextInput();
                        } else if (click && in_rect(&dl, click_x, click_y)) {
                            load_del_idx = i;
                        } else if (click && in_rect(&r, click_x, click_y)) {
                            /* Enter the world: show its savepoints. */
                            snprintf(load_world_id, sizeof(load_world_id),
                                     "%.120s", worlds[i].id);
                        }
                    }
                    if (n_w == 0)
                        glr_text(&glr, font, winw / 2 - 120, winh / 2,
                                 (SDL_Color){150, 160, 172, 255},
                                 T("load_empty"));
                }
                if (in_picker) {
                    /* Back from the savepoint picker -> the world list. */
                    SDL_Rect br = {winw / 2 - 80, winh - 90, 160, 40};
                    draw_item(&glr, font, &br, T("btn_back"), NULL,
                              in_rect(&br, mx, my));
                    if ((click && in_rect(&br, click_x, click_y)) || key_back)
                        load_world_id[0] = 0;
                } else if (!dlg_active) {
                    back_rect(winw, winh, &r);
                    draw_item(&glr, font, &r, T("btn_back"), NULL,
                              in_rect(&r, mx, my));
                    if ((click && in_rect(&r, click_x, click_y)) || key_back)
                        mode = sandbox_ready ? MODE_SANDBOX : MODE_WORLD;
                }
            } else if (mode == MODE_LAUNCH) {
                /* Create-world screen: world name, centre body and the six
                 * orbital elements for the one sandbox ship. */
                draw_screen_title(&glr, font, winw, T("launch_title"),
                                  T("lbl_launch_hint"));
                SDL_Rect r;
                /* Centre bodies: every massive (non-ship) body. */
                int centers[32], n_centers = 0;
                for (int i = 0; i < sys.count && n_centers < 32; i++)
                    if (sys.bodies[i].def.type != BODY_SHIP)
                        centers[n_centers++] = i;
                if (n_centers == 0) n_centers = 1;
                if (gen_center < 0) gen_center = 0;
                if (gen_center >= n_centers) gen_center = n_centers - 1;
                const int cc = centers[gen_center];
                if (gen_el[0] <= 0.0)
                    gen_el[0] = sys.bodies[cc].def.radius +
                                (view.ship_leo_altitude > 0.0
                                     ? view.ship_leo_altitude : 400000.0);

                const int ox = winw / 2 - 300;
                const int oy = 130, rh = 44;
                const int oh = rh * 9 + 16;   /* name + centre + date + 6 elements */
                /* Row geometry: label | - | value box | +.  The value box is
                 * optically centred between the two step buttons so the number
                 * sits in the middle of "- value +". */
                const int bx = ox + 216, bw = 166;   /* value box x / width */
                const int decx = ox + 170, incx = ox + 390, sw = 38;
                gen_cc = cc;                          /* for the commit clamps */
                gen_el_min_a = sys.bodies[cc].def.radius * 1.02;
                char vbuf[64];
                /* Row 0: world name text box. */
                glr_text(&glr, font, ox + 16, oy + 12,
                         (SDL_Color){170, 180, 190, 255}, "%s",
                         T("gen_name"));
                SDL_Rect nb = {ox + 170, oy + 8, 258, 30};
                glr_rect2(&glr, (float)nb.x - 1, (float)nb.y - 1,
                          (float)nb.w + 2, (float)nb.h + 2,
                          gen_name_focus ? 70.0f / 255.0f : 40.0f / 255.0f,
                          gen_name_focus ? 100.0f / 255.0f : 60.0f / 255.0f,
                          140.0f / 255.0f, 1.0f);
                glr_rect2(&glr, (float)nb.x, (float)nb.y, (float)nb.w,
                          (float)nb.h, 10.0f / 255.0f, 16.0f / 255.0f,
                          26.0f / 255.0f, 1.0f);
                const char *ntxt = gen_name[0] ? gen_name : T("gen_name_hint");
                {
                    int na = 0, nd = 0;
                    text_ink(font, ntxt, &na, &nd);
                    glr_text(&glr, font, nb.x + 8,
                             nb.y + nb.h / 2 - TTF_FontAscent(font) -
                                 (nd - na) / 2,
                             gen_name[0] ? (SDL_Color){235, 240, 245, 255}
                                         : (SDL_Color){120, 130, 140, 255},
                             "%s", ntxt);
                }
                if (click && in_rect(&nb, click_x, click_y)) {
                    if (gen_el_focus >= 0) gen_el_commit();  /* leave a row edit */
                    gen_name_focus = true;
                    SDL_StartTextInput();
                } else if (click && gen_name_focus) {
                    gen_name_focus = false;
                    SDL_StopTextInput();
                }
                /* Row 1: centre body selector. */
                {
                    int ey = oy + rh;
                    text_at(&glr, font, ox + 16, ey + 23,
                            (SDL_Color){170, 180, 190, 255}, T("gen_center"));
                    SDL_Rect dec = {decx, ey + 8, sw, 30};
                    SDL_Rect inc = {incx, ey + 8, sw, 30};
                    SDL_Rect vb = {bx, ey + 8, bw, 30};
                    draw_item(&glr, font, &dec, "-", NULL,
                              in_rect(&dec, mx, my));
                    draw_item(&glr, font, &inc, "+", NULL,
                              in_rect(&inc, mx, my));
                    /* Body name, centred between the buttons (not editable). */
                    text_at(&glr, font, vb.x + vb.w / 2, vb.y + vb.h / 2,
                            (SDL_Color){235, 240, 245, 255},
                            sys.bodies[cc].def.name);
                    if (click && in_rect(&dec, click_x, click_y))
                        gen_center = (gen_center - 1 + n_centers) % n_centers;
                    if (click && in_rect(&inc, click_x, click_y))
                        gen_center = (gen_center + 1) % n_centers;
                }
                /* Row 2: mission start date (yyyy mm dd).  Year steps by
                 * -10/+10 and -1/+1; month and day by -1/+1; every field is
                 * also click-to-type.  Clamped to [1950-01-01, 2099-12-31]. */
                {
                    int ey = oy + rh * 2;
                    text_at(&glr, font, ox + 16, ey + 23,
                            (SDL_Color){170, 180, 190, 255}, T("gen_date"));
                    const int fy = ey + 8, fh = 30;
                    /* Year: -10 -1 [yyyy] +1 +10.  The -1/+1 pair flanks the
                     * value box symmetrically and the group shares the
                     * orbit-element row geometry (decx..incx), so every row's
                     * input box and step buttons line up. */
                    SDL_Rect y10m = {decx, fy, 38, fh};
                    SDL_Rect y1m = {decx + 40, fy, 30, fh};
                    SDL_Rect yb = {decx + 74, fy, 110, fh};
                    SDL_Rect y1p = {incx - 32, fy, 30, fh};
                    SDL_Rect y10p = {incx, fy, 38, fh};
                    draw_item(&glr, font, &y10m, "-10", NULL, in_rect(&y10m, mx, my));
                    draw_item(&glr, font, &y1m, "-1", NULL, in_rect(&y1m, mx, my));
                    draw_item(&glr, font, &y1p, "+1", NULL, in_rect(&y1p, mx, my));
                    draw_item(&glr, font, &y10p, "+10", NULL, in_rect(&y10p, mx, my));
                    char dbuf[16];
                    if (gen_date_focus == 0)
                        snprintf(dbuf, sizeof(dbuf), "%s", gen_date_buf);
                    else snprintf(dbuf, sizeof(dbuf), "%04d", gen_date_y);
                    draw_date_box(&glr, font, &yb, gen_date_focus == 0, dbuf);
                    /* Month and day: - [value] + groups on the same baseline,
                     * each value box centred between its step buttons. */
                    const int mx2 = incx + 44;
                    SDL_Rect mm = {mx2, fy, 30, fh}, mp = {mx2 + 64, fy, 30, fh};
                    SDL_Rect mb = {mx2 + 32, fy, 30, fh};
                    const int dx2 = mx2 + 96;
                    SDL_Rect dm = {dx2, fy, 30, fh}, dp = {dx2 + 64, fy, 30, fh};
                    SDL_Rect db = {dx2 + 32, fy, 30, fh};
                    draw_item(&glr, font, &mm, "-", NULL, in_rect(&mm, mx, my));
                    draw_item(&glr, font, &mp, "+", NULL, in_rect(&mp, mx, my));
                    draw_item(&glr, font, &dm, "-", NULL, in_rect(&dm, mx, my));
                    draw_item(&glr, font, &dp, "+", NULL, in_rect(&dp, mx, my));
                    if (gen_date_focus == 1)
                        snprintf(dbuf, sizeof(dbuf), "%s", gen_date_buf);
                    else snprintf(dbuf, sizeof(dbuf), "%02d", gen_date_m);
                    draw_date_box(&glr, font, &mb, gen_date_focus == 1, dbuf);
                    if (gen_date_focus == 2)
                        snprintf(dbuf, sizeof(dbuf), "%s", gen_date_buf);
                    else snprintf(dbuf, sizeof(dbuf), "%02d", gen_date_d);
                    draw_date_box(&glr, font, &db, gen_date_focus == 2, dbuf);
                    if (click && (in_rect(&y10m, click_x, click_y) ||
                                  in_rect(&y1m, click_x, click_y) ||
                                  in_rect(&y1p, click_x, click_y) ||
                                  in_rect(&y10p, click_x, click_y) ||
                                  in_rect(&mm, click_x, click_y) ||
                                  in_rect(&mp, click_x, click_y) ||
                                  in_rect(&dm, click_x, click_y) ||
                                  in_rect(&dp, click_x, click_y))) {
                        if (gen_date_focus >= 0) gen_date_commit();
                        if (gen_name_focus) { gen_name_focus = false; SDL_StopTextInput(); }
                        if (in_rect(&y10m, click_x, click_y)) gen_date_y -= 10;
                        else if (in_rect(&y1m, click_x, click_y)) gen_date_y -= 1;
                        else if (in_rect(&y1p, click_x, click_y)) gen_date_y += 1;
                        else if (in_rect(&y10p, click_x, click_y)) gen_date_y += 10;
                        else if (in_rect(&mm, click_x, click_y)) gen_date_m -= 1;
                        else if (in_rect(&mp, click_x, click_y)) gen_date_m += 1;
                        else if (in_rect(&dm, click_x, click_y)) gen_date_d -= 1;
                        else if (in_rect(&dp, click_x, click_y)) gen_date_d += 1;
                        gen_date_clamp();
                    } else if (click && in_rect(&yb, click_x, click_y)) {
                        if (gen_date_focus != 0) {
                            if (gen_date_focus >= 0) gen_date_commit();
                            if (gen_name_focus) { gen_name_focus = false; SDL_StopTextInput(); }
                            gen_date_focus = 0;
                            snprintf(gen_date_buf, sizeof(gen_date_buf), "%04d", gen_date_y);
                            SDL_StartTextInput();
                        }
                    } else if (click && in_rect(&mb, click_x, click_y)) {
                        if (gen_date_focus != 1) {
                            if (gen_date_focus >= 0) gen_date_commit();
                            if (gen_name_focus) { gen_name_focus = false; SDL_StopTextInput(); }
                            gen_date_focus = 1;
                            snprintf(gen_date_buf, sizeof(gen_date_buf), "%02d", gen_date_m);
                            SDL_StartTextInput();
                        }
                    } else if (click && in_rect(&db, click_x, click_y)) {
                        if (gen_date_focus != 2) {
                            if (gen_date_focus >= 0) gen_date_commit();
                            if (gen_name_focus) { gen_name_focus = false; SDL_StopTextInput(); }
                            gen_date_focus = 2;
                            snprintf(gen_date_buf, sizeof(gen_date_buf), "%02d", gen_date_d);
                            SDL_StartTextInput();
                        }
                    }
                }
                /* Rows 3-8: the six orbital elements. */
                static const char *el_keys[6] = {"gen_a", "gen_e", "gen_inc",
                                                 "gen_raan", "gen_argp",
                                                 "gen_nu"};
                for (int e = 0; e < 6; e++) {
                    int ey = oy + rh * (e + 3);
                    text_at(&glr, font, ox + 16, ey + 23,
                            (SDL_Color){170, 180, 190, 255}, T(el_keys[e]));
                    SDL_Rect dec = {decx, ey + 8, sw, 30};
                    SDL_Rect inc = {incx, ey + 8, sw, 30};
                    SDL_Rect vb = {bx, ey + 8, bw, 30};
                    draw_item(&glr, font, &dec, "-", NULL,
                              in_rect(&dec, mx, my));
                    draw_item(&glr, font, &inc, "+", NULL,
                              in_rect(&inc, mx, my));
                    /* The value box: a click-to-edit field showing either the
                     * display value or the text being typed. */
                    const bool el_editing = (gen_el_focus == e);
                    if (e == 0)
                        snprintf(vbuf, sizeof(vbuf), "%.0f km",
                                 gen_el[e] / 1000.0);
                    else if (e == 1)
                        snprintf(vbuf, sizeof(vbuf), "%.3f", gen_el[e]);
                    else
                        snprintf(vbuf, sizeof(vbuf), "%.1f°",
                                 gen_el[e] * 180.0 / M_PI);
                    glr_rect2(&glr, (float)vb.x - 1, (float)vb.y - 1,
                              (float)vb.w + 2, (float)vb.h + 2,
                              el_editing ? 70.0f / 255.0f : 40.0f / 255.0f,
                              el_editing ? 100.0f / 255.0f : 60.0f / 255.0f,
                              140.0f / 255.0f, 1.0f);
                    glr_rect2(&glr, (float)vb.x, (float)vb.y, (float)vb.w,
                              (float)vb.h, 10.0f / 255.0f, 16.0f / 255.0f,
                              26.0f / 255.0f, 1.0f);
                    text_at(&glr, font, vb.x + vb.w / 2, vb.y + vb.h / 2,
                            el_editing ? (SDL_Color){255, 214, 92, 255}
                                       : (SDL_Color){235, 240, 245, 255},
                            el_editing ? gen_el_buf : vbuf);
                    if (click && in_rect(&vb, click_x, click_y)) {
                        /* Click the number to edit it. */
                        if (gen_el_focus != e) {
                            if (gen_el_focus >= 0) gen_el_commit();
                            if (gen_name_focus) {
                                gen_name_focus = false;
                                SDL_StopTextInput();
                            }
                            gen_el_focus = e;
                            num_field_format(e, gen_el[e], gen_el_buf,
                                             sizeof(gen_el_buf));
                            SDL_StartTextInput();
                        }
                    } else if (click && in_rect(&dec, click_x, click_y)) {
                        if (gen_el_focus >= 0) gen_el_commit();
                        if (e == 0) {
                            gen_el[e] -= 50000.0;
                            if (gen_el[e] < gen_el_min_a) gen_el[e] = gen_el_min_a;
                        } else if (e == 1) {
                            gen_el[e] = fmax(0.0, gen_el[e] - 0.01);
                        } else {
                            gen_el[e] -= 5.0 * M_PI / 180.0;
                            if (gen_el[e] < 0.0) gen_el[e] += 2.0 * M_PI;
                            if (e == 2 && gen_el[e] > M_PI) gen_el[e] = M_PI;
                        }
                    } else if (click && in_rect(&inc, click_x, click_y)) {
                        if (gen_el_focus >= 0) gen_el_commit();
                        if (e == 0) {
                            gen_el[e] += 50000.0;
                        } else if (e == 1) {
                            gen_el[e] = fmin(0.98, gen_el[e] + 0.01);
                        } else {
                            gen_el[e] += 5.0 * M_PI / 180.0;
                            if (e == 2 && gen_el[e] > M_PI)
                                gen_el[e] = M_PI;
                            else if (gen_el[e] >= 2.0 * M_PI)
                                gen_el[e] -= 2.0 * M_PI;
                        }
                    }
                }
                /* LAUNCH button: create the world + its latest savepoint. */
                SDL_Rect lr = {winw / 2 - 120, oy + oh + 16, 240, 48};
                draw_item(&glr, font, &lr, T("btn_launch"), NULL,
                          in_rect(&lr, mx, my));
                if (click && in_rect(&lr, click_x, click_y)) {
                    if (gen_el_focus >= 0) gen_el_commit();  /* commit the edit */
                    if (gen_name_focus) {
                        gen_name_focus = false;
                        SDL_StopTextInput();
                    }
                    if (gen_date_focus >= 0) gen_date_commit();
                    /* Mission start time: set the world's epoch to the chosen
                     * calendar date and re-query the ephemeris bodies at it,
                     * so t=0 is that date. */
                    gen_date_clamp();
                    sys.epoch_jd = jd_from_calendar(gen_date_y, gen_date_m,
                                                    gen_date_d);
                    if (sys.ephem) system_refresh_ephemeris(&sys);
                    if (launch_ship_orbit(&sys, cc, gen_el[0], gen_el[1],
                                          gen_el[2], gen_el[3], gen_el[4],
                                          gen_el[5])) {
                        /* Register the world: name + id + the auto-maintained
                         * "latest" savepoint (created with the world). */
                        snprintf(g_world_name, sizeof(g_world_name), "%s",
                                 gen_name[0] ? gen_name : "World");
                        sanitize_id(g_world_name, g_world_id,
                                    sizeof(g_world_id));
                        plat_mkdir("saves");
                        char lp[320];
                        world_archive_path(lp, sizeof(lp), g_world_id);
                        write_save_file(&sys, &cam, frame_slot, n_firing,
                                        firing_center_of, pred_exp, body_pred_exp,
                                        history_window, fire_horizon,
                                        config_path, lp, live_history,
                                        &chstate, g_world_name, "latest");
                        just_launched = true;
                        mode = MODE_SANDBOX;
                    }
                }

                /* Back: to the world menu (pre-flight) or to the sim. */
                back_rect(winw, winh, &r);
                draw_item(&glr, font, &r, T("btn_back"), NULL,
                          in_rect(&r, mx, my));
                if ((click && in_rect(&r, click_x, click_y)) || key_back) {
                    if (gen_el_focus >= 0) { gen_el_focus = -1; SDL_StopTextInput(); }
                    if (gen_name_focus) { gen_name_focus = false; SDL_StopTextInput(); }
                    if (gen_date_focus >= 0) { gen_date_focus = -1; SDL_StopTextInput(); }
                    mode = sandbox_ready ? MODE_SANDBOX : launch_back;
                }

            } else if (mode == MODE_SETTINGS) {
                /* Settings: language selection + rebindable hotkeys,
                 * persisted to settings.json. */
                draw_screen_title(&glr, font, winw, T("settings_title"),
                                  T("settings_language"));
                int n_langs = (int)(sizeof(k_langs) / sizeof(k_langs[0]));
                SDL_Rect r;
                for (int i = 0; i < n_langs; i++) {
                    SDL_Rect lr = { winw / 2 - 140, 150 + i * 50, 280, 40 };
                    draw_item(&glr, font, &lr, k_langs[i].label, NULL,
                              in_rect(&lr, mx, my) ||
                              strcmp(settings.language, k_langs[i].code) == 0);
                    if (click && in_rect(&lr, click_x, click_y) &&
                        strcmp(settings.language, k_langs[i].code) != 0) {
                        snprintf(settings.language, sizeof(settings.language),
                                 "%s", k_langs[i].code);
                        settings_save(settings_path, &settings);
                        if (settings.language[0]) {
                            char langfile[160];
                            snprintf(langfile, sizeof(langfile), "lang/%s.lang",
                                     settings.language);
                            lang_load(langfile);
                        } else {
                            lang_load("");
                        }
                        /* Re-pick the font (a different language may need
                         * different glyph coverage). */
                        if (font) TTF_CloseFont(font);
                        font = NULL;
                        const char *fp2 = find_font();
                        if (fp2) font = TTF_OpenFont(fp2, 14);
                    }
                }
                /* Controls: one compact row per rebindable action in a
                 * two-column grid.  Click a row to capture the new key
                 * (Esc cancels; the row shows "press a key..."). */
                {
                    const char *lbl = T("settings_controls");
                    int tw = 0, th = 0;
                    if (font && lbl && TTF_SizeUTF8(font, lbl, &tw, &th) == 0)
                        glr_text(&glr, font, winw / 2 - tw / 2, 262,
                                 (SDL_Color){150, 160, 172, 255}, "%s", lbl);
                    int colw = 300, colgap = 16;
                    int rowh = 26, rowgap = 4;
                    int nrows = (HK_COUNT + 1) / 2;
                    int gridx = winw / 2 - (2 * colw + colgap) / 2;
                    int gridy = 290;
                    SDL_Color active = {255, 214, 92, 255};
                    SDL_Color idle = {212, 220, 228, 255};
                    for (int a = 0; a < HK_COUNT; a++) {
                        int col = a / nrows;
                        int row = a % nrows;
                        SDL_Rect hr = { gridx + col * (colw + colgap),
                                        gridy + row * (rowh + rowgap),
                                        colw, rowh };
                        bool hover = in_rect(&hr, mx, my);
                        bool capturing = hk_capture == a;
                        if (hover)
                            glr_rect2(&glr, (float)hr.x - 2, (float)hr.y - 2,
                                      (float)hr.w + 4, (float)hr.h + 4,
                                      44.0f / 255.0f, 60.0f / 255.0f,
                                      87.0f / 255.0f, 1.0f);
                        glr_rect2(&glr, (float)hr.x, (float)hr.y,
                                  (float)hr.w, (float)hr.h,
                                  18.0f / 255.0f, 28.0f / 255.0f,
                                  44.0f / 255.0f, 235.0f / 255.0f);
                        const char *nm = T(hk_lang_name((HotkeyAction)a));
                        const char *key = capturing
                                              ? T("settings_capture")
                                              : hk_key_name(
                                                    settings.keys[a]);
                        if (font && nm) {
                            int nw = 0, nh = 0;
                            TTF_SizeUTF8(font, nm, &nw, &nh);
                            int kww = 0;
                            if (key) TTF_SizeUTF8(font, key, &kww, NULL);
                            glr_text(&glr, font, hr.x + 8,
                                     hr.y + (hr.h - TTF_FontHeight(font)) / 2,
                                     idle, "%s", nm);
                            if (key)
                                glr_text(&glr, font,
                                         hr.x + hr.w - 8 - kww,
                                         hr.y + (hr.h - TTF_FontHeight(font)) / 2,
                                         capturing ? active : idle,
                                         "%s", key);
                        }
                        if (click && in_rect(&hr, click_x, click_y)) {
                            hk_capture = capturing ? -1 : a;
                            click = false;   /* consume; don't also back */
                        }
                    }
                }
                /* Reset all hotkeys to their defaults. */
                {
                    SDL_Rect rr = { winw / 2 - 140, 640, 280, 40 };
                    draw_item(&glr, font, &rr, T("settings_reset_keys"), NULL,
                              in_rect(&rr, mx, my));
                    if (click && in_rect(&rr, click_x, click_y)) {
                        for (int a = 0; a < HK_COUNT; a++)
                            settings.keys[a] = hk_default((HotkeyAction)a);
                        hk_capture = -1;
                        settings_save(settings_path, &settings);
                    }
                }
                back_rect(winw, winh, &r);
                draw_item(&glr, font, &r, T("btn_back"), NULL,
                          in_rect(&r, mx, my));
                if ((click && in_rect(&r, click_x, click_y)) || key_back)
                    mode = MODE_MENU;
            }
            /* Panel visibility requests come from the UI thread (header x /
             * toggles) while the menu screens are up; apply them now
             * (the sandbox loop does the same every frame). */
            if (ui_started && ui_enabled)
                if (ui_sync_panel_windows(&ui)) ui_wake(&ui);
            glr_flush_2d(&glr);
            glr_swap(&glr, win);
            SDL_Delay(16);
            continue;
        }

        /* ---- Sandbox (flight sim) ---- */
        if (!sandbox_ready) {
            Uint64 init_t0 = SDL_GetPerformanceCounter();
            /* Predictions are computed on a background thread (pred_worker) so
             * the long integrates don't freeze the game; screenshot mode (no
             * UI) keeps a plain synchronous prediction instead. */
            if (ui_enabled) {
                /* Start with the display horizon (fast); the cache-exhaustion
                 * check below immediately requests the long cache. */
                pred_worker_start(&pw, &sys, pred_horizon, body_pred_horizon,
                                  fire_horizon);
                pred = pred_worker_pred(&pw);
            } else {
                prediction_compute(&sys, pred_horizon, body_pred_horizon,
                                   fire_horizon, &pred_local, NULL);   /* one-shot */
                pred = &pred_local;
            }
            /* Live per-body history trails: the actual path the sim has
             * covered, recorded as the user warps / burns.  The SHIP's trail
             * is UNBOUNDED (it never drops or thins a point) - it is the
             * full flight history, kept for save/load even though the
             * renderer only draws the last history_window seconds.  Every
             * OTHER body records too: the history trail renders the ship in
             * the current frame (xCI / xCO / xCxF / L-point), whose
             * transform subtracts the frame centre's position at each trail
             * point, so the centre's trail must exist AND stay index-aligned
             * with the ship's.  All trails are unbounded and are appended in
             * lockstep per accepted step, so their counts (and indices)
             * always agree. */
            if (ui_enabled) {
                live_history = (Trail *)calloc((size_t)sys.count,
                                               sizeof(Trail));
                int hcap = settings.history_trail_cap > 0
                               ? settings.history_trail_cap : 16384;
                for (int i = 0; i < sys.count; i++) {
                    trail_init(&live_history[i], hcap);
                    live_history[i].unbounded = true;
                }
                /* A save may carry the ship's history trail (delta-coded):
                 * move it into the live buffer so the green line survives
                 * save/load.  Only the ship body's trail is ever saved. */
                if (save_ctx.history_loaded.count > 0) {
                    int si = system_ship_index(&sys);
                    if (si >= 0 && si < sys.count &&
                        sys.bodies[si].def.type == BODY_SHIP) {
                        trail_free(&live_history[si]);
                        live_history[si] = save_ctx.history_loaded;
                        live_history[si].unbounded = true;
                        save_ctx.history_loaded.p = NULL;
                        save_ctx.history_loaded.t = NULL;
                        save_ctx.history_loaded.count =
                            save_ctx.history_loaded.cap = 0;
                    }
                }
            }
            /* --save <path>: write the current state and exit (dev-only). */
#if PRINCIPIA_DEV
            if (save_path_cli) {
                char scenario[256];
                snprintf(scenario, sizeof(scenario), "%s",
                         from_save ? save_ctx.scenario : config_path);
                if (write_save_file(&sys, &cam, frame_slot, n_firing,
                                    firing_center_of, pred_exp, body_pred_exp, history_window,
                                    fire_horizon, scenario, save_path_cli,
                                    live_history, &chstate,
                                    g_world_name, "latest"))
                    printf("saved to %s\n", save_path_cli);
                return 0;
            }
#endif
            /* Threaded control dashboard (skipped in one-shot screenshot
             * mode). */
            if (ui_enabled) {
                if (!ui_started) {
                    ui_start(&ui);
                    ui_started = true;
                    /* Match the UI's initial widget values so no spurious
                     * first-frame "change" is reported. */
                    SDL_LockMutex(ui.mutex);
                    ui.history_seconds = settings.ui_history_seconds > 0.0
                                             ? settings.ui_history_seconds
                                             : UI_HISTORY_DEFAULT_SECONDS;
                    ui.fire_predict_seconds = settings.ui_fire_predict_seconds > 0.0
                                                  ? settings.ui_fire_predict_seconds
                                                  : UI_FIRE_PREDICT_DEFAULT_SECONDS;
                    ui.show_orbit_labels = settings.ui_show_orbit_labels;
                    /* Rebindable warp-rate keys for the panel focus path. */
                    ui.warp_key_up = settings.keys[HK_WARP_UP];
                    ui.warp_key_up2 =
                        (settings.keys[HK_WARP_UP] == hk_default(HK_WARP_UP))
                            ? hk_alt_default(HK_WARP_UP) : 0;
                    ui.warp_key_down = settings.keys[HK_WARP_DOWN];
                    ui.warp_key_down2 =
                        (settings.keys[HK_WARP_DOWN] == hk_default(HK_WARP_DOWN))
                            ? hk_alt_default(HK_WARP_DOWN) : 0;
                    SDL_UnlockMutex(ui.mutex);
                }
                ui_set_frames(&ui, ui_rows, n_ui_rows);
                ui_set_firing_frames(&ui, firing_names, n_firing);
                /* Body list for the orbit-analysis selectors. */
                {
                    char body_names[64][40];
                    int n_body_names = 0;
                    for (int i = 0; i < sys.count && n_body_names < 64; i++)
                        snprintf(body_names[n_body_names++],
                                 sizeof(body_names[0]), "%.39s",
                                 sys.bodies[i].def.name);
                    ui_set_bodies(&ui, body_names, n_body_names,
                                  system_ship_index(&sys));
                }
                /* The sim session owns the panel windows: show the main
                 * panel.  SDL window ops are game-thread only. */
                SDL_LockMutex(ui.mutex);
                ui.panel_want[0] = true;     /* MAIN */
                ui.version++;
                SDL_UnlockMutex(ui.mutex);
                ui_sync_panel_windows(&ui);
            }
            if (g_test_active)
                fprintf(stderr, "TEST: init done %.2fs\n",
                        (double)(SDL_GetPerformanceCounter() - init_t0) /
                            (double)SDL_GetPerformanceFrequency());
            /* Creating the panel windows' software renderers (ui_start above)
             * leaves the game thread's GL context non-current - re-bind it. */
            if (ui_enabled) SDL_GL_MakeCurrent(win, glr.ctx);
            /* Entering a session: keyboard focus belongs to the game window,
             * not a (possibly re-shown) panel, so Esc / keys reach the game. */
            SDL_SetWindowInputFocus(win);
            sandbox_ready = true;
        }
        if (just_launched) {
            /* Point the camera at the freshly launched vessel. */
            int si = system_ship_index(&sys);
            if (si >= 0) {
                cam.track_body = si;
                vec3 fp = apply_live(&frame, &sys, sys.bodies[si].pos);
                cam_look(&cam, fp);
                cam.dist = 5.0e7;   /* a LEO-scale close-up */
                frame_changed = true;
            }
            just_launched = false;
        }
        /* Fire-line harness (phase 2): simulate the user editing the focused
         * node's T/N/B panel field.  Runs right before ui_poll so the game's
         * own apply path (last-dv comparison -> pred_fire_dirty ->
         * prediction_recompute_fire) consumes it this same frame. */
        if (g_test_fire && !g_test_fire_edited && sandbox_ready) {
            g_test_fire_edited = true;
            FlightPlan *tpl = plan_selected(&sys);
            if (tpl && tpl->n > 0) {
                int tf = (tpl->focus >= 0 && tpl->focus < tpl->n)
                             ? tpl->focus : 0;
                if (tf < tpl->n) {
                    g_test_fire_dv0 = tpl->m[tf].dv_tnb;
                    if (pred && pred->has_maneuver)
                        g_test_fire_dv_res0 = pred->dv;
                    SDL_LockMutex(ui.mutex);
                    /* Simulate the user typing +50 m/s into the panel's T
                     * field: the UI's *dv[]* slot is what ui_poll hands back
                     * to the game (focus_dv[] is the game->UI direction). */
                    ui.dv[0] = g_test_fire_dv0.x + 50.0;
                    ui.dv[1] = g_test_fire_dv0.y;
                    ui.dv[2] = g_test_fire_dv0.z;
                    ui.burn_offset = tpl->m[tf].burn_time - sys.sim_time;
                    ui.version++;
                    SDL_UnlockMutex(ui.mutex);
                }
            }
        }
        /* Re-entry harness (session 2): drive a node insert + edit through
         * the panel fields so the game's apply path runs against the fresh
         * world, then verify the fire prediction re-resolves. */
        if (g_test_reentry && g_test_reentry_s2 && sandbox_ready) {
            g_test_reentry_frame++;
            FlightPlan *tpl = plan_selected(&sys);
            if (tpl) {
                if (g_test_reentry_frame == 2 && tpl->n == 0) {
                    SDL_LockMutex(ui.mutex);
                    ui.dv[0] = 100.0; ui.dv[1] = 0.0; ui.dv[2] = 0.0;
                    ui.burn_offset = 3600.0;
                    ui.version++;
                    SDL_UnlockMutex(ui.mutex);
                } else if (g_test_reentry_frame == 6 && tpl->n > 0) {
                    SDL_LockMutex(ui.mutex);
                    ui.dv[0] = 150.0; ui.dv[1] = 0.0; ui.dv[2] = 0.0;
                    ui.burn_offset = 3600.0;
                    ui.version++;
                    SDL_UnlockMutex(ui.mutex);
                }
            }
        }
#if PRINCIPIA_DEV
        /* Death harness (--test-death): deorbit the freshly-launched ship once
         * (the F5 quicksave already holds the safe LEO), warp until the crash
         * halts the sim, then drive the death overlay's Exit to main menu. */
        if (g_test_death && !g_test_death_done) {
            if (sandbox_ready) {
                g_test_death_frame++;
                if (!g_test_death_dampened) {
                    int dsi = system_ship_index(&sys);
                    if (dsi >= 0) {
                        int deb = -1;
                        for (int q = 0; q < sys.count; q++)
                            if (strcmp(sys.bodies[q].def.name, "Earth") == 0) {
                                deb = q;
                                break;
                            }
                        if (deb >= 0) {
                            vec3 vrel = v3_sub(sys.bodies[dsi].vel,
                                               sys.bodies[deb].vel);
                            sys.bodies[dsi].vel = v3_add(sys.bodies[deb].vel,
                                                         v3_scale(vrel, 0.8));
                            pred_dirty = true;
                        }
                    }
                    g_test_death_dampened = true;
                }
                if (!g_test_death_died) {
                    const ShipState *dsh = system_active_ship_c(&sys);
                    if (dsh && system_ship_dead(&sys, dsh)) {
                        g_test_death_died = true;
                        fprintf(stderr,
                                "TEST-DEATH: vessel died at sim_time=%.0f\n",
                                sys.sim_time);
                        frame_changed = true;
                    }
                } else if (!g_test_death_clicked) {
                    /* Click the death overlay's "Exit to main menu" item. */
                    SDL_Rect dpanel, ditems[DEATH_N_ITEMS];
                    death_rects(winw, winh, &dpanel, ditems);
                    test_click(ditems[1].x + ditems[1].w / 2,
                               ditems[1].y + ditems[1].h / 2,
                               SDL_GetWindowID(win));
                    g_test_death_clicked = true;
                }
            }
            /* The Exit click tears the sandbox down; finish once we are back
             * on the title screen. */
            if (g_test_death_died && mode == MODE_MENU)
                g_test_death_done = true;
        }
        /* RCS harness (--test-rcs): after the launch (warp 0, frozen) toggle
         * RCS mode with R, hold W across ~1 s of real time, then release.
         * Verifying RCS works from the frozen 0 notch requires the sim to
         * advance at 1x real time while the key is held and the thruster to
         * deliver measurable delta-v. */
        if (g_test_rcs && !g_test_rcs_done) {
            if (sandbox_ready) {
                g_test_rcs_frame++;
                ShipState *rash = system_active_ship(&sys);
                if (g_test_rcs_frame == 1 && rash) {
                    g_test_rcs_t0 = rash->dv_used;
                    g_test_rcs_time0 = sys.sim_time;
                    int rsi = rash->body;
                    if (rsi >= 0 && rsi < sys.count)
                        g_test_rcs_vel0 = sys.bodies[rsi].vel;
                    test_key_hold(SDLK_r, true);  /* press & hold R: RCS mode */
                    test_key_hold(SDLK_w, true);  /* hold W (no keyup) */
                    g_test_rcs_down = true;
                } else if (g_test_rcs_frame == 45 && g_test_rcs_down) {
                    test_key_hold(SDLK_w, false); /* release W */
                    test_key_hold(SDLK_r, false); /* release R */
                    g_test_rcs_down = false;
                } else if (g_test_rcs_frame == 60 && rash) {
                    double dvu = rash->dv_used - g_test_rcs_t0;
                    double dt = sys.sim_time - g_test_rcs_time0;
                    int rsi = rash->body;
                    vec3 vel_now = (rsi >= 0 && rsi < sys.count)
                                       ? sys.bodies[rsi].vel
                                       : g_test_rcs_vel0;
                    double dvel = v3_dist(vel_now, g_test_rcs_vel0);
                    bool advanced = dt > 0.5;    /* sim ran in real time */
                    bool thrust = dvu > 0.04;    /* RCS delivered delta-v */
                    /* The RCS impulse should be |a|*dt = 0.4 m/s^2 * dt. */
                    bool rate = fabs(dvu - 0.4 * dt) < 0.15;
                    bool ok = advanced && thrust && rate;
                    fprintf(stderr,
                            "TEST-RCS %s (sim advanced %.2f s, RCS dv %.3f "
                            "m/s (want %.2f), |dv| %.3f m/s, mode=%s)\n",
                            ok ? "PASS" : "FAIL", dt, dvu, 0.4 * dt, dvel,
                            rash->rcs_mode ? "rcs" : "fire");
                    g_test_rcs_done = true;
                    exit(ok ? 0 : 1);
                }
            }
        }

        /* Campaign harness (--test-campaign): the level's ORBIT trigger should
         * complete on the first advanced frame (level 0 starts on its target
         * orbit).  Advance the warp once, then verify the completion state,
         * the recorded stars and the progress file. */
        if (g_test_campaign) {
            static int camp_frames = 0;
            static bool camp_advanced = false;
            camp_frames++;
            if (camp_frames == 1) {
                test_key(SDLK_GREATER);   /* warp x1: the sim advances */
            }
            if (camp_frames > 3 && chstate.active && !camp_advanced) {
                camp_advanced = true;
                if (chstate.complete) {
                    bool ok = chstate.complete && chstate.level == 0 &&
                              campaign_progress[0] > 0 &&
                              plat_file_readable("saves/progress.json");
                    fprintf(stderr,
                            "TEST-CAMPAIGN %s (level=%d complete=%d stars=%d "
                            "progress=%d, mode=%s)\n",
                            ok ? "PASS" : "FAIL", chstate.level,
                            (int)chstate.complete, chstate.stars,
                            campaign_progress[0], mode_name(mode));
                    exit(ok ? 0 : 1);
                }
            }
            if (camp_frames > 120) {
                fprintf(stderr, "TEST-CAMPAIGN FAIL (not completed, mode=%s)\n",
                        mode_name(mode));
                exit(1);
            }
        }
#endif /* PRINCIPIA_DEV */

        /* AUTO BURN harness (--test-autoburn): insert a node (normal 3000 m/s,
         * +600 s, a ~19 s burn -> x10), press the AUTO BURN request, and verify
         * the full chain: warp-to the node, the scheduled burn runs (warp at
         * x10), it completes and the delivered Δv matches the node. */
        if (g_test_autoburn && !g_test_autoburn_done) {
            if (sandbox_ready) {
                g_test_autoburn_frame++;
                ShipState *absh = system_active_ship(&sys);
                if (g_test_autoburn_frame == 1 && absh) {
                    FlightPlan *apl = plan_selected(&sys);
                    if (apl) {
                        int idx = plan_insert_manoeuvre(apl, 0,
                                                        sys.sim_time + 600.0,
                                                        v3(3000, 0, 0), 0);
                        if (idx >= 0) {
                            apl->focus = idx;
                            /* The game applies the firing panel's T/N/B + time
                             * to the focus node only when the values "changed"
                             * (tracked by gen_last_off/dv).  Prime BOTH the
                             * tracker and the UI snapshot so the node is not
                             * zeroed by the panel's initial values. */
                            gen_last_off = 600.0;
                            gen_last_dv[0] = 3000.0;
                            gen_last_dv[1] = 0.0;
                            gen_last_dv[2] = 0.0;
                            SDL_LockMutex(ui.mutex);
                            ui.burn_offset = 600.0;
                            ui.dv[0] = 3000.0;
                            ui.dv[1] = 0.0;
                            ui.dv[2] = 0.0;
                            SDL_UnlockMutex(ui.mutex);
                        }
                    }
                    g_test_autoburn_dv0 = absh->dv_used;
                    g_test_autoburn_phase = 1;
                    SDL_LockMutex(ui.mutex);
                    ui.auto_burn_request = true;
                    ui.version++;
                    SDL_UnlockMutex(ui.mutex);
                    g_test_autoburn_armed = true;
                } else if (g_test_autoburn_frame >= 3 && absh) {
                    if (g_test_autoburn_phase == 1) {
                        /* Waiting for the node burn to run. */
                        if (absh->burning && absh->burn_kind == 1) {
                            g_test_autoburn_burn_seen = true;
                            if (warp_idx == 2) g_test_autoburn_x10 = true;
                        }
                        if (g_test_autoburn_burn_seen &&
                            absh->burn_result == 1 && !absh->burning) {
                            /* Burn complete: capture the executed node so the
                             * phantom-check phase can re-anchor to it. */
                            g_test_autoburn_phase = 2;
                            g_test_autoburn_p2_frames = 0;
                            FlightPlan *pp = plan_selected(&sys);
                            if (pp && pp->n > 0) {
                                Manoeuvre *ex = &pp->m[pp->n - 1];
                                g_test_autoburn_node_off =
                                    ex->burn_time - sys.sim_time;
                                g_test_autoburn_node_dv = ex->dv_tnb;
                            }
                        }
                    } else if (g_test_autoburn_phase == 2) {
                        g_test_autoburn_p2_frames++;
                        /* Simulate the firing panel re-anchoring its editor to
                         * the executed node (it does this when the offset has
                         * drifted > 30 s past the node): the panel pushes the
                         * node's LIVE offset (recomputed from the plan each
                         * frame) and its Δv.  Neither that nor a realistic
                         * frame-lag-stale push (at warp x10 the panel can lag
                         * the node by ~a frame of sim advance) may auto-create
                         * a duplicate node. */
                        if (g_test_autoburn_p2_frames == 21)
                            warp_idx = 2;   /* x10: enables the stale case */
                        double node_off = g_test_autoburn_node_off;
                        FlightPlan *pp2 = plan_selected(&sys);
                        if (pp2 && pp2->n > 0)
                            node_off = pp2->m[pp2->n - 1].burn_time -
                                       sys.sim_time;
                        if (g_test_autoburn_p2_frames > 21)
                            node_off += 1.0;   /* stale panel value (frame lag) */
                        SDL_LockMutex(ui.mutex);
                        ui.burn_offset = node_off;
                        ui.dv[0] = g_test_autoburn_node_dv.x;
                        ui.dv[1] = g_test_autoburn_node_dv.y;
                        ui.dv[2] = g_test_autoburn_node_dv.z;
                        ui.version++;
                        SDL_UnlockMutex(ui.mutex);
                        if (plan_count_unexecuted(plan_selected_c(&sys)) > 0)
                            g_test_autoburn_phantom = true;
                        if (g_test_autoburn_p2_frames >= 40) {
                            double dvu = absh->dv_used - g_test_autoburn_dv0;
                            bool ok = g_test_autoburn_x10 &&
                                      g_test_autoburn_burn_seen &&
                                      !g_test_autoburn_phantom &&
                                      fabs(dvu - 3000.0) < 300.0;
                            if (!ok) {
                                fprintf(stderr,
                                        "TEST-AUTOBURN %s (node dv %.0f m/s, "
                                        "x10=%d, burn=%d, phantom=%d)\n",
                                        ok ? "PASS" : "FAIL", dvu,
                                        (int)g_test_autoburn_x10,
                                        (int)g_test_autoburn_burn_seen,
                                        (int)g_test_autoburn_phantom);
                                g_test_autoburn_done = true;
                                exit(ok ? 0 : 1);
                            }
                            /* Phase 3: node-time stability under warp.  Insert
                             * a SECOND node far ahead, warp at x1, and push
                             * re-anchor offsets that lag the node by a frame
                             * (the realistic race).  The node's absolute burn
                             * time must NOT drift with the warp. */
                            warp_idx = 1;
                            FlightPlan *pp3 = plan_selected(&sys);
                            if (pp3) {
                                int idx = plan_insert_manoeuvre(
                                    pp3, pp3->n, sys.sim_time + 900.0,
                                    v3(2000, 0, 0),
                                    absh ? absh->firing_center : 0);
                                if (idx >= 0) {
                                    pp3->focus = idx;
                                    g_test_autoburn_node2_bt =
                                        pp3->m[idx].burn_time;
                                }
                            }
                            g_test_autoburn_phase = 3;
                            g_test_autoburn_p3_frames = 0;
                        }
                    } else if (g_test_autoburn_phase == 3) {
                        g_test_autoburn_p3_frames++;
                        /* Warp at x1 toward node 2 while the panel pushes a
                         * re-anchor offset 0.1 s behind the live offset.  The
                         * absolute burn_time must stay fixed (a stale offset
                         * re-based onto the growing sim_time would drift the
                         * node forward - "the node warps with time"). */
                        if (g_test_autoburn_p3_frames == 1)
                            warp_idx = 1;
                        FlightPlan *pp3 = plan_selected(&sys);
                        double no = 0.0;
                        if (pp3 && pp3->n > 0)
                            no = pp3->m[pp3->n - 1].burn_time - sys.sim_time;
                        SDL_LockMutex(ui.mutex);
                        ui.burn_offset = no + 0.1;   /* one frame of lag */
                        ui.dv[0] = 2000.0; ui.dv[1] = 0.0; ui.dv[2] = 0.0;
                        ui.version++;
                        SDL_UnlockMutex(ui.mutex);
                        if (pp3 && pp3->n > 0) {
                            double drift = pp3->m[pp3->n - 1].burn_time -
                                           g_test_autoburn_node2_bt;
                            if (fabs(drift) > 0.01 ||
                                pp3->m[pp3->n - 1].executed)
                                g_test_autoburn_phantom = true;
                        }
                        if (g_test_autoburn_p3_frames >= 60) {
                            warp_idx = 0;
                            double dvu = absh->dv_used - g_test_autoburn_dv0;
                            bool ok = fabs(dvu - 3000.0) < 300.0 &&
                                      !g_test_autoburn_phantom;
                            if (!ok) {
                                fprintf(stderr,
                                        "TEST-AUTOBURN FAIL (node2 drift/early "
                                        "dv %.0f phantom=%d)\n",
                                        dvu, (int)g_test_autoburn_phantom);
                                g_test_autoburn_done = true;
                                exit(1);
                            }
                            /* Phase 4: AUTO BURN again on node 2 - the second
                             * (third, ...) use must work, not just the first. */
                            g_test_autoburn_dv1 = absh->dv_used;
                            SDL_LockMutex(ui.mutex);
                            ui.auto_burn_request = true;
                            ui.version++;
                            SDL_UnlockMutex(ui.mutex);
                            g_test_autoburn_phase = 4;
                            g_test_autoburn_p4_frames = 0;
                        }
                    } else if (g_test_autoburn_phase == 4) {
                        g_test_autoburn_p4_frames++;
                        if (absh->burning && absh->burn_kind == 1)
                            g_test_autoburn_burn_seen = true;
                        if (g_test_autoburn_burn_seen &&
                            absh->burn_result == 1 && !absh->burning) {
                            double dvu = absh->dv_used - g_test_autoburn_dv1;
                            FlightPlan *pp4 = plan_selected(&sys);
                            bool n2exec = pp4 && pp4->n >= 2 &&
                                          pp4->m[pp4->n - 1].executed;
                            bool ok = fabs(dvu - 2000.0) < 300.0 && n2exec &&
                                      !g_test_autoburn_phantom;
                            fprintf(stderr,
                                    "TEST-AUTOBURN %s (node dv %.0f m/s, "
                                    "x10=%d, burn=%d, phantom=%d, 2nd dv=%.0f "
                                    "n2exec=%d)\n",
                                    ok ? "PASS" : "FAIL", dvu,
                                    (int)g_test_autoburn_x10,
                                    (int)g_test_autoburn_burn_seen,
                                    (int)g_test_autoburn_phantom,
                                    (double)(absh->dv_used -
                                             g_test_autoburn_dv0),
                                    (int)n2exec);
                            g_test_autoburn_done = true;
                            exit(ok ? 0 : 1);
                        }
                    }
                }
                if (g_test_autoburn_frame > 4000) {
                    fprintf(stderr,
                            "TEST-AUTOBURN FAIL (timeout, burn=%d x10=%d "
                            "phantom=%d phase=%d p4=%d)\n",
                            (int)g_test_autoburn_burn_seen,
                            (int)g_test_autoburn_x10,
                            (int)g_test_autoburn_phantom,
                            g_test_autoburn_phase, g_test_autoburn_p4_frames);
                    g_test_autoburn_done = true;
                    exit(1);
                }
            }
        }
        /* Plan-before-first-fire probe: insert a node through the panel,
         * inspect the resolved plan/prediction, then execute the burn and
         * inspect again - so the "planning is buggy until the first fire"
         * report can be pinned down. */
        if (g_test_plan && sandbox_ready) {
            g_test_plan_frame++;
            if (g_test_plan_frame == 2) {
                SDL_LockMutex(ui.mutex);
                ui.dv[0] = 100.0; ui.dv[1] = 0.0; ui.dv[2] = 0.0;
                ui.burn_offset = 3600.0;
                ui.version++;
                SDL_UnlockMutex(ui.mutex);
            } else if (g_test_plan_frame == 8) {
                /* Does the PREDICTED plan-trail actually apply the burn?  The
                 * fire line is coast + node: if the burn is missing, the plan
                 * trail coincides with the unperturbed coast after the node.
                 * Trails are compared at the SAME times (their point grids
                 * differ because the plan trail splits at the burn window). */
                FlightPlan *pp = plan_selected(&sys);
                int si = system_ship_index(&sys);
                if (pp && pp->n > 0 && pred && pred->perturbed &&
                    pred->unperturbed && si >= 0) {
                    double bt = pp->m[0].burn_time;
                    double dv_node = v3_len(pp->m[0].dv_tnb);
                    fprintf(stderr,
                            "TEST-PLAN predicted burn effect: node %.0f m/s, "
                            "plan-vs-coast divergence at ",
                            dv_node);
                    double maxdiv = 0.0;
                    static const double ts[] = {500.0, 1000.0, 2000.0, 5000.0};
                    for (size_t q = 0; q < sizeof(ts) / sizeof(ts[0]); q++) {
                        double tt = bt + ts[q];
                        vec3 plan_p, coast_p;
                        bool okp = trail_position_at(&pred->perturbed[si],
                                                     tt, &plan_p);
                        bool okc = trail_position_at(&pred->unperturbed[si],
                                                     tt, &coast_p);
                        double d = okp && okc
                                       ? v3_len(v3_sub(plan_p, coast_p)) / 1e3
                                       : -1.0;
                        if (d > maxdiv) maxdiv = d;
                        fprintf(stderr, "t+%.0f: %.0f km ", ts[q], d);
                    }
                    /* A coast-only (no-op burn) trail is IDENTICAL to the
                     * unperturbed line: pass requires a real, sizeable
                     * divergence (> 10 km at +1000 s for a 100 m/s burn). */
                    bool burn_applied = maxdiv > 10.0;
                    fprintf(stderr, "[%s]\n",
                            burn_applied ? "burn applied" : "NO BURN");
                    if (!burn_applied) g_test_burn_fail = true;
                } else {
                    fprintf(stderr, "TEST-PLAN predicted burn effect: n/a\n");
                }
            } else if (g_test_plan_frame == 10) {
                /* Simulate the first fire: warp past the node. */
                system_integrate(&sys, sys.sim_time, sys.sim_time + 7200.0,
                                 true, NULL, NULL);
                pred_dirty = true;
                frame_changed = true;
            } else if (g_test_plan_frame == 15) {
                /* Insert a second node (200 m/s, +7200 s). */
                SDL_LockMutex(ui.mutex);
                ui.dv[0] = 200.0; ui.dv[1] = 0.0; ui.dv[2] = 0.0;
                ui.burn_offset = 7200.0;
                ui.version++;
                SDL_UnlockMutex(ui.mutex);
            } else if (g_test_plan_frame == 19) {
                /* Simulate the stale-resolution race: the worker's cached
                 * resolved impulse still says 100 m/s while the node was
                 * edited to 200.  The live burn must re-resolve from dv_tnb. */
                FlightPlan *pp = plan_selected(&sys);
                if (pp && pp->n >= 2 && !pp->m[1].executed) {
                    vec3 d = v3_norm(pp->m[1].dv);
                    pp->m[1].dv = v3_scale(d, 100.0);   /* stale magnitude */
                    fprintf(stderr,
                            "TEST-PLAN stale dv planted: |dv|=%.0f vs |dv_tnb|=%.0f\n",
                            v3_len(pp->m[1].dv), v3_len(pp->m[1].dv_tnb));
                }
            } else if (g_test_plan_frame == 21) {
                /* Warp past the second node (the first already fired). */
                system_integrate(&sys, sys.sim_time, sys.sim_time + 7200.0,
                                 true, NULL, NULL);
                pred_dirty = true;
                frame_changed = true;
            } else if (g_test_plan_frame == 24) {
                /* A huge node (10,000,000 m/s): the plan must show its full
                 * effect even though no tank could deliver it. */
                SDL_LockMutex(ui.mutex);
                ui.dv[0] = 1.0e7; ui.dv[1] = 0.0; ui.dv[2] = 0.0;
                ui.burn_offset = 3600.0;
                ui.version++;
                SDL_UnlockMutex(ui.mutex);
            } else if (g_test_plan_frame == 27) {
                /* Wait out the worker's async recompute so the check sees the
                 * prediction that INCLUDES node 2 (a stale take() could have
                 * reverted the game buffer to the pre-insert plan). */
                pred_worker_flush(&pw);
                pred_worker_take(&pw, &sys);
                if (ui_enabled) pred = pred_worker_pred(&pw);
                FlightPlan *pp = plan_selected(&sys);
                int si = system_ship_index(&sys);
                if (pp && pp->n >= 3 && pred && pred->perturbed && si >= 0 &&
                    pred->plan_n >= 1) {
                    double bt3 = pp->m[2].burn_time;
                    double expect = v3_len(pp->m[2].dv_tnb);
                    /* The kick must show up as a huge trail speed right after
                     * the node (the escaped ship races away at ~the Δv). */
                    const Trail *pt = &pred->perturbed[si];
                    double v_after = -1.0, v_before = -1.0, t_last = -1.0;
                    for (int i = 0; i + 1 < pt->count; i++) {
                        double dt = pt->t[i + 1] - pt->t[i];
                        if (dt <= 1e-9) continue;
                        double mid = (pt->t[i] + pt->t[i + 1]) / 2.0;
                        vec3 v = v3_scale(v3_sub(pt->p[i + 1], pt->p[i]),
                                          1.0 / dt);
                        if (mid < bt3 - 1.0 && mid > bt3 - 200.0)
                            v_before = v3_len(v);
                        /* The segment that straddles the node is the kick
                         * itself (the impulse fires exactly at bt3). */
                        if (pt->t[i] <= bt3 && pt->t[i + 1] > bt3)
                            v_after = v3_len(v);
                    }
                    if (pt->count > 0) t_last = pt->t[pt->count - 1];
                    /* A 1e7 m/s plan must push the trail speed to ~1e7 m/s
                     * (before: ~30 km/s orbital speed). */
                    bool applied = v_after > 1.0e6;
                    fprintf(stderr,
                            "TEST-PLAN huge-dv node: planned %.0f m/s, trail "
                            "|v| %.0f -> %.0f m/s (trail to t=%.0f) [%s]\n",
                            expect, v_before, v_after, t_last,
                            applied ? "full effect" : "capped");
                    if (!applied) g_test_burn_fail = true;
                }
            } else if (g_test_plan_frame == 30) {
                FlightPlan *pp = plan_selected(&sys);
                fprintf(stderr, "TEST-PLAN post-second-fire: t=%.0f\n",
                        sys.sim_time);
                for (int k = 0; k < pp->n; k++) {
                    Manoeuvre *m = &pp->m[k];
                    fprintf(stderr,
                            "  node%d bt=%.0f dv_tnb=(%.0f,%.0f,%.0f) "
                            "dv=(%.0f,%.0f,%.0f) |dv|=%.0f anom=%d exec=%d\n",
                            k, m->burn_time, m->dv_tnb.x, m->dv_tnb.y,
                            m->dv_tnb.z, m->dv.x, m->dv.y, m->dv.z,
                            v3_len(m->dv), (int)m->anomalous, (int)m->executed);
                }
                {
                    SDL_LockMutex(ui.mutex);
                    int ff = ui.current_firing_frame;
                    fprintf(stderr,
                            "TEST-PLAN ui: view=%s fire=%s solid=%d\n",
                            ui.current_frame_name,
                            (ff >= 0 && ff < ui.n_firing_frames)
                                ? ui.firing_names[ff] : "?",
                            (int)ui.engine_solid);
                    SDL_UnlockMutex(ui.mutex);
                }
                /* Node 1 fired with the FULL 200 m/s (re-resolved from the
                 * stale 100), not the stale cached impulse. */
                bool ok = pp->n >= 2 && pp->m[1].executed &&
                          fabs(v3_len(pp->m[1].dv) - 200.0) < 1.0 &&
                          !g_test_burn_fail;
                fprintf(stderr, "TEST-PLAN %s (node1 |dv|=%.0f, exec=%d)\n",
                        ok ? "PASS" : "FAIL", v3_len(pp->m[1].dv),
                        (pp->n >= 2) ? (int)pp->m[1].executed : -1);
                g_test_finished = true;
                exit(ok ? 0 : 1);
            }
        }
        if (ui_enabled && ui_poll(&ui, &ui_version_seen, &ui_snap)) {
            frame_changed = true;
            ShipState *ash = system_active_ship(&sys);
            if (ash) {
                ash->throttle = ui_snap.throttle;
                ash->burn_direction = ui_snap.burn_direction;
            }

            /* Flight-plan node one-shots run FIRST so the editor apply below
             * targets the node the user picked (the UI re-anchors its editor
             * to the pushed values of the new focus in the same frame). */
            FlightPlan *pl = plan_selected(&sys);
            if (ui_snap.focus_node_request >= 0 && pl) {
                int first = plan_first_unexecuted(pl);
                if (first >= 0) {
                    int idx = first + ui_snap.focus_node_request;
                    if (idx >= pl->n) idx = pl->n - 1;
                    if (idx >= 0) pl->focus = idx;
                }
                pred_fire_dirty = true;
            }
            if (ui_snap.node_insert && pl) {
                double t = sys.sim_time + 3600.0;
                int cur = (pl->focus >= 0 && pl->focus < pl->n) ? pl->focus : -1;
                if (cur >= 0) t = pl->m[cur].burn_time + 3600.0;
                if (t < sys.sim_time) t = sys.sim_time;
                int fc = ash ? ash->firing_center : -1;
                int idx = plan_insert_manoeuvre(pl, cur + 1, t,
                                                v3(0, 0, 0), fc);
                if (idx >= 0) pl->focus = idx;
                pred_fire_dirty = true;
                if (ui_enabled)
                    ui_feedback(&ui, T("msg_node_inserted"), t - sys.sim_time);
            }
            if (ui_snap.node_delete && pl && pl->focus >= 0 &&
                pl->focus < pl->n) {
                plan_remove_manoeuvre(pl, pl->focus);
                if (pl->n == 0) pl->focus = -1;
                pred_fire_dirty = true;
                if (ui_enabled) ui_feedback(&ui, T("msg_node_deleted"));
            }

            /* The firing panel's T/N/B + time fields always edit the FOCUS
             * node (the node selector picks it).  There is no arm/fire toggle:
             * nodes in the list are the itinerary and execute on warp. */
            int focus = -1;
            if (pl) {
                /* Prefer an EDITABLE (unexecuted) node; once every node has
                 * fired, keep the panel's focus (the edits below then create
                 * a fresh node instead of being silently dropped). */
                focus = plan_first_unexecuted(pl);
                if (focus < 0 && pl->focus >= 0 && pl->focus < pl->n)
                    focus = pl->focus;
                if (focus < 0 && pl->n > 0) focus = pl->n - 1;
            }
            {
                /* Apply the panel's T/N/B + offset only when the USER's input
                 * actually changed (the UI pushes them on every edit); a
                 * node's absolute burn time must not drift with sim_time. */
                double last_off = gen_last_off;
                double last_dv0 = gen_last_dv[0], last_dv1 = gen_last_dv[1],
                       last_dv2 = gen_last_dv[2];
                vec3 ndv = v3(ui_snap.dv[0], ui_snap.dv[1], ui_snap.dv[2]);
                double noff = ui_snap.burn_offset;
                vec3 ldv = v3(last_dv0, last_dv1, last_dv2);
                bool edited = fabs(noff - last_off) > 1e-6 ||
                              v3_dist(ndv, ldv) > 1e-6;
                /* Warp-aware tolerance: the UI re-anchors from a focus_offset
                 * computed against the PREVIOUS frame's sim_time, so a pushed
                 * offset can lag the live node offset by up to one frame's sim
                 * advance (x10000 at 60 fps ~ 166 s).  A push that lands inside
                 * this window of the focused node's CURRENT offset is a panel
                 * re-anchor, never a user edit - it must neither create a
                 * phantom node with a fired node's Δv ("fire 2000, then a few
                 * seconds later fire 2000 again") nor re-base the node's
                 * absolute burn time (which made the node "warp" along with
                 * the ship). */
                double warp_rate = view.warp_rates[warp_idx];
                double off_tol = 0.05 + warp_rate * 0.3;
                /* A push within the same lag window of the LAST APPLIED values
                 * is a stale re-send (the panel re-pushes its statics every
                 * frame; one frame of sim advance drifts them by < off_tol).
                 * Treat it as no change and adopt it, so the tracker follows.
                 * Without this, a fresh focus node can be clobbered by the
                 * previous node's leftover panel values the instant it is
                 * inserted (the insert + apply run in the same frame). */
                if (edited && fabs(noff - last_off) < off_tol &&
                    v3_dist(ndv, ldv) < 1.0) {
                    gen_last_off = noff;
                    gen_last_dv[0] = ndv.x;
                    gen_last_dv[1] = ndv.y;
                    gen_last_dv[2] = ndv.z;
                    edited = false;
                }
                bool node_valid = pl && focus >= 0 && focus < pl->n;
                double node_off = node_valid
                                      ? pl->m[focus].burn_time - sys.sim_time
                                      : 0.0;
                bool near_node =
                    node_valid &&
                    fabs(noff - node_off) < off_tol &&
                    v3_dist(ndv, pl->m[focus].dv_tnb) < 1.0;
                if (near_node) {
                    /* Panel re-anchor to the focused node (executed or not):
                     * adopt the values into the edit tracker and do nothing
                     * else - no phantom node, no absolute-time re-base. */
                    gen_last_off = noff;
                    gen_last_dv[0] = ndv.x;
                    gen_last_dv[1] = ndv.y;
                    gen_last_dv[2] = ndv.z;
                    edited = false;
                }
                if (edited) {
                    if (node_valid && !pl->m[focus].executed) {
                        pl->m[focus].dv_tnb = ndv;
                        pl->m[focus].burn_time = sys.sim_time + noff;
                        pl->m[focus].firing_center =
                            ash ? ash->firing_center : -1;
                        pl->m[focus].anomalous = false;   /* edited: re-test */
                        pred_fire_dirty = true;
                    } else if (pl &&
                               (v3_len(ndv) > 1e-6 || fabs(noff) > 1e-3)) {
                        /* No editable (unexecuted) focus node - an empty list
                         * or every node already fired: the user's input
                         * creates the next node instead of being dropped. */
                        double t = sys.sim_time + noff;
                        if (t < sys.sim_time) t = sys.sim_time;
                        int idx = plan_insert_manoeuvre(pl, pl->n, t, ndv,
                                                        ash ? ash->firing_center : -1);
                        if (idx >= 0) {
                            focus = idx;
                            pl->focus = idx;
                        }
                        pred_fire_dirty = true;
                    }
                    gen_last_off = noff;
                    gen_last_dv[0] = ndv.x;
                    gen_last_dv[1] = ndv.y;
                    gen_last_dv[2] = ndv.z;
                }
            }
            /* Burn-plot frame change (one-shot); picking one also locks the
             * manual-burn steering frame so it stops following the parent. */
            if (ui_snap.firing_frame_request >= 0 &&
                ui_snap.firing_frame_request < n_firing) {
                int fc = firing_center_of[ui_snap.firing_frame_request];
                if (ash) ash->firing_center = fc;
                if (focus >= 0 && pl) pl->m[focus].firing_center = fc;
                firing_center_locked = true;
                pred_fire_dirty = true;
            }
            /* Optimizer start / cancel (one-shots).  The run itself happens on
             * a dedicated thread (optjob) so the game stays responsive; the
             * result is adopted below when it finishes. */
            if (ui_snap.opt_request && pl && !optjob.th &&
                focus >= 0 && focus < pl->n && !pl->m[focus].executed) {
                opt_job_start(&optjob, &sys, focus, ui_snap.opt_kind,
                              ui_snap.opt_target, ui_snap.opt_target_body);
                pred_fire_dirty = true;
                if (ui_enabled) ui_feedback(&ui, T("msg_opt_started"));
            }
            if (ui_snap.opt_cancel && optjob.th) optjob.cancel = true;
            /* Frame commands from the panels (one-shots).  Time warp is
             * keyboard-driven ('>' / '<' set the warp rate on the HUD). */
            /* Warp-rate keys forwarded from the UI thread: they were pressed
             * while a panel window had the keyboard focus, so the game never
             * saw the key event itself.  Same clamping as the direct keys. */
            if (ui_snap.warp_rate_delta != 0) {
                int nw = warp_idx + ui_snap.warp_rate_delta;
                if (nw < 0) nw = 0;
                if (nw > view.n_warp_rates - 1) nw = view.n_warp_rates - 1;
                if (nw != warp_idx) {
                    warp_idx = nw;
                    frame_changed = true;
                }
            }
            /* WARP panel "warp to" request (one-shot; the UI keeps the value
             * until the game clears it).  WARP_TO_NONE cancels the active
             * warp-to; a target engages one computed from the live orbit. */
            if (ui_snap.warp_to_request != prev_warp_to_request) {
                prev_warp_to_request = ui_snap.warp_to_request;
                if (ui_snap.warp_to_request == WARP_TO_NONE) {
                    if (warp_to_active >= 0) {
                        warp_to_active = WARP_TO_NONE;
                        warp_idx = 0;
                        frame_changed = true;
                        ui_feedback(&ui, T("msg_warp_cancelled"));
                    }
                } else if (ui_snap.warp_to_request >= WARP_TO_PE &&
                           ui_snap.warp_to_request <= WARP_TO_NODE) {
                    double tt;
                    if (warp_to_engage_time(&sys, ui_snap.warp_to_request,
                                            &tt)) {
                        warp_to_active = ui_snap.warp_to_request;
                        warp_to_time = tt;
                        frame_changed = true;
                    } else {
                        ui_feedback(&ui, T("msg_warp_na"));
                    }
                }
            }
            if (ui_snap.pred_exp_delta != 0) {
                int ne = pred_exp + ui_snap.pred_exp_delta;
                if (ne < UI_PRED_EXP_MIN) ne = UI_PRED_EXP_MIN;
                if (ne > UI_PRED_EXP_MAX) ne = UI_PRED_EXP_MAX;
                if (ne != pred_exp) {
                    pred_exp = ne;
                    pred_horizon = ldexp(1.0, pred_exp);
                    pred_dirty = true;
                }
            }
            if (ui_snap.body_pred_exp_delta != 0) {
                int ne = body_pred_exp + ui_snap.body_pred_exp_delta;
                if (ne < UI_PRED_EXP_MIN) ne = UI_PRED_EXP_MIN;
                if (ne > UI_PRED_EXP_MAX) ne = UI_PRED_EXP_MAX;
                if (ne != body_pred_exp) {
                    body_pred_exp = ne;
                    body_pred_horizon = ldexp(1.0, body_pred_exp);
                    pred_dirty = true;
                }
            }
            /* AUTO BURN (firing panel): arm the first unexecuted node of the
             * selected plan.  It warps to the node's burn START (the burn is
             * centered on the node time), aims the A.S.S. at the node, switches
             * to FIRE mode and lets the scheduled burn execute itself. */
            if (ui_snap.auto_burn_request && !prev_auto_burn_request) {
                prev_auto_burn_request = true;
                FlightPlan *pl = plan_selected(&sys);
                int k = pl ? plan_first_unexecuted(pl) : -1;
                ShipState *absh = system_active_ship(&sys);
                if (absh && k >= 0 && !pl->m[k].anomalous) {
                    /* The node's planned Δv is the T/N/B vector (dv, the
                     * resolved HCI impulse, is 0 until the prediction worker
                     * resolves it, so the burn duration must come from dv_tnb). */
                    double dv = v3_len(pl->m[k].dv_tnb);
                    double t_burn = system_burn_duration_centered(&sys, dv);
                    double bstart = pl->m[k].burn_time - t_burn / 2.0;
                    auto_burn_phase = 0;
                    auto_burn_armed = true;
                    auto_burn_dv = dv;
                    absh->burn_direction = BURN_DIR_NODE;   /* A.S.S. -> node */
                    absh->rcs_mode = false;                  /* FIRE mode */
                    /* A previous burn's result (1) lingers until the NEXT burn
                     * starts; if it is still set when the new burn reaches
                     * phase 1, the completion branch sees "burn_result==1 &&
                     * !burning" and cancels the new auto-burn instantly - the
                     * "auto-burn only works the first time" bug.  Clear it. */
                    absh->burn_result = 0;
                    set_throttle(&ui, &sys, 0.0);
                    auto_burn_start = bstart > sys.sim_time ? bstart
                                                            : sys.sim_time;
                    if (bstart > sys.sim_time) {
                        warp_to_active = WARP_TO_NODE;
                        warp_to_time = bstart;
                    } else {
                        /* The node is already imminent: start burning now. */
                        warp_to_active = WARP_TO_NONE;
                        warp_idx = t_burn >= 15.0 ? 2 : 1;   /* x10 or x1 */
                        auto_burn_phase = 1;
                    }
                    frame_changed = true;
                    ui_feedback(&ui, T("msg_auto_burn_arm"));
                } else {
                    ui_feedback(&ui, T("msg_auto_burn_na"));
                }
            } else if (!ui_snap.auto_burn_request) {
                prev_auto_burn_request = false;
            }
            if (fabs(ui_snap.fire_predict_seconds - fire_horizon) > 1e-9) {
                fire_horizon = ui_snap.fire_predict_seconds;
                pred_fire_dirty = true;
            }
            if (fabs(ui_snap.history_seconds - history_window) > 1e-9) {
                history_window = ui_snap.history_seconds;
                frame_changed = true;
            }
            if (ui_snap.show_orbit_labels != show_orbit_labels) {
                show_orbit_labels = ui_snap.show_orbit_labels;
                frame_changed = true;
            }
            if (ui_snap.frame_request >= 0 && ui_snap.frame_request < n_slots) {
                frame_slot = ui_snap.frame_request;
                frame = slots[frame_slot];
                if (cam.track_body < 0) cam_look(&cam, v3(0, 0, 0));
                frame_changed = true;
            }
            /* Orbit-analysis refresh (one-shot): compute the snapshot from the
             * LIVE state at the current sim time.  The UI never refreshes on
             * its own - the readouts stay frozen until this fires. */
            if (ui_snap.orbit_refresh) {
                int ob = ui_snap.orbit_body;
                int oc = ui_snap.orbit_center;
                if (ob < 0 || ob >= sys.count) ob = system_ship_index(&sys);
                if (ob < 0 || ob >= sys.count) ob = 0;
                if (oc < 0 || oc >= sys.count) oc = frame_center_body(&frame, &sys);
                UIOrbitResult res = {0};
                res.ready = true;
                res.at_time = sys.sim_time;
                if (ob >= 0 && ob < sys.count)
                    snprintf(res.body, sizeof(res.body), "%.39s",
                             sys.bodies[ob].def.name);
                if (oc >= 0 && oc < sys.count) {
                    snprintf(res.center, sizeof(res.center), "%.39s",
                             sys.bodies[oc].def.name);
                    res.center_radius = sys.bodies[oc].def.radius;
                }
                if (ob >= 0 && ob < sys.count && oc >= 0 && oc < sys.count &&
                    ob != oc) {
                    vec3 r = v3_sub(sys.bodies[ob].pos, sys.bodies[oc].pos);
                    vec3 v = v3_sub(sys.bodies[ob].vel, sys.bodies[oc].vel);
                    double mu = sys.G *
                        (sys.bodies[oc].def.mass + sys.bodies[ob].def.mass);
                    orbit_elements(r, v, mu, &res.el);
                }
                SDL_LockMutex(ui.mutex);
                ui.orbit = res;
                ui.orbit_refresh = false;
                ui.version++;
                SDL_UnlockMutex(ui.mutex);
                if (dbg)
                    fprintf(stderr,
                            "orbit: %s vs %s at t=%.0f: a=%.3e e=%.4f i=%.2f deg "
                            "Pe=%.0f km Ap=%.0f km T=%.0f s valid=%d\n",
                            res.body[0] ? res.body : "?", res.center[0] ? res.center : "?",
                            res.at_time, res.el.a, res.el.e,
                            res.el.inc * 180.0 / 3.14159265358979323846,
                            res.el.r_p / 1e3,
                            res.el.r_a > 0.0 ? res.el.r_a / 1e3 : -1.0,
                            res.el.period, res.el.valid);
            }
            ui_clear_commands(&ui);
            /* Refresh the snapshot so this frame's HUD shows our feedback. */
            ui_poll(&ui, &ui_version_seen, &ui_snap);
            /* Panel visibility lives in the UI thread (panel_want[]); the
             * show/hide/raise of the panel OS windows happens here on the
             * game thread (SDL2's X11 driver is not safe from two threads).
             * Wake the UI so it re-renders a freshly-shown panel promptly. */
            if (ui_sync_panel_windows(&ui)) ui_wake(&ui);
        }

        SDL_Event ev;
        while (test_poll_event(&ev)) {
            /* Route panel-window events to the UI thread.  The game thread
             * owns the SDL event queue, so the UI never polls SDL itself.
             * Closing a panel window is forwarded (the UI hides that panel);
             * closing the game window quits. */
            if (ui_enabled) {
                bool ui_ev = false;
                if (ev.type == SDL_WINDOWEVENT) {
                    ui_ev = ui_has_window(&ui, ev.window.windowID);
                } else if (ev.type == SDL_MOUSEMOTION) {
                    ui_ev = ui_has_window(&ui, ev.motion.windowID);
                } else if (ev.type == SDL_MOUSEWHEEL) {
                    ui_ev = ui_has_window(&ui, ev.wheel.windowID);
                } else if (ev.type == SDL_MOUSEBUTTONDOWN ||
                           ev.type == SDL_MOUSEBUTTONUP) {
                    ui_ev = ui_has_window(&ui, ev.button.windowID);
                } else if (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP ||
                           ev.type == SDL_TEXTINPUT) {
                    SDL_Window *fw = SDL_GetKeyboardFocus();
                    /* Only forward while the focused panel is actually
                     * VISIBLE (hidden panels after a Title Screen must not
                     * steal the game's keys).  In scripted tests the keys are
                     * always intended for the game. */
                    ui_ev = fw && !test_mode() &&
                            (SDL_GetWindowFlags(fw) & SDL_WINDOW_SHOWN) &&
                            ui_has_window(&ui, SDL_GetWindowID(fw));
                }
                if (ui_ev) { ui_forward_event(&ev); continue; }
            }
            if (ev.type == SDL_QUIT) {
                quit = true;
            } else if (ev.type == SDL_WINDOWEVENT &&
                       ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                /* A panel window's close was forwarded above; any close that
                 * reaches here is the game window and quits. */
                quit = true;
            } else if (ev.type == SDL_WINDOWEVENT &&
                       ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                /* The game window lost keyboard focus (a UI panel took it): a
                 * held RCS key-up will go to the panel, so clear the held axes
                 * rather than leave a thruster stuck on. */
                memset(rcs_held, 0, sizeof(rcs_held));
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode k = ev.key.keysym.sym;
                /* Pause-menu sub-dialogs own the keyboard: while the
                 * savepoint-name dialog is open, Backspace edits the name and
                 * Enter saves / Esc cancels; the picker's Esc returns to the
                 * pause menu.  Printable text arrives as SDL_TEXTINPUT (below),
                 * so nothing else is consumed here. */
                if (sp_save_open) {
                    if (k == SDLK_BACKSPACE && !ev.key.repeat) {
                        size_t l = strlen(sp_save_buf);
                        while (l > 0 &&
                               ((unsigned char)sp_save_buf[l - 1] & 0xC0) == 0x80)
                            l--;
                        if (l > 0) {
                            sp_save_buf[l - 1] = 0;
                            frame_changed = true;
                        }
                    } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) &&
                               !ev.key.repeat) {
                        char sp[128];
                        snprintf(sp, sizeof(sp), "%s",
                                 sp_save_buf[0] ? sp_save_buf : "savepoint");
                        char lp[320];
                        world_archive_path(lp, sizeof(lp), g_world_id);
                        plat_mkdir("saves");
                        if (write_save_file(&sys, &cam, frame_slot, n_firing,
                                            firing_center_of, pred_exp, body_pred_exp,
                                            history_window, fire_horizon,
                                            config_path, lp, live_history,
                                            &chstate, g_world_name, sp) &&
                            ui_enabled)
                            ui_feedback(&ui, T("msg_saved"));
                        sp_save_open = false;
                        SDL_StopTextInput();
                        frame_changed = true;
                    } else if (k == SDLK_ESCAPE) {
                        sp_save_open = false;
                        SDL_StopTextInput();
                        frame_changed = true;
                    }
                    continue;
                }
                if (sp_load_open) {
                    if (k == SDLK_ESCAPE) {
                        sp_load_open = false;
                        pause_menu = true;
                        frame_changed = true;
                    }
                    continue;
                }
                /* Track the RCS axes + the mode-toggle R from the key events
                 * (a held key stays lit across frames; KEYUP clears it). */
                if (hk_hit(&settings, HK_RCS_FWD, k)) rcs_held[0] = true;
                else if (hk_hit(&settings, HK_RCS_BACK, k)) rcs_held[1] = true;
                else if (hk_hit(&settings, HK_RCS_LEFT, k)) rcs_held[2] = true;
                else if (hk_hit(&settings, HK_RCS_RIGHT, k)) rcs_held[3] = true;
                else if (hk_hit(&settings, HK_RCS_UP, k)) rcs_held[4] = true;
                else if (hk_hit(&settings, HK_RCS_DOWN, k)) rcs_held[5] = true;
                else if (hk_hit(&settings, HK_MODE_TOGGLE, k)) rcs_held[6] = true;

                if (game_over) {
                    /* Dead: Esc = load the previous save; Q quits.  While a
                     * campaign level is active, Esc = Retry (back to the
                     * level setup screen). */
                    if (chstate.active) {
                        if (hk_hit(&settings, HK_MENU_BACK, k)) {
                            if (sandbox_ready)
                                sandbox_teardown(&pw, &sys, &live_history,
                                                 &optjob, &ui, &ui_started,
                                                 &frame_slot, &frame, slots,
                                                 &cam, &firing_center_locked,
                                                 &sandbox_ready, &just_launched,
                                                 &pred, &gen_last_off,
                                                 gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            game_over = false;
                            memset(&chstate, 0, sizeof(chstate));
                            mode = MODE_LEVEL_SETUP;
                            frame_changed = true;
                        }
                    } else if (hk_hit(&settings, HK_MENU_BACK, k)) {
                        death_reload_previous();
                    }
                    frame_changed = true;
                } else if (chstate.modal_open) {
                    /* A campaign message is up: Esc closes, arrows page. */
                    if (hk_hit(&settings, HK_MENU_BACK, k))
                        challenge_modal_close(&chstate, &campaign);
                    else if (hk_hit(&settings, HK_CHAL_PREV, k))
                        challenge_modal_prev(&chstate, &campaign);
                    else if (hk_hit(&settings, HK_CHAL_NEXT, k))
                        challenge_modal_next(&chstate, &campaign);
                    frame_changed = true;
                } else if (chstate.complete || chstate.failed) {
                    if (hk_hit(&settings, HK_MENU_BACK, k) && chstate.failed) {
                        /* Failed result: Esc = retry. */
                        if (sandbox_ready)
                            sandbox_teardown(&pw, &sys, &live_history, &optjob,
                                             &ui, &ui_started, &frame_slot,
                                             &frame, slots, &cam,
                                             &firing_center_locked,
                                             &sandbox_ready, &just_launched,
                                             &pred, &gen_last_off,
                                             gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                        memset(&chstate, 0, sizeof(chstate));
                        mode = MODE_LEVEL_SETUP;
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_WARP_UP, k)) {
                    /* '>' / Right ramps the animated warp rate up:
                     * 0 (frozen) -> x10 -> x100 -> ... -> cap. */
                    if (warp_idx + 1 < view.n_warp_rates) {
                        warp_idx++;
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_WARP_DOWN, k)) {
                    /* '<' / Left ramps it back down; at 0 the game freezes. */
                    if (warp_idx > 0) {
                        warp_idx--;
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_PANEL_MAIN, k) && !ev.key.repeat) {
                    /* Orbit-map M: toggle the main control panel. */
                    if (ui_enabled) ui_request_panel(&ui, 1);
                } else if (hk_hit(&settings, HK_PAUSE, k)) {
                    /* Esc: pause menu (resume / save / load / title). */
                    pause_menu = !pause_menu;
                    frame_changed = true;
                    TEARDOWN_TRACE("TEST: esc -> pause_menu=%d\n",
                                   (int)pause_menu);
                    if (ui_enabled && pause_menu)
                        ui_feedback(&ui, T("msg_paused"));
                } else if (hk_hit(&settings, HK_THROTTLE_MAX, k) && !ev.key.repeat) {
                    /* Z = full throttle, X = cut, Shift/Ctrl = +/-10%.
                     * All four are disabled in RCS mode (Shift/Ctrl become the
                     * up/down RCS thrusters). */
                    ShipState *kash = system_active_ship(&sys);
                    if (!(kash && kash->rcs_mode)) {
                        set_throttle(ui_enabled ? &ui : NULL, &sys, 1.0);
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_THROTTLE_CUT, k) && !ev.key.repeat) {
                    ShipState *kash = system_active_ship(&sys);
                    if (!(kash && kash->rcs_mode)) {
                        set_throttle(ui_enabled ? &ui : NULL, &sys, 0.0);
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_RCS_UP, k) && !ev.key.repeat) {
                    ShipState *kash = system_active_ship(&sys);
                    if (!(kash && kash->rcs_mode)) {
                        adjust_throttle(ui_enabled ? &ui : NULL, &sys, +0.05);
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_RCS_DOWN, k) && !ev.key.repeat) {
                    ShipState *kash = system_active_ship(&sys);
                    if (!(kash && kash->rcs_mode)) {
                        adjust_throttle(ui_enabled ? &ui : NULL, &sys, -0.05);
                        frame_changed = true;
                    }
                } else if (hk_hit(&settings, HK_QUICK_SAVE, k) && !ev.key.repeat) {
                    /* F5: quick save to the world's latest savepoint. */
                    char lp[320];
                    world_archive_path(lp, sizeof(lp), g_world_id);
                    if (plat_mkdir("saves") != 0) {
                        fprintf(stderr, "save: cannot create saves/\n");
                    } else if (write_save_file(&sys, &cam, frame_slot, n_firing,
                                               firing_center_of, pred_exp, body_pred_exp,
                                               history_window, fire_horizon,
                                               config_path, lp,
                                               live_history, &chstate,
                                               g_world_name, "latest")) {
                        if (ui_enabled) ui_feedback(&ui, T("msg_saved"));
                    }
                } else if (hk_hit(&settings, HK_QUICK_LOAD, k) && !ev.key.repeat) {
                    /* F9: save to the latest savepoint, then restart from it
                     * (a full, consistent re-init of kernel / frames / UI). */
                    char lp[320];
                    world_archive_path(lp, sizeof(lp), g_world_id);
                    bool ok = write_save_file(&sys, &cam, frame_slot, n_firing,
                                              firing_center_of, pred_exp, body_pred_exp,
                                              history_window, fire_horizon,
                                              config_path, lp,
                                              live_history, &chstate,
                                              g_world_name, "latest");
                    if (ok) {
                        if (ui_enabled) ui_feedback(&ui, T("msg_loaded"));
                        /* Flush before the process is replaced. */
                        SDL_Delay(200);
                        plat_restart(argv[0], lp);
                    }
                }
                frame_changed = true;
            } else if (ev.type == SDL_KEYUP) {
                /* Release an RCS axis (W/S/A/D/Shift/Ctrl) or the R toggle. */
                SDL_Keycode ku = ev.key.keysym.sym;
                if (hk_hit(&settings, HK_RCS_FWD, ku)) rcs_held[0] = false;
                else if (hk_hit(&settings, HK_RCS_BACK, ku)) rcs_held[1] = false;
                else if (hk_hit(&settings, HK_RCS_LEFT, ku)) rcs_held[2] = false;
                else if (hk_hit(&settings, HK_RCS_RIGHT, ku)) rcs_held[3] = false;
                else if (hk_hit(&settings, HK_RCS_UP, ku)) rcs_held[4] = false;
                else if (hk_hit(&settings, HK_RCS_DOWN, ku)) rcs_held[5] = false;
                else if (hk_hit(&settings, HK_MODE_TOGGLE, ku)) rcs_held[6] = false;
            } else if (ev.type == SDL_MOUSEWHEEL) {
                double zf = view.wheel_zoom_factor > 1.0 ? view.wheel_zoom_factor : 1.25;
                double f = ev.wheel.y > 0 ? 1.0 / zf : zf;
                cam_dolly(&cam, f);
                frame_changed = true;
            } else if (ev.type == SDL_MOUSEBUTTONDOWN) {
                int mx = ev.button.x, my = ev.button.y;
                if (chstate.modal_open) {
                    /* A campaign message owns all clicks: page nav + close. */
                    SDL_Rect panel, prev, next, close;
                    int title_y;
                    challenge_message_rects(winw, winh, &panel, &prev, &next,
                                            &close, &title_y);
                    if (in_rect(&prev, mx, my))
                        challenge_modal_prev(&chstate, &campaign);
                    else if (in_rect(&next, mx, my))
                        challenge_modal_next(&chstate, &campaign);
                    else if (in_rect(&close, mx, my))
                        challenge_modal_close(&chstate, &campaign);
                    frame_changed = true;
                } else if (chstate.complete || chstate.failed) {
                    /* Result / failed overlay clicks. */
                    int ri = challenge_result_item_hit(winw, winh, mx, my);
                    if (ri == 0 && chstate.complete &&
                        campaign_sel + 1 < campaign.n_levels) {
                        /* Next level */
                        if (sandbox_ready)
                            sandbox_teardown(&pw, &sys, &live_history,
                                             &optjob, &ui, &ui_started,
                                             &frame_slot, &frame, slots,
                                             &cam, &firing_center_locked,
                                             &sandbox_ready, &just_launched,
                                             &pred, &gen_last_off,
                                             gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                        memset(&chstate, 0, sizeof(chstate));
                        campaign_sel++;
                        for (int e = 0; e < 6; e++)
                            campaign_editable[e] =
                                campaign.levels[campaign_sel].el_value[e];
                        mode = MODE_LEVEL_SETUP;
                    } else if (ri == 1) {   /* Replay */
                        if (sandbox_ready)
                            sandbox_teardown(&pw, &sys, &live_history, &optjob,
                                             &ui, &ui_started, &frame_slot,
                                             &frame, slots, &cam,
                                             &firing_center_locked,
                                             &sandbox_ready, &just_launched,
                                             &pred, &gen_last_off,
                                             gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                        memset(&chstate, 0, sizeof(chstate));
                        mode = MODE_LEVEL_SETUP;
                    } else if (ri == 2) {   /* Main menu */
                        if (sandbox_ready)
                            sandbox_teardown(&pw, &sys, &live_history, &optjob,
                                             &ui, &ui_started, &frame_slot,
                                             &frame, slots, &cam,
                                             &firing_center_locked,
                                             &sandbox_ready, &just_launched,
                                             &pred, &gen_last_off,
                                             gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                        memset(&chstate, 0, sizeof(chstate));
                        mode = MODE_MENU;
                    }
                    frame_changed = true;
                } else if (game_over) {
                    /* The death overlay owns all clicks: load the previous
                     * save, or exit to the main menu.  While a campaign level
                     * is active it becomes Retry / Main menu instead. */
                    if (chstate.active) {
                        int fi = challenge_failed_item_hit(winw, winh, mx, my);
                        if (fi == 0) {       /* Retry */
                            if (sandbox_ready)
                                sandbox_teardown(&pw, &sys, &live_history,
                                                 &optjob, &ui, &ui_started,
                                                 &frame_slot, &frame, slots,
                                                 &cam, &firing_center_locked,
                                                 &sandbox_ready, &just_launched,
                                                 &pred, &gen_last_off,
                                                 gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            game_over = false;
                            memset(&chstate, 0, sizeof(chstate));
                            mode = MODE_LEVEL_SETUP;
                        } else if (fi == 1) { /* Main menu */
                            if (sandbox_ready)
                                sandbox_teardown(&pw, &sys, &live_history,
                                                 &optjob, &ui, &ui_started,
                                                 &frame_slot, &frame, slots,
                                                 &cam, &firing_center_locked,
                                                 &sandbox_ready, &just_launched,
                                                 &pred, &gen_last_off,
                                                 gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            game_over = false;
                            memset(&chstate, 0, sizeof(chstate));
                            mode = MODE_MENU;
                        }
                    } else {
                        int di = death_item_hit(winw, winh, mx, my);
                        if (di == 0) {
                            death_reload_previous();
                        } else if (di == 1) {
                            if (sandbox_ready)
                                sandbox_teardown(&pw, &sys, &live_history, &optjob,
                                                 &ui, &ui_started, &frame_slot,
                                                 &frame, slots, &cam,
                                                 &firing_center_locked,
                                                 &sandbox_ready, &just_launched,
                                                 &pred, &gen_last_off,
                                                 gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            if (g_ui_hung)
                                ui_enabled = false;   /* run panel-less */
                            game_over = false;
                            mode = MODE_MENU;
                        }
                    }
                    frame_changed = true;
                } else if (pause_menu) {
                    /* The pause menu owns all clicks while open. */
                    int pi = pause_item_hit(winw, winh, mx, my);
                    if (pi == 0) {           /* Resume */
                        pause_menu = false;
                        frame_changed = true;
                    } else if (pi == 1) {    /* Save: type a savepoint name */
                        pause_menu = false;
                        sp_save_open = true;
                        sp_save_buf[0] = 0;
                        SDL_StartTextInput();
                        frame_changed = true;
                    } else if (pi == 2) {    /* Load: pick a savepoint */
                        pause_menu = false;
                        sp_load_open = true;
                        sp_load_n = g_world_id[0]
                                       ? list_savepoints(g_world_id,
                                                         sp_load_list, 16)
                                       : 0;
                        frame_changed = true;
                    } else if (pi == 3) {    /* Revert to Mission Start */
                        pause_menu = false;
                        TEARDOWN_TRACE("TEST: revert click\n");
                        /* Restart the whole world: stop the worker, erase the
                         * session and rebuild a fresh one from the config (the
                         * previous savepoints in the world archive are NOT
                         * touched), then go to the launch screen so the initial
                         * orbit / centre body / mission-start date can be
                         * redesigned.  Same warm reset as the Title screen. */
                        if (sandbox_ready) {
                            sandbox_teardown(&pw, &sys, &live_history, &optjob,
                                             &ui, &ui_started, &frame_slot,
                                             &frame, slots, &cam,
                                             &firing_center_locked,
                                             &sandbox_ready, &just_launched,
                                             &pred, &gen_last_off,
                                             gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            if (g_ui_hung)
                                ui_enabled = false;
                        }
                        memset(&chstate, 0, sizeof(chstate));
                        /* Fresh launch-screen state (mission date = J2000). */
                        gen_center = 0;
                        gen_el[0] = 0.0; gen_el[1] = 0.0; gen_el[2] = 0.0;
                        gen_el[3] = 0.0; gen_el[4] = 0.0; gen_el[5] = 0.0;
                        gen_name[0] = 0;
                        gen_name_focus = false;
                        gen_date_y = 2000; gen_date_m = 1; gen_date_d = 1;
                        gen_el_focus = -1;
                        gen_date_focus = -1;
                        launch_back = MODE_WORLD;
                        mode = MODE_LAUNCH;
                        frame_changed = true;
                    } else if (pi == 4) {    /* Title screen */
                        pause_menu = false;
TEARDOWN_TRACE("TEST: title click\n");
                        /* Auto-maintain the "latest" savepoint: the world is
                         * preserved as it was when the player left it. */
                        if (g_world_id[0] && sandbox_ready) {
                            char lp[320];
                            world_archive_path(lp, sizeof(lp), g_world_id);
                            write_save_file(&sys, &cam, frame_slot, n_firing,
                                            firing_center_of, pred_exp, body_pred_exp,
                                            history_window, fire_horizon,
                                            config_path, lp,
                                            live_history, &chstate,
                                            g_world_name, "latest");
                        }
                        if (sandbox_ready) {
                            sandbox_teardown(&pw, &sys, &live_history, &optjob,
                                             &ui, &ui_started, &frame_slot,
                                             &frame, slots, &cam,
                                             &firing_center_locked,
                                             &sandbox_ready, &just_launched,
                                             &pred, &gen_last_off,
                                             gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            if (g_ui_hung)
                                ui_enabled = false;   /* run panel-less */
                            if (g_test_reentry) {
                                g_test_reentry_s2 = true;
                                g_test_reentry_frame = 0;
                            }
                        }
                        memset(&chstate, 0, sizeof(chstate));
                        mode = MODE_MENU;
                        frame_changed = true;
                    } else if (pi == 5) {    /* Quit */
                        quit = true;
                    }
                } else if (sp_save_open) {
                    /* Savepoint-name dialog: text box + Save / Cancel. */
                    SDL_Rect box, save, cancel;
                    sp_dialog_rects(winw, winh, &box, &save, &cancel);
                    if (in_rect(&save, mx, my)) {
                        char sp[128];
                        snprintf(sp, sizeof(sp), "%s",
                                 sp_save_buf[0] ? sp_save_buf : "savepoint");
                        char lp[320];
                        world_archive_path(lp, sizeof(lp), g_world_id);
                        plat_mkdir("saves");
                        if (write_save_file(&sys, &cam, frame_slot, n_firing,
                                            firing_center_of, pred_exp, body_pred_exp,
                                            history_window, fire_horizon,
                                            config_path, lp, live_history,
                                            &chstate, g_world_name, sp) &&
                            ui_enabled)
                            ui_feedback(&ui, T("msg_saved"));
                        sp_save_open = false;
                        SDL_StopTextInput();
                        frame_changed = true;
                    } else if (in_rect(&cancel, mx, my)) {
                        sp_save_open = false;
                        SDL_StopTextInput();
                        frame_changed = true;
                    }
                } else if (sp_load_open) {
                    /* Savepoint picker: click a slot to load it. */
                    int shown = sp_load_n < 8 ? sp_load_n : 8;
                    SDL_Rect panel, items[8];
                    sp_picker_rects(winw, winh, &panel, items, shown);
                    bool handled = false;
                    for (int i = 0; i < shown; i++) {
                        if (in_rect(&items[i], mx, my)) {
                            char lp[320];
                            world_archive_path(lp, sizeof(lp), g_world_id);
                            char pp[340];
                            snprintf(pp, sizeof(pp), "%s@%s", lp,
                                     sp_load_list[i]);
                            sp_load_open = false;
                            if (sandbox_ready)
                                sandbox_teardown(&pw, &sys, &live_history,
                                                 &optjob, &ui, &ui_started,
                                                 &frame_slot, &frame, slots,
                                                 &cam, &firing_center_locked,
                                                 &sandbox_ready, &just_launched,
                                                 &pred, &gen_last_off,
                                                 gen_last_dv, config_path, &view, &spk, interactive, &warp_idx,
                                                 rcs_held, &settings);
                            if (g_ui_hung)
                                ui_enabled = false;   /* run panel-less */
                            memset(&chstate, 0, sizeof(chstate));
                            SDL_Delay(200);
                            plat_restart(argv[0], pp);
                            handled = true;
                            break;
                        }
                    }
                    if (!handled) {
                        SDL_Rect back = {winw / 2 - 80,
                                         panel.y + panel.h + 16, 160, 40};
                        if (in_rect(&back, mx, my)) {
                            sp_load_open = false;
                            pause_menu = true;
                            frame_changed = true;
                        }
                    }
                } else if (ev.button.button == SDL_BUTTON_LEFT) {
                    /* A body click selects/follows. */
                    handle_body_select(&sys, &cam, &frame, mx, my, &selected);
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    /* Right-click on an Ap/Pe/AN/DN marker pins its detail
                     * tooltip so it stays visible (right-clicking it again
                     * unpins); right-click elsewhere orbits.  Marker hit
                     * areas come from the last rendered frame. */
                    SDL_Point pt = {mx, my};
                    int hit = -1;
                    for (int i = 0; i < rout.n_markers && hit < 0; i++)
                        if (SDL_PointInRect(&pt, &rout.marker_rects[i])) hit = i;
                    if (hit >= 0)
                        render_pin_marker(rout.marker_kinds[hit],
                                          rout.marker_idxs[hit]);
                    else
                        orbiting = true;
                }
                frame_changed = true;
            } else if (ev.type == SDL_MOUSEBUTTONUP) {
                if (ev.button.button == SDL_BUTTON_RIGHT) orbiting = false;
                frame_changed = true;
            } else if (ev.type == SDL_TEXTINPUT) {
                /* Savepoint-name dialog: typed text appends to the name. */
                if (sp_save_open) {
                    size_t l = strlen(sp_save_buf);
                    size_t add = strlen(ev.text.text);
                    if (l + add < sizeof(sp_save_buf) - 1) {
                        memcpy(sp_save_buf + l, ev.text.text, add + 1);
                        frame_changed = true;
                    }
                }
            } else if (ev.type == SDL_MOUSEMOTION) {
                mouse_x = ev.motion.x;
                mouse_y = ev.motion.y;
                if (orbiting) {
                    double sx = view.orbit_sensitivity;
                    /* invert flags make drag follow the mouse (grab-the-world). */
                    cam_orbit(&cam, (view.orbit_invert_x ? -sx : sx) * ev.motion.xrel,
                                    (view.orbit_invert_y ? sx : -sx) * ev.motion.yrel);
                    frame_changed = true;
                } else {
                    /* Hover redraws only when a marker is under the cursor or a
                     * tooltip is showing (so moving off a marker hides it). */
                    SDL_Point pt = {mouse_x, mouse_y};
                    bool is_near = rout.tooltip_visible;
                    for (int i = 0; i < rout.n_markers && !is_near; i++)
                        is_near = SDL_PointInRect(&pt, &rout.marker_rects[i]);
                    if (is_near) frame_changed = true;
                }
            } else if (ev.type == SDL_WINDOWEVENT) {
                /* Panel windows are separate SDL windows: their size/state
                 * changes must not touch the game camera or force a repaint
                 * of the game window. */
                if (ev.window.windowID == SDL_GetWindowID(win)) {
                    if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                        cam.winw = ev.window.data1;
                        cam.winh = ev.window.data2;
                    }
                    frame_changed = true; /* also repaint on expose */
                }
            }
            if (g_test_active || g_test_drag || g_test_fire ||
                g_test_reentry || g_test_plan)
                break;   /* one scripted event per frame */
        }
        /* A Title Screen / Load World click inside the event loop changed the
         * mode mid-frame: the teardown already stopped the worker, freed the
         * trails and stripped the ships, so DO NOT run this frame's sim /
         * prediction / render against the torn-down state. */
        if (mode != MODE_SANDBOX) {
            TEARDOWN_TRACE("TEST: post-teardown frame skipped (mode=%d)\n",
                           (int)mode);
            continue;
        }

        /* Manual throttle -> engine: KSP-style continuous burning whenever
         * the throttle is open and the ship has fuel.  A scheduled burn
         * preempts it when its node is reached (system_integrate overrides
         * the burn state); cutting the throttle stops the burn and rebases
         * the prediction.  Everything is relative to the ACTIVE ship. */
        ShipState *ash = system_active_ship(&sys);
        /* Fine-tune RCS input: in RCS mode W/A/S/D + Shift/Ctrl are six
         * translation axes in the ship's body frame.  Read the RAW keyboard
         * state so several axes fire at once; opposite keys (A+D, W+S,
         * Shift+Ctrl) cancel the NET command to 0 but keep both direction
         * lights lit.  Active at warp 0 (frozen) and 1x; at higher warp the
         * sim is stepping too fast for fine-tune thrusters, so they are
         * cleared.  rcs_active means "a thruster is lit RIGHT NOW": it forces
         * the sim to advance at 1x real time so the thrust actually does
         * something (the orbit map is otherwise frozen at warp 0). */
        bool rcs_active = false;
        static bool rcs_r_prev = false;   /* R-key edge state (mode toggle) */
        if (ash && !game_over && !pause_menu && !sp_save_open && !sp_load_open &&
            !chstate.modal_open &&
            !chstate.complete && !chstate.failed) {
            /* RCS input: the event-tracked held keys OR'd with SDL's global
             * keyboard state, so the thrusters work even when a UI panel
             * window happens to hold keyboard focus (SDL_GetKeyboardState
             * reflects the physical keys regardless of which app window is
             * focused). */
            const Uint8 *ks = SDL_GetKeyboardState(NULL);
            bool w  = rcs_held[0] || hk_held(&settings, HK_RCS_FWD, ks);
            bool s  = rcs_held[1] || hk_held(&settings, HK_RCS_BACK, ks);
            bool ak = rcs_held[2] || hk_held(&settings, HK_RCS_LEFT, ks);
            bool d  = rcs_held[3] || hk_held(&settings, HK_RCS_RIGHT, ks);
            bool up = rcs_held[4] || hk_held(&settings, HK_RCS_UP, ks);
            bool dn = rcs_held[5] || hk_held(&settings, HK_RCS_DOWN, ks);
            /* R toggles FIRE / RCS mode.  Edge-detected here (not in the
             * KEYDOWN handler) so it works whether the game window or a UI
             * panel has focus. */
            bool r_pressed = rcs_held[6] || hk_held(&settings, HK_MODE_TOGGLE, ks);
            if (r_pressed && !rcs_r_prev) {
                ash->rcs_mode = !ash->rcs_mode;
                if (ash->rcs_mode)
                    set_throttle(ui_enabled ? &ui : NULL, &sys, 0.0);
                pred_dirty = true;
                frame_changed = true;
                if (ui_enabled)
                    ui_feedback(&ui, ash->rcs_mode ? T("msg_rcs_mode")
                                                   : T("msg_fire_mode"));
            }
            rcs_r_prev = r_pressed;
            if (ash->rcs_mode && warp_idx <= 1 && !ash->burning) {
                ash->rcs_key[0] = w;    /* +fwd   (W) */
                ash->rcs_key[1] = s;    /* -fwd   (S) */
                ash->rcs_key[2] = ak;   /* -right (A) */
                ash->rcs_key[3] = d;    /* +right (D) */
                ash->rcs_key[4] = up;   /* +up    (Shift) */
                ash->rcs_key[5] = dn;   /* -up    (Ctrl) */
                ash->rcs_cmd = v3((w ? 1.0 : 0.0) - (s ? 1.0 : 0.0),
                                  (d ? 1.0 : 0.0) - (ak ? 1.0 : 0.0),
                                  (up ? 1.0 : 0.0) - (dn ? 1.0 : 0.0));
            } else {
                for (int k = 0; k < 6; k++) ash->rcs_key[k] = false;
                ash->rcs_cmd = v3(0, 0, 0);
            }
            rcs_active = ash->rcs_key[0] || ash->rcs_key[1] || ash->rcs_key[2] ||
                         ash->rcs_key[3] || ash->rcs_key[4] || ash->rcs_key[5];
            if (rcs_active) {
                frame_changed = true;   /* animate the RCS lights */
                pred_dirty = true;      /* the orbit is changing live: rebase */
            }
        }
        /* Hold-to-repeat throttle trim (FIRE mode only): SDL key repeat is
         * not enabled, so a held Shift/Ctrl only adjusted the throttle once
         * ("holding Shift can only change 5%").  Poll the raw key state while
         * the game window has keyboard focus (so typing Shift in a panel text
         * field never trims the throttle) and re-apply ±5% every 80 ms while
         * the key is held.  The KEYDOWN edge still applies the first 5%. */
        {
            static Uint64 thr_tick = 0;
            static double thr_acc = 0.0;
            static bool thr_sh_prev = false, thr_ct_prev = false;
            Uint64 thr_now = SDL_GetPerformanceCounter();
            double thr_dt = thr_tick == 0
                                ? 0.0
                                : (double)(thr_now - thr_tick) /
                                      (double)SDL_GetPerformanceFrequency();
            thr_tick = thr_now;
            if (thr_dt < 0.0) thr_dt = 0.0;
            if (thr_dt > 0.1) thr_dt = 0.1;
            ShipState *tsh = system_active_ship(&sys);
            if (tsh && !game_over && !pause_menu && !sp_save_open &&
                !sp_load_open && !chstate.modal_open &&
            !chstate.complete && !chstate.failed && !tsh->rcs_mode &&
                SDL_GetKeyboardFocus() == win) {
                const Uint8 *tks = SDL_GetKeyboardState(NULL);
                bool t_sh = hk_held(&settings, HK_RCS_UP, tks);
                bool t_ct = hk_held(&settings, HK_RCS_DOWN, tks);
                if (t_sh || t_ct) {
                    double d = t_sh ? +0.05 : -0.05;
                    bool was_held = t_sh ? thr_sh_prev : thr_ct_prev;
                    if (!was_held) thr_acc = 0.0;   /* fresh press: the
                                                       KEYDOWN edge did 5% */
                    thr_acc += thr_dt;
                    while (thr_acc >= 0.08) {
                        adjust_throttle(ui_enabled ? &ui : NULL, &sys, d);
                        frame_changed = true;
                        thr_acc -= 0.08;
                    }
                } else {
                    thr_acc = 0.0;
                }
                thr_sh_prev = t_sh;
                thr_ct_prev = t_ct;
            } else {
                thr_acc = 0.0;
                thr_sh_prev = thr_ct_prev = false;
            }
        }

        if (ash && !game_over && !ash->rcs_mode && !auto_burn_armed &&
            ash->throttle > 0.0 && !ash->burning) {
            system_start_manual_burn(&sys);
        } else if (ash && ash->burning && ash->burn_kind == 2 &&
                   ash->throttle <= 0.0) {
            system_stop_manual_burn(&sys);
            pred_dirty = true;
        }
        /* While a MANUAL burn is active, the orbit the ship is on changes
         * every frame (the burn is reshaping it): ask the worker to
         * re-prognosticate from the live state each frame, so the predicted
         * Ap/Pe line rises smoothly with the burn (the game adopts the
         * newest finished line as fast as the physics allows - KSP-Principia's
         * plotter model).  A scheduled burn keeps its precomputed fire trail. */
        if (ash && !game_over && ash->burning && ash->burn_kind == 2)
            pred_dirty = true;

        /* Physical attitude: the probe-core reaction wheel steers the nose
         * toward the SAS target (finite rate), and a resting ship lifts off
         * when the engine's outward thrust exceeds its weight.  Runs every
         * frame with its own real-time clock (even while the sim is frozen,
         * so the rocket can aim on the pad). */
        {
            static Uint64 att_tick = 0;
            Uint64 now_att = SDL_GetPerformanceCounter();
            double att_dt = att_tick == 0
                                ? 0.0
                                : (double)(now_att - att_tick) /
                                      (double)SDL_GetPerformanceFrequency();
            att_tick = now_att;
            if (att_dt < 0.0) att_dt = 0.0;
            if (att_dt > 0.1) att_dt = 0.1;
            /* Snapshot the attitude so a wheel-induced rotation forces a
             * repaint even when the sim is frozen. */
            vec3 att_before = (ShipState){0}.att_fwd;
            int att_ship = -1;
            {
                const ShipState *ash = system_active_ship_c(&sys);
                if (ash) {
                    att_ship = ash->body;
                    att_before = ash->att_fwd;
                }
            }
            system_update_attitude(&sys, att_dt);
            bool att_moved = false;
            {
                const ShipState *ash = system_active_ship_c(&sys);
                if (ash && ash->body == att_ship &&
                    v3_len(v3_sub(ash->att_fwd, att_before)) > 1e-9)
                    att_moved = true;
            }
            if (att_moved) frame_changed = true;
        }

        /* Unless the user locked a burn-plot frame, keep it on the ship's
         * current parent (LEO -> Earth, escape -> Sun), so the manual-burn
         * directions always make sense relative to what the ship orbits. */
        if (!firing_center_locked && ash) {
            int si = system_ship_index(&sys);
            int p = si >= 0 ? frame_find_parent(&sys, si) : -1;
            if (p >= 0 && p != ash->firing_center) {
                ash->firing_center = p;
                if (ash->burning) pred_dirty = true;   /* steering changed */
            }
        }

        /* Animated time warp (KSP-style): at a non-zero rate the sim advances
         * continuously.  Each frame integrates only the slice rate * real_dt,
         * so the cost is well under a millisecond at every notch.  The
         * prediction trails stay approximately valid during the animation
         * (they are the trajectory of a nearby state), so the worker is only
         * asked for a fresh one about once a second of realtime - or
         * immediately when a burn fires mid-warp. */
        Uint64 now = SDL_GetPerformanceCounter();
        double real_dt = (double)(now - warp_tick) /
                         (double)SDL_GetPerformanceFrequency();
        warp_tick = now;
        if (real_dt < 0.0) real_dt = 0.0;
        if (real_dt > 0.1) real_dt = 0.1;   /* bound a stall between frames */

        double warp_rate = view.warp_rates[warp_idx];
        if (pause_menu || sp_save_open || sp_load_open || game_over ||
            chstate.modal_open ||
            chstate.complete || chstate.failed) warp_rate = 0.0;
        /* WARP panel "warp to": the smart rate uses ONLY the powers of ten
         * (x10, x100, ...) ladder - the smallest notch that covers the
         * remaining sim time in ~1.5 real seconds - so the displayed rate is
         * always a clean 10^n and never flickers between values.  The notch
         * is held while it does not overshoot and stepped down a notch when
         * it would; the final step is clamped to end exactly on the target.
         * Capped at x1 000 000 so a very distant apsis cannot blow past it. */
        double t_end_override = 0.0;   /* 0 = none; else land exactly here */
        if (warp_to_active >= 0) {
            double remaining = warp_to_time - sys.sim_time;
            if (remaining <= 0.0) {
                warp_to_active = WARP_TO_NONE;
                warp_idx = 0;
                if (ui_enabled) ui_feedback(&ui, T("msg_warp_arrived"));
                warp_rate = 0.0;
            } else {
                double q = 1.0;
                while (q * 1.5 < remaining && q < 1000000.0) q *= 10.0;
                while (q > 1.0 && q * real_dt >= remaining) q /= 10.0;
                warp_rate = q;
                if (q * real_dt >= remaining)   /* land exactly, no overshoot */
                    t_end_override = warp_to_time;
            }
        }
        /* AUTO BURN progression (firing-panel button): after the warp-to lands
         * on the node's burn start, raise the warp to x10 (long burn) or x1
         * (short burn) so the scheduled burn unfolds; when it finishes, shut
         * down and clear the state. */
        if (auto_burn_armed && ash && !game_over && !pause_menu &&
            !sp_save_open && !sp_load_open &&
            !chstate.modal_open && !chstate.complete && !chstate.failed) {
            if (auto_burn_phase == 0) {
                /* Warping to the node: the moment we reach the burn start
                 * (warp-to cancelled itself / arrived), start burning. */
                if (sys.sim_time >= auto_burn_start - 1e-6) {
                    auto_burn_phase = 1;
                    /* Same stale-result reset as on arming (belt and
                     * braces): a lingering burn_result==1 from an earlier
                     * burn must not look like "this burn already finished". */
                    ash->burn_result = 0;
                    double t_burn = system_burn_duration_centered(&sys,
                                                                  auto_burn_dv);
                    warp_idx = t_burn >= 15.0 ? 2 : 1;   /* x10 or x1 */
                    frame_changed = true;
                }
            } else if (auto_burn_phase == 1) {
                if (ash->burning && ash->burn_kind == 1) {
                    /* The node burn is running: hold it at x10 (long burn) or
                     * x1 (short burn), never above the burn-max notch.  Also
                     * open the throttle so the HUD shows the burn (the
                     * scheduled burn's thrust does not actually read the
                     * throttle; this is purely the display). */
                    set_throttle(ui_enabled ? &ui : NULL, &sys, 1.0);
                    double t_burn = ash->burn_duration;
                    int want = t_burn >= 15.0 ? 2 : 1;
                    if (warp_idx < want) warp_idx = want;
                    if (warp_idx > 2) warp_idx = 2;
                } else if (ash->burn_result == 1 && !ash->burning) {
                    auto_burn_armed = false;
                    auto_burn_phase = -1;
                    set_throttle(ui_enabled ? &ui : NULL, &sys, 0.0);
                    if (ui_enabled) ui_feedback(&ui, T("msg_auto_burn_done"));
                    /* "Shut down": cut the engine AND stop the warp, so the
                     * x10 burn notch never carries on drifting past the node
                     * (which is what let a phantom duplicate node fire a
                     * second time). */
                    warp_idx = 0;
                    pred_dirty = true;
                    frame_changed = true;
                }
            }
        }
        if (!game_over && !pause_menu && !sp_save_open && !sp_load_open &&
            !chstate.modal_open &&
            !chstate.complete && !chstate.failed &&
            (warp_rate > 0.0 || (ash && ash->burning) || rcs_active)) {
            /* Finite-burn warp policy: a burn always advances at >= 1x real
             * time so it is visible, and never faster than burn_warp_max.
             * RCS thrusters get the same guarantee: at warp 0 (frozen) a lit
             * RCS axis forces a 1x real-time advance so the fine-tune thrust
             * actually changes the orbit, and the moment you release the keys
             * it freezes again.  When a scheduled (centered) burn is imminent
             * the frame's rate is trimmed to land exactly on its start, so the
             * node burn unfolds from the beginning instead of completing
             * inside one high-warp frame. */
            if (ash && (ash->burning || rcs_active)) {
                if (warp_rate < 1.0) warp_rate = 1.0;
                if (warp_rate > view.burn_warp_max)
                    warp_rate = view.burn_warp_max;
                /* Clamp the warp INDEX to the burn-max notch while a burn is
                 * active too: pressing '>' repeatedly mid-burn must not inflate
                 * warp_idx past what the burn policy allows, otherwise the
                 * moment the burn ends the sim leaps to those high notches
                 * (the ship "locks to x10, then instantly flies away"). */
                int bmax = 0;
                for (int i = 0; i < view.n_warp_rates; i++)
                    if (view.warp_rates[i] <= view.burn_warp_max + 1e-9)
                        bmax = i;
                if (warp_idx > bmax) {
                    warp_idx = bmax;
                    frame_changed = true;
                }
            } else {
                const FlightPlan *pl = plan_selected_c(&sys);
                int k = plan_first_unexecuted(pl);
                if (k >= 0 && !pl->m[k].anomalous && !(ash && ash->burning)) {
                    double dv = v3_len(pl->m[k].dv);
                    double thrust, isp, dry;
                    if (system_ship_engine(&sys, &thrust, &isp, &dry, NULL, NULL) &&
                        dv > 1e-6) {
                        double t_burn = system_burn_duration_centered(&sys, dv);
                        double bstart = pl->m[k].burn_time - t_burn / 2.0;
                        if (sys.sim_time < bstart &&
                            sys.sim_time + warp_rate * real_dt >= bstart)
                            warp_rate = (bstart - sys.sim_time) / real_dt;
                    }
                }
            }
            int had_nodes = plan_count_unexecuted(plan_selected_c(&sys));
            double t_end = sys.sim_time + warp_rate * real_dt;
            if (t_end_override > 0.0 && t_end > t_end_override)
                t_end = t_end_override;   /* land exactly on the warp target */
            system_integrate(&sys, sys.sim_time, t_end, true, live_history, NULL);
            /* Death check: a vessel that crashed into a body's surface or
             * overheated in an atmosphere halts the integration exactly at the
             * event.  Freeze the sim and bring up the death overlay. */
            if (!game_over) {
                ShipState *dsh = system_active_ship(&sys);
                if (dsh && system_ship_dead(&sys, dsh)) {
                    game_over = true;
                    game_over_crashed = dsh->crashed;
                    game_over_body = -1;
                    if (game_over_crashed) {
                        /* Nearest body at the impact position. */
                        int si = system_ship_index(&sys);
                        if (si >= 0) {
                            double bd = 1e300;
                            for (int j = 0; j < sys.count; j++) {
                                if (j == si || sys.bodies[j].def.type == BODY_SHIP)
                                    continue;
                                double d = v3_dist(sys.bodies[si].pos,
                                                   sys.bodies[j].pos);
                                if (d < bd) { bd = d; game_over_body = j; }
                            }
                        }
                    }
                    warp_idx = 0;
                    warp_to_active = WARP_TO_NONE;
                    set_throttle(ui_enabled ? &ui : NULL, &sys, 0.0);
                    frame_changed = true;
                    if (ui_enabled)
                        ui_feedback(&ui, game_over_crashed ? T("msg_crashed")
                                                           : T("msg_overheated"));
                }
            }
            /* Challenge triggers (campaign): evaluated against the live state
             * after every integration.  A message opens the modal overlay;
             * complete/failed freeze the sim and show the result overlay. */
            if (chstate.active && !game_over) {
                challenge_check(&chstate, &campaign, &sys);
                if (chstate.complete && campaign_sel >= 0 &&
                    campaign_sel < campaign.n_levels) {
                    if (chstate.stars > campaign_progress[campaign_sel]) {
                        campaign_progress[campaign_sel] = chstate.stars;
                        plat_mkdir("saves");
                        challenge_progress_save("saves/progress.json",
                                                &campaign,
                                                campaign_progress,
                                                CH_MAX_LEVELS);
                    }
                }
                if (chstate.modal_open || chstate.complete || chstate.failed) {
                    warp_idx = 0;
                    set_throttle(ui_enabled ? &ui : NULL, &sys, 0.0);
                    frame_changed = true;
                }
            }
            /* An instant impulse fired mid-warp (no-engine ship): the orbit
             * changed discontinuously, so rebase.  Engine ships execute their
             * finite burn at its START (start_scheduled_burn); the precomputed
             * fire trail stays valid through the burn, and the burn-result
             * feedback below rebases at its END. */
            ShipState *ash2 = system_active_ship(&sys);
            if (had_nodes > 0 &&
                plan_count_unexecuted(plan_selected_c(&sys)) == 0 &&
                !(ash2 && ash2->burning) && ash2 && ash2->burn_result == 0)
                pred_dirty = true;
            /* Burn completion feedback (one-shot per result).  A new burn
             * resets the seen-result so the NEXT burn's completion also
             * reports (a stale prev_burn_result=1 swallowed all feedback
             * after the first burn). */
            if (ash2 && ash2->burning) prev_burn_result = 0;
            if (ash2 && ash2->burn_result != prev_burn_result &&
                ash2->burn_result != 0) {
                prev_burn_result = ash2->burn_result;
                pred_dirty = true;
                if (ui_enabled)
                    ui_feedback(&ui, T("msg_burn_complete"));
            }
            /* The live-history trail is kept in full (unbounded): it is the
             * ship's complete flight history, saved with the world.  The
             * renderer windows it to history_window on its own. */
            /* Long-horizon prediction cache: the display window slides inside
             * a cache that extends cache_mult x further ahead.  Recompute in
             * the background with enough REAL-TIME lead that the window never
             * catches the cache end: the trigger fires when the window's
             * remaining life (cache_end - window_end, divided by the warp
             * rate) is less than ~3x the measured cache-compute time, so the
             * worker always has time to finish before the current line would
             * truncate - the line simply refreshes when the new cache lands. */
            if (ui_enabled && pred && pred->unperturbed) {
                double cstart = pred->t_start;
                /* The cache covers the ship trail (t_end) AND the longer body
                 * trails (body_t_end); the window end is the longer display
                 * horizon, so either exhausting its cache forces a refresh. */
                double cend = pred->t_end > pred->body_t_end
                                  ? pred->t_end : pred->body_t_end;
                double wend = sys.sim_time +
                              (body_pred_horizon > pred_horizon
                                   ? body_pred_horizon : pred_horizon);
                if (cend > cstart + 1.0) {
                    double remaining = cend - wend;   /* sim seconds */
                    double real_left = warp_rate > 1e-9
                                           ? remaining / warp_rate : 1e18;
                    if (real_left < 3.0 * cache_compute_s + 0.5 ||
                        remaining < 0.0)
                        pred_dirty = true;
                } else {
                    pred_dirty = true;   /* cache shorter than the window */
                }
            }
            frame_changed = true;                /* animate every frame */
        }

        /* Adopt any finished background prediction (never blocks); the
         * render below uses the newest completed one.  Also measures the
         * cache-delivery cadence to drive the prefetch lead (the time
         * between consecutive adoptions is the recompute cost when the
         * worker is busy, and longer otherwise - either way a safe lead). */
        if (ui_enabled) {
            if (pred_worker_take(&pw, &sys)) {
                frame_changed = true;
                if (last_take_tick) {
                    double dt = (double)(SDL_GetPerformanceCounter() -
                                         last_take_tick) /
                                (double)SDL_GetPerformanceFrequency();
                    if (dt > 0.01 && dt < 60.0)
                        cache_compute_s = 0.7 * cache_compute_s + 0.3 * dt;
                }
                last_take_tick = SDL_GetPerformanceCounter();
            }
        }

        if (pred_dirty || pred_fire_dirty) {
            if (ui_enabled) {
                if (pred_dirty) {
                    /* Ship state or cache length changed: full long-cache
                     * recompute in the background.  While a manual burn is
                     * running the recompute re-anchors every frame, so the
                     * display horizon is enough (the long cache_mult prefix
                     * would only be thrown away a frame later).  The body
                     * cache gets the same cache_mult slack (it only costs
                     * ephemeris samples). */
                    double req_h =
                        (ash && ash->burning) ? pred_horizon
                                              : prediction_cache_horizon(&view, pred_horizon);
                    double body_req_h =
                        (ash && ash->burning) ? body_pred_horizon
                                              : prediction_cache_horizon(&view, body_pred_horizon);
                    pred_worker_request(&pw, &sys, req_h, body_req_h,
                                        fire_horizon);
                    if (bench) g_bench_req++;
                } else {
                    /* Maneuver-only change (arm / Δv / burn time / burn-plot
                     * frame / fire horizon): the unperturbed cache is
                     * unaffected, so recompute just the fire trail instantly
                     * on the game buffer for immediate feedback, and ask the
                     * worker for a fast display-horizon refresh so the next
                     * take() stays consistent. */
                    Prediction *pg = pred_worker_pred(&pw);
                    if (pg && pg->unperturbed)
                        prediction_recompute_fire(&sys, pg, fire_horizon, NULL);
                    pred_worker_request(&pw, &sys, pred_horizon,
                                        body_pred_horizon, fire_horizon);
                    if (bench) g_bench_req++;
                }
            } else if (pred) {
                if (pred_dirty)
                    prediction_compute(&sys,
                                       prediction_cache_horizon(&view, pred_horizon),
                                       prediction_cache_horizon(&view, body_pred_horizon),
                                       fire_horizon, pred, NULL);
                else if (pred->unperturbed)
                    prediction_recompute_fire(&sys, pred, fire_horizon, NULL);
            }
            pred_dirty = false;
            pred_fire_dirty = false;
            frame_changed = true;
        }

        if (bench) frame_changed = true; /* measure render cost */
        if (pause_menu || sp_save_open || sp_load_open || game_over ||
            chstate.modal_open ||
            chstate.complete || chstate.failed) frame_changed = true;

        if (frame_changed) {
            if (cam.track_body >= 0 && cam.track_body < sys.count) {
                vec3 fp = apply_live(&frame, &sys, sys.bodies[cam.track_body].pos);
                cam.fx = fp.x;
                cam.fy = fp.y;
                cam.fz = fp.z;
            }

            SDL_GetWindowSize(win, &winw, &winh);
            if (ui_enabled) {
                double ship_v = 0.0;
                int si = system_ship_index(&sys);
                if (si >= 0) ship_v = v3_len(sys.bodies[si].vel);
                int cur_ff = -1;
                for (int i = 0; i < n_firing && cur_ff < 0; i++)
                    if (ash && firing_center_of[i] == ash->firing_center)
                        cur_ff = i;
                double fuel, dry, thrust, isp, burn_dur, dv_used, twr;
                int burn_state;
                bool eng_solid = false;
                engine_telemetry(&sys, &fuel, &dry, &thrust, &isp, &burn_dur,
                                 &dv_used, &twr, &burn_state, &eng_solid);
                char view_frame_name[40] = "";
                if (frame_slot >= 0 && frame_slot < n_slots)
                    frame_name(&slots[frame_slot], &sys, view_frame_name,
                               sizeof(view_frame_name));
                ui_update_telemetry(&ui, sys.sim_time, ship_v, frame_slot, cur_ff,
                                    view_frame_name, pred_exp, body_pred_exp,
                                    fuel, dry, thrust,
                                    isp, burn_dur, dv_used, twr, burn_state,
                                    eng_solid,
                                    ash ? ash->skin_temp : 0.0,
                                    ash ? system_ship_max_skin_temp(&sys, ash)
                                        : 0.0);
                /* Flight-plan node list + focus editor values (game -> UI).
                 * The plan's node count is unlimited, so the arrays are
                 * allocated to fit. */
                {
                    const FlightPlan *plu = plan_selected_c(&sys);
                    int first = plu ? plan_first_unexecuted(plu) : -1;
                    int plen = 0;
                    if (plu) {
                        for (int k = 0; k < plu->n; k++)
                            if (!plu->m[k].executed) plen++;
                    }
                    double *nt = NULL, *nm = NULL;
                    bool *na = NULL;
                    if (plen > 0) {
                        nt = (double *)malloc(sizeof(double) * (size_t)plen);
                        nm = (double *)malloc(sizeof(double) * (size_t)plen);
                        na = (bool *)malloc(sizeof(bool) * (size_t)plen);
                    }
                    int nfill = 0;
                    for (int k = 0; plu && k < plu->n; k++) {
                        if (plu->m[k].executed) continue;
                        if (nt && nm && na && nfill < plen) {
                            nt[nfill] = plu->m[k].burn_time;
                            nm[nfill] = v3_len(plu->m[k].dv_tnb);
                            na[nfill] = plu->m[k].anomalous;
                        }
                        nfill++;
                    }
                    if (plen > 0 && (!nt || !nm || !na)) plen = 0;
                    int pfocus = -1;
                    double fdv[3] = {0, 0, 0}, foff = 0.0;
                    double fpe = -1.0, finc = -1.0;
                    if (plu) {
                        int pf = (plu->focus >= 0 && plu->focus < plu->n)
                                     ? plu->focus : plan_first_unexecuted(plu);
                        if (pf < 0 && plu->n > 0) pf = plu->n - 1;
                        if (pf >= 0) {
                            pfocus = (first >= 0 && pf >= first) ? pf - first : 0;
                            fdv[0] = plu->m[pf].dv_tnb.x;
                            fdv[1] = plu->m[pf].dv_tnb.y;
                            fdv[2] = plu->m[pf].dv_tnb.z;
                            foff = plu->m[pf].burn_time - sys.sim_time;
                            /* The coast that follows the focus node feeds the
                             * optimizer; report it as periapsis ALTITUDE.  When
                             * a target BODY is selected, the coast analysis is
                             * recomputed relative to it (the optimizer metric
                             * does the same), so the readout and the run agree. */
                            double pe_r = plu->coast_pe_r[pf + 1];
                            int si = system_ship_index(&sys);
                            int par = si >= 0 ? system_find_parent(&sys, si) : -1;
                            int ref = par;
                            {
                                SDL_LockMutex(ui.mutex);
                                int tb = ui.opt_target_body;
                                SDL_UnlockMutex(ui.mutex);
                                if (tb >= 0 && tb < sys.count &&
                                    sys.bodies[tb].def.type != BODY_SHIP)
                                    ref = tb;
                            }
                            if (ref >= 0 && pred && pred->perturbed &&
                                pred->n > 0 && si >= 0 &&
                                si < pred->n) {
                                plan_analyze_coasts(&sys, (FlightPlan *)plu,
                                                    pred->perturbed, ref);
                                pe_r = plu->coast_pe_r[pf + 1];
                                finc = plu->coast_inc[pf + 1];
                                if (!(finc == finc)) finc = -1.0;   /* NaN */
                            }
                            if (pe_r > 0.0) {
                                double R = (ref >= 0 && ref < sys.count)
                                               ? sys.bodies[ref].def.radius : 0.0;
                                fpe = pe_r - R;
                                if (fpe < 0.0) fpe = 0.0;
                            }
                            if (finc < 0.0)
                                finc = plu->coast_inc[pf + 1];
                        }
                    }
                    ui_update_plan(&ui, plen, nt, nm, na, pfocus, fdv, foff,
                                   fpe, finc);
                    free(nt);
                    free(nm);
                    free(na);
                }
                /* Flight-plan optimizer readouts (running / progress).  When a
                 * run finishes, adopt the optimised node into the live plan
                 * and request a fresh prediction. */
                {
                    bool running = optjob.th != NULL;
                    SDL_LockMutex(ui.mutex);
                    ui.opt_running = running;
                    ui.opt_progress = running ? optjob.progress : 0.0;
                    SDL_UnlockMutex(ui.mutex);
                }
                if (optjob.th && optjob.done) {
                    bool changed = opt_job_take(&optjob, &sys);
                    SDL_LockMutex(ui.mutex);
                    ui.opt_running = false;
                    SDL_UnlockMutex(ui.mutex);
                    if (changed) {
                        pred_fire_dirty = true;
                        if (ui_enabled) ui_feedback(&ui, T("msg_opt_done"));
                    } else if (ui_enabled) {
                        ui_feedback(&ui, T("msg_opt_no_improve"));
                    }
                }
                ui_update_warp_state(&ui, warp_rate, warp_to_active,
                                     warp_to_active >= 0
                                         ? warp_to_time - sys.sim_time : 0.0,
                                     plan_count_unexecuted(plan_selected_c(&sys)) > 0,
                                     auto_burn_armed ? (auto_burn_phase == 1 ? 2 : 1)
                                                     : 0);
            }
            /* Keep the overlay hover state honest: query the real OS cursor
             * position so the pause / death / challenge buttons are never
             * stuck highlighted when the pointer is not over them. */
            refresh_mouse_from_os(win, &mouse_x, &mouse_y);
            Renderer rr = {font, winw, winh};
            HudState hud = {warp_rate, view.dv_increment,
                            selected, &frame,
                            ui_enabled ? &ui_snap : NULL,
                            mouse_x, mouse_y,
                            live_history, history_window,
                            show_orbit_labels, dbg};
            if (ui_enabled) pred = pred_worker_pred(&pw);
            /* Slide the display window with the live sim time (clamped to the
             * cache bounds by prediction_set_window).  The requested end is
             * the longer of the ship and BODY display horizons, so the
             * kernel-sampled body lines stay visible past the ship's own
             * prediction horizon. */
            if (pred) prediction_set_window(
                pred, sys.sim_time,
                sys.sim_time + (body_pred_horizon > pred_horizon
                                    ? body_pred_horizon : pred_horizon));
            render_frame(&glr, &rr, &sys, pred, &cam, &hud, &rout);
            if (chstate.modal_open)
                draw_challenge_message(&glr, font, winw, winh, mouse_x,
                                       mouse_y, &chstate, &campaign);
            else if (chstate.complete || chstate.failed)
                draw_challenge_result(&glr, font, winw, winh, mouse_x, mouse_y,
                                      &chstate, &campaign,
                                      campaign_sel + 1 < campaign.n_levels);
            else if (game_over && chstate.active)
                draw_challenge_failed(&glr, font, winw, winh, mouse_x, mouse_y,
                                      &chstate, &campaign);
            else if (game_over)
                draw_death_menu(&glr, font, winw, winh, mouse_x, mouse_y,
                                game_over_crashed,
                                game_over_body >= 0 &&
                                        game_over_body < sys.count
                                    ? sys.bodies[game_over_body].def.name
                                    : NULL);
            else if (pause_menu)
                draw_pause_menu(&glr, font, winw, winh, mouse_x, mouse_y);
            else if (sp_save_open)
                draw_savepoint_dialog(&glr, font, winw, winh, mouse_x, mouse_y,
                                      sp_save_buf);
            else if (sp_load_open)
                draw_savepoint_picker(&glr, font, winw, winh, mouse_x, mouse_y,
                                      sp_load_n, sp_load_list);

#if PRINCIPIA_DEV
            if (screenshot_path) {
                /* Read the freshly drawn back buffer, then present it. */
                glr_screenshot(&glr, screenshot_path);
                quit = true;
            }
#endif
            glr_swap(&glr, win);

            if (bench) {
                static int bench_frames = 0;
                static Uint64 bench_t0 = 0;
                if (bench_frames == 0) bench_t0 = SDL_GetPerformanceCounter();
                bench_frames++;
                if (bench_frames >= 180) {
                    Uint64 dt = SDL_GetPerformanceCounter() - bench_t0;
                    double fps = 180.0 * (double)SDL_GetPerformanceFrequency() / (double)dt;
                    printf("bench: %d frames in %.3fs -> %.1f fps"
                           " (pred-requests %d, window %d..%d s)\n",
                           bench_frames,
                           (double)(dt) / (double)SDL_GetPerformanceFrequency(),
                           fps, g_bench_req,
                           pred ? (int)pred->win_start : -1,
                           pred ? (int)pred->win_end : -1);
                    quit = true;
                }
            }

            frame_changed = false;
        } else if (!quit && !g_test_active && !g_test_drag &&
                   !g_test_fire && !g_test_reentry && !g_test_plan &&
                   !g_test_rcs && !g_test_autoburn) {
            /* Nothing changed: block until an event arrives instead of burning
             * CPU. Push any returned event back so the next pass handles it.
             * Skipped while testing: the wait would reorder the scripted
             * events (it pops the oldest and re-queues it at the tail). */
            SDL_Event wev;
            if (SDL_WaitEventTimeout(&wev, 50)) SDL_PushEvent(&wev);
        }

        /* Animated-warp frame limiter: cap the animation at ~60 fps so the
         * loop does not spin at 100% CPU while time is flowing. */
        if (warp_rate > 0.0 && !quit && !bench) {
            Uint64 now = SDL_GetPerformanceCounter();
            double frame_ms = (double)(now - warp_tick) /
                              (double)SDL_GetPerformanceFrequency() * 1000.0;
            int d = (int)(16.0 - frame_ms);
            if (d > 0) SDL_Delay(d);
        }
    }

    if (ui_enabled) {
        opt_job_cancel_join(&optjob);
        pred_worker_stop(&pw);
        ui_stop(&ui);
    } else {
        prediction_free(&pred_local);
    }
    if (live_history) {
        for (int i = 0; i < sys.count; i++) trail_free(&live_history[i]);
        free(live_history);
    }
    if (sys.ephem) system_ephemeris_close(&sys, &spk);
    system_free(&sys);
    if (font) TTF_CloseFont(font);
    if (g_small_btn_font) TTF_CloseFont(g_small_btn_font);
    glr_destroy(&glr);
    tex_destroy();
    SDL_DestroyWindow(win);
    TTF_Quit();
    SDL_Quit();
    vfs_shutdown();
    return 0;
}

