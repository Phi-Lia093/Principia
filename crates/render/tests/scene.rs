//! Scene validation + billboard sizing tests (no GL context needed).

use std::f64::consts::FRAC_PI_4;

use principia_render::math::billboard_half_size;
use principia_render::scene::SceneError;
use principia_render::{
    BodyInstance, BodyKind, Camera, Marker, Ring, Scene, HISTORY_COLOR, PLAN_PREDICTION_COLOR,
    PREDICTION_COLOR,
};

fn valid_scene() -> Scene {
    let mut camera = Camera::default();
    camera.set_aspect_from_viewport(1280, 800);
    let mut scene = Scene::new(camera);
    scene.bodies.push(BodyInstance::new(
        [1.5e11, 0.0, 0.0],
        6.4e6,
        [0.2, 0.4, 0.9, 1.0],
        BodyKind::Planet,
    ));
    scene.bodies.push(
        BodyInstance::new(
            [1.5e11 + 3.0e8, 0.0, 0.0],
            7.0e7,
            [0.9, 0.8, 0.5, 1.0],
            BodyKind::Planet,
        )
        .with_atmosphere(7.0e7 + 1.0e5)
        .with_ring(Ring::saturn(7.0e7, [0.0, 0.0, 1.0])),
    );
    scene.ship = Some(BodyInstance::new(
        [1.5e11, 1.0e6, 0.0],
        10.0,
        [1.0, 1.0, 1.0, 1.0],
        BodyKind::Ship,
    ));
    scene.history = vec![[1.5e11, 0.0, 0.0], [1.5e11, 1.0e5, 0.0]];
    scene.prediction = vec![[1.5e11, 1.0e5, 0.0], [1.5e11, 2.0e5, 0.0]];
    scene.plan_prediction = vec![[1.5e11, 2.0e5, 0.0], [1.5e11, 3.0e5, 0.0]];
    scene
        .markers
        .push(Marker::new([1.5e11, 2.0e5, 0.0], [1.0, 1.0, 0.0, 1.0], 6.0));
    scene.light_dir = [1.0, 0.0, 0.0];
    scene
}

#[test]
fn valid_scene_passes_validation() {
    let scene = valid_scene();
    assert_eq!(scene.validate(), Ok(()));

    // Empty scene + default camera is valid too.
    assert!(Scene::default().validate().is_ok());
}

#[test]
fn trail_colour_constants_match_legacy_palette() {
    assert_eq!(HISTORY_COLOR, [0.35, 0.90, 0.35, 0.75]);
    assert_eq!(PREDICTION_COLOR, [0.95, 0.45, 0.75, 0.78]);
    assert_eq!(PLAN_PREDICTION_COLOR, [0.95, 0.95, 0.95, 0.94]);
}

#[test]
fn invalid_body_radius_is_reported_with_index_and_field() {
    let mut scene = valid_scene();
    scene.bodies[1].radius = 0.0;
    assert_eq!(
        scene.validate(),
        Err(SceneError::Body {
            index: 1,
            field: "radius",
        })
    );
    assert!(scene
        .validate()
        .unwrap_err()
        .to_string()
        .contains("body #1"));
}

#[test]
fn atmosphere_must_be_outside_the_planet() {
    let mut scene = valid_scene();
    scene.bodies[0].atmosphere_radius = Some(1.0);
    assert_eq!(
        scene.validate(),
        Err(SceneError::Body {
            index: 0,
            field: "atmosphere_radius",
        })
    );
}

#[test]
fn ring_geometry_is_validated() {
    let mut scene = valid_scene();
    scene.bodies[1].ring = Some(Ring::new(2.0, 1.0, [0.0, 0.0, 1.0], [1.0; 4]));
    assert_eq!(
        scene.validate(),
        Err(SceneError::Ring {
            index: 1,
            field: "outer_radius",
        })
    );

    let mut scene = valid_scene();
    scene.bodies[1].ring = Some(Ring::new(1.0, 2.0, [0.0, 0.0, 0.0], [1.0; 4]));
    assert_eq!(
        scene.validate(),
        Err(SceneError::Ring {
            index: 1,
            field: "pole",
        })
    );
}

#[test]
fn non_finite_inputs_are_rejected() {
    let mut scene = valid_scene();
    scene.bodies[0].center = [f64::NAN, 0.0, 0.0];
    assert_eq!(
        scene.validate(),
        Err(SceneError::Body {
            index: 0,
            field: "center",
        })
    );

    let mut scene = valid_scene();
    scene.bodies[0].color = [f32::INFINITY, 0.0, 0.0, 1.0];
    assert_eq!(
        scene.validate(),
        Err(SceneError::Body {
            index: 0,
            field: "color",
        })
    );

    let mut scene = valid_scene();
    scene.markers[0].size_px = 0.0;
    assert_eq!(scene.validate(), Err(SceneError::MarkerSize { index: 0 }));

    let mut scene = valid_scene();
    scene.prediction[1] = [0.0, f64::NAN, 0.0];
    assert_eq!(
        scene.validate(),
        Err(SceneError::TrailPoint {
            trail: "prediction",
            index: 1,
        })
    );

    let mut scene = valid_scene();
    scene.light_dir = [0.0, 0.0, 0.0];
    assert_eq!(scene.validate(), Err(SceneError::LightDirection));

    let mut scene = valid_scene();
    scene.light_dir = [f64::NAN, 0.0, 0.0];
    assert_eq!(scene.validate(), Err(SceneError::LightDirection));
}

#[test]
fn ship_is_validated_like_a_body() {
    let mut scene = valid_scene();
    scene.ship.as_mut().unwrap().radius = f64::NAN;
    assert_eq!(
        scene.validate(),
        Err(SceneError::Body {
            index: scene.bodies.len(),
            field: "radius",
        })
    );
}

#[test]
fn builder_helpers_and_defaults() {
    let body = BodyInstance::default();
    assert_eq!(body.kind, BodyKind::Planet);
    assert!(body.atmosphere_radius.is_none());
    assert!(body.ring.is_none());
    let body = body
        .with_atmosphere(2.0)
        .with_ring(Ring::saturn(1.0, [0.0, 1.0, 0.0]));
    assert_eq!(body.atmosphere_radius, Some(2.0));
    let ring = body.ring.unwrap();
    assert!((ring.outer_radius - Ring::SATURN_OUTER_SCALE).abs() < 1e-12);
    assert!((ring.inner_radius - Ring::SATURN_INNER_SCALE).abs() < 1e-12);

    let marker = Marker::new([1.0, 2.0, 3.0], [1.0; 4], 4.0);
    assert_eq!(marker.size_px, 4.0);
}

#[test]
fn billboard_half_size_covers_the_on_axis_silhouette() {
    // On the optical axis the quad only needs to cover the tangent cone at the
    // billboard plane, which is slightly larger than the sphere radius.
    let radius = 1.0;
    let center = [0.0, 0.0, 100.0];
    let half = billboard_half_size(center, radius, FRAC_PI_4, 16.0 / 9.0);
    let expected = radius * center[2] / (center[2] * center[2] - radius * radius).sqrt() * 1.05;
    assert!(
        (half - expected).abs() < 1e-9,
        "half {half} vs expected {expected}"
    );
    assert!(half >= radius);

    // Camera inside the body: the impostor still covers the window (the
    // returned half-size is at least the sphere radius, degenerate or not).
    let inside = billboard_half_size([0.0, 0.0, 0.5], radius, FRAC_PI_4, 1.0);
    assert!(inside >= radius);

    // Off-axis bodies need a larger quad than on-axis at the same depth.
    let on_axis = billboard_half_size([0.0, 0.0, 100.0], radius, FRAC_PI_4, 1.0);
    let off_axis = billboard_half_size([0.0, 95.0, 100.0], radius, FRAC_PI_4, 1.0);
    assert!(
        off_axis >= on_axis,
        "off-axis quad {off_axis} should not be smaller than {on_axis}"
    );
}

#[test]
fn billboard_half_size_is_robust_for_degenerate_input() {
    let radius = 1.0;
    assert!(billboard_half_size([0.0, 0.0, 0.0], radius, FRAC_PI_4, 1.0) >= radius);
    assert!(billboard_half_size([1.0, 1.0, 1.0], 0.0, FRAC_PI_4, 1.0) >= 0.0);
    assert!(billboard_half_size([1.0, 1.0, 1.0], radius, 0.0, 0.0) >= radius);
    let finite = billboard_half_size([1.0e17, -1.0e17, 1.0e17], 1.0e6, FRAC_PI_4, 1.0);
    assert!(finite.is_finite() && finite > 0.0);
}
