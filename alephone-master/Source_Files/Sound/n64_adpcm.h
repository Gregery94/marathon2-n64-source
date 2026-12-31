// sdl2-n64 4 MB mode: the sounds' 4-bit ADPCM, shared by the game
// (Sound/SoundFile.cpp) and the build tool that encodes them ahead of time
// (n64-port/tools/bake_sounds.cpp: Sounds.n64a)
#ifndef N64_ADPCM_H
#define N64_ADPCM_H
#include <stdint.h>
#include <stddef.h>
#ifndef N64_ADPCM_CONSTS
#define N64_ADPCM_CONSTS
enum { N64_ADPCM_BLOCK = 128, N64_ADPCM_BLOCK_BYTES = 4 + (N64_ADPCM_BLOCK / 16) * 9 };
#endif
// 4-bit ADPCM in the SNES's BRR style (about 4.75 bits a sample): runs of 16
// samples, each with its own shift and one of 4 predictors (picked by trying
// them: 27 dB on Marathon 2's sounds, IMA ADPCM gave 21); every 128 samples
// the predictor's history is stored, so playback can start anywhere
static const int n64_brr_f[4][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 } };	// (/64)
static inline int n64_clamp16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
// 16 samples from history p1, p2 with filter f and shift sh: the squared
// error (nib: the codes, if wanted); p1, p2 moved on
static inline int64_t n64_brr_run(const int *x, int &p1, int &p2, int f, int sh, uint8_t *nib)
{
	int64_t e = 0;
	for (int i = 0; i < 16; i++) {
		const int pred = (n64_brr_f[f][0] * p1 + n64_brr_f[f][1] * p2) >> 6;
		const int r = x[i] - pred, h = (1 << sh) >> 1;
		int q = r >= 0 ? (r + h) >> sh : -((-r + h) >> sh);
		if (q > 7) q = 7; else if (q < -8) q = -8;
		const int v = n64_clamp16(pred + q * (1 << sh));
		const int64_t d = v - x[i];
		e += d * d;
		p2 = p1; p1 = v;
		if (nib) { if (i & 1) nib[i >> 1] |= (uint8_t)((q & 15) << 4); else nib[i >> 1] = (uint8_t)(q & 15); }
	}
	return e;
}
struct N64AdpcmEncoder {
	uint8_t *out; int p1 = 0, p2 = 0, n = 0, x[16];
	explicit N64AdpcmEncoder(uint8_t *o) : out(o) {}
	void put(uint8_t u)
	{
		x[n & 15] = ((int) u - 128) << 8;
		if ((++n & 15) == 0) run();
	}
	void run()
	{
		const int k = (n - 1) % N64_ADPCM_BLOCK / 16;	// (which 16 of the block)
		if (k == 0) { out[0] = (uint8_t)(p1 >> 8); out[1] = (uint8_t) p1; out[2] = (uint8_t)(p2 >> 8); out[3] = (uint8_t) p2; }
		int64_t best = -1; int bf = 0, bs = 0;
		for (int f = 0; f < 4; f++) {
			int mx = 0, q1 = p1, q2 = p2;	// (the shift the biggest step wants, and either side of it)
			for (int i = 0; i < 16; i++) {
				int r = x[i] - ((n64_brr_f[f][0] * q1 + n64_brr_f[f][1] * q2) >> 6);
				if (r < 0) r = -r;
				if (r > mx) mx = r;
				q2 = q1; q1 = x[i];
			}
			int s0 = 0;
			while (s0 < 12 && (7 << s0) < mx) s0++;
			for (int sh = s0 > 0 ? s0 - 1 : 0; sh <= s0 + 1 && sh <= 12; sh++) {
				int a = p1, c = p2;
				const int64_t e = n64_brr_run(x, a, c, f, sh, nullptr);
				if (best < 0 || e < best) { best = e; bf = f; bs = sh; }
			}
		}
		uint8_t *sub = out + 4 + k * 9;
		sub[0] = (uint8_t)((bf << 4) | bs);
		n64_brr_run(x, p1, p2, bf, bs, sub + 1);
		if (k == N64_ADPCM_BLOCK / 16 - 1) out += N64_ADPCM_BLOCK_BYTES;
	}
	void finish() { while (n % N64_ADPCM_BLOCK) put(128); }	// (the last block filled out with silence)
};
static inline void n64_adpcm_decode_impl(const uint8_t *blocks, uint32_t start, uint32_t count, uint8_t *out)
{
	uint32_t blk = start / N64_ADPCM_BLOCK, skip = start % N64_ADPCM_BLOCK;
	while (count) {
		const uint8_t *b = blocks + (size_t) blk * N64_ADPCM_BLOCK_BYTES;
		int p1 = (int16_t)((b[0] << 8) | b[1]), p2 = (int16_t)((b[2] << 8) | b[3]);
		uint32_t i = 0;
		for (int k = 0; k < N64_ADPCM_BLOCK / 16 && count; k++) {
			const uint8_t *sub = b + 4 + k * 9;
			const int f = (sub[0] >> 4) & 3, sh = sub[0] & 15;
			const int c0 = n64_brr_f[f][0], c1 = n64_brr_f[f][1];
			for (int j = 0; j < 16 && count; j++, i++) {
				int q = (j & 1) ? sub[1 + (j >> 1)] >> 4 : sub[1 + (j >> 1)] & 15;
				if (q & 8) q -= 16;
				const int v = n64_clamp16(((c0 * p1 + c1 * p2) >> 6) + q * (1 << sh));
				p2 = p1; p1 = v;
				if (i < skip) continue;
				const int u = ((v + 128) >> 8) + 128;
				*out++ = (uint8_t)(u < 0 ? 0 : u > 255 ? 255 : u);
				count--;
			}
		}
		skip = 0; blk++;
	}
}
#endif
