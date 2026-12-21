/*
 * Thread-local storage for __thread variables.
 *
 * vitasdk's GCC emulates TLS: every access to a __thread variable calls
 * __emutls_get_address(&object). libgcc's version gives each thread its
 * own copy only when __gthread_active_p() is true, which tests a weak
 * reference to pthread_cancel; nothing links that in, so every __thread
 * variable (errno, FalsoJNI's current object, the GC slot cache, ...) was
 * a single global shared by all threads (checked on the Vita 2026-12-21).
 * Linking pthread_cancel in makes libgcc use its pthread path, but its
 * static mutex then faults inside pthread-embedded on the first unlock.
 *
 * So this file defines __emutls_get_address itself, which keeps libgcc's
 * emutls.o out of the link. Each thread's copies live in a table keyed by
 * the kernel thread id, so it works the same for pthreads and for threads
 * made with sceKernelCreateThread. A thread's copies are freed by
 * ecd_tls_thread_exit(), called when one of our pthreads ends.
 */
#include "android/emutls.h"

#include <malloc.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct __emutls_object {
    size_t size;
    size_t align;
    union { uintptr_t offset; void *ptr; } loc;   /* our index, 1-based */
    void *templ;                                  /* NULL: zero-filled */
};

#define TLS_THREADS 512           /* power of two */
#define TID_FREE    0
#define TID_DEAD    (-1)

typedef struct {
    volatile int tid;
    size_t n;                     /* slots allocated */
    void **slots;                 /* slots[offset - 1] */
} tls_thread;

static tls_thread s_threads[TLS_THREADS];
static volatile uintptr_t s_next_offset;
static volatile int s_lock;

static void lock(void)
{
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE))
        sceKernelDelayThread(10);
}

static void unlock(void)
{
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

static inline unsigned hash_tid(int tid)
{
    return ((unsigned)tid * 2654435761u) & (TLS_THREADS - 1);
}

/* The entry of the calling thread, or NULL. Only the owning thread
 * changes an entry once it is published, and only the owning thread
 * looks for its own tid, so plain (relaxed) loads are enough: a dmb
 * costs dozens of cycles on the A9, and this runs on every access. */
static tls_thread *find(int tid)
{
    unsigned h = hash_tid(tid);
    for (int i = 0; i < TLS_THREADS; i++) {
        tls_thread *t = &s_threads[(h + i) & (TLS_THREADS - 1)];
        int v = __atomic_load_n(&t->tid, __ATOMIC_RELAXED);
        if (v == tid) return t;
        if (v == TID_FREE) return NULL;
    }
    return NULL;
}

static tls_thread *insert(int tid)
{
    unsigned h = hash_tid(tid);
    tls_thread *t = NULL;
    lock();
    for (int i = 0; i < TLS_THREADS; i++) {
        tls_thread *c = &s_threads[(h + i) & (TLS_THREADS - 1)];
        if (c->tid == TID_FREE || c->tid == TID_DEAD) {
            t = c;
            break;
        }
    }
    if (t) {
        t->n = 0;
        t->slots = NULL;
        __atomic_store_n(&t->tid, tid, __ATOMIC_RELEASE);
    }
    unlock();
    return t;
}

static uintptr_t object_offset(struct __emutls_object *obj)
{
    /* Relaxed: the offset is the only thing read through it. */
    uintptr_t off = __atomic_load_n(&obj->loc.offset, __ATOMIC_RELAXED);
    if (__builtin_expect(off != 0, 1)) return off;
    lock();
    off = obj->loc.offset;
    if (!off) {
        off = ++s_next_offset;
        __atomic_store_n(&obj->loc.offset, off, __ATOMIC_RELEASE);
    }
    unlock();
    return off;
}

void *__emutls_get_address(void *object)
{
    struct __emutls_object *obj = object;
    uintptr_t off = object_offset(obj);
    int tid = (int)sceKernelGetThreadId();
    tls_thread *t = find(tid);
    if (!t && !(t = insert(tid))) abort();   /* more than 512 live threads */

    if (__builtin_expect(off > t->n, 0)) {
        size_t n = off + 16;
        void **s = realloc(t->slots, n * sizeof(void *));
        if (!s) abort();
        memset(s + t->n, 0, (n - t->n) * sizeof(void *));
        t->slots = s;
        t->n = n;
    }
    void *p = t->slots[off - 1];
    if (__builtin_expect(!p, 0)) {
        size_t align = obj->align < sizeof(void *) ? sizeof(void *) : obj->align;
        p = memalign(align, obj->size ? obj->size : 1);
        if (!p) abort();
        if (obj->templ) memcpy(p, obj->templ, obj->size);
        else memset(p, 0, obj->size);
        t->slots[off - 1] = p;
    }
    return p;
}

void ecd_tls_thread_exit(void)
{
    tls_thread *t = find((int)sceKernelGetThreadId());
    if (!t) return;
    for (size_t i = 0; i < t->n; i++) free(t->slots[i]);
    free(t->slots);
    t->slots = NULL;
    t->n = 0;
    __atomic_store_n(&t->tid, TID_DEAD, __ATOMIC_RELEASE);
}

#ifndef ECD_RELEASE
#include "platform/log.h"
#include <pthread.h>

static __thread int t_probe;
static volatile int s_seen;

static int probe_kernel(SceSize a, void *p)
{
    (void)a; (void)p;
    s_seen = t_probe;
    t_probe = 2;
    return 0;
}

static void *probe_pthread(void *p)
{
    probe_kernel(0, p);
    return NULL;
}

void ecd_tls_selftest(void)
{
    int kernel_seen, pthread_seen;
    t_probe = 1;
    s_seen = -1;
    SceUID th = sceKernelCreateThread("tlsprobe", probe_kernel, 0x10000100, 0x4000, 0, 0, NULL);
    sceKernelStartThread(th, 0, NULL);
    sceKernelWaitThreadEnd(th, NULL, NULL);
    sceKernelDeleteThread(th);
    kernel_seen = s_seen;
    s_seen = -1;
    pthread_t pt;
    pthread_create(&pt, NULL, probe_pthread, NULL);
    pthread_join(pt, NULL);
    pthread_seen = s_seen;
    if (kernel_seen == 0 && pthread_seen == 0 && t_probe == 1)
        LOGI("TLS: __thread is per thread");
    else
        LOGE("TLS: __thread is shared! kernel thread saw %d, pthread saw %d, main has %d",
             kernel_seen, pthread_seen, t_probe);
}
#endif
