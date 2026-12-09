//-----------------------------------------------------------------------------
// StemDeck VST3 壳——ARA 播放渲染的纯数学部分（不引 SDK，可无界面单测）。
//
// 口径（与 ARA SDK 示例 ARATestPlaybackRenderer 一致，另加时间伸缩）：
//   * 播放位置用「宿主播放采样率」表示；区域在播放时间轴上的起点／时长与
//     在音频修改（源）时间轴上的起点／时长分别给出；
//   * 两者等长且采样率相同时是逐样本恒等映射；
//   * 时长比 != 1（时间伸缩）或采样率不同（宿主工程率 != 源率）时按时间线性
//     映射到源采样位置，取样用线性插值；
//   * 通道数不同时沿用测试插件的口径：先混成单声道（按源通道数归一），
//     再均分到输出各通道。
//
// 这里只做「一个区域 × 一层」的混音；图层静音／独奏与多层求和由渲染器负责。
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>

namespace StemDeck {

struct PlaybackRegionTiming
{
	double playbackStartTime {0.0};       // 区域在播放时间轴上的起点（秒）
	double playbackDuration {0.0};        // 区域在播放时间轴上的时长（秒）
	double modificationStartTime {0.0};   // 区域在音频修改时间轴上的起点（秒）
	double modificationDuration {0.0};    // 区域在音频修改时间轴上的时长（秒）
	double playbackSampleRate {0.0};      // 宿主播放采样率
	double sourceSampleRate {0.0};        // 音频源采样率
};

// 把「播放采样位置」映射到「源采样位置（可为小数）」。regionStartSongSample 是
// 区域起点在播放时间轴上的采样位置，用来消掉 getStartInPlaybackSamples 的取整误差。
// 区域时间退化（时长为 0、采样率非正）或位置落在区域外时返回 false。
bool mapSongSampleToSource (const PlaybackRegionTiming& timing, int64_t regionStartSongSample,
                            int64_t songSample, double& sourceSample);

// 从平面浮点缓存取一个通道的线性插值样本。越界或参数非法返回 false。
bool samplePlanarLinear (const float* const* channels, int channelCount, int channel,
                         double sourceSample, int64_t sourceSampleCount, float& value);

// 把一个区域的源数据混进输出（输出已在别处清零，这里只做累加）。
// output 为平面指针数组；bufferStartSongSample 是本次回调第一个样本的播放位置。
void mixRegionIntoOutput (float* const* output, int outputChannelCount,
                          int64_t bufferStartSongSample, int64_t samplesToRender,
                          int64_t regionStartSongSample, int64_t regionEndSongSample,
                          const PlaybackRegionTiming& timing,
                          const float* const* sourceChannels, int sourceChannelCount,
                          int64_t sourceSampleCount, float gain = 1.0f);

} // namespace StemDeck
