/* Physical controls for driving: the Vita's stick and buttons go straight
 * into the game's GameLogic component through Mono's embedding API.
 *
 * Assembly-CSharp's CarMain.SendInput reads GameLogic's float fields
 * gas and handbreak (0..1), brakes (0..-1: SendInput uses -brakes, the
 * brake lights Mathf.Abs(brakes)), dirLeft (-1..0) and dirRight (0..1);
 * the on-screen buttons only ramp them (GameLogic.Gas(bool) ->
 * InvokeRepeating("IncrementGas")). The keyboard axes the game also reads
 * (CarController.FixedUpdate: GetAxis "Horizontal"/"Vertical") belong to a
 * car class this mode does not use. So: find the live GameLogic with
 * UnityEngine.Object.FindObjectOfType and write the fields each frame,
 * before nativeRender. Fields are written only while a pad control is in
 * use (and once more when it is released), so touch keeps working.
 *
 * Mapping: left stick / D-pad left-right steer (analog on the stick),
 * R or Cross gas, L or Square brake/reverse (L1/R1 bits too: PSTV pads),
 * Triangle handbrake, Circle reset the car (GameLogic.Reset, the HUD's
 * reset button), Select next camera, D-pad up lights, D-pad down horn.
 * Start is Android BACK (input.c).
 */
#include "game/pad.h"
#include "platform/log.h"

#include <psp2/ctrl.h>
#include <stdint.h>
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
    gch_new_fn gchandle_new;
    gch_get_fn gchandle_get_target;
    gch_free_fn gchandle_free;
} M;

enum { F_GAS, F_BRAKES, F_HANDBRAKE, F_LEFT, F_RIGHT, F_COUNT };
static const char *const k_fields[F_COUNT] = { "gas", "brakes", "handbreak", "dirLeft", "dirRight" };

static int s_ready;          /* -1: gave up, 0: not bound yet, 1: classes found */
static void *s_gl_class, *s_find, *s_gl_type;
static void *s_field[F_COUNT];
static void *s_next_camera, *s_switch_lights, *s_play_horn, *s_reset;
static uint32_t s_handle;    /* gchandle of the live GameLogic, 0 if none */
static unsigned s_frame, s_found_frame, s_search_frame;
static float s_last[F_COUNT];
static uint32_t s_prev_buttons;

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
    B(gchandle_new, "mono_gchandle_new");
    B(gchandle_get_target, "mono_gchandle_get_target");
    B(gchandle_free, "mono_gchandle_free");
#undef B
}

/* Assembly-CSharp and UnityEngine are loaded by the time the first scene
 * runs; try until they are. */
static int bind_classes(void)
{
    void *game, *engine, *obj_cls;

    if (s_ready) return s_ready > 0;
    game = M.image_loaded("Assembly-CSharp");
    engine = M.image_loaded("UnityEngine");
    if (!game || !engine) return 0;

    s_gl_class = M.class_from_name(game, "", "GameLogic");
    obj_cls = M.class_from_name(engine, "UnityEngine", "Object");
    s_find = obj_cls ? M.method_from_name(obj_cls, "FindObjectOfType", 1) : NULL;
    if (!s_gl_class || !s_find) {
        LOGW("PAD: GameLogic %p / Object.FindObjectOfType %p not found; pad driving off",
             s_gl_class, s_find);
        s_ready = -1;
        return 0;
    }
    for (int i = 0; i < F_COUNT; i++) {
        s_field[i] = M.field_from_name(s_gl_class, k_fields[i]);
        if (!s_field[i]) { LOGW("PAD: GameLogic.%s not found; pad driving off", k_fields[i]); s_ready = -1; return 0; }
    }
    s_next_camera = M.method_from_name(s_gl_class, "NextCamera", 0);
    s_switch_lights = M.method_from_name(s_gl_class, "SwitchCarLights", 0);
    s_play_horn = M.method_from_name(s_gl_class, "PlayHorn", 1);
    s_reset = M.method_from_name(s_gl_class, "Reset", 0);
    s_gl_type = M.type_get_object(M.domain_get(), M.class_get_type(s_gl_class));
    s_ready = 1;
    LOGI("PAD: bound GameLogic (camera %p, lights %p, horn %p, reset %p)",
         s_next_camera, s_switch_lights, s_play_horn, s_reset);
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

/* The live GameLogic, looked up again at most once a second: scenes come
 * and go, and a destroyed one's managed object would take writes silently. */
static void *game_logic(void)
{
    void *args[1], *o;

    if (s_handle && s_frame - s_found_frame < 60) return M.gchandle_get_target(s_handle);
    if (!s_handle && s_frame - s_search_frame < 30 && s_search_frame) return NULL;
    s_search_frame = s_frame ? s_frame : 1;
    args[0] = s_gl_type;
    o = call(s_find, NULL, args, "FindObjectOfType(GameLogic)");
    if (s_handle) { M.gchandle_free(s_handle); s_handle = 0; }
    if (o) {
        static int logged;
        if (!logged++) LOGI("PAD: found GameLogic %p", o);
        s_handle = M.gchandle_new(o, 0);
        s_found_frame = s_frame;
    }
    return o;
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
    int active = 0;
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

    for (int i = 0; i < F_COUNT; i++) active |= v[i] != 0.0f || s_last[i] != 0.0f;
    active |= (pressed | released) & (SCE_CTRL_SELECT | SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_CIRCLE);
    s_prev_buttons = b;
    if (!active || !bind_classes() || !(gl = game_logic())) {
        if (!active) memset(s_last, 0, sizeof(s_last));
        return;
    }

    for (int i = 0; i < F_COUNT; i++) {
        if (v[i] == 0.0f && s_last[i] == 0.0f) continue;
        M.field_set_value(gl, s_field[i], &v[i]);
        s_last[i] = v[i];
    }
    if (pressed & SCE_CTRL_CIRCLE) call(s_reset, gl, NULL, "Reset");
    if (pressed & SCE_CTRL_SELECT) call(s_next_camera, gl, NULL, "NextCamera");
    if (pressed & SCE_CTRL_UP) call(s_switch_lights, gl, NULL, "SwitchCarLights");
    if ((pressed | released) & SCE_CTRL_DOWN) {
        uint8_t on = (b & SCE_CTRL_DOWN) ? 1 : 0;
        void *args[1] = { &on };
        call(s_play_horn, gl, args, "PlayHorn");
    }
}
