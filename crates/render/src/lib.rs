//! Display-agnostic glow GL 3.3 renderer for Principia v2 (M4).
//!
//! The crate owns no window or GL context: the application creates a
//! `glow::Context` (winit + glutin in `principia-app`), shares it as
//! `Arc<glow::Context>`, and hands the renderer a [`Scene`] once per frame.
//! There is no winit/glutin dependency here, and no external asset or math
//! crate: shaders are embedded `const &str` sources and the small `f64`
//! camera math lives in [`math`].
//!
//! # Scene data contract
//!
//! * **Units and frame**: all positions are metres (`f64`) in the simulation
//!   frame (HCI-like, heliocentric inertial); radii are metres, angles
//!   radians. The renderer never assumes a particular body index or frame
//!   transform - the application pre-transforms trail points into the same
//!   world frame as [`BodyInstance::center`].
//! * **Floating origin**: absolute coordinates near Earth are ~1e11 m, which
//!   `f32` cannot represent at metre precision. The renderer keeps every
//!   transform in `f64`, rebases to [`Camera::target`] and subtracts the eye,
//!   and only uploads **camera-relative** `f32` positions (see
//!   [`camera::CameraView`]). No caller-side work is needed beyond passing
//!   `f64` world positions.
//! * **Lighting**: [`Scene::light_dir`] is a world-space unit vector from the
//!   lit surface toward the light source (directional light, e.g. body -> Sun).
//! * **Colours** are non-premultiplied RGBA in `[0, 1]` (values are not
//!   clamped or gamma-corrected by the renderer).
//!
//! # Feature set (M4)
//!
//! * Sphere impostors: camera-space billboard quad + fragment ray/sphere
//!   intersection, lit (`Planet`/`Ship`) or emissive (`Star`), with the legacy
//!   ~2.5 px floor for distant dots.
//! * Atmosphere glow shell: raycast shell occluded by the solid planet, at the
//!   shell's true depth.
//! * Planetary ring: raycast equatorial plane with **procedural** radial alpha
//!   bands (C/B/A rings, Cassini division, Encke gap). The legacy renderer
//!   sampled `textures/SaturnRing.dds`; DDS ring textures are deferred to a
//!   later M4 step, so M4 renders the analytic stand-in documented in
//!   [`scene::Ring`].
//! * Colour line strips for history/prediction/planned trails (depth-tested,
//!   split at the camera plane, decimated to ~1 px) and depth-tested marker
//!   billboards sized in pixels. Thick lines are not implemented: GL 3.3 core
//!   only guarantees `glLineWidth(1.0)`, matching the legacy behaviour.
//! * Logarithmic depth (`u_fcoef = 2 / log2(1 + far)`) in both vertex shaders
//!   and `gl_FragDepth` for all raycast surfaces, with a conventional
//!   perspective depth path when [`Camera::log_depth`] is disabled.
//! * Camera math: caller-supplied eye/target/up, view/projection matrices,
//!   basis, focal length, log-depth mapping and an [`camera::OrbitCamera`]
//!   helper.
//!
//! # GL state expectations
//!
//! See [`Renderer`]: a current GL 3.3 core context and a bound framebuffer
//! with a depth buffer are required; the renderer manages viewport, masks,
//! depth/blend/cull/scissor state and leaves the state `egui_glow` expects.
//! Call [`Renderer::destroy`] before tearing the context down; [`Drop`] is a
//! best-effort safety net for that.
//!
//! # Example
//!
//! ```no_run
//! use std::sync::Arc;
//! use principia_render::{Camera, Renderer, Scene};
//!
//! # fn make_gl() -> Arc<glow::Context> { unimplemented!() }
//! let mut renderer = Renderer::new(make_gl()).expect("GL 3.3 renderer");
//! renderer.resize(1280, 800);
//!
//! let mut camera = Camera::new([2.0e11, 0.0, 0.0], [1.5e11, 0.0, 0.0], [0.0, 0.0, 1.0]);
//! camera.set_aspect_from_viewport(1280, 800);
//! let scene = Scene::new(camera);
//! assert!(scene.validate().is_ok());
//!
//! renderer.draw(&scene);
//! renderer.destroy();
//! ```

// GL calls through `glow` are `unsafe` by construction: the caller owns the
// current context and the renderer cannot prove it. Every `unsafe` block in
// this crate is either a thin GL call or a documented POD byte view; this
// `allow` is the crate's only exception to the workspace rule that safe Rust
// crates are `#![deny(unsafe_code)]` (same rationale as `principia-app`'s GL
// context creation).
#![allow(unsafe_code)]

pub mod camera;
pub mod math;
pub mod scene;
pub mod shaders;

mod renderer;

pub use camera::{Camera, CameraError, CameraView, OrbitCamera};
pub use renderer::{Renderer, RendererError, MAX_VERTICES};
pub use scene::{
    BodyInstance, BodyKind, Marker, Ring, Scene, SceneError, HISTORY_COLOR, PLAN_PREDICTION_COLOR,
    PREDICTION_COLOR,
};

/// Crate name, used by the workspace smoke tests.
pub const CRATE: &str = "principia-render";
