/* The Java side of the game for libunity 4.7.2f1 / libmain (see unity_jni.h).
 *
 * Why not FalsoJNI's own method tables: they match methods by name only
 * (Unity calls get(II)I on KeyCharacterMap and getInt on
 * SharedPreferences, start/stop on several classes), they cannot tell
 * which object a call is on, and its Call*MethodA variants hand the
 * handlers a va_list into a dead stack frame. Unity's C# side
 * (AndroidJNI.Call*Method) goes through exactly those A variants.
 *
 * Here a jmethodID is a slot that records class, name and signature;
 * every V/variadic call is converted to a jvalue array from that
 * signature, and handlers get (this, args). Return values come back
 * through a jvalue. All float-returning entry points are softfp (the
 * libraries are armeabi-v7a softfp, we are hardfp).
 *
 * Unknown methods and fields are logged once ("[JNI] missing ...") and
 * return 0 / false / "" / a fake object of the declared return class,
 * so the log reads as a to-do list.
 */
#include "jni/unity_jni.h"
#include "jni/prefs.h"
#include "jni/store.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <FalsoJNI.h>
#include <FalsoJNI_Impl.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOFTFP __attribute__((pcs("aapcs")))

/* ------------------------------------------------------------------ */
/* FalsoJNI wants these tables; every lookup goes through our overrides. */
NameToMethodID nameToMethodId[] = { { 0, "", METHOD_TYPE_VOID } };
MethodsBoolean methodsBoolean[] = { { 0, NULL } };
MethodsByte    methodsByte[]    = { { 0, NULL } };
MethodsChar    methodsChar[]    = { { 0, NULL } };
MethodsDouble  methodsDouble[]  = { { 0, NULL } };
MethodsFloat   methodsFloat[]   = { { 0, NULL } };
MethodsInt     methodsInt[]     = { { 0, NULL } };
MethodsLong    methodsLong[]    = { { 0, NULL } };
MethodsObject  methodsObject[]  = { { 0, NULL } };
MethodsShort   methodsShort[]   = { { 0, NULL } };
MethodsVoid    methodsVoid[]    = { { 0, NULL } };
NameToFieldID  nameToFieldId[]  = { { 0, "", FIELD_TYPE_INT } };
FieldsBoolean  fieldsBoolean[]  = { { 0, 0 } };
FieldsByte     fieldsByte[]     = { { 0, 0 } };
FieldsChar     fieldsChar[]     = { { 0, 0 } };
FieldsDouble   fieldsDouble[]   = { { 0, 0 } };
FieldsFloat    fieldsFloat[]    = { { 0, 0 } };
FieldsInt      fieldsInt[]      = { { 0, 0 } };
FieldsLong     fieldsLong[]     = { { 0, 0 } };
FieldsShort    fieldsShort[]    = { { 0, 0 } };
FieldsObject   fieldsObject[]   = { { 0, NULL } };
__FALSOJNI_IMPL_CONTAINER_SIZES

/* ------------------------------------------------------------------ */
/* Classes and objects */

#define CLS_MAGIC 0x45434c53u   /* "ECLS" */
#define OBJ_MAGIC 0x454f424au   /* "EOBJ" */

typedef struct fcls {
    uint32_t magic;
    char name[124];
    struct fcls *next;
} fcls;

typedef struct fobj {
    uint32_t magic;
    const char *cls;        /* interned class name */
    char *str;              /* File path, prefs name, service name, ... */
    void *ptr;              /* ecd_prefs for SharedPreferences/Editor */
    int32_t i[8];
    float f[8];
} fobj;

static fcls *s_classes;
static pthread_mutex_t s_cls_lock = PTHREAD_MUTEX_INITIALIZER;

static fcls *intern(const char *name)
{
    fcls *c;
    char norm[124];
    size_t i;

    if (!name) name = "java/lang/Object";
    /* "Lfoo/Bar;" and "foo.Bar" both become "foo/Bar". */
    if (name[0] == 'L' && strchr(name, ';')) name++;
    for (i = 0; name[i] && name[i] != ';' && i < sizeof(norm) - 1; i++)
        norm[i] = name[i] == '.' ? '/' : name[i];
    norm[i] = 0;

    pthread_mutex_lock(&s_cls_lock);
    for (c = s_classes; c; c = c->next)
        if (strcmp(c->name, norm) == 0) break;
    if (!c) {
        c = calloc(1, sizeof(*c));
        c->magic = CLS_MAGIC;
        snprintf(c->name, sizeof(c->name), "%s", norm);
        c->next = s_classes;
        s_classes = c;
    }
    pthread_mutex_unlock(&s_cls_lock);
    return c;
}

static fcls *as_cls(const void *p)
{
    return (p && ((const fcls *)p)->magic == CLS_MAGIC) ? (fcls *)p : NULL;
}
static fobj *as_obj(const void *p)
{
    return (p && ((const fobj *)p)->magic == OBJ_MAGIC) ? (fobj *)p : NULL;
}

static fobj *new_obj(const char *cls)
{
    fobj *o = calloc(1, sizeof(*o));
    o->magic = OBJ_MAGIC;
    o->cls = intern(cls)->name;
    return o;
}

static fobj *new_obj_str(const char *cls, const char *s)
{
    fobj *o = new_obj(cls);
    o->str = strdup(s ? s : "");
    return o;
}

/* Class name of anything a library may hand back to us. */
static const char *class_of(const void *p)
{
    fobj *o = as_obj(p);
    if (o) return o->cls;
    if (as_cls(p)) return "java/lang/Class";
    return p ? "java/lang/String" : "null";   /* FalsoJNI strings/arrays */
}

static const char *cls_name(jclass c)
{
    fcls *k = as_cls(c);
    return k ? k->name : class_of(c);
}

static jstring jstr(const char *s)
{
    return s ? jni->NewStringUTF(&jni, s) : NULL;
}

/* Copy a Java string into buf ("" for NULL). */
static const char *cstr(jobject s, char *buf, size_t n)
{
    const char *u;
    buf[0] = 0;
    if (!s) return buf;
    if (as_obj(s) || as_cls(s)) {
        snprintf(buf, n, "<%s>", class_of(s));
        return buf;
    }
    u = jni->GetStringUTFChars(&jni, (jstring)s, NULL);
    if (u) {
        snprintf(buf, n, "%s", u);
        jni->ReleaseStringUTFChars(&jni, (jstring)s, (char *)u);
    }
    return buf;
}

/* ------------------------------------------------------------------ */
/* Well-known objects */

static fobj *s_player, *s_activity, *s_display, *s_locale;

#define SCREEN_W 960
#define SCREEN_H 544
#define SCREEN_DPI 220

#define APK_PATH   "/data/app/" ECD_PACKAGE "-1.apk"
#define FILES_DIR  "/data/data/" ECD_PACKAGE "/files"
#define CACHE_DIR  "/data/data/" ECD_PACKAGE "/cache"
#define EXT_DIR    "/storage/emulated/0/Android/data/" ECD_PACKAGE "/files"

jobject ecd_jni_player(void)   { return (jobject)s_player; }
jobject ecd_jni_activity(void) { return (jobject)s_activity; }
jobject ecd_jni_new_object(const char *cls) { return (jobject)new_obj(cls); }
jclass  ecd_jni_find_class(const char *name) { return (jclass)intern(name); }
jstring ecd_jni_new_string(const char *s) { return jstr(s); }
JavaVM *ecd_jni_vm(void)  { return &jvm; }
JNIEnv *ecd_jni_env(void) { return &jni; }

/* ------------------------------------------------------------------ */
/* Method implementations: (this, args) -> jvalue */

typedef jvalue (*mfn)(jobject thiz, const jvalue *a);

static jvalue V_(void)          { jvalue r; r.j = 0; return r; }
static jvalue I_(jint v)        { jvalue r; r.j = 0; r.i = v; return r; }
static jvalue Z_(int v)         { jvalue r; r.j = 0; r.z = v ? JNI_TRUE : JNI_FALSE; return r; }
static jvalue J_(jlong v)       { jvalue r; r.j = v; return r; }
static jvalue F_(float v)       { jvalue r; r.j = 0; r.f = v; return r; }
static jvalue L_(const void *v) { jvalue r; r.j = 0; r.l = (jobject)v; return r; }
static jvalue S_(const char *s) { return L_(jstr(s)); }

#define M(fn) static jvalue fn(jobject thiz, const jvalue *a)
#define UNUSED (void)thiz; (void)a

/* Context / Activity */
M(m_getPackageName)     { UNUSED; return S_(ECD_PACKAGE); }
M(m_getPackageCodePath) { UNUSED; return S_(APK_PATH); }
M(m_getFilesDir)        { UNUSED; return L_(new_obj_str("java/io/File", FILES_DIR)); }
M(m_getCacheDir)        { UNUSED; return L_(new_obj_str("java/io/File", CACHE_DIR)); }
M(m_getExtFilesDir)     { UNUSED; return L_(new_obj_str("java/io/File", EXT_DIR)); }
M(m_self)               { (void)a; return L_(thiz); }
M(m_activity)           { UNUSED; return L_(s_activity); }
M(m_getSharedPrefs)
{
    char name[96];
    fobj *o;
    (void)thiz;
    cstr(a[0].l, name, sizeof(name));
    o = new_obj_str("android/content/SharedPreferences", name);
    o->ptr = ecd_prefs_open(name);
    return L_(o);
}
M(m_getSystemService)
{
    char name[64];
    const char *cls = "java/lang/Object";
    (void)thiz;
    cstr(a[0].l, name, sizeof(name));
    if (!strcmp(name, "window"))        cls = "android/view/WindowManager";
    else if (!strcmp(name, "power"))    cls = "android/os/PowerManager";
    else if (!strcmp(name, "vibrator")) cls = "android/os/Vibrator";
    else if (!strcmp(name, "phone"))    cls = "android/telephony/TelephonyManager";
    else if (!strcmp(name, "display"))  cls = "android/hardware/display/DisplayManager";
    else if (!strcmp(name, "audio"))    cls = "android/media/AudioManager";
    else if (!strcmp(name, "sensor"))   cls = "android/hardware/SensorManager";
    else if (!strcmp(name, "connectivity")) cls = "android/net/ConnectivityManager";
    LOGI("[JNI] getSystemService(\"%s\") -> %s", name, cls);
    return L_(new_obj_str(cls, name));
}
M(m_getContentResolver) { UNUSED; return L_(new_obj("android/content/ContentResolver")); }
M(m_getPackageManager)  { UNUSED; return L_(new_obj("android/content/pm/PackageManager")); }
M(m_getApplicationInfo)
{
    UNUSED;
    return L_(new_obj_str("android/content/pm/ApplicationInfo", APK_PATH));
}
M(m_getInstaller)       { UNUSED; return S_("com.android.vending"); }
M(m_permission)         { UNUSED; return I_(0); }      /* PERMISSION_GRANTED */
M(m_getIntent)          { UNUSED; return L_(new_obj("android/content/Intent")); }
M(m_null)               { UNUSED; return L_(NULL); }
M(m_getOrientation)     { UNUSED; return I_(0); }      /* SCREEN_ORIENTATION_LANDSCAPE */

/* java.io.File */
M(m_filePath)
{
    fobj *o = as_obj(thiz);
    (void)a;
    return S_(o && o->str ? o->str : "");
}
M(m_true)  { UNUSED; return Z_(1); }
M(m_false) { UNUSED; return Z_(0); }
M(m_void)  { UNUSED; return V_(); }
M(m_zeroI) { UNUSED; return I_(0); }

/* On Android, triggerResizeCall() and setScreenSize(w, h, low) make Java
 * re-lay out the SurfaceView, which ends in surfaceChanged ->
 * nativeResize. Unity waits for that: without it the screen stayed
 * 128x128 (glViewport(0,0,128,128)). The render loop answers with
 * nativeResize(960, 544, ...) before the next frame; the Vita's surface
 * is always 960x544, so a smaller setScreenSize is not honoured. */
static volatile int s_resize_pending;
int ecd_jni_take_resize(void) { int r = s_resize_pending; s_resize_pending = 0; return r; }
M(m_triggerResizeCall) { UNUSED; s_resize_pending = 1; return I_(0); }
M(m_setScreenSize)
{
    (void)thiz;
    LOGI("[JNI] setScreenSize(%d, %d, low=%d)", (int)a[0].i, (int)a[1].i, (int)a[2].z);
    s_resize_pending = 1;
    return I_(0);
}

/* SharedPreferences and its Editor (same backing store) */
static ecd_prefs *prefs_of(jobject thiz)
{
    fobj *o = as_obj(thiz);
    return o ? (ecd_prefs *)o->ptr : NULL;
}
#define PREFS_KEY(n) char key[512]; ecd_prefs *p = prefs_of(thiz); cstr(a[n].l, key, sizeof(key)); if (!p) return V_()
M(m_prefsGetInt)    { PREFS_KEY(0); return I_(ecd_prefs_get_int(p, key, a[1].i)); }
M(m_prefsGetLong)   { PREFS_KEY(0); return J_(ecd_prefs_get_long(p, key, a[1].j)); }
M(m_prefsGetFloat)  { PREFS_KEY(0); return F_(ecd_prefs_get_float(p, key, a[1].f)); }
M(m_prefsGetBool)   { PREFS_KEY(0); return Z_(ecd_prefs_get_bool(p, key, a[1].z)); }
M(m_prefsContains)  { PREFS_KEY(0); return Z_(ecd_prefs_contains(p, key)); }
M(m_prefsGetString)
{
    PREFS_KEY(0);
    const char *v = ecd_prefs_get_string(p, key, NULL);
    if (v) return S_(v);
    return L_(a[1].l);      /* the caller's default, possibly null */
}
M(m_prefsEdit)
{
    fobj *o = as_obj(thiz), *e;
    (void)a;
    e = new_obj_str("android/content/SharedPreferences$Editor", o && o->str ? o->str : "");
    e->ptr = o ? o->ptr : NULL;
    return L_(e);
}
M(m_editPutInt)    { PREFS_KEY(0); ecd_prefs_put_int(p, key, a[1].i);   return L_(thiz); }
M(m_editPutLong)   { PREFS_KEY(0); ecd_prefs_put_long(p, key, a[1].j);  return L_(thiz); }
M(m_editPutFloat)  { PREFS_KEY(0); ecd_prefs_put_float(p, key, a[1].f); return L_(thiz); }
M(m_editPutBool)   { PREFS_KEY(0); ecd_prefs_put_bool(p, key, a[1].z);  return L_(thiz); }
M(m_editRemove)    { PREFS_KEY(0); ecd_prefs_remove(p, key);            return L_(thiz); }
M(m_editPutString)
{
    PREFS_KEY(0);
    char *val = NULL;
    if (a[1].l) {
        const char *u = jni->GetStringUTFChars(&jni, (jstring)a[1].l, NULL);
        val = strdup(u ? u : "");
        if (u) jni->ReleaseStringUTFChars(&jni, (jstring)a[1].l, (char *)u);
    }
    ecd_prefs_put_string(p, key, val ? val : "");
    free(val);
    return L_(thiz);
}
M(m_editClear)
{
    ecd_prefs *p = prefs_of(thiz);
    (void)a;
    if (p) ecd_prefs_clear(p);
    return L_(thiz);
}
M(m_editCommit)
{
    ecd_prefs *p = prefs_of(thiz);
    (void)a;
    if (p) ecd_prefs_commit(p);
    return Z_(1);
}

/* Display, DisplayMetrics (fields read back through GetIntField etc.) */
enum { DM_W, DM_H, DM_DPI };
enum { DMF_DENSITY, DMF_XDPI, DMF_YDPI, DMF_SCALED };
static void fill_metrics(fobj *dm)
{
    if (!dm) return;
    dm->i[DM_W] = SCREEN_W;
    dm->i[DM_H] = SCREEN_H;
    dm->i[DM_DPI] = SCREEN_DPI;
    dm->f[DMF_DENSITY] = SCREEN_DPI / 160.0f;
    dm->f[DMF_XDPI] = SCREEN_DPI;
    dm->f[DMF_YDPI] = SCREEN_DPI;
    dm->f[DMF_SCALED] = SCREEN_DPI / 160.0f;
}
M(m_getDefaultDisplay) { UNUSED; return L_(s_display); }
M(m_getMetrics)        { (void)thiz; fill_metrics(as_obj(a[0].l)); return V_(); }
M(m_dispWidth)         { UNUSED; return I_(SCREEN_W); }
M(m_dispHeight)        { UNUSED; return I_(SCREEN_H); }
M(m_refreshRate)       { UNUSED; return F_(60.0f); }

/* Settings.Secure / TelephonyManager */
M(m_secureGetString)   { UNUSED; return S_("5e7a0c1d2b3f4a96"); }
M(m_getDeviceId)       { UNUSED; return S_("000000000000000"); }

/* java.util.Locale */
M(m_localeDefault)     { UNUSED; return L_(s_locale); }
M(m_localeISO3)        { UNUSED; return S_("eng"); }
M(m_localeLang)        { UNUSED; return S_("en"); }
M(m_localeCountry)     { UNUSED; return S_("US"); }
M(m_localeString)      { UNUSED; return S_("en_US"); }

/* Misc services */
M(m_newWakeLock)       { UNUSED; return L_(new_obj("android/os/PowerManager$WakeLock")); }
M(m_keyMapLoad)        { UNUSED; return L_(new_obj("android/view/KeyCharacterMap")); }
M(m_emptyIntArray)     { UNUSED; return L_(jni->NewIntArray(&jni, 0)); }
M(m_sampleRate)        { UNUSED; return I_(48000); }
M(m_frameCount)        { UNUSED; return I_(512); }

/* UnityPlayer */
M(m_showVideo)
{
    char path[256];
    (void)thiz;
    LOGW("[JNI] showVideoPlayer(\"%s\") -- video is not implemented", cstr(a[0].l, path, sizeof(path)));
    return V_();
}
M(m_kill)              { UNUSED; LOGW("[JNI] UnityPlayer.kill() -- the game asked to quit"); return V_(); }

/* com.outlinegames.unibill.UniBill: the free shop (jni/store.c) */
/* java.lang.Class.forName: Unity's _AndroidJNIHelper.FindClass (used by
 * AndroidJavaClass) asks Java for the class by its dotted name. */
M(m_forName)
{
    char name[124];
    (void)thiz;
    return L_(intern(cstr(a[0].l, name, sizeof(name))));
}

#define UNIBILL "com/outlinegames/unibill/UniBill"
M(m_uniInstance)   { UNUSED; return L_(new_obj(UNIBILL)); }
M(m_uniInitialise)
{
    static char json[8192];
    (void)thiz;
    ecd_store_initialise(cstr(a[0].l, json, sizeof(json)));
    return V_();
}
M(m_uniPurchase)
{
    char json[512];
    (void)thiz;
    ecd_store_purchase(cstr(a[0].l, json, sizeof(json)));
    return V_();
}
M(m_uniRestore)    { UNUSED; ecd_store_restore(); return V_(); }

/* com.unity3d.player.ReflectionHelper: AndroidJNIHelper.GetMethodID & co.
 * ask Java for a java.lang.reflect.Method/Field/Constructor and turn it into
 * an ID with FromReflectedMethod/Field. Our reflected objects just carry the
 * slot in ptr. */
static jmethodID get_method(jclass clazz, const char *name, const char *sig, int is_static);
static jfieldID get_field(jclass clazz, const char *name, const char *sig, int is_static);
M(m_refGetMethod)
{
    char n[64], sg[192]; fobj *o; (void)thiz;
    cstr(a[1].l, n, sizeof(n)); cstr(a[2].l, sg, sizeof(sg));
    o = new_obj("java/lang/reflect/Method");
    o->ptr = (void *)get_method((jclass)a[0].l, n, sg, a[3].z);
    return L_(o);
}
M(m_refGetField)
{
    char n[64], sg[128]; fobj *o; (void)thiz;
    cstr(a[1].l, n, sizeof(n)); cstr(a[2].l, sg, sizeof(sg));
    o = new_obj("java/lang/reflect/Field");
    o->ptr = (void *)get_field((jclass)a[0].l, n, sg, a[3].z);
    return L_(o);
}
M(m_refGetCtor)
{
    char sg[192]; fobj *o; (void)thiz;
    cstr(a[1].l, sg, sizeof(sg));
    o = new_obj("java/lang/reflect/Constructor");
    o->ptr = (void *)get_method((jclass)a[0].l, "<init>", sg, 0);
    return L_(o);
}

typedef struct {
    const char *cls;    /* NULL: any class */
    const char *name;
    const char *sig;    /* NULL: any signature */
    mfn fn;
} mimpl;

static const mimpl k_methods[] = {
    /* Context, Activity, UnityPlayer (Unity asks the activity or the player) */
    { "com/unity3d/player/ReflectionHelper", "getMethodID", NULL, m_refGetMethod },
    { "com/unity3d/player/ReflectionHelper", "getFieldID", NULL, m_refGetField },
    { "com/unity3d/player/ReflectionHelper", "getConstructorID", NULL, m_refGetCtor },
    { NULL, "getPackageName",       "()Ljava/lang/String;", m_getPackageName },
    { NULL, "getPackageCodePath",   "()Ljava/lang/String;", m_getPackageCodePath },
    { NULL, "getPackageResourcePath","()Ljava/lang/String;", m_getPackageCodePath },
    { NULL, "getFilesDir",          "()Ljava/io/File;", m_getFilesDir },
    { NULL, "getCacheDir",          "()Ljava/io/File;", m_getCacheDir },
    { NULL, "getExternalFilesDir",  NULL, m_getExtFilesDir },
    { NULL, "getExternalCacheDir",  NULL, m_getExtFilesDir },
    { NULL, "getApplicationContext","()Landroid/content/Context;", m_activity },
    { NULL, "getSharedPreferences", "(Ljava/lang/String;I)Landroid/content/SharedPreferences;", m_getSharedPrefs },
    { NULL, "getSystemService",     "(Ljava/lang/String;)Ljava/lang/Object;", m_getSystemService },
    { NULL, "getContentResolver",   "()Landroid/content/ContentResolver;", m_getContentResolver },
    { NULL, "getPackageManager",    "()Landroid/content/pm/PackageManager;", m_getPackageManager },
    { NULL, "getApplicationInfo",   NULL, m_getApplicationInfo },
    { NULL, "getInstallerPackageName", "(Ljava/lang/String;)Ljava/lang/String;", m_getInstaller },
    { NULL, "checkCallingOrSelfPermission", "(Ljava/lang/String;)I", m_permission },
    { NULL, "getIntent",            "()Landroid/content/Intent;", m_getIntent },
    { NULL, "getExtras",            "()Landroid/os/Bundle;", m_null },
    { NULL, "getData",              "()Landroid/net/Uri;", m_null },
    { NULL, "getRequestedOrientation", "()I", m_getOrientation },
    { NULL, "setRequestedOrientation", "(I)V", m_void },
    { NULL, "getClassLoader",       NULL, m_self },

    /* java.io.File */
    { "java/io/File", "getPath",         "()Ljava/lang/String;", m_filePath },
    { "java/io/File", "getAbsolutePath", "()Ljava/lang/String;", m_filePath },
    { "java/io/File", "getCanonicalPath","()Ljava/lang/String;", m_filePath },
    { "java/io/File", "toString",        "()Ljava/lang/String;", m_filePath },
    { "java/io/File", "exists",          "()Z", m_true },
    { "java/io/File", "mkdirs",          "()Z", m_true },

    /* SharedPreferences / Editor (PlayerPrefs) */
    { "android/content/SharedPreferences", "getInt",    "(Ljava/lang/String;I)I", m_prefsGetInt },
    { "android/content/SharedPreferences", "getLong",   "(Ljava/lang/String;J)J", m_prefsGetLong },
    { "android/content/SharedPreferences", "getFloat",  "(Ljava/lang/String;F)F", m_prefsGetFloat },
    { "android/content/SharedPreferences", "getBoolean","(Ljava/lang/String;Z)Z", m_prefsGetBool },
    { "android/content/SharedPreferences", "getString", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", m_prefsGetString },
    { "android/content/SharedPreferences", "contains",  "(Ljava/lang/String;)Z", m_prefsContains },
    { "android/content/SharedPreferences", "edit",      "()Landroid/content/SharedPreferences$Editor;", m_prefsEdit },
    { "android/content/SharedPreferences$Editor", "putInt",    NULL, m_editPutInt },
    { "android/content/SharedPreferences$Editor", "putLong",   NULL, m_editPutLong },
    { "android/content/SharedPreferences$Editor", "putFloat",  NULL, m_editPutFloat },
    { "android/content/SharedPreferences$Editor", "putBoolean",NULL, m_editPutBool },
    { "android/content/SharedPreferences$Editor", "putString", NULL, m_editPutString },
    { "android/content/SharedPreferences$Editor", "remove",    NULL, m_editRemove },
    { "android/content/SharedPreferences$Editor", "clear",     NULL, m_editClear },
    { "android/content/SharedPreferences$Editor", "commit",    "()Z", m_editCommit },
    { "android/content/SharedPreferences$Editor", "apply",     "()V", m_editCommit },

    /* Display */
    { NULL, "getDefaultDisplay",    "()Landroid/view/Display;", m_getDefaultDisplay },
    { NULL, "getDisplay",           "(I)Landroid/view/Display;", m_getDefaultDisplay },
    { "android/view/Display", "getMetrics",     "(Landroid/util/DisplayMetrics;)V", m_getMetrics },
    { "android/view/Display", "getRealMetrics", "(Landroid/util/DisplayMetrics;)V", m_getMetrics },
    { "android/view/Display", "getWidth",       "()I", m_dispWidth },
    { "android/view/Display", "getHeight",      "()I", m_dispHeight },
    { "android/view/Display", "getRotation",    "()I", m_zeroI },
    { "android/view/Display", "getOrientation", "()I", m_zeroI },
    { "android/view/Display", "getDisplayId",   "()I", m_zeroI },
    { "android/view/Display", "getRefreshRate", "()F", m_refreshRate },

    /* Identity */
    { "android/provider/Settings$Secure", "getString", NULL, m_secureGetString },
    { "android/telephony/TelephonyManager", "getDeviceId", NULL, m_getDeviceId },

    /* Locale */
    { "java/util/Locale", "getDefault",      "()Ljava/util/Locale;", m_localeDefault },
    { "java/util/Locale", "getISO3Language", "()Ljava/lang/String;", m_localeISO3 },
    { "java/util/Locale", "getLanguage",     "()Ljava/lang/String;", m_localeLang },
    { "java/util/Locale", "getCountry",      "()Ljava/lang/String;", m_localeCountry },
    { "java/util/Locale", "toString",        "()Ljava/lang/String;", m_localeString },

    /* Power, vibration, keyboard, input devices, audio */
    { "android/os/PowerManager", "newWakeLock", NULL, m_newWakeLock },
    { "android/os/PowerManager$WakeLock", "isHeld", "()Z", m_false },
    { "android/os/Vibrator", "hasVibrator", "()Z", m_false },
    { "android/view/KeyCharacterMap", "load", NULL, m_keyMapLoad },
    { "android/view/KeyCharacterMap", "get", "(II)I", m_zeroI },
    { "android/view/InputDevice", "getDeviceIds", "()[I", m_emptyIntArray },
    { "android/view/InputDevice", "getDevice", NULL, m_null },
    { NULL, "getPrimaryOutputSamplingRate", "()I", m_sampleRate },
    { NULL, "getPrimaryOutputFrameCount",   "()I", m_frameCount },

    /* Unibill's Google Play half: the free shop */
    { "java/lang/Class", "forName",   NULL, m_forName },
    { UNIBILL, "instance",            NULL, m_uniInstance },
    { UNIBILL, "initialise",          NULL, m_uniInitialise },
    { UNIBILL, "purchaseProduct",     NULL, m_uniPurchase },
    { UNIBILL, "restoreTransactions", NULL, m_uniRestore },
    { UNIBILL, "finishTransaction",   NULL, m_void },
    { UNIBILL, "pollForConsumables",  NULL, m_void },

    /* UnityPlayer */
    { NULL, "getSplashMode",          "()I", m_zeroI },
    { NULL, "triggerResizeCall",      "()V", m_triggerResizeCall },
    { NULL, "setScreenSize",          "(IIZ)V", m_setScreenSize },
    { NULL, "getInternetReachability","()I", m_zeroI },     /* NotReachable */
    { NULL, "showVideoPlayer",        NULL,  m_showVideo },
    { NULL, "kill",                   "()V", m_kill },
    { NULL, "loadLibrary",            "(Ljava/lang/String;)Z", m_true },
};

/* ------------------------------------------------------------------ */
/* Method slots (jmethodID) */

#define SLOT_MAGIC 0x454d4944u  /* "EMID" */
#define MAX_ARGS 16

typedef struct mslot {
    uint32_t magic;
    char cls[124];
    char name[64];
    char sig[192];
    char argt[MAX_ARGS];   /* Z B C S I J F D L per parameter */
    int nargs;
    char ret;              /* V Z B C S I J F D L */
    char retcls[124];      /* for L returns */
    mfn fn;
    volatile int seen;
    struct mslot *next;
} mslot;

static mslot *s_slots;
static pthread_mutex_t s_slot_lock = PTHREAD_MUTEX_INITIALIZER;

static void parse_sig(mslot *m)
{
    const char *p = m->sig;
    if (*p == '(') p++;
    m->nargs = 0;
    while (*p && *p != ')') {
        char t = *p;
        if (t == '[') {
            while (*p == '[') p++;
            if (*p == 'L') p = strchr(p, ';');
            t = 'L';
        } else if (t == 'L') {
            p = strchr(p, ';');
        }
        if (!p) break;
        if (m->nargs < MAX_ARGS) m->argt[m->nargs++] = t;
        p++;
    }
    m->ret = 'V';
    m->retcls[0] = 0;
    if (p && *p == ')') {
        p++;
        m->ret = (*p == '[') ? 'L' : (*p ? *p : 'V');
        if (*p == 'L') {
            size_t i;
            p++;
            for (i = 0; p[i] && p[i] != ';' && i < sizeof(m->retcls) - 1; i++) m->retcls[i] = p[i];
            m->retcls[i] = 0;
        } else if (*p == '[') {
            snprintf(m->retcls, sizeof(m->retcls), "%s", p);
        }
    }
}

static mfn find_impl(const char *cls, const char *name, const char *sig)
{
    size_t i;
    /* Class-specific entries win over class-agnostic ones. */
    for (i = 0; i < sizeof(k_methods) / sizeof(k_methods[0]); i++) {
        const mimpl *e = &k_methods[i];
        if (e->cls && !strcmp(e->cls, cls) && !strcmp(e->name, name) && (!e->sig || !strcmp(e->sig, sig)))
            return e->fn;
    }
    for (i = 0; i < sizeof(k_methods) / sizeof(k_methods[0]); i++) {
        const mimpl *e = &k_methods[i];
        if (!e->cls && !strcmp(e->name, name) && (!e->sig || !strcmp(e->sig, sig)))
            return e->fn;
    }
    return NULL;
}

static jmethodID get_method(jclass clazz, const char *name, const char *sig, int is_static)
{
    const char *cls = cls_name(clazz);
    mslot *m;

    if (!name) name = "?";
    if (!sig) sig = "()V";
    pthread_mutex_lock(&s_slot_lock);
    for (m = s_slots; m; m = m->next)
        if (!strcmp(m->cls, cls) && !strcmp(m->name, name) && !strcmp(m->sig, sig)) break;
    if (!m) {
        m = calloc(1, sizeof(*m));
        m->magic = SLOT_MAGIC;
        snprintf(m->cls, sizeof(m->cls), "%s", cls);
        snprintf(m->name, sizeof(m->name), "%s", name);
        snprintf(m->sig, sizeof(m->sig), "%s", sig);
        parse_sig(m);
        m->fn = find_impl(m->cls, m->name, m->sig);
        m->next = s_slots;
        s_slots = m;
        LOGI("[JNI] %s %s.%s%s%s", is_static ? "GetStaticMethodID" : "GetMethodID",
             m->cls, m->name, m->sig, m->fn ? "" : "  (missing)");
    }
    pthread_mutex_unlock(&s_slot_lock);
    return (jmethodID)m;
}

static mslot *as_slot(jmethodID id)
{
    mslot *m = (mslot *)id;
    return (m && m->magic == SLOT_MAGIC) ? m : NULL;
}

static void va_to_args(const mslot *m, va_list ap, jvalue *out)
{
    for (int i = 0; i < m->nargs; i++) {
        out[i].j = 0;
        switch (m->argt[i]) {
        case 'Z': out[i].z = (jboolean)va_arg(ap, int); break;
        case 'B': out[i].b = (jbyte)va_arg(ap, int); break;
        case 'C': out[i].c = (jchar)va_arg(ap, int); break;
        case 'S': out[i].s = (jshort)va_arg(ap, int); break;
        case 'I': out[i].i = va_arg(ap, jint); break;
        case 'J': out[i].j = va_arg(ap, jlong); break;
        case 'F': out[i].f = (jfloat)va_arg(ap, double); break;
        case 'D': out[i].d = va_arg(ap, double); break;
        default:  out[i].l = va_arg(ap, jobject); break;
        }
    }
}

static jvalue invoke(jobject thiz, jmethodID id, const jvalue *args)
{
    mslot *m = as_slot(id);
    jvalue r;

    r.j = 0;
    if (!m) {
        LOGE("[JNI] call through a bad jmethodID %p on %s", (void *)id, class_of(thiz));
        return r;
    }
    if (!m->seen) {
        m->seen = 1;
        LOGI("[JNI] first call %s.%s%s on %s%s", m->cls, m->name, m->sig, class_of(thiz),
             m->fn ? "" : "  (missing: default value)");
    }
    if (m->fn) return m->fn(thiz, args);
    if (m->ret == 'L') {
        if (!strcmp(m->retcls, "java/lang/String")) r.l = NULL;
        else if (m->retcls[0] == '[') r.l = NULL;
        else r.l = (jobject)new_obj(m->retcls);
    }
    return r;
}

/* Call<Type>Method{,V,A} and CallStatic<Type>Method{,V,A} */
#define DEF_CALLS(Type, ctype, fld)                                                         \
    static SOFTFP ctype Call##Type##MethodA_(JNIEnv *e, jobject o, jmethodID m, const jvalue *a) \
    { (void)e; return (ctype)invoke(o, m, a).fld; }                                         \
    static SOFTFP ctype Call##Type##MethodV_(JNIEnv *e, jobject o, jmethodID m, va_list ap) \
    {                                                                                       \
        jvalue a[MAX_ARGS]; mslot *s = as_slot(m);                                          \
        (void)e; if (s) va_to_args(s, ap, a);                                               \
        return (ctype)invoke(o, m, a).fld;                                                  \
    }                                                                                       \
    static ctype Call##Type##Method_(JNIEnv *e, jobject o, jmethodID m, ...)                \
    {                                                                                       \
        va_list ap; ctype r; va_start(ap, m);                                               \
        r = Call##Type##MethodV_(e, o, m, ap); va_end(ap); return r;                        \
    }                                                                                       \
    static SOFTFP ctype CallStatic##Type##MethodA_(JNIEnv *e, jclass c, jmethodID m, const jvalue *a) \
    { (void)e; return (ctype)invoke((jobject)c, m, a).fld; }                                \
    static SOFTFP ctype CallStatic##Type##MethodV_(JNIEnv *e, jclass c, jmethodID m, va_list ap) \
    { return Call##Type##MethodV_(e, (jobject)c, m, ap); }                                  \
    static ctype CallStatic##Type##Method_(JNIEnv *e, jclass c, jmethodID m, ...)           \
    {                                                                                       \
        va_list ap; ctype r; va_start(ap, m);                                               \
        r = Call##Type##MethodV_(e, (jobject)c, m, ap); va_end(ap); return r;               \
    }                                                                                       \
    static SOFTFP ctype CallNonvirtual##Type##MethodA_(JNIEnv *e, jobject o, jclass c, jmethodID m, const jvalue *a) \
    { (void)c; return Call##Type##MethodA_(e, o, m, a); }                                   \
    static SOFTFP ctype CallNonvirtual##Type##MethodV_(JNIEnv *e, jobject o, jclass c, jmethodID m, va_list ap) \
    { (void)c; return Call##Type##MethodV_(e, o, m, ap); }                                  \
    static ctype CallNonvirtual##Type##Method_(JNIEnv *e, jobject o, jclass c, jmethodID m, ...) \
    {                                                                                       \
        va_list ap; ctype r; (void)c; va_start(ap, m);                                      \
        r = Call##Type##MethodV_(e, o, m, ap); va_end(ap); return r;                        \
    }

DEF_CALLS(Object, jobject, l)
DEF_CALLS(Boolean, jboolean, z)
DEF_CALLS(Byte, jbyte, b)
DEF_CALLS(Char, jchar, c)
DEF_CALLS(Short, jshort, s)
DEF_CALLS(Int, jint, i)
DEF_CALLS(Long, jlong, j)
DEF_CALLS(Float, jfloat, f)
DEF_CALLS(Double, jdouble, d)

static void CallVoidMethodA_(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{ (void)e; invoke(o, m, a); }
static void CallVoidMethodV_(JNIEnv *e, jobject o, jmethodID m, va_list ap)
{
    jvalue a[MAX_ARGS]; mslot *s = as_slot(m);
    (void)e; if (s) va_to_args(s, ap, a);
    invoke(o, m, a);
}
static void CallVoidMethod_(JNIEnv *e, jobject o, jmethodID m, ...)
{ va_list ap; va_start(ap, m); CallVoidMethodV_(e, o, m, ap); va_end(ap); }
static void CallStaticVoidMethodA_(JNIEnv *e, jclass c, jmethodID m, const jvalue *a)
{ CallVoidMethodA_(e, (jobject)c, m, a); }
static void CallStaticVoidMethodV_(JNIEnv *e, jclass c, jmethodID m, va_list ap)
{ CallVoidMethodV_(e, (jobject)c, m, ap); }
static void CallStaticVoidMethod_(JNIEnv *e, jclass c, jmethodID m, ...)
{ va_list ap; va_start(ap, m); CallVoidMethodV_(e, (jobject)c, m, ap); va_end(ap); }
static void CallNonvirtualVoidMethodA_(JNIEnv *e, jobject o, jclass c, jmethodID m, const jvalue *a)
{ (void)c; CallVoidMethodA_(e, o, m, a); }
static void CallNonvirtualVoidMethodV_(JNIEnv *e, jobject o, jclass c, jmethodID m, va_list ap)
{ (void)c; CallVoidMethodV_(e, o, m, ap); }
static void CallNonvirtualVoidMethod_(JNIEnv *e, jobject o, jclass c, jmethodID m, ...)
{ va_list ap; (void)c; va_start(ap, m); CallVoidMethodV_(e, o, m, ap); va_end(ap); }

/* NewObject: a fake object of the class; <init> runs if we implement it. */
static jobject NewObjectA_(JNIEnv *e, jclass c, jmethodID m, const jvalue *a)
{
    fobj *o;
    (void)e;
    /* Strings must be FalsoJNI strings: GetStringUTFChars reads them. */
    if (!strcmp(cls_name(c), "java/lang/String")) {
        mslot *s = as_slot(m);
        if (s && s->nargs >= 1 && !strncmp(s->sig, "([B", 3) && a[0].l) {
            jsize n = jni->GetArrayLength(&jni, (jarray)a[0].l);
            jbyte *b = jni->GetByteArrayElements(&jni, (jbyteArray)a[0].l, NULL);
            char *t = malloc((size_t)n + 1);
            jstring r;
            memcpy(t, b, (size_t)n); t[n] = 0;
            jni->ReleaseByteArrayElements(&jni, (jbyteArray)a[0].l, b, JNI_ABORT);
            r = jstr(t); free(t);
            return r;
        }
        return jstr("");
    }
    o = new_obj(cls_name(c));
    invoke((jobject)o, m, a);
    return (jobject)o;
}
static jobject NewObjectV_(JNIEnv *e, jclass c, jmethodID m, va_list ap)
{
    jvalue a[MAX_ARGS]; mslot *s = as_slot(m);
    if (s) va_to_args(s, ap, a);
    return NewObjectA_(e, c, m, a);
}
static jobject NewObject_(JNIEnv *e, jclass c, jmethodID m, ...)
{
    va_list ap; jobject r; va_start(ap, m);
    r = NewObjectV_(e, c, m, ap); va_end(ap); return r;
}
static jobject AllocObject_(JNIEnv *e, jclass c) { (void)e; return (jobject)new_obj(cls_name(c)); }

static jmethodID GetMethodID_(JNIEnv *e, jclass c, const char *n, const char *s)
{ (void)e; return get_method(c, n, s, 0); }
static jmethodID GetStaticMethodID_(JNIEnv *e, jclass c, const char *n, const char *s)
{ (void)e; return get_method(c, n, s, 1); }

/* ------------------------------------------------------------------ */
/* Fields */

typedef jvalue (*ffn)(jobject thiz);

static jvalue f_sdk(jobject t)        { (void)t; return I_(16); }
static jvalue f_zero(jobject t)       { (void)t; return I_(0); }
static jvalue f_player(jobject t)     { (void)t; return L_(s_player); }
static jvalue f_activity(jobject t)   { (void)t; return L_(s_activity); }
static jvalue f_dmW(jobject t)   { fobj *o = as_obj(t); return I_(o ? o->i[DM_W] : SCREEN_W); }
static jvalue f_dmH(jobject t)   { fobj *o = as_obj(t); return I_(o ? o->i[DM_H] : SCREEN_H); }
static jvalue f_dmDpi(jobject t) { fobj *o = as_obj(t); return I_(o ? o->i[DM_DPI] : SCREEN_DPI); }
static jvalue f_dmDensity(jobject t) { fobj *o = as_obj(t); return F_(o ? o->f[DMF_DENSITY] : 1.375f); }
static jvalue f_dmXdpi(jobject t)    { fobj *o = as_obj(t); return F_(o ? o->f[DMF_XDPI] : SCREEN_DPI); }
static jvalue f_dmYdpi(jobject t)    { fobj *o = as_obj(t); return F_(o ? o->f[DMF_YDPI] : SCREEN_DPI); }
static jvalue f_dmScaled(jobject t)  { fobj *o = as_obj(t); return F_(o ? o->f[DMF_SCALED] : 1.375f); }
static jvalue f_appSourceDir(jobject t) { (void)t; return S_(APK_PATH); }
static jvalue f_appDataDir(jobject t)   { (void)t; return S_("/data/data/" ECD_PACKAGE); }
static jvalue f_appLibDir(jobject t)    { (void)t; return S_("/data/app-lib/" ECD_PACKAGE "-1"); }
static jvalue f_fullWakeLock(jobject t) { (void)t; return I_(26); }

typedef struct {
    const char *cls;    /* NULL: any class */
    const char *name;
    ffn fn;             /* or: */
    const char *str;    /* constant string value */
} fimpl;

static const fimpl k_fields[] = {
    { "android/os/Build$VERSION", "SDK_INT",     f_sdk, NULL },
    { "android/os/Build$VERSION", "RELEASE",     NULL, "4.1.2" },
    { "android/os/Build$VERSION", "INCREMENTAL", NULL, "1" },
    { "android/os/Build$VERSION", "CODENAME",    NULL, "REL" },
    { "android/os/Build", "MODEL",        NULL, "PS Vita" },
    { "android/os/Build", "MANUFACTURER", NULL, "Sony" },
    { "android/os/Build", "BRAND",        NULL, "Sony" },
    { "android/os/Build", "DEVICE",       NULL, "psvita" },
    { "android/os/Build", "PRODUCT",      NULL, "psvita" },
    { "android/os/Build", "HARDWARE",     NULL, "psvita" },
    { "android/os/Build", "BOARD",        NULL, "psvita" },
    { "android/os/Build", "CPU_ABI",      NULL, "armeabi-v7a" },
    { "android/os/Build", "CPU_ABI2",     NULL, "armeabi" },
    { "android/os/Build", "ID",           NULL, "JZO54K" },
    { "android/os/Build", "DISPLAY",      NULL, "JZO54K" },
    { "android/os/Build", "FINGERPRINT",  NULL, "Sony/psvita/psvita:4.1.2/JZO54K/1:user/release-keys" },
    { "android/os/Build", "TYPE",         NULL, "user" },
    { "android/os/Build", "TAGS",         NULL, "release-keys" },
    { "android/os/Build", "SERIAL",       NULL, "0123456789" },
    { "android/os/Build", "HOST",         NULL, "vita" },
    { "android/os/Build", "USER",         NULL, "vita" },
    { "android/os/Build", "BOOTLOADER",   NULL, "unknown" },
    { "android/os/Build", "RADIO",        NULL, "unknown" },
    { "android/util/DisplayMetrics", "widthPixels",   f_dmW, NULL },
    { "android/util/DisplayMetrics", "heightPixels",  f_dmH, NULL },
    { "android/util/DisplayMetrics", "densityDpi",    f_dmDpi, NULL },
    { "android/util/DisplayMetrics", "density",       f_dmDensity, NULL },
    { "android/util/DisplayMetrics", "xdpi",          f_dmXdpi, NULL },
    { "android/util/DisplayMetrics", "ydpi",          f_dmYdpi, NULL },
    { "android/util/DisplayMetrics", "scaledDensity", f_dmScaled, NULL },
    { "android/content/pm/ApplicationInfo", "sourceDir",        f_appSourceDir, NULL },
    { "android/content/pm/ApplicationInfo", "publicSourceDir",  f_appSourceDir, NULL },
    { "android/content/pm/ApplicationInfo", "dataDir",          f_appDataDir, NULL },
    { "android/content/pm/ApplicationInfo", "nativeLibraryDir", f_appLibDir, NULL },
    { "android/content/pm/ApplicationInfo", "metaData",         NULL, NULL },
    { "android/content/Context", "WINDOW_SERVICE",    NULL, "window" },
    { "android/content/Context", "POWER_SERVICE",     NULL, "power" },
    { "android/content/Context", "VIBRATOR_SERVICE",  NULL, "vibrator" },
    { "android/content/Context", "TELEPHONY_SERVICE", NULL, "phone" },
    { "android/content/Context", "DISPLAY_SERVICE",   NULL, "display" },
    { "android/content/Context", "AUDIO_SERVICE",     NULL, "audio" },
    { "android/content/Context", "SENSOR_SERVICE",    NULL, "sensor" },
    { "android/content/Context", "CONNECTIVITY_SERVICE", NULL, "connectivity" },
    { "android/provider/Settings$Secure", "ANDROID_ID", NULL, "android_id" },
    { "android/content/Intent", "ACTION_VIEW", NULL, "android.intent.action.VIEW" },
    { "android/os/PowerManager", "FULL_WAKE_LOCK", f_fullWakeLock, NULL },
    { "android/content/pm/PackageManager", "PERMISSION_GRANTED", f_zero, NULL },
    { NULL, "currentActivity", f_activity, NULL },
    { NULL, "mUnityPlayer",    f_player, NULL },
};

#define FSLOT_MAGIC 0x45464944u /* "EFID" */
typedef struct fslot {
    uint32_t magic;
    char cls[124];
    char name[64];
    char sig[128];
    const fimpl *impl;
    volatile int seen;
    struct fslot *next;
} fslot;

static fslot *s_fslots;

static jfieldID get_field(jclass clazz, const char *name, const char *sig, int is_static)
{
    const char *cls = cls_name(clazz);
    fslot *f;
    size_t i;

    if (!name) name = "?";
    if (!sig) sig = "I";
    pthread_mutex_lock(&s_slot_lock);
    for (f = s_fslots; f; f = f->next)
        if (!strcmp(f->cls, cls) && !strcmp(f->name, name) && !strcmp(f->sig, sig)) break;
    if (!f) {
        f = calloc(1, sizeof(*f));
        f->magic = FSLOT_MAGIC;
        snprintf(f->cls, sizeof(f->cls), "%s", cls);
        snprintf(f->name, sizeof(f->name), "%s", name);
        snprintf(f->sig, sizeof(f->sig), "%s", sig);
        for (i = 0; i < sizeof(k_fields) / sizeof(k_fields[0]) && !f->impl; i++)
            if (k_fields[i].cls && !strcmp(k_fields[i].cls, cls) && !strcmp(k_fields[i].name, name))
                f->impl = &k_fields[i];
        for (i = 0; i < sizeof(k_fields) / sizeof(k_fields[0]) && !f->impl; i++)
            if (!k_fields[i].cls && !strcmp(k_fields[i].name, name))
                f->impl = &k_fields[i];
        f->next = s_fslots;
        s_fslots = f;
        LOGI("[JNI] %s %s.%s %s%s", is_static ? "GetStaticFieldID" : "GetFieldID",
             f->cls, f->name, f->sig, f->impl ? "" : "  (missing)");
    }
    pthread_mutex_unlock(&s_slot_lock);
    return (jfieldID)f;
}

static jvalue read_field(jobject thiz, jfieldID id)
{
    fslot *f = (fslot *)id;
    jvalue r;
    r.j = 0;
    if (!f || f->magic != FSLOT_MAGIC) {
        LOGE("[JNI] read through a bad jfieldID %p", (void *)id);
        return r;
    }
    if (!f->seen) {
        f->seen = 1;
        if (!f->impl) LOGI("[JNI] first read of missing field %s.%s %s", f->cls, f->name, f->sig);
    }
    if (f->impl && f->impl->fn) return f->impl->fn(thiz);
    if (f->impl && f->impl->str) return S_(f->impl->str);
    if (!f->impl && f->sig[0] == 'L' && strcmp(f->sig, "Ljava/lang/String;"))
        r.l = (jobject)new_obj(f->sig);
    return r;
}

#define DEF_FIELD(Type, ctype, fld)                                                         \
    static SOFTFP ctype Get##Type##Field_(JNIEnv *e, jobject o, jfieldID f)                 \
    { (void)e; return (ctype)read_field(o, f).fld; }                                        \
    static SOFTFP ctype GetStatic##Type##Field_(JNIEnv *e, jclass c, jfieldID f)            \
    { (void)e; return (ctype)read_field((jobject)c, f).fld; }
DEF_FIELD(Object, jobject, l)
DEF_FIELD(Boolean, jboolean, z)
DEF_FIELD(Byte, jbyte, b)
DEF_FIELD(Char, jchar, c)
DEF_FIELD(Short, jshort, s)
DEF_FIELD(Int, jint, i)
DEF_FIELD(Long, jlong, j)
DEF_FIELD(Float, jfloat, f)
DEF_FIELD(Double, jdouble, d)

static void log_set_field(jfieldID id)
{
    fslot *f = (fslot *)id;
    if (f && f->magic == FSLOT_MAGIC && !f->seen) {
        f->seen = 1;
        LOGI("[JNI] write to %s.%s ignored", f->cls, f->name);
    }
}
#define DEF_SETFIELD(Type, ctype)                                                           \
    static SOFTFP void Set##Type##Field_(JNIEnv *e, jobject o, jfieldID f, ctype v)         \
    { (void)e; (void)o; (void)v; log_set_field(f); }                                        \
    static SOFTFP void SetStatic##Type##Field_(JNIEnv *e, jclass c, jfieldID f, ctype v)    \
    { (void)e; (void)c; (void)v; log_set_field(f); }
DEF_SETFIELD(Object, jobject)
DEF_SETFIELD(Boolean, jboolean)
DEF_SETFIELD(Byte, jbyte)
DEF_SETFIELD(Char, jchar)
DEF_SETFIELD(Short, jshort)
DEF_SETFIELD(Int, jint)
DEF_SETFIELD(Long, jlong)
DEF_SETFIELD(Float, jfloat)
DEF_SETFIELD(Double, jdouble)

static jfieldID GetFieldID_(JNIEnv *e, jclass c, const char *n, const char *s)
{ (void)e; return get_field(c, n, s, 0); }
static jfieldID GetStaticFieldID_(JNIEnv *e, jclass c, const char *n, const char *s)
{ (void)e; return get_field(c, n, s, 1); }

/* ------------------------------------------------------------------ */
/* Classes, refs, exceptions, natives */

static jclass FindClass_(JNIEnv *e, const char *name) { (void)e; return (jclass)intern(name); }
static jclass GetObjectClass_(JNIEnv *e, jobject o) { (void)e; return (jclass)intern(class_of(o)); }
static jclass GetSuperclass_(JNIEnv *e, jclass c)
{
    (void)e;
    return strcmp(cls_name(c), "java/lang/Object") ? (jclass)intern("java/lang/Object") : NULL;
}
static jboolean IsInstanceOf_(JNIEnv *e, jobject o, jclass c)
{
    const char *want = cls_name(c);
    (void)e;
    if (!o) return JNI_TRUE;    /* null is an instance of everything, per JNI */
    return (!strcmp(want, "java/lang/Object") || !strcmp(want, class_of(o))) ? JNI_TRUE : JNI_FALSE;
}
static jboolean IsAssignableFrom_(JNIEnv *e, jclass a, jclass b)
{
    (void)e;
    return (!strcmp(cls_name(b), "java/lang/Object") || !strcmp(cls_name(a), cls_name(b))) ? JNI_TRUE : JNI_FALSE;
}

/* Nothing we hand out may be free()d: FalsoJNI's DeleteGlobalRef would. */
static void DeleteRef_(JNIEnv *e, jobject o) { (void)e; (void)o; }
static jobject NewRef_(JNIEnv *e, jobject o) { (void)e; return o; }
static jobjectRefType GetObjectRefType_(JNIEnv *e, jobject o) { (void)e; return o ? JNIGlobalRefType : JNIInvalidRefType; }

static jint ThrowNew_(JNIEnv *e, jclass c, const char *msg)
{
    (void)e;
    LOGE("[JNI] ThrowNew %s: %s", cls_name(c), msg ? msg : "");
    return 0;
}
static jint Throw_(JNIEnv *e, jthrowable t) { (void)e; LOGE("[JNI] Throw %s", class_of(t)); return 0; }
static void FatalError_(JNIEnv *e, const char *msg) { (void)e; LOGE("[JNI] FatalError: %s", msg ? msg : ""); }

typedef struct {
    char cls[124];
    char name[64];
    char sig[192];
    void *fn;
} native;
#define MAX_NATIVES 256
static native s_natives[MAX_NATIVES];
static int s_n_natives;

static jint RegisterNatives_(JNIEnv *e, jclass c, const JNINativeMethod *m, jint n)
{
    const char *cls = cls_name(c);
    (void)e;
    LOGI("[JNI] RegisterNatives %s: %d methods", cls, (int)n);
    for (int i = 0; i < n && s_n_natives < MAX_NATIVES; i++) {
        native *d = &s_natives[s_n_natives++];
        snprintf(d->cls, sizeof(d->cls), "%s", cls);
        snprintf(d->name, sizeof(d->name), "%s", m[i].name ? m[i].name : "");
        snprintf(d->sig, sizeof(d->sig), "%s", m[i].signature ? m[i].signature : "");
        d->fn = m[i].fnPtr;
        LOGV("[JNI]   %s%s -> %p", d->name, d->sig, d->fn);
    }
    return 0;
}
static jint UnregisterNatives_(JNIEnv *e, jclass c) { (void)e; (void)c; return 0; }

/* Direct ByteBuffers (FMOD's fmodProcess(ByteBuffer)): a fake
 * java/nio/ByteBuffer whose ptr is the memory and i[0] the capacity. */
jobject ecd_jni_direct_buffer(void *mem, int capacity)
{
    fobj *o = new_obj("java/nio/ByteBuffer");
    o->ptr = mem;
    o->i[0] = capacity;
    return (jobject)o;
}
static void *GetDirectBufferAddress_(JNIEnv *e, jobject b)
{
    fobj *o = as_obj(b); (void)e;
    return o ? o->ptr : NULL;
}
static jlong GetDirectBufferCapacity_(JNIEnv *e, jobject b)
{
    fobj *o = as_obj(b); (void)e;
    return o && o->ptr ? o->i[0] : -1;
}

static jmethodID FromReflectedMethod_(JNIEnv *e, jobject m)
{
    fobj *o = as_obj(m); (void)e;
    if (!o || !o->ptr) LOGW("[JNI] FromReflectedMethod on %s", class_of(m));
    return o ? (jmethodID)o->ptr : NULL;
}
static jfieldID FromReflectedField_(JNIEnv *e, jobject f)
{
    fobj *o = as_obj(f); (void)e;
    if (!o || !o->ptr) LOGW("[JNI] FromReflectedField on %s", class_of(f));
    return o ? (jfieldID)o->ptr : NULL;
}

void *ecd_jni_native(const char *cls, const char *name)
{
    for (int i = 0; i < s_n_natives; i++)
        if ((!cls || !strcmp(s_natives[i].cls, cls)) && !strcmp(s_natives[i].name, name))
            return s_natives[i].fn;
    return NULL;
}

/* ------------------------------------------------------------------ */

void ecd_jni_init(void)
{
    struct JNINativeInterface *t;

    jni_init();
    t = (struct JNINativeInterface *)jni;

#define SET(fn) t->fn = (void *)fn##_
#define SET_CALLS(Type)                                                     \
    SET(Call##Type##Method); SET(Call##Type##MethodV); SET(Call##Type##MethodA); \
    SET(CallStatic##Type##Method); SET(CallStatic##Type##MethodV); SET(CallStatic##Type##MethodA); \
    SET(CallNonvirtual##Type##Method); SET(CallNonvirtual##Type##MethodV); SET(CallNonvirtual##Type##MethodA)
    SET_CALLS(Object); SET_CALLS(Boolean); SET_CALLS(Byte); SET_CALLS(Char); SET_CALLS(Short);
    SET_CALLS(Int); SET_CALLS(Long); SET_CALLS(Float); SET_CALLS(Double); SET_CALLS(Void);
#define SET_FIELDS(Type) SET(Get##Type##Field); SET(GetStatic##Type##Field); \
                         SET(Set##Type##Field); SET(SetStatic##Type##Field)
    SET_FIELDS(Object); SET_FIELDS(Boolean); SET_FIELDS(Byte); SET_FIELDS(Char); SET_FIELDS(Short);
    SET_FIELDS(Int); SET_FIELDS(Long); SET_FIELDS(Float); SET_FIELDS(Double);
    SET(NewObject); SET(NewObjectV); SET(NewObjectA); SET(AllocObject);
    SET(GetMethodID); SET(GetStaticMethodID); SET(GetFieldID); SET(GetStaticFieldID);
    SET(FindClass); SET(GetObjectClass); SET(GetSuperclass); SET(IsInstanceOf); SET(IsAssignableFrom);
    SET(ThrowNew); SET(Throw); SET(FatalError);
    SET(RegisterNatives); SET(UnregisterNatives); SET(GetObjectRefType);
    SET(FromReflectedMethod); SET(FromReflectedField);
    SET(GetDirectBufferAddress); SET(GetDirectBufferCapacity);
    t->DeleteGlobalRef = DeleteRef_;
    t->DeleteLocalRef = DeleteRef_;
    t->DeleteWeakGlobalRef = DeleteRef_;
    t->NewGlobalRef = NewRef_;
    t->NewLocalRef = NewRef_;
    t->NewWeakGlobalRef = NewRef_;
#undef SET

    s_player = new_obj("com/unity3d/player/UnityPlayer");
    s_activity = new_obj("com/unity3d/player/UnityPlayerNativeActivity");
    s_display = new_obj("android/view/Display");
    s_locale = new_obj("java/util/Locale");
    LOGI("[JNI] fake Java ready (%d method and %d field implementations)",
         (int)(sizeof(k_methods) / sizeof(k_methods[0])), (int)(sizeof(k_fields) / sizeof(k_fields[0])));
}
