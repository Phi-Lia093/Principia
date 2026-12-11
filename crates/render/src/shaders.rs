//! GLSL 3.30 sources, embedded as `const &str` (no shader asset files).
//!
//! Both programs are ports of the legacy `shaders/*.vs|fs`:
//!
//! * `SPHERE_VS` / `SPHERE_FS` - the billboard sphere impostor. A camera-space
//!   quad is rasterised and the fragment shader analytically intersects the
//!   view ray with the sphere; `gl_FragDepth` is written from the *hit* depth
//!   with the legacy logarithmic mapping, so the impostor participates in the
//!   depth buffer correctly. Four modes share one shader (selected by
//!   `u_glow`): solid lit/emissive surface, additive star glow, opaque
//!   atmosphere shell, and the raycast planetary ring.
//! * `COLOR_VS` / `COLOR_FS` - untextured RGBA line strips and marker quads
//!   (history/prediction trails, markers), with the same log-depth override.
//!
//! M4 simplifications, documented so they are easy to find again:
//!
//! * no DDS/equirectangular surface textures yet (flat albedo; the legacy
//!   `sphere.fs` texture path returns with the texture milestone);
//! * the planetary ring is procedural (radial alpha bands in `sphere.fs`)
//!   instead of sampling `textures/SaturnRing.dds`;
//! * no per-pixel mip gradients, no self-drawn text (egui owns text in v2).

/// Vertex stage of the sphere-impostor program.
pub const SPHERE_VS: &str = r"#version 330 core

/* Camera-space billboard corner: x = right, y = up, z = forward, eye at the
 * origin. The projection matrix has w_clip = z, so logarithmic depth is
 * expressed in terms of p.w exactly like the legacy sphere.vs. */
layout(location = 0) in vec3 pos;

uniform mat4 u_proj;
uniform float u_fcoef; /* 2 / log2(1 + far); 0 disables log depth */

out vec3 v_pos;

void main() {
    v_pos = pos;
    vec4 p = u_proj * vec4(pos, 1.0);
    if (u_fcoef > 0.0 && p.w > 0.0) {
        float zndc = clamp(log2(1.0 + p.w) * u_fcoef - 1.0, -1.0, 1.0);
        p.z = zndc * p.w;
    }
    gl_Position = p;
}
";

/// Fragment stage of the sphere-impostor program.
pub const SPHERE_FS: &str = r"#version 330 core

in vec3 v_pos;

uniform vec4 u_color;
uniform vec3 u_light;    /* camera-space direction surface -> light, unit */
uniform float u_fcoef;
uniform float u_near;
uniform float u_far;

uniform vec3 u_center;   /* camera-space sphere centre */
uniform float u_radius;  /* sphere/shell radius (glow: glow disc radius) */
uniform float u_radius2; /* solid planet radius for the atmosphere shell */
uniform int u_glow;      /* 0 surface, 1 additive glow, 2 atmosphere, 3 ring */
uniform int u_emissive;
uniform vec3 u_pole;     /* ring plane normal, camera space */
uniform float u_rin;     /* ring inner radius, metres */
uniform float u_rout;    /* ring outer radius, metres */

out vec4 frag;

/* Window-space depth from the camera-space forward distance of the ray hit.
 * Log mode inverts the vertex-stage mapping (legacy u_fcoef approach):
 *   vertex: z_ndc = log2(1+z)*fcoef - 1  =>  frag depth = log2(1+z)/log2(1+far)
 * Conventional mode reproduces the perspective NDC depth of the projection
 * matrix (used when Camera::log_depth is off). */
float depth_from_z(float z) {
    z = max(z, 1e-6);
    if (u_fcoef > 0.0) {
        return clamp(0.5 * u_fcoef * log2(1.0 + z), 0.0, 1.0);
    }
    float a = (u_far + u_near) / (u_far - u_near);
    float b = -2.0 * u_far * u_near / (u_far - u_near);
    return clamp(0.5 * (a + b / z) + 0.5, 0.0, 1.0);
}

/* Procedural radial opacity profile for the ring, u in [0,1] = inner..outer.
 * Replaces the legacy textures/SaturnRing.dds lookup for M4: C ring (faint),
 * B ring (bright, fine banding), Cassini division (near-transparent),
 * A ring with the Encke gap, F ring (thin outer). Deterministic, no texture. */
float ring_band_alpha(float u) {
    float a = 0.0;
    a += 0.22 * smoothstep(0.0, 0.04, u) * (1.0 - smoothstep(0.11, 0.17, u));
    a += (0.74 + 0.08 * sin(u * 61.0) + 0.04 * sin(u * 173.0))
         * smoothstep(0.13, 0.18, u) * (1.0 - smoothstep(0.52, 0.56, u));
    float cassini = smoothstep(0.54, 0.575, u) * (1.0 - smoothstep(0.60, 0.63, u));
    a *= 1.0 - 0.96 * cassini;
    a += 0.52 * smoothstep(0.61, 0.65, u) * (1.0 - smoothstep(0.90, 0.94, u));
    float encke = smoothstep(0.848, 0.862, u) * (1.0 - smoothstep(0.876, 0.890, u));
    a *= 1.0 - 0.92 * encke;
    a += 0.20 * smoothstep(0.962, 0.972, u) * (1.0 - smoothstep(0.988, 1.0, u));
    return clamp(a, 0.0, 1.0);
}

void main() {
    if (u_glow == 3) {
        /* Planetary ring: raycast the equatorial plane through u_center with
         * normal u_pole. Both faces are lit (abs), the procedural band alpha
         * opens the gaps. Drawn in the translucent pass and depth-tested
         * against the opaque planet. */
        vec3 dir = normalize(v_pos);
        vec3 n = normalize(u_pole);
        float dn = dot(dir, n);
        if (abs(dn) < 1e-6) discard;
        float t = dot(u_center, n) / dn;
        if (t < 1e-6) discard;
        vec3 hit = dir * t;
        float d = length(hit - u_center);
        if (d < u_rin || d > u_rout) discard;
        gl_FragDepth = depth_from_z(hit.z);
        float u = (d - u_rin) / max(u_rout - u_rin, 1e-6);
        float alpha = ring_band_alpha(u) * u_color.a;
        if (alpha < 0.004) discard;
        float sun = 0.55 + 0.45 * abs(dot(n, normalize(u_light)));
        frag = vec4(u_color.rgb * sun, alpha);
        return;
    }
    if (u_glow == 2) {
        /* Atmosphere shell: a TRUE raycast sphere shell (radius u_radius)
         * occluded by the solid planet (u_radius2). The visible part is the
         * annulus between the planet silhouette and the shell silhouette, at
         * the shell's real depth, so it never z-fights the planet limb. */
        vec3 dir = normalize(v_pos);
        vec3 oc = u_center;
        float rs = u_radius;
        float rp = max(u_radius2, 1e-12);
        float l = length(oc);
        float b = dot(dir, oc);
        vec3 cr = cross(dir, oc);
        float h2 = dot(cr, cr);
        if (rs * rs - h2 < 0.0) discard;  /* ray misses the shell */
        if (rp * rp - h2 >= 0.0) discard; /* over the planet's disk */
        float sq = sqrt(rs * rs - h2);
        float t = l < rs ? b + sq : b - sq; /* near shell wall */
        if (t < 1e-6) discard;
        vec3 hit = dir * t;
        vec3 nrm = (hit - oc) / rs;
        if (l < rs) nrm = -nrm;
        gl_FragDepth = depth_from_z(hit.z);
        float sun = 0.45 + 0.55 * max(0.0, dot(nrm, normalize(u_light)));
        frag = vec4(u_color.rgb * sun, u_color.a);
        return;
    }
    if (u_glow == 1) {
        /* Additive star glow disc: quadratic falloff from the quad centre. */
        vec3 off = v_pos - u_center;
        float r = length(off) / max(u_radius, 1e-12);
        float a = u_color.a * max(0.0, 1.0 - r);
        a *= a;
        if (a < 0.004) discard;
        frag = vec4(u_color.rgb, a);
        return;
    }
    /* Solid surface. Stable sphere intersection from the camera at the origin:
     * the perpendicular distance h = |dir x oc| avoids the catastrophic float
     * cancellation of |oc|^2 - b^2 at huge camera distances. */
    vec3 dir = normalize(v_pos);
    vec3 oc = u_center;
    float r = u_radius;
    float l = length(oc);
    float b = dot(dir, oc);
    vec3 cr = cross(dir, oc);
    float h2 = dot(cr, cr);
    float disc = r * r - h2;
    if (disc < 0.0) discard; /* ray misses */
    float sq = sqrt(disc);
    bool inside = l < r;
    float t = inside ? b + sq : b - sq; /* far wall vs front surface */
    if (t < 1e-6) discard;
    vec3 hit = dir * t;
    vec3 nrm = (hit - oc) / r;
    if (inside) nrm = -nrm;
    gl_FragDepth = depth_from_z(hit.z);
    vec3 col;
    float rim = pow(1.0 - abs(dot(nrm, dir)), 3.0);
    if (u_emissive != 0) {
        float erim = pow(1.0 - abs(dot(nrm, dir)), 2.0);
        col = u_color.rgb * (0.95 + 0.60 * erim);
    } else {
        float diff = max(0.0, dot(nrm, normalize(u_light)));
        col = u_color.rgb * (0.22 + 0.95 * diff) + vec3(0.40, 0.45, 0.50) * rim;
    }
    frag = vec4(col, u_color.a);
}
";

/// Vertex stage of the colour program (trails and marker quads).
pub const COLOR_VS: &str = r"#version 330 core

layout(location = 0) in vec3 pos;
layout(location = 1) in vec4 rgba;

uniform mat4 u_proj;
uniform float u_fcoef; /* 2 / log2(1 + far); 0 disables log depth */

out vec4 v_rgba;

void main() {
    v_rgba = rgba;
    vec4 p = u_proj * vec4(pos, 1.0);
    if (u_fcoef > 0.0 && p.w > 0.0) {
        float zndc = clamp(log2(1.0 + p.w) * u_fcoef - 1.0, -1.0, 1.0);
        p.z = zndc * p.w;
    }
    gl_Position = p;
}
";

/// Fragment stage of the colour program.
pub const COLOR_FS: &str = r"#version 330 core

in vec4 v_rgba;
out vec4 frag;

void main() {
    frag = v_rgba;
}
";
