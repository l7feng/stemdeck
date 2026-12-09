//-----------------------------------------------------------------------------
// StemDeck VST3 壳——编辑器视图实现（Win32 + Direct2D + DirectWrite）。
//
// 视觉：S2 设计稿 C「石墨紧凑」——石墨灰底、中性蓝强调、彩色只留在轨道图标；
// 分组卡片、统一自绘下拉、胶囊按钮、紧凑排版。布局与配色参数与
// D:\My-Temporary\_scratch\stemdeck-s2\ui 的设计稿一致（820×608 DIP）。
// 功能与参数逻辑不变：13 个参数、下拉循环、轨道开关、覆盖、浏览、运行/取消、进度只读。
//-----------------------------------------------------------------------------
#include "stemdeckview.h"

#include "stemdeckhost.h"
#include "stemdeckparamids.h"
#include "stemdeckstrings.h"
#include "stemdecktracks.h"

#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "public.sdk/source/main/moduleinit.h"

#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <functional>

namespace StemDeck {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr wchar_t kWindowClass[] = L"StemDeckVst3View";
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshTimerMs = 250;

//--- 设计稿 C「石墨紧凑」主题色 ---
constexpr UINT32 kColorBg = 0x26282D;
constexpr UINT32 kColorSurface = 0x2C2F36;
constexpr UINT32 kColorSurface2 = 0x33373E;
constexpr UINT32 kColorBorder = 0x3C414A;
constexpr UINT32 kColorText = 0xE8EAEE;
constexpr UINT32 kColorDim = 0xA0A6AF;
constexpr UINT32 kColorFaint = 0x777E88;
constexpr UINT32 kColorField = 0x282B31;
constexpr UINT32 kColorFieldBorder = 0x424751;
constexpr UINT32 kColorAccent = 0x77A9FF;
constexpr UINT32 kColorAccentInk = 0x0A1020;
constexpr UINT32 kColorGhost = 0x4B515B;
constexpr float kCardRadius = 5.f;
constexpr float kFieldRadius = 4.f;

// 轨道强调色（彩色只用在图标、图标瓦片与开启状态字上；推子统一中性蓝）。
constexpr UINT32 kTrackColors[kTrackCount] = {
    0x4FC7C0, 0x9A8CF8, 0xE8A85A, 0xE8767A, 0x5D9BFF, 0xD9704A, 0x63C08A, 0x9C93B8};

// 窗口类只注册一次；重复注册（多实例）会返回 ERROR_CLASS_ALREADY_EXISTS。
bool ensureWindowClass ()
{
	static bool done = false;
	if (done)
		return true;

	WNDCLASSEXW wc {};
	wc.cbSize = sizeof (wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = &StemDeckView::wndProc;
	wc.hInstance = getPlatformModuleHandle ();
	wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
	wc.hbrBackground = nullptr; // 整窗由 Direct2D 画，不用系统底色
	wc.lpszClassName = kWindowClass;

	if (RegisterClassExW (&wc) == 0 && GetLastError () != ERROR_CLASS_ALREADY_EXISTS)
		return false;
	done = true;
	return true;
}

std::wstring utf8ToWide (const std::string& utf8)
{
	if (utf8.empty ())
		return {};
	const int needed = MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data (),
	                                        static_cast<int> (utf8.size ()), nullptr, 0);
	if (needed <= 0)
		return {};
	std::wstring wide (static_cast<size_t> (needed), L'\0');
	MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data (),
	                     static_cast<int> (utf8.size ()), wide.data (), needed);
	return wide;
}

std::string wideToUtf8 (const std::wstring& wide)
{
	if (wide.empty ())
		return {};
	const int needed = WideCharToMultiByte (CP_UTF8, 0, wide.data (), static_cast<int> (wide.size ()),
	                                        nullptr, 0, nullptr, nullptr);
	if (needed <= 0)
		return {};
	std::string utf8 (static_cast<size_t> (needed), '\0');
	WideCharToMultiByte (CP_UTF8, 0, wide.data (), static_cast<int> (wide.size ()), utf8.data (),
	                     needed, nullptr, nullptr);
	return utf8;
}

// String128（char16）→ std::wstring。Windows 上 wchar_t 就是 16 位，直接搬。
std::wstring string128ToWide (const String128 text)
{
	std::wstring wide;
	for (int i = 0; i < 128 && text[i] != 0; ++i)
		wide.push_back (static_cast<wchar_t> (text[i]));
	return wide;
}

// 选目录要 COM。宿主主线程通常已经初始化过，RPC_E_CHANGED_MODE 时照用不误，
// 只有自己初始化成功才负责反初始化。
struct ComScope
{
	HRESULT hr;
	bool needUninit;

	ComScope () : hr (CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED)), needUninit (SUCCEEDED (hr))
	{
	}
	~ComScope ()
	{
		if (needUninit)
			CoUninitialize ();
	}
};

D2D1_RECT_F makeRect (float left, float top, float right, float bottom)
{
	D2D1_RECT_F rect {};
	rect.left = left;
	rect.top = top;
	rect.right = right;
	rect.bottom = bottom;
	return rect;
}

uint32_t blendColor (uint32_t a, uint32_t b, float t)
{
	auto ch = [] (uint32_t v, int shift) { return (v >> shift) & 0xFFu; };
	auto mix = [t] (uint32_t x, uint32_t y) {
		return static_cast<uint32_t> (x + (static_cast<float> (y) - static_cast<float> (x)) * t + 0.5f);
	};
	const uint32_t r = mix (ch (a, 16), ch (b, 16));
	const uint32_t g = mix (ch (a, 8), ch (b, 8));
	const uint32_t bl = mix (ch (a, 0), ch (b, 0));
	return (r << 16) | (g << 8) | bl;
}

// 图标用的临时路径（每次绘制创建、画完释放；设备无关，设备丢失不影响）。
ID2D1PathGeometry* createPath (ID2D1Factory* factory,
                               const std::function<void (ID2D1GeometrySink*)>& build)
{
	if (!factory)
		return nullptr;
	ID2D1PathGeometry* geometry = nullptr;
	if (FAILED (factory->CreatePathGeometry (&geometry)) || !geometry)
		return nullptr;
	ID2D1GeometrySink* sink = nullptr;
	if (FAILED (geometry->Open (&sink)) || !sink)
	{
		geometry->Release ();
		return nullptr;
	}
	build (sink);
	sink->Close ();
	sink->Release ();
	return geometry;
}

} // namespace

//------------------------------------------------------------------------
StemDeckView::StemDeckView (IEditController* controller, IStemDeckHost* host,
                            const ViewRect& rect)
: CPluginView (&rect)
, controller (controller)
, host (host)
{
}

//------------------------------------------------------------------------
StemDeckView::~StemDeckView ()
{
	releaseAll ();
	if (hwnd)
	{
		KillTimer (hwnd, kRefreshTimerId);
		DestroyWindow (hwnd);
		hwnd = nullptr;
	}
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::isPlatformTypeSupported (FIDString type)
{
	return FIDStringsEqual (type, kPlatformTypeHWND) ? kResultTrue : kResultFalse;
}

//------------------------------------------------------------------------
UINT StemDeckView::queryDpi (HWND target)
{
	if (!target)
		return 96;
#if defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0A00
	HDC hdc = GetDC (target);
	if (!hdc)
		return 96;
	const int dpi = GetDeviceCaps (hdc, LOGPIXELSX);
	ReleaseDC (target, hdc);
	return dpi > 0 ? static_cast<UINT> (dpi) : 96;
#else
	const UINT dpi = GetDpiForWindow (target);
	return dpi > 0 ? dpi : 96;
#endif
}

//------------------------------------------------------------------------
float StemDeckView::effectiveScale () const
{
	if (contentScale > 0.f)
		return contentScale;
	return static_cast<float> (windowDpi) / 96.f;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::attached (void* parent, FIDString type)
{
	if (!FIDStringsEqual (type, kPlatformTypeHWND))
		return kResultFalse;
	if (!ensureWindowClass ())
		return kResultFalse;

	HWND parentHwnd = static_cast<HWND> (parent);
	windowDpi = queryDpi (parentHwnd);
	const float scale = effectiveScale ();

	hwnd = CreateWindowExW (0, kWindowClass, utf8ToWide (uiText ().windowTitle).c_str (),
	                        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0,
	                        static_cast<int> (std::lround (kDesignWidth * scale)),
	                        static_cast<int> (std::lround (kDesignHeight * scale)), parentHwnd,
	                        nullptr, getPlatformModuleHandle (), this);
	if (!hwnd)
		return kResultFalse;

	ensureFactories ();
	ensureRenderTarget ();
	layout ();

	// 定时重画：自动化改参数时窗口能跟着变；顺带复查 DPI（窗口可能被拖到另一块屏）。
	SetTimer (hwnd, kRefreshTimerId, kRefreshTimerMs, nullptr);

	return CPluginView::attached (parent, type);
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::removed ()
{
	if (hwnd)
	{
		KillTimer (hwnd, kRefreshTimerId);
		DestroyWindow (hwnd);
		hwnd = nullptr;
	}
	releaseAll ();
	return CPluginView::removed ();
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::getSize (ViewRect* size)
{
	if (!size)
		return kResultFalse;
	const float scale = effectiveScale ();
	size->left = 0;
	size->top = 0;
	size->right = static_cast<int32> (std::lround (kDesignWidth * scale));
	size->bottom = static_cast<int32> (std::lround (kDesignHeight * scale));
	return kResultTrue;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::onSize (ViewRect* newSize)
{
	tresult result = CPluginView::onSize (newSize);
	if (hwnd && newSize)
	{
		SetWindowPos (hwnd, nullptr, newSize->left, newSize->top, newSize->getWidth (),
		              newSize->getHeight (), SWP_NOZORDER | SWP_NOACTIVATE);
		resizeRenderTarget ();
		layout ();
	}
	return result;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::setContentScaleFactor (ScaleFactor factor)
{
	if (!(factor > 0.f))
		return kResultFalse;

	contentScale = factor;
	applyScaleToRenderTarget ();
	layout ();
	if (hwnd)
		InvalidateRect (hwnd, nullptr, FALSE);

	// 规范要求：改了缩放要把自己想要的新尺寸告诉宿主，宿主随后回调 onSize。
	if (plugFrame)
	{
		ViewRect wanted {};
		if (getSize (&wanted) == kResultTrue)
			plugFrame->resizeView (this, &wanted);
	}
	return kResultTrue;
}

//------------------------------------------------------------------------
void StemDeckView::ensureFactories ()
{
	if (!d2dFactory)
	{
		if (FAILED (D2D1CreateFactory (D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory)))
			d2dFactory = nullptr;
	}
	if (!dwriteFactory)
	{
		if (FAILED (DWriteCreateFactory (DWRITE_FACTORY_TYPE_SHARED, __uuidof (IDWriteFactory),
		                                 reinterpret_cast<IUnknown**> (&dwriteFactory))))
			dwriteFactory = nullptr;
	}
	if (!dwriteFactory)
		return;

	auto makeFormat = [this] (float sizeDip, DWRITE_FONT_WEIGHT weight,
	                          DWRITE_TEXT_ALIGNMENT align, IDWriteTextFormat** out) {
		*out = nullptr;
		if (FAILED (dwriteFactory->CreateTextFormat (L"Microsoft YaHei UI", nullptr, weight,
		                                             DWRITE_FONT_STYLE_NORMAL,
		                                             DWRITE_FONT_STRETCH_NORMAL, sizeDip, L"zh-cn",
		                                             out)))
		{
			*out = nullptr;
			return;
		}
		(*out)->SetWordWrapping (DWRITE_WORD_WRAPPING_NO_WRAP);
		(*out)->SetParagraphAlignment (DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		(*out)->SetTextAlignment (align);
	};

	if (!fontTitle)
		makeFormat (17.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
		            &fontTitle);
	if (!fontSection)
		makeFormat (10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
		            &fontSection);
	if (!fontBody)
		makeFormat (13.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, &fontBody);
	if (!fontValue)
		makeFormat (13.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, &fontValue);
	if (!fontTiny)
		makeFormat (10.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, &fontTiny);
	if (!fontStatus)
		makeFormat (11.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, &fontStatus);
	if (!fontButton)
		makeFormat (13.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, &fontButton);
	if (!fontPercent)
		makeFormat (11.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, &fontPercent);
	if (!fontChip)
		makeFormat (10.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, &fontChip);
}

//------------------------------------------------------------------------
ID2D1SolidColorBrush* StemDeckView::brush (uint32_t rgb, float alpha)
{
	if (!renderTarget)
		return nullptr;
	const float clamped = std::min (1.f, std::max (0.f, alpha));
	const uint32_t a = static_cast<uint32_t> (std::lround (clamped * 255.f));
	const uint64_t key = (static_cast<uint64_t> (rgb) << 8) | a;
	for (const auto& entry : brushCache)
	{
		if (entry.first == key)
			return entry.second;
	}
	ID2D1SolidColorBrush* created = nullptr;
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (rgb, static_cast<float> (a) / 255.f),
	                                     &created);
	if (created)
		brushCache.emplace_back (key, created);
	return created;
}

//------------------------------------------------------------------------
bool StemDeckView::ensureRenderTarget ()
{
	if (renderTarget)
		return true;
	if (!d2dFactory || !hwnd)
		return false;

	RECT rc {};
	GetClientRect (hwnd, &rc);
	const UINT32 width = static_cast<UINT32> (std::max<LONG> (1, rc.right - rc.left));
	const UINT32 height = static_cast<UINT32> (std::max<LONG> (1, rc.bottom - rc.top));
	const float scale = effectiveScale ();

	// 渲染目标 DPI＝96×缩放：之后所有绘制坐标都是 DIP。
	const D2D1_RENDER_TARGET_PROPERTIES props =
	    D2D1::RenderTargetProperties (D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat (),
	                                 96.f * scale, 96.f * scale);
	const D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps =
	    D2D1::HwndRenderTargetProperties (hwnd, D2D1::SizeU (width, height));

	if (FAILED (d2dFactory->CreateHwndRenderTarget (props, hwndProps, &renderTarget)))
	{
		renderTarget = nullptr;
		return false;
	}
	return true;
}

//------------------------------------------------------------------------
void StemDeckView::releaseDeviceResources ()
{
	for (auto& entry : brushCache)
	{
		if (entry.second)
			entry.second->Release ();
	}
	brushCache.clear ();

	if (renderTarget)
	{
		renderTarget->Release ();
		renderTarget = nullptr;
	}
}

//------------------------------------------------------------------------
void StemDeckView::releaseAll ()
{
	releaseDeviceResources ();

	if (fontTitle)
	{
		fontTitle->Release ();
		fontTitle = nullptr;
	}
	if (fontSection)
	{
		fontSection->Release ();
		fontSection = nullptr;
	}
	if (fontBody)
	{
		fontBody->Release ();
		fontBody = nullptr;
	}
	if (fontValue)
	{
		fontValue->Release ();
		fontValue = nullptr;
	}
	if (fontTiny)
	{
		fontTiny->Release ();
		fontTiny = nullptr;
	}
	if (fontStatus)
	{
		fontStatus->Release ();
		fontStatus = nullptr;
	}
	if (fontButton)
	{
		fontButton->Release ();
		fontButton = nullptr;
	}
	if (fontPercent)
	{
		fontPercent->Release ();
		fontPercent = nullptr;
	}
	if (fontChip)
	{
		fontChip->Release ();
		fontChip = nullptr;
	}
	if (dwriteFactory)
	{
		dwriteFactory->Release ();
		dwriteFactory = nullptr;
	}
	if (d2dFactory)
	{
		d2dFactory->Release ();
		d2dFactory = nullptr;
	}
}

//------------------------------------------------------------------------
void StemDeckView::applyScaleToRenderTarget ()
{
	if (!renderTarget)
		return;
	const float scale = effectiveScale ();
	renderTarget->SetDpi (96.f * scale, 96.f * scale);
}

//------------------------------------------------------------------------
void StemDeckView::resizeRenderTarget ()
{
	if (!renderTarget || !hwnd)
		return;
	RECT rc {};
	GetClientRect (hwnd, &rc);
	const UINT32 width = static_cast<UINT32> (std::max<LONG> (1, rc.right - rc.left));
	const UINT32 height = static_cast<UINT32> (std::max<LONG> (1, rc.bottom - rc.top));
	renderTarget->Resize (D2D1::SizeU (width, height));
}

//------------------------------------------------------------------------
void StemDeckView::refreshScale ()
{
	if (!hwnd)
		return;
	const UINT now = queryDpi (hwnd);
	if (now == windowDpi)
		return;
	windowDpi = now;
	applyScaleToRenderTarget ();
	layout ();
}

//------------------------------------------------------------------------
void StemDeckView::layout ()
{
	// 设计稿为固定 820×608；宿主按 getSize 给窗口，缩放只改渲染目标 DPI。
	float widthDip = static_cast<float> (kDesignWidth);
	float heightDip = static_cast<float> (kDesignHeight);
	if (hwnd)
	{
		RECT rc {};
		GetClientRect (hwnd, &rc);
		const float scale = effectiveScale ();
		widthDip = static_cast<float> (rc.right - rc.left) / scale;
		heightDip = static_cast<float> (rc.bottom - rc.top) / scale;
	}
	const float scale = effectiveScale ();
	if (widthDip == layoutWidth && heightDip == layoutHeight && scale == layoutScale)
		return;
	layoutWidth = widthDip;
	layoutHeight = heightDip;
	layoutScale = scale;

	items.clear ();
	const UiText& text = uiText ();

	auto add = [this] (ItemKind kind, const D2D1_RECT_F& rect, uint32_t paramId,
	                   const std::wstring& text) {
		Item item;
		item.kind = kind;
		item.rect = rect;
		item.paramId = paramId;
		item.text = text;
		items.push_back (item);
	};

	// 引擎卡：模型 / 质量 / 设备 / 覆盖同名输出
	add (ItemKind::ParamBox, makeRect (28, 120, 256, 156), kParamModel,
	     utf8ToWide (text.labelModel));
	add (ItemKind::ParamBox, makeRect (268, 120, 458, 156), kParamQuality,
	     utf8ToWide (text.labelQuality));
	add (ItemKind::ParamBox, makeRect (470, 120, 622, 156), kParamDevice,
	     utf8ToWide (text.labelDevice));
	add (ItemKind::OverwriteSwitch, makeRect (634, 120, 792, 156), kParamOverwrite,
	     utf8ToWide (text.labelOverwrite));

	// 轨道卡：4×2，顺序＝参数 ID 顺序
	for (size_t i = 0; i < kTrackCount; ++i)
	{
		const float x = 28.f + static_cast<float> (i % 4) * 193.f;
		const float y = 222.f + static_cast<float> (i / 4) * 74.f;
		add (ItemKind::TrackCard, makeRect (x, y, x + 185.f, y + 66.f), trackParamId (i),
		     utf8ToWide (text.trackValues[i]));
	}

	// 输入与输出
	add (ItemKind::Label, makeRect (28, 420, 92, 456), 0, utf8ToWide (text.labelOutputDir));
	add (ItemKind::PathBox, makeRect (92, 420, 708, 456), 0, L"");
	add (ItemKind::Button, makeRect (716, 420, 792, 456), 0, utf8ToWide (text.buttonBrowse));
	add (ItemKind::Label, makeRect (28, 464, 92, 500), 0, utf8ToWide (text.labelInput));
	add (ItemKind::InputBox, makeRect (92, 464, 708, 500), 0, L"");
	add (ItemKind::Button, makeRect (716, 464, 792, 500), 0, utf8ToWide (text.buttonBrowse));
	items.back ().forInput = true;

	// 底部：运行 / 取消 / 进度（含标签与百分比）/ 状态行
	add (ItemKind::RunButton, makeRect (16, 524, 112, 564), 0, utf8ToWide (text.buttonRun));
	add (ItemKind::CancelButton, makeRect (120, 524, 216, 564), 0,
	     utf8ToWide (text.buttonCancel));
	add (ItemKind::Progress, makeRect (238, 524, 804, 564), kParamProgress, L"");
	add (ItemKind::Status, makeRect (34, 570, 804, 594), 0, L"");
}

//------------------------------------------------------------------------
void StemDeckView::drawText (const std::wstring& text, const D2D1_RECT_F& rect,
                             IDWriteTextFormat* format, uint32_t rgb, float alpha)
{
	ID2D1SolidColorBrush* b = brush (rgb, alpha);
	if (!renderTarget || !format || !b || text.empty ())
		return;
	renderTarget->DrawText (text.c_str (), static_cast<UINT32> (text.size ()), format, &rect, b,
	                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

//------------------------------------------------------------------------
void StemDeckView::fillRound (const D2D1_RECT_F& rect, float radius, uint32_t rgb, float alpha)
{
	ID2D1SolidColorBrush* b = brush (rgb, alpha);
	if (!renderTarget || !b)
		return;
	const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect (rect, radius, radius);
	renderTarget->FillRoundedRectangle (&rounded, b);
}

//------------------------------------------------------------------------
void StemDeckView::strokeRound (const D2D1_RECT_F& rect, float radius, uint32_t rgb, float alpha,
                                float width)
{
	ID2D1SolidColorBrush* b = brush (rgb, alpha);
	if (!renderTarget || !b)
		return;
	const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect (rect, radius, radius);
	renderTarget->DrawRoundedRectangle (&rounded, b, width);
}

//------------------------------------------------------------------------
void StemDeckView::line (float x0, float y0, float x1, float y1, uint32_t rgb, float alpha,
                         float width)
{
	ID2D1SolidColorBrush* b = brush (rgb, alpha);
	if (!renderTarget || !b)
		return;
	renderTarget->DrawLine (D2D1::Point2F (x0, y0), D2D1::Point2F (x1, y1), b, width);
}

//------------------------------------------------------------------------
void StemDeckView::ellipse (float cx, float cy, float rx, float ry, uint32_t rgb, float alpha,
                            float width)
{
	ID2D1SolidColorBrush* b = brush (rgb, alpha);
	if (!renderTarget || !b)
		return;
	const D2D1_ELLIPSE e = D2D1::Ellipse (D2D1::Point2F (cx, cy), rx, ry);
	renderTarget->DrawEllipse (&e, b, width);
}

//------------------------------------------------------------------------
void StemDeckView::fillEllipse (float cx, float cy, float rx, float ry, uint32_t rgb, float alpha)
{
	ID2D1SolidColorBrush* b = brush (rgb, alpha);
	if (!renderTarget || !b)
		return;
	const D2D1_ELLIPSE e = D2D1::Ellipse (D2D1::Point2F (cx, cy), rx, ry);
	renderTarget->FillEllipse (&e, b);
}

//------------------------------------------------------------------------
void StemDeckView::drawChevron (float cx, float cy, uint32_t rgb, float alpha)
{
	line (cx - 4, cy - 2, cx, cy + 2, rgb, alpha, 1.4f);
	line (cx, cy + 2, cx + 4, cy - 2, rgb, alpha, 1.4f);
}

//------------------------------------------------------------------------
void StemDeckView::drawIcon (size_t trackIndex, float cx, float cy, uint32_t rgb, float alpha)
{
	if (!renderTarget || trackIndex >= kTrackCount)
		return;

	const float w = 1.55f;
	switch (trackIndex)
	{
		case 0: // 语音：话筒
		{
			const D2D1_ROUNDED_RECT cap =
			    D2D1::RoundedRect (makeRect (cx - 4, cy - 9.5f, cx + 4, cy + 1), 4, 4);
			ID2D1SolidColorBrush* b = brush (rgb, alpha);
			if (b)
				renderTarget->DrawRoundedRectangle (&cap, b, w);
			ID2D1PathGeometry* pg = createPath (d2dFactory, [&] (ID2D1GeometrySink* s) {
				s->BeginFigure (D2D1::Point2F (cx - 6, cy - 2), D2D1_FIGURE_BEGIN_HOLLOW);
				D2D1_ARC_SEGMENT arc {};
				arc.point = D2D1::Point2F (cx + 6, cy - 2);
				arc.size = D2D1::SizeF (6, 6);
				arc.sweepDirection = D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE;
				arc.arcSize = D2D1_ARC_SIZE_SMALL;
				s->AddArc (&arc);
				s->EndFigure (D2D1_FIGURE_END_OPEN);
			});
			if (pg)
			{
				renderTarget->DrawGeometry (pg, brush (rgb, alpha), w);
				pg->Release ();
			}
			line (cx, cy + 4, cx, cy + 8, rgb, alpha, w);
			line (cx - 4.5f, cy + 8, cx + 4.5f, cy + 8, rgb, alpha, w);
			break;
		}
		case 1: // 音乐：音符
		{
			line (cx + 3, cy - 9, cx + 3, cy + 5, rgb, alpha, w);
			fillEllipse (cx + 0.5f, cy + 5.5f, 3.2f, 2.3f, rgb, alpha);
			ID2D1PathGeometry* pg = createPath (d2dFactory, [&] (ID2D1GeometrySink* s) {
				s->BeginFigure (D2D1::Point2F (cx + 3, cy - 9), D2D1_FIGURE_BEGIN_HOLLOW);
				s->AddBezier (D2D1::BezierSegment (D2D1::Point2F (cx + 8.5f, cy - 8),
				                                   D2D1::Point2F (cx + 9, cy - 4.5f),
				                                   D2D1::Point2F (cx + 5.5f, cy - 2.5f)));
				s->EndFigure (D2D1_FIGURE_END_OPEN);
			});
			if (pg)
			{
				renderTarget->DrawGeometry (pg, brush (rgb, alpha), 1.7f);
				pg->Release ();
			}
			break;
		}
		case 2: // 音效：四角星
		{
			ID2D1PathGeometry* star = createPath (d2dFactory, [&] (ID2D1GeometrySink* s) {
				s->BeginFigure (D2D1::Point2F (cx, cy - 9), D2D1_FIGURE_BEGIN_FILLED);
				s->AddLine (D2D1::Point2F (cx + 2.2f, cy - 2.2f));
				s->AddLine (D2D1::Point2F (cx + 9, cy));
				s->AddLine (D2D1::Point2F (cx + 2.2f, cy + 2.2f));
				s->AddLine (D2D1::Point2F (cx, cy + 9));
				s->AddLine (D2D1::Point2F (cx - 2.2f, cy + 2.2f));
				s->AddLine (D2D1::Point2F (cx - 9, cy));
				s->AddLine (D2D1::Point2F (cx - 2.2f, cy - 2.2f));
				s->EndFigure (D2D1_FIGURE_END_CLOSED);
			});
			if (star)
			{
				renderTarget->FillGeometry (star, brush (rgb, alpha));
				star->Release ();
			}
			fillEllipse (cx + 6.5f, cy - 6.5f, 1.3f, 1.3f, rgb, alpha * 0.9f);
			break;
		}
		case 3: // 人声：人形
		{
			ellipse (cx, cy - 4.8f, 3.3f, 3.3f, rgb, alpha, w);
			ID2D1PathGeometry* pg = createPath (d2dFactory, [&] (ID2D1GeometrySink* s) {
				s->BeginFigure (D2D1::Point2F (cx - 6.5f, cy + 7), D2D1_FIGURE_BEGIN_HOLLOW);
				D2D1_ARC_SEGMENT arc {};
				arc.point = D2D1::Point2F (cx + 6.5f, cy + 7);
				arc.size = D2D1::SizeF (7, 6.2f);
				arc.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
				arc.arcSize = D2D1_ARC_SIZE_SMALL;
				s->AddArc (&arc);
				s->EndFigure (D2D1_FIGURE_END_OPEN);
			});
			if (pg)
			{
				renderTarget->DrawGeometry (pg, brush (rgb, alpha), w);
				pg->Release ();
			}
			break;
		}
		case 4: // 伴奏：波形
		{
			const float xs[5] = {-8, -4, 0, 4, 8};
			const float hs[5] = {8, 16, 22, 12, 7};
			for (int i = 0; i < 5; ++i)
				fillRound (makeRect (cx + xs[i] - 1.2f, cy - hs[i] / 2, cx + xs[i] + 1.2f,
				                     cy + hs[i] / 2),
				           1.2f, rgb, alpha);
			break;
		}
		case 5: // 鼓：俯视小鼓
		{
			ellipse (cx, cy + 1.5f, 7.2f, 7.2f, rgb, alpha, 1.45f);
			ellipse (cx, cy + 1.5f, 4.2f, 4.2f, rgb, alpha * 0.75f, 1.2f);
			line (cx - 9, cy - 9.5f, cx - 1.2f, cy - 5.2f, rgb, alpha, 1.7f);
			line (cx + 9, cy - 9.5f, cx + 1.2f, cy - 5.2f, rgb, alpha, 1.7f);
			break;
		}
		case 6: // 贝斯：音箱
		{
			strokeRound (makeRect (cx - 8.5f, cy - 6, cx - 3, cy + 6), 1.5f, rgb, alpha, 1.45f);
			ID2D1PathGeometry* cone = createPath (d2dFactory, [&] (ID2D1GeometrySink* s) {
				s->BeginFigure (D2D1::Point2F (cx - 3, cy - 2), D2D1_FIGURE_BEGIN_HOLLOW);
				s->AddLine (D2D1::Point2F (cx + 2, cy - 6));
				s->AddLine (D2D1::Point2F (cx + 2, cy + 6));
				s->AddLine (D2D1::Point2F (cx - 3, cy + 2));
				s->EndFigure (D2D1_FIGURE_END_CLOSED);
			});
			if (cone)
			{
				renderTarget->DrawGeometry (cone, brush (rgb, alpha), 1.45f);
				cone->Release ();
			}
			for (float rr : {3.f, 4.8f})
			{
				ID2D1PathGeometry* arcPg = createPath (d2dFactory, [&] (ID2D1GeometrySink* s) {
					s->BeginFigure (D2D1::Point2F (cx + 4.5f, cy - rr),
					                D2D1_FIGURE_BEGIN_HOLLOW);
					D2D1_ARC_SEGMENT arc {};
					arc.point = D2D1::Point2F (cx + 4.5f, cy + rr);
					arc.size = D2D1::SizeF (rr, rr);
					arc.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
					arc.arcSize = D2D1_ARC_SIZE_SMALL;
					s->AddArc (&arc);
					s->EndFigure (D2D1_FIGURE_END_OPEN);
				});
				if (arcPg)
				{
					renderTarget->DrawGeometry (arcPg, brush (rgb, alpha * 0.75f), 1.3f);
					arcPg->Release ();
				}
			}
			break;
		}
		default: // 其他：三点
		{
			for (float dx : {-6.f, 0.f, 6.f})
				fillEllipse (cx + dx, cy, 1.7f, 1.7f, rgb, alpha);
			break;
		}
	}
}

//------------------------------------------------------------------------
void StemDeckView::drawChrome ()
{
	// 头部：logo + 标题 + 副标题 + VST3 徽标 + 分隔线
	fillRound (makeRect (16, 20, 46, 50), 8.f, kColorAccent);
	const float barsX[4] = {23.5f, 28.5f, 33.5f, 38.5f};
	const float barsH[4] = {9.f, 16.f, 12.f, 7.f};
	for (int i = 0; i < 4; ++i)
	{
		fillRound (makeRect (barsX[i] - 1.3f, 35.f - barsH[i] / 2.f, barsX[i] + 1.3f,
		                     35.f + barsH[i] / 2.f),
		           1.3f, 0xFFFFFF, 0.92f);
	}

	const UiText& text = uiText ();
	drawText (utf8ToWide (text.windowTitle), makeRect (56, 10, 520, 38), fontTitle, kColorText);
	drawText (utf8ToWide (text.viewTitle), makeRect (56, 36, 520, 58), fontTiny, kColorDim);

	fillRound (makeRect (746, 25, 804, 47), 11.f, kColorField, 0.6f);
	strokeRound (makeRect (746, 25, 804, 47), 11.f, kColorBorder, 0.9f);
	drawText (L"VST3", makeRect (746, 25, 804, 47), fontChip, kColorDim);
	line (16, 64, 804, 64, kColorBorder, 0.5f);

	// 三张分组卡：背景 + 1px 细描边
	const D2D1_RECT_F cards[3] = {
	    makeRect (16, 72, 804, 172), makeRect (16, 184, 804, 374), makeRect (16, 386, 804, 512)};
	for (const D2D1_RECT_F& card : cards)
	{
		fillRound (card, kCardRadius, kColorSurface);
		strokeRound (card, kCardRadius, kColorBorder, 1.f);
	}

	// 分组标题：左侧强调色小竖条 + 标题文字
	const float tops[3] = {72.f, 184.f, 386.f};
	const char* titles[3] = {text.sectionEngine, text.sectionTracks, text.sectionIo};
	for (int i = 0; i < 3; ++i)
	{
		fillRound (makeRect (28, tops[i] + 10, 31, tops[i] + 22), 1.5f, kColorAccent, 0.95f);
		drawText (utf8ToWide (titles[i]), makeRect (38, tops[i] + 5, 238, tops[i] + 26),
		          fontSection, kColorDim);
	}
}

//------------------------------------------------------------------------
double StemDeckView::paramNormalized (uint32_t paramId) const
{
	if (!controller)
		return 0.0;
	return controller->getParamNormalized (static_cast<ParamID> (paramId));
}

//------------------------------------------------------------------------
std::wstring StemDeckView::paramText (uint32_t paramId) const
{
	if (!controller)
		return utf8ToWide (uiText ().statusNoController);
	String128 text {};
	if (controller->getParamStringByValue (static_cast<ParamID> (paramId),
	                                       paramNormalized (paramId), text) != kResultTrue)
		return utf8ToWide (uiText ().statusUnreadable);
	return string128ToWide (text);
}

//------------------------------------------------------------------------
std::wstring StemDeckView::statusText () const
{
	std::wstring text = host ? utf8ToWide (host->taskStatus ()) : std::wstring ();
	if (text.empty ())
		text = utf8ToWide (uiText ().statusIdle);
	const std::wstring note = host ? utf8ToWide (host->lastStateNote ()) : std::wstring ();
	if (!note.empty ())
		text += utf8ToWide (uiText ().statusSeparator) + note;
	return text;
}

//------------------------------------------------------------------------
bool StemDeckView::trackBelongsToCurrentModel (uint32_t paramId) const
{
	if (!isTrackParam (static_cast<ParamID> (paramId)))
		return true;
	const int32 model = indexFromNormalized (paramNormalized (kParamModel), kModelCount);
	const uint32_t bit = kTracks[paramId - kParamTrackFirst].mask;
	return (kModels[model].tracksMask & bit) != 0;
}

//------------------------------------------------------------------------
size_t StemDeckView::itemCountForParam (uint32_t paramId)
{
	if (paramId == kParamModel)
		return kModelCount;
	if (paramId == kParamQuality)
		return kQualityCount;
	if (paramId == kParamDevice)
		return kDeviceCount;
	if (paramId == kParamOverwrite || isTrackParam (static_cast<ParamID> (paramId)))
		return 2;
	return 0;
}

//------------------------------------------------------------------------
void StemDeckView::drawItem (const Item& item)
{
	switch (item.kind)
	{
		case ItemKind::Label:
			drawText (item.text, item.rect, fontValue, kColorDim);
			break;

		case ItemKind::ParamBox:
		{
			drawText (item.text, makeRect (item.rect.left, item.rect.top - 14, item.rect.right,
			                               item.rect.top - 2),
			          fontTiny, kColorDim);
			fillRound (item.rect, kFieldRadius, kColorField);
			strokeRound (item.rect, kFieldRadius, kColorFieldBorder, 1.f);
			const std::wstring value = paramText (item.paramId);
			drawText (value, makeRect (item.rect.left + 12, item.rect.top, item.rect.right - 28,
			                           item.rect.bottom),
			          fontValue, kColorText);
			const float cy = (item.rect.top + item.rect.bottom) / 2.f;
			drawChevron (item.rect.right - 17, cy, kColorDim, 1.f);
			break;
		}

		case ItemKind::OverwriteSwitch:
		{
			drawText (item.text, makeRect (item.rect.left, item.rect.top - 14, item.rect.right,
			                               item.rect.top - 2),
			          fontTiny, kColorDim);
			const bool on = indexFromNormalized (paramNormalized (item.paramId), 2) != 0;
			const float cy = (item.rect.top + item.rect.bottom) / 2.f;
			const D2D1_RECT_F track =
			    makeRect (item.rect.left, cy - 12, item.rect.left + 44, cy + 12);
			fillRound (track, 12.f, on ? kColorAccent : kColorField, on ? 0.9f : 1.f);
			strokeRound (track, 12.f, on ? kColorAccent : kColorFieldBorder, 1.f);
			const float knobX = on ? track.right - 12.f : track.left + 12.f;
			fillEllipse (knobX, cy, 9.f, 9.f, on ? kColorAccentInk : 0x878D97, 0.95f);
			const std::wstring state =
			    utf8ToWide (on ? uiText ().overwriteOn : uiText ().overwriteOff);
			drawText (state, makeRect (track.right + 10, cy - 9, item.rect.right, cy + 9),
			          fontValue, on ? kColorText : kColorDim);
			break;
		}

		case ItemKind::TrackCard:
		{
			const size_t index = static_cast<size_t> (item.paramId - kParamTrackFirst);
			if (index >= kTrackCount)
				break;
			const uint32_t color = kTrackColors[index];
			const bool on = indexFromNormalized (paramNormalized (item.paramId), 2) != 0;
			const bool enabled = trackBelongsToCurrentModel (item.paramId);

			fillRound (item.rect, kCardRadius, kColorSurface);
			strokeRound (item.rect, kCardRadius, kColorBorder, 1.f);

			const float cy = (item.rect.top + item.rect.bottom) / 2.f;
			const D2D1_RECT_F tile =
			    makeRect (item.rect.left + 10, cy - 15, item.rect.left + 40, cy + 15);
			if (enabled)
			{
				fillRound (tile, 7.f, color, on ? 0.16f : 0.10f);
				strokeRound (tile, 7.f, color, on ? 0.5f : 0.3f);
				drawIcon (index, (tile.left + tile.right) / 2.f, cy, color, on ? 1.f : 0.55f);
			}
			else
			{
				fillRound (tile, 7.f, kColorSurface2, 1.f);
				strokeRound (tile, 7.f, kColorBorder, 0.9f);
				drawIcon (index, (tile.left + tile.right) / 2.f, cy, kColorFaint, 0.85f);
			}

			const float textLeft = tile.right + 10.f;
			drawText (item.text,
			          makeRect (textLeft, item.rect.top + 9, item.rect.right - 32,
			                    item.rect.top + 35),
			          fontBody, enabled ? (on ? kColorText : kColorDim) : kColorFaint);
			const std::wstring state = utf8ToWide (
			    enabled ? (on ? uiText ().overwriteOn : uiText ().overwriteOff)
			            : uiText ().stateUnavailable);
			drawText (state,
			          makeRect (textLeft, item.rect.top + 33, item.rect.right - 32,
			                    item.rect.top + 55),
			          fontTiny, enabled ? (on ? color : kColorFaint) : kColorFaint,
			          (on && enabled) ? 0.95f : 0.9f);

			// 竖向推子观感（纯视觉，不代表连续值；C 版统一用中性蓝）
			const float fx = item.rect.right - 18.f;
			const float gTop = item.rect.top + 13.f;
			const float gBot = item.rect.bottom - 13.f;
			fillRound (makeRect (fx - 2, gTop, fx + 2, gBot), 2.f, 0x000000, 0.32f);
			const float thumbH = 7.f;
			const bool active = enabled && on;
			const float thumbY = active ? gTop + 2.f : gBot - thumbH - 2.f;
			if (active)
			{
				fillRound (makeRect (fx - 2, thumbY + thumbH / 2, fx + 2, gBot), 2.f,
				           kColorAccent, 0.55f);
			}
			const D2D1_RECT_F thumb = makeRect (fx - 7, thumbY, fx + 7, thumbY + thumbH);
			const uint32_t thumbColor =
			    enabled ? (active ? kColorAccent : kColorGhost) : 0x3C4048;
			fillRound (thumb, 3.5f, thumbColor, 1.f);
			strokeRound (thumb, 3.5f, 0x000000, 0.35f);
			break;
		}

		case ItemKind::PathBox:
		{
			fillRound (item.rect, kFieldRadius, kColorField);
			strokeRound (item.rect, kFieldRadius, kColorFieldBorder, 1.f);
			std::wstring path = host ? utf8ToWide (host->outputDir ()) : std::wstring ();
			const bool empty = path.empty ();
			if (empty)
				path = utf8ToWide (uiText ().placeholderOutputDir);
			drawText (path, makeRect (item.rect.left + 10, item.rect.top, item.rect.right - 10,
			                          item.rect.bottom),
			          fontTiny, empty ? kColorFaint : kColorDim);
			break;
		}

		case ItemKind::InputBox:
		{
			fillRound (item.rect, kFieldRadius, kColorField);
			strokeRound (item.rect, kFieldRadius, kColorFieldBorder, 1.f);
			std::wstring path = host ? utf8ToWide (host->inputPath ()) : std::wstring ();
			const bool empty = path.empty ();
			if (empty)
				path = utf8ToWide (uiText ().placeholderInput);
			drawText (path, makeRect (item.rect.left + 10, item.rect.top, item.rect.right - 10,
			                          item.rect.bottom),
			          fontTiny, empty ? kColorFaint : kColorDim);
			break;
		}

		case ItemKind::Button:
			fillRound (item.rect, 18.f, kColorSurface2, 0.55f);
			strokeRound (item.rect, 18.f, kColorFieldBorder, 1.f);
			drawText (item.text, item.rect, fontButton, kColorText);
			break;

		case ItemKind::RunButton:
		{
			const bool busy = host && host->taskRunning ();
			fillRound (item.rect, 20.f, busy ? kColorSurface : kColorAccent);
			strokeRound (item.rect, 20.f,
			             busy ? kColorGhost : blendColor (kColorAccent, 0xFFFFFF, 0.3f), 0.45f);
			drawText (item.text, item.rect, fontButton,
			          busy ? kColorFaint : kColorAccentInk);
			break;
		}

		case ItemKind::CancelButton:
		{
			const bool busy = host && host->taskRunning ();
			fillRound (item.rect, 20.f, kColorSurface, 0.4f);
			strokeRound (item.rect, 20.f, busy ? kColorAccent : kColorGhost, 0.9f);
			drawText (item.text, item.rect, fontButton, busy ? kColorText : kColorDim);
			break;
		}

		case ItemKind::Progress:
		{
			const float ratio =
			    std::min (1.f, std::max (0.f, static_cast<float> (paramNormalized (kParamProgress))));
			const float cy = (item.rect.top + item.rect.bottom) / 2.f;
			drawText (utf8ToWide (uiText ().paramProgress),
			          makeRect (item.rect.left, item.rect.top, item.rect.left + 34,
			                    item.rect.bottom),
			          fontTiny, kColorFaint);

			const D2D1_RECT_F bar =
			    makeRect (item.rect.left + 38, cy - 3, item.rect.right - 60, cy + 3);
			fillRound (bar, 3.f, kColorSurface2);
			strokeRound (bar, 3.f, kColorFieldBorder, 0.8f, 0.8f);
			const float fillRight = bar.left + (bar.right - bar.left) * ratio;
			if (fillRight > bar.left + 1.f)
				fillRound (makeRect (bar.left, bar.top, fillRight, bar.bottom), 3.f, kColorAccent,
				           0.9f);

			const int percent = static_cast<int> (std::lround (ratio * 100.f));
			drawText (std::to_wstring (percent) + L"%",
			          makeRect (item.rect.right - 52, item.rect.top, item.rect.right,
			                    item.rect.bottom),
			          fontPercent, kColorDim);
			break;
		}

		case ItemKind::Status:
		{
			const float cy = (item.rect.top + item.rect.bottom) / 2.f;
			fillEllipse (item.rect.left - 11.f, cy, 3.f, 3.f, 0x6E747D, 1.f);
			drawText (statusText (), item.rect, fontStatus, kColorDim);
			break;
		}
	}
}

//------------------------------------------------------------------------
void StemDeckView::draw ()
{
	if (!ensureRenderTarget ())
		return;

	renderTarget->BeginDraw ();
	renderTarget->Clear (D2D1::ColorF (kColorBg));
	drawChrome ();
	for (const Item& item : items)
		drawItem (item);

	const HRESULT result = renderTarget->EndDraw ();
	if (result == D2DERR_RECREATE_TARGET)
		releaseDeviceResources (); // 下次绘制重建；设备丢失不是错误
}

//------------------------------------------------------------------------
void StemDeckView::cycleParam (uint32_t paramId)
{
	if (!host)
		return;
	const size_t count = itemCountForParam (paramId);
	if (count < 2)
		return;
	const int32 current = indexFromNormalized (paramNormalized (paramId), count);
	const int32 next = (current + 1) % static_cast<int32> (count);
	host->editParamFromView (paramId, normalizedFromIndex (next, count));
	if (hwnd)
		InvalidateRect (hwnd, nullptr, FALSE);
}

//------------------------------------------------------------------------
void StemDeckView::onClick (float dipX, float dipY)
{
	for (const Item& item : items)
	{
		if (dipX < item.rect.left || dipX > item.rect.right || dipY < item.rect.top ||
		    dipY > item.rect.bottom)
			continue;

		switch (item.kind)
		{
			case ItemKind::ParamBox:
			case ItemKind::OverwriteSwitch:
			case ItemKind::TrackCard:
				cycleParam (item.paramId);
				return;
			case ItemKind::Button:
				if (item.forInput)
					browseInputFile ();
				else
					browseOutputDir ();
				return;
			case ItemKind::RunButton:
				if (host)
					host->requestRun ();
				if (hwnd)
					InvalidateRect (hwnd, nullptr, FALSE);
				return;
			case ItemKind::CancelButton:
				if (host)
					host->requestCancel ();
				if (hwnd)
					InvalidateRect (hwnd, nullptr, FALSE);
				return;
			default:
				return;
		}
	}
}

//------------------------------------------------------------------------
void StemDeckView::browseOutputDir ()
{
	if (!host || !hwnd)
		return;

	ComScope com;
	IFileOpenDialog* dialog = nullptr;
	if (FAILED (CoCreateInstance (__uuidof (FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER,
	                              IID_PPV_ARGS (&dialog))) ||
	    !dialog)
		return;

	DWORD options = 0;
	dialog->GetOptions (&options);
	dialog->SetOptions (options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
	                    FOS_NOCHANGEDIR);

	const std::wstring current = utf8ToWide (host->outputDir ());
	if (!current.empty ())
	{
		IShellItem* folder = nullptr;
		if (SUCCEEDED (SHCreateItemFromParsingName (current.c_str (), nullptr,
		                                            IID_PPV_ARGS (&folder))) &&
		    folder)
		{
			dialog->SetFolder (folder);
			folder->Release ();
		}
	}

	if (SUCCEEDED (dialog->Show (hwnd)))
	{
		IShellItem* item = nullptr;
		if (SUCCEEDED (dialog->GetResult (&item)) && item)
		{
			PWSTR path = nullptr;
			if (SUCCEEDED (item->GetDisplayName (SIGDN_FILESYSPATH, &path)) && path)
			{
				host->setOutputDir (wideToUtf8 (path));
				CoTaskMemFree (path);
			}
			item->Release ();
		}
	}

	dialog->Release ();
	InvalidateRect (hwnd, nullptr, FALSE);
}

//------------------------------------------------------------------------
void StemDeckView::browseInputFile ()
{
	if (!host || !hwnd)
		return;

	ComScope com;
	IFileOpenDialog* dialog = nullptr;
	if (FAILED (CoCreateInstance (__uuidof (FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER,
	                              IID_PPV_ARGS (&dialog))) ||
	    !dialog)
		return;

	DWORD options = 0;
	dialog->GetOptions (&options);
	dialog->SetOptions (options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST |
	                    FOS_NOCHANGEDIR);

	// 只列音频；M3 由用户手动选文件，宿主取音频在后续里程碑。
	static const std::wstring audioName = utf8ToWide (uiText ().filterAudio);
	static const std::wstring allName = utf8ToWide (uiText ().filterAll);
	static const COMDLG_FILTERSPEC filters[] = {
	    {audioName.c_str (), L"*.wav;*.flac;*.mp3;*.ogg;*.m4a;*.aiff;*.aif"},
	    {allName.c_str (), L"*.*"},
	};
	dialog->SetFileTypes (static_cast<UINT> (sizeof (filters) / sizeof (filters[0])), filters);

	const std::wstring current = utf8ToWide (host->inputPath ());
	if (!current.empty ())
	{
		IShellItem* file = nullptr;
		if (SUCCEEDED (SHCreateItemFromParsingName (current.c_str (), nullptr,
		                                            IID_PPV_ARGS (&file))) &&
		    file)
		{
			dialog->SetFileName (current.c_str ());
			file->Release ();
		}
	}

	if (SUCCEEDED (dialog->Show (hwnd)))
	{
		IShellItem* item = nullptr;
		if (SUCCEEDED (dialog->GetResult (&item)) && item)
		{
			PWSTR path = nullptr;
			if (SUCCEEDED (item->GetDisplayName (SIGDN_FILESYSPATH, &path)) && path)
			{
				host->setInputPath (wideToUtf8 (path));
				CoTaskMemFree (path);
			}
			item->Release ();
		}
	}

	dialog->Release ();
	InvalidateRect (hwnd, nullptr, FALSE);
}

//------------------------------------------------------------------------
LRESULT CALLBACK StemDeckView::wndProc (HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	StemDeckView* self = nullptr;
	if (message == WM_NCCREATE)
	{
		auto* create = reinterpret_cast<CREATESTRUCTW*> (lParam);
		self = static_cast<StemDeckView*> (create->lpCreateParams);
		SetWindowLongPtrW (hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR> (self));
	}
	else
	{
		self = reinterpret_cast<StemDeckView*> (GetWindowLongPtrW (hWnd, GWLP_USERDATA));
	}

	if (self)
		return self->handleMessage (hWnd, message, wParam, lParam);
	return DefWindowProcW (hWnd, message, wParam, lParam);
}

//------------------------------------------------------------------------
LRESULT StemDeckView::handleMessage (HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
		case WM_PAINT:
		{
			PAINTSTRUCT ps {};
			BeginPaint (hWnd, &ps);
			draw ();
			EndPaint (hWnd, &ps);
			return 0;
		}
		case WM_ERASEBKGND:
			return 1; // 整窗由 Direct2D 重画，避免闪烁
		case WM_TIMER:
			if (wParam == kRefreshTimerId)
			{
				// 任务线程只写原子量；进度在这里（消息线程）推进参数。
				if (host)
					host->refreshFromTask ();
				refreshScale ();
				InvalidateRect (hWnd, nullptr, FALSE);
				return 0;
			}
			break;
		case WM_LBUTTONDOWN:
		{
			const float scale = effectiveScale ();
			const float dipX = static_cast<float> (static_cast<short> (LOWORD (lParam))) / scale;
			const float dipY = static_cast<float> (static_cast<short> (HIWORD (lParam))) / scale;
			onClick (dipX, dipY);
			return 0;
		}
		default:
			break;
	}
	return DefWindowProcW (hWnd, message, wParam, lParam);
}

} // namespace StemDeck
