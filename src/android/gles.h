#ifndef ECD_GLES_H
#define ECD_GLES_H

#include "loader/so_util.h"

/* EGL + GLES2 entry points for the libraries (gles.c). */
extern const so_default_dynlib ecd_gles_dynlib[];
extern const int ecd_gles_dynlib_size;          /* bytes */

/* Android NDK (libandroid) stand-ins: ANativeWindow, ALooper, AInputQueue,
 * AInputEvent/AMotionEvent/AKeyEvent, ASensor*, AConfiguration (ndk.c). */
extern const so_default_dynlib ecd_ndk_dynlib[];
extern const int ecd_ndk_dynlib_size;           /* bytes */

/* The fake ANativeWindow handed out for the UnityPlayer's Surface. */
void *ecd_ndk_window(void);
/* Tilt: while on, the accelerometer's x (in g, Unity's sign) is x. */
void ecd_sensor_override_x(int on, float x);

#endif
