//! Small self-contained vector/matrix math for the renderer.
//!
//! The workspace deliberately avoids an external math crate for the renderer
//! (`glam` etc. are f32-only and the camera/world work here is f64); this
//! module provides exactly what the renderer needs, in `f64`, with the same
//! camera-space convention as the legacy GL renderer:
//!
//! * camera space: `x` = right, `y` = up, `z` = forward (distance in front of
//!   the eye), so `clip.w == z`;
//! * perspective maps `z = near` to NDC `-1` and `z = far` to NDC `+1`;
//! * logarithmic depth replaces the projected NDC depth with
//!   `log2(1 + z) * 2 / log2(1 + far) - 1`, which after the viewport
//!   transform is `gl_FragDepth / gl_FragCoord.z = log2(1 + z) / log2(1 + far)`
//!   (the legacy `u_fcoef` trick).

/// A 3-vector in `f64` (metres for world positions, unit vectors for directions).
pub type Vec3 = [f64; 3];

/// A 4x4 matrix, column-major: `m[column][row]`.
///
/// This is the same memory order as the `[f32; 16]` slice uploaded to GL via
/// `glUniformMatrix4fv(..., transpose = false, ...)`.
pub type Mat4 = [[f64; 4]; 4];

/// `a + b`.
#[must_use]
pub fn add(a: Vec3, b: Vec3) -> Vec3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}

/// `a - b`.
#[must_use]
pub fn sub(a: Vec3, b: Vec3) -> Vec3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

/// `a * s`.
#[must_use]
pub fn scale(a: Vec3, s: f64) -> Vec3 {
    [a[0] * s, a[1] * s, a[2] * s]
}

/// Dot product.
#[must_use]
pub fn dot(a: Vec3, b: Vec3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

/// Cross product.
#[must_use]
pub fn cross(a: Vec3, b: Vec3) -> Vec3 {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}

/// Euclidean length.
#[must_use]
pub fn length(a: Vec3) -> f64 {
    dot(a, a).sqrt()
}

/// Unit vector, or `fallback` when `a` is zero / non-finite.
#[must_use]
pub fn normalize_or(a: Vec3, fallback: Vec3) -> Vec3 {
    let len = length(a);
    if len > 1e-300 && len.is_finite() {
        scale(a, 1.0 / len)
    } else {
        fallback
    }
}

/// True when every component is finite.
#[must_use]
pub fn is_finite(a: Vec3) -> bool {
    a[0].is_finite() && a[1].is_finite() && a[2].is_finite()
}

/// A right-handed screen basis in world space (`right x up == -forward`, the
/// legacy convention for a right-handed z-up world).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Basis {
    /// Screen-space +x direction in world space.
    pub right: Vec3,
    /// Screen-space +y direction in world space.
    pub up: Vec3,
    /// View direction (from the eye toward the target) in world space.
    pub forward: Vec3,
}

impl Basis {
    /// Build the camera basis from an eye/target pair and an up hint.
    ///
    /// `right = normalize(cross(forward, up_hint))`, `up = cross(right,
    /// forward)`. When `forward` is (numerically) parallel to the hint the
    /// hint is replaced by the next world axis so the basis never degenerates
    /// (the legacy renderer did the same for its full-360° pitch orbit).
    #[must_use]
    pub fn from_eye_target_up(eye: Vec3, target: Vec3, up_hint: Vec3) -> Self {
        let forward = normalize_or(sub(target, eye), [0.0, 0.0, 1.0]);
        let mut hint = normalize_or(up_hint, [0.0, 0.0, 1.0]);
        if dot(forward, hint).abs() > 0.9999 {
            hint = if forward[2].abs() < 0.9 {
                [0.0, 0.0, 1.0]
            } else {
                [1.0, 0.0, 0.0]
            };
        }
        let right = normalize_or(cross(forward, hint), [1.0, 0.0, 0.0]);
        Self {
            right,
            up: cross(right, forward),
            forward,
        }
    }
}

/// The identity matrix.
#[must_use]
pub fn identity() -> Mat4 {
    let mut m = [[0.0; 4]; 4];
    m[0][0] = 1.0;
    m[1][1] = 1.0;
    m[2][2] = 1.0;
    m[3][3] = 1.0;
    m
}

/// `a * b` (column-major, so the result applies `b` first).
#[must_use]
pub fn mul(a: &Mat4, b: &Mat4) -> Mat4 {
    let mut out = [[0.0; 4]; 4];
    for col in 0..4 {
        for row in 0..4 {
            let mut sum = 0.0;
            for k in 0..4 {
                sum += a[k][row] * b[col][k];
            }
            out[col][row] = sum;
        }
    }
    out
}

/// Transform a point by `m`, returning homogeneous `[x, y, z, w]` (clip space).
#[must_use]
pub fn transform_point(m: &Mat4, p: Vec3) -> [f64; 4] {
    let mut out = [0.0; 4];
    for (row, out_row) in out.iter_mut().enumerate() {
        *out_row = m[0][row] * p[0] + m[1][row] * p[1] + m[2][row] * p[2] + m[3][row];
    }
    out
}

/// Flatten a column-major matrix to the `[f32; 16]` layout GL expects.
#[must_use]
pub fn to_f32_flat(m: &Mat4) -> [f32; 16] {
    let mut out = [0.0_f32; 16];
    for col in 0..4 {
        for row in 0..4 {
            out[col * 4 + row] = m[col][row] as f32;
        }
    }
    out
}

/// Logarithmic-depth coefficient used by the shaders:
/// `2 / log2(1 + far)`.
///
/// The vertex shader maps camera-space `z` (which equals clip `w`) to
/// `z_ndc = clamp(log2(1 + z) * fcoef - 1, -1, 1)`, so the window-space depth
/// becomes `log2(1 + z) / log2(1 + far)`: one buffer with uniform *relative*
/// precision from metres out to the far plane, instead of the near-plane
/// dominated precision of a regular perspective depth buffer.
#[must_use]
pub fn log_depth_factor(far: f64) -> f32 {
    if !(far > 1.0 && far.is_finite()) {
        return 0.0;
    }
    (2.0 / (1.0 + far).log2()) as f32
}

/// Convert a camera-space forward distance `z` to window-space depth `[0, 1]`
/// using the same mapping as the shaders (logarithmic or conventional).
///
/// This mirrors `depth_from_z()` in `sphere.fs` and the `gl_FragDepth`
/// computation for raycast surfaces; tests use it to verify the CPU and GPU
/// mappings agree.
#[must_use]
pub fn depth_from_z(z: f64, near: f64, far: f64, log_depth: bool) -> f64 {
    let z = z.max(1e-6);
    if log_depth {
        let fcoef = f64::from(log_depth_factor(far));
        if fcoef > 0.0 {
            return (0.5 * fcoef * (1.0 + z).log2()).clamp(0.0, 1.0);
        }
    }
    let a = (far + near) / (far - near);
    let b = -2.0 * far * near / (far - near);
    let ndc = a + b / z;
    (0.5 * ndc + 0.5).clamp(0.0, 1.0)
}

/// Billboard half-size needed to cover the screen silhouette of a sphere of
/// `radius` centred at the camera-space position `center`.
///
/// A radius-sized quad is only correct on the optical axis: off-axis the
/// silhouette's tangent cone projects onto the billboard plane as an ellipse
/// that reaches farther from the centre than the sphere's radius, so a naive
/// quad cuts the body with a straight inner edge near the window border. This
/// ports the legacy exact ellipse-extent computation (see `render.c`:
/// `billboard_size`): solve the implicit quadratic for the axis-aligned
/// extremes of the tangent-cone ellipse, cap at the window cover and add 5 %
/// margin. Returns at least `radius` (tiny-body floor).
#[must_use]
pub fn billboard_half_size(center: Vec3, radius: f64, fov_y_rad: f64, aspect: f64) -> f64 {
    let (cx, cy, cz) = (center[0], center[1], center[2]);
    let aspect = if aspect > 0.0 { aspect } else { 1.0 };
    let tan_half = (fov_y_rad * 0.5).tan().abs();
    let corner = (tan_half * (1.0 + aspect * aspect).sqrt()).atan();
    let reach = cz * corner.tan();
    let win_cover = cx.abs().max(cy.abs()) + reach;
    let r2 = radius * radius;
    let d = (cx * cx + cy * cy + cz * cz).sqrt();
    if !(d.is_finite() && radius > 0.0) {
        return radius.max(0.0);
    }
    if d <= radius {
        // Camera inside the body: it fills the window.
        return win_cover.max(radius);
    }

    // Implicit ellipse A u^2 + B v^2 + C u v + D u + E v + F <= 0 with
    // u = x - cx, v = y - cy (from |C x Q|^2 <= R^2 |Q|^2 at z = cz).
    let a = cz * cz + cy * cy - r2;
    let b = cz * cz + cx * cx - r2;
    let c = -2.0 * cx * cy;
    let dq = -2.0 * r2 * cx;
    let e = -2.0 * r2 * cy;
    let f = -r2 * (cx * cx + cy * cy + cz * cz);
    let mut ext: f64 = 0.0;

    // x extremes: vertical tangents (dF/dv = 0) collapse the ellipse to a
    // quadratic in u: (A - C^2/4B) u^2 + (D - CE/2B) u + (F - E^2/4B) = 0.
    if b.abs() > 1e-30 {
        let qa = a - (c * c) / (4.0 * b);
        let qb = dq - (c * e) / (2.0 * b);
        let qc = f - (e * e) / (4.0 * b);
        ext = ext.max(quadratic_extent(qa, qb, qc));
    }
    // y extremes: horizontal tangents (dF/du = 0).
    if a.abs() > 1e-30 {
        let qa = b - (c * c) / (4.0 * a);
        let qb = e - (c * dq) / (2.0 * a);
        let qc = f - (dq * dq) / (4.0 * a);
        ext = ext.max(quadratic_extent(qa, qb, qc));
    }
    if !(ext > 0.0 && ext.is_finite()) {
        return win_cover.max(radius);
    }
    let size = ext.min(win_cover) * 1.05;
    size.max(radius)
}

/// Largest `|u|` root of `a u^2 + b u + c = 0`, or 0 when there is none.
fn quadratic_extent(a: f64, b: f64, c: f64) -> f64 {
    if a.abs() <= 1e-30 {
        return 0.0;
    }
    let disc = b * b - 4.0 * a * c;
    if disc.is_nan() || disc < 0.0 {
        return 0.0;
    }
    let sq = disc.sqrt();
    ((-b + sq) / (2.0 * a))
        .abs()
        .max(((-b - sq) / (2.0 * a)).abs())
}
