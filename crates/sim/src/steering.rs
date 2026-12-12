//! M5.7 propulsion control: A.S.S. thrust-vector selection, engine mode and
//! RCS translation axes.
//!
//! There is deliberately **no attitude state**: the A.S.S. target *is* the main
//! engine thrust direction.  Selecting a new target changes the thrust vector
//! immediately (also mid-burn).  RCS is a separate translation mode whose six
//! axes follow the current coordinate frame (default: local orbital frame),
//! never a spacecraft body attitude.

use crate::flight::{self, PlanNode, V3};
use crate::Simulation;

/// Main engine / RCS mode.  The two are mutually exclusive, like the legacy
/// game (`R` toggles).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum EngineMode {
    #[default]
    Main,
    Rcs,
}

/// A.S.S. target.  `Off` clears the thrust direction and forces the main engine
/// throttle to zero.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum AssTarget {
    #[default]
    Off,
    Prograde,
    Retrograde,
    NormalPlus,
    NormalMinus,
    RadialPlus,
    RadialMinus,
    /// Direction of the next plan node's resolved Δv (live TNB resolution).
    Node,
    /// Toward a celestial body index.
    Target(i32),
    /// Explicit unit vector in HCI.
    Custom(V3),
}

impl AssTarget {
    pub fn is_off(self) -> bool {
        self == Self::Off
    }
}

/// Which coordinate frame the RCS six axes use.  `LocalOrbital` is the legacy
/// prograde/normal/radial frame; `DisplayFrame` follows the current navigation
/// frame (`ECI`/`ECEF`/...).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum RcsFrame {
    #[default]
    LocalOrbital,
    DisplayFrame,
}

/// Orbital basis around the current central body:
/// `x = prograde`, `y = orbit normal`, `z = radial out`.
pub fn orbital_basis(sim: &Simulation) -> Option<[V3; 3]> {
    let st = sim.state();
    let central = sim.central_body();
    if central < 0 {
        return None;
    }
    let (cp, cv) = sim.body_state(central, st.t).ok()?;
    let r = flight::vsub(st.pos, cp);
    let v = flight::vsub(st.vel, cv);
    let rn = flight::norm(r);
    if rn < 1.0 {
        return None;
    }
    let x = flight::normalize(v);
    let h = flight::cross(r, v);
    let y = flight::normalize(h);
    let z = flight::normalize(r);
    if flight::norm(x) < 0.5 || flight::norm(y) < 0.5 {
        return None;
    }
    Some([x, y, z])
}

/// Resolve an A.S.S. direction to a world-space unit vector.
///
/// `node` is the next unexecuted node (needed for `AssTarget::Node`).  The
/// target is evaluated from the **live** state each call.
pub fn resolve_target(sim: &Simulation, target: AssTarget, node: Option<&PlanNode>) -> Option<V3> {
    let st = sim.state();
    match target {
        AssTarget::Off => None,
        AssTarget::Custom(v) => {
            let n = flight::norm(v);
            if n > 1e-12 {
                Some(flight::vscale(v, 1.0 / n))
            } else {
                None
            }
        }
        AssTarget::Target(body) => {
            if body < 0 || body >= sim.ship_body() {
                return None;
            }
            let (bp, _) = sim.body_state(body, st.t).ok()?;
            let d = flight::vsub(bp, st.pos);
            let n = flight::norm(d);
            if n > 1e-9 {
                Some(flight::vscale(d, 1.0 / n))
            } else {
                None
            }
        }
        AssTarget::Node => {
            let mut n = node?.clone();
            if !flight::resolve_node(sim, &mut n) {
                return None;
            }
            let d = n.resolved_dv;
            let len = flight::norm(d);
            if len > 1e-12 {
                Some(flight::vscale(d, 1.0 / len))
            } else {
                None
            }
        }
        _ => {
            let [prograde, normal, radial] = orbital_basis(sim)?;
            Some(match target {
                AssTarget::Prograde => prograde,
                AssTarget::Retrograde => flight::vscale(prograde, -1.0),
                AssTarget::NormalPlus => normal,
                AssTarget::NormalMinus => flight::vscale(normal, -1.0),
                AssTarget::RadialPlus => radial,
                AssTarget::RadialMinus => flight::vscale(radial, -1.0),
                _ => return None,
            })
        }
    }
}

/// Six RCS translation axes in world space, ordered
/// `+X, -X, +Y, -Y, +Z, -Z`.
pub fn rcs_axes(sim: &Simulation, frame: RcsFrame, display_frame: &str) -> Option<[V3; 6]> {
    let [x, y, z] = match frame {
        RcsFrame::LocalOrbital => orbital_basis(sim)?,
        RcsFrame::DisplayFrame => {
            let f = crate::frames::frame_transform(sim, display_frame, sim.state().t)?;
            // Rows are world->frame; columns are the frame axes in world.
            [
                [f.rows[0][0], f.rows[1][0], f.rows[2][0]],
                [f.rows[0][1], f.rows[1][1], f.rows[2][1]],
                [f.rows[0][2], f.rows[1][2], f.rows[2][2]],
            ]
        }
    };
    Some([
        x,
        flight::vscale(x, -1.0),
        y,
        flight::vscale(y, -1.0),
        z,
        flight::vscale(z, -1.0),
    ])
}

/// Net RCS acceleration vector in world space from six booleans.
pub fn rcs_acceleration(
    sim: &Simulation,
    frame: RcsFrame,
    display_frame: &str,
    keys: [bool; 6],
) -> Option<V3> {
    let axes = rcs_axes(sim, frame, display_frame)?;
    let mass = sim.ship_visual().mass;
    if mass <= 0.0 || sim.ship_visual().rcs_thrust <= 0.0 {
        return None;
    }
    let mut dir = [0.0; 3];
    for (i, pressed) in keys.iter().enumerate() {
        if *pressed {
            dir = flight::vadd(dir, axes[i]);
        }
    }
    let n = flight::norm(dir);
    if n < 1e-12 {
        return None;
    }
    let accel = sim.ship_visual().rcs_thrust / mass;
    Some(flight::vscale(dir, accel))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn target_enum_off_is_default() {
        assert!(AssTarget::default().is_off());
        assert!(!AssTarget::Prograde.is_off());
    }

    #[test]
    fn rcs_frame_is_local_orbital_by_default() {
        assert_eq!(RcsFrame::default(), RcsFrame::LocalOrbital);
        assert_eq!(EngineMode::default(), EngineMode::Main);
    }
}
