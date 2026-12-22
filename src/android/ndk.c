/* Android NDK (libandroid) stand-ins for libunity and libmain.
 *
 * The accelerometer from SceMotion (tilt steering), one fake native
 * window of 960x544, and a looper that reports input.c's queue when it
 * has events and otherwise times out. Input events live in input.c.
 * Each stand-in logs its first call, so the log shows which of them the
 * game actually reaches.
 */
#include "android/gles.h"
#include "android/input.h"
#include "platform/log.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/motion.h>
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
#define ALOOPER_POLL_CALLBACK (-2)
static int sensor_callback(void);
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
    if (sensor_callback()) return ALOOPER_POLL_CALLBACK;
    if (timeout > 0) sceKernelDelayThread((timeout > 100 ? 100 : timeout) * 1000);
    else if (timeout < 0) sceKernelDelayThread(16000);
    return ALOOPER_POLL_TIMEOUT;
}

/* ASensor: the accelerometer, from SceMotion; nothing else.
 *
 * libunity polls ASensorEventQueue_hasEvents/getEvents itself, once a
 * frame (libunity+0x3e6d08), and takes Input.acceleration as
 * -data/9.80665 (constant at +0x3e759c), remapped by display rotation
 * (ours is 0, so as is). The Vita reports gravity in g (lying face up:
 * z = -1), which is already Unity's convention, so the event carries
 * -9.80665 * the Vita's reading: Unity then sees the Vita's own values.
 * In the game's tilt mode CarMain.SendInput steers with
 * clamp(acceleration.x * 1.3, -1, 1). The left stick, when deflected,
 * replaces x (ecd_sensor_override_x), so the stick steers in tilt mode
 * too. */
#define ASENSOR_TYPE_ACCELEROMETER 1
#define STD_GRAVITY 9.80665f

typedef struct {
    int32_t version, sensor, type, reserved0;
    int64_t timestamp;                  /* ns */
    float data[16];
    uint32_t flags;
    int32_t reserved1[3];
} asensor_event;                        /* 104 bytes, as libunity reads it */
_Static_assert(sizeof(asensor_event) == 104, "ASensorEvent is 104 bytes");

static int s_accel;                     /* the one sensor's handle */
static int s_accel_on;
static int32_t s_rate_us = 16666;
static uint64_t s_last_event_us;
static volatile float s_override_x = 0.0f;
static volatile int s_override_on;

void ecd_sensor_override_x(int on, float x)
{
    s_override_x = x;
    s_override_on = on;
}

static void *n_ASensorManager_getInstance(void) { FIRST("ASensorManager_getInstance"); return &s_sensor_mgr; }
static int n_ASensorManager_getSensorList(void *m, void ***list)
{
    static void *one[1] = { &s_accel };
    (void)m;
    if (list) *list = one;
    return 1;
}
static void *n_ASensorManager_getDefaultSensor(void *m, int type)
{
    (void)m;
    LOGI("NDK: ASensorManager_getDefaultSensor(type %d) -> %s", type,
         type == ASENSOR_TYPE_ACCELEROMETER ? "SceMotion accelerometer" : "none");
    return type == ASENSOR_TYPE_ACCELEROMETER ? &s_accel : NULL;
}
/* libunity passes a looper callback (libunity+0x3dd3a4: ident 2), which
 * reads the queue; ALooper_pollAll calls it when an event is due, as
 * Android's looper does when the queue's fd is readable. */
typedef int (*looper_cb)(int fd, int events, void *data);
static looper_cb s_sensor_cb;
static void *s_sensor_cb_data;
static void *n_ASensorManager_createEventQueue(void *m, void *l, int id, void *cb, void *data)
{
    (void)m; (void)l;
    LOGI("NDK: ASensorManager_createEventQueue(ident %d, callback %p)", id, cb);
    s_sensor_cb = (looper_cb)cb;
    s_sensor_cb_data = data;
    return &s_sensor_queue;
}
static int n_ASensorManager_destroyEventQueue(void *m, void *q) { (void)m; (void)q; return 0; }
static int n_ASensorEventQueue_enableSensor(void *q, void *s)
{
    (void)q;
    if (s != &s_accel) return -1;
    if (!s_accel_on) {
        int r = sceMotionStartSampling();
        LOGI("NDK: accelerometer on (sceMotionStartSampling %#x)", (unsigned)r);
        s_accel_on = 1;
    }
    return 0;
}
static int n_ASensorEventQueue_disableSensor(void *q, void *s)
{
    (void)q;
    if (s == &s_accel && s_accel_on) {
        sceMotionStopSampling();
        s_accel_on = 0;
        LOGI("NDK: accelerometer off");
    }
    return 0;
}
static int n_ASensorEventQueue_setEventRate(void *q, void *s, int32_t us)
{
    (void)q; (void)s;
    s_rate_us = us > 0 ? us : 16666;
    return 0;
}
/* One event per rate period: libunity drains the queue every frame. */
static int accel_due(void)
{
    return s_accel_on && sceKernelGetProcessTimeWide() - s_last_event_us >= (uint64_t)s_rate_us;
}
static int sensor_callback(void)
{
    if (!s_sensor_cb || !accel_due()) return 0;
    s_sensor_cb(-1, 1 /* ALOOPER_EVENT_INPUT */, s_sensor_cb_data);
    return 1;
}
static int n_ASensorEventQueue_hasEvents(void *q) { (void)q; return accel_due(); }
static ssize_t n_ASensorEventQueue_getEvents(void *q, void *ev, size_t n)
{
    SceMotionSensorState st;
    asensor_event *e = ev;
    (void)q;
    if (!e || n < 1 || !accel_due()) return 0;
    if (sceMotionGetSensorState(&st, 1) < 0) return 0;
    s_last_event_us = sceKernelGetProcessTimeWide();
    memset(e, 0, sizeof(*e));
    e->version = (int32_t)sizeof(*e);
    e->sensor = 1;
    e->type = ASENSOR_TYPE_ACCELEROMETER;
    e->timestamp = (int64_t)s_last_event_us * 1000;
    float x = s_override_on ? s_override_x : st.accelerometer.x;
    e->data[0] = -STD_GRAVITY * x;
    e->data[1] = -STD_GRAVITY * st.accelerometer.y;
    e->data[2] = -STD_GRAVITY * st.accelerometer.z;
    {
        static unsigned count;
        if (count++ % 300 == 0)
            LOGI("NDK: accelerometer (Vita, g) %.2f %.2f %.2f%s", st.accelerometer.x,
                 st.accelerometer.y, st.accelerometer.z, s_override_on ? " (x from the stick)" : "");
    }
    return 1;
}
static const char *n_ASensor_getName(void *s) { (void)s; return "Vita accelerometer"; }
static const char *n_ASensor_getVendor(void *s) { (void)s; return "Sony"; }
static int n_ASensor_getType(void *s) { return s == &s_accel ? ASENSOR_TYPE_ACCELEROMETER : 0; }
static SOFTFP float n_ASensor_getResolution(void *s) { (void)s; return 0.01f; }
static int n_ASensor_getMinDelay(void *s) { (void)s; return 10000; }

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
