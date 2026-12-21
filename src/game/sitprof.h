/* Call-site profiler for the libraries' ARM code (development builds
 * only). See sitprof.c. */
#ifndef ECD_SITPROF_H
#define ECD_SITPROF_H

#include "loader/so_util.h"

/* Hooks the sites listed in ux0:data/ecds/sitprof.txt, if it exists.
 * Call on the game thread, after the libraries are relocated. */
void ecd_sitprof_install(so_module *unity, so_module *mono);
/* Game thread, once a frame. */
void ecd_sitprof_frame(void);
/* Main loop, after nativeRender #frame (see "after" in sitprof.c). */
void ecd_sitprof_main_frame(unsigned frame);

#endif
