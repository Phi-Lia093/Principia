#ifndef RENDER_H
#define RENDER_H

#include <SDL2/SDL_ttf.h>

#include "camera.h"
#include "frame.h"
#include "gl.h"
#include "physics.h"
#include "prediction.h"

typedef struct {
    TTF_Font *font;
    int winw, winh;
} Renderer;

typedef struct {
    double warp_rate;      /* animated time-warp rate (sim-s per real s; 0 = frozen) */
    double dv_increment;
    int selected;
    const Frame *frame;   /* reference frame used for this frame's projection */
    const struct UIState *ui;   /* temp UI feedback snapshot, or NULL */
    int mouse_x, mouse_y; /* game-window mouse position (-1 = unknown) */
    const Trail *history;       /* live per-body history trails, or NULL */
    double history_window;      /* show only the last N seconds of history */
    bool show_orbit_labels;     /* draw the Ap/Pe/AN/DN markers + labels */
    bool debug;                 /* PRINCIPIA_DEBUG / settings debug.verbose */
} HudState;

/* What a rendered frame learned, for the caller's event loop: the on-screen
 * Ap/Pe/AN/DN marker hit areas (hover gating + right-click pinning) and
 * whether a tooltip was drawn. */
typedef struct {
    int n_markers;              /* hit areas filled below */
    SDL_Rect marker_rects[256]; /* screen-space hover areas of drawn markers */
    int marker_kinds[256];      /* MARK_* of each marker (for pinning) */
    int marker_idxs[256];       /* index into the apsides/nodes array */
    bool tooltip_visible;       /* an apsis tooltip was drawn */
} RenderOut;

void render_frame(GLRenderer *glr, const Renderer *r, const System *sys,
                  const Prediction *pred, const Camera *cam, const HudState *hud,
                  RenderOut *out);

/* Format a sim-time offset (seconds) as "T+1y 123d 04:05:06" etc. */
void format_time(double t, char *buf, size_t n);

/* Pin / unpin a marker's detail tooltip: right-clicking a marker toggles it
 * so the detail stays visible without hovering.  `kind` is MARK_* (see
 * render.c), `idx` the index into the apsides / nodes array; pinning the
 * same (kind, idx) again unpins. */
void render_pin_marker(int kind, int idx);

#endif
