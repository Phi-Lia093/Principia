//! M2 baseline: world load time (v2 data + 10 SPK kernels), one-day step,
//! save write/read time and archive size.  Release-only (the C kernel is -O0 in
//! a debug build); data-dependent tests skip when the kernels are absent.

use std::path::Path;
use std::time::{Instant, SystemTime, UNIX_EPOCH};

use principia_data::save::{
    read_history, write_world, CameraSave, History, KernelRef, SaveManifest, SaveState, Savepoint,
    ShipSave, SAVE_FORMAT_VERSION,
};

#[test]
fn m2_baseline() {
    if cfg!(debug_assertions) {
        eprintln!("skip: M2 baseline is release-only");
        return;
    }
    let root = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..");
    if !root.join("data/de440s.bsp").is_file() || !root.join("config/v2/scenario.json").is_file() {
        eprintln!("skip: data/config not present");
        return;
    }

    let start = Instant::now();
    let loaded = principia_sim::load(&root, Path::new("config/v2/scenario.json")).expect("load");
    let load_time = start.elapsed();
    let bodies = loaded.bodies.bodies.len();
    let kernels = loaded.scenario.kernels.len();
    let segments = loaded.ephem.segments().len();

    let start = Instant::now();
    let sim = loaded.into_default_simulation().expect("build");
    let build_time = start.elapsed();

    let start = Instant::now();
    sim.step(86400.0).expect("step 1 day");
    let step_time = start.elapsed();
    let st = sim.state();

    // Save/read a representative archive (10k history points).
    let path = std::env::temp_dir().join(format!(
        "principia_m2_baseline_{}_{}.pwz",
        std::process::id(),
        SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let mut history = History::default();
    for i in 0..10_000u32 {
        history.push(
            i as f64 * 10.0,
            [st.pos[0] + i as f64, st.pos[1], st.pos[2]],
        );
    }
    let state = SaveState {
        format_version: SAVE_FORMAT_VERSION,
        sim_time: st.t,
        ship: ShipSave {
            pos: st.pos,
            vel: st.vel,
            skin_temp: st.skin_temp,
            dv_used: st.dv_used,
        },
        plan: vec![],
        camera: CameraSave::default(),
        frame: "HCI".into(),
        history_seconds: 86400.0,
        fire_predict_seconds: 86400.0,
    };
    let manifest = SaveManifest {
        format_version: SAVE_FORMAT_VERSION,
        world_id: "baseline".into(),
        name: "Baseline".into(),
        created_unix: 0,
        app_version: "m2".into(),
        scenario: "config/v2/scenario.json".into(),
        kernels: vec![KernelRef {
            path: "data/de440s.bsp".into(),
            bytes: 0,
        }],
        savepoints: vec![],
    };
    let start = Instant::now();
    write_world(
        &path,
        &manifest,
        &[Savepoint {
            slot: "latest".into(),
            state,
            history: history.clone(),
        }],
    )
    .expect("save");
    let save_time = start.elapsed();
    let size = std::fs::metadata(&path).unwrap().len();
    let start = Instant::now();
    let got = read_history(&path, "latest").expect("read");
    let read_time = start.elapsed();
    assert_eq!(got.points.len(), 10_000);
    let _ = std::fs::remove_file(&path);

    println!(
        "M2 baseline: load {:.3}s ({} bodies, {} kernels, {} segments), build {:.3}s, 1-day step {:.3}s",
        load_time.as_secs_f64(),
        bodies,
        kernels,
        segments,
        build_time.as_secs_f64(),
        step_time.as_secs_f64()
    );
    println!(
        "M2 save baseline: 10k history points -> {} bytes, write {:.3}s, read {:.3}s",
        size,
        save_time.as_secs_f64(),
        read_time.as_secs_f64()
    );
    // Generous guards (this machine is a throttled laptop-class CPU).
    assert!(load_time.as_secs_f64() < 10.0, "world load too slow");
    assert!(step_time.as_secs_f64() < 2.0, "1-day step too slow");
}
