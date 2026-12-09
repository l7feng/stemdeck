//-----------------------------------------------------------------------------
// StemDeck VST3 壳——编辑器视图（Win32 子窗口）。
//
// M1 只做「窗口能开、能看到当前引擎、自动化改参数时窗口跟着变」。
// 按裁决不引 VSTGUI：M2 起换成 Win32＋Direct2D 自绘骨架，皮肤体系留 S5。
//-----------------------------------------------------------------------------
#pragma once

#include "public.sdk/source/common/pluginview.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace Steinberg {
namespace Vst {
class EditController;
}
} // namespace Steinberg

namespace StemDeck {

class StemDeckView : public Steinberg::CPluginView
{
public:
	StemDeckView (Steinberg::Vst::EditController* controller, const Steinberg::ViewRect& rect);
	~StemDeckView () SMTG_OVERRIDE;

	//--- IPlugView ---
	Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API removed () SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API onSize (Steinberg::ViewRect* newSize) SMTG_OVERRIDE;

	// 窗口过程要静态注册，所以放在 public。
	static LRESULT CALLBACK wndProc (HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

private:
	LRESULT handleMessage (HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
	void draw (HDC hdc);

	Steinberg::Vst::EditController* controller {nullptr}; // 不持有
	HWND hwnd {nullptr};
};

} // namespace StemDeck
