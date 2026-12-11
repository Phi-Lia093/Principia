//! DAF/SPK version-2 parsing, ported from the v1 `src/core/spk.c` reader.
//!
//! The v1 implementation byte-swapped big-endian kernels in place after
//! parsing their metadata (`spk.c:156`).  v2 must not mutate the mapping, so
//! this parser records the file byte order per segment (`Segment::le`) and the
//! evaluator converts each coefficient as it is read.
//!
//! Layout notes (all offsets are byte offsets into the memory-mapped file):
//!
//! * file record (1024 B): `"DAF/"` at +0, ND at +8, NI at +12, forward
//!   summary-record pointer at +76, architecture marker at +88;
//! * summary record: next-record number as `f64` at +0, summary count as
//!   `f64` at +16, summaries start at +24 in 40-byte steps;
//! * each summary (40 B): `t0`, `t1` (`f64`), target, center, frame, type,
//!   start word, end word (`u32`), all in file byte order;
//! * the last 4 doubles of a segment are `init`, `intlen`, `rsize`, `nrec`;
//! * the segment body starts at `(start_word - 1) * 8` with `MID`, `RADIUS`
//!   followed by the Chebyshev coefficient blocks.

use std::path::Path;

use crate::error::EphemError;

/// Bytes per DAF file record (and per summary record).
pub(crate) const DAF_RECORD_BYTES: usize = 1024;
/// Step between consecutive summaries inside a summary record.
pub(crate) const SUMMARY_STEP_BYTES: usize = 40;
/// Summaries that fit in one 1024-byte summary record: (1024 - 24) / 40.
pub(crate) const MAX_SUMMARIES_PER_RECORD: usize = (DAF_RECORD_BYTES - 24) / SUMMARY_STEP_BYTES;
/// Safety guard for the summary-record chain (mirrors `spk.c:103`).
pub(crate) const MAX_SUMMARY_RECORDS: usize = 64;

/// One type 2/3 J2000 segment, flattened across every loaded kernel.
///
/// `map_index` selects the owning entry of the `Ephemeris` mapping list and
/// `base_offset` is the file offset of the segment's first data record
/// (`(start_word - 1) * 8`).  `le` records the kernel byte order so the
/// evaluator can read big-endian coefficient blocks without mutating the map.
#[derive(Debug, Clone, Copy)]
pub struct Segment {
    /// NAIF id of the target body.
    pub naif: i32,
    /// NAIF id of the center body (0 = solar-system barycenter).
    pub center: i32,
    /// SPK segment type: 2 (position only) or 3 (position + velocity).
    pub spk_type: i32,
    /// `true` if the kernel stores little-endian doubles, `false` for big-endian.
    pub le: bool,
    /// Coverage start, TDB seconds past J2000.
    pub t0: f64,
    /// Coverage end, TDB seconds past J2000.
    pub t1: f64,
    /// Epoch of the first Chebyshev record, TDB seconds past J2000.
    pub init: f64,
    /// Length of one Chebyshev record, seconds.
    pub intlen: f64,
    /// Number of Chebyshev records.
    pub nrec: i32,
    /// Doubles per record, including the leading `MID` and `RADIUS`.
    pub rsize: i32,
    /// Chebyshev coefficients per component.
    pub ncoef: i32,
    /// Index into the `Ephemeris` list of memory mappings.
    pub map_index: usize,
    /// File offset of the first coefficient record.
    pub base_offset: usize,
}

/// Read a `u32` in the requested byte order, or `None` when out of bounds.
pub(crate) fn read_u32(bytes: &[u8], offset: usize, le: bool) -> Option<u32> {
    let raw: [u8; 4] = bytes.get(offset..offset.checked_add(4)?)?.try_into().ok()?;
    Some(if le {
        u32::from_le_bytes(raw)
    } else {
        u32::from_be_bytes(raw)
    })
}

/// Read a `f64` in the requested byte order, or `None` when out of bounds.
pub(crate) fn read_f64(bytes: &[u8], offset: usize, le: bool) -> Option<f64> {
    let raw: [u8; 8] = bytes.get(offset..offset.checked_add(8)?)?.try_into().ok()?;
    Some(if le {
        f64::from_le_bytes(raw)
    } else {
        f64::from_be_bytes(raw)
    })
}

fn malformed(path: &Path, detail: impl Into<String>) -> EphemError {
    EphemError::MalformedSegment {
        path: path.to_path_buf(),
        detail: detail.into(),
    }
}

/// Parse one DAF/SPK kernel image into its usable type 2/3 J2000 segments.
///
/// `map_index` is the index that the resulting segments should record for the
/// `Ephemeris` mapping list.  Every structural problem is an error: unlike the
/// v1 reader this function never silently skips an invalid segment.
pub(crate) fn parse_kernel(
    path: &Path,
    bytes: &[u8],
    map_index: usize,
) -> Result<Vec<Segment>, EphemError> {
    if bytes.len() < DAF_RECORD_BYTES {
        return Err(EphemError::TooShort {
            path: path.to_path_buf(),
            len: bytes.len(),
        });
    }
    if &bytes[..4] != b"DAF/" {
        return Err(EphemError::NotDaf {
            path: path.to_path_buf(),
        });
    }

    let arch = &bytes[88..96];
    let le = if arch == b"LTL-IEEE" {
        true
    } else if arch == b"BIG-IEEE" {
        false
    } else {
        let mut marker = [0u8; 8];
        marker.copy_from_slice(arch);
        return Err(EphemError::UnknownArchitecture {
            path: path.to_path_buf(),
            marker,
        });
    };

    let nd = read_u32(bytes, 8, le).ok_or_else(|| malformed(path, "truncated ND field"))?;
    let ni = read_u32(bytes, 12, le).ok_or_else(|| malformed(path, "truncated NI field"))?;
    if nd != 2 || ni != 6 {
        return Err(EphemError::UnsupportedSummaryShape {
            path: path.to_path_buf(),
            nd,
            ni,
        });
    }

    let mut rec =
        read_u32(bytes, 76, le).ok_or_else(|| malformed(path, "truncated summary pointer"))?;
    if rec == 0 {
        return Err(EphemError::NoSummaryRecords {
            path: path.to_path_buf(),
        });
    }

    let mut segments = Vec::new();
    let mut guard = 0usize;
    while rec != 0 {
        if guard >= MAX_SUMMARY_RECORDS {
            return Err(EphemError::SummaryChainTooLong {
                path: path.to_path_buf(),
            });
        }
        guard += 1;

        let base = (rec as usize - 1)
            .checked_mul(DAF_RECORD_BYTES)
            .ok_or_else(|| malformed(path, format!("summary record {rec} offset overflow")))?;
        if base
            .checked_add(DAF_RECORD_BYTES)
            .is_none_or(|end| end > bytes.len())
        {
            return Err(malformed(
                path,
                format!("summary record {rec} lies outside the file"),
            ));
        }

        let next_d = read_f64(bytes, base, le)
            .ok_or_else(|| malformed(path, format!("truncated summary record {rec}")))?;
        let nsum_d = read_f64(bytes, base + 16, le)
            .ok_or_else(|| malformed(path, format!("truncated summary record {rec}")))?;
        if !next_d.is_finite() || next_d < 0.0 {
            return Err(malformed(
                path,
                format!("summary record {rec}: invalid next-record pointer {next_d}"),
            ));
        }
        if !nsum_d.is_finite() || nsum_d < 0.0 {
            return Err(malformed(
                path,
                format!("summary record {rec}: invalid summary count {nsum_d}"),
            ));
        }
        // Clamp exactly like the v1 reader (`spk.c:110`).
        let nsum = (nsum_d as usize).min(MAX_SUMMARIES_PER_RECORD);

        for i in 0..nsum {
            let ss = base + 24 + i * SUMMARY_STEP_BYTES;
            let t0 = read_f64(bytes, ss, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let t1 = read_f64(bytes, ss + 8, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let target = read_u32(bytes, ss + 16, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let center = read_u32(bytes, ss + 20, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let frame = read_u32(bytes, ss + 24, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let spk_type = read_u32(bytes, ss + 28, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let start_word = read_u32(bytes, ss + 32, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;
            let end_word = read_u32(bytes, ss + 36, le)
                .ok_or_else(|| malformed(path, format!("truncated summary {i} in record {rec}")))?;

            // Only SPK types 2/3 in the J2000 frame are evaluable by the C kernel.
            if spk_type != 2 && spk_type != 3 {
                continue;
            }
            if frame != 1 {
                continue;
            }

            if !t0.is_finite() || !t1.is_finite() {
                return Err(malformed(
                    path,
                    format!("summary {i} in record {rec}: non-finite coverage"),
                ));
            }
            if target > i32::MAX as u32 || center > i32::MAX as u32 {
                return Err(malformed(
                    path,
                    format!("summary {i} in record {rec}: NAIF id out of range"),
                ));
            }
            if start_word < 1
                || (end_word as u64) < u64::from(start_word) + 4
                || (end_word as usize).saturating_mul(8) > bytes.len()
            {
                return Err(malformed(
                    path,
                    format!(
                        "summary {i} in record {rec}: invalid word range {start_word}..{end_word}"
                    ),
                ));
            }

            let tail = (end_word as usize - 1) * 8;
            let init = read_f64(bytes, tail - 24, le)
                .ok_or_else(|| malformed(path, format!("segment {start_word}: truncated init")))?;
            let intlen = read_f64(bytes, tail - 16, le).ok_or_else(|| {
                malformed(path, format!("segment {start_word}: truncated intlen"))
            })?;
            let rsize_d = read_f64(bytes, tail - 8, le)
                .ok_or_else(|| malformed(path, format!("segment {start_word}: truncated rsize")))?;
            let nrec_d = read_f64(bytes, tail, le)
                .ok_or_else(|| malformed(path, format!("segment {start_word}: truncated nrec")))?;

            if !init.is_finite() {
                return Err(malformed(
                    path,
                    format!("segment {start_word}: non-finite init"),
                ));
            }
            if !intlen.is_finite() || intlen <= 0.0 {
                return Err(malformed(
                    path,
                    format!("segment {start_word}: invalid record length {intlen}"),
                ));
            }
            if !rsize_d.is_finite() || rsize_d < 2.0 || rsize_d > f64::from(i32::MAX) {
                return Err(malformed(
                    path,
                    format!("segment {start_word}: invalid record size {rsize_d}"),
                ));
            }
            if !nrec_d.is_finite() || nrec_d < 1.0 || nrec_d > f64::from(i32::MAX) {
                return Err(malformed(
                    path,
                    format!("segment {start_word}: invalid record count {nrec_d}"),
                ));
            }
            let rsize = rsize_d as i32;
            let nrec = nrec_d as i32;
            let components = if spk_type == 2 { 3 } else { 6 };
            let ncoef = (rsize - 2) / components;
            if ncoef < 1 {
                return Err(malformed(
                    path,
                    format!("segment {start_word}: too few coefficients (rsize={rsize})"),
                ));
            }

            let base_offset = (start_word as usize - 1) * 8;
            let span = (nrec as usize)
                .checked_mul(rsize as usize)
                .and_then(|words| words.checked_mul(8))
                .ok_or_else(|| {
                    malformed(path, format!("segment {start_word}: data size overflow"))
                })?;
            let end = base_offset.checked_add(span).ok_or_else(|| {
                malformed(path, format!("segment {start_word}: data offset overflow"))
            })?;
            if end > bytes.len() {
                return Err(malformed(
                    path,
                    format!("segment {start_word}: data runs past end of file"),
                ));
            }

            segments.push(Segment {
                naif: target as i32,
                center: center as i32,
                spk_type: spk_type as i32,
                le,
                t0,
                t1,
                init,
                intlen,
                nrec,
                rsize,
                ncoef,
                map_index,
                base_offset,
            });
        }

        rec = next_d as u32;
    }

    if segments.is_empty() {
        return Err(EphemError::NoUsableSegments {
            path: path.to_path_buf(),
        });
    }
    Ok(segments)
}
