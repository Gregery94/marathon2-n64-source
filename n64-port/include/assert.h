/*
 * assert() for the N64 build, found before the C library's. That one stores
 * every condition's text and the whole signature of the function it's in: some
 * 40 KB with Aleph One's own checks (CSeries/csalerts.h), which on the N64 is
 * RAM. The checks are all still made; a failed one shows its file and line only.
 *
 * No include guard: like the C library's, each #include sets assert() again.
 */
#undef assert
#ifdef NDEBUG
#define assert(e) ((void) 0)
#else
#define assert(e) ((e) ? (void) 0 : n64_check_failed(__FILE_NAME__, __LINE__))
#endif

#ifdef __cplusplus
extern "C" {
#endif
void n64_check_failed(const char *file, int line) __attribute__((noreturn));	/* src/logging_n64.cpp */
/* the C library's: its own headers use it */
void __assert(const char *, int, const char *) __attribute__((noreturn));
void __assert_func(const char *, int, const char *, const char *) __attribute__((noreturn));
#ifdef __cplusplus
}
#endif

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif
