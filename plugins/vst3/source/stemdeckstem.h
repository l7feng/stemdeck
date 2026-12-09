//-----------------------------------------------------------------------------
// StemDeck VST3 壳——分离结果图层的数据结构与装配（纯 C++，不引 SDK/ARA）。
//
// 服务返回若干 `<base>_<key>.wav`；这里把文件读成平面浮点图层，按轨道 key
// 映射到状态位，供 ARA 渲染器在播放时按静音/独奏筛选。
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace StemDeck {

// 一层分离结果：整段音频 + 它对应的轨道位。
struct StemLayerSnapshot
{
	std::string key;       // 轨道内部 key（全小写）
	uint32_t trackMask {0}; // kTracks 里的位；0＝未知轨道，不参与播放
	std::vector<std::vector<float>> channels; // [通道][样本]
};

struct StemSnapshot
{
	double sampleRate {0.0};
	std::vector<StemLayerSnapshot> layers;
};

// 服务输出描述：key 用于映射轨道，path 是 UTF-8 绝对路径。
struct StemOutputFile
{
	std::string key;
	std::string path;
};

// 轨道 key → 状态位；未知 key 返回 0。
uint32_t trackMaskForKey (const std::string& key) noexcept;

// 播放筛选：有独奏时独奏优先，否则看静音掩码。未知轨道（mask=0）一律不播放。
inline bool isLayerAudible (uint32_t trackMask, uint32_t audibleMask,
                            uint32_t soloMask) noexcept
{
	if (trackMask == 0)
		return false;
	if (soloMask != 0)
		return (trackMask & soloMask) != 0;
	return (trackMask & audibleMask) != 0;
}

// 把服务输出文件装配成快照。要求至少一层可用、各层采样率一致；
// 读失败/未知 key/重复 key/采样率不一致会写进 warnings 并跳过该层，
// 没有任何可用层时返回 false，error 给原因。
bool loadStemSnapshot (const std::vector<StemOutputFile>& outputs, StemSnapshot& snapshot,
                       std::string& error, std::vector<std::string>* warnings = nullptr);

} // namespace StemDeck
