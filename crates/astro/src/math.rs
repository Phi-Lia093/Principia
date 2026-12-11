//! Small dependency-free 3-vector / 3x3 matrix helpers.
//!
//! The public API of this crate works on plain `[f64; 3]` arrays (cartesian
//! coordinates in metres and metres per second, HCI) so callers never have to
//! convert; the internals use the [`V3`] and [`M3`] types below for readable
//! vector algebra.
//!
//! A [`M3`] built from *rows* is the representation of a frame basis: the
//! rows are the world-space unit vectors of the frame axes, so [`M3::apply`]
//! maps a world vector into frame coordinates and [`M3::apply_transpose`] maps
//! frame coordinates back to the world.

use core::ops::{Add, AddAssign, Mul, Neg, Sub, SubAssign};

/// Cartesian 3-vector.
///
/// This is a plain value type: constructing it is free and it has no
/// invariants (it may hold `NaN`/`inf`).  Physical quantities in this crate
/// are documented at their use site (metres, m/s, ...).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct V3 {
    /// x component.
    pub x: f64,
    /// y component.
    pub y: f64,
    /// z component.
    pub z: f64,
}

impl V3 {
    /// The zero vector.
    pub const ZERO: V3 = V3::new(0.0, 0.0, 0.0);
    /// Unit vector along +x.
    pub const X: V3 = V3::new(1.0, 0.0, 0.0);
    /// Unit vector along +y.
    pub const Y: V3 = V3::new(0.0, 1.0, 0.0);
    /// Unit vector along +z.
    pub const Z: V3 = V3::new(0.0, 0.0, 1.0);

    /// Construct from components.
    pub const fn new(x: f64, y: f64, z: f64) -> Self {
        Self { x, y, z }
    }

    /// Construct from an array.
    pub const fn from_array(a: [f64; 3]) -> Self {
        Self::new(a[0], a[1], a[2])
    }

    /// Convert to an array.
    pub const fn to_array(self) -> [f64; 3] {
        [self.x, self.y, self.z]
    }

    /// Dot product.
    pub fn dot(self, other: Self) -> f64 {
        self.x * other.x + self.y * other.y + self.z * other.z
    }

    /// Right-handed cross product (`self x other`).
    pub fn cross(self, other: Self) -> Self {
        Self::new(
            self.y * other.z - self.z * other.y,
            self.z * other.x - self.x * other.z,
            self.x * other.y - self.y * other.x,
        )
    }

    /// Squared Euclidean norm.
    pub fn norm_sq(self) -> f64 {
        self.dot(self)
    }

    /// Euclidean norm.
    pub fn norm(self) -> f64 {
        self.norm_sq().sqrt()
    }

    /// Distance to `other`.
    pub fn distance(self, other: Self) -> f64 {
        (self - other).norm()
    }

    /// Unit vector in the same direction, or `None` when the norm is smaller
    /// than `tol` (or non-finite).
    pub fn unit(self, tol: f64) -> Option<Self> {
        let n = self.norm();
        if n.is_finite() && n > tol {
            Some(self * (1.0 / n))
        } else {
            None
        }
    }

    /// Like [`V3::unit`] but falls back to `fallback` for a degenerate vector.
    pub fn unit_or(self, fallback: Self) -> Self {
        self.unit(0.0).unwrap_or(fallback)
    }

    /// Multiply by a scalar.
    pub fn scaled(self, s: f64) -> Self {
        self * s
    }

    /// True when every component is finite.
    pub fn is_finite(self) -> bool {
        self.x.is_finite() && self.y.is_finite() && self.z.is_finite()
    }
}

impl From<[f64; 3]> for V3 {
    fn from(a: [f64; 3]) -> Self {
        Self::from_array(a)
    }
}

impl From<V3> for [f64; 3] {
    fn from(v: V3) -> Self {
        v.to_array()
    }
}

impl Add for V3 {
    type Output = V3;

    fn add(self, rhs: Self) -> Self {
        Self::new(self.x + rhs.x, self.y + rhs.y, self.z + rhs.z)
    }
}

impl AddAssign for V3 {
    fn add_assign(&mut self, rhs: Self) {
        *self = *self + rhs;
    }
}

impl Sub for V3 {
    type Output = V3;

    fn sub(self, rhs: Self) -> Self {
        Self::new(self.x - rhs.x, self.y - rhs.y, self.z - rhs.z)
    }
}

impl SubAssign for V3 {
    fn sub_assign(&mut self, rhs: Self) {
        *self = *self - rhs;
    }
}

impl Mul<f64> for V3 {
    type Output = V3;

    fn mul(self, rhs: f64) -> Self {
        Self::new(self.x * rhs, self.y * rhs, self.z * rhs)
    }
}

impl Mul<V3> for f64 {
    type Output = V3;

    fn mul(self, rhs: V3) -> V3 {
        rhs * self
    }
}

impl Neg for V3 {
    type Output = V3;

    fn neg(self) -> Self {
        Self::new(-self.x, -self.y, -self.z)
    }
}

/// A 3x3 matrix stored as three row vectors.
///
/// This is the natural storage for a frame basis (see the module docs); a
/// generic matrix product [`M3::mul`] and determinant are provided as well.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct M3 {
    /// The three rows.
    pub rows: [[f64; 3]; 3],
}

impl M3 {
    /// The identity matrix.
    pub const IDENTITY: M3 = M3 {
        rows: [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]],
    };

    /// Construct from rows.
    pub const fn from_rows(rows: [[f64; 3]; 3]) -> Self {
        Self { rows }
    }

    /// Construct from rows given as vectors.
    pub const fn from_row_vectors(r0: V3, r1: V3, r2: V3) -> Self {
        Self::from_rows([[r0.x, r0.y, r0.z], [r1.x, r1.y, r1.z], [r2.x, r2.y, r2.z]])
    }

    /// Construct from columns.
    pub const fn from_columns(c0: V3, c1: V3, c2: V3) -> Self {
        Self::from_rows([[c0.x, c1.x, c2.x], [c0.y, c1.y, c2.y], [c0.z, c1.z, c2.z]])
    }

    /// One row as a vector.
    pub fn row(&self, i: usize) -> V3 {
        V3::from_array(self.rows[i])
    }

    /// One column as a vector.
    pub fn column(&self, i: usize) -> V3 {
        V3::new(self.rows[0][i], self.rows[1][i], self.rows[2][i])
    }

    /// Transpose.
    pub fn transpose(&self) -> Self {
        Self::from_columns(self.row(0), self.row(1), self.row(2))
    }

    /// Matrix-vector product `self * v` (rows dot `v`).
    ///
    /// For a basis matrix this maps a world vector into frame coordinates.
    pub fn apply(&self, v: V3) -> V3 {
        V3::new(self.row(0).dot(v), self.row(1).dot(v), self.row(2).dot(v))
    }

    /// Transposed matrix-vector product `self^T * v`.
    ///
    /// For a basis matrix this maps frame coordinates back into the world.
    pub fn apply_transpose(&self, v: V3) -> V3 {
        self.row(0) * v.x + self.row(1) * v.y + self.row(2) * v.z
    }

    /// Matrix product `self * rhs`.
    pub fn mul(&self, rhs: &M3) -> M3 {
        let mut rows = [[0.0_f64; 3]; 3];
        for (i, out) in rows.iter_mut().enumerate() {
            for (j, cell) in out.iter_mut().enumerate() {
                *cell = self.rows[i][0] * rhs.rows[0][j]
                    + self.rows[i][1] * rhs.rows[1][j]
                    + self.rows[i][2] * rhs.rows[2][j];
            }
        }
        M3::from_rows(rows)
    }

    /// Determinant.
    pub fn det(&self) -> f64 {
        let r = &self.rows;
        r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1])
            - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0])
            + r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0])
    }

    /// True when the rows are mutually orthonormal (to within `tol`) and form
    /// a right-handed basis (`det = +1`).  A rotation matrix with positive
    /// determinant satisfies this.
    pub fn is_rotation(&self, tol: f64) -> bool {
        let (r0, r1, r2) = (self.row(0), self.row(1), self.row(2));
        (r0.norm() - 1.0).abs() <= tol
            && (r1.norm() - 1.0).abs() <= tol
            && (r2.norm() - 1.0).abs() <= tol
            && r0.dot(r1).abs() <= tol
            && r0.dot(r2).abs() <= tol
            && r1.dot(r2).abs() <= tol
            && (self.det() - 1.0).abs() <= tol
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn close(a: f64, b: f64, tol: f64) -> bool {
        (a - b).abs() <= tol
    }

    #[test]
    fn vector_algebra() {
        let a = V3::new(1.0, 2.0, 3.0);
        let b = V3::new(-4.0, 5.0, 6.0);
        assert!(close(a.dot(b), 24.0, 1e-15));
        let c = a.cross(b);
        assert_eq!(c, V3::new(-3.0, -18.0, 13.0));
        // Cross product is orthogonal to both operands.
        assert!(c.dot(a).abs() < 1e-12);
        assert!(c.dot(b).abs() < 1e-12);
        // Right-handed: x cross y = z.
        assert_eq!(V3::X.cross(V3::Y), V3::Z);
        assert!(close(V3::new(3.0, 4.0, 0.0).norm(), 5.0, 1e-15));
        let u = V3::new(3.0, 4.0, 0.0).unit(0.0).unwrap();
        assert!(close(u.norm(), 1.0, 1e-15));
        assert!(V3::ZERO.unit(0.0).is_none());
        assert_eq!(V3::ZERO.unit_or(V3::X), V3::X);
        assert!(close(a.distance(V3::ZERO), a.norm(), 1e-15));
        assert_eq!((V3::new(1.0, 2.0, 3.0) * 2.0).to_array(), [2.0, 4.0, 6.0]);
        assert_eq!((2.0 * V3::new(1.0, 2.0, 3.0)).to_array(), [2.0, 4.0, 6.0]);
        assert_eq!(V3::from_array([1.0, 2.0, 3.0]), a);
        assert_eq!(a.to_array(), [1.0, 2.0, 3.0]);
    }

    #[test]
    fn matrix_helpers() {
        let m = M3::from_rows([[0.0, -1.0, 0.0], [1.0, 0.0, 0.0], [0.0, 0.0, 1.0]]);
        assert!(m.is_rotation(1e-12));
        assert_eq!(m.apply(V3::X), V3::Y);
        assert_eq!(m.apply(V3::Y), -V3::X);
        assert_eq!(m.apply_transpose(V3::Y), V3::X);
        assert!(close(m.det(), 1.0, 1e-15));
        assert_eq!(m.mul(&M3::IDENTITY), m);
        assert_eq!(M3::IDENTITY.mul(&m), m);
        assert_eq!(
            m.transpose(),
            M3::from_rows([[0.0, 1.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 0.0, 1.0]])
        );
        // apply then apply_transpose is the identity for a rotation.
        let v = V3::new(1.5, -2.5, 3.5);
        assert!((m.apply_transpose(m.apply(v)) - v).norm() < 1e-15);
        // A reflection is not a rotation.
        let refl = M3::from_rows([[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, -1.0]]);
        assert!(!refl.is_rotation(1e-12));
    }
}
