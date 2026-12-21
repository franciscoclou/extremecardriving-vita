/* Mono load-time profiler (development builds only).
 *
 * libmono 2.x exports its profiler API, so we register as a profiler
 * before the runtime starts and time, on every thread:
 *   - JIT compilation of each method (start/end hooks; nested compiles
 *     are charged to the inner method only),
 *   - class loads (type metadata, vtables),
 *   - assembly loads.
 * Once a frame we log any frame that spent over 5 ms in them, with the
 * slowest methods compiled in it, and totals every 600 frames. */
#ifndef ECD_RELEASE

#include "game/monoprof.h"
#include "platform/log.h"

#include <psp2/kernel/processmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* MonoProfileFlags (mono/metadata/profiler.h, 2.x) */
#define EV_ASSEMBLY  (1 << 1)
#define EV_CLASS     (1 << 3)
#define EV_JIT       (1 << 4)

typedef void (*install_fn)(void *prof, void (*shutdown)(void *));
typedef void (*jit_install_fn)(void (*start)(void *, void *), void (*end)(void *, void *, int));
typedef void (*four_install_fn)(void (*s)(void *, void *), void (*e)(void *, void *, int),
                                void (*us)(void *, void *), void (*ue)(void *, void *));
typedef void (*events_fn)(int flags);
typedef const char *(*name_fn)(void *);
typedef void *(*class_fn)(void *);

static name_fn s_method_name, s_class_name, s_class_ns;
static class_fn s_method_class;

/* Per-thread nesting: JIT starts can nest (a compile triggers another);
 * time is charged exclusively to the innermost event. */
#define DEPTH 32
typedef struct { uint32_t t0; uint32_t child; } frame_t;
static __thread frame_t t_stack[DEPTH];
static __thread int t_depth;

enum { K_JIT, K_CLASS, K_ASM, K_N };
static volatile uint32_t s_us[K_N], s_n[K_N];
static uint32_t s_tot_us[K_N], s_tot_n[K_N];

#define TOP 6
typedef struct { void *method; uint32_t us; } top_t;
static top_t s_top[TOP];          /* game thread only, slowest JIT this frame */

static int s_profiler_token;

static inline uint32_t now_us(void) { return sceKernelGetProcessTimeLow(); }

static void push(void)
{
    if (t_depth < DEPTH) {
        t_stack[t_depth].t0 = now_us();
        t_stack[t_depth].child = 0;
    }
    t_depth++;
}

/* Returns this event's exclusive time. */
static uint32_t pop(void)
{
    if (t_depth <= 0) return 0;
    t_depth--;
    if (t_depth >= DEPTH) return 0;
    uint32_t total = now_us() - t_stack[t_depth].t0;
    uint32_t self = total - t_stack[t_depth].child;
    if (t_depth > 0 && t_depth - 1 < DEPTH) t_stack[t_depth - 1].child += total;
    if ((int32_t)self < 0) self = 0;
    return self;
}

static void note_top(void *method, uint32_t us)
{
    int min = 0;
    for (int i = 1; i < TOP; i++) if (s_top[i].us < s_top[min].us) min = i;
    if (us > s_top[min].us) { s_top[min].method = method; s_top[min].us = us; }
}

/* JIT time by class, for the boot report: open addressing on the
 * MonoClass pointer. */
#define KCLS 1024
typedef struct { void *klass; uint32_t us, n; } kcls_t;
static kcls_t s_kcls[KCLS];
static volatile int s_kcls_lock;

static void note_class(void *method, uint32_t us)
{
    void *k = s_method_class ? s_method_class(method) : NULL;
    uint32_t h = ((uintptr_t)k >> 3) * 2654435761u >> 22;
    while (__atomic_exchange_n(&s_kcls_lock, 1, __ATOMIC_ACQUIRE))
        sceKernelDelayThread(10);   /* yield: plain spinning can livelock on the Vita */
    for (int i = 0; i < KCLS; i++) {
        kcls_t *e = &s_kcls[(h + i) & (KCLS - 1)];
        if (e->klass == k || !e->klass) { e->klass = k; e->us += us; e->n++; break; }
    }
    __atomic_store_n(&s_kcls_lock, 0, __ATOMIC_RELEASE);
}

static void log_classes(void)
{
    for (int pass = 0; pass < 60; pass++) {
        int best = -1;
        for (int i = 0; i < KCLS; i++)
            if (s_kcls[i].klass && s_kcls[i].n && (best < 0 || s_kcls[i].us > s_kcls[best].us)) best = i;
        if (best < 0 || s_kcls[best].us < 5000) break;
        kcls_t *e = &s_kcls[best];
        LOGI("MONOPROF class %s.%s: JIT %.1f ms, %u methods",
             s_class_ns ? s_class_ns(e->klass) : "", s_class_name(e->klass), e->us / 1000.0, e->n);
        e->n = 0;
    }
}

static void jit_start(void *prof, void *method) { (void)prof; (void)method; push(); }
static void jit_end(void *prof, void *method, int result)
{
    (void)prof; (void)result;
    uint32_t us = pop();
    __atomic_fetch_add(&s_us[K_JIT], us, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_n[K_JIT], 1, __ATOMIC_RELAXED);
    note_top(method, us);   /* racy across threads; fine for a log */
    note_class(method, us);
}
static void cls_start(void *prof, void *k) { (void)prof; (void)k; push(); }
static void cls_end(void *prof, void *k, int result)
{
    (void)prof; (void)k; (void)result;
    __atomic_fetch_add(&s_us[K_CLASS], pop(), __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_n[K_CLASS], 1, __ATOMIC_RELAXED);
}
static void asm_start(void *prof, void *a) { (void)prof; (void)a; push(); }
static void asm_end(void *prof, void *a, int result)
{
    (void)prof; (void)a; (void)result;
    __atomic_fetch_add(&s_us[K_ASM], pop(), __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_n[K_ASM], 1, __ATOMIC_RELAXED);
}
static void nop1(void *p, void *x) { (void)p; (void)x; }
static void shutdown_cb(void *p) { (void)p; }

void ecd_monoprof_install(void *(*sym)(const char *name))
{
    install_fn install = (install_fn)sym("mono_profiler_install");
    jit_install_fn jit = (jit_install_fn)sym("mono_profiler_install_jit_compile");
    four_install_fn cls = (four_install_fn)sym("mono_profiler_install_class");
    four_install_fn as = (four_install_fn)sym("mono_profiler_install_assembly");
    events_fn events = (events_fn)sym("mono_profiler_set_events");
    s_method_name = (name_fn)sym("mono_method_get_name");
    s_method_class = (class_fn)sym("mono_method_get_class");
    s_class_name = (name_fn)sym("mono_class_get_name");
    s_class_ns = (name_fn)sym("mono_class_get_namespace");
    if (!install || !jit || !cls || !as || !events || !s_method_name || !s_method_class || !s_class_name) {
        LOGW("MONOPROF: profiler API missing, not installed");
        return;
    }
    install(&s_profiler_token, shutdown_cb);
    jit(jit_start, jit_end);
    cls(cls_start, cls_end, nop1, nop1);
    as(asm_start, asm_end, nop1, nop1);
    events(EV_JIT | EV_CLASS | EV_ASSEMBLY);
    LOGI("MONOPROF: JIT, class and assembly load hooks installed");
}

void ecd_monoprof_frame(void)
{
    static uint32_t frame, frames;
    uint32_t us[K_N], n[K_N];
    for (int k = 0; k < K_N; k++) {
        us[k] = __atomic_exchange_n(&s_us[k], 0, __ATOMIC_RELAXED);
        n[k] = __atomic_exchange_n(&s_n[k], 0, __ATOMIC_RELAXED);
        s_tot_us[k] += us[k];
        s_tot_n[k] += n[k];
    }
    if (us[K_JIT] + us[K_CLASS] + us[K_ASM] > 5000) {
        char top[512] = "";
        /* slowest first */
        for (int pass = 0; pass < TOP; pass++) {
            int best = -1;
            for (int i = 0; i < TOP; i++)
                if (s_top[i].method && (best < 0 || s_top[i].us > s_top[best].us)) best = i;
            if (best < 0) break;
            void *k = s_method_class(s_top[best].method);
            size_t l = strlen(top);
            snprintf(top + l, sizeof(top) - l, "%s%s.%s %.1f", pass ? ", " : "",
                     k ? s_class_name(k) : "?", s_method_name(s_top[best].method),
                     s_top[best].us / 1000.0);
            s_top[best].method = NULL;
        }
        LOGI("MONOPROF frame %u: JIT %.1f ms (%u methods), classes %.1f ms (%u), "
             "assemblies %.1f ms (%u); slowest JIT: %s",
             frame, us[K_JIT] / 1000.0, n[K_JIT], us[K_CLASS] / 1000.0, n[K_CLASS],
             us[K_ASM] / 1000.0, n[K_ASM], top);
    }
    memset(s_top, 0, sizeof(s_top));
    if (++frames >= 600) {
        frames = 0;
        LOGI("MONOPROF totals by frame %u: JIT %.0f ms (%u methods), classes %.0f ms (%u), "
             "assemblies %.0f ms (%u)", frame, s_tot_us[K_JIT] / 1000.0, s_tot_n[K_JIT],
             s_tot_us[K_CLASS] / 1000.0, s_tot_n[K_CLASS], s_tot_us[K_ASM] / 1000.0, s_tot_n[K_ASM]);
        if (frame < 600) log_classes();   /* start-up, menu and first level */
    }
    frame++;
}

#endif
