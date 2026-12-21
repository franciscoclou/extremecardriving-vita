/* Ahead-of-use JIT compilation on a spare core. See jitwarm.c. */
#ifndef ECD_JITWARM_H
#define ECD_JITWARM_H

#include "loader/so_util.h"

/* After libmono is loaded and relocated: resolves its exports and reads
 * the list of the last run. Returns 0 (off if an export is missing). */
int ecd_jitwarm_bind(const so_module *mono, void *(*sym)(const char *name));
/* Before the runtime starts (from the mono_set_defaults interposer):
 * installs the profiler that records compiled methods. */
void ecd_jitwarm_install(void);
/* Game thread, after each nativeRender: starts the warm-up thread after
 * frame 0, stops it later, and saves the list now and then. */
void ecd_jitwarm_frame(unsigned frame);

#endif
