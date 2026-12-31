/*
 * No C++ name demangling on the N64. libstdc++'s demangler (~50 KB of code,
 * which on the N64 is RAM) was only linked for the messages shown when a C++
 * exception is never caught: libdragon's crash screen and the terminate
 * handler then show the raw (mangled) type name instead. Defining
 * __cxa_demangle here keeps the library's copy out of the ROM.
 */
#include <stddef.h>

char *__cxa_demangle(const char *mangled, char *buf, size_t *len, int *status)
{
    (void) mangled; (void) buf; (void) len;
    if (status) *status = -2;   /* "not a valid mangled name": callers print it as it is */
    return NULL;
}
