/* Extreme Car Driving Simulator -- PS Vita loader.
 *
 * Loads the game's own Android ARMv7 libraries (libmono.so, libmain.so,
 * libunity.so: Unity 4.7.2f1 + Mono, from the 4.17.6 APK) into kubridge
 * RWX memory with so_util, and points their imports at our
 * reimplementations (src/android/). The game's C# (Assembly-CSharp.dll)
 * runs on that libmono, unmodified.
 *
 * With the bionic libc/pthread/libm layer in src/android/ (from the
 * Bladeslinger port): load, relocate and resolve the three libraries,
 * patch libmono, and run their constructors (milestone 1). Then, in
 * ECD_MONO_SMOKE builds, self-test Mono (milestone 2, src/mono_smoke.c);
 * otherwise start Unity through its JNI entry points with the fake Java
 * of src/jni/ (milestone 3). Rendering is not started yet (docs/PLAN.md).
 */

#include "android/bionic_io.h"
#include "android/bionic_sys.h"
#include "android/dynlib.h"
#include "android/input.h"
#include "game/pad.h"
#include "android/mono_tune.h"
#include "game/monoprof.h"
#include "game/ilpatch.h"
#include "game/prof.h"
#include "game/impcount.h"
#include "game/sitprof.h"
#include "android/emutls.h"
#include "platform/audio.h"
#include "android/mono_gc_vita.h"
#include "android/bionic_pthread.h"
#include "jni/prefs.h"
#include "jni/unity_jni.h"
#include "loader/so_util.h"
#include "mono_smoke.h"
#include "patches.h"
#include "game/jitwarm.h"
#include "game/mod.h"
#include "jni/store.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <kubridge.h>
#include <psp2/kernel/modulemgr.h>
#include <pthread.h>
#include <psp2/apputil.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* newlib heap backs the game's malloc. Unity 4 on a 1 GB phone expects
 * plenty; start generous and tune once the game boots. ATTRIBUTE2=12 in
 * param.sfo (CMakeLists.txt) unlocks the extended budget this needs. */
#define ECD_HEAP_MB 192
int _newlib_heap_size_user = ECD_HEAP_MB * 1024 * 1024;
/* Unity's and Mono's init paths recurse deeply. */
unsigned int sceUserMainThreadStackSize = 4 * 1024 * 1024;

int _vshKernelSearchModuleByName(const char *name, int *unk);

/* Load order matters: so_resolve looks up a module's DT_NEEDED libraries
 * among those already loaded. libunity needs libmono and libmain. */
static const char *const k_libs[] = { "libmono.so", "libmain.so", "libunity.so" };
#define N_LIBS (int)(sizeof(k_libs) / sizeof(k_libs[0]))
static so_module s_mods[N_LIBS];
static void *libmono_sym(const char *name) { return (void *)so_symbol(&s_mods[0], name); }

static void fatal(const char *fmt, ...)
{
    char msg[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    LOGE("FATAL: %s", msg);
    ecd_log_flush();
    ecd_vita_show_error(msg);
    sceKernelExitProcess(0);
}

static void log_free_memory(const char *when)
{
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    sceKernelGetFreeMemorySize(&info);
    LOGI("free memory %s: user %d KB, cdram %d KB, phycont %d KB", when,
         info.size_user / 1024, info.size_cdram / 1024, info.size_phycont / 1024);
}

/* What UnityPlayerNativeActivity.onCreate does on Android, in order
 * (docs/RE_NOTES.md, "Java start-up order"): the libraries' JNI_OnLoad
 * register their natives, then the UnityPlayer constructor calls
 * initJni(activity), nativeFile(<APK path>), nativeInitWWW(WWW.class) and
 * nativeSetDefaultDisplay(0). Unity reads its data only through its
 * APK/OBB zip layer (libunity FUN_003cee7c): with a directory (nativeFile
 * chdir()s into one) the first level's splash.png came back NULL and
 * frame 1 crashed. So nativeFile gets game.obb, the APK's assets/ as an
 * uncompressed zip made by make_game_data.py; bionic_io serves .obb opens
 * as virtual fds over one backing file. */
typedef jint (*jni_onload_fn)(JavaVM *, void *);
typedef void (*n_obj_fn)(JNIEnv *, jobject, jobject);
typedef void (*n_int_fn)(JNIEnv *, jobject, jint);

static int start_unity(void)
{
    JNIEnv *env;
    jobject player;
    n_obj_fn init_jni, native_file, init_www;
    n_int_fn set_display;
    int i;

    ecd_jni_init();
    env = ecd_jni_env();
    player = ecd_jni_player();

    for (i = 1; i < N_LIBS; i++) {          /* libmain, libunity */
        jni_onload_fn onload = (jni_onload_fn)so_symbol(&s_mods[i], "JNI_OnLoad");
        if (!onload) continue;
        LOGI("%s: JNI_OnLoad", k_libs[i]);
        jint v = onload(ecd_jni_vm(), NULL);
        LOGI("%s: JNI_OnLoad -> 0x%x", k_libs[i], (unsigned)v);
        if (v < 0) return -1;
    }

    init_jni    = (n_obj_fn)ecd_jni_native(NULL, "initJni");
    native_file = (n_obj_fn)ecd_jni_native(NULL, "nativeFile");
    init_www    = (n_obj_fn)ecd_jni_native(NULL, "nativeInitWWW");
    set_display = (n_int_fn)ecd_jni_native(NULL, "nativeSetDefaultDisplay");
    if (!init_jni || !native_file || !init_www || !set_display) {
        LOGE("libunity did not register the UnityPlayer natives");
        return -1;
    }

    LOGI("UnityPlayer.initJni(activity)");
    init_jni(env, player, ecd_jni_activity());
    LOGI("UnityPlayer.nativeFile(\"/game.obb\")");
    native_file(env, player, ecd_jni_new_string("/game.obb"));
    LOGI("UnityPlayer.nativeInitWWW(WWW.class)");
    init_www(env, player, (jobject)ecd_jni_find_class("com/unity3d/player/WWW"));
    LOGI("UnityPlayer.nativeSetDefaultDisplay(0)");
    set_display(env, player, 0);
    LOGI("Unity JNI start-up done");
    ecd_io_stats("JNI start-up (nativeInit)");
    return 0;
}

/* The "UnityMain" thread's life on Android (UnityPlayer$b.run and the
 * SurfaceHolder callbacks): surfaceCreated -> nativeRecreateGfxState,
 * surfaceChanged -> nativeResize, onResume -> nativeResume, focus ->
 * nativeFocusChanged(true), then nativeRender once per frame. Unity's
 * EGL calls happen inside these (gles.c); the first nativeRender runs the
 * player init (Mono, assets/bin/Data, first scene). Run on the main
 * thread, which has the 4 MB stack and is registered with the GC. */
typedef jboolean (*n_bool_fn)(JNIEnv *, jobject);
typedef void (*n_void_fn)(JNIEnv *, jobject);
typedef void (*n_resize_fn)(JNIEnv *, jobject, jint, jint, jint, jint);
typedef void (*n_focus_fn)(JNIEnv *, jobject, jboolean);

static void run_unity(void)
{
    JNIEnv *env = ecd_jni_env();
    jobject player = ecd_jni_player();
    n_obj_fn recreate = (n_obj_fn)ecd_jni_native(NULL, "nativeRecreateGfxState");
    n_resize_fn resize = (n_resize_fn)ecd_jni_native(NULL, "nativeResize");
    n_void_fn resume = (n_void_fn)ecd_jni_native(NULL, "nativeResume");
    n_focus_fn focus = (n_focus_fn)ecd_jni_native(NULL, "nativeFocusChanged");
    n_bool_fn render = (n_bool_fn)ecd_jni_native(NULL, "nativeRender");
    unsigned frame = 0;

    if (!recreate || !resize || !resume || !focus || !render)
        fatal("libunity did not register its render natives");

    ecd_input_init();
    LOGI("UnityPlayer.nativeRecreateGfxState(surface)");
    recreate(env, player, ecd_jni_new_object("android/view/Surface"));
    LOGI("UnityPlayer.nativeResize(960, 544, 960, 544)");
    resize(env, player, 960, 544, 960, 544);
    LOGI("UnityPlayer.nativeResume()");
    resume(env, player);
    ecd_audio_start();
    LOGI("UnityPlayer.nativeFocusChanged(true)");
    focus(env, player, JNI_TRUE);
    log_free_memory("before the first nativeRender");

    for (;;) {
        uint64_t t0 = sceKernelGetProcessTimeWide();
        jboolean r;
        ecd_input_poll();
        if (ecd_jni_take_resize()) {
            LOGI("surfaceChanged: nativeResize(960, 544, 960, 544) before frame %u", frame);
            resize(env, player, 960, 544, 960, 544);
        }
        if (frame < 5) LOGI("nativeRender #%u", frame);
        ecd_store_pump();                 /* shop replies, as Java would send them */
        r = render(env, player);
        if (!r && frame > 10) {           /* Application.Quit: Java calls finish() */
            LOGI("nativeRender #%u -> 0: the game quits", frame);
            ecd_prefs_flush();
            sceKernelExitProcess(0);
        }
        ecd_jitwarm_frame(frame);
        mono_gc_vita_frame();
#ifndef ECD_RELEASE
        ecd_monoprof_frame();
        ecd_prof_frame();
        if (frame % 300 == 0) mono_gc_vita_log_state();
        ecd_sitprof_main_frame(frame);
        if (frame < 3) {
            char what[24];
            snprintf(what, sizeof(what), "frame %u", frame);
            mono_gc_vita_cpu_report(what);
            LOGI("level-load wait loop: %u polls so far", (unsigned)ecd_unity_integrate_polls());
        }
#endif
        if (frame < 5 || (frame < 600 && frame % 60 == 0)) {
            char what[32];
            LOGI("nativeRender #%u -> %d in %u ms", frame, r,
                 (unsigned)((sceKernelGetProcessTimeWide() - t0) / 1000));
            snprintf(what, sizeof(what), "up to frame %u", frame);
            ecd_io_stats(what);
        }
        {
            static int il_done;
            if (!il_done && (il_done = ecd_ilpatch_apply())) ecd_mod_load();
        }
        if (frame == 2) ecd_obb_rcache_save();   /* start-up's scattered OBB reads are over */
        if (frame == 0) {
            log_free_memory("after the first nativeRender");
            ecd_unity_disable_dynamic_batching(&s_mods[2]);   /* BuildSettings exist now */
        }
        frame++;
    }
}

static int file_exists(const char *path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

/* kubridge exception handlers: log the faulting PC as library + offset
 * (the offset is the address in Ghidra/REA, since the .so files link at
 * 0), then chain to the system handler, which writes the psp2core dump. */
static KuKernelExceptionHandler s_prev_handler[3];

/* The eboot is relocatable and does not always load at its link address
 * (0x81000000): on 2026-12-21 it sat 0x24000 higher, which made a pc in
 * newlib's strlen look like .rodata. Eboot addresses are logged as
 * "eboot+off"; give 0x81000000+off to addr2line against build/ecds. */
static uint32_t s_eboot_base, s_eboot_size;

static void find_eboot_base(void)
{
    SceKernelModuleInfo info;
    SceUID uid = sceKernelGetModuleIdByAddr((void *)&find_eboot_base);

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (uid >= 0 && sceKernelGetModuleInfo(uid, &info) >= 0) {
        s_eboot_base = (uint32_t)info.segments[0].vaddr;
        s_eboot_size = (uint32_t)info.segments[0].memsz;
        LOGI("eboot text at %#08x (+%#x from link address), %u KB",
             (unsigned)s_eboot_base, (unsigned)(s_eboot_base - 0x81000000u),
             (unsigned)(s_eboot_size >> 10));
    }
}

static int in_eboot(uint32_t addr)
{
    return s_eboot_base && addr >= s_eboot_base && addr - s_eboot_base < s_eboot_size;
}

/* JIT-compiled C#: ask Mono which method holds addr. */
static const char *managed_name(uint32_t addr, uint32_t *off)
{
    typedef void *(*domain_fn)(void);
    typedef void *(*find_fn)(void *, void *);
    typedef void *(*get_fn)(void *);
    typedef char *(*name_fn)(void *, int);
    static domain_fn get_domain, root_domain;
    static find_fn find;
    static get_fn get_method, get_start;
    static name_fn full_name;
    void *ji = NULL, *d;

    if (!find) {
        get_domain  = (domain_fn)so_symbol(&s_mods[0], "mono_domain_get");
        root_domain = (domain_fn)so_symbol(&s_mods[0], "mono_get_root_domain");
        find        = (find_fn)so_symbol(&s_mods[0], "mono_jit_info_table_find");
        get_method  = (get_fn)so_symbol(&s_mods[0], "mono_jit_info_get_method");
        get_start   = (get_fn)so_symbol(&s_mods[0], "mono_jit_info_get_code_start");
        full_name   = (name_fn)so_symbol(&s_mods[0], "mono_method_full_name");
        if (!get_domain || !root_domain || !find || !get_method || !get_start || !full_name) {
            find = NULL;
            return NULL;
        }
    }
    if ((d = get_domain()) != NULL) ji = find(d, (void *)addr);
    if (!ji && (d = root_domain()) != NULL) ji = find(d, (void *)addr);
    if (!ji) return NULL;
    *off = addr - (uint32_t)(uintptr_t)get_start(ji);
    return full_name(get_method(ji), 1);
}

static void log_addr(const char *what, uint32_t addr)
{
    so_module *m = so_find_module_by_addr(addr);
    if (!m && !in_eboot(addr)) {
        uint32_t off = 0;
        const char *name = managed_name(addr, &off);
        if (name) LOGE("  %s %#08x = [C#] %s +%#x", what, (unsigned)addr, name, (unsigned)off);
        return;
    }
    if (m)
        LOGE("  %s %#08x = %s+%#x", what, (unsigned)addr, m->soname,
             (unsigned)(addr - m->load_addr));
    else if (in_eboot(addr))
        LOGE("  %s %#08x = eboot+%#x (addr2line 0x%08x)", what, (unsigned)addr,
             (unsigned)(addr - s_eboot_base), (unsigned)(addr - s_eboot_base + 0x81000000u));
}

/* A data abort inside JIT-compiled C# goes to the SIGSEGV handler Mono
 * (or Unity, chaining to Mono) installed through sigaction, with a Linux
 * ARM siginfo/ucontext built from kubridge's context: that is how Mono
 * turns a null dereference into NullReferenceException (Unity then logs
 * it and the game carries on). Mono rewrites the context to resume in
 * its throw path; the registers are copied back and we return, so
 * kubridge resumes there. Returns 1 if the context was redirected. */
typedef void (*sa_sigaction_fn)(int, void *, void *);

static int deliver_sigsegv(KuKernelExceptionContext *ctx)
{
    static __thread int depth;
    uint32_t flags = 0, off;
    uintptr_t h = bionic_signal_handler(11, &flags);
    uint32_t si[32], uc[256];
    const char *name;

    if (!h || h == 1 || depth) return 0;          /* none, SIG_IGN, or nested */
    if (!(name = managed_name(ctx->pc, &off))) return 0;
    LOGW("NullReference? data abort at %#x [C#] %s +%#x (far %#x): to Mono",
         (unsigned)ctx->pc, name, (unsigned)off, (unsigned)ctx->FAR);

    memset(si, 0, sizeof(si));
    memset(uc, 0, sizeof(uc));
    si[0] = 11;                     /* si_signo SIGSEGV */
    si[2] = 1;                      /* si_code SEGV_MAPERR */
    si[3] = ctx->FAR;               /* si_addr */
    /* ucontext: flags, link, stack_t (3 words), then sigcontext at +20:
     * trap_no, error_code, oldmask, r0..r10, fp, ip, sp, lr, pc, cpsr,
     * fault_address */
    uint32_t *mc = &uc[5];
    mc[0] = 14;
    mc[3] = ctx->r0;  mc[4] = ctx->r1;  mc[5] = ctx->r2;   mc[6] = ctx->r3;
    mc[7] = ctx->r4;  mc[8] = ctx->r5;  mc[9] = ctx->r6;   mc[10] = ctx->r7;
    mc[11] = ctx->r8; mc[12] = ctx->r9; mc[13] = ctx->r10; mc[14] = ctx->r11;
    mc[15] = ctx->r12; mc[16] = ctx->sp; mc[17] = ctx->lr; mc[18] = ctx->pc;
    mc[19] = ctx->SPSR; mc[20] = ctx->FAR;

    depth++;
    if (flags & 4)                  /* SA_SIGINFO */
        ((sa_sigaction_fn)h)(11, si, uc);
    else
        ((void (*)(int))h)(11);
    depth--;

    if (mc[18] == ctx->pc && mc[16] == ctx->sp) {
        LOGE("  the SIGSEGV handler returned without redirecting the context");
        return 0;
    }
    ctx->r0 = mc[3];  ctx->r1 = mc[4];  ctx->r2 = mc[5];   ctx->r3 = mc[6];
    ctx->r4 = mc[7];  ctx->r5 = mc[8];  ctx->r6 = mc[9];   ctx->r7 = mc[10];
    ctx->r8 = mc[11]; ctx->r9 = mc[12]; ctx->r10 = mc[13]; ctx->r11 = mc[14];
    ctx->r12 = mc[15]; ctx->sp = mc[16]; ctx->lr = mc[17]; ctx->pc = mc[18];
    ctx->SPSR = mc[19];
    LOGW("  resuming at %#x (sp %#x)", (unsigned)ctx->pc, (unsigned)ctx->sp);
    return 1;
}

static void exception_handler(KuKernelExceptionContext *ctx)
{
    uint32_t type = ctx->exceptionType;
    if (type == KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT && deliver_sigsegv(ctx))
        return;
    LOGE("EXCEPTION type=%u pc=%#08x lr=%#08x sp=%#08x far=%#08x",
         (unsigned)type, (unsigned)ctx->pc, (unsigned)ctx->lr,
         (unsigned)ctx->sp, (unsigned)ctx->FAR);
    log_addr("pc", ctx->pc);
    log_addr("lr", ctx->lr);
    LOGE("  r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x",
         (unsigned)ctx->r0, (unsigned)ctx->r1, (unsigned)ctx->r2, (unsigned)ctx->r3,
         (unsigned)ctx->r4, (unsigned)ctx->r5, (unsigned)ctx->r6, (unsigned)ctx->r7);
    LOGE("  r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x",
         (unsigned)ctx->r8, (unsigned)ctx->r9, (unsigned)ctx->r10, (unsigned)ctx->r11,
         (unsigned)ctx->r12);
    {
        /* A cheap backtrace: every stack word that points into a library,
         * plus odd (Thumb return) addresses inside the eboot. */
        const uint32_t *sp = (const uint32_t *)ctx->sp;
        int i, n = 256, shown = 0;
        /* stop at the top of the thread's stack: reading past it faulted
         * inside this handler on 2026-12-21 */
        SceKernelThreadInfo ti;
        memset(&ti, 0, sizeof(ti));
        ti.size = sizeof(ti);
        if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &ti) >= 0 && ti.stack) {
            uint32_t top = (uint32_t)ti.stack + (uint32_t)ti.stackSize;
            if (ctx->sp < top && (top - ctx->sp) / 4 < (uint32_t)n) n = (int)((top - ctx->sp) / 4);
        }
        for (i = 0; i < n && shown < 20; i++) {
            uint32_t off;
            if (so_find_module_by_addr(sp[i]) || ((sp[i] & 1) && in_eboot(sp[i])) ||
                (sp[i] >= 0x80000000u && managed_name(sp[i], &off))) {
                log_addr("stack", sp[i]);
                shown++;
            }
        }
    }
    ecd_log_flush();
    if (type < 3 && s_prev_handler[type])
        s_prev_handler[type](ctx);
    sceKernelExitProcess(0);
}

static void install_exception_handlers(void)
{
    KuKernelExceptionHandlerOpt opt;
    uint32_t type;

    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    for (type = KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT;
         type <= KU_KERNEL_EXCEPTION_TYPE_UNDEFINED_INSTRUCTION; type++)
        if (kuKernelRegisterExceptionHandler(type, exception_handler,
                                             &s_prev_handler[type], &opt) < 0)
            LOGW("kubridge has no exception handlers (type %u); "
                 "crashes will only show up as psp2core dumps", (unsigned)type);
}

int main(void)
{
    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    char path[300];
    int i, unresolved = 0;

    ecd_log_init();
    log_free_memory("at boot");

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    sceAppUtilInit(&init, &boot);

    {
        void *probe = malloc(16 * 1024 * 1024);
        if (!probe)
            fatal("Could not reserve the %d MB game heap.\n\n"
                  "Reinstall the full VPK: its param.sfo unlocks the extended memory budget.",
                  ECD_HEAP_MB);
        free(probe);
    }

    if (!file_exists("ur0:data/libshacccg.suprx") && !file_exists("ur0:data/external/libshacccg.suprx"))
        fatal("ur0:data/libshacccg.suprx is missing.\n\n"
              "It is the shader compiler vitaGL needs. Extract it with ShaRKBR33D.");

    {
        int search_unk[2];
        if (_vshKernelSearchModuleByName("kubridge", search_unk) < 0)
            fatal("kubridge.skprx is not loaded.\n\n"
                  "Add it under *KERNEL in ur0:tai/config.txt and reboot.");
    }

    for (i = 0; i < N_LIBS; i++) {
        snprintf(path, sizeof(path), "%s/lib/%s", ECD_DATA_DIR, k_libs[i]);
        if (!file_exists(path))
            fatal("%s is missing.\n\n"
                  "Copy the game data (game_out/) to %s/.", path, ECD_DATA_DIR);
    }
    snprintf(path, sizeof(path), "%s/game.obb", ECD_DATA_DIR);
    if (!file_exists(path))
        fatal("%s is missing.\n\n"
              "Run make_game_data.py again (it now writes game.obb) and copy "
              "game_out/ to %s/.", path, ECD_DATA_DIR);

    find_eboot_base();
    install_exception_handlers();

    /* Mono's JIT code and Boehm's heap come from one kubridge RWX arena
     * (mmap is routed there); the GC needs every thread that touches
     * managed memory registered, starting with this one. */
    ecd_pthread_keys_init();
    mono_gc_vita_init();
    bs_gc_register_thread((int)sceKernelGetThreadId(), pthread_self());
    ecd_gl_init_async();

    for (i = 0; i < N_LIBS; i++) {
        int rc;
        snprintf(path, sizeof(path), "%s/lib/%s", ECD_DATA_DIR, k_libs[i]);
        rc = so_file_load(&s_mods[i], path, 0);
        if (rc < 0)
            fatal("Could not load %s (%#x).\n\n"
                  "kubridge v0.3.1 or newer is needed for kuKernelMemProtect.", path, (unsigned)rc);
        so_relocate(&s_mods[i]);
        /* libmono resolves against our table only (it needs nothing from
         * the other two); the others also see what earlier libs export. */
        unresolved += dynlib_resolve_module(&s_mods[i], i == 0);
#ifndef ECD_RELEASE
        ecd_impcount_install(&s_mods[i], k_libs[i]);
#endif
        if (i == 2 && ecd_patch_libunity(&s_mods[2]) < 0)
            fatal("libunity.so does not match version 4.17.6.\n\n"
                  "Run make_game_data.py again on the 4.17.6 APK.");
        if (i == 2)
            ecd_store_bind((ecd_send_message_fn)so_symbol(&s_mods[2], "UnitySendMessage"));
        if (i == 0) {
            if (ecd_patch_libmono(&s_mods[0]) < 0)
                fatal("libmono.so does not match version 4.17.6.\n\n"
                      "Run make_game_data.py again on the 4.17.6 APK.");
            mono_gc_vita_bind_libmono(&s_mods[0]);
            ecd_pad_bind(libmono_sym);
            ecd_ilpatch_bind(libmono_sym);
            ecd_mod_bind(libmono_sym);
            ecd_mono_tune_bind(libmono_sym);
            if (ecd_jitwarm_bind(&s_mods[0], libmono_sym) < 0)
                fatal("libmono.so does not match version 4.17.6.\n\n"
                      "Run make_game_data.py again on the 4.17.6 APK.");
#ifndef ECD_RELEASE
            ecd_prof_bind(libmono_sym);
#endif
        }
        so_flush_caches(&s_mods[i]);
    }
    LOGI("%d imports left unresolved across %d libraries", unresolved, N_LIBS);
#ifndef ECD_RELEASE
    ecd_impcount_bench();
    ecd_mem_bench((void *)s_mods[0].load_addr, s_mods[0].text_size);
    ecd_tls_selftest();
    ecd_sitprof_install(&s_mods[2], &s_mods[0]);
    bionic_setenv("GC_PRINT_STATS", "1", 1);   /* Boehm: time and roots of each GC */
#endif

    /* Fake /proc/self/{maps,stat,...} under ux0:data/ecds/proc: Boehm GC
     * takes the main stack's base from /proc/self/stat and exits with
     * "Mono requires /proc to be mounted" without it. */
    bionic_io_write_proc_self(
        s_mods[0].text_base, s_mods[0].text_base + s_mods[0].text_size,
        s_mods[0].n_data ? s_mods[0].data_base[0] : 0,
        s_mods[0].n_data ? s_mods[0].data_base[0] + s_mods[0].data_size[0] : 0,
        s_mods[2].text_base, s_mods[2].text_base + s_mods[2].text_size,
        s_mods[2].n_data ? s_mods[2].data_base[0] : 0,
        s_mods[2].n_data ? s_mods[2].data_base[0] + s_mods[2].data_size[0] : 0);
    log_free_memory("after loading the libraries");

    for (i = 0; i < N_LIBS; i++) {
        so_initialize(&s_mods[i]);
        LOGI("%s: constructors done", k_libs[i]);
    }
    log_free_memory("after the constructors");

#ifdef ECD_MONO_SMOKE
    {
        int rc = ecd_mono_smoke(&s_mods[0]);
        log_free_memory("after the Mono self-test");
        ecd_log_flush();
        ecd_vita_show_error(rc == 0
            ? "Milestone 2: Mono is up. It loaded mscorlib and Assembly-CSharp, "
              "JIT-compiled and ran String.Concat, and survived a full GC.\n\n"
              "The game is not started yet."
            : "Milestone 2: the Mono self-test failed. See debug.log.");
        return 0;
    }
#endif

    if (start_unity() != 0) {
        ecd_log_flush();
        fatal("The Unity JNI start-up failed. See debug.log.");
    }
    log_free_memory("after the Unity JNI start-up");
    run_unity();    /* does not return */
    return 0;
}
