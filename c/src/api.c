#include "core_internal.h"

/* Version introspection (the rest of the ABI lives in world.c / integrator.c /
 * ephem_eval.c / gravity.c / atmo.c). */
const char *pc_version(void) { return "0.2.0-m1"; }
int32_t pc_abi_version(void) { return PC_ABI_VERSION; }
