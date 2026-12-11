/* Unity translation unit: compile the C11 kernel as one TU (like the v1
 * physics.c) so the compiler can inline the derivative/force/ephemeris helpers
 * across module boundaries.  The individual .c files remain the source of
 * truth; build.rs compiles this file only. */
#include "world.c"
#include "ephem_eval.c"
#include "gravity.c"
#include "atmo.c"
#include "integrator.c"
#include "api.c"
