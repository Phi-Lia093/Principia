//! UI model tests (no window/GL required) plus a headless egui draw smoke test.

use std::path::PathBuf;
use std::time::{SystemTime, UNIX_EPOCH};

use principia_data::save::{
    delete_world, write_world, CameraSave, History, KernelRef, SaveManifest, SaveState, Savepoint,
    ShipSave, SAVE_FORMAT_VERSION,
};
use principia_data::{I18n, Settings};

use crate::model::{Command, RebindSlot, ScenarioInfo, Screen, UiModel, WorldInfo};
use crate::UI_KEYS;

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn load_i18n() -> Option<I18n> {
    let dir = repo_root().join("lang");
    if !dir.join("en-US.ftl").exists() {
        eprintln!("skip: lang/en-US.ftl not present");
        return None;
    }
    Some(I18n::load(&dir, "en-US").expect("load i18n"))
}

fn temp_dir(tag: &str) -> PathBuf {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    let p = std::env::temp_dir().join(format!("principia_ui_{tag}_{}_{nanos}", std::process::id()));
    std::fs::create_dir_all(&p).unwrap();
    p
}

fn sample_world(path: &std::path::Path, name: &str) {
    let manifest = SaveManifest {
        format_version: SAVE_FORMAT_VERSION,
        world_id: "w".into(),
        name: name.into(),
        created_unix: 0,
        app_version: "ui-test".into(),
        scenario: "config/v2/scenario.json".into(),
        kernels: vec![KernelRef {
            path: "data/de440s.bsp".into(),
            bytes: 0,
        }],
        savepoints: vec![],
    };
    let state = SaveState {
        format_version: SAVE_FORMAT_VERSION,
        sim_time: 123.0,
        ship: ShipSave {
            pos: [1.0, 2.0, 3.0],
            vel: [0.0; 3],
            skin_temp: 293.15,
            dv_used: 0.0,
        },
        plan: vec![],
        camera: CameraSave::default(),
        frame: "HCI".into(),
        history_seconds: 1.0,
        fire_predict_seconds: 1.0,
    };
    let mut history = History::default();
    history.push(0.0, [1.0, 2.0, 3.0]);
    write_world(
        path,
        &manifest,
        &[Savepoint {
            slot: "latest".into(),
            state,
            history,
        }],
    )
    .unwrap();
}

fn sample_model() -> UiModel {
    UiModel::new(
        Settings::default(),
        vec!["en-US".into(), "ru-RU".into()],
        temp_dir("saves"),
    )
}

#[test]
fn all_ui_keys_exist() {
    let Some(i18n) = load_i18n() else { return };
    for key in UI_KEYS {
        assert_ne!(i18n.text(key), *key, "missing Fluent key {key}");
    }
    assert!(i18n.text("title_main").contains("Principia"));
}

#[test]
fn navigation_roundtrips() {
    let mut m = sample_model();
    assert_eq!(m.screen, Screen::Title);
    m.open_new_world();
    assert_eq!(m.screen, Screen::NewWorld);
    m.open_settings();
    let persisted = Settings::default();
    m.settings.language = "ru-RU".into();
    m.go_back(&persisted);
    assert_eq!(m.screen, Screen::Title);
    assert_eq!(
        m.settings.language, "en-US",
        "back discards the settings draft"
    );

    m.set_scenario(ScenarioInfo {
        name: "Solar System".into(),
        bodies: 33,
        kernels: 10,
    });
    m.open_new_world();
    m.set_in_game(WorldInfo {
        name: "Test".into(),
        sim_time: 0.0,
        bodies: 34,
        ship_body: 33,
    });
    assert_eq!(m.screen, Screen::InGame);
    m.go_back(&persisted);
    assert_eq!(m.screen, Screen::Title);
}

#[test]
fn world_list_and_savepoints() {
    let dir = temp_dir("worlds");
    let a = dir.join("a.pwz");
    let b = dir.join("b.pwz");
    sample_world(&a, "Alpha");
    sample_world(&b, "Beta");
    let mut m = UiModel::new(Settings::default(), vec!["en-US".into()], dir.clone());
    m.open_load_world();
    assert_eq!(m.screen, Screen::LoadWorld);
    assert_eq!(m.worlds.len(), 2);
    assert_eq!(m.worlds[0].name, "Alpha");
    m.select_world(0);
    m.open_saves();
    assert_eq!(m.screen, Screen::Saves);
    assert_eq!(m.selected_savepoint, Some(0));
    assert_eq!(m.selected_savepoint_name(), Some("latest"));
    m.go_back(&Settings::default());
    assert_eq!(m.screen, Screen::LoadWorld);
    delete_world(&a).unwrap();
    m.remove_world(&a);
    assert_eq!(m.worlds.len(), 1);
    assert_eq!(m.worlds[0].name, "Beta");
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn rebinding_updates_settings() {
    let mut m = sample_model();
    m.begin_rebind("warp_up", RebindSlot::Primary);
    assert!(m.apply_rebind_key("P"));
    assert_eq!(m.settings.hotkeys["warp_up"].primary, "P");
    assert!(m.rebinding.is_none());
    m.begin_rebind("warp_up", RebindSlot::Secondary);
    assert!(m.apply_rebind_key("Home"));
    assert_eq!(
        m.settings.hotkeys["warp_up"].secondary.as_deref(),
        Some("Home")
    );
    assert!(!m.apply_rebind_key("X"), "no pending target");
}

#[test]
fn language_switch() {
    let mut m = sample_model();
    m.set_language("ru-RU".into());
    assert_eq!(m.settings.language, "ru-RU");
    if let Some(i18n) = load_i18n() {
        assert!(!i18n.text("m3_new_world").is_empty());
    }
}

#[test]
fn headless_draw_all_screens() {
    let Some(i18n) = load_i18n() else { return };
    let mut m = sample_model();
    m.set_scenario(ScenarioInfo {
        name: "Solar System".into(),
        bodies: 33,
        kernels: 10,
    });
    m.worlds = vec![crate::WorldEntry {
        path: PathBuf::from("x.pwz"),
        name: "Test".into(),
        savepoints: vec!["latest".into()],
    }];
    m.selected_world = Some(0);
    m.selected_savepoint = Some(0);
    m.set_in_game(WorldInfo {
        name: "Test".into(),
        sim_time: 3600.0,
        bodies: 34,
        ship_body: 33,
    });
    let screens = [
        Screen::Title,
        Screen::NewWorld,
        Screen::LoadWorld,
        Screen::Saves,
        Screen::Settings,
        Screen::InGame,
    ];
    let ctx = egui::Context::default();
    for screen in screens {
        m.screen = screen;
        let mut cmds: Vec<Command> = Vec::new();
        let _ = ctx.run(Default::default(), |ctx| {
            cmds = crate::draw(ctx, &mut m, &i18n);
        });
    }
}
