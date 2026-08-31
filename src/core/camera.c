#include "camera.h"

#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Camera basis vectors: right, up, forward (z-up convention).  The camera
 * can rotate a full 360° in pitch, so when it looks straight up/down (f
 * parallel to z) the plain cross(f, z) right-vector degenerates to zero;
 * fall back to a perpendicular reference so the basis stays valid. */
void cam_basis(const Camera *c, vec3 *right, vec3 *up, vec3 *forward) {
    vec3 f = v3_sub(v3(c->fx, c->fy, c->fz), cam_eye(c));
    f = v3_norm(f);
    vec3 ref = v3(0, 0, 1);
    if (fabs(v3_dot(f, ref)) > 0.9999) ref = v3(1, 0, 0);
    vec3 r = v3_norm(v3_cross(f, ref));
    vec3 u = v3_cross(r, f);
    *forward = f;
    *right = r;
    *up = u;
}

vec3 cam_eye(const Camera *c) {
    double cp = cos(c->pitch), sp = sin(c->pitch);
    double cy = cos(c->yaw), sy = sin(c->yaw);
    vec3 dir = v3(cp * cy, cp * sy, sp);
    return v3(c->fx + dir.x * c->dist, c->fy + dir.y * c->dist, c->fz + dir.z * c->dist);
}

static double cam_focal(const Camera *c) {
    return (c->winh / 2.0) / tan(c->fovy_deg * M_PI / 360.0);
}

vec2 cam_project(const Camera *c, vec3 w, double *depth_out) {
    vec3 r, u, f;
    cam_basis(c, &r, &u, &f);
    vec3 d = v3_sub(w, cam_eye(c));
    double zv = v3_dot(d, f);
    if (depth_out) *depth_out = zv;
    vec2 s;
    if (zv <= 1e-6) {
        s.x = -1e9;
        s.y = -1e9;
        return s;
    }
    double focal = cam_focal(c);
    double xv = v3_dot(d, r), yv = v3_dot(d, u);
    s.x = c->winw / 2.0 + (xv / zv) * focal;
    s.y = c->winh / 2.0 - (yv / zv) * focal;
    return s;
}

double cam_project_radius(const Camera *c, vec3 w, double world_r) {
    vec3 r, u, f;
    cam_basis(c, &r, &u, &f);
    double zv = v3_dot(v3_sub(w, cam_eye(c)), f);
    if (zv <= 1e-6) return 0.0;
    return world_r * cam_focal(c) / zv;
}

void cam_ray(const Camera *c, double sx, double sy, vec3 *origin, vec3 *dir) {
    vec3 r, u, f;
    cam_basis(c, &r, &u, &f);
    double t = tan(c->fovy_deg * M_PI / 360.0);
    double aspect = c->winh > 0 ? (double)c->winw / (double)c->winh : 1.0;
    double nx = (sx - c->winw / 2.0) / (c->winw / 2.0);
    double ny = (c->winh / 2.0 - sy) / (c->winh / 2.0);
    vec3 d = v3_add(v3_scale(f, 1.0),
                    v3_add(v3_scale(r, nx * t * aspect), v3_scale(u, ny * t)));
    *origin = cam_eye(c);
    *dir = v3_norm(d);
}

void cam_orbit(Camera *c, double dyaw, double dpitch) {
    c->yaw += dyaw;
    c->pitch += dpitch;
    /* Full 360° rotation: wrap pitch into [-π, π] so the camera can fly
     * over the top and under the bottom without accumulating drift. */
    while (c->pitch > M_PI) c->pitch -= 2.0 * M_PI;
    while (c->pitch < -M_PI) c->pitch += 2.0 * M_PI;
}

void cam_dolly(Camera *c, double factor) {
    c->dist *= factor;
    if (c->dist < c->dist_min) c->dist = c->dist_min;
    if (c->dist > c->dist_max) c->dist = c->dist_max;
}

void cam_look(Camera *c, vec3 focus) {
    c->fx = focus.x;
    c->fy = focus.y;
    c->fz = focus.z;
}

void cam_fit(Camera *c, const System *sys, int winw, int winh) {
    c->winw = winw;
    c->winh = winh;
    c->fovy_deg = 45.0;
    c->yaw = 0.6;
    c->pitch = 0.95;
    c->dist_min = 500.0;
    c->dist_max = 1e16;
    c->track_body = -1;
    c->fx = c->fy = c->fz = 0.0;
    if (sys->count > 0) {
        c->fx = sys->bodies[0].pos.x;
        c->fy = sys->bodies[0].pos.y;
        c->fz = sys->bodies[0].pos.z;
    }
    double maxr = 1e6;
    for (int i = 0; i < sys->count; i++) {
        double r = v3_len(sys->bodies[i].pos);
        if (r > maxr) maxr = r;
    }
    double t = tan(c->fovy_deg * M_PI / 360.0);
    c->dist = maxr * 1.4 / t;
}
