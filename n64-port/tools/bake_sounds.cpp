// The N64 build's 4 MB mode keeps sounds as 4-bit ADPCM (n64_adpcm.h).
// Encoding them as they load stalled the game for a moment before each new
// sound, so this does it at build time, the same way the game would:
// 8-bit mono sounds over 16 kHz and 2048 samples halved in rate (those over
// 32768 samples quartered), then encoded.
//
// usage: bake_sounds <Sounds.sndA> <out Sounds.n64a>
// Output (big-endian): 'N6SA'  u32 count  count x { u32 header offset in the
// sounds file  u32 offset of its ADPCM blocks in this file }  (sorted by
// header offset), then the blocks. Only standard (8-bit mono) sound headers
// are baked; the game encodes anything else itself.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <map>
#include "../../alephone-master/Source_Files/Sound/n64_adpcm.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t) p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static int16_t be16(const uint8_t *p) { return (int16_t)(p[0] << 8 | p[1]); }
static void put32(std::vector<uint8_t> &v, uint32_t x) { v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x); }

int main(int argc, char **argv)
{
	if (argc != 3) { fprintf(stderr, "usage: bake_sounds <Sounds.sndA> <out>\n"); return 1; }
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	std::vector<uint8_t> d;
	{ uint8_t buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n); }
	fclose(f);
	if (d.size() < 260 || memcmp(&d[4], "snd2", 4) != 0) { fprintf(stderr, "bake_sounds: %s: not a Marathon 2 sounds file: no %s\n", argv[1], argv[2]); remove(argv[2]); return 0; }
	const int sources = be16(&d[8]), count = be16(&d[10]);
	std::map<uint32_t, std::vector<uint8_t>> baked;
	size_t in_bytes = 0;
	for (int src = 0; src < sources; src++)
		for (int i = 0; i < count; i++) {
			const size_t o = 260 + (size_t)(src * count + i) * 64;
			if (o + 64 > d.size()) break;
			const int perms = be16(&d[o + 16]);
			const uint32_t group = be32(&d[o + 20]);
			if (perms <= 0 || !group) continue;
			for (int p = 0; p < perms && p < 5; p++) {
				const uint32_t h = group + be32(&d[o + 32 + 4 * p]);
				if (baked.count(h) || h + 22 > d.size() || d[h + 20] != 0) continue;	// (standard headers only)
				const uint32_t file_len = be32(&d[h + 4]), rate = be32(&d[h + 8]);
				if (!file_len || h + 22 + (size_t) file_len > d.size()) continue;
				const uint8_t *smp = &d[h + 22];
				int step = 1;
				if (file_len >= 2048 && rate >= (16000u << 16)) step = file_len > 32768 ? 4 : 2;	// (SoundHeader::N64HalveRate, 4 MB)
				const uint32_t length = file_len / step;
				std::vector<uint8_t> out((size_t)((length + N64_ADPCM_BLOCK - 1) / N64_ADPCM_BLOCK) * N64_ADPCM_BLOCK_BYTES);
				N64AdpcmEncoder enc(out.data());
				for (uint32_t k = 0; k < length; k++) {
					int v = 0;
					for (int j = 0; j < step; j++) v += smp[(size_t) k * step + j];
					enc.put((uint8_t)((v + step / 2) / step));
				}
				enc.finish();
				in_bytes += length;
				baked[h] = std::move(out);
			}
		}
	std::vector<uint8_t> o;
	o.insert(o.end(), { 'N', '6', 'S', 'A' });
	put32(o, (uint32_t) baked.size());
	uint32_t at = 8 + 8 * (uint32_t) baked.size();
	for (auto &b : baked) { put32(o, b.first); put32(o, at); at += (uint32_t) b.second.size(); }
	for (auto &b : baked) o.insert(o.end(), b.second.begin(), b.second.end());
	FILE *w = fopen(argv[2], "wb");
	if (!w) { perror(argv[2]); return 1; }
	fwrite(o.data(), 1, o.size(), w);
	fclose(w);
	printf("bake_sounds: %zu sounds, %zu KB of 8-bit as %zu KB\n", baked.size(), in_bytes / 1024, o.size() / 1024);
	return 0;
}
