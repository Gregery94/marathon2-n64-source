/*

	Copyright (C) 2009 by Gregory Smith
 
	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	This license is contained in the file "COPYING",
	which is included with this source code; it is available online at
	http://www.gnu.org/licenses/gpl.html

	BStream: serialization to/from a streambuf -- meant to replace AStream
*/

#ifndef BSTREAM_H
#define BSTREAM_H

#include "cseries.h"
#ifdef A1_N64
/*
 * The N64's binary streams read from bstreambuf, a small buffer class of
 * their own, instead of std::streambuf: a std::streambuf carries a
 * std::locale, and any use of one brings in the C++ library's whole locale
 * system (every facet, for char and wchar_t: ~350 KB of code, which on the N64
 * is RAM). The only users are the sound files (Sound/SoundFile.cpp,
 * SoundsPatch.cpp), reading from memory or from an open file.
 */
#include <ios>	// (std::ios_base's seek directions only)
#include <stdexcept>
#include <cstring>
#include <cstdint>
class OpenedFile;
class bstreambuf
{
public:
	virtual ~bstreambuf() {}
	virtual int64_t sgetn(char *s, int64_t n) = 0;
	virtual int64_t sputn(const char *, int64_t) { return 0; }
	virtual int sgetc() = 0;	// the next byte, not consumed (-1 at the end)
	virtual int64_t pubseekoff(int64_t off, std::ios_base::seekdir dir, std::ios_base::openmode = std::ios_base::in | std::ios_base::out) = 0;
	int64_t pubseekpos(int64_t pos, std::ios_base::openmode m = std::ios_base::in | std::ios_base::out) { return pubseekoff(pos, std::ios_base::beg, m); }
};
// a block of memory (as boost::iostreams' array_source)
class bstreambuf_mem : public bstreambuf
{
public:
	bstreambuf_mem(const char *p, size_t n) : p_(p), n_((int64_t) n) {}
	int64_t sgetn(char *s, int64_t n) override { if (n > n_ - pos_) n = n_ - pos_; if (n <= 0) return 0; memcpy(s, p_ + pos_, (size_t) n); pos_ += n; return n; }
	int sgetc() override { return pos_ < n_ ? (unsigned char) p_[pos_] : -1; }
	int64_t pubseekoff(int64_t off, std::ios_base::seekdir dir, std::ios_base::openmode) override
	{
		const int64_t to = (dir == std::ios_base::beg ? 0 : dir == std::ios_base::cur ? pos_ : n_) + off;
		if (to < 0 || to > n_) return -1;
		return pos_ = to;
	}
private:
	const char *p_;
	int64_t n_, pos_ = 0;
};
// an open file, read through a small buffer; the file's position is left
// where reading stopped (BStream.cpp)
class bstreambuf_file : public bstreambuf
{
public:
	explicit bstreambuf_file(OpenedFile& f);
	~bstreambuf_file();
	int64_t sgetn(char *s, int64_t n) override;
	int sgetc() override;
	int64_t pubseekoff(int64_t off, std::ios_base::seekdir dir, std::ios_base::openmode) override;
private:
	bool fill();
	OpenedFile& f_;
	int64_t start_ = 0, pos_ = 0, len_ = 0;	// where the buffer starts in the file, the position, the file's length
	int have_ = 0;	// bytes in the buffer
	char buf_[512];
};

class basic_bstream
{
public:
	explicit basic_bstream(bstreambuf* sb) : sb_(sb) { }
	virtual ~basic_bstream() {};

	struct failure : std::runtime_error { explicit failure(const char *m) : std::runtime_error(m) {} };

	bstreambuf* rdbuf() const { return sb_; }
	bstreambuf* rdbuf(bstreambuf* new_sb) { bstreambuf* old = sb_; sb_ = new_sb; return old; }

private:
	bstreambuf* sb_;
};
#define BSTREAM_BUF bstreambuf
#define BSTREAM_POS int64_t
#define BSTREAM_SIZE int64_t
#else
#include <streambuf>

class basic_bstream
{
public:
	explicit basic_bstream(std::streambuf* sb) : sb_(sb) { }
	virtual ~basic_bstream() {};

	typedef std::ios_base::failure failure;

	std::streambuf* rdbuf() const { return sb_; }
	std::streambuf* rdbuf(std::streambuf* new_sb) { std::streambuf* old = sb_; sb_ = new_sb; return old; }

private:
	std::streambuf* sb_;
};
#define BSTREAM_BUF std::streambuf
#define BSTREAM_POS std::streampos
#define BSTREAM_SIZE std::streamsize
#endif

class BIStream : public basic_bstream
{
public:
	explicit BIStream(BSTREAM_BUF* sb) : basic_bstream(sb) { }

	BSTREAM_POS tellg() const;
	BSTREAM_POS maxg() const;

	BIStream& operator>>(uint8& value);
	BIStream& operator>>(int8& value);

	virtual BIStream& operator>>(int16& value) = 0;
	virtual BIStream& operator>>(uint16& value) = 0;
	virtual BIStream& operator>>(int32& value) = 0;
	virtual BIStream& operator>>(uint32& value) = 0;
	virtual BIStream& operator>>(double& value) = 0;

	BIStream& read(char *s, BSTREAM_SIZE n);
	BIStream& ignore(BSTREAM_SIZE n);
};

class BIStreamBE : public BIStream
{
public:
	explicit BIStreamBE(BSTREAM_BUF* sb) : BIStream(sb) {}
	
	BIStream& operator>>(uint8& value) {
		return BIStream::operator>>(value);
	}

	BIStream& operator>>(int8& value) {
		return BIStream::operator>>(value);
	}

	BIStream& operator>>(int16& value);
	BIStream& operator>>(uint16& value);
	BIStream& operator>>(int32& value);
	BIStream& operator>>(uint32& value);
	BIStream& operator>>(double& value);
};
	
class BOStream : public basic_bstream
{
public:
	explicit BOStream(BSTREAM_BUF* sb) : basic_bstream(sb) { }
	
	BSTREAM_POS tellp() const;
	BSTREAM_POS maxp() const;
	
	BOStream& operator<<(uint8 value);
	BOStream& operator<<(int8 value);

	virtual BOStream& operator<<(int16 value) = 0;
	virtual BOStream& operator<<(uint16 value) = 0;
	virtual BOStream& operator<<(int32 value) = 0;
	virtual BOStream& operator<<(uint32 value) = 0;
	virtual BOStream& operator<<(double value) = 0;

	BOStream& write(const char *s, BSTREAM_SIZE n);
};

class BOStreamBE : public BOStream
{
public:
	explicit BOStreamBE(BSTREAM_BUF* sb) : BOStream(sb) {}
	
	BOStream& operator<<(uint8 value) {
		return BOStream::operator<<(value);
	}

	BOStream& operator<<(int8 value) {
		return BOStream::operator<<(value);
	}

	BOStream& operator<<(int16 value);
	BOStream& operator<<(uint16 value);
	BOStream& operator<<(int32 value);
	BOStream& operator<<(uint32 value);
	BOStream& operator<<(double value);
};

#endif
