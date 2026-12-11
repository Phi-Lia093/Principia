//! Golden-fixture tests for the SPK parser and the reference evaluator.
//!
//! The kernels are gitignored (`data/*.bsp`), so every data-dependent test is
//! skipped with a message when the files are absent (e.g. in CI).  When the
//! data is present the tests validate the parser against
//! `tests/golden/scenarios/01_leo_coast/initial_bodies.csv`, whose J2000 states
//! were captured from the v1 implementation querying these same kernels.

use std::fs;
use std::path::{Path, PathBuf};

use crate::{EphemError, Ephemeris};

/// Mirrors the `kernels` list of `config/solar_system.json`.
const CONFIGURED_KERNELS: [&str; 10] = [
    "de440s.bsp",
    "mar099s.bsp",
    "mar099.bsp",
    "jup365.bsp",
    "sat441.bsp",
    "nep097.bsp",
    "ura111l.bsp",
    "plu060.bsp",
    "ceres_1900_2100.bsp",
    "vesta_1900_2100.bsp",
];

const GOLDEN_CSV: &str = "tests/golden/scenarios/01_leo_coast/initial_bodies.csv";

/// Repository root (`crates/ephem/../..`).
fn repo_root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn data_path(file: &str) -> PathBuf {
    repo_root().join("data").join(file)
}

/// True when `path` exists; prints a skip note otherwise.
fn require(path: &Path) -> bool {
    if path.exists() {
        true
    } else {
        eprintln!("skipping: {} is not present", path.display());
        false
    }
}

#[derive(Debug)]
struct GoldenRow {
    name: String,
    naif: i32,
    pos: [f64; 3],
    vel: [f64; 3],
}

fn column(header: &[&str], name: &str) -> usize {
    header
        .iter()
        .position(|column| *column == name)
        .unwrap_or_else(|| panic!("golden CSV: missing column {name:?}"))
}

fn field<'a>(fields: &[&'a str], index: usize, what: &str) -> &'a str {
    fields
        .get(index)
        .copied()
        .unwrap_or_else(|| panic!("golden CSV: missing {what} field"))
}

fn field_f64(fields: &[&str], index: usize, what: &str) -> f64 {
    let raw = field(fields, index, what);
    raw.parse::<f64>()
        .unwrap_or_else(|err| panic!("golden CSV: invalid {what} value {raw:?}: {err}"))
}

fn golden_rows() -> Vec<GoldenRow> {
    let path = repo_root().join(GOLDEN_CSV);
    let text = fs::read_to_string(&path)
        .unwrap_or_else(|err| panic!("cannot read {}: {err}", path.display()));
    let mut lines = text.lines();
    let header = lines
        .next()
        .unwrap_or_else(|| panic!("{} is empty", path.display()));
    let header: Vec<&str> = header.split(',').collect();
    let idx_name = column(&header, "name");
    let idx_naif = column(&header, "naif");
    let idx_pos = [
        column(&header, "posx"),
        column(&header, "posy"),
        column(&header, "posz"),
    ];
    let idx_vel = [
        column(&header, "velx"),
        column(&header, "vely"),
        column(&header, "velz"),
    ];

    let mut rows = Vec::new();
    for line in lines {
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        let fields: Vec<&str> = line.split(',').collect();
        let naif: i32 = field(&fields, idx_naif, "naif")
            .parse()
            .unwrap_or_else(|err| panic!("golden CSV: invalid naif: {err}"));
        rows.push(GoldenRow {
            name: field(&fields, idx_name, "name").to_string(),
            naif,
            pos: [
                field_f64(&fields, idx_pos[0], "posx"),
                field_f64(&fields, idx_pos[1], "posy"),
                field_f64(&fields, idx_pos[2], "posz"),
            ],
            vel: [
                field_f64(&fields, idx_vel[0], "velx"),
                field_f64(&fields, idx_vel[1], "vely"),
                field_f64(&fields, idx_vel[2], "velz"),
            ],
        });
    }
    rows
}

fn golden_row(name: &str) -> GoldenRow {
    golden_rows()
        .into_iter()
        .find(|row| row.name == name)
        .unwrap_or_else(|| panic!("golden CSV: no row named {name:?}"))
}

fn max_abs_diff(a: [f64; 3], b: [f64; 3]) -> f64 {
    (0..3)
        .map(|axis| (a[axis] - b[axis]).abs())
        .fold(0.0_f64, f64::max)
}

fn assert_matches_golden(label: &str, got_pos: [f64; 3], got_vel: [f64; 3], row: &GoldenRow) {
    let dpos = max_abs_diff(got_pos, row.pos);
    let dvel = max_abs_diff(got_vel, row.vel);
    if dpos >= 1e-3 || dvel >= 1e-6 {
        panic!(
            "{label}: mismatch against golden row {:?} (naif {}): \
             got pos={:?} vel={:?}, golden pos={:?} vel={:?}, \
             |dpos|={dpos:e} m, |dvel|={dvel:e} m/s",
            row.name, row.naif, got_pos, got_vel, row.pos, row.vel
        );
    }
    println!(
        "{label} (naif {}): |dpos|={dpos:.3e} m |dvel|={dvel:.3e} m/s",
        row.naif
    );
}

#[test]
fn de440s_earth_matches_golden_at_j2000() {
    let kernel = data_path("de440s.bsp");
    if !require(&kernel) {
        return;
    }

    let eph = Ephemeris::load(&[kernel]).expect("load de440s.bsp");
    assert!(!eph.segments().is_empty(), "de440s produced no segments");
    assert_eq!(eph.pc_segments().len(), eph.segments().len());

    // NAIF maps are sorted and contiguous.
    let maps = eph.naif_maps();
    assert!(!maps.is_empty());
    assert!(maps.windows(2).all(|pair| pair[0].naif < pair[1].naif));
    for map in maps {
        assert!(map.seg_count >= 1, "empty naif map for {}", map.naif);
        let first = map.first_seg as usize;
        let end = first + map.seg_count as usize;
        assert!(end <= eph.segments().len());
        assert!(
            eph.segments()[first..end]
                .iter()
                .all(|seg| seg.naif == map.naif),
            "naif map {} is not contiguous",
            map.naif
        );
    }

    // Every ephem segment must produce a non-null base pointer.
    assert!(eph.pc_segments().iter().all(|seg| !seg.base.is_null()));

    let coverage = eph.coverage(399).expect("Earth (399) coverage");
    assert!(
        coverage.0 <= 0.0 && 0.0 <= coverage.1,
        "Earth coverage {coverage:?} must contain J2000"
    );

    let (pos, vel) = eph.state_m(399, 0.0).expect("Earth (399) state at J2000");
    let earth = golden_row("Earth");
    println!(
        "Earth at tdb=0: pos = [{:.9}, {:.9}, {:.9}] m",
        pos[0], pos[1], pos[2]
    );
    println!(
        "Earth at tdb=0: vel = [{:.9}, {:.9}, {:.9}] m/s",
        vel[0], vel[1], vel[2]
    );
    println!(
        "golden Earth  : pos = [{:.9}, {:.9}, {:.9}] m",
        earth.pos[0], earth.pos[1], earth.pos[2]
    );
    println!(
        "golden Earth  : vel = [{:.9}, {:.9}, {:.9}] m/s",
        earth.vel[0], earth.vel[1], earth.vel[2]
    );
    assert_matches_golden("Earth", pos, vel, &earth);
}

#[test]
fn ceres_big_endian_kernel_evaluates() {
    let de440s = data_path("de440s.bsp");
    let ceres = data_path("ceres_1900_2100.bsp");
    if !require(&de440s) || !require(&ceres) {
        return;
    }

    let eph = Ephemeris::load(&[de440s, ceres]).expect("load de440s + ceres");
    assert!(
        eph.segments().iter().any(|seg| !seg.le),
        "the Ceres kernel should be big-endian (BIG-IEEE)"
    );

    // The Ceres kernel carries many era segments; the first one does not cover
    // J2000, so the evaluator has to find a later segment.
    let ceres_segments: Vec<_> = eph
        .segments()
        .iter()
        .filter(|seg| seg.naif == 2_000_001)
        .collect();
    assert!(
        ceres_segments.len() > 1,
        "expected multiple Ceres era segments"
    );
    assert!(!ceres_segments[0].le);
    assert!(
        !(ceres_segments[0].t0 <= 0.0 && 0.0 <= ceres_segments[0].t1),
        "the first Ceres segment unexpectedly covers J2000"
    );
    assert!(
        ceres_segments
            .iter()
            .any(|seg| seg.t0 <= 0.0 && 0.0 <= seg.t1),
        "no Ceres segment covers J2000"
    );

    let coverage = eph.coverage(2_000_001).expect("Ceres coverage");
    assert!(
        coverage.0 < 0.0 && coverage.1 > 0.0,
        "Ceres coverage {coverage:?} should span J2000"
    );

    let (pos, vel) = eph
        .state_m(2_000_001, 0.0)
        .expect("Ceres state at J2000 with de440s loaded");
    assert!(pos.iter().all(|value| value.is_finite()));
    assert!(vel.iter().all(|value| value.is_finite()));
    let radius = (pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]).sqrt();
    println!(
        "Ceres at tdb=0: pos = [{:.6}, {:.6}, {:.6}] m (|r| = {radius:.6e} m)",
        pos[0], pos[1], pos[2]
    );
    assert!(
        radius > 1e11 && radius < 1e12,
        "Ceres heliocentric distance {radius:e} m is outside [1e11, 1e12]"
    );

    let ceres_row = golden_row("Ceres");
    assert_matches_golden("Ceres", pos, vel, &ceres_row);
}

#[test]
fn all_configured_kernels_reproduce_golden_baseline() {
    let kernels: Vec<PathBuf> = CONFIGURED_KERNELS
        .iter()
        .map(|file| data_path(file))
        .collect();
    let missing: Vec<&PathBuf> = kernels.iter().filter(|path| !path.exists()).collect();
    if !missing.is_empty() {
        eprintln!(
            "skipping: {} configured kernel(s) are not present (first: {})",
            missing.len(),
            missing[0].display()
        );
        return;
    }

    let eph = Ephemeris::load(&kernels).expect("load all configured kernels");
    let rows = golden_rows();
    let expected = rows.iter().filter(|row| row.naif != 0).count();
    assert!(expected > 0, "golden CSV has no ephemeris bodies");

    let mut checked = 0;
    for row in &rows {
        if row.naif == 0 {
            continue; // the ship is not an ephemeris body
        }
        let coverage = eph
            .coverage(row.naif)
            .unwrap_or_else(|| panic!("no coverage for {} (naif {})", row.name, row.naif));
        assert!(
            coverage.0 <= 0.0 && 0.0 <= coverage.1,
            "{} (naif {}) coverage {coverage:?} does not contain J2000",
            row.name,
            row.naif
        );
        let (pos, vel) = eph
            .state_m(row.naif, 0.0)
            .unwrap_or_else(|| panic!("no state for {} (naif {})", row.name, row.naif));
        assert!(
            pos.iter().all(|value| value.is_finite()) && vel.iter().all(|value| value.is_finite()),
            "{} produced non-finite state",
            row.name
        );
        assert_matches_golden(&row.name, pos, vel, row);
        checked += 1;
    }

    println!(
        "verified {checked}/{expected} ephemeris bodies against the golden baseline \
         ({} kernels, {} segments)",
        CONFIGURED_KERNELS.len(),
        eph.segments().len()
    );
    assert_eq!(checked, expected);
}

#[test]
fn missing_kernel_is_an_error_naming_the_path() {
    let missing = data_path("__definitely_missing_kernel__.bsp");
    let error = Ephemeris::load(&[missing]).expect_err("loading a missing kernel must fail");
    let message = error.to_string();
    assert!(
        message.contains("__definitely_missing_kernel__.bsp"),
        "error must name the path, got: {message}"
    );
    assert!(matches!(error, EphemError::Io { .. }));
}

#[test]
fn non_daf_file_is_rejected() {
    let path = repo_root().join("config/solar_system.json");
    if !require(&path) {
        return;
    }
    let error = Ephemeris::load(&[path]).expect_err("loading a JSON file as a kernel must fail");
    assert!(matches!(
        error,
        EphemError::NotDaf { .. } | EphemError::UnsupportedSummaryShape { .. }
    ));
    assert!(
        error.to_string().contains("solar_system.json"),
        "error must name the path, got: {error}"
    );
}
