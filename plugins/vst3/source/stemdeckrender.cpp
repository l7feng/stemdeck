//-----------------------------------------------------------------------------
// StemDeck VST3 壳——ARA 播放渲染的纯数学部分。见 stemdeckrender.h 的口径说明。
//-----------------------------------------------------------------------------
#include "stemdeckrender.h"

#include <algorithm>
#include <cmath>

namespace StemDeck {

bool mapSongSampleToSource (const PlaybackRegionTiming& timing, int64_t regionStartSongSample,
                            int64_t songSample, double& sourceSample)
{
	if (!(timing.playbackSampleRate > 0.0) || !(timing.sourceSampleRate > 0.0) ||
	    !(timing.playbackDuration > 0.0) || !(timing.modificationDuration > 0.0))
		return false;

	const double deltaSamples =
	    static_cast<double> (songSample - regionStartSongSample);
	const double ratio = deltaSamples / (timing.playbackSampleRate * timing.playbackDuration);
	if (!(ratio >= 0.0) || ratio > 1.0)
		return false;

	sourceSample = (timing.modificationStartTime + ratio * timing.modificationDuration) *
	               timing.sourceSampleRate;
	return true;
}

bool samplePlanarLinear (const float* const* channels, int channelCount, int channel,
                         double sourceSample, int64_t sourceSampleCount, float& value)
{
	if (!channels || channel < 0 || channel >= channelCount || sourceSampleCount <= 0)
		return false;

	const double maxIndex = static_cast<double> (sourceSampleCount - 1);
	if (!(sourceSample >= 0.0) || sourceSample > maxIndex)
		return false;

	const auto index = static_cast<int64_t> (sourceSample);
	const double fraction = sourceSample - static_cast<double> (index);
	const float* data = channels[channel];
	if (!data)
		return false;

	if (index >= sourceSampleCount - 1 || fraction <= 0.0)
	{
		value = data[index];
		return true;
	}
	const float a = data[index];
	const float b = data[index + 1];
	value = a + static_cast<float> ((b - a) * fraction);
	return true;
}

void mixRegionIntoOutput (float* const* output, int outputChannelCount,
                          int64_t bufferStartSongSample, int64_t samplesToRender,
                          int64_t regionStartSongSample, int64_t regionEndSongSample,
                          const PlaybackRegionTiming& timing,
                          const float* const* sourceChannels, int sourceChannelCount,
                          int64_t sourceSampleCount, float gain)
{
	if (!output || outputChannelCount <= 0 || samplesToRender <= 0 || !sourceChannels ||
	    sourceChannelCount <= 0)
		return;

	const int64_t overlapStart = std::max (bufferStartSongSample, regionStartSongSample);
	const int64_t overlapEnd = std::min (bufferStartSongSample + samplesToRender, regionEndSongSample);
	if (overlapEnd <= overlapStart)
		return;

	if (sourceChannelCount == outputChannelCount)
	{
		for (int64_t songSample = overlapStart; songSample < overlapEnd; ++songSample)
		{
			double sourceSample = 0.0;
			if (!mapSongSampleToSource (timing, regionStartSongSample, songSample, sourceSample))
				continue;
			const int64_t outIndex = songSample - bufferStartSongSample;
			for (int c = 0; c < outputChannelCount; ++c)
			{
				float value = 0.0f;
				if (samplePlanarLinear (sourceChannels, sourceChannelCount, c, sourceSample,
				                        sourceSampleCount, value))
					output[c][outIndex] += value * gain;
			}
		}
		return;
	}

	const float scale = (sourceChannelCount > 1) ? 1.0f / static_cast<float> (sourceChannelCount)
	                                             : 1.0f;
	for (int64_t songSample = overlapStart; songSample < overlapEnd; ++songSample)
	{
		double sourceSample = 0.0;
		if (!mapSongSampleToSource (timing, regionStartSongSample, songSample, sourceSample))
			continue;

		float mono = 0.0f;
		for (int c = 0; c < sourceChannelCount; ++c)
		{
			float value = 0.0f;
			if (samplePlanarLinear (sourceChannels, sourceChannelCount, c, sourceSample,
			                        sourceSampleCount, value))
				mono += value;
		}
		mono *= scale * gain;
		const int64_t outIndex = songSample - bufferStartSongSample;
		for (int c = 0; c < outputChannelCount; ++c)
			output[c][outIndex] += mono;
	}
}

} // namespace StemDeck
