/* Android SharedPreferences, as Unity 4.7 uses them for PlayerPrefs.
 *
 * Each preferences file (getSharedPreferences(name, mode)) is one
 * text file under ux0:data/ecds/files/prefs/, rewritten whole on
 * Editor.commit()/apply(). Values keep their Java type. */
#ifndef ECD_PREFS_H
#define ECD_PREFS_H

#include <stdint.h>

typedef struct ecd_prefs ecd_prefs;

/* The store for one preferences file, loaded on first use. Never freed. */
ecd_prefs *ecd_prefs_open(const char *name);

int         ecd_prefs_contains(ecd_prefs *p, const char *key);
int32_t     ecd_prefs_get_int(ecd_prefs *p, const char *key, int32_t def);
int64_t     ecd_prefs_get_long(ecd_prefs *p, const char *key, int64_t def);
float       ecd_prefs_get_float(ecd_prefs *p, const char *key, float def);
int         ecd_prefs_get_bool(ecd_prefs *p, const char *key, int def);
/* NULL (and def) when absent; the pointer stays valid until the key changes. */
const char *ecd_prefs_get_string(ecd_prefs *p, const char *key, const char *def);

void ecd_prefs_put_int(ecd_prefs *p, const char *key, int32_t v);
void ecd_prefs_put_long(ecd_prefs *p, const char *key, int64_t v);
void ecd_prefs_put_float(ecd_prefs *p, const char *key, float v);
void ecd_prefs_put_bool(ecd_prefs *p, const char *key, int v);
void ecd_prefs_put_string(ecd_prefs *p, const char *key, const char *v);
void ecd_prefs_remove(ecd_prefs *p, const char *key);
void ecd_prefs_clear(ecd_prefs *p);

/* Write the file if anything changed since the last save. */
void ecd_prefs_commit(ecd_prefs *p);
/* Wait (2 s at most) until what was committed is on the card. */
void ecd_prefs_flush(void);

#endif
