/*
 * al-n64: a small software OpenAL for Aleph One on the N64.
 *
 * Aleph One uses OpenAL as a mixer only: it opens a loopback device and pulls
 * mixed samples with alcRenderSamplesSOFT from its SDL audio callback. This
 * file implements exactly that: sources with queued buffers, gain limits,
 * pitch, simple stereo panning from 3D positions, inverse-clamped distance
 * attenuation and a gain-only low-pass filter. Output is 16-bit PCM.
 *
 * Everything runs on the main thread (sdl2-n64 calls the audio callback from
 * SDL_PumpEvents), so there is no locking.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <n64sys.h>
#include <mixer.h>
#include <samplebuffer.h>
uint64_t n64_ticks_us(void);   /* sdl2-n64: the game's cheap clock (n64_compat.h) */
#define get_ticks_us n64_ticks_us
#include "AL/al.h"
#include "AL/alc.h"
#include "AL/alext.h"

#define MAX_SOURCES 48
#define MAX_BUFFERS 384
#define MAX_FILTERS 8
#define MAX_QUEUE   16
#define MIX_VOICES  12   /* the most sounds mixed at once: the loudest (render) */

/* buffer memory comes from fixed 4 KB slots reserved at startup (src/soundpool_n64.c) */
void *n64_albuf_alloc(size_t n);
void n64_albuf_free(void *p);
size_t n64_albuf_slot_size(void);

typedef struct {
    int used;
    int16_t *pcm;          /* 16-bit samples, interleaved if stereo (NULL for 8-bit data) */
    int8_t *pcm8;          /* 8-bit sounds stay 8-bit (half the memory), signed */
    int cap16, cap8;       /* allocated samples: buffers are refilled, so memory is kept */
    int frames, channels, freq;
} Buffer;

typedef struct {
    int used;
    ALenum state;
    ALuint queue[MAX_QUEUE];
    int nqueue, cur;       /* buffers before cur are processed */
    uint32_t pos;          /* 16.16 frame position within queue[cur] */
    float gain, min_gain, max_gain, pitch;
    float x, y, z;
    int relative, music;   /* (music: AL_N64_MUSIC, set by MusicPlayer.cpp) */
    float ref_dist, max_dist, rolloff;
    ALenum distance_model;
    ALuint filter;
    int mch;               /* RSP mixing: the libdragon mixer channel + 1 (0: none) */
    int wsel;              /* ...which of its two waveforms is in use (a new one each play) */
    waveform_t wave[2];
} Source;

typedef struct { int used; ALenum type; float gain, gainhf; } Filter;

static Buffer  g_buf[MAX_BUFFERS + 1];
static Source  g_src[MAX_SOURCES + 1];
static Filter  g_flt[MAX_FILTERS + 1];
static ALenum  g_error = AL_NO_ERROR;
static float   g_lpos[3], g_at[3] = { 0, 0, -1 }, g_up[3] = { 0, 1, 0 };

struct ALCdevice  { int open; };
struct ALCcontext { int freq, channels, type; };
static struct ALCdevice  g_device;
static struct ALCcontext g_context = { 22050, ALC_STEREO_SOFT, ALC_SHORT_SOFT };
static struct ALCcontext *g_current;

static void set_error(ALenum e) { if (g_error == AL_NO_ERROR) g_error = e; }
static Source *src(ALuint id) { if (id == 0 || id > MAX_SOURCES || !g_src[id].used) { set_error(AL_INVALID_NAME); return NULL; } return &g_src[id]; }
static Buffer *buf(ALuint id) { if (id == 0 || id > MAX_BUFFERS || !g_buf[id].used) { set_error(AL_INVALID_NAME); return NULL; } return &g_buf[id]; }

/* ================================================================ errors / extensions */
ALenum alGetError(void) { ALenum e = g_error; g_error = AL_NO_ERROR; return e; }
ALboolean alIsExtensionPresent(const ALchar *name) { (void)name; return AL_FALSE; }
ALCboolean alcIsExtensionPresent(ALCdevice *d, const ALCchar *name)
{ (void)d; return (name && strcmp(name, "ALC_SOFT_loopback") == 0) ? ALC_TRUE : ALC_FALSE; }

/* ================================================================ buffers */
void alGenBuffers(ALsizei n, ALuint *out)
{
    for (ALsizei i = 0; i < n; i++) {
        ALuint id = 0;
        for (ALuint j = 1; j <= MAX_BUFFERS; j++) if (!g_buf[j].used) { id = j; break; }
        if (!id) { set_error(AL_OUT_OF_MEMORY); out[i] = 0; continue; }
        memset(&g_buf[id], 0, sizeof(Buffer)); g_buf[id].used = 1; out[i] = id;
    }
}
void alDeleteBuffers(ALsizei n, const ALuint *ids)
{
    for (ALsizei i = 0; i < n; i++) {
        if (!ids[i]) continue;
        Buffer *b = buf(ids[i]); if (!b) continue;
        n64_albuf_free(b->pcm); n64_albuf_free(b->pcm8); memset(b, 0, sizeof *b);
    }
}
/* a game has ended: the memory of every buffer not waiting to be played (each keeps
 * what it had for its next refill, and gets it again then) */
void n64_al_trim(void)
{
    for (int j = 1; j <= MAX_BUFFERS; j++) {
        Buffer *b = &g_buf[j];
        int queued = 0;
        for (int i = 1; i <= MAX_SOURCES && !queued; i++)
            for (int k = 0; g_src[i].used && k < g_src[i].nqueue; k++) if (g_src[i].queue[k] == (ALuint) j) queued = 1;
        if (!b->used || queued) continue;
        n64_albuf_free(b->pcm); n64_albuf_free(b->pcm8);
        b->pcm = NULL; b->pcm8 = NULL; b->cap16 = b->cap8 = 0;
    }
}
void alBufferData(ALuint id, ALenum format, const ALvoid *data, ALsizei size, ALsizei freq)
{
    Buffer *b = buf(id); if (!b) return;
    int ch, bytes;
    switch (format) {
    case AL_FORMAT_MONO8:          ch = 1; bytes = 1; break;
    case AL_FORMAT_STEREO8:        ch = 2; bytes = 1; break;
    case AL_FORMAT_MONO16:         ch = 1; bytes = 2; break;
    case AL_FORMAT_STEREO16:       ch = 2; bytes = 2; break;
    case AL_FORMAT_MONO_FLOAT32:   ch = 1; bytes = 4; break;
    case AL_FORMAT_STEREO_FLOAT32: ch = 2; bytes = 4; break;
    default: set_error(AL_INVALID_ENUM); return;
    }
    int frames = size / (ch * bytes), n = frames * ch;
    if (bytes == 1) {
        n64_albuf_free(b->pcm); b->pcm = NULL; b->cap16 = 0;
        int8_t *p8 = b->pcm8;
        if (n > b->cap8 || !p8) {      /* buffers keep their memory between refills */
            int cap = n > (int)n64_albuf_slot_size() ? n : (int)n64_albuf_slot_size();
            n64_albuf_free(b->pcm8); b->pcm8 = NULL; b->cap8 = 0;
            p8 = (int8_t *)n64_albuf_alloc((size_t)cap);
            if (!p8) { set_error(AL_OUT_OF_MEMORY); return; }
            b->cap8 = cap;
        }
        const uint8_t *s = data;
        for (int i = 0; i < n; i++) p8[i] = (int8_t)(s[i] - 128);
        b->pcm8 = p8;
    } else {
        n64_albuf_free(b->pcm8); b->pcm8 = NULL; b->cap8 = 0;
        int16_t *pcm = b->pcm;
        if (n > b->cap16 || !pcm) {
            int slot = (int)(n64_albuf_slot_size() / sizeof(int16_t));
            int cap = n > slot ? n : slot;
            n64_albuf_free(b->pcm); b->pcm = NULL; b->cap16 = 0;
            pcm = (int16_t *)n64_albuf_alloc((size_t)cap * sizeof(int16_t));
            if (!pcm) { set_error(AL_OUT_OF_MEMORY); return; }
            b->cap16 = cap;
        }
        if (bytes == 2) memcpy(pcm, data, (size_t)n * 2);   /* host order, as OpenAL specifies */
        else { const float *s = data; for (int i = 0; i < n; i++) { float v = s[i] * 32767.f; pcm[i] = (int16_t)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : v); } }
        b->pcm = pcm;
    }
    b->frames = frames; b->channels = ch; b->freq = freq > 0 ? freq : 22050;
}

/* ================================================================ sources */
static void source_reset(Source *s)
{
    memset(s, 0, sizeof *s);
    s->used = 1; s->state = AL_INITIAL;
    s->gain = 1; s->min_gain = 0; s->max_gain = 1; s->pitch = 1;
    s->ref_dist = 1; s->max_dist = 1e30f; s->rolloff = 1;
    s->distance_model = AL_INVERSE_DISTANCE_CLAMPED;
}
void alGenSources(ALsizei n, ALuint *out)
{
    for (ALsizei i = 0; i < n; i++) {
        ALuint id = 0;
        for (ALuint j = 1; j <= MAX_SOURCES; j++) if (!g_src[j].used) { id = j; break; }
        if (!id) { set_error(AL_OUT_OF_MEMORY); out[i] = 0; continue; }
        source_reset(&g_src[id]); out[i] = id;
    }
}
void alDeleteSources(ALsizei n, const ALuint *ids)
{ for (ALsizei i = 0; i < n; i++) { Source *s = src(ids[i]); if (s) memset(s, 0, sizeof *s); } }

void alSourcef(ALuint id, ALenum p, ALfloat v)
{
    Source *s = src(id); if (!s) return;
    switch (p) {
    case AL_GAIN: s->gain = v; break;
    case AL_MIN_GAIN: s->min_gain = v; break;
    case AL_MAX_GAIN: s->max_gain = v; break;
    case AL_PITCH: s->pitch = v > 0 ? v : 1; break;
    case AL_REFERENCE_DISTANCE: s->ref_dist = v; break;
    case AL_MAX_DISTANCE: s->max_dist = v; break;
    case AL_ROLLOFF_FACTOR: s->rolloff = v; break;
    default: break;   /* parameters this mixer doesn't model are accepted and ignored */
    }
}
void alSource3f(ALuint id, ALenum p, ALfloat a, ALfloat b, ALfloat c)
{
    Source *s = src(id); if (!s) return;
    if (p == AL_POSITION) { s->x = a; s->y = b; s->z = c; }
}
void alSource3i(ALuint id, ALenum p, ALint a, ALint b, ALint c) { alSource3f(id, p, (float)a, (float)b, (float)c); }

void alSourcei(ALuint id, ALenum p, ALint v)
{
    Source *s = src(id); if (!s) return;
    switch (p) {
    case AL_SOURCE_RELATIVE: s->relative = v != 0; break;
    case AL_DISTANCE_MODEL: s->distance_model = v; break;
    case 0x4E363401: s->music = v; break;   /* AL_N64_MUSIC */
    case AL_DIRECT_FILTER: s->filter = (ALuint)v; break;
    case AL_BUFFER:
        if (s->state == AL_PLAYING || s->state == AL_PAUSED) { set_error(AL_INVALID_OPERATION); return; }
        s->nqueue = s->cur = 0; s->pos = 0;
        if (v) { if (!buf((ALuint)v)) return; s->queue[0] = (ALuint)v; s->nqueue = 1; }
        break;
    case AL_GAIN: case AL_MIN_GAIN: case AL_MAX_GAIN: case AL_PITCH:
    case AL_REFERENCE_DISTANCE: case AL_MAX_DISTANCE: case AL_ROLLOFF_FACTOR:
        alSourcef(id, p, (float)v); break;
    default: break;
    }
}
void alGetSourcei(ALuint id, ALenum p, ALint *v)
{
    Source *s = src(id); if (!s || !v) return;
    switch (p) {
    case AL_SOURCE_STATE: *v = s->state; break;
    case AL_BUFFERS_QUEUED: *v = s->nqueue; break;
    case AL_BUFFERS_PROCESSED: *v = (s->state == AL_STOPPED) ? s->nqueue : s->cur; break;
    case AL_BUFFER: *v = s->nqueue ? (ALint)s->queue[s->cur < s->nqueue ? s->cur : s->nqueue - 1] : 0; break;
    default: set_error(AL_INVALID_ENUM); break;
    }
}
void alSourcePlay(ALuint id)
{
    Source *s = src(id); if (!s) return;
    if (s->state == AL_PAUSED) { s->state = AL_PLAYING; return; }
    if (s->state != AL_PLAYING) { s->cur = 0; s->pos = 0; }
    s->state = s->nqueue ? AL_PLAYING : AL_STOPPED;
}
void alSourceStop(ALuint id) { Source *s = src(id); if (s) { s->state = AL_STOPPED; s->cur = s->nqueue; s->pos = 0; } }
void alSourcePause(ALuint id) { Source *s = src(id); if (s && s->state == AL_PLAYING) s->state = AL_PAUSED; }
void alSourceRewind(ALuint id) { Source *s = src(id); if (s) { s->state = AL_INITIAL; s->cur = 0; s->pos = 0; } }

void alSourceQueueBuffers(ALuint id, ALsizei n, const ALuint *ids)
{
    Source *s = src(id); if (!s) return;
    if (s->nqueue + n > MAX_QUEUE) { set_error(AL_INVALID_OPERATION); return; }
    for (ALsizei i = 0; i < n; i++) if (!buf(ids[i])) return;
    /* A stopped source whose buffers have all played restarts at the new ones. */
    for (ALsizei i = 0; i < n; i++) s->queue[s->nqueue++] = ids[i];
}
void alSourceUnqueueBuffers(ALuint id, ALsizei n, ALuint *out)
{
    Source *s = src(id); if (!s) return;
    int processed = (s->state == AL_STOPPED) ? s->nqueue : s->cur;
    if (n > processed) { set_error(AL_INVALID_VALUE); return; }
    for (ALsizei i = 0; i < n; i++) out[i] = s->queue[i];
    memmove(s->queue, s->queue + n, (size_t)(s->nqueue - n) * sizeof(ALuint));
    s->nqueue -= n;
    s->cur = s->cur > n ? s->cur - n : 0;
    if (s->state == AL_STOPPED) s->cur = s->nqueue;
}

/* ================================================================ listener */
void alListenerf(ALenum p, ALfloat v) { (void)p; (void)v; }
void alListener3f(ALenum p, ALfloat a, ALfloat b, ALfloat c)
{ if (p == AL_POSITION) { g_lpos[0] = a; g_lpos[1] = b; g_lpos[2] = c; } }
void alListener3i(ALenum p, ALint a, ALint b, ALint c) { alListener3f(p, (float)a, (float)b, (float)c); }
void alListenerfv(ALenum p, const ALfloat *v)
{
    if (!v) return;
    if (p == AL_POSITION) memcpy(g_lpos, v, sizeof g_lpos);
    else if (p == AL_ORIENTATION) { memcpy(g_at, v, sizeof g_at); memcpy(g_up, v + 3, sizeof g_up); }
}

/* ================================================================ filters */
static void gen_filters(ALsizei n, ALuint *out)
{
    for (ALsizei i = 0; i < n; i++) {
        ALuint id = 0;
        for (ALuint j = 1; j <= MAX_FILTERS; j++) if (!g_flt[j].used) { id = j; break; }
        if (!id) { set_error(AL_OUT_OF_MEMORY); out[i] = 0; continue; }
        g_flt[id] = (Filter){ 1, AL_FILTER_NULL, 1, 1 }; out[i] = id;
    }
}
static void delete_filters(ALsizei n, const ALuint *ids)
{ for (ALsizei i = 0; i < n; i++) if (ids[i] && ids[i] <= MAX_FILTERS) g_flt[ids[i]].used = 0; }
static void filteri(ALuint f, ALenum p, ALint v) { if (f && f <= MAX_FILTERS && p == AL_FILTER_TYPE) g_flt[f].type = v; }
static void filterf(ALuint f, ALenum p, ALfloat v)
{
    if (!f || f > MAX_FILTERS) return;
    if (p == AL_LOWPASS_GAIN) g_flt[f].gain = v;
    else if (p == AL_LOWPASS_GAINHF) g_flt[f].gainhf = v;
}
static const ALchar *get_stringi(ALenum p, ALsizei i) { (void)p; (void)i; return ""; }

/* ================================================================ device / context */
static ALCdevice *loopback_open(const ALCchar *name) { (void)name; g_device.open = 1; return &g_device; }
static ALCboolean format_supported(ALCdevice *d, ALCsizei freq, ALCenum channels, ALCenum type)
{ (void)d; (void)freq; return (type == ALC_SHORT_SOFT && (channels == ALC_STEREO_SOFT || channels == ALC_MONO_SOFT)) ? ALC_TRUE : ALC_FALSE; }

ALCcontext *alcCreateContext(ALCdevice *d, const ALCint *attrs)
{
    if (!d) return NULL;
    for (const ALCint *a = attrs; a && a[0]; a += 2) {
        if (a[0] == ALC_FREQUENCY) g_context.freq = a[1];
        else if (a[0] == ALC_FORMAT_CHANNELS_SOFT) g_context.channels = a[1];
        else if (a[0] == ALC_FORMAT_TYPE_SOFT) g_context.type = a[1];
    }
    if (g_context.type != ALC_SHORT_SOFT) return NULL;
    return &g_context;
}
ALCboolean alcMakeContextCurrent(ALCcontext *c) { g_current = c; return ALC_TRUE; }
void alcDestroyContext(ALCcontext *c) { if (g_current == c) g_current = NULL; }
ALCboolean alcCloseDevice(ALCdevice *d) { if (d) d->open = 0; return ALC_TRUE; }
void alcGetIntegerv(ALCdevice *d, ALCenum p, ALCsizei n, ALCint *v)
{
    (void)d;
    if (!v || n < 1) return;
    switch (p) {
    case ALC_HRTF_SOFT: *v = 0; break;
    case ALC_HRTF_STATUS_SOFT: *v = ALC_HRTF_DISABLED_SOFT; break;
    case ALC_MONO_SOURCES: *v = 6; break;    /* 8 channels in all: each holds up to 4 x 4 KB of buffers (src/soundpool_n64.c) */
    case ALC_STEREO_SOURCES: *v = 2; break;
    case ALC_FREQUENCY: *v = g_context.freq; break;
    default: *v = 0; break;
    }
}

/* ================================================================ mixing */
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Options: MUSIC and EFFECTS VOLUME, in quarters. An ear hears less of a difference than the numbers have: half sounds like a third */
int n64_music_volume = 4, n64_effects_volume = 4;
static const float k_volume[5] = { 0.f, .08f, .3f, .6f, 1.f };
static void source_gains(const Source *s, float *gl, float *gr)
{
    float dx = s->x, dy = s->y, dz = s->z;
    if (!s->relative) { dx -= g_lpos[0]; dy -= g_lpos[1]; dz -= g_lpos[2]; }
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);

    float att = 1.f;
    if (s->distance_model != AL_NONE && s->ref_dist > 0.f) {
        float d = dist;
        if (s->distance_model == AL_INVERSE_DISTANCE_CLAMPED) d = clampf(d, s->ref_dist, s->max_dist);
        float denom = s->ref_dist + s->rolloff * (d - s->ref_dist);
        att = denom > 0.f ? s->ref_dist / denom : 1.f;
    }
    float g = s->gain * att;
    if (s->filter && s->filter <= MAX_FILTERS && g_flt[s->filter].used && g_flt[s->filter].type == AL_FILTER_LOWPASS)
        g *= g_flt[s->filter].gain * (0.5f + 0.5f * g_flt[s->filter].gainhf);   /* muffling approximated as quieter */
    g = clampf(g, s->min_gain, s->max_gain) * k_volume[(s->music ? n64_music_volume : n64_effects_volume) & 7];

    /* pan: project the direction onto the listener's right axis */
    float pan = 0.f;
    if (dist > 1e-4f) {
        float rx, ry, rz;
        if (s->relative) { rx = 1; ry = 0; rz = 0; }
        else {   /* right = at × up */
            rx = g_at[1] * g_up[2] - g_at[2] * g_up[1];
            ry = g_at[2] * g_up[0] - g_at[0] * g_up[2];
            rz = g_at[0] * g_up[1] - g_at[1] * g_up[0];
            float rl = sqrtf(rx * rx + ry * ry + rz * rz); if (rl > 0) { rx /= rl; ry /= rl; rz /= rl; }
        }
        pan = clampf((dx * rx + dy * ry + dz * rz) / dist, -1.f, 1.f);
    }
    *gl = g * sqrtf(0.5f * (1.f - pan));
    *gr = g * sqrtf(0.5f * (1.f + pan));
}

static void mix_source(Source *s, int32_t *acc, int frames, int out_freq, int mute)
{
    float fl = 0, fr = 0;
    if (!mute) source_gains(s, &fl, &fr);   /* mute: kept in time, not mixed (MIX_VOICES) */
    int32_t gl = (int32_t)(fl * 256.f), gr = (int32_t)(fr * 256.f);   /* 8.8 fixed point */
    int i = 0;
    /* one tight integer loop per run of samples within a buffer: the buffer,
     * step and format are worked out once per buffer, not per sample */
    while (i < frames) {
        if (s->cur >= s->nqueue) { s->state = AL_STOPPED; return; }
        Buffer *b = &g_buf[s->queue[s->cur]];
        uint64_t end = (uint64_t)(b->used ? b->frames : 0) << 16;
        if (s->pos >= end) { s->cur++; s->pos = 0; continue; }
        uint32_t step = (uint32_t)((float)b->freq * s->pitch * 65536.f / (float)out_freq);
        if (!step) step = 1;
        uint64_t avail = (end - s->pos + step - 1) / step;   /* output frames left in this buffer */
        int n = frames - i;
        if ((uint64_t)n > avail) n = (int)avail;
        int32_t *a = acc + 2 * i;
        uint32_t pos = s->pos;
        if (gl == 0 && gr == 0) {   /* inaudible (far away, or faded out): just move on */
            s->pos = pos + (uint32_t)n * step;
            i += n;
            continue;
        }
        if (b->channels == 1) {
            /* the pan gains already include the mono → stereo spread */
            if (b->pcm8) {
                const int8_t *p = b->pcm8;
                for (int k = 0; k < n; k++, pos += step) {
                    int32_t v = (int32_t)p[pos >> 16];          /* 8-bit: gains scaled to match */
                    a[2 * k] += v * gl; a[2 * k + 1] += v * gr;
                }
            } else {
                const int16_t *p = b->pcm;
                for (int k = 0; k < n; k++, pos += step) {
                    int32_t v = p[pos >> 16];
                    a[2 * k] += (v * gl) >> 8; a[2 * k + 1] += (v * gr) >> 8;
                }
            }
        } else {
            /* stereo buffers (music) play straight through, scaled by the source gain */
            int32_t g = (gl + gr) * 181 >> 8;   /* undo the centre-pan √½ */
            if (b->pcm8) {
                const int8_t *p = b->pcm8;
                for (int k = 0; k < n; k++, pos += step) {
                    int idx = (int)(pos >> 16);
                    a[2 * k] += p[2 * idx] * g; a[2 * k + 1] += p[2 * idx + 1] * g;
                }
            } else {
                const int16_t *p = b->pcm;
                for (int k = 0; k < n; k++, pos += step) {
                    int idx = (int)(pos >> 16);
                    a[2 * k] += (p[2 * idx] * g) >> 8; a[2 * k + 1] += (p[2 * idx + 1] * g) >> 8;
                }
            }
        }
        s->pos = pos;
        i += n;
    }
}

int n64_audio_mono = 0;   /* Preferences (sdl_n64.c): both speakers get the same mix */

/* ---------------- mixing on the RSP (libdragon's mixer)
 * With n64_audio_rsp on, the CPU doesn't mix: each playing source gets one of
 * libdragon's mixer channels, whose waveform reads the source's queued buffers
 * (moving the source along, so OpenAL's processed buffers and stopped state
 * work as before), and the RSP, otherwise mostly idle, mixes them; render()
 * just updates each channel's volume, pan and pitch. sdl2-n64 then has the
 * mixer fill the audio buffer (n64_audio_rsp_poll). A source left without a
 * channel (all in use) is kept in time, unheard. */
int n64_audio_rsp = 1;    /* 0 mixes on the CPU, as before (no switch for it) */
#define RSP_CHANNELS_MAX 24
/* 4 MB (sdl2-n64's n64_low_ram): 8 sounds at once, their buffers made at
 * startup, while memory is in one piece (made mid-game, the first time a
 * channel played, they could find no room and stop the game) */
extern int n64_low_ram;
#define RSP_CHANNELS (n64_low_ram ? 8 : RSP_CHANNELS_MAX)
static Source *g_chan_src[RSP_CHANNELS_MAX];
static int g_mixer_up;
static void mix_source(Source *s, int32_t *acc, int frames, int out_freq, int mute);
static void wave_read(void *ctx, samplebuffer_t *sbuf, int wpos, int wlen, bool seeking)
{
    (void)wpos; (void)seeking;   /* (always the next samples: a new waveform for each play) */
    Source *s = (Source *)ctx;
    int16_t *o = (int16_t *)samplebuffer_append(sbuf, wlen);
    int i = 0;
    while (i < wlen && s->state == AL_PLAYING && s->cur < s->nqueue) {
        Buffer *b = &g_buf[s->queue[s->cur]];
        const int frames = b->used ? b->frames : 0, f = (int)(s->pos >> 16);
        if (f >= frames) { s->cur++; s->pos = 0; continue; }
        int n = frames - f;
        if (n > wlen - i) n = wlen - i;
        if (b->channels == 1) {
            if (b->pcm8) { const int8_t *p = b->pcm8 + f; for (int k = 0; k < n; k++) o[i + k] = (int16_t)(p[k] << 8); }
            else memcpy(o + i, b->pcm + f, (size_t)n * 2);
        } else {   /* stereo: as one (the channel's left/right volume pans it) */
            if (b->pcm8) { const int8_t *p = b->pcm8 + 2 * f; for (int k = 0; k < n; k++) o[i + k] = (int16_t)((p[2 * k] + p[2 * k + 1]) << 7); }
            else { const int16_t *p = b->pcm + 2 * f; for (int k = 0; k < n; k++) o[i + k] = (int16_t)((p[2 * k] + p[2 * k + 1]) >> 1); }
        }
        i += n;
        s->pos = (uint32_t)(f + n) << 16;
    }
    if (i < wlen) {   /* nothing more queued: silence, and the source has stopped (as OpenAL's do) */
        memset(o + i, 0, (size_t)(wlen - i) * 2);
        if (s->state == AL_PLAYING && s->cur >= s->nqueue) s->state = AL_STOPPED;
    }
}
static void rsp_release(int c)
{
    mixer_ch_stop(c);
    if (g_chan_src[c] && g_chan_src[c]->mch == c + 1) g_chan_src[c]->mch = 0;
    g_chan_src[c] = NULL;
}
/* sdl2-n64's SDL_OpenAudio, straight after audio_init: mixer_init changes the
 * audio buffers' size, which may only be done while nothing is queued (done
 * later, mid-game, it broke all sound) */
#include <audio.h>
static int n64_audio_out_freq(void) { return audio_get_frequency(); }
#define RSP_MAX_PITCH 2.0f   /* highest playback rate, as a multiple of the output rate */
void n64_audio_mixer_init(void)
{
    if (g_mixer_up) return;
    mixer_init(RSP_CHANNELS);   /* (4 MB: 8) */
    mixer_set_vol(1.0f);
    /* Sounds play pitched up (a dying enemy's cry, the game's pitch
     * variations): faster than the output rate, which is each channel's
     * default limit, and libdragon stops the game when it's passed. Allow up
     * to twice it (rsp_update keeps within that). */
    for (int c = 0; c < RSP_CHANNELS; c++) mixer_ch_set_limits(c, 16, (float) n64_audio_out_freq() * RSP_MAX_PITCH, 0);
    {   /* each channel's buffer, now (kept for good: made mid-game, they'd break up the memory a level gives back): played (silent, nothing read yet) and stopped */
        static waveform_t pre;
        memset(&pre, 0, sizeof pre);
        pre.name = "pre"; pre.bits = 16; pre.channels = 1;
        pre.frequency = (float) n64_audio_out_freq();
        pre.len = WAVEFORM_UNKNOWN_LEN;
        pre.read = NULL;
        /* (8: as many as there are sources, and the lowest free channel is taken) */
        for (int c = 0; c < RSP_CHANNELS && c < 8; c++) { mixer_ch_play(c, &pre); mixer_ch_stop(c); }
    }
    g_mixer_up = 1;
}
static void rsp_update(int frames, int out_freq)
{
    (void) frames;
    if (!g_mixer_up) return;   /* (SDL_OpenAudio starts it) */
    for (int c = 0; c < RSP_CHANNELS; c++)   /* channels whose source is gone, reset or stopped */
        if (g_chan_src[c] && (g_chan_src[c]->mch != c + 1 || !g_chan_src[c]->used || g_chan_src[c]->state != AL_PLAYING || !g_current))
            rsp_release(c);
    static int32_t dummy[2];
    for (int i = 1; i <= MAX_SOURCES; i++) {
        Source *s = &g_src[i];
        if (!s->used || s->state != AL_PLAYING || !g_current) continue;
        if (s->cur >= s->nqueue) { s->state = AL_STOPPED; continue; }
        if (!s->mch) {
            int c = 0;
            while (c < RSP_CHANNELS && g_chan_src[c]) c++;
            if (c == RSP_CHANNELS) { mix_source(s, dummy, frames, out_freq, 1); continue; }   /* (no channel free: kept in time) */
            s->wsel ^= 1;
            waveform_t *w = &s->wave[s->wsel];
            memset(w, 0, sizeof *w);
            w->name = "al"; w->bits = 16; w->channels = 1;
            w->frequency = (float)(g_buf[s->queue[s->cur]].freq > 0 ? g_buf[s->queue[s->cur]].freq : out_freq);
            w->len = WAVEFORM_UNKNOWN_LEN;
            w->read = wave_read; w->ctx = s;
            g_chan_src[c] = s; s->mch = c + 1;
            mixer_ch_play(c, w);
        }
        const int c = s->mch - 1;
        const Buffer *b = &g_buf[s->queue[s->cur < s->nqueue ? s->cur : s->nqueue - 1]];
        float f = (float)(b->freq > 0 ? b->freq : out_freq) * (s->pitch > 0 ? s->pitch : 1.f);
        const float lim = (float) out_freq * RSP_MAX_PITCH;   /* (the channel's limit: n64_audio_mixer_init) */
        if (f > lim) f = lim;
        mixer_ch_set_freq(c, f);
        float gl, gr;
        source_gains(s, &gl, &gr);
        if (n64_audio_mono) gl = gr = (gl + gr) * 0.5f;
        mixer_ch_set_vol(c, gl, gr);
    }
}
static void rsp_off(void)
{
    if (!g_mixer_up) return;
    for (int c = 0; c < RSP_CHANNELS; c++) if (g_chan_src[c] || mixer_ch_playing(c)) rsp_release(c);
}
/* sdl2-n64's audio pump: the mixed output (stereo frames), after render().
 * mixer_poll waits for the RSP to have mixed it. The RSP leaves the drawing for that only
 * between two of its commands, and one may be held up until the RDP has caught up: 3-7 ms a
 * frame at the laggy Survival spot (console, 16 aliens). mixer_poll_async (what mixer_poll
 * itself calls) only leaves it the work, and waits for the round before when it next runs.
 * There are 300 ms of sound queued before this one (SDL_OpenAudio); if the pump hasn't run
 * for a while there may be less, and it's waited for as before */
extern void mixer_poll_async(int16_t *out, int nsamples);
void n64_audio_rsp_poll(int16_t *out, int frames)
{
    if (!n64_audio_rsp || !g_mixer_up) return;
    static uint32_t last_us;
    const uint32_t now_us = (uint32_t) get_ticks_us();
    if (now_us - last_us < 100000 && frames <= audio_get_buffer_length()) mixer_poll_async(out, frames);
    else mixer_poll(out, frames);
    last_us = now_us;
}
uint32_t n64_mix_us;      /* debug overlay: time in the mixer (part of A) */
static void render(ALCdevice *d, ALCvoid *out, ALCsizei frames)
{
    (void)d;
    const uint32_t mix_t0 = (uint32_t)get_ticks_us();
    int ch = (g_context.channels == ALC_MONO_SOFT) ? 1 : 2;
    int16_t *o = (int16_t *)out;
    if (n64_audio_rsp) {   /* the RSP mixes (n64_audio_rsp_poll): only the channels' settings here */
        rsp_update(frames, g_context.freq);
        memset(out, 0, (size_t)frames * ch * 2);
        n64_mix_us += (uint32_t)get_ticks_us() - mix_t0;
        return;
    }
    rsp_off();
    /* in chunks of 256 frames: the 2 KB accumulator stays in the 8 KB data
     * cache while every source is added in (2048 frames was 16 KB, so each
     * source after the first missed the cache on most samples) */
    static int32_t acc[2 * 256];
    while (frames > 0) {
        int n = frames > 256 ? 256 : frames;
        memset(acc, 0, (size_t)n * 2 * sizeof(int32_t));
        if (g_current) {
            /* only the MIX_VOICES loudest are mixed (music always): in a fight
             * dozens of faint, distant sounds play at once, and mixing each one
             * cost several ms a frame for sounds no one could hear. The rest
             * carry on in time, so one that gets louder comes back in place. */
            float loud[MAX_SOURCES + 1];
            int playing = 0;
            for (int i = 1; i <= MAX_SOURCES; i++) {
                loud[i] = -1.f;
                Source *s = &g_src[i];
                if (!s->used || s->state != AL_PLAYING) continue;
                float gl, gr;
                source_gains(s, &gl, &gr);
                loud[i] = gl + gr;
                if (s->cur < s->nqueue && g_buf[s->queue[s->cur]].channels == 2) loud[i] += 100.f;   /* music */
                playing++;
            }
            float cut = -1.f;   /* mixed: louder than this */
            if (playing > MIX_VOICES) {   /* the MIX_VOICES-th loudest */
                float top[MIX_VOICES];
                int nt = 0;
                for (int i = 1; i <= MAX_SOURCES; i++) {
                    if (loud[i] < 0) continue;
                    if (nt < MIX_VOICES) { top[nt++] = loud[i]; continue; }
                    int m = 0;
                    for (int k = 1; k < nt; k++) if (top[k] < top[m]) m = k;
                    if (loud[i] > top[m]) top[m] = loud[i];
                }
                cut = top[0];
                for (int k = 1; k < nt; k++) if (top[k] < cut) cut = top[k];
            }
            int mixed = 0;
            for (int i = 1; i <= MAX_SOURCES; i++) {
                if (loud[i] < 0) continue;
                const int mute = playing > MIX_VOICES && (loud[i] < cut || mixed >= MIX_VOICES || loud[i] <= 0.f);
                if (!mute) mixed++;
                mix_source(&g_src[i], acc, n, g_context.freq, mute);
            }
        }
        for (int i = 0; i < n; i++) {
            int32_t l = acc[2 * i], r = acc[2 * i + 1];
            if (n64_audio_mono) l = r = (l + r) / 2;
            l = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
            r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
            if (ch == 2) { *o++ = (int16_t)l; *o++ = (int16_t)r; }
            else *o++ = (int16_t)((l + r) / 2);
        }
        frames -= n;
    }
    n64_mix_us += (uint32_t)get_ticks_us() - mix_t0;
}

/* ================================================================ proc lookup */
void *alGetProcAddress(const ALchar *name)
{
    static const struct { const char *name; void *fn; } procs[] = {
        { "alcLoopbackOpenDeviceSOFT",      (void *)loopback_open },
        { "alcIsRenderFormatSupportedSOFT", (void *)format_supported },
        { "alcRenderSamplesSOFT",           (void *)render },
        { "alGetStringiSOFT",               (void *)get_stringi },
        { "alGenFilters",                   (void *)gen_filters },
        { "alDeleteFilters",                (void *)delete_filters },
        { "alFilteri",                      (void *)filteri },
        { "alFilterf",                      (void *)filterf },
    };
    for (size_t i = 0; i < sizeof procs / sizeof procs[0]; i++)
        if (name && strcmp(name, procs[i].name) == 0) return procs[i].fn;
    return NULL;
}
