//! Game binary: winit/glutin loop, screen state machine, controllers (M3-M6).
//!
//! M0 skeleton: verifies the workspace links; M3 replaces this with the
//! winit/glutin/egui application.

fn main() {
    println!(
        "principia {} (app skeleton, kernel ABI {})",
        env!("CARGO_PKG_VERSION"),
        principia_core::abi_version()
    );
}
