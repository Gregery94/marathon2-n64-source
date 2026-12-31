/* Per-frame time breakdown for the N64 build's debug overlay (sdl2-n64/src/sdl_n64.c).
 * Each bucket counts only its own time: time spent in a nested bucket is
 * subtracted from the bucket around it. */
#pragma once
/* D: picture decoding, F: drawing interface/fade frames, M: starting music */
enum { N64_PROF_RENDER, N64_PROF_LOGIC, N64_PROF_AUDIO, N64_PROF_PRESENT, N64_PROF_IO, N64_PROF_DECODE, N64_PROF_FADE, N64_PROF_MUSIC, N64_PROF_COUNT };
#ifdef __cplusplus
extern "C" {
#endif
void n64_prof_begin(unsigned *t, unsigned *inner);
void n64_prof_end(int bucket, unsigned t, unsigned inner);
#ifdef __cplusplus
}
struct N64ProfScope {
	int b; unsigned t, inner;
	explicit N64ProfScope(int bucket) : b(bucket) { n64_prof_begin(&t, &inner); }
	~N64ProfScope() { n64_prof_end(b, t, inner); }
};
#endif
