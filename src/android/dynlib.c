/*
 * dynlib.c — the import table for libmono.so, libmain.so and libunity.so.
 * From the Bladeslinger Vita port (MIT). Its GL section is gone: GL and
 * EGL get their own file with softfp wrappers (milestone 4, docs/PLAN.md).
 * `python3 -I scripts/so_imports.py` lists what is still missing.
 */
#include "platform/platform.h"
#include "android/dynlib.h"
#include "android/gles.h"
#include "android/bionic_errno.h"
#include "android/bionic_io.h"
#include "android/bionic_pthread.h"
#include "android/bionic_sys.h"
#include "android/libc_extra.h"
#include "android/mono_gc_vita.h"
#include "android/logger.h"

#include <ctype.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>
#include <zlib.h>

extern void __cxa_begin_cleanup(void);
extern void __cxa_call_unexpected(void);
extern void __cxa_type_match(void);

/* libunity hands Mono its own file opener (FUN_003e2ed8 passes
 * 0x3e2dd0/ddc/e04/e08/e18/eac), which only finds files inside the APK zip
 * registered by nativeFile. We give nativeFile the unpacked data root, so
 * keep Mono's default file mapping instead: it opens and maps through
 * bionic_open/bs_rwx_mmap, which know ux0:data/ecds. */
static void ecd_mono_file_map_override(void *open_fn, void *size_fn, void *fd_fn,
                                       void *close_fn, void *map_fn, void *unmap_fn)
{
    (void)open_fn; (void)size_fn; (void)fd_fn; (void)close_fn; (void)map_fn; (void)unmap_fn;
    LOGI("[MONO] mono_file_map_override from libunity ignored: assemblies load from the data folder");
}

static int bs_sigsetjmp(jmp_buf env, int savemask) { (void)savemask; return setjmp(env); }
static void bs_siglongjmp(jmp_buf env, int val) { longjmp(env, val); }
static int bs_putc(int c, FILE *f) { return bionic_fputc(c, f); }

/* Redirect FILE*-taking stdio calls through Bionic _sF translation */
static int bs_fprintf(FILE *stream, const char *fmt, ...) {
    if (stream == &_bionic_sF[1]) stream = stdout;
    else if (stream == &_bionic_sF[2]) stream = stderr;
    va_list ap; va_start(ap, fmt);
    int r = vfprintf(stream, fmt, ap);
    va_end(ap);
    return r;
}
static int bs_vfprintf(FILE *stream, const char *fmt, va_list ap) {
    if (stream == &_bionic_sF[1]) stream = stdout;
    else if (stream == &_bionic_sF[2]) stream = stderr;
    return vfprintf(stream, fmt, ap);
}
static int bs_fscanf(FILE *stream, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vfscanf(stream, fmt, ap);
    va_end(ap);
    return r;
}
static int bs_printf(const char *fmt, ...) {
    char buf[512];
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LOGI("[OUT] %s", buf);
    return r;
}
static int bs_vprintf(const char *fmt, va_list ap) {
    char buf[512];
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    LOGI("[OUT] %s", buf);
    return r;
}
static int bs_puts(const char *s) { LOGI("[OUT] %s", s ? s : ""); return 0; }
static int bs_putchar(int c) { (void)c; return c; }
static void bs_perror(const char *s) { LOGW("[PERROR] %s", s ? s : ""); }

/* SoftFP (AAPCS) trampolines for ARMv7 softfp Android guest -> VitaSDK hardfp libm/libc */
#define SFP __attribute__((pcs("aapcs")))
#define SFP_D1(fn) static SFP double sfp_##fn(double a) { return fn(a); }
#define SFP_F1(fn) static SFP float  sfp_##fn(float a)  { return fn(a); }
#define SFP_D2(fn) static SFP double sfp_##fn(double a, double b) { return fn(a, b); }
#define SFP_F2(fn) static SFP float  sfp_##fn(float a, float b)   { return fn(a, b); }

SFP_D1(acos)  SFP_F1(acosf)
SFP_D1(asin)  SFP_F1(asinf)
SFP_D1(atan)  SFP_F1(atanf)
SFP_D2(atan2) SFP_F2(atan2f)
SFP_D1(ceil)  SFP_F1(ceilf)
SFP_D1(cos)   SFP_F1(cosf)
SFP_D1(cosh)  SFP_F1(coshf)
SFP_D1(exp)   SFP_F1(expf)
SFP_D1(floor) SFP_F1(floorf)
SFP_D2(fmod)  SFP_F2(fmodf)
SFP_D2(hypot)
SFP_D1(log)   SFP_F1(logf)
SFP_D1(log10) SFP_F1(log10f)
SFP_D2(pow)   SFP_F2(powf)
SFP_D1(rint)  SFP_F1(rintf)
SFP_D1(round) SFP_F1(roundf)
SFP_D1(sin)   SFP_F1(sinf)
SFP_D1(sinh)  SFP_F1(sinhf)
SFP_D1(sqrt)  SFP_F1(sqrtf)
SFP_D1(tan)   SFP_F1(tanf)
SFP_D1(tanh)  SFP_F1(tanhf)
SFP_D1(trunc) SFP_F1(truncf)
static SFP double sfp_ldexp(double x, int e) { return ldexp(x, e); }
static SFP double sfp_modf(double x, double *i) { return modf(x, i); }
static SFP double sfp_frexp(double x, int *e) { return frexp(x, e); }
static SFP double sfp_strtod(const char *s, char **e) { return strtod(s, e); }
static SFP float  sfp_strtof(const char *s, char **e) { return strtof(s, e); }
static SFP double sfp_atof(const char *s) { return atof(s); }
static SFP double sfp_difftime(time_t t1, time_t t0) { return difftime(t1, t0); }

const so_default_dynlib ecd_dynlib[] = {
    /* Added for ECDS 4.17.6 (src/android/libc_extra.c) */
    { "mono_file_map_override", (uintptr_t)&ecd_mono_file_map_override },
    { "__aeabi_memcpy",   (uintptr_t)&ecd_aeabi_memcpy },
    { "__aeabi_memmove",  (uintptr_t)&ecd_aeabi_memmove },
    { "__aeabi_memset",   (uintptr_t)&ecd_aeabi_memset },
    { "__cxa_atexit",     (uintptr_t)&ecd_cxa_atexit },
    { "__cxa_guard_abort",(uintptr_t)&ecd_cxa_guard_abort },
    { "_ZSt7nothrow",     (uintptr_t)&ecd_std_nothrow },
    { "__data_start",     (uintptr_t)&bionic_data_start },
    { "__system_property_get", (uintptr_t)&ecd_system_property_get },
    { "ptrace",           (uintptr_t)&ecd_ptrace },
    { "pthread_cond_timedwait_monotonic_np", (uintptr_t)&ecd_pthread_cond_timedwait_monotonic_np },
    { "isnan",            (uintptr_t)&ecd_isnan },
    { "modff",            (uintptr_t)&ecd_modff },
    { "strsep",           (uintptr_t)&ecd_strsep },
    { "strncat",          (uintptr_t)&strncat },
    { "strcoll",          (uintptr_t)&strcoll },
    { "strxfrm",          (uintptr_t)&strxfrm },
    { "clearerr",         (uintptr_t)&ecd_clearerr },
    { "writev",           (uintptr_t)&ecd_writev },
    { "mbrtowc",          (uintptr_t)&ecd_mbrtowc },
    { "wcrtomb",          (uintptr_t)&ecd_wcrtomb },
    { "btowc",            (uintptr_t)&btowc },
    { "wctob",            (uintptr_t)&wctob },
    { "wctype",           (uintptr_t)&wctype },
    { "iswctype",         (uintptr_t)&iswctype },
    { "wcscoll",          (uintptr_t)&wcscoll },
    { "wcsxfrm",          (uintptr_t)&wcsxfrm },
    { "wcsftime",         (uintptr_t)&wcsftime },
    { "wmemchr",          (uintptr_t)&wmemchr },
    { "wmemcmp",          (uintptr_t)&wmemcmp },
    { "getwc",            (uintptr_t)&ecd_getwc },
    { "putwc",            (uintptr_t)&ecd_putwc },
    { "ungetwc",          (uintptr_t)&ecd_ungetwc },

    /* Mono JIT hook (P049) */
    { "mono_jit_init_version", (uintptr_t)&bs_mono_jit_init_version },

    /* C++ ABI / Unwind / Stack protector */
    { "__aeabi_atexit",            (uintptr_t)&bionic_aeabi_atexit },
    { "__cxa_begin_cleanup",       (uintptr_t)&__cxa_begin_cleanup },
    { "__cxa_call_unexpected",     (uintptr_t)&__cxa_call_unexpected },
    { "__cxa_finalize",            (uintptr_t)&bionic_cxa_finalize },
    { "__cxa_guard_acquire",       (uintptr_t)&bionic_cxa_guard_acquire },
    { "__cxa_guard_release",       (uintptr_t)&bionic_cxa_guard_release },
    { "__cxa_pure_virtual",        (uintptr_t)&bionic_cxa_pure_virtual },
    { "__cxa_type_match",          (uintptr_t)&__cxa_type_match },
    { "__gnu_Unwind_Find_exidx",   (uintptr_t)&bionic_gnu_Unwind_Find_exidx },
    { "__stack_chk_fail",          (uintptr_t)&bionic_stack_chk_fail },
    { "__stack_chk_guard",         (uintptr_t)&bionic_stack_chk_guard },

    /* Bionic globals & errno */
    { "__errno",       (uintptr_t)&bionic_errno },
    { "__get_h_errno", (uintptr_t)&bionic_h_errno },
    { "__page_size",   (uintptr_t)&bionic_page_size },
    { "__sF",          (uintptr_t)&_bionic_sF },
    { "_ctype_",       (uintptr_t)&_bionic_ctype_ },
    { "_tolower_tab_", (uintptr_t)&_bionic_tolower_tab_ },
    { "_toupper_tab_", (uintptr_t)&_bionic_toupper_tab_ },
    { "data_start",    (uintptr_t)&bionic_data_start },
    { "environ",       (uintptr_t)&bionic_environ },
    { "strerror",      (uintptr_t)&bionic_strerror },

    /* Android log */
    { "__android_log_print",  (uintptr_t)&bionic_android_log_print },
    { "__android_log_vprint", (uintptr_t)&bionic_android_log_vprint },
    { "__android_log_write",  (uintptr_t)&bionic_android_log_write },

    /* Memory / RWX mmap */
    { "malloc",   (uintptr_t)&malloc },
    { "calloc",   (uintptr_t)&calloc },
    { "realloc",  (uintptr_t)&realloc },
    { "free",     (uintptr_t)&free },
    { "memalign", (uintptr_t)&bionic_memalign },
    { "mmap",     (uintptr_t)&bs_rwx_mmap },
    { "munmap",   (uintptr_t)&bs_rwx_munmap },
    { "mprotect", (uintptr_t)&bs_rwx_mprotect },
    { "mremap",   (uintptr_t)&bs_rwx_mremap },
    { "madvise",  (uintptr_t)&bs_rwx_madvise },

    /* Dynamic linker */
    { "dlopen",  (uintptr_t)&bionic_dlopen },
    { "dlsym",   (uintptr_t)&bionic_dlsym },
    { "dlclose", (uintptr_t)&bionic_dlclose },
    { "dlerror", (uintptr_t)&bionic_dlerror },

    /* Environment & process */
    { "getenv",   (uintptr_t)&bionic_getenv },
    { "setenv",   (uintptr_t)&bionic_setenv },
    { "unsetenv", (uintptr_t)&bionic_unsetenv },
    { "exit",     (uintptr_t)&bionic_exit },
    { "_exit",    (uintptr_t)&bionic_exit },
    { "abort",    (uintptr_t)&bionic_abort },
    { "atexit",   (uintptr_t)&bionic_atexit },
    { "sysconf",  (uintptr_t)&bionic_sysconf },
    { "getdtablesize", (uintptr_t)&bionic_getdtablesize },
    { "getpid",   (uintptr_t)&bionic_getpid },
    { "gettid",   (uintptr_t)&bionic_gettid },
    { "getuid",   (uintptr_t)&bionic_getuid },
    { "geteuid",  (uintptr_t)&bionic_geteuid },
    { "getresuid",(uintptr_t)&bionic_getresuid },
    { "setresuid",(uintptr_t)&bionic_setresuid },
    { "getpriority", (uintptr_t)&bionic_getpriority },
    { "setpriority", (uintptr_t)&bionic_setpriority },
    { "getrusage",   (uintptr_t)&bionic_getrusage },
    { "uname",    (uintptr_t)&bionic_uname },
    { "prctl",    (uintptr_t)&bionic_prctl },
    { "syscall",  (uintptr_t)&bionic_syscall },
    { "tkill",    (uintptr_t)&bionic_tkill },
    { "kill",     (uintptr_t)&bionic_kill },
    { "raise",    (uintptr_t)&bionic_raise },
    { "sigaction",(uintptr_t)&bionic_sigaction },
    { "bsd_signal",(uintptr_t)&bionic_bsd_signal },
    { "sigprocmask",(uintptr_t)&bionic_sigprocmask },
    { "sigsuspend",(uintptr_t)&bionic_sigsuspend },
    { "setitimer", (uintptr_t)&bionic_setitimer },
    { "gethostname",(uintptr_t)&bionic_gethostname },
    { "isatty",   (uintptr_t)&bionic_isatty },
    { "getpwuid", (uintptr_t)&bionic_getpwuid },
    { "getpwnam", (uintptr_t)&bionic_getpwnam },
    { "getgrgid", (uintptr_t)&bionic_getgrgid },
    { "getgrnam", (uintptr_t)&bionic_getgrnam },
    { "fork",     (uintptr_t)&bionic_fork },
    { "waitpid",  (uintptr_t)&bionic_waitpid },
    { "execv",    (uintptr_t)&bionic_execv },
    { "execve",   (uintptr_t)&bionic_execve },
    { "execl",    (uintptr_t)&bionic_execl },
    { "system",   (uintptr_t)&bionic_system },
    { "popen",    (uintptr_t)&bionic_popen },
    { "pclose",   (uintptr_t)&bionic_pclose },
    { "pipe",     (uintptr_t)&bionic_pipe },
    { "dup2",     (uintptr_t)&bionic_dup2 },
    { "epoll_create", (uintptr_t)&bionic_epoll_create },
    { "epoll_ctl",    (uintptr_t)&bionic_epoll_ctl },
    { "epoll_wait",   (uintptr_t)&bionic_epoll_wait },
    { "poll",     (uintptr_t)&bionic_poll },
    { "select",   (uintptr_t)&bionic_select },
    { "ioctl",    (uintptr_t)&bionic_ioctl },
    { "sendfile", (uintptr_t)&bionic_sendfile },

    /* Time */
    { "clock",         (uintptr_t)&clock },
    { "clock_gettime", (uintptr_t)&bionic_clock_gettime },
    { "clock_getres",  (uintptr_t)&bionic_clock_getres },
    { "gettimeofday",  (uintptr_t)&bionic_gettimeofday },
    { "time",          (uintptr_t)&time },
    { "localtime",     (uintptr_t)&localtime },
    { "gmtime",        (uintptr_t)&gmtime },
    { "mktime",        (uintptr_t)&mktime },
    { "strftime",      (uintptr_t)&strftime },
    { "nanosleep",     (uintptr_t)&bionic_nanosleep },
    { "usleep",        (uintptr_t)&bionic_usleep },
    { "sleep",         (uintptr_t)&bionic_sleep },

    /* Pthread & Semaphores */
    { "pthread_create",               (uintptr_t)&bionic_pthread_create },
    { "pthread_join",                 (uintptr_t)&bionic_pthread_join },
    { "pthread_detach",               (uintptr_t)&bionic_pthread_detach },
    { "pthread_equal",                (uintptr_t)&bionic_pthread_equal },
    { "pthread_self",                 (uintptr_t)&bionic_pthread_self },
    { "pthread_exit",                 (uintptr_t)&bionic_pthread_exit },
    { "pthread_once",                 (uintptr_t)&bionic_pthread_once },
    { "pthread_kill",                 (uintptr_t)&bionic_pthread_kill },
    { "pthread_sigmask",              (uintptr_t)&bionic_pthread_sigmask },
    { "pthread_attr_init",            (uintptr_t)&bionic_pthread_attr_init },
    { "pthread_attr_destroy",         (uintptr_t)&bionic_pthread_attr_destroy },
    { "pthread_attr_setdetachstate",  (uintptr_t)&bionic_pthread_attr_setdetachstate },
    { "pthread_attr_getdetachstate",  (uintptr_t)&bionic_pthread_attr_getdetachstate },
    { "pthread_attr_setstacksize",    (uintptr_t)&bionic_pthread_attr_setstacksize },
    { "pthread_attr_getstack",        (uintptr_t)&bionic_pthread_attr_getstack },
    { "pthread_attr_setschedpolicy",  (uintptr_t)&bionic_pthread_attr_setschedpolicy },
    { "pthread_attr_setschedparam",   (uintptr_t)&bionic_pthread_attr_setschedparam },
    { "pthread_getattr_np",           (uintptr_t)&bionic_pthread_getattr_np },
    { "pthread_getschedparam",        (uintptr_t)&bionic_pthread_getschedparam },
    { "pthread_setschedparam",        (uintptr_t)&bionic_pthread_setschedparam },
    { "pthread_mutexattr_init",       (uintptr_t)&bionic_pthread_mutexattr_init },
    { "pthread_mutexattr_destroy",    (uintptr_t)&bionic_pthread_mutexattr_destroy },
    { "pthread_mutexattr_settype",    (uintptr_t)&bionic_pthread_mutexattr_settype },
    { "pthread_mutex_init",           (uintptr_t)&bionic_pthread_mutex_init },
    { "pthread_mutex_destroy",        (uintptr_t)&bionic_pthread_mutex_destroy },
    { "pthread_mutex_lock",           (uintptr_t)&bionic_pthread_mutex_lock },
    { "pthread_mutex_trylock",        (uintptr_t)&bionic_pthread_mutex_trylock },
    { "pthread_mutex_unlock",         (uintptr_t)&bionic_pthread_mutex_unlock },
    { "pthread_cond_init",            (uintptr_t)&bionic_pthread_cond_init },
    { "pthread_cond_destroy",         (uintptr_t)&bionic_pthread_cond_destroy },
    { "pthread_cond_wait",            (uintptr_t)&bionic_pthread_cond_wait },
    { "pthread_cond_timedwait",       (uintptr_t)&bionic_pthread_cond_timedwait },
    { "pthread_cond_signal",          (uintptr_t)&bionic_pthread_cond_signal },
    { "pthread_cond_broadcast",       (uintptr_t)&bionic_pthread_cond_broadcast },
    { "pthread_key_create",           (uintptr_t)&bionic_pthread_key_create },
    { "pthread_key_delete",           (uintptr_t)&bionic_pthread_key_delete },
    { "pthread_getspecific",          (uintptr_t)&bionic_pthread_getspecific },
    { "pthread_setspecific",          (uintptr_t)&bionic_pthread_setspecific },
    { "__pthread_cleanup_push",       (uintptr_t)&bionic_pthread_cleanup_push },
    { "__pthread_cleanup_pop",        (uintptr_t)&bionic_pthread_cleanup_pop },
    { "sem_init",                     (uintptr_t)&bionic_sem_init },
    { "sem_destroy",                  (uintptr_t)&bionic_sem_destroy },
    { "sem_wait",                     (uintptr_t)&bionic_sem_wait },
    { "sem_trywait",                  (uintptr_t)&bionic_sem_trywait },
    { "sem_timedwait",                (uintptr_t)&bionic_sem_timedwait },
    { "sem_post",                     (uintptr_t)&bionic_sem_post },
    { "sem_getvalue",                 (uintptr_t)&bionic_sem_getvalue },
    { "sched_yield",                  (uintptr_t)&bionic_sched_yield },
    { "sched_get_priority_min",       (uintptr_t)&bionic_sched_get_priority_min },
    { "sched_get_priority_max",       (uintptr_t)&bionic_sched_get_priority_max },

    /* File I/O */
    { "fopen",    (uintptr_t)&bionic_fopen },
    { "fdopen",   (uintptr_t)&bionic_fdopen },
    { "fclose",   (uintptr_t)&bionic_fclose },
    { "fread",    (uintptr_t)&bionic_fread },
    { "fwrite",   (uintptr_t)&bionic_fwrite },
    { "fseek",    (uintptr_t)&bionic_fseek },
    { "ftell",    (uintptr_t)&bionic_ftell },
    { "fgetpos",  (uintptr_t)&bionic_fgetpos },
    { "fsetpos",  (uintptr_t)&bionic_fsetpos },
    { "fflush",   (uintptr_t)&bionic_fflush },
    { "ferror",   (uintptr_t)&bionic_ferror },
    { "fgets",    (uintptr_t)&bionic_fgets },
    { "getc",     (uintptr_t)&bionic_getc },
    { "ungetc",   (uintptr_t)&bionic_ungetc },
    { "fputc",    (uintptr_t)&bionic_fputc },
    { "putc",     (uintptr_t)&bs_putc },
    { "fputs",    (uintptr_t)&bionic_fputs },
    { "setvbuf",  (uintptr_t)&bionic_setvbuf },
    { "open",     (uintptr_t)&bionic_open },
    { "close",    (uintptr_t)&bionic_close },
    { "read",     (uintptr_t)&bionic_read },
    { "write",    (uintptr_t)&bionic_write },
    { "lseek",    (uintptr_t)&bionic_lseek },
    { "stat",     (uintptr_t)&bionic_stat },
    { "lstat",    (uintptr_t)&bionic_lstat },
    { "fstat",    (uintptr_t)&bionic_fstat },
    { "access",   (uintptr_t)&bionic_access },
    { "mkdir",    (uintptr_t)&bionic_mkdir },
    { "rmdir",    (uintptr_t)&bionic_rmdir },
    { "unlink",   (uintptr_t)&bionic_unlink },
    { "rename",   (uintptr_t)&bionic_rename },
    { "chmod",    (uintptr_t)&bionic_chmod },
    { "chdir",    (uintptr_t)&bionic_chdir },
    { "getcwd",   (uintptr_t)&bionic_getcwd },
    { "readlink", (uintptr_t)&bionic_readlink },
    { "truncate", (uintptr_t)&bionic_truncate },
    { "ftruncate",(uintptr_t)&bionic_ftruncate },
    { "fsync",    (uintptr_t)&bionic_fsync },
    { "mkstemp",  (uintptr_t)&bionic_mkstemp },
    { "utime",    (uintptr_t)&bionic_utime },
    { "fcntl",    (uintptr_t)&bionic_fcntl },
    { "flock",    (uintptr_t)&bionic_flock },
    { "opendir",  (uintptr_t)&bionic_opendir },
    { "readdir",  (uintptr_t)&bionic_readdir },
    { "closedir", (uintptr_t)&bionic_closedir },

    /* Stdio formatting */
    { "printf",    (uintptr_t)&bs_printf },
    { "vprintf",   (uintptr_t)&bs_vprintf },
    { "fprintf",   (uintptr_t)&bs_fprintf },
    { "vfprintf",  (uintptr_t)&bs_vfprintf },
    { "sprintf",   (uintptr_t)&sprintf },
    { "vsprintf",  (uintptr_t)&vsprintf },
    { "snprintf",  (uintptr_t)&snprintf },
    { "vsnprintf", (uintptr_t)&vsnprintf },
    { "vasprintf", (uintptr_t)&bionic_vasprintf },
    { "sscanf",    (uintptr_t)&sscanf },
    { "fscanf",    (uintptr_t)&bs_fscanf },
    { "puts",      (uintptr_t)&bs_puts },
    { "putchar",   (uintptr_t)&bs_putchar },
    { "perror",    (uintptr_t)&bs_perror },

    /* Strings, ctype, wchar, stdlib */
    { "memcpy",      (uintptr_t)&memcpy },
    { "memmove",     (uintptr_t)&memmove },
    { "memset",      (uintptr_t)&memset },
    { "memcmp",      (uintptr_t)&memcmp },
    { "memchr",      (uintptr_t)&memchr },
    { "memmem",      (uintptr_t)&bionic_memmem },
    { "strlen",      (uintptr_t)&strlen },
    { "strcmp",      (uintptr_t)&strcmp },
    { "strncmp",     (uintptr_t)&strncmp },
    { "strcasecmp",  (uintptr_t)&strcasecmp },
    { "strncasecmp", (uintptr_t)&strncasecmp },
    { "strcpy",      (uintptr_t)&strcpy },
    { "strncpy",     (uintptr_t)&strncpy },
    { "strlcpy",     (uintptr_t)&bionic_strlcpy },
    { "strcat",      (uintptr_t)&strcat },
    { "strchr",      (uintptr_t)&strchr },
    { "strrchr",     (uintptr_t)&strrchr },
    { "strstr",      (uintptr_t)&strstr },
    { "strcasestr",  (uintptr_t)&bionic_strcasestr },
    { "strpbrk",     (uintptr_t)&strpbrk },
    { "strtok",      (uintptr_t)&strtok },
    { "strtok_r",    (uintptr_t)&strtok_r },
    { "strdup",      (uintptr_t)&strdup },
    { "strndup",     (uintptr_t)&strndup },
    { "atoi",        (uintptr_t)&atoi },
    { "atol",        (uintptr_t)&atol },
    { "strtol",      (uintptr_t)&strtol },
    { "strtoul",     (uintptr_t)&strtoul },
    { "strtoull",    (uintptr_t)&strtoull },
    { "strtod",      (uintptr_t)&sfp_strtod },
    { "qsort",       (uintptr_t)&qsort },
    { "bsearch",     (uintptr_t)&bsearch },
    { "div",         (uintptr_t)&div },
    { "lrand48",     (uintptr_t)&bionic_lrand48 },
    { "srand48",     (uintptr_t)&bionic_srand48 },
    { "setlocale",   (uintptr_t)&setlocale },
    { "setjmp",      (uintptr_t)&setjmp },
    { "longjmp",     (uintptr_t)&longjmp },
    { "sigsetjmp",   (uintptr_t)&bs_sigsetjmp },
    { "siglongjmp",  (uintptr_t)&bs_siglongjmp },
    { "isalnum",     (uintptr_t)&isalnum },
    { "isalpha",     (uintptr_t)&isalpha },
    { "isspace",     (uintptr_t)&isspace },
    { "isxdigit",    (uintptr_t)&isxdigit },
    { "tolower",     (uintptr_t)&tolower },
    { "iswalpha",    (uintptr_t)&iswalpha },
    { "iswcntrl",    (uintptr_t)&iswcntrl },
    { "iswdigit",    (uintptr_t)&iswdigit },
    { "iswlower",    (uintptr_t)&iswlower },
    { "iswprint",    (uintptr_t)&iswprint },
    { "iswpunct",    (uintptr_t)&iswpunct },
    { "iswspace",    (uintptr_t)&iswspace },
    { "iswupper",    (uintptr_t)&iswupper },
    { "iswxdigit",   (uintptr_t)&iswxdigit },
    { "towlower",    (uintptr_t)&towlower },
    { "towupper",    (uintptr_t)&towupper },
    { "wcscmp",      (uintptr_t)&wcscmp },
    { "wcslen",      (uintptr_t)&wcslen },
    { "wcsncpy",     (uintptr_t)&wcsncpy },
    { "wmemcpy",     (uintptr_t)&wmemcpy },
    { "wmemmove",    (uintptr_t)&wmemmove },
    { "wmemset",     (uintptr_t)&wmemset },

    /* Math (ALL via pcs("aapcs") SoftFP trampolines!) */
    { "__fpclassifyf", (uintptr_t)&bionic_fpclassifyf },
    { "acos",   (uintptr_t)&sfp_acos },   { "acosf",  (uintptr_t)&sfp_acosf },
    { "asin",   (uintptr_t)&sfp_asin },   { "asinf",  (uintptr_t)&sfp_asinf },
    { "atan",   (uintptr_t)&sfp_atan },   { "atanf",  (uintptr_t)&sfp_atanf },
    { "atan2",  (uintptr_t)&sfp_atan2 },  { "atan2f", (uintptr_t)&sfp_atan2f },
    { "ceil",   (uintptr_t)&sfp_ceil },   { "ceilf",  (uintptr_t)&sfp_ceilf },
    { "cos",    (uintptr_t)&sfp_cos },    { "cosf",   (uintptr_t)&sfp_cosf },
    { "cosh",   (uintptr_t)&sfp_cosh },   { "coshf",  (uintptr_t)&sfp_coshf },
    { "exp",    (uintptr_t)&sfp_exp },    { "expf",   (uintptr_t)&sfp_expf },
    { "floor",  (uintptr_t)&sfp_floor },  { "floorf", (uintptr_t)&sfp_floorf },
    { "fmod",   (uintptr_t)&sfp_fmod },   { "fmodf",  (uintptr_t)&sfp_fmodf },
    { "frexp",  (uintptr_t)&sfp_frexp },  { "modf",   (uintptr_t)&sfp_modf },
    { "hypot",  (uintptr_t)&sfp_hypot },  { "ldexp",  (uintptr_t)&sfp_ldexp },
    { "log",    (uintptr_t)&sfp_log },    { "logf",   (uintptr_t)&sfp_logf },
    { "log10",  (uintptr_t)&sfp_log10 },  { "log10f", (uintptr_t)&sfp_log10f },
    { "pow",    (uintptr_t)&sfp_pow },    { "powf",   (uintptr_t)&sfp_powf },
    { "rint",   (uintptr_t)&sfp_rint },   { "rintf",  (uintptr_t)&sfp_rintf },
    { "round",  (uintptr_t)&sfp_round },  { "roundf", (uintptr_t)&sfp_roundf },
    { "sin",    (uintptr_t)&sfp_sin },    { "sinf",   (uintptr_t)&sfp_sinf },
    { "sinh",   (uintptr_t)&sfp_sinh },   { "sinhf",  (uintptr_t)&sfp_sinhf },
    { "sqrt",   (uintptr_t)&sfp_sqrt },   { "sqrtf",  (uintptr_t)&sfp_sqrtf },
    { "tan",    (uintptr_t)&sfp_tan },    { "tanf",   (uintptr_t)&sfp_tanf },
    { "tanh",   (uintptr_t)&sfp_tanh },   { "tanhf",  (uintptr_t)&sfp_tanhf },
    { "trunc",  (uintptr_t)&sfp_trunc },  { "truncf", (uintptr_t)&sfp_truncf },
    { "strtod", (uintptr_t)&sfp_strtod }, { "strtof", (uintptr_t)&sfp_strtof },
    { "atof",   (uintptr_t)&sfp_atof },   { "difftime", (uintptr_t)&sfp_difftime },

    /* zlib & SHA1 */
    { "crc32",        (uintptr_t)&crc32 },
    { "deflate",      (uintptr_t)&deflate },
    { "deflateEnd",   (uintptr_t)&deflateEnd },
    { "deflateInit2_",(uintptr_t)&deflateInit2_ },
    { "deflateReset", (uintptr_t)&deflateReset },
    { "inflate",      (uintptr_t)&inflate },
    { "inflateEnd",   (uintptr_t)&inflateEnd },
    { "inflateInit_", (uintptr_t)&inflateInit_ },
    { "inflateInit2_",(uintptr_t)&inflateInit2_ },
    { "inflateReset", (uintptr_t)&inflateReset },
    { "SHA1Init",     (uintptr_t)&bionic_SHA1Init },
    { "SHA1Update",   (uintptr_t)&bionic_SHA1Update },
    { "SHA1Final",    (uintptr_t)&bionic_SHA1Final },

    /* Sockets (offline stubs) */
    { "socket",       (uintptr_t)&bionic_socket },
    { "connect",      (uintptr_t)&bionic_connect },
    { "bind",         (uintptr_t)&bionic_bind },
    { "listen",       (uintptr_t)&bionic_listen },
    { "accept",       (uintptr_t)&bionic_accept },
    { "shutdown",     (uintptr_t)&bionic_shutdown },
    { "getsockname",  (uintptr_t)&bionic_getsockname },
    { "getpeername",  (uintptr_t)&bionic_getpeername },
    { "getsockopt",   (uintptr_t)&bionic_getsockopt },
    { "setsockopt",   (uintptr_t)&bionic_setsockopt },
    { "send",         (uintptr_t)&bionic_send },
    { "sendto",       (uintptr_t)&bionic_sendto },
    { "sendmsg",      (uintptr_t)&bionic_sendmsg },
    { "recv",         (uintptr_t)&bionic_recv },
    { "recvfrom",     (uintptr_t)&bionic_recvfrom },
    { "recvmsg",      (uintptr_t)&bionic_recvmsg },
    { "gethostbyname",(uintptr_t)&bionic_gethostbyname },
    { "gethostbyaddr",(uintptr_t)&bionic_gethostbyaddr },
    { "getaddrinfo",  (uintptr_t)&bionic_getaddrinfo },
    { "freeaddrinfo", (uintptr_t)&bionic_freeaddrinfo },
    { "gai_strerror", (uintptr_t)&bionic_gai_strerror },
    { "inet_addr",    (uintptr_t)&bionic_inet_addr },
    { "inet_aton",    (uintptr_t)&bionic_inet_aton },
    { "inet_ntoa",    (uintptr_t)&bionic_inet_ntoa },
    { "inet_ntop",    (uintptr_t)&bionic_inet_ntop },
    { "inet_pton",    (uintptr_t)&bionic_inet_pton },

};

const int ecd_dynlib_size = (int)sizeof(ecd_dynlib);

/* The full table: libc layer + EGL/GL (gles.c) + Android NDK (ndk.c). */
static so_default_dynlib *s_all;
static int s_all_n;

const so_default_dynlib *ecd_dynlib_all(int *size_bytes)
{
    if (!s_all) {
        int a = ecd_dynlib_size / (int)sizeof(so_default_dynlib);
        int b = ecd_gles_dynlib_size / (int)sizeof(so_default_dynlib);
        int c = ecd_ndk_dynlib_size / (int)sizeof(so_default_dynlib);
        s_all = malloc((size_t)(a + b + c) * sizeof(so_default_dynlib));
        memcpy(s_all, ecd_dynlib, (size_t)a * sizeof(so_default_dynlib));
        memcpy(s_all + a, ecd_gles_dynlib, (size_t)b * sizeof(so_default_dynlib));
        memcpy(s_all + a + b, ecd_ndk_dynlib, (size_t)c * sizeof(so_default_dynlib));
        s_all_n = a + b + c;
    }
    if (size_bytes) *size_bytes = s_all_n * (int)sizeof(so_default_dynlib);
    return s_all;
}

int dynlib_resolve_module(const so_module *mod, int default_only) {
    int size;
    const so_default_dynlib *t = ecd_dynlib_all(&size);
    return so_resolve(mod, t, size, default_only);
}

uintptr_t dynlib_lookup(const char *symbol) {
    if (!symbol) return 0;
    const so_default_dynlib *t = ecd_dynlib_all(NULL);
    for (int i = 0; i < s_all_n; i++) {
        if (strcmp(t[i].symbol, symbol) == 0) return t[i].func;
    }
    return 0;
}
