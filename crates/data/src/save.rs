//! Plain-text world saves: a standard ZIP (deflate) containing JSON manifest /
//! state files and JSONL history.  No encryption, no custom container (D003).
//!
//! ```text
//! <world>.pwz
//!   manifest.json
//!   savepoints/<slot>/state.json
//!   savepoints/<slot>/history.jsonl      # one [t,x,y,z] array per line
//! ```
//!
//! A v2 save stores only what cannot be rebuilt from the ephemeris: sim time,
//! ship state, flight plan, camera and reference-frame selection.  Body states
//! are re-derived from the SPK kernels at load time (D006), so the archive is
//! small even for a long game.

use std::collections::BTreeSet;
use std::fs::File;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use zip::write::SimpleFileOptions;
use zip::{CompressionMethod, ZipArchive, ZipWriter};

use crate::error::{DataError, DataResult};

pub const SAVE_FORMAT_VERSION: u32 = 2;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct KernelRef {
    pub path: String,
    pub bytes: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SaveManifest {
    pub format_version: u32,
    pub world_id: String,
    pub name: String,
    pub created_unix: i64,
    pub app_version: String,
    pub scenario: String,
    #[serde(default)]
    pub kernels: Vec<KernelRef>,
    #[serde(default)]
    pub savepoints: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ShipSave {
    pub pos: [f64; 3],
    pub vel: [f64; 3],
    pub skin_temp: f64,
    pub dv_used: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PlanNodeSave {
    pub burn_time: f64,
    pub dv_tnb: [f64; 3],
    pub firing_center: i32,
    #[serde(default)]
    pub executed: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CameraSave {
    pub yaw: f64,
    pub pitch: f64,
    pub dist: f64,
    pub focus: [f64; 3],
    pub track: i32,
}

impl Default for CameraSave {
    fn default() -> Self {
        Self {
            yaw: 0.6,
            pitch: 0.95,
            dist: 1.0e9,
            focus: [0.0; 3],
            track: -1,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SaveState {
    pub format_version: u32,
    pub sim_time: f64,
    pub ship: ShipSave,
    #[serde(default)]
    pub plan: Vec<PlanNodeSave>,
    #[serde(default)]
    pub camera: CameraSave,
    #[serde(default = "default_frame")]
    pub frame: String,
    #[serde(default = "default_history_seconds")]
    pub history_seconds: f64,
    #[serde(default = "default_fire_predict_seconds")]
    pub fire_predict_seconds: f64,
}

fn default_frame() -> String {
    "HCI".to_string()
}
fn default_history_seconds() -> f64 {
    86400.0
}
fn default_fire_predict_seconds() -> f64 {
    86400.0
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq)]
pub struct HistoryPoint {
    pub t: f64,
    pub pos: [f64; 3],
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct History {
    pub points: Vec<HistoryPoint>,
}

impl History {
    pub fn push(&mut self, t: f64, pos: [f64; 3]) {
        self.points.push(HistoryPoint { t, pos });
    }
}

#[derive(Debug, Clone)]
pub struct Savepoint {
    pub slot: String,
    pub state: SaveState,
    pub history: History,
}

/* ------------------------------------------------------------------ */
/* Writing                                                             */
/* ------------------------------------------------------------------ */

fn zip_options() -> SimpleFileOptions {
    SimpleFileOptions::default().compression_method(CompressionMethod::Deflated)
}

fn valid_slot(slot: &str) -> bool {
    !slot.is_empty()
        && slot.len() <= 48
        && slot
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-')
}

/// Write a whole world archive atomically (tmp file + rename).  Existing
/// savepoints are replaced (there is no merge in M2).
pub fn write_world(
    path: &Path,
    manifest: &SaveManifest,
    savepoints: &[Savepoint],
) -> DataResult<()> {
    let mut seen = BTreeSet::new();
    for sp in savepoints {
        if !valid_slot(&sp.slot) {
            return Err(DataError::invalid(format!(
                "save: invalid savepoint slot {:?} (allowed: [A-Za-z0-9_-], <=48)",
                sp.slot
            )));
        }
        if !seen.insert(sp.slot.as_str()) {
            return Err(DataError::invalid(format!(
                "save: duplicate savepoint slot {}",
                sp.slot
            )));
        }
    }
    let mut manifest = manifest.clone();
    manifest.format_version = SAVE_FORMAT_VERSION;
    manifest.savepoints = seen.iter().map(|s| (*s).to_string()).collect();

    let tmp = tmp_path(path);
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            std::fs::create_dir_all(parent).map_err(|e| DataError::io(parent, e))?;
        }
    }
    let result = (|| -> DataResult<()> {
        let file = File::create(&tmp).map_err(|e| DataError::io(&tmp, e))?;
        let mut zw = ZipWriter::new(file);
        write_entry(
            &mut zw,
            "manifest.json",
            &serde_json::to_vec_pretty(&manifest).map_err(|e| DataError::json(&tmp, e))?,
        )?;
        for sp in savepoints {
            let state_name = format!("savepoints/{}/state.json", sp.slot);
            let state_bytes =
                serde_json::to_vec_pretty(&sp.state).map_err(|e| DataError::json(&tmp, e))?;
            write_entry(&mut zw, &state_name, &state_bytes)?;
            let hist_name = format!("savepoints/{}/history.jsonl", sp.slot);
            let hist_bytes = history_to_jsonl(&sp.history).map_err(|e| DataError::json(&tmp, e))?;
            write_entry(&mut zw, &hist_name, &hist_bytes)?;
        }
        zw.finish().map_err(|e| DataError::zip(&tmp, e))?;
        Ok(())
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(&tmp);
        return result;
    }
    std::fs::rename(&tmp, path).map_err(|e| DataError::io(path, e))?;
    Ok(())
}

fn write_entry<W: Write + std::io::Seek>(
    zw: &mut ZipWriter<W>,
    name: &str,
    bytes: &[u8],
) -> DataResult<()> {
    zw.start_file(name, zip_options())
        .map_err(|e| DataError::zip(Path::new(name), e))?;
    zw.write_all(bytes).map_err(|e| DataError::io(name, e))?;
    Ok(())
}

fn history_to_jsonl(h: &History) -> Result<Vec<u8>, serde_json::Error> {
    let mut out = Vec::new();
    for p in &h.points {
        serde_json::to_writer(&mut out, &[p.t, p.pos[0], p.pos[1], p.pos[2]])?;
        out.push(b'\n');
    }
    Ok(out)
}

fn history_from_jsonl(text: &str) -> DataResult<History> {
    let mut h = History::default();
    for (lineno, line) in text.lines().enumerate() {
        if line.trim().is_empty() {
            continue;
        }
        let v: [f64; 4] = serde_json::from_str(line)
            .map_err(|e| DataError::invalid(format!("history line {}: {}", lineno + 1, e)))?;
        h.points.push(HistoryPoint {
            t: v[0],
            pos: [v[1], v[2], v[3]],
        });
    }
    Ok(h)
}

fn tmp_path(path: &Path) -> PathBuf {
    let pid = std::process::id();
    path.with_extension(format!("tmp-{pid}"))
}

/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

fn open_zip(path: &Path) -> DataResult<ZipArchive<File>> {
    let file = File::open(path).map_err(|e| {
        if e.kind() == std::io::ErrorKind::NotFound {
            DataError::Missing(path.to_path_buf())
        } else {
            DataError::io(path, e)
        }
    })?;
    ZipArchive::new(file).map_err(|e| DataError::zip(path, e))
}

fn read_entry_string(path: &Path, name: &str) -> DataResult<String> {
    let mut zip = open_zip(path)?;
    let mut entry = zip.by_name(name).map_err(|_| {
        DataError::invalid(format!("save: missing entry {name} in {}", path.display()))
    })?;
    let mut text = String::new();
    entry
        .read_to_string(&mut text)
        .map_err(|e| DataError::io(path, e))?;
    Ok(text)
}

pub fn read_manifest(path: &Path) -> DataResult<SaveManifest> {
    let text = read_entry_string(path, "manifest.json")?;
    let m: SaveManifest = serde_json::from_str(&text).map_err(|e| DataError::json(path, e))?;
    check_save_version(m.format_version)?;
    Ok(m)
}

pub fn read_state(path: &Path, slot: &str) -> DataResult<SaveState> {
    let name = format!("savepoints/{slot}/state.json");
    let text = read_entry_string(path, &name)?;
    let s: SaveState = serde_json::from_str(&text).map_err(|e| DataError::json(path, e))?;
    check_save_version(s.format_version)?;
    Ok(s)
}

pub fn read_history(path: &Path, slot: &str) -> DataResult<History> {
    let name = format!("savepoints/{slot}/history.jsonl");
    let text = read_entry_string(path, &name)?;
    history_from_jsonl(&text)
}

pub fn read_savepoint(path: &Path, slot: &str) -> DataResult<Savepoint> {
    Ok(Savepoint {
        slot: slot.to_string(),
        state: read_state(path, slot)?,
        history: read_history(path, slot)?,
    })
}

pub fn list_savepoints(path: &Path) -> DataResult<Vec<String>> {
    let zip = open_zip(path)?;
    let mut set = BTreeSet::new();
    for name in zip.file_names() {
        if let Some(rest) = name.strip_prefix("savepoints/") {
            if let Some((slot, _)) = rest.split_once('/') {
                if !slot.is_empty() {
                    set.insert(slot.to_string());
                }
            }
        }
    }
    Ok(set.into_iter().collect())
}

/// All world archives in a saves directory (`*.pwz`), sorted by file name.
pub fn list_worlds(dir: &Path) -> DataResult<Vec<PathBuf>> {
    let mut out = Vec::new();
    if !dir.exists() {
        return Ok(out);
    }
    let rd = std::fs::read_dir(dir).map_err(|e| DataError::io(dir, e))?;
    for entry in rd {
        let entry = entry.map_err(|e| DataError::io(dir, e))?;
        let p = entry.path();
        if p.is_file() && p.extension().and_then(|s| s.to_str()) == Some("pwz") {
            out.push(p);
        }
    }
    out.sort();
    Ok(out)
}

/// Manifest + savepoint slot list for a world archive.
#[derive(Debug, Clone)]
pub struct WorldSummary {
    pub manifest: SaveManifest,
    pub savepoints: Vec<String>,
}

pub fn world_summary(path: &Path) -> DataResult<WorldSummary> {
    Ok(WorldSummary {
        manifest: read_manifest(path)?,
        savepoints: list_savepoints(path)?,
    })
}

/// Rename a world (updates the manifest; all savepoints are preserved).
pub fn rename_world(path: &Path, new_name: &str) -> DataResult<()> {
    let name = new_name.trim();
    if name.is_empty() {
        return Err(DataError::invalid("save: world name must not be empty"));
    }
    if name.chars().count() > 80 {
        return Err(DataError::invalid("save: world name is too long (max 80)"));
    }
    let mut manifest = read_manifest(path)?;
    let slots = list_savepoints(path)?;
    let mut savepoints = Vec::with_capacity(slots.len());
    for slot in &slots {
        savepoints.push(read_savepoint(path, slot)?);
    }
    manifest.name = name.to_string();
    manifest.created_unix = now_unix();
    write_world(path, &manifest, &savepoints)
}

/// Delete a world archive.  The caller is responsible for confirmation.
pub fn delete_world(path: &Path) -> DataResult<()> {
    std::fs::remove_file(path).map_err(|e| DataError::io(path, e))
}

fn check_save_version(found: u32) -> DataResult<()> {
    if found != SAVE_FORMAT_VERSION {
        return Err(DataError::Version {
            found,
            expected: SAVE_FORMAT_VERSION,
        });
    }
    Ok(())
}

pub fn now_unix() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_path(tag: &str) -> PathBuf {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        std::env::temp_dir().join(format!(
            "principia_v2_save_{}_{}_{}.pwz",
            tag,
            std::process::id(),
            nanos
        ))
    }

    fn sample_state() -> SaveState {
        SaveState {
            format_version: SAVE_FORMAT_VERSION,
            sim_time: 86400.0,
            ship: ShipSave {
                pos: [1.0, 2.0, 3.0],
                vel: [-4.0, 5.0, 6.5],
                skin_temp: 293.15,
                dv_used: 1234.5,
            },
            plan: vec![PlanNodeSave {
                burn_time: 900.0,
                dv_tnb: [1.5, -2.5, 3.5],
                firing_center: 3,
                executed: false,
            }],
            camera: CameraSave::default(),
            frame: "HCI".into(),
            history_seconds: 3600.0,
            fire_predict_seconds: 7200.0,
        }
    }

    #[test]
    fn roundtrip_manifest_state_history() {
        let path = temp_path("rt");
        let manifest = SaveManifest {
            format_version: SAVE_FORMAT_VERSION,
            world_id: "w1".into(),
            name: "Test World".into(),
            created_unix: 1,
            app_version: "test".into(),
            scenario: "config/v2/scenario.json".into(),
            kernels: vec![KernelRef {
                path: "data/de440s.bsp".into(),
                bytes: 42,
            }],
            savepoints: vec![],
        };
        let mut history = History::default();
        for i in 0..100 {
            history.push(i as f64 * 10.0, [1.0e11 + i as f64, -2.0, 3.25]);
        }
        let sp = Savepoint {
            slot: "latest".into(),
            state: sample_state(),
            history,
        };
        write_world(&path, &manifest, std::slice::from_ref(&sp)).unwrap();

        let m = read_manifest(&path).unwrap();
        assert_eq!(m.name, "Test World");
        assert_eq!(m.savepoints, vec!["latest"]);
        let state = read_state(&path, "latest").unwrap();
        assert_eq!(state.sim_time, 86400.0);
        assert_eq!(state.ship.dv_used, 1234.5);
        assert_eq!(state.plan[0].dv_tnb, [1.5, -2.5, 3.5]);
        let h = read_history(&path, "latest").unwrap();
        assert_eq!(h.points.len(), 100);
        assert_eq!(h.points[99].t, 990.0);
        assert_eq!(h.points[99].pos[0], 1.0e11 + 99.0);
        assert_eq!(list_savepoints(&path).unwrap(), vec!["latest"]);
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn overwrite_is_atomic_and_complete() {
        let path = temp_path("ow");
        let manifest = SaveManifest {
            format_version: SAVE_FORMAT_VERSION,
            world_id: "w".into(),
            name: "old".into(),
            created_unix: 0,
            app_version: "t".into(),
            scenario: "s".into(),
            kernels: vec![],
            savepoints: vec![],
        };
        let mut hist = History::default();
        for i in 0..10 {
            hist.push(i as f64, [i as f64; 3]);
        }
        let sp = Savepoint {
            slot: "a".into(),
            state: sample_state(),
            history: hist,
        };
        write_world(&path, &manifest, std::slice::from_ref(&sp)).unwrap();
        let mut manifest2 = manifest.clone();
        manifest2.name = "new".into();
        write_world(&path, &manifest2, &[sp]).unwrap();
        assert_eq!(read_manifest(&path).unwrap().name, "new");
        assert_eq!(read_history(&path, "a").unwrap().points.len(), 10);
        assert!(!path.with_extension("tmp-1").exists());
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn invalid_slot_is_rejected() {
        let path = temp_path("slot");
        let manifest = SaveManifest {
            format_version: SAVE_FORMAT_VERSION,
            world_id: "w".into(),
            name: "n".into(),
            created_unix: 0,
            app_version: "t".into(),
            scenario: "s".into(),
            kernels: vec![],
            savepoints: vec![],
        };
        let sp = Savepoint {
            slot: "../evil".into(),
            state: sample_state(),
            history: History::default(),
        };
        let err = write_world(&path, &manifest, &[sp]).unwrap_err();
        assert!(matches!(err, DataError::Invalid(_)));
        assert!(!path.exists());
    }

    #[test]
    fn rename_and_delete_world() {
        let path = temp_path("rename");
        let manifest = SaveManifest {
            format_version: SAVE_FORMAT_VERSION,
            world_id: "w".into(),
            name: "before".into(),
            created_unix: 0,
            app_version: "t".into(),
            scenario: "s".into(),
            kernels: vec![],
            savepoints: vec![],
        };
        let mut hist = History::default();
        for i in 0..5 {
            hist.push(i as f64, [i as f64; 3]);
        }
        let sp = Savepoint {
            slot: "latest".into(),
            state: sample_state(),
            history: hist,
        };
        write_world(&path, &manifest, std::slice::from_ref(&sp)).unwrap();
        let summary = world_summary(&path).unwrap();
        assert_eq!(summary.manifest.name, "before");
        assert_eq!(summary.savepoints, vec!["latest"]);
        rename_world(&path, "after").unwrap();
        let summary = world_summary(&path).unwrap();
        assert_eq!(summary.manifest.name, "after");
        assert_eq!(read_history(&path, "latest").unwrap().points.len(), 5);
        delete_world(&path).unwrap();
        assert!(!path.exists());
        assert!(read_manifest(&path).is_err());
    }

    #[test]
    fn version_mismatch_is_rejected() {
        let path = temp_path("ver");
        let mut state = sample_state();
        state.format_version = 99;
        let manifest = SaveManifest {
            format_version: 2,
            world_id: "w".into(),
            name: "n".into(),
            created_unix: 0,
            app_version: "t".into(),
            scenario: "s".into(),
            kernels: vec![],
            savepoints: vec![],
        };
        let sp = Savepoint {
            slot: "latest".into(),
            state,
            history: History::default(),
        };
        write_world(&path, &manifest, &[sp]).unwrap();
        let err = read_state(&path, "latest").unwrap_err();
        assert!(matches!(err, DataError::Version { .. }));
        let _ = std::fs::remove_file(&path);
    }
}

#[cfg(test)]
mod float_probe {
    #[test]
    fn f64_json_roundtrip() {
        let x: f64 = "132359942688.09077".parse().unwrap();
        let s = serde_json::to_string(&[x]).unwrap();
        let y: [f64; 1] = serde_json::from_str(&s).unwrap();
        assert_eq!(x.to_bits(), y[0].to_bits(), "s={s} x={x:?} y={:?}", y[0]);
    }
}
