#ifndef GL_H
#define GL_H

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <GL/gl.h>

#include "camera.h"

/* OpenGL 3.3 core renderer for the game viewport.  Scene geometry is
 * transformed to camera space on the CPU (double precision, the basis is
 * computed once per frame) and rasterised on the GPU from a single dynamic
 * VBO.  A logarithmic depth mapping gives the depth buffer uniform relative
 * precision from ~1 m out to 1e17 m, so the 500 m .. 1e16 m camera range
 * never z-fights and the GPU depth buffer does all occlusion (trails behind
 * planets, planets behind planets). */

#define GLR_MAX_VERTS (1 << 20)   /* per-frame dynamic vertex budget (~28 MB) */
#define GLR_MAX_CMDS  4096        /* per-phase draw-command budget */

typedef struct {
    float x, y, z;   /* camera space (metres; right, up, forward from eye) */
    float r, g, b, a;
} GLrVtx3;                         /* 28 B: colour-program + sphere vertices */

typedef struct {
    float x, y, u, v;              /* screen px + texture uv (text quads) */
} GLrVtx2;                         /* 16 B */

/* Camera snapshot: eye + basis + focal length (px), precomputed once per
 * frame so the per-point trail loop is pure dot products. */
typedef struct {
    double ex, ey, ez;
    double rx, ry, rz;
    double ux, uy, uz;
    double fx, fy, fz;
    double focal;
    int winw, winh;
} GLrCam;

typedef struct {
    int prog;        /* 0 = colour (3D or 2D), 1 = sphere impostor, 2 = text */
    GLenum prim;     /* GL_LINE_STRIP / GL_LINES / GL_TRIANGLES */
    int first, count;
    /* sphere impostor uniforms */
    float center[3], radius, color[4], light[3];
    float radius2;   /* inner (planet) radius for the atmosphere shell mode */
    int emissive, glow;
    /* surface texture (glow 0 opaque sphere): GL texture + camera->body-fixed
     * rotation (equirectangular mapping).  tex == 0 -> flat colour.  The mip
     * level is derived per-pixel in the shader from SEAM-SAFE gradient
     * vectors computed from the smooth body-fixed normal (see sphere.fs), so
     * the centre stays sharp and the longitude seam never shows a blur band. */
    GLuint tex;
    float texmat[9];
    int has_tex;
    /* ring mode (glow 3): pole (camera-space ring normal) + inner/outer radii
     * as multiples of `radius`. */
    float pole[3];
    float rin, rout;
    /* text payload (surface freed after the 2D flush) */
    SDL_Surface *text;
    int tx, ty;
} GLrCmd;

typedef struct {
    SDL_GLContext ctx;
    int winw, winh;
    int msaa;                  /* samples > 1 when multisampling is active */

    GLuint prog_color, prog_sphere, prog_tex;
    GLuint vao_color, vao_sphere, vao_tex;
    GLuint vbo3, vbo2c, vbo2t;

    GLrVtx3 *cpu3;      /* 3D content: trail strips + sphere quads */
    int n3, cap3;
    GLrVtx3 *cpu2c;     /* 2D overlay colour content: lines / rects / rings */
    int n2c, cap2c;
    GLrVtx2 *cpu2t;     /* 2D overlay text quads */
    int n2t, cap2t;

    GLint u_color_proj, u_color_fcoef;
    GLint u_sphere_proj, u_sphere_fcoef, u_sphere_center, u_sphere_radius,
          u_sphere_color, u_sphere_light, u_sphere_emissive, u_sphere_glow,
          u_sphere_radius2;
    GLint u_sphere_tex, u_sphere_has_tex, u_sphere_texrot;
    GLint u_sphere_pole, u_sphere_rin, u_sphere_rout;
    GLint u_tex_proj, u_tex_tint, u_tex_sampler;

    GLrCmd cmds3[GLR_MAX_CMDS];
    int n_cmds3;
    GLrCmd cmds2[GLR_MAX_CMDS];
    int n_cmds2;

    float proj3[16];   /* column-major perspective (camera space -> NDC) */
    float ortho[16];   /* column-major ortho (px -> NDC, y down) */
    float fcoef;       /* log-depth coefficient: 2/log2(1+GLR_FAR) */
} GLRenderer;

#define GLR_FAR 1e17

/* Call BEFORE SDL_CreateWindow: request a GL 3.3 core, double-buffered,
 * 24-bit depth context (4x MSAA, falling back to no MSAA). */
int glr_prepare(void);

/* Create the context on `win` (must have been created with SDL_WINDOW_OPENGL)
 * and compile the shader programs.  1 on success, 0 on failure. */
int glr_init(GLRenderer *r, SDL_Window *win);
void glr_destroy(GLRenderer *r);

void glr_viewport(GLRenderer *r, int winw, int winh);

/* -- 3D pass -------------------------------------------------------- */

/* Clear and set the 3D projection state for this frame. */
void glr_begin_3d(GLRenderer *r, const GLrCam *c);

/* Register a camera-space line strip (vertices already in cpu3, e.g. filled
 * directly through the glr->cpu3/n3 fields). */
void glr_line3_range(GLRenderer *r, int first, int count);

/* Lit sphere impostor (billboard + raycast) at camera-space centre.  `radius`
 * is the true sphere radius (used by the fragment raycast); `size` is the
 * billboard half-size (>= radius, sized to cover the screen at close zoom).
 * `tex` != 0 textures the sphere with the equirectangular map (DXT) using the
 * camera->body-fixed rotation `texmat` (9 floats, column-major); tex == 0
 * keeps the flat `color`.  The mip level is derived per-pixel in the shader
 * from seam-safe gradient vectors (see sphere.fs).  Plus the additive glow
 * disc used for stars. */
void glr_sphere(GLRenderer *r, float cx, float cy, float cz, float radius,
                float size, const float color[4], const float light[3],
                int emissive, GLuint tex, const float texmat[9]);
void glr_atmo(GLRenderer *r, float cx, float cy, float cz,
              float planet_radius, float shell_radius, float billboard_size,
              const float color[4], const float light[3]);
/* Planetary ring (Saturn): an annulus in the equatorial plane (normal `pole`,
 * camera space) from `rin`*radius to `rout`*radius, textured with the radial
 * strip `tex` (u = radius fraction, alpha = gaps).  Drawn as a raycast plane
 * in the translucent pass (glow 3), depth-tested against the opaque planets. */
void glr_ring(GLRenderer *r, float cx, float cy, float cz, float radius,
              float size, const float pole[3], float rin, float rout,
              GLuint tex, const float color[4], const float light[3]);
void glr_glow(GLRenderer *r, float cx, float cy, float cz, float radius,
              float size, const float color[4]);

/* Draw every queued 3D command, then switch to the 2D overlay state. */
void glr_flush_3d(GLRenderer *r);

/* -- 2D overlay pass (screen pixels) -------------------------------- */

void glr_line2(GLRenderer *r, float x0, float y0, float x1, float y1,
               float rr, float gg, float bb, float aa);
void glr_rect2(GLRenderer *r, float x, float y, float w, float h,
               float rr, float gg, float bb, float aa);
void glr_ring2(GLRenderer *r, float cx, float cy, float rad,
               float rr, float gg, float bb, float aa);
void glr_text(GLRenderer *r, TTF_Font *font, int x, int y, SDL_Color c,
              const char *fmt, ...);

/* Draw every queued 2D command. */
void glr_flush_2d(GLRenderer *r);

void glr_swap(GLRenderer *r, SDL_Window *win);

/* Read the back buffer and save it as a BMP (used by --screenshot). */
void glr_screenshot(GLRenderer *r, const char *path);

/* Build a GLrCam from the game Camera (eye + basis + focal). */
void glr_cam_build(GLrCam *g, const Camera *cam);

#endif
