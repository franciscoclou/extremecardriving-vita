/* Android NDK (libandroid) stand-ins for libunity and libmain.
 *
 * No sensors yet (tilt from SceMotion is still to do), one fake native
 * window of 960x544, and a looper that reports input.c's queue when it
 * has events and otherwise times out. Input events live in input.c.
 * Each stand-in logs its first call, so the log shows which of them the
 * game actually reaches.
 */
#include "android/gles.h"
#include "android/input.h"
#include "platform/log.h"

#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <sys/types.h>
#include <stdlib.h>
#include <string.h>

#define SOFTFP __attribute__((pcs("aapcs")))
#define FIRST(name) do { static int once_; if (!once_++) LOGI("NDK: first call to " name); } while (0)

/* Distinct non-NULL handles. */
static int s_window, s_looper, s_sensor_mgr, s_sensor_queue;

void *ecd_ndk_window(void) { return &s_window; }

/* ANativeWindow */
static void *n_ANativeWindow_fromSurface(void *env, void *surface)
{
    (void)env;
    LOGI("NDK: ANativeWindow_fromSurface(%p) -> %p", surface, (void *)&s_window);
    return &s_window;
}
static void n_ANativeWindow_acquire(void *w) { (void)w; }
static void n_ANativeWindow_release(void *w) { (void)w; }
static int32_t n_ANativeWindow_setBuffersGeometry(void *w, int32_t width, int32_t height, int32_t fmt)
{
    (void)w;
    LOGI("NDK: ANativeWindow_setBuffersGeometry(%d, %d, format %d)", width, height, fmt);
    return 0;
}
static int32_t n_ANativeWindow_getWidth(void *w)  { (void)w; return 960; }
static int32_t n_ANativeWindow_getHeight(void *w) { (void)w; return 544; }
static int32_t n_ANativeWindow_getFormat(void *w) { (void)w; return 1; }

/* ALooper: always "timed out" (ALOOPER_POLL_TIMEOUT). A positive timeout
 * is slept (capped), a negative one ("forever") becomes one frame. */
#define ALOOPER_POLL_TIMEOUT (-3)
static void *n_ALooper_prepare(int opts) { (void)opts; FIRST("ALooper_prepare"); return &s_looper; }
static void *n_ALooper_forThread(void) { return &s_looper; }
static void n_ALooper_wake(void *l) { (void)l; }
static int n_ALooper_pollAll(int timeout, int *fd, int *events, void **data)
{
    static int logged;
    if (!logged++) LOGI("NDK: first ALooper_pollAll(timeout %d)", timeout);
    if (fd) *fd = -1;
    if (events) *events = 0;
    if (data) *data = NULL;
    int ident = ecd_input_pending(data);
    if (ident) return ident;            /* input.c's queue has events */
    if (timeout > 0) sceKernelDelayThread((timeout > 100 ? 100 : timeout) * 1000);
    else if (timeout < 0) sceKernelDelayThread(16000);
    return ALOOPER_POLL_TIMEOUT;
}

/* ASensor: no sensors at all (getDefaultSensor -> NULL). */
static void *n_ASensorManager_getInstance(void) { FIRST("ASensorManager_getInstance"); return &s_sensor_mgr; }
static int n_ASensorManager_getSensorList(void *m, void ***list) { (void)m; if (list) *list = NULL; return 0; }
static void *n_ASensorManager_getDefaultSensor(void *m, int type)
{
    (void)m;
    LOGI("NDK: ASensorManager_getDefaultSensor(type %d) -> none", type);
    return NULL;
}
static void *n_ASensorManager_createEventQueue(void *m, void *l, int id, void *cb, void *data)
{ (void)m; (void)l; (void)id; (void)cb; (void)data; return &s_sensor_queue; }
static int n_ASensorManager_destroyEventQueue(void *m, void *q) { (void)m; (void)q; return 0; }
static int n_ASensorEventQueue_enableSensor(void *q, void *s) { (void)q; (void)s; return -1; }
static int n_ASensorEventQueue_disableSensor(void *q, void *s) { (void)q; (void)s; return 0; }
static int n_ASensorEventQueue_setEventRate(void *q, void *s, int32_t us) { (void)q; (void)s; (void)us; return 0; }
static int n_ASensorEventQueue_hasEvents(void *q) { (void)q; return 0; }
static ssize_t n_ASensorEventQueue_getEvents(void *q, void *ev, size_t n) { (void)q; (void)ev; (void)n; return 0; }
static const char *n_ASensor_getName(void *s) { (void)s; return "none"; }
static const char *n_ASensor_getVendor(void *s) { (void)s; return "none"; }
static int n_ASensor_getType(void *s) { (void)s; return 0; }
static SOFTFP float n_ASensor_getResolution(void *s) { (void)s; return 0.0f; }
static int n_ASensor_getMinDelay(void *s) { (void)s; return 0; }

/* AConfiguration (libmain): a zeroed blob; nothing reads it yet. */
static void *n_AConfiguration_new(void) { return calloc(1, 64); }
static void n_AConfiguration_delete(void *c) { free(c); }
static void n_AConfiguration_fromAssetManager(void *c, void *am) { (void)c; (void)am; }

#define N(n) { #n, (uintptr_t)&n_##n }
#define AS(name, fn) { name, (uintptr_t)&fn }

const so_default_dynlib ecd_ndk_dynlib[] = {
    N(ANativeWindow_fromSurface), N(ANativeWindow_acquire), N(ANativeWindow_release),
    N(ANativeWindow_setBuffersGeometry), N(ANativeWindow_getWidth), N(ANativeWindow_getHeight),
    N(ANativeWindow_getFormat),
    N(ALooper_prepare), N(ALooper_forThread), N(ALooper_wake), N(ALooper_pollAll),
    N(ASensorManager_getInstance), N(ASensorManager_getSensorList),
    N(ASensorManager_getDefaultSensor), N(ASensorManager_createEventQueue),
    N(ASensorManager_destroyEventQueue), N(ASensorEventQueue_enableSensor),
    N(ASensorEventQueue_disableSensor), N(ASensorEventQueue_setEventRate),
    N(ASensorEventQueue_hasEvents), N(ASensorEventQueue_getEvents),
    N(ASensor_getName), N(ASensor_getVendor), N(ASensor_getType),
    N(ASensor_getResolution), N(ASensor_getMinDelay),

    N(AConfiguration_new), N(AConfiguration_delete), N(AConfiguration_fromAssetManager),
};
const int ecd_ndk_dynlib_size = (int)sizeof(ecd_ndk_dynlib);
