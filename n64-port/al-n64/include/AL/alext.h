/* al-n64: the extension names, constants and function types Aleph One loads. */
#ifndef AL_N64_ALEXT_H
#define AL_N64_ALEXT_H
#include "alc.h"
#ifdef __cplusplus
extern "C" {
#endif
#define ALC_FORMAT_CHANNELS_SOFT 0x1990
#define ALC_FORMAT_TYPE_SOFT 0x1991
#define ALC_BYTE_SOFT 0x1400
#define ALC_UNSIGNED_BYTE_SOFT 0x1401
#define ALC_SHORT_SOFT 0x1402
#define ALC_UNSIGNED_SHORT_SOFT 0x1403
#define ALC_INT_SOFT 0x1404
#define ALC_UNSIGNED_INT_SOFT 0x1405
#define ALC_FLOAT_SOFT 0x1406
#define ALC_MONO_SOFT 0x1500
#define ALC_STEREO_SOFT 0x1501
#define ALC_QUAD_SOFT 0x1503
#define ALC_5POINT1_SOFT 0x1504
#define ALC_6POINT1_SOFT 0x1505
#define ALC_7POINT1_SOFT 0x1506
typedef ALCdevice *(*LPALCLOOPBACKOPENDEVICESOFT)(const ALCchar *name);
typedef ALCboolean (*LPALCISRENDERFORMATSUPPORTEDSOFT)(ALCdevice *d, ALCsizei freq, ALCenum channels, ALCenum type);
typedef void (*LPALCRENDERSAMPLESSOFT)(ALCdevice *d, ALCvoid *buffer, ALCsizei samples);

#define ALC_HRTF_SOFT 0x1992
#define ALC_HRTF_STATUS_SOFT 0x1993
#define ALC_HRTF_DISABLED_SOFT 0x0000
#define ALC_HRTF_ENABLED_SOFT 0x0001
#define ALC_HRTF_DENIED_SOFT 0x0002
#define ALC_HRTF_REQUIRED_SOFT 0x0003
#define ALC_HRTF_HEADPHONES_DETECTED_SOFT 0x0004
#define ALC_HRTF_UNSUPPORTED_FORMAT_SOFT 0x0005

#define AL_FORMAT_MONO_FLOAT32 0x10010
#define AL_FORMAT_STEREO_FLOAT32 0x10011

#define AL_SOURCE_SPATIALIZE_SOFT 0x1214
#define AL_AUTO_SOFT 0x0002
#define AL_DIRECT_CHANNELS_SOFT 0x1033
#define AL_DROP_UNMATCHED_SOFT 0x0001
#define AL_REMIX_UNMATCHED_SOFT 0x0002

typedef const ALchar *(*LPALGETSTRINGISOFT)(ALenum pname, ALsizei index);

#define AL_DIRECT_FILTER 0x20005
#define AL_FILTER_TYPE 0x8001
#define AL_FILTER_NULL 0x0000
#define AL_FILTER_LOWPASS 0x0001
#define AL_LOWPASS_GAIN 0x0001
#define AL_LOWPASS_GAINHF 0x0002
typedef void (*LPALGENFILTERS)(ALsizei n, ALuint *filters);
typedef void (*LPALDELETEFILTERS)(ALsizei n, const ALuint *filters);
typedef void (*LPALFILTERI)(ALuint f, ALenum p, ALint v);
typedef void (*LPALFILTERF)(ALuint f, ALenum p, ALfloat v);
#ifdef __cplusplus
}
#endif
#endif
