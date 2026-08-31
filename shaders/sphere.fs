#version 330 core
in vec3 v_pos;
in vec3 v_center;
in float v_radius;
in float v_radius2;
uniform vec4 u_color;
uniform vec3 u_light;
uniform float u_fcoef;
uniform int u_emissive;
uniform int u_glow;
uniform sampler2D u_tex;
uniform int u_has_tex;
uniform mat3 u_texrot;
uniform vec3 u_pole;
uniform float u_rin;
uniform float u_rout;
out vec4 frag;

void main() {
    if (u_glow == 3) {
        /* Planetary ring: raycast the equatorial plane through v_center
         * (normal u_pole).  Both faces are lit (abs), the texture's alpha
         * opens the gaps (Cassini division, C ring).  The annulus is
         * depth-tested against the opaque planet pass. */
        vec3 dir = normalize(v_pos);
        vec3 n = normalize(u_pole);
        float dn = dot(dir, n);
        if (abs(dn) < 1e-6) discard;
        float t = dot(v_center, n) / dn;
        if (t < 1e-6) discard;
        vec3 hit = dir * t;
        float d = length(hit - v_center);
        float ri = v_radius * u_rin;
        float ro = v_radius * u_rout;
        if (d < ri || d > ro) discard;
        float depth = 0.5 * (u_fcoef * log2(max(1e-6, 1.0 + hit.z)) - 1.0)
                      + 0.5;
        gl_FragDepth = clamp(depth, 0.0, 1.0);
        float u = (d - ri) / max(ro - ri, 1e-6);
        vec4 c = texture(u_tex, vec2(u, 0.5));
        if (c.a < 0.02) discard;
        float sun = 0.55 + 0.45 * abs(dot(n, normalize(u_light)));
        frag = vec4(c.rgb * u_color.rgb * sun, c.a);
        return;
    }
    if (u_glow == 2) {
        /* Atmosphere ring: a TRUE raycast sphere shell (radius v_radius)
         * occluded by the solid planet (v_radius2).  The ring is the
         * annulus between the planet's silhouette and the shell's
         * silhouette, at the shell's REAL depth, so it never z-fights or
         * flashes against the planet's limb.  Opaque - no transparency
         * or additive stacking. */
        vec3 dir = normalize(v_pos);
        vec3 oc = v_center;
        float Rs = v_radius;
        float Rp = max(v_radius2, 1e-12);
        float l = length(oc);
        float b = dot(dir, oc);
        vec3 cr = cross(dir, oc);
        float h2 = dot(cr, cr);
        if (Rs * Rs - h2 < 0.0) discard;   /* ray misses the shell */
        if (Rp * Rp - h2 >= 0.0) discard;  /* over the planet's disk */
        float sq = sqrt(Rs * Rs - h2);
        float t = l < Rs ? b + sq : b - sq;   /* near shell wall */
        if (t < 1e-6) discard;
        vec3 hit = dir * t;
        vec3 nrm = (hit - oc) / Rs;
        if (l < Rs) nrm = -nrm;
        float depth = 0.5 * (u_fcoef * log2(max(1e-6, 1.0 + hit.z)) - 1.0)
                      + 0.5;
        gl_FragDepth = clamp(depth, 0.0, 1.0);
        float sun = 0.45 + 0.55 * max(0.0, dot(nrm, normalize(u_light)));
        frag = vec4(u_color.rgb * sun, 1.0);
        return;
    }
    if (u_glow != 0) {
        vec3 off = v_pos - v_center;
        float r = length(off) / max(v_radius, 1e-12);
        float a = u_color.a * max(0.0, 1.0 - r);
        a *= a;
        if (a < 0.004) discard;
        frag = vec4(u_color.rgb, a);
        return;
    }
    vec3 dir = normalize(v_pos);
    vec3 oc = v_center;
    float R = v_radius;
    float l = length(oc);
    /* Stable sphere intersection from the camera at the origin: the
     * perpendicular distance h = |dir x oc| avoids the catastrophic
     * float32 cancellation of |oc|^2 - b^2 at huge camera distances. */
    float b = dot(dir, oc);
    vec3 cr = cross(dir, oc);
    float h2 = dot(cr, cr);
    float disc = R * R - h2;
    if (disc < 0.0) discard;          /* ray misses (outside only) */
    float sq = sqrt(disc);
    bool inside = l < R;              /* camera inside the sphere */
    float t = inside ? b + sq : b - sq;   /* far wall vs front surface */
    if (t < 1e-6) discard;
    vec3 hit = dir * t;
    vec3 nrm = (hit - oc) / R;
    if (inside) nrm = -nrm;
    float depth = 0.5 * (u_fcoef * log2(max(1e-6, 1.0 + hit.z)) - 1.0) + 0.5;
    gl_FragDepth = clamp(depth, 0.0, 1.0);
    vec3 col;
    float rim = pow(1.0 - abs(dot(nrm, dir)), 3.0);
    if (u_has_tex != 0) {
        /* Equirectangular map: rotate the camera-space normal into the
         * body-fixed frame (u_texrot) and sample the DXT map.  The maps
         * are stored south-up (row 0 = south pole), so v increases with
         * latitude: v = 0.5 + asin(z)/pi.
         *
         * Per-pixel mip via textureGrad: the UV gradients are derived from
         * the smooth BODY-FIXED NORMAL b (not from u/v themselves), so the
         * longitude seam (u jumps 1->0) cannot blow the derivative up into a
         * blur band, and the mip is selected to match the true local texel
         * density: sharp (fine) at the disk centre, coarser at the
         * foreshortened limb and the map's compressed poles.  The gradient
         * vectors also let the driver apply anisotropic filtering on oblique
         * minification, which keeps the surface crisp without shimmer. */
        vec3 b = normalize(u_texrot * nrm);
        float u = 0.5 + atan(b.x, b.y) / 6.28318530718;
        float v = 0.5 + asin(clamp(b.z, -1.0, 1.0)) / 3.14159265359;
        {
            vec3 dbx = dFdx(b);
            vec3 dby = dFdy(b);
            float d2 = max(b.x * b.x + b.y * b.y, 1e-6);
            float ic = 1.0 / max(sqrt(max(1.0 - b.z * b.z, 1e-6)), 1e-6);
            float dux = (b.x * dbx.y - b.y * dbx.x) / d2 / 6.28318530718;
            float duy = (b.x * dby.y - b.y * dby.x) / d2 / 6.28318530718;
            float dvx = dbx.z * ic / 3.14159265359;
            float dvy = dby.z * ic / 3.14159265359;
            col = textureGrad(u_tex, vec2(u, v), vec2(dux, dvx),
                              vec2(duy, dvy)).rgb * u_color.rgb;
        }
        if (u_emissive == 0) {
            float diff = max(0.0, dot(nrm, normalize(u_light)));
            col *= 0.22 + 0.95 * diff;
            col += vec3(0.40, 0.45, 0.50) * rim;
        }
    } else if (u_emissive != 0) {
        float erim = pow(1.0 - abs(dot(nrm, dir)), 2.0);
        col = u_color.rgb * (0.95 + 0.60 * erim);
    } else {
        float diff = max(0.0, dot(nrm, normalize(u_light)));
        col = u_color.rgb * (0.22 + 0.95 * diff) + vec3(0.40, 0.45, 0.50) * rim;
    }
    frag = vec4(col, u_color.a);
}
