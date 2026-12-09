//-----------------------------------------------------------------------------
// StemDeck VST3 壳——处理器与控制器合一（SingleComponentEffect）。
//
// 为什么用单组件：插件进程绝不能加载 torch，音频也不走实时处理（Bandit 只有 1.8x 实时，
// 实时插入式分轨已在立项裁决里放弃）。所以 M1 的处理链就是「原样透传」，
// 真正的分离在 M3 走 S1 的常驻服务（临时文件往返）。
//-----------------------------------------------------------------------------
#pragma once

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include "stemdeckparamids.h"

namespace StemDeck {

class StemDeckEffect : public Steinberg::Vst::SingleComponentEffect
{
public:
	StemDeckEffect ();

	static Steinberg::FUnknown* createInstance (void*)
	{
		return (Steinberg::Vst::IAudioProcessor*) new StemDeckEffect;
	}

	Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown* context) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API terminate () SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API canProcessSampleSize (Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API setState (Steinberg::IBStream* state) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API getState (Steinberg::IBStream* state) SMTG_OVERRIDE;
	Steinberg::IPlugView* PLUGIN_API createView (const char* name) SMTG_OVERRIDE;

	// 当前选中的引擎下标：0=Bandit，1=MDX23C，2=Demucs。M3 提交任务时用它当 model_id。
	Steinberg::int32 getModelIndex () const { return modelIndex; }

private:
	Steinberg::Vst::Parameter* modelParam {nullptr}; // 由 parameters 容器持有
	Steinberg::int32 modelIndex {0};
};

} // namespace StemDeck
