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
#include <utility>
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
	// S2 视觉改版：按设计稿 C「石墨紧凑」定为 820×608。
	static constexpr Steinberg::int32 kDesignWidth = 820;
	static constexpr Steinberg::int32 kDesignHeight = 608;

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

	// 离屏渲染：把当前布局画到调用方给的 Direct2D 目标（WIC 位图等），不创建窗口。
	// 只用于布局检查／测试；target 的 DPI 由调用方设置，宽高按 DIP 给。
	bool renderPreview (ID2D1RenderTarget* target, float widthDip, float heightDip);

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
		ParamBox,        // 列表参数：字段 + 上方小标题，点击切到下一档
		OverwriteSwitch, // 两态参数：标题 + 自绘开关，点击翻转
		TrackCard,       // 轨道开关卡（彩色图标 + 状态字 + 推子观感）
		ClipInfo,        // 片段卡：ARA 片段摘要、样本缓存与图层状态
		RunButton,
		CancelButton,
		Progress, // 进度条 + 左侧标签 + 右侧百分比
		Status
	};

	struct Item
	{
		ItemKind kind {ItemKind::ParamBox};
		D2D1_RECT_F rect {0.f, 0.f, 0.f, 0.f};
		uint32_t paramId {0};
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

	//--- 绘制（设计稿 C「石墨紧凑」：石墨灰底 + 中性蓝强调，彩色只留在轨道图标）---
	ID2D1SolidColorBrush* brush (uint32_t rgb, float alpha = 1.f);
	void draw ();
	bool drawFrame (); // BeginDraw…EndDraw，窗口与离屏预览共用；成功返回 true
	void drawChrome (); // 头部 + 三张分组卡的静态部分
	void drawItem (const Item& item);
	void drawText (const std::wstring& text, const D2D1_RECT_F& rect, IDWriteTextFormat* format,
	               uint32_t rgb, float alpha = 1.f);
	void fillRound (const D2D1_RECT_F& rect, float radius, uint32_t rgb, float alpha = 1.f);
	void strokeRound (const D2D1_RECT_F& rect, float radius, uint32_t rgb, float alpha = 1.f,
	                  float width = 1.f);
	void line (float x0, float y0, float x1, float y1, uint32_t rgb, float alpha = 1.f,
	           float width = 1.f);
	void ellipse (float cx, float cy, float rx, float ry, uint32_t rgb, float alpha, float width);
	void fillEllipse (float cx, float cy, float rx, float ry, uint32_t rgb, float alpha = 1.f);
	void drawChevron (float cx, float cy, uint32_t rgb, float alpha);
	void drawIcon (size_t trackIndex, float cx, float cy, uint32_t rgb, float alpha);

	//--- 参数与交互 ---
	double paramNormalized (uint32_t paramId) const;
	std::wstring paramText (uint32_t paramId) const;
	std::wstring statusText () const;
	bool trackBelongsToCurrentModel (uint32_t paramId) const;
	bool trackSoloed (uint32_t paramId) const;
	bool canRunTask () const;
	static size_t itemCountForParam (uint32_t paramId);
	void onClick (float dipX, float dipY, bool shiftHeld);
	void cycleParam (uint32_t paramId);

	Steinberg::Vst::IEditController* controller {nullptr}; // 不持有
	IStemDeckHost* host {nullptr};                          // 不持有

	HWND hwnd {nullptr};
	UINT windowDpi {96};
	float contentScale {0.f}; // 宿主给的内容缩放；0＝没给，退回 DPI

	ID2D1Factory* d2dFactory {nullptr};
	ID2D1RenderTarget* renderTarget {nullptr}; // 窗口目标或离屏预览目标，不持有
	ID2D1HwndRenderTarget* hwndRenderTarget {nullptr}; // 自己创建、自己释放
	IDWriteFactory* dwriteFactory {nullptr};
	IDWriteTextFormat* fontTitle {nullptr};   // 17 semibold
	IDWriteTextFormat* fontSection {nullptr}; // 10.5 semibold
	IDWriteTextFormat* fontBody {nullptr};    // 13 semibold（轨道名）
	IDWriteTextFormat* fontValue {nullptr};   // 13.5
	IDWriteTextFormat* fontTiny {nullptr};    // 10.5
	IDWriteTextFormat* fontStatus {nullptr};  // 11
	IDWriteTextFormat* fontButton {nullptr};  // 13 semibold，居中
	IDWriteTextFormat* fontPercent {nullptr}; // 11，右对齐
	IDWriteTextFormat* fontChip {nullptr};    // 10.5，居中
	// 画笔按（颜色,透明度）缓存；设备丢失时随设备资源一起释放。
	std::vector<std::pair<uint64_t, ID2D1SolidColorBrush*>> brushCache;

	std::vector<Item> items;
	float layoutWidth {-1.f};
	float layoutHeight {-1.f};
	float layoutScale {-1.f};
	float forcedWidth {-1.f};  // 离屏预览用；-1＝按窗口／设计尺寸
	float forcedHeight {-1.f};
};

} // namespace StemDeck
