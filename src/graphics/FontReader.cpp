#include "FontReader.h"
#include "bzip2/bz2wrap.h"
#include "font_bz2.h"
#include "font_johab.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

unsigned char *font_data = nullptr;
unsigned int *font_ptrs = nullptr;
unsigned int (*font_ranges)[2] = nullptr;

FontReader::FontReader(unsigned char const *_pointer):
	pointer(_pointer + 1),
	width(*_pointer),
	pixels(0),
	data(0)
{
}

static bool InitFontData()
{
	static std::vector<char> fontDataBuf;
	static std::vector<int> fontPtrsBuf;
	static std::vector< std::array<int, 2> > fontRangesBuf;
	if (BZ2WDecompress(fontDataBuf, font_bz2.AsCharSpan()) != BZ2WDecompressOk)
	{
		return false;
	}
	int first = -1;
	int last = -1;
	char *begin = fontDataBuf.data();
	char *ptr = fontDataBuf.data();
	char *end = fontDataBuf.data() + fontDataBuf.size();
	while (ptr != end)
	{
		if (ptr + 4 > end)
		{
			return false;
		}
		uint32_t codePoint;
		{
			std::array<char, sizeof(uint32_t)> data;
			std::copy(ptr, ptr + 4, data.data());
			codePoint = std::bit_cast<uint32_t>(data) & 0xFFFFFFU;
		}
		if (codePoint >= 0x110000U)
		{
			return false;
		}
		auto width = *reinterpret_cast<uint8_t *>(ptr + 3);
		if (width > 64)
		{
			return false;
		}
		if (ptr + 4 + width * 3 > end)
		{
			return false;
		}
		auto cp = (int)codePoint;
		if (last >= cp)
		{
			return false;
		}
		if (first != -1 && last + 1 < cp)
		{
			fontRangesBuf.push_back({ { first, last } });
			first = -1;
		}
		if (first == -1)
		{
			first = cp;
		}
		last = cp;
		fontPtrsBuf.push_back(ptr + 3 - begin);
		ptr += width * 3 + 4;
	}
	if (first != -1)
	{
		fontRangesBuf.push_back({ { first, last } });
	}
	fontRangesBuf.push_back({ { 0, 0 } });
	font_data = reinterpret_cast<unsigned char *>(fontDataBuf.data());
	font_ptrs = reinterpret_cast<unsigned int *>(fontPtrsBuf.data());
	font_ranges = reinterpret_cast<unsigned int (*)[2]>(fontRangesBuf.data());
	return true;
}

// Synthesize a Hangul syllable (U+AC00..U+D7A3) or a built-in standalone
// compatibility consonant (U+3131..U+314E) into the same glyph layout we
// decompressed from font.bz2: a width byte followed by width * 3 bytes of
// row-major 2bpp pixels (12 rows, 4 pixels per byte, LSB first).  The 10x10
// johab mask sits at rows 1..10 of the 12px cell and columns 0..9 of the
// 11px advance (1px top/bottom margin, 1px right gap).  Returns nullptr when
// the character is not covered and must come from font.bz2 as before.
static unsigned char const *LookupJohab(String::value_type ch)
{
	uint16_t rows[johab::GlyphHeight];
	bool covered;
	if (ch >= 0xAC00 && ch <= 0xD7A3)
		covered = johab::ComposeSyllable(ch, rows);
	else if (ch >= 0x3131 && ch <= 0x314E)
		covered = johab::ComposeJamo(ch, rows);
	else
		return nullptr;
	if (!covered)
		return nullptr;

	// A small ring so several FontReaders can be alive at the same time.
	thread_local unsigned char ring[4][1 + johab::Advance * 3];
	thread_local unsigned ringIndex = 0;
	unsigned char *buffer = ring[ringIndex++ % 4];
	buffer[0] = johab::Advance;
	std::fill(buffer + 1, buffer + 1 + johab::Advance * 3, 0);
	for (int y = 0; y < johab::GlyphHeight; y++)
	{
		for (int x = 0; x < johab::GlyphWidth; x++)
		{
			if (!((rows[y] >> x) & 1))
				continue;
			int pixel = (y + 1) * johab::Advance + x;
			buffer[1 + pixel / 4] |= static_cast<unsigned char>(3U << ((pixel % 4) * 2));
		}
	}
	return buffer;
}

unsigned char const *FontReader::lookupChar(String::value_type ch)
{
	if (!font_data)
	{
		if (!InitFontData())
		{
			throw std::runtime_error("font data corrupt");
		}
	}
	if (auto johabGlyph = LookupJohab(ch))
		return johabGlyph;
	size_t offset = 0;
	for(int i = 0; font_ranges[i][1]; i++)
		if(font_ranges[i][0] > ch)
			break;
		else if(font_ranges[i][1] >= ch)
			return &font_data[font_ptrs[offset + (ch - font_ranges[i][0])]];
		else
			offset += font_ranges[i][1] - font_ranges[i][0] + 1;
	if(ch == 0xFFFD)
		return &font_data[0];
	else
		return lookupChar(0xFFFD);
}

FontReader::FontReader(String::value_type ch):
	FontReader(lookupChar(ch))
{
}

int FontReader::GetWidth() const
{
	return width;
}

int FontReader::NextPixel()
{
	if(!pixels)
	{
		data = *(pointer++);
		pixels = 4;
	}
	int old = data;
	pixels--;
	data >>= 2;
	return old & 0x3;
}
