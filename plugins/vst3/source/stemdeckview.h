//-----------------------------------------------------------------------------
// StemDeck VST3 壳——编辑器视图（Win32 子窗口 + Direct2D/DirectWrite 自绘）。
//
// M2 只做骨架：布局、缩放、参数点击、输出目录选择，全部代码路径都要能编译，
// 但本轮不做开窗验证（用户明确要求全程无界面）。
//
// 缩放口径：
//   * 宿主通过 IPlugViewContentScaleSupport 给内容缩放时用它；
//   * 宿主不给时退回窗口 DPI（GetDpiForWindow）／96。
//   * 渲染目标的 DPI 设成 96×缩放，于是全部绘制与布局都在 DIP 里写，
//     100%／125%／150% 三档只改这一个数，文字与刻度不会糊。
// 皮肤体系（位图底板、1x/2x 资源、中英切换）留 S5。
//-----------------------------------------------------------------------------
#pragma once

#include "public.sdk/source/common/pluginview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Steinberg {
namespace Vst {
class IEditController;
}
} // namespace Steinberg

namespace StemDeck {

class IStemDeckHost;

class StemDeckView : public Steinberg::CPluginView, public Steinberg::IPlugViewContentScaleSupport
{
public:
	// 设计尺寸（DIP）。实际像素尺寸＝设计尺寸 × 缩放。
	static constexpr Steinberg::int32 kDesignWidth = 560;
	static constexpr Steinberg::int32 kDesignHeight = 358;

	StemDeckView (Steinberg::Vst::IEditController* controller, IStemDeckHost* host,
	              const Steinberg::ViewRect& rect);
	~StemDeckView () SMTG_OVERRIDE;

	//--- IPlugView ---
	Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API removed () SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API getSize (Steinberg::ViewRect* size) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API onSize (Steinberg::ViewRect* newSize) SMTG_OVERRIDE;

	//--- IPlugViewContentScaleSupport ---
	Steinberg::tresult PLUGIN_API setContentScaleFactor (ScaleFactor factor) SMTG_OVERRIDE;

	// 窗口过程要静态注册，所以放在 public。
	static LRESULT CALLBACK wndProc (HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

	//--- FUnknown ---
	OBJ_METHODS (StemDeckView, CPluginView)
	DEFINE_INTERFACES
		DEF_INTERFACE (IPlugView)
		DEF_INTERFACE (IPlugViewContentScaleSupport)
	END_DEFINE_INTERFACES (CPluginView)
	REFCOUNT_METHODS (CPluginView)

private:
	enum class ItemKind
	{
		Title,
		Label,
		ParamBox, // 列表参数：点击切到下一档
		Toggle,   // 两态参数：点击翻转
		PathBox,  // 输出目录显示（只读）
		InputBox, // 输入音频显示（只读）
		Button,   // 浏览…
		RunButton,
		CancelButton,
		Progress,
		Status
	};

	struct Item
	{
		ItemKind kind {ItemKind::Label};
		D2D1_RECT_F rect {0.f, 0.f, 0.f, 0.f};
		uint32_t paramId {0};
		bool forInput {false}; // 两个「浏览…」按钮靠它区分：true＝选输入音频
		std::wstring text;
	};

	LRESULT handleMessage (HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

	//--- 资源 ---
	void ensureFactories ();
	bool ensureRenderTarget ();
	void createBrushes ();
	void releaseDeviceResources ();
	void releaseAll ();

	//--- 缩放与布局 ---
	static UINT queryDpi (HWND target);
	float effectiveScale () const;
	void refreshScale ();
	void applyScaleToRenderTarget ();
	void resizeRenderTarget ();
	void layout ();

	//--- 绘制 ---
	void draw ();
	void drawItem (const Item& item);
	void drawText (const std::wstring& text, const D2D1_RECT_F& rect, IDWriteTextFormat* format,
	               ID2D1Brush* brush);
	void fillRound (const D2D1_RECT_F& rect, ID2D1Brush* brush);
	void strokeRound (const D2D1_RECT_F& rect, ID2D1Brush* brush);

	//--- 参数与交互 ---
	double paramNormalized (uint32_t paramId) const;
	std::wstring paramText (uint32_t paramId) const;
	std::wstring statusText () const;
	bool trackBelongsToCurrentModel (uint32_t paramId) const;
	static size_t itemCountForParam (uint32_t paramId);
	void onClick (float dipX, float dipY);
	void cycleParam (uint32_t paramId);
	void browseOutputDir ();
	void browseInputFile ();

	Steinberg::Vst::IEditController* controller {nullptr}; // 不持有
	IStemDeckHost* host {nullptr};                          // 不持有

	HWND hwnd {nullptr};
	UINT windowDpi {96};
	float contentScale {0.f}; // 宿主给的内容缩放；0＝没给，退回 DPI

	ID2D1Factory* d2dFactory {nullptr};
	ID2D1HwndRenderTarget* renderTarget {nullptr};
	IDWriteFactory* dwriteFactory {nullptr};
	IDWriteTextFormat* fontTitle {nullptr};
	IDWriteTextFormat* fontBody {nullptr};
	IDWriteTextFormat* fontSmall {nullptr};
	IDWriteTextFormat* fontButton {nullptr};
	ID2D1SolidColorBrush* brushBg {nullptr};
	ID2D1SolidColorBrush* brushPanel {nullptr};
	ID2D1SolidColorBrush* brushBorder {nullptr};
	ID2D1SolidColorBrush* brushText {nullptr};
	ID2D1SolidColorBrush* brushDim {nullptr};
	ID2D1SolidColorBrush* brushAccent {nullptr};

	std::vector<Item> items;
	float layoutWidth {-1.f};
	float layoutHeight {-1.f};
	float layoutScale {-1.f};
};

} // namespace StemDeck
