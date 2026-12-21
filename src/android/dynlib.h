#ifndef ECD_DYNLIB_H
#define ECD_DYNLIB_H

#include <stdint.h>
#include "loader/so_util.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const so_default_dynlib ecd_dynlib[];
extern const int ecd_dynlib_size;   /* bytes, as so_resolve wants it */

/* ecd_dynlib + the EGL/GL and NDK tables, built on first use. */
const so_default_dynlib *ecd_dynlib_all(int *size_bytes);

int       dynlib_resolve_module(const so_module *mod, int default_only);
uintptr_t dynlib_lookup(const char *symbol);

#ifdef __cplusplus
}
#endif

#endif // ECD_DYNLIB_H
