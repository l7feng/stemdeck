//-----------------------------------------------------------------------------
// StemDeck VST3 壳——服务结果图层装配的无界面单测。
//
// 不依赖 SDK/ARA：用 writeFloatWav 造几份结果文件，核对轨道位映射、重复/未知/
// 缺失/采样率不一致的跳过与警告、独奏优先的播放筛选。
//-----------------------------------------------------------------------------
#include "stemdeckstem.h"
#include "stemdecktracks.h"
#include "stemdeckwav.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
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

std::string utf8Of (const std::filesystem::path& path)
{
	return path.u8string ();
}

bool writeLayer (const std::filesystem::path& path, double sampleRate, float left, float right)
{
	WavAudio audio;
	audio.sampleRate = sampleRate;
	audio.channels = {{left, left * 0.5f}, {right, right * 0.5f}};
	std::string error;
	return writeFloatWav (utf8Of (path), audio, error);
}

bool hasWarning (const std::vector<std::string>& warnings, const std::string& needle)
{
	for (const std::string& warning : warnings)
	{
		if (warning.find (needle) != std::string::npos)
			return true;
	}
	return false;
}

//------------------------------------------------------------------------
void testMaskAndAudible ()
{
	for (size_t i = 0; i < kTrackCount; ++i)
	{
		CHECK (trackMaskForKey (kTracks[i].key) == kTracks[i].mask);
	}
	CHECK (trackMaskForKey ("") == 0);
	CHECK (trackMaskForKey ("guitar") == 0);
	CHECK (trackMaskForKey ("Speech") == 0); // 内部 key 全小写，大小写不宽容

	const uint32_t speech = trackMaskForKey ("speech");
	const uint32_t drums = trackMaskForKey ("drums");

	// 无独奏：看开／关掩码；未知轨道一律不响。
	CHECK (isLayerAudible (speech, speech, 0));
	CHECK (!isLayerAudible (speech, drums, 0));
	CHECK (!isLayerAudible (0, 0xFFFFFFFFu, 0));

	// 有独奏：独奏优先，即使开／关掩码里没有它。
	CHECK (isLayerAudible (speech, 0, speech));
	CHECK (!isLayerAudible (speech, 0xFFFFFFFFu, drums));
	CHECK (isLayerAudible (speech, drums, speech | drums));
}

//------------------------------------------------------------------------
void testLoadSnapshot (const std::filesystem::path& dir)
{
	const std::filesystem::path speechPath = dir / "clip_speech.wav";
	const std::filesystem::path duplicatePath = dir / "clip_speech_dup.wav";
	const std::filesystem::path drumsPath = dir / "clip_drums.wav";
	const std::filesystem::path bassPath = dir / "clip_bass.wav";
	CHECK (writeLayer (speechPath, 48000.0, 0.5f, -0.5f));
	CHECK (writeLayer (duplicatePath, 48000.0, 0.9f, -0.9f));
	CHECK (writeLayer (drumsPath, 48000.0, 0.25f, -0.25f));
	CHECK (writeLayer (bassPath, 44100.0, 0.1f, -0.1f));

	std::vector<StemOutputFile> outputs;
	outputs.push_back ({"speech", utf8Of (speechPath)});
	outputs.push_back ({"guitar", utf8Of (drumsPath)}); // 未知轨道
	outputs.push_back ({"speech", utf8Of (duplicatePath)}); // 重复，保留第一份
	outputs.push_back ({"drums", utf8Of (drumsPath)});
	outputs.push_back ({"bass", utf8Of (bassPath)}); // 采样率与前面不一致
	outputs.push_back ({"other", ""});               // 没有路径

	StemSnapshot snapshot;
	std::string error;
	std::vector<std::string> warnings;
	CHECK (loadStemSnapshot (outputs, snapshot, error, &warnings));
	CHECK (error.empty ());
	CHECK (snapshot.sampleRate == 48000.0);
	CHECK (snapshot.layers.size () == 2);
	if (snapshot.layers.size () == 2)
	{
		CHECK (snapshot.layers[0].key == "speech");
		CHECK (snapshot.layers[0].trackMask == trackMaskForKey ("speech"));
		CHECK (snapshot.layers[0].channels.size () == 2);
		CHECK (snapshot.layers[0].channels[0][0] == 0.5f); // 第一份，不是重复的 0.9

		CHECK (snapshot.layers[1].key == "drums");
		CHECK (snapshot.layers[1].trackMask == trackMaskForKey ("drums"));
	}
	CHECK (warnings.size () == 4);
	CHECK (hasWarning (warnings, "未知轨道 guitar"));
	CHECK (hasWarning (warnings, "重复"));
	CHECK (hasWarning (warnings, "采样率"));
	CHECK (hasWarning (warnings, "没有文件路径"));
	CHECK (hasWarning (warnings, "other"));

	// 没有输出：显式失败。
	CHECK (!loadStemSnapshot ({}, snapshot, error));
	CHECK (!error.empty ());

	// 只有未知/坏路径：失败信息带上第一条警告。
	std::vector<StemOutputFile> badOnly;
	badOnly.push_back ({"guitar", utf8Of (drumsPath)});
	badOnly.push_back ({"bass", ""});
	error.clear ();
	std::vector<std::string> badWarnings;
	CHECK (!loadStemSnapshot (badOnly, snapshot, error, &badWarnings));
	CHECK (error.find ("没有可用的图层音频") != std::string::npos);
	CHECK (!badWarnings.empty ());
	CHECK (error.find (badWarnings.front ()) != std::string::npos);

	// 文件读不出来：跳过并给警告；全坏时失败。
	std::vector<StemOutputFile> missing;
	missing.push_back ({"speech", utf8Of (dir / "nope.wav")});
	error.clear ();
	warnings.clear ();
	CHECK (!loadStemSnapshot (missing, snapshot, error, &warnings));
	CHECK (warnings.size () == 1);
	CHECK (hasWarning (warnings, "读取失败"));
}

} // namespace

//------------------------------------------------------------------------
int main ()
{
	const auto stamp = std::chrono::high_resolution_clock::now ().time_since_epoch ().count ();
	const std::filesystem::path dir =
	    std::filesystem::temp_directory_path () / ("stemdeck_stem_test_" + std::to_string (stamp));
	std::error_code ec;
	std::filesystem::create_directories (dir, ec);
	if (ec)
	{
		std::printf ("无法创建临时目录：%s\n", ec.message ().c_str ());
		return 1;
	}

	testMaskAndAudible ();
	testLoadSnapshot (dir);

	std::filesystem::remove_all (dir, ec);
	std::printf ("stemdeck_stem_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
