#ifndef CAMERA_H
#define CAMERA_H

#include "physics.h"
#include "vec3.h"

/* Orbit camera: looks at a world-space focus point from a spherical
 * position (yaw, pitch, dist). Z is up. Projects world points to the
 * screen with a simple perspective projection (no GPU, no matrices). */
typedef struct {
    double fx, fy, fz;   /* world focus point */
    double yaw, pitch;   /* radians around focus; full 360° rotation */
    double dist;         /* camera distance from focus (m) */
    double fovy_deg;     /* vertical field of view */
    double dist_min, dist_max;     /* dolly clamp */
    int track_body;      /* body index to follow, or -1 */
    int winw, winh;      /* window size in pixels */
} Camera;

vec3 cam_eye(const Camera *c);

/* Camera right/up/forward unit vectors (world space; Z up).  Used by the HUD
 * to project direction vectors onto the screen (the attitude dial). */
void cam_basis(const Camera *c, vec3 *right, vec3 *up, vec3 *fwd);

/* Project world point w. depth_out (if non-NULL) = distance in front of the
 * camera (>0 in front); when <= 0 the point is behind the camera and the
 * returned screen coords are (-1e9,-1e9). */
vec2 cam_project(const Camera *c, vec3 w, double *depth_out);

/* Screen-space radius of a world-space sphere of radius world_r centered at w. */
double cam_project_radius(const Camera *c, vec3 w, double world_r);

/* Unproject a screen pixel into a world-space ray (for click picking). */
void cam_ray(const Camera *c, double sx, double sy, vec3 *origin, vec3 *dir);

void cam_orbit(Camera *c, double dyaw, double dpitch);
void cam_dolly(Camera *c, double factor);
void cam_fit(Camera *c, const System *sys, int winw, int winh);
void cam_look(Camera *c, vec3 focus);

#endif
