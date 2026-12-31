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

#include "BStream.h"
#include <SDL2/SDL_endian.h>

#ifdef A1_N64
#include "FileHandler.h"
bstreambuf_file::bstreambuf_file(OpenedFile& f) : f_(f)
{
	int32 p = 0, l = 0;
	f_.GetPosition(p); f_.GetLength(l);
	start_ = pos_ = p; len_ = l;
}
bstreambuf_file::~bstreambuf_file() { f_.SetPosition((int32) pos_); }
bool bstreambuf_file::fill()
{
	if (pos_ >= start_ && pos_ < start_ + have_) return true;
	start_ = pos_; have_ = 0;
	if (pos_ >= len_) return false;
	const int64_t n = len_ - pos_ < (int64_t) sizeof buf_ ? len_ - pos_ : (int64_t) sizeof buf_;
	if (!f_.SetPosition((int32) pos_) || !f_.Read((int32) n, buf_)) return false;
	have_ = (int) n;
	return true;
}
int64_t bstreambuf_file::sgetn(char *s, int64_t n)
{
	int64_t got = 0;
	if (n > (int64_t) sizeof buf_ && pos_ + n <= len_) {	// (big reads: straight from the file)
		if (!f_.SetPosition((int32) pos_) || !f_.Read((int32) n, s)) return 0;
		pos_ += n; have_ = 0;
		return n;
	}
	while (got < n && fill()) {
		int64_t k = start_ + have_ - pos_;
		if (k > n - got) k = n - got;
		memcpy(s + got, buf_ + (pos_ - start_), (size_t) k);
		got += k; pos_ += k;
	}
	return got;
}
int bstreambuf_file::sgetc() { return fill() ? (unsigned char) buf_[pos_ - start_] : -1; }
int64_t bstreambuf_file::pubseekoff(int64_t off, std::ios_base::seekdir dir, std::ios_base::openmode)
{
	const int64_t to = (dir == std::ios_base::beg ? 0 : dir == std::ios_base::cur ? pos_ : len_) + off;
	if (to < 0 || to > len_) return -1;
	return pos_ = to;
}
#endif

BSTREAM_POS BIStream::tellg() const
{
	return rdbuf()->pubseekoff(0, std::ios_base::cur, std::ios_base::in);
}

BSTREAM_POS BIStream::maxg() const
{
	BSTREAM_POS cur = tellg();
	BSTREAM_POS max = rdbuf()->pubseekoff(0, std::ios_base::end, std::ios_base::in);
	rdbuf()->pubseekpos(cur, std::ios_base::in);
	return max;
}

BIStream& BIStream::read(char *s, BSTREAM_SIZE n)
{
	if (rdbuf()->sgetn(s, n) != n)
	{
		throw failure("serialization bound check failed");
	}

	return *this;
}

BIStream& BIStream::ignore(BSTREAM_SIZE n)
{
	if (rdbuf()->pubseekoff(n, std::ios_base::cur, std::ios_base::in) < 0)
	{
		throw failure("serialization bound check failed");
	}

	return *this;
}

BIStream& BIStream::operator>>(uint8& value)
{
	return read(reinterpret_cast<char*>(&value), 1);
}

BIStream& BIStream::operator>>(int8& value)
{
	uint8 uvalue;
	operator>>(uvalue);
	value = static_cast<int8>(uvalue);
	return *this;
}

BIStream& BIStreamBE::operator>>(uint16& value)
{
	read(reinterpret_cast<char*>(&value), 2);
	value = SDL_SwapBE16(value);
	return *this;
}

BIStream& BIStreamBE::operator>>(int16& value)
{
	uint16 uvalue;
	operator>>(uvalue);
	value = static_cast<int16>(uvalue);
	return *this;
}

BIStream& BIStreamBE::operator>>(uint32& value)
{
	read(reinterpret_cast<char*>(&value), 4);
	value = SDL_SwapBE32(value);
	return *this;
}

BIStream& BIStreamBE::operator>>(int32& value)
{
	uint32 uvalue;
	operator>>(uvalue);
	value = static_cast<int32>(uvalue);
	return *this;
}

BIStream& BIStreamBE::operator>>(double& value)
{
	Uint64 ivalue;
	read(reinterpret_cast<char*>(&ivalue), 8);
	ivalue = SDL_SwapBE64(ivalue);
	memcpy(reinterpret_cast<char*>(&value), reinterpret_cast<char*>(&ivalue), 8);
	return *this;
}

BSTREAM_POS BOStream::tellp() const 
{
	return rdbuf()->pubseekoff(0, std::ios_base::cur, std::ios_base::out);
}

BSTREAM_POS BOStream::maxp() const
{
	BSTREAM_POS cur = tellp();
	BSTREAM_POS max = rdbuf()->pubseekoff(0, std::ios_base::end, std::ios_base::out);
	rdbuf()->pubseekpos(cur, std::ios_base::out);
	return max;
}

BOStream& BOStream::write(const char *s, BSTREAM_SIZE n)
{
	if (rdbuf()->sputn(s, n) != n)
	{
		throw failure("serialization bound check failed");
	}

	return *this;
}

BOStream& BOStream::operator<<(uint8 value)
{
	return write(reinterpret_cast<char*>(&value), 1);
}

BOStream& BOStream::operator<<(int8 value)
{
	return operator<<(static_cast<uint8>(value));
}

BOStream& BOStreamBE::operator<<(uint16 value)
{
	value = SDL_SwapBE16(value);
	return write(reinterpret_cast<char*>(&value), 2);
}

BOStream& BOStreamBE::operator<<(int16 value)
{
	return operator<<(static_cast<uint16>(value));
}

BOStream& BOStreamBE::operator<<(uint32 value)
{
	value = SDL_SwapBE32(value);
	return write(reinterpret_cast<char*>(&value), 4);
}

BOStream& BOStreamBE::operator<<(int32 value)
{
	return operator<<(static_cast<uint32>(value));
}

BOStream& BOStreamBE::operator<<(double value)
{
	Uint64 ivalue;
	memcpy(reinterpret_cast<char*>(&ivalue), reinterpret_cast<char*>(&value), 8);
	ivalue = SDL_SwapBE64(ivalue);
	return write(reinterpret_cast<char*>(&ivalue), 8);
}
