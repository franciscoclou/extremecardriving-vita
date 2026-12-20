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
 * ECD_MONO_SMOKE builds, self-test Mono (milestone 2, src/mono_smoke.c).
 * No JNI entry point is called yet (docs/PLAN.md).
 */

#include "android/bionic_io.h"
#include "android/dynlib.h"
#include "android/mono_gc_vita.h"
#include "loader/so_util.h"
#include "mono_smoke.h"
#include "patches.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <kubridge.h>
#include <pthread.h>
#include <psp2/apputil.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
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

static int file_exists(const char *path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

/* kubridge exception handlers: log the faulting PC as library + offset
 * (the offset is the address in Ghidra/REA, since the .so files link at
 * 0), then chain to the system handler, which writes the psp2core dump. */
static KuKernelExceptionHandler s_prev_handler[3];

static void log_addr(const char *what, uint32_t addr)
{
    so_module *m = so_find_module_by_addr(addr);
    if (m)
        LOGE("  %s %#08x = %s+%#x", what, (unsigned)addr, m->soname,
             (unsigned)(addr - m->load_addr));
}

static void exception_handler(KuKernelExceptionContext *ctx)
{
    uint32_t type = ctx->exceptionType;
    LOGE("EXCEPTION type=%u pc=%#08x lr=%#08x sp=%#08x far=%#08x",
         (unsigned)type, (unsigned)ctx->pc, (unsigned)ctx->lr,
         (unsigned)ctx->sp, (unsigned)ctx->FAR);
    log_addr("pc", ctx->pc);
    log_addr("lr", ctx->lr);
    LOGE("  r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x",
         (unsigned)ctx->r0, (unsigned)ctx->r1, (unsigned)ctx->r2, (unsigned)ctx->r3,
         (unsigned)ctx->r4, (unsigned)ctx->r5, (unsigned)ctx->r6, (unsigned)ctx->r7);
    {
        /* A cheap backtrace: every stack word that points into a library. */
        const uint32_t *sp = (const uint32_t *)ctx->sp;
        int i, shown = 0;
        for (i = 0; i < 256 && shown < 12; i++) {
            if (so_find_module_by_addr(sp[i])) {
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

    install_exception_handlers();

    /* Mono's JIT code and Boehm's heap come from one kubridge RWX arena
     * (mmap is routed there); the GC needs every thread that touches
     * managed memory registered, starting with this one. */
    mono_gc_vita_init();
    bs_gc_register_thread((int)sceKernelGetThreadId(), pthread_self());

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
        unresolved += so_resolve(&s_mods[i], ecd_dynlib, ecd_dynlib_size, i == 0);
        if (i == 0) {
            if (ecd_patch_libmono(&s_mods[0]) < 0)
                fatal("libmono.so does not match version 4.17.6.\n\n"
                      "Run make_game_data.py again on the 4.17.6 APK.");
            mono_gc_vita_bind_libmono(&s_mods[0]);
        }
        so_flush_caches(&s_mods[i]);
    }
    LOGI("%d imports left unresolved across %d libraries", unresolved, N_LIBS);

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

    {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Milestone 1: libmono, libmain and libunity are loaded and their "
                 "constructors ran, with %d imports still unresolved (listed in debug.log).\n\n"
                 "The game is not started yet.", unresolved);
        LOGI("%s", msg);
        ecd_log_flush();
        ecd_vita_show_error(msg);
    }
    return 0;
}
