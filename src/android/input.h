#ifndef ECD_INPUT_H
#define ECD_INPUT_H

#include "loader/so_util.h"

/* The fake AInputQueue libunity polls (see input.c). */
void ecd_input_init(void);
void ecd_input_poll(void);              /* game thread, before nativeRender */
int  ecd_input_pending(void **data);    /* looper ident if events wait, else 0 */

/* From the C# add-on (game/mod.c): a finger tap at a screen pixel, and a
 * press of Android's BACK, both spread over the next frames. */
void ecd_input_tap(int x, int y);
void ecd_input_back(void);

extern const so_default_dynlib ecd_input_dynlib[];
extern const int ecd_input_dynlib_size; /* bytes */

#endif
