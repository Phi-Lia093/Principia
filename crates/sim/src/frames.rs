//! Reference-frame plumbing for the app/HUD: builds `principia_astro` frame
//! inputs from the live ephemeris and applies the transform.  The math itself
//! lives in `principia-astro`; this module only indexes bodies by name.

use principia_astro::frames::{
    try_frame_basis, try_transform, FrameBodies, FrameKind, SpinModel, State,
};

use crate::Simulation;

/// A precomputed affine frame transform: `frame = rows * (world - origin)`.
#[derive(Clone, Copy, Debug)]
pub struct FrameTransform {
    pub origin: [f64; 3],
    /// Rows are the world->frame basis (row-major).
    pub rows: [[f64; 3]; 3],
}

impl FrameTransform {
    pub fn identity() -> Self {
        Self {
            origin: [0.0; 3],
            rows: [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]],
        }
    }

    pub fn apply(&self, world: [f64; 3]) -> [f64; 3] {
        let d = [
            world[0] - self.origin[0],
            world[1] - self.origin[1],
            world[2] - self.origin[2],
        ];
        [
            self.rows[0][0] * d[0] + self.rows[0][1] * d[1] + self.rows[0][2] * d[2],
            self.rows[1][0] * d[0] + self.rows[1][1] * d[1] + self.rows[1][2] * d[2],
            self.rows[2][0] * d[0] + self.rows[2][1] * d[1] + self.rows[2][2] * d[2],
        ]
    }
}

/// Precompute a frame's basis once (for transforming many trail points).
pub fn frame_transform(sim: &Simulation, name: &str, t: f64) -> Option<FrameTransform> {
    let kind = frame_kind(name)?;
    if kind == FrameKind::Hci {
        return Some(FrameTransform::identity());
    }
    let bodies = frame_bodies(sim, name, t)?;
    let (origin, rows) = try_frame_basis(kind, &bodies)?;
    let rows = rows.rows;
    Some(FrameTransform { origin, rows })
}

/// Map a UI frame name to an astro frame kind.
pub fn frame_kind(name: &str) -> Option<FrameKind> {
    match name {
        "HCI" => Some(FrameKind::Hci),
        "ECI" => Some(FrameKind::Eci),
        "ECEF" => Some(FrameKind::Ecef),
        "MCI" => Some(FrameKind::BodyInertial),
        "MEO" => Some(FrameKind::MoonEarthOrbit),
        "SEL1" => Some(FrameKind::SunEarthL1),
        "SEL2" => Some(FrameKind::SunEarthL2),
        "SEL3" => Some(FrameKind::SunEarthL3),
        "SEL4" => Some(FrameKind::SunEarthL4),
        "SEL5" => Some(FrameKind::SunEarthL5),
        _ => None,
    }
}

fn state_at(sim: &Simulation, body: i32, t: f64) -> Option<State> {
    let (pos, vel) = sim.body_state(body, t).ok()?;
    Some(State::new(pos, vel))
}

fn index_of(sim: &Simulation, name: &str) -> Option<i32> {
    sim.bodies()
        .iter()
        .position(|b| b.name == name)
        .map(|i| i as i32)
}

/// Build the astro frame inputs at time `t` for a UI frame name.
pub fn frame_bodies(sim: &Simulation, name: &str, t: f64) -> Option<FrameBodies> {
    let kind = frame_kind(name)?;
    let earth = index_of(sim, "Earth");
    let moon = index_of(sim, "Moon");
    let sun = index_of(sim, "Sun");
    let mut bodies = FrameBodies {
        time_s: t,
        ..FrameBodies::default()
    };
    match kind {
        FrameKind::Hci => {}
        FrameKind::Eci | FrameKind::Ecef => {
            let e = earth?;
            bodies.center = state_at(sim, e, t)?;
            bodies.spin = sim.bodies()[e as usize]
                .spin
                .or_else(|| synchronous_spin(sim, e, sun));
        }
        FrameKind::BodyInertial | FrameKind::BodyFixed => {
            let m = moon?;
            bodies.center = state_at(sim, m, t)?;
            bodies.parent = earth.and_then(|e| state_at(sim, e, t));
            bodies.spin = sim.bodies()[m as usize]
                .spin
                .or_else(|| synchronous_spin(sim, m, earth));
        }
        FrameKind::Orbital | FrameKind::MoonEarthOrbit => {
            let m = moon?;
            let e = earth?;
            bodies.center = state_at(sim, m, t)?;
            bodies.parent = Some(state_at(sim, e, t)?);
            bodies.orbit_mu = sim.body_mu(e) + sim.body_mu(m);
        }
        FrameKind::SunEarthL1
        | FrameKind::SunEarthL2
        | FrameKind::SunEarthL3
        | FrameKind::SunEarthL4
        | FrameKind::SunEarthL5 => {
            let s = sun?;
            let e = earth?;
            bodies.sun = state_at(sim, s, t)?;
            bodies.earth = state_at(sim, e, t)?;
            let ms = sim.bodies()[s as usize].mass;
            let me = sim.bodies()[e as usize].mass;
            bodies.lagrange_mu = me / (ms + me);
        }
    }
    Some(bodies)
}

fn synchronous_spin(sim: &Simulation, body: i32, parent: Option<i32>) -> Option<SpinModel> {
    let parent = parent?;
    let (p, v) = sim.body_state(body, 0.0).ok()?;
    let (pp, pv) = sim.body_state(parent, 0.0).ok()?;
    let r = [p[0] - pp[0], p[1] - pp[1], p[2] - pp[2]];
    let rv = [v[0] - pv[0], v[1] - pv[1], v[2] - pv[2]];
    let r2 = r[0] * r[0] + r[1] * r[1] + r[2] * r[2];
    if r2 < 1e-9 {
        return None;
    }
    let h = [
        r[1] * rv[2] - r[2] * rv[1],
        r[2] * rv[0] - r[0] * rv[2],
        r[0] * rv[1] - r[1] * rv[0],
    ];
    let hn = (h[0] * h[0] + h[1] * h[1] + h[2] * h[2]).sqrt();
    if hn < 1e-12 {
        return None;
    }
    Some(SpinModel {
        pole: [h[0] / hn, h[1] / hn, h[2] / hn],
        w0: 0.0,
        spin: hn / r2,
        ref_epoch_s: 0.0,
    })
}

/// Transform a world position into the named frame at time `t`.
pub fn transform(sim: &Simulation, name: &str, world: [f64; 3], t: f64) -> [f64; 3] {
    let Some(kind) = frame_kind(name) else {
        return world;
    };
    if kind == FrameKind::Hci {
        return world;
    }
    let Some(bodies) = frame_bodies(sim, name, t) else {
        return world;
    };
    try_transform(kind, world, &bodies).unwrap_or(world)
}

/// Position of a body in the named frame at time `t`.
pub fn body_position(sim: &Simulation, name: &str, body: i32, t: f64) -> Option<[f64; 3]> {
    let (p, _) = sim.body_state(body, t).ok()?;
    Some(transform(sim, name, p, t))
}
