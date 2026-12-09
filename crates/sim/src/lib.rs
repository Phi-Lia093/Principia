//! Simulation orchestration: single ship, prediction worker, plans/burns,
//! trails (M1-M5).
//!
//! M0 skeleton.  See `docs/12-reset-plan.md` §3.
//!
//! The dependency list is the planned M1 graph; this function keeps the
//! manifest honest until the real code lands.

#![deny(unsafe_code)]

pub const CRATE: &str = "principia-sim";

/// Names of the crates this layer will orchestrate in M1+.
pub fn dependency_names() -> [&'static str; 3] {
    [
        principia_core::CRATE,
        principia_ephem::CRATE,
        principia_astro::CRATE,
    ]
}
