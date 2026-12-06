/* O libsodium pré-compilado para MinGW chama memset_explicit (C23), que nem todo
 * runtime MinGW tem. Esta versão fraca só entra em uso se o runtime não tiver a sua. */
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
