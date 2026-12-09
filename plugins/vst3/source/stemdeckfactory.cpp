//-----------------------------------------------------------------------------
// StemDeck VST3 壳——插件工厂（Windows 上由 dllmain.cpp 之外的 GetPluginFactory 导出）。
//
// 除 VST3 音频组件外，再注册一个 kARAMainFactoryClass 组件：支持 ARA 的宿主
// （Studio One、REAPER 等）靠它把插件识别成 ARA 2 插件；普通 VST3 宿主忽略它。
//-----------------------------------------------------------------------------
#include "public.sdk/source/main/pluginfactory.h"

#include "stemdeckara.h"
#include "stemdeckeffect.h"
#include "version.h"

#define stringCompanyName "StemDeck"
#define stringCompanyWeb "https://github.com/l7feng/stemdeck"
#define stringCompanyEmail ""

using namespace Steinberg;
using namespace Steinberg::Vst;

// ARA 入口点的 IID 实现（同一个二进制里同时给 VST3 与 ARA 用）。
DEF_CLASS_IID (ARA::IMainFactory)
DEF_CLASS_IID (ARA::IPlugInEntryPoint)
DEF_CLASS_IID (ARA::IPlugInEntryPoint2)

namespace {

// ARA 主工厂：宿主通过这个组件拿到 ARA 工厂，再建立文档控制器。
class StemDeckARAMainFactory : public ARA::IMainFactory
{
public:
	StemDeckARAMainFactory () { FUNKNOWN_CTOR }
	virtual ~StemDeckARAMainFactory () { FUNKNOWN_DTOR }

	static FUnknown* createInstance (void*)
	{
		return static_cast<ARA::IMainFactory*> (new StemDeckARAMainFactory);
	}

	DECLARE_FUNKNOWN_METHODS

	const ARA::ARAFactory* PLUGIN_API getFactory () SMTG_OVERRIDE
	{
		return StemDeck::StemDeckDocumentController::getARAFactory ();
	}
};

IMPLEMENT_FUNKNOWN_METHODS (StemDeckARAMainFactory, ARA::IMainFactory,
                            ARA::IMainFactory::iid)

} // namespace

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

	// ARA 2 主工厂组件：名字必须与音频组件一致（多组件宿主按名字配对）。
	DEF_CLASS2 (INLINE_UID (0x53544D02, 0x8A1D5C21, 0x4B7E4F0A, 0x9C3E5B76),
	            PClassInfo::kManyInstances,
	            kARAMainFactoryClass,
	            "StemDeck",
	            0,
	            "",
	            FULL_VERSION_STR,
	            kVstVersionString,
	            StemDeckARAMainFactory::createInstance)

END_FACTORY
