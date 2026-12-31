/* sdl2-n64: no window manager on a console. */
#ifndef SDL_N64_SYSWM_H
#define SDL_N64_SYSWM_H
#include "SDL.h"
typedef struct SDL_SysWMinfo { SDL_version version; int subsystem; } SDL_SysWMinfo;
static inline SDL_bool SDL_GetWindowWMInfo(SDL_Window *w, SDL_SysWMinfo *info) { (void)w; (void)info; return SDL_FALSE; }
#endif
