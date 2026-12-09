//-----------------------------------------------------------------------------
// StemDeck VST3 壳——处理器与控制器合一（SingleComponentEffect）。
//
// 为什么用单组件：插件进程绝不能加载 torch，音频也不走实时处理（Bandit 只有 1.8x 实时，
// 实时插入式分轨已在立项裁决里放弃）。所以处理链就是「原样透传」，
// 真正的分离在 M3 走 S1 的常驻服务（临时文件往返）。
//
// 本头文件必须第一个 include：vstsinglecomponenteffect.h 靠宏把 IEditController 的
// setState／getState 改名成 setEditorState／getEditorState，先 include 别的 SDK 头会踩命名。
//-----------------------------------------------------------------------------
#pragma once

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include "stemdeckara.h"
#include "stemdeckhost.h"
#include "stemdeckparamids.h"
#include "stemdeckstate.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace StemDeck {

struct JobRequest; // stemdeckjob.h，定义在 .cpp 里用

class StemDeckEffect : public Steinberg::Vst::SingleComponentEffect,
                       public IStemDeckHost,
                       public ARA::IPlugInEntryPoint,
                       public ARA::IPlugInEntryPoint2
{
public:
	StemDeckEffect ();
	~StemDeckEffect ();

	static Steinberg::FUnknown* createInstance (void*)
	{
		return (Steinberg::Vst::IAudioProcessor*) new StemDeckEffect;
	}

	//--- 生命周期与处理 ---
	Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown* context) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API terminate () SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API setActive (Steinberg::TBool state) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API canProcessSampleSize (Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;

	//--- 状态块：处理器侧（IComponent）与控制器侧（IEditController）读写同一块 ---
	// 单组件插件在宿主里走哪条路不统一，三处入口都实现，行为一致、幂等。
	Steinberg::tresult PLUGIN_API setState (Steinberg::IBStream* state) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API getState (Steinberg::IBStream* state) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API setEditorState (Steinberg::IBStream* state) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API getEditorState (Steinberg::IBStream* state) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API setComponentState (Steinberg::IBStream* state) SMTG_OVERRIDE;

	// 宿主在控制器侧直接设参数时也同步处理侧取值。
	Steinberg::tresult PLUGIN_API setParamNormalized (Steinberg::Vst::ParamID tag,
	                                                  Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;

	Steinberg::IPlugView* PLUGIN_API createView (const char* name) SMTG_OVERRIDE;

	//--- ARA::IPlugInEntryPoint / IPlugInEntryPoint2 ---
	const ARA::ARAFactory* PLUGIN_API getFactory () SMTG_OVERRIDE;
	const ARA::ARAPlugInExtensionInstance* PLUGIN_API bindToDocumentController (
	    ARA::ARADocumentControllerRef documentControllerRef) SMTG_OVERRIDE;
	const ARA::ARAPlugInExtensionInstance* PLUGIN_API bindToDocumentControllerWithRoles (
	    ARA::ARADocumentControllerRef documentControllerRef,
	    ARA::ARAPlugInInstanceRoleFlags knownRoles,
	    ARA::ARAPlugInInstanceRoleFlags assignedRoles) SMTG_OVERRIDE;

	//--- FUnknown：单组件基类 + ARA 两个入口点 ---
	OBJ_METHODS (StemDeckEffect, SingleComponentEffect)
	DEFINE_INTERFACES
		DEF_INTERFACE (ARA::IPlugInEntryPoint)
		DEF_INTERFACE (ARA::IPlugInEntryPoint2)
	END_DEFINE_INTERFACES (SingleComponentEffect)
	REFCOUNT_METHODS (SingleComponentEffect)

	//--- IStemDeckHost（视图用）---
	void editParamFromView (uint32_t paramId, double normalized) SMTG_OVERRIDE;
	std::string outputDir () const SMTG_OVERRIDE;
	void setOutputDir (const std::string& utf8) SMTG_OVERRIDE;
	std::string inputPath () const SMTG_OVERRIDE;
	void setInputPath (const std::string& utf8) SMTG_OVERRIDE;
	std::string lastStateNote () const SMTG_OVERRIDE;
	void requestRun () SMTG_OVERRIDE;
	void requestCancel () SMTG_OVERRIDE;
	bool taskRunning () const SMTG_OVERRIDE;
	std::string taskStatus () const SMTG_OVERRIDE;
	void refreshFromTask () SMTG_OVERRIDE;
	AraClipInfo araClipInfo () const SMTG_OVERRIDE;
	void setAraEditorOpen (bool open) SMTG_OVERRIDE;
	uint32_t trackSoloMask () const SMTG_OVERRIDE;
	void toggleTrackSolo (uint32_t paramId) SMTG_OVERRIDE;

	// 把归一化进度推进只读参数。只能在消息线程调用（参数对象不是线程安全的）。
	void setProgress (double normalized);

	// 状态快照与回填（单测与 M3 提交任务都用它取参数）。
	State currentState () const;
	void applyState (const State& state);

private:
	void applyParamPlain (Steinberg::Vst::ParamID tag, Steinberg::Vst::ParamValue normalized);
	void pushParamsFromPlain ();
	Steinberg::tresult writeStateBlock (Steinberg::IBStream* stream);
	Steinberg::tresult readStateBlock (Steinberg::IBStream* stream);
	void setStateNote (const std::string& note);

	//--- 任务线程（Stage 2：ARA 片段 → 临时 WAV → 服务 → 图层）---
	void runAraTask (ClipAudioSnapshot clipAudio, State jobState, std::string tempDir,
	                 std::string inputPath, std::string outDir);
	void setTaskStatus (const std::string& text);
	void appendTaskStatus (const std::string& suffix);
	void joinFinishedWorker ();
	void stopWorker ();
	void installPendingStems ();
	void updateAraLayerMasks ();

	struct PendingStems
	{
		uintptr_t sourceToken {0};
		std::string persistentId;
		std::shared_ptr<const StemSnapshot> snapshot;
	};

	//--- ARA ---
	void updateAraRendering (bool active);

	ARA::PlugIn::PlugInExtension _araPlugInExtension;
	std::atomic<bool> _isActive {false};
	std::atomic<bool> _araRenderingEnabled {false};

	// 图层试听：静音看轨道参数（tracksMask），独奏只存在运行期。
	std::atomic<uint32_t> soloMask {0u};

	// 任务线程写、消息线程装；只在持有 pendingMutex 时读写。
	mutable std::mutex pendingMutex;
	PendingStems pendingStems;
	bool pendingStemsReady {false};

	// 处理侧取值：音频线程写、消息线程读，用原子量避免数据竞争。
	std::atomic<int32_t> modelIndex {0};
	std::atomic<uint32_t> tracksMask {kTracksAllMask};
	std::atomic<int32_t> quality {0};
	std::atomic<int32_t> device {0};
	std::atomic<bool> overwrite {false};

	// 只在消息线程用（视图、状态读写），仍然加锁，避免宿主在别的线程恢复状态时撞车。
	mutable std::mutex stateMutex;
	std::string outputDirValue;
	std::string inputPathValue;
	std::string stateNote;

	// 任务线程写、消息线程读。
	std::atomic<double> progressValue {0.0};
	std::atomic<int> taskState {0}; // 0＝空闲 1＝在跑 2＝正在取消
	std::atomic<bool> cancelFlag {false};
	mutable std::mutex taskMutex;
	std::string taskStatusText {"尚未提交任务"};
	std::thread worker;
};

} // namespace StemDeck
