//! The `glow` GL 3.3 renderer.
//!
//! One dynamic vertex buffer holds all geometry for a frame (lines, marker
//! quads, impostor billboards); a list of draw commands records the passes so
//! depth and blending work exactly like the legacy renderer:
//!
//! 1. opaque sphere impostors write depth (surface pass),
//! 2. atmosphere shells and rings are raycast at their real depth (no depth
//!    write, alpha blended),
//! 3. trail line strips are depth-tested against the opaque pass,
//! 4. markers are depth-tested billboards with a one-depth-unit polygon offset
//!    so they win against coincident trail lines,
//! 5. additive star glows go last.
//!
//! All world -> camera transforms happen in `f64` on the CPU (see
//! [`crate::camera::CameraView`]); only camera-relative `f32` positions are
//! uploaded. The depth mapping is logarithmic in the vertex shaders and, for
//! the raycast impostor surfaces, in `gl_FragDepth` (legacy `u_fcoef`
//! approach).

use std::fmt;
use std::sync::Arc;

use glow::HasContext;

use crate::camera::Camera;
use crate::math::{self, Vec3};
use crate::scene::{
    BodyInstance, BodyKind, Marker, Scene, HISTORY_COLOR, PLAN_PREDICTION_COLOR, PREDICTION_COLOR,
};
use crate::shaders;

/// Per-frame dynamic vertex budget (legacy `GLR_MAX_VERTS`): 1 Mi vertices,
/// ~28 MB; additional geometry beyond this is truncated instead of growing
/// the buffer without bound.
pub const MAX_VERTICES: usize = 1 << 20;
/// Draw-command budget for impostor billboards (legacy `GLR_MAX_CMDS`).
const MAX_SPHERE_DRAWS: usize = 4096;
/// Draw-command budget for line strips.
const MAX_LINE_DRAWS: usize = 4096;
/// Camera-space forward distance below which a point is treated as behind the
/// camera (matches the legacy `cz <= 1e-6` test).
const NEAR_Z: f64 = 1e-6;
/// Minimum projected body radius in pixels; smaller bodies are drawn as flat
/// dots (legacy ~2.5 px floor).
const MIN_BODY_PX: f64 = 2.5;
/// Trail decimation threshold in pixels (legacy decimated to ~1 px spacing).
const DECIMATE_PX: f64 = 1.0;
/// Screen-space cap for one emitted trail segment: longer chords are
/// subdivided even if their sagitta is small.  Keeps a trail from showing
/// visible straight runs at high zoom.
const TRAIL_MAX_SEGMENT_PX: f64 = 12.0;
/// Maximum screen-space sagitta (distance from the cubic to its chord) before
/// a trail segment is subdivided.  Sub-pixel so the polyline reads as a curve.
const TRAIL_MAX_CHORD_PX: f64 = 0.35;
/// Safety cap on adaptive trail subdivision depth.
const TRAIL_MAX_DEPTH: u8 = 10;
/// Legacy clear colour.
const BACKGROUND: [f32; 4] = [6.0 / 255.0, 8.0 / 255.0, 12.0 / 255.0, 1.0];
/// Atmosphere shell colour (legacy fixed light blue; the shell is a visual
/// overlay, not the physical atmosphere).
const ATMOSPHERE_COLOR: [f32; 4] = [0.72, 0.84, 0.98, 1.0];
/// Star glow disc radius as a multiple of the star radius (legacy 2.5 R).
const STAR_GLOW_SCALE: f64 = 2.5;
/// Warm additive star glow colour (legacy `glr_glow` colour).
const STAR_GLOW_COLOR: [f32; 4] = [1.0, 0.8, 0.3, 0.55];
/// Vertex stride in bytes (`pos: [f32; 3]` + `rgba: [f32; 4]`, `repr(C)`).
const VERTEX_STRIDE: i32 = std::mem::size_of::<Vertex>() as i32;

/// Errors that can occur while creating a [`Renderer`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RendererError {
    /// A raw GL call failed (glow returns the driver/diagnostic string).
    Gl(String),
    /// GLSL failed to compile; `stage` is `"vertex"` or `"fragment"`.
    ShaderCompile {
        /// Which shader stage failed.
        stage: &'static str,
        /// Driver compile log.
        log: String,
    },
    /// The program failed to link.
    ProgramLink {
        /// Program name (`"color"` / `"sphere"`).
        program: &'static str,
        /// Driver link log.
        log: String,
    },
    /// The current context is older than OpenGL 3.3 core.
    UnsupportedVersion {
        /// Reported major version.
        major: i32,
        /// Reported minor version.
        minor: i32,
    },
}

impl fmt::Display for RendererError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Gl(msg) => write!(f, "GL error: {msg}"),
            Self::ShaderCompile { stage, log } => {
                write!(f, "{stage} shader compile failed: {log}")
            }
            Self::ProgramLink { program, log } => {
                write!(f, "program `{program}` link failed: {log}")
            }
            Self::UnsupportedVersion { major, minor } => write!(
                f,
                "OpenGL {major}.{minor} is too old; the renderer needs GL 3.3 core"
            ),
        }
    }
}

impl std::error::Error for RendererError {}

/// One vertex: camera-space position (`f32`) + RGBA colour.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
struct Vertex {
    pos: [f32; 3],
    rgba: [f32; 4],
}

/// Impostor mode selector; mirrors the legacy `u_glow` uniform + payload.
#[derive(Clone, Copy, Debug)]
enum SphereKind {
    /// Solid lit or emissive surface.
    Surface { emissive: bool },
    /// Atmosphere shell (`radius` = shell radius, `planet_radius` = solid).
    Atmosphere { planet_radius: f32 },
    /// Planetary ring (`radius` unused; radii are absolute metres).
    Ring {
        inner: f32,
        outer: f32,
        pole: [f32; 3],
    },
    /// Additive star glow disc (`radius` = glow disc radius).
    Glow,
}

/// One impostor draw command.
#[derive(Clone, Copy, Debug)]
struct SphereDraw {
    first: i32,
    count: i32,
    center: [f32; 3],
    radius: f32,
    color: [f32; 4],
    light: [f32; 3],
    kind: SphereKind,
}

/// One line-strip draw command (trail chunk).
#[derive(Clone, Copy, Debug)]
struct LineDraw {
    first: i32,
    count: i32,
}

#[derive(Clone, Copy, Debug)]
struct ColorUniforms {
    proj: Option<glow::UniformLocation>,
    fcoef: Option<glow::UniformLocation>,
}

#[derive(Clone, Copy, Debug)]
struct SphereUniforms {
    proj: Option<glow::UniformLocation>,
    fcoef: Option<glow::UniformLocation>,
    near: Option<glow::UniformLocation>,
    far: Option<glow::UniformLocation>,
    center: Option<glow::UniformLocation>,
    radius: Option<glow::UniformLocation>,
    radius2: Option<glow::UniformLocation>,
    color: Option<glow::UniformLocation>,
    light: Option<glow::UniformLocation>,
    glow: Option<glow::UniformLocation>,
    emissive: Option<glow::UniformLocation>,
    pole: Option<glow::UniformLocation>,
    rin: Option<glow::UniformLocation>,
    rout: Option<glow::UniformLocation>,
}

/// Per-frame uniform values shared by the impostor passes.
#[derive(Clone, Copy, Debug)]
struct FrameUniforms {
    proj: [f32; 16],
    fcoef: f32,
    near: f32,
    far: f32,
}

impl FrameUniforms {
    fn from_camera(camera: &Camera) -> Self {
        Self {
            proj: camera.projection_f32(),
            fcoef: camera.log_depth_factor(),
            near: camera.near as f32,
            far: camera.far as f32,
        }
    }
}

/// Display-agnostic GL 3.3 renderer.
///
/// Holds a [`glow::Context`] handle plus two shader programs, one VAO/VBO and
/// the CPU-side frame buffers. The application owns the window, the context
/// and the swap; call [`Renderer::resize`] on window resize,
/// [`Renderer::draw`] once per frame with the current [`Scene`], and
/// [`Renderer::destroy`] before tearing the GL context down.
///
/// # GL state expectations
///
/// * A current OpenGL 3.3 core context must exist when any method is called.
/// * The default framebuffer (or the caller's FBO) must be bound, and it must
///   have a depth buffer; the renderer clears colour + depth itself.
/// * The renderer sets viewport, colour/depth masks, depth test, blending,
///   cull, scissor and the program/VAO/buffer bindings. After [`Self::draw`]
///   it leaves depth test disabled, blending enabled
///   (`SRC_ALPHA, ONE_MINUS_SRC_ALPHA`), depth writes on, no program/VAO
///   bound and the polygon offset disabled. That is the state `egui_glow`
///   expects before its own painter pass.
/// * No sRGB framebuffer / MSAA-specific setup is performed by the renderer.
///
/// # Panics
///
/// [`Self::draw`] does not panic on scene input: invalid camera/body/marker
/// entries are skipped. GL calls themselves are `unsafe` (see crate docs) and
/// require a valid current context.
pub struct Renderer {
    gl: Arc<glow::Context>,
    color_program: glow::Program,
    sphere_program: glow::Program,
    color_uniforms: ColorUniforms,
    sphere_uniforms: SphereUniforms,
    vao: glow::VertexArray,
    vbo: glow::Buffer,
    width: u32,
    height: u32,
    destroyed: bool,
    vertices: Vec<Vertex>,
    sphere_draws: Vec<SphereDraw>,
    line_draws: Vec<LineDraw>,
    marker_first: i32,
    marker_count: i32,
}

impl Renderer {
    /// Compile the shaders and create the GL resources.
    ///
    /// # Errors
    ///
    /// Returns [`RendererError`] when the context is older than GL 3.3, or
    /// when a shader fails to compile/link or a GL object cannot be created.
    pub fn new(gl: Arc<glow::Context>) -> Result<Self, RendererError> {
        let (major, minor) = unsafe {
            (
                gl.get_parameter_i32(glow::MAJOR_VERSION),
                gl.get_parameter_i32(glow::MINOR_VERSION),
            )
        };
        if major < 3 || (major == 3 && minor < 3) {
            return Err(RendererError::UnsupportedVersion { major, minor });
        }

        let color_program = link_program(&gl, "color", shaders::COLOR_VS, shaders::COLOR_FS)?;
        let sphere_program =
            match link_program(&gl, "sphere", shaders::SPHERE_VS, shaders::SPHERE_FS) {
                Ok(program) => program,
                Err(err) => {
                    unsafe { gl.delete_program(color_program) };
                    return Err(err);
                }
            };

        let vao = match unsafe { gl.create_vertex_array() } {
            Ok(vao) => vao,
            Err(err) => {
                unsafe {
                    gl.delete_program(color_program);
                    gl.delete_program(sphere_program);
                }
                return Err(RendererError::Gl(err));
            }
        };
        let vbo = match unsafe { gl.create_buffer() } {
            Ok(vbo) => vbo,
            Err(err) => {
                unsafe {
                    gl.delete_vertex_array(vao);
                    gl.delete_program(color_program);
                    gl.delete_program(sphere_program);
                }
                return Err(RendererError::Gl(err));
            }
        };

        // One VAO serves both programs: the colour program uses locations 0/1,
        // the impostor program only reads location 0.
        unsafe {
            gl.bind_vertex_array(Some(vao));
            gl.bind_buffer(glow::ARRAY_BUFFER, Some(vbo));
            gl.enable_vertex_attrib_array(0);
            gl.vertex_attrib_pointer_f32(0, 3, glow::FLOAT, false, VERTEX_STRIDE, 0);
            gl.enable_vertex_attrib_array(1);
            gl.vertex_attrib_pointer_f32(1, 4, glow::FLOAT, false, VERTEX_STRIDE, 12);
            gl.bind_vertex_array(None);
            gl.bind_buffer(glow::ARRAY_BUFFER, None);
        }

        let color_uniforms = ColorUniforms {
            proj: unsafe { gl.get_uniform_location(color_program, "u_proj") },
            fcoef: unsafe { gl.get_uniform_location(color_program, "u_fcoef") },
        };
        let sphere_uniforms = SphereUniforms {
            proj: unsafe { gl.get_uniform_location(sphere_program, "u_proj") },
            fcoef: unsafe { gl.get_uniform_location(sphere_program, "u_fcoef") },
            near: unsafe { gl.get_uniform_location(sphere_program, "u_near") },
            far: unsafe { gl.get_uniform_location(sphere_program, "u_far") },
            center: unsafe { gl.get_uniform_location(sphere_program, "u_center") },
            radius: unsafe { gl.get_uniform_location(sphere_program, "u_radius") },
            radius2: unsafe { gl.get_uniform_location(sphere_program, "u_radius2") },
            color: unsafe { gl.get_uniform_location(sphere_program, "u_color") },
            light: unsafe { gl.get_uniform_location(sphere_program, "u_light") },
            glow: unsafe { gl.get_uniform_location(sphere_program, "u_glow") },
            emissive: unsafe { gl.get_uniform_location(sphere_program, "u_emissive") },
            pole: unsafe { gl.get_uniform_location(sphere_program, "u_pole") },
            rin: unsafe { gl.get_uniform_location(sphere_program, "u_rin") },
            rout: unsafe { gl.get_uniform_location(sphere_program, "u_rout") },
        };

        Ok(Self {
            gl,
            color_program,
            sphere_program,
            color_uniforms,
            sphere_uniforms,
            vao,
            vbo,
            width: 0,
            height: 0,
            destroyed: false,
            vertices: Vec::new(),
            sphere_draws: Vec::new(),
            line_draws: Vec::new(),
            marker_first: 0,
            marker_count: 0,
        })
    }

    /// Set the framebuffer viewport in physical pixels; zero-sized updates are
    /// ignored (minimised window).
    ///
    /// This only stores the size used for `glViewport`, marker pixel sizes and
    /// the tiny-body floor. The projection aspect is [`Camera::aspect`] - keep
    /// it in sync with the viewport (`Camera::set_aspect_from_viewport`).
    pub fn resize(&mut self, width: u32, height: u32) {
        if width > 0 && height > 0 {
            self.width = width;
            self.height = height;
        }
    }

    /// The current viewport size in physical pixels.
    #[must_use]
    pub fn size(&self) -> (u32, u32) {
        (self.width, self.height)
    }

    /// The GL context this renderer draws through.
    #[must_use]
    pub fn gl(&self) -> &glow::Context {
        &self.gl
    }

    /// True after [`Self::destroy`] has run.
    #[must_use]
    pub fn is_destroyed(&self) -> bool {
        self.destroyed
    }

    /// Render one frame.
    ///
    /// Clears the colour + depth buffer, builds the frame on the CPU (floating
    /// origin applied), uploads the vertex buffer and issues the draw passes.
    /// Invalid camera input clears the frame and returns; individual invalid
    /// scene entries are skipped. See [`Scene::validate`] for diagnostics.
    pub fn draw(&mut self, scene: &Scene) {
        if self.destroyed || self.width == 0 || self.height == 0 {
            return;
        }
        self.clear();
        if scene.camera.validate().is_err() {
            return;
        }

        self.vertices.clear();
        self.sphere_draws.clear();
        self.line_draws.clear();
        self.marker_first = 0;
        self.marker_count = 0;

        self.build_frame(scene);
        if self.vertices.is_empty() {
            return;
        }
        self.upload();
        self.draw_frame(scene);
    }

    /// Delete GL resources. Idempotent; the renderer must not be used
    /// afterwards. Called by [`Drop`] as a safety net, so the GL context should
    /// still be current when the renderer is dropped.
    pub fn destroy(&mut self) {
        if self.destroyed {
            return;
        }
        self.destroyed = true;
        unsafe {
            self.gl.delete_program(self.color_program);
            self.gl.delete_program(self.sphere_program);
            self.gl.delete_buffer(self.vbo);
            self.gl.delete_vertex_array(self.vao);
        }
        self.vertices.clear();
        self.sphere_draws.clear();
        self.line_draws.clear();
    }

    /* ---------------------------------------------------------------- */
    /* Frame construction (CPU)                                          */
    /* ---------------------------------------------------------------- */

    fn build_frame(&mut self, scene: &Scene) {
        let view = crate::camera::CameraView::new(scene.camera);
        let focal_px = scene.camera.focal_px(f64::from(self.height));

        // Trails first (they are drawn after the impostor passes but the order
        // of the CPU buffer does not matter).
        self.push_trail(&view, &scene.history, HISTORY_COLOR, focal_px);
        self.push_trail(&view, &scene.prediction, PREDICTION_COLOR, focal_px);
        self.push_trail(
            &view,
            &scene.plan_prediction,
            PLAN_PREDICTION_COLOR,
            focal_px,
        );

        // Directional light: world space -> camera space, normalised.
        let mut light = view.direction_to_camera(scene.light_dir);
        let len = math::length(light);
        if len.is_finite() && len > 1e-12 {
            light = math::scale(light, 1.0 / len);
        } else {
            light = [0.0, 0.0, 1.0];
        }
        let light = [light[0] as f32, light[1] as f32, light[2] as f32];

        for body in &scene.bodies {
            self.push_body(&view, body, light, focal_px);
        }
        if let Some(ship) = &scene.ship {
            self.push_body(&view, ship, light, focal_px);
        }
        self.push_markers(&view, &scene.markers, focal_px);
    }

    /// Project one trail and append its decimated, camera-space line strips.
    fn push_trail(
        &mut self,
        view: &crate::camera::CameraView,
        points: &[Vec3],
        color: [f32; 4],
        focal_px: f64,
    ) {
        build_trail_geometry(
            view,
            points,
            color,
            focal_px,
            &mut self.vertices,
            &mut self.line_draws,
        );
    }

    /// Append one body's surface, atmosphere, ring and star-glow impostors.
    fn push_body(
        &mut self,
        view: &crate::camera::CameraView,
        body: &BodyInstance,
        light: [f32; 3],
        focal_px: f64,
    ) {
        if !math::is_finite(body.center) || !(body.radius.is_finite() && body.radius > 0.0) {
            return;
        }
        let center = view.world_to_camera(body.center);
        if !math::is_finite(center) || center[2] <= NEAR_Z {
            return;
        }
        let camera = view.camera();
        let fov_y = camera.fov_y_rad;
        let aspect = camera.aspect;

        // Tiny distant bodies get a ~2.5 px floor so planets are visible as
        // small dots; they render flat (emissive) like the legacy renderer.
        let mut radius = body.radius;
        let mut tiny = false;
        if focal_px.is_finite() && focal_px > 0.0 {
            let r_px = radius * focal_px / center[2];
            if r_px < MIN_BODY_PX {
                radius = (MIN_BODY_PX * center[2] / focal_px).max(radius);
                tiny = true;
            }
        }
        let emissive = body.kind == BodyKind::Star || tiny;
        let center_f32 = [center[0] as f32, center[1] as f32, center[2] as f32];
        let half = math::billboard_half_size(center, radius, fov_y, aspect);
        if let Some((first, count)) = self.push_quad(center, half, body.color) {
            self.push_sphere_draw(SphereDraw {
                first,
                count,
                center: center_f32,
                radius: radius as f32,
                color: body.color,
                light,
                kind: SphereKind::Surface { emissive },
            });
        }

        // Atmosphere shell: opaque raycast sphere in the translucent pass,
        // occluded by the planet, at the shell's real depth.
        if let Some(shell) = body.atmosphere_radius {
            if shell.is_finite() && shell > radius {
                let half = math::billboard_half_size(center, shell, fov_y, aspect);
                if let Some((first, count)) = self.push_quad(center, half, ATMOSPHERE_COLOR) {
                    self.push_sphere_draw(SphereDraw {
                        first,
                        count,
                        center: center_f32,
                        radius: shell as f32,
                        color: ATMOSPHERE_COLOR,
                        light,
                        kind: SphereKind::Atmosphere {
                            planet_radius: radius as f32,
                        },
                    });
                }
            }
        }

        // Planetary ring: raycast equatorial plane with procedural bands.
        if let Some(ring) = &body.ring {
            let pole = view.direction_to_camera(ring.pole);
            let pole_len = math::length(pole);
            if pole_len.is_finite() && pole_len > 1e-12 {
                let pole = math::scale(pole, 1.0 / pole_len);
                let half = math::billboard_half_size(center, ring.outer_radius, fov_y, aspect);
                if let Some((first, count)) = self.push_quad(center, half, ring.color) {
                    self.push_sphere_draw(SphereDraw {
                        first,
                        count,
                        center: center_f32,
                        radius: 0.0,
                        color: ring.color,
                        light,
                        kind: SphereKind::Ring {
                            inner: ring.inner_radius as f32,
                            outer: ring.outer_radius as f32,
                            pole: [pole[0] as f32, pole[1] as f32, pole[2] as f32],
                        },
                    });
                }
            }
        }

        // Additive star glow disc (legacy: radius 2.5 R, warm colour).
        if body.kind == BodyKind::Star {
            let glow_radius = radius * STAR_GLOW_SCALE;
            let half =
                math::billboard_half_size(center, glow_radius, fov_y, aspect).max(glow_radius);
            if let Some((first, count)) = self.push_quad(center, half, STAR_GLOW_COLOR) {
                self.push_sphere_draw(SphereDraw {
                    first,
                    count,
                    center: center_f32,
                    radius: glow_radius as f32,
                    color: STAR_GLOW_COLOR,
                    light,
                    kind: SphereKind::Glow,
                });
            }
        }
    }

    fn push_sphere_draw(&mut self, draw: SphereDraw) {
        if self.sphere_draws.len() < MAX_SPHERE_DRAWS {
            self.sphere_draws.push(draw);
        }
    }

    /// Append screen-space marker billboards (depth-tested quads).
    fn push_markers(
        &mut self,
        view: &crate::camera::CameraView,
        markers: &[Marker],
        focal_px: f64,
    ) {
        if !(focal_px.is_finite() && focal_px > 0.0) {
            return;
        }
        let first_slot = self.vertices.len();
        for marker in markers {
            if !math::is_finite(marker.pos) || !(marker.size_px.is_finite() && marker.size_px > 0.0)
            {
                continue;
            }
            let center = view.world_to_camera(marker.pos);
            if !math::is_finite(center) || center[2] <= NEAR_Z {
                continue;
            }
            let half = f64::from(marker.size_px) * 0.5 * center[2] / focal_px;
            if !(half.is_finite() && half > 0.0) {
                continue;
            }
            if self.push_quad(center, half, marker.color).is_none() {
                break; // vertex budget exhausted
            }
        }
        if self.vertices.len() > first_slot {
            self.marker_first = first_slot as i32;
            self.marker_count = (self.vertices.len() - first_slot) as i32;
        }
    }

    /// Append a camera-space billboard quad (two triangles, legacy corner
    /// order) and return its `(first, count)` vertex range.
    fn push_quad(&mut self, center: Vec3, half: f64, color: [f32; 4]) -> Option<(i32, i32)> {
        if !(half.is_finite() && half > 0.0) || !math::is_finite(center) {
            return None;
        }
        if self.vertices.len() + 6 > MAX_VERTICES {
            return None;
        }
        let first = self.vertices.len() as i32;
        let (cx, cy, cz) = (center[0], center[1], center[2]);
        let x0 = cx - half;
        let x1 = cx + half;
        let y0 = cy - half;
        let y1 = cy + half;
        for i in 0..6 {
            let sx = if i == 1 || i == 2 || i == 4 { x1 } else { x0 };
            let sy = if i == 2 || i == 4 || i == 5 { y1 } else { y0 };
            self.vertices.push(Vertex {
                pos: [sx as f32, sy as f32, cz as f32],
                rgba: color,
            });
        }
        Some((first, 6))
    }

    /* ---------------------------------------------------------------- */
    /* GL submission                                                     */
    /* ---------------------------------------------------------------- */

    fn clear(&self) {
        let gl = &self.gl;
        unsafe {
            gl.viewport(0, 0, self.width as i32, self.height as i32);
            gl.disable(glow::SCISSOR_TEST);
            gl.color_mask(true, true, true, true);
            gl.depth_mask(true);
            gl.clear_color(BACKGROUND[0], BACKGROUND[1], BACKGROUND[2], BACKGROUND[3]);
            gl.clear(glow::COLOR_BUFFER_BIT | glow::DEPTH_BUFFER_BIT);
        }
    }

    fn upload(&self) {
        let gl = &self.gl;
        unsafe {
            gl.bind_buffer(glow::ARRAY_BUFFER, Some(self.vbo));
            gl.buffer_data_u8_slice(
                glow::ARRAY_BUFFER,
                vertex_bytes(&self.vertices),
                glow::STREAM_DRAW,
            );
            gl.bind_buffer(glow::ARRAY_BUFFER, None);
        }
    }

    fn draw_frame(&self, scene: &Scene) {
        let gl = &self.gl;
        let frame = FrameUniforms::from_camera(&scene.camera);
        let color_uniforms = &self.color_uniforms;
        unsafe {
            gl.disable(glow::CULL_FACE);
            gl.enable(glow::DEPTH_TEST);
            gl.depth_func(glow::LESS);
            gl.enable(glow::BLEND);
            gl.blend_func(glow::SRC_ALPHA, glow::ONE_MINUS_SRC_ALPHA);
            gl.bind_vertex_array(Some(self.vao));

            // Pass 1: opaque surfaces, depth write on.
            gl.use_program(Some(self.sphere_program));
            gl.depth_mask(true);
            gl.disable(glow::BLEND);
            for draw in &self.sphere_draws {
                let SphereKind::Surface { emissive } = draw.kind else {
                    continue;
                };
                self.apply_sphere_uniforms(gl, draw, &frame, 0, if emissive { 1 } else { 0 });
                gl.draw_arrays(glow::TRIANGLES, draw.first, draw.count);
            }

            // Pass 2: atmosphere shells + rings at their real (raycast) depth.
            gl.enable(glow::BLEND);
            gl.blend_func(glow::SRC_ALPHA, glow::ONE_MINUS_SRC_ALPHA);
            gl.depth_mask(false);
            for draw in &self.sphere_draws {
                let glow = match draw.kind {
                    SphereKind::Atmosphere { .. } => 2,
                    SphereKind::Ring { .. } => 3,
                    _ => continue,
                };
                self.apply_sphere_uniforms(gl, draw, &frame, glow, 0);
                gl.draw_arrays(glow::TRIANGLES, draw.first, draw.count);
            }

            // Pass 3: trail line strips.
            gl.use_program(Some(self.color_program));
            gl.uniform_matrix_4_f32_slice(color_uniforms.proj.as_ref(), false, &frame.proj);
            gl.uniform_1_f32(color_uniforms.fcoef.as_ref(), frame.fcoef);
            gl.depth_mask(false);
            gl.blend_func(glow::SRC_ALPHA, glow::ONE_MINUS_SRC_ALPHA);
            for draw in &self.line_draws {
                gl.draw_arrays(glow::LINE_STRIP, draw.first, draw.count);
            }

            // Pass 4: markers, pulled one depth unit toward the camera so they
            // win against a coincident trail vertex.
            if self.marker_count > 0 {
                gl.enable(glow::POLYGON_OFFSET_FILL);
                gl.polygon_offset(-1.0, -1.0);
                gl.draw_arrays(glow::TRIANGLES, self.marker_first, self.marker_count);
                gl.disable(glow::POLYGON_OFFSET_FILL);
                gl.polygon_offset(0.0, 0.0);
            }

            // Pass 5: additive star glows.
            gl.use_program(Some(self.sphere_program));
            gl.blend_func(glow::SRC_ALPHA, glow::ONE);
            for draw in &self.sphere_draws {
                if !matches!(draw.kind, SphereKind::Glow) {
                    continue;
                }
                self.apply_sphere_uniforms(gl, draw, &frame, 1, 0);
                gl.draw_arrays(glow::TRIANGLES, draw.first, draw.count);
            }

            // Leave the state egui_glow's painter expects: no depth test,
            // standard blending, depth writes on, nothing bound.
            gl.depth_mask(true);
            gl.disable(glow::DEPTH_TEST);
            gl.enable(glow::BLEND);
            gl.blend_func(glow::SRC_ALPHA, glow::ONE_MINUS_SRC_ALPHA);
            gl.disable(glow::POLYGON_OFFSET_FILL);
            gl.polygon_offset(0.0, 0.0);
            gl.use_program(None);
            gl.bind_vertex_array(None);
            gl.bind_buffer(glow::ARRAY_BUFFER, None);
        }
    }

    fn apply_sphere_uniforms(
        &self,
        gl: &glow::Context,
        draw: &SphereDraw,
        frame: &FrameUniforms,
        glow_mode: i32,
        emissive: i32,
    ) {
        let u = &self.sphere_uniforms;
        unsafe {
            gl.uniform_matrix_4_f32_slice(u.proj.as_ref(), false, &frame.proj);
            gl.uniform_1_f32(u.fcoef.as_ref(), frame.fcoef);
            gl.uniform_1_f32(u.near.as_ref(), frame.near);
            gl.uniform_1_f32(u.far.as_ref(), frame.far);
            gl.uniform_3_f32(
                u.center.as_ref(),
                draw.center[0],
                draw.center[1],
                draw.center[2],
            );
            gl.uniform_1_f32(u.radius.as_ref(), draw.radius);
            gl.uniform_4_f32(
                u.color.as_ref(),
                draw.color[0],
                draw.color[1],
                draw.color[2],
                draw.color[3],
            );
            gl.uniform_3_f32(
                u.light.as_ref(),
                draw.light[0],
                draw.light[1],
                draw.light[2],
            );
            gl.uniform_1_i32(u.glow.as_ref(), glow_mode);
            gl.uniform_1_i32(u.emissive.as_ref(), emissive);
            match draw.kind {
                SphereKind::Atmosphere { planet_radius } => {
                    gl.uniform_1_f32(u.radius2.as_ref(), planet_radius);
                }
                SphereKind::Ring { inner, outer, pole } => {
                    gl.uniform_3_f32(u.pole.as_ref(), pole[0], pole[1], pole[2]);
                    gl.uniform_1_f32(u.rin.as_ref(), inner);
                    gl.uniform_1_f32(u.rout.as_ref(), outer);
                }
                SphereKind::Surface { .. } | SphereKind::Glow => {}
            }
        }
    }
}

impl Drop for Renderer {
    fn drop(&mut self) {
        self.destroy();
    }
}

/* -------------------------------------------------------------------- */
/* Helpers                                                              */
/* -------------------------------------------------------------------- */

/// View a slice of POD vertices as bytes for `glBufferData`.
fn vertex_bytes(vertices: &[Vertex]) -> &[u8] {
    // SAFETY: `Vertex` is `#[repr(C)]` with only `f32` fields (no padding, no
    // invalid bit patterns), and the returned slice aliases `vertices`
    // immutably for the same lifetime. `glow` copies the bytes during the
    // call (`STREAM_DRAW`), so the strict `u8` aliasing rules are satisfied.
    unsafe {
        std::slice::from_raw_parts(
            vertices.as_ptr().cast::<u8>(),
            std::mem::size_of_val(vertices),
        )
    }
}

fn compile_shader(
    gl: &glow::Context,
    stage_name: &'static str,
    stage: u32,
    source: &str,
) -> Result<glow::Shader, RendererError> {
    unsafe {
        let shader = gl.create_shader(stage).map_err(RendererError::Gl)?;
        gl.shader_source(shader, source);
        gl.compile_shader(shader);
        if !gl.get_shader_compile_status(shader) {
            let log = gl.get_shader_info_log(shader);
            gl.delete_shader(shader);
            return Err(RendererError::ShaderCompile {
                stage: stage_name,
                log,
            });
        }
        Ok(shader)
    }
}

fn link_program(
    gl: &glow::Context,
    name: &'static str,
    vertex_src: &str,
    fragment_src: &str,
) -> Result<glow::Program, RendererError> {
    let vertex = compile_shader(gl, "vertex", glow::VERTEX_SHADER, vertex_src)?;
    let fragment = match compile_shader(gl, "fragment", glow::FRAGMENT_SHADER, fragment_src) {
        Ok(shader) => shader,
        Err(err) => {
            unsafe { gl.delete_shader(vertex) };
            return Err(err);
        }
    };
    let program = match unsafe { gl.create_program() } {
        Ok(program) => program,
        Err(err) => {
            unsafe {
                gl.delete_shader(vertex);
                gl.delete_shader(fragment);
            }
            return Err(RendererError::Gl(err));
        }
    };
    unsafe {
        gl.attach_shader(program, vertex);
        gl.attach_shader(program, fragment);
        gl.link_program(program);
        gl.detach_shader(program, vertex);
        gl.detach_shader(program, fragment);
        gl.delete_shader(vertex);
        gl.delete_shader(fragment);
        if !gl.get_program_link_status(program) {
            let log = gl.get_program_info_log(program);
            gl.delete_program(program);
            return Err(RendererError::ProgramLink { program: name, log });
        }
    }
    Ok(program)
}

/// Append the CPU geometry for one trail: a C¹ Catmull-Rom curve through the
/// samples, adaptively subdivided in screen space, then decimated to at most
/// ~1 px spacing.
///
/// The renderer receives only positions (clients are not required to ship
/// velocities), so a centripetal-ish Catmull-Rom is used as the C¹ interpolant:
/// for a segment `p1..p2` the tangents are `(p2−p0)/2` and `(p3−p1)/2`.  The
/// curve is converted to cubic Bézier form and split recursively while its
/// screen chord is longer than [`TRAIL_MAX_SEGMENT_PX`] or the midpoint sags
/// more than [`TRAIL_MAX_CHORD_PX`] from the chord.  This is the piece that
/// makes the coarse (formerly 600 s) prediction samples read as a curve at any
/// zoom instead of a chain of long straight segments.
///
/// This is deliberately a pure function (no GL, no `Renderer`) so the trail
/// projection can be unit-tested headlessly: the renderer's only job is to
/// upload and draw what this produces. World positions are `f64`; every stored
/// vertex is the **camera-relative** `f32` position (floating origin applied by
/// [`crate::camera::CameraView`]).
///
/// A strip starts at the first usable sample and is broken when the path goes
/// behind the camera or contains a non-finite sample (a line crossing the
/// camera plane would otherwise sweep across the whole screen).
fn build_trail_geometry(
    view: &crate::camera::CameraView,
    points: &[Vec3],
    color: [f32; 4],
    focal_px: f64,
    vertices: &mut Vec<Vertex>,
    draws: &mut Vec<LineDraw>,
) {
    if points.len() < 2 || !(focal_px.is_finite() && focal_px > 0.0) {
        return;
    }
    let mut strip: Vec<Vec3> = Vec::new();
    for point in points {
        if !math::is_finite(*point) {
            emit_trail_strip(view, &strip, color, focal_px, vertices, draws);
            strip.clear();
            continue;
        }
        let cam = view.world_to_camera(*point);
        if !math::is_finite(cam) || cam[2] <= NEAR_Z {
            // Behind the camera: break the strip so the line does not wrap
            // around the horizon.
            emit_trail_strip(view, &strip, color, focal_px, vertices, draws);
            strip.clear();
            continue;
        }
        strip.push(*point);
    }
    emit_trail_strip(view, &strip, color, focal_px, vertices, draws);
}

/// Project one world point to `(screen_x, screen_y, camera_position)`, or
/// `None` when it is behind/at the camera plane or non-finite.
fn project_trail_point(
    view: &crate::camera::CameraView,
    point: Vec3,
    focal_px: f64,
) -> Option<((f64, f64), Vec3)> {
    if !math::is_finite(point) {
        return None;
    }
    let cam = view.world_to_camera(point);
    if !math::is_finite(cam) || cam[2] <= NEAR_Z {
        return None;
    }
    Some((
        (cam[0] / cam[2] * focal_px, cam[1] / cam[2] * focal_px),
        cam,
    ))
}

fn lerp3(a: Vec3, b: Vec3, t: f64) -> Vec3 {
    math::add(a, math::scale(math::sub(b, a), t))
}

/// Convert a Catmull-Rom segment (`p0,p1,p2,p3`) to cubic Bézier controls
/// `[b0,b1,b2,b3]` from `p1` to `p2`.
fn catmull_rom_to_bezier(p0: Vec3, p1: Vec3, p2: Vec3, p3: Vec3) -> [Vec3; 4] {
    let m1 = math::scale(math::sub(p2, p0), 0.5);
    let m2 = math::scale(math::sub(p3, p1), 0.5);
    [
        p1,
        math::add(p1, math::scale(m1, 1.0 / 3.0)),
        math::sub(p2, math::scale(m2, 1.0 / 3.0)),
        p2,
    ]
}

fn bezier_point(b: &[Vec3; 4], t: f64) -> Vec3 {
    let ab = lerp3(b[0], b[1], t);
    let bc = lerp3(b[1], b[2], t);
    let cd = lerp3(b[2], b[3], t);
    let abc = lerp3(ab, bc, t);
    let bcd = lerp3(bc, cd, t);
    lerp3(abc, bcd, t)
}

/// De Casteljau split at t = 0.5.
fn split_bezier(b: &[Vec3; 4]) -> ([Vec3; 4], [Vec3; 4]) {
    let p01 = lerp3(b[0], b[1], 0.5);
    let p12 = lerp3(b[1], b[2], 0.5);
    let p23 = lerp3(b[2], b[3], 0.5);
    let p012 = lerp3(p01, p12, 0.5);
    let p123 = lerp3(p12, p23, 0.5);
    let mid = lerp3(p012, p123, 0.5);
    ([b[0], p01, p012, mid], [mid, p123, p23, b[3]])
}

/// Emit one contiguous front-of-camera strip as a subdivided curve.
fn emit_trail_strip(
    view: &crate::camera::CameraView,
    strip: &[Vec3],
    color: [f32; 4],
    focal_px: f64,
    vertices: &mut Vec<Vertex>,
    draws: &mut Vec<LineDraw>,
) {
    if strip.len() < 2 {
        return;
    }
    let start = vertices.len();
    let Some((screen, cam)) = project_trail_point(view, strip[0], focal_px) else {
        return;
    };
    if !emit_trail_vertex(vertices, cam, color) {
        return;
    }
    let mut state = TrailState {
        last_screen: Some(screen),
    };
    for i in 0..strip.len() - 1 {
        let p0 = strip[i.saturating_sub(1)];
        let p1 = strip[i];
        let p2 = strip[i + 1];
        let p3 = strip[(i + 2).min(strip.len() - 1)];
        let control = catmull_rom_to_bezier(p0, p1, p2, p3);
        emit_trail_bezier(view, &control, focal_px, 0, color, vertices, &mut state);
    }
    if vertices.len().saturating_sub(start) >= 2 {
        flush_strip(vertices, draws, Some(start));
    }
}

struct TrailState {
    last_screen: Option<(f64, f64)>,
}

fn emit_trail_vertex(vertices: &mut Vec<Vertex>, cam: Vec3, color: [f32; 4]) -> bool {
    if vertices.len() >= MAX_VERTICES {
        return false;
    }
    vertices.push(Vertex {
        pos: [cam[0] as f32, cam[1] as f32, cam[2] as f32],
        rgba: color,
    });
    true
}

fn emit_trail_screen_point(
    view: &crate::camera::CameraView,
    point: Vec3,
    color: [f32; 4],
    focal_px: f64,
    vertices: &mut Vec<Vertex>,
    state: &mut TrailState,
) {
    let Some((screen, cam)) = project_trail_point(view, point, focal_px) else {
        return;
    };
    if let Some((lx, ly)) = state.last_screen {
        if (screen.0 - lx).abs() < DECIMATE_PX && (screen.1 - ly).abs() < DECIMATE_PX {
            return;
        }
    }
    if emit_trail_vertex(vertices, cam, color) {
        state.last_screen = Some(screen);
    }
}

fn emit_trail_bezier(
    view: &crate::camera::CameraView,
    control: &[Vec3; 4],
    focal_px: f64,
    depth: u8,
    color: [f32; 4],
    vertices: &mut Vec<Vertex>,
    state: &mut TrailState,
) {
    let Some((s0, _)) = project_trail_point(view, control[0], focal_px) else {
        return;
    };
    let Some((s3, _)) = project_trail_point(view, control[3], focal_px) else {
        return;
    };
    let chord = ((s3.0 - s0.0).powi(2) + (s3.1 - s0.1).powi(2)).sqrt();
    let mid = bezier_point(control, 0.5);
    let deviation = project_trail_point(view, mid, focal_px).map_or(0.0, |(sm, _)| {
        let cx = 0.5 * (s0.0 + s3.0);
        let cy = 0.5 * (s0.1 + s3.1);
        ((sm.0 - cx).powi(2) + (sm.1 - cy).powi(2)).sqrt()
    });
    if depth < TRAIL_MAX_DEPTH && (chord > TRAIL_MAX_SEGMENT_PX || deviation > TRAIL_MAX_CHORD_PX) {
        let (left, right) = split_bezier(control);
        emit_trail_bezier(view, &left, focal_px, depth + 1, color, vertices, state);
        emit_trail_bezier(view, &right, focal_px, depth + 1, color, vertices, state);
    } else {
        emit_trail_screen_point(view, control[3], color, focal_px, vertices, state);
    }
}

/// Close the current line strip into a draw command, if it has >= 2 vertices.
fn flush_strip(vertices: &[Vertex], draws: &mut Vec<LineDraw>, start: Option<usize>) {
    let Some(first) = start else {
        return;
    };
    let count = vertices.len().saturating_sub(first);
    if count < 2 || draws.len() >= MAX_LINE_DRAWS {
        return;
    }
    draws.push(LineDraw {
        first: first as i32,
        count: count as i32,
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::camera::{Camera, CameraView, OrbitCamera};
    use crate::scene::HISTORY_COLOR;

    const TARGET: Vec3 = [1.496e11, 3.2e10, -1.1e10];

    /// Camera like the app's in-game view: Earth-centred target, 7e7 m orbit
    /// distance, 45 deg fov, 2560x1600 viewport, log depth.
    fn app_like_camera() -> Camera {
        let orbit = OrbitCamera {
            target: TARGET,
            distance: 7.0e7,
            ..OrbitCamera::default()
        };
        orbit.to_camera(45.0_f64.to_radians(), 2560.0 / 1600.0, 1.0e-3, 1.0e17, true)
    }

    fn screen_radius(vertex: &Vertex, focal_px: f64) -> f64 {
        let x = f64::from(vertex.pos[0]);
        let y = f64::from(vertex.pos[1]);
        let z = f64::from(vertex.pos[2]);
        (x * x + y * y).sqrt() / z * focal_px
    }

    #[test]
    fn synthetic_leo_orbit_trail_is_a_ring_not_a_line() {
        let camera = app_like_camera();
        let view = CameraView::new(camera);
        let focal_px = camera.focal_px(1600.0);
        let basis = view.basis();

        // A closed 1000-point orbit of LEO radius around the camera target,
        // lying in the plane perpendicular to the view direction (so it
        // projects to a circle of predictable radius on screen).
        let orbit_radius = 6.771e6;
        let mut points = Vec::with_capacity(1001);
        for i in 0..1000 {
            let theta = std::f64::consts::TAU * f64::from(i) / 1000.0;
            let offset = math::add(
                math::scale(basis.right, orbit_radius * theta.cos()),
                math::scale(basis.up, orbit_radius * theta.sin()),
            );
            points.push(math::add(TARGET, offset));
        }
        points.push(points[0]); // close the ring

        let mut vertices = Vec::new();
        let mut draws = Vec::new();
        build_trail_geometry(
            &view,
            &points,
            HISTORY_COLOR,
            focal_px,
            &mut vertices,
            &mut draws,
        );

        // One strip containing the whole orbit (the model is closed). The
        // ~1 px decimation may merge a few sub-pixel chords, so allow a small
        // reduction - but never a collapse into a straight line.
        assert_eq!(draws.len(), 1, "expected one closed line strip");
        assert_eq!(draws[0].first, 0);
        assert_eq!(draws[0].count as usize, vertices.len());
        assert!(
            vertices.len() >= 800,
            "closed orbit should keep most samples, got {}",
            vertices.len()
        );

        // Camera-relative f32 upload: ~7e7 m magnitudes, not the 1.5e11 m HCI
        // absolute position (which would quantise to kilometres).
        for vertex in &vertices {
            let magnitude = math::length([
                f64::from(vertex.pos[0]),
                f64::from(vertex.pos[1]),
                f64::from(vertex.pos[2]),
            ]);
            assert!(
                magnitude < 2.0e8,
                "trail vertex should be camera-relative, got {magnitude} m"
            );
        }

        // Every sample lands on the expected screen circle (within 1 %) and no
        // consecutive pair jumps across the screen: this is the regression for
        // "one long straight line" caused by bad vertex/draw bookkeeping.
        let distance = math::length(math::sub(camera.target, camera.eye));
        let expected_r_px = orbit_radius * focal_px / distance;
        let width = 2560.0;
        let height = 1600.0;
        for vertex in &vertices {
            let r = screen_radius(vertex, focal_px);
            assert!(
                (r - expected_r_px).abs() / expected_r_px < 0.01,
                "ring sample at {r} px, expected {expected_r_px} px"
            );
            let sx = width * 0.5 + f64::from(vertex.pos[0]) / f64::from(vertex.pos[2]) * focal_px;
            let sy = height * 0.5 - f64::from(vertex.pos[1]) / f64::from(vertex.pos[2]) * focal_px;
            assert!(sx.is_finite() && sy.is_finite());
        }
        for pair in vertices.windows(2) {
            let gap = math::length([
                f64::from(pair[0].pos[0] - pair[1].pos[0]),
                f64::from(pair[0].pos[1] - pair[1].pos[1]),
                f64::from(pair[0].pos[2] - pair[1].pos[2]),
            ]) / distance
                * focal_px;
            assert!(
                gap < 3.0,
                "consecutive ring samples {gap} px apart (expected ~1.2 px chords)"
            );
        }
    }

    #[test]
    fn coarse_orbit_samples_are_smoothed_into_short_screen_segments() {
        // 12 samples for a full orbit is what the live prediction used to look
        // like at 600 s in LEO.  Screen-space adaptive Catmull-Rom subdivision
        // must turn that polygon into short, curved segments.
        let camera = app_like_camera();
        let view = CameraView::new(camera);
        let focal_px = camera.focal_px(1600.0);
        let basis = view.basis();
        let orbit_radius = 6.771e6;
        let mut points = Vec::new();
        for i in 0..12 {
            let theta = std::f64::consts::TAU * f64::from(i) / 12.0;
            let offset = math::add(
                math::scale(basis.right, orbit_radius * theta.cos()),
                math::scale(basis.up, orbit_radius * theta.sin()),
            );
            points.push(math::add(TARGET, offset));
        }
        points.push(points[0]);

        let mut vertices = Vec::new();
        let mut draws = Vec::new();
        build_trail_geometry(
            &view,
            &points,
            PREDICTION_COLOR,
            focal_px,
            &mut vertices,
            &mut draws,
        );
        assert_eq!(draws.len(), 1);
        assert!(
            vertices.len() > points.len(),
            "adaptive subdivision should add vertices, got {}",
            vertices.len()
        );
        for pair in vertices.windows(2) {
            let a = (
                f64::from(pair[0].pos[0]) / f64::from(pair[0].pos[2]) * focal_px,
                f64::from(pair[0].pos[1]) / f64::from(pair[0].pos[2]) * focal_px,
            );
            let b = (
                f64::from(pair[1].pos[0]) / f64::from(pair[1].pos[2]) * focal_px,
                f64::from(pair[1].pos[1]) / f64::from(pair[1].pos[2]) * focal_px,
            );
            let gap = ((a.0 - b.0).powi(2) + (a.1 - b.1).powi(2)).sqrt();
            assert!(
                gap <= TRAIL_MAX_SEGMENT_PX * 1.5,
                "coarse orbit emitted a {gap:.1} px straight segment"
            );
        }
    }

    #[test]
    fn trail_splits_at_the_camera_plane_and_on_invalid_samples() {
        let camera = app_like_camera();
        let view = CameraView::new(camera);
        let focal_px = camera.focal_px(1600.0);
        let forward = view.basis().forward;
        let eye = camera.eye;

        // A path that crosses the camera plane: behind, front, front, behind.
        // The two front samples get a lateral offset so they are not decimated
        // into the same screen pixel (a purely radial path is 0 px wide).
        let right = view.basis().right;
        let points = vec![
            math::add(eye, math::scale(forward, -10.0)),
            math::add(
                math::add(eye, math::scale(forward, 10.0)),
                math::scale(right, -5.0),
            ),
            math::add(
                math::add(eye, math::scale(forward, 20.0)),
                math::scale(right, 5.0),
            ),
            math::add(eye, math::scale(forward, -30.0)),
        ];
        let mut vertices = Vec::new();
        let mut draws = Vec::new();
        build_trail_geometry(
            &view,
            &points,
            HISTORY_COLOR,
            focal_px,
            &mut vertices,
            &mut draws,
        );
        assert_eq!(
            draws.len(),
            1,
            "only the two on-screen samples form a strip"
        );
        assert!(
            draws[0].count >= 2,
            "smooth strip needs at least two vertices"
        );
        assert!(vertices.iter().all(|v| f64::from(v.pos[2]) > 0.0));

        // A non-finite sample in the middle also breaks the strip.
        let points = vec![
            math::add(TARGET, [1.0e6, 0.0, 0.0]),
            math::add(TARGET, [1.1e6, 0.0, 0.0]),
            [f64::NAN, 0.0, 0.0],
            math::add(TARGET, [1.2e6, 0.0, 0.0]),
            math::add(TARGET, [1.3e6, 0.0, 0.0]),
        ];
        let mut vertices = Vec::new();
        let mut draws = Vec::new();
        build_trail_geometry(
            &view,
            &points,
            HISTORY_COLOR,
            focal_px,
            &mut vertices,
            &mut draws,
        );
        assert_eq!(draws.len(), 2);
        assert!(draws[0].count >= 2);
        assert!(draws[1].count >= 2);
        assert!(vertices.len() >= 4);
    }

    #[test]
    fn trail_decimation_keeps_screen_spacing_but_not_duplicate_samples() {
        let camera = app_like_camera();
        let view = CameraView::new(camera);
        let focal_px = camera.focal_px(1600.0);
        let orbit_radius = 6.771e6;

        // 1000 samples on a ring whose on-screen circumference is ~1200 px:
        // ~1.2 px chords, so decimation must keep most but may merge sub-pixel
        // steps - it must never drop the closed shape.
        let mut points = Vec::new();
        for i in 0..1000 {
            let theta = std::f64::consts::TAU * f64::from(i) / 1000.0;
            points.push(math::add(
                TARGET,
                [orbit_radius * theta.cos(), orbit_radius * theta.sin(), 0.0],
            ));
        }
        points.push(points[0]);
        let mut vertices = Vec::new();
        let mut draws = Vec::new();
        build_trail_geometry(
            &view,
            &points,
            HISTORY_COLOR,
            focal_px,
            &mut vertices,
            &mut draws,
        );
        assert_eq!(draws.len(), 1);
        assert!(
            vertices.len() >= 200,
            "ring should survive decimation, got {} vertices",
            vertices.len()
        );
        // No giant screen jump: decimation may merge sub-pixel steps, but never
        // emits a long straight segment.
        let distance = math::length(math::sub(camera.target, camera.eye));
        for pair in vertices.windows(2) {
            let gap = math::length([
                f64::from(pair[0].pos[0] - pair[1].pos[0]),
                f64::from(pair[0].pos[1] - pair[1].pos[1]),
                f64::from(pair[0].pos[2] - pair[1].pos[2]),
            ]) / distance
                * focal_px;
            assert!(gap < 3.0, "decimated ring jump of {gap} px");
        }

        // 1000 nearly identical samples (sub-pixel motion) collapse to one
        // vertex and therefore produce no line strip at all.
        let mut points = Vec::new();
        for i in 0..1000 {
            points.push(math::add(TARGET, [100.0 + f64::from(i) * 0.1, 0.0, 0.0]));
        }
        let mut vertices = Vec::new();
        let mut draws = Vec::new();
        build_trail_geometry(
            &view,
            &points,
            HISTORY_COLOR,
            focal_px,
            &mut vertices,
            &mut draws,
        );
        assert_eq!(vertices.len(), 1);
        assert!(draws.is_empty());
    }
}
