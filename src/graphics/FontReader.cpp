#include "FontReader.h"
#include "bzip2/bz2wrap.h"
#include "font_bz2.h"
#include "font_ascii.h"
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

// Synthesize printable ASCII (0x20..0x7E, 5x7, compact advance 2..6) and
// Hangul (U+AC00..U+D7A3 plus the built-in standalone compatibility
// consonants U+3131..U+314E, 10x10 at advance 10) into the same glyph layout we
// decompressed from font.bz2: a width byte followed by width * 3 bytes of
// row-major 2bpp pixels (12 rows, 4 pixels per byte, LSB first).
//
// Both fonts share one small ring so several FontReaders can be alive at the
// same time.  ASCII sits at rows 2..8 of the 12px cell (matching the original
// TPT ASCII cap-height and '.' rows), left-cropped to ink width + 1px gap
// (max 6px advance).  Hangul sits at rows 1..10, columns 0..9 of the 10px
// advance with no extra right gap, matching the original Mallangche advance
// of 10.  Returns nullptr when the character is not covered and must come
// from font.bz2 as before.
static unsigned char const *LookupSynthesized(String::value_type ch)
{
	uint16_t rows[johab::GlyphHeight];
	int advance, topRow, glyphWidth, glyphHeight;
	bool covered;
	if (ch >= 0x20 && ch <= 0x7E)
	{
		advance = font_ascii::Compose(ch, rows);
		covered = advance > 0;
		topRow = font_ascii::TopRow;
		glyphWidth = advance > 1 ? advance - 1 : 1; // cropped ink, 1px gap column follows
		glyphHeight = font_ascii::GlyphHeight;
	}
	else if (ch >= 0xAC00 && ch <= 0xD7A3)
	{
		covered = johab::ComposeSyllable(ch, rows);
		advance = johab::Advance;
		topRow = 1;
		glyphWidth = johab::GlyphWidth;
		glyphHeight = johab::GlyphHeight;
	}
	else if (ch >= 0x3131 && ch <= 0x314E)
	{
		covered = johab::ComposeJamo(ch, rows);
		advance = johab::Advance;
		topRow = 1;
		glyphWidth = johab::GlyphWidth;
		glyphHeight = johab::GlyphHeight;
	}
	else
	{
		return nullptr;
	}
	if (!covered)
		return nullptr;

	constexpr int MaxAdvance = font_ascii::MaxAdvance > johab::Advance ? font_ascii::MaxAdvance : johab::Advance;
	thread_local unsigned char ring[4][1 + MaxAdvance * 3];
	thread_local unsigned ringIndex = 0;
	unsigned char *buffer = ring[ringIndex++ % 4];
	buffer[0] = static_cast<unsigned char>(advance);
	std::fill(buffer + 1, buffer + 1 + advance * 3, 0);
	for (int y = 0; y < glyphHeight; y++)
	{
		for (int x = 0; x < glyphWidth; x++)
		{
			if (!((rows[y] >> x) & 1))
				continue;
			int pixel = (y + topRow) * advance + x;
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
	if (auto synthesizedGlyph = LookupSynthesized(ch))
		return synthesizedGlyph;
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
