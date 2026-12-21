#ifndef ECD_PATCHES_H
#define ECD_PATCHES_H

#include "loader/so_util.h"

/* Fixed-address patches to libmono.so 4.17.6 (src/patches.c).
 * Returns -1 if any preimage did not match. */
int ecd_patch_libmono(const so_module *mono);

/* Clears BuildSettings.enableDynamicBatching in libunity 4.7.2f1. Call
 * on the game thread once the first nativeRender has returned. */
int ecd_unity_disable_dynamic_batching(const so_module *unity);

/* Fixed-address patches to libunity.so 4.7.2f1 (src/patches.c). */
int ecd_patch_libunity(const so_module *unity);
/* How often the level-load wait loop polled (development aid). */
uint32_t ecd_unity_integrate_polls(void);

#endif /* ECD_PATCHES_H */
