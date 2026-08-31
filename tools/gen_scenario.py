#!/usr/bin/env python3
"""Regenerate config/solar_system.json + config/bodies.json.

The scenario is kernel-first: every non-ship body rides an SPK kernel when one
is available (11 planets from de440s, the 22 moons from the satellite set),
but config/bodies.json - the MERGED body list (planets.json + moons.json with
every body's full J2000 initial state, see tools/gen_bodies.py) - keeps every
state, so a missing kernel or an out-of-coverage warp falls back to the n-body
integrator.

This tool:
  * recomputes the ship's state (a prograde circular LEO around Earth at the
    scenario epoch, radius = Earth radius + ship_leo_altitude) from the kernel;
  * with --refit-moons, re-derives every moon's state at the epoch from the JPL
    planetary-satellite kernels (dev-only: requires jplephem + the kernels,
    see README) and rewrites moons.json + bodies.json;
  * without it, keeps moons.json untouched (its states are already at the
    epoch) and only refreshes the ship + bodies.json.

Requires the dev-only pip package `jplephem` and data/de440s.bsp.
Run:  python3 tools/gen_scenario.py [--epoch-jd 2451545.0]
"""
import argparse
import json
import math
import os
import sys

from jplephem.spk import SPK

J2000 = 2451545.0
KERNEL = 'data/de440s.bsp'
G = 6.6743e-11
EARTH_NAIF = 399
EARTH_RADIUS = 6371e3

# name -> (kernel file, naif id) for the optional --refit-moons path.
# The states come out relative to the same parent chain the kernel uses
# (de440s for the planets, the satellite kernel for the moon).
SATELLITE_KERNELS = {
    # de440s itself only has the planets; the moons need these (dev only):
    'mar097.bsp':  {'Phobos': 401, 'Deimos': 402},
    'sb441-n16.bsp': {'Ceres': 2000001, 'Vesta': 2000004},
    'jup344.bsp': {'Io': 501, 'Europa': 502, 'Ganymede': 503, 'Callisto': 504},
    'sat441.bsp': {'Mimas': 601, 'Enceladus': 602, 'Tethys': 603, 'Dione': 604,
                   'Rhea': 605, 'Titan': 606, 'Iapetus': 608},
    'ura111.bsp': {'Miranda': 705, 'Ariel': 701, 'Umbriel': 702, 'Titania': 703,
                   'Oberon': 704},
    'nep097.bsp': {'Triton': 801},
    'plu043.bsp': {'Charon': 901},
}


def ssb_state(k, naif, tdb_jd):
    """SSB position (km) / velocity (km/day), resolving the center chain."""
    for (c, t), seg in k.pairs.items():
        if t == naif:
            p, v = seg.compute_and_differentiate(tdb_jd)
            if c == 0:
                return p, v
            pc, vc = ssb_state(k, c, tdb_jd)
            return tuple(p[i] + pc[i] for i in range(3)), \
                   tuple(v[i] + vc[i] for i in range(3))
    raise KeyError(naif)


def state_m(k, naif, jd):
    p, v = ssb_state(k, naif, jd)
    return ([x * 1e3 for x in p], [x * 1e3 / 86400.0 for x in v])


def ship_leo(k, jd, alt, earth_mass):
    """Prograde circular LEO state around Earth (ICRF, m / m/s)."""
    R = EARTH_RADIUS + alt
    v_circ = (G * earth_mass / R) ** 0.5
    ep, ev = state_m(k, EARTH_NAIF, jd)
    return [ep[0] + R, ep[1], ep[2]], [ev[0], ev[1] + v_circ, ev[2]]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--epoch-jd', type=float, default=None,
                    help='TDB Julian date of sim time 0 (default: keep the '
                         'scenario value; J2000 = 2451545.0)')
    ap.add_argument('--refit-moons', action='store_true',
                    help='re-derive moon states from JPL satellite kernels '
                         '(dev only; requires the kernels in data/)')
    args = ap.parse_args()

    scenario_path = 'config/solar_system.json'
    scenario = json.load(open(scenario_path))
    epoch = args.epoch_jd if args.epoch_jd else scenario.get('epoch_jd', J2000)
    alt = scenario.get('ship_leo_altitude', 400e3)

    def resolve(p):
        return p if os.path.isabs(p) else \
            os.path.join(os.path.dirname(scenario_path), p)

    # The merged bodies file (planets + moons + full initial states) is the
    # shipped layout; planets.json / moons.json remain the generic-data masters.
    bodies = json.load(open(resolve(scenario['bodies'])))
    bodies_path = resolve(scenario['bodies'])
    moons_path = resolve(scenario.get('moons', 'config/moons.json'))
    moons = json.load(open(moons_path))
    earth = next(b for b in bodies['bodies'] if b['name'] == 'Earth')

    k = SPK.open(KERNEL)
    try:
        if args.refit_moons:
            for kernel_file, bodies_map in SATELLITE_KERNELS.items():
                kp = os.path.join('data', kernel_file)
                if not os.path.exists(kp):
                    print('skip --refit-moons: missing %s' % kp, file=sys.stderr)
                    continue
                sk = SPK.open(kp)
                try:
                    for name, naif in bodies_map.items():
                        p, v = state_m(sk, naif, epoch)
                        for coll in (bodies['bodies'], moons['bodies']):
                            for mb in coll:
                                if mb['name'] == name:
                                    mb['pos'] = p
                                    mb['vel'] = v
                                    break
                finally:
                    sk.close()
            json.dump(moons, open(moons_path, 'w'), indent=2)
            json.dump(bodies, open(bodies_path, 'w'), indent=1)
            print('wrote %s + %s (moons refit at JD %.1f)'
                  % (moons_path, bodies_path, epoch))

        sp, sv = ship_leo(k, epoch, alt, earth['mass'])
        scenario['epoch_jd'] = epoch
        scenario['ship']['pos'] = sp
        scenario['ship']['vel'] = sv
        json.dump(scenario, open(scenario_path, 'w'), indent=2)
        print('wrote %s (ship LEO r=%.1f km at JD %.1f)'
              % (scenario_path, EARTH_RADIUS / 1e3 + alt / 1e3, epoch))
    finally:
        k.close()


if __name__ == '__main__':
    main()
