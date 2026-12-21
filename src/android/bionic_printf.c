/* printf/scanf family for the Android libraries.
 *
 * vitasdk's newlib is built without C99 formats: its vfprintf conversion
 * switch stops at 'x', so the 'z', 't' and 'j' length modifiers fall into
 * the default case and every argument after them shifts by one. Unity's
 * own messages use %zu (its out-of-memory report crashed in strlen on the
 * alignment value that landed in a %s). Each format is rewritten before
 * newlib sees it: on 32-bit ARM size_t and ptrdiff_t are int-sized, so
 * 'z' and 't' are dropped, and intmax_t is 64-bit, so 'j' becomes "ll".
 * Formats without those modifiers are passed through untouched. */
#include "android/bionic_printf.h"
#include "android/bionic_errno.h"
#include "platform/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FMT_BUF 1024

/* Returns fmt itself when nothing needs changing (or the rewrite would not
 * fit in buf), otherwise buf holding the rewritten format. */
const char *ecd_fix_format(const char *fmt, char *buf, size_t cap)
{
    const char *p;
    char *o = buf, *end = buf + cap - 3; /* room for "ll" + NUL */
    int changed = 0;

    if (!fmt) return "";
    for (p = fmt; *p; p++) {
        if (*p == '%' && (p[1] == 'z' || p[1] == 't' || p[1] == 'j' ||
                          strpbrk(p + 1, "ztj")))
            break;
    }
    if (!*p) return fmt;

    for (p = fmt; *p; ) {
        if (o >= end) return fmt;
        if (*p != '%') { *o++ = *p++; continue; }
        *o++ = *p++;
        if (*p == '%') { *o++ = *p++; continue; }
        /* flags, width, precision, positional '$' */
        while (*p && strchr("-+ #0'123456789.*$", *p) && o < end) *o++ = *p++;
        if (*p == 'z' || *p == 't') { p++; changed = 1; }
        else if (*p == 'j') { p++; *o++ = 'l'; *o++ = 'l'; changed = 1; }
    }
    *o = '\0';
    return changed ? buf : fmt;
}

int bionic_vsnprintf(char *str, size_t n, const char *fmt, va_list ap)
{
    char b[FMT_BUF];
    return vsnprintf(str, n, ecd_fix_format(fmt, b, sizeof(b)), ap);
}

int bionic_snprintf(char *str, size_t n, const char *fmt, ...)
{
    va_list ap; int r;
    va_start(ap, fmt);
    r = bionic_vsnprintf(str, n, fmt, ap);
    va_end(ap);
    return r;
}

int bionic_vsprintf(char *str, const char *fmt, va_list ap)
{
    char b[FMT_BUF];
    return vsprintf(str, ecd_fix_format(fmt, b, sizeof(b)), ap);
}

int bionic_sprintf(char *str, const char *fmt, ...)
{
    va_list ap; int r;
    va_start(ap, fmt);
    r = bionic_vsprintf(str, fmt, ap);
    va_end(ap);
    return r;
}

int bionic_vasprintf(char **strp, const char *fmt, va_list ap)
{
    char b[FMT_BUF];
    va_list cp;
    int n;

    fmt = ecd_fix_format(fmt, b, sizeof(b));
    va_copy(cp, ap);
    n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) return -1;
    *strp = (char *)malloc((size_t)n + 1u);
    if (!*strp) return -1;
    return vsnprintf(*strp, (size_t)n + 1u, fmt, ap);
}

static FILE *real_stream(FILE *stream)
{
    if (stream == &_bionic_sF[1]) return stdout;
    if (stream == &_bionic_sF[2]) return stderr;
    return stream;
}

int bionic_vfprintf(FILE *stream, const char *fmt, va_list ap)
{
    char b[FMT_BUF];
    return vfprintf(real_stream(stream), ecd_fix_format(fmt, b, sizeof(b)), ap);
}

int bionic_fprintf(FILE *stream, const char *fmt, ...)
{
    va_list ap; int r;
    va_start(ap, fmt);
    r = bionic_vfprintf(stream, fmt, ap);
    va_end(ap);
    return r;
}

/* printf/vprintf have no console: they go to the log. */
int bionic_vprintf(const char *fmt, va_list ap)
{
    char buf[512];
    int r = bionic_vsnprintf(buf, sizeof(buf), fmt, ap);
    LOGI("[OUT] %s", buf);
    return r;
}

int bionic_printf(const char *fmt, ...)
{
    va_list ap; int r;
    va_start(ap, fmt);
    r = bionic_vprintf(fmt, ap);
    va_end(ap);
    return r;
}

int bionic_sscanf(const char *str, const char *fmt, ...)
{
    char b[FMT_BUF];
    va_list ap; int r;
    va_start(ap, fmt);
    r = vsscanf(str, ecd_fix_format(fmt, b, sizeof(b)), ap);
    va_end(ap);
    return r;
}

int bionic_fscanf(FILE *stream, const char *fmt, ...)
{
    char b[FMT_BUF];
    va_list ap; int r;
    va_start(ap, fmt);
    r = vfscanf(real_stream(stream), ecd_fix_format(fmt, b, sizeof(b)), ap);
    va_end(ap);
    return r;
}
