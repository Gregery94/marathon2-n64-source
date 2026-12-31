/* Aleph One build configuration for the N64 (replaces the autoconf config.h). */
#ifndef ALEPHONE_N64_CONFIG_H
#define ALEPHONE_N64_CONFIG_H

#define PACKAGE "alephone"
#define PACKAGE_NAME "Aleph One"
#define VERSION "n64"
#define TARGET_PLATFORM "N64 mips64"
#define A1_N64 1

/* Features that don't exist or don't fit on the N64 */
#define DISABLE_NETWORKING 1   /* no network hardware */
#undef  HAVE_OPENGL            /* software renderer only */
#undef  HAVE_STEAM
#undef  HAVE_NFD               /* no file dialogs */
#undef  HAVE_ZZIP              /* no zipped plugins */
#undef  HAVE_LIBYUV
#undef  HAVE_SDL_IMAGE         /* Marathon's own PICT images are decoded by Aleph One */
#undef  FILM_EXPORT            /* no video export */
#undef  HAVE_CURL

#define HAVE_UNISTD_H 1

/* Lua: Marathon 1 under Aleph One relies on scripts, so Lua stays in. */
#define LUA_USE_C89 1

#endif
