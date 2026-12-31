/*
 * al-n64: the subset of the OpenAL 1.1 API (plus the ALC_SOFT_loopback,
 * EFX filter and a few AL_SOFT source extensions) that Aleph One uses,
 * implemented as a small software mixer in src/al_n64.c.
 * Constant values are this implementation's own; nothing else reads them.
 */
#ifndef AL_N64_AL_H
#define AL_N64_AL_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef char ALboolean;
typedef char ALchar;
typedef int ALint;
typedef unsigned int ALuint;
typedef int ALsizei;
typedef int ALenum;
typedef float ALfloat;
typedef double ALdouble;
typedef void ALvoid;

#define AL_NONE 0
#define AL_FALSE 0
#define AL_TRUE 1
#define AL_NO_ERROR 0
#define AL_INVALID_NAME 0xA001
#define AL_INVALID_ENUM 0xA002
#define AL_INVALID_VALUE 0xA003
#define AL_INVALID_OPERATION 0xA004
#define AL_OUT_OF_MEMORY 0xA005

#define AL_SOURCE_RELATIVE 0x0202
#define AL_PITCH 0x1003
#define AL_POSITION 0x1004
#define AL_DIRECTION 0x1005
#define AL_VELOCITY 0x1006
#define AL_LOOPING 0x1007
#define AL_BUFFER 0x1009
#define AL_GAIN 0x100A
#define AL_MIN_GAIN 0x100D
#define AL_MAX_GAIN 0x100E
#define AL_ORIENTATION 0x100F
#define AL_SOURCE_STATE 0x1010
#define AL_BUFFERS_QUEUED 0x1015
#define AL_BUFFERS_PROCESSED 0x1016
#define AL_REFERENCE_DISTANCE 0x1020
#define AL_ROLLOFF_FACTOR 0x1021
#define AL_MAX_DISTANCE 0x1023
#define AL_DISTANCE_MODEL 0xD000
#define AL_INVERSE_DISTANCE 0xD001
#define AL_INVERSE_DISTANCE_CLAMPED 0xD002

#define AL_INITIAL 0x1011
#define AL_PLAYING 0x1012
#define AL_PAUSED 0x1013
#define AL_STOPPED 0x1014

#define AL_FORMAT_MONO8 0x1100
#define AL_FORMAT_MONO16 0x1101
#define AL_FORMAT_STEREO8 0x1102
#define AL_FORMAT_STEREO16 0x1103

ALenum alGetError(void);
ALboolean alIsExtensionPresent(const ALchar *name);
void *alGetProcAddress(const ALchar *name);

void alGenSources(ALsizei n, ALuint *sources);
void alDeleteSources(ALsizei n, const ALuint *sources);
void alSourcef(ALuint s, ALenum p, ALfloat v);
void alSource3f(ALuint s, ALenum p, ALfloat a, ALfloat b, ALfloat c);
void alSourcei(ALuint s, ALenum p, ALint v);
void alSource3i(ALuint s, ALenum p, ALint a, ALint b, ALint c);
void alGetSourcei(ALuint s, ALenum p, ALint *v);
void alSourcePlay(ALuint s);
void alSourceStop(ALuint s);
void alSourceRewind(ALuint s);
void alSourcePause(ALuint s);
void alSourceQueueBuffers(ALuint s, ALsizei n, const ALuint *buffers);
void alSourceUnqueueBuffers(ALuint s, ALsizei n, ALuint *buffers);

void alGenBuffers(ALsizei n, ALuint *buffers);
void alDeleteBuffers(ALsizei n, const ALuint *buffers);
void alBufferData(ALuint b, ALenum format, const ALvoid *data, ALsizei size, ALsizei freq);

void alListenerf(ALenum p, ALfloat v);
void alListener3f(ALenum p, ALfloat a, ALfloat b, ALfloat c);
void alListener3i(ALenum p, ALint a, ALint b, ALint c);
void alListenerfv(ALenum p, const ALfloat *v);
#ifdef __cplusplus
}
#endif
#endif
