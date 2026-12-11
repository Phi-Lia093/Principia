//! Golden save round-trip (M2): the v2 plain-ZIP save format must reproduce the
//! v1 semantic state (`tests/golden/saves/world_a.state.json`) and the decoded
//! plain-text history (`world_a.history.csv`) exactly.

use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use principia_data::save::{
    list_worlds, read_history, read_manifest, read_state, write_world, CameraSave, History,
    KernelRef, SaveManifest, SaveState, Savepoint, ShipSave, SAVE_FORMAT_VERSION,
};
use serde::Deserialize;

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

#[derive(Debug, Deserialize)]
struct GoldenState {
    sim_time: f64,
    ship: GoldenShip,
    #[allow(dead_code)]
    plan_nodes: usize,
}

#[derive(Debug, Deserialize)]
struct GoldenShip {
    pos: [f64; 3],
    vel: [f64; 3],
    dv_used: f64,
    skin_temp: f64,
}

fn parse_history(path: &Path) -> History {
    let text = std::fs::read_to_string(path).expect("read history csv");
    let mut h = History::default();
    for (i, line) in text.lines().enumerate() {
        if i == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        assert!(f.len() >= 4);
        h.push(
            f[0].parse().unwrap(),
            [
                f[1].parse().unwrap(),
                f[2].parse().unwrap(),
                f[3].parse().unwrap(),
            ],
        );
    }
    h
}

fn temp_path(tag: &str) -> PathBuf {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    std::env::temp_dir().join(format!(
        "principia_v2_savegolden_{tag}_{}_{}.pwz",
        std::process::id(),
        nanos
    ))
}

#[test]
fn golden_save_state_roundtrips_exactly() {
    let root = repo_root();
    let state_path = root.join("tests/golden/saves/world_a.state.json");
    let hist_path = root.join("tests/golden/saves/world_a.history.csv");
    if !state_path.exists() || !hist_path.exists() {
        eprintln!("skip: golden save fixtures missing");
        return;
    }
    let golden: GoldenState =
        serde_json::from_str(&std::fs::read_to_string(&state_path).expect("read golden state"))
            .expect("parse golden state");
    let history = parse_history(&hist_path);

    let state = SaveState {
        format_version: SAVE_FORMAT_VERSION,
        sim_time: golden.sim_time,
        ship: ShipSave {
            pos: golden.ship.pos,
            vel: golden.ship.vel,
            skin_temp: golden.ship.skin_temp,
            dv_used: golden.ship.dv_used,
        },
        plan: vec![],
        camera: CameraSave::default(),
        frame: "HCI".into(),
        history_seconds: 86400.0,
        fire_predict_seconds: 86400.0,
    };
    let manifest = SaveManifest {
        format_version: SAVE_FORMAT_VERSION,
        world_id: "golden-leo".into(),
        name: "Golden LEO".into(),
        created_unix: 1,
        app_version: "m2-test".into(),
        scenario: "config/v2/scenario.json".into(),
        kernels: vec![KernelRef {
            path: "data/de440s.bsp".into(),
            bytes: 0,
        }],
        savepoints: vec![],
    };
    let path = temp_path("golden");
    write_world(
        &path,
        &manifest,
        &[Savepoint {
            slot: "latest".into(),
            state: state.clone(),
            history: history.clone(),
        }],
    )
    .expect("write");
    let m = read_manifest(&path).expect("manifest");
    assert_eq!(m.name, "Golden LEO");
    let got = read_state(&path, "latest").expect("state");
    assert_eq!(got.sim_time, state.sim_time);
    assert_eq!(got.ship.pos, state.ship.pos);
    assert_eq!(got.ship.vel, state.ship.vel);
    assert_eq!(got.ship.skin_temp, golden.ship.skin_temp);
    assert_eq!(got.ship.dv_used, golden.ship.dv_used);
    let got_hist = read_history(&path, "latest").expect("history");
    assert_eq!(
        got_hist.points.len(),
        history.points.len(),
        "history point count"
    );
    for (i, (a, b)) in got_hist
        .points
        .iter()
        .zip(history.points.iter())
        .enumerate()
    {
        if a != b {
            panic!("history point {i} differs: got {a:?}, want {b:?}");
        }
    }

    let saves_dir = path.parent().unwrap();
    let worlds = list_worlds(saves_dir).expect("list worlds");
    assert!(worlds.iter().any(|p| p == &path));
    println!(
        "golden save: {} history points, archive {} bytes",
        history.points.len(),
        std::fs::metadata(&path).unwrap().len()
    );
    let _ = std::fs::remove_file(&path);
}

#[test]
fn large_history_roundtrips() {
    let path = temp_path("large");
    let mut history = History::default();
    for i in 0..100_000u32 {
        history.push(
            i as f64 * 0.5,
            [
                1.0e11 + i as f64 * 1.25,
                -2.0e11 - i as f64 * 0.75,
                3.0e10 + (i as f64).sin(),
            ],
        );
    }
    let state = SaveState {
        format_version: SAVE_FORMAT_VERSION,
        sim_time: 12_345.6,
        ship: ShipSave {
            pos: [1.0, 2.0, 3.0],
            vel: [4.0, 5.0, 6.0],
            skin_temp: 300.0,
            dv_used: 42.0,
        },
        plan: vec![],
        camera: CameraSave::default(),
        frame: "HCI".into(),
        history_seconds: 1.0,
        fire_predict_seconds: 1.0,
    };
    let manifest = SaveManifest {
        format_version: SAVE_FORMAT_VERSION,
        world_id: "large".into(),
        name: "Large".into(),
        created_unix: 0,
        app_version: "t".into(),
        scenario: "s".into(),
        kernels: vec![],
        savepoints: vec![],
    };
    write_world(
        &path,
        &manifest,
        &[Savepoint {
            slot: "latest".into(),
            state,
            history: history.clone(),
        }],
    )
    .expect("write");
    let got = read_history(&path, "latest").expect("read");
    assert_eq!(got.points.len(), 100_000);
    assert_eq!(got.points[99_999], history.points[99_999]);
    let size = std::fs::metadata(&path).unwrap().len();
    println!("large save: 100k history points -> {size} bytes");
    let _ = std::fs::remove_file(&path);
}
