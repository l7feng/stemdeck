//-----------------------------------------------------------------------------
// StemDeck VST3 壳——引擎与轨道的静态表（纯 C++，不引 SDK，单测可以直接用）。
//
// 口径来源：src/stemdeck/catalog.py（DEFAULT_MODEL、TRACK_LABELS）与三个引擎类的 tracks。
// 界面文案统一在 stemdeckstrings.h（当前 zh-CN）；本表只留内部 key 与英文短名
//（参数表核对、日志与错误信息用），内部 key 与输出文件名全小写。
//
// M3 提交任务前必须用服务的 `models` 应答复核这张表；不一致就显式报错，
// 不要静默按其中一边提交（Implement.md「失败显式化」）。
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>

namespace StemDeck {

//------------------------------------------------------------------------
// 轨道。顺序＝参数 ID 顺序（kParamTrackFirst 起）：改顺序等于改参数 ID，
// 旧工程里的自动化与状态块会读错，不要动。
//------------------------------------------------------------------------
struct TrackDef
{
	const char* key;   // 内部 key，全小写；输出文件名 `<输入名>_<key>.wav` 用它
	const char* label; // 中文名（与 stemdeckstrings.h 的 zh-CN 一致）
	const char* title; // 英文短名（参数表核对／日志用，不再作为界面标题）
	uint32_t mask;     // 状态块里的位
};

inline constexpr TrackDef kTracks[] = {
    {"speech", "语音", "Speech", 1u << 0},
    {"music", "音乐", "Music", 1u << 1},
    {"sfx", "音效", "Sfx", 1u << 2},
    {"vocals", "人声", "Vocals", 1u << 3},
    {"instrumental", "伴奏", "Instrumental", 1u << 4},
    {"drums", "鼓", "Drums", 1u << 5},
    {"bass", "贝斯", "Bass", 1u << 6},
    {"other", "其他", "Other", 1u << 7},
};

inline constexpr size_t kTrackCount = sizeof (kTracks) / sizeof (kTracks[0]);

// 与上面 8 位一致；加轨道要同步改这里。
inline constexpr uint32_t kTracksAllMask = 0xFFu;

//------------------------------------------------------------------------
// 引擎（即服务契约里的 engine）。
//------------------------------------------------------------------------
struct ModelDef
{
	const char* key;            // bandit / mdx23c / demucs
	const char* title;          // 参数列表里的名字
	const char* defaultModelId; // catalog.DEFAULT_MODEL[engine]
	uint32_t tracksMask;        // 这个引擎能出的轨道
};

inline constexpr ModelDef kModels[] = {
    {"bandit", "Bandit", "bandit_multi", (1u << 0) | (1u << 1) | (1u << 2)},
    {"mdx23c", "MDX23C", "mdx23c_instvoc_hq", (1u << 3) | (1u << 4)},
    {"demucs", "Demucs", "htdemucs_ft", (1u << 5) | (1u << 6) | (1u << 7) | (1u << 3)},
};

inline constexpr size_t kModelCount = sizeof (kModels) / sizeof (kModels[0]);

//------------------------------------------------------------------------
// 质量档位。
//
// 服务契约（proto.normalize_job）现在没有质量字段，引擎的 options 只来自 models.json。
// Standard＝不覆盖 options，输出与 95 命令行逐样本一致（这是 S2 的验收口径）。
// Fine／Fast 目前没有可下发的参数：M3 提交时遇到非 Standard 必须显式报错，
// 绝不能把参数发出去让服务端静默忽略。补齐需要先扩服务契约并让 CLI 同口径，
// 属于待人类裁决事项。
//------------------------------------------------------------------------
struct QualityDef
{
	const char* title; // 参数列表里的名字
	const char* label; // 界面中文名
};

inline constexpr QualityDef kQualities[] = {
    {"Standard", "标准"},
    {"Fine", "精细"},
    {"Fast", "快速"},
};

inline constexpr size_t kQualityCount = sizeof (kQualities) / sizeof (kQualities[0]);

//------------------------------------------------------------------------
// 推理设备：对应服务契约的 device 字段（cuda / cpu）。
//------------------------------------------------------------------------
struct DeviceDef
{
	const char* title;
	const char* key;
};

inline constexpr DeviceDef kDevices[] = {
    {"GPU", "cuda"},
    {"CPU", "cpu"},
};

inline constexpr size_t kDeviceCount = sizeof (kDevices) / sizeof (kDevices[0]);

//------------------------------------------------------------------------
// 工具函数：与 SDK 的 FromNormalized／ToNormalized 口径一致
//（pluginterfaces/base/futils.h），这样视图里算出来的下标和宿主通用编辑器显示的一致。
//------------------------------------------------------------------------
inline int32_t indexFromNormalized (double normalized, size_t itemCount)
{
	if (itemCount == 0)
		return 0;
	double clamped = normalized;
	if (!(clamped >= 0.0)) // 兼挡 NaN
		clamped = 0.0;
	if (clamped > 1.0)
		clamped = 1.0;
	const int32_t steps = static_cast<int32_t> (itemCount) - 1;
	const int32_t index = static_cast<int32_t> (clamped * static_cast<double> (itemCount));
	return index > steps ? steps : index;
}

inline double normalizedFromIndex (int32_t index, size_t itemCount)
{
	if (itemCount <= 1)
		return 0.0;
	const int32_t steps = static_cast<int32_t> (itemCount) - 1;
	int32_t clamped = index;
	if (clamped < 0)
		clamped = 0;
	if (clamped > steps)
		clamped = steps;
	return static_cast<double> (clamped) / static_cast<double> (steps);
}

inline int32_t clampIndex (int32_t index, size_t itemCount)
{
	if (itemCount == 0)
		return 0;
	const int32_t last = static_cast<int32_t> (itemCount) - 1;
	if (index < 0)
		return 0;
	return index > last ? last : index;
}

} // namespace StemDeck
