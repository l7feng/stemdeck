//-----------------------------------------------------------------------------
// StemDeck VST3 壳——分离结果图层装配实现。口径见 stemdeckstem.h。
//-----------------------------------------------------------------------------
#include "stemdeckstem.h"

#include "stemdecktracks.h"
#include "stemdeckwav.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace StemDeck {

namespace {

void addWarning (std::vector<std::string>* warnings, const std::string& text)
{
	if (warnings)
		warnings->push_back (text);
}

bool sameSampleRate (double a, double b)
{
	return std::fabs (a - b) <= 1e-6 * std::max (1.0, std::fabs (a));
}

} // namespace

//------------------------------------------------------------------------
uint32_t trackMaskForKey (const std::string& key) noexcept
{
	for (size_t i = 0; i < kTrackCount; ++i)
	{
		if (key == kTracks[i].key)
			return kTracks[i].mask;
	}
	return 0;
}

//------------------------------------------------------------------------
bool loadStemSnapshot (const std::vector<StemOutputFile>& outputs, StemSnapshot& snapshot,
                       std::string& error, std::vector<std::string>* warnings)
{
	error.clear ();
	snapshot = StemSnapshot {};

	if (outputs.empty ())
	{
		error = "分离服务没有返回任何图层文件";
		return false;
	}

	std::set<std::string> seenKeys;
	double sampleRate = 0.0;
	bool haveRate = false;

	for (const StemOutputFile& output : outputs)
	{
		if (output.path.empty ())
		{
			addWarning (warnings, "图层 " + output.key + " 没有文件路径，已跳过");
			continue;
		}
		const uint32_t mask = trackMaskForKey (output.key);
		if (mask == 0)
		{
			addWarning (warnings, "服务返回了未知轨道 " + output.key + "，已跳过");
			continue;
		}
		if (!seenKeys.insert (output.key).second)
		{
			addWarning (warnings, "图层 " + output.key + " 重复，保留第一份");
			continue;
		}

		WavAudio wav;
		std::string readError;
		if (!readWavFile (output.path, wav, readError))
		{
			addWarning (warnings, "图层 " + output.key + " 读取失败：" + readError);
			continue;
		}
		if (!(wav.sampleRate > 0.0) || wav.channels.empty () || wav.sampleCount () <= 0)
		{
			addWarning (warnings, "图层 " + output.key + " 没有可用样本，已跳过");
			continue;
		}
		if (!haveRate)
		{
			sampleRate = wav.sampleRate;
			haveRate = true;
		}
		else if (!sameSampleRate (sampleRate, wav.sampleRate))
		{
			addWarning (warnings, "图层 " + output.key + " 采样率与其它图层不一致，已跳过");
			continue;
		}

		StemLayerSnapshot layer;
		layer.key = output.key;
		layer.trackMask = mask;
		layer.channels = std::move (wav.channels);
		snapshot.layers.push_back (std::move (layer));
	}

	if (snapshot.layers.empty ())
	{
		error = "分离结果里没有可用的图层音频";
		if (warnings && !warnings->empty ())
			error += "：" + warnings->front ();
		return false;
	}
	snapshot.sampleRate = sampleRate;
	return true;
}

} // namespace StemDeck
