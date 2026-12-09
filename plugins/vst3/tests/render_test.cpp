//-----------------------------------------------------------------------------
// StemDeck VST3 壳——ARA 渲染数学的无界面单测。
//
// 覆盖：播放时间 → 源采样位置映射（恒等／时间伸缩／采样率不同）、
// 线性插值取样、区域与输出缓冲部分重叠、通道数换算与多层累加。
// 不链 SDK、不开窗口、不碰宿主。
//-----------------------------------------------------------------------------
#include "stemdeckrender.h"

#include <cmath>
#include <cstdio>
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

#define CHECK_NEAR(actual, expected, eps)                                                \
	do                                                                                   \
	{                                                                                    \
		++g_total;                                                                       \
		const double a_ = (actual);                                                      \
		const double e_ = (expected);                                                    \
		if (std::fabs (a_ - e_) > (eps))                                                 \
		{                                                                                \
			++g_failed;                                                                  \
			std::printf ("FAIL %s:%d  %s = %.9f, want %.9f\n", __FILE__, __LINE__, #actual, \
			             a_, e_);                                                            \
		}                                                                                \
	} while (0)

PlaybackRegionTiming makeTiming (double playbackRate, double sourceRate,
                                 double playbackDuration, double modificationDuration,
                                 double playbackStart = 10.0, double modificationStart = 4.0)
{
	PlaybackRegionTiming timing;
	timing.playbackStartTime = playbackStart;
	timing.playbackDuration = playbackDuration;
	timing.modificationStartTime = modificationStart;
	timing.modificationDuration = modificationDuration;
	timing.playbackSampleRate = playbackRate;
	timing.sourceSampleRate = sourceRate;
	return timing;
}

void testIdentityMapping ()
{
	const double rate = 48000.0;
	const auto timing = makeTiming (rate, rate, 1.0, 1.0);
	const int64_t regionStart = 480000; // 10 s

	double source = -1.0;
	CHECK (mapSongSampleToSource (timing, regionStart, regionStart, source));
	CHECK_NEAR (source, 4.0 * rate, 1e-6); // 修改起点 4 s

	CHECK (mapSongSampleToSource (timing, regionStart, regionStart + 24000, source));
	CHECK_NEAR (source, 4.5 * rate, 1e-6);

	CHECK (mapSongSampleToSource (timing, regionStart, regionStart + 48000, source));
	CHECK_NEAR (source, 5.0 * rate, 1e-6); // 区域末端（半开区间外沿）

	// 区域外
	CHECK (!mapSongSampleToSource (timing, regionStart, regionStart - 1, source));
	CHECK (!mapSongSampleToSource (timing, regionStart, regionStart + 48001, source));
}

void testTimestretchMapping ()
{
	// 播放 2 s 覆盖修改 1 s：播放 1 s 处应到修改 0.5 s。
	const double rate = 48000.0;
	const auto timing = makeTiming (rate, rate, 2.0, 1.0);
	const int64_t regionStart = 480000;

	double source = -1.0;
	CHECK (mapSongSampleToSource (timing, regionStart, regionStart + 48000, source));
	CHECK_NEAR (source, 4.5 * rate, 1e-6);
}

void testResampleMapping ()
{
	// 宿主 44.1 kHz，源 48 kHz，时长都是 1 s：播放 0.5 s → 源 0.5 s = 24000 样本。
	const auto timing = makeTiming (44100.0, 48000.0, 1.0, 1.0);
	const int64_t regionStart = 441000;

	double source = -1.0;
	CHECK (mapSongSampleToSource (timing, regionStart, regionStart + 22050, source));
	CHECK_NEAR (source, 4.5 * 48000.0, 1e-6); // 修改起点 4 s + 半秒
}

void testDegenerateTiming ()
{
	double source = 0.0;
	auto timing = makeTiming (0.0, 48000.0, 1.0, 1.0);
	CHECK (!mapSongSampleToSource (timing, 0, 0, source));
	timing = makeTiming (48000.0, 0.0, 1.0, 1.0);
	CHECK (!mapSongSampleToSource (timing, 0, 0, source));
	timing = makeTiming (48000.0, 48000.0, 0.0, 1.0);
	CHECK (!mapSongSampleToSource (timing, 0, 0, source));
	timing = makeTiming (48000.0, 48000.0, 1.0, 0.0);
	CHECK (!mapSongSampleToSource (timing, 0, 0, source));
}

void testPlanarLinear ()
{
	std::vector<float> ramp = {0.f, 1.f, 2.f, 3.f};
	const float* channels[1] = {ramp.data ()};

	float value = -1.f;
	CHECK (samplePlanarLinear (channels, 1, 0, 1.5, 4, value));
	CHECK_NEAR (value, 1.5, 1e-6);

	CHECK (samplePlanarLinear (channels, 1, 0, 0.25, 4, value));
	CHECK_NEAR (value, 0.25, 1e-6);

	// 只接受 [0, 样本数-1] 内的位置（末端半点不取样，避免越界读）。
	CHECK (samplePlanarLinear (channels, 1, 0, 3.0, 4, value));
	CHECK_NEAR (value, 3.0, 1e-6);

	CHECK (!samplePlanarLinear (channels, 1, 0, -0.1, 4, value));
	CHECK (!samplePlanarLinear (channels, 1, 0, 3.1, 4, value));
	CHECK (!samplePlanarLinear (channels, 1, 0, 3.9, 4, value));
	CHECK (!samplePlanarLinear (channels, 1, 1, 0.0, 4, value)); // 通道越界
	CHECK (!samplePlanarLinear (nullptr, 0, 0, 0.0, 4, value));
}

void testMixIdentityMonoToStereo ()
{
	// 源：100 样本常量 0.5；区域从播放位置 1000 开始；缓冲 1000..1004。
	std::vector<float> source (100, 0.5f);
	const float* sourceChannels[1] = {source.data ()};

	std::vector<float> left (4, 0.f), right (4, 0.f);
	float* output[2] = {left.data (), right.data ()};

	const auto timing = makeTiming (48000.0, 48000.0, 100.0 / 48000.0,
	                                100.0 / 48000.0, 1000.0 / 48000.0, 0.0);
	mixRegionIntoOutput (output, 2, 1000, 4, 1000, 1100, timing, sourceChannels, 1, 100);

	for (int i = 0; i < 4; ++i)
	{
		CHECK_NEAR (left[i], 0.5, 1e-6);
		CHECK_NEAR (right[i], 0.5, 1e-6);
	}
}

void testMixStereoToMonoAndAccumulate ()
{
	// 双声道源（1 与 3）混到单声道输出：按源通道数归一 = (1+3)/2 = 2。
	std::vector<float> a (8, 1.f), b (8, 3.f);
	const float* sourceChannels[2] = {a.data (), b.data ()};

	std::vector<float> out (4, 0.f);
	float* output[1] = {out.data ()};
	const auto timing = makeTiming (48000.0, 48000.0, 8.0 / 48000.0, 8.0 / 48000.0,
	                                0.0, 0.0);
	mixRegionIntoOutput (output, 1, 0, 4, 0, 8, timing, sourceChannels, 2, 8);
	for (float v : out)
		CHECK_NEAR (v, 2.0, 1e-6);

	// 再混一遍（增益 0.5）：应累加到 3.0，证明函数只累加、不清零。
	mixRegionIntoOutput (output, 1, 0, 4, 0, 8, timing, sourceChannels, 2, 8, 0.5f);
	for (float v : out)
		CHECK_NEAR (v, 3.0, 1e-6);
}

void testPartialRegionOverlap ()
{
	// 区域 1102..1106，缓冲 1100..1104：只应写缓冲下标 2、3（其余保持已清零）。
	std::vector<float> source (10, 0.25f);
	const float* sourceChannels[1] = {source.data ()};
	std::vector<float> out (4, 0.f);
	float* output[1] = {out.data ()};

	const auto timing = makeTiming (48000.0, 48000.0, 10.0 / 48000.0, 10.0 / 48000.0,
	                                1102.0 / 48000.0, 0.0);
	mixRegionIntoOutput (output, 1, 1100, 4, 1102, 1106, timing, sourceChannels, 1, 10);

	CHECK_NEAR (out[0], 0.0, 1e-6);
	CHECK_NEAR (out[1], 0.0, 1e-6);
	CHECK_NEAR (out[2], 0.25, 1e-6);
	CHECK_NEAR (out[3], 0.25, 1e-6);
}

void testTimestretchMix ()
{
	// 播放 8 样本对应修改 4 样本：源位置按 0.5 样本步进。
	// 最后一点落在 3.5（越过末样本），按取样口径保持静音。
	std::vector<float> source = {0.f, 1.f, 2.f, 3.f};
	const float* sourceChannels[1] = {source.data ()};
	std::vector<float> out (8, 0.f);
	float* output[1] = {out.data ()};

	const auto timing = makeTiming (48000.0, 48000.0, 8.0 / 48000.0, 4.0 / 48000.0,
	                                0.0, 0.0);
	mixRegionIntoOutput (output, 1, 0, 8, 0, 8, timing, sourceChannels, 1, 4);

	const double expected[8] = {0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 0.0};
	for (int i = 0; i < 8; ++i)
		CHECK_NEAR (out[i], expected[i], 1e-6);
}

} // namespace

//------------------------------------------------------------------------
int main ()
{
	testIdentityMapping ();
	testTimestretchMapping ();
	testResampleMapping ();
	testDegenerateTiming ();
	testPlanarLinear ();
	testMixIdentityMonoToStereo ();
	testMixStereoToMonoAndAccumulate ();
	testPartialRegionOverlap ();
	testTimestretchMix ();

	std::printf ("stemdeck_render_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
