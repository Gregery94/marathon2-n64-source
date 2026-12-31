/* sdl2-n64: SDL_ttf API used by Aleph One, implemented in src/ttf_n64.c with
 * pre-baked bitmap fonts (see tools/bake_fonts.py) instead of FreeType. */
#ifndef SDL_N64_TTF_H
#define SDL_N64_TTF_H
#include "SDL.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct _TTF_Font TTF_Font;
#define TTF_STYLE_NORMAL 0
#define TTF_STYLE_BOLD 1
#define TTF_STYLE_ITALIC 2
#define TTF_STYLE_UNDERLINE 4
#define TTF_HINTING_NORMAL 0
#define TTF_HINTING_LIGHT 1
#define TTF_HINTING_MONO 2
#define TTF_HINTING_NONE 3
int  TTF_Init(void);
void TTF_Quit(void);
int  TTF_WasInit(void);
#define TTF_GetError SDL_GetError
TTF_Font *TTF_OpenFontRW(SDL_RWops *src, int freesrc, int ptsize);
TTF_Font *TTF_OpenFont(const char *file, int ptsize);
void TTF_CloseFont(TTF_Font *f);
void TTF_SetFontStyle(TTF_Font *f, int style);
int  TTF_GetFontStyle(const TTF_Font *f);
void TTF_SetFontHinting(TTF_Font *f, int hinting);
int  TTF_FontHeight(const TTF_Font *f);
int  TTF_FontAscent(const TTF_Font *f);
int  TTF_FontDescent(const TTF_Font *f);
int  TTF_FontLineSkip(const TTF_Font *f);
int  TTF_GlyphMetrics(TTF_Font *f, Uint16 ch, int *minx, int *maxx, int *miny, int *maxy, int *advance);
int  TTF_SizeText(TTF_Font *f, const char *text, int *w, int *h);
int  TTF_SizeUTF8(TTF_Font *f, const char *text, int *w, int *h);
int  TTF_SizeUNICODE(TTF_Font *f, const Uint16 *text, int *w, int *h);
SDL_Surface *TTF_RenderUTF8_Blended(TTF_Font *f, const char *text, SDL_Color fg);
SDL_Surface *TTF_RenderUTF8_Solid(TTF_Font *f, const char *text, SDL_Color fg);
SDL_Surface *TTF_RenderUNICODE_Blended(TTF_Font *f, const Uint16 *text, SDL_Color fg);
SDL_Surface *TTF_RenderUNICODE_Solid(TTF_Font *f, const Uint16 *text, SDL_Color fg);
#ifdef __cplusplus
}
#endif
#endif
