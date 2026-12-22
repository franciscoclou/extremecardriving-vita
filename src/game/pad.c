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
 * Mapping: left stick / D-pad left-right steer (analog on the stick),
 * R or Cross gas, L or Square brake/reverse (L1/R1 bits too: PSTV pads),
 * Triangle handbrake, Circle reset the car (GameLogic.Reset, the HUD's
 * reset button), Select (short press) next camera, D-pad up lights,
 * D-pad down horn. Start is Android BACK (input.c).
 *
 * Holding Select (HIDE_HOLD_US) hides or shows the on-screen driving
 * controls: GUIGameLogic.arrows, .steeringWheel and .btLights, and every active
 * GUIGameButton whose function the pad covers (k_hidden). The choice is
 * kept in ux0:data/ecds/hud_hidden and applied again when the HUD comes
 * back (new scene, control setting changed).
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
typedef char *(*array_addr_fn)(void *array, int size, uintptr_t idx);
typedef void *(*unbox_fn)(void *obj);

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
    array_addr_fn array_addr_with_size;
    unbox_fn object_unbox;
} M;

enum { F_GAS, F_BRAKES, F_HANDBRAKE, F_LEFT, F_RIGHT, F_COUNT };
static const char *const k_fields[F_COUNT] = { "gas", "brakes", "handbreak", "dirLeft", "dirRight" };

enum { MODE_WHEEL = 0, MODE_TILT = 1, MODE_ARROWS = 2 };

/* GameButtonFunction values of the HUD buttons hidden with the controls
 * (Assembly-CSharp 4.17.6). Pause, ABS/ESP/TC and repair stay. */
static const int k_hidden[] = {
    12, /* NextCamera */ 13, /* ResetCar */ 14, /* Gas */ 15, /* Brake */
    16, /* Handbrake */ 22, /* DirLeft */ 23, /* DirRight */
    63, /* PlayHorn */ 64, /* SwitchCarLights */
};
#define HIDE_HOLD_US 600000u
#define HIDE_FILE "ux0:data/ecds/hud_hidden"
#define MAX_HIDDEN 32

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
static void *s_find, *s_find_all;
static void *s_field[F_COUNT];
static void *s_next_camera, *s_switch_lights, *s_play_horn, *s_reset;
static void *s_controls;                             /* Manager.controls */
static void *s_steer;                                /* GameLogic.steer */
static void *s_w_angle, *s_w_max, *s_w_pressed, *s_w_reset, *s_w_rotate; /* CarSteeringWheel */
static void *s_gui_arrows, *s_gui_wheel, *s_gui_lights; /* GUIGameLogic */
static void *s_btn_function;                         /* GUIGameButton.function */
static void *s_get_go, *s_set_active, *s_active_self; /* Component / GameObject */
static void *s_door_go;                              /* WorkshopDoorLogic.GoToWorkshop */
static scene_obj s_gl = { "GameLogic", NULL, 0, 0, 0 }, s_mgr = { "Manager", NULL, 0, 0, 0 },
                 s_gui = { "GUIGameLogic", NULL, 0, 0, 0 };
static void *s_btn_type, *s_door_type;
static unsigned s_frame;
static float s_last[F_COUNT], s_last_steer;
static uint32_t s_prev_buttons;
static uint64_t s_select_down;
static int s_select_long;
static int s_hide;                                   /* the player's choice */
static uint32_t s_hidden[MAX_HIDDEN];                /* gchandles of what we hid */
static int s_n_hidden;
static uint32_t s_hidden_gui;                        /* GUIGameLogic they belong to */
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
    B(array_addr_with_size, "mono_array_addr_with_size");
    B(object_unbox, "mono_object_unbox");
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
    void *game, *engine, *obj_cls, *gl, *mgr, *wheel, *gui, *btn, *comp, *go, *door;

    if (s_ready) return s_ready > 0;
    game = M.image_loaded("Assembly-CSharp");
    engine = M.image_loaded("UnityEngine");
    if (!game || !engine) return 0;

    gl = M.class_from_name(game, "", "GameLogic");
    obj_cls = M.class_from_name(engine, "UnityEngine", "Object");
    s_find = obj_cls ? M.method_from_name(obj_cls, "FindObjectOfType", 1) : NULL;
    s_find_all = obj_cls ? M.method_from_name(obj_cls, "FindObjectsOfType", 1) : NULL;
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
    s_reset = M.method_from_name(gl, "Reset", 0);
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

    gui = M.class_from_name(game, "", "GUIGameLogic");
    btn = M.class_from_name(game, "", "GUIGameButton");
    comp = M.class_from_name(engine, "UnityEngine", "Component");
    go = M.class_from_name(engine, "UnityEngine", "GameObject");
    if (gui) {
        s_gui_arrows = M.field_from_name(gui, "arrows");
        s_gui_wheel = M.field_from_name(gui, "steeringWheel");
        s_gui_lights = M.field_from_name(gui, "btLights");   /* a component */
    }
    s_gui.type = type_of(gui);
    s_btn_type = type_of(btn);
    s_btn_function = btn ? M.field_from_name(btn, "function") : NULL;
    s_get_go = comp ? M.method_from_name(comp, "get_gameObject", 0) : NULL;
    s_set_active = go ? M.method_from_name(go, "SetActive", 1) : NULL;
    s_active_self = go ? M.method_from_name(go, "get_activeSelf", 0) : NULL;

    door = M.class_from_name(game, "", "WorkshopDoorLogic");
    s_door_go = door ? M.method_from_name(door, "GoToWorkshop", 0) : NULL;
    s_door_type = type_of(door);

    s_ready = 1;
    LOGI("PAD: bound GameLogic (camera %p, lights %p, horn %p, reset %p); controls %p, "
         "wheel %p/%p, hiding %p/%p/%p", s_next_camera, s_switch_lights, s_play_horn, s_reset,
         s_controls, s_w_angle, s_w_rotate, s_gui_arrows, s_btn_function, s_set_active);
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

static void *game_object(void *component)
{
    return component ? call(s_get_go, component, NULL, "Component.gameObject") : NULL;
}

static void set_active(void *go, int on)
{
    uint8_t b = (uint8_t)on;
    void *args[1] = { &b };
    if (go) call(s_set_active, go, args, "GameObject.SetActive");
}

static int is_active(void *go)
{
    void *r = go ? call(s_active_self, go, NULL, "GameObject.activeSelf") : NULL;
    return r && *(uint8_t *)M.object_unbox(r);
}

static void remember_hidden(void *go)
{
    if (!go || s_n_hidden >= MAX_HIDDEN) return;
    set_active(go, 0);
    s_hidden[s_n_hidden++] = M.gchandle_new(go, 0);
}

static void show_hidden(void)
{
    for (int i = 0; i < s_n_hidden; i++) {
        set_active(M.gchandle_get_target(s_hidden[i]), 1);
        M.gchandle_free(s_hidden[i]);
    }
    s_n_hidden = 0;
}

static void hide_controls(void *gui)
{
    void *go = NULL, *args[1], *arr;

    if (s_gui_arrows) { M.field_get_value(gui, s_gui_arrows, &go); if (is_active(go)) remember_hidden(go); }
    go = NULL;
    if (s_gui_wheel) { M.field_get_value(gui, s_gui_wheel, &go); if (is_active(go)) remember_hidden(go); }
    go = NULL;
    if (s_gui_lights) {
        M.field_get_value(gui, s_gui_lights, &go);
        go = game_object(go);
        if (is_active(go)) remember_hidden(go);
    }
    if (!s_find_all || !s_btn_type || !s_btn_function) return;
    args[0] = s_btn_type;
    arr = call(s_find_all, NULL, args, "FindObjectsOfType(GUIGameButton)");
    if (!arr) return;
    uint32_t n = *(uint32_t *)((char *)arr + 12);  /* MonoArray.max_length (32-bit) */
    for (uint32_t i = 0; i < n; i++) {
        void *b = *(void **)M.array_addr_with_size(arr, sizeof(void *), i);
        int32_t fn = -1;
        if (!b) continue;
        M.field_get_value(b, s_btn_function, &fn);
        for (size_t k = 0; k < sizeof(k_hidden) / sizeof(k_hidden[0]); k++)
            if (fn == k_hidden[k]) { remember_hidden(game_object(b)); break; }
    }
}

/* Once a second while hiding: hide again what the game brought back (a
 * new HUD after a scene change, the arrows/wheel after a control change). */
static void update_hiding(int toggled)
{
    void *gui, *go = NULL;
    int stale = 0;

    if (!s_set_active || !s_get_go) return;
    if (!toggled && s_frame % 60) return;
    if (!s_hide) {
        if (toggled) show_hidden();
        return;
    }
    if (!(gui = find(&s_gui))) return;
    if (!s_hidden_gui || M.gchandle_get_target(s_hidden_gui) != gui) {
        for (int i = 0; i < s_n_hidden; i++) M.gchandle_free(s_hidden[i]);
        s_n_hidden = 0;
        if (s_hidden_gui) M.gchandle_free(s_hidden_gui);
        s_hidden_gui = M.gchandle_new(gui, 0);
        stale = 1;
    }
    if (s_gui_arrows) { M.field_get_value(gui, s_gui_arrows, &go); stale |= is_active(go); }
    go = NULL;
    if (s_gui_wheel) { M.field_get_value(gui, s_gui_wheel, &go); stale |= is_active(go); }
    if (stale || toggled) {
        hide_controls(gui);
        LOGI("PAD: on-screen controls hidden (%d objects)", s_n_hidden);
    }
}

static void save_hide(void)
{
    FILE *f = fopen(HIDE_FILE, "wb");
    if (f) { fputc(s_hide ? '1' : '0', f); fclose(f); }
    LOGI("PAD: on-screen controls %s", s_hide ? "hidden" : "shown");
}

static float stick(uint8_t v)
{
    float f = ((float)v - 128.0f) / 127.0f;
    const float dead = 0.18f;
    if (f > 1.0f) f = 1.0f;
    if (f < -1.0f) f = -1.0f;
    if (f > -dead && f < dead) return 0.0f;
    return f > 0 ? (f - dead) / (1.0f - dead) : (f + dead) / (1.0f - dead);
}

void ecd_pad_frame(const SceCtrlData *c)
{
    float v[F_COUNT];
    uint32_t b = c->buttons, pressed = b & ~s_prev_buttons, released = ~b & s_prev_buttons;
    uint64_t now = sceKernelGetProcessTimeWide();
    int active = 0, toggled = 0, camera = 0;
    void *gl;

    s_frame++;
    if (s_ready < 0 || !M.runtime_invoke) return;

    float steer = stick(c->lx);
    if (b & SCE_CTRL_LEFT) steer = -1.0f;
    if (b & SCE_CTRL_RIGHT) steer = 1.0f;
    v[F_GAS] = (b & (SCE_CTRL_RTRIGGER | SCE_CTRL_R1 | SCE_CTRL_CROSS)) ? 1.0f : 0.0f;
    v[F_BRAKES] = (b & (SCE_CTRL_LTRIGGER | SCE_CTRL_L1 | SCE_CTRL_SQUARE)) ? -1.0f : 0.0f;
    v[F_HANDBRAKE] = (b & SCE_CTRL_TRIANGLE) ? 1.0f : 0.0f;
    v[F_LEFT] = steer < 0 ? steer : 0.0f;
    v[F_RIGHT] = steer > 0 ? steer : 0.0f;

    /* Select: a short press is the camera (on release), a long one
     * toggles the on-screen controls. */
    if (pressed & SCE_CTRL_SELECT) { s_select_down = now; s_select_long = 0; }
    if ((b & SCE_CTRL_SELECT) && !s_select_long && now - s_select_down >= HIDE_HOLD_US) {
        s_select_long = 1;
        s_hide = !s_hide;
        toggled = 1;
        save_hide();
    }
    if ((released & SCE_CTRL_SELECT) && !s_select_long) camera = 1;

    for (int i = 0; i < F_COUNT; i++) active |= v[i] != 0.0f || s_last[i] != 0.0f;
    active |= steer != 0.0f || s_last_steer != 0.0f;
    active |= camera | toggled | ((pressed | released) & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_CIRCLE));
    s_prev_buttons = b;
    if (steer == 0.0f) ecd_sensor_override_x(0, 0.0f);
    if (!bind_classes()) return;
    update_hiding(toggled);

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
    if (pressed & SCE_CTRL_CIRCLE) call(s_reset, gl, NULL, "Reset");
    if (camera) call(s_next_camera, gl, NULL, "NextCamera");
    if (pressed & SCE_CTRL_UP) call(s_switch_lights, gl, NULL, "SwitchCarLights");
    if ((pressed | released) & SCE_CTRL_DOWN) {
        uint8_t on = (b & SCE_CTRL_DOWN) ? 1 : 0;
        void *args[1] = { &on };
        call(s_play_horn, gl, args, "PlayHorn");
    }
}
