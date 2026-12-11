//! Camera and projection math.
//!
//! The camera is caller-supplied (`eye` / `target` / `up`) so the application
//! owns orbit/follow behaviour, but [`OrbitCamera`] is provided as the
//! standard orbit-camera helper used by the flight view (yaw/pitch/distance
//! around a focus, z-up world) - the same model as the legacy `Camera`.
//!
//! # Floating origin
//!
//! HCI world positions are ~1e11 m; `f32` has ~7 significant digits, so a
//! world position converted directly to `f32` quantises to ~10 km near Earth
//! and every body would jitter. The renderer therefore keeps all transforms in
//! `f64` and only uploads **camera-relative** coordinates: first rebase to the
//! floating origin [`Camera::target`], then subtract the eye offset and apply
//! the basis, then cast the small result to `f32`. [`CameraView`] does this
//! per vertex; [`CameraView::world_to_camera_f32`] is the upload form.

use std::fmt;

use crate::math::{self, add, cross, dot, scale, sub, to_f32_flat, Basis, Mat4, Vec3};

/// Errors returned by [`Camera::validate`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CameraError {
    /// A vector/scalar field is not finite.
    NonFinite {
        /// Offending field name.
        field: &'static str,
    },
    /// `eye` and `target` are the same point (no view direction).
    EyeTargetCoincident,
    /// `up` is the zero vector.
    UpDegenerate,
    /// Vertical field of view is outside `(0, pi)` radians.
    FovOutOfRange,
    /// `aspect` must be a finite, positive number.
    AspectOutOfRange,
    /// Clipping planes must satisfy `0 < near < far`.
    ClipPlanesOutOfRange,
    /// Logarithmic depth needs `far > 1` m (the mapping is `log2(1 + z)` /
    /// `log2(1 + far)`).
    LogDepthRangeOutOfRange,
}

impl fmt::Display for CameraError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NonFinite { field } => write!(f, "camera field `{field}` is not finite"),
            Self::EyeTargetCoincident => write!(f, "camera eye and target coincide"),
            Self::UpDegenerate => write!(f, "camera up vector is zero"),
            Self::FovOutOfRange => write!(f, "camera fov_y_rad must be in (0, pi)"),
            Self::AspectOutOfRange => write!(f, "camera aspect must be finite and positive"),
            Self::ClipPlanesOutOfRange => {
                write!(f, "camera clipping planes must satisfy 0 < near < far")
            }
            Self::LogDepthRangeOutOfRange => {
                write!(f, "camera log depth requires far > 1 m")
            }
        }
    }
}

impl std::error::Error for CameraError {}

/// Persisted free camera: caller-supplied eye/target/up + perspective settings.
///
/// Units are metres and radians. `eye` / `target` / `up` are in world space
/// (the same HCI-like frame as the physics core); `aspect` is width / height.
/// The renderer derives the projection from `fov_y_rad`, `aspect`, `near` and
/// `far`, and the logarithmic-depth coefficient from `far` when `log_depth` is
/// set.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Camera {
    /// Camera position in world space (metres).
    pub eye: Vec3,
    /// Point the camera looks at (also the floating origin, metres).
    pub target: Vec3,
    /// World-space up hint; the actual up is orthogonalised against the view.
    pub up: Vec3,
    /// Vertical field of view in radians.
    pub fov_y_rad: f64,
    /// Viewport aspect ratio (width / height).
    pub aspect: f64,
    /// Near clipping distance in metres.
    pub near: f64,
    /// Far clipping distance in metres (also the log-depth range).
    pub far: f64,
    /// Use the legacy logarithmic depth mapping instead of the conventional
    /// perspective depth buffer.
    pub log_depth: bool,
}

impl Camera {
    /// Default vertical field of view (45 degrees), the legacy camera value.
    pub const DEFAULT_FOV_Y_RAD: f64 = std::f64::consts::FRAC_PI_4;
    /// Default near plane: 1 mm, far 1e17 m (covers the whole solar system).
    pub const DEFAULT_NEAR: f64 = 1.0e-3;
    /// Default far plane (legacy `GLR_FAR`).
    pub const DEFAULT_FAR: f64 = 1.0e17;

    /// Build a camera with the default 45° field of view and log depth.
    #[must_use]
    pub fn new(eye: Vec3, target: Vec3, up: Vec3) -> Self {
        Self {
            eye,
            target,
            up,
            fov_y_rad: Self::DEFAULT_FOV_Y_RAD,
            aspect: 1.0,
            near: Self::DEFAULT_NEAR,
            far: Self::DEFAULT_FAR,
            log_depth: true,
        }
    }

    /// Set `aspect` from a pixel viewport size (ignores zero-sized viewports).
    pub fn set_aspect_from_viewport(&mut self, width: u32, height: u32) {
        if width > 0 && height > 0 {
            self.aspect = f64::from(width) / f64::from(height);
        }
    }

    /// Validate the camera for rendering.
    pub fn validate(&self) -> Result<(), CameraError> {
        for (field, value) in [("eye", self.eye), ("target", self.target), ("up", self.up)] {
            if !math::is_finite(value) {
                return Err(CameraError::NonFinite { field });
            }
        }
        if !self.fov_y_rad.is_finite() {
            return Err(CameraError::NonFinite { field: "fov_y_rad" });
        }
        if !self.aspect.is_finite() {
            return Err(CameraError::NonFinite { field: "aspect" });
        }
        if !self.near.is_finite() {
            return Err(CameraError::NonFinite { field: "near" });
        }
        if !self.far.is_finite() {
            return Err(CameraError::NonFinite { field: "far" });
        }
        if math::length(sub(self.target, self.eye)) < 1e-9 {
            return Err(CameraError::EyeTargetCoincident);
        }
        if math::length(self.up) < 1e-12 {
            return Err(CameraError::UpDegenerate);
        }
        if !(self.fov_y_rad > 0.0 && self.fov_y_rad < std::f64::consts::PI) {
            return Err(CameraError::FovOutOfRange);
        }
        if self.aspect <= 0.0 {
            return Err(CameraError::AspectOutOfRange);
        }
        if !(self.near > 0.0 && self.near < self.far) {
            return Err(CameraError::ClipPlanesOutOfRange);
        }
        if self.log_depth && self.far <= 1.0 {
            return Err(CameraError::LogDepthRangeOutOfRange);
        }
        Ok(())
    }

    /// True when [`Self::validate`] accepts the camera.
    #[must_use]
    pub fn is_valid(&self) -> bool {
        self.validate().is_ok()
    }

    /// The orthonormal camera basis (right/up/forward) in world space.
    #[must_use]
    pub fn basis(&self) -> Basis {
        Basis::from_eye_target_up(self.eye, self.target, self.up)
    }

    /// World-to-camera view matrix (column-major), translation included.
    #[must_use]
    pub fn view_matrix(&self) -> Mat4 {
        let b = self.basis();
        let e = self.eye;
        let mut m = [[0.0; 4]; 4];
        m[0][0] = b.right[0];
        m[1][0] = b.right[1];
        m[2][0] = b.right[2];
        m[3][0] = -dot(b.right, e);
        m[0][1] = b.up[0];
        m[1][1] = b.up[1];
        m[2][1] = b.up[2];
        m[3][1] = -dot(b.up, e);
        m[0][2] = b.forward[0];
        m[1][2] = b.forward[1];
        m[2][2] = b.forward[2];
        m[3][2] = -dot(b.forward, e);
        m[3][3] = 1.0;
        m
    }

    /// Camera-space (eye at origin, +z forward) to clip-space projection.
    ///
    /// `w_clip = z`, so the vertex shaders can substitute logarithmic depth in
    /// terms of `p.w` exactly like the legacy `sphere.vs` / `color.vs`.
    #[must_use]
    pub fn projection_matrix(&self) -> Mat4 {
        let tan_half = (self.fov_y_rad * 0.5).tan();
        let sy = 1.0 / tan_half;
        let sx = 1.0 / (self.aspect * tan_half);
        let a = (self.far + self.near) / (self.far - self.near);
        let b = -2.0 * self.far * self.near / (self.far - self.near);
        let mut m = [[0.0; 4]; 4];
        m[0][0] = sx;
        m[1][1] = sy;
        m[2][2] = a;
        m[3][2] = b;
        m[2][3] = 1.0;
        m
    }

    /// Projection matrix in the flat `[f32; 16]` layout used by GL.
    #[must_use]
    pub fn projection_f32(&self) -> [f32; 16] {
        to_f32_flat(&self.projection_matrix())
    }

    /// Focal length in pixels for a viewport of `viewport_height` pixels.
    #[must_use]
    pub fn focal_px(&self, viewport_height: f64) -> f64 {
        let tan_half = (self.fov_y_rad * 0.5).tan();
        if tan_half <= 0.0 || !tan_half.is_finite() {
            return 0.0;
        }
        viewport_height * 0.5 / tan_half
    }

    /// `u_fcoef` uniform: logarithmic-depth coefficient, or 0 when disabled.
    #[must_use]
    pub fn log_depth_factor(&self) -> f32 {
        if self.log_depth {
            math::log_depth_factor(self.far)
        } else {
            0.0
        }
    }

    /// Window-space depth `[0, 1]` of a camera-space forward distance `z`.
    ///
    /// Mirrors the shader depth mapping, including the raycast
    /// `gl_FragDepth` path.
    #[must_use]
    pub fn depth_from_z(&self, z: f64) -> f64 {
        math::depth_from_z(z, self.near, self.far, self.log_depth)
    }

    /// World position -> camera space in `f64` (eye at the origin, +z forward).
    ///
    /// Single-shot convenience; hot loops should build a [`CameraView`] once
    /// per frame and reuse it.
    #[must_use]
    pub fn world_to_camera(&self, world: Vec3) -> Vec3 {
        CameraView::new(*self).world_to_camera(world)
    }

    /// World position -> camera-relative `f32` (what the GPU buffers store).
    #[must_use]
    pub fn world_to_camera_f32(&self, world: Vec3) -> [f32; 3] {
        CameraView::new(*self).world_to_camera_f32(world)
    }
}

impl Default for Camera {
    fn default() -> Self {
        Self::new([2.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 1.0])
    }
}

/// A camera snapshot with its basis computed once.
///
/// Use this for all per-vertex work in a frame: the basis is normalised once
/// instead of per point. [`Self::world_to_camera`] applies the floating-origin
/// rebase (see the module docs) before the basis dot products.
#[derive(Clone, Copy, Debug)]
pub struct CameraView {
    camera: Camera,
    basis: Basis,
}

impl CameraView {
    /// Snapshot `camera` and precompute its basis.
    #[must_use]
    pub fn new(camera: Camera) -> Self {
        Self {
            basis: camera.basis(),
            camera,
        }
    }

    /// The camera this view was built from.
    #[must_use]
    pub fn camera(&self) -> &Camera {
        &self.camera
    }

    /// The precomputed world-space basis.
    #[must_use]
    pub fn basis(&self) -> Basis {
        self.basis
    }

    /// World position -> camera space (`f64`), rebased to the floating origin.
    #[must_use]
    pub fn world_to_camera(&self, world: Vec3) -> Vec3 {
        // Floating origin: subtract `Camera::target` first so both operands of
        // the eye-relative subtraction stay near the focus (small f64
        // magnitudes) even when the absolute world coordinate is ~1e11 m.
        let world_rel = sub(world, self.camera.target);
        let eye_rel = sub(self.camera.eye, self.camera.target);
        let d = sub(world_rel, eye_rel);
        [
            dot(d, self.basis.right),
            dot(d, self.basis.up),
            dot(d, self.basis.forward),
        ]
    }

    /// World position -> camera-relative `f32` for upload (the floating-origin
    /// form; only this small camera-space value is ever narrowed).
    #[must_use]
    pub fn world_to_camera_f32(&self, world: Vec3) -> [f32; 3] {
        let c = self.world_to_camera(world);
        [c[0] as f32, c[1] as f32, c[2] as f32]
    }

    /// World-space direction -> camera-space direction (no translation).
    #[must_use]
    pub fn direction_to_camera(&self, dir: Vec3) -> Vec3 {
        [
            dot(dir, self.basis.right),
            dot(dir, self.basis.up),
            dot(dir, self.basis.forward),
        ]
    }
}

/// Orbit camera around a focus point (yaw/pitch/distance, z-up world).
///
/// Matches the legacy flight camera: `eye = target + distance * (cos(pitch)
/// cos(yaw), cos(pitch) sin(yaw), sin(pitch))`. The application owns input
/// mapping; this type only converts an orbit parameterisation to a [`Camera`].
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct OrbitCamera {
    /// Focus point in world space (metres).
    pub target: Vec3,
    /// Distance from the focus in metres.
    pub distance: f64,
    /// Azimuth around +z in radians.
    pub yaw: f64,
    /// Elevation above the equatorial plane in radians.
    pub pitch: f64,
    /// World-space up hint used for the camera basis.
    pub up_hint: Vec3,
}

impl OrbitCamera {
    /// Legacy default yaw used by the initial camera fit.
    pub const DEFAULT_YAW: f64 = 0.6;
    /// Legacy default pitch used by the initial camera fit.
    pub const DEFAULT_PITCH: f64 = 0.95;

    /// A z-up orbit camera at the legacy default angles.
    #[must_use]
    pub fn new(target: Vec3, distance: f64) -> Self {
        Self {
            target,
            distance,
            yaw: Self::DEFAULT_YAW,
            pitch: Self::DEFAULT_PITCH,
            up_hint: [0.0, 0.0, 1.0],
        }
    }

    /// Camera position for the current orbit parameters.
    #[must_use]
    pub fn eye(&self) -> Vec3 {
        let cp = self.pitch.cos();
        let sp = self.pitch.sin();
        let dir = [cp * self.yaw.cos(), cp * self.yaw.sin(), sp];
        add(self.target, scale(dir, self.distance))
    }

    /// Expand to a full [`Camera`] with the given projection settings.
    #[must_use]
    pub fn to_camera(
        &self,
        fov_y_rad: f64,
        aspect: f64,
        near: f64,
        far: f64,
        log_depth: bool,
    ) -> Camera {
        Camera {
            eye: self.eye(),
            target: self.target,
            up: self.up_hint,
            fov_y_rad,
            aspect,
            near,
            far,
            log_depth,
        }
    }
}

impl Default for OrbitCamera {
    fn default() -> Self {
        Self::new([0.0, 0.0, 0.0], 1.0e9)
    }
}

/// Floating-origin subtraction primitive: narrow `world - origin` to `f32`.
///
/// This is the safe order for huge coordinates: the wide subtraction happens
/// in `f64` and only the small relative vector is narrowed. Tests contrast it
/// with [`absolute_to_f32`].
#[must_use]
pub fn relative_to_f32(world: Vec3, origin: Vec3) -> [f32; 3] {
    let rel = sub(world, origin);
    [rel[0] as f32, rel[1] as f32, rel[2] as f32]
}

/// Naive `[f32; 3]` narrowing of an absolute world position.
///
/// Provided for tests/diagnostics only: at HCI magnitudes (~1e11 m) this
/// quantises to kilometres, which is exactly why the renderer subtracts the
/// floating origin first.
#[must_use]
pub fn absolute_to_f32(world: Vec3) -> [f32; 3] {
    [world[0] as f32, world[1] as f32, world[2] as f32]
}

/// The `right x up` handedness constant of the camera basis.
///
/// Kept as a documented helper so tests can assert the convention:
/// `cross(right, up) == -forward`.
#[must_use]
pub fn basis_handedness(basis: &Basis) -> Vec3 {
    cross(basis.right, basis.up)
}
