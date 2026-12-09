//-----------------------------------------------------------------------------
// StemDeck VST3 壳——编辑器视图实现（Win32 + Direct2D + DirectWrite）。
//-----------------------------------------------------------------------------
#include "stemdeckview.h"

#include "stemdeckhost.h"
#include "stemdeckparamids.h"
#include "stemdecktracks.h"

#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "public.sdk/source/main/moduleinit.h"

#include <shobjidl.h>

#include <algorithm>
#include <cmath>

namespace StemDeck {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr wchar_t kWindowClass[] = L"StemDeckVst3View";
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshTimerMs = 250;

//--- 布局常量（单位 DIP）---
constexpr float kPad = 12.f;
constexpr float kTitleH = 26.f;
constexpr float kRowH = 26.f;
constexpr float kRowGap = 8.f;
constexpr float kSmallGap = 6.f;
constexpr float kLabelW = 84.f;
constexpr float kValueW = 220.f;
constexpr float kTrackW = 108.f;
constexpr float kTrackH = 22.f;
constexpr float kBrowseW = 76.f;
constexpr float kProgressH = 10.f;
constexpr float kStatusH = 20.f;
constexpr float kCorner = 4.f;
constexpr float kCheckSize = 14.f;
constexpr float kTextInset = 8.f;

constexpr UINT32 kColorBg = 0x1E1F22;
constexpr UINT32 kColorPanel = 0x2A2C31;
constexpr UINT32 kColorBorder = 0x3C3F46;
constexpr UINT32 kColorText = 0xE6E6E6;
constexpr UINT32 kColorDim = 0x8A8D93;
constexpr UINT32 kColorAccent = 0x4C8DFF;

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

	hwnd = CreateWindowExW (0, kWindowClass, L"StemDeck",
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

	auto makeFormat = [this] (float sizeDip, DWRITE_TEXT_ALIGNMENT align,
	                          IDWriteTextFormat** out) {
		*out = nullptr;
		if (FAILED (dwriteFactory->CreateTextFormat (L"Microsoft YaHei UI", nullptr,
		                                             DWRITE_FONT_WEIGHT_NORMAL,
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
		makeFormat (15.f, DWRITE_TEXT_ALIGNMENT_LEADING, &fontTitle);
	if (!fontBody)
		makeFormat (13.f, DWRITE_TEXT_ALIGNMENT_LEADING, &fontBody);
	if (!fontSmall)
		makeFormat (11.f, DWRITE_TEXT_ALIGNMENT_LEADING, &fontSmall);
	if (!fontButton)
		makeFormat (13.f, DWRITE_TEXT_ALIGNMENT_CENTER, &fontButton);
}

//------------------------------------------------------------------------
void StemDeckView::createBrushes ()
{
	if (!renderTarget)
		return;
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (kColorBg), &brushBg);
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (kColorPanel), &brushPanel);
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (kColorBorder), &brushBorder);
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (kColorText), &brushText);
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (kColorDim), &brushDim);
	renderTarget->CreateSolidColorBrush (D2D1::ColorF (kColorAccent), &brushAccent);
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
	createBrushes ();
	return true;
}

//------------------------------------------------------------------------
void StemDeckView::releaseDeviceResources ()
{
	if (brushBg)
	{
		brushBg->Release ();
		brushBg = nullptr;
	}
	if (brushPanel)
	{
		brushPanel->Release ();
		brushPanel = nullptr;
	}
	if (brushBorder)
	{
		brushBorder->Release ();
		brushBorder = nullptr;
	}
	if (brushText)
	{
		brushText->Release ();
		brushText = nullptr;
	}
	if (brushDim)
	{
		brushDim->Release ();
		brushDim = nullptr;
	}
	if (brushAccent)
	{
		brushAccent->Release ();
		brushAccent = nullptr;
	}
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
	if (fontBody)
	{
		fontBody->Release ();
		fontBody = nullptr;
	}
	if (fontSmall)
	{
		fontSmall->Release ();
		fontSmall = nullptr;
	}
	if (fontButton)
	{
		fontButton->Release ();
		fontButton = nullptr;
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
	const float right = widthDip - kPad;
	const float valueLeft = kPad + kLabelW;
	float y = kPad;

	auto add = [this] (ItemKind kind, const D2D1_RECT_F& rect, uint32_t paramId,
	                   const std::wstring& text) {
		Item item;
		item.kind = kind;
		item.rect = rect;
		item.paramId = paramId;
		item.text = text;
		items.push_back (item);
	};

	// 标题
	add (ItemKind::Title, makeRect (kPad, y, right, y + kTitleH), 0,
	     L"StemDeck 分轨台 · S2 M2 骨架（未接服务）");
	y += kTitleH + kRowGap;

	// 引擎
	add (ItemKind::Label, makeRect (kPad, y, valueLeft - kSmallGap, y + kRowH), 0, L"引擎");
	add (ItemKind::ParamBox, makeRect (valueLeft, y, valueLeft + kValueW, y + kRowH), kParamModel,
	     L"");
	y += kRowH + kRowGap;

	// 轨道：8 个开关，4 个一行；不属于当前引擎的置灰。
	add (ItemKind::Label, makeRect (kPad, y, valueLeft - kSmallGap, y + kRowH), 0, L"轨道");
	{
		float cellX = valueLeft;
		float cellY = y;
		for (size_t i = 0; i < kTrackCount; ++i)
		{
			if (i > 0 && i % 4 == 0)
			{
				cellX = valueLeft;
				cellY += kTrackH + kSmallGap;
			}
			const std::string label =
			    std::string (kTracks[i].label) + "（" + kTracks[i].title + "）";
			add (ItemKind::Toggle, makeRect (cellX, cellY, cellX + kTrackW, cellY + kTrackH),
			     trackParamId (i), utf8ToWide (label));
			cellX += kTrackW + kSmallGap;
		}
		y = cellY + kTrackH + kRowGap;
	}

	// 质量
	add (ItemKind::Label, makeRect (kPad, y, valueLeft - kSmallGap, y + kRowH), 0, L"质量");
	add (ItemKind::ParamBox, makeRect (valueLeft, y, valueLeft + kValueW, y + kRowH),
	     kParamQuality, L"");
	y += kRowH + kRowGap;

	// 设备
	add (ItemKind::Label, makeRect (kPad, y, valueLeft - kSmallGap, y + kRowH), 0, L"设备");
	add (ItemKind::ParamBox, makeRect (valueLeft, y, valueLeft + kValueW, y + kRowH), kParamDevice,
	     L"");
	y += kRowH + kRowGap;

	// 覆盖同名输出
	add (ItemKind::Label, makeRect (kPad, y, valueLeft - kSmallGap, y + kRowH), 0, L"覆盖同名输出");
	add (ItemKind::Toggle, makeRect (valueLeft, y, valueLeft + kValueW, y + kRowH),
	     kParamOverwrite, L"覆盖同名输出");
	y += kRowH + kRowGap;

	// 输出目录
	add (ItemKind::Label, makeRect (kPad, y, valueLeft - kSmallGap, y + kRowH), 0, L"输出目录");
	add (ItemKind::PathBox,
	     makeRect (valueLeft, y, right - kBrowseW - kSmallGap, y + kRowH), 0, L"");
	add (ItemKind::Button, makeRect (right - kBrowseW, y, right, y + kRowH), 0, L"浏览…");
	y += kRowH + kRowGap;

	// 进度与状态行
	add (ItemKind::Progress, makeRect (kPad, y, right, y + kProgressH), kParamProgress, L"");
	y += kProgressH + kSmallGap;
	add (ItemKind::Status, makeRect (kPad, y, right, y + kStatusH), 0, L"");
}

//------------------------------------------------------------------------
void StemDeckView::drawText (const std::wstring& text, const D2D1_RECT_F& rect,
                             IDWriteTextFormat* format, ID2D1Brush* brush)
{
	if (!renderTarget || !format || !brush || text.empty ())
		return;
	renderTarget->DrawText (text.c_str (), static_cast<UINT32> (text.size ()), format, &rect, brush,
	                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

//------------------------------------------------------------------------
void StemDeckView::fillRound (const D2D1_RECT_F& rect, ID2D1Brush* brush)
{
	if (!renderTarget || !brush)
		return;
	const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect (rect, kCorner, kCorner);
	renderTarget->FillRoundedRectangle (&rounded, brush);
}

//------------------------------------------------------------------------
void StemDeckView::strokeRound (const D2D1_RECT_F& rect, ID2D1Brush* brush)
{
	if (!renderTarget || !brush)
		return;
	const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect (rect, kCorner, kCorner);
	renderTarget->DrawRoundedRectangle (&rounded, brush, 1.f, nullptr);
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
		return L"（无控制器）";
	String128 text {};
	if (controller->getParamStringByValue (static_cast<ParamID> (paramId),
	                                       paramNormalized (paramId), text) != kResultTrue)
		return L"（读不到）";
	return string128ToWide (text);
}

//------------------------------------------------------------------------
std::wstring StemDeckView::statusText () const
{
	std::wstring note = host ? utf8ToWide (host->lastStateNote ()) : std::wstring ();
	if (note.empty ())
		note = L"尚未读写状态";
	return L"S2 M2 骨架 · 任务链路 M3 接入 · 状态：" + note;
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
		case ItemKind::Title:
			drawText (item.text, item.rect, fontTitle, brushText);
			break;

		case ItemKind::Label:
			drawText (item.text, item.rect, fontBody, brushDim);
			break;

		case ItemKind::ParamBox:
		{
			fillRound (item.rect, brushPanel);
			strokeRound (item.rect, brushBorder);
			std::wstring value = paramText (item.paramId);
			if (item.paramId == kParamQuality &&
			    indexFromNormalized (paramNormalized (kParamQuality), kQualityCount) != 0)
			{
				// 非标准档位服务契约里还没有对应字段，界面上说清楚，别让人以为已经在生效。
				value += L"（未接服务）";
			}
			const D2D1_RECT_F textRect = makeRect (item.rect.left + kTextInset, item.rect.top,
			                                       item.rect.right - kTextInset, item.rect.bottom);
			drawText (value, textRect, fontBody, brushText);
			break;
		}

		case ItemKind::Toggle:
		{
			const bool on = indexFromNormalized (paramNormalized (item.paramId), 2) != 0;
			const bool enabled = trackBelongsToCurrentModel (item.paramId);
			const float boxTop = item.rect.top + (item.rect.bottom - item.rect.top - kCheckSize) / 2.f;
			const D2D1_RECT_F box =
			    makeRect (item.rect.left, boxTop, item.rect.left + kCheckSize, boxTop + kCheckSize);
			fillRound (box, on ? static_cast<ID2D1Brush*> (brushAccent)
			                   : static_cast<ID2D1Brush*> (brushPanel));
			strokeRound (box, brushBorder);
			const D2D1_RECT_F textRect =
			    makeRect (box.right + kSmallGap, item.rect.top, item.rect.right, item.rect.bottom);
			drawText (item.text, textRect, fontBody, enabled ? brushText : brushDim);
			break;
		}

		case ItemKind::PathBox:
		{
			fillRound (item.rect, brushPanel);
			strokeRound (item.rect, brushBorder);
			std::wstring path = host ? utf8ToWide (host->outputDir ()) : std::wstring ();
			if (path.empty ())
				path = L"（未设置：按服务约定落在输入文件旁的 stemdeck_out）";
			const D2D1_RECT_F textRect = makeRect (item.rect.left + kTextInset, item.rect.top,
			                                       item.rect.right - kTextInset, item.rect.bottom);
			drawText (path, textRect, fontSmall, brushText);
			break;
		}

		case ItemKind::Button:
			fillRound (item.rect, brushPanel);
			strokeRound (item.rect, brushAccent);
			drawText (item.text, item.rect, fontButton, brushText);
			break;

		case ItemKind::Progress:
		{
			fillRound (item.rect, brushPanel);
			const float ratio = static_cast<float> (paramNormalized (kParamProgress));
			const float fillRight =
			    item.rect.left + (item.rect.right - item.rect.left) * std::min (1.f, std::max (0.f, ratio));
			if (fillRight > item.rect.left + 1.f)
			{
				const D2D1_RECT_F fill =
				    makeRect (item.rect.left, item.rect.top, fillRight, item.rect.bottom);
				fillRound (fill, brushAccent);
			}
			break;
		}

		case ItemKind::Status:
			drawText (statusText (), item.rect, fontSmall, brushDim);
			break;
	}
}

//------------------------------------------------------------------------
void StemDeckView::draw ()
{
	if (!ensureRenderTarget ())
		return;

	renderTarget->BeginDraw ();
	renderTarget->Clear (D2D1::ColorF (kColorBg));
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
			case ItemKind::Toggle:
				cycleParam (item.paramId);
				return;
			case ItemKind::Button:
				browseOutputDir ();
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
