/* The port's C# add-on (mod/EcdsMod.cs, embedded as mod/ecds_mod.dll). */
#ifndef ECD_GAME_MOD_H
#define ECD_GAME_MOD_H

#include <stdint.h>

#define ECD_MOD_MENU  1   /* a menu is up: the pad must not drive */
#define ECD_MOD_MODAL 2   /* our own page is up: no touches or BACK for the game */

void ecd_mod_bind(void *(*sym)(const char *name));
/* Load the DLL; call once Assembly-CSharp is loaded and IL-patched. */
void ecd_mod_load(void);
/* Before each nativeRender. Returns ECD_MOD_* bits. */
int ecd_mod_frame(uint32_t buttons, int lx, int ly, int rx, int ry, int touching);
int ecd_mod_mode(void);

#endif
