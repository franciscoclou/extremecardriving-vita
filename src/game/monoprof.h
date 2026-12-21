/* Mono JIT / class / assembly load profiler (development builds only).
 * See monoprof.c. */
#ifndef ECD_MONOPROF_H
#define ECD_MONOPROF_H

/* Installs Mono profiler hooks; sym resolves libmono exports. Call
 * before the runtime starts (from the mono_set_defaults interposer). */
void ecd_monoprof_install(void *(*sym)(const char *name));
/* Game thread, once a frame: logs frames that spent time in the JIT. */
void ecd_monoprof_frame(void);

#endif
