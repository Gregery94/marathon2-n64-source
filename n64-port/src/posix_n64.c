/*
 * POSIX calls Aleph One uses that newlib declares but libdragon doesn't provide.
 */
#include <errno.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>
#include <libdragon.h>

int access(const char *path, int mode)
{
	struct stat st;
	if (!path || stat(path, &st) != 0) { errno = ENOENT; return -1; }
	/* rom:/ is read-only */
	if ((mode & W_OK) && path[0] == 'r' && path[1] == 'o' && path[2] == 'm' && path[3] == ':') { errno = EROFS; return -1; }
	return 0;
}

unsigned int sleep(unsigned int seconds) { wait_ms(seconds * 1000u); return 0; }
int usleep(useconds_t us) { wait_ms((us + 999) / 1000); return 0; }

/* Launching other programs (used for "open URL" helpers) isn't possible. */
int execlp(const char *file, const char *arg, ...) { (void)file; (void)arg; errno = ENOSYS; return -1; }

/* libdragon's SD filesystem (FatFs) removes empty directories through unlink. */
#include <stdio.h>
int rmdir(const char *path) { return remove(path); }

/*
 * gettimeofday with microsecond resolution.
 *
 * libdragon's gettimeofday reports whole seconds from the RTC, and fails when
 * there is no RTC (most emulators). libstdc++ builds std::chrono's clocks on it
 * (this toolchain has no clock_gettime), and Aleph One times its 30 Hz game
 * loop with steady_clock, so a frozen or garbage clock hangs the game.
 * Linked with --wrap=gettimeofday (Makefile.n64): every caller, libstdc++
 * included, gets this instead. Time counts up from boot with the CPU counter,
 * starting at the RTC's wall-clock time when there is one.
 */
#include <sys/time.h>
int __real_gettimeofday(struct timeval *tv, void *tz);
int __wrap_gettimeofday(struct timeval *tv, void *tz)
{
	static int have_base;
	static time_t base;
	(void)tz;
	if (!have_base) {
		struct timeval rtc;
		base = (__real_gettimeofday(&rtc, NULL) == 0) ? rtc.tv_sec : 0;
		have_base = 1;
	}
	if (!tv) return 0;
	uint64_t us = get_ticks_us();
	tv->tv_sec = base + (time_t)(us / 1000000u);
	tv->tv_usec = (suseconds_t)(us % 1000000u);
	return 0;
}
