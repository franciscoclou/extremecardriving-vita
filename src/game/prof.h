#ifndef ECD_PROF_H
#define ECD_PROF_H

/* Script profiler, development builds only (see prof.c). */
#ifndef ECD_RELEASE
void ecd_prof_bind(void *(*sym)(const char *name));   /* libmono symbols */
void *ecd_prof_runtime_invoke(void *method, void *obj, void **params, void **exc);
void ecd_prof_frame(void);
#else
static inline void ecd_prof_frame(void) {}
#endif

#endif
