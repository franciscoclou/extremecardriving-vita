#ifndef ECD_IMPORTS_H
#define ECD_IMPORTS_H

/* name -> implementation table for every import of libmono.so, libmain.so
 * and libunity.so. Anything not listed (and not exported by an earlier
 * library) gets so_util's plt0_stub, which logs the symbol's name and
 * aborts when it is first called. `python3 -I scripts/so_imports.py`
 * lists what is still missing. */

#include "loader/so_util.h"

extern const so_default_dynlib ecd_dynlib[];
extern const int ecd_dynlib_size;   /* in bytes, as so_resolve wants it */

#endif /* ECD_IMPORTS_H */
