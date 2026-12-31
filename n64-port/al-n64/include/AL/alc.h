/* al-n64: ALC subset (loopback device only). */
#ifndef AL_N64_ALC_H
#define AL_N64_ALC_H
#include "al.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct ALCdevice ALCdevice;
typedef struct ALCcontext ALCcontext;
typedef char ALCboolean;
typedef char ALCchar;
typedef int ALCint;
typedef int ALCsizei;
typedef int ALCenum;
typedef void ALCvoid;
#define ALC_FALSE 0
#define ALC_TRUE 1
#define ALC_FREQUENCY 0x1007
#define ALC_MONO_SOURCES 0x1010
#define ALC_STEREO_SOURCES 0x1011
ALCboolean alcIsExtensionPresent(ALCdevice *d, const ALCchar *name);
ALCcontext *alcCreateContext(ALCdevice *d, const ALCint *attrs);
ALCboolean alcMakeContextCurrent(ALCcontext *c);
void alcDestroyContext(ALCcontext *c);
ALCboolean alcCloseDevice(ALCdevice *d);
void alcGetIntegerv(ALCdevice *d, ALCenum p, ALCsizei n, ALCint *v);
#ifdef __cplusplus
}
#endif
#endif
