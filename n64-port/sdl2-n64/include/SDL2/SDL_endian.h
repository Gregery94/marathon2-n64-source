/* sdl2-n64: byte order helpers. The N64 (VR4300) runs big-endian. */
#ifndef SDL_N64_ENDIAN_H
#define SDL_N64_ENDIAN_H
#include <stdint.h>
#define SDL_LIL_ENDIAN 1234
#define SDL_BIG_ENDIAN 4321
#define SDL_BYTEORDER SDL_BIG_ENDIAN
static inline uint16_t SDL_Swap16(uint16_t x) { return (uint16_t)((x << 8) | (x >> 8)); }
static inline uint32_t SDL_Swap32(uint32_t x) { return __builtin_bswap32(x); }
static inline uint64_t SDL_Swap64(uint64_t x) { return __builtin_bswap64(x); }
#define SDL_SwapBE16(x) (x)
#define SDL_SwapBE32(x) (x)
#define SDL_SwapBE64(x) (x)
#define SDL_SwapLE16(x) SDL_Swap16(x)
#define SDL_SwapLE32(x) SDL_Swap32(x)
#define SDL_SwapLE64(x) SDL_Swap64(x)
#endif
