//! FFI boundary for the C11 physics kernel (M1 adds build.rs + cc + bindings).
//!
//! M0 skeleton: no external dependencies yet.  See docs/12-reset-plan.md.

pub const ABI_VERSION: u32 = 0;

/// Placeholder until M1 exposes the real pc_* C ABI through bindings.
pub fn abi_version() -> u32 {
    ABI_VERSION
}
