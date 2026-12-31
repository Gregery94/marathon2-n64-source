/*
 * Logging on the N64: Aleph One's Misc/Logging.cpp writes a log file through
 * C++ streams, with per-domain thresholds read from MML. The N64 has no log
 * file to write, so this keeps the same interface and sends only errors and
 * fatal messages to libdragon's debug output (seen in an emulator's console
 * or over USB). Saves ~24 KB of code, which on the N64 is RAM.
 *
 * Licensed like Aleph One: GPL v3 or later.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include "Logging.h"

extern "C" void debugf(const char *fmt, ...);

const char *logDomain = "global";

/* include/assert.h: on to the C library's, which stops at the crash screen */
extern "C" void n64_check_failed(const char *file, int line)
{
	__assert_func(file, line, "", "check failed");
}

class N64Logger : public Logger {
public:
	void pushLogContextV(const char *, int, const char *, va_list) override {}
	void popLogContext() override {}
	void logMessageV(const char *inDomain, int inLevel, const char *inFile, int inLine, const char *inMessage, va_list inArgs) override
	{
		if (inLevel > logErrorLevel) return;   /* warnings and below: dropped */
		char buf[256];
		vsnprintf(buf, sizeof buf, inMessage, inArgs);
		debugf("[%s] %s (%s:%d)\n", inDomain ? inDomain : "", buf, inFile ? inFile : "", inLine);
	}
	void flush() override {}
};

static N64Logger sLogger;
Logger *GetCurrentLogger() { return &sLogger; }

void Logger::pushLogContext(const char *inFile, int inLine, const char *inContext, ...)
{
	va_list a; va_start(a, inContext); pushLogContextV(inFile, inLine, inContext, a); va_end(a);
}
void Logger::logMessage(const char *inDomain, int inLevel, const char *inFile, int inLine, const char *inMessage, ...)
{
	va_list a; va_start(a, inMessage); logMessageV(inDomain, inLevel, inFile, inLine, inMessage, a); va_end(a);
}
void Logger::logMessageNMT(const char *inDomain, int inLevel, const char *inFile, int inLine, const char *inMessage, ...)
{
	va_list a; va_start(a, inMessage); logMessageV(inDomain, inLevel, inFile, inLine, inMessage, a); va_end(a);
}
Logger::~Logger() {}

void setLoggingThreshhold(const char *, short) {}
void setShowLoggingLocations(const char *, bool) {}
void setFlushLoggingOutput(const char *, bool) {}
const char *loggingFileName() { return ""; }
void reset_mml_logging() {}
void parse_mml_logging(const InfoTree &) {}
