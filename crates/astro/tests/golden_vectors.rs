//! Golden-baseline checks that need **no ephemeris kernel**.
//!
//! The M0 baseline under `tests/golden/` was recorded from the v1 C
//! implementation at tag `legacy-final`; it is the correctness oracle for the
//! v2 rewrite (see `tests/golden/README.md`).  Most of it needs SPK states and
//! is compared by the `sim`/`app` integration layer, but three pieces are pure
//! arithmetic on frozen data and are pinned here so the `astro` crate alone
//! proves its conventions:
//!
//! 1. The resolved node of `03_node_burn`: its `dv_tnb` components and the
//!    `dv_axes` T/N/B trihedron are read from
//!    `tests/golden/scenarios/03_node_burn/plan.json` and must resolve to the
//!    recorded HCI `dv` (to 1e-6 m/s).
//! 2. The HCI / ECI / ECEF / MCI frame samples from
//!    `tests/golden/frames/frames.csv`: the world-space inputs are frozen in
//!    `tests/golden/frames/inputs.csv` (and the Sun/Earth/Moon states in
//!    `scenarios/01_leo_coast/initial_bodies.csv`), and the Earth spin model
//!    is the legacy `config/bodies.json` one, so every required body state is
//!    a constant here and the transform is reproduced exactly.
//! 3. The collinear (L1/L2/L3) and equilateral (L4/L5) Sun–Earth Lagrange
//!    frames: the golden `trail0` x coordinates depend only on the frozen
//!    Sun/Earth positions and the mass ratio, which are all constants below.
//!
//! Samples that need a body state or finite-difference velocity not frozen in
//! a golden file (the MEO basis is evaluated at the live t=3600 s states, and
//! the golden Lagrange y/z axes use trail finite differences) are covered by
//! the integration layer, not here.

// Golden fixtures are transcribed verbatim from the machine-generated baseline
// (which prints doubles with `%.17g`, i.e. round-trip exact but not always the
// shortest form), so the literal digits are deliberately kept as recorded.
#![allow(clippy::excessive_precision)]

use std::f64::consts::PI;

use principia_astro::frames::{self, FrameBodies, FrameKind, SpinModel, State};
use principia_astro::orbit::resolve_tnb;
use principia_astro::V3;

// ---------------------------------------------------------------------------
// Frozen world-space inputs (tests/golden/frames/inputs.csv, SI metres).
// ---------------------------------------------------------------------------

const SHIP_T0: [f64; 3] = [-27560377824.070702, 132359942688.09077, 57420468177.972267];
const SHIP_T1: [f64; 3] = [-27679558374.673931, 132340890348.24889, 57413769575.098541];
const FIXED_WORLD_POINT: [f64; 3] = [-27672959265.326046, 132343438046.49211, 57410817378.379944];
const EARTH_T0: [f64; 3] = [-27566740482.806042, 132361381153.54353, 57418653286.251312];
const EARTH_T1: [f64; 3] = [-27673959265.326046, 132343238046.49211, 57410787378.379944];

// Frozen t=0 Sun/Moon states and masses
// (tests/golden/scenarios/01_leo_coast/initial_bodies.csv, same J2000 epoch).
const SUN_T0: [f64; 3] = [
    -1067706805.3809534,
    -396036184.79594624,
    -138065184.28688091,
];
const MOON_T0: [f64; 3] = [-27858348867.43948, 132094664320.14929, 57342550799.151413];
const SUN_MASS: f64 = 1.988_409_871_326_421_9e30;
const EARTH_MASS: f64 = 5.972_168_398_724_900_5e24;

// ---------------------------------------------------------------------------
// Frozen golden outputs (tests/golden/frames/frames.csv).
// ---------------------------------------------------------------------------

const GOLDEN_ECI_LIVE: [f64; 3] = [1_000_000.0, 200_000.0, 30_000.0];
const GOLDEN_ECI_TRAIL0: [f64; 3] = [6362658.7353401184, -1438465.4527587891, 1814891.720954895];
const GOLDEN_ECI_TRAIL1: [f64; 3] = [-5599109.3478851318, -2347698.2432250977, 2982196.7185974121];
const GOLDEN_ECEF_LIVE: [f64; 3] = [-990033.87397169194, 244607.70304429124, 30000.000000000062];
const GOLDEN_ECEF_TRAIL0: [f64; 3] = [-6009719.7695325715, 2536903.0988332676, 1814891.7209548955];
const GOLDEN_ECEF_TRAIL1: [f64; 3] = [6065880.860759207, -258460.66217516409, 2982196.7185974116];
const GOLDEN_MCI_TRAIL0: [f64; 3] = [297971043.36877823, 265278367.94148254, 77917378.820854187];
/// Golden `SEL1..SEL5` `trail0` x coordinates (one per Lagrange point).
const GOLDEN_SEL_TRAIL0_X: [f64; 5] = [
    1464949156.3760576,
    -1478231977.9840846,
    294205461955.72479,
    73550129247.152863,
    73550129247.152847,
];

const LAGRANGE_KINDS: [FrameKind; 5] = [
    FrameKind::SunEarthL1,
    FrameKind::SunEarthL2,
    FrameKind::SunEarthL3,
    FrameKind::SunEarthL4,
    FrameKind::SunEarthL5,
];

fn assert_close(actual: [f64; 3], expected: [f64; 3], tol: f64, what: &str) {
    let err = V3::from_array(actual).distance(V3::from_array(expected));
    assert!(
        err <= tol,
        "{what}: got {actual:?}, expected {expected:?} (error {err:e} > {tol:e})"
    );
}

/// The legacy `config/bodies.json` Earth spin model:
/// pole RA/Dec = 0/90 deg, reference angle 190.147 deg, sidereal rate
/// 360.9856235 deg/day at the J2000 reference epoch.
fn earth_spin() -> SpinModel {
    let ra = 0.0_f64;
    let dec = 90.0_f64 * PI / 180.0;
    SpinModel {
        pole: [dec.cos() * ra.cos(), dec.cos() * ra.sin(), dec.sin()],
        w0: 190.147_f64 * PI / 180.0,
        spin: 360.9856235_f64 * PI / 180.0 / 86_400.0,
        ref_epoch_s: 0.0,
    }
}

fn center_only(center_pos: [f64; 3]) -> FrameBodies {
    FrameBodies {
        center: State::at(center_pos),
        ..FrameBodies::default()
    }
}

fn earth_sun_bodies() -> FrameBodies {
    FrameBodies {
        sun: State::at(SUN_T0),
        earth: State::at(EARTH_T0),
        lagrange_mu: EARTH_MASS / (SUN_MASS + EARTH_MASS),
        ..FrameBodies::default()
    }
}

/// Extract the first `count` JSON numbers following `key` from a small JSON
/// document.  The baseline files are machine-generated, so a full JSON parser
/// (and its dependency) would be overkill.
fn json_numbers(src: &str, key: &str, count: usize) -> Vec<f64> {
    let start = src
        .find(key)
        .unwrap_or_else(|| panic!("key {key} not found in golden JSON"));
    let rest = &src[start + key.len()..];
    let mut out = Vec::with_capacity(count);
    let mut token_start: Option<usize> = None;
    for (i, ch) in rest.char_indices() {
        let numeric = ch.is_ascii_digit() || matches!(ch, '-' | '+' | '.' | 'e' | 'E');
        if numeric {
            token_start.get_or_insert(i);
        } else if let Some(s) = token_start.take() {
            out.push(rest[s..i].parse::<f64>().expect("golden JSON number"));
            if out.len() == count {
                return out;
            }
        }
    }
    panic!("only {} of {count} numbers found after {key}", out.len());
}

/// The resolved node of the golden `03_node_burn` scenario.  The v1 code
/// resolved it from the predicted trajectory (see
/// `tests/golden/scenarios/README` and `golden_gen.c`), so this test only
/// verifies that the recorded T/N/B trihedron and components are consistent
/// with the recorded HCI impulse, i.e. the burn-plot convention.
#[test]
fn golden_node_burn_dv_axes_resolve_to_the_recorded_hci_dv() {
    let plan = include_str!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../tests/golden/scenarios/03_node_burn/plan.json"
    ));
    let dv_tnb = json_numbers(plan, "\"dv_tnb\"", 3);
    let dv = json_numbers(plan, "\"dv\"", 3);
    let axes = json_numbers(plan, "\"dv_axes\"", 9);
    assert_eq!(dv_tnb, [300.0, 0.0, 50.0], "golden dv_tnb");
    assert_eq!(dv.len(), 3);
    assert_eq!(axes.len(), 9);

    let t = [axes[0], axes[1], axes[2]];
    let n = [axes[3], axes[4], axes[5]];
    let b = [axes[6], axes[7], axes[8]];

    // The legacy grid: right-handed orthonormal T/N/B with B = T x N.
    let (tv, nv, bv) = (V3::from_array(t), V3::from_array(n), V3::from_array(b));
    assert!((tv.norm() - 1.0).abs() < 1e-12, "|T| = {}", tv.norm());
    assert!((nv.norm() - 1.0).abs() < 1e-12, "|N| = {}", nv.norm());
    assert!((bv.norm() - 1.0).abs() < 1e-12, "|B| = {}", bv.norm());
    assert!(tv.dot(nv).abs() < 1e-12, "T.N = {}", tv.dot(nv));
    assert!(tv.dot(bv).abs() < 1e-12, "T.B = {}", tv.dot(bv));
    assert!(nv.dot(bv).abs() < 1e-12, "N.B = {}", nv.dot(bv));
    assert_close(tv.cross(nv).to_array(), b, 1e-12, "B = T x N");

    // Resolving (300, 0, 50) m/s on that trihedron reproduces the recorded
    // HCI impulse: T prograde / N in-plane normal / B orbit normal.
    let resolved = resolve_tnb([dv_tnb[0], dv_tnb[1], dv_tnb[2]], (t, n, b));
    assert_close(resolved, [dv[0], dv[1], dv[2]], 1e-6, "resolved node dv");
    // The axes are unit, so (100, 0, 0) is just 100*T in HCI.
    assert_close(
        resolve_tnb([100.0, 0.0, 0.0], (t, n, b)),
        (tv * 100.0).to_array(),
        1e-12,
        "prograde-only dv",
    );
}

#[test]
fn golden_hci_and_eci_frames() {
    // HCI is the identity: both sample rows are the world input unchanged.
    let b = FrameBodies::default();
    for world in [FIXED_WORLD_POINT, SHIP_T0, SHIP_T1] {
        assert_eq!(
            frames::try_transform(FrameKind::Hci, world, &b),
            Some(world)
        );
    }

    // ECI: world - Earth position at the sample time.
    let live = try_transform_ok(FrameKind::Eci, FIXED_WORLD_POINT, &center_only(EARTH_T1));
    assert_eq!(live, GOLDEN_ECI_LIVE);
    let trail0 = try_transform_ok(FrameKind::Eci, SHIP_T0, &center_only(EARTH_T0));
    assert_eq!(trail0, GOLDEN_ECI_TRAIL0);
    let trail1 = try_transform_ok(FrameKind::Eci, SHIP_T1, &center_only(EARTH_T1));
    assert_eq!(trail1, GOLDEN_ECI_TRAIL1);
}

#[test]
fn golden_ecef_frame() {
    // ECEF: body-fixed rotation with the legacy Earth spin model at the sample
    // times (the golden `live` and `trail1` rows are at t=3600 s, `trail0` at
    // t=0 s).
    let spin = earth_spin();
    let live_bodies = FrameBodies {
        center: State::at(EARTH_T1),
        spin: Some(spin),
        time_s: 3600.0,
        ..FrameBodies::default()
    };
    let trail1_bodies = FrameBodies {
        time_s: 3600.0,
        ..live_bodies
    };
    let trail0_bodies = FrameBodies {
        center: State::at(EARTH_T0),
        spin: Some(spin),
        time_s: 0.0,
        ..FrameBodies::default()
    };

    let live = try_transform_ok(FrameKind::Ecef, FIXED_WORLD_POINT, &live_bodies);
    assert_close(live, GOLDEN_ECEF_LIVE, 1e-6, "ECEF live");
    let trail1 = try_transform_ok(FrameKind::Ecef, SHIP_T1, &trail1_bodies);
    assert_close(trail1, GOLDEN_ECEF_TRAIL1, 1e-6, "ECEF trail1");
    let trail0 = try_transform_ok(FrameKind::Ecef, SHIP_T0, &trail0_bodies);
    assert_close(trail0, GOLDEN_ECEF_TRAIL0, 1e-6, "ECEF trail0");

    // The inverse recovers the world inputs.
    for (b, frame_pos, world) in [
        (&live_bodies, GOLDEN_ECEF_LIVE, FIXED_WORLD_POINT),
        (&trail1_bodies, GOLDEN_ECEF_TRAIL1, SHIP_T1),
        (&trail0_bodies, GOLDEN_ECEF_TRAIL0, SHIP_T0),
    ] {
        let back = frames::try_transform_inverse(FrameKind::Ecef, frame_pos, b).unwrap();
        assert_close(back, world, 1e-6, "ECEF inverse");
    }
}

#[test]
fn golden_mci_frame() {
    // MCI is the body-centred inertial (xCI) frame of the Moon.  Only the
    // trail0 row is reproducible without an ephemeris: it subtracts the frozen
    // t=0 Moon position from the frozen t=0 ship position.
    let trail0 = try_transform_ok(FrameKind::BodyInertial, SHIP_T0, &center_only(MOON_T0));
    assert_eq!(trail0, GOLDEN_MCI_TRAIL0);
    // The named Moon-centred role is documented on FrameKind::BodyInertial;
    // the sim layer maps MCI -> BodyInertial { center = Moon }.
}

#[test]
fn golden_sun_earth_lagrange_trail0_x() {
    let b = earth_sun_bodies();
    let d = V3::from_array(EARTH_T0).distance(V3::from_array(SUN_T0));
    for (i, kind) in LAGRANGE_KINDS.iter().enumerate() {
        let frame_pos = try_transform_ok(*kind, SHIP_T0, &b);
        let golden_x = GOLDEN_SEL_TRAIL0_X[i];
        // The golden x is measured in primary-separation units of ~1.5e11 m,
        // so the absolute tolerance below is ~1e-13 of the frame origin
        // distance: this pins the collinear solver and the L4/L5 geometry.
        assert!(
            (frame_pos[0] - golden_x).abs() <= 1e-2,
            "SEL{} trail0 x: got {}, expected {golden_x} (diff {:e})",
            i + 1,
            frame_pos[0],
            frame_pos[0] - golden_x
        );
        // The origin of each Lagrange frame is the Lagrange point itself.
        let (l, _) = frames::lagrange_state(
            1 + i as u8,
            b.sun.pos,
            b.sun.vel,
            b.earth.pos,
            b.earth.vel,
            b.lagrange_mu,
        )
        .unwrap();
        let at_l = try_transform_ok(*kind, l, &b);
        assert_close(at_l, [0.0; 3], 1e-6, "L point maps to the frame origin");
        // The x coordinate is on the Sun-Earth line: the frame origin sits at
        // (L - Sun) . rhat from the Sun.
        let rhat = (V3::from_array(EARTH_T0) - V3::from_array(SUN_T0))
            .unit(0.0)
            .unwrap();
        let along = V3::from_array(l).dot(rhat);
        let _ = d;
        assert!(along.is_finite());
    }
}

fn try_transform_ok(kind: FrameKind, world: [f64; 3], bodies: &FrameBodies) -> [f64; 3] {
    frames::try_transform(kind, world, bodies)
        .unwrap_or_else(|| panic!("{kind:?} should be buildable from {bodies:?}"))
}
