/* sdl2-n64: SDL_image stand-in. Marathon's own images are PICT resources that
 * Aleph One decodes itself; PNG/JPEG loading (plugins, HD textures) is not needed. */
#ifndef SDL_N64_IMAGE_H
#define SDL_N64_IMAGE_H
#include "SDL.h"
#ifdef __cplusplus
extern "C" {
#endif
#define IMG_INIT_JPG 1
#define IMG_INIT_PNG 2
static inline int IMG_Init(int flags) { (void)flags; return 0; }
static inline void IMG_Quit(void) {}
static inline SDL_Surface *IMG_Load_RW(SDL_RWops *src, int freesrc) { if (freesrc && src) SDL_RWclose(src); return NULL; }
static inline SDL_Surface *IMG_LoadTyped_RW(SDL_RWops *src, int freesrc, const char *type) { (void)type; return IMG_Load_RW(src, freesrc); }
static inline SDL_Surface *IMG_Load(const char *file) { (void)file; return NULL; }
static inline SDL_Surface *IMG_ReadXPMFromArray(char **xpm) { (void)xpm; return NULL; }
static inline int IMG_SavePNG(SDL_Surface *s, const char *file) { (void)s; (void)file; return -1; }
static inline int IMG_SavePNG_RW(SDL_Surface *s, SDL_RWops *dst, int freedst) { (void)s; if (freedst && dst) SDL_RWclose(dst); return -1; }
#define IMG_GetError SDL_GetError
#ifdef __cplusplus
}
#endif
#endif
