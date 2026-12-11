//! JPL SPK/DAF ephemeris parsing for the v2 engine.
//!
//! `principia-ephem` memory-maps the configured SPK kernels (read-only), parses
//! the DAF summary records and segment descriptors, and hands the C11 kernel a
//! flat `PcEphemSeg` / `PcNaifMap` table.  The C kernel owns the hot-path
//! Chebyshev evaluation; the Rust evaluator in this crate exists so the parser
//! and golden fixtures can be validated without the FFI.
//!
//! Design decisions carried over from the reset plan:
//!
//! * **Read-only mappings.**  The v1 reader byte-swapped big-endian file images
//!   in place (COW); v2 records the file byte order per segment and converts
//!   each coefficient on read (`Segment::le`), exactly what the C evaluator in
//!   `c/src/ephem_eval.c` does.
//! * **No fallback (D006).**  Any unreadable or invalid kernel fails
//!   [`Ephemeris::load`] with an error naming the path.  Kernels are never
//!   skipped.
//! * **First covering segment wins.**  Segments from all kernels are flattened
//!   and stably sorted by NAIF id, preserving the kernel/segment order within
//!   one target, which matches the v1 `SpkSet` lookup order.

#![deny(unsafe_code)]

pub const CRATE: &str = "principia-ephem";

mod daf;
mod error;
#[cfg(test)]
mod tests;

use std::fs::File;
use std::io;
use std::path::{Path, PathBuf};

use memmap2::Mmap;
use principia_core_sys::{PcEphemSeg, PcNaifMap};

pub use daf::Segment;
pub use error::EphemError;

use daf::read_f64;

/// Depth guard for center chains (mirrors `spk.c:250`).
const MAX_CENTER_DEPTH: u32 = 8;

/// Kilometres (kernel unit) to metres (engine unit).
const KM_TO_M: f64 = 1000.0;

/// A set of parsed SPK kernels, ready to be described to the C11 kernel.
///
/// The struct owns the read-only memory maps, so every pointer produced by
/// [`Ephemeris::pc_segments`] or [`Ephemeris::segment_ptr`] stays valid until
/// the `Ephemeris` is dropped.
pub struct Ephemeris {
    mmaps: Vec<Mmap>,
    segments: Vec<Segment>,
    naif_maps: Vec<PcNaifMap>,
}

impl std::fmt::Debug for Ephemeris {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Ephemeris")
            .field("kernels", &self.mmaps.len())
            .field("segments", &self.segments.len())
            .field("naif_maps", &self.naif_maps.len())
            .finish()
    }
}

impl Ephemeris {
    /// Load and parse `paths` in configuration order.
    ///
    /// Loading is strict: the first unreadable or structurally invalid kernel
    /// aborts with an error naming that path (D006).  `.bsp` files are mapped
    /// read-only; they are not modified in any way.
    pub fn load(paths: &[PathBuf]) -> Result<Self, EphemError> {
        let mut mmaps = Vec::with_capacity(paths.len());
        let mut segments = Vec::new();
        for path in paths {
            let mmap = map_read_only(path).map_err(|source| EphemError::Io {
                path: path.clone(),
                source,
            })?;
            let mut parsed = daf::parse_kernel(path, &mmap[..], mmaps.len())?;
            segments.append(&mut parsed);
            mmaps.push(mmap);
        }

        // Stable sort keeps the configuration/kernel order inside one NAIF id,
        // so "first covering segment wins" matches v1 `spkset_state_depth`.
        segments.sort_by_key(|segment| segment.naif);
        let naif_maps = build_naif_maps(&segments)?;

        Ok(Self {
            mmaps,
            segments,
            naif_maps,
        })
    }

    /// All parsed segments, flattened and stably sorted by NAIF id.
    pub fn segments(&self) -> &[Segment] {
        &self.segments
    }

    /// Contiguous NAIF-id ranges into [`Ephemeris::segments`], sorted by NAIF.
    ///
    /// This is the table handed to the C kernel, one `PcNaifMap` per target.
    pub fn naif_maps(&self) -> &[PcNaifMap] {
        &self.naif_maps
    }

    /// Pointer to the first data record of `seg` inside its memory mapping.
    ///
    /// The returned pointer is valid while the `Ephemeris` lives.  A `Segment`
    /// that does not belong to this `Ephemeris` (out-of-range `map_index`)
    /// yields a null pointer instead of panicking.
    pub fn segment_ptr(&self, seg: &Segment) -> *const u8 {
        match self.mmaps.get(seg.map_index) {
            Some(mmap) => mmap.as_ptr().wrapping_add(seg.base_offset),
            None => std::ptr::null(),
        }
    }

    /// Fill one [`PcEphemSeg`] per segment, ready for `PcWorldDesc::segs`.
    ///
    /// The `base` pointers alias this `Ephemeris`' read-only mappings; the C
    /// kernel copies the descriptor table but keeps the pointers, so the
    /// `Ephemeris` must outlive the `World` that uses it.
    pub fn pc_segments(&self) -> Vec<PcEphemSeg> {
        self.segments
            .iter()
            .map(|seg| PcEphemSeg {
                naif: seg.naif,
                center: seg.center,
                type_: seg.spk_type,
                le: i32::from(seg.le),
                t0: seg.t0,
                t1: seg.t1,
                init: seg.init,
                intlen: seg.intlen,
                nrec: seg.nrec,
                rsize: seg.rsize,
                ncoef: seg.ncoef,
                base: self.segment_ptr(seg),
            })
            .collect()
    }

    /// Combined coverage of `naif` across every loaded segment, in TDB seconds
    /// past J2000.  `None` when no kernel carries the body.
    pub fn coverage(&self, naif: i32) -> Option<(f64, f64)> {
        let (first, end) = self.segment_range(naif)?;
        let mut t0 = f64::INFINITY;
        let mut t1 = f64::NEG_INFINITY;
        for seg in &self.segments[first..end] {
            t0 = t0.min(seg.t0);
            t1 = t1.max(seg.t1);
        }
        Some((t0, t1))
    }

    /// Position and velocity of `naif` at `tdb_s` (TDB seconds past J2000),
    /// in metres and metres/second, resolved to the solar-system barycenter.
    ///
    /// This is a pure-Rust mirror of the C evaluator, used for tests and frame
    /// validation; the integration hot path lives in `c/src/ephem_eval.c`.
    /// Returns `None` when the body is unknown or `tdb_s` is outside every
    /// segment's coverage.
    pub fn state_m(&self, naif: i32, tdb_s: f64) -> Option<([f64; 3], [f64; 3])> {
        self.state_at(naif, tdb_s, 0)
    }

    fn state_at(&self, naif: i32, tdb_s: f64, depth: u32) -> Option<([f64; 3], [f64; 3])> {
        if naif == 0 {
            return Some(([0.0; 3], [0.0; 3]));
        }
        if depth > MAX_CENTER_DEPTH {
            return None;
        }
        let (first, end) = self.segment_range(naif)?;
        for seg in &self.segments[first..end] {
            let Some((pos, vel)) = self.segment_state(seg, tdb_s) else {
                continue;
            };
            if seg.center == 0 {
                return Some((pos, vel));
            }
            // Resolve the center chain across every loaded kernel (a Ceres
            // segment is centered on the Sun, whose state lives in de440s).
            if let Some((center_pos, center_vel)) = self.state_at(seg.center, tdb_s, depth + 1) {
                return Some((
                    [
                        pos[0] + center_pos[0],
                        pos[1] + center_pos[1],
                        pos[2] + center_pos[2],
                    ],
                    [
                        vel[0] + center_vel[0],
                        vel[1] + center_vel[1],
                        vel[2] + center_vel[2],
                    ],
                ));
            }
            // Otherwise try the target's next era, like `spk.c:274`.
        }
        None
    }

    /// Chebyshev state of one segment at `tdb_s`, in metres / m·s⁻¹.
    fn segment_state(&self, seg: &Segment, tdb_s: f64) -> Option<([f64; 3], [f64; 3])> {
        if tdb_s < seg.t0 || tdb_s > seg.t1 {
            return None;
        }
        let bytes: &[u8] = &self.mmaps.get(seg.map_index)?[..];

        let dt = tdb_s - seg.init;
        // `as` casts saturate (and map NaN to 0), then clamp into the record table.
        let mut rec = (dt / seg.intlen) as i64;
        rec = rec.clamp(0, i64::from(seg.nrec) - 1);
        let offset = (dt - rec as f64 * seg.intlen).clamp(0.0, seg.intlen);
        let x = 2.0 * offset / seg.intlen - 1.0;

        let ncoef = seg.ncoef as usize;
        let record_base = seg.base_offset + rec as usize * seg.rsize as usize * 8;
        let mut pos = [0.0_f64; 3];
        let mut vel = [0.0_f64; 3];
        for component in 0..3 {
            // The record starts with MID and RADIUS, hence the +2.
            let pos_base = record_base + (2 + component * ncoef) * 8;
            let coef = |k: usize| read_f64(bytes, pos_base + k * 8, seg.le).unwrap_or(f64::NAN);
            pos[component] = cheb_sum(x, ncoef, coef) * KM_TO_M;
            let velocity_km_s = if seg.spk_type == 2 {
                // Type 2 stores position only: differentiate the Chebyshev sum
                // and undo the normalisation of x (x = 2*(t-init)/intlen - 1).
                cheb_deriv(x, ncoef, coef) * (2.0 / seg.intlen)
            } else {
                // Type 3 stores a second block of velocity coefficients.
                let vel_base = record_base + (2 + (3 + component) * ncoef) * 8;
                let vcoef =
                    |k: usize| read_f64(bytes, vel_base + k * 8, seg.le).unwrap_or(f64::NAN);
                cheb_sum(x, ncoef, vcoef)
            };
            vel[component] = velocity_km_s * KM_TO_M;
        }
        Some((pos, vel))
    }

    /// Inclusive segment index range for `naif` (empty when absent).
    fn segment_range(&self, naif: i32) -> Option<(usize, usize)> {
        let index = self
            .naif_maps
            .binary_search_by_key(&naif, |map| map.naif)
            .ok()?;
        let map = self.naif_maps[index];
        let first = map.first_seg as usize;
        let end = first + map.seg_count as usize;
        Some((first, end))
    }
}

/// Sum `c[0] * T_0(x) + … + c[n-1] * T_{n-1}(x)` with Clenshaw's recurrence.
///
/// `coef(k)` reads the k-th coefficient from the (possibly big-endian) file
/// image; the loop shape matches `cheb_sum` in `spk.c:196`.
fn cheb_sum<F: Fn(usize) -> f64>(x: f64, n: usize, coef: F) -> f64 {
    let mut d1 = 0.0;
    let mut d2 = 0.0;
    for i in (1..n).rev() {
        let d0 = 2.0 * x * d1 - d2 + coef(i);
        d2 = d1;
        d1 = d0;
    }
    x * d1 - d2 + coef(0)
}

/// `d/dx` of the same Chebyshev sum, i.e. `sum_{k>=1} k * c[k] * U_{k-1}(x)`.
///
/// Mirrors `cheb_deriv` in `spk.c:207`.
fn cheb_deriv<F: Fn(usize) -> f64>(x: f64, n: usize, coef: F) -> f64 {
    let mut d1 = 0.0;
    let mut d2 = 0.0;
    for i in (1..n).rev() {
        let d0 = 2.0 * x * d1 - d2 + i as f64 * coef(i);
        d2 = d1;
        d1 = d0;
    }
    d1
}

/// Group the flattened segments into contiguous NAIF ranges.
fn build_naif_maps(segments: &[Segment]) -> Result<Vec<PcNaifMap>, EphemError> {
    let mut maps = Vec::new();
    let mut start = 0;
    while start < segments.len() {
        let naif = segments[start].naif;
        let mut end = start + 1;
        while end < segments.len() && segments[end].naif == naif {
            end += 1;
        }
        let first_seg = i32::try_from(start).map_err(|_| EphemError::TooManySegments {
            count: segments.len(),
        })?;
        let seg_count = i32::try_from(end - start).map_err(|_| EphemError::TooManySegments {
            count: segments.len(),
        })?;
        maps.push(PcNaifMap {
            naif,
            first_seg,
            seg_count,
        });
        start = end;
    }
    Ok(maps)
}

/// Map a kernel file read-only.
///
/// # Why this `unsafe`
///
/// `memmap2::Mmap::map` is `unsafe` because the mapping is only sound while no
/// other process mutates or truncates the file; Rust cannot enforce that.  SPK
/// kernels ship as read-only data assets and are never written by the engine,
/// the mapping itself is read-only, and the `Mmap` is owned by `Ephemeris` for
/// as long as any pointer derived from it is exposed.  This is the crate's only
/// `unsafe` operation; the crate still `#![deny(unsafe_code)]` everywhere else.
#[allow(unsafe_code)]
fn map_read_only(path: &Path) -> io::Result<Mmap> {
    let file = File::open(path)?;
    // SAFETY: see the doc comment above; the mapping is read-only and owned.
    unsafe { Mmap::map(&file) }
}
