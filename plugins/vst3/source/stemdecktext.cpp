//-----------------------------------------------------------------------------
// StemDeck VST3 壳——文本小工具实现。
//-----------------------------------------------------------------------------
#include "stemdecktext.h"

namespace StemDeck {

//------------------------------------------------------------------------
bool isValidUtf8 (const uint8_t* data, size_t size)
{
	if (data == nullptr)
		return size == 0;

	size_t i = 0;
	while (i < size)
	{
		const uint8_t lead = data[i];
		if (lead < 0x80)
		{
			++i;
			continue;
		}

		size_t extra = 0;
		uint32_t cp = 0;
		if ((lead & 0xE0u) == 0xC0u)
		{
			extra = 1;
			cp = lead & 0x1Fu;
		}
		else if ((lead & 0xF0u) == 0xE0u)
		{
			extra = 2;
			cp = lead & 0x0Fu;
		}
		else if ((lead & 0xF8u) == 0xF0u)
		{
			extra = 3;
			cp = lead & 0x07u;
		}
		else
		{
			return false;
		}

		if (extra > size - i - 1)
			return false;

		for (size_t k = 1; k <= extra; ++k)
		{
			const uint8_t cont = data[i + k];
			if ((cont & 0xC0u) != 0x80u)
				return false;
			cp = (cp << 6) | (cont & 0x3Fu);
		}

		// 过长编码、代理区、超出 Unicode 范围都判非法。
		if (extra == 1 && cp < 0x80u)
			return false;
		if (extra == 2 && cp < 0x800u)
			return false;
		if (extra == 3 && cp < 0x10000u)
			return false;
		if (cp > 0x10FFFFu)
			return false;
		if (cp >= 0xD800u && cp <= 0xDFFFu)
			return false;

		i += extra + 1;
	}
	return true;
}

//------------------------------------------------------------------------
std::string sanitizeUtf8 (std::string_view text)
{
	std::string out;
	out.reserve (text.size ());

	const auto* data = reinterpret_cast<const uint8_t*> (text.data ());
	const size_t size = text.size ();
	size_t i = 0;
	while (i < size)
	{
		const uint8_t lead = data[i];
		if (lead < 0x80)
		{
			out.push_back (static_cast<char> (lead));
			++i;
			continue;
		}

		size_t extra = 0;
		uint32_t cp = 0;
		if ((lead & 0xE0u) == 0xC0u)
		{
			extra = 1;
			cp = lead & 0x1Fu;
		}
		else if ((lead & 0xF0u) == 0xE0u)
		{
			extra = 2;
			cp = lead & 0x0Fu;
		}
		else if ((lead & 0xF8u) == 0xF0u)
		{
			extra = 3;
			cp = lead & 0x07u;
		}
		else
		{
			appendUtf8 (out, 0xFFFDu);
			++i;
			continue;
		}

		if (extra > size - i - 1)
		{
			appendUtf8 (out, 0xFFFDu);
			++i;
			continue;
		}

		bool ok = true;
		uint32_t value = cp;
		for (size_t k = 1; k <= extra; ++k)
		{
			const uint8_t cont = data[i + k];
			if ((cont & 0xC0u) != 0x80u)
			{
				ok = false;
				break;
			}
			value = (value << 6) | (cont & 0x3Fu);
		}
		if (ok)
		{
			if ((extra == 1 && value < 0x80u) || (extra == 2 && value < 0x800u) ||
			    (extra == 3 && value < 0x10000u) || value > 0x10FFFFu ||
			    (value >= 0xD800u && value <= 0xDFFFu))
			{
				ok = false;
			}
		}
		if (!ok)
		{
			appendUtf8 (out, 0xFFFDu);
			++i; // 只跳一个字节：后面的字节可能自己构成合法序列
			continue;
		}

		out.append (text.substr (i, extra + 1));
		i += extra + 1;
	}
	return out;
}

//------------------------------------------------------------------------
void appendUtf8 (std::string& out, uint32_t cp)
{
	if (cp < 0x80u)
	{
		out.push_back (static_cast<char> (cp));
	}
	else if (cp < 0x800u)
	{
		out.push_back (static_cast<char> (0xC0u | (cp >> 6)));
		out.push_back (static_cast<char> (0x80u | (cp & 0x3Fu)));
	}
	else if (cp < 0x10000u)
	{
		out.push_back (static_cast<char> (0xE0u | (cp >> 12)));
		out.push_back (static_cast<char> (0x80u | ((cp >> 6) & 0x3Fu)));
		out.push_back (static_cast<char> (0x80u | (cp & 0x3Fu)));
	}
	else
	{
		out.push_back (static_cast<char> (0xF0u | (cp >> 18)));
		out.push_back (static_cast<char> (0x80u | ((cp >> 12) & 0x3Fu)));
		out.push_back (static_cast<char> (0x80u | ((cp >> 6) & 0x3Fu)));
		out.push_back (static_cast<char> (0x80u | (cp & 0x3Fu)));
	}
}

//------------------------------------------------------------------------
std::u16string utf8ToUtf16 (std::string_view text)
{
	// 先洗成合法 UTF-8，下面就能放心按「首字节决定长度」解码。
	const std::string clean = sanitizeUtf8 (text);
	const auto* data = reinterpret_cast<const uint8_t*> (clean.data ());
	const size_t size = clean.size ();

	std::u16string out;
	out.reserve (size);

	size_t i = 0;
	while (i < size)
	{
		const uint8_t lead = data[i];
		if (lead < 0x80u)
		{
			out.push_back (static_cast<char16_t> (lead));
			++i;
			continue;
		}

		size_t extra = 3;
		uint32_t cp = lead & 0x07u;
		if ((lead & 0xE0u) == 0xC0u)
		{
			extra = 1;
			cp = lead & 0x1Fu;
		}
		else if ((lead & 0xF0u) == 0xE0u)
		{
			extra = 2;
			cp = lead & 0x0Fu;
		}
		for (size_t k = 1; k <= extra; ++k)
			cp = (cp << 6) | (data[i + k] & 0x3Fu);

		if (cp >= 0x10000u)
		{
			cp -= 0x10000u;
			out.push_back (static_cast<char16_t> (0xD800u + (cp >> 10)));
			out.push_back (static_cast<char16_t> (0xDC00u + (cp & 0x3FFu)));
		}
		else
		{
			out.push_back (static_cast<char16_t> (cp));
		}
		i += extra + 1;
	}
	return out;
}

} // namespace StemDeck
