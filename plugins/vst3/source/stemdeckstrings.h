//-----------------------------------------------------------------------------
// StemDeck VST3 壳——用户可见文案的集中字符串表。
//
// 当前只有 zh-CN；结构按「语言包」设计，后续加英文时补一份同形的 UiText 即可，
// 调用方只认 uiText()，不认具体语言（切换语言时只改 uiText() 返回哪一份）。
//
// 口径（2026-12-09 人类定稿）：
//   Model → 模型；值 Bandit／MDX23C／Demucs 保留英文原名
//   Speech／Music／Sfx／Vocals／Instrumental／Drums／Bass／Other
//     → 语音／音乐／音效／人声／伴奏／鼓／贝斯／其他
//   Quality → 质量；标准／精细／快速，后两档标「未接服务」
//   Device → 设备；GPU／CPU 保留
//   Overwrite → 覆盖；关／开
//   Progress → 进度
//
// 只放静态文案。带动态内容的提示（时长、路径、错误码）留在生成它的模块里。
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>

namespace StemDeck {

struct UiText
{
	//--- 参数标题（宿主通用编辑器里显示；视图里的行标签另给）---
	const char* paramModel;
	const char* paramTracks; // 轨道分组标签（不进参数）
	const char* paramQuality;
	const char* paramDevice;
	const char* paramOverwrite;
	const char* paramProgress;

	//--- 参数值（下标与 kModels／kTracks／kQualities／kDevices 一致）---
	const char* const* modelValues;
	const char* const* trackValues;
	const char* const* qualityValues;
	const char* const* deviceValues;
	const char* overwriteOff;
	const char* overwriteOn;

	//--- 编辑器 ---
	const char* windowTitle;   // 窗口标题（Win32 注册/创建用）
	const char* viewTitle;     // 视图里的大标题
	const char* labelModel;
	const char* labelTracks;
	const char* labelQuality;
	const char* labelDevice;
	const char* labelOverwrite;
	const char* labelOutputDir;
	const char* labelInput;
	const char* buttonBrowse;
	const char* buttonRun;
	const char* buttonCancel;
	const char* placeholderOutputDir;
	const char* placeholderInput;
	const char* statusIdle;
	const char* statusNoController;
	const char* statusUnreadable;
	const char* statusSeparator; // 状态行里拼接「状态说明」用
	const char* filterAudio;     // 文件对话框筛选名
	const char* filterAll;

	//--- S2 视觉改版（设计稿 C）新增的分组标题与轨道状态字 ---
	const char* sectionEngine;    // 引擎
	const char* sectionTracks;    // 轨道
	const char* sectionIo;        // 输入与输出
	const char* stateUnavailable; // 不可用
};

// 当前语言包（zh-CN）。
const UiText& uiText ();

} // namespace StemDeck
