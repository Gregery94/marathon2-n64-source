/*
 * Minimal libsndfile replacement for the N64 build: reads PCM WAV files
 * (8-bit unsigned or 16-bit signed, mono or stereo) through libsndfile's
 * virtual-I/O interface, which is how Aleph One's SndfileDecoder uses it.
 * Music is converted to WAV when the ROM is built (tools/make_filesystem.sh),
 * because decoding Ogg Vorbis would cost too much N64 CPU time.
 */
#ifndef ALEPHONE_N64_SNDFILE_H
#define ALEPHONE_N64_SNDFILE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int64_t sf_count_t;
typedef struct SNDFILE_tag SNDFILE;
typedef struct { sf_count_t frames; int samplerate, channels, format, sections, seekable; } SF_INFO;
typedef sf_count_t (*sf_vio_get_filelen)(void *user);
typedef sf_count_t (*sf_vio_seek)(sf_count_t offset, int whence, void *user);
typedef sf_count_t (*sf_vio_read)(void *ptr, sf_count_t count, void *user);
typedef sf_count_t (*sf_vio_write)(const void *ptr, sf_count_t count, void *user);
typedef sf_count_t (*sf_vio_tell)(void *user);
typedef struct { sf_vio_get_filelen get_filelen; sf_vio_seek seek; sf_vio_read read; sf_vio_write write; sf_vio_tell tell; } SF_VIRTUAL_IO;
#define SFM_READ 0x10
#define SF_FORMAT_WAV 0x010000
#define SF_FORMAT_PCM_U8 0x0005
#define SF_FORMAT_PCM_16 0x0002

SNDFILE *sf_open_virtual(SF_VIRTUAL_IO *io, int mode, SF_INFO *info, void *user);
int sf_close(SNDFILE *f);
sf_count_t sf_read_float(SNDFILE *f, float *p, sf_count_t items);
sf_count_t sf_read_short(SNDFILE *f, short *p, sf_count_t items);
sf_count_t sf_readf_short(SNDFILE *f, short *p, sf_count_t frames);
sf_count_t sf_readf_float(SNDFILE *f, float *p, sf_count_t frames);
sf_count_t sf_seek(SNDFILE *f, sf_count_t frames, int whence);
#ifdef __cplusplus
}
#endif
#endif
