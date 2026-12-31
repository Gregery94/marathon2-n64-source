/* WAV reader behind the libsndfile API (see include/sndfile.h): PCM, and
 * mono IMA ADPCM (Marathon 1's level music: 40 minutes, a quarter the size). */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "sndfile.h"

struct SNDFILE_tag {
    SF_VIRTUAL_IO *io;
    void *user;
    sf_count_t data_start, frames, pos;   /* pos in frames */
    int channels, bytes_per_sample;       /* 1 = unsigned 8-bit, 2 = signed 16-bit LE */
    /* ADPCM (block: its size in bytes, else 0): blocks of a 4-byte header, which
     * is the first sample, and two samples a byte */
    int block, per_block;
    sf_count_t at_block; int at;          /* the block in data, the next of its samples to come out */
    int pred, index;
    uint8_t *data;
};
static const int16_t k_ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
    1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
    8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

SNDFILE *sf_open_virtual(SF_VIRTUAL_IO *io, int mode, SF_INFO *info, void *user)
{
    uint8_t h[12];
    if (mode != SFM_READ || !io || !info) return NULL;
    io->seek(0, SEEK_SET, user);
    if (io->read(h, 12, user) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return NULL;

    int channels = 0, bits = 0, fmt = 0, block = 0; uint32_t rate = 0, samples = 0;
    for (;;) {                                   /* walk the chunks */
        uint8_t c[8];
        if (io->read(c, 8, user) != 8) return NULL;
        uint32_t len = le32(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t f[16];
            if (len < 16 || io->read(f, 16, user) != 16) return NULL;
            fmt = le16(f); channels = le16(f + 2); rate = le32(f + 4); block = le16(f + 12); bits = le16(f + 14);
            if (len > 16) io->seek(len - 16 + (len & 1), SEEK_CUR, user);
        } else if (!memcmp(c, "fact", 4) && len == 4) {
            uint8_t f[4];
            if (io->read(f, 4, user) != 4) return NULL;
            samples = le32(f);
        } else if (!memcmp(c, "data", 4)) {
            const int ima = fmt == 0x11 && bits == 4 && channels == 1 && block > 4 && block <= 4096;
            if (!ima && (fmt != 1 || (bits != 8 && bits != 16) || channels < 1 || channels > 2)) return NULL;
            SNDFILE *f = calloc(1, sizeof *f + (ima ? block : 0));
            if (!f) return NULL;
            f->io = io; f->user = user;
            f->channels = channels; f->bytes_per_sample = bits / 8;
            f->data_start = io->tell(user);
            if (ima) {
                f->block = block; f->per_block = (block - 4) * 2 + 1; f->data = (uint8_t *)(f + 1); f->at_block = -1;
                f->bytes_per_sample = 2;
                f->frames = (sf_count_t)(len / block) * f->per_block + (len % block > 4 ? (len % block - 4) * 2 + 1 : 0);
                if (samples && samples < f->frames) f->frames = samples;   /* (the last block's filled up with silence) */
            } else
            f->frames = len / (uint32_t)(channels * f->bytes_per_sample);
            memset(info, 0, sizeof *info);
            info->frames = f->frames; info->samplerate = (int)rate; info->channels = channels;
            info->format = SF_FORMAT_WAV | (bits == 8 ? SF_FORMAT_PCM_U8 : SF_FORMAT_PCM_16);
            info->sections = 1; info->seekable = 1;
            return f;
        } else {
            io->seek(len + (len & 1), SEEK_CUR, user);
        }
    }
}

int sf_close(SNDFILE *f) { free(f); return 0; }

static sf_count_t ima_read(SNDFILE *f, short *out, sf_count_t frames)
{
    sf_count_t done = 0;
    while (done < frames) {
        const sf_count_t b = f->pos / f->per_block;
        const int want = (int)(f->pos % f->per_block);
        if (b != f->at_block) {
            memset(f->data, 0, f->block);
            f->io->seek(f->data_start + b * f->block, SEEK_SET, f->user);
            if (f->io->read(f->data, f->block, f->user) <= 4) { f->at_block = -1; break; }
            f->at_block = b; f->at = 0;
        }
        if (want < f->at) f->at = 0;   /* back in the same block: from its start */
        int pred = f->pred, index = f->index, at = f->at;
        if (!at) {
            pred = (int16_t)le16(f->data); index = f->data[2] > 88 ? 88 : f->data[2];
            if (want == 0) { out[done++] = (short)pred; f->pos++; }
            at = 1;
        }
        while (at < f->per_block && done < frames) {
            const int n = f->data[4 + ((at - 1) >> 1)] >> ((at - 1) & 1 ? 4 : 0) & 15, step = k_ima_step[index];
            const int d = (2 * (n & 7) + 1) * step >> 3;   /* (as ffmpeg, which packs them) */
            pred += n & 8 ? -d : d;
            if (pred > 32767) pred = 32767; else if (pred < -32768) pred = -32768;
            index += n & 4 ? ((n & 3) + 1) * 2 : -1;
            if (index < 0) index = 0; else if (index > 88) index = 88;
            if (at++ >= want) { out[done++] = (short)pred; f->pos++; }   /* (before: only on the way there) */
        }
        f->pred = pred; f->index = index; f->at = at;
    }
    return done;
}

sf_count_t sf_readf_float(SNDFILE *f, float *out, sf_count_t frames)
{
    if (!f || frames <= 0) return 0;
    if (frames > f->frames - f->pos) frames = f->frames - f->pos;
    if (f->block) {
        short s[256];
        sf_count_t done = 0, got = 1;
        for (; done < frames && got > 0; done += got) {
            got = ima_read(f, s, frames - done < 256 ? frames - done : 256);
            for (sf_count_t i = 0; i < got; i++) out[done + i] = s[i] * (1.0f / 32768.0f);
        }
        return done;
    }
    int fb = f->channels * f->bytes_per_sample;
    uint8_t buf[1024];
    sf_count_t done = 0;
    f->io->seek(f->data_start + f->pos * fb, SEEK_SET, f->user);
    while (done < frames) {
        sf_count_t n = (frames - done);
        if (n > (sf_count_t)(sizeof buf / fb)) n = sizeof buf / fb;
        sf_count_t got = f->io->read(buf, n * fb, f->user) / fb;
        if (got <= 0) break;
        int samples = (int)got * f->channels;
        float *o = out + done * f->channels;
        if (f->bytes_per_sample == 1)
            for (int i = 0; i < samples; i++) o[i] = ((int)buf[i] - 128) * (1.0f / 128.0f);
        else
            for (int i = 0; i < samples; i++) o[i] = (int16_t)le16(buf + 2 * i) * (1.0f / 32768.0f);
        done += got;
    }
    f->pos += done;
    return done;
}

/* 16-bit samples, no conversion for 16-bit files (the N64 music path:
 * SndfileDecoder.cpp asks for these instead of floats) */
sf_count_t sf_readf_short(SNDFILE *f, short *out, sf_count_t frames)
{
    if (!f || frames <= 0) return 0;
    if (frames > f->frames - f->pos) frames = f->frames - f->pos;
    if (f->block) return ima_read(f, out, frames);
    int fb = f->channels * f->bytes_per_sample;
    sf_count_t done = 0;
    f->io->seek(f->data_start + f->pos * fb, SEEK_SET, f->user);
    if (f->bytes_per_sample == 2) {
        /* read straight into the output, then fix the byte order */
        sf_count_t got = f->io->read(out, frames * fb, f->user) / fb;
        if (got > 0) {
            uint8_t *b = (uint8_t *)out;
            for (sf_count_t i = 0; i < got * f->channels; i++) {   /* WAV is little-endian */
                uint8_t t = b[2 * i]; b[2 * i] = b[2 * i + 1]; b[2 * i + 1] = t;
            }
            done = got;
        }
    } else {
        uint8_t buf[1024];
        while (done < frames) {
            sf_count_t n = frames - done;
            if (n > (sf_count_t)(sizeof buf / fb)) n = sizeof buf / fb;
            sf_count_t got = f->io->read(buf, n * fb, f->user) / fb;
            if (got <= 0) break;
            short *o = out + done * f->channels;
            for (int i = 0; i < (int)got * f->channels; i++) o[i] = (short)(((int)buf[i] - 128) << 8);
            done += got;
        }
    }
    f->pos += done;
    return done;
}
sf_count_t sf_read_short(SNDFILE *f, short *out, sf_count_t items)
{
    if (!f) return 0;
    return sf_readf_short(f, out, items / f->channels) * f->channels;
}

sf_count_t sf_read_float(SNDFILE *f, float *out, sf_count_t items)
{
    if (!f) return 0;
    return sf_readf_float(f, out, items / f->channels) * f->channels;
}

sf_count_t sf_seek(SNDFILE *f, sf_count_t frames, int whence)
{
    if (!f) return -1;
    sf_count_t np = whence == SEEK_SET ? frames : whence == SEEK_CUR ? f->pos + frames : f->frames + frames;
    if (np < 0 || np > f->frames) return -1;
    f->pos = np;
    return np;
}
