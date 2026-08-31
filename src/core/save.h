#ifndef SAVE_H
#define SAVE_H

#include <stdbool.h>

#include "camera.h"
#include "physics.h"

/* Save / load (PRAAR v1 world archives - one .pwz file per world, holding
 * every savepoint as a pair of entries: "<savepoint>.state" (the state JSON)
 * and "<savepoint>.hist" (the delta-coded ship-history bin, LZMA'd and
 * XOR-obfuscated inside the archive).  See pack.h for the container format
 * and histenc.h for the history codec.
 *
 * A save captures the full game state:
 *
 *   - the System: bodies (config data + live pos/vel/mass), integrator
 *     config, epoch, ephemeris file, burn-plot frame, and the whole flight-
 *     plan set (all plans, all manoeuvres incl. executed history);
 *   - the view: active reference-frame slot, burn-plot frame slot, predict
 *     exponents, history / fire-predict windows;
 *   - the camera pose.
 *
 * Extensibility policy: every save carries a save_version; the loader IGNORES
 * unknown keys (forward compatibility) and DEFAULTS missing keys (backward
 * compatibility); new fields are always optional; breaking changes bump the
 * version.  Future game features add new top-level sections without
 * invalidating old saves.
 *
 * Legacy `.json` saves (pre-archive builds) are deliberately NOT supported:
 * a save is either a valid PRAAR archive or it does not load. */

#define SAVE_VERSION 2   /* bumped: history moved out of the JSON into the
                            delta-coded .hist entry */

/* Game-level state that lives outside the System (see the fields above). */
typedef struct {
    double cam_yaw, cam_pitch, cam_dist;
    vec3   cam_focus;
    int    cam_track;        /* tracked body, or -1 */
    int    frame_slot;       /* reference-frame slot index (into the game's
                                frame list, rebuilt at load) */
    int    firing_frame_slot;
    int    pred_exp;         /* predict-step exponent (horizon = 2^n s) */
    int    body_pred_exp;    /* body-predict-step exponent (horizon = 2^n s) */
    double history_seconds;
    double fire_predict_seconds;
    char   scenario[256];    /* the config that produced this save */
    /* World identity: the display name shown in the load-world list and the
     * savepoint slot ("latest" for the auto-maintained slot, or a player
     * chosen name).  Both live in the JSON so the load list never shows raw
     * filenames. */
    char   name[128];
    char   savepoint[128];
    /* Challenge/campaign context: which level was being played (index into
     * the campaign's levels, -1 = plain sandbox), the level's start clock /
     * Δv baselines, and the player's editable-element choices so a load can
     * resume the same level state. */
    int    level;
    double level_start_time;
    double level_start_dv;
    double editable[6];
    /* Ship flight history: on WRITE, `history` points at the ship's full live
     * trail (delta-coded into the archive's .hist entry); on READ,
     * `history_loaded` is the decoded trail (owned by the caller, who moves
     * it into the live buffer).  The history is kept in full even though the
     * renderer only windows the last history_seconds. */
    const Trail *history;
    Trail        history_loaded;
} SaveContext;

/* Write (or update) the current state in the world archive `path` under the
 * savepoint `ctx->savepoint` ("latest" when empty).  Existing savepoints are
 * carried over; the archive is rewritten atomically.  Returns false (with a
 * diagnostic on stderr) on failure. */
bool save_write(const System *sys, const SaveContext *ctx, const char *path);

/* Read a savepoint from the world archive `path` into a fresh System +
 * context.  `savepoint` NULL selects "latest".  `sys` is system_init'd and
 * filled; free it with system_free when done.  The anchor is set to the
 * loaded state (rewind works within the loaded session).  The ship history,
 * if present, is decoded into `ctx->history_loaded` (owned by the caller).
 * On success the caller re-opens the ephemeris kernel from
 * sys->ephemeris_file, attaches it and refreshes (see the game's startup).
 * Returns false on failure. */
bool save_read(const char *path, const char *savepoint, System *sys,
               SaveContext *ctx);

/* Lightweight header probe of a savepoint (sim time, ship count, scenario,
 * world name); no System is allocated.  `savepoint` NULL selects "latest".
 * Any out-param may be NULL.  Returns false for unreadable/invalid files. */
bool save_probe(const char *path, const char *savepoint, double *sim_time,
                int *n_ships, char *scenario, size_t scen_len,
                char *name, size_t name_len);

/* Savepoint slots in a world archive ("latest" first, then alphabetical).
 * Returns the number listed (0 when the archive is missing/unreadable). */
int save_list_savepoints(const char *path, char out[][128], int cap);

/* Re-tag a world archive's savepoints with a new display name (the load-world
 * Rename action; the orbit/state data is untouched).  Writes to `to` (atomic)
 * and removes `from` when they differ.  Returns false on failure. */
bool save_rename(const char *from, const char *to, const char *name);

#endif /* SAVE_H */

