//-----------------------------------------------------------------------------
// StemDeck VST3 壳——处理、参数与状态。
//-----------------------------------------------------------------------------
#include "stemdeckeffect.h"
#include "stemdeckview.h"

#include "stemdeckclient.h"
#include "stemdeckjob.h"
#include "stemdeckstem.h"
#include "stemdeckstrings.h"
#include "stemdecktext.h"
#include "stemdeckwav.h"

#include "public.sdk/source/vst/vstaudioprocessoralgo.h"
#include "public.sdk/source/vst/vstparameters.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>

namespace StemDeck {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

void utf8ToString128 (String128 out, const char* utf8)
{
	// 注意：out 在这里是退化成指针的形参，sizeof(out) 只有 8 字节，
	// 用 USTRINGSIZE(out) 会把缓冲区长度算成 4、标题被截成 3 个字符。
	// 必须按类型取长度。文案统一走 UTF-8（见 stemdeckstrings.h），这里转 UTF-16。
	const std::u16string wide = utf8ToUtf16 (utf8 ? std::string_view (utf8) : std::string_view ());
	const size_t capacity = str16BufferSize (String128) - 1;
	const size_t count = wide.size () < capacity ? wide.size () : capacity;
	for (size_t i = 0; i < count; ++i)
		out[i] = static_cast<TChar> (wide[i]);
	out[count] = 0;
}

// 建一个列表参数：标题与条目都来自字符串表（stemdeckstrings.h）。
// defaultIndex 是条目下标，参数当前值与默认值都落在这一档。
StringListParameter* makeList (const char* title, ParamID id, const char* const* items,
                               size_t count, int32_t defaultIndex)
{
	String128 titleBuf {};
	utf8ToString128 (titleBuf, title);

	auto* param = new StringListParameter (titleBuf, id);
	for (size_t i = 0; i < count; ++i)
	{
		String128 item {};
		utf8ToString128 (item, items[i]);
		param->appendString (item);
	}

	const ParamValue normalized = normalizedFromIndex (defaultIndex, count);
	param->getInfo ().defaultNormalizedValue = normalized;
	param->setNormalized (normalized);
	return param;
}

// 每次运行一个独立的临时目录：%TEMP%/stemdeck_ara_jobs/job_<时间戳>_<序号>。
// 目录名只含 ASCII，服务进程与插件进程同机同用户，路径可直接传给服务。
std::string createJobTempDir (std::string& error)
{
	error.clear ();
	std::error_code ec;
	const std::filesystem::path base = std::filesystem::temp_directory_path (ec);
	if (ec)
	{
		error = "取系统临时目录失败：" + ec.message ();
		return {};
	}
	static std::atomic<uint32_t> serial {0};
	const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds> (
	                       std::chrono::system_clock::now ().time_since_epoch ())
	                       .count ();
	const std::string name =
	    "job_" + std::to_string (static_cast<long long> (stamp)) + "_" +
	    std::to_string (serial.fetch_add (1, std::memory_order_relaxed));
	const std::filesystem::path dir = base / "stemdeck_ara_jobs" / name;
	std::filesystem::create_directories (dir, ec);
	if (ec)
	{
		error = "创建临时任务目录失败：" + ec.message ();
		return {};
	}
	return dir.u8string ();
}

// 任务结束（成功、失败、取消、异常）都清掉临时目录；
// 结果已经读进内存，输入 WAV 与输出 WAV 都不再需要。
struct TempDirCleanup
{
	std::filesystem::path path;
	~TempDirCleanup ()
	{
		if (!path.empty ())
		{
			std::error_code ec;
			std::filesystem::remove_all (path, ec);
		}
	}
};

} // namespace

//------------------------------------------------------------------------
StemDeckEffect::StemDeckEffect ()
{
	// ARA 渲染要在 process() 里知道宿主是否在播放。没绑 ARA 时宿主不会给
	// projectTimeSamples／播放状态，所以这里只提需求，不改变既有透传路径。
	processContextRequirements.needTransportState ();
}

//------------------------------------------------------------------------
StemDeckEffect::~StemDeckEffect ()
{
	stopWorker ();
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

	//--- 引擎 ---
	{
		const UiText& text = uiText ();
		parameters.addParameter (makeList (text.paramModel, kParamModel, text.modelValues,
		                                   kModelCount, 0));
	}

	//--- 轨道开关：默认全开 ---
	{
		const UiText& text = uiText ();
		const char* onOff[] = {text.overwriteOff, text.overwriteOn};
		for (size_t i = 0; i < kTrackCount; ++i)
			parameters.addParameter (
			    makeList (text.trackValues[i], trackParamId (i), onOff, 2, 1));
	}

	//--- 质量：非标准目前没有可下发的参数，见 stemdecktracks.h ---
	{
		const UiText& text = uiText ();
		parameters.addParameter (makeList (text.paramQuality, kParamQuality, text.qualityValues,
		                                   kQualityCount, 0));
	}

	//--- 设备 ---
	{
		const UiText& text = uiText ();
		parameters.addParameter (makeList (text.paramDevice, kParamDevice, text.deviceValues,
		                                   kDeviceCount, 0));
	}

	//--- 覆盖同名输出 ---
	{
		const UiText& text = uiText ();
		const char* onOff[] = {text.overwriteOff, text.overwriteOn};
		parameters.addParameter (makeList (text.paramOverwrite, kParamOverwrite, onOff, 2, 0));
	}

	//--- 只读进度占位，M3 由任务线程写真实进度 ---
	{
		String128 progressTitle {};
		utf8ToString128 (progressTitle, uiText ().paramProgress);
		parameters.addParameter (progressTitle, nullptr, kStepCountContinuous, 0.0,
		                         ParameterInfo::kIsReadOnly, kParamProgress);
	}

	return result;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::terminate ()
{
	// 宿主卸载插件时任务可能还在跑：请求取消并等线程收尾（轮询周期 1 s，通常 1～2 s 内返回）。
	stopWorker ();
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
void StemDeckEffect::applyParamPlain (ParamID tag, ParamValue normalized)
{
	switch (tag)
	{
		case kParamModel:
			modelIndex.store (indexFromNormalized (normalized, kModelCount));
			break;
		case kParamQuality:
			quality.store (indexFromNormalized (normalized, kQualityCount));
			break;
		case kParamDevice:
			device.store (indexFromNormalized (normalized, kDeviceCount));
			break;
		case kParamOverwrite:
			overwrite.store (indexFromNormalized (normalized, 2) != 0);
			break;
		case kParamProgress:
			break; // 只读显示参数，不进状态块
		default:
			if (isTrackParam (tag))
			{
				const uint32_t bit = kTracks[tag - kParamTrackFirst].mask;
				const bool on = indexFromNormalized (normalized, 2) != 0;
				uint32_t current = tracksMask.load ();
				uint32_t next = current;
				do
				{
					next = on ? (current | bit) : (current & ~bit);
				} while (!tracksMask.compare_exchange_weak (current, next));
			}
			break;
	}
}

//------------------------------------------------------------------------
void StemDeckEffect::pushParamsFromPlain ()
{
	setParamNormalized (kParamModel, normalizedFromIndex (modelIndex.load (), kModelCount));
	setParamNormalized (kParamQuality, normalizedFromIndex (quality.load (), kQualityCount));
	setParamNormalized (kParamDevice, normalizedFromIndex (device.load (), kDeviceCount));
	setParamNormalized (kParamOverwrite, overwrite.load () ? 1.0 : 0.0);

	const uint32_t mask = tracksMask.load ();
	for (size_t i = 0; i < kTrackCount; ++i)
		setParamNormalized (trackParamId (i), (mask & kTracks[i].mask) ? 1.0 : 0.0);
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::setParamNormalized (ParamID tag, ParamValue value)
{
	const tresult result = EditController::setParamNormalized (tag, value);
	applyParamPlain (tag, value);
	return result;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::setActive (TBool state)
{
	const tresult result = SingleComponentEffect::setActive (state);
	if (result != kResultOk)
		return result;

	_isActive.store (state != 0);
	updateAraRendering (state != 0);
	return kResultOk;
}

//------------------------------------------------------------------------
void StemDeckEffect::updateAraRendering (bool active)
{
	auto* renderer =
	    _araPlugInExtension.getPlaybackRenderer<StemDeckPlaybackRenderer> ();
	if (!renderer)
	{
		_araRenderingEnabled.store (false);
		return;
	}

	// 未激活或还没 setup 时关掉渲染；启用需要采样率与输出声道数。
	if (!active || !(processSetup.sampleRate > 0.0))
	{
		if (_araRenderingEnabled.exchange (false))
			renderer->disableRendering ();
		return;
	}

	int32 channels = 2;
	if (!audioOutputs.empty ())
	{
		if (auto* bus = FCast<AudioBus> (audioOutputs[0].get ()))
		{
			const int32 busChannels = SpeakerArr::getChannelCount (bus->getArrangement ());
			if (busChannels > 0)
				channels = busChannels;
		}
	}

	renderer->enableRendering (processSetup.sampleRate, channels,
	                           processSetup.maxSamplesPerBlock, true);
	_araRenderingEnabled.store (true);
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::process (ProcessData& data)
{
	//---1) 参数变化：只更新处理侧取值，不分配、不加锁、不碰磁盘---
	if (auto* changes = data.inputParameterChanges)
	{
		const int32 count = changes->getParameterCount ();
		for (int32 i = 0; i < count; ++i)
		{
			auto* queue = changes->getParameterData (i);
			if (!queue)
				continue;
			const int32 numPoints = queue->getPointCount ();
			if (numPoints <= 0)
				continue;
			int32 offset = 0;
			ParamValue value = 0.;
			if (queue->getPoint (numPoints - 1, offset, value) == kResultTrue)
				applyParamPlain (queue->getParameterId (), value);
		}
	}

	//---2) ARA 模式：按宿主播放位置渲染片段（含分离后的图层）---
	if (auto* araRenderer =
	        _araPlugInExtension.getPlaybackRenderer<StemDeckPlaybackRenderer> ())
	{
		if (data.numOutputs == 0)
			return kResultOk;
		auto& out = data.outputs[0];
		if (out.numChannels <= 0)
			return kResultOk;

		const ARA::ARASamplePosition position =
		    data.processContext ? data.processContext->projectTimeSamples : 0;
		const bool playing =
		    data.processContext &&
		    (data.processContext->state & ProcessContext::kPlaying) != 0;

		if (processSetup.symbolicSampleSize == kSample32 && out.channelBuffers32)
		{
			araRenderer->renderPlaybackRegions (out.channelBuffers32, out.numChannels,
			                                    position, data.numSamples, playing);
		}
		else
		{
			// 64 位缓冲（或宿主没给缓冲指针）：ARA 渲染只准备 32 位路径，
			// 这一块必须显式写静音，不能把未初始化内存送出去。
			void** outBuffers = getChannelBuffersPointer (processSetup, out);
			const uint32 frameBytes =
			    getSampleFramesSizeInBytes (processSetup, data.numSamples);
			for (int32 c = 0; c < out.numChannels; ++c)
				std::memset (outBuffers[c], 0, frameBytes);
		}
		out.silenceFlags = 0;
		return kResultOk;
	}

	//---3) 非 ARA 宿主：音频原样透传---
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
State StemDeckEffect::currentState () const
{
	State state;
	state.modelIndex = modelIndex.load ();
	state.tracksMask = tracksMask.load ();
	state.quality = quality.load ();
	state.device = device.load ();
	state.overwrite = overwrite.load ();
	{
		std::lock_guard<std::mutex> lock (stateMutex);
		state.outputDir = outputDirValue;
	}
	return state;
}

//------------------------------------------------------------------------
void StemDeckEffect::applyState (const State& state)
{
	modelIndex.store (clampIndex (state.modelIndex, kModelCount));
	tracksMask.store (state.tracksMask & kTracksAllMask);
	quality.store (clampIndex (state.quality, kQualityCount));
	device.store (clampIndex (state.device, kDeviceCount));
	overwrite.store (state.overwrite);
	soloMask.store (0); // 独奏是运行期试听状态，不随工程存盘
	{
		std::lock_guard<std::mutex> lock (stateMutex);
		outputDirValue = state.outputDir;
	}
	pushParamsFromPlain ();
	updateAraLayerMasks ();
}

//------------------------------------------------------------------------
void StemDeckEffect::setStateNote (const std::string& note)
{
	std::lock_guard<std::mutex> lock (stateMutex);
	stateNote = note;
}

//------------------------------------------------------------------------
std::string StemDeckEffect::lastStateNote () const
{
	std::lock_guard<std::mutex> lock (stateMutex);
	return stateNote;
}

//------------------------------------------------------------------------
std::string StemDeckEffect::outputDir () const
{
	std::lock_guard<std::mutex> lock (stateMutex);
	return outputDirValue;
}

//------------------------------------------------------------------------
void StemDeckEffect::setOutputDir (const std::string& utf8)
{
	if (utf8.size () > kMaxOutDirBytes)
	{
		setStateNote ("输出目录超过 " + std::to_string (kMaxOutDirBytes) + " 字节，已忽略");
		return;
	}
	if (!isValidUtf8 (reinterpret_cast<const uint8_t*> (utf8.data ()), utf8.size ()))
	{
		setStateNote ("输出目录不是合法 UTF-8，已忽略");
		return;
	}
	{
		std::lock_guard<std::mutex> lock (stateMutex);
		outputDirValue = utf8;
	}
	setStateNote ("输出目录已更新（随工程状态存盘）");
	// 让宿主把工程标成「已修改」，否则用户改完目录直接关工程会丢。
	setDirty (true);
}

//------------------------------------------------------------------------
void StemDeckEffect::editParamFromView (uint32_t paramId, double normalized)
{
	const ParamID tag = static_cast<ParamID> (paramId);
	ParamValue value = normalized;
	if (!(value >= 0.0)) // 兼挡 NaN
		value = 0.0;
	if (value > 1.0)
		value = 1.0;

	beginEdit (tag);
	setParamNormalized (tag, value); // 同步处理侧取值与控制器参数值
	performEdit (tag, value);        // 通知宿主（自动化录制／撤销）
	endEdit (tag);

	// 轨道开关同时是图层静音开关：改了之后立即同步给 ARA 渲染器。
	if (isTrackParam (tag))
		updateAraLayerMasks ();
}

//------------------------------------------------------------------------
void StemDeckEffect::setProgress (double normalized)
{
	ParamValue value = normalized;
	if (!(value >= 0.0))
		value = 0.0;
	if (value > 1.0)
		value = 1.0;
	setParamNormalized (kParamProgress, value);
}

//------------------------------------------------------------------------
void StemDeckEffect::setTaskStatus (const std::string& text)
{
	std::lock_guard<std::mutex> lock (taskMutex);
	taskStatusText = text;
}

//------------------------------------------------------------------------
std::string StemDeckEffect::taskStatus () const
{
	std::lock_guard<std::mutex> lock (taskMutex);
	return taskStatusText;
}

//------------------------------------------------------------------------
bool StemDeckEffect::taskRunning () const
{
	return taskState.load () != 0;
}

//------------------------------------------------------------------------
std::string StemDeckEffect::inputPath () const
{
	std::lock_guard<std::mutex> lock (stateMutex);
	return inputPathValue;
}

//------------------------------------------------------------------------
void StemDeckEffect::setInputPath (const std::string& utf8)
{
	if (utf8.size () > kMaxOutDirBytes)
	{
		setTaskStatus ("输入音频路径超过 " + std::to_string (kMaxOutDirBytes) + " 字节，已忽略");
		return;
	}
	if (!isValidUtf8 (utf8))
	{
		setTaskStatus ("输入音频路径不是合法 UTF-8，已忽略");
		return;
	}
	{
		std::lock_guard<std::mutex> lock (stateMutex);
		inputPathValue = utf8;
	}
	// 运行期设置，不进状态块：工程里存的是「上次选了哪个文件」，换工程就没意义了。
	setTaskStatus (utf8.empty () ? "已清空输入音频" : "输入音频已选定");
}

//------------------------------------------------------------------------
void StemDeckEffect::joinFinishedWorker ()
{
	// 只能在消息线程调用；任务线程已经置 taskState=0 之后才 join。
	if (worker.joinable () && taskState.load () == 0)
		worker.join ();
}

//------------------------------------------------------------------------
void StemDeckEffect::stopWorker ()
{
	cancelFlag.store (true);
	if (worker.joinable ())
		worker.join ();
	taskState.store (0);
	{
		std::lock_guard<std::mutex> lock (pendingMutex);
		pendingStems = PendingStems {};
		pendingStemsReady = false;
	}
}

//------------------------------------------------------------------------
void StemDeckEffect::requestRun ()
{
	joinFinishedWorker ();
	if (taskState.load () != 0)
	{
		setTaskStatus ("已有任务在跑：等它结束，或先点取消");
		return;
	}

	const UiText& text = uiText ();
	const AraClipInfo clip = araClipInfo ();
	if (!clip.bound)
	{
		setTaskStatus (text.statusAraNoHost);
		return;
	}
	if (!clip.hasClip)
	{
		setTaskStatus (text.statusAraNoClip);
		return;
	}

	auto* renderer =
	    _araPlugInExtension.getPlaybackRenderer<StemDeckPlaybackRenderer> ();
	ClipAudioSnapshot clipAudio;
	std::string error;
	if (!renderer || !renderer->capturePrimaryClipAudio (clipAudio, error))
	{
		setTaskStatus (error.empty () ? std::string ("读取 ARA 片段音频失败") : error);
		return;
	}

	const State state = currentState ();
	const std::string tempDir = createJobTempDir (error);
	if (tempDir.empty ())
	{
		setTaskStatus (error);
		return;
	}

	std::error_code ec;
	const std::filesystem::path tempPath = std::filesystem::u8path (tempDir);
	const std::string inputPath = (tempPath / "clip.wav").u8string ();
	const std::string outDir = (tempPath / "out").u8string ();

	cancelFlag.store (false);
	progressValue.store (0.0);
	taskState.store (1);
	updateAraLayerMasks ();
	const std::string displayName = clipAudio.name.empty () ? std::string ("（未命名）") : clipAudio.name;
	setTaskStatus ("已读取片段：" + displayName + "，正在准备临时 WAV…");

	try
	{
		worker = std::thread ([this, clipAudio = std::move (clipAudio), state, tempDir,
		                       inputPath, outDir] () mutable {
			runAraTask (std::move (clipAudio), state, tempDir, inputPath, outDir);
		});
	}
	catch (const std::exception& exception)
	{
		taskState.store (0);
		cancelFlag.store (false);
		{
			std::lock_guard<std::mutex> lock (pendingMutex);
			pendingStemsReady = false;
		}
		std::error_code removeEc;
		std::filesystem::remove_all (std::filesystem::u8path (tempDir), removeEc);
		setTaskStatus (std::string ("启动任务线程失败：") + exception.what ());
	}
}

//------------------------------------------------------------------------
void StemDeckEffect::requestCancel ()
{
	if (taskState.load () != 1)
		return;
	cancelFlag.store (true);
	taskState.store (2);
	setTaskStatus ("正在取消…");
}

//------------------------------------------------------------------------
void StemDeckEffect::refreshFromTask ()
{
	// 任务线程只写原子量／待装快照；这里（消息线程）才碰参数与 ARA 模型图。
	setProgress (progressValue.load ());
	installPendingStems ();
	updateAraLayerMasks ();
	joinFinishedWorker ();
}

//------------------------------------------------------------------------
void StemDeckEffect::appendTaskStatus (const std::string& suffix)
{
	std::lock_guard<std::mutex> lock (taskMutex);
	taskStatusText += suffix;
}

//------------------------------------------------------------------------
void StemDeckEffect::installPendingStems ()
{
	PendingStems pending;
	{
		std::lock_guard<std::mutex> lock (pendingMutex);
		if (!pendingStemsReady)
			return;
		pending = std::move (pendingStems);
		pendingStems = PendingStems {};
		pendingStemsReady = false;
	}

	auto* renderer =
	    _araPlugInExtension.getPlaybackRenderer<StemDeckPlaybackRenderer> ();
	std::string error;
	if (!renderer || !renderer->installStemSnapshot (pending.sourceToken, pending.persistentId,
	                                                 pending.snapshot, error))
	{
		appendTaskStatus ("｜图层未装入：" +
		                  (error.empty () ? std::string ("ARA 播放渲染器不可用") : error));
		return;
	}

	updateAraLayerMasks ();
	const size_t count = pending.snapshot ? pending.snapshot->layers.size () : 0;
	appendTaskStatus ("｜已装入 " + std::to_string (count) + " 层图层，可试听");
}

//------------------------------------------------------------------------
void StemDeckEffect::updateAraLayerMasks ()
{
	auto* renderer =
	    _araPlugInExtension.getPlaybackRenderer<StemDeckPlaybackRenderer> ();
	if (renderer)
		renderer->setLayerMasks (tracksMask.load (), soloMask.load ());
}

//------------------------------------------------------------------------
void StemDeckEffect::runAraTask (ClipAudioSnapshot clipAudio, State jobState,
                                 std::string tempDir, std::string inputPath,
                                 std::string outDir)
{
	TempDirCleanup cleanup {std::filesystem::u8path (tempDir)};

	setTaskStatus ("正在写出临时片段 WAV…");
	{
		WavAudio wav;
		wav.sampleRate = clipAudio.sampleRate;
		wav.channels = std::move (clipAudio.channels);
		std::string writeError;
		if (!writeFloatWav (inputPath, wav, writeError))
		{
			setTaskStatus ("准备片段音频失败：" + writeError);
			taskState.store (0);
			return;
		}
	}

	JobRequest request;
	std::string requestError;
	if (!buildAraJobRequest (jobState, inputPath, outDir, request, requestError))
	{
		setTaskStatus (requestError);
		taskState.store (0);
		return;
	}

	JobResult result;
	ClientOptions options; // 默认 30 s + 5 s 宽限、10 s 心跳，与 Python 客户端同口径
	options.clientName = "vst3";
	Client client (options);

	JobCallbacks callbacks;
	callbacks.onProgress = [this] (double percent, double, double) {
		progressValue.store (percent / 100.0);
	};
	callbacks.onState = [this] (const std::string& state) {
		setTaskStatus ("任务状态：" + state);
	};
	callbacks.onWarning = [this] (const std::string& message) {
		setTaskStatus ("警告：" + message);
	};
	callbacks.onNote = [this] (const std::string& message) { setTaskStatus (message); };

	setTaskStatus ("正在连接分轨台服务…");
	try
	{
		client.connect (); // 读 serve.json → 连接 → 握手；失败抛 ClientError
		result = runJob (client, request, cancelFlag, callbacks);
	}
	catch (const ClientError& error)
	{
		result.outcome = JobOutcome::LocalError;
		result.errorCode = error.code ();
		result.errorMessage = error.message ();
		result.errorHint = error.hint ();
	}

	setTaskStatus (describeResult (result));
	if (result.outcome == JobOutcome::Done)
	{
		progressValue.store (1.0);

		std::vector<StemOutputFile> files;
		for (const JobOutput& output : result.outputs)
		{
			if (!output.path.empty ())
				files.push_back (StemOutputFile {output.key, output.path});
		}

		StemSnapshot snapshot;
		std::vector<std::string> warnings;
		std::string decodeError;
		if (!loadStemSnapshot (files, snapshot, decodeError, &warnings))
		{
			setTaskStatus ("分离完成，但结果音频读取失败：" + decodeError);
		}
		else
		{
			auto pending = std::make_shared<StemSnapshot> (std::move (snapshot));
			{
				std::lock_guard<std::mutex> lock (pendingMutex);
				pendingStems.sourceToken = clipAudio.sourceToken;
				pendingStems.persistentId = clipAudio.persistentId;
				pendingStems.snapshot = pending;
				pendingStemsReady = true;
			}
			std::string message =
			    "分离完成：" + std::to_string (pending->layers.size ()) + " 层图层已就绪";
			const std::string warning =
			    !warnings.empty () ? warnings.front ()
			                       : (!result.warnings.empty () ? result.warnings.front ()
			                                                    : std::string ());
			if (!warning.empty ())
				message += "｜警告：" + warning;
			setTaskStatus (message);
		}
	}

	client.close ();
	taskState.store (0); // 最后一步：之后消息线程才会 join
}

//------------------------------------------------------------------------
tresult StemDeckEffect::writeStateBlock (IBStream* stream)
{
	if (!stream)
		return kResultFalse;

	std::vector<uint8_t> bytes;
	std::string note;
	if (!encodeState (currentState (), bytes, note))
	{
		setStateNote (note);
		return kResultFalse;
	}

	int32 written = 0;
	if (stream->write (bytes.data (), static_cast<int32> (bytes.size ()), &written) != kResultOk ||
	    written != static_cast<int32> (bytes.size ()))
	{
		setStateNote ("写状态块失败（宿主流写入不完整）");
		return kResultFalse;
	}
	setStateNote ("状态已写出（major " + std::to_string (kStateMajor) + "." +
	              std::to_string (kStateMinor) + "）");
	return kResultOk;
}

//------------------------------------------------------------------------
tresult StemDeckEffect::readStateBlock (IBStream* stream)
{
	if (!stream)
		return kResultFalse;

	// 宿主不给长度，所以分块读到内存再解析；上限防止损坏流吃光内存。
	std::vector<uint8_t> bytes;
	uint8_t chunk[4096] = {};
	for (;;)
	{
		int32 got = 0;
		const tresult result = stream->read (chunk, static_cast<int32> (sizeof (chunk)), &got);
		if (result != kResultOk || got <= 0)
			break;
		if (bytes.size () + static_cast<size_t> (got) > kMaxStateBytes)
		{
			setStateNote ("状态块超过 " + std::to_string (kMaxStateBytes) + " 字节上限，判为损坏，已拒绝");
			return kResultFalse;
		}
		bytes.insert (bytes.end (), chunk, chunk + got);
	}

	if (bytes.empty ())
	{
		setStateNote ("状态块为空，已拒绝");
		return kResultFalse;
	}

	State state;
	std::string note;
	const DecodeStatus status = decodeState (bytes.data (), bytes.size (), state, note);
	if (status == DecodeStatus::UnsupportedMajor || status == DecodeStatus::Corrupt)
	{
		// 显式失败：整块拒绝，参数保持当前值，不做部分应用。
		setStateNote (note);
		return kResultFalse;
	}

	applyState (state);
	setStateNote (note.empty () ? std::string ("状态已恢复") : note);
	return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API StemDeckEffect::setState (IBStream* state)
{
	return readStateBlock (state);
}

tresult PLUGIN_API StemDeckEffect::getState (IBStream* state)
{
	return writeStateBlock (state);
}

tresult PLUGIN_API StemDeckEffect::setEditorState (IBStream* state)
{
	return readStateBlock (state);
}

tresult PLUGIN_API StemDeckEffect::getEditorState (IBStream* state)
{
	return writeStateBlock (state);
}

tresult PLUGIN_API StemDeckEffect::setComponentState (IBStream* state)
{
	return readStateBlock (state);
}

//------------------------------------------------------------------------
// ARA 入口点
//------------------------------------------------------------------------
const ARA::ARAFactory* PLUGIN_API StemDeckEffect::getFactory ()
{
	return StemDeckDocumentController::getARAFactory ();
}

const ARA::ARAPlugInExtensionInstance* PLUGIN_API StemDeckEffect::bindToDocumentController (
    ARA::ARADocumentControllerRef /*documentControllerRef*/)
{
	// ARA 1 的单参入口已废弃；ARA 2 宿主走 WithRoles，旧宿主不走这里。
	return nullptr;
}

const ARA::ARAPlugInExtensionInstance* PLUGIN_API
StemDeckEffect::bindToDocumentControllerWithRoles (
    ARA::ARADocumentControllerRef documentControllerRef,
    ARA::ARAPlugInInstanceRoleFlags knownRoles,
    ARA::ARAPlugInInstanceRoleFlags assignedRoles)
{
	const ARA::ARAPlugInExtensionInstance* instance =
	    _araPlugInExtension.bindToARA (documentControllerRef, knownRoles, assignedRoles);
	if (instance && _isActive.load ())
		updateAraRendering (true); // 绑定可能晚于 setActive
	return instance;
}

//------------------------------------------------------------------------
AraClipInfo StemDeckEffect::araClipInfo () const
{
	AraClipInfo info;
	info.bound = _araPlugInExtension.isBoundToARA ();
	if (!info.bound)
		return info;

	if (auto* renderer =
	        _araPlugInExtension.getPlaybackRenderer<StemDeckPlaybackRenderer> ())
	{
		const AraClipInfo clip = renderer->describeClip ();
		info.hasClip = clip.hasClip;
		info.sampleAccessEnabled = clip.sampleAccessEnabled;
		info.sourceCacheReady = clip.sourceCacheReady;
		info.sampleCacheReady = clip.sampleCacheReady;
		info.stemLayerCount = clip.stemLayerCount;
		info.name = clip.name;
		info.durationSeconds = clip.durationSeconds;
		info.sampleRate = clip.sampleRate;
		info.channelCount = clip.channelCount;
		info.regionCount = clip.regionCount;
	}
	return info;
}

//------------------------------------------------------------------------
void StemDeckEffect::setAraEditorOpen (bool open)
{
	if (auto* editorView = _araPlugInExtension.getEditorView ())
		editorView->setEditorOpen (open);
}

//------------------------------------------------------------------------
uint32_t StemDeckEffect::trackSoloMask () const
{
	return soloMask.load ();
}

//------------------------------------------------------------------------
void StemDeckEffect::toggleTrackSolo (uint32_t paramId)
{
	const ParamID tag = static_cast<ParamID> (paramId);
	if (!isTrackParam (tag))
		return;
	const uint32_t bit = kTracks[tag - kParamTrackFirst].mask;
	uint32_t current = soloMask.load ();
	uint32_t next = current;
	do
	{
		next = current ^ bit;
	} while (!soloMask.compare_exchange_weak (current, next));
	updateAraLayerMasks ();
}

//------------------------------------------------------------------------
Steinberg::IPlugView* PLUGIN_API StemDeckEffect::createView (const char* name)
{
	if (name && FIDStringsEqual (name, ViewType::kEditor))
		return new StemDeckView (this, this,
		                         ViewRect (0, 0, StemDeckView::kDesignWidth,
		                                   StemDeckView::kDesignHeight));
	return nullptr;
}

} // namespace StemDeck
