#ifndef ECD_PAD_H
#define ECD_PAD_H

#include <psp2/ctrl.h>

/* Vita stick and buttons -> the game's GameLogic (see pad.c). */
void ecd_pad_bind(void *(*sym)(const char *name));  /* libmono symbol lookup */
void ecd_pad_frame(const SceCtrlData *c);            /* game thread, each frame */
int ecd_pad_hud_hidden(void);                        /* the on-screen controls are to be hidden */

#endif
