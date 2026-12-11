//! Camera / view / projection / log-depth math tests (no GL context needed).

use std::f64::consts::{FRAC_PI_2, FRAC_PI_4, PI};

use principia_render::camera::{
    absolute_to_f32, basis_handedness, relative_to_f32, Camera, CameraError, CameraView,
    OrbitCamera,
};
use principia_render::math::{self, add, dot, length, scale, sub, transform_point};

fn assert_close(a: f64, b: f64, tol: f64) {
    assert!(
        (a - b).abs() <= tol,
        "expected {a} ~= {b} (|diff| <= {tol}, got {})",
        (a - b).abs()
    );
}

fn assert_vec_close(a: [f64; 3], b: [f64; 3], tol: f64) {
    for i in 0..3 {
        assert_close(a[i], b[i], tol);
    }
}

fn assert_vec_unit(v: [f64; 3]) {
    assert_close(length(v), 1.0, 1e-12);
}

#[test]
fn basis_is_orthonormal_and_matches_legacy_convention() {
    // A generic, non-axis-aligned view with a z-up hint.
    let camera = Camera::new(
        [3.0e11, -4.0e10, 2.0e7],
        [1.0e11, 5.0e9, -1.0e8],
        [0.0, 0.0, 1.0],
    );
    let basis = camera.basis();
    assert_vec_unit(basis.right);
    assert_vec_unit(basis.up);
    assert_vec_unit(basis.forward);
    assert_close(dot(basis.right, basis.up), 0.0, 1e-9);
    assert_close(dot(basis.right, basis.forward), 0.0, 1e-9);
    assert_close(dot(basis.up, basis.forward), 0.0, 1e-9);

    // Legacy convention: right = normalize(cross(forward, z_up)),
    // up = cross(right, forward), cross(right, up) = -forward.
    let expected_right =
        math::normalize_or(math::cross(basis.forward, [0.0, 0.0, 1.0]), [1.0, 0.0, 0.0]);
    assert_vec_close(basis.right, expected_right, 1e-9);
    assert_vec_close(basis_handedness(&basis), scale(basis.forward, -1.0), 1e-9);
}

#[test]
fn basis_uses_fallback_when_forward_parallel_to_up_hint() {
    // Looking straight down: the z-up hint is parallel to the view, so the
    // basis must fall back to another reference axis instead of degenerating.
    let camera = Camera::new([0.0, 0.0, 1000.0], [0.0, 0.0, 0.0], [0.0, 0.0, 1.0]);
    let basis = camera.basis();
    assert_vec_unit(basis.right);
    assert_vec_unit(basis.up);
    assert_vec_unit(basis.forward);
    assert_close(dot(basis.right, basis.up), 0.0, 1e-9);
    assert_close(dot(basis.up, basis.forward), 0.0, 1e-9);
    // The fallback should keep the camera up roughly in the x direction.
    assert!(basis.up[0].abs() > 0.5 || basis.up[1].abs() > 0.5);
}

#[test]
fn view_matrix_maps_eye_and_target_into_camera_space() {
    let eye = [4.2e11, -3.0e10, 8.0e6];
    let target = [1.5e11, 2.0e9, -5.0e7];
    let camera = Camera::new(eye, target, [0.0, 0.0, 1.0]);
    let view = camera.view_matrix();

    let eye_cam = transform_point(&view, eye);
    assert_close(eye_cam[0], 0.0, 1e-6);
    assert_close(eye_cam[1], 0.0, 1e-6);
    assert_close(eye_cam[2], 0.0, 1e-6);
    assert_close(eye_cam[3], 1.0, 1e-12);

    let distance = length(sub(target, eye));
    let target_cam = transform_point(&view, target);
    assert_close(target_cam[0], 0.0, 1e-3);
    assert_close(target_cam[1], 0.0, 1e-3);
    assert_close(target_cam[2], distance, 1e-3);
    assert_close(target_cam[3], 1.0, 1e-12);

    // `CameraView::world_to_camera` must agree with the view matrix (the
    // f64 rounding difference at HCI magnitudes is sub-micrometre).
    let view_holder = CameraView::new(camera);
    let probe = [1.0e11, 1.0e10, 3.0e7];
    let via_matrix = transform_point(&view, probe);
    let via_view = view_holder.world_to_camera(probe);
    assert_vec_close(
        via_view,
        [via_matrix[0], via_matrix[1], via_matrix[2]],
        1e-2,
    );
}

#[test]
fn projection_matrix_layout_and_perspective_mapping() {
    let mut camera = Camera::new([0.0, 0.0, 0.0], [0.0, 0.0, 1.0], [0.0, 1.0, 0.0]);
    camera.fov_y_rad = FRAC_PI_4; // 45 deg
    camera.aspect = 16.0 / 9.0;
    camera.near = 1.0;
    camera.far = 1.0e6;
    let proj = camera.projection_matrix();
    let tan_half = (FRAC_PI_4 * 0.5).tan();

    assert_close(proj[0][0], 1.0 / (camera.aspect * tan_half), 1e-12);
    assert_close(proj[1][1], 1.0 / tan_half, 1e-12);
    assert_close(proj[2][3], 1.0, 1e-12); // w_clip = z
    assert_close(proj[3][3], 0.0, 1e-12);

    // On-axis points project to the NDC centre with w = depth. (The z NDC is
    // the conventional perspective mapping, verified against near/far below.)
    let clip = transform_point(&proj, [0.0, 0.0, 123.0]);
    assert_close(clip[0], 0.0, 1e-12);
    assert_close(clip[1], 0.0, 1e-12);
    assert_close(clip[3], 123.0, 1e-12);

    // +right maps to +x NDC, +up maps to +y NDC (screen top).
    let right = transform_point(&proj, [10.0, 0.0, 100.0]);
    let up = transform_point(&proj, [0.0, 10.0, 100.0]);
    assert!(right[0] / right[3] > 0.0);
    assert_close(right[1] / right[3], 0.0, 1e-12);
    assert!(up[1] / up[3] > 0.0);
    assert_close(up[0] / up[3], 0.0, 1e-12);

    // Near/far map to NDC -1/+1 before the log-depth override.
    let near = transform_point(&proj, [0.0, 0.0, camera.near]);
    let far = transform_point(&proj, [0.0, 0.0, camera.far]);
    assert_close(near[2] / near[3], -1.0, 1e-6);
    assert_close(far[2] / far[3], 1.0, 1e-6);
}

#[test]
fn projection_f32_matches_column_major_layout() {
    let mut camera = Camera::new([0.0, 0.0, 0.0], [0.0, 0.0, 1.0], [0.0, 1.0, 0.0]);
    camera.aspect = 2.0;
    let m = camera.projection_matrix();
    let flat = camera.projection_f32();
    for col in 0..4 {
        for row in 0..4 {
            assert_eq!(flat[col * 4 + row], m[col][row] as f32);
        }
    }
    // The GLSL uniform is column-major with m[0]=x scale, m[5]=y scale.
    assert_close(f64::from(flat[0]), m[0][0], 1e-6);
    assert_close(f64::from(flat[5]), m[1][1], 1e-6);
}

#[test]
fn log_depth_factor_matches_legacy_fcoef() {
    let far = 1.0e17;
    let fcoef = math::log_depth_factor(far);
    assert_close(f64::from(fcoef), 2.0 / (1.0 + far).log2(), 1e-6);

    let camera = Camera::new([0.0, 0.0, 0.0], [0.0, 0.0, 1.0], [0.0, 1.0, 0.0]);
    assert_eq!(camera.log_depth_factor(), fcoef);

    // Log depth is monotonic, maps near 0 m to ~0 and far to 1.
    let mut previous = -1.0;
    for distance in [1.0, 1.0e3, 1.0e6, 1.0e9, 1.0e12, 1.0e15, 1.0e17] {
        let depth = camera.depth_from_z(distance);
        assert!(
            depth > previous,
            "log depth must be monotonic at {distance}"
        );
        assert!((0.0..=1.0).contains(&depth));
        previous = depth;
        // Same mapping as the shader: depth = 0.5 * fcoef * log2(1 + z).
        let shader = 0.5 * f64::from(fcoef) * (1.0 + distance).log2();
        assert_close(depth, shader, 1e-12);
    }
    assert_close(camera.depth_from_z(far), 1.0, 1e-6);
    // Log depth compresses the near range: 1 m is already out of the
    // sub-percent depth range, while distances grow very slowly.
    assert!(camera.depth_from_z(1.0e-6) < 1.0e-3);
    assert!(camera.depth_from_z(1.0) < camera.depth_from_z(1.0e6));
}

#[test]
fn conventional_depth_path_maps_near_and_far() {
    let mut camera = Camera::new([0.0, 0.0, 0.0], [0.0, 0.0, 1.0], [0.0, 1.0, 0.0]);
    camera.log_depth = false;
    camera.near = 10.0;
    camera.far = 1000.0;
    assert_eq!(camera.log_depth_factor(), 0.0);
    assert_close(camera.depth_from_z(10.0), 0.0, 1e-9);
    assert_close(camera.depth_from_z(1000.0), 1.0, 1e-9);
    let mid = camera.depth_from_z(20.0);
    assert!((0.0..1.0).contains(&mid));
    // Standard perspective depth is monotonic, not log-compressed.
    assert!(mid < camera.depth_from_z(100.0));
    assert!(mid > camera.depth_from_z(camera.near));
}

#[test]
fn floating_origin_preserves_metre_precision_at_hci_magnitudes() {
    let target = [1.496e11, 3.2e10, -1.1e10];
    let eye = [target[0] + 1000.0, target[1], target[2]];
    let camera = Camera::new(eye, target, [0.0, 0.0, 1.0]);
    let view = CameraView::new(camera);

    // 1 m in front of the eye along -x (the view direction).
    let probe = [target[0] + 999.0, target[1], target[2]];
    let cam = view.world_to_camera(probe);
    assert_vec_close(cam, [0.0, 0.0, 1.0], 1e-9);
    let cam_f32 = view.world_to_camera_f32(probe);
    assert_close(f64::from(cam_f32[2]), 1.0, 1e-6);

    // Naive absolute narrowing loses kilometres at this magnitude.
    let naive = absolute_to_f32(probe);
    let recovered = f64::from(naive[0]);
    let error = (recovered - probe[0]).abs();
    assert!(
        error > 100.0,
        "naive f32 narrowing should be far worse than 100 m, got {error} m"
    );

    // Floating-origin subtraction of two nearby bodies keeps mm precision.
    let nearby = [target[0] + 1.001, target[1] - 0.5, target[2] + 2.0];
    let rel = relative_to_f32(nearby, target);
    assert!((f64::from(rel[0]) - 1.001).abs() < 1e-3);
    assert!((f64::from(rel[1]) + 0.5).abs() < 1e-3);
    assert!((f64::from(rel[2]) - 2.0).abs() < 1e-3);
}

#[test]
fn direction_to_camera_rotates_without_translation() {
    let camera = Camera::new([2.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 1.0]);
    let view = CameraView::new(camera);
    // Light from the world +x direction is straight behind the camera looking
    // along -x, so it maps to camera-space -z.
    let light = view.direction_to_camera([1.0, 0.0, 0.0]);
    assert_close(light[0], 0.0, 1e-12);
    assert_close(light[1], 0.0, 1e-12);
    assert_close(light[2], -1.0, 1e-12);
    // Length is preserved for any direction (orthonormal basis).
    assert_close(
        length(view.direction_to_camera([0.0, 1.0, 0.0])),
        1.0,
        1e-12,
    );
}

#[test]
fn focal_length_matches_vertical_fov() {
    // Camera at the origin looking down +x, z-up: screen right is -y.
    let camera = Camera {
        fov_y_rad: FRAC_PI_4,
        ..Camera::new([0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 0.0, 1.0])
    };
    let focal = camera.focal_px(800.0);
    assert_close(focal, 400.0 / (FRAC_PI_4 * 0.5).tan(), 1e-9);
    // A point 1 m to screen-right at 10 m depth sits at +1/10 focal pixels.
    let camera_view = CameraView::new(camera);
    let cam = camera_view.world_to_camera(add(camera.eye, [10.0, -1.0, 0.0]));
    assert_close(cam[2], 10.0, 1e-12);
    assert_close(cam[0] / cam[2] * focal, focal / 10.0, 1e-6);
}

#[test]
fn orbit_camera_eye_parameterisation() {
    let mut orbit = OrbitCamera::new([1.0e11, 2.0e10, 0.0], 5.0e8);
    orbit.yaw = 0.0;
    orbit.pitch = 0.0;
    assert_vec_close(orbit.eye(), [1.0e11 + 5.0e8, 2.0e10, 0.0], 1e-3);
    orbit.pitch = FRAC_PI_2;
    assert_vec_close(orbit.eye(), [1.0e11, 2.0e10, 5.0e8], 1e-3);

    let camera = orbit.to_camera(FRAC_PI_4, 16.0 / 9.0, 1.0e-3, 1.0e17, true);
    assert!(camera.is_valid());
    assert_vec_close(camera.eye, orbit.eye(), 1e-12);
    assert_eq!(camera.target, orbit.target);
}

#[test]
fn camera_validation_reports_precise_errors() {
    let valid = Camera::default();
    assert!(valid.is_valid());
    assert_eq!(valid.validate(), Ok(()));

    let mut bad = valid;
    bad.fov_y_rad = PI;
    assert_eq!(bad.validate(), Err(CameraError::FovOutOfRange));

    let mut bad = valid;
    bad.aspect = 0.0;
    assert_eq!(bad.validate(), Err(CameraError::AspectOutOfRange));

    let mut bad = valid;
    bad.near = 10.0;
    bad.far = 1.0;
    assert_eq!(bad.validate(), Err(CameraError::ClipPlanesOutOfRange));

    let mut bad = valid;
    bad.eye = bad.target;
    assert_eq!(bad.validate(), Err(CameraError::EyeTargetCoincident));

    let mut bad = valid;
    bad.up = [0.0, 0.0, 0.0];
    assert_eq!(bad.validate(), Err(CameraError::UpDegenerate));

    let mut bad = valid;
    bad.far = f64::NAN;
    assert_eq!(bad.validate(), Err(CameraError::NonFinite { field: "far" }));

    // Log depth needs far > 1 m; the conventional path accepts smaller ranges.
    let mut small = valid;
    small.near = 0.001;
    small.far = 0.5;
    assert!(small.log_depth);
    assert_eq!(small.validate(), Err(CameraError::LogDepthRangeOutOfRange));
    small.log_depth = false;
    assert_eq!(small.validate(), Ok(()));
}

#[test]
fn default_camera_and_orbit_camera_are_usable() {
    let camera = Camera::default();
    assert!(camera.is_valid());
    assert!(camera.log_depth);
    let orbit = OrbitCamera {
        distance: 1.0e9,
        ..OrbitCamera::default()
    };
    let camera = orbit.to_camera(FRAC_PI_4, 1.0, 1.0e-3, 1.0e17, true);
    assert!(camera.is_valid());
    assert_close(
        f64::from(camera.log_depth_factor()),
        2.0 / (1.0e17_f64).log2(),
        1e-6,
    );
}
