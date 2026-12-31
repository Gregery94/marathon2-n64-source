/*
 * Force-included into every C++ file of the N64 build (see Makefile.n64).
 *
 * libdragon's C++ library is built without gthreads, so <mutex> provides
 * lock_guard/unique_lock but not std::mutex itself. Aleph One runs
 * single-threaded on the N64, so no-op mutexes are correct here.
 */
#ifndef ALEPHONE_N64_COMPAT_H
#define ALEPHONE_N64_COMPAT_H
/* The game's own timing (the debug overlay's timers, the profiling scopes):
 * a cheap microsecond clock, n64_ticks_us (sdl2-n64), in place of libdragon's
 * get_ticks_us, which disables interrupts and does 64-bit arithmetic: called
 * hundreds of times a frame (around every polygon drawn), it cost ~1 ms. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint64_t n64_ticks_us(void);
extern int n64_prof_fine;   /* the overlay at its full level: the fine-grained timers run */
void n64_prof_frame(void);
#ifdef __cplusplus
}
#endif
#define get_ticks_us n64_ticks_us
/* for the timers hit many times a frame: 0 (so every difference is 0) unless the overlay shows them */
#ifdef __cplusplus
static inline uint32_t n64_fine_us(void) { return n64_prof_fine ? (uint32_t) n64_ticks_us() : 0u; }
#endif

#ifdef __cplusplus
#include <mutex>
#if !defined(_GLIBCXX_HAS_GTHREADS)
namespace std {
struct mutex {
    constexpr mutex() noexcept = default;
    mutex(const mutex &) = delete;
    mutex &operator=(const mutex &) = delete;
    void lock() {}
    bool try_lock() { return true; }
    void unlock() {}
};
struct recursive_mutex : mutex {};
struct timed_mutex : mutex {};
}
#endif

/* No symbolic links on the N64's filesystems, so lstat is stat. */
#include <sys/stat.h>
static inline int lstat(const char *path, struct stat *st) { return stat(path, st); }
#endif
#endif
