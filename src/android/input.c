/* Input for libunity (milestone 6): a fake AInputQueue fed from the
 * Vita's front touch panel and buttons.
 *
 * libunity 4.7 polls the queue itself (FUN_003e32bc, every frame inside
 * nativeRender): ANativeActivity_getInputQueue() (a libmain export we
 * override), ALooper_pollAll(0) -> ident 1 while events wait, then
 * AInputQueue_getEvent until it fails, and back to pollAll, which must
 * time out once the queue is empty. Each event goes to the key handler
 * (FUN_003de8cc: type 1, keycode/meta/action/device), the joystick
 * handler (FUN_003e23bc: source & 0x10), the touch handler (FUN_003ebe00:
 * source & 0x1002, pointer ids, action with the pointer index in bits
 * 8-15, getX/getY, history, event time in ns) and a mouse handler.
 *
 * ecd_input_poll() runs on the game thread before each nativeRender and
 * turns the change since the last frame into Android events: one
 * ACTION_DOWN / POINTER_DOWN per new finger, one ACTION_MOVE if any
 * finger moved, one ACTION_UP / POINTER_UP per lifted finger, and a
 * KeyEvent per button change. Events live until the next poll; Unity
 * drains them all within the frame.
 */
#include "android/input.h"
#include "game/pad.h"
#include "platform/log.h"

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/touch.h>
#include <stdint.h>
#include <string.h>

#define SOFTFP __attribute__((pcs("aapcs")))

#define MAX_PTRS   8
#define MAX_EVENTS 64

/* Android constants */
#define AINPUT_EVENT_TYPE_KEY    1
#define AINPUT_EVENT_TYPE_MOTION 2
#define AINPUT_SOURCE_TOUCHSCREEN 0x1002
#define AINPUT_SOURCE_GAMEPAD     0x0401
#define AINPUT_SOURCE_DPAD        0x0201
#define ACTION_DOWN 0
#define ACTION_UP 1
#define ACTION_MOVE 2
#define ACTION_POINTER_DOWN 5
#define ACTION_POINTER_UP 6
#define TOUCH_DEVICE 1
#define PAD_DEVICE   2

typedef struct {
    int32_t type, source, device, action;
    int32_t keycode, meta, repeat;
    int32_t n;
    int32_t pid[MAX_PTRS];
    float x[MAX_PTRS], y[MAX_PTRS];
    int64_t down_ns, time_ns;
} ecd_event;

static ecd_event s_ev[MAX_EVENTS];
static int s_ev_n, s_ev_next;
static int s_queue;               /* the fake AInputQueue's address */
static int s_attached;            /* attachLooper seen */
static int s_ident = 1;
static void *s_ident_data;

/* Fingers down, in the order they went down (= Android pointer index). */
typedef struct { int vita_id, pid; float x, y; } finger;
static finger s_fingers[MAX_PTRS];
static int s_nfingers;
static int64_t s_down_ns;
static uint32_t s_buttons;

static int64_t now_ns(void) { return (int64_t)sceKernelGetProcessTimeWide() * 1000; }

static ecd_event *new_event(void)
{
    if (s_ev_n == MAX_EVENTS) return NULL;
    ecd_event *e = &s_ev[s_ev_n++];
    memset(e, 0, sizeof(*e));
    e->time_ns = now_ns();
    return e;
}

static void motion(int32_t action)
{
    ecd_event *e = new_event();
    if (!e) return;
    e->type = AINPUT_EVENT_TYPE_MOTION;
    e->source = AINPUT_SOURCE_TOUCHSCREEN;
    e->device = TOUCH_DEVICE;
    e->action = action;
    e->down_ns = s_down_ns;
    e->n = s_nfingers;
    for (int i = 0; i < s_nfingers; i++) {
        e->pid[i] = s_fingers[i].pid;
        e->x[i] = s_fingers[i].x;
        e->y[i] = s_fingers[i].y;
    }
}

static int free_pid(void)
{
    for (int id = 0; id < MAX_PTRS; id++) {
        int used = 0;
        for (int i = 0; i < s_nfingers; i++) used |= s_fingers[i].pid == id;
        if (!used) return id;
    }
    return MAX_PTRS - 1;
}

static void poll_touch(void)
{
    SceTouchData t;
    int seen[MAX_PTRS] = {0};
    int moved = 0;

    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &t, 1) < 1) return;
    if (t.reportNum > MAX_PTRS) t.reportNum = MAX_PTRS;

    /* new fingers and moves (front panel is 1920x1088, the screen 960x544) */
    for (unsigned r = 0; r < t.reportNum; r++) {
        float x = t.report[r].x * 0.5f, y = t.report[r].y * 0.5f;
        int i;
        for (i = 0; i < s_nfingers; i++)
            if (s_fingers[i].vita_id == t.report[r].id) break;
        if (i < s_nfingers) {
            seen[i] = 1;
            if (s_fingers[i].x != x || s_fingers[i].y != y) {
                s_fingers[i].x = x;
                s_fingers[i].y = y;
                moved = 1;
            }
            continue;
        }
        if (s_nfingers == MAX_PTRS) continue;
        i = s_nfingers;
        s_fingers[i].vita_id = t.report[r].id;
        s_fingers[i].pid = free_pid();
        s_fingers[i].x = x;
        s_fingers[i].y = y;
        s_nfingers++;
        seen[i] = 1;
        if (i == 0) s_down_ns = now_ns();
        motion(i == 0 ? ACTION_DOWN : (ACTION_POINTER_DOWN | (i << 8)));
    }
    if (moved) motion(ACTION_MOVE);

    /* lifted fingers, last first so the indices of the others hold */
    for (int i = s_nfingers - 1; i >= 0; i--) {
        if (seen[i]) continue;
        motion(s_nfingers == 1 ? ACTION_UP : (ACTION_POINTER_UP | (i << 8)));
        memmove(&s_fingers[i], &s_fingers[i + 1], (size_t)(s_nfingers - 1 - i) * sizeof(finger));
        memmove(&seen[i], &seen[i + 1], (size_t)(s_nfingers - 1 - i) * sizeof(int));
        s_nfingers--;
    }
}

/* Vita buttons -> Android keycodes. Unity maps these to KeyCode: BACK is
 * Escape (Unity games' back/close), BUTTON_A..START are JoystickButton0..,
 * the D-pad keys are the arrow keys. Start is BACK (pause; Circle resets the car); driving
 * itself goes through game/pad.c. */
static const struct { uint32_t btn; int32_t key; int32_t source; const char *name; } k_keys[] = {
    { SCE_CTRL_CIRCLE,   97,  AINPUT_SOURCE_GAMEPAD, "BUTTON_B" },   /* reset: game/pad.c */
    { SCE_CTRL_CROSS,    96,  AINPUT_SOURCE_GAMEPAD, "BUTTON_A" },
    { SCE_CTRL_SQUARE,   99,  AINPUT_SOURCE_GAMEPAD, "BUTTON_X" },
    { SCE_CTRL_TRIANGLE, 100, AINPUT_SOURCE_GAMEPAD, "BUTTON_Y" },
    { SCE_CTRL_LTRIGGER, 102, AINPUT_SOURCE_GAMEPAD, "BUTTON_L1" },
    { SCE_CTRL_RTRIGGER, 103, AINPUT_SOURCE_GAMEPAD, "BUTTON_R1" },
    { SCE_CTRL_START,    4,   AINPUT_SOURCE_GAMEPAD, "BACK (Start)" },
    { SCE_CTRL_SELECT,   109, AINPUT_SOURCE_GAMEPAD, "BUTTON_SELECT" },
    { SCE_CTRL_UP,       19,  AINPUT_SOURCE_DPAD,    "DPAD_UP" },
    { SCE_CTRL_DOWN,     20,  AINPUT_SOURCE_DPAD,    "DPAD_DOWN" },
    { SCE_CTRL_LEFT,     21,  AINPUT_SOURCE_DPAD,    "DPAD_LEFT" },
    { SCE_CTRL_RIGHT,    22,  AINPUT_SOURCE_DPAD,    "DPAD_RIGHT" },
};

static void poll_buttons(void)
{
    SceCtrlData c;
    uint32_t changed;

    if (sceCtrlPeekBufferPositive(0, &c, 1) < 1) return;
    changed = c.buttons ^ s_buttons;
    for (unsigned i = 0; i < sizeof(k_keys) / sizeof(k_keys[0]); i++) {
        if (!(changed & k_keys[i].btn)) continue;
        ecd_event *e = new_event();
        if (!e) break;
        e->type = AINPUT_EVENT_TYPE_KEY;
        e->source = k_keys[i].source;
        e->device = PAD_DEVICE;
        e->keycode = k_keys[i].key;
        e->action = (c.buttons & k_keys[i].btn) ? 0 : 1;   /* KEY_DOWN / KEY_UP */
        e->down_ns = e->time_ns;
    }
    s_buttons = c.buttons;
    ecd_pad_frame(&c);
}

void ecd_input_init(void)
{
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
}

void ecd_input_poll(void)
{
    static unsigned logged;
    s_ev_n = s_ev_next = 0;
    poll_touch();
    poll_buttons();
    for (int i = 0; i < s_ev_n && logged < 40; i++, logged++) {
        const ecd_event *e = &s_ev[i];
        if (e->type == AINPUT_EVENT_TYPE_MOTION)
            LOGI("INPUT: motion action %#x, %d pointer(s), first %.0f,%.0f%s", (unsigned)e->action,
                 (int)e->n, (double)e->x[0], (double)e->y[0], s_attached ? "" : " (no queue yet)");
        else
            LOGI("INPUT: key %d %s%s", (int)e->keycode, e->action ? "up" : "down",
                 s_attached ? "" : " (no queue yet)");
    }
    if (!s_attached) s_ev_n = 0;
}

int ecd_input_pending(void **data)
{
    if (!s_attached || s_ev_next >= s_ev_n) return 0;
    if (data) *data = s_ident_data;
    return s_ident;
}

/* ---- NDK entry points ---------------------------------------------- */

static void *n_getInputQueue(void) { return &s_queue; }
static void n_forwardMotionEventToDalvik(void *ev, void *env) { (void)ev; (void)env; }

static void n_AInputQueue_attachLooper(void *q, void *l, int id, void *cb, void *data)
{
    (void)q; (void)l; (void)cb;
    s_ident = id;
    s_ident_data = data;
    s_attached = 1;
    LOGI("INPUT: AInputQueue attached (ident %d)", id);
}
static void n_AInputQueue_detachLooper(void *q) { (void)q; s_attached = 0; }
static int32_t n_AInputQueue_getEvent(void *q, void **ev)
{
    (void)q;
    if (s_ev_next >= s_ev_n) { if (ev) *ev = NULL; return -1; }
    if (ev) *ev = &s_ev[s_ev_next++];
    return 0;
}
static int32_t n_AInputQueue_preDispatchEvent(void *q, void *ev) { (void)q; (void)ev; return 0; }
static void n_AInputQueue_finishEvent(void *q, void *ev, int handled) { (void)q; (void)ev; (void)handled; }

#define EV(p) ((const ecd_event *)(p))
static int32_t n_AInputEvent_getType(const void *e)     { return EV(e)->type; }
static int32_t n_AInputEvent_getSource(const void *e)   { return EV(e)->source; }
static int32_t n_AInputEvent_getDeviceId(const void *e) { return EV(e)->device; }

static int32_t n_AKeyEvent_getAction(const void *e)    { return EV(e)->action; }
static int32_t n_AKeyEvent_getKeyCode(const void *e)   { return EV(e)->keycode; }
static int32_t n_AKeyEvent_getMetaState(const void *e) { return EV(e)->meta; }
static int32_t n_AKeyEvent_getRepeatCount(const void *e) { return EV(e)->repeat; }

static int32_t n_AMotionEvent_getAction(const void *e)       { return EV(e)->action; }
static int32_t n_zero_i(const void *e)                       { (void)e; return 0; }
static int32_t n_AMotionEvent_getPointerCount(const void *e) { return EV(e)->n; }
static int32_t n_AMotionEvent_getPointerId(const void *e, size_t i)
{ return i < (size_t)EV(e)->n ? EV(e)->pid[i] : 0; }
static int64_t n_AMotionEvent_getDownTime(const void *e)  { return EV(e)->down_ns; }
static int64_t n_AMotionEvent_getEventTime(const void *e) { return EV(e)->time_ns; }
static int64_t n_AMotionEvent_getHistoricalEventTime(const void *e, size_t h) { (void)h; return EV(e)->time_ns; }
static SOFTFP float n_AMotionEvent_getX(const void *e, size_t i)
{ return i < (size_t)EV(e)->n ? EV(e)->x[i] : 0.0f; }
static SOFTFP float n_AMotionEvent_getY(const void *e, size_t i)
{ return i < (size_t)EV(e)->n ? EV(e)->y[i] : 0.0f; }
static SOFTFP float n_one_fi(const void *e, size_t i) { (void)e; (void)i; return 1.0f; }
static SOFTFP float n_zero_fi(const void *e, size_t i) { (void)e; (void)i; return 0.0f; }
static SOFTFP float n_one_f(const void *e) { (void)e; return 1.0f; }
static SOFTFP float n_zero_fii(const void *e, size_t i, size_t h) { (void)e; (void)i; (void)h; return 0.0f; }

#define N(n) { #n, (uintptr_t)&n_##n }
#define AS(name, fn) { name, (uintptr_t)&fn }

const so_default_dynlib ecd_input_dynlib[] = {
    /* libmain exports that libunity imports */
    AS("_Z29ANativeActivity_getInputQueuev", n_getInputQueue),
    AS("_Z42ANativeActivity_forwardMotionEventToDalvikP11AInputEventP7_JNIEnv",
       n_forwardMotionEventToDalvik),

    N(AInputQueue_attachLooper), N(AInputQueue_detachLooper), N(AInputQueue_getEvent),
    N(AInputQueue_preDispatchEvent), N(AInputQueue_finishEvent),

    N(AInputEvent_getType), N(AInputEvent_getSource), N(AInputEvent_getDeviceId),
    N(AKeyEvent_getAction), N(AKeyEvent_getKeyCode), N(AKeyEvent_getMetaState),
    N(AKeyEvent_getRepeatCount),

    N(AMotionEvent_getAction), N(AMotionEvent_getPointerCount), N(AMotionEvent_getPointerId),
    N(AMotionEvent_getDownTime), N(AMotionEvent_getEventTime),
    N(AMotionEvent_getHistoricalEventTime), N(AMotionEvent_getX), N(AMotionEvent_getY),
    AS("AMotionEvent_getFlags", n_zero_i), AS("AMotionEvent_getMetaState", n_zero_i),
    AS("AMotionEvent_getEdgeFlags", n_zero_i), AS("AMotionEvent_getHistorySize", n_zero_i),
    AS("AMotionEvent_getXPrecision", n_one_f), AS("AMotionEvent_getYPrecision", n_one_f),
    AS("AMotionEvent_getPressure", n_one_fi), AS("AMotionEvent_getSize", n_one_fi),
    AS("AMotionEvent_getOrientation", n_zero_fi),
    AS("AMotionEvent_getToolMajor", n_one_fi), AS("AMotionEvent_getToolMinor", n_one_fi),
    AS("AMotionEvent_getTouchMajor", n_one_fi), AS("AMotionEvent_getTouchMinor", n_one_fi),
    AS("AMotionEvent_getHistoricalX", n_zero_fii), AS("AMotionEvent_getHistoricalY", n_zero_fii),
    AS("AMotionEvent_getHistoricalPressure", n_zero_fii),
    AS("AMotionEvent_getHistoricalSize", n_zero_fii),
};
const int ecd_input_dynlib_size = (int)sizeof(ecd_input_dynlib);
