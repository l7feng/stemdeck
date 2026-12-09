//-----------------------------------------------------------------------------
// StemDeck VST3 壳——视图与处理器之间的窄接口（纯 C++，不引 SDK）。
//
// 视图只拿到 IEditController（读参数）和这个接口（改参数、改输出目录）。
// 好处：视图不需要 include vstsinglecomponenteffect.h——那个头文件靠宏把
// IEditController 的 setState／getState 改名成 setEditorState／getEditorState，
// 谁先 include 谁的命名就变，视图里混进来很容易踩。
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <string>

namespace StemDeck {

class IStemDeckHost
{
public:
	virtual ~IStemDeckHost () = default;

	// 视图改参数：内部走 beginEdit／performEdit／endEdit，并同步处理侧取值。
	// paramId 是 VST3 的 ParamID（uint32），normalized ∈ [0,1]。
	virtual void editParamFromView (uint32_t paramId, double normalized) = 0;

	// 输出目录不是参数（VST3 没有字符串参数），只进状态块。
	virtual std::string outputDir () const = 0;
	virtual void setOutputDir (const std::string& utf8) = 0;

	// 最近一次状态读写的说明（成功／钳制／拒绝原因），给界面状态行显示。
	virtual std::string lastStateNote () const = 0;
};

} // namespace StemDeck
