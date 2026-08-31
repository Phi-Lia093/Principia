#ifndef PLANOPT_H
#define PLANOPT_H

#include <stdbool.h>

#include "physics.h"

/* Flight-plan optimizer (the reference's FlightPlanOptimizer): gradient
 * descent over one manoeuvre's parameters (burn time + T/N/B Δv) to hit a
 * target on the coast that follows it:
 *
 *   kind 0 - periapsis altitude (m above the centre body's radius)
 *   kind 1 - inclination (rad) of the osculating orbit at the coast start
 *
 * Every metric evaluation temporarily rewrites the node, re-integrates the
 * plan trajectory (system_integrate_plan) and reads the per-coast analysis,
 * so the optimised node reflects the full multi-burn plan.  Runs on a copy of
 * the system; on success the optimised node is written back into
 * sys->plan_set.  `cancel` (may be NULL) is polled between iterations so the
 * caller can stop a long run. */

/* Optimize `node` of the selected plan.  `center` is the reference body the
 * coast's periapsis/inclination is measured against (-1 = the ship's parent,
 * the default).  Returns true when the optimizer ran (a local optimum may or
 * may not have been reached); false when the node is invalid/executed or the
 * metric cannot be evaluated.  `progress` (0..1) is updated as the iterations
 * run. */
bool plan_optimize(System *sys, int node, int kind, double target, int center,
                   volatile const bool *cancel, double *progress);

#endif /* PLANOPT_H */
