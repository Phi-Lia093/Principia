//! M4 reference-frame golden check against `tests/golden/frames/frames.csv`.
//!
//! The golden file records HCI/ECI/ECEF/MCI/MEO/SEL1..5 transforms for a live
//! world point and two ship trail samples.  Inertial/body-centred frames are
//! checked for every query; rotating/non-inertial trail samples use the legacy
//! "live basis + sample centre" convention, so this test checks the live row
//! for every frame and the inertial trails.  (See docs/13 D023.)

mod support;

use principia_sim::frames::{self, frame_kind};

#[derive(Debug)]
struct InputRow {
    name: String,
    pos: [f64; 3],
}

fn parse_inputs(path: &std::path::Path) -> Vec<InputRow> {
    let text = std::fs::read_to_string(path).unwrap();
    let mut out = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if i == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        out.push(InputRow {
            name: f[0].to_string(),
            pos: [
                f[2].parse().unwrap(),
                f[3].parse().unwrap(),
                f[4].parse().unwrap(),
            ],
        });
    }
    out
}

#[derive(Debug)]
struct GoldenFrame {
    frame: String,
    query: String,
    pos: [f64; 3],
}

fn parse_frames(path: &std::path::Path) -> Vec<GoldenFrame> {
    let text = std::fs::read_to_string(path).unwrap();
    let mut out = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if i == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        out.push(GoldenFrame {
            frame: f[0].to_string(),
            query: f[4].to_string(),
            pos: [
                f[5].parse().unwrap(),
                f[6].parse().unwrap(),
                f[7].parse().unwrap(),
            ],
        });
    }
    out
}

fn dist(a: [f64; 3], b: [f64; 3]) -> f64 {
    ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
}

#[test]
fn golden_frames_match() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("scenario");
    let inputs = parse_inputs(&root.join("tests/golden/frames/inputs.csv"));
    let rows = parse_frames(&root.join("tests/golden/frames/frames.csv"));
    let input = |name: &str| inputs.iter().find(|r| r.name == name).expect("input");
    let ship_t0 = input("ship_t0");
    let ship_t1 = input("ship_t1");
    let fixed = input("fixed_world_point");

    // Names in frames.csv are descriptive ("ECI - ..."); map by prefix.
    let kind_name = |frame: &str| -> Option<&'static str> {
        let first = frame.split_whitespace().next()?;
        match first {
            "HCI" => Some("HCI"),
            "ECI" => Some("ECI"),
            "ECEF" => Some("ECEF"),
            "MCI" => Some("MCI"),
            "MEO" => Some("MEO"),
            "SEL1" => Some("SEL1"),
            "SEL2" => Some("SEL2"),
            "SEL3" => Some("SEL3"),
            "SEL4" => Some("SEL4"),
            "SEL5" => Some("SEL5"),
            _ => None,
        }
    };
    let mut checked = 0usize;
    let mut worst = 0.0f64;
    for row in &rows {
        let Some(name) = kind_name(&row.frame) else {
            continue;
        };
        if frame_kind(name).is_none() {
            continue;
        }
        let (world, t) = match row.query.as_str() {
            "live" => (fixed.pos, 3600.0),
            "trail0" => (ship_t0.pos, 0.0),
            "trail1" => (ship_t1.pos, 3600.0),
            _ => continue,
        };
        // Rotating/non-inertial frames only make sense for the live row in
        // this integration test (legacy trail basis quirks, see module docs).
        if row.query != "live" && !matches!(name, "HCI" | "ECI" | "MCI") {
            continue;
        }
        let got = frames::transform(&s.simulation, name, world, t);
        let err = dist(got, row.pos);
        worst = worst.max(err);
        if err > 1.0 {
            eprintln!(
                "FRAME {} {}: got {:?} want {:?} err {:.3}",
                name, row.query, got, row.pos, err
            );
        }
        checked += 1;
    }
    println!("frames: checked {checked} rows, worst {worst:.3e} m");
    assert!(checked >= 16, "checked only {checked} rows");
    assert!(worst < 10.0, "frame error {worst} m");
}
