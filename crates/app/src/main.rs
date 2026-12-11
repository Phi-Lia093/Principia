//! Game binary: winit/glutin/egui shell (M3).

mod app;
mod game;
mod gl_setup;

fn main() {
    if let Err(e) = app::run() {
        eprintln!("principia: {e}");
        std::process::exit(1);
    }
}
