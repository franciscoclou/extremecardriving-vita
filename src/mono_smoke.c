/* Milestone 2: bring Mono up on its own, before Unity does.
 *
 * Initialises the JIT, loads mscorlib and Assembly-CSharp, JIT-compiles
 * and runs one managed method (String.Concat: code generation, the RWX
 * arena, the icache flush hook, managed allocation), looks up one of the
 * game's classes, and forces a full collection (Boehm's stop-the-world
 * through mono_gc_vita.c). Each step logs, so the last line before a
 * fault names the step.
 *
 * Unity calls mono_jit_init_version itself in unityAndroidInit, and Mono
 * cannot be initialised twice, so this only runs in builds made with
 * -DECD_MONO_SMOKE=ON (the default while milestone 3 is not written).
 */

#include "mono_smoke.h"

#include "loader/so_util.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <psp2/kernel/processmgr.h>
#include <stdint.h>

/* An Android-style path: Mono splits its search path at ':', so
 * "ux0:data/..." would become "ux0" and "data/...". bionic_io maps a
 * leading "/" to ux0:data/ecds/. */
#define MANAGED_DIR "/assets/bin/Data/Managed"

/* The embedding API, as libmono exports it. Every argument and result is
 * an integer or a pointer, so softfp and hardfp agree and these can be
 * called directly. */
typedef void *(*fn_jit_init_version)(const char *, const char *);
typedef void (*fn_set_dirs)(const char *, const char *);
typedef void (*fn_set_assemblies_path)(const char *);
typedef void *(*fn_domain_assembly_open)(void *, const char *);
typedef void *(*fn_assembly_get_image)(void *);
typedef void *(*fn_get_corlib)(void);
typedef void *(*fn_class_from_name)(void *, const char *, const char *);
typedef void *(*fn_class_get_method_from_name)(void *, const char *, int);
typedef void *(*fn_string_new)(void *, const char *);
typedef void *(*fn_runtime_invoke)(void *, void *, void **, void **);
typedef char *(*fn_string_to_utf8)(void *);
typedef void (*fn_free)(void *);
typedef void (*fn_gc_collect)(int);
typedef int (*fn_gc_max_generation)(void);
typedef void *(*fn_object_get_class)(void *);
typedef const char *(*fn_class_get_name)(void *);

#define SYM(name) ((fn_##name)sym(mono, "mono_" #name))

static void *sym(const so_module *mono, const char *name)
{
    void *p = (void *)so_symbol(mono, name);
    if (!p)
        LOGE("mono smoke: %s is not exported", name);
    return p;
}

static uint64_t now_ms(void)
{
    return sceKernelGetProcessTimeWide() / 1000;
}

int ecd_mono_smoke(const so_module *mono)
{
    fn_set_dirs set_dirs = SYM(set_dirs);
    fn_set_assemblies_path set_assemblies_path = SYM(set_assemblies_path);
    fn_jit_init_version jit_init_version = SYM(jit_init_version);
    fn_domain_assembly_open domain_assembly_open = SYM(domain_assembly_open);
    fn_assembly_get_image assembly_get_image = SYM(assembly_get_image);
    fn_get_corlib get_corlib = SYM(get_corlib);
    fn_class_from_name class_from_name = SYM(class_from_name);
    fn_class_get_method_from_name class_get_method_from_name = SYM(class_get_method_from_name);
    fn_string_new string_new = SYM(string_new);
    fn_runtime_invoke runtime_invoke = SYM(runtime_invoke);
    fn_string_to_utf8 string_to_utf8 = SYM(string_to_utf8);
    fn_free mfree = SYM(free);
    fn_gc_collect gc_collect = SYM(gc_collect);
    fn_gc_max_generation gc_max_generation = SYM(gc_max_generation);
    fn_object_get_class object_get_class = SYM(object_get_class);
    fn_class_get_name class_get_name = SYM(class_get_name);
    void *domain, *assembly, *image, *klass, *method, *exc = NULL, *ret;
    void *args[2];
    uint64_t t0 = now_ms();
    char *s;

    if (!set_dirs || !set_assemblies_path || !jit_init_version || !domain_assembly_open ||
        !assembly_get_image || !get_corlib || !class_from_name || !class_get_method_from_name ||
        !string_new || !runtime_invoke || !string_to_utf8 || !mfree || !gc_collect ||
        !gc_max_generation || !object_get_class || !class_get_name)
        return -1;

    LOGI("mono smoke: set_dirs/assemblies_path %s", MANAGED_DIR);
    set_dirs(MANAGED_DIR, MANAGED_DIR);
    set_assemblies_path(MANAGED_DIR);

    LOGI("mono smoke: mono_jit_init_version");
    ecd_log_flush();
    domain = jit_init_version("ecds", "v2.0.50727");
    LOGI("mono smoke: domain %p (%llu ms)", domain, (unsigned long long)(now_ms() - t0));
    if (!domain)
        return -1;

    /* JIT: String.Concat(string, string). */
    klass = class_from_name(get_corlib(), "System", "String");
    method = klass ? class_get_method_from_name(klass, "Concat", 2) : NULL;
    LOGI("mono smoke: System.String %p, Concat/2 %p", klass, method);
    if (!method)
        return -1;
    args[0] = string_new(domain, "Extreme Car ");
    args[1] = string_new(domain, "Driving on Mono");
    ecd_log_flush();
    ret = runtime_invoke(method, NULL, args, &exc);
    if (exc) {
        LOGE("mono smoke: String.Concat threw %s",
             class_get_name(object_get_class(exc)));
        return -1;
    }
    s = ret ? string_to_utf8(ret) : NULL;
    LOGI("mono smoke: String.Concat -> \"%s\" (%llu ms)", s ? s : "(null)",
         (unsigned long long)(now_ms() - t0));
    if (s)
        mfree(s);

    /* The game's own assembly. */
    assembly = domain_assembly_open(domain, MANAGED_DIR "/Assembly-CSharp.dll");
    image = assembly ? assembly_get_image(assembly) : NULL;
    klass = image ? class_from_name(image, "", "CarController") : NULL;
    LOGI("mono smoke: Assembly-CSharp %p, image %p, CarController %p (%llu ms)",
         assembly, image, klass, (unsigned long long)(now_ms() - t0));
    if (!klass)
        return -1;

    /* A full collection: exercises the cooperative stop-the-world. */
    LOGI("mono smoke: mono_gc_collect(%d)", gc_max_generation());
    ecd_log_flush();
    gc_collect(gc_max_generation());
    LOGI("mono smoke: all steps passed (%llu ms)", (unsigned long long)(now_ms() - t0));
    return 0;
}
