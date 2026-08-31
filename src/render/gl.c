#include "gl.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_load.h"
#include "vfs.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ */
/* Shaders                                                            */
/*                                                                     */
/* The GLSL sources live in shaders (as *.glsl files) and are packed   */
/* into res00.dat under the SAME paths ("shaders/color.vs" etc.) by    */
/* tools/mkpak.sh.  They are read through the VFS at init: the packed  */
/* (obfuscated) copy first, then the loose files on disk (dev/test     */
/* fallback).  Nothing is embedded in the binary.                      */
/* ------------------------------------------------------------------ */

static char *read_shader(const char *name) {
    unsigned char *buf = NULL;
    size_t len = 0;
    char path[64];
    snprintf(path, sizeof(path), "shaders/%s", name);
    if (!vfs_read(path, &buf, &len)) {
        fprintf(stderr, "GL: shader %s not found (pack or disk)\n", path);
        return NULL;
    }
    return (char *)buf;
}

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(sh, sizeof(log), NULL, log);
        fprintf(stderr, "GL shader compile failed: %s\n", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static GLuint link_program(const char *vs, const char *fs) {
    GLuint v = compile_shader(GL_VERTEX_SHADER, vs);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        fprintf(stderr, "GL program link failed: %s\n", log);
        return 0;
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

/* Load both shader sources through the VFS (packed res00.dat first, then the
 * loose shaders/ files), link the program and free the sources. */
static GLuint link_shader_program(const char *vs_name, const char *fs_name) {
    char *vs = read_shader(vs_name);
    char *fs = read_shader(fs_name);
    if (!vs || !fs) {
        free(vs);
        free(fs);
        return 0;
    }
    GLuint p = link_program(vs, fs);
    free(vs);
    free(fs);
    return p;
}

/* ------------------------------------------------------------------ */
/* Setup / teardown                                                   */
/* ------------------------------------------------------------------ */

int glr_prepare(void) {
    /* A GL 3.3 core context with a 24-bit depth buffer; 4x MSAA is best
     * effort (glr_init retries without it if the context fails). */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 4);
    return 1;
}

int glr_init(GLRenderer *r, SDL_Window *win) {
    memset(r, 0, sizeof(*r));
    r->ctx = SDL_GL_CreateContext(win);
    if (!r->ctx) {
        /* Retry without multisampling (some drivers/GLX visuals reject it). */
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);
        r->ctx = SDL_GL_CreateContext(win);
        if (!r->ctx) {
            fprintf(stderr, "GL: SDL_GL_CreateContext failed: %s\n",
                    SDL_GetError());
            return 0;
        }
    }
    SDL_GL_GetDrawableSize(win, &r->winw, &r->winh);
    SDL_GL_SetSwapInterval(1);

    /* Windows: load the GL 1.2+/2.x/3.x entry points (opengl32.dll exports
     * only GL 1.1).  No-op on Linux where GL_GLEXT_PROTOTYPES links them. */
    if (!gl_load()) {
        fprintf(stderr, "GL: could not load GL 1.2+ entry points\n");
        return 0;
    }

    r->prog_color = link_shader_program("color.vs", "color.fs");
    r->prog_sphere = link_shader_program("sphere.vs", "sphere.fs");
    r->prog_tex = link_shader_program("tex.vs", "tex.fs");
    if (!r->prog_color || !r->prog_sphere || !r->prog_tex) return 0;

    r->u_color_proj = glGetUniformLocation(r->prog_color, "u_proj");
    r->u_color_fcoef = glGetUniformLocation(r->prog_color, "u_fcoef");
    r->u_sphere_proj = glGetUniformLocation(r->prog_sphere, "u_proj");
    r->u_sphere_fcoef = glGetUniformLocation(r->prog_sphere, "u_fcoef");
    r->u_sphere_center = glGetUniformLocation(r->prog_sphere, "u_center");
    r->u_sphere_radius = glGetUniformLocation(r->prog_sphere, "u_radius");
    r->u_sphere_color = glGetUniformLocation(r->prog_sphere, "u_color");
    r->u_sphere_light = glGetUniformLocation(r->prog_sphere, "u_light");
    r->u_sphere_emissive = glGetUniformLocation(r->prog_sphere, "u_emissive");
    r->u_sphere_glow = glGetUniformLocation(r->prog_sphere, "u_glow");
    r->u_sphere_radius2 = glGetUniformLocation(r->prog_sphere, "u_radius2");
    r->u_sphere_tex = glGetUniformLocation(r->prog_sphere, "u_tex");
    r->u_sphere_has_tex = glGetUniformLocation(r->prog_sphere, "u_has_tex");
    r->u_sphere_texrot = glGetUniformLocation(r->prog_sphere, "u_texrot");
    r->u_sphere_pole = glGetUniformLocation(r->prog_sphere, "u_pole");
    r->u_sphere_rin = glGetUniformLocation(r->prog_sphere, "u_rin");
    r->u_sphere_rout = glGetUniformLocation(r->prog_sphere, "u_rout");
    r->u_tex_proj = glGetUniformLocation(r->prog_tex, "u_proj");
    r->u_tex_tint = glGetUniformLocation(r->prog_tex, "u_tint");
    r->u_tex_sampler = glGetUniformLocation(r->prog_tex, "u_tex");

    glGenVertexArrays(1, &r->vao_color);
    glGenVertexArrays(1, &r->vao_sphere);
    glGenVertexArrays(1, &r->vao_tex);
    glGenBuffers(1, &r->vbo3);
    glGenBuffers(1, &r->vbo2c);
    glGenBuffers(1, &r->vbo2t);

    /* colour layout: pos3 (offset 0) + rgba4 (offset 12), stride 28 */
    glBindVertexArray(r->vao_color);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo3);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(GLrVtx3),
                          (const void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(GLrVtx3),
                          (const void *)offsetof(GLrVtx3, r));

    /* sphere layout: pos3 only */
    glBindVertexArray(r->vao_sphere);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo3);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(GLrVtx3),
                          (const void *)0);

    /* text layout: pos2 (offset 0) + uv2 (offset 8), stride 16 */
    glBindVertexArray(r->vao_tex);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo2t);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(GLrVtx2),
                          (const void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(GLrVtx2),
                          (const void *)offsetof(GLrVtx2, u));

    r->cap3 = GLR_MAX_VERTS;
    r->cap2c = 1 << 13;
    r->cap2t = 1 << 12;
    r->cpu3 = (GLrVtx3 *)malloc((size_t)r->cap3 * sizeof(GLrVtx3));
    r->cpu2c = (GLrVtx3 *)malloc((size_t)r->cap2c * sizeof(GLrVtx3));
    r->cpu2t = (GLrVtx2 *)malloc((size_t)r->cap2t * sizeof(GLrVtx2));
    if (!r->cpu3 || !r->cpu2c || !r->cpu2t) return 0;

    GLint samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    r->msaa = samples > 1;

    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return 1;
}

void glr_destroy(GLRenderer *r) {
    if (r->prog_color) glDeleteProgram(r->prog_color);
    if (r->prog_sphere) glDeleteProgram(r->prog_sphere);
    if (r->prog_tex) glDeleteProgram(r->prog_tex);
    if (r->vao_color) glDeleteVertexArrays(1, &r->vao_color);
    if (r->vao_sphere) glDeleteVertexArrays(1, &r->vao_sphere);
    if (r->vao_tex) glDeleteVertexArrays(1, &r->vao_tex);
    if (r->vbo3) glDeleteBuffers(1, &r->vbo3);
    if (r->vbo2c) glDeleteBuffers(1, &r->vbo2c);
    if (r->vbo2t) glDeleteBuffers(1, &r->vbo2t);
    free(r->cpu3);
    free(r->cpu2c);
    free(r->cpu2t);
    if (r->ctx) SDL_GL_DeleteContext(r->ctx);
    memset(r, 0, sizeof(*r));
}

void glr_viewport(GLRenderer *r, int winw, int winh) {
    r->winw = winw;
    r->winh = winh;
    glViewport(0, 0, winw, winh);
}

void glr_cam_build(GLrCam *g, const Camera *cam) {
    vec3 eye = cam_eye(cam);
    vec3 f = v3_norm(v3_sub(v3(cam->fx, cam->fy, cam->fz), eye));
    vec3 rt = v3_norm(v3_cross(f, v3(0, 0, 1)));
    vec3 up = v3_cross(rt, f);
    g->ex = eye.x; g->ey = eye.y; g->ez = eye.z;
    g->rx = rt.x; g->ry = rt.y; g->rz = rt.z;
    g->ux = up.x; g->uy = up.y; g->uz = up.z;
    g->fx = f.x; g->fy = f.y; g->fz = f.z;
    g->focal = (cam->winh / 2.0) / tan(cam->fovy_deg * M_PI / 360.0);
    g->winw = cam->winw;
    g->winh = cam->winh;
}


/* ------------------------------------------------------------------ */
/* 3D pass                                                            */
/* ------------------------------------------------------------------ */

void glr_begin_3d(GLRenderer *r, const GLrCam *c) {
    if (c->winw != r->winw || c->winh != r->winh)
        glr_viewport(r, c->winw, c->winh);
    glViewport(0, 0, r->winw, r->winh);
    glClearColor(6.0f / 255.0f, 8.0f / 255.0f, 12.0f / 255.0f, 1.0f);
    /* The previous frame's 2D overlay pass left glDepthMask(GL_FALSE), and
     * glClear honours the depth mask - without restoring it the depth buffer
     * is only ever cleared once and stale depth accumulates, so bodies drawn
     * in later frames fail the depth test against older, closer values. */
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    /* Perspective: camera space (right=x, up=y, forward=z) -> NDC, with
     * w = z so the vertex shader can substitute the logarithmic depth.
     * +y is camera-up and must map to the TOP of the window, so the y
     * coefficient is positive (GL NDC y=+1 is the top). */
    float fx2w = (float)(2.0 * c->focal / c->winw);
    float fy2h = (float)(2.0 * c->focal / c->winh);
    float z_near = 1e-3f, z_far = (float)GLR_FAR;
    float A = (z_far + z_near) / (z_far - z_near);
    float B = -2.0f * z_far * z_near / (z_far - z_near);
    float m[16] = {0};
    m[0] = fx2w;
    m[5] = fy2h;
    m[10] = A;
    m[14] = B;
    m[11] = 1.0f;   /* w_clip = z */
    memcpy(r->proj3, m, sizeof(m));

    r->fcoef = (float)(2.0 / log2(1.0 + GLR_FAR));

    /* Ortho for the overlay pass: px (y down) -> NDC. */
    float o[16] = {0};
    o[0] = 2.0f / r->winw;
    o[5] = -2.0f / r->winh;
    o[10] = 1.0f;
    o[12] = -1.0f;
    o[13] = 1.0f;
    o[15] = 1.0f;
    memcpy(r->ortho, o, sizeof(o));

    glEnable(GL_BLEND);
    r->n3 = 0;
    r->n_cmds3 = 0;
}

void glr_line3_range(GLRenderer *r, int first, int count) {
    if (count < 2 || r->n_cmds3 >= GLR_MAX_CMDS) return;
    GLrCmd *cmd = &r->cmds3[r->n_cmds3++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 0;
    cmd->prim = GL_LINE_STRIP;
    cmd->first = first;
    cmd->count = count;
}

void glr_sphere(GLRenderer *r, float cx, float cy, float cz, float radius,
                float size, const float color[4], const float light[3],
                int emissive, GLuint tex, const float texmat[9]) {
    if (r->n3 + 6 > r->cap3 || r->n_cmds3 >= GLR_MAX_CMDS) return;
    int first = r->n3;
    GLrVtx3 *v = &r->cpu3[r->n3];
    float x0 = cx - size, x1 = cx + size;
    float y0 = cy - size, y1 = cy + size;
    float rr = color[0], gg = color[1], bb = color[2], aa = color[3];
    for (int i = 0; i < 6; i++) {
        float sx = (i == 1 || i == 2 || i == 4) ? x1 : x0;
        float sy = (i == 2 || i == 4 || i == 5) ? y1 : y0;
        v[i].x = sx; v[i].y = sy; v[i].z = cz;
        v[i].r = rr; v[i].g = gg; v[i].b = bb; v[i].a = aa;
    }
    r->n3 += 6;
    GLrCmd *cmd = &r->cmds3[r->n_cmds3++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 1;
    cmd->prim = GL_TRIANGLES;
    cmd->first = first;
    cmd->count = 6;
    cmd->center[0] = cx; cmd->center[1] = cy; cmd->center[2] = cz;
    cmd->radius = radius;
    memcpy(cmd->color, color, 4 * sizeof(float));
    memcpy(cmd->light, light, 3 * sizeof(float));
    cmd->emissive = emissive;
    cmd->tex = tex;
    if (tex && texmat) {
        memcpy(cmd->texmat, texmat, 9 * sizeof(float));
        cmd->has_tex = 1;
    }
}

/* Planetary ring (Saturn): a textured annulus in the equatorial plane.  The
 * raycast (glow 3) lives in the sphere fragment shader; `radius` is the planet
 * radius (u_rin/u_rout scale it), `size` the billboard half-size (covers the
 * outer ring edge, off-axis corrected by the caller). */
void glr_ring(GLRenderer *r, float cx, float cy, float cz, float radius,
              float size, const float pole[3], float rin, float rout,
              GLuint tex, const float color[4], const float light[3]) {
    if (!tex || !pole || r->n3 + 6 > r->cap3 || r->n_cmds3 >= GLR_MAX_CMDS)
        return;
    int first = r->n3;
    GLrVtx3 *v = &r->cpu3[r->n3];
    float x0 = cx - size, x1 = cx + size;
    float y0 = cy - size, y1 = cy + size;
    float rr = color[0], gg = color[1], bb = color[2], aa = color[3];
    for (int i = 0; i < 6; i++) {
        float sx = (i == 1 || i == 2 || i == 4) ? x1 : x0;
        float sy = (i == 2 || i == 4 || i == 5) ? y1 : y0;
        v[i].x = sx; v[i].y = sy; v[i].z = cz;
        v[i].r = rr; v[i].g = gg; v[i].b = bb; v[i].a = aa;
    }
    r->n3 += 6;
    GLrCmd *cmd = &r->cmds3[r->n_cmds3++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 1;
    cmd->prim = GL_TRIANGLES;
    cmd->first = first;
    cmd->count = 6;
    cmd->center[0] = cx; cmd->center[1] = cy; cmd->center[2] = cz;
    cmd->radius = radius;
    memcpy(cmd->color, color, 4 * sizeof(float));
    memcpy(cmd->light, light, 3 * sizeof(float));
    cmd->tex = tex;
    cmd->pole[0] = pole[0]; cmd->pole[1] = pole[1]; cmd->pole[2] = pole[2];
    cmd->rin = rin; cmd->rout = rout;
    cmd->glow = 3;
}

/* Atmosphere ring billboard: an OPAQUE annulus around a planet with an
 * atmosphere (glow mode 2).  `planet_radius` is the solid body radius; the
 * ring hugs the limb out to `shell_radius`.  `billboard_size` is the quad
 * half-size in camera units - the caller passes the off-axis-corrected size
 * (the shell can sit near the window edge, where a shell-radius quad would
 * crop the ring with a straight edge). */
void glr_atmo(GLRenderer *r, float cx, float cy, float cz,
              float planet_radius, float shell_radius, float billboard_size,
              const float color[4], const float light[3]) {
    if (r->n3 + 6 > r->cap3 || r->n_cmds3 >= GLR_MAX_CMDS) return;
    int first = r->n3;
    GLrVtx3 *v = &r->cpu3[r->n3];
    float x0 = cx - billboard_size, x1 = cx + billboard_size;
    float y0 = cy - billboard_size, y1 = cy + billboard_size;
    float rr = color[0], gg = color[1], bb = color[2], aa = color[3];
    for (int i = 0; i < 6; i++) {
        float sx = (i == 1 || i == 2 || i == 4) ? x1 : x0;
        float sy = (i == 2 || i == 4 || i == 5) ? y1 : y0;
        v[i].x = sx; v[i].y = sy; v[i].z = cz;
        v[i].r = rr; v[i].g = gg; v[i].b = bb; v[i].a = aa;
    }
    r->n3 += 6;
    GLrCmd *cmd = &r->cmds3[r->n_cmds3++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 1;
    cmd->prim = GL_TRIANGLES;
    cmd->first = first;
    cmd->count = 6;
    cmd->center[0] = cx; cmd->center[1] = cy; cmd->center[2] = cz;
    cmd->radius = shell_radius;
    cmd->radius2 = planet_radius;
    memcpy(cmd->color, color, 4 * sizeof(float));
    memcpy(cmd->light, light, 3 * sizeof(float));
    cmd->glow = 2;
}

void glr_glow(GLRenderer *r, float cx, float cy, float cz, float radius,
              float size, const float color[4]) {
    if (r->n3 + 6 > r->cap3 || r->n_cmds3 >= GLR_MAX_CMDS) return;
    int first = r->n3;
    GLrVtx3 *v = &r->cpu3[r->n3];
    float x0 = cx - size, x1 = cx + size;
    float y0 = cy - size, y1 = cy + size;
    float rr = color[0], gg = color[1], bb = color[2], aa = color[3];
    for (int i = 0; i < 6; i++) {
        float sx = (i == 1 || i == 2 || i == 4) ? x1 : x0;
        float sy = (i == 2 || i == 4 || i == 5) ? y1 : y0;
        v[i].x = sx; v[i].y = sy; v[i].z = cz;
        v[i].r = rr; v[i].g = gg; v[i].b = bb; v[i].a = aa;
    }
    r->n3 += 6;
    GLrCmd *cmd = &r->cmds3[r->n_cmds3++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 1;
    cmd->prim = GL_TRIANGLES;
    cmd->first = first;
    cmd->count = 6;
    cmd->center[0] = cx; cmd->center[1] = cy; cmd->center[2] = cz;
    cmd->radius = radius;
    memcpy(cmd->color, color, 4 * sizeof(float));
    cmd->glow = 1;
}

void glr_flush_3d(GLRenderer *r) {
    if (r->n_cmds3 > 0) {
        glBindBuffer(GL_ARRAY_BUFFER, r->vbo3);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)r->n3 * (GLsizeiptr)sizeof(GLrVtx3),
                     r->cpu3, GL_STREAM_DRAW);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);

        /* Pass 1: OPAQUE bodies (solid spheres) write depth.  They are drawn
         * before the translucent trails so a trail in front of a planet is
         * depth-tested against the planet and stays visible over it, while a
         * trail behind the planet is hidden. */
        for (int i = 0; i < r->n_cmds3; i++) {
            GLrCmd *cmd = &r->cmds3[i];
            if (cmd->prog != 1 || cmd->glow != 0) continue;
            glUseProgram(r->prog_sphere);
            glBindVertexArray(r->vao_sphere);
            glUniformMatrix4fv(r->u_sphere_proj, 1, GL_FALSE, r->proj3);
            glUniform1f(r->u_sphere_fcoef, r->fcoef);
            glUniform3f(r->u_sphere_center, cmd->center[0], cmd->center[1],
                        cmd->center[2]);
            glUniform1f(r->u_sphere_radius, cmd->radius);
            glUniform4f(r->u_sphere_color, cmd->color[0], cmd->color[1],
                        cmd->color[2], cmd->color[3]);
            glUniform3f(r->u_sphere_light, cmd->light[0], cmd->light[1],
                        cmd->light[2]);
            glUniform1i(r->u_sphere_emissive, cmd->emissive);
            glUniform1i(r->u_sphere_glow, 0);
            if (cmd->has_tex && cmd->tex) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, cmd->tex);
                glUniform1i(r->u_sphere_tex, 0);
                glUniform1i(r->u_sphere_has_tex, 1);
                glUniformMatrix3fv(r->u_sphere_texrot, 1, GL_FALSE, cmd->texmat);
            } else {
                glUniform1i(r->u_sphere_has_tex, 0);
            }
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);                 /* opaque body */
            glDrawArrays(GL_TRIANGLES, cmd->first, cmd->count);
            glEnable(GL_BLEND);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        /* Pass 2: TRANSLUCENT geometry, drawn in three sub-passes so nothing
         * ever hides the orbit lines:
         *   2a. OPAQUE atmosphere rings (glow 2) and planet rings (glow 3)
         *       first - real-depth raycast shells; they are behind the trails
         *       by construction, so lines in front of a planet stay visible
         *       over the ring.
         *   2b. Trail line strips - drawn after the rings so they always show.
         *   2c. Additive star glows on top.
         * No depth write; the depth test (vs the opaque pass-1 planets) hides
         * them behind the planets. */
        for (int i = 0; i < r->n_cmds3; i++) {
            GLrCmd *cmd = &r->cmds3[i];
            if (cmd->prog != 1 || (cmd->glow != 2 && cmd->glow != 3)) continue;
            glUseProgram(r->prog_sphere);
            glBindVertexArray(r->vao_sphere);
            glUniformMatrix4fv(r->u_sphere_proj, 1, GL_FALSE, r->proj3);
            glUniform1f(r->u_sphere_fcoef, r->fcoef);
            glUniform3f(r->u_sphere_center, cmd->center[0], cmd->center[1],
                        cmd->center[2]);
            glUniform1f(r->u_sphere_radius, cmd->radius);
            glUniform1f(r->u_sphere_radius2, cmd->radius2);
            glUniform4f(r->u_sphere_color, cmd->color[0], cmd->color[1],
                        cmd->color[2], cmd->color[3]);
            glUniform3f(r->u_sphere_light, cmd->light[0], cmd->light[1],
                        cmd->light[2]);
            glUniform1i(r->u_sphere_emissive, 0);
            glUniform1i(r->u_sphere_glow, cmd->glow);
            if (cmd->glow == 3) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, cmd->tex);
                glUniform1i(r->u_sphere_tex, 0);
                glUniform3f(r->u_sphere_pole, cmd->pole[0], cmd->pole[1],
                            cmd->pole[2]);
                glUniform1f(r->u_sphere_rin, cmd->rin);
                glUniform1f(r->u_sphere_rout, cmd->rout);
            }
            glDepthMask(GL_FALSE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDrawArrays(GL_TRIANGLES, cmd->first, cmd->count);
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        for (int i = 0; i < r->n_cmds3; i++) {
            GLrCmd *cmd = &r->cmds3[i];
            if (cmd->prog != 0) continue;
            glUseProgram(r->prog_color);
            glBindVertexArray(r->vao_color);
            glUniformMatrix4fv(r->u_color_proj, 1, GL_FALSE, r->proj3);
            glUniform1f(r->u_color_fcoef, r->fcoef);
            glDepthMask(GL_FALSE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDrawArrays(cmd->prim, cmd->first, cmd->count);
        }
        for (int i = 0; i < r->n_cmds3; i++) {
            GLrCmd *cmd = &r->cmds3[i];
            if (cmd->prog != 1 || cmd->glow != 1) continue;
            glUseProgram(r->prog_sphere);
            glBindVertexArray(r->vao_sphere);
            glUniformMatrix4fv(r->u_sphere_proj, 1, GL_FALSE, r->proj3);
            glUniform1f(r->u_sphere_fcoef, r->fcoef);
            glUniform3f(r->u_sphere_center, cmd->center[0], cmd->center[1],
                        cmd->center[2]);
            glUniform1f(r->u_sphere_radius, cmd->radius);
            glUniform1f(r->u_sphere_radius2, cmd->radius);
            glUniform4f(r->u_sphere_color, cmd->color[0], cmd->color[1],
                        cmd->color[2], cmd->color[3]);
            glUniform3f(r->u_sphere_light, cmd->light[0], cmd->light[1],
                        cmd->light[2]);
            glUniform1i(r->u_sphere_emissive, 0);
            glUniform1i(r->u_sphere_glow, 1);
            glDepthMask(GL_FALSE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);   /* additive */
            glDrawArrays(GL_TRIANGLES, cmd->first, cmd->count);
        }
        glDepthMask(GL_TRUE);
        glDisable(GL_DEPTH_TEST);
    }
    r->n3 = 0;
    r->n_cmds3 = 0;
}

/* ------------------------------------------------------------------ */
/* 2D overlay pass (screen pixels)                                    */
/* ------------------------------------------------------------------ */

static bool push2c(GLRenderer *r, GLrCmd *cmd, GLenum prim, int first) {
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 0;
    cmd->prim = prim;
    cmd->first = first;
    cmd->count = r->n2c - first;
    if (r->n_cmds2 >= GLR_MAX_CMDS) return false;
    r->n_cmds2++;
    return true;
}

void glr_line2(GLRenderer *r, float x0, float y0, float x1, float y1,
               float rr, float gg, float bb, float aa) {
    if (r->n2c + 2 > r->cap2c) return;
    int first = r->n2c;
    GLrVtx3 *v = &r->cpu2c[r->n2c];
    v[0] = (GLrVtx3){x0, y0, 0.0f, rr, gg, bb, aa};
    v[1] = (GLrVtx3){x1, y1, 0.0f, rr, gg, bb, aa};
    r->n2c += 2;
    GLrCmd cmd;
    if (push2c(r, &cmd, GL_LINES, first))
        r->cmds2[r->n_cmds2 - 1] = cmd;
}

void glr_rect2(GLRenderer *r, float x, float y, float w, float h,
               float rr, float gg, float bb, float aa) {
    if (r->n2c + 6 > r->cap2c) return;
    int first = r->n2c;
    float x1 = x + w, y1 = y + h;
    GLrVtx3 *v = &r->cpu2c[r->n2c];
    v[0] = (GLrVtx3){x, y, 0, rr, gg, bb, aa};
    v[1] = (GLrVtx3){x1, y, 0, rr, gg, bb, aa};
    v[2] = (GLrVtx3){x1, y1, 0, rr, gg, bb, aa};
    v[3] = (GLrVtx3){x, y, 0, rr, gg, bb, aa};
    v[4] = (GLrVtx3){x1, y1, 0, rr, gg, bb, aa};
    v[5] = (GLrVtx3){x, y1, 0, rr, gg, bb, aa};
    r->n2c += 6;
    GLrCmd cmd;
    if (push2c(r, &cmd, GL_TRIANGLES, first))
        r->cmds2[r->n_cmds2 - 1] = cmd;
}

void glr_ring2(GLRenderer *r, float cx, float cy, float rad,
               float rr, float gg, float bb, float aa) {
    int n = 48;
    if (r->n2c + n + 1 > r->cap2c) return;
    int first = r->n2c;
    GLrVtx3 *v = &r->cpu2c[r->n2c];
    for (int i = 0; i <= n; i++) {
        float a = (float)(2.0 * M_PI * i / n);
        v[i] = (GLrVtx3){cx + rad * cosf(a), cy + rad * sinf(a), 0.0f,
                         rr, gg, bb, aa};
    }
    r->n2c += n + 1;
    GLrCmd cmd;
    if (push2c(r, &cmd, GL_LINE_STRIP, first))
        r->cmds2[r->n_cmds2 - 1] = cmd;
}

/* Premultiply an ABGR8888 surface in place (clean text edges over the scene). */
static void premultiply(SDL_Surface *s) {
    Uint8 *p = (Uint8 *)s->pixels;
    for (int y = 0; y < s->h; y++) {
        Uint8 *row = p + (size_t)y * s->pitch;
        for (int x = 0; x < s->w; x++) {
            Uint8 *px = row + (size_t)x * 4;
            px[0] = (Uint8)((Uint32)px[0] * px[3] / 255);
            px[1] = (Uint8)((Uint32)px[1] * px[3] / 255);
            px[2] = (Uint8)((Uint32)px[2] * px[3] / 255);
        }
    }
}

void glr_text(GLRenderer *r, TTF_Font *font, int x, int y, SDL_Color c,
              const char *fmt, ...) {
    if (!font) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, buf, c);
    if (!surf) return;
    SDL_Surface *rgba = SDL_ConvertSurfaceFormat(surf, SDL_PIXELFORMAT_ABGR8888, 0);
    SDL_FreeSurface(surf);
    if (!rgba) return;
    premultiply(rgba);
    if (r->n2t + 6 > r->cap2t || r->n_cmds2 >= GLR_MAX_CMDS) {
        SDL_FreeSurface(rgba);
        return;
    }
    int first = r->n2t;
    float w = (float)rgba->w, h = (float)rgba->h;
    float fx = (float)x, fy = (float)y;
    GLrVtx2 *v = &r->cpu2t[r->n2t];
    /* The surface's top row is uploaded at texture v=0, so the quad's top
     * edge must sample v=0 (SDL surfaces are top-down). */
    v[0] = (GLrVtx2){fx, fy, 0.0f, 0.0f};
    v[1] = (GLrVtx2){fx + w, fy, 1.0f, 0.0f};
    v[2] = (GLrVtx2){fx + w, fy + h, 1.0f, 1.0f};
    v[3] = (GLrVtx2){fx, fy, 0.0f, 0.0f};
    v[4] = (GLrVtx2){fx + w, fy + h, 1.0f, 1.0f};
    v[5] = (GLrVtx2){fx, fy + h, 0.0f, 1.0f};
    r->n2t += 6;
    GLrCmd *cmd = &r->cmds2[r->n_cmds2++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->prog = 2;
    cmd->prim = GL_TRIANGLES;
    cmd->first = first;
    cmd->count = 6;
    cmd->text = rgba;
    cmd->tx = x;
    cmd->ty = y;
}

void glr_flush_2d(GLRenderer *r) {
    if (r->n_cmds2 == 0) return;
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    if (r->n2c > 0) {
        /* vao_color's attributes point at vbo3, so the 2D overlay colours
         * must be uploaded there too (the 3D pass is already drawn). */
        glBindBuffer(GL_ARRAY_BUFFER, r->vbo3);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)r->n2c * (GLsizeiptr)sizeof(GLrVtx3),
                     r->cpu2c, GL_STREAM_DRAW);
    }
    if (r->n2t > 0) {
        glBindBuffer(GL_ARRAY_BUFFER, r->vbo2t);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)r->n2t * (GLsizeiptr)sizeof(GLrVtx2),
                     r->cpu2t, GL_STREAM_DRAW);
    }

    glUseProgram(r->prog_color);
    glBindVertexArray(r->vao_color);
    glUniformMatrix4fv(r->u_color_proj, 1, GL_FALSE, r->ortho);
    glUniform1f(r->u_color_fcoef, 0.0f);

    for (int i = 0; i < r->n_cmds2; i++) {
        GLrCmd *cmd = &r->cmds2[i];
        if (cmd->prog == 0) {
            glDrawArrays(cmd->prim, cmd->first, cmd->count);
        } else {
            /* text: one texture per string, created and destroyed here */
            SDL_Surface *s = cmd->text;
            GLuint tex;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s->w, s->h, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, s->pixels);
            SDL_FreeSurface(s);
            glUseProgram(r->prog_tex);
            glBindVertexArray(r->vao_tex);
            glUniformMatrix4fv(r->u_tex_proj, 1, GL_FALSE, r->ortho);
            glUniform4f(r->u_tex_tint, 1.0f, 1.0f, 1.0f, 1.0f);
            glUniform1i(r->u_tex_sampler, 0);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   /* premultiplied */
            glDrawArrays(GL_TRIANGLES, cmd->first, cmd->count);
            glDeleteTextures(1, &tex);
            glUseProgram(r->prog_color);
            glBindVertexArray(r->vao_color);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
    }
    r->n2c = 0;
    r->n2t = 0;
    r->n_cmds2 = 0;
    glDepthMask(GL_TRUE);   /* so the next frame's glClear can clear depth */
}

/* ------------------------------------------------------------------ */
void glr_swap(GLRenderer *r, SDL_Window *win) {

    /* Render_frame() flushes its own 2D pass at its end, but the game then
     * queues the pause / death / challenge overlays AFTER that flush.  Swap
     * must flush those pending 2D commands too, otherwise they sit in the
     * command list and are only drawn at the END of the NEXT frame's
     * render_frame - one frame late AND underneath that frame's HUD text
     * (the overlay was covered by Ap/Pe/AN/DN and other HUD readouts). */
    glr_flush_2d(r);
    SDL_GL_SwapWindow(win);
}

void glr_screenshot(GLRenderer *r, const char *path) {
    int w = r->winw, h = r->winh;
    GLuint resolve = 0, color_tex = 0;
    GLuint read_fb = 0;

    if (r->msaa) {
        /* Resolve the multisampled default framebuffer into a texture FBO. */
        glGenTextures(1, &color_tex);
        glBindTexture(GL_TEXTURE_2D, color_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &resolve);
        glBindFramebuffer(GL_FRAMEBUFFER, resolve);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, color_tex, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve);
        glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT,
                          GL_NEAREST);
        read_fb = resolve;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fb);
    if (read_fb)
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    glFinish();

    /* GL rows are bottom-up; BMP rows are top-down. */
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                       SDL_PIXELFORMAT_ABGR8888);
    if (!surf) {
        fprintf(stderr, "screenshot: SDL_CreateRGBSurfaceWithFormat: %s\n",
                SDL_GetError());
        return;
    }
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, surf->pixels);
    /* flip vertically */
    size_t row = (size_t)surf->pitch;
    Uint8 *tmp = (Uint8 *)malloc(row);
    for (int y = 0; y < h / 2; y++) {
        memcpy(tmp, (Uint8 *)surf->pixels + (size_t)y * row, row);
        memcpy((Uint8 *)surf->pixels + (size_t)y * row,
               (Uint8 *)surf->pixels + (size_t)(h - 1 - y) * row, row);
        memcpy((Uint8 *)surf->pixels + (size_t)(h - 1 - y) * row, tmp, row);
    }
    free(tmp);
    SDL_SaveBMP(surf, path);
    SDL_FreeSurface(surf);

    if (resolve) {
        glDeleteFramebuffers(1, &resolve);
        glDeleteTextures(1, &color_tex);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    }
    printf("screenshot saved to %s\n", path);
}
