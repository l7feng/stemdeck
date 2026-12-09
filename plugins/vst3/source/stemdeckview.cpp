//-----------------------------------------------------------------------------
// StemDeck VST3 壳——编辑器视图实现。
//-----------------------------------------------------------------------------
#include "stemdeckview.h"
#include "stemdeckparamids.h"

#include "public.sdk/source/main/moduleinit.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include "pluginterfaces/base/fstrdefs.h"
#include "pluginterfaces/base/ustring.h"

#include <string>

namespace StemDeck {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {
constexpr wchar_t kWindowClass[] = L"StemDeckVst3View";
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshTimerMs = 250;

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
	wc.hbrBackground = reinterpret_cast<HBRUSH> (COLOR_WINDOW + 1);
	wc.lpszClassName = kWindowClass;

	if (RegisterClassExW (&wc) == 0 && GetLastError () != ERROR_CLASS_ALREADY_EXISTS)
		return false;
	done = true;
	return true;
}
} // namespace

//------------------------------------------------------------------------
StemDeckView::StemDeckView (EditController* controller, const ViewRect& rect)
: CPluginView (&rect)
, controller (controller)
{
}

//------------------------------------------------------------------------
StemDeckView::~StemDeckView ()
{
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
tresult PLUGIN_API StemDeckView::attached (void* parent, FIDString type)
{
	if (!FIDStringsEqual (type, kPlatformTypeHWND))
		return kResultFalse;
	if (!ensureWindowClass ())
		return kResultFalse;

	hwnd = CreateWindowExW (0, kWindowClass, L"StemDeck",
	                        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, rect.left, rect.top,
	                        rect.getWidth (), rect.getHeight (), static_cast<HWND> (parent), nullptr,
	                        getPlatformModuleHandle (), this);
	if (!hwnd)
		return kResultFalse;

	// 定时重画：自动化改引擎时窗口能跟着变，不需要宿主推消息。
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
	return CPluginView::removed ();
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckView::onSize (ViewRect* newSize)
{
	tresult result = CPluginView::onSize (newSize);
	if (hwnd && newSize)
	{
		SetWindowPos (hwnd, nullptr, newSize->left, newSize->top, newSize->getWidth (),
		              newSize->getHeight (), SWP_NOZORDER | SWP_NOACTIVATE);
	}
	return result;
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
			HDC hdc = BeginPaint (hWnd, &ps);
			draw (hdc);
			EndPaint (hWnd, &ps);
			return 0;
		}
		case WM_ERASEBKGND:
			return 1; // 整窗在 WM_PAINT 里重画，避免闪烁
		case WM_TIMER:
			if (wParam == kRefreshTimerId)
			{
				InvalidateRect (hWnd, nullptr, FALSE);
				return 0;
			}
			break;
		default:
			break;
	}
	return DefWindowProcW (hWnd, message, wParam, lParam);
}

//------------------------------------------------------------------------
void StemDeckView::draw (HDC hdc)
{
	RECT rc {};
	GetClientRect (hwnd, &rc);
	FillRect (hdc, &rc, reinterpret_cast<HBRUSH> (COLOR_WINDOW + 1));

	// 引擎名直接问控制器要参数字符串：自动化一改，这里就变。
	std::wstring modelText = L"(无控制器)";
	if (controller)
	{
		String128 text {};
		if (controller->getParamStringByValue (kParamModel,
		                                       controller->getParamNormalized (kParamModel),
		                                       text) == kResultTrue)
		{
			modelText = wscast (text);
		}
	}

	SetBkMode (hdc, TRANSPARENT);
	SetTextColor (hdc, GetSysColor (COLOR_WINDOWTEXT));

	RECT line1 = rc;
	line1.bottom = line1.top + 30;
	DrawTextW (hdc, L"StemDeck 分轨台 · S2 M1 壳（未接服务）", -1, &line1,
	           DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

	RECT line2 = rc;
	line2.top += 34;
	line2.bottom = line2.top + 30;
	const std::wstring line2Text = L"引擎：" + modelText;
	DrawTextW (hdc, line2Text.c_str (), -1, &line2,
	           DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

} // namespace StemDeck
