/* std::allocator that puts sound data in the N64 sound pool (src/soundpool_n64.c) */
#pragma once
#include <cstddef>
#include <new>
extern "C" void *n64_sound_alloc(size_t n);
extern "C" void n64_sound_free(void *p);

template <class T> struct N64SoundAllocator {
	typedef T value_type;
	N64SoundAllocator() noexcept {}
	template <class U> N64SoundAllocator(const N64SoundAllocator<U> &) noexcept {}
	T *allocate(std::size_t n) {
		void *p = n64_sound_alloc(n * sizeof(T));
		if (!p) throw std::bad_alloc();
		return static_cast<T *>(p);
	}
	void deallocate(T *p, std::size_t) noexcept { n64_sound_free(p); }
};
template <class T, class U> bool operator==(const N64SoundAllocator<T> &, const N64SoundAllocator<U> &) { return true; }
template <class T, class U> bool operator!=(const N64SoundAllocator<T> &, const N64SoundAllocator<U> &) { return false; }
