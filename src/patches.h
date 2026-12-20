#ifndef ECD_PATCHES_H
#define ECD_PATCHES_H

#include "loader/so_util.h"

/* Fixed-address patches to libmono.so 4.17.6 (src/patches.c).
 * Returns -1 if any preimage did not match. */
int ecd_patch_libmono(const so_module *mono);

#endif /* ECD_PATCHES_H */
