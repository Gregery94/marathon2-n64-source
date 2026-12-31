/* sdl2-n64: rename the game's main() so our entry point can set up the console first. */
#ifndef SDL_N64_MAIN_H
#define SDL_N64_MAIN_H
#include "SDL.h"
#define main SDL_main
#ifdef __cplusplus
extern "C"
#endif
int SDL_main(int argc, char *argv[]);
#endif
