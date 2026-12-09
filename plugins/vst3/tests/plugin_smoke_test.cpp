//-----------------------------------------------------------------------------
// StemDeck VST3 壳——无界面冒烟：加载刚构建的插件二进制，核对参数表与状态往返。
//
// 不开窗口、不创建 IPlugView：只走 IComponent／IEditController 的无界面接口。
// 用法：stemdeck_plugin_smoke_test <StemDeck.vst3 路径>
//
// 这一层专门盯 SDK 接线（IBStream 读写、列表字符串、参数默认值），
// 纯编解码逻辑在 tests/state_test.cpp 里已经覆盖。
//-----------------------------------------------------------------------------
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/utility/stringconvert.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vsttypes.h"

#include "stemdeckparamids.h"
#include "stemdeckstate.h"
#include "stemdecktracks.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace StemDeck;

namespace {

int g_total = 0;
int g_failed = 0;

#define CHECK(cond)                                                                      \
	do                                                                                   \
	{                                                                                    \
		++g_total;                                                                       \
		if (!(cond))                                                                     \
		{                                                                                \
			++g_failed;                                                                  \
			std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                 \
		}                                                                                \
	} while (0)

std::string toUtf8 (const String128& text)
{
	return StringConvert::convert (text);
}

std::vector<uint8_t> dumpStream (MemoryStream& stream)
{
	std::vector<uint8_t> bytes;
	const TSize size = stream.getSize ();
	if (size <= 0)
		return bytes;
	bytes.resize (static_cast<size_t> (size));
	stream.seek (0, IBStream::kIBSeekSet, nullptr);
	int32 got = 0;
	if (stream.read (bytes.data (), static_cast<int32> (size), &got) != kResultOk)
		return {};
	bytes.resize (static_cast<size_t> (got));
	return bytes;
}

void putInt32 (std::vector<uint8_t>& out, int32_t value)
{
	const uint32_t bits = static_cast<uint32_t> (value);
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> ((bits >> (8 * i)) & 0xFFu));
}

} // namespace

//------------------------------------------------------------------------
int main (int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf ("usage: %s <path to StemDeck.vst3>\n", argv[0]);
		return 2;
	}
	const std::string pluginPath = argv[1];

	std::string error;
	auto module = VST3::Hosting::Module::create (pluginPath, error);
	if (!module)
	{
		std::printf ("FAIL: 加载模块失败：%s\n", error.c_str ());
		return 1;
	}

	auto classInfos = module->getFactory ().classInfos ();
	CHECK (!classInfos.empty ());
	if (classInfos.empty ())
		return 1;

	const VST3::Hosting::ClassInfo* audioClass = nullptr;
	for (const auto& info : classInfos)
	{
		if (info.category () == "Audio Module Class")
			audioClass = &info;
	}
	CHECK (audioClass != nullptr);
	if (!audioClass)
		return 1;

	IPtr<IComponent> component = module->getFactory ().createInstance<IComponent> (audioClass->ID ());
	CHECK (component != nullptr);
	if (!component)
		return 1;

	CHECK (component->initialize (nullptr) == kResultOk);

	IEditController* rawController = nullptr;
	CHECK (component->queryInterface (IEditController::iid, (void**)&rawController) == kResultTrue);
	IPtr<IEditController> controller = owned (rawController);
	CHECK (controller != nullptr);
	if (!controller)
		return 1;

	//---------------------------------------------------------------- 参数表
	const int32 paramCount = controller->getParameterCount ();
	CHECK (paramCount == 1 + static_cast<int32> (kTrackCount) + 3 + 1); // 13

	bool sawModel = false, sawQuality = false, sawDevice = false, sawOverwrite = false,
	     sawProgress = false;
	bool sawTrack[kTrackCount] = {};
	for (int32 i = 0; i < paramCount; ++i)
	{
		ParameterInfo info {};
		CHECK (controller->getParameterInfo (i, info) == kResultTrue);
		const std::string title = toUtf8 (info.title);
		CHECK (!title.empty ());

		if (info.id == kParamModel)
		{
			sawModel = true;
			CHECK (title == "模型");
			CHECK (info.stepCount == static_cast<int32> (kModelCount) - 1);
			CHECK ((info.flags & ParameterInfo::kIsList) != 0);
			CHECK ((info.flags & ParameterInfo::kCanAutomate) != 0);
			CHECK (info.defaultNormalizedValue == 0.0);
		}
		else if (info.id == kParamQuality)
		{
			sawQuality = true;
			CHECK (title == "质量");
			CHECK (info.stepCount == static_cast<int32> (kQualityCount) - 1);
		}
		else if (info.id == kParamDevice)
		{
			sawDevice = true;
			CHECK (title == "设备");
			CHECK (info.stepCount == 1);
		}
		else if (info.id == kParamOverwrite)
		{
			sawOverwrite = true;
			CHECK (title == "覆盖");
			CHECK (info.stepCount == 1);
			CHECK (info.defaultNormalizedValue == 0.0);
		}
		else if (info.id == kParamProgress)
		{
			sawProgress = true;
			CHECK (title == "进度");
			CHECK (info.stepCount == kStepCountContinuous);
			CHECK ((info.flags & ParameterInfo::kIsReadOnly) != 0);
		}
		else if (StemDeck::isTrackParam (info.id))
		{
			// 轨道参数标题／取值按 2026-12-09 定稿的 zh-CN 文案核对（stemdeckstrings.cpp）。
			static const char* const kTrackTitles[kTrackCount] = {
			    "语音", "音乐", "音效", "人声", "伴奏", "鼓", "贝斯", "其他"};
			const size_t index = info.id - kParamTrackFirst;
			CHECK (index < kTrackCount);
			if (index < kTrackCount)
			{
				sawTrack[index] = true;
				CHECK (title == kTrackTitles[index]);
				CHECK (info.stepCount == 1);
				CHECK (info.defaultNormalizedValue == 1.0); // 默认全开
			}
		}
		else
		{
			std::printf ("FAIL: 未预期的参数 id=%u title=%s\n", info.id, title.c_str ());
			++g_failed;
			++g_total;
		}
	}
	CHECK (sawModel && sawQuality && sawDevice && sawOverwrite && sawProgress);
	for (size_t i = 0; i < kTrackCount; ++i)
		CHECK (sawTrack[i]);

	//---------------------------------------------------------------- 列表字符串
	{
		String128 text {};
		CHECK (controller->getParamStringByValue (kParamModel, 0.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "Bandit");
		CHECK (controller->getParamStringByValue (kParamModel, 0.5, text) == kResultTrue);
		CHECK (toUtf8 (text) == "MDX23C");
		CHECK (controller->getParamStringByValue (kParamModel, 1.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "Demucs");

		CHECK (controller->getParamStringByValue (kParamQuality, 0.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "标准");
		CHECK (controller->getParamStringByValue (kParamQuality, 0.5, text) == kResultTrue);
		CHECK (toUtf8 (text) == "精细（未接服务）");
		CHECK (controller->getParamStringByValue (kParamQuality, 1.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "快速（未接服务）");

		CHECK (controller->getParamStringByValue (kParamDevice, 0.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "GPU");
		CHECK (controller->getParamStringByValue (kParamDevice, 1.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "CPU");

		CHECK (controller->getParamStringByValue (kParamTrackFirst, 0.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "关");
		CHECK (controller->getParamStringByValue (kParamTrackFirst, 1.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "开");

		// 覆盖参数的取值
		CHECK (controller->getParamStringByValue (kParamOverwrite, 0.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "关");
		CHECK (controller->getParamStringByValue (kParamOverwrite, 1.0, text) == kResultTrue);
		CHECK (toUtf8 (text) == "开");

		// 反向：字符串 → 归一化值
		ParamValue value = -1.0;
		String128 query {};
		UString (query, str16BufferSize (String128)).fromAscii ("Demucs");
		CHECK (controller->getParamValueByString (kParamModel, query, value) == kResultTrue);
		CHECK (value == 1.0);
	}

	//---------------------------------------------------------------- 状态：保存
	const uint32_t wantedMask = (1u << 3) | (1u << 5); // 人声 + 鼓
	controller->setParamNormalized (kParamModel, 1.0);      // Demucs
	controller->setParamNormalized (kParamQuality, 0.5);    // Fine
	controller->setParamNormalized (kParamDevice, 1.0);     // CPU
	controller->setParamNormalized (kParamOverwrite, 1.0);  // On
	for (size_t i = 0; i < kTrackCount; ++i)
		controller->setParamNormalized (StemDeck::trackParamId (i),
		                                (wantedMask & kTracks[i].mask) ? 1.0 : 0.0);

	MemoryStream saved;
	CHECK (component->getState (&saved) == kResultOk);
	const std::vector<uint8_t> savedBytes = dumpStream (saved);
	CHECK (savedBytes.size () == 8 * 4); // 空目录，固定头

	{
		StemDeck::State decoded;
		std::string note;
		CHECK (StemDeck::decodeState (savedBytes.data (), savedBytes.size (), decoded, note) ==
		       StemDeck::DecodeStatus::Ok);
		CHECK (decoded.modelIndex == 2);
		CHECK (decoded.quality == 1);
		CHECK (decoded.device == 1);
		CHECK (decoded.overwrite == true);
		CHECK (decoded.tracksMask == wantedMask);
		CHECK (decoded.outputDir.empty ());
	}

	// IEditController 侧的状态入口必须写出同一块字节（宿主可能走任一条）。
	{
		MemoryStream editorSaved;
		CHECK (controller->getState (&editorSaved) == kResultOk);
		const std::vector<uint8_t> editorBytes = dumpStream (editorSaved);
		CHECK (editorBytes == savedBytes);
	}

	//---------------------------------------------------------------- 状态：改乱后恢复
	controller->setParamNormalized (kParamModel, 0.0);
	controller->setParamNormalized (kParamQuality, 0.0);
	controller->setParamNormalized (kParamDevice, 0.0);
	controller->setParamNormalized (kParamOverwrite, 0.0);
	for (size_t i = 0; i < kTrackCount; ++i)
		controller->setParamNormalized (StemDeck::trackParamId (i), 0.0);
	CHECK (controller->getParamNormalized (kParamModel) == 0.0);

	{
		std::vector<uint8_t> copy = savedBytes;
		MemoryStream restore (copy.data (), static_cast<TSize> (copy.size ()));
		CHECK (component->setState (&restore) == kResultOk);
	}

	CHECK (controller->getParamNormalized (kParamModel) == 1.0);
	CHECK (controller->getParamNormalized (kParamQuality) == 0.5);
	CHECK (controller->getParamNormalized (kParamDevice) == 1.0);
	CHECK (controller->getParamNormalized (kParamOverwrite) == 1.0);
	for (size_t i = 0; i < kTrackCount; ++i)
	{
		const bool on = (wantedMask & kTracks[i].mask) != 0;
		CHECK (controller->getParamNormalized (StemDeck::trackParamId (i)) == (on ? 1.0 : 0.0));
	}

	// 再存一次必须和第一次逐字节相同（恢复后处理侧取值也一致）。
	{
		MemoryStream again;
		CHECK (component->getState (&again) == kResultOk);
		CHECK (dumpStream (again) == savedBytes);
	}

	//---------------------------------------------------------------- 控制器侧恢复入口
	{
		controller->setParamNormalized (kParamModel, 0.0);
		std::vector<uint8_t> copy = savedBytes;
		MemoryStream restore (copy.data (), static_cast<TSize> (copy.size ()));
		CHECK (controller->setState (&restore) == kResultOk);
		CHECK (controller->getParamNormalized (kParamModel) == 1.0);
	}
	{
		controller->setParamNormalized (kParamModel, 0.0);
		std::vector<uint8_t> copy = savedBytes;
		MemoryStream restore (copy.data (), static_cast<TSize> (copy.size ()));
		CHECK (controller->setComponentState (&restore) == kResultOk);
		CHECK (controller->getParamNormalized (kParamModel) == 1.0);
	}

	//---------------------------------------------------------------- 显式失败：整块拒绝
	{
		std::vector<uint8_t> future;
		putInt32 (future, 3); // major 3：本版本不认识
		putInt32 (future, 0);
		putInt32 (future, 0);
		putInt32 (future, 0);
		putInt32 (future, 0);
		putInt32 (future, 0);
		putInt32 (future, 0);
		putInt32 (future, 0);
		MemoryStream restore (future.data (), static_cast<TSize> (future.size ()));
		CHECK (component->setState (&restore) == kResultFalse);
		// 参数保持恢复前的值，没有被部分覆盖。
		CHECK (controller->getParamNormalized (kParamModel) == 1.0);
	}
	{
		MemoryStream empty;
		CHECK (component->setState (&empty) == kResultFalse);
		CHECK (controller->getParamNormalized (kParamModel) == 1.0);
	}
	{
		std::vector<uint8_t> garbage = {1, 2, 3};
		MemoryStream restore (garbage.data (), static_cast<TSize> (garbage.size ()));
		CHECK (component->setState (&restore) == kResultFalse);
		CHECK (controller->getParamNormalized (kParamModel) == 1.0);
	}

	//---------------------------------------------------------------- M1 旧状态
	{
		std::vector<uint8_t> legacy;
		putInt32 (legacy, 1);
		putInt32 (legacy, 1); // modelIndex = MDX23C
		MemoryStream restore (legacy.data (), static_cast<TSize> (legacy.size ()));
		CHECK (component->setState (&restore) == kResultOk);
		CHECK (controller->getParamNormalized (kParamModel) == 0.5);
	}

	// 单组件插件：处理器与控制器是同一个对象，terminate 只调一次。
	component->terminate ();
	controller = nullptr;
	component = nullptr;

	std::printf ("stemdeck_plugin_smoke_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
