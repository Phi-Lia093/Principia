//! Error type for ephemeris kernel loading.
//!
//! `principia-ephem` is strict (decision D006): every kernel named by the
//! configuration must open and parse, otherwise loading fails with an error
//! that names the offending file.  There is no "skip the bad kernel and fall
//! back to numerical integration" path any more.

use std::fmt;
use std::io;
use std::path::PathBuf;

/// Failure while loading one or more SPK kernels.
#[derive(Debug)]
pub enum EphemError {
    /// The file could not be opened or memory-mapped.
    Io { path: PathBuf, source: io::Error },
    /// The file is smaller than one 1024-byte DAF record.
    TooShort { path: PathBuf, len: usize },
    /// The file record does not start with the `DAF/` magic.
    NotDaf { path: PathBuf },
    /// The architecture marker at file-record offset 88 is not understood.
    UnknownArchitecture { path: PathBuf, marker: [u8; 8] },
    /// The file record does not describe the only summary shape we support.
    UnsupportedSummaryShape { path: PathBuf, nd: u32, ni: u32 },
    /// The file record's forward summary-record pointer is zero.
    NoSummaryRecords { path: PathBuf },
    /// The summary-record chain is longer than the safety guard allows.
    SummaryChainTooLong { path: PathBuf },
    /// A summary or segment descriptor is structurally invalid.
    MalformedSegment { path: PathBuf, detail: String },
    /// The kernel parsed, but contains no usable type 2/3 J2000 segment.
    NoUsableSegments { path: PathBuf },
    /// Flattening all kernels produced more segments than the C ABI can index.
    TooManySegments { count: usize },
}

impl fmt::Display for EphemError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io { path, source } => {
                write!(f, "ephemeris: cannot read {}: {source}", path.display())
            }
            Self::TooShort { path, len } => write!(
                f,
                "ephemeris: {} is too short ({len} bytes; a DAF file record is 1024)",
                path.display()
            ),
            Self::NotDaf { path } => {
                write!(
                    f,
                    "ephemeris: {} is not a DAF file (bad magic)",
                    path.display()
                )
            }
            Self::UnknownArchitecture { path, marker } => write!(
                f,
                "ephemeris: {}: unknown architecture marker {:?}",
                path.display(),
                String::from_utf8_lossy(marker)
            ),
            Self::UnsupportedSummaryShape { path, nd, ni } => write!(
                f,
                "ephemeris: {}: unsupported summary shape (ND={nd}, NI={ni}; expected 2/6)",
                path.display()
            ),
            Self::NoSummaryRecords { path } => {
                write!(f, "ephemeris: {}: no summary records", path.display())
            }
            Self::SummaryChainTooLong { path } => write!(
                f,
                "ephemeris: {}: summary-record chain exceeds the 64-record guard",
                path.display()
            ),
            Self::MalformedSegment { path, detail } => {
                write!(
                    f,
                    "ephemeris: {}: malformed segment: {detail}",
                    path.display()
                )
            }
            Self::NoUsableSegments { path } => write!(
                f,
                "ephemeris: {}: no usable type 2/3 J2000 segments",
                path.display()
            ),
            Self::TooManySegments { count } => write!(
                f,
                "ephemeris: {count} segments do not fit the 32-bit C descriptor table"
            ),
        }
    }
}

impl std::error::Error for EphemError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Io { source, .. } => Some(source),
            _ => None,
        }
    }
}
