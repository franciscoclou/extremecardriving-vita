/* Ahead-of-use JIT compilation on a spare core.
 *
 * Mono compiles each C# method the first time it runs, on the thread
 * that runs it. At 444 MHz that is ~2 ms a method, and start-up compiles
 * ~2900 of them: 5.5 s of the game thread up to the first drive (Vita,
 * 2026-12-21), while two cores mostly wait.
 *
 * So we record which methods get compiled (a Mono profiler hook, on any
 * thread), as "<image> <token>" lines in ux0:data/ecds/jitwarm.txt, and
 * on the next boot a thread attached to Mono compiles them in that order
 * with mono_compile_method, ahead of the game thread. When the game
 * thread then calls one, Mono's trampoline finds the code already in the
 * domain's JIT table.
 *
 * Only methods that mono_get_method(image, token) gives back as the very
 * same MonoMethod are recorded: that leaves out generic instances (their
 * token is their definition's, which cannot be compiled) and wrappers.
 *
 * Only .NET base-library methods (mscorlib, System, System.Core) are
 * compiled ahead. Compiling runs the static constructors of the
 * beforefieldinit classes a method touches, on the compiling thread and
 * at compile time. The base library's are written to run on any thread;
 * the game's and UnityEngine's may call Unity, which wants the main
 * thread, or depend on the order the game runs in. (Compiling those with
 * run_cctors off, as AOT code does, crashed on the Vita: recursive faults
 * on the warm-up thread, 2026-12-21. Compiling all of them on core 0
 * would take the menu from ~16.3 s to 14.2 s.)
 *
 * The thread runs on core 0, the game thread's, below its priority: that
 * core idles while Unity's loader (cores 1-2) reads the first scene, and
 * a third thread on cores 1-2 slowed that loader down.
 *
 * Our GC stop is cooperative (mono_gc_vita.c): between methods the thread
 * polls the safepoint, so a collection waits at most one compile. */
#include "game/jitwarm.h"
#include "android/bionic_pthread.h"
#include "android/mono_gc_vita.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIST_PATH   DATA_PATH "jitwarm.txt"
#define MAX_METHODS 16384
#define STOP_FRAME  1200          /* stop warming once the game has run a while */

typedef void *(*get_method_fn)(void *image, uint32_t token, void *klass);
typedef void *(*image_loaded_fn)(const char *name);
typedef const char *(*image_name_fn)(void *image);
typedef void *(*ptr_fn)(void *);
typedef uint32_t (*token_fn)(void *);
typedef void *(*root_domain_fn)(void);
typedef void (*install_fn)(void *prof, void (*shutdown)(void *));
typedef void (*jit_install_fn)(void (*start)(void *, void *), void (*end)(void *, void *, int));
typedef void (*events_fn)(int flags);

static get_method_fn  s_get_method;
static image_loaded_fn s_image_loaded;
static image_name_fn  s_image_name;
static ptr_fn         s_method_class, s_class_image, s_compile, s_thread_attach;
static token_fn       s_method_token;
static root_domain_fn s_root_domain;
static install_fn     s_prof_install;
static jit_install_fn s_prof_jit;
static events_fn      s_prof_events;

/* Recorded this run, in compile order (any thread). */
typedef struct { void *method; uint32_t token; } rec_t;
static rec_t *s_rec;
static volatile int s_rec_n;

/* Read from the last run. */
typedef struct { char image[48]; uint32_t token; } entry_t;
static entry_t *s_list;
static int s_list_n;

static volatile int s_stop;
static volatile int s_done, s_compiled, s_skipped;
static volatile uint32_t s_warm_us;
static int s_token;

#define EV_JIT (1 << 4)
#define MONO_PROFILE_OK 0

/* --- recording --------------------------------------------------------- */


static void jit_start(void *prof, void *method) { (void)prof; (void)method; }

static void jit_end(void *prof, void *method, int result)
{
    (void)prof;
    if (result != MONO_PROFILE_OK || !s_rec) return;
    uint32_t token = s_method_token(method);
    if ((token >> 24) != 0x06) return;          /* MethodDef tokens only */
    /* Lock-free: a spinlock can livelock on the Vita's strict-priority
     * scheduler (a higher-priority spinner starves the holder). The
     * method pointer is published last; the saver skips unset slots. */
    int i = __atomic_fetch_add(&s_rec_n, 1, __ATOMIC_RELAXED);
    if (i < MAX_METHODS) {
        s_rec[i].token = token;
        __atomic_store_n(&s_rec[i].method, method, __ATOMIC_RELEASE);
    }
}

static void shutdown_cb(void *p) { (void)p; }

void ecd_jitwarm_install(void)
{
    if (!s_prof_install || s_rec) return;
    s_rec = calloc(MAX_METHODS, sizeof(*s_rec));
    if (!s_rec) return;
    s_prof_install(&s_token, shutdown_cb);
    s_prof_jit(jit_start, jit_end);
    s_prof_events(EV_JIT);
}

static int warm_image(const char *name)
{
    return !strcmp(name, "mscorlib") || !strcmp(name, "System") || !strcmp(name, "System.Core");
}

/* --- saving ------------------------------------------------------------ */

static int s_saving;

/* Writes the methods compiled this run (warmed ones included), checked
 * against mono_get_method, then those of the old list not seen this run,
 * so a short session does not shrink the list. */
static void *save_thread(void *arg)
{
    (void)arg;
    int n = __atomic_load_n(&s_rec_n, __ATOMIC_RELAXED);
    if (n > MAX_METHODS) n = MAX_METHODS;
    rec_t *copy = malloc(n * sizeof(*copy) + 1);
    if (!copy) { s_saving = 0; return NULL; }
    for (int i = 0; i < n; i++) {
        copy[i].method = __atomic_load_n(&s_rec[i].method, __ATOMIC_ACQUIRE);
        copy[i].token = s_rec[i].token;
    }

    char *seen = calloc(s_list_n + 1, 1);
    FILE *f = fopen(LIST_PATH ".new", "w");
    int kept = 0, kept_run = 0, dropped = 0;
    if (f && seen) {
        for (int i = 0; i < n; i++) {
            if (!copy[i].method) { dropped++; continue; }
            void *k = s_method_class(copy[i].method);
            void *img = k ? s_class_image(k) : NULL;
            const char *name = img ? s_image_name(img) : NULL;
            if (!name || !warm_image(name)) continue;
            if (s_get_method(img, copy[i].token, NULL) != copy[i].method) {
                dropped++;
                continue;
            }
            for (int j = 0; j < s_list_n; j++)
                if (!seen[j] && s_list[j].token == copy[i].token && !strcmp(s_list[j].image, name))
                    { seen[j] = 1; break; }
            fprintf(f, "%s %08x\n", name, (unsigned)copy[i].token);
            kept++;
            kept_run++;
        }
        for (int j = 0; j < s_list_n; j++)
            if (!seen[j] && warm_image(s_list[j].image)) { fprintf(f, "%s %08x\n", s_list[j].image, (unsigned)s_list[j].token); kept++; }
    }
    if (f) {
        fclose(f);
        sceIoRemove(LIST_PATH);
        sceIoRename(LIST_PATH ".new", LIST_PATH);
        LOGI("jitwarm: saved %d methods (%d base-library ones compiled this run, %d generic/wrapper left out)",
             kept, kept_run, dropped);
    }
    free(seen);
    free(copy);
    s_saving = 0;
    return NULL;
}

/* --- warming ----------------------------------------------------------- */

static void load_list(void)
{
    FILE *f = fopen(LIST_PATH, "r");
    if (!f) return;
    s_list = calloc(MAX_METHODS, sizeof(*s_list));
    if (!s_list) { fclose(f); return; }
    char name[48];
    unsigned tok;
    while (s_list_n < MAX_METHODS && fscanf(f, "%47s %x", name, &tok) == 2) {
        snprintf(s_list[s_list_n].image, sizeof(s_list[s_list_n].image), "%s", name);
        s_list[s_list_n].token = tok;
        s_list_n++;
    }
    fclose(f);
}

static int s_main_prio;

static void *warm_thread(void *arg)
{
    (void)arg;
    /* Core 0, the game thread's: idle while Unity's loader (cores 1-2)
     * reads the level. Below the game thread's priority, so it only
     * takes that core's spare time. */
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_0);
    sceKernelChangeThreadPriority(0, s_main_prio + 4);
    s_thread_attach(s_root_domain());
    uint64_t t0 = sceKernelGetProcessTimeWide();
    const char *last_name = NULL;
    void *img = NULL;
    for (int i = 0; i < s_list_n && !s_stop; i++) {
        bs_gc_poll_safepoint();
        if (!last_name || strcmp(last_name, s_list[i].image)) {
            last_name = s_list[i].image;
            img = s_image_loaded(last_name);
        }
        if (!img || !warm_image(last_name)) { s_skipped++; continue; }
        void *m = s_get_method(img, s_list[i].token, NULL);
        if (!m) { s_skipped++; continue; }
        s_compile(m);
        s_compiled++;
    }
    s_warm_us = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
    s_done = 1;
    return NULL;
}

int ecd_jitwarm_bind(const so_module *mono, void *(*sym)(const char *name))
{
    s_get_method     = (get_method_fn)sym("mono_get_method");
    s_image_loaded   = (image_loaded_fn)sym("mono_image_loaded");
    s_image_name     = (image_name_fn)sym("mono_image_get_name");
    s_method_class   = (ptr_fn)sym("mono_method_get_class");
    s_class_image    = (ptr_fn)sym("mono_class_get_image");
    s_compile        = (ptr_fn)sym("mono_compile_method");
    s_thread_attach  = (ptr_fn)sym("mono_thread_attach");
    s_method_token   = (token_fn)sym("mono_method_get_token");
    s_root_domain    = (root_domain_fn)sym("mono_get_root_domain");
    s_prof_install   = (install_fn)sym("mono_profiler_install");
    s_prof_jit       = (jit_install_fn)sym("mono_profiler_install_jit_compile");
    s_prof_events    = (events_fn)sym("mono_profiler_set_events");
    if (!s_get_method || !s_image_loaded || !s_image_name || !s_method_class || !s_class_image ||
        !s_compile || !s_thread_attach || !s_method_token || !s_root_domain ||
        !s_prof_install || !s_prof_jit || !s_prof_events) {
        LOGW("jitwarm: libmono exports missing; off");
        s_prof_install = NULL;
        return 0;
    }
    (void)mono;
    load_list();
    LOGI("jitwarm: %d methods to compile ahead", s_list_n);
    return 0;
}

static void start_thread(void *(*fn)(void *), size_t stack)
{
    bionic_pthread_attr_t a;
    memset(&a, 0, sizeof(a));
    a.stack_size = stack;
    pthread_t t;
    if (bionic_pthread_create(&t, &a, fn, NULL) == 0)
        bionic_pthread_detach(t);
}

void ecd_jitwarm_frame(unsigned frame)
{
    if (!s_prof_install) return;
    if (frame == 0 && s_list_n) {
        s_main_prio = sceKernelGetThreadCurrentPriority();
        start_thread(warm_thread, 1024 * 1024);
    }
    static int logged;
    if (frame >= STOP_FRAME) s_stop = 1;
    if (!logged && s_list_n && (s_done || frame == STOP_FRAME)) {
        logged = 1;
        LOGI("jitwarm: %s at frame %u; %d compiled ahead, %d skipped%s",
             s_done ? "finished" : "stopped", frame, s_compiled, s_skipped,
             s_done ? "" : " (still compiling)");
        if (s_done) LOGI("jitwarm: warm-up took %u ms", (unsigned)(s_warm_us / 1000));
    }
    if ((frame == 1800 || frame == 3600) && !s_saving) {
        s_saving = 1;
        start_thread(save_thread, 128 * 1024);
    }
}
