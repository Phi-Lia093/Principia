#ifndef APSIDES_H
#define APSIDES_H

#include <stdbool.h>
#include <stdint.h>

#include "physics.h"
#include "prediction.h"
#include "trail.h"
#include "vec3.h"

/* Apsides ("Ap" / "Pe") markers for the ship's predicted trail, relative to
 * the current frame's center body.
 *
 * A marker is a LOCAL extremum of the center-to-ship distance along the
 * trail, refined by a parabolic fit through the three neighbouring samples
 * (accurate to well below one adaptive step).  All quantities are world
 * space; the display frame only decides which body is the centre and how the
 * marker projects.
 *
 * Computing is lazy and cached: the O(n) scan runs once per (centre body,
 * trail array, prediction generation); every subsequent render and hover
 * check reuses the cached result. */

#define APSIDES_MAX 64   /* markers of each kind kept (the next ones in time) */

typedef struct {
    /* cache key */
    bool         valid;
    int          center_body;  /* body the radii are relative to */
    const Trail *arr;          /* trail array the markers were scanned from */
    uint64_t     pred_id;      /* prediction generation the array belongs to */
    double       t_start;      /* sim time the scan started from (pred->t_start) */

    /* results, world space, in time order */
    int    n_apo, n_peri;
    vec3   apo_pos[APSIDES_MAX];
    vec3   peri_pos[APSIDES_MAX];
    double apo_t[APSIDES_MAX];
    double peri_t[APSIDES_MAX];
    double apo_r[APSIDES_MAX];      /* centre-to-ship distance, m */
    double peri_r[APSIDES_MAX];
    double apo_speed[APSIDES_MAX];  /* |v_ship - v_centre| at the marker, m/s */
    double peri_speed[APSIDES_MAX];
    /* Which trail array each marker came from: 0 = the current orbit
     * (pred->unperturbed, always scanned), 1 = the plan path
     * (pred->perturbed, when a plan is armed).  The projection must use the
     * matching array. */
    int    apo_src[APSIDES_MAX];
    int    peri_src[APSIDES_MAX];
} Apsides;

/* Get the cached apsides for the ship's trail in `pred` relative to body
 * `center`.  Returns NULL when there is nothing to show (no prediction, no
 * ship, invalid centre).  The pointer is a singleton cache: it stays valid
 * until the next apsides_get call with a different key, and must not be kept
 * across frames that may rebuild the prediction. */
const Apsides *apsides_get(const System *sys, const Prediction *pred, int ship,
                           int center);

#define NODES_MAX 64   /* ascending/descending node markers kept, each kind */

/* "AN" / "DN" markers: where the ship's predicted orbit crosses the
 * equatorial plane of the body it orbits (its parent) - through the parent,
 * perpendicular to the same spin axis the body-fixed frames rotate about
 * (the parent's orbit normal about its own parent; the ecliptic pole for the
 * Sun).  For an orbit around the Sun this is the ecliptic crossings; for an
 * orbit around a planet it is the twice-per-orbit equator crossings that a
 * small, or world-frame-offset, orbit (e.g. LEO, whose heliocentric z never
 * reaches 0) always has.  A marker is the linear interpolation of the two
 * trail samples that bracket the sign change of rel.n.  World space, in time
 * order; the display frame only decides how the marker projects.
 *
 * Cached exactly like the apsides (same singleton pattern). */
typedef struct {
    bool         valid;
    const Trail *arr;          /* trail array the nodes were scanned from */
    uint64_t     pred_id;      /* prediction generation the array belongs to */
    int          ref_body;     /* reference body whose equator was crossed */

    int    n_an, n_dn;
    vec3   an_pos[NODES_MAX];  /* rel.n going - -> + (ascending) */
    vec3   dn_pos[NODES_MAX];  /* rel.n going + -> - (descending) */
    double an_t[NODES_MAX];
    double dn_t[NODES_MAX];
    double an_angle[NODES_MAX];/* angle between the ship's velocity AT the
                                 * crossing and the reference equatorial plane
                                 * (how steeply the orbit climbs through it at
                                 * this node), rad [0, pi/2].  For a Keplerian
                                 * orbit this equals the inclination; real
                                 * (perturbed) orbits make it vary slightly
                                 * node by node.  Window-start independent. */
    double dn_angle[NODES_MAX];
    double an_vn[NODES_MAX];   /* ship's out-of-plane (normal-axis) speed
                                 * relative to the parent at the crossing,
                                 * m/s; positive = climbing (ascending) */
    double dn_vn[NODES_MAX];
    int    an_src[NODES_MAX];  /* 0 = current orbit, 1 = plan path (see
                                 * Apsides.apo_src) */
    int    dn_src[NODES_MAX];
} OrbitNodes;

/* Get the cached node crossings for the ship's trail in `pred` relative to
 * the EQUATOR OF `center` - the frame's centric body (the user's "AN/DN
 * against the current centric body": MoonCI shows the crossings of the lunar
 * equator).  NULL when there is nothing to show.  Same singleton lifetime
 * rule as apsides_get. */
const OrbitNodes *nodes_get(const System *sys, const Prediction *pred,
                            int ship, int center);

#endif /* APSIDES_H */
