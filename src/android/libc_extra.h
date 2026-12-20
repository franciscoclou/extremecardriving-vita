#ifndef ECD_LIBC_EXTRA_H
#define ECD_LIBC_EXTRA_H

#include "android/bionic_io.h"
#include "android/bionic_pthread.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

void ecd_aeabi_memcpy(void *d, const void *s, size_t n);
void ecd_aeabi_memmove(void *d, const void *s, size_t n);
void ecd_aeabi_memset(void *d, size_t n, int c);
int  ecd_cxa_atexit(void (*fn)(void *), void *arg, void *dso);
void ecd_cxa_guard_abort(uint32_t *g);
struct ecd_nothrow { char unused; };
extern const struct ecd_nothrow ecd_std_nothrow;
int  ecd_system_property_get(const char *name, char *value);
long ecd_ptrace(int req, ...);
int  ecd_pthread_cond_timedwait_monotonic_np(bionic_cond_t *cond, bionic_mutex_t *mutex,
                                             const struct timespec *abstime);
__attribute__((pcs("aapcs"))) int ecd_isnan(double x);
__attribute__((pcs("aapcs"))) float ecd_modff(float x, float *ip);
char *ecd_strsep(char **sp, const char *delim);
size_t ecd_mbrtowc(wchar_t *pwc, const char *s, size_t n, void *ps);
size_t ecd_wcrtomb(char *s, wchar_t wc, void *ps);
wint_t ecd_getwc(FILE *f);
wint_t ecd_putwc(wchar_t c, FILE *f);
wint_t ecd_ungetwc(wint_t c, FILE *f);
struct bionic_iovec;
void ecd_clearerr(FILE *f);
long ecd_writev(int fd, const struct bionic_iovec *iov, int cnt);

#endif /* ECD_LIBC_EXTRA_H */
