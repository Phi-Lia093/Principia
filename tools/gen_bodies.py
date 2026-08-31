#!/usr/bin/env python3
"""Generate config/bodies.json - the merged, fully-stated body list.

The shipped scenario (config/solar_system.json) references "bodies":
"bodies.json", one file holding every non-ship body: the 11 planets / dwarf
planets (Sun .. Pluto) AND the 22 moons / asteroids.  Each entry keeps its
generic data (mass, radius, gravity model, atmosphere, ...) plus:

  "ephemeris": true  - the body's trajectory comes from the SPK kernel set at
                       runtime when available ...
  "naif_id"          - ... and the kernel is found by NAIF id.
  "pos"/"vel"        - the FULL initial state at the scenario epoch (J2000,
                       ICRS, m and m/s), restored from the upstream
                       sol_initial_state_jd_2451545_000000000.proto.txt.

Keeping the states in the config is what makes the INTEGRATOR FALLBACK work:
if a kernel is missing on disk or a warp leaves its time coverage, the body
simply drops the ephemeris flag and is numerically integrated from that state
(slow, but correct).  The generic data masters remain config/planets.json and
config/moons.json (this script only ADDS the states); run this again whenever
either master changes.

Usage:  tools/gen_bodies.py [proto_state_file]
        (default proto: ~/ref/astronomy/sol_initial_state_jd_2451545_000000000.proto.txt)
"""

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_PROTO = (Path.home() /
                 "ref/astronomy/sol_initial_state_jd_2451545_000000000.proto.txt")


def parse_proto(path: Path) -> dict:
    """Parse a Principia proto initial_state text file -> {name: (pos, vel)}.

    Values are ICRS, km and km/s; returns meters and m/s.
    """
    text = path.read_text()
    states = {}
    # Each body block: name : "X" ... x/y/z/vx/vy/vz lines (scientific strings).
    for block in re.finditer(
            r'body\s*\{.*?name\s*:\s*"([^"]+)".*?\}', text, re.DOTALL):
        name = block.group(1)
        num = re.compile(r'([+-]?[\d.eE+-]+)')
        nums = [float(m) for m in
                re.findall(r'\b([+-]?\d[\d.eE+-]*)', block.group(0))]
        # The 6 values of interest are the LAST six "numeric-string" fields of
        # the block (x, y, z, vx, vy, vz), each quoted like "+1.2e+03 km".
        fields = re.findall(r'\b([+-]?\d[\d.eE+-]*)\s+km\b', block.group(0))
        if len(fields) < 6:
            continue
        vals = [float(f) for f in fields[-6:]]
        pos = (vals[0] * 1e3, vals[1] * 1e3, vals[2] * 1e3)      # m
        vel = (vals[3] * 1e3, vals[4] * 1e3, vals[5] * 1e3)      # m/s
        states[name] = (pos, vel)
    return states


def main() -> int:
    proto_path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_PROTO
    if not proto_path.exists():
        print(f"gen_bodies: initial-state file not found: {proto_path}")
        return 1
    states = parse_proto(proto_path)
    if len(states) < 30:
        print(f"gen_bodies: only {len(states)} states parsed - aborting")
        return 1

    bodies = []
    for master in ("planets.json", "moons.json"):
        data = json.loads((ROOT / "config" / master).read_text())
        for entry in data["bodies"]:
            entry = dict(entry)
            name = entry["name"]
            if name in states:
                pos, vel = states[name]
                entry["pos"] = list(pos)
                entry["vel"] = list(vel)
            elif "pos" not in entry or "vel" not in entry:
                print(f"gen_bodies: WARNING {name}: no initial state available, "
                      f"keeping config values as-is")
            bodies.append(entry)

    out = ROOT / "config" / "bodies.json"
    out.write_text(json.dumps({"bodies": bodies}, indent=1) + "\n")
    print(f"gen_bodies: wrote {out} ({len(bodies)} bodies)")

    # Sanity: parent-child distance vs the known orbital radius.
    by_name = {b["name"]: b for b in bodies}
    def dist(a, b):
        p, q = by_name[a]["pos"], by_name[b]["pos"]
        return ((p[0]-q[0])**2 + (p[1]-q[1])**2 + (p[2]-q[2])**2) ** 0.5 / 1e3
    checks = [
        # (moon, parent, semi-major axis km, +/-fraction)
        ("Moon", "Earth", 384400, 0.07), ("Phobos", "Mars", 9376, 0.05),
        ("Deimos", "Mars", 23463, 0.05), ("Io", "Jupiter", 421800, 0.05),
        ("Europa", "Jupiter", 671100, 0.05), ("Ganymede", "Jupiter", 1070400, 0.05),
        ("Callisto", "Jupiter", 1882700, 0.05), ("Mimas", "Saturn", 185500, 0.05),
        ("Enceladus", "Saturn", 238000, 0.05), ("Tethys", "Saturn", 294700, 0.05),
        ("Dione", "Saturn", 377400, 0.05), ("Rhea", "Saturn", 527000, 0.05),
        ("Titan", "Saturn", 1222000, 0.05), ("Iapetus", "Saturn", 3561000, 0.05),
        ("Miranda", "Uranus", 129900, 0.05), ("Ariel", "Uranus", 190900, 0.05),
        ("Umbriel", "Uranus", 266000, 0.05), ("Titania", "Uranus", 436300, 0.05),
        ("Oberon", "Uranus", 583500, 0.05), ("Triton", "Neptune", 354800, 0.05),
        ("Charon", "Pluto", 19600, 0.05), ("Ceres", "Sun", 413e6, 0.25),
        ("Vesta", "Sun", 353e6, 0.25), ("Mercury", "Sun", 57.9e6, 0.25),
        ("Venus", "Sun", 108.2e6, 0.05), ("Earth", "Sun", 149.6e6, 0.05),
        ("Mars", "Sun", 227.9e6, 0.12), ("Jupiter", "Sun", 778.6e6, 0.08),
        ("Saturn", "Sun", 1433.5e6, 0.08), ("Uranus", "Sun", 2872.5e6, 0.08),
        ("Neptune", "Sun", 4495.1e6, 0.05), ("Pluto", "Sun", 5906e6, 0.30),
    ]
    bad = 0
    for moon, parent, expect_km, frac in checks:
        d = dist(moon, parent)
        ok = abs(d - expect_km) < frac * expect_km
        if not ok:
            bad += 1
            print(f"  SANITY FAIL: {moon}..{parent} = {d/1e3:.3f}e3 km "
                  f"(expected ~{expect_km/1e3:.1f}e3 km +- {frac:.0%})")
    if bad:
        print(f"gen_bodies: {bad} sanity checks failed")
        return 1
    print("gen_bodies: all parent-child distances sane")
    return 0


if __name__ == "__main__":
    sys.exit(main())
