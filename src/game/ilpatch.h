/* Skips C# methods that can only fail on the Vita (see ilpatch.c). */
#ifndef ECD_ILPATCH_H
#define ECD_ILPATCH_H

/* Binds the libmono API; sym resolves libmono exports. */
void ecd_ilpatch_bind(void *(*sym)(const char *name));
/* Game thread, between frames, until it returns 1 (done or given up):
 * applies the patches once Assembly-CSharp is loaded. */
int ecd_ilpatch_apply(void);

#endif
