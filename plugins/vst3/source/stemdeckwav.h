//-----------------------------------------------------------------------------
// StemDeck VST3 壳——WAV 读写（纯 C++，不引 SDK）。
//
// 只做本壳需要的两件事：
//   * 把 ARA 片段缓存写成 32-bit float WAV，交给 S1 分轨服务；
//   * 把服务返回的 WAV（32-bit float，也兼容常见 PCM）读回平面浮点，
//     作为 ARA 播放图层。
//
// 路径一律 UTF-8；Windows 上经 std::filesystem::u8path 转宽字符，
// 中文/空格路径不需要调用方自己处理。
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace StemDeck {

// 平面浮点音频：[通道][样本]，各通道样本数必须一致。
struct WavAudio
{
	double sampleRate {0.0};
	std::vector<std::vector<float>> channels;

	size_t channelCount () const { return channels.size (); }
	int64_t sampleCount () const
	{
		return channels.empty () ? 0 : static_cast<int64_t> (channels[0].size ());
	}
};

// 写 32-bit IEEE float WAV（PCM 3）。失败返回 false，error 给可显示的原因。
// 父目录不存在会创建；不会覆盖已有文件时自动改名——这里按调用方给的路径直接写，
// 临时目录由调用方保证唯一。
bool writeFloatWav (const std::string& utf8Path, const WavAudio& audio, std::string& error);

// 读 WAV。支持 IEEE float（32/64）与 PCM（8/16/24/32）、
// WAVE_FORMAT_EXTENSIBLE；统一转成 [通道][样本] 的 float。
// 失败返回 false，audio 保持未定义前先清空。
bool readWavFile (const std::string& utf8Path, WavAudio& audio, std::string& error);

} // namespace StemDeck
