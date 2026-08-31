#ifndef CHALLENGE_H
#define CHALLENGE_H

#include <stdbool.h>

#include "physics.h"

/* Config-driven challenge levels (config/campaign.json).  Each level starts
 * the single ship on a Keplerian orbit around a named centre body (six
 * classical elements), where some elements are player-editable and the rest
 * are fixed by the config.  Code-side triggers (SOI entry, orbit-element
 * match with a configurable error tolerance, elapsed time, cumulative Δv,
 * low altitude) run actions: a paged message overlay (freezes the sim), a
 * toast, or the level-complete / level-failed result screen.  Star ratings
 * are judged from the used sim time and the used Δv. */

#define CH_MAX_TRIGGERS 16
#define CH_MAX_ACTIONS   4
#define CH_MAX_PAGES     8
#define CH_MAX_MSG      16
#define CH_MAX_LEVELS   32

typedef enum {
    CH_TRIG_SOI = 0,     /* ship's parent (SOI) body name == body */
    CH_TRIG_ORBIT,       /* orbit elements around `center` within tolerances */
    CH_TRIG_TIME,        /* sim time since level start >= target (s) */
    CH_TRIG_DV,          /* Δv used since level start >= target (m/s) */
    CH_TRIG_ALT,         /* radar altitude <= target (m) */
} ChallengeTriggerType;

typedef enum {
    CH_ACT_MESSAGE = 0,  /* paged modal overlay (freezes the sim) */
    CH_ACT_COMPLETE,     /* level finished: stars, result overlay */
    CH_ACT_FAIL,         /* level finished: failed overlay */
    CH_ACT_FEEDBACK,     /* non-blocking HUD/panel toast */
} ChallengeActionType;

/* One orbit-element target of a CH_TRIG_ORBIT trigger. */
typedef struct {
    bool   enabled;
    double value;        /* target value (a in m, angles in rad) */
    double tol;          /* relative tolerance (0.05 = 5%); 0 = exact-ish */
} ChallengeOrbitTarget;

typedef struct {
    ChallengeTriggerType type;
    char body[40];                   /* SOI target body / orbit centre body */
    ChallengeOrbitTarget orbit[6];   /* a, e, inc, raan, argp, nu */
    double target;                   /* time / dv / altitude threshold */
    bool once;
    bool fired;
    ChallengeActionType actions[CH_MAX_ACTIONS];
    int n_actions;
    char *msg_pages[CH_MAX_PAGES];   /* owned strings */
    int n_msg_pages;
    char feedback[160];
} ChallengeTrigger;

typedef struct {
    char id[40];
    char title[96];                  /* literal or "key:<lang key>" */
    char desc[256];
    char config[128];                /* scenario config path */
    char center[40];                 /* centre body for the initial elements */
    double el_value[6];              /* a, e, inc, raan, argp, nu */
    bool   el_editable[6];
    double el_step[6];
    ChallengeTrigger triggers[CH_MAX_TRIGGERS];
    int n_triggers;
    double star_time[3];             /* best (3) .. minimum (1) star budgets */
    double star_dv[3];
    int n_star_tiers;
    bool fail_on_death;
} ChallengeLevel;

typedef struct {
    bool unlock_sequential;
    int n_levels;
    ChallengeLevel levels[CH_MAX_LEVELS];
} ChallengeCampaign;

/* Runtime state of the active level play-through (one at a time). */
typedef struct {
    bool   active;
    int    level;            /* index into the campaign's levels */
    double start_time;       /* sys.sim_time when the level began */
    double start_dv;         /* ship.dv_used when the level began */
    double editable[6];      /* the player's element choices (rad for angles) */
    bool   complete;
    bool   failed;
    double used_time, used_dv;
    int    stars;
    /* Message modal: a paged panel that freezes the sim.  `queue` holds the
     * trigger indices whose MESSAGE actions are pending (a level can fire
     * several triggers in one frame); queue_i is the current one, and the
     * panel pages through its msg_pages. */
    bool modal_open;
    int  queue[CH_MAX_MSG];
    int  queue_n, queue_i;
    int  page, n_pages;
} ChallengeState;

/* Parse config/campaign.json.  Returns false (with a diagnostic on stderr)
 * on any error.  `camp` must be zeroed by the caller; challenge_free frees
 * the owned message-page strings. */
bool challenge_load(const char *path, ChallengeCampaign *camp);
void challenge_free(ChallengeCampaign *camp);

/* Materialise the level's ship on an ALREADY-INITIALISED system (the game
 * loads the scenario config + kernel before entering the level).  Drops any
 * existing BODY_SHIP and places exactly one ship on the given orbit elements
 * around `lv->center`; the ship's BodyDef is `rocket` (the scenario's launch
 * template, captured before stripping).  `el` overrides the level's element
 * values when non-NULL (the player's editable choices).  Returns false on
 * any error (unknown centre body, bad elements, degenerate orbit). */
bool challenge_launch(const ChallengeLevel *lv, System *sys,
                      const BodyDef *rocket, const double el[6]);

/* Begin the play-through of level `level` at the current system state. */
void challenge_start(ChallengeState *st, int level, const System *sys);

/* Evaluate all triggers against the live state and fire their actions.
 * Call once per game frame after the sim advanced.  Non-firing triggers are
 * free; a MESSAGE action that fires while one is already open is queued. */
void challenge_check(ChallengeState *st, ChallengeCampaign *camp,
                     const System *sys);

/* Highest star tier (3..0) whose BOTH time and dv budgets are met. */
int challenge_stars(const ChallengeLevel *lv, double used_time, double used_dv);

/* The current message-page text (T()-resolved) or NULL when no modal. */
const char *challenge_msg_text(const ChallengeState *st,
                               const ChallengeCampaign *camp);

/* Modal navigation.  close() dismisses the current page/queue (returns true
 * while the modal is still open - i.e. a next queued message took its
 * place); next()/prev() move within the page list. */
bool challenge_modal_close(ChallengeState *st, const ChallengeCampaign *camp);
void challenge_modal_next(ChallengeState *st, const ChallengeCampaign *camp);
void challenge_modal_prev(ChallengeState *st, const ChallengeCampaign *camp);

/* Progress: best stars per level id (index-aligned with the campaign's
 * levels).  Load returns the count read; save writes the whole array. */
int challenge_progress_load(const char *path, const ChallengeCampaign *camp,
                            int *stars, int n_levels);
void challenge_progress_save(const char *path, const ChallengeCampaign *camp,
                             const int *stars, int n_levels);

/* Resolve a config text: "key:foo" -> T("foo"), anything else -> the
 * literal string. */
const char *challenge_resolve_text(const char *s);

#endif /* CHALLENGE_H */

