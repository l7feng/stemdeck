//-----------------------------------------------------------------------------
// StemDeck VST3 壳——参数 ID。
// 约定：ID 一旦发布就不要改，宿主工程文件与自动化曲线按 ID 存；改了等于旧工程读不回来。
//-----------------------------------------------------------------------------
#pragma once

#include "pluginterfaces/vst/vsttypes.h"

namespace StemDeck {

// 引擎：Bandit / MDX23C / Demucs（列表参数，可自动化）。
constexpr Steinberg::Vst::ParamID kParamModel = 1001;

// 只读：任务进度占位。M2 接上服务后换成真实进度。
constexpr Steinberg::Vst::ParamID kParamProgress = 1002;

} // namespace StemDeck
