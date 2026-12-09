//-----------------------------------------------------------------------------
// StemDeck VST3 壳——参数 ID。
//
// 约定：ID 一旦发布就不要改，宿主工程文件与自动化曲线按 ID 存；改了等于旧工程读不回来。
// 分段：1000 段＝引擎与状态显示，1100 段＝轨道（顺序跟 stemdecktracks.h 的 kTracks），
//       1200 段＝任务参数（质量／设备／覆盖）。
//-----------------------------------------------------------------------------
#pragma once

#include "pluginterfaces/vst/vsttypes.h"

#include "stemdecktracks.h"

namespace StemDeck {

// 引擎：Bandit / MDX23C / Demucs（列表参数，可自动化）。
constexpr Steinberg::Vst::ParamID kParamModel = 1001;

// 只读：任务进度。M2 仍是占位，M3 由任务线程写真实进度。
constexpr Steinberg::Vst::ParamID kParamProgress = 1002;

// 轨道开关：kParamTrackFirst + kTracks 下标。两态（Off／On），可自动化。
constexpr Steinberg::Vst::ParamID kParamTrackFirst = 1101;

// 质量档位（列表）。服务契约里还没有对应字段，见 stemdecktracks.h 的说明。
constexpr Steinberg::Vst::ParamID kParamQuality = 1201;

// 推理设备（列表）：GPU→cuda，CPU→cpu。
constexpr Steinberg::Vst::ParamID kParamDevice = 1202;

// 同名输出是否覆盖（两态）：对应服务契约的 overwrite。
constexpr Steinberg::Vst::ParamID kParamOverwrite = 1203;

inline Steinberg::Vst::ParamID trackParamId (size_t index)
{
	return kParamTrackFirst + static_cast<Steinberg::Vst::ParamID> (index);
}

inline bool isTrackParam (Steinberg::Vst::ParamID id)
{
	return id >= kParamTrackFirst &&
	       id < kParamTrackFirst + static_cast<Steinberg::Vst::ParamID> (kTrackCount);
}

} // namespace StemDeck
