#ifndef ECD_BIONIC_PRINTF_H
#define ECD_BIONIC_PRINTF_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

/* Rewrites C99 length modifiers newlib lacks (z, t, j); see the .c. */
const char *ecd_fix_format(const char *fmt, char *buf, size_t cap);

int bionic_printf(const char *fmt, ...);
int bionic_vprintf(const char *fmt, va_list ap);
int bionic_fprintf(FILE *stream, const char *fmt, ...);
int bionic_vfprintf(FILE *stream, const char *fmt, va_list ap);
int bionic_sprintf(char *str, const char *fmt, ...);
int bionic_vsprintf(char *str, const char *fmt, va_list ap);
int bionic_snprintf(char *str, size_t n, const char *fmt, ...);
int bionic_vsnprintf(char *str, size_t n, const char *fmt, va_list ap);
int bionic_vasprintf(char **strp, const char *fmt, va_list ap);
int bionic_sscanf(const char *str, const char *fmt, ...);
int bionic_fscanf(FILE *stream, const char *fmt, ...);

#endif
