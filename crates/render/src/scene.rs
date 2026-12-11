//! The renderer's frame input: bodies, trails, markers and camera.
//!
//! A [`Scene`] is a display-agnostic, allocation-light description of one
//! frame: the application fills it from the simulation each frame and calls
//! [`crate::Renderer::draw`]. World positions are `f64` metres in the
//! simulation frame (HCI-like); the renderer does the floating-origin cast to
//! camera-relative `f32` itself (see [`crate::camera`]).
//!
//! [`Scene::validate`] is an opt-in diagnostic: `draw` never panics and skips
//! invalid entries, but the app can call `validate` at load time (or in debug
//! builds) to get a precise error.

use std::fmt;

use crate::camera::{Camera, CameraError};
use crate::math::{is_finite, Vec3};

/// Trail colours, matching the legacy renderer (history = green,
/// prediction = pink, post-manoeuvre "fire" prediction = white).
pub const HISTORY_COLOR: [f32; 4] = [0.35, 0.90, 0.35, 0.75];
/// Unperturbed prediction trail colour.
pub const PREDICTION_COLOR: [f32; 4] = [0.95, 0.45, 0.75, 0.78];
/// Planned/manoeuvred prediction trail colour.
pub const PLAN_PREDICTION_COLOR: [f32; 4] = [0.95, 0.95, 0.95, 0.94];

/// What a body is, which selects its shading mode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BodyKind {
    /// Emissive body (the Sun): no day/night shading, plus an additive glow.
    Star,
    /// Lit body: albedo x directional sun light + a limb rim.
    Planet,
    /// The player's ship (rendered like a small lit body).
    Ship,
}

/// A planetary ring: an annulus in the body's equatorial plane.
///
/// The M4 renderer raycasts the plane and paints **procedural radial alpha
/// bands** (C/B/A rings with the Cassini division and Encke gap, see
/// `sphere.fs`). The legacy renderer sampled `textures/SaturnRing.dds`; ring
/// textures are deferred to a later M4+ step, so the body colour is flat and
/// the banding is analytic for now (documented simplification).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Ring {
    /// Inner edge radius in metres.
    pub inner_radius: f64,
    /// Outer edge radius in metres.
    pub outer_radius: f64,
    /// World-space ring-plane normal (the body's rotation axis); normalised
    /// by the renderer, so a non-unit vector is fine.
    pub pole: Vec3,
    /// Ring colour; `a` scales the procedural band alpha.
    pub color: [f32; 4],
}

impl Ring {
    /// Saturn's visual ring extent as a multiple of the planet radius
    /// (legacy `RING_INNER` / `RING_OUTER`: C-ring inner edge to A-ring outer
    /// edge, ~1.24 R .. 2.29 R).
    pub const SATURN_INNER_SCALE: f64 = 1.24;
    /// Saturn's visual ring outer edge as a multiple of the planet radius.
    pub const SATURN_OUTER_SCALE: f64 = 2.29;

    /// A ring with the given absolute radii, pole and colour.
    #[must_use]
    pub fn new(inner_radius: f64, outer_radius: f64, pole: Vec3, color: [f32; 4]) -> Self {
        Self {
            inner_radius,
            outer_radius,
            pole,
            color,
        }
    }

    /// Saturn-style ring sized from the planet radius (legacy ring constants).
    #[must_use]
    pub fn saturn(planet_radius: f64, pole: Vec3) -> Self {
        Self::new(
            planet_radius * Self::SATURN_INNER_SCALE,
            planet_radius * Self::SATURN_OUTER_SCALE,
            pole,
            [0.92, 0.88, 0.78, 1.0],
        )
    }
}

/// One body in the scene.
///
/// `center` is a world-space position in metres (HCI-like, ~1e11); `radius` is
/// the true sphere radius in metres. `atmosphere_radius` is the **visual**
/// shell radius (outer edge of the atmosphere glow; the physics scale height is
/// not used here) and `ring` is an optional ring system.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BodyInstance {
    /// World-space centre in metres.
    pub center: Vec3,
    /// Sphere radius in metres.
    pub radius: f64,
    /// RGBA albedo/base colour (linear-ish; the renderer does not gamma-correct).
    pub color: [f32; 4],
    /// Star/planet/ship shading mode.
    pub kind: BodyKind,
    /// Visual atmosphere shell radius in metres; must exceed `radius`.
    pub atmosphere_radius: Option<f64>,
    /// Optional ring system.
    pub ring: Option<Ring>,
}

impl BodyInstance {
    /// A planet-coloured body without atmosphere or rings.
    #[must_use]
    pub fn new(center: Vec3, radius: f64, color: [f32; 4], kind: BodyKind) -> Self {
        Self {
            center,
            radius,
            color,
            kind,
            atmosphere_radius: None,
            ring: None,
        }
    }

    /// Add a visual atmosphere shell (`shell_radius > radius`).
    #[must_use]
    pub fn with_atmosphere(mut self, shell_radius: f64) -> Self {
        self.atmosphere_radius = Some(shell_radius);
        self
    }

    /// Add a ring system.
    #[must_use]
    pub fn with_ring(mut self, ring: Ring) -> Self {
        self.ring = Some(ring);
        self
    }
}

impl Default for BodyInstance {
    fn default() -> Self {
        Self::new([0.0; 3], 1.0, [1.0, 1.0, 1.0, 1.0], BodyKind::Planet)
    }
}

/// A screen-space marker anchored at a world position (node, apsis, impact...).
///
/// `size_px` is the marker's size in physical pixels at the current viewport
/// height; the renderer turns it into a camera-space billboard.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Marker {
    /// World-space anchor in metres.
    pub pos: Vec3,
    /// RGBA colour.
    pub color: [f32; 4],
    /// Billboard size in pixels.
    pub size_px: f32,
}

impl Marker {
    /// A marker at `pos` with the given colour and pixel size.
    #[must_use]
    pub fn new(pos: Vec3, color: [f32; 4], size_px: f32) -> Self {
        Self {
            pos,
            color,
            size_px,
        }
    }
}

/// One frame of 3-D scene input.
///
/// `light_dir` is a world-space unit vector pointing **from the lit surface
/// toward the light source** (e.g. body centre -> Sun); it is a directional
/// (parallel) light, one per frame, as in the legacy renderer where every body
/// was lit from the system root. It is normalised by the renderer; the zero
/// vector falls back to `[0, 0, 1]`.
///
/// # Trail frame contract
///
/// The three trail arrays are plain world-space point lists with **no time
/// stamps**, so they are drawn exactly where they are put: all bodies, the
/// camera and every trail point must already be expressed in one **static**
/// coordinate frame. A long prediction (e.g. 90 days) sampled in a
/// body-centred inertial frame is *not* static: a single
/// current-epoch eye/transform leaves the central body's own motion in the
/// offsets (`30 km/s * 600 s` per sample for Earth), which renders as a long
/// line instead of a closed orbit. The caller must transform **every sample
/// with the frame evaluated at that sample's time** before filling these
/// arrays (the legacy renderer did this with `frame_apply_time` /
/// `trail_at`); the renderer cannot recover missing per-sample time/frame
/// data.
#[derive(Clone, Debug, PartialEq)]
pub struct Scene {
    /// All rendered bodies, in any order (the depth buffer sorts them).
    pub bodies: Vec<BodyInstance>,
    /// The player's ship, if it should be rendered as a body this frame.
    pub ship: Option<BodyInstance>,
    /// Live flight history samples (world-space metres, oldest first).
    pub history: Vec<Vec3>,
    /// Unperturbed prediction samples.
    pub prediction: Vec<Vec3>,
    /// Planned/manoeuvred prediction samples.
    pub plan_prediction: Vec<Vec3>,
    /// Screen-space markers anchored at world positions.
    pub markers: Vec<Marker>,
    /// Camera for this frame.
    pub camera: Camera,
    /// World-space directional light (surface -> light), normalised by the
    /// renderer. Defaults to `[0, 0, 1]`.
    pub light_dir: Vec3,
}

impl Scene {
    /// An empty scene for `camera` with the default light direction.
    #[must_use]
    pub fn new(camera: Camera) -> Self {
        Self {
            camera,
            ..Self::default()
        }
    }

    /// Validate every input the renderer consumes, with a precise error.
    ///
    /// This is O(trail points); call it at load/save boundaries or in debug
    /// builds, not every frame. `draw` itself never panics and silently skips
    /// invalid entries instead.
    pub fn validate(&self) -> Result<(), SceneError> {
        self.camera.validate().map_err(SceneError::Camera)?;
        if !is_finite(self.light_dir) {
            return Err(SceneError::LightDirection);
        }
        if crate::math::length(self.light_dir) < 1e-12 {
            return Err(SceneError::LightDirection);
        }
        for (index, body) in self.bodies.iter().enumerate() {
            validate_body(index, body)?;
        }
        if let Some(ship) = &self.ship {
            validate_body(self.bodies.len(), ship)?;
        }
        for (index, marker) in self.markers.iter().enumerate() {
            if !is_finite(marker.pos) {
                return Err(SceneError::MarkerPosition { index });
            }
            if !color_is_finite(marker.color) {
                return Err(SceneError::MarkerColor { index });
            }
            if !(marker.size_px.is_finite() && marker.size_px > 0.0) {
                return Err(SceneError::MarkerSize { index });
            }
        }
        for (name, trail) in [
            ("history", &self.history),
            ("prediction", &self.prediction),
            ("plan_prediction", &self.plan_prediction),
        ] {
            for (index, point) in trail.iter().enumerate() {
                if !is_finite(*point) {
                    return Err(SceneError::TrailPoint { trail: name, index });
                }
            }
        }
        Ok(())
    }
}

impl Default for Scene {
    fn default() -> Self {
        Self {
            bodies: Vec::new(),
            ship: None,
            history: Vec::new(),
            prediction: Vec::new(),
            plan_prediction: Vec::new(),
            markers: Vec::new(),
            camera: Camera::default(),
            light_dir: [0.0, 0.0, 1.0],
        }
    }
}

/// Errors returned by [`Scene::validate`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SceneError {
    /// The scene camera is invalid.
    Camera(CameraError),
    /// `light_dir` is not finite or is zero.
    LightDirection,
    /// A body field is not finite or out of range; `index` indexes
    /// `bodies` plus the optional `ship` (at `bodies.len()`).
    Body { index: usize, field: &'static str },
    /// A ring field is invalid (`index` as for [`Self::Body`]).
    Ring { index: usize, field: &'static str },
    /// A marker position is not finite.
    MarkerPosition { index: usize },
    /// A marker colour is not finite.
    MarkerColor { index: usize },
    /// A marker size is not finite or not positive.
    MarkerSize { index: usize },
    /// A trail point is not finite.
    TrailPoint { trail: &'static str, index: usize },
}

impl fmt::Display for SceneError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Camera(err) => write!(f, "invalid camera: {err}"),
            Self::LightDirection => write!(f, "invalid light direction"),
            Self::Body { index, field } => write!(f, "body #{index}: invalid `{field}`"),
            Self::Ring { index, field } => write!(f, "body #{index}: invalid ring `{field}`"),
            Self::MarkerPosition { index } => write!(f, "marker #{index}: invalid position"),
            Self::MarkerColor { index } => write!(f, "marker #{index}: invalid colour"),
            Self::MarkerSize { index } => write!(f, "marker #{index}: invalid size"),
            Self::TrailPoint { trail, index } => {
                write!(f, "trail `{trail}`: point #{index} is not finite")
            }
        }
    }
}

impl std::error::Error for SceneError {}

fn color_is_finite(color: [f32; 4]) -> bool {
    color.iter().all(|c| c.is_finite())
}

fn validate_body(index: usize, body: &BodyInstance) -> Result<(), SceneError> {
    if !is_finite(body.center) {
        return Err(SceneError::Body {
            index,
            field: "center",
        });
    }
    if !(body.radius.is_finite() && body.radius > 0.0) {
        return Err(SceneError::Body {
            index,
            field: "radius",
        });
    }
    if !color_is_finite(body.color) {
        return Err(SceneError::Body {
            index,
            field: "color",
        });
    }
    if let Some(shell) = body.atmosphere_radius {
        if !(shell.is_finite() && shell > body.radius) {
            return Err(SceneError::Body {
                index,
                field: "atmosphere_radius",
            });
        }
    }
    if let Some(ring) = &body.ring {
        if !(ring.inner_radius.is_finite() && ring.inner_radius > 0.0) {
            return Err(SceneError::Ring {
                index,
                field: "inner_radius",
            });
        }
        if !(ring.outer_radius.is_finite() && ring.outer_radius > ring.inner_radius) {
            return Err(SceneError::Ring {
                index,
                field: "outer_radius",
            });
        }
        if !(is_finite(ring.pole) && crate::math::length(ring.pole) > 1e-12) {
            return Err(SceneError::Ring {
                index,
                field: "pole",
            });
        }
        if !color_is_finite(ring.color) {
            return Err(SceneError::Ring {
                index,
                field: "color",
            });
        }
    }
    Ok(())
}
