//! Development automation (`cargo xtask ...`).
//!
//! M2 commands:
//! - `gen-config [legacy_dir] [out_dir]`  convert the v1 JSON configs/static
//!   settings into the v2 schema under `config/v2/`.
//! - `i18n-import [lang_dir]`  convert `*.lang` into Fluent `*.ftl`.
//! - `validate [--data-dir DIR] [--scenario PATH]`  parse/validate the v2 data
//!   (config, body catalog, kernels coverage, settings, language keys).
//!
//! M6 adds `package`.

use std::collections::BTreeMap;
use std::error::Error;
use std::path::{Path, PathBuf};

use principia_data::config::{
    default_hotkeys, Atmosphere, Bodies, Body, BodyType, CameraSettings, GravityModel,
    IntegratorConfig, Scenario, Settings, ShipDef, State, TrailSettings, UiSettings, ViewConfig,
    WindowSettings, DATA_FORMAT_VERSION,
};
use principia_data::i18n::{parse_ftl_keys, FALLBACK_LANGUAGE};
use serde_json::Value;

type AnyResult<T> = Result<T, Box<dyn Error>>;

fn main() {
    if let Err(e) = run() {
        eprintln!("xtask: error: {e}");
        std::process::exit(1);
    }
}

fn run() -> AnyResult<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("gen-config") => {
            let legacy = args
                .get(1)
                .map(PathBuf::from)
                .unwrap_or_else(|| PathBuf::from("config"));
            let out = args
                .get(2)
                .map(PathBuf::from)
                .unwrap_or_else(|| PathBuf::from("config/v2"));
            gen_config(&legacy, &out)
        }
        Some("i18n-import") => {
            let dir = args
                .get(1)
                .map(PathBuf::from)
                .unwrap_or_else(|| PathBuf::from("lang"));
            i18n_import(&dir)
        }
        Some("validate") => {
            let mut data_dir = PathBuf::from(".");
            let mut scenario = PathBuf::from("config/v2/scenario.json");
            let mut i = 1;
            while i < args.len() {
                match args[i].as_str() {
                    "--data-dir" => {
                        data_dir =
                            PathBuf::from(args.get(i + 1).ok_or("--data-dir needs a value")?);
                        i += 2;
                    }
                    "--scenario" => {
                        scenario =
                            PathBuf::from(args.get(i + 1).ok_or("--scenario needs a value")?);
                        i += 2;
                    }
                    other => return Err(format!("unknown argument {other}").into()),
                }
            }
            validate(&data_dir, &scenario)
        }
        _ => {
            println!("principia xtask (M2)");
            println!("  gen-config [legacy_dir] [out_dir]");
            println!("  i18n-import [lang_dir]");
            println!("  validate [--data-dir DIR] [--scenario PATH]");
            Ok(())
        }
    }
}

/* ------------------------------------------------------------------ */
/* gen-config                                                          */
/* ------------------------------------------------------------------ */

fn read_json(path: &Path) -> AnyResult<Value> {
    let text =
        std::fs::read_to_string(path).map_err(|e| format!("read {}: {e}", path.display()))?;
    Ok(serde_json::from_str(&text).map_err(|e| format!("parse {}: {e}", path.display()))?)
}

fn obj<'a>(v: &'a Value, key: &str) -> Option<&'a Value> {
    v.get(key)
}
fn num(v: Option<&Value>, default: f64) -> f64 {
    v.and_then(Value::as_f64).unwrap_or(default)
}
fn i32_of(v: Option<&Value>, default: i32) -> i32 {
    v.and_then(Value::as_i64)
        .map(|x| x as i32)
        .unwrap_or(default)
}
fn str_of<'a>(v: Option<&'a Value>, default: &'a str) -> &'a str {
    v.and_then(Value::as_str).unwrap_or(default)
}
fn arr3(v: Option<&Value>, default: [f64; 3]) -> [f64; 3] {
    let Some(Value::Array(a)) = v else {
        return default;
    };
    if a.len() < 3 {
        return default;
    }
    [
        a[0].as_f64().unwrap_or(default[0]),
        a[1].as_f64().unwrap_or(default[1]),
        a[2].as_f64().unwrap_or(default[2]),
    ]
}
fn arr_f64(v: Option<&Value>) -> Vec<f64> {
    match v {
        Some(Value::Array(a)) => a.iter().filter_map(Value::as_f64).collect(),
        _ => Vec::new(),
    }
}

fn write_json<T: serde::Serialize>(path: &Path, v: &T) -> AnyResult<()> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent).map_err(|e| format!("mkdir {}: {e}", parent.display()))?;
    }
    let text = serde_json::to_string_pretty(v)?;
    std::fs::write(path, text + "\n").map_err(|e| format!("write {}: {e}", path.display()))?;
    Ok(())
}

fn parse_legacy_bodies(path: &Path) -> AnyResult<Vec<Body>> {
    let root = read_json(path)?;
    let arr = root
        .get("bodies")
        .and_then(Value::as_array)
        .ok_or_else(|| format!("{}: missing bodies array", path.display()))?;
    let mut out = Vec::with_capacity(arr.len());
    for (idx, bj) in arr.iter().enumerate() {
        let name = str_of(obj(bj, "name"), "").to_string();
        if name.is_empty() {
            return Err(format!("{}: body {} has no name", path.display(), idx).into());
        }
        let kind = match str_of(obj(bj, "type"), "planet") {
            "star" => BodyType::Star,
            _ => BodyType::Planet,
        };
        let parent = obj(bj, "parent")
            .and_then(Value::as_str)
            .filter(|s| !s.is_empty())
            .map(str::to_string);
        let nmax = i32_of(obj(bj, "n_harm"), 0);
        let harmonics = arr_f64(obj(bj, "harmonics"));
        let gravity = if nmax >= 2 && !harmonics.is_empty() {
            Some(GravityModel {
                nmax,
                ref_radius: num(obj(bj, "ref_radius"), 0.0),
                pole_ra_deg: num(obj(bj, "pole_ra_deg"), 0.0),
                pole_dec_deg: num(obj(bj, "pole_dec_deg"), 0.0),
                ref_angle_deg: num(obj(bj, "ref_angle_deg"), 0.0),
                spin_deg_per_day: num(obj(bj, "spin_deg_per_day"), 0.0),
                ref_epoch_jd: num(obj(bj, "ref_epoch_jd"), 2451545.0),
                harmonics,
            })
        } else {
            None
        };
        let state = Some(State {
            pos: arr3(obj(bj, "pos"), [0.0; 3]),
            vel: arr3(obj(bj, "vel"), [0.0; 3]),
        });
        out.push(Body {
            name,
            kind,
            parent,
            naif_id: i32_of(obj(bj, "naif_id"), -1),
            mass: num(obj(bj, "mass"), 0.0),
            radius: num(obj(bj, "radius"), 1.0),
            gm: num(obj(bj, "gm"), 0.0),
            color: arr3(obj(bj, "color"), [0.7, 0.7, 0.7]),
            atmosphere: Atmosphere {
                surface_density: num(obj(bj, "atmo_density"), 0.0),
                scale_height: num(obj(bj, "atmo_scale_h"), 0.0),
            },
            gravity,
            state,
        });
    }
    Ok(out)
}

fn gen_config(legacy_dir: &Path, out_dir: &Path) -> AnyResult<()> {
    let scenario_legacy = read_json(&legacy_dir.join("solar_system.json"))?;
    let static_legacy = read_json(&legacy_dir.join("static.json"))?;

    /* scenario */
    let integ = obj(&scenario_legacy, "integrator");
    let integrator = IntegratorConfig {
        rtol: num(obj(integ.unwrap_or(&Value::Null), "rtol"), 1e-10),
        atol_pos: num(obj(integ.unwrap_or(&Value::Null), "atol_pos"), 1.0),
        atol_vel: num(obj(integ.unwrap_or(&Value::Null), "atol_vel"), 1e-3),
        h_initial: num(obj(integ.unwrap_or(&Value::Null), "h_initial"), 60.0),
        h_max: num(obj(integ.unwrap_or(&Value::Null), "h_max"), 0.0),
        max_steps: i32_of(obj(integ.unwrap_or(&Value::Null), "max_steps"), 2_000_000),
        h_max_local: false,
        h_max_local_live: integ
            .and_then(|v| v.get("h_max_local_live"))
            .and_then(Value::as_bool)
            .unwrap_or(true),
    };
    let view_legacy = obj(&scenario_legacy, "view");
    let view = ViewConfig {
        prediction_horizon_s: num(
            view_legacy.and_then(|v| v.get("horizon_seconds")),
            90.0 * 86400.0,
        ),
        prediction_cache_mult: num(
            view_legacy.and_then(|v| v.get("prediction_cache_mult")),
            4.0,
        ),
        warp_rates: arr_f64(view_legacy.and_then(|v| v.get("warp_rates"))),
        dv_increment: num(view_legacy.and_then(|v| v.get("dv_increment")), 1000.0),
        default_frame: str_of(view_legacy.and_then(|v| v.get("default_frame")), "HCI").to_string(),
        burn_warp_max: 10.0,
    };
    let ship_legacy = obj(&scenario_legacy, "ship");
    let ship = ShipDef {
        name: str_of(ship_legacy.and_then(|v| v.get("name")), "Ship").to_string(),
        mass: num(ship_legacy.and_then(|v| v.get("mass")), 5000.0),
        radius: num(ship_legacy.and_then(|v| v.get("radius")), 2.0),
        color: arr3(ship_legacy.and_then(|v| v.get("color")), [0.35, 0.85, 1.0]),
        thrust: num(ship_legacy.and_then(|v| v.get("thrust")), 0.0),
        isp: num(ship_legacy.and_then(|v| v.get("isp")), 0.0),
        fuel: num(ship_legacy.and_then(|v| v.get("fuel")), 0.0),
        rcs_thrust: num(ship_legacy.and_then(|v| v.get("rcs_thrust")), 0.0),
        torque: num(ship_legacy.and_then(|v| v.get("torque")), 0.0),
        drag_cd: num(ship_legacy.and_then(|v| v.get("drag_cd")), 0.0),
        max_skin_temp: num(ship_legacy.and_then(|v| v.get("max_skin_temp")), 0.0),
        pos: arr3(ship_legacy.and_then(|v| v.get("pos")), [0.0; 3]),
        vel: arr3(ship_legacy.and_then(|v| v.get("vel")), [0.0; 3]),
    };
    let kernels: Vec<String> = scenario_legacy
        .get("kernels")
        .and_then(Value::as_array)
        .map(|a| {
            a.iter()
                .filter_map(Value::as_str)
                .map(str::to_string)
                .collect()
        })
        .unwrap_or_default();
    let scenario = Scenario {
        format_version: DATA_FORMAT_VERSION,
        name: "Solar System".to_string(),
        g: num(obj(&scenario_legacy, "G"), 6.6743e-11),
        epoch_jd: num(obj(&scenario_legacy, "epoch_jd"), 2451545.0),
        kernels,
        bodies: "config/v2/bodies.json".to_string(),
        integrator,
        view,
        ship,
    };
    scenario.validate()?;

    /* bodies */
    let bodies = Bodies {
        format_version: DATA_FORMAT_VERSION,
        bodies: parse_legacy_bodies(&legacy_dir.join("bodies.json"))?,
    };
    bodies.validate()?;

    /* settings template */
    let win = obj(&static_legacy, "window");
    let cam = obj(&static_legacy, "camera");
    let tr = obj(&static_legacy, "trails");
    let ui = obj(&static_legacy, "ui");
    let hotkeys: BTreeMap<String, principia_data::HotkeyBinding> = default_hotkeys();
    let settings = Settings {
        format_version: DATA_FORMAT_VERSION,
        language: FALLBACK_LANGUAGE.to_string(),
        window: WindowSettings {
            title: str_of(win.and_then(|v| v.get("title")), "Principia").to_string(),
            width: i32_of(win.and_then(|v| v.get("width")), 1280) as u32,
            height: i32_of(win.and_then(|v| v.get("height")), 800) as u32,
        },
        camera: CameraSettings {
            fovy_deg: num(cam.and_then(|v| v.get("fovy_deg")), 45.0),
            yaw: num(cam.and_then(|v| v.get("yaw")), 0.6),
            pitch: num(cam.and_then(|v| v.get("pitch")), 0.95),
            dist_min: num(cam.and_then(|v| v.get("dist_min")), 500.0),
            dist_max: num(cam.and_then(|v| v.get("dist_max")), 1e16),
        },
        trails: TrailSettings {
            history_cap: i32_of(tr.and_then(|v| v.get("history_cap")), 16384),
            prediction_cap_total: i32_of(tr.and_then(|v| v.get("prediction_cap_total")), 458752),
            prediction_cap_min: i32_of(tr.and_then(|v| v.get("prediction_cap_min")), 8192),
        },
        ui: UiSettings {
            history_seconds: num(ui.and_then(|v| v.get("history_seconds")), 86400.0),
            fire_predict_seconds: num(ui.and_then(|v| v.get("fire_predict_seconds")), 86400.0),
            show_orbit_labels: ui
                .and_then(|v| v.get("show_orbit_labels"))
                .and_then(Value::as_bool)
                .unwrap_or(true),
        },
        hotkeys,
    };
    settings.validate()?;

    write_json(&out_dir.join("scenario.json"), &scenario)?;
    write_json(&out_dir.join("bodies.json"), &bodies)?;
    write_json(&out_dir.join("settings.json"), &settings)?;
    println!(
        "gen-config: wrote {} ({} bodies, {} kernels) from {}",
        out_dir.display(),
        bodies.bodies.len(),
        scenario.kernels.len(),
        legacy_dir.display()
    );
    Ok(())
}

/* ------------------------------------------------------------------ */
/* i18n-import                                                         */
/* ------------------------------------------------------------------ */

fn parse_lang(path: &Path) -> AnyResult<Vec<(String, String)>> {
    let text =
        std::fs::read_to_string(path).map_err(|e| format!("read {}: {e}", path.display()))?;
    let mut out = Vec::new();
    for (lineno, line) in text.lines().enumerate() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((key, msg)) = line.split_once(':') else {
            return Err(format!("{}:{}: expected key:message", path.display(), lineno + 1).into());
        };
        let key = key.trim();
        if key.is_empty() {
            return Err(format!("{}:{}: empty key", path.display(), lineno + 1).into());
        }
        out.push((key.to_string(), msg.to_string()));
    }
    Ok(out)
}

/// Escape a plain message so Fluent treats it as a literal pattern.
fn ftl_escape(msg: &str) -> String {
    let mut out = String::with_capacity(msg.len());
    for c in msg.chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '{' => out.push_str("\\{"),
            '}' => out.push_str("\\}"),
            _ => out.push(c),
        }
    }
    out
}

fn write_ftl(path: &Path, entries: &[(String, String)], source: &str) -> AnyResult<()> {
    let mut text = String::new();
    text.push_str(&format!(
        "# Generated by `cargo xtask i18n-import` from {source}.\n# Edit the .ftl file from now on (M3).\n\n"
    ));
    for (key, msg) in entries {
        text.push_str(key);
        text.push_str(" = ");
        text.push_str(&ftl_escape(msg));
        text.push('\n');
    }
    std::fs::write(path, text).map_err(|e| format!("write {}: {e}", path.display()))?;
    Ok(())
}

fn i18n_import(lang_dir: &Path) -> AnyResult<()> {
    let en = parse_lang(&lang_dir.join("en_us.lang"))?;
    let ru = parse_lang(&lang_dir.join("ru_ru.lang"))?;
    let en_keys: BTreeMap<&str, &str> = en.iter().map(|(k, m)| (k.as_str(), m.as_str())).collect();
    for (k, _) in &ru {
        if !en_keys.contains_key(k.as_str()) {
            return Err(format!("ru_ru has key {k} missing from en_us").into());
        }
    }
    write_ftl(&lang_dir.join("en-US.ftl"), &en, "lang/en_us.lang")?;
    write_ftl(&lang_dir.join("ru-RU.ftl"), &ru, "lang/ru_ru.lang")?;
    println!(
        "i18n-import: en-US {} keys, ru-RU {} keys -> {}",
        en.len(),
        ru.len(),
        lang_dir.display()
    );
    Ok(())
}

/* ------------------------------------------------------------------ */
/* validate                                                            */
/* ------------------------------------------------------------------ */

fn validate(data_dir: &Path, scenario_path: &Path) -> AnyResult<()> {
    let scenario_path = data_dir.join(scenario_path);
    let scenario = Scenario::load(data_dir, &scenario_path)?;
    let bodies = scenario.load_bodies(data_dir)?;
    let settings = Settings::load_or_default(&data_dir.join("config/v2/settings.json"))?;

    let kernel_paths = scenario.kernel_paths(data_dir);
    for k in &kernel_paths {
        if !k.is_file() {
            return Err(format!("missing kernel {}", k.display()).into());
        }
    }
    let ephem = principia_ephem::Ephemeris::load(&kernel_paths)?;
    let tdb_epoch = scenario.sim_to_tdb(0.0);
    let mut checked = 0usize;
    for b in &bodies.bodies {
        match ephem.coverage(b.naif_id) {
            Some((t0, t1)) if t0 <= tdb_epoch && tdb_epoch <= t1 => checked += 1,
            Some((t0, t1)) => {
                return Err(format!(
                    "kernel coverage for {} (NAIF {}) is [{t0}, {t1}], epoch is {tdb_epoch}",
                    b.name, b.naif_id
                )
                .into())
            }
            None => {
                return Err(format!(
                    "no kernel segment for {} (NAIF {}) (D006: no fallback)",
                    b.name, b.naif_id
                )
                .into())
            }
        }
    }

    let lang_dir = data_dir.join("lang");
    let i18n = principia_data::I18n::load(&lang_dir, &settings.language)?;
    let en = parse_ftl_keys(&std::fs::read_to_string(lang_dir.join("en-US.ftl"))?);
    let ru_path = lang_dir.join("ru-RU.ftl");
    let mut ru_checked = 0usize;
    if ru_path.exists() {
        let ru = parse_ftl_keys(&std::fs::read_to_string(&ru_path)?);
        let unknown: Vec<_> = ru.difference(&en).collect();
        if !unknown.is_empty() {
            return Err(format!("ru-RU has keys unknown to en-US: {unknown:?}").into());
        }
        ru_checked = ru.len();
    }
    let legacy = lang_dir.join("en_us.lang");
    if legacy.exists() {
        let text = std::fs::read_to_string(&legacy)?;
        for line in text.lines() {
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            if let Some((k, _)) = line.split_once(':') {
                if !en.contains(k.trim()) {
                    return Err(format!("converted en-US.ftl lost legacy key {k}").into());
                }
            }
        }
    }

    println!("validate: OK");
    println!(
        "  scenario {}: {} bodies, {} kernels ({} segments)",
        scenario_path.display(),
        bodies.bodies.len(),
        scenario.kernels.len(),
        ephem.segments().len()
    );
    println!(
        "  ephemeris coverage at epoch: {checked}/{} bodies",
        bodies.bodies.len()
    );
    println!(
        "  settings: language={} (effective {}), {} hotkey actions",
        settings.language,
        i18n.language(),
        settings.hotkeys.len()
    );
    println!(
        "  i18n: en-US {} keys, ru-RU {} keys (fallback en-US)",
        en.len(),
        ru_checked
    );
    Ok(())
}
