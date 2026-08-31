#!/usr/bin/env python3
"""Generate a flat legacy-format config (a "bodies" array) - a small toy n-body
system (Sun + 4 planets + Moon + Ship on circular ecliptic orbits).

DEPRECATED: the shipped config/solar_system.json now loads the merged
config/bodies.json (planets.json + moons.json generic data + every body's full
J2000 initial state from the upstream sol_initial_state_jd_2451545_*.proto.txt,
see tools/gen_bodies.py).  The loader still accepts the old flat "bodies"
array for backward compatibility, which is what this script emits; running it
overwrites the real scenario, so probably not what you want.  Kept only as a
reference for building minimal test scenarios.

Units are SI (m, kg, s). Run:  python3 tools/gen_initial_state.py
"""
import json, math, sys

G = 6.67430e-11
M_SUN = 1.989e30
M_EARTH = 5.9722e24

def circular_orbit(central_mu, a, theta):
    """pos/vel for a circular orbit of semi-major axis a around a body with mu=G*M."""
    v = math.sqrt(central_mu / a)
    return (
        [a * math.cos(theta), a * math.sin(theta), 0.0],
        [v * -math.sin(theta), v * math.cos(theta), 0.0],
    )

def add(pa, pb):
    return [pa[0] + pb[0], pa[1] + pb[1], pa[2] + pb[2]]

def sub(pa, pb):
    return [pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2]]

def tilt(vec, inc_deg):
    """Rotate a (x,y,0) vector out of the ecliptic plane about the x-axis."""
    inc = math.radians(inc_deg)
    x, y, z = vec
    c, s = math.cos(inc), math.sin(inc)
    return [x, y * c - z * s, y * s + z * c]

# (name, mass kg, radius m, sma m, theta rad, inclination deg, color)
planets = [
    ("Mercury", 3.3011e23, 2.4397e6, 57.909e9, 0.6,  7.0, [0.70, 0.70, 0.72]),
    ("Venus",   4.8675e24, 6.0518e6, 108.209e9, 1.8, 3.4, [0.90, 0.75, 0.40]),
    ("Earth",   5.9722e24, 6.3710e6, 149.598e9, 0.0, 0.0, [0.25, 0.55, 0.95]),
    ("Mars",    6.4171e23, 3.3895e6, 227.956e9, 3.4, 1.8, [0.90, 0.40, 0.30]),
]

bodies = [
    {
        "name": "Sun",
        "type": "star",
        "mass": M_SUN,
        "radius": 6.9634e8,
        "pos": [0.0, 0.0, 0.0],
        "vel": [0.0, 0.0, 0.0],
        "color": [1.0, 0.85, 0.35],
    }
]

earth_pos = earth_vel = None
for name, mass, radius, sma, theta, inc, color in planets:
    mu = G * M_SUN
    pos, vel = circular_orbit(mu, sma, theta)
    if inc > 0:
        pos = tilt(pos, inc)
        vel = tilt(vel, inc)
    bodies.append({
        "name": name, "type": "planet",
        "mass": mass, "radius": radius,
        "pos": pos, "vel": vel, "color": color,
    })
    if name == "Earth":
        earth_pos, earth_vel = pos, vel

# Moon around Earth (slightly inclined so the 3D view has depth)
a_moon = 384.4e6
v_moon = math.sqrt(G * M_EARTH / a_moon)
m_theta = 2.1
moon_rel = [a_moon * math.cos(m_theta), a_moon * math.sin(m_theta), 0.0]
moon_vel_rel = [v_moon * -math.sin(m_theta), v_moon * math.cos(m_theta), 0.0]
moon_pos = add(earth_pos, tilt(moon_rel, 5.1))
moon_vel = add(earth_vel, tilt(moon_vel_rel, 5.1))
bodies.append({
    "name": "Moon", "type": "planet",
    "mass": 7.342e22, "radius": 1.7374e6,
    "pos": moon_pos, "vel": moon_vel, "color": [0.85, 0.85, 0.85],
})

# Player ship in circular orbit around Earth at 7500 km
a_ship = 7.5e6
v_ship = math.sqrt(G * M_EARTH / a_ship)
ship_pos = add(earth_pos, [a_ship, 0.0, 0.0])
ship_vel = add(earth_vel, [0.0, v_ship, 0.0])
bodies.append({
    "name": "Ship", "type": "ship",
    "mass": 5000.0, "radius": 2.0,
    "pos": ship_pos, "vel": ship_vel, "color": [0.35, 0.85, 1.0],
})

config = {
    "G": G,
    "integrator": {"rtol": 1e-10, "atol_pos": 1.0, "atol_vel": 1e-3, "h_initial": 60.0,
                   "h_max": 100.0, "trail_dt_min": 100.0, "trail_dt_pow": 0.85},
    "view": {
        "horizon_seconds": 90 * 86400,
        "warp_rates": [0, 10, 100, 1000, 10000, 100000, 1000000, 10000000],
        "dv_increment": 10.0,
    },
    "input": {
        # Intuitive orbit: drag right -> scene rotates right (set false to invert).
        "orbit_invert_x": True,
        "orbit_invert_y": True,
        "orbit_sensitivity": 0.006,
        "wheel_zoom_factor": 1.25,
    },
    "bodies": bodies,
}

out = "config/solar_system.json"
with open(out, "w") as f:
    json.dump(config, f, indent=2)
    f.write("\n")
print(f"wrote {out}: {len(bodies)} bodies")
