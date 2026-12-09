//-----------------------------------------------------------------------------
// StemDeck VST3 壳——插件工厂（Windows 上由 dllmain.cpp 之外的 GetPluginFactory 导出）。
//-----------------------------------------------------------------------------
#include "public.sdk/source/main/pluginfactory.h"

#include "stemdeckeffect.h"
#include "version.h"

#define stringCompanyName "StemDeck"
#define stringCompanyWeb "https://github.com/l7feng/stemdeck"
#define stringCompanyEmail ""

using namespace Steinberg;
using namespace Steinberg::Vst;

BEGIN_FACTORY_DEF (stringCompanyName, stringCompanyWeb, stringCompanyEmail)

	// 单组件（处理器＋控制器合一）不可分发，所以第 5 个参数是 0。
	DEF_CLASS2 (INLINE_UID (0x53544D01, 0x8A1D5C21, 0x4B7E4F0A, 0x9C3E5B76),
	            PClassInfo::kManyInstances,
	            kVstAudioEffectClass,
	            "StemDeck",
	            0,
	            "Fx|Restoration",
	            FULL_VERSION_STR,
	            kVstVersionString,
	            StemDeck::StemDeckEffect::createInstance)

END_FACTORY
