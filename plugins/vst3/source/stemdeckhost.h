//-----------------------------------------------------------------------------
// StemDeck VST3 壳——视图与处理器之间的窄接口（纯 C++，不引 SDK）。
//
// 视图只拿到 IEditController（读参数）和这个接口（改参数、改路径、发起／取消任务）。
// 好处：视图不需要 include vstsinglecomponenteffect.h——那个头文件靠宏把
// IEditController 的 setState／getState 改名成 setEditorState／getEditorState，
// 谁先 include 谁的命名就变，视图里混进来很容易踩。
//
// 线程纪律（Implement.md 技术防线）：
//   * 下面这些方法全部只能在消息线程调用（视图的点击、定时器）；
//   * 任务线程只写处理器内部的原子量与一把短锁保护的文本，绝不碰 VST3 参数对象；
//   * 进度从任务线程写进原子量，再由 refreshFromTask () 在消息线程推进参数——
//     参数对象不是线程安全的，直接从任务线程写会和宿主／界面抢。
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <string>

namespace StemDeck {

// ARA 片段摘要（视图状态行用；只在消息线程取）。
struct AraClipInfo
{
	bool bound {false};              // 宿主是否已按 ARA 2 绑定本实例
	bool hasClip {false};            // 是否已拿到至少一个播放区域及其音频源
	bool sampleAccessEnabled {false};
	bool sourceCacheReady {false};   // 宿主来源样本缓存是否可读（再次运行需要它）
	bool sampleCacheReady {false};   // 源样本或分离图层已装好（可播放）
	int stemLayerCount {0};          // 已装入的分离图层数
	std::string name;                // 片段名（UTF-8，可能为空）
	double durationSeconds {0.0};
	double sampleRate {0.0};
	int channelCount {0};
	int regionCount {0};
};

class IStemDeckHost
{
public:
	virtual ~IStemDeckHost () = default;

	// 视图改参数：内部走 beginEdit／performEdit／endEdit，并同步处理侧取值。
	// paramId 是 VST3 的 ParamID（uint32），normalized ∈ [0,1]。
	virtual void editParamFromView (uint32_t paramId, double normalized) = 0;

	// 输出目录不是参数（VST3 没有字符串参数），只进状态块。
	virtual std::string outputDir () const = 0;
	virtual void setOutputDir (const std::string& utf8) = 0;

	// 输入音频：M3 暂由用户手动选（宿主取音频在后续里程碑），只存在于运行期，不进状态块。
	virtual std::string inputPath () const = 0;
	virtual void setInputPath (const std::string& utf8) = 0;

	// 最近一次状态读写的说明（成功／钳制／拒绝原因），给界面状态行显示。
	virtual std::string lastStateNote () const = 0;

	// 发起任务：起一个任务线程连服务、提交、轮询。已经在跑就只更新状态文字。
	virtual void requestRun () = 0;
	// 请求取消：置原子标志，任务线程在下一次轮询前发 cancel。
	virtual void requestCancel () = 0;
	// 任务是否在跑（含「正在取消」）。
	virtual bool taskRunning () const = 0;
	// 任务状态文字（进度说明／错误／结果），给状态行。
	virtual std::string taskStatus () const = 0;
	// 把任务线程写下的进度推到只读参数，并回收已结束的线程。消息线程定时调用。
	virtual void refreshFromTask () = 0;

	//--- ARA（阶段一先给状态行用；后续片段卡与图层也走这里）---
	// 取当前实例绑定的 ARA 片段摘要。未绑定时 bound=false。
	virtual AraClipInfo araClipInfo () const = 0;
	// 编辑器窗口打开／关闭时上报给 ARA 宿主（EditorView::setEditorOpen）。
	virtual void setAraEditorOpen (bool open) = 0;

	//--- 图层试听（不持久化，只影响当前 ARA 播放）---
	// 独奏掩码；0＝没有独奏，此时按轨道参数的开/关决定静音。
	virtual uint32_t trackSoloMask () const = 0;
	// 切换某个轨道参数的独奏状态（paramId 必须是轨道参数）。
	virtual void toggleTrackSolo (uint32_t paramId) = 0;
};

} // namespace StemDeck
