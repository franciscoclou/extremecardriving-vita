/* Faster version of libunity's camera culling loop. See cull.c. */
#ifndef ECD_CULL_H
#define ECD_CULL_H

#include <stdint.h>

void ecd_cull_bind(uintptr_t unity_base);
/* Replaces libunity+0x10fff0 (culling parameters, output lists). */
void ecd_cull(const uint8_t *params, void *out_lists);

#endif
