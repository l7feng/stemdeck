//-----------------------------------------------------------------------------
// StemDeck VST3 壳——状态块编解码实现。
//-----------------------------------------------------------------------------
#include "stemdeckstate.h"

namespace StemDeck {

namespace {

void putInt32 (std::vector<uint8_t>& out, int32_t value)
{
	const uint32_t bits = static_cast<uint32_t> (value);
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> ((bits >> (8 * i)) & 0xFFu));
}

void putUInt32 (std::vector<uint8_t>& out, uint32_t bits)
{
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> ((bits >> (8 * i)) & 0xFFu));
}

bool getUInt32 (const uint8_t* data, size_t size, size_t& offset, uint32_t& out)
{
	if (size - offset < 4)
		return false;
	uint32_t bits = 0;
	for (int i = 0; i < 4; ++i)
		bits |= static_cast<uint32_t> (data[offset + static_cast<size_t> (i)]) << (8 * i);
	offset += 4;
	out = bits;
	return true;
}

bool getInt32 (const uint8_t* data, size_t size, size_t& offset, int32_t& out)
{
	uint32_t bits = 0;
	if (!getUInt32 (data, size, offset, bits))
		return false;
	out = static_cast<int32_t> (bits);
	return true;
}

void appendNote (std::string& note, const char* text)
{
	if (!note.empty ())
		note += "；";
	note += text;
}

} // namespace

//------------------------------------------------------------------------
bool isValidUtf8 (const uint8_t* data, size_t size)
{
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
bool encodeState (const State& state, std::vector<uint8_t>& out, std::string& note)
{
	out.clear ();
	note.clear ();

	if (state.outputDir.size () > kMaxOutDirBytes)
	{
		note = "输出目录超过状态块上限（" + std::to_string (kMaxOutDirBytes) + " 字节），拒绝写状态";
		return false;
	}
	if (!isValidUtf8 (reinterpret_cast<const uint8_t*> (state.outputDir.data ()),
	                  state.outputDir.size ()))
	{
		note = "输出目录不是合法 UTF-8，拒绝写状态";
		return false;
	}

	putInt32 (out, kStateMajor);
	putInt32 (out, kStateMinor);
	putInt32 (out, state.modelIndex);
	putUInt32 (out, state.tracksMask);
	putInt32 (out, state.quality);
	putInt32 (out, state.device);
	putInt32 (out, state.overwrite ? 1 : 0);
	putUInt32 (out, static_cast<uint32_t> (state.outputDir.size ()));
	out.insert (out.end (), state.outputDir.begin (), state.outputDir.end ());
	return true;
}

//------------------------------------------------------------------------
DecodeStatus decodeState (const uint8_t* data, size_t size, State& out, std::string& note)
{
	note.clear ();
	out = State {};

	if (data == nullptr || size < 8)
	{
		note = "状态块过短（至少 8 字节）";
		return DecodeStatus::Corrupt;
	}

	size_t offset = 0;
	int32_t major = 0;
	if (!getInt32 (data, size, offset, major))
	{
		note = "状态块过短";
		return DecodeStatus::Corrupt;
	}

	// M1 开发期布局：int32 version(=1) + int32 model。其余字段用默认值。
	if (major == 1)
	{
		int32_t legacyModel = 0;
		if (!getInt32 (data, size, offset, legacyModel))
		{
			note = "M1 状态块缺引擎下标";
			return DecodeStatus::Corrupt;
		}
		out.modelIndex = clampIndex (legacyModel, kModelCount);
		if (out.modelIndex != legacyModel)
			appendNote (note, "M1 状态里的引擎下标越界，已钳到合法值");
		appendNote (note, "读到 M1 开发期状态：轨道／质量／设备／覆盖／输出目录用默认值");
		return DecodeStatus::OkLegacyV1;
	}

	if (major != kStateMajor)
	{
		note = "状态主版本 " + std::to_string (major) + " 不支持（本插件是 " +
		       std::to_string (kStateMajor) + "），整块拒绝";
		return DecodeStatus::UnsupportedMajor;
	}

	int32_t minor = 0;
	if (!getInt32 (data, size, offset, minor))
	{
		note = "状态块缺次版本";
		return DecodeStatus::Corrupt;
	}
	if (minor > kStateMinor)
		appendNote (note, "状态次版本高于本插件，已忽略尾部未知字段");

	int32_t model = 0;
	uint32_t mask = 0;
	int32_t quality = 0;
	int32_t device = 0;
	int32_t overwrite = 0;
	uint32_t dirLen = 0;
	if (!getInt32 (data, size, offset, model) || !getUInt32 (data, size, offset, mask) ||
	    !getInt32 (data, size, offset, quality) || !getInt32 (data, size, offset, device) ||
	    !getInt32 (data, size, offset, overwrite) || !getUInt32 (data, size, offset, dirLen))
	{
		note = "状态块字段不全";
		return DecodeStatus::Corrupt;
	}

	if (dirLen > kMaxOutDirBytes)
	{
		note = "输出目录长度字段越界（" + std::to_string (dirLen) + " 字节）";
		return DecodeStatus::Corrupt;
	}
	if (size - offset < dirLen)
	{
		note = "状态块里的输出目录被截断";
		return DecodeStatus::Corrupt;
	}
	if (!isValidUtf8 (data + offset, dirLen))
	{
		note = "状态块里的输出目录不是合法 UTF-8";
		return DecodeStatus::Corrupt;
	}

	out.outputDir.assign (reinterpret_cast<const char*> (data + offset), dirLen);

	out.modelIndex = clampIndex (model, kModelCount);
	if (out.modelIndex != model)
		appendNote (note, "引擎下标越界，已钳到合法值");

	out.tracksMask = mask & kTracksAllMask;
	if (out.tracksMask != mask)
		appendNote (note, "状态里有未知轨道位，已忽略");

	out.quality = clampIndex (quality, kQualityCount);
	if (out.quality != quality)
		appendNote (note, "质量下标越界，已钳到合法值");

	out.device = clampIndex (device, kDeviceCount);
	if (out.device != device)
		appendNote (note, "设备下标越界，已钳到合法值");

	out.overwrite = (overwrite != 0);
	return DecodeStatus::Ok;
}

} // namespace StemDeck
