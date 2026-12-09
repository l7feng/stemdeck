//-----------------------------------------------------------------------------
// StemDeck VST3 壳——ARA 2 接入（文档控制器／音频源／播放渲染器／编辑器视图／工厂配置）。
//
// 结构参照 ARA SDK 2.3.0 的 TestPlugIn：
//   * DocumentController 每次宿主建文档时由 ARA 库创建；音频源在创建后由宿主
//     打开样本访问时整段读进内存（测试插件同款做法，短片段够用）；
//   * PlaybackRenderer 在 VST3 process() 里被调用，按 ARA 给出的区域位置直接
//     从内存缓存渲染，样点级对齐；分离结果（stem 快照）到位后改混各图层；
//   * EditorView 只用来上报编辑器开合状态（setEditorOpen），界面仍是
//     Win32 + Direct2D 自绘的 StemDeckView。
//
// 线程纪律：
//   * 模型图（缓存、stem 快照）只在消息线程写；写之前经
//     StemDeckDocumentController 的模型图闸门停住渲染线程；
//   * 渲染线程只读缓存，且必须通过闸门进入；
//   * 任务线程绝不碰这里的对象——分离结果先回到处理器，再由消息线程装进来。
//-----------------------------------------------------------------------------
#pragma once

#include "ARA_API/ARAVST3.h"
#include "ARA_Library/PlugIn/ARAPlug.h"

#include "stemdeckhost.h"
#include "stemdeckstem.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace StemDeck {

//----------------------------------------------------------------------------
// 一次运行要交给任务线程的片段音频（从 ARA 源缓存拷贝，消息线程完成）。
// sourceToken 只在消息线程内用于「结果回来时还是不是同一个源」的核对。
//----------------------------------------------------------------------------
struct ClipAudioSnapshot
{
	uintptr_t sourceToken {0};
	std::string persistentId;
	std::string name;
	double sampleRate {0.0};
	double durationSeconds {0.0};
	std::vector<std::vector<float>> channels; // [通道][样本]
};

//----------------------------------------------------------------------------
// 音频源：保住宿主给的原样样本，分离结果按快照挂上来。
//----------------------------------------------------------------------------
class StemDeckAudioSource : public ARA::PlugIn::AudioSource
{
public:
	StemDeckAudioSource (ARA::PlugIn::Document* document, ARA::ARAAudioSourceHostRef hostRef)
	: AudioSource {document, hostRef}
	{}

	// 整段读进内存。只能在消息线程、且渲染器已停住时调用。
	// 读取失败（宿主清空缓冲）时缓存保持空，渲染输出静音。
	void updateRenderSampleCache ();
	void destroyRenderSampleCache ();

	bool hasRenderSampleCache () const noexcept { return _cachedChannelCount > 0 && _cachedSampleCount > 0; }
	ARA::ARASampleCount getCachedSampleCount () const noexcept { return _cachedSampleCount; }
	ARA::ARAChannelCount getCachedChannelCount () const noexcept { return _cachedChannelCount; }
	const float* getRenderSampleCacheForChannel (ARA::ARAChannelCount channel) const noexcept;

	// stem 快照：消息线程装（同样在闸门内），渲染线程只在闸门内读。
	void replaceStemSnapshot (std::shared_ptr<const StemSnapshot> snapshot) noexcept;
	std::shared_ptr<const StemSnapshot> getStemSnapshot () const noexcept { return _stems; }
	bool hasStemSnapshot () const noexcept { return _stems && !_stems->layers.empty () && _stems->sampleRate > 0.0; }

private:
	std::vector<float> _sampleCache; // 按通道连续存放
	ARA::ARASampleCount _cachedSampleCount {0};
	ARA::ARAChannelCount _cachedChannelCount {0};
	std::shared_ptr<const StemSnapshot> _stems;
};

//----------------------------------------------------------------------------
// 文档控制器：创建模型对象、维护渲染线程闸门。
//----------------------------------------------------------------------------
class StemDeckDocumentController : public ARA::PlugIn::DocumentController
{
public:
	using ARA::PlugIn::DocumentController::DocumentController;

	// 供 VST3 的 IPlugInEntryPoint / IMainFactory 取同一个 ARA 工厂。
	static const ARA::ARAFactory* getARAFactory () noexcept;

	// 渲染线程进出模型图的闸门（测试插件同款实现）。
	bool rendererWillAccessModelGraph () noexcept;
	void rendererDidAccessModelGraph () noexcept;

	// 消息线程改模型图（音频源缓存／stem 快照）前停住渲染线程。
	// 只能在消息线程配对调用；end 时若宿主正处在编辑状态，闸门保持关闭，
	// 由 didEndEditing() 统一打开，不能把宿主编辑期间的闸门提前放开。
	void lockModelGraphForMessageThread () noexcept;
	void unlockModelGraphForMessageThread () noexcept;

protected:
	void willBeginEditing () noexcept override;
	void didEndEditing () noexcept override;

	// ARA 文档归档：本插件没有自有数据要存（模型由宿主自身重建）。
	bool doRestoreObjectsFromArchive (ARA::PlugIn::HostArchiveReader* archiveReader,
	                                  const ARA::PlugIn::RestoreObjectsFilter* filter) noexcept override;
	bool doStoreObjectsToArchive (ARA::PlugIn::HostArchiveWriter* archiveWriter,
	                              const ARA::PlugIn::StoreObjectsFilter* filter) noexcept override;

	// 内容更新：不消费 ARA 分析内容，收到通知也不做事。
	void doUpdateAudioSourceContent (ARA::PlugIn::AudioSource* audioSource,
	                                 const ARA::ARAContentTimeRange* range,
	                                 ARA::ContentUpdateScopes scopeFlags) noexcept override;
	void doUpdateMusicalContextContent (ARA::PlugIn::MusicalContext* musicalContext,
	                                   const ARA::ARAContentTimeRange* range,
	                                   ARA::ContentUpdateScopes scopeFlags) noexcept override;

	ARA::PlugIn::AudioSource* doCreateAudioSource (ARA::PlugIn::Document* document,
	                                               ARA::ARAAudioSourceHostRef hostRef) noexcept override;
	void willEnableAudioSourceSamplesAccess (ARA::PlugIn::AudioSource* audioSource,
	                                         bool enable) noexcept override;
	void didEnableAudioSourceSamplesAccess (ARA::PlugIn::AudioSource* audioSource,
	                                        bool enable) noexcept override;
	void didDeactivateAudioSourceForUndoHistory (ARA::PlugIn::AudioSource* audioSource,
	                                             bool deactivate) noexcept override;

	ARA::PlugIn::PlaybackRenderer* doCreatePlaybackRenderer () noexcept override;
	ARA::PlugIn::EditorView* doCreateEditorView () noexcept override;

private:
	void disableRendererModelGraphAccess () noexcept;
	void enableRendererModelGraphAccess () noexcept;

	std::atomic<bool> _renderersCanAccessModelGraph {true};
	std::atomic<int> _countOfRenderersCurrentlyAccessingModelGraph {0};
};

//----------------------------------------------------------------------------
// 播放渲染器。
//----------------------------------------------------------------------------
class StemDeckPlaybackRenderer : public ARA::PlugIn::PlaybackRenderer
{
public:
	using PlaybackRenderer::PlaybackRenderer;

	void enableRendering (ARA::ARASampleRate sampleRate, ARA::ARAChannelCount channelCount,
	                      ARA::ARASampleCount maxSamplesToRender,
	                      bool apiSupportsToggleRendering) noexcept;
	void disableRendering () noexcept;

	// VST3 process() 调用：渲染当前回调覆盖到的 ARA 区域。
	// 输出先清零；未在播放、未启用渲染或模型图不可访问时保持静音。
	// outputChannelCount 是宿主实际给出的输出缓冲数，写入量不会超过它。
	void renderPlaybackRegions (float* const* ppOutput, int outputChannelCount,
	                            ARA::ARASamplePosition samplePosition,
	                            ARA::ARASampleCount samplesToRender, bool isPlayingBack);

	// 把第一个可处理区域的源音频整段拷出来，交给任务线程写临时 WAV。
	// 只在消息线程调用；拷贝期间短暂停住渲染线程（音频保持静音）。
	bool capturePrimaryClipAudio (ClipAudioSnapshot& out, std::string& error);

	// 分离结果装回「发起任务时的同一个音频源」。
	// 源已被移除／替换时返回 false，调用方丢弃结果，不装到别的片段上。
	bool installStemSnapshot (uintptr_t sourceToken, const std::string& persistentId,
	                          std::shared_ptr<const StemSnapshot> snapshot,
	                          std::string& error);

	// 图层试听筛选：普通静音看 audibleMask，有独奏时独奏优先。
	// 音频线程只读原子量，消息线程随时可改。
	void setLayerMasks (uint32_t audibleMask, uint32_t soloMask) noexcept;

	// 界面用：第一个可用片段的名称／时长／采样率／通道数。只在消息线程调用。
	AraClipInfo describeClip () const;

private:
	double _sampleRate {0.0};
	int _channelCount {0};
	bool _renderingEnabled {false};
	bool _apiSupportsToggleRendering {true};
	std::atomic<uint32_t> _audibleMask {0xFFu};
	std::atomic<uint32_t> _soloMask {0u};
};

//----------------------------------------------------------------------------
// 编辑器视图角色：当前只用于把「编辑器已打开」告诉 ARA 宿主。
//----------------------------------------------------------------------------
class StemDeckEditorView : public ARA::PlugIn::EditorView
{
public:
	using EditorView::EditorView;
};

} // namespace StemDeck
