//-----------------------------------------------------------------------------
// 无窗口布局检查：把 StemDeckView 画到 WIC 位图（Direct2D WIC 目标），再编码 PNG。
//
// 只验证离屏绘制路径与设计稿 C 的布局（820×608 DIP），
// 不创建窗口、不启动宿主、不碰鼠标键盘。用法：
//   stemdeck_layout_test [输出 PNG 路径] [目标 DPI]
// DPI 缺省 192（历史 2x 超采样预览）；三档常规缩放对应 96 / 120 / 144
// （100% / 125% / 150%）。位图物理像素＝设计 DIP × DPI/96，渲染目标 DPI 同值。
//-----------------------------------------------------------------------------
#include "stemdeckhost.h"
#include "stemdeckparamids.h"
#include "stemdeckstrings.h"
#include "stemdeckview.h"

#include "public.sdk/source/vst/vsteditcontroller.h"

#include <windows.h>
#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <map>
#include <memory>
#include <string>

using Microsoft::WRL::ComPtr;

// moduleinit.cpp 在插件里从 dllmain.cpp 取模块句柄；测试进程没有 dllmain，补一个空定义。
void* moduleHandle = nullptr;

namespace {

int g_failures = 0;

void check (bool condition, const char* what)
{
	if (!condition)
	{
		std::printf ("FAIL: %s\n", what);
		++g_failures;
	}
}

void checkHr (HRESULT hr, const char* what)
{
	if (FAILED (hr))
	{
		std::printf ("FAIL: %s (hr=0x%08lX)\n", what, static_cast<unsigned long> (hr));
		++g_failures;
	}
}

void setString128 (Steinberg::Vst::String128 destination, const std::wstring& source)
{
	const size_t count = source.size () < 127 ? source.size () : 127;
	for (size_t i = 0; i < count; ++i)
		destination[i] = static_cast<Steinberg::char16> (source[i]);
	destination[count] = 0;
}

// 只实现视图读取的两个入口；其余走 EditController 默认实现。
class FakeController : public Steinberg::Vst::EditController
{
public:
	void setValue (Steinberg::Vst::ParamID id, double normalized)
	{
		values[id] = normalized;
	}

	void setText (Steinberg::Vst::ParamID id, const std::wstring& text)
	{
		texts[id] = text;
	}

	Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized (
	    Steinberg::Vst::ParamID tag) SMTG_OVERRIDE
	{
		const auto it = values.find (tag);
		return it == values.end () ? 0.0 : it->second;
	}

	Steinberg::tresult PLUGIN_API setParamNormalized (
	    Steinberg::Vst::ParamID tag, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE
	{
		values[tag] = value;
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API getParamStringByValue (
	    Steinberg::Vst::ParamID tag, Steinberg::Vst::ParamValue /*valueNormalized*/,
	    Steinberg::Vst::String128 string) SMTG_OVERRIDE
	{
		const auto it = texts.find (tag);
		if (it == texts.end ())
			return Steinberg::kResultFalse;
		setString128 (string, it->second);
		return Steinberg::kResultOk;
	}

private:
	std::map<Steinberg::Vst::ParamID, double> values;
	std::map<Steinberg::Vst::ParamID, std::wstring> texts;
};

class FakeHost : public StemDeck::IStemDeckHost
{
public:
	StemDeck::AraClipInfo clip;

	void editParamFromView (uint32_t, double) SMTG_OVERRIDE {}
	std::string outputDir () const SMTG_OVERRIDE { return {}; }
	void setOutputDir (const std::string&) SMTG_OVERRIDE {}
	std::string inputPath () const SMTG_OVERRIDE { return {}; }
	void setInputPath (const std::string&) SMTG_OVERRIDE {}
	std::string lastStateNote () const SMTG_OVERRIDE { return "状态已保存"; }
	void requestRun () SMTG_OVERRIDE {}
	void requestCancel () SMTG_OVERRIDE {}
	bool taskRunning () const SMTG_OVERRIDE { return false; }
	std::string taskStatus () const SMTG_OVERRIDE { return "分离完成：4 层已载入"; }
	void refreshFromTask () SMTG_OVERRIDE {}
	StemDeck::AraClipInfo araClipInfo () const SMTG_OVERRIDE { return clip; }
	void setAraEditorOpen (bool) SMTG_OVERRIDE {}
	uint32_t trackSoloMask () const SMTG_OVERRIDE { return (1u << 3); } // 人声独奏
	void toggleTrackSolo (uint32_t) SMTG_OVERRIDE {}
};

void fillController (FakeController& controller)
{
	controller.setValue (StemDeck::kParamModel, 1.0); // Demucs（最后一项）
	controller.setText (StemDeck::kParamModel, L"Demucs");
	controller.setValue (StemDeck::kParamQuality, 0.0);
	controller.setText (StemDeck::kParamQuality, L"标准");
	controller.setValue (StemDeck::kParamDevice, 0.0);
	controller.setText (StemDeck::kParamDevice, L"GPU");
	controller.setValue (StemDeck::kParamOverwrite, 1.0);
	controller.setValue (StemDeck::kParamProgress, 0.38);

	for (size_t i = 0; i < StemDeck::kTrackCount; ++i)
	{
		controller.setValue (StemDeck::trackParamId (i), 1.0);
		const char* value = StemDeck::uiText ().trackValues[i];
		controller.setText (StemDeck::trackParamId (i),
		                    std::wstring (value, value + std::strlen (value)));
	}
}

bool writePng (IWICImagingFactory* factory, IWICBitmap* bitmap, const std::wstring& path)
{
	ComPtr<IWICStream> stream;
	checkHr (factory->CreateStream (&stream), "CreateStream");
	if (!stream)
		return false;
	checkHr (stream->InitializeFromFilename (path.c_str (), GENERIC_WRITE),
	         "InitializeFromFilename");
	if (g_failures)
		return false;

	ComPtr<IWICBitmapEncoder> encoder;
	checkHr (factory->CreateEncoder (GUID_ContainerFormatPng, nullptr, &encoder),
	         "CreateEncoder");
	if (!encoder)
		return false;
	checkHr (encoder->Initialize (stream.Get (), WICBitmapEncoderNoCache), "Encoder::Initialize");

	ComPtr<IWICBitmapFrameEncode> frame;
	ComPtr<IPropertyBag2> properties;
	checkHr (encoder->CreateNewFrame (&frame, &properties), "CreateNewFrame");
	if (!frame)
		return false;
	checkHr (frame->Initialize (properties.Get ()), "Frame::Initialize");
	checkHr (frame->WriteSource (bitmap, nullptr), "Frame::WriteSource");
	checkHr (frame->Commit (), "Frame::Commit");
	checkHr (encoder->Commit (), "Encoder::Commit");
	return g_failures == 0;
}

} // namespace

int main (int argc, char** argv)
{
	// 离屏 D2D 不需要消息循环，但 WIC 走 COM。
	checkHr (CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED), "CoInitializeEx");

	FakeController controller;
	fillController (controller);
	FakeHost host;
	host.clip.bound = true;
	host.clip.hasClip = true;
	host.clip.sampleAccessEnabled = true;
	host.clip.sourceCacheReady = true;
	host.clip.sampleCacheReady = true;
	host.clip.stemLayerCount = 4;
	host.clip.name = "人声采访_01.wav";
	host.clip.durationSeconds = 12.48;
	host.clip.sampleRate = 48000.0;
	host.clip.channelCount = 2;
	host.clip.regionCount = 1;

	Steinberg::ViewRect rect (0, 0, StemDeck::StemDeckView::kDesignWidth,
	                          StemDeck::StemDeckView::kDesignHeight);
	auto view = std::make_unique<StemDeck::StemDeckView> (&controller, &host, rect);

	ComPtr<IWICImagingFactory> wic;
	checkHr (CoCreateInstance (CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
	                           IID_PPV_ARGS (&wic)),
	         "CoCreateInstance(WIC)");
	if (!wic)
		return 1;

	// 目标 DPI：缺省 192（2x 超采样，历史行为）；三档常规缩放为 96 / 120 / 144。
	const float targetDpi = argc > 2 ? static_cast<float> (atof (argv[2])) : 192.f;
	const float dpiScale = targetDpi / 96.f;
	const UINT pixelWidth =
	    static_cast<UINT> (std::lround (StemDeck::StemDeckView::kDesignWidth * dpiScale));
	const UINT pixelHeight =
	    static_cast<UINT> (std::lround (StemDeck::StemDeckView::kDesignHeight * dpiScale));
	ComPtr<IWICBitmap> bitmap;
	checkHr (wic->CreateBitmap (pixelWidth, pixelHeight, GUID_WICPixelFormat32bppPBGRA,
	                            WICBitmapCacheOnLoad, &bitmap),
	         "CreateBitmap");
	if (!bitmap)
		return 1;

	ComPtr<ID2D1Factory> d2d;
	checkHr (D2D1CreateFactory (D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf ()),
	         "D2D1CreateFactory");
	if (!d2d)
		return 1;

	const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties (
	    D2D1_RENDER_TARGET_TYPE_DEFAULT,
	    D2D1::PixelFormat (DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
	    targetDpi, targetDpi);
	ComPtr<ID2D1RenderTarget> target;
	checkHr (d2d->CreateWicBitmapRenderTarget (bitmap.Get (), properties, &target),
	         "CreateWicBitmapRenderTarget");
	if (!target)
		return 1;

	const bool rendered =
	    view->renderPreview (target.Get (), static_cast<float> (StemDeck::StemDeckView::kDesignWidth),
	                        static_cast<float> (StemDeck::StemDeckView::kDesignHeight));
	check (rendered, "renderPreview");
	target.Reset (); // 释放 WIC 位图上的 D2D 目标，再让编码器读位图

	const std::wstring output =
	    argc > 1 ? std::wstring (argv[1], argv[1] + std::strlen (argv[1]))
	             : std::wstring (L"stemdeck_layout_preview.png");
	check (writePng (wic.Get (), bitmap.Get (), output), "writePng");

	// 至少能确认文件不是空壳；具体像素由人工打开图片核对。
	FILE* file = _wfopen (output.c_str (), L"rb");
	check (file != nullptr, "PNG exists");
	if (file)
	{
		_fseeki64 (file, 0, SEEK_END);
		const long long size = _ftelli64 (file);
		fclose (file);
		std::printf ("preview: %ls (%lld bytes, %ux%u px, dpi=%.0f)\n", output.c_str (), size,
		             pixelWidth, pixelHeight, targetDpi);
		check (size > 20000, "PNG has plausible content");
	}

	// 先释放视图与 COM 对象，再反初始化 COM；避免析构顺序踩到已关闭的 COM。
	view.reset ();
	bitmap.Reset ();
	wic.Reset ();
	d2d.Reset ();
	CoUninitialize ();
	if (g_failures == 0)
		std::printf ("OK: layout preview rendered\n");
	std::fflush (stdout);
	return g_failures == 0 ? 0 : 1;
}
