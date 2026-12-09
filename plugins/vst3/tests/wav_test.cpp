//-----------------------------------------------------------------------------
// StemDeck VST3 壳——WAV 读写的无界面单测。
//
// 不依赖 SDK、不开窗口：覆盖 float 往返、PCM 8/16/24/32、WAVE_FORMAT_EXTENSIBLE、
// 错误输入与 UTF-8／中文路径。临时文件只落在系统临时目录，跑完删除。
//-----------------------------------------------------------------------------
#include "stemdeckwav.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace StemDeck;

namespace {

int g_total = 0;
int g_failed = 0;

#define CHECK(cond)                                                                      \
	do                                                                                   \
	{                                                                                    \
		++g_total;                                                                       \
		if (!(cond))                                                                     \
		{                                                                                \
			++g_failed;                                                                  \
			std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                 \
		}                                                                                \
	} while (0)

bool nearly (float a, float b, float epsilon = 1e-6f)
{
	return std::fabs (a - b) <= epsilon;
}

void putU16 (std::vector<uint8_t>& out, uint16_t value)
{
	out.push_back (static_cast<uint8_t> (value & 0xFFu));
	out.push_back (static_cast<uint8_t> ((value >> 8) & 0xFFu));
}

void putU32 (std::vector<uint8_t>& out, uint32_t value)
{
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> ((value >> (8 * i)) & 0xFFu));
}

void putFourCC (std::vector<uint8_t>& out, const char* text)
{
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> (text[i]));
}

// 造一个最小 WAV：tag=1 PCM / 3 IEEE float；extensible 时用 0xFFFE + SubFormat GUID。
std::vector<uint8_t> makeWav (uint16_t formatTag, uint16_t channels, uint32_t sampleRate,
                             uint16_t bitsPerSample, const std::vector<uint8_t>& data,
                             bool extensible)
{
	const uint16_t blockAlign = static_cast<uint16_t> (channels * bitsPerSample / 8);
	const uint32_t byteRate = sampleRate * blockAlign;
	const uint32_t fmtSize = extensible ? 40u : 16u;

	std::vector<uint8_t> body;
	putFourCC (body, "WAVE");
	putFourCC (body, "fmt ");
	putU32 (body, fmtSize);
	putU16 (body, extensible ? 0xFFFE : formatTag);
	putU16 (body, channels);
	putU32 (body, sampleRate);
	putU32 (body, byteRate);
	putU16 (body, blockAlign);
	putU16 (body, bitsPerSample);
	if (extensible)
	{
		putU16 (body, 22);       // cbSize
		putU16 (body, bitsPerSample); // validBits
		putU32 (body, 0);        // channelMask
		// SubFormat GUID：前两字节是格式码，其余是标准尾巴。
		putU16 (body, formatTag);
		putU16 (body, 0x0000);
		putU16 (body, 0x0000);
		putU16 (body, 0x0010);
		const uint8_t tail[8] = {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
		body.insert (body.end (), tail, tail + 8);
	}
	putFourCC (body, "data");
	putU32 (body, static_cast<uint32_t> (data.size ()));
	body.insert (body.end (), data.begin (), data.end ());
	if ((data.size () & 1u) != 0)
		body.push_back (0);

	std::vector<uint8_t> file;
	putFourCC (file, "RIFF");
	putU32 (file, static_cast<uint32_t> (body.size ()));
	file.insert (file.end (), body.begin (), body.end ());
	return file;
}

bool writeBytes (const std::string& utf8Path, const std::vector<uint8_t>& bytes)
{
	const std::filesystem::path path = std::filesystem::u8path (utf8Path);
	std::error_code ec;
	if (!path.parent_path ().empty ())
		std::filesystem::create_directories (path.parent_path (), ec);
	std::ofstream out (path, std::ios::binary | std::ios::trunc);
	if (!out)
		return false;
	out.write (reinterpret_cast<const char*> (bytes.data ()),
	           static_cast<std::streamsize> (bytes.size ()));
	return static_cast<bool> (out);
}

std::string utf8Of (const std::filesystem::path& path)
{
	return path.u8string ();
}

//------------------------------------------------------------------------
void testFloatRoundTrip (const std::filesystem::path& dir)
{
	WavAudio in;
	in.sampleRate = 48000.0;
	in.channels = {
	    {0.0f, -0.25f, 0.5f, 1.0f, -1.0f, 0.125f},
	    {0.1f, 0.2f, 0.3f, 0.4f, -0.5f, -0.6f},
	};

	const std::string path = utf8Of (dir) + u8"/中文 输出/片段 01.wav";
	std::string error;
	CHECK (writeFloatWav (path, in, error));
	CHECK (error.empty ());
	CHECK (std::filesystem::is_regular_file (std::filesystem::u8path (path)));

	WavAudio out;
	CHECK (readWavFile (path, out, error));
	CHECK (error.empty ());
	CHECK (out.sampleRate == in.sampleRate);
	CHECK (out.channelCount () == 2);
	CHECK (out.sampleCount () == 6);
	for (size_t c = 0; c < in.channels.size (); ++c)
	{
		for (size_t i = 0; i < in.channels[c].size (); ++i)
			CHECK (out.channels[c][i] == in.channels[c][i]);
	}

	// 单声道也要能往返。
	WavAudio mono;
	mono.sampleRate = 44100.0;
	mono.channels = {{0.75f, -0.75f}};
	const std::string monoPath = utf8Of (dir) + u8"/单声道.wav";
	CHECK (writeFloatWav (monoPath, mono, error));
	WavAudio monoOut;
	CHECK (readWavFile (monoPath, monoOut, error));
	CHECK (monoOut.channelCount () == 1);
	CHECK (monoOut.sampleCount () == 2);
	CHECK (nearly (monoOut.channels[0][0], 0.75f));
	CHECK (nearly (monoOut.channels[0][1], -0.75f));
}

//------------------------------------------------------------------------
void testPcmFormats (const std::filesystem::path& dir)
{
	std::string error;

	// PCM 8：无符号，128 是零点。
	{
		std::vector<uint8_t> data = {0, 64, 128, 192, 255};
		const std::string path = utf8Of (dir / "pcm8.wav");
		CHECK (writeBytes (path, makeWav (1, 1, 8000, 8, data, false)));
		WavAudio out;
		CHECK (readWavFile (path, out, error));
		CHECK (out.channelCount () == 1);
		CHECK (out.sampleCount () == 5);
		CHECK (nearly (out.channels[0][0], -1.0f));
		CHECK (nearly (out.channels[0][1], -0.5f));
		CHECK (nearly (out.channels[0][2], 0.0f));
		CHECK (nearly (out.channels[0][3], 0.5f));
		CHECK (nearly (out.channels[0][4], 127.0f / 128.0f));
	}

	// PCM 16：-32768／0／32767。
	{
		std::vector<uint8_t> data;
		for (int32_t v : {-32768, -16384, 0, 16384, 32767})
			putU16 (data, static_cast<uint16_t> (static_cast<int16_t> (v)));
		const std::string path = utf8Of (dir / "pcm16.wav");
		CHECK (writeBytes (path, makeWav (1, 1, 44100, 16, data, false)));
		WavAudio out;
		CHECK (readWavFile (path, out, error));
		CHECK (out.sampleCount () == 5);
		CHECK (nearly (out.channels[0][0], -1.0f));
		CHECK (nearly (out.channels[0][1], -0.5f));
		CHECK (nearly (out.channels[0][2], 0.0f));
		CHECK (nearly (out.channels[0][3], 0.5f));
		CHECK (nearly (out.channels[0][4], 32767.0f / 32768.0f));
	}

	// PCM 24：手动算三个字节小端。
	{
		const int32_t values[4] = {-8388608, -4194304, 0, 8388607};
		std::vector<uint8_t> data;
		for (int32_t v : values)
		{
			const uint32_t bits = static_cast<uint32_t> (v);
			data.push_back (static_cast<uint8_t> (bits & 0xFFu));
			data.push_back (static_cast<uint8_t> ((bits >> 8) & 0xFFu));
			data.push_back (static_cast<uint8_t> ((bits >> 16) & 0xFFu));
		}
		const std::string path = utf8Of (dir / "pcm24.wav");
		CHECK (writeBytes (path, makeWav (1, 1, 96000, 24, data, false)));
		WavAudio out;
		CHECK (readWavFile (path, out, error));
		CHECK (out.sampleCount () == 4);
		CHECK (nearly (out.channels[0][0], -1.0f));
		CHECK (nearly (out.channels[0][1], -0.5f));
		CHECK (nearly (out.channels[0][2], 0.0f));
		CHECK (nearly (out.channels[0][3], 8388607.0f / 8388608.0f));
	}

	// PCM 32：双声道，检查去交织顺序。
	{
		std::vector<uint8_t> data;
		for (uint32_t v : {0x7FFFFFFFu, 0x80000000u, 0u, 0x40000000u})
			putU32 (data, v);
		const std::string path = utf8Of (dir / "pcm32.wav");
		CHECK (writeBytes (path, makeWav (1, 2, 48000, 32, data, false)));
		WavAudio out;
		CHECK (readWavFile (path, out, error));
		CHECK (out.channelCount () == 2);
		CHECK (out.sampleCount () == 2);
		CHECK (nearly (out.channels[0][0], 1.0f));
		CHECK (nearly (out.channels[1][0], -1.0f));
		CHECK (nearly (out.channels[0][1], 0.0f));
		CHECK (nearly (out.channels[1][1], 0.5f));
	}
}

//------------------------------------------------------------------------
void testExtensible (const std::filesystem::path& dir)
{
	std::string error;

	// EXTENSIBLE + PCM16：格式码藏在 SubFormat GUID 前两字节。
	{
		std::vector<uint8_t> data;
		for (int32_t v : {-32768, 0, 32767, -16384})
			putU16 (data, static_cast<uint16_t> (static_cast<int16_t> (v)));
		const std::string path = utf8Of (dir) + u8"/扩展 16.wav";
		CHECK (writeBytes (path, makeWav (1, 2, 48000, 16, data, true)));
		WavAudio out;
		CHECK (readWavFile (path, out, error));
		CHECK (out.channelCount () == 2);
		CHECK (out.sampleCount () == 2);
		CHECK (nearly (out.channels[0][0], -1.0f));
		CHECK (nearly (out.channels[0][1], 32767.0f / 32768.0f));
		CHECK (nearly (out.channels[1][0], 0.0f));
		CHECK (nearly (out.channels[1][1], -0.5f));
	}

	// float64：读取时降成 float。
	{
		std::vector<uint8_t> data;
		for (double v : {0.375, -0.625})
		{
			uint8_t bytes[sizeof (double)] = {};
			std::memcpy (bytes, &v, sizeof (v));
			data.insert (data.end (), bytes, bytes + sizeof (v));
		}
		const std::string path = utf8Of (dir / "float64.wav");
		CHECK (writeBytes (path, makeWav (3, 1, 44100, 64, data, false)));
		WavAudio out;
		CHECK (readWavFile (path, out, error));
		CHECK (out.sampleCount () == 2);
		CHECK (nearly (out.channels[0][0], 0.375f));
		CHECK (nearly (out.channels[0][1], -0.625f));
	}
}

//------------------------------------------------------------------------
void testErrors (const std::filesystem::path& dir)
{
	std::string error;

	// 写：空声道、声道长度不一致、采样率非法。
	{
		WavAudio empty;
		CHECK (!writeFloatWav (utf8Of (dir / "empty.wav"), empty, error));
		CHECK (!error.empty ());

		WavAudio mismatch;
		mismatch.sampleRate = 48000.0;
		mismatch.channels = {{0.0f}, {0.0f, 0.1f}};
		CHECK (!writeFloatWav (utf8Of (dir / "mismatch.wav"), mismatch, error));
		CHECK (!error.empty ());

		WavAudio badRate;
		badRate.sampleRate = 0.0;
		badRate.channels = {{0.0f}};
		CHECK (!writeFloatWav (utf8Of (dir / "badrate.wav"), badRate, error));
		CHECK (!error.empty ());
	}

	// 读：文件不存在、截断、缺 data、格式不支持。
	{
		WavAudio out;
		CHECK (!readWavFile (utf8Of (dir / "nope.wav"), out, error));
		CHECK (!error.empty ());

		const std::string truncated = utf8Of (dir / "truncated.wav");
		CHECK (writeBytes (truncated, {'R', 'I', 'F', 'F', 0, 0, 0, 0}));
		CHECK (!readWavFile (truncated, out, error));
		CHECK (!error.empty ());

		const std::string noData = utf8Of (dir / "nodata.wav");
		CHECK (writeBytes (noData, makeWav (1, 1, 44100, 16, {}, false)));
		CHECK (!readWavFile (noData, out, error));
		CHECK (!error.empty ());

		std::vector<uint8_t> data = {0, 0, 0, 0};
		const std::string adpcm = utf8Of (dir / "adpcm.wav");
		CHECK (writeBytes (adpcm, makeWav (2, 1, 44100, 16, data, false)));
		CHECK (!readWavFile (adpcm, out, error));
		CHECK (error.find ("编码") != std::string::npos);
	}
}

} // namespace

//------------------------------------------------------------------------
int main ()
{
	const auto stamp = std::chrono::high_resolution_clock::now ().time_since_epoch ().count ();
	const std::filesystem::path dir = std::filesystem::temp_directory_path () /
	                                  ("stemdeck_wav_test_" + std::to_string (stamp));
	std::error_code ec;
	std::filesystem::create_directories (dir, ec);
	if (ec)
	{
		std::printf ("无法创建临时目录：%s\n", ec.message ().c_str ());
		return 1;
	}

	testFloatRoundTrip (dir);
	testPcmFormats (dir);
	testExtensible (dir);
	testErrors (dir);

	std::filesystem::remove_all (dir, ec);
	std::printf ("stemdeck_wav_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
