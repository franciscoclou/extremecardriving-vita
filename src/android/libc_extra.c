/* The libc/ABI imports ECDS's libraries need beyond what the Bladeslinger
 * layer covered (scripts/so_imports.py, 2026-12-20). Listed in dynlib.c.
 *
 * ABI notes (bionic vs vitasdk newlib, checked by compiling sizeof()s):
 * wchar_t, wint_t, wctype_t, time_t, timespec, timeval all match (4, 4,
 * 4, 4, 8, 8 bytes). mbstate_t does not: bionic 4 bytes, newlib 8, so
 * the restartable conversions never pass the game's state to newlib.
 */

#include "android/libc_extra.h"

#include "android/bionic_pthread.h"
#include "android/bionic_sys.h"
#include "android/logger.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#define SOFTFP __attribute__((pcs("aapcs")))

/* --- ARM EABI helpers ------------------------------------------------------
 * __aeabi_memset takes (dest, n, c): the value comes last. */
void ecd_aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void ecd_aeabi_memmove(void *d, const void *s, size_t n) { memmove(d, s, n); }
void ecd_aeabi_memset(void *d, size_t n, int c) { memset(d, c, n); }

/* Static destructors registered by the libraries: the process never
 * unloads them (exit goes straight to sceKernelExitProcess), so there is
 * nothing to run later. Same as Bladeslinger's __aeabi_atexit. */
int ecd_cxa_atexit(void (*fn)(void *), void *arg, void *dso)
{
    (void)fn; (void)arg; (void)dso;
    return 0;
}

void ecd_cxa_guard_abort(uint32_t *g)
{
    /* The initialiser threw: leave the guard unset so it is retried. */
    __atomic_store_n((uint8_t *)g, 0, __ATOMIC_RELEASE);
}

/* std::nothrow: an empty object whose address selects the nothrow new. */
const struct ecd_nothrow ecd_std_nothrow = { 0 };

/* __data_start: libmono's Boehm GC reads its address as the start of the
 * data segment to scan for roots. Bladeslinger's data_start is the same
 * kind of symbol; point both at it. */

/* --- system properties -------------------------------------------------- */
int ecd_system_property_get(const char *name, char *value)
{
    /* Unity reads ro.product.* and friends for SystemInfo; an empty value
     * (length 0) is what Android returns for an unset property. */
    if (value)
        value[0] = '\0';
    LOGV("__system_property_get(%s)", name ? name : "(null)");
    return 0;
}

long ecd_ptrace(int req, ...)
{
    (void)req;
    errno = EPERM;
    return -1;
}

/* --- pthread ---------------------------------------------------------------
 * The _np variant takes an absolute CLOCK_MONOTONIC time. Bionic's
 * clock_gettime(CLOCK_MONOTONIC) here is sceKernelGetProcessTimeWide,
 * which is also what bionic_pthread_cond_timedwait compares abstimes
 * below 10^9 s against, so the same call does the right thing. */
int ecd_pthread_cond_timedwait_monotonic_np(bionic_cond_t *cond, bionic_mutex_t *mutex,
                                            const struct timespec *abstime)
{
    return bionic_pthread_cond_timedwait(cond, mutex, abstime);
}

/* --- libm (softfp) ---------------------------------------------------------
 * bionic's isnan is a real function taking a double. */
SOFTFP int ecd_isnan(double x) { return isnan(x); }
SOFTFP float ecd_modff(float x, float *ip) { return modff(x, ip); }

/* --- strings ------------------------------------------------------------ */
char *ecd_strsep(char **sp, const char *delim) { return strsep(sp, delim); }

/* --- wide chars ----------------------------------------------------------- */
size_t ecd_mbrtowc(wchar_t *pwc, const char *s, size_t n, void *ps)
{
    static mbstate_t st;   /* never the game's 4-byte bionic state */
    (void)ps;
    return mbrtowc(pwc, s, n, &st);
}

size_t ecd_wcrtomb(char *s, wchar_t wc, void *ps)
{
    static mbstate_t st;
    (void)ps;
    return wcrtomb(s, wc, &st);
}

/* Wide stdio is only reachable through libstdc++'s wide streams, which
 * Unity does not use for files; report end of file. */
wint_t ecd_getwc(FILE *f) { (void)f; return WEOF; }
wint_t ecd_putwc(wchar_t c, FILE *f) { (void)f; return (wint_t)c; }
wint_t ecd_ungetwc(wint_t c, FILE *f) { (void)f; (void)c; return WEOF; }

/* --- I/O ---------------------------------------------------------------- */
struct bionic_iovec { void *base; size_t len; };

long ecd_writev(int fd, const struct bionic_iovec *iov, int cnt)
{
    long total = 0;
    int i;
    for (i = 0; i < cnt; i++) {
        long n = bionic_write(fd, iov[i].base, iov[i].len);
        if (n < 0)
            return total ? total : n;
        total += n;
        if ((size_t)n < iov[i].len)
            break;
    }
    return total;
}
