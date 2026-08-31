#ifndef LANG_H
#define LANG_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Minimal manual i18n (no library): translations live in a text file
 * "lang/<code>.lang" with one "key:message" pair per line ('#' comments and
 * blank lines ignored).  English is built in, so a missing key or a missing
 * file always falls back to English - the game is never left showing raw
 * keys.
 *
 * Threading: lang_load() runs once at startup, before the UI thread starts;
 * everything after that is read-only, so T() needs no lock. */

/* Load (or replace) the translation table from `path`.  Never fails hard:
 * on any error the built-in English table stays in effect. */
void lang_load(const char *path);

/* Language code of the last successful lang_load() ("" if none). */
const char *lang_code(void);

/* Localized text for `key`, English fallback if unknown. */
const char *T(const char *key);

#ifdef __cplusplus
}
#endif

#endif /* LANG_H */
