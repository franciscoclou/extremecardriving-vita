#ifndef ECD_IMPCOUNT_H
#define ECD_IMPCOUNT_H

/* Import call counter, development builds only (see impcount.c). */
#ifndef ECD_RELEASE
#include "loader/so_util.h"
void ecd_impcount_install(const so_module *mod, const char *lib);  /* after so_resolve */
void ecd_impcount_report(unsigned frames);
void ecd_impcount_bench(void);   /* logs the cost of hot imports */
void ecd_mem_bench(const void *lib, size_t lib_len);

#endif

void ecd_mem_bench(const void *lib, size_t lib_len);

#endif
