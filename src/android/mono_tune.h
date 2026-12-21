#ifndef ECD_MONO_TUNE_H
#define ECD_MONO_TUNE_H

#include <stdint.h>

/* Resolve the real mono_set_defaults from libmono. */
void ecd_mono_tune_bind(void *(*sym)(const char *name));
/* libunity's mono_set_defaults import (see mono_tune.c). */
void ecd_mono_set_defaults(int verbose, uint32_t opts);

#endif
