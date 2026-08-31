#ifndef PRINCIPIA_BUILD_H
#define PRINCIPIA_BUILD_H

/* ------------------------------------------------------------------ */
/* Release-mode switch.                                                */
/*                                                                     */
/* Define PRINCIPIA_RELEASE (`make release`, i.e. -DPRINCIPIA_RELEASE) */
/* for shipped builds.  In release mode every dev/test-only surface is */
/* compiled OUT of the binary:                                         */
/*                                                                     */
/*   - ALL command-line switches (--config, --settings, --screenshot,  */
/*     --save, --track, --zoom, --pitch, --yaw, --dist, every          */
/*     --test-* harness).  The only switch left is --load, which the   */
/*     game's own savepoint picker / death-reload uses to restart into */
/*     a world (an internal handoff, not a user-facing option).        */
/*   - the PRINCIPIA_DATA / PRINCIPIA_TEX / PRINCIPIA_LANG /           */
/*     PRINCIPIA_AUTOLAUNCH / PRINCIPIA_DEBUG_TEARDOWN /               */
/*     PRINCIPIA_TEST_FULL_HORIZON / PRINCIPIA_BENCH /                 */
/*     PRINCIPIA_WARP_RATE / PRINCIPIA_DEBUG env hooks,                */
/*   - the benchmark loop and the debug body/marker dumps,             */
/*   - the script-injection and per-harness frame drivers.             */
/*                                                                     */
/* Everything static (scenario, bodies, campaign, language tables,     */
/* shaders) comes from the packed + obfuscated res00.dat; the only     */
/* external file is settings.json (cwd, language only).  The default   */
/* build (no define) is the dev build: the harnesses run under         */
/* `make test` (SDL_VIDEODRIVER=offscreen).                            */
/*                                                                     */
/* Use PRINCIPIA_DEV (a 0/1 constant) instead of testing the define    */
/* directly so the intent stays readable:                              */
/*       #if PRINCIPIA_DEV                                             */
/*       ... dev-only code ...                                         */
/*       #endif                                                        */
/* ------------------------------------------------------------------ */
#ifdef PRINCIPIA_RELEASE
#define PRINCIPIA_DEV 0
#else
#define PRINCIPIA_DEV 1
#endif

#endif /* PRINCIPIA_BUILD_H */
