/* Physical controls for driving: the Vita's stick and buttons go straight
 * into the game's components through Mono's embedding API.
 *
 * Assembly-CSharp's CarMain.SendInput reads GameLogic's float fields
 * gas and handbreak (0..1) and brakes (0..-1: SendInput uses -brakes, the
 * brake lights Mathf.Abs(brakes)) in every control mode. Steering depends
 * on Manager.controls (the pause menu's control setting):
 *   0 wheel   GameLogic.steer (a CarSteeringWheel).wheelAngleScaledToOne,
 *             which its doSteeringWidgetRotation sets from wheelAngle;
 *   1 tilt    clamp(Input.acceleration.x * 1.3, -1, 1): the accelerometer
 *             (android/ndk.c), whose x the stick replaces while deflected;
 *   2 arrows  GameLogic.dirLeft (-1..0) + dirRight (0..1).
 * The on-screen buttons only ramp these (GameLogic.Gas(bool) ->
 * InvokeRepeating("IncrementGas")), and the keyboard axes the game also
 * reads belong to a car class this mode does not use. So: find the live
 * objects with UnityEngine.Object.FindObjectOfType and write the fields
 * before nativeRender, only while a pad control is in use (and once more
 * when it is released), so touch keeps working.
 *
 * The car limits its wheel angle as it goes faster (CarControl.FixedUpdate:
 * m_steerAngleMax, asin(tyre peak slip / speed)) and clips steerMax * input
 * to it, so at speed everything past part of the stick's travel did nothing.
 * steer_range() scales the stick to that limit: the full travel always
 * covers what the car can do, and the maximum turn stays the game's.
 *
 * Mapping: left stick / D-pad left-right steer (analog on the stick),
 * R or Cross gas, L or Square brake/reverse (L1/R1 bits too: PSTV pads),
 * Triangle handbrake, Select (short press) next camera, D-pad up lights,
 * D-pad down horn. Start is Android BACK (input.c), Circle resets the car
 * (mod/EcdsMod.cs, ResetCar).
 *
 * Holding Select (HIDE_HOLD_US) hides or shows the on-screen driving
 * controls the pad covers. They start hidden. Here is only the choice, kept in
 * ux0:data/ecds/hud_hidden; mod/Hud.cs does the hiding.
 */
#include "game/pad.h"
#include "android/gles.h"
#include "platform/log.h"

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void *(*img_loaded_fn)(const char *name);
typedef void *(*cls_from_name_fn)(void *image, const char *ns, const char *name);
typedef void *(*cls_method_fn)(void *klass, const char *name, int nargs);
typedef void *(*cls_field_fn)(void *klass, const char *name);
typedef void *(*cls_type_fn)(void *klass);
typedef void *(*type_obj_fn)(void *domain, void *type);
typedef void *(*domain_fn)(void);
typedef void *(*invoke_fn)(void *method, void *obj, void **params, void **exc);
typedef void  (*field_set_fn)(void *obj, void *field, void *value);
typedef void  (*field_get_fn)(void *obj, void *field, void *value);
typedef uint32_t (*gch_new_fn)(void *obj, int pinned);
typedef void *(*gch_get_fn)(uint32_t h);
typedef void  (*gch_free_fn)(uint32_t h);

static struct {
    img_loaded_fn image_loaded;
    cls_from_name_fn class_from_name;
    cls_method_fn method_from_name;
    cls_field_fn field_from_name;
    cls_type_fn class_get_type;
    type_obj_fn type_get_object;
    domain_fn domain_get;
    invoke_fn runtime_invoke;
    field_set_fn field_set_value;
    field_get_fn field_get_value;
    gch_new_fn gchandle_new;
    gch_get_fn gchandle_get_target;
    gch_free_fn gchandle_free;
} M;

enum { F_GAS, F_BRAKES, F_HANDBRAKE, F_LEFT, F_RIGHT, F_COUNT };
static const char *const k_fields[F_COUNT] = { "gas", "brakes", "handbreak", "dirLeft", "dirRight" };

enum { MODE_WHEEL = 0, MODE_TILT = 1, MODE_ARROWS = 2 };

#define HIDE_HOLD_US 600000u
#define HIDE_FILE "ux0:data/ecds/hud_hidden"

/* A scene object found by type, looked up again at most once a second:
 * scenes come and go, and a destroyed one's managed object would take
 * writes silently. */
typedef struct {
    const char *name;
    void *type;              /* System.Type object */
    uint32_t handle;         /* gchandle of the live object, 0 if none */
    unsigned found, searched;
} scene_obj;

static int s_ready;          /* -1: gave up, 0: not bound yet, 1: classes found */
static void *s_find;
static void *s_field[F_COUNT];
static void *s_next_camera, *s_switch_lights, *s_play_horn;
static void *s_controls;                             /* Manager.controls */
static void *s_steer;                                /* GameLogic.steer */
static void *s_w_angle, *s_w_max, *s_w_pressed, *s_w_reset, *s_w_rotate; /* CarSteeringWheel */
static void *s_car, *s_car_max, *s_car_limit;         /* GameLogic.carControl; CarControl.steerMax, m_steerAngleMax */
static void *s_door_go;                              /* WorkshopDoorLogic.GoToWorkshop */
static scene_obj s_gl = { "GameLogic", NULL, 0, 0, 0 }, s_mgr = { "Manager", NULL, 0, 0, 0 };
static void *s_door_type;
static unsigned s_frame;
static float s_last[F_COUNT], s_last_steer;
static uint32_t s_prev_buttons;
static uint64_t s_select_down;
static int s_select_long;
static int s_hide = 1;                               /* the player's choice; hidden until they say */
#ifndef ECD_RELEASE
static uint64_t s_combo_down;                        /* dev Workshop combo */
#endif

void ecd_pad_bind(void *(*sym)(const char *name))
{
#define B(f, n) M.f = (void *)sym(n); if (!M.f) { LOGW("PAD: %s missing", n); s_ready = -1; return; }
    B(image_loaded, "mono_image_loaded");
    B(class_from_name, "mono_class_from_name");
    B(method_from_name, "mono_class_get_method_from_name");
    B(field_from_name, "mono_class_get_field_from_name");
    B(class_get_type, "mono_class_get_type");
    B(type_get_object, "mono_type_get_object");
    B(domain_get, "mono_domain_get");
    B(runtime_invoke, "mono_runtime_invoke");
    B(field_set_value, "mono_field_set_value");
    B(field_get_value, "mono_field_get_value");
    B(gchandle_new, "mono_gchandle_new");
    B(gchandle_get_target, "mono_gchandle_get_target");
    B(gchandle_free, "mono_gchandle_free");
#undef B
    FILE *f = fopen(HIDE_FILE, "rb");
    if (f) { s_hide = fgetc(f) == '1'; fclose(f); }
    LOGI("PAD: on-screen controls %s (hold Select to toggle)", s_hide ? "hidden" : "shown");
}

static void *type_of(void *klass)
{
    return klass ? M.type_get_object(M.domain_get(), M.class_get_type(klass)) : NULL;
}

/* Assembly-CSharp and UnityEngine are loaded by the time the first scene
 * runs; try until they are. Only GameLogic and its fields are required;
 * the rest switch their feature off when missing. */
static int bind_classes(void)
{
    void *game, *engine, *obj_cls, *gl, *mgr, *wheel, *car, *door;

    if (s_ready) return s_ready > 0;
    game = M.image_loaded("Assembly-CSharp");
    engine = M.image_loaded("UnityEngine");
    if (!game || !engine) return 0;

    gl = M.class_from_name(game, "", "GameLogic");
    obj_cls = M.class_from_name(engine, "UnityEngine", "Object");
    s_find = obj_cls ? M.method_from_name(obj_cls, "FindObjectOfType", 1) : NULL;
    if (!gl || !s_find) {
        LOGW("PAD: GameLogic %p / Object.FindObjectOfType %p not found; pad driving off", gl, s_find);
        s_ready = -1;
        return 0;
    }
    for (int i = 0; i < F_COUNT; i++) {
        s_field[i] = M.field_from_name(gl, k_fields[i]);
        if (!s_field[i]) { LOGW("PAD: GameLogic.%s not found; pad driving off", k_fields[i]); s_ready = -1; return 0; }
    }
    s_next_camera = M.method_from_name(gl, "NextCamera", 0);
    s_switch_lights = M.method_from_name(gl, "SwitchCarLights", 0);
    s_play_horn = M.method_from_name(gl, "PlayHorn", 1);
    s_steer = M.field_from_name(gl, "steer");
    s_gl.type = type_of(gl);

    mgr = M.class_from_name(game, "", "Manager");
    s_controls = mgr ? M.field_from_name(mgr, "controls") : NULL;
    s_mgr.type = type_of(mgr);

    wheel = M.class_from_name(game, "", "CarSteeringWheel");
    if (wheel) {
        s_w_angle = M.field_from_name(wheel, "wheelAngle");
        s_w_max = M.field_from_name(wheel, "wheelAngleMax");
        s_w_pressed = M.field_from_name(wheel, "isPressed");
        s_w_reset = M.field_from_name(wheel, "isReset");
        s_w_rotate = M.method_from_name(wheel, "doSteeringWidgetRotation", 0);
    }

    car = M.class_from_name(game, "", "CarControl");
    if (car) {
        s_car = M.field_from_name(gl, "carControl");
        s_car_max = M.field_from_name(car, "steerMax");
        s_car_limit = M.field_from_name(car, "m_steerAngleMax");
    }
    if (!s_car || !s_car_max || !s_car_limit) LOGW("PAD: CarControl's steering limit not found; stick not scaled to it");

    door = M.class_from_name(game, "", "WorkshopDoorLogic");
    s_door_go = door ? M.method_from_name(door, "GoToWorkshop", 0) : NULL;
    s_door_type = type_of(door);

    s_ready = 1;
    LOGI("PAD: bound GameLogic (camera %p, lights %p, horn %p); controls %p, "
         "wheel %p/%p", s_next_camera, s_switch_lights, s_play_horn,
         s_controls, s_w_angle, s_w_rotate);
    return 1;
}

static void *call(void *method, void *obj, void **args, const char *what)
{
    void *exc = NULL, *r;
    if (!method) return NULL;
    r = M.runtime_invoke(method, obj, args, &exc);
    if (exc) { LOGW("PAD: %s threw", what); return NULL; }
    return r;
}

static void *find(scene_obj *so)
{
    void *args[1], *o;

    if (!so->type) return NULL;
    if (so->handle && s_frame - so->found < 60) return M.gchandle_get_target(so->handle);
    if (!so->handle && so->searched && s_frame - so->searched < 30) return NULL;
    so->searched = s_frame ? s_frame : 1;
    args[0] = so->type;
    o = call(s_find, NULL, args, so->name);
    if (so->handle) { M.gchandle_free(so->handle); so->handle = 0; }
    if (o) {
        so->handle = M.gchandle_new(o, 0);
        so->found = s_frame;
    }
    return o;
}

static int control_mode(void)
{
    void *mgr;
    int32_t mode = MODE_ARROWS;
    if (!s_controls || !(mgr = find(&s_mgr))) return MODE_ARROWS;
    M.field_get_value(mgr, s_controls, &mode);
    return mode;
}

/* The part of the steering input (0..1) the car does not clip at its
 * present speed. */
static float steer_range(void *gl)
{
    void *car = NULL;
    float max = 0.0f, limit = 0.0f;

    if (!s_car || !s_car_max || !s_car_limit) return 1.0f;
    M.field_get_value(gl, s_car, &car);
    if (!car) return 1.0f;
    M.field_get_value(car, s_car_max, &max);
    M.field_get_value(car, s_car_limit, &limit);
    if (!(limit > 0.0f && limit < max)) return 1.0f;    /* also before the first FixedUpdate */
    return limit / max;
}

/* Wheel mode: the stick turns the on-screen wheel as a finger would. */
static void steer_wheel(void *gl, float steer)
{
    void *w = NULL;
    float max = 0.0f, angle;
    uint8_t pressed = steer != 0.0f, reset = steer == 0.0f;

    if (!s_steer || !s_w_angle || !s_w_max || !s_w_rotate) return;
    M.field_get_value(gl, s_steer, &w);
    if (!w) return;
    M.field_get_value(w, s_w_max, &max);
    angle = -steer * max;                    /* wheelAngleScaledToOne = -angle / max */
    M.field_set_value(w, s_w_angle, &angle);
    if (s_w_pressed) M.field_set_value(w, s_w_pressed, &pressed);
    if (s_w_reset) M.field_set_value(w, s_w_reset, &reset);
    call(s_w_rotate, w, NULL, "CarSteeringWheel.doSteeringWidgetRotation");
}

static void save_hide(void)
{
    FILE *f = fopen(HIDE_FILE, "wb");
    if (f) { fputc(s_hide ? '1' : '0', f); fclose(f); }
    LOGI("PAD: on-screen controls %s", s_hide ? "hidden" : "shown");
}

int ecd_pad_hud_hidden(void) { return s_hide; }

/* Stick axis to -1..1: a dead centre for sticks that do not rest at 128, a
 * thin dead rim for those that do not reach the end, linear in between. */
#define STICK_INNER 0.10f
#define STICK_OUTER 0.95f

static float stick(uint8_t v)
{
    float f = ((float)v - 128.0f) / 127.0f, m = f < 0 ? -f : f;
    if (m <= STICK_INNER) return 0.0f;
    m = (m - STICK_INNER) / (STICK_OUTER - STICK_INNER);
    if (m > 1.0f) m = 1.0f;
    return f < 0 ? -m : m;
}

void ecd_pad_frame(const SceCtrlData *c)
{
    float v[F_COUNT];
    uint32_t b = c->buttons, pressed = b & ~s_prev_buttons, released = ~b & s_prev_buttons;
    uint64_t now = sceKernelGetProcessTimeWide();
    int active = 0, camera = 0;
    void *gl;

    s_frame++;
    if (s_ready < 0 || !M.runtime_invoke) return;

    float steer = stick(c->lx);
    if (b & SCE_CTRL_LEFT) steer = -1.0f;
    if (b & SCE_CTRL_RIGHT) steer = 1.0f;
    v[F_GAS] = (b & (SCE_CTRL_RTRIGGER | SCE_CTRL_R1 | SCE_CTRL_CROSS)) ? 1.0f : 0.0f;
    v[F_BRAKES] = (b & (SCE_CTRL_LTRIGGER | SCE_CTRL_L1 | SCE_CTRL_SQUARE)) ? -1.0f : 0.0f;
    v[F_HANDBRAKE] = (b & SCE_CTRL_TRIANGLE) ? 1.0f : 0.0f;
    v[F_LEFT] = v[F_RIGHT] = 0.0f;
    if (steer != 0.0f) v[steer < 0 ? F_LEFT : F_RIGHT] = steer;

    /* Select: a short press is the camera (on release), a long one
     * toggles the on-screen controls. */
    if (pressed & SCE_CTRL_SELECT) { s_select_down = now; s_select_long = 0; }
    if ((b & SCE_CTRL_SELECT) && !s_select_long && now - s_select_down >= HIDE_HOLD_US) {
        s_select_long = 1;
        s_hide = !s_hide;
        save_hide();
    }
    if ((released & SCE_CTRL_SELECT) && !s_select_long) camera = 1;

    for (int i = 0; i < F_COUNT; i++) active |= v[i] != 0.0f || s_last[i] != 0.0f;
    active |= steer != 0.0f || s_last_steer != 0.0f;
    active |= camera | ((pressed | released) & (SCE_CTRL_UP | SCE_CTRL_DOWN));
    s_prev_buttons = b;
    if (steer == 0.0f) ecd_sensor_override_x(0, 0.0f);
    if (!bind_classes()) return;

#ifndef ECD_RELEASE
    /* Dev only: Square + Triangle held 1 s opens the Workshop (timing it
     * without driving to a door). */
    if ((b & (SCE_CTRL_SQUARE | SCE_CTRL_TRIANGLE)) == (SCE_CTRL_SQUARE | SCE_CTRL_TRIANGLE)) {
        if (!s_combo_down) s_combo_down = now;
        else if (now - s_combo_down >= 1000000u && s_combo_down != 1) {
            scene_obj door = { "WorkshopDoorLogic", s_door_type, 0, 0, 0 };
            void *d = find(&door);
            LOGI("PAD: dev combo: WorkshopDoorLogic.GoToWorkshop on %p", d);
            if (d) call(s_door_go, d, NULL, "WorkshopDoorLogic.GoToWorkshop");
            if (door.handle) M.gchandle_free(door.handle);
            s_combo_down = 1;
        }
    } else s_combo_down = 0;
#endif

    if (!active || !(gl = find(&s_gl))) {
        if (!active) { memset(s_last, 0, sizeof(s_last)); s_last_steer = 0.0f; }
        return;
    }

    if (steer != 0.0f) {
        float range = steer_range(gl);
#ifndef ECD_RELEASE
        if (s_frame % 30 == 0) LOGI("PAD: stick %d -> %.2f, car takes %.2f, steer %.2f", c->lx,
                                    (double)steer, (double)range, (double)(steer * range));
#endif
        steer *= range;
        v[F_LEFT] *= range;
        v[F_RIGHT] *= range;
    }

    for (int i = 0; i < F_COUNT; i++) {
        if (v[i] == 0.0f && s_last[i] == 0.0f) continue;
        M.field_set_value(gl, s_field[i], &v[i]);
        s_last[i] = v[i];
    }
    if (steer != 0.0f || s_last_steer != 0.0f) {
        int mode = control_mode();
        if (mode == MODE_WHEEL) steer_wheel(gl, steer);
        else if (mode == MODE_TILT) ecd_sensor_override_x(steer != 0.0f, steer / 1.3f);
        s_last_steer = steer;
    }
    if (camera) call(s_next_camera, gl, NULL, "NextCamera");
    if (pressed & SCE_CTRL_UP) call(s_switch_lights, gl, NULL, "SwitchCarLights");
    if ((pressed | released) & SCE_CTRL_DOWN) {
        uint8_t on = (b & SCE_CTRL_DOWN) ? 1 : 0;
        void *args[1] = { &on };
        call(s_play_horn, gl, args, "PlayHorn");
    }
}
