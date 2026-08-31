#!/usr/bin/env python3
"""Expand config/planets.json and config/moons.json with the spherical-harmonic
gravity model from sol_gravity_model.cfg (a KSP/RSS-style file).

For every body that matches by name it writes:
  gm            gravitational parameter (m^3/s^2; overrides G*mass)
  ref_radius    reference radius for the harmonics (m)
  pole_ra_deg, pole_dec_deg   rotation axis (deg, ecliptic frame)
  ref_angle_deg               prime-meridian angle W0 at the reference instant
  spin_deg_per_day            sidereal rotation rate
  ref_epoch_jd                reference instant (JD)
  n_harm, harmonics           fully-normalized Cbar/Sbar coefficients,
                              flat triangular index n(n+1)/2 + m - 3 (n>=2),
                              as [C,S,C,S,...].  Bodies whose cfg rows use the
                              unnormalized `j` (Jupiter, Saturn, Neptune,
                              Uranus) or the `j2` shorthand (Sun, Vesta) are
                              converted: Cbar_n0 = -J_n/sqrt(2n+1).

Run:  python3 tools/gen_gravity_model.py [cfg_path]
"""
import json, math, re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CFG = Path(sys.argv[1]).expanduser() if len(sys.argv) > 1 else Path.home() / 'sol_gravity_model.cfg'


def parse_cfg(text):
    """Minimal KEY=VALUE / { } parser for the KSP module-manager subset."""
    toks = []
    for raw in text.splitlines():
        s = raw.split('#', 1)[0].strip()
        if not s:
            continue
        while s:
            if s.endswith('{') or s.endswith('}'):
                ch = s[-1]
                core = s[:-1].strip()
                if core:
                    toks.append(core)
                toks.append(ch)
                s = ''
            elif s.startswith('{') or s.startswith('}'):
                toks.append(s[0])
                s = s[1:].strip()
            else:
                toks.append(s)
                s = ''
    root = {}
    stack = [root]
    cur = None
    for t in toks:
        if t == '{':
            new = {}
            if cur is None:
                cur = '__anon__'
            if cur in stack[-1]:
                ex = stack[-1][cur]
                if isinstance(ex, list):
                    ex.append(new)
                else:
                    stack[-1][cur] = [ex, new]
            else:
                stack[-1][cur] = new
            stack.append(new)
            cur = None
        elif t == '}':
            stack.pop()
            cur = None
        elif '=' in t:
            k, _, v = t.partition('=')
            k = k.strip()
            v = v.strip()
            d = stack[-1]
            if k in d:
                if isinstance(d[k], list):
                    d[k].append(v)
                else:
                    d[k] = [d[k], v]
            else:
                d[k] = v
            cur = k
        else:
            cur = t
    return root


def num(v):
    return float(v.replace('+', '').replace('deg', '').replace('d', '')
                  .replace('km^3/s^2', '').replace('km', '').replace('m', '')
                  .replace('/', '').strip())


def unit(v, text):
    return 'm' in text and 'km' not in text


def main():
    root = parse_cfg(CFG.read_text())
    key = [k for k in root if k.startswith('principia_gravity')]
    if not key:
        sys.exit('no principia_gravity_model section')
    bodies = root[key[0]]['body']
    if isinstance(bodies, dict):
        bodies = [bodies]

    models = {}
    for b in bodies:
        name = b['name']
        if 'gravitational_parameter' not in b:
            continue
        gm = num(b['gravitational_parameter']) * 1e9   # km^3/s^2 -> m^3/s^2
        rr = 0.0
        if 'reference_radius' in b:
            t = b['reference_radius']
            rr = num(t) * (1e3 if 'km' in t else 1.0)
        pole_ra = num(b.get('axis_right_ascension', '0'))
        pole_dec = num(b.get('axis_declination', '0'))
        ref_angle = num(b.get('reference_angle', '0'))
        spin = num(b.get('angular_frequency', '0'))
        t0 = b.get('reference_instant', 'JD2451545.0')
        jd = float(t0.replace('JD', ''))

        # Harmonic rows.
        rows = b.get('geopotential_row')
        if isinstance(rows, dict):
            rows = [rows]
        tri = {}
        nmax = 0
        if rows:
            for r in rows:
                n = int(num(str(r['degree'])))
                cols = r.get('geopotential_column')
                if isinstance(cols, dict):
                    cols = [cols]
                for c in cols:
                    m = int(num(str(c['order'])))
                    s = num(str(c.get('sin', '0')))
                    if 'cos' in c:
                        cbar = num(str(c['cos']))
                    elif 'j' in c:
                        # unnormalized zonal J_n -> Cbar_n0 = -J_n/sqrt(2n+1)
                        cbar = -num(str(c['j'])) / math.sqrt(2 * n + 1)
                        m = 0
                    else:
                        continue
                    tri[(n, m)] = (cbar, s)
                    if n > nmax:
                        nmax = n
        # `j2` shorthand (Sun, Vesta) -> degree 2 order 0.
        if 'j2' in b:
            j2 = num(str(b['j2']))
            tri[(2, 0)] = (-j2 / math.sqrt(5), 0.0)
            if nmax < 2:
                nmax = 2

        if nmax >= 2:
            ncoef = ((nmax + 1) * (nmax + 2)) // 2 - 3
            harm = [0.0] * (2 * ncoef)
            for (n, m), (cbar, s) in tri.items():
                if n < 2 or n > nmax or m > n:
                    continue
                idx = n * (n + 1) // 2 + m - 3
                harm[2 * idx] = cbar
                harm[2 * idx + 1] = s
        else:
            nmax = 0
            harm = []

        models[name] = dict(
            gm=gm, ref_radius=rr,
            pole_ra_deg=pole_ra, pole_dec_deg=pole_dec,
            ref_angle_deg=ref_angle, spin_deg_per_day=spin,
            ref_epoch_jd=jd, n_harm=nmax, harmonics=harm,
        )

    for fname in ('config/planets.json', 'config/moons.json'):
        path = ROOT / fname
        data = json.loads(path.read_text())
        added = 0
        for b in data['bodies']:
            m = models.get(b['name'])
            if not m:
                print(f'{fname}: {b["name"]}: no gravity model (skipped)')
                continue
            b['gm'] = m['gm']
            b['ref_radius'] = m['ref_radius']
            b['pole_ra_deg'] = m['pole_ra_deg']
            b['pole_dec_deg'] = m['pole_dec_deg']
            b['ref_angle_deg'] = m['ref_angle_deg']
            b['spin_deg_per_day'] = m['spin_deg_per_day']
            b['ref_epoch_jd'] = m['ref_epoch_jd']
            if m['n_harm'] >= 2:
                b['n_harm'] = m['n_harm']
                b['harmonics'] = m['harmonics']
            added += 1
        # preserve 2-space indent (existing style)
        path.write_text(json.dumps(data, indent=2) + '\n')
        print(f'{fname}: expanded {added} bodies')

    # Refresh the shipped merged list (bodies.json) so it picks up the
    # expanded masters.  Requires the upstream initial-state file (default
    # ~/ref/astronomy/sol_initial_state_jd_2451545_000000000.proto.txt).
    gen = ROOT / 'tools' / 'gen_bodies.py'
    if gen.exists():
        import subprocess
        r = subprocess.run([sys.executable, str(gen)])
        if r.returncode != 0:
            print('WARNING: bodies.json not regenerated (gen_bodies.py failed); '
                  're-run it after installing the initial-state file')
    else:
        print('WARNING: tools/gen_bodies.py missing; bodies.json not refreshed')


if __name__ == '__main__':
    main()
