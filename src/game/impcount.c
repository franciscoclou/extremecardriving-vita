/* Import call counter (development builds only): how often libunity and
 * libmono call each function we supply, per frame.
 *
 * Every R_ARM_JUMP_SLOT of a library is pointed at a 36-byte ARM stub in
 * an RWX block of our own:
 *
 *   push {r0, r1}
 *   ldr  r0, [pc, #16]     @ counter address (+0x1c)
 *   ldr  r1, [r0]
 *   add  r1, r1, #1        @ flags untouched
 *   str  r1, [r0]
 *   pop  {r0, r1}
 *   ldr  pc, [pc, #0]      @ real target (+0x20), interworking
 *   .word counter, target
 *
 * Registers, stack and lr are as the caller left them when the real
 * function runs, so it is transparent to any ABI. Counts are not atomic
 * (other threads may lose an increment); good enough for a profile.
 */
#ifndef ECD_RELEASE

#include "game/impcount.h"
#include "platform/log.h"

#include <kubridge.h>
#include <psp2/kernel/sysmem.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STUBS 1024
#define STUB_WORDS 9

typedef struct { const char *lib, *name; uint32_t count; } entry;

static uint32_t *s_code;
static entry s_e[MAX_STUBS];
static int s_n;

static int alloc_code(void)
{
    void *base = NULL;
    SceUID id;
    if (s_code) return 1;
    id = sceKernelAllocMemBlock("impcount", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 0x10000, NULL);
    if (id < 0 || sceKernelGetMemBlockBase(id, &base) < 0) { LOGW("IMPCOUNT: no memblock (%#x)", id); return 0; }
    if (kuKernelMemProtect(base, 0x10000, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE | KU_KERNEL_PROT_EXEC) < 0) {
        LOGW("IMPCOUNT: kuKernelMemProtect failed");
        return 0;
    }
    s_code = base;
    return 1;
}

void ecd_impcount_install(const so_module *mod, const char *lib)
{
    int before = s_n;
    if (!alloc_code()) return;
    for (uint32_t i = 0; i < mod->num_relplt && s_n < MAX_STUBS; i++) {
        const Elf32_Rel *rel = &mod->relplt[i];
        const Elf32_Sym *sym = &mod->dynsym[ELF32_R_SYM(rel->r_info)];
        uintptr_t *slot = (uintptr_t *)(mod->load_addr + rel->r_offset);
        uint32_t *st = s_code + s_n * STUB_WORDS;

        if (ELF32_R_TYPE(rel->r_info) != R_ARM_JUMP_SLOT || sym->st_shndx != SHN_UNDEF) continue;
        s_e[s_n].lib = lib;
        s_e[s_n].name = mod->dynstr + sym->st_name;
        st[0] = 0xe92d0003;   /* push {r0, r1} */
        st[1] = 0xe59f0010;   /* ldr r0, [pc, #16] */
        st[2] = 0xe5901000;   /* ldr r1, [r0] */
        st[3] = 0xe2811001;   /* add r1, r1, #1 */
        st[4] = 0xe5801000;   /* str r1, [r0] */
        st[5] = 0xe8bd0003;   /* pop {r0, r1} */
        st[6] = 0xe59ff000;   /* ldr pc, [pc, #0] */
        st[7] = (uint32_t)(uintptr_t)&s_e[s_n].count;
        st[8] = (uint32_t)*slot;
        *slot = (uintptr_t)st;
        s_n++;
    }
    kuKernelFlushCaches(s_code, 0x10000);
    LOGI("IMPCOUNT: %d %s imports counted", s_n - before, lib);
}

static int by_count(const void *a, const void *b)
{
    const entry *x = *(entry *const *)a, *y = *(entry *const *)b;
    return x->count < y->count ? 1 : x->count > y->count ? -1 : 0;
}

void ecd_impcount_report(unsigned frames)
{
    static entry *order[MAX_STUBS];
    uint64_t total = 0;
    if (!s_n || !frames) return;
    for (int i = 0; i < s_n; i++) { order[i] = &s_e[i]; total += s_e[i].count; }
    qsort(order, (size_t)s_n, sizeof(order[0]), by_count);
    LOGI("IMPCOUNT: %u import calls/frame over %u frames", (unsigned)(total / frames), frames);
    for (int i = 0; i < 25 && order[i]->count; i++)
        LOGI("IMPCOUNT:   %7u/frame  %s %s", order[i]->count / frames, order[i]->lib, order[i]->name);
    for (int i = 0; i < s_n; i++) s_e[i].count = 0;
}

#endif

#ifndef ECD_RELEASE
/* Cost of the hottest imports, measured once at start (see the counts). */
#include "android/bionic_pthread.h"
#include "android/bionic_sys.h"
#include <psp2/kernel/processmgr.h>
#include <pthread.h>
#include <sys/time.h>
#include <time.h>

#define BENCH(label, n, stmt) do {                                        \
        uint64_t t0_ = sceKernelGetProcessTimeWide();                     \
        for (int i_ = 0; i_ < (n); i_++) { stmt; }                        \
        uint64_t dt_ = sceKernelGetProcessTimeWide() - t0_;               \
        LOGI("BENCH: %-28s %7.3f us/call", label, (double)dt_ / (n));     \
    } while (0)

static __thread int t_bench;

void ecd_impcount_bench(void)
{
    static pthread_key_t key;
    static bionic_mutex_t mtx;
    static char a[256], b[256];
    struct timeval tv;
    struct timespec ts;
    volatile void *sink;

    bionic_pthread_key_create(&key, NULL);
    bionic_pthread_setspecific(key, a);
    BENCH("pthread_getspecific", 10000, sink = bionic_pthread_getspecific(key));
    BENCH("gettimeofday", 2000, bionic_gettimeofday(&tv, NULL));
    BENCH("clock_gettime(MONOTONIC)", 2000, bionic_clock_gettime(1, &ts));
    BENCH("mutex lock+unlock", 10000, (bionic_pthread_mutex_lock(&mtx), bionic_pthread_mutex_unlock(&mtx)));
    BENCH("memset 64", 10000, memset(a, i_, 64));
    BENCH("memcpy 64", 10000, memcpy(b, a, 64));
    BENCH("memcpy 256", 10000, memcpy(b, a, 256));
    BENCH("malloc+free 32", 10000, free(bionic_malloc(32)));
    BENCH("__thread read (emutls)", 10000, sink = (void *)(intptr_t)t_bench);
    BENCH("sceKernelGetThreadId", 10000, sink = (void *)(intptr_t)sceKernelGetThreadId());
    BENCH("sceKernelGetProcessTimeWide", 10000, sink = (void *)(intptr_t)sceKernelGetProcessTimeWide());
    BENCH("sceKernelGetProcessTimeLow", 10000, sink = (void *)(intptr_t)sceKernelGetProcessTimeLow());
    (void)sink;
}

#include "android/mono_gc_vita.h"
#include "platform/platform.h"
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

/* Read speed of a block: 16 KB (L1), then 2 MB (DRAM). Uncached
 * memory would show up as ~10x slower in the 16 KB case. */
static void read_bench(const char *label, const volatile uint32_t *p, size_t bytes)
{
    uint32_t sum = 0;
    size_t sizes[2] = { 16 * 1024, 2 * 1024 * 1024 };
    for (int k = 0; k < 2; k++) {
        size_t n = sizes[k] / 4;
        if (sizes[k] > bytes) continue;
        int reps = k ? 4 : 256;
        uint64_t t0 = sceKernelGetProcessTimeWide();
        for (int r = 0; r < reps; r++)
            for (size_t i = 0; i < n; i += 4) sum += p[i] + p[i + 1] + p[i + 2] + p[i + 3];
        uint64_t dt = sceKernelGetProcessTimeWide() - t0;
        LOGI("BENCH: read %-22s %5u KB: %7.1f MB/s", label, (unsigned)(sizes[k] / 1024),
             (double)sizes[k] * reps / (dt ? dt : 1));
    }
    (void)sum;
}

void ecd_mem_bench(const void *lib, size_t lib_len)
{
    size_t len = 2 * 1024 * 1024;
    void *heap = malloc(len);
    void *rwx = bs_rwx_mmap(NULL, len, 7, 0x22, -1, 0);
    if (heap) { memset(heap, 1, len); read_bench("newlib heap", heap, len); free(heap); }
    if (rwx != (void *)-1) { memset(rwx, 1, len); read_bench("RWX arena (mmap)", rwx, len); bs_rwx_munmap(rwx, len); }
    read_bench("library image", lib, lib_len);

    /* Memory card: sequential read speed of game.obb by block size, each
     * size on a different 8 MB region (no cache effects). */
    SceIoStat st;   /* opt-in: takes ~3.5 s */
    SceUID fd = sceIoGetstat(DATA_PATH "benchcard", &st) < 0 ? -1
              : sceIoOpen(DATA_PATH "game.obb", SCE_O_RDONLY, 0);
    void *buf = malloc(4 * 1024 * 1024);
    if (fd >= 0 && buf) {
        static const uint32_t bs[] = { 16 * 1024, 64 * 1024, 256 * 1024, 1024 * 1024, 4096 * 1024 };
        for (int k = 0; k < 5; k++) {
            SceOff off = (SceOff)(k + 1) * 16 * 1024 * 1024;
            uint32_t total = 0;
            uint64_t t0 = sceKernelGetProcessTimeWide();
            while (total < 8 * 1024 * 1024) {
                int r = sceIoPread(fd, buf, bs[k], off + total);
                if (r <= 0) break;
                total += (uint32_t)r;
            }
            uint64_t dt = sceKernelGetProcessTimeWide() - t0;
            LOGI("BENCH: card read %4u KB blocks: %5.1f MB/s", (unsigned)(bs[k] / 1024),
                 (double)total / (dt ? dt : 1));
        }
    }
    if (fd >= 0) sceIoClose(fd);
    free(buf);
}
#endif

