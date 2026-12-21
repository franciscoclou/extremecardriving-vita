/* Script profiler (development builds only): where Unity's frame goes on
 * the Mono side.
 *
 * libunity runs every C# message (Update, FixedUpdate, LateUpdate,
 * coroutine MoveNext, OnGUI, ...) through libmono's mono_runtime_invoke,
 * which it imports; libmono itself does not. Our import table wins over
 * libmono's exports (so_resolve), so listing mono_runtime_invoke there
 * puts this wrapper between the engine and every script call. Each call
 * is timed and charged to its MonoMethod; nested calls count in their
 * caller too, and only outermost calls go into the per-frame "scripts"
 * total. Every 300 frames the top methods are logged.
 */
#ifndef ECD_RELEASE

#include "game/prof.h"
#include "game/impcount.h"
#include "game/sitprof.h"
#include "android/mono_gc_vita.h"
#include "platform/log.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef void *(*invoke_fn)(void *method, void *obj, void **params, void **exc);
typedef void *(*get_class_fn)(void *method);
typedef const char *(*name_fn)(void *p);

static invoke_fn s_real;
static get_class_fn s_method_class;
static name_fn s_method_name, s_class_name;
typedef void *(*img_fn)(const char *);
typedef void *(*cls_fn)(void *, const char *, const char *);
typedef void *(*meth_fn)(void *, const char *, int);
typedef void *(*unbox_fn)(void *);
typedef char *(*utf8_fn)(void *);
static img_fn s_image_loaded;
static cls_fn s_class_from_name;
static meth_fn s_method_from_name;
static unbox_fn s_unbox;
static utf8_fn s_to_utf8;
typedef int (*gc_count_fn)(int);
typedef int64_t (*gc_size_fn)(void);
static gc_count_fn s_gc_count;
static gc_size_fn s_gc_heap, s_gc_used;

#define SLOTS 512
typedef struct { void *method; uint64_t us; uint32_t calls; } slot;
static slot s_tab[SLOTS];
static int s_depth;
static uint64_t s_top_us, s_frame_start;
static uint32_t s_frames, s_top_calls;
static int s_on = 1;
static SceUID s_game_thread;   /* only the game thread is timed */
/* This frame: outermost script time and its slowest call. */
static uint64_t s_fr_us, s_fr_max_us;
static void *s_fr_max_method;

void ecd_prof_bind(void *(*sym)(const char *name))
{
    s_real = (invoke_fn)sym("mono_runtime_invoke");
    s_method_class = (get_class_fn)sym("mono_method_get_class");
    s_method_name = (name_fn)sym("mono_method_get_name");
    s_class_name = (name_fn)sym("mono_class_get_name");
    s_image_loaded = (img_fn)sym("mono_image_loaded");
    s_class_from_name = (cls_fn)sym("mono_class_from_name");
    s_method_from_name = (meth_fn)sym("mono_class_get_method_from_name");
    s_unbox = (unbox_fn)sym("mono_object_unbox");
    s_to_utf8 = (utf8_fn)sym("mono_string_to_utf8");
    s_gc_count = (gc_count_fn)sym("mono_gc_collection_count");
    s_gc_heap = (gc_size_fn)sym("mono_gc_get_heap_size");
    s_gc_used = (gc_size_fn)sym("mono_gc_get_used_size");
    if (!s_real || !s_method_class || !s_method_name || !s_class_name) s_on = 0;
    s_game_thread = sceKernelGetThreadId();
}

static slot *find(void *m)
{
    uint32_t h = ((uintptr_t)m >> 3) % SLOTS;
    for (int i = 0; i < SLOTS; i++) {
        slot *s = &s_tab[(h + i) % SLOTS];
        if (s->method == m || !s->method) { s->method = m; return s; }
    }
    return NULL;
}

void *ecd_prof_runtime_invoke(void *method, void *obj, void **params, void **exc)
{
    uint64_t t0;
    void *r;
    if (!s_on || sceKernelGetThreadId() != s_game_thread) return s_real(method, obj, params, exc);
    t0 = sceKernelGetProcessTimeWide();
    s_depth++;
    r = s_real(method, obj, params, exc);
    s_depth--;
    uint64_t dt = sceKernelGetProcessTimeWide() - t0;
    slot *s = find(method);
    if (s) { s->us += dt; s->calls++; }
    if (s_depth == 0) {
        s_top_us += dt; s_top_calls++;
        s_fr_us += dt;
        if (dt > s_fr_max_us) { s_fr_max_us = dt; s_fr_max_method = method; }
    }
    return r;
}

static int by_time(const void *a, const void *b)
{
    const slot *x = a, *y = b;
    return x->us < y->us ? 1 : x->us > y->us ? -1 : 0;
}

/* A static getter of a UnityEngine class, boxed result or NULL. */
static void *get_static(const char *cls, const char *name)
{
    void *img = s_image_loaded("UnityEngine"), *c, *m, *exc = NULL, *r;
    if (!img || !(c = s_class_from_name(img, "UnityEngine", cls))) return NULL;
    if (!(m = s_method_from_name(c, name, 0))) return NULL;
    r = s_real(m, NULL, NULL, &exc);
    return exc ? NULL : r;
}
static int get_int(const char *cls, const char *name)
{
    void *r = get_static(cls, name);
    return r ? *(int *)s_unbox(r) : -999;
}
static double get_float(const char *cls, const char *name)
{
    void *r = get_static(cls, name);
    return r ? *(float *)s_unbox(r) : -999.0;
}

/* Once, a few seconds in: the settings that decide the engine's cost. */
static void report_settings(void)
{
    void *names = get_static("QualitySettings", "get_names");
    char list[256] = "";
    if (names) {
        uint32_t n = *(uint32_t *)((char *)names + 12);
        void **e = (void **)((char *)names + 16);
        for (uint32_t i = 0; i < n && i < 8; i++) {
            char *u = s_to_utf8(e[i]);
            size_t l = strlen(list);
            snprintf(list + l, sizeof(list) - l, "%s%s", i ? ", " : "", u ? u : "?");
        }
    }
    LOGI("PROF: quality level %d of [%s]; fixedDeltaTime %.4f, maximumDeltaTime %.3f, "
         "targetFrameRate %d, vSyncCount %d, pixelLightCount %d, shadowDistance %.1f, "
         "lodBias %.2f, antiAliasing %d, masterTextureLimit %d",
         get_int("QualitySettings", "GetQualityLevel"), list,
         get_float("Time", "get_fixedDeltaTime"), get_float("Time", "get_maximumDeltaTime"),
         get_int("Application", "get_targetFrameRate"), get_int("QualitySettings", "get_vSyncCount"),
         get_int("QualitySettings", "get_pixelLightCount"),
         get_float("QualitySettings", "get_shadowDistance"), get_float("QualitySettings", "get_lodBias"),
         get_int("QualitySettings", "get_antiAliasing"), get_int("QualitySettings", "get_masterTextureLimit"));
}

/* Game thread, once per frame, after nativeRender (main.c). eglSwapBuffers
 * is no place for it: with multithreaded rendering it runs on Unity's
 * GfxDeviceWorker thread, which Mono does not know. */
void ecd_prof_frame(void)
{
    static int gcs = -1;
    static uint64_t last;
    uint64_t now = sceKernelGetProcessTimeWide();

    /* Long frames, and whether a GC happened in them. */
    if (s_gc_count) {
        int c = s_gc_count(0);
        if (last && (now - last > 60000 || (gcs >= 0 && c != gcs)))
            LOGI("PROF: frame of %.0f ms%s (GCs so far %d, heap %lld KB, used %lld KB); "
                 "scripts %.1f ms, slowest %s.%s %.1f ms",
                 (now - last) / 1000.0, (gcs >= 0 && c != gcs) ? " with a GC" : "", c,
                 (long long)(s_gc_heap() / 1024), (long long)(s_gc_used() / 1024),
                 s_fr_us / 1000.0,
                 s_fr_max_method ? s_class_name(s_method_class(s_fr_max_method)) : "-",
                 s_fr_max_method ? s_method_name(s_fr_max_method) : "-",
                 s_fr_max_us / 1000.0);
        if (gcs >= 0 && c != gcs && now - last > 150000) {
            static int dumps;
            if (dumps++ < 2) mono_gc_vita_dump_threads();
        }
        gcs = c;
    }
    last = now;
    ecd_sitprof_frame();
    s_fr_us = s_fr_max_us = 0;
    s_fr_max_method = NULL;
    if (!s_on) return;
    static uint32_t total;
    if (!s_frame_start) s_frame_start = now;
    if (++total % 1200 == 600) report_settings();   /* ~10 s in, then every ~20 s */
    if (++s_frames < 300) return;

    double frame_ms = (now - s_frame_start) / 1000.0 / s_frames;
    LOGI("PROF: %u frames, %.1f ms/frame; scripts %.2f ms/frame in %u calls/frame",
         s_frames, frame_ms, s_top_us / 1000.0 / s_frames, s_top_calls / s_frames);
    qsort(s_tab, SLOTS, sizeof(slot), by_time);
    for (int i = 0; i < 12 && s_tab[i].method; i++) {
        void *m = s_tab[i].method;
        LOGI("PROF:   %6.2f ms/frame %5u calls  %s.%s", s_tab[i].us / 1000.0 / s_frames,
             s_tab[i].calls, s_class_name(s_method_class(m)), s_method_name(m));
    }
    ecd_impcount_report(s_frames);
    memset(s_tab, 0, sizeof(s_tab));
    s_top_us = 0; s_top_calls = 0; s_frames = 0; s_frame_start = now;
}

#endif
