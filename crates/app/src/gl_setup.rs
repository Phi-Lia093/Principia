//! GL 3.3 window + egui integration (winit 0.30 + glutin 0.32 + glow).
//!
//! The only `unsafe` in v2's Rust shell is GL context/surface creation, which
//! glutin exposes as unsafe (raw window/display handles).

#![allow(unsafe_code)] // GL context creation via glutin is inherently unsafe.

use std::error::Error;
use std::num::NonZeroU32;
use std::sync::Arc;

use glow::HasContext;
use glutin::config::ConfigTemplateBuilder;
use glutin::context::{ContextApi, ContextAttributesBuilder, PossiblyCurrentContext, Version};
use glutin::display::{Display, GetGlDisplay};
use glutin::prelude::*;
use glutin::surface::{Surface, SurfaceAttributesBuilder, WindowSurface};
use glutin_winit::DisplayBuilder;
use raw_window_handle::HasWindowHandle;
use winit::dpi::LogicalSize;
use winit::event_loop::ActiveEventLoop;
use winit::window::{Window, WindowAttributes};

use principia_data::Settings;

pub struct GlWindow {
    pub window: Window,
    pub context: PossiblyCurrentContext,
    pub surface: Surface<WindowSurface>,
    pub gl: Arc<glow::Context>,
    pub painter: egui_glow::Painter,
    pub egui_state: egui_winit::State,
    pub egui_ctx: egui::Context,
    _display: Display,
}

impl GlWindow {
    pub fn create(
        event_loop: &ActiveEventLoop,
        settings: &Settings,
        egui_ctx: egui::Context,
    ) -> Result<Self, Box<dyn Error>> {
        let window_attributes = WindowAttributes::default()
            .with_title(settings.window.title.clone())
            .with_inner_size(LogicalSize::new(
                settings.window.width as f64,
                settings.window.height as f64,
            ))
            .with_min_inner_size(LogicalSize::new(640.0, 480.0));
        let template = ConfigTemplateBuilder::new()
            .with_alpha_size(8)
            .with_depth_size(24)
            .with_stencil_size(0);
        let display_builder = DisplayBuilder::new().with_window_attributes(Some(window_attributes));
        let (window, gl_config) = display_builder
            .build(event_loop, template, |mut configs| {
                configs
                    .next()
                    .expect("no suitable OpenGL framebuffer configuration")
            })
            .map_err(|e| format!("window/GL display: {e}"))?;
        let window = window.ok_or("glutin did not create a window")?;
        let display = gl_config.display();
        let raw = window
            .window_handle()
            .map_err(|e| format!("window handle: {e}"))?
            .as_raw();
        let context_attributes = ContextAttributesBuilder::new()
            .with_context_api(ContextApi::OpenGl(Some(Version::new(3, 3))))
            .build(Some(raw));
        let not_current = unsafe {
            display
                .create_context(&gl_config, &context_attributes)
                .map_err(|e| format!("create GL context: {e}"))?
        };
        let size = window.inner_size();
        let surface_attributes = SurfaceAttributesBuilder::<WindowSurface>::new().build(
            raw,
            NonZeroU32::new(size.width.max(1)).unwrap(),
            NonZeroU32::new(size.height.max(1)).unwrap(),
        );
        let surface = unsafe {
            display
                .create_window_surface(&gl_config, &surface_attributes)
                .map_err(|e| format!("create GL surface: {e}"))?
        };
        let context = not_current
            .make_current(&surface)
            .map_err(|e| format!("make GL context current: {e}"))?;
        let gl = Arc::new(unsafe {
            glow::Context::from_loader_function(|name| {
                let cname = std::ffi::CString::new(name).expect("GL proc name");
                display.get_proc_address(cname.as_c_str()) as *const _
            })
        });
        let painter = egui_glow::Painter::new(Arc::clone(&gl), "", None, false)
            .map_err(|e| format!("egui GL painter: {e}"))?;
        let egui_state = egui_winit::State::new(
            egui_ctx.clone(),
            egui::ViewportId::ROOT,
            &window,
            Some(window.scale_factor() as f32),
            window.theme(),
            Some(painter.max_texture_side()),
        );
        Ok(Self {
            window,
            context,
            surface,
            gl,
            painter,
            egui_state,
            egui_ctx,
            _display: display,
        })
    }

    pub fn resize(&self, width: u32, height: u32) {
        if width == 0 || height == 0 {
            return;
        }
        if let (Some(w), Some(h)) = (NonZeroU32::new(width), NonZeroU32::new(height)) {
            self.surface.resize(&self.context, w, h);
        }
    }

    pub fn swap_buffers(&self) -> Result<(), Box<dyn Error>> {
        self.surface
            .swap_buffers(&self.context)
            .map_err(|e| format!("swap buffers: {e}").into())
    }

    /// Read the current back buffer into a top-down RGBA image.
    pub fn capture_rgba(&self, width: u32, height: u32) -> Vec<u8> {
        let mut rgba = vec![0u8; (width * height * 4) as usize];
        unsafe {
            self.gl.pixel_store_i32(glow::PACK_ALIGNMENT, 1);
            self.gl.read_pixels(
                0,
                0,
                width as i32,
                height as i32,
                glow::RGBA,
                glow::UNSIGNED_BYTE,
                glow::PixelPackData::Slice(Some(&mut rgba)),
            );
        }
        // GL rows are bottom-up; PNG wants top-down.
        let stride = (width * 4) as usize;
        let mut flipped = vec![0u8; rgba.len()];
        for y in 0..height as usize {
            let src = y * stride;
            let dst = (height as usize - 1 - y) * stride;
            flipped[dst..dst + stride].copy_from_slice(&rgba[src..src + stride]);
        }
        flipped
    }
}
