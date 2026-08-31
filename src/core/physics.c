#include "physics.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "orbit.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static vec3 gravity_at(const System *s, int body, vec3 p);
void resolve_manoeuvre_live(const System *s, Manoeuvre *mn, double t);

/* Julian-date <-> civil-calendar conversion (Gregorian, TT).  The algorithms
 * are the standard Fliegel & Van Flandern / Meeus civil<->JD transforms. */
double jd_from_calendar(int y, int m, int d) {
    long a = (14 - m) / 12;
    long yy = y + 4800 - a;
    long mm = m + 12 * a - 3;
    return (double)d + (153 * mm + 2) / 5 + 365 * yy + yy / 4 - yy / 100 +
           yy / 400 - 32045.0;
    /* JD at 12:00 TT (J2000 = 2451545.0 = 2000-01-01 12:00). */
}

void calendar_from_jd(double jd, int *y, int *m, int *d,
                      int *hh, int *mm, int *ss) {
    /* Shift so the civil day changes at 00:00 (JD epochs at 12:00). */
    double zf = jd + 0.5;
    long Z = (long)floor(zf);
    double F = zf - (double)Z;
    long A = Z;
    if (Z >= 2299161L) {          /* Gregorian reform (1582-10-15) */
        long alpha = (long)(((double)Z - 1867216.25) / 36524.25);
        A = Z + 1 + alpha - alpha / 4;
    }
    long B = A + 1524;
    long C = (long)(((double)B - 122.1) / 365.25);
    long D = (long)(365.25 * (double)C);
    long E = (long)(((double)(B - D)) / 30.6001);
    long day = B - D - (long)(30.6001 * (double)E);
    long mon = E < 14 ? E - 1 : E - 13;
    long yr = mon > 2 ? C - 4716 : C - 4715;
    int secs = (int)(F * 86400.0 + 0.5);
    if (secs >= 86400) { secs -= 86400; day++; }
    if (y) *y = (int)yr;
    if (m) *m = (int)mon;
    if (d) *d = (int)day;
    if (hh) *hh = secs / 3600;
    if (mm) *mm = (secs / 60) % 60;
    if (ss) *ss = secs % 60;
}

void system_init(System *s) {
    memset(s, 0, sizeof(*s));
    s->G = 6.67430e-11;
    s->active_ship = -1;
    s->icfg.rtol = 1e-10;
    s->icfg.atol_pos = 1.0;
    s->icfg.atol_vel = 1e-3;
    s->icfg.h_initial = 60.0;
    s->icfg.h_max = 0.0;   /* 0 = unlimited (the adaptive controller decides) */
    s->icfg.max_steps = 2000000;
    s->icfg.trail_dt_min = 100.0;
    s->icfg.trail_dt_pow = 0.85;
    s->icfg.trail_cap_total = 0;   /* 0 = built-in defaults (see physics.h) */
    s->icfg.trail_cap_min = 0;
    s->epoch_jd = 2451545.0;   /* J2000: no real date unless the config says so */
    s->ephem = NULL;
    s->n_ephemeris_files = 1;
    snprintf(s->ephemeris_file, sizeof(s->ephemeris_file), "data/de440s.bsp");
    snprintf(s->ephemeris_files[0], sizeof(s->ephemeris_files[0]),
             "data/de440s.bsp");
}

void system_free(System *s) {
    if (s->ships) {
        for (int i = 0; i < s->n_ships; i++)
            plan_set_free(&s->ships[i].plan_set);
    }
    free(s->bodies);
    s->bodies = NULL;
    free(s->anchor);
    s->anchor = NULL;
    free(s->work);
    s->work = NULL;
    free(s->ships);
    s->ships = NULL;
    s->count = 0;
    s->work_n = 0;
    s->n_ships = 0;
    s->active_ship = -1;
}

int system_setup_ships(System *s) {
    free(s->ships);
    s->ships = NULL;
    s->n_ships = 0;
    s->active_ship = -1;
    if (!s || s->count <= 0) return 0;
    int n = 0;
    for (int i = 0; i < s->count; i++)
        if (s->bodies[i].def.type == BODY_SHIP) n++;
    if (n <= 0) return 0;
    s->ships = (ShipState *)calloc((size_t)n, sizeof(ShipState));
    s->n_ships = n;   /* set BEFORE the loop: system_set_attitude scans n_ships */
    int k = 0;
    for (int i = 0; i < s->count; i++) {
        if (s->bodies[i].def.type != BODY_SHIP) continue;
        ShipState *sh = &s->ships[k++];
        sh->body = i;
        sh->firing_center = -1;
        sh->burn_direction = BURN_DIR_PROGRADE;
        sh->burn_result = 0;
        sh->skin_temp = SHIP_SKIN_TEMP_START;   /* cold at spawn */
        /* One empty selected flight plan (a single-node plan reproduces the
         * classic single-maneuver UX, so the plan model is a strict
         * superset).  The plan's node list is dynamic and starts empty. */
        sh->plan_set.n = 1;
        sh->plan_set.selected = 0;
        plan_setup(&sh->plan_set.p[0]);
        sh->torque_max = s->bodies[i].def.torque;
        /* Default attitude: nose along the initial velocity (prograde). */
        system_set_attitude(s, i, s->bodies[i].vel, v3(0, 0, 1));
    }
    s->active_ship = 0;
    return n;
}

int system_ship_count(const System *s) {
    return s ? s->n_ships : 0;
}

ShipState *system_active_ship(System *s) {
    if (!s || s->active_ship < 0 || s->active_ship >= s->n_ships) return NULL;
    return &s->ships[s->active_ship];
}

const ShipState *system_active_ship_c(const System *s) {
    if (!s || s->active_ship < 0 || s->active_ship >= s->n_ships) return NULL;
    return &s->ships[s->active_ship];
}

int system_ship_index(const System *s) {
    if (!s || s->active_ship < 0 || s->active_ship >= s->n_ships) return -1;
    return s->ships[s->active_ship].body;
}

/* ------------------------------------------------------------------ */
/* Flight-plan helpers                                                */
/* ------------------------------------------------------------------ */

FlightPlan *plan_selected(System *s) {
    return plan_selected_sh(s, system_active_ship(s));
}

const FlightPlan *plan_selected_c(const System *s) {
    return plan_selected_sh_c(s, system_active_ship_c(s));
}

FlightPlan *plan_selected_sh(System *s, ShipState *sh) {
    if (!s || !sh || sh->plan_set.n <= 0) return NULL;
    int sel = sh->plan_set.selected;
    if (sel < 0 || sel >= sh->plan_set.n) return NULL;
    return &sh->plan_set.p[sel];
}

const FlightPlan *plan_selected_sh_c(const System *s, const ShipState *sh) {
    if (!s || !sh || sh->plan_set.n <= 0) return NULL;
    int sel = sh->plan_set.selected;
    if (sel < 0 || sel >= sh->plan_set.n) return NULL;
    return &sh->plan_set.p[sel];
}

/* ---- dynamic plan arrays (unlimited node lists) -------------------- */

void plan_setup(FlightPlan *pl) {
    memset(pl, 0, sizeof(*pl));
    pl->focus = -1;
    pl->opt_node = -1;
    plan_ensure_cap(pl, 8);
}

void plan_free(FlightPlan *pl) {
    if (!pl) return;
    free(pl->m);
    free(pl->coast_pe_r);
    free(pl->coast_inc);
    pl->m = NULL;
    pl->coast_pe_r = NULL;
    pl->coast_inc = NULL;
    pl->n = pl->cap = pl->coast_cap = 0;
}

void plan_ensure_cap(FlightPlan *pl, int need) {
    if (!pl) return;
    if (need > pl->cap) {
        int ncap = pl->cap > 0 ? pl->cap : 8;
        while (ncap < need) ncap *= 2;
        Manoeuvre *nm = (Manoeuvre *)realloc(pl->m,
                                             sizeof(Manoeuvre) * (size_t)ncap);
        if (!nm) return;
        pl->m = nm;
        pl->cap = ncap;
    }
    /* The coast caches need n+1 live entries; grow them to the same span
     * even when the node capacity already fits (an early return above would
     * leave them short and overflow on the next memcpy). */
    if (need + 1 > pl->coast_cap) {
        int cc = pl->coast_cap > 0 ? pl->coast_cap : 8;
        while (cc < need + 1) cc *= 2;
        double *np = (double *)realloc(pl->coast_pe_r,
                                       sizeof(double) * (size_t)cc);
        if (!np) return;
        pl->coast_pe_r = np;
        double *ni = (double *)realloc(pl->coast_inc,
                                       sizeof(double) * (size_t)cc);
        if (!ni) return;
        pl->coast_inc = ni;
        pl->coast_cap = cc;
    }
}

void plan_copy_into(FlightPlan *dst, const FlightPlan *src) {
    if (!dst || !src) return;
    plan_ensure_cap(dst, src->n);
    memcpy(dst->m, src->m, sizeof(Manoeuvre) * (size_t)src->n);
    dst->n = src->n;
    dst->focus = src->focus;
    dst->final_time = src->final_time;
    dst->opt_node = src->opt_node;
    dst->opt_kind = src->opt_kind;
    dst->opt_target = src->opt_target;
    dst->opt_running = src->opt_running;
    dst->opt_progress = src->opt_progress;
    memcpy(dst->coast_pe_r, src->coast_pe_r,
           sizeof(double) * (size_t)(src->n + 1));
    memcpy(dst->coast_inc, src->coast_inc,
           sizeof(double) * (size_t)(src->n + 1));
}

void plan_set_free(FlightPlans *ps) {
    if (!ps) return;
    for (int i = 0; i < PLAN_MAX_PLANS; i++) plan_free(&ps->p[i]);
    ps->n = 0;
    ps->selected = -1;
}

void plan_set_copy_into(FlightPlans *dst, const FlightPlans *src) {
    if (!dst || !src) return;
    plan_set_free(dst);
    if (src->n > PLAN_MAX_PLANS) return;
    dst->n = src->n;
    dst->selected = src->selected;
    for (int i = 0; i < src->n; i++) plan_copy_into(&dst->p[i], &src->p[i]);
}

int plan_first_unexecuted(const FlightPlan *pl) {
    if (!pl) return -1;
    for (int k = 0; k < pl->n; k++)
        if (!pl->m[k].executed && !pl->m[k].anomalous) return k;
    return -1;
}

int plan_count_unexecuted(const FlightPlan *pl) {
    if (!pl) return 0;
    int n = 0;
    for (int k = 0; k < pl->n; k++)
        if (!pl->m[k].executed && !pl->m[k].anomalous) n++;
    return n;
}

int plan_insert_manoeuvre(FlightPlan *pl, int index, double burn_time,
                          vec3 dv_tnb, int firing_center) {
    if (!pl) return -1;
    if (index < 0) index = 0;
    if (index > pl->n) index = pl->n;
    /* Unlimited: the node list grows on demand (no fixed cap drops the
     * last node). */
    plan_ensure_cap(pl, pl->n + 1);
    for (int k = pl->n; k > index; k--) pl->m[k] = pl->m[k - 1];
    Manoeuvre *mn = &pl->m[index];
    memset(mn, 0, sizeof(*mn));
    mn->burn_time = burn_time;
    mn->dv_tnb = dv_tnb;
    mn->firing_center = firing_center;
    pl->n++;
    pl->focus = index;
    return index;
}

void plan_remove_manoeuvre(FlightPlan *pl, int index) {
    if (!pl || index < 0 || index >= pl->n) return;
    for (int k = index; k + 1 < pl->n; k++) pl->m[k] = pl->m[k + 1];
    pl->n--;
    if (pl->focus == index) {
        if (pl->n == 0) pl->focus = -1;
        else if (pl->focus >= pl->n) pl->focus = pl->n - 1;
    } else if (pl->focus > index) {
        pl->focus--;
    }
}

void plan_clear(FlightPlan *pl) {
    if (!pl) return;
    for (int k = 0; k < pl->n; k++) memset(&pl->m[k], 0, sizeof(pl->m[k]));
    pl->n = 0;
    pl->focus = -1;
    pl->opt_node = -1;
    pl->opt_running = false;
}

/* ------------------------------------------------------------------ */
/* Spacecraft / burns                                                  */
/* ------------------------------------------------------------------ */

bool system_ship_engine(const System *s, double *thrust, double *isp,
                        double *dry, double *fuel_now, bool *solid) {
    return system_ship_engine_sh(s, system_active_ship_c(s), thrust, isp, dry,
                                 fuel_now, solid);
}

bool system_ship_engine_sh(const System *s, const ShipState *sh,
                           double *thrust, double *isp, double *dry,
                           double *fuel_now, bool *solid) {
    if (!sh) return false;
    int si = sh->body;
    if (si < 0 || si >= s->count) return false;
    const Body *b = &s->bodies[si];
    if (b->def.thrust <= 0.0 || b->def.isp <= 0.0) return false;
    if (thrust) *thrust = b->def.thrust;
    if (isp) *isp = b->def.isp;
    if (dry) *dry = b->def.mass - b->def.fuel_kg;
    /* Propellant is unlimited, so the live mass never drops below the wet
     * mass and the "fuel now" is always the full capacity. */
    if (fuel_now) *fuel_now = b->def.fuel_kg;
    if (solid) *solid = b->def.solid;
    return true;
}

/* ------------------------------------------------------------------ */
/* Atmosphere / heat / death                                           */
/* ------------------------------------------------------------------ */

double system_ship_max_skin_temp(const System *s, const ShipState *sh) {
    if (!sh || sh->body < 0 || sh->body >= s->count) return 0.0;
    double m = s->bodies[sh->body].def.max_skin_temp;
    return m > 0.0 ? m : SHIP_SKIN_TEMP_MAX_DEFAULT;
}

bool system_ship_dead(const System *s, const ShipState *sh) {
    if (!sh) return false;
    if (sh->crashed) return true;
    double tmax = system_ship_max_skin_temp(s, sh);
    return tmax > 0.0 && sh->skin_temp >= tmax;
}

bool system_any_ship_dead(const System *s) {
    for (int i = 0; i < s->n_ships; i++)
        if (system_ship_dead(s, &s->ships[i])) return true;
    return false;
}

/* Local atmosphere density (kg/m^3) at the world-space point p: the nearest
 * massive body's exponential profile.  The live HUD calls this after an
 * integration (s->bodies holds the current state). */
double system_atmo_density_at(const System *s, vec3 p) {
    int nb = -1;
    double nd = 1e300;
    for (int j = 0; j < s->count; j++) {
        if (s->bodies[j].def.type == BODY_SHIP) continue;
        double d = v3_dist(s->bodies[j].pos, p);
        if (d < nd) { nd = d; nb = j; }
    }
    if (nb < 0) return 0.0;
    const Body *cb = &s->bodies[nb];
    if (cb->def.atmo_density <= 0.0) return 0.0;
    double alt = nd - cb->def.radius;
    if (alt < 0.0) alt = 0.0;
    double H = cb->def.atmo_scale_h > 0.0 ? cb->def.atmo_scale_h
                                          : ATMO_SCALE_H_DEFAULT;
    return cb->def.atmo_density * exp(-alt / H);
}

/* Radar altitude (m) of a ship above the nearest massive body's surface. */
double system_ship_radar_alt(const System *s, const ShipState *sh) {
    if (!sh || sh->body < 0 || sh->body >= s->count) return -1.0;
    vec3 q = s->bodies[sh->body].pos;
    int nb = -1;
    double nd = 1e300;
    for (int j = 0; j < s->count; j++) {
        if (j == sh->body || s->bodies[j].def.type == BODY_SHIP) continue;
        double d = v3_dist(s->bodies[j].pos, q);
        if (d < nd) { nd = d; nb = j; }
    }
    if (nb < 0) return -1.0;
    return nd - s->bodies[nb].def.radius;
}

/* Burn duration with constant mass (unlimited propellant): a = thrust / m,
 * so a burn delivering |dv| takes dv / a = dv * m / thrust.  The centered
 * split is symmetric, so both forms return the same value. */
static double burn_duration_mass(const System *s, const ShipState *sh,
                                 double dv) {
    double thrust;
    if (!system_ship_engine_sh(s, sh, &thrust, NULL, NULL, NULL, NULL)) return 0.0;
    if (dv <= 0.0) return 0.0;
    int si = sh->body;
    double m = s->bodies[si].mass;
    if (thrust <= 0.0 || m <= 0.0) return 0.0;
    return dv * m / thrust;
}

double system_burn_duration(const System *s, double dv) {
    return system_burn_duration_sh(s, system_active_ship_c(s), dv);
}

double system_burn_duration_sh(const System *s, const ShipState *sh, double dv) {
    return burn_duration_mass(s, sh, dv);
}

double system_burn_duration_centered(const System *s, double dv) {
    return system_burn_duration_centered_sh(s, system_active_ship_c(s), dv);
}

double system_burn_duration_centered_sh(const System *s, const ShipState *sh,
                                        double dv) {
    return burn_duration_mass(s, sh, dv);
}

void system_start_manual_burn(System *s) {
    ShipState *sh = system_active_ship(s);
    if (!sh || sh->burning) return;
    if (!system_ship_engine_sh(s, sh, NULL, NULL, NULL, NULL, NULL)) return;
    if (sh->throttle <= 0.0) return;
    int si = sh->body;
    sh->burning = true;
    sh->burn_kind = 2;   /* manual */
    sh->burn_start = s->sim_time;
    sh->burn_start_mass = s->bodies[si].mass;
    sh->burn_duration = 0.0;   /* until the throttle is cut */
    sh->burn_target_dv = 0.0;
    sh->burn_result = 0;
    /* The manual-burn thrust follows the ship's nose (att_fwd), which the
     * reaction wheel steers toward the SAS target. */
    sh->burn_dir = v3_len(sh->att_fwd) > 1e-9 ? v3_norm(sh->att_fwd)
                                              : v3(0, 0, 1);
}

void system_stop_manual_burn(System *s) {
    ShipState *sh = system_active_ship(s);
    if (!sh || !sh->burning || sh->burn_kind != 2) return;
    sh->burning = false;
    sh->burn_kind = 0;
    /* has_maneuver untouched: a scheduled burn may still be armed ahead. */
}

/* ------------------------------------------------------------------ */
/* Gravity and attitude                                                */
/* ------------------------------------------------------------------ */

/* Local gravity magnitude at p, ignoring ships (HUD / weight). */
double system_local_gravity(const System *s, vec3 p) {
    return v3_len(system_gravity_at(s, p));
}

/* ------------------------------------------------------------------ */
/* Attitude (probe-core reaction wheel, RCS reserved for later)        */
/* ------------------------------------------------------------------ */

/* Build an orthonormal basis {fwd, up, right} from a nose direction + a hint
 * (the up is projected perpendicular to the nose). */
static void attitude_basis(vec3 fwd, vec3 up, vec3 *f, vec3 *u, vec3 *r) {
    vec3 ff = v3_len(fwd) > 1e-9 ? v3_norm(fwd) : v3(0, 0, 1);
    vec3 uu = v3_sub(up, v3_scale(ff, v3_dot(ff, up)));
    if (v3_len(uu) < 1e-9) {
        vec3 ref = fabs(ff.z) < 0.9 ? v3(0, 0, 1) : v3(1, 0, 0);
        uu = v3_norm(v3_cross(ff, ref));
    } else {
        uu = v3_norm(uu);
    }
    *f = ff;
    *u = uu;
    *r = v3_norm(v3_cross(ff, uu));
}

void system_set_attitude(System *s, int ship_idx, vec3 fwd, vec3 up) {
    for (int shi = 0; shi < s->n_ships; shi++) {
        ShipState *sh = &s->ships[shi];
        if (sh->body != ship_idx) continue;
        attitude_basis(fwd, up, &sh->att_fwd, &sh->att_up, &sh->att_right);
        sh->angvel = v3(0, 0, 0);
        double m = s->bodies[ship_idx].mass;
        double rad = s->bodies[ship_idx].def.radius;
        sh->moi = 0.2 * m * rad * rad;   /* long-thin body approximation */
        if (sh->moi < 1.0) sh->moi = 1.0;
        return;
    }
}

/* Resolve the SAS target direction (unit) for a ship's burn_direction.
 * The six orbital directions (prograde / retrograde / radial / normal /
 * anti-normal) are computed in the ship's LOCAL orbital frame - the osculating
 * orbit around the body it CURRENTLY orbits (system_find_parent), regardless
 * of the burn-plot frame centre (firing_center, which only affects how the
 * maneuver node's T/N/B delta-v is expressed).  So PROGRADE is the local
 * velocity tangent that raises Ap, retrograde lowers it, radial in/out move
 * Pe, and normal/anti-normal rotate the inclination - exactly the KSP-style
 * SAS behaviour.  Returns false when there is no applicable target (e.g. no
 * armed manoeuvre). */
bool system_attitude_resolve(const System *s, const ShipState *sh, vec3 *out) {
    if (!sh || !out) return false;
    int si = sh->body;
    if (si < 0 || si >= s->count) return false;
    int dir = sh->burn_direction;
    if (dir < 0 || dir >= BURN_DIR_COUNT) dir = BURN_DIR_PROGRADE;
    int c = system_find_parent(s, si);
    if (c < 0) c = si;
    vec3 r, v;
    if (c == si) {
        r = s->bodies[si].pos;
        v = s->bodies[si].vel;
    } else {
        r = v3_sub(s->bodies[si].pos, s->bodies[c].pos);
        v = v3_sub(s->bodies[si].vel, s->bodies[c].vel);
    }
    vec3 rhat = v3_len(r) > 1e-9 ? v3_norm(r) : v3(0, 0, 1);
    vec3 vhat = v3_len(v) > 1e-9 ? v3_norm(v) : v3(0, 0, 1);
    vec3 h = v3_cross(r, v);
    vec3 hhat = v3_len(h) > 1e-9 ? v3_norm(h) : v3(0, 0, 1);
    switch (dir) {
    case BURN_DIR_PROGRADE:          *out = vhat; break;
    case BURN_DIR_RETROGRADE:        *out = v3_neg(vhat); break;
    case BURN_DIR_NORMAL:            *out = hhat; break;
    case BURN_DIR_ANTINORMAL:        *out = v3_neg(hhat); break;
    case BURN_DIR_RADIAL_IN:         *out = v3_neg(rhat); break;
    case BURN_DIR_RADIAL_OUT:        *out = rhat; break;
    case BURN_DIR_NODE: {
        const FlightPlan *pl = plan_selected_sh_c(s, sh);
        int k = pl ? plan_first_unexecuted(pl) : -1;
        if (k < 0 || v3_len(pl->m[k].dv) < 1e-6) return false;
        *out = v3_norm(pl->m[k].dv);
        break;
    }
    default:
        return false;
    }
    return true;
}

/* Advance the ACTIVE ships' attitudes by dt seconds: the probe-core reaction
 * wheel (torque_max) steers the nose toward the SAS target with a
 * critically-damped PD controller, capped at torque_max and a max angular
 * rate.  Without a target (or a wheel) the residual spin damps out and the
 * ship holds its attitude.  Call once per game frame BEFORE integrating. */
void system_update_attitude(System *s, double dt) {
    if (dt <= 0.0) return;
    const double TAU = 1.2;        /* control time constant, s */
    const double MAX_RATE = 0.6;   /* rad/s ~ 34 deg/s */
    for (int shi = 0; shi < s->n_ships; shi++) {
        ShipState *sh = &s->ships[shi];
        if (sh->moi <= 0.0) {
            double m = s->bodies[sh->body].mass;
            double rad = s->bodies[sh->body].def.radius;
            sh->moi = 0.2 * m * rad * rad;
            if (sh->moi < 1.0) sh->moi = 1.0;
        }
        vec3 target;
        if (sh->torque_max > 0.0 && system_attitude_resolve(s, sh, &target)) {
            vec3 ax = v3_cross(sh->att_fwd, target);
            double al = v3_len(ax);
            double adot = v3_dot(sh->att_fwd, target);
            double ang;
            if (al > 1e-6) {
                ax = v3_scale(ax, 1.0 / al);
                /* True rotation angle in [0, π] (atan2 of |fwd×tgt| and the
                 * dot product).  asin(|cross|) would map every angle > 90° to
                 * its supplement, so RETROGRADE (180° away) never engaged and
                 * an oblique >90° turn converged to the wrong point. */
                ang = atan2(al, adot);
            } else if (adot < -0.999999) {
                /* Anti-parallel: a full 180° flip.  The cross product vanishes
                 * (fwd × -fwd = 0), so the controller saw "no error" and left
                 * the nose pointing PROGRADE while RETROGRADE was selected -
                 * the "prograde and retrograde always prograde" bug.  Rotate a
                 * full π around an arbitrary axis perpendicular to the nose
                 * (any such axis flips it correctly). */
                vec3 ref = v3_len(sh->att_up) > 1e-9 ? sh->att_up : v3(0, 0, 1);
                vec3 perp = v3_cross(sh->att_fwd, ref);
                if (v3_len(perp) < 1e-9)
                    perp = v3_cross(sh->att_fwd, v3(0, 1, 0));
                if (v3_len(perp) < 1e-9)
                    perp = v3_cross(sh->att_fwd, v3(1, 0, 0));
                ax = v3_norm(perp);
                ang = M_PI;
            } else {
                ax = v3(0, 0, 0);   /* already aligned (or a ~0° residual) */
                ang = 0.0;
            }
            if (ang > 1e-9) {
                vec3 omega_des = v3_scale(ax, ang / TAU);
                vec3 tor = v3_scale(v3_sub(omega_des, sh->angvel), sh->moi);
                double tmag = v3_len(tor);
                if (tmag > sh->torque_max)
                    tor = v3_scale(tor, sh->torque_max / tmag);
                sh->angvel = v3_add(sh->angvel,
                                    v3_scale(tor, dt / sh->moi));
            }
        } else {
            /* No target / no wheel: damp the residual spin. */
            sh->angvel = v3_scale(sh->angvel, exp(-dt / 2.0));
        }
        double wm = v3_len(sh->angvel);
        if (wm > MAX_RATE) sh->angvel = v3_scale(sh->angvel, MAX_RATE / wm);
        /* Rotate the basis by angvel * dt (Rodrigues), then orthonormalise. */
        double am = v3_len(sh->angvel);
        if (am > 1e-12) {
            vec3 axis = v3_scale(sh->angvel, 1.0 / am);
            double th = am * dt;
            double ct = cos(th), st = sin(th);
            #define ROTATT(v)                                                        \
                v3_add(v3_scale((v), ct),                                            \
                       v3_add(v3_scale(axis, v3_dot(axis, (v)) * (1.0 - ct)),        \
                              v3_scale(v3_cross(axis, (v)), st)))
            vec3 nf = ROTATT(sh->att_fwd);
            vec3 nu = ROTATT(sh->att_up);
            #undef ROTATT
            attitude_basis(nf, nu, &sh->att_fwd, &sh->att_up, &sh->att_right);
        }
    }
}

/* Step cap for a point q around the nearest massive body (see the header).
 * LEO keeps today's stable cap; a wide / escape orbit gets progressively
 * larger steps, up to the 1-day ceiling. */
double system_local_h_max(const System *s, vec3 q) {
    double base = s->icfg.h_max > 0.0 ? s->icfg.h_max : 100.0;
    int best = -1;
    double bd = 1e300;
    for (int j = 0; j < s->count; j++) {
        if (s->bodies[j].def.type == BODY_SHIP) continue;
        double d = v3_dist(s->bodies[j].pos, q);
        if (d < bd) { bd = d; best = j; }
    }
    if (best < 0) return base > 86400.0 ? base : 86400.0;
    double mu = system_body_mu(s, best);
    if (bd <= 0.0 || mu <= 0.0) return base;
    double T = 2.0 * M_PI * sqrt(bd * bd * bd / mu);
    double h = 0.02 * T;                 /* ~50 steps per orbit */
    if (h < base) h = base;              /* LEO keeps today's stable cap */
    if (h > 86400.0) h = 86400.0;        /* 1-day absolute ceiling */
    return h;
}

/* Effective prediction step cap (see the header). */
double system_prediction_h_max(const System *s) {
    int si = system_ship_index(s);
    if (si < 0) return system_local_h_max(s, v3(0, 0, 0));
    return system_local_h_max(s, s->bodies[si].pos);
}

static void ensure_work(System *s) {
    int m = 6 * s->count;
    /* layout: y, y5, y4, k1..k7, atol, yprev — 12 buffers of m doubles */
    if (s->work && s->work_n >= 12 * m + 16) return;
    free(s->work);
    s->work_n = 12 * m + 16;
    s->work = (double *)malloc(sizeof(double) * s->work_n);
}

/* sim seconds (since the config epoch) to TDB seconds past J2000, the time
 * basis of the SPK kernel. */
double sim_to_tdb(const System *s, double t) {
    return (s->epoch_jd - 2451545.0) * 86400.0 + t;
}

/* Re-query every ephemeris body from the kernel set at sim time t. */
static void refresh_ephemeris_at(System *s, double t) {
    if (!s->ephem) return;
    double tdb = sim_to_tdb(s, t);
    SpkHint hints[64];
    for (int i = 0; i < s->count && i < 64; i++) hints[i] = (SpkHint){-1, -1};
    for (int i = 0; i < s->count; i++) {
        if (!s->bodies[i].def.ephemeris) continue;
        vec3 p, v;
        if (spkset_state(s->ephem, s->bodies[i].def.naif_id, tdb, &p, &v,
                         &hints[i])) {
            s->bodies[i].pos = p;
            s->bodies[i].vel = v;
        } else {
            fprintf(stderr, "spk: body %s (NAIF %d) not in kernel at t=%.0f s\n",
                    s->bodies[i].def.name, s->bodies[i].def.naif_id, t);
        }
    }
}

/* Fallback: demote every ephemeris body whose kernel set cannot supply a
 * state at TDB time `tdb_s` - a kernel that is missing on disk, or a warp
 * beyond the kernel's time coverage - to a plain INTEGRATED body.  The body
 * keeps its current pos/vel (the last state the kernel provided, or the
 * config's initial state when it never resolved) and is propagated by the
 * n-body integrator from there: slower, but the sim stays correct instead of
 * freezing the body at a stale position.  Clears def.ephemeris, so the
 * warning fires exactly once per body. */
static void demote_uncovered(System *s, double tdb_s) {
    if (!s->ephem) return;
    SpkHint hints[64];
    for (int i = 0; i < s->count && i < 64; i++) hints[i] = (SpkHint){-1, -1};
    for (int i = 0; i < s->count; i++) {
        if (!s->bodies[i].def.ephemeris) continue;
        vec3 p, v;
        if (spkset_state(s->ephem, s->bodies[i].def.naif_id, tdb_s, &p, &v,
                         &hints[i]))
            continue;
        s->bodies[i].def.ephemeris = false;
        fprintf(stderr,
                "spk: %s (NAIF %d) has no kernel state at t=%.0f s - falling "
                "back to the n-body integrator%s\n",
                s->bodies[i].def.name, s->bodies[i].def.naif_id, tdb_s,
                s->bodies[i].def.has_state
                    ? ""
                    : " (no stored initial state; integrating from the origin)");
    }
}

/* Startup helper: query the kernel for every ephemeris body at the current
 * sim time AND refresh the t=0 anchor, so a rewind restores the real kernel
 * states (the config does not carry ephemeris positions). */
void system_refresh_ephemeris(System *s) {
    refresh_ephemeris_at(s, s->sim_time);
    if (s->anchor && s->count > 0)
        memcpy(s->anchor, s->bodies, sizeof(Body) * (size_t)s->count);
}

/* Open the configured kernel set (see the header).  The list comes from
 * s->ephemeris_files[] (filled by the config loader; at least one entry). */
bool system_ephemeris_open(System *s, SpkSet *out) {
    if (s->n_ephemeris_files <= 0) {
        s->n_ephemeris_files = 1;
        snprintf(s->ephemeris_file, sizeof(s->ephemeris_file),
                 "data/de440s.bsp");
        snprintf(s->ephemeris_files[0], sizeof(s->ephemeris_files[0]),
                 "data/de440s.bsp");
    }
    const char *paths[16];
    int n = s->n_ephemeris_files;
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++)
        paths[i] = s->ephemeris_files[i][0] ? s->ephemeris_files[i]
                                            : s->ephemeris_file;
    /* Missing / unreadable kernels are skipped with a warning (the bodies they
     * carry then fall back to the integrator); the set always opens, even when
     * every kernel is gone. */
    spkset_open(out, paths, n);
    s->ephem = out;
    /* Fallback at load: a body whose kernel is missing (or does not cover the
     * epoch) drops the ephemeris flag and becomes an integrated body, starting
     * from its config initial state (bodies.json carries every state). */
    demote_uncovered(s, sim_to_tdb(s, s->sim_time));
    return true;
}

void system_ephemeris_close(System *s, SpkSet *out) {
    spkset_close(out);
    if (s->ephem == (const SpkSet *)out) s->ephem = NULL;
}

/* Derivative of the packed state y (x,y,z,vx,vy,vz per INTEGRATED body).
 * Ephemeris bodies (def.ephemeris) are not state variables: the kernel set
 * supplies their positions at the evaluation time t, and they act as moving
 * gravity sources.  Ships are accelerated by everything, but attract nothing.
 * With no ephemeris bodies the state holds every body (the classic N-body
 * case) and t is unused for the accelerations.  `hints` carries the per-body
 * kernel lookup hints across the time-ordered queries of one integration;
 * `stage` marks the ephemeris bodies that need a FRESH kernel query at every
 * stage (those near a receiver, where a step-stale position would break the
 * force accuracy) - the rest reuse s->bodies[i].pos/vel, which rk45_integrate
 * refreshes once per accepted step. */
/* Is body i a state variable of the integrator?  Ephemeris bodies are always
 * excluded (the kernel supplies them); ships are always integrated (there is
 * no ground state anymore).  Used by every place that builds the state
 * (derivs, rk45_integrate, system_integrate). */
static bool body_is_state_variable(const System *s, int i) {
    if (s->bodies[i].def.ephemeris) return false;
    return true;
}

static void derivs(const System *s, double t, const double *y, double *dydt,
                   SpkHint *hints, const bool *stage, const double *recv_tol) {
    int n = s->count;
    int m = 0, state_of[64], body_of[64];
    double mu[64];
    vec3 p[64], vp[64];
    for (int i = 0; i < n; i++) {
        state_of[i] = -1;
        mu[i] = system_body_mu(s, i);
        p[i] = s->bodies[i].pos;   /* cached (far bodies) or fallback */
        vp[i] = s->bodies[i].vel;
        if (body_is_state_variable(s, i)) {
            body_of[m] = i;
            state_of[i] = m++;
        }
    }
    for (int i = 0; i < n; i++) {
        if (state_of[i] >= 0) {
            int st = state_of[i];
            p[i] = v3(y[6 * st], y[6 * st + 1], y[6 * st + 2]);
            vp[i] = v3(y[6 * st + 3], y[6 * st + 4], y[6 * st + 5]);
        } else if (s->ephem && (!stage || stage[i])) {
            (void)spkset_state(s->ephem, s->bodies[i].def.naif_id,
                               sim_to_tdb(s, t), &p[i], &vp[i], &hints[i]);
        }
    }
    for (int st = 0; st < m; st++) {
        dydt[6 * st + 0] = y[6 * st + 3];
        dydt[6 * st + 1] = y[6 * st + 4];
        dydt[6 * st + 2] = y[6 * st + 5];
        dydt[6 * st + 3] = 0.0;
        dydt[6 * st + 4] = 0.0;
        dydt[6 * st + 5] = 0.0;
    }
    for (int si = 0; si < m; si++) {          /* receiver: integrated state si */
        int i = body_of[si];
        double rtol_max = recv_tol ? recv_tol[si] : 0.0;
        for (int j = 0; j < n; j++) {         /* source: every body */
            if (j == i) continue;
            if (s->bodies[j].def.type == BODY_SHIP) continue;
            double dx = p[j].x - p[i].x;
            double dy = p[j].y - p[i].y;
            double dz = p[j].z - p[i].z;
            double r2 = dx * dx + dy * dy + dz * dz;
            /* Source pruning: skip forces below rtol * (the receiver's
             * dominant acceleration) - their cumulative effect stays under
             * the integrator's own error tolerance, and it removes most of
             * the outer moons from the inner loop (the ship in LEO keeps
             * Earth + Moon + the planets, but not Io or Titan). */
            if (rtol_max > 0.0 && mu[j] / r2 < rtol_max) continue;
            double r = sqrt(r2);
            double inv3 = mu[j] / (r2 * r);
            dydt[6 * si + 3] += inv3 * dx;
            dydt[6 * si + 4] += inv3 * dy;
            dydt[6 * si + 5] += inv3 * dz;
            /* Oblateness (J2 etc.): the source body's spherical-harmonic
             * field adds a non-point-mass term (the real reason orbits
             * precess in LEO).  Only bodies with a configured model.  The
             * field centre is the source's position at THIS time (p[j], the
             * SPK query), not the live bodies[j].pos which is only refreshed
             * at the end of the integration. */
            if (s->bodies[j].def.grav) {
                vec3 ah = system_harmonic_at_center(s, j, p[j], p[i], t);
                dydt[6 * si + 3] += ah.x;
                dydt[6 * si + 4] += ah.y;
                dydt[6 * si + 5] += ah.z;
            }
        }
    }

    /* Engine thrust on every burning ship: a = thrust / burn_start_mass
     * (constant - the propellant is unlimited, so the mass never drops).
     * A scheduled burn keeps its resolved impulse direction; a manual burn
     * pushes along the ship's nose (att_fwd), which the reaction wheel
     * steers toward the SAS target. */
    for (int shi = 0; shi < s->n_ships; shi++) {
        const ShipState *sh = &s->ships[shi];
        if (!sh->burning) continue;
        int si = sh->body;
        if (si >= 0 && state_of[si] >= 0) {
            double thrust;
            bool eng = system_ship_engine_sh(s, sh, &thrust, NULL, NULL, NULL, NULL);
            if (!eng || thrust <= 0.0 || sh->burn_start_mass <= 0.0) continue;
            double acc = thrust / sh->burn_start_mass;
            vec3 bdir = sh->burn_kind == 2 && v3_len(sh->att_fwd) > 1e-9
                            ? v3_norm(sh->att_fwd)
                            : sh->burn_dir;
            int st = state_of[si];
            dydt[6 * st + 3] += bdir.x * acc;
            dydt[6 * st + 4] += bdir.y * acc;
            dydt[6 * st + 5] += bdir.z * acc;
        }
    }

    /* Fine-tune RCS thrust in the LOCAL ORBITAL frame (the body the ship
     * currently orbits): W/S = prograde/retrograde, A/D = anti-normal/normal,
     * Shift/Ctrl = radial out/in.  The basis is recomputed from the stage
     * state (p/vp) on every derivative call, so the axes follow the orbit:
     * "up" (Shift) is always radial-out, never retrograde, no matter how the
     * ship is rolled.  rcs_cmd components are each in {-1,0,1} (opposite keys
     * cancel to 0) and several axes fire at once. */
    for (int shi = 0; shi < s->n_ships; shi++) {
        const ShipState *sh = &s->ships[shi];
        if (!sh->rcs_mode) continue;
        if (fabs(sh->rcs_cmd.x) + fabs(sh->rcs_cmd.y) + fabs(sh->rcs_cmd.z) <
            1e-9)
            continue;
        int si = sh->body;
        if (si < 0) continue;
        int st = state_of[si];
        if (st < 0) continue;
        double m = s->bodies[si].mass;
        double ft = s->bodies[si].def.rcs_thrust;
        if (m <= 0.0 || ft <= 0.0) continue;
        int par = system_find_parent(s, si);
        if (par < 0 || par >= n || par == si) par = si;   /* heliocentric */
        vec3 r = v3_sub(p[si], p[par]);
        vec3 v = v3_sub(vp[si], vp[par]);
        vec3 rhat = v3_len(r) > 1e-9 ? v3_norm(r) : v3(0, 0, 1);
        vec3 vhat = v3_len(v) > 1e-9 ? v3_norm(v) : v3(0, 0, 1);
        vec3 h = v3_cross(r, v);
        vec3 hhat = v3_len(h) > 1e-9 ? v3_norm(h) : v3(0, 0, 1);
        double acc = ft / m;
        vec3 wdir = v3_add(v3_scale(vhat, sh->rcs_cmd.x),
                           v3_add(v3_scale(hhat, sh->rcs_cmd.y),
                                  v3_scale(rhat, sh->rcs_cmd.z)));
        dydt[6 * st + 3] += wdir.x * acc;
        dydt[6 * st + 4] += wdir.y * acc;
        dydt[6 * st + 5] += wdir.z * acc;
    }

    /* Atmospheric drag on every flying ship: F = -0.5 * rho * Cd * A * |v_rel|
     * * v_rel, with v_rel measured against the nearest massive body's velocity
     * (the atmosphere rides the body; there is no wind).  Bodies are perfect
     * spheres, so the altitude is just the distance to the surface.  The mass
     * is the constant wet mass (unlimited propellant).  A crashed ship is dead
     * and needs no forces. */
    for (int shi = 0; shi < s->n_ships; shi++) {
        const ShipState *sh = &s->ships[shi];
        if (sh->crashed) continue;
        int si = sh->body;
        if (si < 0) continue;
        int st = state_of[si];
        if (st < 0) continue;
        vec3 q = v3(y[6 * st], y[6 * st + 1], y[6 * st + 2]);
        int nb = -1;
        double nd = 1e300;
        for (int j = 0; j < n; j++) {
            if (j == si || s->bodies[j].def.type == BODY_SHIP) continue;
            double d = v3_dist(q, p[j]);
            if (d < nd) { nd = d; nb = j; }
        }
        if (nb < 0) continue;
        const Body *cb = &s->bodies[nb];
        if (cb->def.atmo_density <= 0.0) continue;
        double alt = nd - cb->def.radius;
        if (alt < 0.0) alt = 0.0;
        double H = cb->def.atmo_scale_h > 0.0 ? cb->def.atmo_scale_h
                                              : ATMO_SCALE_H_DEFAULT;
        double rho = cb->def.atmo_density * exp(-alt / H);
        if (rho <= 0.0) continue;
        vec3 vrel = v3_sub(v3(y[6 * st + 3], y[6 * st + 4], y[6 * st + 5]),
                           vp[nb]);
        double vmag = v3_len(vrel);
        if (vmag < 1e-9) continue;
        double cd = s->bodies[si].def.drag_cd > 0.0
                        ? s->bodies[si].def.drag_cd : DRAG_CD_DEFAULT;
        double A = M_PI * s->bodies[si].def.radius * s->bodies[si].def.radius;
        /* Quadratic drag: a = 0.5 * rho * Cd * A * |v_rel| * v_rel / m. */
        double F = 0.5 * rho * cd * A * vmag * vmag / s->bodies[si].mass;
        dydt[6 * st + 3] -= vrel.x / vmag * F;
        dydt[6 * st + 4] -= vrel.y / vmag * F;
        dydt[6 * st + 5] -= vrel.z / vmag * F;
    }
}

/* The body `body` orbits: its configured "parent" from the config when set,
 * otherwise the nearest body at least 10x as massive (the dynamic rule for
 * the ship and any body without a configured parent).  The config hierarchy
 * is authoritative (moons orbit their planet, planets orbit the Sun); the
 * old pure distance+mass heuristic wrongly made Uranus a moon of Jupiter and
 * Pluto/Charon moons of Neptune whenever a big planet sat on the same side
 * of the Sun as a smaller body. */
int system_find_parent(const System *s, int body) {
    if (body < 0 || body >= s->count) return -1;
    const char *want = s->bodies[body].def.parent;
    if (want[0]) {
        for (int i = 0; i < s->count; i++)
            if (i != body && strcmp(s->bodies[i].def.name, want) == 0)
                return i;
    }
    int best = -1;
    double best_d = 1e300;
    for (int i = 0; i < s->count; i++) {
        if (i == body) continue;
        if (s->bodies[i].def.mass < 10.0 * s->bodies[body].def.mass) continue;
        double d = v3_dist(s->bodies[body].pos, s->bodies[i].pos);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

/* Per-body trail-thinning tolerance: a small fraction of the local orbit
 * radius (~128 kept points per circular orbit), floored in metres. */
static void trail_tolerances(const System *s, double *tau) {
    const double tau_abs = 50.0;
    const double tau_rel = 3e-4;
    for (int i = 0; i < s->count; i++) {
        int p = system_find_parent(s, i);
        double r = (p >= 0) ? v3_dist(s->bodies[i].pos, s->bodies[p].pos) : 1e6;
        double t = tau_rel * r;
        if (t < tau_abs) t = tau_abs;
        tau[i] = t;
    }
}

/* Gravitational acceleration of `body` at the world-space point p (all other
 * bodies except ships).  Used for the live Frenet trihedron of a manual burn
 * (the prediction path computes the same quantity from the trail positions). */
static vec3 gravity_at(const System *s, int body, vec3 p) {
    vec3 a = v3(0, 0, 0);
    for (int j = 0; j < s->count; j++) {
        if (j == body) continue;
        if (s->bodies[j].def.type == BODY_SHIP) continue;
        vec3 d = v3_sub(s->bodies[j].pos, p);
        double r2 = v3_dot(d, d);
        if (r2 <= 1e-30) continue;
        double r = sqrt(r2);
        a = v3_add(a, v3_scale(d, system_body_mu(s, j) / (r2 * r)));
    }
    return a;
}

vec3 system_gravity_at(const System *s, vec3 p) {
    return gravity_at(s, -1, p);
}

double system_body_mu(const System *s, int body) {
    if (body < 0 || body >= s->count) return 0.0;
    return s->bodies[body].def.gm > 0.0
               ? s->bodies[body].def.gm
               : s->G * s->bodies[body].def.mass;
}

/* Spherical-harmonic acceleration of `body`'s oblateness field at the world
 * point p, sim time t.  The field rides the body's REAL rotating frame (pole
 * axis from the cfg RA/Dec, sidereal angle W0 + spin*(t - t_ref)), so the
 * acceleration is consistent with the xCxF display frame.  Fully-normalized
 * C̄nm/S̄nm coefficients with the standard normalized-Legendre recursion.
 * Bodies without a model (def.grav == NULL) contribute zero. */
vec3 system_harmonic_at(const System *s, int body, vec3 p, double t) {
    return system_harmonic_at_center(s, body, s->bodies[body].pos, p, t);
}

/* Harmonic acceleration with the source centre given explicitly (the caller
 * knows the body's position at time t - the SPK ephemeris query - while
 * s->bodies[body].pos is only refreshed at the end of an integration, so
 * using it as the field centre during a long warp is wrong by the body's
 * motion over the warp and can diverge (q = R/r > 1).) */
vec3 system_harmonic_at_center(const System *s, int body, vec3 centre, vec3 p,
                               double t) {
    const Body *b = &s->bodies[body];
    const GravityModel *g = b->def.grav;
    vec3 zero = v3(0, 0, 0);
    if (!g || g->nmax < 2 || g->ref_radius <= 0.0) return zero;

    vec3 rel = v3_sub(p, centre);
    double r2 = v3_dot(rel, rel);
    if (r2 <= 1e-30) return zero;
    double rr = sqrt(r2);
    /* The harmonic potential falls off as (ref_radius/r)^n; beyond a few
     * reference radii only the J2 term is non-negligible and even that is
     * (R/r)^2 of the point mass (0.1% at 30R).  Gate the computation so a
     * ship in LEO does not pay for the Moon's degree-30 field at 384,000 km
     * on every derivative call. */
    if (rr > 30.0 * g->ref_radius) return zero;

    /* Pole basis: z = pole (ecliptic frame), x completes the frame. */
    vec3 pole = v3(g->pole[0], g->pole[1], g->pole[2]);
    double pz = v3_dot(pole, v3(0, 0, 1));
    vec3 rx, ry;
    if (fabs(pz) > 0.9999) {
        rx = v3(1, 0, 0);
        ry = v3(0, 1, 0);
    } else {
        vec3 n = v3_cross(v3(0, 0, 1), pole);   /* node line */
        rx = v3_norm(n);
        ry = v3_norm(v3_cross(pole, rx));
    }
    double th = g->w0 + g->spin * (t - g->ref_epoch_s);
    double c = cos(th), sn = sin(th);

    /* Body-fixed Cartesian. */
    double bx = v3_dot(rx, rel), by = v3_dot(ry, rel), bz = v3_dot(pole, rel);
    double x = c * bx + sn * by;
    double y = -sn * bx + c * by;
    double z = bz;
    double rbf = sqrt(x * x + y * y + z * z);
    if (rbf <= 1e-30) return zero;
    double sinp = z / rbf;
    double cosp = sqrt(fmax(0.0, 1.0 - sinp * sinp));
    double lam = atan2(y, x);

    /* Fully-normalized associated Legendre P̄nm and dP̄/dφ (Vallado).
     * Stack-allocated: the prediction worker and the game thread run
     * system_integrate concurrently, so no shared static state is allowed. */
    int N = g->nmax;
    if (N >= 39) N = 39;
    /* Distance-adaptive degree truncation: the degree-n field terms fall off
     * as (ref_radius/r)^n, so a few radii out only the low degrees matter.
     * Cut the model where the dropped terms are below ~1e-9 of the point
     * mass (far under the integrator's tolerance).  In LEO (r ~ 1.07 R) the
     * full model is kept; at 5R a degree-30 Moon uses ~13 degrees instead of
     * 30 (and at 10R ~9), and "Venus J2 in LEO" is skipped entirely by the
     * 30R gate below. */
    {
        double rratio = rbf / g->ref_radius;
        if (rratio > 2.0 && N > 2) {
            double nlim = ceil(9.0 / log10(rratio));
            if (nlim < (double)N) {
                if (nlim < 2.0) nlim = 2.0;
                N = (int)nlim;
            }
        }
    }
    double P[40][40], dP[40][40];
    P[0][0] = 1.0;
    dP[0][0] = 0.0;
    if (N >= 1) {
        P[1][0] = sqrt(3.0) * sinp;
        P[1][1] = sqrt(3.0) * cosp;
        dP[1][0] = sqrt(3.0) * cosp;
        dP[1][1] = -sqrt(3.0) * sinp;
    }
    for (int n = 2; n <= N; n++) {
        for (int m = 0; m <= n; m++) {
            if (m == n) {
                double s2 = sqrt((2.0 * n + 1.0) / (2.0 * n));
                P[n][n] = s2 * cosp * P[n - 1][n - 1];
                dP[n][n] = s2 * (cosp * dP[n - 1][n - 1] -
                                 sinp * P[n - 1][n - 1]);
            } else if (m == n - 1) {
                double s1 = sqrt(2.0 * n + 1.0);
                P[n][m] = s1 * sinp * P[n - 1][n - 1];
                dP[n][m] = s1 * (sinp * dP[n - 1][n - 1] +
                                 cosp * P[n - 1][n - 1]);
            } else {
                double a = sqrt((2.0 * n - 1.0) * (2.0 * n + 1.0) /
                                ((n - m) * (n + m)));
                double bb = sqrt(((n + m - 1.0) * (n - m - 1.0) *
                                  (2.0 * n + 1.0)) /
                                 ((n - m) * (n + m) * (2.0 * n - 3.0)));
                P[n][m] = a * sinp * P[n - 1][m] - bb * P[n - 2][m];
                dP[n][m] = a * (sinp * dP[n - 1][m] +
                                cosp * P[n - 1][m]) - bb * dP[n - 2][m];
            }
        }
    }

    /* Field sums (see the header for the derivation). */
    double mu = system_body_mu(s, body);
    double q = g->ref_radius / rbf;
    double qn = q * q;
    double sum_r = 0.0, sum_phi = 0.0, sum_lam = 0.0;
    double cosp_inv = cosp > 1e-12 ? 1.0 / cosp : 0.0;
    for (int n = 2; n <= N; n++) {
        for (int m = 0; m <= n; m++) {
            int idx = n * (n + 1) / 2 + m - 3;
            if (idx < 0 || idx >= GRAV_HARM_MAX_COEF) continue;
            double C = g->C[idx], S = g->S[idx];
            double ml = m * lam;
            double cm = cos(ml), sm = sin(ml);
            double V = C * cm + S * sm;
            double W = -C * sm + S * cm;
            sum_r += (n + 1) * qn * P[n][m] * V;
            sum_phi += qn * dP[n][m] * V;
            if (m > 0 && cosp_inv > 0.0)
                sum_lam += m * qn * P[n][m] * W * cosp_inv;
        }
        qn *= q;
    }
    double a_r = -(mu / r2) * sum_r;
    double a_phi = (mu / r2) * sum_phi;
    double a_lam = (mu / r2) * sum_lam;

    /* Spherical -> body-fixed Cartesian. */
    double cl = cos(lam), sl = sin(lam);
    double ax = a_r * cosp * cl - a_phi * sinp * cl - a_lam * sl;
    double ay = a_r * cosp * sl - a_phi * sinp * sl + a_lam * cl;
    double az = a_r * sinp + a_phi * cosp;

    /* Body-fixed -> world. */
    double wx = c * ax - sn * ay;
    double wy = sn * ax + c * ay;
    double wz = az;
    return v3_add(v3_add(v3_scale(rx, wx), v3_scale(ry, wy)),
                  v3_scale(pole, wz));
}



/* Effective step cap for the current state: the fixed icfg.h_max, or (for
 * predictions and, when enabled, the live sim) re-derived from the ship's
 * local orbit at its current position in y, so an escaping / interplanetary
 * leg takes progressively larger steps.  0 = unlimited. */
static double rk45_h_cap(const System *s, const double *y, const int *body_of,
                         int nstate) {
    double fixed = s->icfg.h_max > 0.0 ? s->icfg.h_max : 0.0;
    if (!s->icfg.h_max_local && !s->icfg.h_max_local_live) return fixed;
    int si = system_ship_index(s);
    for (int st = 0; st < nstate; st++) {
        if (body_of[st] == si)
            return system_local_h_max(s, v3(y[6 * st + 0], y[6 * st + 1],
                                           y[6 * st + 2]));
    }
    return fixed;
}

/* Adaptive Dormand-Prince RK45. Integrates y from t0 to t1. Records trails
 * (per-body, or NULL) at the start and after every accepted step. Returns final t. */
static double rk45_integrate(System *s, double *y, double t0, double t1, Trail *trails, int *step_out,
                            const volatile bool *cancel) {
    int n = s->count;
    /* Only integrated (non-ephemeris) bodies are state variables. */
    int body_of[64], nstate = 0;
    for (int i = 0; i < n && nstate < 64; i++)
        if (body_is_state_variable(s, i)) body_of[nstate++] = i;
    int m = 6 * nstate;
    ensure_work(s);
    /* Per-body kernel lookup hints for the time-ordered queries of this
     * integration (one hint per body; ephemeris sources are queried in derivs
     * and the trail recorder). */
    SpkHint hints[64];
    for (int i = 0; i < n && i < 64; i++) hints[i] = (SpkHint){-1, -1};
    /* Stage flags: which ephemeris bodies need a FRESH kernel query at every
     * RK stage (near a receiver).  The rest reuse the once-per-step cached
     * positions in s->bodies, so a long prediction does not spend 31 kernel
     * queries on every derivative call. */
    bool stage[64];
    for (int i = 0; i < n && i < 64; i++) stage[i] = true;
    /* Per-receiver force-pruning tolerance: sources whose acceleration is
     * below rtol * (the receiver's dominant acceleration) are skipped in
     * derivs.  Initialised to 0 (no pruning) until the first classification
     * below. */
    double recv_tol[64];
    for (int i = 0; i < 64; i++) recv_tol[i] = 0.0;
    double *y5 = s->work + m;
    double *y4 = y5 + m;
    double *k1 = y4 + m;
    double *k2 = k1 + m;
    double *k3 = k2 + m;
    double *k4 = k3 + m;
    double *k5 = k4 + m;
    double *k6 = k5 + m;
    double *k7 = k6 + m;
    double *atol = k7 + m;
    double *yprev = atol + m;   /* previous accepted state (impact bisection) */
    for (int i = 0; i < nstate; i++) {
        atol[6 * i + 0] = atol[6 * i + 1] = atol[6 * i + 2] = s->icfg.atol_pos;
        atol[6 * i + 3] = atol[6 * i + 4] = atol[6 * i + 5] = s->icfg.atol_vel;
    }

    if (t1 <= t0) return t0;
    refresh_ephemeris_at(s, t0);
    double tau[64];
    if (trails && s->count > 0 && s->count <= 64) trail_tolerances(s, tau);
    if (trails) {
        /* Record the start point, unless the trail already ends exactly here
         * (chunked warps / burn splits continue an existing recording). */
        double last = trails[0].count > 0 ? trails[0].t[trails[0].count - 1]
                                          : -1e300;
        if (trails[0].count == 0 || last < t0 - 1e-9) {
            if (!trails[0].unbounded && trails[0].count >= trails[0].cap)
                trail_thin_adaptive(trails, s->count, tau);
            double tdb = sim_to_tdb(s, t0);
            for (int st = 0; st < nstate; st++) {
                int b = body_of[st];
                trail_append(&trails[b],
                             v3(y[6 * st], y[6 * st + 1], y[6 * st + 2]), t0);
            }
            if (s->ephem) {
                for (int e = 0; e < n; e++) {
                    if (!s->bodies[e].def.ephemeris) continue;
                    vec3 pe = s->bodies[e].pos, ve;
                    if (spkset_state(s->ephem, s->bodies[e].def.naif_id, tdb,
                                     &pe, &ve, &hints[e]))
                        trail_append(&trails[e], pe, t0);
                }
            }
        }
    }

    double t = t0;
    double h = s->icfg.h_initial > 0 ? s->icfg.h_initial : 60.0;
    double h_cap = rk45_h_cap(s, y, body_of, nstate);
    if (h_cap > 0.0 && h > h_cap) h = h_cap;
    if (h > t1 - t0) h = t1 - t0;
    derivs(s, t, y, k1, hints, stage, recv_tol);

    int steps = 0;
    while (t < t1) {
        if (cancel && *cancel) return t;   /* early out on teardown */
        if (++steps > s->icfg.max_steps) {
            fprintf(stderr, "rk45: max steps exceeded at t=%g\n", t);
            break;
        }
        /* Snapshot the accepted state BEFORE the step: the impact bisection
         * interpolates [yprev, y] to find the exact surface crossing. */
        memcpy(yprev, y, sizeof(double) * m);
        double he = h;
        if (t + he > t1) he = t1 - t;

        for (int i = 0; i < m; i++) y5[i] = y[i] + he * (0.2 * k1[i]);
        derivs(s, t + 0.2 * he, y5, k2, hints, stage, recv_tol);
        for (int i = 0; i < m; i++) y5[i] = y[i] + he * (3.0 / 40.0 * k1[i] + 9.0 / 40.0 * k2[i]);
        derivs(s, t + 0.3 * he, y5, k3, hints, stage, recv_tol);
        for (int i = 0; i < m; i++)
            y5[i] = y[i] + he * (44.0 / 45.0 * k1[i] - 56.0 / 15.0 * k2[i] + 32.0 / 9.0 * k3[i]);
        derivs(s, t + 0.8 * he, y5, k4, hints, stage, recv_tol);
        for (int i = 0; i < m; i++)
            y5[i] = y[i] + he * (19372.0 / 6561.0 * k1[i] - 25360.0 / 2187.0 * k2[i] +
                                 64448.0 / 6561.0 * k3[i] - 212.0 / 729.0 * k4[i]);
        derivs(s, t + (8.0 / 9.0) * he, y5, k5, hints, stage, recv_tol);
        for (int i = 0; i < m; i++)
            y5[i] = y[i] + he * (9017.0 / 3168.0 * k1[i] - 355.0 / 33.0 * k2[i] +
                                 46732.0 / 5247.0 * k3[i] + 49.0 / 176.0 * k4[i] -
                                 5103.0 / 18656.0 * k5[i]);
        derivs(s, t + he, y5, k6, hints, stage, recv_tol);

        for (int i = 0; i < m; i++)
            y5[i] = y[i] + he * (35.0 / 384.0 * k1[i] + 500.0 / 1113.0 * k3[i] +
                                 125.0 / 192.0 * k4[i] - 2187.0 / 6784.0 * k5[i] +
                                 11.0 / 84.0 * k6[i]);
        derivs(s, t + he, y5, k7, hints, stage, recv_tol);
        for (int i = 0; i < m; i++)
            y4[i] = y[i] + he * (5179.0 / 57600.0 * k1[i] + 7571.0 / 16695.0 * k3[i] +
                                 393.0 / 640.0 * k4[i] - 92097.0 / 339200.0 * k5[i] +
                                 187.0 / 2100.0 * k6[i] + 1.0 / 40.0 * k7[i]);

        /* Error = (5th order) - (4th order). Compute it as a direct difference
         * of stage combinations, NOT as y5-y4, to avoid catastrophic
         * cancellation between two ~1e11 values. */
        const double D1 = 35.0 / 384.0 - 5179.0 / 57600.0;
        const double D3 = 500.0 / 1113.0 - 7571.0 / 16695.0;
        const double D4 = 125.0 / 192.0 - 393.0 / 640.0;
        const double D5 = -2187.0 / 6784.0 + 92097.0 / 339200.0;
        const double D6 = 11.0 / 84.0 - 187.0 / 2100.0;
        const double D7 = -1.0 / 40.0;
        double sum = 0.0;
        for (int i = 0; i < m; i++) {
            double e = he * (D1 * k1[i] + D3 * k3[i] + D4 * k4[i] + D5 * k5[i] +
                             D6 * k6[i] + D7 * k7[i]);
            double sc = atol[i] + s->icfg.rtol * fabs(y5[i]);
            double r = e / sc;
            sum += r * r;
        }
        double err = sqrt(sum / (double)m);
        double factor = err > 0.0 ? 0.9 * pow(err, -0.2) : 5.0;
        if (factor < 0.2) factor = 0.2;
        if (factor > 5.0) factor = 5.0;

        if (err <= 1.0) {
            memcpy(y, y5, sizeof(double) * m);
            t += he;
            /* Burn bookkeeping after every accepted step: keep the live ship
             * state current mid-integration (system_integrate only writes it
             * back at the end) and accumulate the delta-v actually delivered
             * into dv_used (|a| * dt, with a = thrust / constant wet mass).
             * A MANUAL burn re-points its thrust direction from the fresh
             * state. */
            for (int shi = 0; shi < s->n_ships; shi++) {
                ShipState *sh = &s->ships[shi];
                if (!sh->burning) continue;
                int si = sh->body;
                int st_si = -1;
                for (int st = 0; st < nstate; st++)
                    if (body_of[st] == si) { st_si = st; break; }
                if (si < 0 || st_si < 0) continue;
                s->bodies[si].pos = v3(y[6 * st_si + 0], y[6 * st_si + 1],
                                       y[6 * st_si + 2]);
                s->bodies[si].vel = v3(y[6 * st_si + 3], y[6 * st_si + 4],
                                       y[6 * st_si + 5]);
                double thrust;
                if (system_ship_engine_sh(s, sh, &thrust, NULL, NULL, NULL, NULL) &&
                    thrust > 0.0 && sh->burn_start_mass > 0.0)
                    sh->dv_used += (thrust / sh->burn_start_mass) * he;
            }
            /* RCS also spends delta-v (|world thrust| / mass * dt) - it does
             * not need the main engine to be burning. */
            for (int shi = 0; shi < s->n_ships; shi++) {
                ShipState *sh = &s->ships[shi];
                if (!sh->rcs_mode) continue;
                int si = sh->body;
                if (si < 0 || s->bodies[si].mass <= 0.0 ||
                    s->bodies[si].def.rcs_thrust <= 0.0)
                    continue;
                if (fabs(sh->rcs_cmd.x) + fabs(sh->rcs_cmd.y) +
                    fabs(sh->rcs_cmd.z) < 1e-9)
                    continue;
                sh->dv_used += (s->bodies[si].def.rcs_thrust /
                                s->bodies[si].mass) *
                               he * v3_len(sh->rcs_cmd);
            }
            /* --- Atmosphere / heating / collision ---
             * Every accepted step, each living ship: (a) crash into the
             * nearest body's surface -> bisect the step to the exact crossing,
             * park the state there and halt the integration; (b) atmospheric
             * heating from the convective flux 0.5*rho*v_rel^3 -> overheat
             * (T >= T_max) also halts the integration.  Predictions run on
             * copies, so their trails simply end at the impact / melt point. */
            bool dead = false;
            vec3 pcur[64], vcur[64];
            for (int st = 0; st < nstate; st++) {
                pcur[body_of[st]] = v3(y[6 * st], y[6 * st + 1], y[6 * st + 2]);
                vcur[body_of[st]] = v3(y[6 * st + 3], y[6 * st + 4],
                                       y[6 * st + 5]);
            }
            for (int e = 0; e < n; e++) {
                if (body_is_state_variable(s, e)) continue;
                /* Ephemeris bodies: query the kernel at the CURRENT time and
                 * write the fresh state back into s->bodies.  The live copies
                 * are otherwise only refreshed at the integration's start/end,
                 * which (a) would fake crashes/heating for a co-orbiting ship
                 * and (b) makes the h_max_local_live step cap (which picks the
                 * nearest body from s->bodies[j].pos) choose a stale body once
                 * a long warp moves the planets far from their start states. */
                if (s->ephem &&
                    spkset_state(s->ephem, s->bodies[e].def.naif_id,
                                 sim_to_tdb(s, t), &pcur[e], &vcur[e],
                                 &hints[e])) {
                    s->bodies[e].pos = pcur[e];
                    s->bodies[e].vel = vcur[e];
                    continue;
                }
                pcur[e] = s->bodies[e].pos;
                vcur[e] = s->bodies[e].vel;
            }
            for (int shi = 0; shi < s->n_ships; shi++) {
                ShipState *sh = &s->ships[shi];
                if (sh->crashed) continue;
                int si = sh->body;
                if (si < 0) continue;
                int st_si = -1;
                for (int st = 0; st < nstate; st++)
                    if (body_of[st] == si) { st_si = st; break; }
                if (st_si < 0) continue;
                vec3 q = pcur[si];
                int nb = -1;
                double nd = 1e300;
                for (int j = 0; j < n; j++) {
                    if (j == si || s->bodies[j].def.type == BODY_SHIP) continue;
                    double d = v3_dist(q, pcur[j]);
                    if (d < nd) { nd = d; nb = j; }
                }
                if (nb < 0) continue;
                const Body *cb = &s->bodies[nb];
                double limit = cb->def.radius + s->bodies[si].def.radius;
                if (nd < limit) {
                    /* Impact: bisect [yprev, y] for the surface crossing. */
                    vec3 q0 = v3(yprev[6 * st_si], yprev[6 * st_si + 1],
                                 yprev[6 * st_si + 2]);
                    int st_nb = -1;
                    for (int st = 0; st < nstate; st++)
                        if (body_of[st] == nb) { st_nb = st; break; }
                    vec3 b0;
                    if (st_nb >= 0) {
                        b0 = v3(yprev[6 * st_nb], yprev[6 * st_nb + 1],
                                yprev[6 * st_nb + 2]);
                    } else {
                        b0 = pcur[nb];   /* ephemeris: ~still over one step */
                    }
                    double lo = 0.0, hi = 1.0;
                    for (int it = 0; it < 14; it++) {
                        double mid = 0.5 * (lo + hi);
                        vec3 qm = v3_add(v3_scale(q0, 1.0 - mid),
                                         v3_scale(q, mid));
                        vec3 bm = v3_add(v3_scale(b0, 1.0 - mid),
                                         v3_scale(pcur[nb], mid));
                        if (v3_dist(qm, bm) < limit) hi = mid; else lo = mid;
                    }
                    double s_imp = hi;
                    t = (t - he) + he * s_imp;
                    for (int i = 0; i < m; i++)
                        y[i] = yprev[i] + s_imp * (y[i] - yprev[i]);
                    s->bodies[si].pos = v3(y[6 * st_si], y[6 * st_si + 1],
                                           y[6 * st_si + 2]);
                    s->bodies[si].vel = v3(y[6 * st_si + 3], y[6 * st_si + 4],
                                           y[6 * st_si + 5]);
                    sh->crashed = true;
                    dead = true;
                    break;
                }
                /* Skin temperature: the convective flux (0.5*rho*v^3) drives
                 * the equilibrium; in vacuum rho = 0, so the skin relaxes
                 * back to ambient (it cools).  The exact exponential
                 * relaxation dT/dt = (T_eq - T)/tau is stable for any step
                 * size (a linear Euler step would blow up when he > tau).
                 * Density comes from pcur (fresh kernel positions), not
                 * s->bodies (stale mid-integration). */
                const Body *cbq = &s->bodies[nb];
                double alt = nd - cbq->def.radius;
                if (alt < 0.0) alt = 0.0;
                double H = cbq->def.atmo_scale_h > 0.0
                               ? cbq->def.atmo_scale_h : ATMO_SCALE_H_DEFAULT;
                double rho = cbq->def.atmo_density > 0.0
                                 ? cbq->def.atmo_density * exp(-alt / H)
                                 : 0.0;
                vec3 vrel = v3_sub(vcur[si], vcur[nb]);
                double vmag = v3_len(vrel);
                double flux = 0.5 * rho * vmag * vmag * vmag;
                double tmax = system_ship_max_skin_temp(s, sh);
                double teq = SHIP_SKIN_TEMP_START +
                             HEAT_EQ_MAX_DELTA * flux / (flux + HEAT_FLUX_REF);
                sh->skin_temp =
                    teq + (sh->skin_temp - teq) * exp(-he / HEAT_TAU);
                if (sh->skin_temp >= tmax) {
                    sh->skin_temp = tmax;   /* parked at the melt point */
                    dead = true;
                    break;
                }
            }
            if (trails) {
                /* Adaptive recording grid: every trail_dt_min seconds near
                 * t0, spacing growing as trail_dt_min*(dt/86400)^trail_dt_pow
                 * for long horizons, so the near-present stays dense while a
                 * fixed point budget still covers years.  The final point is
                 * always recorded.  While the engine burns the spacing is
                 * clamped to 2 s so the (short) burn arc renders as a curve
                 * instead of a single jump between trail samples. */
                double last = trails[0].count > 0
                                  ? trails[0].t[trails[0].count - 1]
                                  : t0;
                double dt_t = s->icfg.trail_dt_min > 0.0
                                  ? s->icfg.trail_dt_min : 100.0;
                double el = t - t0;
                if (el > 86400.0 && s->icfg.trail_dt_pow > 0.0)
                    dt_t *= pow(el / 86400.0, s->icfg.trail_dt_pow);
                bool any_burn = false;
                for (int shi = 0; shi < s->n_ships; shi++)
                    if (s->ships[shi].burning) { any_burn = true; break; }
                if (any_burn && dt_t > 2.0) dt_t = 2.0;
                if (dt_t < 1.0) dt_t = 1.0;
                if (t - last >= dt_t - 1e-12 || t >= t1 - 1e-9) {
                    if (!trails[0].unbounded && trails[0].count >= trails[0].cap)
                        trail_thin_adaptive(trails, s->count, tau);
                    double tdb = sim_to_tdb(s, t);
                    for (int st = 0; st < nstate; st++) {
                        int b = body_of[st];
                        trail_append(&trails[b],
                                     v3(y[6 * st], y[6 * st + 1], y[6 * st + 2]), t);
                    }
                    if (s->ephem) {
                        for (int e = 0; e < n; e++) {
                            if (!s->bodies[e].def.ephemeris) continue;
                            vec3 pe = s->bodies[e].pos, ve;
                            if (spkset_state(s->ephem, s->bodies[e].def.naif_id,
                                             tdb, &pe, &ve, &hints[e]))
                                trail_append(&trails[e], pe, t);
                        }
                    }
                }
            }
            if (dead) break;   /* halt the integration at the death event */
            memcpy(k1, k7, sizeof(double) * m); /* FSAL */
            h = he * factor;
            h_cap = rk45_h_cap(s, y, body_of, nstate);
            if (h_cap > 0.0 && h > h_cap) h = h_cap;
            /* Reclassify the STAGE set for the NEXT step: an ephemeris source
             * needs a fresh kernel query at every RK stage when the error from
             * a once-per-step-cached position (|v| * h * mu / d^3) would
             * perturb any receiver's acceleration above rtol * (that
             * receiver's dominant acceleration).  Far / low-mass sources (the
             * outer moons while the ship is in LEO) fall back to the cached
             * positions written above, cutting ~31 kernel queries per
             * derivative call down to the few bodies that matter. */
            if (s->ephem) {
                double hh = h_cap > 0.0 ? h_cap : h;
                if (hh <= 0.0) hh = 1.0;
                for (int i = 0; i < n; i++) stage[i] = false;
                for (int st = 0; st < nstate; st++) {
                    int recv = body_of[st];
                    vec3 q = pcur[recv];
                    double amax = 0.0;
                    for (int j = 0; j < n; j++) {
                        if (j == recv || s->bodies[j].def.type == BODY_SHIP)
                            continue;
                        double dx = pcur[j].x - q.x;
                        double dy = pcur[j].y - q.y;
                        double dz = pcur[j].z - q.z;
                        double d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 <= 1e-30) continue;
                        double a = system_body_mu(s, j) / d2;
                        if (a > amax) amax = a;
                    }
                    if (amax <= 0.0) amax = 1.0;
                    recv_tol[st] = s->icfg.rtol * amax;
                    double tol = recv_tol[st];
                    for (int j = 0; j < n; j++) {
                        if (!s->bodies[j].def.ephemeris || stage[j]) continue;
                        double dx = pcur[j].x - q.x;
                        double dy = pcur[j].y - q.y;
                        double dz = pcur[j].z - q.z;
                        double d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 <= 1e-30) { stage[j] = true; continue; }
                        double d3 = d2 * sqrt(d2);
                        double err = v3_len(vcur[j]) * hh *
                                     system_body_mu(s, j) / d3;
                        if (err > tol) stage[j] = true;
                    }
                }
            }
        } else {
            h = he * factor;
            if (h_cap > 0.0 && h > h_cap) h = h_cap;
        }
    }
    if (step_out) *step_out = steps;
    return t;
}

/* Begin a scheduled (node-execution) burn for a ship: fixed thrust direction
 * along the node's resolved HCI impulse, constant-mass duration, target |dv|.
 * The node is marked executed the moment the burn starts so a later warp
 * chunk cannot re-trigger the split and burn it a second time. */
static void start_scheduled_burn(System *s, ShipState *sh, Manoeuvre *mn,
                                 double start, double t_burn) {
    double dv = v3_len(mn->dv);
    sh->burning = true;
    sh->burn_kind = 1;
    sh->burn_start = start;
    sh->burn_start_mass = s->bodies[sh->body].mass;
    sh->burn_duration = t_burn;
    sh->burn_target_dv = dv;
    sh->burn_result = 0;
    sh->burn_dir = dv > 1e-9 ? v3_norm(mn->dv) : v3(1, 0, 0);
    mn->executed = true;
}

/* End a scheduled burn that ran its full duration.  The propellant is
 * unlimited, so the mass is unchanged and the recorded dv_used (accumulated
 * per step in rk45_integrate) already matches the planned |dv|. */
static void finish_burn(System *s, ShipState *sh) {
    if (!sh->burning) return;
    int si = sh->body;
    if (si < 0) { sh->burning = false; sh->burn_kind = 0; return; }
    (void)s;
    sh->burn_result = 1;   /* completed */
    sh->burning = false;
    sh->burn_kind = 0;
}

void system_integrate(System *s, double t_from, double t_to, bool apply_maneuver, Trail *trails,
                      const volatile bool *cancel) {
    int n = s->count;
    if (n <= 0 || t_to <= t_from) return;
    /* Fallback: if any ephemeris body's kernel cannot cover the integration
     * target, the body becomes an integrated body (from its current state). */
    demote_uncovered(s, sim_to_tdb(s, t_to));
    int body_of[64], nstate = 0;
    for (int i = 0; i < n; i++)
        if (body_is_state_variable(s, i)) body_of[nstate++] = i;
    ensure_work(s);
    double *y = s->work;
    for (int st = 0; st < nstate; st++) {
        Body *b = &s->bodies[body_of[st]];
        y[6 * st + 0] = b->pos.x;
        y[6 * st + 1] = b->pos.y;
        y[6 * st + 2] = b->pos.z;
        y[6 * st + 3] = b->vel.x;
        y[6 * st + 4] = b->vel.y;
        y[6 * st + 5] = b->vel.z;
    }
    double t = t_from;

    /* Execute every unexecuted plan node of EVERY vessel whose burn window
     * lies in (or starts at) the interval [t_from, t_to].  Centered finite
     * burns (engine ships) split the integration at the burn window; no-engine
     * ships apply the resolved impulse instantly at the node time.  Node
     * impulses are resolved by the prediction worker ahead of time;
     * resolve_manoeuvre_live is a fallback so a fresh state (no prediction
     * yet) still burns.  After each node's burn phase the loop continues, so
     * several nodes (of any ship) within one integration slice all execute. */
    if (apply_maneuver) {
        while (t < t_to) {
            /* 1) Complete a scheduled burn still running (any vessel) - from a
             * previous call or the previous node.  The EARLIEST ending burn
             * goes first so overlapping vessels are finished in order. */
            ShipState *burn_sh = NULL;
            double bend = t_to;
            for (int shi = 0; shi < s->n_ships; shi++) {
                ShipState *sh = &s->ships[shi];
                if (!(sh->burning && sh->burn_kind == 1)) continue;
                double e = sh->burn_start + sh->burn_duration;
                if (e < bend) { bend = e; burn_sh = sh; }
            }
            if (burn_sh) {
                if (bend > t_to) bend = t_to;
                if (bend > t) {
                    t = rk45_integrate(s, y, t, bend, trails, NULL, cancel);
                    if (system_any_ship_dead(s)) break;   /* impact / overheat */
                }
                if (t >= burn_sh->burn_start + burn_sh->burn_duration - 1e-9)
                    finish_burn(s, burn_sh);
                if (t >= t_to) break;   /* the slice is spent in the burn */
                continue;
            }
            /* 2) The earliest unexecuted node across all vessels. */
            ShipState *node_sh = NULL;
            Manoeuvre *mn = NULL;
            double bt = 1e300;
            for (int shi = 0; shi < s->n_ships; shi++) {
                ShipState *sh = &s->ships[shi];
                FlightPlan *pl = plan_selected_sh(s, sh);
                int k = plan_first_unexecuted(pl);
                if (k < 0) continue;
                Manoeuvre *m = &pl->m[k];
                if (m->burn_time < bt) { bt = m->burn_time; node_sh = sh; mn = m; }
            }
            if (!node_sh) break;          /* no more nodes anywhere */
            if (bt > t_to) break;         /* all remaining nodes lie beyond */
            int si = node_sh->body;
            int st_si = -1;
            for (int st = 0; st < nstate; st++)
                if (body_of[st] == si) { st_si = st; break; }
            double dv = v3_len(mn->dv);
            double thrust, isp, dry;
            bool engine = system_ship_engine_sh(s, node_sh, &thrust, &isp,
                                                &dry, NULL, NULL);
            (void)dry;
            /* The cached resolved impulse can be stale (the prediction
             * worker may have resolved the node from a snapshot taken before
             * the user's last edit, or never resolved it at all).  The TNB
             * resolution preserves magnitude, so a mismatch with dv_tnb means
             * the cached dv no longer matches what the plan says - re-resolve
             * from the live state before burning, so a planned burn always
             * fires with the CURRENT Δv magnitude and direction. */
            if (v3_len(mn->dv_tnb) > 1e-6 &&
                fabs(v3_len(mn->dv) - v3_len(mn->dv_tnb)) > 1e-6)
                resolve_manoeuvre_live(s, mn, t);
            dv = v3_len(mn->dv);
            if (bt <= t) {
                /* The node is at/behind the current time: burn now. */
                if (engine && dv > 1e-6) {
                    start_scheduled_burn(s, node_sh, mn, t,
                                         system_burn_duration_sh(s, node_sh, dv));
                    continue;   /* the burn-phase block above runs it */
                }
                if (st_si >= 0) {
                    y[6 * st_si + 3] += mn->dv.x;
                    y[6 * st_si + 4] += mn->dv.y;
                    y[6 * st_si + 5] += mn->dv.z;
                }
                mn->executed = true;
                continue;   /* next node (or a later burn) */
            }
            /* bt is in (t, t_to]. */
            if (engine && dv > 1e-6) {
                /* Centered finite burn (KSP-style node execution): the
                 * thrust midpoint lands on the node time, so the
                 * mean-force point matches the planned node and the
                 * achieved orbit hugs the instant node's prediction.
                 * Mass is constant, so the duration is known up front. */
                double t_burn = system_burn_duration_centered_sh(s, node_sh, dv);
                double bstart = bt - t_burn / 2.0;
                if (bstart < t) bstart = t;
                if (bstart > t) {
                    t = rk45_integrate(s, y, t, bstart, trails, NULL, cancel);
                    if (system_any_ship_dead(s)) break;   /* impact / overheat */
                }
                start_scheduled_burn(s, node_sh, mn, t, t_burn);
                continue;   /* the burn-phase block above runs it */
            }
            /* Instant impulse at the node time (no engine). */
            if (bt > t) {
                t = rk45_integrate(s, y, t, bt, trails, NULL, cancel);
                if (system_any_ship_dead(s)) break;   /* impact / overheat */
            }
            if (st_si >= 0) {
                y[6 * st_si + 3] += mn->dv.x;
                y[6 * st_si + 4] += mn->dv.y;
                y[6 * st_si + 5] += mn->dv.z;
            }
            mn->executed = true;
        }
    }
    /* A scheduled burn started above (or running from a previous call): run
     * its remaining phase now (any vessel).  Manual burns need no such block:
     * their thrust term stays on across calls until the throttle is cut. */
    if (!system_any_ship_dead(s)) {
        for (int shi = 0; shi < s->n_ships; shi++) {
            ShipState *sh = &s->ships[shi];
            if (!(sh->burning && sh->burn_kind == 1)) continue;
            double bend = sh->burn_start + sh->burn_duration;
            if (bend > t_to) bend = t_to;
            if (bend > t) {
                t = rk45_integrate(s, y, t, bend, trails, NULL, cancel);
                if (system_any_ship_dead(s)) break;   /* impact / overheat */
            }
            if (t >= sh->burn_start + sh->burn_duration - 1e-9)
                finish_burn(s, sh);
        }
        if (!system_any_ship_dead(s))
            t = rk45_integrate(s, y, t, t_to, trails, NULL, cancel);
    }

    for (int st = 0; st < nstate; st++) {
        Body *b = &s->bodies[body_of[st]];
        b->pos.x = y[6 * st + 0];
        b->pos.y = y[6 * st + 1];
        b->pos.z = y[6 * st + 2];
        b->vel.x = y[6 * st + 3];
        b->vel.y = y[6 * st + 4];
        b->vel.z = y[6 * st + 5];
    }
    /* The integration may have halted early (a vessel crashed or overheated):
     * sim_time is the actual reached time, so the live state is parked at the
     * death event instead of jumping past it. */
    refresh_ephemeris_at(s, t);
    s->sim_time = t;
}

/* ------------------------------------------------------------------ */
/* Manoeuvre resolution / plan integration                            */
/* ------------------------------------------------------------------ */

/* Velocity on a trail at time bt: the average over the bracketing sample
 * interval (an accurate Keplerian chord velocity). */
static vec3 trail_velocity_at(const Trail *tr, double bt) {
    if (!tr || tr->count < 2) return v3(0, 0, 0);
    for (int i = 0; i + 1 < tr->count; i++) {
        if (tr->t[i] <= bt && bt <= tr->t[i + 1]) {
            double dt = tr->t[i + 1] - tr->t[i];
            if (dt > 1e-9)
                return v3_scale(v3_sub(tr->p[i + 1], tr->p[i]), 1.0 / dt);
            break;
        }
    }
    double dt = tr->t[tr->count - 1] - tr->t[tr->count - 2];
    return dt > 1e-9
               ? v3_scale(v3_sub(tr->p[tr->count - 1], tr->p[tr->count - 2]),
                          1.0 / dt)
               : v3(0, 0, 0);
}

/* Newtonian acceleration of a point q at time t due to every body except
 * `exclude`, using the trail positions (index-aligned array). */
static vec3 trail_gravity_at(const System *s, const Trail *tr, double t,
                             vec3 q, int exclude) {
    vec3 a = v3(0, 0, 0);
    for (int j = 0; j < s->count; j++) {
        if (j == exclude) continue;
        vec3 p;
        if (!trail_position_at(&tr[j], t, &p)) continue;
        vec3 d = v3_sub(p, q);
        double r = v3_len(d);
        double r3 = r * r * r;
        if (r3 > 1e-9)
            a = v3_add(a, v3_scale(d, system_body_mu(s, j) / r3));
    }
    return a;
}

/* Resolve a node's TNB components into its HCI impulse using the Frenet
 * trihedron of the trajectory in `trails` (index-aligned, one Trail per body)
 * at time `t`, relative to the node's burn-plot frame centre.  Fills
 * mn->dv_axes[] and mn->dv.  Returns true when the trail covered t. */
static bool resolve_manoeuvre_from_trail(const System *s, const Trail *trails,
                                         Manoeuvre *mn, double t) {
    int si = system_ship_index(s);
    if (si < 0) { mn->dv = v3(0, 0, 0); return false; }
    vec3 ps, vs;
    if (!trail_position_at(&trails[si], t, &ps)) return false;
    vs = trail_velocity_at(&trails[si], t);
    int c = mn->firing_center;
    /* The burn-plot frame centre must be the body the ship actually orbits,
     * not the heliocentric HCI root: with HCI (-1 or the Sun, the UI's
     * default) the "T" axis is Earth's ~30 km/s orbital velocity, so a
     * prograde node would fire sideways relative to the LEO orbit and can
     * plunge the ship into the planet.  Default to the local parent - the
     * same frame the A.S.S. directions use (prograde raises Ap). */
    if (c < 0 || system_find_parent(s, c) < 0) c = system_find_parent(s, si);
    if (c == si) c = -1;
    vec3 r, v, a;
    if (c >= 0 && c < s->count && c != si) {
        vec3 pc, vc;
        if (!trail_position_at(&trails[c], t, &pc)) return false;
        vc = trail_velocity_at(&trails[c], t);
        r = v3_sub(ps, pc);
        v = v3_sub(vs, vc);
        a = v3_sub(trail_gravity_at(s, trails, t, ps, si),
                   trail_gravity_at(s, trails, t, pc, c));
    } else {
        r = ps;
        v = vs;
        a = trail_gravity_at(s, trails, t, ps, si);
    }
    vec3 axes[3];
    frenet_basis(r, v, a, axes);
    mn->dv_axes[0] = axes[0];
    mn->dv_axes[1] = axes[1];
    mn->dv_axes[2] = axes[2];
    mn->dv = v3_add(v3_scale(axes[0], mn->dv_tnb.x),
                    v3_add(v3_scale(axes[1], mn->dv_tnb.y),
                           v3_scale(axes[2], mn->dv_tnb.z)));
    return true;
}

/* Fallback resolution from the LIVE state (no prediction has run yet; the
 * worker's trail-resolved value is authoritative once it lands). */
void resolve_manoeuvre_live(const System *s, Manoeuvre *mn, double t) {
    (void)t;
    int si = system_ship_index(s);
    if (si < 0) { mn->dv = v3(0, 0, 0); return; }
    vec3 ps = s->bodies[si].pos, vs = s->bodies[si].vel;
    int c = mn->firing_center;
    /* See resolve_manoeuvre_from_trail: an unset or HCI-root burn-plot frame
     * means the local orbital frame (the body the ship orbits), so a prograde
     * node raises Ap instead of firing along Earth's heliocentric velocity. */
    if (c < 0 || system_find_parent(s, c) < 0) c = system_find_parent(s, si);
    if (c == si) c = -1;
    vec3 r, v, a;
    if (c >= 0 && c < s->count && c != si) {
        r = v3_sub(ps, s->bodies[c].pos);
        v = v3_sub(vs, s->bodies[c].vel);
        a = v3_sub(gravity_at(s, si, ps), gravity_at(s, c, s->bodies[c].pos));
    } else {
        r = ps;
        v = vs;
        a = gravity_at(s, si, ps);
    }
    vec3 axes[3];
    frenet_basis(r, v, a, axes);
    mn->dv_axes[0] = axes[0];
    mn->dv_axes[1] = axes[1];
    mn->dv_axes[2] = axes[2];
    mn->dv = v3_add(v3_scale(axes[0], mn->dv_tnb.x),
                    v3_add(v3_scale(axes[1], mn->dv_tnb.y),
                           v3_scale(axes[2], mn->dv_tnb.z)));
}

void plan_resolve_all(const System *s, FlightPlan *pl, const Trail *trails) {
    for (int k = 0; k < pl->n; k++) {
        if (pl->m[k].executed) continue;
        resolve_manoeuvre_from_trail(s, trails, &pl->m[k],
                                     pl->m[k].burn_time);
    }
}

/* Periapsis radius of a trail relative to the centre body (m), or -1 when
 * the trail is too short to have one.  The minimum of the centre-to-body
 * distance along the trail, refined by a parabolic fit through the three
 * samples around the extremum (sub-step accuracy, which makes the metric
 * smooth enough for the optimizer's gradient descent). */
static double trail_periapsis_radius(const System *s, const Trail *trails,
                                     int ship, int center, double t0,
                                     double t1) {
    if (!trails || trails[ship].count < 2) return -1.0;
    const Trail *tr = &trails[ship];
    const Trail *ct = center >= 0 && center < s->count ? &trails[center] : NULL;
    int i0 = trail_lower_bound(tr, t0);
    int i1 = trail_upper_bound(tr, t1);
    if (i1 - i0 < 3) return -1.0;
    int best = -1;
    double best_r = 1e300;
    for (int i = i0; i < i1; i++) {
        double r = ct ? v3_dist(tr->p[i], ct->p[i]) : v3_len(tr->p[i]);
        if (r < best_r) { best_r = r; best = i; }
    }
    if (best < 0) return -1.0;
    /* Parabolic fit through (t_{best-1}, r_{best-1}), (t_best, r_best),
     * (t_{best+1}, r_{best+1}) for a sub-step periapsis. */
    if (best > i0 && best + 1 < i1) {
        double t0v = tr->t[best - 1], t1v = tr->t[best], t2v = tr->t[best + 1];
        double r0 = ct ? v3_dist(tr->p[best - 1], ct->p[best - 1])
                       : v3_len(tr->p[best - 1]);
        double r1 = best_r;
        double r2 = ct ? v3_dist(tr->p[best + 1], ct->p[best + 1])
                       : v3_len(tr->p[best + 1]);
        double d = (t0v - t1v) * (t0v - t2v) * (t1v - t2v);
        if (fabs(d) > 1e-30) {
            double A = (t2v * (r1 - r0) + t1v * (r0 - r2) + t0v * (r2 - r1)) / d;
            if (fabs(A) > 1e-30) {
                double B = (t2v * t2v * (r0 - r1) + t1v * t1v * (r2 - r0) +
                            t0v * t0v * (r1 - r2)) / d;
                double t_star = -B / (2.0 * A);
                if (t_star >= t0v && t_star <= t2v) {
                    double C = r0 - (A * t0v * t0v + B * t0v);
                    double r_star = A * t_star * t_star + B * t_star + C;
                    if (r_star < best_r) best_r = r_star;
                }
            }
        }
    }
    return best_r;
}

void plan_analyze_coasts(const System *s, FlightPlan *pl, const Trail *trails,
                         int center) {
    if (!pl || !trails) return;
    int si = system_ship_index(s);
    if (si < 0) return;
    if (center < 0) center = system_find_parent(s, si);
    double t0 = trails[0].count > 0 ? trails[0].t[0] : 0.0;
    double t1 = trails[0].count > 0 ? trails[0].t[trails[0].count - 1] : 0.0;
    for (int i = 0; i <= pl->n; i++) {
        pl->coast_pe_r[i] = -1.0;
        pl->coast_inc[i] = NAN;
    }
    if (t1 <= t0) return;
    for (int i = 0; i <= pl->n; i++) {
        double a = (i == 0) ? t0 : pl->m[i - 1].burn_time;
        double b = (i == pl->n) ? t1 : pl->m[i].burn_time;
        if (b - a < 1.0) continue;
        pl->coast_pe_r[i] = trail_periapsis_radius(s, trails, si, center, a, b);
        /* Inclination of the osculating orbit at the coast start. */
        if (center >= 0 && center < s->count && center != si) {
            double tt = a + 0.01;
            vec3 r, v, pc, vc;
            if (trail_position_at(&trails[si], tt, &r) &&
                trail_position_at(&trails[center], tt, &pc) &&
                (v = trail_velocity_at(&trails[si], tt), true) &&
                (vc = trail_velocity_at(&trails[center], tt), true)) {
                vec3 rv = v3_sub(r, pc);
                vec3 vv = v3_sub(v, vc);
                double mu = system_body_mu(s, center) +
                            system_body_mu(s, si);
                OrbitElements el;
                orbit_elements(rv, vv, mu, &el);
                if (el.valid) pl->coast_inc[i] = el.inc;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Plan-trajectory integration (used by the prediction)               */
/* ------------------------------------------------------------------ */

/* Integrate the selected plan's unexecuted manoeuvres from the live state
 * (see the header).  Runs on a working copy so the live system is untouched
 * (the prediction worker's snapshot); the resolved impulses and per-coast
 * analyses are written back into s->plan_set. */
int system_integrate_plan(System *s, double horizon, double fire_horizon,
                          Trail *trails, const volatile bool *cancel) {
    int n = s->count;
    if (n <= 0) return 0;
    ShipState *sh0 = system_active_ship(s);
    FlightPlan *pl = plan_selected(s);
    int nnode = plan_count_unexecuted(pl);
    int si = system_ship_index(s);
    if (!sh0 || !pl || nnode <= 0 || si < 0) return 0;

    System sc;
    system_init(&sc);
    sc.G = s->G;
    sc.icfg = s->icfg;
    sc.epoch_jd = s->epoch_jd;
    sc.ephem = s->ephem;
    sc.count = n;
    sc.bodies = (Body *)malloc(sizeof(Body) * (size_t)n);
    memcpy(sc.bodies, s->bodies, sizeof(Body) * (size_t)n);
    /* Deep copy of the vessels: the working copy must own its plan sets and
     * burn state (it mutates the executed flags and burns through nodes). */
    if (s->n_ships > 0) {
        sc.ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)s->n_ships);
        memcpy(sc.ships, s->ships, sizeof(ShipState) * (size_t)s->n_ships);
        /* Deep-copy the plan sets: the working copy owns its own dynamic
         * node arrays and mutates them (executed flags, resolved impulses),
         * so the live system's plan is never touched.  Zero the destination
         * first - the memcpy above left the LIVE plan pointers here, which
         * plan_set_copy_into would otherwise free. */
        for (int shi = 0; shi < s->n_ships; shi++) {
            memset(&sc.ships[shi].plan_set, 0, sizeof(FlightPlans));
            plan_set_copy_into(&sc.ships[shi].plan_set,
                               &s->ships[shi].plan_set);
        }
        /* The plan trajectory shows the PLAN (scheduled node burns), not a
         * live manual burn: clear any ongoing burn so the plan line is not
         * contaminated by the current throttle. */
        for (int shi = 0; shi < s->n_ships; shi++) {
            sc.ships[shi].burning = false;
            sc.ships[shi].burn_kind = 0;
        }
    }
    sc.n_ships = s->n_ships;
    sc.active_ship = s->active_ship;
    sc.icfg.h_max = system_prediction_h_max(s);
    sc.icfg.h_max_local = true;
    ShipState *shc = system_active_ship(&sc);
    FlightPlan *plc = plan_selected_sh(&sc, shc);

    double t0 = s->sim_time;
    double end = t0 + horizon;
    double last = plc->m[plc->n - 1].burn_time;
    if (last + fire_horizon > end) end = last + fire_horizon;

    /* Fallback: bodies whose kernels cannot cover the plan horizon become
     * integrated bodies in this working copy (the live system demotes them
     * the same way at its own warp target). */
    demote_uncovered(&sc, sim_to_tdb(&sc, end));

    int body_of[64], nstate = 0;
    for (int i = 0; i < n && nstate < 64; i++)
        if (!sc.bodies[i].def.ephemeris) body_of[nstate++] = i;
    ensure_work(&sc);
    double *y = sc.work;
    for (int st = 0; st < nstate; st++) {
        Body *b = &sc.bodies[body_of[st]];
        y[6 * st + 0] = b->pos.x;
        y[6 * st + 1] = b->pos.y;
        y[6 * st + 2] = b->pos.z;
        y[6 * st + 3] = b->vel.x;
        y[6 * st + 4] = b->vel.y;
        y[6 * st + 5] = b->vel.z;
    }
    int st_si = -1;
    for (int st = 0; st < nstate; st++)
        if (body_of[st] == si) { st_si = st; break; }

    double t = t0;
    int applied = 0;
    int k = plan_first_unexecuted(plc);
    double thrust, isp, dry;
    bool engine = system_ship_engine_sh(&sc, shc, &thrust, &isp, &dry, NULL, NULL);
    (void)thrust; (void)isp; (void)dry;

    /* The propellant is unlimited, so every node's Δv is deliverable by the
     * engine (an engine-less ship falls back to instant impulses below). */

    while (k >= 0) {
        Manoeuvre *mn = &plc->m[k];
        double bt = mn->burn_time;
        double dv = v3_len(mn->dv_tnb);
        if (bt > end) break;
        if (engine && dv > 1e-6) {
            /* Centered finite burn: coast to the burn start, resolve the TNB
             * components from the trajectory there, then thrust through.
             * When the centered window starts before the current time (a node
             * at/past `t`), the burn is immediate and uses the FULL duration
             * - the same convention as the live integrator. */
            double t_burn_c = system_burn_duration_centered_sh(&sc, shc, dv);
            double bstart = bt - t_burn_c / 2.0;
            double t_burn;
            if (bstart < t) {
                bstart = t;
                t_burn = system_burn_duration_sh(&sc, shc, dv);
            } else {
                t_burn = t_burn_c;
            }
            if (bstart > t) {
                double t_reach = rk45_integrate(&sc, y, t, bstart, trails, NULL, cancel);
                t = t_reach;
                if (t_reach < bstart - 1.0) {
                    /* The coast stalled before the burn start (step cap
                     * exhausted / escape): the node and everything after it
                     * is anomalous - the plan cannot reach them. */
                    for (int kk = k; kk < plc->n; kk++)
                        plc->m[kk].anomalous = true;
                    break;
                }
            }
            /* Resolve the TNB components from the trajectory at the burn
             * start; when the trail does not cover it (burn starts exactly at
             * the plan start), fall back to the live state. */
            if (!resolve_manoeuvre_from_trail(&sc, trails, mn, t))
                resolve_manoeuvre_live(&sc, mn, t);
            double dvr = v3_len(mn->dv);
            shc->burning = true;
            shc->burn_kind = 1;
            shc->burn_start = t;
            shc->burn_start_mass = sc.bodies[si].mass;
            shc->burn_duration = t_burn;
            shc->burn_target_dv = dvr > 1e-9 ? dvr : dv;
            shc->burn_result = 0;
            shc->burn_dir = dvr > 1e-9 ? v3_norm(mn->dv) : v3(1, 0, 0);
            mn->executed = true;
            double bend = t + t_burn;
            if (bend > end) bend = end;
            rk45_integrate(&sc, y, t, bend, trails, NULL, cancel);
            t = bend;
            if (shc->burning) finish_burn(&sc, shc);
            applied++;
        } else {
            /* Instant impulse (no engine): resolve at the node time and apply
             * the FULL planned Δv as a velocity kick. */
            if (bt > t) {
                rk45_integrate(&sc, y, t, bt, trails, NULL, cancel);
                t = bt;
            }
            if (!resolve_manoeuvre_from_trail(&sc, trails, mn, t))
                resolve_manoeuvre_live(&sc, mn, t);
            if (st_si >= 0) {
                y[6 * st_si + 3] += mn->dv.x;
                y[6 * st_si + 4] += mn->dv.y;
                y[6 * st_si + 5] += mn->dv.z;
            }
            mn->executed = true;
            applied++;
        }
        k = plan_first_unexecuted(plc);
    }
    if (t < end) rk45_integrate(&sc, y, t, end, trails, NULL, cancel);

    for (int st = 0; st < nstate; st++) {
        Body *b = &sc.bodies[body_of[st]];
        b->pos.x = y[6 * st + 0];
        b->pos.y = y[6 * st + 1];
        b->pos.z = y[6 * st + 2];
        b->vel.x = y[6 * st + 3];
        b->vel.y = y[6 * st + 4];
        b->vel.z = y[6 * st + 5];
    }
    refresh_ephemeris_at(&sc, end);
    sc.sim_time = end;

    /* Write the resolved impulses + coast analyses back into the caller's
     * plan (the executed flags stay in the snapshot: the live system owns
     * its own). */
    plan_analyze_coasts(&sc, plc, trails, -1);
    FlightPlan *live_pl = plan_selected(s);
    if (live_pl) {
        for (int j = 0; j < plc->n; j++) {
            live_pl->m[j].dv = plc->m[j].dv;
            live_pl->m[j].anomalous = plc->m[j].anomalous;
            for (int ax = 0; ax < 3; ax++)
                live_pl->m[j].dv_axes[ax] = plc->m[j].dv_axes[ax];
        }
        for (int i = 0; i <= plc->n; i++) {
            live_pl->coast_pe_r[i] = plc->coast_pe_r[i];
            live_pl->coast_inc[i] = plc->coast_inc[i];
        }
    }

    free(sc.bodies);
    sc.bodies = NULL;
    system_free(&sc);
    return applied;
}


void system_warp(System *s, double target_time, Trail *trails) {
    system_warp_chunked(s, target_time, trails, NULL, NULL);
}

void system_warp_chunked(System *s, double target_time, Trail *trails,
                         void (*yield_fn)(void *), void *yield_arg) {
    if (target_time == s->sim_time) return;
    double t0 = s->sim_time;
    if (target_time < s->sim_time) {
        memcpy(s->bodies, s->anchor, sizeof(Body) * s->count);
        s->sim_time = s->anchor_time;
        t0 = s->anchor_time;
    }
    if (trails) {
        /* Drop any recorded points at/after t0 (the tail of a previous walk
         * that this warp re-visits or diverges from), then re-record. */
        for (int i = 0; i < s->count; i++) {
            while (trails[i].count > 0 && trails[i].t[trails[i].count - 1] >= t0)
                trails[i].count--;
        }
    }
    double span = target_time - t0;
    if (span <= 0.0) return;
    const int chunks = 8;
    double start = t0;
    for (int i = 0; i < chunks; i++) {
        /* Chunk boundaries on the ORIGINAL start->target grid: t0 must not
         * drift inside the loop or the last chunk overshoots the target
         * (~4.5x for 8 chunks). */
        double t1 = start + span * (double)(i + 1) / (double)chunks;
        system_integrate(s, t0, t1, true, trails, NULL);
        t0 = t1;
        if (system_any_ship_dead(s)) break;   /* impact / overheat: stop here */
        if (yield_fn && i + 1 < chunks) yield_fn(yield_arg);
    }
}


void system_execute_maneuver(System *s, Trail *trails) {
    ShipState *sh = system_active_ship(s);
    FlightPlan *pl = plan_selected(s);
    int k = plan_first_unexecuted(pl);
    if (!sh || k < 0) return;
    Manoeuvre *mn = &pl->m[k];
    int si = sh->body;
    double dv = v3_len(mn->dv);
    double thrust, isp, dry;
    bool engine = system_ship_engine_sh(s, sh, &thrust, &isp, &dry, NULL, NULL);
    if (engine && dv <= 1e-9 && v3_len(mn->dv_tnb) > 1e-6)
        resolve_manoeuvre_live(s, mn, s->sim_time);   /* fresh state */
    dv = v3_len(mn->dv);
    if (engine && dv > 1e-6 && s->bodies[si].mass > dry + 1e-6) {
        /* Finite burn: warp to the centered burn start; the burn itself runs
         * inside system_warp -> system_integrate, which stops exactly there.
         * The game loop clamps the warp while the burn is in progress so it
         * stays visible. */
        double t_burn = system_burn_duration_centered_sh(s, sh, dv);
        double bstart = mn->burn_time - t_burn / 2.0;
        if (bstart < s->sim_time) bstart = s->sim_time;
        if (bstart > s->sim_time) system_warp(s, bstart, trails);
        return;
    }
    if (mn->burn_time <= s->sim_time) {
        if (si >= 0)
            s->bodies[si].vel = v3_add(s->bodies[si].vel, mn->dv);
        mn->executed = true;
    } else {
        system_warp(s, mn->burn_time, trails);   /* warp applies the impulse */
    }
}

