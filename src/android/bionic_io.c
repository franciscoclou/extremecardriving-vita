/*
 * bionic_io.c — Android Bionic filesystem / OBB buffered I/O shim.
 * From the Bladeslinger Vita port (MIT); paths changed for ECDS. The APK
 * path maps to DATA_PATH "game.apk": whether Unity 4.7 reads its data
 * through it or through AAssetManager is milestone 5 in docs/PLAN.md.
 * Implements KB-IO-001 (VFS_FD_BASE in 512..960) and KB-IO-002 (64 KB read-ahead +
 * phys_pos tracking to eliminate redundant seeks on 1.04 GB STORED OBB).
 */
#include "platform/platform.h"
#include "android/bionic_io.h"
#include "android/bionic_errno.h"
#include "android/mono_gc_vita.h"
#include "android/logger.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#define BIONIC_O_WRONLY     01
#define BIONIC_O_RDWR       02
#define BIONIC_O_CREAT      0100
#define BIONIC_O_EXCL       0200
#define BIONIC_O_TRUNC      01000
#define BIONIC_O_APPEND     02000
#define BIONIC_O_NONBLOCK   04000

/* KB-IO-001: Keep virtual OBB fds strictly in 256..767 (< RLIMIT_NOFILE=1024).
 * PS Vita SceIofilemgr limits simultaneous open SceUID handles (~32/process),
 * whereas Unity 3.5.7 opens 60-200 concurrent ZipFile FILE* streams into the
 * same read-only OBB during scene loading. Share ONE single SceUID backing per
 * unique OBB path with a shared 16x64KB LRU cache and 512 lightweight cursors. */
#define VFS_FD_BASE          256
#define MAX_OBB_FDS          512
#define VFS_URANDOM_FD_BASE  800
#define MAX_URANDOM_FDS       32
#define VFS_DEVNULL_FD_BASE  832
#define MAX_DEVNULL_FDS       16
#define MAX_OBB_BACKINGS       4
#define OBB_CACHE_SLOTS       24
#define OBB_CACHE_SZ         (64u * 1024u)

typedef struct {
    int64_t  off;
    size_t   len;
    uint32_t stamp;
    uint8_t *data;
} ObbCacheSlot;

typedef struct {
    int          in_use;
    char         path[256];
    SceUID       sce_fd;
    int64_t      size;
    int64_t      phys_pos;
    uint32_t     lru_clock;
    ObbCacheSlot cache[OBB_CACHE_SLOTS];
} ObbBacking;

typedef struct {
    int      in_use;
    int      backing;
    int64_t  pos;
    int64_t  last_end;   /* where this fd's previous read ended, -1 at open */
} ObbFd;

/* A cache miss on a random read fetches only this much. When Unity opens
 * the OBB it reads each zip entry's local header (573 small reads, 137 KB,
 * spread over 123 MB); with 64 KB per miss that was 16 MB from the memory
 * card and 2.5 s of start-up (measured on the Vita 2026-12-21). Reads that
 * continue where the fd's last one ended still fetch 64 KB. */
#define OBB_RANDOM_CHUNK (8u * 1024u)

typedef struct {
    int in_use;
    int vfd;
    int eof;
    int err;
} ObbFile;

static ObbBacking g_obb_backings[MAX_OBB_BACKINGS];
static ObbFd      g_obb_fds[MAX_OBB_FDS];
static ObbFile    g_obb_files[MAX_OBB_FDS];
static uint8_t    g_urandom_fds[MAX_URANDOM_FDS];
static uint8_t    g_devnull_fds[MAX_DEVNULL_FDS];
static uint64_t   g_urandom_state = 0;
static uint32_t   g_obb_open_cur = 0, g_obb_open_peak = 0;
static SceKernelLwMutexWork g_io_mtx;
static int g_io_mtx_init = 0;

static void io_lock(void) {
    if (!g_io_mtx_init) {
        sceKernelCreateLwMutex(&g_io_mtx, "bs_io", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);
        g_io_mtx_init = 1;
    }
    sceKernelLockLwMutex(&g_io_mtx, 1, NULL);
}
static void io_unlock(void) {
    if (g_io_mtx_init) sceKernelUnlockLwMutex(&g_io_mtx, 1);
}

static const char *k_cpuinfo =
    "Processor\t: ARMv7 Processor rev 1 (v7l)\n"
    "processor\t: 0\nBogoMIPS\t: 888.00\n"
    "processor\t: 1\nBogoMIPS\t: 888.00\n"
    "processor\t: 2\nBogoMIPS\t: 888.00\n"
    "Features\t: half thumb fastmult vfp edsp neon vfpv3 tls\n"
    "CPU implementer\t: 0x41\nCPU architecture: 7\nCPU variant\t: 0x2\n"
    "CPU part\t: 0xc09\nCPU revision\t: 1\nHardware\t: PSVita\n";

static const char *k_meminfo =
    "MemTotal:         524288 kB\n"
    "MemFree:          300000 kB\n"
    "MemAvailable:     300000 kB\n"
    "Buffers:            2048 kB\n"
    "Cached:            16384 kB\n";

static void ensure_proc_files(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    mkdir(DATA_PATH "proc", 0777);
    mkdir(DATA_PATH "files", 0777);
    mkdir(DATA_PATH "cache", 0777);
    mkdir(DATA_PATH "sdcard", 0777);
    FILE *f = fopen(DATA_PATH "proc/cpuinfo", "wb");
    if (f) { fwrite(k_cpuinfo, 1, strlen(k_cpuinfo), f); fclose(f); }
    f = fopen(DATA_PATH "proc/meminfo", "wb");
    if (f) { fwrite(k_meminfo, 1, strlen(k_meminfo), f); fclose(f); }
    f = fopen(DATA_PATH "proc/cpuinfo_max_freq", "wb");
    if (f) { const char *s = "1200000\n"; fwrite(s, 1, strlen(s), f); fclose(f); }
    f = fopen(DATA_PATH "proc/cpu_present", "wb");
    if (f) { const char s[8] = "0-2\n\0\0\0"; fwrite(s, 1, sizeof(s), f); fclose(f); }
    f = fopen(DATA_PATH "proc/uptime", "wb");
    if (f) { const char *s = "1234.56 3456.78\n"; fwrite(s, 1, strlen(s), f); fclose(f); }
    f = fopen(DATA_PATH "proc/null", "wb");
    if (f) { fclose(f); }
    f = fopen(DATA_PATH "proc/urandom", "wb");
    if (f) {
        uint32_t s = 0x51A09C3Du;
        uint8_t b[1024];
        for (size_t i = 0; i < sizeof(b); i++) { s = s * 1664525u + 1013904223u; b[i] = (uint8_t)(s >> 24); }
        fwrite(b, 1, sizeof(b), f);
        fclose(f);
    }
}

void bionic_io_remap_path(const char *in, char *out, size_t out_sz) {
    if (!in || !in[0]) { snprintf(out, out_sz, "%s", ""); return; }
    /* Unity joins its data root and relative paths with '/', so a root
     * of "/" gives "//assets/..."; the Vita's file system rejects "//". */
    char squeezed[512];
    if (in[0] == '/' && strstr(in, "//")) {
        size_t j = 0;
        for (size_t k = 0; in[k] && j < sizeof(squeezed) - 1; k++)
            if (!(in[k] == '/' && j && squeezed[j - 1] == '/')) squeezed[j++] = in[k];
        squeezed[j] = 0;
        in = squeezed;
    }
    ensure_proc_files();

    /* Mono looks for the framework in <assemblies>/mono/2.0/, but Unity
     * ships it flat in Managed/: map every Managed lookup there, whether
     * it comes through the APK path or our unpacked data root. */
    const char *mgd = strstr(in, "assets/bin/Data/Managed");
    if (mgd) {
        const char *rel = mgd + strlen("assets/bin/Data/Managed");
        while (*rel == '/') rel++;
        if (strncmp(rel, "mono/2.0/", 9) == 0) rel += 9;
        else if (strncmp(rel, "mono/1.0/", 9) == 0) rel += 9;
        else if (strcmp(rel, "mono/2.0") == 0 || strcmp(rel, "mono/1.0") == 0 || strcmp(rel, "mono") == 0) rel = "";
        if (*rel) snprintf(out, out_sz, DATA_PATH "assets/bin/Data/Managed/%s", rel);
        else      snprintf(out, out_sz, DATA_PATH "assets/bin/Data/Managed");
        return;
    }

    if (strncmp(in, "ux0:", 4) == 0 || strncmp(in, "app0:", 5) == 0 || strncmp(in, "ur0:", 4) == 0) {
        snprintf(out, out_sz, "%s", in);
        return;
    }
    if (strcmp(in, "/proc/cpuinfo") == 0) { snprintf(out, out_sz, DATA_PATH "proc/cpuinfo"); return; }
    if (strcmp(in, "/proc/meminfo") == 0) { snprintf(out, out_sz, DATA_PATH "proc/meminfo"); return; }
    if (strcmp(in, "/proc/uptime") == 0)  { snprintf(out, out_sz, DATA_PATH "proc/uptime"); return; }
    if (strcmp(in, "/dev/null") == 0)     { snprintf(out, out_sz, DATA_PATH "proc/null"); return; }
    if (strcmp(in, "/proc/stat") == 0)    { snprintf(out, out_sz, DATA_PATH "proc/sys_stat"); return; }
    if (strcmp(in, "/proc/self/maps") == 0 || strcmp(in, "/proc/1000/maps") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc/maps"); return;
    }
    if (strcmp(in, "/proc/self/stat") == 0 || strcmp(in, "/proc/1000/stat") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc/stat"); return;
    }
    if (strcmp(in, "/proc/self/status") == 0 || strcmp(in, "/proc/1000/status") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc/status"); return;
    }
    if (strcmp(in, "/proc/self/cmdline") == 0 || strcmp(in, "/proc/1000/cmdline") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc/cmdline"); return;
    }
    if (strcmp(in, "/proc/self/exe") == 0) {
        snprintf(out, out_sz, DATA_PATH "libmono.so"); return;
    }
    if (strcmp(in, "/proc") == 0 || strcmp(in, "/proc/") == 0 || strcmp(in, "/proc/self") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc"); return;
    }
    if (strstr(in, "cpuinfo_max_freq"))   { snprintf(out, out_sz, DATA_PATH "proc/cpuinfo_max_freq"); return; }
    if (strcmp(in, "/sys/devices/system/cpu/present") == 0 ||
        strcmp(in, "/sys/devices/system/cpu/possible") == 0 ||
        strcmp(in, "/sys/devices/system/cpu/online") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc/cpu_present"); return;
    }
    if (strcmp(in, "/dev/urandom") == 0 || strcmp(in, "/dev/random") == 0) {
        snprintf(out, out_sz, DATA_PATH "proc/urandom"); return;
    }

    if (strcmp(in, "/data") == 0 || strcmp(in, "/data/data") == 0 ||
        strcmp(in, "/data/user") == 0 || strcmp(in, "/data/user/0") == 0 ||
        strcmp(in, "/data/data/" ECD_PACKAGE) == 0 ||
        strcmp(in, "/data/user/0/" ECD_PACKAGE) == 0 ||
        strcmp(in, "/storage") == 0 || strcmp(in, "/storage/emulated") == 0 ||
        strcmp(in, "/storage/emulated/0") == 0 ||
        strcmp(in, "/storage/emulated/0/Android") == 0 ||
        strcmp(in, "/storage/emulated/0/Android/obb") == 0 ||
        strcmp(in, "/storage/emulated/0/Android/data") == 0 ||
        strcmp(in, "/storage/emulated/0/Android/obb/" ECD_PACKAGE) == 0 ||
        strcmp(in, "/storage/emulated/0/Android/data/" ECD_PACKAGE) == 0 ||
        strcmp(in, "/") == 0) {
        snprintf(out, out_sz, ECD_DATA_DIR);
        return;
    }

    static const char *kPrefixes[] = {
        "/data/data/" ECD_PACKAGE "/",
        "/data/user/0/" ECD_PACKAGE "/",
        "/storage/emulated/0/Android/obb/" ECD_PACKAGE "/",
        "/storage/emulated/0/Android/data/" ECD_PACKAGE "/",
        "/mnt/sdcard/Android/obb/" ECD_PACKAGE "/",
        "/mnt/sdcard/Android/data/" ECD_PACKAGE "/",
        "/sdcard/Android/obb/" ECD_PACKAGE "/",
        "/sdcard/Android/data/" ECD_PACKAGE "/",
    };
    for (size_t i = 0; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); i++) {
        size_t l = strlen(kPrefixes[i]);
        if (strncmp(in, kPrefixes[i], l) == 0) {
            snprintf(out, out_sz, DATA_PATH "%s", in + l);
            return;
        }
    }
    if (strstr(in, ECD_PACKAGE) &&
        (strstr(in, ".apk") || strstr(in, ".obb")) && !strstr(in, ".obb/") && !strstr(in, ".apk/")) {
        snprintf(out, out_sz, DATA_PATH "game.apk");
        return;
    }
    if (strncmp(in, "/sdcard/", 8) == 0) {
        snprintf(out, out_sz, DATA_PATH "sdcard/%s", in + 8);
        return;
    }
    if (in[0] == '/') {
        if (strncmp(in, "/proc/", 6) == 0 || strncmp(in, "/sys/", 5) == 0 ||
            strncmp(in, "/dev/", 5) == 0 || strncmp(in, "/system/", 8) == 0) {
            snprintf(out, out_sz, "%s", in);
            return;
        }
        snprintf(out, out_sz, DATA_PATH "%s", in + 1);
        return;
    }
    snprintf(out, out_sz, DATA_PATH "%s", in);
}

static int ends_with_obb(const char *p) {
    if (!p) return 0;
    size_t n = strlen(p);
    return (n >= 4 && strcmp(p + n - 4, ".obb") == 0);
}

static int is_archive_subpath(const char *p) {
    return p && (strstr(p, ".obb/") != NULL || strstr(p, ".apk/") != NULL);
}

static inline int is_obb_vfd(int fd) {
    return (fd >= VFS_FD_BASE && fd < VFS_FD_BASE + MAX_OBB_FDS && g_obb_fds[fd - VFS_FD_BASE].in_use);
}

static inline int is_urandom_path(const char *p) {
    return p && (strcmp(p, "/dev/urandom") == 0 || strcmp(p, "/dev/random") == 0 ||
                 strcmp(p, DATA_PATH "proc/urandom") == 0);
}

static inline int is_devnull_path(const char *p) {
    return p && (strcmp(p, "/dev/null") == 0 || strcmp(p, DATA_PATH "proc/null") == 0);
}

static inline int is_urandom_vfd(int fd) {
    return (fd >= VFS_URANDOM_FD_BASE && fd < VFS_URANDOM_FD_BASE + MAX_URANDOM_FDS &&
            g_urandom_fds[fd - VFS_URANDOM_FD_BASE]);
}

static inline int is_devnull_vfd(int fd) {
    return (fd >= VFS_DEVNULL_FD_BASE && fd < VFS_DEVNULL_FD_BASE + MAX_DEVNULL_FDS &&
            g_devnull_fds[fd - VFS_DEVNULL_FD_BASE]);
}

/* BUG-027b: Infinite thread-safe xorshift64* PRNG backing /dev/urandom & /dev/random.
 * Never hits EOF (unlike a static file), preventing Mono RNGCryptoServiceProvider::RngGetBytes
 * from entering a 100%-CPU infinite read loop after ~64 encrypted saves. */
static void urandom_fill_bytes(void *buf, size_t count) {
    io_lock();
    if (g_urandom_state == 0) {
        uint64_t t = (uint64_t)sceKernelGetProcessTimeWide();
        uint64_t tid = (uint64_t)(uint32_t)sceKernelGetThreadId();
        g_urandom_state = (t ^ (tid << 32) ^ 0x9E3779B97F4A7C15ULL);
        if (g_urandom_state == 0) g_urandom_state = 0xD1B54A32D192ED03ULL;
    }
    uint64_t x = g_urandom_state;
    uint8_t *dst = (uint8_t *)buf;
    size_t i = 0;
    while (i < count) {
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        uint64_t v = x * 0x2545F4914F6CDD1DULL;
        for (int b = 0; b < 8 && i < count; b++, i++) {
            dst[i] = (uint8_t)(v >> (b * 8));
        }
    }
    g_urandom_state = x;
    io_unlock();
}

static void fill_chr_stat(stat_bionic *dst, uint32_t minor_dev) {
    memset(dst, 0, sizeof(*dst));
    dst->st_mode    = S_IFCHR | 0666u;
    dst->st_nlink   = 1;
    dst->st_rdev    = (1u << 8) | minor_dev;
    dst->st_size    = 0;
    dst->st_blksize = 4096;
}

static ObbFile *as_obb_file(FILE *f) {
    uintptr_t a = (uintptr_t)f;
    if (a >= (uintptr_t)&g_obb_files[0] && a < (uintptr_t)&g_obb_files[MAX_OBB_FDS]) {
        ObbFile *vf = (ObbFile *)f;
        if (vf->in_use) return vf;
    }
    return NULL;
}

static FILE *translate_std_file(FILE *f) {
    if (f == &_bionic_sF[0]) return stdin;
    if (f == &_bionic_sF[1]) return stdout;
    if (f == &_bionic_sF[2]) return stderr;
    return f;
}

static int oflags_bionic_to_newlib(int flags) {
    int out = 0;
    if (flags & BIONIC_O_RDWR) out |= O_RDWR;
    else if (flags & BIONIC_O_WRONLY) out |= O_WRONLY;
    else out |= O_RDONLY;
    if (flags & BIONIC_O_CREAT) out |= O_CREAT;
    if (flags & BIONIC_O_EXCL) out |= O_EXCL;
    if (flags & BIONIC_O_TRUNC) out |= O_TRUNC;
    if (flags & BIONIC_O_APPEND) out |= O_APPEND;
    if (flags & BIONIC_O_NONBLOCK) out |= O_NONBLOCK;
    return out;
}

static void stat_newlib_to_bionic(const struct stat *src, stat_bionic *dst) {
    memset(dst, 0, sizeof(*dst));
    dst->st_dev     = (uint64_t)src->st_dev;
    dst->__st_ino   = (uint32_t)src->st_ino;
    dst->st_ino     = (uint64_t)src->st_ino;
    dst->st_mode    = S_ISDIR(src->st_mode) ? (S_IFDIR | 0777u) : (S_IFREG | 0666u);
    dst->st_nlink   = (uint32_t)src->st_nlink;
    dst->st_uid     = (uint32_t)src->st_uid;
    dst->st_gid     = (uint32_t)src->st_gid;
    dst->st_rdev    = (uint64_t)src->st_rdev;
    dst->st_size    = (int64_t)src->st_size;
    dst->st_blksize = (uint32_t)(src->st_blksize ? src->st_blksize : 4096);
    dst->st_blocks  = (uint64_t)src->st_blocks;
    dst->st_atim.tv_sec = (uint32_t)src->st_atime;
    dst->st_mtim.tv_sec = (uint32_t)src->st_mtime;
    dst->st_ctim.tv_sec = (uint32_t)src->st_ctime;
}

/* Start-up read cache for the first OBB (backing #0).
 *
 * At start-up Unity reads every zip entry's local header: ~570 reads of a
 * few dozen bytes spread over the whole OBB, ~4 ms each on the memory card
 * (1.8-2.5 s). On a boot without a cache file, reads of up to
 * RC_MAX_READ bytes are recorded until ecd_obb_rcache_save() (called once
 * start-up is done) writes them to <obb>.rcache. Later boots load that file
 * with one read and answer any read that lies inside a recorded one from
 * memory. The file starts with the OBB's size and modification time, so a
 * new OBB records a new cache. */
#define RC_MAX_READ    4096u
#define RC_MAX_ENTRIES 8192
#define RC_MAGIC       0x31435245u   /* "ERC1" */
typedef struct { int64_t off; uint32_t len, data; } rc_entry;
typedef struct { uint32_t magic, count, data_len, pad; int64_t obb_size, obb_mtime; } rc_header;
static struct {
    int state;            /* 0 none, 1 recording, 2 serving */
    int64_t obb_size, obb_mtime;
    rc_entry *e;
    uint32_t n, cap;
    uint8_t *data;
    uint32_t data_len, data_cap;
    char path[280];
    uint32_t served;
} s_rc;

static int64_t obb_mtime(const char *path) {
    SceIoStat st;
    if (sceIoGetstat(path, &st) < 0) return 0;
    return (int64_t)st.st_mtime.year << 40 | (int64_t)st.st_mtime.month << 32 |
           (int64_t)st.st_mtime.day << 24 | (int64_t)st.st_mtime.hour << 16 |
           (int64_t)st.st_mtime.minute << 8 | st.st_mtime.second;
}

static void rc_open(const char *obb, int64_t size) {
    rc_header h;
    snprintf(s_rc.path, sizeof(s_rc.path), "%s.rcache", obb);
    s_rc.obb_size = size;
    s_rc.obb_mtime = obb_mtime(obb);
    SceUID fd = sceIoOpen(s_rc.path, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        if (sceIoRead(fd, &h, sizeof(h)) == (int)sizeof(h) && h.magic == RC_MAGIC &&
            h.obb_size == size && h.obb_mtime == s_rc.obb_mtime && h.count <= RC_MAX_ENTRIES) {
            s_rc.e = malloc(h.count * sizeof(rc_entry));
            s_rc.data = malloc(h.data_len ? h.data_len : 1);
            if (s_rc.e && s_rc.data &&
                sceIoRead(fd, s_rc.e, h.count * sizeof(rc_entry)) == (int)(h.count * sizeof(rc_entry)) &&
                sceIoRead(fd, s_rc.data, h.data_len) == (int)h.data_len) {
                s_rc.n = h.count;
                s_rc.data_len = h.data_len;
                s_rc.state = 2;
                sceIoClose(fd);
                LOGI("[OBB] start-up read cache: %u reads, %u KB", h.count, h.data_len >> 10);
                return;
            }
            free(s_rc.e); free(s_rc.data);
            s_rc.e = NULL; s_rc.data = NULL;
        }
        sceIoClose(fd);
        LOGI("[OBB] start-up read cache %s is stale; recording a new one", s_rc.path);
    }
    s_rc.state = 1;
}

/* Recording: remember a small read (OBB lock held). */
static void rc_record(int64_t off, const void *buf, size_t len) {
    if (s_rc.state != 1 || len == 0 || len > RC_MAX_READ || s_rc.n >= RC_MAX_ENTRIES) return;
    if (s_rc.n == s_rc.cap) {
        uint32_t cap = s_rc.cap ? s_rc.cap * 2 : 256;
        rc_entry *ne = realloc(s_rc.e, cap * sizeof(rc_entry));
        if (!ne) return;
        s_rc.e = ne; s_rc.cap = cap;
    }
    if (s_rc.data_len + len > s_rc.data_cap) {
        uint32_t cap = s_rc.data_cap ? s_rc.data_cap * 2 : 64 * 1024;
        while (cap < s_rc.data_len + len) cap *= 2;
        uint8_t *nd = realloc(s_rc.data, cap);
        if (!nd) return;
        s_rc.data = nd; s_rc.data_cap = cap;
    }
    s_rc.e[s_rc.n].off = off;
    s_rc.e[s_rc.n].len = (uint32_t)len;
    s_rc.e[s_rc.n].data = s_rc.data_len;
    memcpy(s_rc.data + s_rc.data_len, buf, len);
    s_rc.data_len += (uint32_t)len;
    s_rc.n++;
}

/* Serving: copy [off, off+len) if one recorded read contains it. */
static int rc_lookup(int64_t off, void *buf, size_t len) {
    uint32_t lo = 0, hi = s_rc.n;
    while (lo < hi) {   /* first entry with e.off > off */
        uint32_t mid = (lo + hi) / 2;
        if (s_rc.e[mid].off <= off) lo = mid + 1; else hi = mid;
    }
    /* entries are sorted by offset; check a few that start at or before off */
    for (int k = 0; k < 4 && lo > 0; k++, lo--) {
        const rc_entry *e = &s_rc.e[lo - 1];
        if (off >= e->off && off + (int64_t)len <= e->off + (int64_t)e->len) {
            memcpy(buf, s_rc.data + e->data + (off - e->off), len);
            s_rc.served++;
            return 1;
        }
    }
    return 0;
}

static int rc_cmp(const void *a, const void *b) {
    const rc_entry *x = a, *y = b;
    return x->off < y->off ? -1 : x->off > y->off;
}

void ecd_obb_rcache_save(void) {
    io_lock();
    if (s_rc.state == 2) {
        LOGI("[OBB] start-up read cache answered %u reads", s_rc.served);
    } else if (s_rc.state == 1 && s_rc.n) {
        rc_header h = { RC_MAGIC, s_rc.n, s_rc.data_len, 0, s_rc.obb_size, s_rc.obb_mtime };
        qsort(s_rc.e, s_rc.n, sizeof(rc_entry), rc_cmp);
        char tmp[290];
        snprintf(tmp, sizeof(tmp), "%s.tmp", s_rc.path);
        SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        int ok = fd >= 0 &&
                 sceIoWrite(fd, &h, sizeof(h)) == (int)sizeof(h) &&
                 sceIoWrite(fd, s_rc.e, s_rc.n * sizeof(rc_entry)) == (int)(s_rc.n * sizeof(rc_entry)) &&
                 sceIoWrite(fd, s_rc.data, s_rc.data_len) == (int)s_rc.data_len;
        if (fd >= 0) sceIoClose(fd);
        if (ok) {
            sceIoRemove(s_rc.path);
            ok = sceIoRename(tmp, s_rc.path) >= 0;
        }
        LOGI("[OBB] start-up read cache: recorded %u reads (%u KB)%s", s_rc.n, s_rc.data_len >> 10,
             ok ? "" : ", but could not write it");
    }
    /* Either way, stop: later reads are the game's own, not start-up's. */
    free(s_rc.e); free(s_rc.data);
    memset(&s_rc, 0, sizeof(s_rc));
    s_rc.state = 3;
    io_unlock();
}

static int get_or_open_obb_backing_locked(const char *mapped) {
    for (int i = 0; i < MAX_OBB_BACKINGS; i++) {
        if (g_obb_backings[i].in_use && strcmp(g_obb_backings[i].path, mapped) == 0) {
            return i;
        }
    }
    int bi = -1;
    for (int i = 0; i < MAX_OBB_BACKINGS; i++) {
        if (!g_obb_backings[i].in_use) { bi = i; break; }
    }
    if (bi < 0) return -1;

    SceUID sfd = sceIoOpen(mapped, SCE_O_RDONLY, 0);
    if (sfd < 0) return -1;
    SceOff sz = sceIoLseek(sfd, 0, SCE_SEEK_END);
    sceIoLseek(sfd, 0, SCE_SEEK_SET);

    ObbBacking *bk = &g_obb_backings[bi];
    memset(bk, 0, sizeof(*bk));
    bk->in_use = 1;
    snprintf(bk->path, sizeof(bk->path), "%s", mapped);
    bk->sce_fd   = sfd;
    bk->size     = (int64_t)sz;
    bk->phys_pos = 0;
    for (int c = 0; c < OBB_CACHE_SLOTS; c++) {
        bk->cache[c].off  = -1;
        bk->cache[c].len  = 0;
        bk->cache[c].data = (uint8_t *)malloc(OBB_CACHE_SZ);
    }
    LOGI("[OBB] Opened shared backing #%d: %s (size=%lld B, cache=%u KB)",
         bi, mapped, (long long)bk->size, (unsigned)((OBB_CACHE_SLOTS * OBB_CACHE_SZ) / 1024u));
    if (bi == 0 && s_rc.state == 0) rc_open(mapped, bk->size);
    return bi;
}

int bionic_open(const char *path, int flags, ...) {
    mode_t mode = 0666;
    if (flags & BIONIC_O_CREAT) {
        va_list ap; va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (is_urandom_path(path)) {
        io_lock();
        int slot = -1;
        for (int i = 0; i < MAX_URANDOM_FDS; i++) {
            if (!g_urandom_fds[i]) { g_urandom_fds[i] = 1; slot = i; break; }
        }
        io_unlock();
        if (slot < 0) { errno = EMFILE; return -1; }
        return VFS_URANDOM_FD_BASE + slot;
    }
    if (is_devnull_path(path)) {
        io_lock();
        int slot = -1;
        for (int i = 0; i < MAX_DEVNULL_FDS; i++) {
            if (!g_devnull_fds[i]) { g_devnull_fds[i] = 1; slot = i; break; }
        }
        io_unlock();
        if (slot < 0) { errno = EMFILE; return -1; }
        return VFS_DEVNULL_FD_BASE + slot;
    }
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    if (is_archive_subpath(mapped)) { errno = ENOENT; return -1; }

    int is_write = (flags & (BIONIC_O_WRONLY | BIONIC_O_RDWR | BIONIC_O_CREAT | BIONIC_O_TRUNC));
    if (!is_write && ends_with_obb(mapped)) {
        io_lock();
        int bi = get_or_open_obb_backing_locked(mapped);
        if (bi < 0) {
            io_unlock();
            errno = ENOENT;
            return -1;
        }
        int slot = -1;
        for (int i = 0; i < MAX_OBB_FDS; i++) {
            if (!g_obb_fds[i].in_use) { slot = i; break; }
        }
        if (slot < 0) {
            io_unlock();
            LOGW("[OBB] Out of virtual OBB fd slots (MAX=%d)", MAX_OBB_FDS);
            errno = EMFILE;
            return -1;
        }
        g_obb_fds[slot].in_use  = 1;
        g_obb_fds[slot].backing = bi;
        g_obb_fds[slot].pos     = 0;
        g_obb_fds[slot].last_end = -1;
        g_obb_open_cur++;
        if (g_obb_open_cur > g_obb_open_peak) {
            g_obb_open_peak = g_obb_open_cur;
            if ((g_obb_open_peak % 32u) == 0u) {
                LOGI("[OBB] Peak concurrent open OBB handles: %u/%d",
                     (unsigned)g_obb_open_peak, MAX_OBB_FDS);
            }
        }
        io_unlock();
        return VFS_FD_BASE + slot;
    }

    int nflags = oflags_bionic_to_newlib(flags);
    if (flags & BIONIC_O_TRUNC) {
        struct stat st;
        if (stat(mapped, &st) == 0 && S_ISREG(st.st_mode)) {
            unlink(mapped);
            nflags |= O_CREAT;
        }
    }
    int fd = open(mapped, nflags, mode);
    if (fd < 0 && (strstr(path, ".dll") || strstr(path, "Managed")))
        LOGI("[IO] open(\"%s\") -> \"%s\": failed", path, mapped);
    return fd;
}

int bionic_close(int fd) {
    if (is_urandom_vfd(fd)) {
        io_lock();
        g_urandom_fds[fd - VFS_URANDOM_FD_BASE] = 0;
        io_unlock();
        return 0;
    }
    if (is_devnull_vfd(fd)) {
        io_lock();
        g_devnull_fds[fd - VFS_DEVNULL_FD_BASE] = 0;
        io_unlock();
        return 0;
    }
    if (is_obb_vfd(fd)) {
        io_lock();
        ObbFd *of = &g_obb_fds[fd - VFS_FD_BASE];
        if (of->in_use) {
            of->in_use = 0;
            of->backing = -1;
            of->pos = 0;
            if (g_obb_open_cur > 0) g_obb_open_cur--;
        }
        io_unlock();
        return 0;
    }
    return close(fd);
}

/* Read statistics, logged by ecd_io_stats (development builds). */
static struct {
    uint32_t obb_reads, obb_hits, obb_misses, obb_direct, other_reads;
    uint64_t obb_bytes, pread_bytes, pread_us, other_bytes, other_us;
} s_io;

void ecd_io_stats(const char *label)
{
#ifndef ECD_RELEASE
    LOGI("IO %s: OBB %u reads %u KB (cache %u hits, %u misses; %u direct), sceIoPread %u KB in %u ms; "
         "files %u reads %u KB in %u ms", label,
         s_io.obb_reads, (unsigned)(s_io.obb_bytes >> 10), s_io.obb_hits, s_io.obb_misses, s_io.obb_direct,
         (unsigned)(s_io.pread_bytes >> 10), (unsigned)(s_io.pread_us / 1000),
         s_io.other_reads, (unsigned)(s_io.other_bytes >> 10), (unsigned)(s_io.other_us / 1000));
    memset(&s_io, 0, sizeof(s_io));
#else
    (void)label;
#endif
}

ssize_t bionic_read(int fd, void *buf, size_t count) {
    if (!buf || count == 0) return 0;
    if (is_urandom_vfd(fd)) {
        urandom_fill_bytes(buf, count);
        return (ssize_t)count;
    }
    if (is_devnull_vfd(fd)) {
        return 0;
    }
    if (is_obb_vfd(fd)) {
        io_lock();
        ObbFd *of = &g_obb_fds[fd - VFS_FD_BASE];
        if (!of->in_use || of->backing < 0 || of->backing >= MAX_OBB_BACKINGS) {
            io_unlock();
            return -1;
        }
        ObbBacking *bk = &g_obb_backings[of->backing];
        if (!bk->in_use || of->pos >= bk->size) { io_unlock(); return 0; }
        if (of->pos + (int64_t)count > bk->size) count = (size_t)(bk->size - of->pos);
        s_io.obb_reads++;
        s_io.obb_bytes += count;
        int sequential = of->last_end == of->pos;
        if (s_rc.state == 2 && of->backing == 0 && rc_lookup(of->pos, buf, count)) {
            of->pos += (int64_t)count;
            of->last_end = of->pos;
            io_unlock();
            return (ssize_t)count;
        }
        int64_t rc_start = of->pos;

        uint8_t *dst = (uint8_t *)buf;
        size_t total = 0;
        while (total < count && of->pos < bk->size) {
            size_t rem = count - total;

            /* 1. Check shared 16x64KB LRU cache first for small/medium reads */
            if (rem <= (OBB_CACHE_SZ / 2u)) {
                ObbCacheSlot *hit = NULL;
                for (int c = 0; c < OBB_CACHE_SLOTS; c++) {
                    ObbCacheSlot *s = &bk->cache[c];
                    if (s->data && s->off >= 0 &&
                        of->pos >= s->off && of->pos < s->off + (int64_t)s->len) {
                        hit = s;
                        break;
                    }
                }
                if (hit) {
                    s_io.obb_hits++;
                    hit->stamp = ++bk->lru_clock;
                    size_t off_in = (size_t)(of->pos - hit->off);
                    size_t take = hit->len - off_in;
                    if (take > rem) take = rem;
                    memcpy(dst + total, hit->data + off_in, take);
                    of->pos += (int64_t)take;
                    total += take;
                    continue;
                }

                /* Cache miss: evict least-recently-used slot and read 64 KB aligned chunk */
                ObbCacheSlot *vic = NULL;
                for (int c = 0; c < OBB_CACHE_SLOTS; c++) {
                    if (!bk->cache[c].data) continue;
                    if (!vic || bk->cache[c].off < 0 || bk->cache[c].stamp < vic->stamp) {
                        vic = &bk->cache[c];
                        if (vic->off < 0) break;
                    }
                }
                if (vic) {
                    int64_t aligned = of->pos & ~4095LL;
                    /* random: the chunk must still cover this read */
                    SceSize chunk = OBB_CACHE_SZ;
                    if (!sequential && (of->pos - aligned) + (int64_t)rem <= (int64_t)OBB_RANDOM_CHUNK)
                        chunk = OBB_RANDOM_CHUNK;
                    uint64_t t0 = sceKernelGetProcessTimeWide();
                    int rd = sceIoPread(bk->sce_fd, vic->data, chunk, (SceOff)aligned);
                    s_io.pread_us += sceKernelGetProcessTimeWide() - t0;
                    s_io.obb_misses++;
                    if (rd <= 0) break;
                    s_io.pread_bytes += (uint64_t)rd;
                    bk->phys_pos = aligned + rd;
                    vic->off   = aligned;
                    vic->len   = (size_t)rd;
                    vic->stamp = ++bk->lru_clock;
                    if (of->pos < vic->off + (int64_t)vic->len) {
                        size_t off_in = (size_t)(of->pos - vic->off);
                        size_t take = vic->len - off_in;
                        if (take > rem) take = rem;
                        memcpy(dst + total, vic->data + off_in, take);
                        of->pos += (int64_t)take;
                        total += take;
                        continue;
                    }
                    break;
                }
            }

            /* 2. Direct large read (single-syscall sceIoPread) */
            uint64_t t0 = sceKernelGetProcessTimeWide();
            int rd = sceIoPread(bk->sce_fd, dst + total, (SceSize)rem, (SceOff)of->pos);
            s_io.pread_us += sceKernelGetProcessTimeWide() - t0;
            s_io.obb_direct++;
            if (rd <= 0) break;
            s_io.pread_bytes += (uint64_t)rd;
            of->pos      += rd;
            bk->phys_pos  = of->pos;
            total        += (size_t)rd;
        }
        of->last_end = of->pos;
        if (s_rc.state == 1 && of->backing == 0) rc_record(rc_start, buf, total);
        io_unlock();
        return (ssize_t)total;
    }
    uint64_t t0 = sceKernelGetProcessTimeWide();
    ssize_t r = read(fd, buf, count);
    s_io.other_us += sceKernelGetProcessTimeWide() - t0;
    s_io.other_reads++;
    if (r > 0) s_io.other_bytes += (uint64_t)r;
    return r;
}

ssize_t bionic_write(int fd, const void *buf, size_t count) {
    if (is_devnull_vfd(fd)) return (ssize_t)count;
    if (is_urandom_vfd(fd)) {
        if (buf && count > 0) {
            io_lock();
            const uint8_t *p = (const uint8_t *)buf;
            uint64_t mix = g_urandom_state;
            for (size_t i = 0; i < count && i < 64; i++) mix = (mix * 1315423911ULL) ^ p[i];
            if (mix != 0) g_urandom_state = mix;
            io_unlock();
        }
        return (ssize_t)count;
    }
    if (is_obb_vfd(fd)) { errno = EBADF; return -1; }
    if ((fd == 1 || fd == 2) && buf && count > 0) {
        char msg[256];
        size_t n = count < sizeof(msg) - 1 ? count : sizeof(msg) - 1;
        memcpy(msg, buf, n);
        msg[n] = '\0';
        while (n > 0 && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) msg[--n] = '\0';
        if (n > 0) LOGW("[%s] %s", (fd == 2) ? "STDERR" : "STDOUT", msg);
        return (ssize_t)count;
    }
    return write(fd, buf, count);
}

off_t bionic_lseek(int fd, off_t offset, int whence) {
    if (is_urandom_vfd(fd) || is_devnull_vfd(fd)) return 0;
    if (is_obb_vfd(fd)) {
        io_lock();
        ObbFd *of = &g_obb_fds[fd - VFS_FD_BASE];
        if (!of->in_use || of->backing < 0 || of->backing >= MAX_OBB_BACKINGS) {
            io_unlock(); errno = EBADF; return (off_t)-1;
        }
        int64_t fsz = g_obb_backings[of->backing].size;
        int64_t target = 0;
        if (whence == SEEK_SET) target = (int64_t)(uint32_t)offset;
        else if (whence == SEEK_CUR) target = of->pos + (int64_t)offset;
        else if (whence == SEEK_END) target = fsz + (int64_t)offset;
        else { io_unlock(); errno = EINVAL; return (off_t)-1; }
        if (target < 0) { io_unlock(); errno = EINVAL; return (off_t)-1; }
        of->pos = target;
        io_unlock();
        return (off_t)(uint32_t)target;
    }
    return lseek(fd, offset, whence);
}

static FILE *wrap_obb_vfd(int vfd) {
    io_lock();
    ObbFile *vf = NULL;
    for (int i = 0; i < MAX_OBB_FDS; i++) {
        if (!g_obb_files[i].in_use) {
            g_obb_files[i].in_use = 1;
            g_obb_files[i].vfd = vfd;
            g_obb_files[i].eof = 0;
            g_obb_files[i].err = 0;
            vf = &g_obb_files[i];
            break;
        }
    }
    io_unlock();
    return (FILE *)vf;
}

FILE *bionic_fopen(const char *path, const char *mode) {
    if (is_urandom_path(path) || is_devnull_path(path)) {
        int vfd = bionic_open(path, 0);
        if (vfd < 0) return NULL;
        FILE *vf = wrap_obb_vfd(vfd);
        if (!vf) { bionic_close(vfd); errno = EMFILE; return NULL; }
        return vf;
    }
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    if (is_archive_subpath(mapped)) { errno = ENOENT; return NULL; }
    int is_write = mode && (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+'));
    if (!is_write && ends_with_obb(mapped)) {
        int vfd = bionic_open(path, 0);
        if (vfd < 0) return NULL;
        FILE *vf = wrap_obb_vfd(vfd);
        if (!vf) { bionic_close(vfd); errno = EMFILE; return NULL; }
        return vf;
    }
    FILE *f = fopen(mapped, mode);
    if (f) setvbuf(f, NULL, _IOFBF, 64 * 1024);
    else if (strstr(path, ".dll") || strstr(path, "Managed")) LOGI("[IO] fopen(\"%s\") -> \"%s\": failed", path, mapped);
    return f;
}

FILE *bionic_fdopen(int fd, const char *mode) {
    if (is_obb_vfd(fd) || is_urandom_vfd(fd) || is_devnull_vfd(fd)) return wrap_obb_vfd(fd);
    return fdopen(fd, mode);
}

int bionic_fclose(FILE *f) {
    if (!f) return EOF;
    ObbFile *vf = as_obb_file(f);
    if (vf) {
        int vfd = vf->vfd;
        io_lock();
        vf->in_use = 0;
        vf->vfd = -1;
        io_unlock();
        return bionic_close(vfd);
    }
    f = translate_std_file(f);
    if (f == stdin || f == stdout || f == stderr) return 0;
    return fclose(f);
}

size_t bionic_fread(void *ptr, size_t size, size_t nmemb, FILE *f) {
    if (!f || !ptr || size == 0 || nmemb == 0) return 0;
    ObbFile *vf = as_obb_file(f);
    if (vf) {
        size_t want = size * nmemb, got = 0;
        while (got < want) {
            ssize_t r = bionic_read(vf->vfd, (uint8_t *)ptr + got, want - got);
            if (r < 0) { vf->err = 1; break; }
            if (r == 0) { vf->eof = 1; break; }
            got += (size_t)r;
        }
        return got / size;
    }
    uint64_t t0 = sceKernelGetProcessTimeWide();
    size_t r = fread(ptr, size, nmemb, translate_std_file(f));
    s_io.other_us += sceKernelGetProcessTimeWide() - t0;
    s_io.other_reads++;
    s_io.other_bytes += (uint64_t)r * size;
    return r;
}

size_t bionic_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f) {
    if (!f) return 0;
    ObbFile *vf = as_obb_file(f);
    if (vf) {
        if (is_devnull_vfd(vf->vfd) || is_urandom_vfd(vf->vfd)) {
            bionic_write(vf->vfd, ptr, size * nmemb);
            return nmemb;
        }
        return 0;
    }
    return fwrite(ptr, size, nmemb, translate_std_file(f));
}

int bionic_fseek(FILE *f, long offset, int whence) {
    if (!f) return -1;
    ObbFile *vf = as_obb_file(f);
    if (vf) {
        off_t r = bionic_lseek(vf->vfd, (off_t)offset, whence);
        if (r == (off_t)-1) { vf->err = 1; return -1; }
        vf->eof = 0;
        return 0;
    }
    return fseek(translate_std_file(f), offset, whence);
}

long bionic_ftell(FILE *f) {
    if (!f) return -1;
    ObbFile *vf = as_obb_file(f);
    if (vf) return (long)bionic_lseek(vf->vfd, 0, SEEK_CUR);
    return ftell(translate_std_file(f));
}

int bionic_fgetpos(FILE *f, void *pos) {
    if (!pos) return -1;
    long p = bionic_ftell(f);
    if (p < 0) return -1;
    *(int32_t *)pos = (int32_t)p;
    return 0;
}

int bionic_fsetpos(FILE *f, const void *pos) {
    if (!pos) return -1;
    return bionic_fseek(f, (long)*(const int32_t *)pos, SEEK_SET);
}

int bionic_fflush(FILE *f) {
    if (!f) return fflush(NULL);
    if (as_obb_file(f)) return 0;
    return fflush(translate_std_file(f));
}
int bionic_ferror(FILE *f) {
    ObbFile *vf = as_obb_file(f);
    if (vf) return vf->err;
    return ferror(translate_std_file(f));
}
/* Added for ECDS (libunity imports clearerr). */
void ecd_clearerr(FILE *f) {
    ObbFile *vf = as_obb_file(f);
    if (vf) { vf->err = 0; vf->eof = 0; return; }
    clearerr(translate_std_file(f));
}
int bionic_feof(FILE *f) {
    ObbFile *vf = as_obb_file(f);
    if (vf) return vf->eof;
    return feof(translate_std_file(f));
}
char *bionic_fgets(char *s, int size, FILE *f) {
    if (as_obb_file(f)) return NULL;
    return fgets(s, size, translate_std_file(f));
}
int bionic_getc(FILE *f) {
    ObbFile *vf = as_obb_file(f);
    if (vf) {
        unsigned char c = 0;
        return (bionic_fread(&c, 1, 1, f) == 1) ? (int)c : EOF;
    }
    return fgetc(translate_std_file(f));
}
int bionic_ungetc(int c, FILE *f) {
    ObbFile *vf = as_obb_file(f);
    if (vf) {
        if (c == EOF) return EOF;
        bionic_lseek(vf->vfd, -1, SEEK_CUR);
        return c;
    }
    return ungetc(c, translate_std_file(f));
}
int bionic_fputc(int c, FILE *f) {
    if (as_obb_file(f)) return EOF;
    return fputc(c, translate_std_file(f));
}
int bionic_fputs(const char *s, FILE *f) {
    if (as_obb_file(f)) return EOF;
    return fputs(s, translate_std_file(f));
}
int bionic_setvbuf(FILE *f, char *buf, int mode, size_t size) {
    if (as_obb_file(f)) return 0;
    return setvbuf(translate_std_file(f), buf, mode, size);
}

int bionic_stat(const char *path, stat_bionic *buf) {
    if (!path || !buf) { errno = EFAULT; return -1; }
    if (is_urandom_path(path)) { fill_chr_stat(buf, 9u); return 0; }
    if (is_devnull_path(path)) { fill_chr_stat(buf, 3u); return 0; }
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    if (is_archive_subpath(mapped)) { errno = ENOENT; return -1; }
    struct stat st;
    if (stat(mapped, &st) != 0) {
        if (strstr(path, ".dll") || strstr(path, "Managed")) LOGI("[IO] stat(\"%s\") -> \"%s\": not found", path, mapped);
        return -1;
    }
    stat_newlib_to_bionic(&st, buf);
    return 0;
}

int bionic_lstat(const char *path, stat_bionic *buf) {
    return bionic_stat(path, buf);
}

int bionic_fstat(int fd, stat_bionic *buf) {
    if (!buf) { errno = EFAULT; return -1; }
    if (is_urandom_vfd(fd)) { fill_chr_stat(buf, 9u); return 0; }
    if (is_devnull_vfd(fd)) { fill_chr_stat(buf, 3u); return 0; }
    if (is_obb_vfd(fd)) {
        ObbFd *of = &g_obb_fds[fd - VFS_FD_BASE];
        int64_t fsz = (of->backing >= 0 && of->backing < MAX_OBB_BACKINGS) ? g_obb_backings[of->backing].size : 0;
        memset(buf, 0, sizeof(*buf));
        buf->st_mode = S_IFREG | 0444;
        buf->st_nlink = 1;
        buf->st_size = fsz;
        buf->st_blksize = 4096;
        buf->st_blocks = (uint64_t)((fsz + 511) / 512);
        return 0;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    stat_newlib_to_bionic(&st, buf);
    return 0;
}

int bionic_access(const char *path, int mode) {
    (void)mode;
    stat_bionic st;
    return bionic_stat(path, &st);
}
int bionic_mkdir(const char *path, mode_t mode) {
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    return mkdir(mapped, mode);
}
int bionic_rmdir(const char *path) {
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    return rmdir(mapped);
}
int bionic_unlink(const char *path) {
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    return unlink(mapped);
}
int bionic_rename(const char *oldpath, const char *newpath) {
    char o[512], n[512];
    bionic_io_remap_path(oldpath, o, sizeof(o));
    bionic_io_remap_path(newpath, n, sizeof(n));
    int rc = rename(o, n);
    if (rc != 0) {
        unlink(n);
        rc = rename(o, n);
    }
    return rc;
}
int bionic_chmod(const char *path, mode_t mode) { (void)path; (void)mode; return 0; }
int bionic_chdir(const char *path) { (void)path; return 0; }
char *bionic_getcwd(char *buf, size_t size) {
    if (!buf || size == 0) return NULL;
    snprintf(buf, size, "/data/data/" ECD_PACKAGE);
    return buf;
}
void bionic_io_write_proc_self(uintptr_t mono_text_s, uintptr_t mono_text_e,
                               uintptr_t mono_data_s, uintptr_t mono_data_e,
                               uintptr_t unity_text_s, uintptr_t unity_text_e,
                               uintptr_t unity_data_s, uintptr_t unity_data_e) {
    ensure_proc_files();
    SceKernelThreadInfo ti;
    memset(&ti, 0, sizeof(ti));
    ti.size = sizeof(ti);
    uintptr_t stk_lo = 0, stk_hi = 0;
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &ti) >= 0 && ti.stack && ti.stackSize) {
        stk_lo = (uintptr_t)ti.stack;
        stk_hi = stk_lo + ti.stackSize;
    } else {
        volatile uint32_t probe = 0;
        stk_hi = ((uintptr_t)&probe + 0x10000u) & ~0xFFFu;
        stk_lo = stk_hi - (4u * 1024u * 1024u);
    }

    FILE *f = fopen(DATA_PATH "proc/maps", "wb");
    if (f) {
        if (mono_text_e > mono_text_s)
            fprintf(f, "%08x-%08x r-xp 00000000 b3:01 101 /data/app-lib/libmono.so\n",
                    (unsigned)mono_text_s, (unsigned)mono_text_e);
        if (mono_data_e > mono_data_s)
            fprintf(f, "%08x-%08x rw-p 003ab000 b3:01 101 /data/app-lib/libmono.so\n",
                    (unsigned)mono_data_s, (unsigned)mono_data_e);
        if (unity_text_e > unity_text_s)
            fprintf(f, "%08x-%08x r-xp 00000000 b3:01 102 /data/app-lib/libunity.so\n",
                    (unsigned)unity_text_s, (unsigned)unity_text_e);
        if (unity_data_e > unity_data_s)
            fprintf(f, "%08x-%08x rw-p 00a64000 b3:01 102 /data/app-lib/libunity.so\n",
                    (unsigned)unity_data_s, (unsigned)unity_data_e);
        fprintf(f, "%08x-%08x rw-p 00000000 00:00 0 [stack]\n",
                (unsigned)stk_lo, (unsigned)stk_hi);
        fclose(f);
    }
    f = fopen(DATA_PATH "proc/sys_stat", "wb");
    if (f) {
        fprintf(f, "cpu  100 0 100 1000 0 0 0 0 0 0\ncpu0 33 0 33 333 0 0 0 0 0 0\ncpu1 33 0 33 333 0 0 0 0 0 0\ncpu2 34 0 34 334 0 0 0 0 0 0\nbtime 1700000000\nprocesses 100\nprocs_running 1\nprocs_blocked 0\n");
        fclose(f);
    }
    f = fopen(DATA_PATH "proc/stat", "wb");
    if (f) {
        /* Linux /proc/self/stat: field 28 is startstack (high end of main stack) */
        fprintf(f, "1000 (ecds) R 1 1000 1000 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 1 0 0 0 0 0 %u 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
                (unsigned)stk_hi);
        fclose(f);
    }
    f = fopen(DATA_PATH "proc/status", "wb");
    if (f) {
        fprintf(f, "Name:\tecds\nState:\tR (running)\nPid:\t1000\nPPid:\t1\nThreads:\t1\nVmRSS:\t65536 kB\n");
        fclose(f);
    }
    f = fopen(DATA_PATH "proc/cmdline", "wb");
    if (f) {
        const char cmd[] = ECD_PACKAGE;
        fwrite(cmd, 1, sizeof(cmd), f);
        fclose(f);
    }
    LOGI("[PROC] Synthesized /proc/self/maps & stat (stack=0x%08x..0x%08x)",
         (unsigned)stk_lo, (unsigned)stk_hi);
}

ssize_t bionic_readlink(const char *path, char *buf, size_t bufsiz) {
    if (path && strcmp(path, "/proc/self/exe") == 0 && buf && bufsiz > 0) {
        const char *exe = "/data/app-lib/libunity.so";
        size_t l = strlen(exe);
        if (l >= bufsiz) l = bufsiz - 1;
        memcpy(buf, exe, l);
        buf[l] = '\0';
        return (ssize_t)l;
    }
    errno = EINVAL;
    return -1;
}
int bionic_truncate(const char *path, off_t length) {
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    int fd = open(mapped, O_RDWR);
    if (fd < 0) return -1;
    int r = ftruncate(fd, length);
    close(fd);
    return r;
}
int bionic_ftruncate(int fd, off_t length) {
    if (is_urandom_vfd(fd) || is_devnull_vfd(fd)) return 0;
    int r = ftruncate(fd, length);
    if (r != 0) {
        static int s_ft_warn = 0;
        if (++s_ft_warn <= 5) LOGW("[IO] ftruncate(fd=%d, len=%ld) failed (errno=%d)", fd, (long)length, errno);
    }
    return r;
}
int bionic_fsync(int fd) { (void)fd; return 0; }
int bionic_mkstemp(char *tmpl) {
    static int seq = 1;
    if (!tmpl) { errno = EINVAL; return -1; }
    char mapped[512];
    snprintf(mapped, sizeof(mapped), DATA_PATH "cache/tmp_%d", seq++);
    return open(mapped, O_RDWR | O_CREAT | O_TRUNC, 0666);
}
int bionic_utime(const char *filename, const void *times) { (void)filename; (void)times; return 0; }
int bionic_fcntl(int fd, int cmd, ...) { (void)fd; (void)cmd; return 0; }
int bionic_flock(int fd, int operation) { (void)fd; (void)operation; return 0; }

DIR *bionic_opendir(const char *path) {
    char mapped[512];
    bionic_io_remap_path(path, mapped, sizeof(mapped));
    return opendir(mapped);
}

static __thread dirent_bionic t_dirent;
dirent_bionic *bionic_readdir(DIR *dir) {
    if (!dir) return NULL;
    struct dirent *d = readdir(dir);
    if (!d) return NULL;
    memset(&t_dirent, 0, sizeof(t_dirent));
    t_dirent.d_ino = 1;
    t_dirent.d_reclen = (uint16_t)sizeof(dirent_bionic);
    t_dirent.d_type = SCE_S_ISDIR(d->d_stat.st_mode) ? 4 : 8;
    snprintf(t_dirent.d_name, sizeof(t_dirent.d_name), "%s", d->d_name);
    return &t_dirent;
}
int bionic_closedir(DIR *dir) { return dir ? closedir(dir) : -1; }
