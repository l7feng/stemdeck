//-----------------------------------------------------------------------------
// StemDeck VST3 壳——处理与参数。
//-----------------------------------------------------------------------------
#include "stemdeckeffect.h"
#include "stemdeckview.h"
#include "version.h"

#include "public.sdk/source/vst/vstaudioprocessoralgo.h"
#include "public.sdk/source/vst/vstparameters.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include "base/source/fstreamer.h"

#include <cstring>

namespace StemDeck {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {
// 状态块版本：以后加字段时靠它区分旧工程文件。
constexpr int32 kStateVersion = 1;
constexpr int32 kEditorWidth = 420;
constexpr int32 kEditorHeight = 140;
} // namespace

//------------------------------------------------------------------------
StemDeckEffect::StemDeckEffect ()
{
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::initialize (FUnknown* context)
{
	tresult result = SingleComponentEffect::initialize (context);
	if (result != kResultOk)
		return result;

	// 音频只做透传：宿主链路不能断，真正的分离在服务进程里做。
	addAudioInput (STR16 ("Stereo In"), SpeakerArr::kStereo);
	addAudioOutput (STR16 ("Stereo Out"), SpeakerArr::kStereo);

	// 引擎选择（列表参数，可自动化）。
	auto* model = new StringListParameter (STR16 ("Model"), kParamModel);
	const char* engines[] = {"Bandit", "MDX23C", "Demucs"};
	for (auto* name : engines)
	{
		String128 item {};
		UString (item, USTRINGSIZE (item)).fromAscii (name);
		model->appendString (item);
	}
	modelParam = model;
	parameters.addParameter (model);

	// 只读进度占位，M2 换成真实任务进度。
	parameters.addParameter (STR16 ("Progress"), nullptr, kStepCountContinuous, 0.0,
	                         ParameterInfo::kIsReadOnly, kParamProgress);

	return result;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::terminate ()
{
	modelParam = nullptr; // 参数归 parameters 容器所有，这里只清自己的悬空指针
	return SingleComponentEffect::terminate ();
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::canProcessSampleSize (int32 symbolicSampleSize)
{
	// 透传按字节拷，32/64 位都成立。
	return (symbolicSampleSize == kSample32 || symbolicSampleSize == kSample64) ? kResultTrue
	                                                                           : kResultFalse;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::process (ProcessData& data)
{
	//---1) 参数变化：只关心引擎下标---
	if (auto* changes = data.inputParameterChanges)
	{
		const int32 count = changes->getParameterCount ();
		for (int32 i = 0; i < count; ++i)
		{
			auto* queue = changes->getParameterData (i);
			if (!queue || queue->getParameterId () != kParamModel)
				continue;
			const int32 numPoints = queue->getPointCount ();
			if (numPoints <= 0)
				continue;
			int32 offset = 0;
			ParamValue value = 0.;
			if (queue->getPoint (numPoints - 1, offset, value) == kResultTrue && modelParam)
				modelIndex = static_cast<int32> (modelParam->toPlain (value) + 0.5);
		}
	}

	//---2) 音频原样透传---
	if (data.numInputs == 0 || data.numOutputs == 0)
		return kResultOk;

	auto& in = data.inputs[0];
	auto& out = data.outputs[0];
	if (in.numChannels <= 0)
		return kResultOk;

	const uint32 frameBytes = getSampleFramesSizeInBytes (processSetup, data.numSamples);
	void** inBuffers = getChannelBuffersPointer (processSetup, in);
	void** outBuffers = getChannelBuffersPointer (processSetup, out);
	const int32 numChannels = in.numChannels;

	if (in.silenceFlags == getChannelMask (numChannels))
	{
		out.silenceFlags = in.silenceFlags;
		for (int32 c = 0; c < numChannels; ++c)
		{
			if (inBuffers[c] != outBuffers[c])
				std::memset (outBuffers[c], 0, frameBytes);
		}
		return kResultOk;
	}

	out.silenceFlags = 0;
	for (int32 c = 0; c < numChannels; ++c)
	{
		if (inBuffers[c] != outBuffers[c])
			std::memcpy (outBuffers[c], inBuffers[c], frameBytes);
	}
	return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::setState (IBStream* state)
{
	IBStreamer streamer (state, kLittleEndian);
	int32 version = 0;
	if (!streamer.readInt32 (version))
		return kResultFalse;
	int32 savedModel = 0;
	if (!streamer.readInt32 (savedModel))
		return kResultFalse;

	modelIndex = savedModel;
	if (modelParam)
		setParamNormalized (kParamModel, modelParam->toNormalized (static_cast<ParamValue> (modelIndex)));
	return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::getState (IBStream* state)
{
	IBStreamer streamer (state, kLittleEndian);
	streamer.writeInt32 (kStateVersion);
	streamer.writeInt32 (modelIndex);
	return kResultOk;
}

//------------------------------------------------------------------------
Steinberg::IPlugView* PLUGIN_API StemDeckEffect::createView (const char* name)
{
	if (name && FIDStringsEqual (name, ViewType::kEditor))
		return new StemDeckView (this, ViewRect (0, 0, kEditorWidth, kEditorHeight));
	return nullptr;
}

} // namespace StemDeck
