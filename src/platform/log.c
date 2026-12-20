#include "log.h"

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include <stdio.h>
#include <string.h>

#ifndef ECD_LOG_HOST
#define ECD_LOG_HOST "255.255.255.255"   /* overridden by -DECD_LOG_HOST in CMake */
#endif
#ifndef ECD_LOG_PORT
#define ECD_LOG_PORT 18195
#endif

#define NET_HEAP_SIZE (1 * 1024 * 1024)
#define LINE_MAX      1024

static SceUID s_file = -1;
static SceUID s_mutex = -1;
static void start_thread(void);   /* the log thread, below */
#if !ECD_RELEASE
static char s_net_heap[NET_HEAP_SIZE] __attribute__((aligned(16)));
static int  s_sock = -1;
static int  s_net_ready = 0;
static struct SceNetSockaddrIn s_unicast;
static struct SceNetSockaddrIn s_broadcast;
#endif

static void open_logfile(void)
{
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/ecds", 0777);
    /* Truncate on boot: each run starts a fresh on-device log. */
    s_file = sceIoOpen("ux0:data/ecds/debug.log",
                       SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
}

#if !ECD_RELEASE
static void open_socket(void)
{
    SceNetInitParam param;
    int ret;

    ret = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    if (ret < 0)
        return;

    param.memory = s_net_heap;
    param.size   = NET_HEAP_SIZE;
    param.flags  = 0;

    ret = sceNetInit(&param);
    /* SCE_NET_ERROR_EBUSY means someone already initialised the stack, which
     * is fine -- we can still create a socket. */
    if (ret < 0 && ret != (int)0x80410108)
        return;

    sceNetCtlInit();

    s_sock = sceNetSocket("ecd_log", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, 0);
    if (s_sock < 0) {
        s_sock = -1;
        return;
    }

    {
        int on = 1;
        sceNetSetsockopt(s_sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_BROADCAST,
                         &on, sizeof(on));
    }

    memset(&s_unicast, 0, sizeof(s_unicast));
    s_unicast.sin_family = SCE_NET_AF_INET;
    s_unicast.sin_port   = sceNetHtons(ECD_LOG_PORT);
    sceNetInetPton(SCE_NET_AF_INET, ECD_LOG_HOST, &s_unicast.sin_addr);

    /* Broadcast as well, so a changed PC IP does not silence the log. */
    memset(&s_broadcast, 0, sizeof(s_broadcast));
    s_broadcast.sin_family = SCE_NET_AF_INET;
    s_broadcast.sin_port   = sceNetHtons(ECD_LOG_PORT);
    sceNetInetPton(SCE_NET_AF_INET, "255.255.255.255", &s_broadcast.sin_addr);

    s_net_ready = 1;
}
#endif

void ecd_log_init(void)
{
    s_mutex = sceKernelCreateMutex("ecd_log", 0, 0, NULL);
    open_logfile();
    start_thread();
#if !ECD_RELEASE
    open_socket();
#endif

    LOGI("=== ECDS Vita ===");
    LOGI("build %s %s", __DATE__, __TIME__);
#if ECD_RELEASE
    LOGI("release build, file=%d", (int)(s_file >= 0));
#else
    LOGI("log target %s:%d (net_ready=%d, file=%d)",
         ECD_LOG_HOST, ECD_LOG_PORT, s_net_ready, (int)(s_file >= 0));
#endif
}

/* Lines go into a ring that a log thread writes out (file, then UDP):
 * written in the caller, a line could cost the game thread 100 ms while
 * the memory card was busy with a level's reads (six lines took 609 ms of
 * a Story 1-1 load, mostly in sceClibPrintf with vita-agent loaded). Errors, and every flush (the exception handler's
 * among them), write the ring out in the caller, so a crash still leaves
 * its last lines in debug.log. If the ring is full, the caller drains it. */
#define RING_SIZE (256 * 1024)
static char s_ring[RING_SIZE];
static uint32_t s_head, s_tail;   /* bytes written in / taken out, mod 2^32 */
static SceUID s_sema = -1, s_thread = -1;

/* Write one line to the file and the network. s_io_lock held. */
static void emit(const char *out, int n)
{
    /* Mirror to the PSVita's own debug channel (PrincessLog, psp2shell,
     * vita-agent's tty capture: with that plugin a printf could take 100 ms) */
    sceClibPrintf("%.*s", n, out);
    if (s_file >= 0)
        sceIoWrite(s_file, out, n);
#if !ECD_RELEASE
    if (s_net_ready) {
        sceNetSendto(s_sock, out, n, 0,
                     (struct SceNetSockaddr *)&s_unicast, sizeof(s_unicast));
        sceNetSendto(s_sock, out, n, 0,
                     (struct SceNetSockaddr *)&s_broadcast, sizeof(s_broadcast));
    }
#endif
}

/* Write out everything queued. s_io_lock keeps the output in order (the
 * log thread or a flushing caller); the ring's own lock is held only to
 * copy a chunk out, so a caller adding a line never waits for the card or
 * the network. One datagram per line. */
static SceUID s_io_lock = -1;

static void drain(void)
{
    static char chunk[16 * 1024];
    char line[LINE_MAX + 128];
    int n = 0;
    sceKernelLockMutex(s_io_lock, 1, NULL);
    for (;;) {
        uint32_t len, i;
        sceKernelLockMutex(s_mutex, 1, NULL);
        len = s_head - s_tail;
        if (len > sizeof(chunk))
            len = sizeof(chunk);
        for (i = 0; i < len; i++)
            chunk[i] = s_ring[(s_tail + i) % RING_SIZE];
        s_tail += len;
        sceKernelUnlockMutex(s_mutex, 1);
        if (!len)
            break;
        for (i = 0; i < len; i++) {
            line[n++] = chunk[i];
            if (chunk[i] == '\n' || n == (int)sizeof(line)) {
                emit(line, n);
                n = 0;
            }
        }
    }
    if (n)
        emit(line, n);
    sceKernelUnlockMutex(s_io_lock, 1);
}

static int log_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    for (;;) {
        sceKernelWaitSema(s_sema, 1, NULL);
        drain();
    }
    return 0;
}

static void start_thread(void)
{
    s_io_lock = sceKernelCreateMutex("ecd_log_io", 0, 0, NULL);
    s_sema = sceKernelCreateSema("ecd_log", 0, 0, 1 << 20, NULL);
    if (s_io_lock < 0 || s_sema < 0)
        return;
    s_thread = sceKernelCreateThread("ecd_log", log_thread, 0x10000100, 0x4000, 0,
                                     SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (s_thread < 0 || sceKernelStartThread(s_thread, 0, NULL) < 0)
        s_thread = -1;
}

void ecd_log_write(const char *level, const char *file, int line, const char *fmt, ...)
{
    char body[LINE_MAX];
    char out[LINE_MAX + 128];
    const char *base;
    va_list ap;
    int n, i;

    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    base = strrchr(file, '/');
    base = base ? base + 1 : file;

    n = snprintf(out, sizeof(out), "[%8u][%s] %s:%d: %s\n",
                 (unsigned)(sceKernelGetProcessTimeWide() / 1000),
                 level, base, line, body);
    if (n < 0)
        return;
    if (n > (int)sizeof(out) - 1)
        n = (int)sizeof(out) - 1;

    if (s_mutex < 0 || s_io_lock < 0) {   /* before init, after shutdown, or no lock */
        sceClibPrintf("%s", out);
        return;
    }
    for (;;) {
        sceKernelLockMutex(s_mutex, 1, NULL);
        if (s_head - s_tail + (uint32_t)n <= RING_SIZE)
            break;
        sceKernelUnlockMutex(s_mutex, 1);
        drain();   /* full: make room here */
    }
    for (i = 0; i < n; i++)
        s_ring[s_head++ % RING_SIZE] = out[i];
    sceKernelUnlockMutex(s_mutex, 1);
    if (s_thread < 0 || level[0] == 'E')
        drain();
    else
        sceKernelSignalSema(s_sema, 1);
}

void ecd_log_flush(void)
{
    if (s_mutex >= 0 && s_io_lock >= 0)
        drain();
    if (s_file >= 0)
        sceIoSyncByFd(s_file, 0);
}

void ecd_log_shutdown(void)
{
    s_thread = -1;   /* left waiting; it is not woken again */
    ecd_log_flush();
    if (s_file >= 0) {
        sceIoClose(s_file);
        s_file = -1;
    }
#if !ECD_RELEASE
    if (s_sock >= 0) {
        sceNetSocketClose(s_sock);
        s_sock = -1;
    }
    s_net_ready = 0;
#endif
    if (s_mutex >= 0) {
        sceKernelDeleteMutex(s_mutex);
        s_mutex = -1;
    }
}
