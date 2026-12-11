//! Fluent i18n with English fallback (D008).
//!
//! Language files are plain `.ftl` under the data root's `lang/` directory
//! (`en-US.ftl`, `ru-RU.ftl`, ...).  A missing requested language falls back
//! to `en-US` with a warning; a missing message falls back to `en-US`; a
//! completely unknown key returns the key itself (so UI never panics).

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use fluent_bundle::{FluentArgs, FluentBundle, FluentResource};
use unic_langid::LanguageIdentifier;

use crate::error::{DataError, DataResult};

pub const FALLBACK_LANGUAGE: &str = "en-US";

pub struct I18n {
    current: FluentBundle<FluentResource>,
    fallback: FluentBundle<FluentResource>,
    language: String,
}

impl I18n {
    pub fn load(lang_dir: &Path, language: &str) -> DataResult<Self> {
        let fallback = load_bundle(lang_dir, FALLBACK_LANGUAGE)?;
        let requested = language.trim();
        let (current, effective) = if requested.is_empty() || requested == FALLBACK_LANGUAGE {
            (
                load_bundle(lang_dir, FALLBACK_LANGUAGE)?,
                FALLBACK_LANGUAGE.to_string(),
            )
        } else {
            let path = ftl_path(lang_dir, requested);
            if path.exists() {
                (load_bundle(lang_dir, requested)?, requested.to_string())
            } else {
                eprintln!(
                    "i18n: language {} not found ({}); falling back to {}",
                    requested,
                    path.display(),
                    FALLBACK_LANGUAGE
                );
                (
                    load_bundle(lang_dir, FALLBACK_LANGUAGE)?,
                    FALLBACK_LANGUAGE.to_string(),
                )
            }
        };
        Ok(Self {
            current,
            fallback,
            language: effective,
        })
    }

    pub fn language(&self) -> &str {
        &self.language
    }

    /// Formatted message (no arguments yet; the M1-era strings use printf-style
    /// placeholders, which stay literal until the UI migrates in M3).
    pub fn text(&self, key: &str) -> String {
        if let Some(s) = format_key(&self.current, key) {
            return s;
        }
        if let Some(s) = format_key(&self.fallback, key) {
            return s;
        }
        eprintln!("i18n: missing key {key}");
        key.to_string()
    }
}

fn format_key(bundle: &FluentBundle<FluentResource>, key: &str) -> Option<String> {
    let msg = bundle.get_message(key)?;
    let pattern = msg.value()?;
    let args = FluentArgs::new();
    let mut errors = Vec::new();
    let out = bundle.format_pattern(pattern, Some(&args), &mut errors);
    if !errors.is_empty() {
        eprintln!("i18n: errors formatting {key}: {errors:?}");
    }
    Some(out.into_owned())
}

fn ftl_path(lang_dir: &Path, language: &str) -> PathBuf {
    lang_dir.join(format!("{language}.ftl"))
}

fn load_bundle(lang_dir: &Path, language: &str) -> DataResult<FluentBundle<FluentResource>> {
    let path = ftl_path(lang_dir, language);
    let text = std::fs::read_to_string(&path).map_err(|e| {
        if e.kind() == std::io::ErrorKind::NotFound {
            DataError::Missing(path.clone())
        } else {
            DataError::io(&path, e)
        }
    })?;
    let resource = FluentResource::try_new(text)
        .map_err(|errors| DataError::invalid(format!("ftl {}: {errors:?}", path.display())))?;
    let langid: LanguageIdentifier = language
        .parse()
        .map_err(|e| DataError::invalid(format!("language id {language}: {e}")))?;
    let mut bundle = FluentBundle::new(vec![langid]);
    bundle.add_resource(resource).map_err(|errors| {
        DataError::invalid(format!("ftl {}: add_resource: {errors:?}", path.display()))
    })?;
    Ok(bundle)
}

/// Languages available in a `lang/` directory (stem of every `.ftl` file).
pub fn available_languages(lang_dir: &Path) -> DataResult<Vec<String>> {
    let mut out = Vec::new();
    let rd = std::fs::read_dir(lang_dir).map_err(|e| DataError::io(lang_dir, e))?;
    for entry in rd {
        let entry = entry.map_err(|e| DataError::io(lang_dir, e))?;
        let p = entry.path();
        if let Some(stem) = p.file_stem().and_then(|s| s.to_str()) {
            if p.extension().and_then(|e| e.to_str()) == Some("ftl") {
                out.push(stem.to_string());
            }
        }
    }
    out.sort();
    Ok(out)
}

/// Parse message ids from an FTL file (used by validation/tests).  This is a
/// line-level scan, not a full parser: Fluent message ids are the only tokens
/// matched in this project's simple catalogs.
pub fn parse_ftl_keys(text: &str) -> BTreeSet<String> {
    let mut out = BTreeSet::new();
    for line in text.lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((id, _)) = line.split_once('=') else {
            continue;
        };
        let id = id.trim();
        if !id.is_empty()
            && id
                .chars()
                .all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-')
            && id.chars().next().is_some_and(|c| c.is_ascii_alphabetic())
        {
            out.insert(id.to_string());
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn lang_dir() -> PathBuf {
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../lang")
    }

    #[test]
    fn loads_english_and_falls_back() {
        let dir = lang_dir();
        if !dir.join("en-US.ftl").exists() {
            eprintln!("skip: lang/en-US.ftl not generated yet");
            return;
        }
        let i18n = I18n::load(&dir, "en-US").unwrap();
        assert_eq!(i18n.text("title_main"), "Principia");
        assert_eq!(i18n.text("no_such_key"), "no_such_key");
        let ru = I18n::load(&dir, "ru-RU").unwrap();
        assert_eq!(ru.language(), "ru-RU");
        // A key present only in en falls back without panicking.
        assert!(!ru.text("lbl_warp").is_empty());
        let fr = I18n::load(&dir, "fr-FR").unwrap();
        assert_eq!(fr.language(), "en-US");
        assert_eq!(fr.text("title_main"), "Principia");
    }

    #[test]
    fn key_parity() {
        let dir = lang_dir();
        let en_path = dir.join("en-US.ftl");
        if !en_path.exists() {
            eprintln!("skip: lang not generated");
            return;
        }
        let en = parse_ftl_keys(&std::fs::read_to_string(&en_path).unwrap());
        assert!(!en.is_empty());
        let ru_path = dir.join("ru-RU.ftl");
        if ru_path.exists() {
            let ru = parse_ftl_keys(&std::fs::read_to_string(&ru_path).unwrap());
            let missing: Vec<_> = ru.difference(&en).collect();
            assert!(
                missing.is_empty(),
                "ru-RU contains keys unknown to en-US: {missing:?}"
            );
        }
        // During the v2 migration the legacy .lang file still exists; verify the
        // conversion did not drop any key.
        let legacy = dir.join("en_us.lang");
        if legacy.exists() {
            let text = std::fs::read_to_string(&legacy).unwrap();
            for line in text.lines() {
                let line = line.trim();
                if line.is_empty() || line.starts_with('#') {
                    continue;
                }
                if let Some((k, _)) = line.split_once(':') {
                    assert!(en.contains(k.trim()), "conversion dropped key {k}");
                }
            }
        }
    }

    #[test]
    fn parse_keys_ignores_comments() {
        let keys = parse_ftl_keys("# c\n\nfoo = bar\nbaz-qux = z\nnot a message\n");
        assert!(keys.contains("foo"));
        assert!(keys.contains("baz-qux"));
        assert_eq!(keys.len(), 2);
    }
}
