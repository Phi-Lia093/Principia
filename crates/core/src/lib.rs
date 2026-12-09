//! Safe Rust wrapper over the C11 kernel (World/Sim/Snapshot).
//!
//! M0 skeleton: re-exports the FFI crate version; M1 adds safe wrappers.

#![deny(unsafe_code)]

pub const CRATE: &str = "principia-core";

pub use principia_core_sys::abi_version;
