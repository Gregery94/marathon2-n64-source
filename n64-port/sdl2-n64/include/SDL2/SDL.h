/*
 * sdl2-n64: a minimal SDL2 subset for building Aleph One against libdragon.
 *
 * Only the parts of the SDL2 API that Aleph One actually calls are provided.
 * Software surfaces, RWops, events, timers and the game-controller API are
 * real; windows/renderers/textures are thin wrappers around libdragon's
 * display; audio, threads and mutexes are single-threaded stand-ins.
 *
 * Scancodes and keycodes: copy SDL_scancode.h and SDL_keycode.h unchanged
 * from the SDL2 source tree (zlib licence) into this folder. They are plain
 * enums with no dependencies, and Aleph One refers to many of their names.
 */
#ifndef SDL_N64_SDL_H
#define SDL_N64_SDL_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- basic types ---------- */
typedef uint8_t  Uint8;   typedef int8_t  Sint8;
typedef uint16_t Uint16;  typedef int16_t Sint16;
/* plain int, not int32_t: in libdragon's ABI int32_t is long, and Aleph One
 * overloads on int32/uint16 in ways that need int32 to be int */
typedef unsigned int Uint32; typedef int Sint32;
typedef uint64_t Uint64;  typedef int64_t Sint64;
typedef enum { SDL_FALSE = 0, SDL_TRUE = 1 } SDL_bool;

#define SDL_VERSION(x) do { (x)->major = 2; (x)->minor = 0; (x)->patch = 22; } while (0)
typedef struct SDL_version { Uint8 major, minor, patch; } SDL_version;
#define SDL_MAJOR_VERSION 2
#define SDL_MINOR_VERSION 0
#define SDL_PATCHLEVEL 22
#define SDL_VERSIONNUM(X, Y, Z) ((X) * 1000 + (Y) * 100 + (Z))
#define SDL_COMPILEDVERSION SDL_VERSIONNUM(SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL)
#define SDL_VERSION_ATLEAST(X, Y, Z) (SDL_COMPILEDVERSION >= SDL_VERSIONNUM(X, Y, Z))

#define SDL_INIT_TIMER          0x0001u
#define SDL_INIT_AUDIO          0x0010u
#define SDL_INIT_VIDEO          0x0020u
#define SDL_INIT_JOYSTICK       0x0200u
#define SDL_INIT_GAMECONTROLLER 0x2000u
#define SDL_INIT_NOPARACHUTE    0x100000u

int  SDL_Init(Uint32 flags);
void SDL_Quit(void);
const char *SDL_GetError(void);
int  SDL_SetError(const char *fmt, ...);
SDL_bool SDL_SetHint(const char *name, const char *value);
int  SDL_setenv(const char *name, const char *value, int overwrite);
#define SDL_free free
#define SDL_malloc malloc
#define SDL_HINT_RENDER_DRIVER "SDL_RENDER_DRIVER"
#define SDL_HINT_RENDER_SCALE_QUALITY "SDL_RENDER_SCALE_QUALITY"
#define SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS "SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS"
#define SDL_HINT_MOUSE_RELATIVE_MODE_WARP "SDL_MOUSE_RELATIVE_MODE_WARP"

/* ---------- timer ---------- */
Uint32 SDL_GetTicks(void);
Uint64 SDL_GetPerformanceCounter(void);
Uint64 SDL_GetPerformanceFrequency(void);
void   SDL_Delay(Uint32 ms);

/* ---------- threads (single-threaded stand-ins) ---------- */
typedef struct SDL_mutex { int locked; } SDL_mutex;
typedef struct SDL_semaphore { Uint32 value; } SDL_sem;
typedef struct SDL_Thread SDL_Thread;
typedef int (*SDL_ThreadFunction)(void *data);
SDL_mutex *SDL_CreateMutex(void);
void SDL_DestroyMutex(SDL_mutex *m);
int  SDL_LockMutex(SDL_mutex *m);
int  SDL_UnlockMutex(SDL_mutex *m);
SDL_sem *SDL_CreateSemaphore(Uint32 initial);
void SDL_DestroySemaphore(SDL_sem *s);
int  SDL_SemWait(SDL_sem *s);
int  SDL_SemPost(SDL_sem *s);
SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data);
void SDL_WaitThread(SDL_Thread *t, int *status);

/* ---------- RWops ---------- */
#define RW_SEEK_SET 0
#define RW_SEEK_CUR 1
#define RW_SEEK_END 2
typedef struct SDL_RWops {
    Sint64 (*size)(struct SDL_RWops *ctx);
    Sint64 (*seek)(struct SDL_RWops *ctx, Sint64 offset, int whence);
    size_t (*read)(struct SDL_RWops *ctx, void *ptr, size_t size, size_t maxnum);
    size_t (*write)(struct SDL_RWops *ctx, const void *ptr, size_t size, size_t num);
    int    (*close)(struct SDL_RWops *ctx);
    Uint32 type;
    union {
        struct { void *fp; int autoclose; } stdio;
        struct { Uint8 *base, *here, *stop; } mem;
        struct { void *data1, *data2; } unknown;
    } hidden;
} SDL_RWops;

SDL_RWops *SDL_RWFromFile(const char *file, const char *mode);
SDL_RWops *SDL_RWFromMem(void *mem, int size);
SDL_RWops *SDL_RWFromConstMem(const void *mem, int size);
SDL_RWops *SDL_AllocRW(void);
void       SDL_FreeRW(SDL_RWops *ctx);
#define SDL_RWsize(ctx)          (ctx)->size(ctx)
#define SDL_RWseek(ctx, o, w)    (ctx)->seek(ctx, o, w)
#define SDL_RWtell(ctx)          (ctx)->seek(ctx, 0, RW_SEEK_CUR)
#define SDL_RWread(ctx, p, s, n) (ctx)->read(ctx, p, s, n)
#define SDL_RWwrite(ctx, p, s, n) (ctx)->write(ctx, p, s, n)
#define SDL_RWclose(ctx)         (ctx)->close(ctx)
Uint16 SDL_ReadBE16(SDL_RWops *src);
Uint32 SDL_ReadBE32(SDL_RWops *src);
Uint64 SDL_ReadBE64(SDL_RWops *src);
Uint16 SDL_ReadLE16(SDL_RWops *src);
Uint32 SDL_ReadLE32(SDL_RWops *src);
size_t SDL_WriteBE16(SDL_RWops *dst, Uint16 v);
size_t SDL_WriteBE32(SDL_RWops *dst, Uint32 v);
size_t SDL_WriteLE16(SDL_RWops *dst, Uint16 v);
size_t SDL_WriteLE32(SDL_RWops *dst, Uint32 v);
Uint8  SDL_ReadU8(SDL_RWops *src);
size_t SDL_WriteU8(SDL_RWops *dst, Uint8 v);

/* ---------- pixels & surfaces ---------- */
typedef struct SDL_Rect  { int x, y, w, h; } SDL_Rect;
typedef struct SDL_Point { int x, y; } SDL_Point;
typedef struct SDL_Color { Uint8 r, g, b, a; } SDL_Color;
typedef struct SDL_Palette { int ncolors; SDL_Color *colors; Uint32 version; int refcount; } SDL_Palette;
typedef struct SDL_PixelFormat {
    Uint32 format;
    SDL_Palette *palette;
    Uint8 BitsPerPixel, BytesPerPixel;
    Uint8 padding[2];
    Uint32 Rmask, Gmask, Bmask, Amask;
    Uint8 Rloss, Gloss, Bloss, Aloss;
    Uint8 Rshift, Gshift, Bshift, Ashift;
    int refcount;
    struct SDL_PixelFormat *next;
} SDL_PixelFormat;

#define SDL_SWSURFACE   0
#define SDL_PREALLOC    0x00000001u
#define SDL_RLEACCEL    0x00000002u
#define SDL_DONTFREE    0x00000004u
#define SDL_MUSTLOCK(s) (((s)->flags & SDL_RLEACCEL) != 0)
#define SDL_ALPHA_OPAQUE 255
#define SDL_ALPHA_TRANSPARENT 0

typedef enum { SDL_BLENDMODE_NONE = 0, SDL_BLENDMODE_BLEND = 1, SDL_BLENDMODE_ADD = 2, SDL_BLENDMODE_MOD = 4 } SDL_BlendMode;

typedef struct SDL_Surface {
    Uint32 flags;
    SDL_PixelFormat *format;
    int w, h;
    int pitch;
    void *pixels;
    void *userdata;
    int locked;
    void *list_blitmap;
    SDL_Rect clip_rect;
    void *map;
    int refcount;
    /* sdl2-n64 private */
    Uint32 colorkey; int has_colorkey; Uint8 alpha_mod; SDL_BlendMode blend;
} SDL_Surface;

#define SDL_PIXELFORMAT_UNKNOWN   0u
#define SDL_PIXELFORMAT_INDEX8    0x13000801u
#define SDL_PIXELFORMAT_RGBA5551  0x15441002u
#define SDL_PIXELFORMAT_RGB565    0x15151002u
#define SDL_PIXELFORMAT_ARGB8888  0x16362004u
#define SDL_PIXELFORMAT_RGBA8888  0x16462004u
#define SDL_PIXELFORMAT_BGRA8888  0x16862004u

SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int w, int h, int depth, Uint32 Rm, Uint32 Gm, Uint32 Bm, Uint32 Am);
SDL_Surface *SDL_CreateRGBSurfaceFrom(void *pixels, int w, int h, int depth, int pitch, Uint32 Rm, Uint32 Gm, Uint32 Bm, Uint32 Am);
SDL_Surface *SDL_CreateRGBSurfaceWithFormat(Uint32 flags, int w, int h, int depth, Uint32 format);
void SDL_FreeSurface(SDL_Surface *s);
int  SDL_LockSurface(SDL_Surface *s);
void SDL_UnlockSurface(SDL_Surface *s);
SDL_PixelFormat *SDL_AllocFormat(Uint32 pixel_format);
void SDL_FreeFormat(SDL_PixelFormat *f);
SDL_Surface *SDL_ConvertSurface(SDL_Surface *src, const SDL_PixelFormat *fmt, Uint32 flags);
SDL_Surface *SDL_ConvertSurfaceFormat(SDL_Surface *src, Uint32 pixel_format, Uint32 flags);
Uint32 SDL_MapRGB(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b);
Uint32 SDL_MapRGBA(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b, Uint8 a);
void SDL_GetRGB(Uint32 pixel, const SDL_PixelFormat *f, Uint8 *r, Uint8 *g, Uint8 *b);
void SDL_GetRGBA(Uint32 pixel, const SDL_PixelFormat *f, Uint8 *r, Uint8 *g, Uint8 *b, Uint8 *a);
int  SDL_SetPaletteColors(SDL_Palette *p, const SDL_Color *colors, int first, int n);
int  SDL_SetSurfacePalette(SDL_Surface *s, SDL_Palette *p);
int  SDL_FillRect(SDL_Surface *dst, const SDL_Rect *rect, Uint32 color);
int  SDL_UpperBlit(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect);
#define SDL_BlitSurface SDL_UpperBlit
int  SDL_SoftStretch(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, const SDL_Rect *dstrect);
int  SDL_SoftStretchLinear(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, const SDL_Rect *dstrect);
int  SDL_BlitScaled(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect);
int  sdl_n64_blit_smooth(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, const SDL_Rect *dstrect); /* N64: box-filtered scale */
int  SDL_SetColorKey(SDL_Surface *s, int flag, Uint32 key);
int  SDL_SetSurfaceAlphaMod(SDL_Surface *s, Uint8 alpha);
int  SDL_SetSurfaceBlendMode(SDL_Surface *s, SDL_BlendMode mode);
int  SDL_SetSurfaceRLE(SDL_Surface *s, int flag);
SDL_bool SDL_SetClipRect(SDL_Surface *s, const SDL_Rect *r);
SDL_Surface *SDL_LoadBMP_RW(SDL_RWops *src, int freesrc);
int  SDL_SaveBMP_RW(SDL_Surface *s, SDL_RWops *dst, int freedst);
#define SDL_LoadBMP(file) SDL_LoadBMP_RW(SDL_RWFromFile(file, "rb"), 1)
#define SDL_SaveBMP(s, file) SDL_SaveBMP_RW(s, SDL_RWFromFile(file, "wb"), 1)

/* ---------- video (backed by libdragon display) ---------- */
typedef struct SDL_Window SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture SDL_Texture;
typedef struct SDL_DisplayMode { Uint32 format; int w, h, refresh_rate; void *driverdata; } SDL_DisplayMode;
#define SDL_WINDOWPOS_CENTERED 0x2FFF0000
#define SDL_WINDOWPOS_UNDEFINED 0x1FFF0000
#define SDL_WINDOW_FULLSCREEN 0x00000001u
#define SDL_WINDOW_OPENGL 0x00000002u
#define SDL_WINDOW_SHOWN 0x00000004u
#define SDL_WINDOW_RESIZABLE 0x00000020u
#define SDL_WINDOW_INPUT_FOCUS 0x00000200u
#define SDL_WINDOW_ALLOW_HIGHDPI 0x00002000u
#define SDL_WINDOW_FULLSCREEN_DESKTOP (SDL_WINDOW_FULLSCREEN | 0x00001000u)
#define SDL_RENDERER_SOFTWARE 1u
#define SDL_RENDERER_ACCELERATED 2u
#define SDL_RENDERER_PRESENTVSYNC 4u
#define SDL_TEXTUREACCESS_STATIC 0
#define SDL_TEXTUREACCESS_STREAMING 1

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags);
void SDL_DestroyWindow(SDL_Window *w);
void SDL_GetWindowSize(SDL_Window *w, int *width, int *height);
void SDL_SetWindowSize(SDL_Window *w, int width, int height);
void SDL_SetWindowPosition(SDL_Window *w, int x, int y);
void SDL_SetWindowTitle(SDL_Window *w, const char *title);
int  SDL_SetWindowFullscreen(SDL_Window *w, Uint32 flags);
Uint32 SDL_GetWindowFlags(SDL_Window *w);
Uint32 SDL_GetWindowID(SDL_Window *w);
SDL_Window *SDL_GetWindowFromID(Uint32 id);
void SDL_RaiseWindow(SDL_Window *w);
void SDL_ShowWindow(SDL_Window *w);
void SDL_HideWindow(SDL_Window *w);
SDL_Surface *SDL_GetWindowSurface(SDL_Window *w);
int  SDL_UpdateWindowSurface(SDL_Window *w);
int  SDL_GetDesktopDisplayMode(int displayIndex, SDL_DisplayMode *mode);
int  SDL_GetNumVideoDisplays(void);
SDL_Renderer *SDL_CreateRenderer(SDL_Window *w, int index, Uint32 flags);
void SDL_DestroyRenderer(SDL_Renderer *r);
int  SDL_RenderSetLogicalSize(SDL_Renderer *r, int w, int h);
void SDL_RenderGetLogicalSize(SDL_Renderer *r, int *w, int *h);
int  SDL_GetRendererOutputSize(SDL_Renderer *r, int *w, int *h);
int  SDL_RenderClear(SDL_Renderer *r);
int  SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst);
void SDL_RenderPresent(SDL_Renderer *r);
int  SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca);
SDL_Texture *SDL_CreateTexture(SDL_Renderer *r, Uint32 format, int access, int w, int h);
void SDL_DestroyTexture(SDL_Texture *t);
int  SDL_UpdateTexture(SDL_Texture *t, const SDL_Rect *rect, const void *pixels, int pitch);
int  SDL_QueryTexture(SDL_Texture *t, Uint32 *format, int *access, int *w, int *h);
int  SDL_ShowCursor(int toggle);
int  SDL_SetRelativeMouseMode(SDL_bool enabled);
void SDL_WarpMouseInWindow(SDL_Window *w, int x, int y);
Uint32 SDL_GetMouseState(int *x, int *y);
#define SDL_BUTTON(X) (1u << ((X) - 1))
#define SDL_BUTTON_LEFT 1
#define SDL_BUTTON_MIDDLE 2
#define SDL_BUTTON_RIGHT 3
#define SDL_MESSAGEBOX_ERROR 0x10u
#define SDL_MESSAGEBOX_WARNING 0x20u
#define SDL_MESSAGEBOX_INFORMATION 0x40u
/* OpenGL: not available. Aleph One falls back to the software renderer. */
typedef void *SDL_GLContext;
typedef enum {
    SDL_GL_RED_SIZE, SDL_GL_GREEN_SIZE, SDL_GL_BLUE_SIZE, SDL_GL_ALPHA_SIZE, SDL_GL_BUFFER_SIZE,
    SDL_GL_DOUBLEBUFFER, SDL_GL_DEPTH_SIZE, SDL_GL_STENCIL_SIZE, SDL_GL_ACCUM_RED_SIZE,
    SDL_GL_ACCUM_GREEN_SIZE, SDL_GL_ACCUM_BLUE_SIZE, SDL_GL_ACCUM_ALPHA_SIZE, SDL_GL_STEREO,
    SDL_GL_MULTISAMPLEBUFFERS, SDL_GL_MULTISAMPLESAMPLES, SDL_GL_ACCELERATED_VISUAL,
    SDL_GL_RETAINED_BACKING, SDL_GL_CONTEXT_MAJOR_VERSION, SDL_GL_CONTEXT_MINOR_VERSION,
    SDL_GL_CONTEXT_EGL, SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_PROFILE_MASK,
    SDL_GL_SHARE_WITH_CURRENT_CONTEXT, SDL_GL_FRAMEBUFFER_SRGB_CAPABLE
} SDL_GLattr;
#define SDL_GL_CONTEXT_PROFILE_CORE 1
#define SDL_GL_CONTEXT_PROFILE_COMPATIBILITY 2
static inline int SDL_GL_SetAttribute(SDL_GLattr a, int v) { (void)a; (void)v; return -1; }
static inline int SDL_GL_GetAttribute(SDL_GLattr a, int *v) { (void)a; if (v) *v = 0; return -1; }
static inline SDL_GLContext SDL_GL_CreateContext(SDL_Window *w) { (void)w; return NULL; }
static inline void SDL_GL_DeleteContext(SDL_GLContext c) { (void)c; }
static inline int SDL_GL_MakeCurrent(SDL_Window *w, SDL_GLContext c) { (void)w; (void)c; return -1; }
static inline int SDL_GL_SetSwapInterval(int i) { (void)i; return -1; }
static inline void SDL_GL_SwapWindow(SDL_Window *w) { (void)w; }
static inline void SDL_GL_GetDrawableSize(SDL_Window *w, int *x, int *y) { SDL_GetWindowSize(w, x, y); }
static inline SDL_bool SDL_GL_ExtensionSupported(const char *e) { (void)e; return SDL_FALSE; }

int SDL_ShowSimpleMessageBox(Uint32 flags, const char *title, const char *message, SDL_Window *w);

/* ---------- keyboard ---------- */
#include "SDL_scancode.h"
#include "SDL_keycode.h"
typedef struct SDL_Keysym { SDL_Scancode scancode; SDL_Keycode sym; Uint16 mod; Uint32 unused; } SDL_Keysym;
const Uint8 *SDL_GetKeyboardState(int *numkeys);
SDL_Keymod SDL_GetModState(void);
void SDL_SetModState(SDL_Keymod mod);
SDL_Scancode SDL_GetScancodeFromKey(SDL_Keycode key);
SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode sc);
const char *SDL_GetScancodeName(SDL_Scancode sc);
const char *SDL_GetKeyName(SDL_Keycode key);
SDL_Keycode SDL_GetKeyFromName(const char *name);
void SDL_StartTextInput(void);
void SDL_StopTextInput(void);
SDL_bool SDL_IsTextInputActive(void);

/* ---------- joystick / game controller (N64 pads) ---------- */
typedef struct SDL_Joystick SDL_Joystick;
typedef struct SDL_GameController SDL_GameController;
typedef Sint32 SDL_JoystickID;
typedef struct SDL_JoystickGUID { Uint8 data[16]; } SDL_JoystickGUID;
typedef enum {
    SDL_CONTROLLER_AXIS_INVALID = -1,
    SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY,
    SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY,
    SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT,
    SDL_CONTROLLER_AXIS_MAX
} SDL_GameControllerAxis;
typedef enum {
    SDL_CONTROLLER_BUTTON_INVALID = -1,
    SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y,
    SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_GUIDE, SDL_CONTROLLER_BUTTON_START,
    SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
    SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
    SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN,
    SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
    SDL_CONTROLLER_BUTTON_MISC1, SDL_CONTROLLER_BUTTON_PADDLE1, SDL_CONTROLLER_BUTTON_PADDLE2,
    SDL_CONTROLLER_BUTTON_PADDLE3, SDL_CONTROLLER_BUTTON_PADDLE4, SDL_CONTROLLER_BUTTON_TOUCHPAD,
    SDL_CONTROLLER_BUTTON_MAX
} SDL_GameControllerButton;
int  SDL_NumJoysticks(void);
SDL_Joystick *SDL_JoystickOpen(int device_index);
const char *SDL_JoystickName(SDL_Joystick *j);
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick *j);
SDL_JoystickGUID SDL_JoystickGetGUID(SDL_Joystick *j);
void SDL_JoystickGetGUIDString(SDL_JoystickGUID guid, char *out, int cb);
SDL_bool SDL_IsGameController(int device_index);
SDL_GameController *SDL_GameControllerOpen(int device_index);
void SDL_GameControllerClose(SDL_GameController *c);
SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController *c);
int  SDL_GameControllerEventState(int state);
Sint16 SDL_GameControllerGetAxis(SDL_GameController *c, SDL_GameControllerAxis axis);
Uint8  SDL_GameControllerGetButton(SDL_GameController *c, SDL_GameControllerButton button);

/* ---------- events ---------- */
typedef enum {
    SDL_FIRSTEVENT = 0,
    SDL_QUIT = 0x100,
    SDL_WINDOWEVENT = 0x200, SDL_SYSWMEVENT,
    SDL_KEYDOWN = 0x300, SDL_KEYUP, SDL_TEXTEDITING, SDL_TEXTINPUT,
    SDL_MOUSEMOTION = 0x400, SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP, SDL_MOUSEWHEEL,
    SDL_JOYAXISMOTION = 0x600, SDL_JOYBALLMOTION, SDL_JOYHATMOTION, SDL_JOYBUTTONDOWN, SDL_JOYBUTTONUP,
    SDL_JOYDEVICEADDED, SDL_JOYDEVICEREMOVED,
    SDL_CONTROLLERAXISMOTION = 0x650, SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP,
    SDL_CONTROLLERDEVICEADDED, SDL_CONTROLLERDEVICEREMOVED, SDL_CONTROLLERDEVICEREMAPPED,
    SDL_DROPFILE = 0x1000,
    SDL_USEREVENT = 0x8000,
    SDL_LASTEVENT = 0xFFFF
} SDL_EventType;
typedef enum {
    SDL_WINDOWEVENT_NONE, SDL_WINDOWEVENT_SHOWN, SDL_WINDOWEVENT_HIDDEN, SDL_WINDOWEVENT_EXPOSED,
    SDL_WINDOWEVENT_MOVED, SDL_WINDOWEVENT_RESIZED, SDL_WINDOWEVENT_SIZE_CHANGED,
    SDL_WINDOWEVENT_MINIMIZED, SDL_WINDOWEVENT_MAXIMIZED, SDL_WINDOWEVENT_RESTORED,
    SDL_WINDOWEVENT_ENTER, SDL_WINDOWEVENT_LEAVE, SDL_WINDOWEVENT_FOCUS_GAINED,
    SDL_WINDOWEVENT_FOCUS_LOST, SDL_WINDOWEVENT_CLOSE
} SDL_WindowEventID;
#define SDL_RELEASED 0
#define SDL_PRESSED 1
#define SDL_QUERY -1
#define SDL_IGNORE 0
#define SDL_DISABLE 0
#define SDL_ENABLE 1
#define SDL_TEXTINPUTEVENT_TEXT_SIZE 32

typedef struct { Uint32 type, timestamp, windowID; Uint8 event, p1, p2, p3; Sint32 data1, data2; } SDL_WindowEvent;
typedef struct { Uint32 type, timestamp, windowID; Uint8 state, repeat, p2, p3; SDL_Keysym keysym; } SDL_KeyboardEvent;
typedef struct { Uint32 type, timestamp, windowID; char text[SDL_TEXTINPUTEVENT_TEXT_SIZE]; } SDL_TextInputEvent;
typedef struct { Uint32 type, timestamp, windowID, which, state; Sint32 x, y, xrel, yrel; } SDL_MouseMotionEvent;
typedef struct { Uint32 type, timestamp, windowID, which; Uint8 button, state, clicks, p1; Sint32 x, y; } SDL_MouseButtonEvent;
typedef struct { Uint32 type, timestamp, windowID, which; Sint32 x, y; Uint32 direction; float preciseX, preciseY; } SDL_MouseWheelEvent;
typedef struct { Uint32 type, timestamp; SDL_JoystickID which; Uint8 axis, p1, p2, p3; Sint16 value; Uint16 p4; } SDL_ControllerAxisEvent;
typedef struct { Uint32 type, timestamp; SDL_JoystickID which; Uint8 button, state, p1, p2; } SDL_ControllerButtonEvent;
typedef struct { Uint32 type, timestamp; Sint32 which; } SDL_JoyDeviceEvent;
typedef struct { Uint32 type, timestamp; Sint32 which; } SDL_ControllerDeviceEvent;
typedef struct { Uint32 type, timestamp; char *file; Uint32 windowID; } SDL_DropEvent;
typedef struct { Uint32 type, timestamp; } SDL_QuitEvent;
typedef struct { Uint32 type, timestamp, windowID; Sint32 code; void *data1, *data2; } SDL_UserEvent;

typedef union SDL_Event {
    Uint32 type;
    SDL_WindowEvent window;
    SDL_KeyboardEvent key;
    SDL_TextInputEvent text;
    SDL_MouseMotionEvent motion;
    SDL_MouseButtonEvent button;
    SDL_MouseWheelEvent wheel;
    SDL_ControllerAxisEvent caxis;
    SDL_ControllerButtonEvent cbutton;
    SDL_JoyDeviceEvent jdevice;
    SDL_ControllerDeviceEvent cdevice;
    SDL_DropEvent drop;
    SDL_QuitEvent quit;
    SDL_UserEvent user;
    Uint8 padding[56];
} SDL_Event;

typedef enum { SDL_MOUSEWHEEL_NORMAL, SDL_MOUSEWHEEL_FLIPPED } SDL_MouseWheelDirection;
typedef int (*SDL_EventFilter)(void *userdata, SDL_Event *event);
void SDL_PumpEvents(void);
int  SDL_PollEvent(SDL_Event *event);
int  SDL_WaitEventTimeout(SDL_Event *event, int timeout);
int  SDL_PushEvent(SDL_Event *event);
void SDL_FlushEvent(Uint32 type);
void SDL_FlushEvents(Uint32 minType, Uint32 maxType);
void SDL_FilterEvents(SDL_EventFilter filter, void *userdata);
Uint8 SDL_EventState(Uint32 type, int state);

/* ---------- audio (legacy callback API; see Sound/N64AudioManager) ---------- */
typedef Uint16 SDL_AudioFormat;
typedef void (*SDL_AudioCallback)(void *userdata, Uint8 *stream, int len);
typedef struct SDL_AudioSpec {
    int freq; SDL_AudioFormat format; Uint8 channels, silence; Uint16 samples, padding;
    Uint32 size; SDL_AudioCallback callback; void *userdata;
} SDL_AudioSpec;
typedef enum { SDL_AUDIO_STOPPED = 0, SDL_AUDIO_PLAYING, SDL_AUDIO_PAUSED } SDL_AudioStatus;
#define AUDIO_U8     0x0008
#define AUDIO_S8     0x8008
#define AUDIO_S16LSB 0x8010
#define AUDIO_S16MSB 0x9010
#define AUDIO_S16SYS AUDIO_S16MSB
#define AUDIO_S32MSB 0x9020
#define AUDIO_S32SYS AUDIO_S32MSB
#define AUDIO_F32MSB 0x9120
#define AUDIO_F32SYS AUDIO_F32MSB
#define SDL_AUDIO_BITSIZE(x) ((x) & 0xFF)
int  SDL_OpenAudio(SDL_AudioSpec *desired, SDL_AudioSpec *obtained);
void SDL_CloseAudio(void);
void SDL_PauseAudio(int pause_on);
void SDL_LockAudio(void);
void SDL_UnlockAudio(void);
SDL_AudioStatus SDL_GetAudioStatus(void);

#ifdef __cplusplus
}
#endif

#include "SDL_endian.h"

#endif
