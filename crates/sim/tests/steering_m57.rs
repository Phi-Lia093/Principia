//! M5.7 steering tests: A.S.S. target vectors, RCS axes and mode defaults.

mod support;

use principia_sim::flight::{self, PlanNode};
use principia_sim::steering::{self, AssTarget, RcsFrame};

fn dot(a: [f64; 3], b: [f64; 3]) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

#[test]
fn orbital_ass_targets_follow_prograde_normal_radial() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load");
    let sim = &s.simulation;
    let [pro, normal, radial] = steering::orbital_basis(sim).expect("basis");
    let st = sim.state();
    let (cp, cv) = sim.body_state(sim.central_body(), st.t).expect("body");
    let v = flight::normalize(flight::vsub(st.vel, cv));
    let r = flight::normalize(flight::vsub(st.pos, cp));
    assert!((dot(pro, v) - 1.0).abs() < 1e-9);
    assert!(dot(pro, r).abs() < 1e-9);
    assert!(dot(pro, normal).abs() < 1e-9);
    assert!((dot(normal, r) - 1.0).abs() < 1e-9 || dot(normal, r).abs() < 1e-9);

    for (target, expected) in [
        (AssTarget::Prograde, pro),
        (AssTarget::Retrograde, flight::vscale(pro, -1.0)),
        (AssTarget::NormalPlus, normal),
        (AssTarget::RadialPlus, radial),
    ] {
        let got = steering::resolve_target(sim, target, None).expect("target");
        assert!((dot(got, expected) - 1.0).abs() < 1e-9, "{target:?}");
    }
}

#[test]
fn node_target_matches_resolved_burn_direction() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load");
    let sim = &s.simulation;
    let mut node = PlanNode::new(sim.time(), [100.0, 20.0, 0.0]);
    assert!(flight::resolve_node(sim, &mut node));
    let expected = flight::normalize(node.resolved_dv);
    let got = steering::resolve_target(sim, AssTarget::Node, Some(&node)).expect("node dir");
    assert!((dot(got, expected) - 1.0).abs() < 1e-9);
}

#[test]
fn rcs_axes_are_frame_relative_and_orthonormal() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load");
    let sim = &s.simulation;
    for frame in [RcsFrame::LocalOrbital, RcsFrame::DisplayFrame] {
        let axes = steering::rcs_axes(sim, frame, "ECI").expect("axes");
        for pair in [[0usize, 1usize], [2, 3], [4, 5]] {
            assert!((dot(axes[pair[0]], axes[pair[1]]) + 1.0).abs() < 1e-9);
        }
        for a in [0usize, 2, 4] {
            assert!((flight::norm(axes[a]) - 1.0).abs() < 1e-9);
        }
        assert!(dot(axes[0], axes[2]).abs() < 1e-9);
    }
    // Six keys -> a non-zero RCS acceleration vector.
    let accel = steering::rcs_acceleration(
        sim,
        RcsFrame::LocalOrbital,
        "ECI",
        [true, false, false, false, false, false],
    )
    .expect("rcs");
    assert!(flight::norm(accel) > 0.0);
}
