//-----------------------------------------------------------------------------
// StemDeck VST3 壳——WAV 读写实现。口径见 stemdeckwav.h。
//-----------------------------------------------------------------------------
#include "stemdeckwav.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>

namespace StemDeck {

namespace {

#if defined(_WIN32)
std::filesystem::path toFsPath (const std::string& utf8)
{
	return std::filesystem::u8path (utf8);
}
#else
std::filesystem::path toFsPath (const std::string& utf8)
{
	return std::filesystem::path (utf8);
}
#endif

void putU16 (std::vector<uint8_t>& out, uint16_t value)
{
	out.push_back (static_cast<uint8_t> (value & 0xFFu));
	out.push_back (static_cast<uint8_t> ((value >> 8) & 0xFFu));
}

void putU32 (std::vector<uint8_t>& out, uint32_t value)
{
	out.push_back (static_cast<uint8_t> (value & 0xFFu));
	out.push_back (static_cast<uint8_t> ((value >> 8) & 0xFFu));
	out.push_back (static_cast<uint8_t> ((value >> 16) & 0xFFu));
	out.push_back (static_cast<uint8_t> ((value >> 24) & 0xFFu));
}

void appendFourCC (std::vector<uint8_t>& out, const char* text)
{
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> (text[i]));
}

uint16_t readU16 (const uint8_t* data)
{
	return static_cast<uint16_t> (data[0]) | (static_cast<uint16_t> (data[1]) << 8);
}

uint32_t readU32 (const uint8_t* data)
{
	return static_cast<uint32_t> (data[0]) | (static_cast<uint32_t> (data[1]) << 8) |
	       (static_cast<uint32_t> (data[2]) << 16) | (static_cast<uint32_t> (data[3]) << 24);
}

bool readBytes (std::ifstream& in, uint8_t* data, size_t size)
{
	in.read (reinterpret_cast<char*> (data), static_cast<std::streamsize> (size));
	return in.good () && static_cast<size_t> (in.gcount ()) == size;
}

bool skipBytes (std::ifstream& in, uint64_t size)
{
	if (size > static_cast<uint64_t> (std::numeric_limits<std::streamoff>::max ()))
		return false;
	in.seekg (static_cast<std::streamoff> (size), std::ios::cur);
	return in.good ();
}

// data 块上限：单层结果再长也不该超过 1 GiB；超过就显式拒绝，
// 不让损坏文件或异常服务应答把插件内存吃光。
constexpr uint64_t kMaxDataBytes = 1ull * 1024 * 1024 * 1024;
constexpr int kMaxChannels = 32;

} // namespace

//------------------------------------------------------------------------
bool writeFloatWav (const std::string& utf8Path, const WavAudio& audio, std::string& error)
{
	error.clear ();
	if (utf8Path.empty ())
	{
		error = "WAV 输出路径为空";
		return false;
	}
	if (!(audio.sampleRate > 0.0) || !std::isfinite (audio.sampleRate) ||
	    audio.sampleRate > 4294967295.0)
	{
		error = "WAV 采样率不合法";
		return false;
	}
	const size_t channelCount = audio.channels.size ();
	if (channelCount == 0 || channelCount > static_cast<size_t> (kMaxChannels))
	{
		error = "WAV 声道数不合法";
		return false;
	}
	const int64_t sampleCount = static_cast<int64_t> (audio.channels[0].size ());
	if (sampleCount <= 0)
	{
		error = "WAV 没有样本";
		return false;
	}
	for (const auto& channel : audio.channels)
	{
		if (static_cast<int64_t> (channel.size ()) != sampleCount)
		{
			error = "WAV 各声道样本数不一致";
			return false;
		}
	}

	if (static_cast<uint64_t> (sampleCount) > kMaxDataBytes / (sizeof (float) * channelCount))
	{
		error = "WAV 数据超过 1 GiB 上限，拒绝写出";
		return false;
	}
	const auto dataBytes = static_cast<uint64_t> (sampleCount) * sizeof (float) * channelCount;
	if (dataBytes + 36ull > 0xFFFFFFFFull)
	{
		error = "WAV 数据超过 RIFF 4 GiB 上限";
		return false;
	}

	std::ofstream out;
	try
	{
		const std::filesystem::path path = toFsPath (utf8Path);
		const std::filesystem::path parent = path.parent_path ();
		if (!parent.empty ())
		{
			std::error_code ec;
			std::filesystem::create_directories (parent, ec);
			if (ec)
			{
				error = "创建 WAV 父目录失败：" + ec.message ();
				return false;
			}
		}
		out.open (path, std::ios::binary | std::ios::trunc);
	}
	catch (const std::exception& exception)
	{
		error = std::string ("打开 WAV 输出失败：") + exception.what ();
		return false;
	}
	if (!out)
	{
		error = "打开 WAV 输出失败：" + utf8Path;
		return false;
	}

	std::vector<uint8_t> header;
	header.reserve (44);
	appendFourCC (header, "RIFF");
	putU32 (header, static_cast<uint32_t> (36ull + dataBytes));
	appendFourCC (header, "WAVE");
	appendFourCC (header, "fmt ");
	putU32 (header, 16);
	putU16 (header, 3); // WAVE_FORMAT_IEEE_FLOAT
	putU16 (header, static_cast<uint16_t> (channelCount));
	putU32 (header, static_cast<uint32_t> (audio.sampleRate));
	putU32 (header, static_cast<uint32_t> (audio.sampleRate) *
	                    static_cast<uint32_t> (channelCount * sizeof (float)));
	putU16 (header, static_cast<uint16_t> (channelCount * sizeof (float)));
	putU16 (header, 32);
	appendFourCC (header, "data");
	putU32 (header, static_cast<uint32_t> (dataBytes));
	out.write (reinterpret_cast<const char*> (header.data ()),
	           static_cast<std::streamsize> (header.size ()));
	if (!out)
	{
		error = "写 WAV 头失败";
		return false;
	}

	constexpr size_t kBlockFrames = 4096;
	std::vector<float> interleaved (kBlockFrames * channelCount);
	size_t frame = 0;
	while (frame < static_cast<size_t> (sampleCount))
	{
		const size_t count = std::min (kBlockFrames, static_cast<size_t> (sampleCount) - frame);
		for (size_t i = 0; i < count; ++i)
		{
			for (size_t c = 0; c < channelCount; ++c)
				interleaved[i * channelCount + c] = audio.channels[c][frame + i];
		}
		out.write (reinterpret_cast<const char*> (interleaved.data ()),
		           static_cast<std::streamsize> (count * channelCount * sizeof (float)));
		if (!out)
		{
			error = "写 WAV 数据失败";
			return false;
		}
		frame += count;
	}
	out.flush ();
	if (!out)
	{
		error = "刷新 WAV 文件失败";
		return false;
	}
	return true;
}

//------------------------------------------------------------------------
bool readWavFile (const std::string& utf8Path, WavAudio& audio, std::string& error)
{
	error.clear ();
	audio = WavAudio {};

	std::ifstream in;
	try
	{
		in.open (toFsPath (utf8Path), std::ios::binary);
	}
	catch (const std::exception& exception)
	{
		error = std::string ("打开 WAV 失败：") + exception.what ();
		return false;
	}
	if (!in)
	{
		error = "打开 WAV 失败：" + utf8Path;
		return false;
	}

	in.seekg (0, std::ios::end);
	const std::streamoff fileSizeOff = in.tellg ();
	if (fileSizeOff < 0)
	{
		error = "读取 WAV 文件大小失败";
		return false;
	}
	const uint64_t fileSize = static_cast<uint64_t> (fileSizeOff);
	in.seekg (0, std::ios::beg);
	if (!in)
	{
		error = "读取 WAV 失败";
		return false;
	}

	uint8_t riff[12] = {};
	if (!readBytes (in, riff, sizeof (riff)) || std::memcmp (riff, "RIFF", 4) != 0 ||
	    std::memcmp (riff + 8, "WAVE", 4) != 0)
	{
		error = "不是合法的 RIFF/WAVE 文件";
		return false;
	}

	bool haveFmt = false;
	uint16_t formatTag = 0;
	uint16_t channels = 0;
	uint32_t sampleRate = 0;
	uint16_t bitsPerSample = 0;
	uint64_t dataOffset = 0;
	uint64_t dataSize = 0;
	bool haveData = false;

	while (static_cast<uint64_t> (in.tellg ()) + 8ull <= fileSize)
	{
		uint8_t chunkHeader[8] = {};
		if (!readBytes (in, chunkHeader, sizeof (chunkHeader)))
		{
			error = "WAV 分块头被截断";
			return false;
		}
		const uint32_t chunkSize = readU32 (chunkHeader + 4);
		const uint64_t paddedSize = static_cast<uint64_t> (chunkSize) + (chunkSize & 1u);

		if (std::memcmp (chunkHeader, "fmt ", 4) == 0)
		{
			if (chunkSize < 16)
			{
				error = "WAV fmt 块长度不足";
				return false;
			}
			uint8_t fmt[40] = {};
			const uint32_t toRead = std::min<uint32_t> (chunkSize, 40);
			if (!readBytes (in, fmt, toRead))
			{
				error = "WAV fmt 块被截断";
				return false;
			}
			formatTag = readU16 (fmt + 0);
			channels = readU16 (fmt + 2);
			sampleRate = readU32 (fmt + 4);
			bitsPerSample = readU16 (fmt + 14);
			if (formatTag == 0xFFFE)
			{
				if (toRead < 40)
				{
					error = "WAVE_FORMAT_EXTENSIBLE 的 fmt 块不足 40 字节";
					return false;
				}
				// SubFormat GUID 的前两字节就是实际格式码。
				formatTag = readU16 (fmt + 24);
			}
			haveFmt = true;
			if (chunkSize > toRead && !skipBytes (in, static_cast<uint64_t> (chunkSize) - toRead))
			{
				error = "WAV fmt 块跳过失败";
				return false;
			}
			if ((chunkSize & 1u) != 0 && !skipBytes (in, 1))
			{
				error = "WAV fmt 补齐字节跳过失败";
				return false;
			}
		}
		else if (std::memcmp (chunkHeader, "data", 4) == 0)
		{
			const std::streamoff offset = in.tellg ();
			if (offset < 0)
			{
				error = "读取 WAV data 偏移失败";
				return false;
			}
			dataOffset = static_cast<uint64_t> (offset);
			dataSize = chunkSize;
			haveData = true;
			if (dataOffset + dataSize > fileSize)
			{
				error = "WAV data 块声明长度超过文件实际大小";
				return false;
			}
			if (!skipBytes (in, dataSize))
			{
				error = "WAV data 块跳过失败";
				return false;
			}
			if ((chunkSize & 1u) != 0 && !skipBytes (in, 1))
			{
				error = "WAV data 补齐字节跳过失败";
				return false;
			}
		}
		else
		{
			if (!skipBytes (in, paddedSize))
			{
				error = "WAV 分块跳过失败";
				return false;
			}
		}
	}

	if (!haveFmt || !haveData)
	{
		error = !haveFmt ? "WAV 缺少 fmt 块" : "WAV 缺少 data 块";
		return false;
	}
	if (formatTag != 1 && formatTag != 3)
	{
		error = "WAV 编码不受支持（只支持 PCM 与 IEEE float）";
		return false;
	}
	if (channels == 0 || channels > static_cast<uint16_t> (kMaxChannels))
	{
		error = "WAV 声道数不合法";
		return false;
	}
	if (sampleRate == 0)
	{
		error = "WAV 采样率为 0";
		return false;
	}
	if ((formatTag == 3 && bitsPerSample != 32 && bitsPerSample != 64) ||
	    (formatTag == 1 && bitsPerSample != 8 && bitsPerSample != 16 && bitsPerSample != 24 &&
	     bitsPerSample != 32))
	{
		error = "WAV 位深不受支持（float 32/64，PCM 8/16/24/32）";
		return false;
	}
	if (dataSize == 0)
	{
		error = "WAV 没有音频数据";
		return false;
	}
	if (dataSize > kMaxDataBytes)
	{
		error = "WAV 音频数据超过 1 GiB 上限";
		return false;
	}

	const uint16_t bytesPerSample = static_cast<uint16_t> (bitsPerSample / 8);
	const uint32_t blockBytes = static_cast<uint32_t> (channels) * bytesPerSample;
	const uint64_t frames = dataSize / blockBytes;
	if (frames == 0)
	{
		error = "WAV data 块不足一帧";
		return false;
	}
	if (frames > static_cast<uint64_t> (std::numeric_limits<int64_t>::max ()))
	{
		error = "WAV 样本数超出范围";
		return false;
	}

	audio.sampleRate = static_cast<double> (sampleRate);
	try
	{
		audio.channels.assign (channels, std::vector<float> (static_cast<size_t> (frames)));
	}
	catch (const std::bad_alloc&)
	{
		error = "WAV 样本内存不足";
		audio = WavAudio {};
		return false;
	}

	in.seekg (static_cast<std::streamoff> (dataOffset), std::ios::beg);
	if (!in)
	{
		error = "定位 WAV data 块失败";
		audio = WavAudio {};
		return false;
	}

	constexpr uint64_t kBlockFrames = 4096;
	const uint64_t blockBytesCount = kBlockFrames * blockBytes;
	std::vector<uint8_t> buffer (static_cast<size_t> (blockBytesCount));
	uint64_t frame = 0;
	while (frame < frames)
	{
		const uint64_t count = std::min (kBlockFrames, frames - frame);
		const size_t bytes = static_cast<size_t> (count * blockBytes);
		if (!readBytes (in, buffer.data (), bytes))
		{
			error = "WAV 数据块被截断";
			audio = WavAudio {};
			return false;
		}
		for (uint64_t i = 0; i < count; ++i)
		{
			for (uint16_t c = 0; c < channels; ++c)
			{
				const uint8_t* sample = buffer.data () + static_cast<size_t> (i * blockBytes) +
				                        static_cast<size_t> (c) * bytesPerSample;
				float value = 0.0f;
				if (formatTag == 3)
				{
					if (bitsPerSample == 32)
					{
						float f = 0.0f;
						std::memcpy (&f, sample, sizeof (f));
						value = f;
					}
					else
					{
						double d = 0.0;
						std::memcpy (&d, sample, sizeof (d));
						value = static_cast<float> (d);
					}
				}
				else if (bitsPerSample == 8)
				{
					value = (static_cast<float> (sample[0]) - 128.0f) / 128.0f;
				}
				else if (bitsPerSample == 16)
				{
					const auto v = static_cast<int16_t> (readU16 (sample));
					value = static_cast<float> (v) / 32768.0f;
				}
				else if (bitsPerSample == 24)
				{
					int32_t v = static_cast<int32_t> (sample[0]) |
					            (static_cast<int32_t> (sample[1]) << 8) |
					            (static_cast<int32_t> (sample[2]) << 16);
					if (v & 0x800000)
						v |= ~0xFFFFFF;
					value = static_cast<float> (v) / 8388608.0f;
				}
				else
				{
					const auto v = static_cast<int32_t> (readU32 (sample));
					value = static_cast<float> (static_cast<double> (v) / 2147483648.0);
				}
				audio.channels[c][static_cast<size_t> (frame + i)] = value;
			}
		}
		frame += count;
	}

	return true;
}

} // namespace StemDeck
