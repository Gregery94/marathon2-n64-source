/*
 * Turn silent aborts into readable error screens (N64 debugging aid).
 *
 * An uncaught C++ exception, typically std::bad_alloc when memory runs out,
 * ends in std::terminate → abort(), which on the N64 just stops. This
 * installs a terminate handler that shows the exception's type and message,
 * the last allocation that failed, and the large-allocation report.
 */
#include <exception>
#include <new>
#include <typeinfo>
#include <cstdio>
#include <cstdlib>
#include <cxxabi.h>
#include <malloc.h>
#include <libdragon.h>

extern "C" int memtrack_report(char *buf, int len);
extern "C" unsigned memtrack_last_failed_size(void);
extern "C" int memtrack_failure(char *buf, int len);

[[noreturn]] static void on_terminate()
{
	static char report[1024];
	memtrack_report(report, sizeof report);
	heap_stats_t hs; sys_get_heap_stats(&hs);

	const char *what = "(no exception)";
	const char *type = "";
	static char typebuf[128];
	if (std::exception_ptr ep = std::current_exception()) {
		try { std::rethrow_exception(ep); }
		catch (const std::exception &e) { what = e.what(); type = typeid(e).name(); }
		catch (...) { what = "(not a std::exception)"; }
		if (std::type_info *ti = abi::__cxa_current_exception_type()) type = ti->name();
		int status = 0;
		if (char *dem = abi::__cxa_demangle(type, nullptr, nullptr, &status)) {
			snprintf(typebuf, sizeof typebuf, "%s", dem); type = typebuf; free(dem);
		}
	}
	extern int n64_loading_collection;	// shapes.cpp: the graphics set being read (-1: none)
	static char failure[160];
	memtrack_failure(failure, sizeof failure);	// "last failed alloc: N bytes from <callers>"
	assertf(0, "Uncaught C++ exception: %s (gfx set %d)\n%s\n"
	           "heap: %d KB used, %d KB free\n%s",
	        type, n64_loading_collection, failure, hs.used / 1024, hs.free / 1024, report);
	abort();
}

namespace {
struct InstallHandlers { InstallHandlers() { std::set_terminate(on_terminate); } } install_handlers;
}
