/* The prebuilt MinGW libsodium calls memset_explicit (C23), which not every
 * MinGW runtime has. This weak version is only used when the runtime has none. */
#include <stddef.h>

#if defined(_WIN32) && defined(__GNUC__)
__attribute__((weak)) void *memset_explicit(void *s, int c, size_t n)
{
    volatile unsigned char *p = (volatile unsigned char *)s;
    while (n--) *p++ = (unsigned char)c;
    return s;
}
#else
typedef int tc_compat_unused;
#endif
