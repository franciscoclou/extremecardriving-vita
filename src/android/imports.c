/* The import table. Grows one subsystem at a time (docs/PLAN.md).
 *
 * Only functions whose ABI is identical between bionic and newlib, and
 * that take or return no float, may be listed here as the newlib function
 * directly. Anything touching FILE, errno, struct stat, pthread types,
 * ctype tables, jmp_buf or locale needs a wrapper, and anything with a
 * float/double argument or result needs a SOFTFP wrapper: the Unity
 * libraries are softfp, vitasdk is hardfp. */

#include "android/imports.h"

#include <stdlib.h>
#include <string.h>

#define F(name) { #name, (uintptr_t)&name }

const so_default_dynlib ecd_dynlib[] = {
    F(memchr), F(memcmp), F(memcpy), F(memmove), F(memset),
    F(strcat), F(strchr), F(strcmp), F(strcpy), F(strcspn), F(strlen),
    F(strncat), F(strncmp), F(strncpy), F(strpbrk), F(strrchr), F(strspn),
    F(strstr),
    F(abs), F(labs),
};

const int ecd_dynlib_size = sizeof(ecd_dynlib);
