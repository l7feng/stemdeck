//-----------------------------------------------------------------------------
// StemDeck VST3 壳——ARA 2 接入实现。结构说明见 stemdeckara.h。
//-----------------------------------------------------------------------------
#include "stemdeckara.h"

#include "stemdeckrender.h"
#include "version.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace StemDeck {

namespace {

// 输出通道上限：ARA 音频源可能是任意多声道，轨道插入式分轨只处理常见的
// 单／双声道；超过这个数就按静音处理，避免在音频线程分配内存。
constexpr int kMaxRenderChannels = 32;

// 消息线程改模型图时用：构造停渲染，析构按宿主编辑状态决定是否放行。
struct ModelGraphWriteGuard
{
	StemDeckDocumentController* controller;
	explicit ModelGraphWriteGuard (StemDeckDocumentController* c) noexcept : controller (c)
	{
		if (controller)
			controller->lockModelGraphForMessageThread ();
	}
	~ModelGraphWriteGuard ()
	{
		if (controller)
			controller->unlockModelGraphForMessageThread ();
	}
	ModelGraphWriteGuard (const ModelGraphWriteGuard&) = delete;
	ModelGraphWriteGuard& operator= (const ModelGraphWriteGuard&) = delete;
};

class StemDeckFactoryConfig : public ARA::PlugIn::FactoryConfig
{
public:
	ARA::ARAAPIGeneration getLowestSupportedApiGeneration () const noexcept override
	{
		return ARA::kARAAPIGeneration_2_0_Final;
	}
	ARA::ARAAPIGeneration getHighestSupportedApiGeneration () const noexcept override
	{
		return ARA::kARAAPIGeneration_2_3_Final;
	}

	const char* getFactoryID () const noexcept override { return "com.stemdeck.ara"; }
	const char* getPlugInName () const noexcept override { return "StemDeck"; }
	const char* getManufacturerName () const noexcept override { return "StemDeck"; }
	const char* getInformationURL () const noexcept override
	{
		return "https://github.com/l7feng/stemdeck";
	}
	const char* getVersion () const noexcept override { return FULL_VERSION_STR; }
	const char* getDocumentArchiveID () const noexcept override
	{
		return "com.stemdeck.ara.document/1";
	}

	// 不消费任何 ARA 内容（notes 等），只关心宿主给的原始样本。
	ARA::ARASize getAnalyzeableContentTypesCount () const noexcept override { return 0; }
	const ARA::ARAContentType* getAnalyzeableContentTypes () const noexcept override
	{
		return nullptr;
	}
};

} // namespace

//------------------------------------------------------------------------
// StemDeckAudioSource
//------------------------------------------------------------------------
void StemDeckAudioSource::updateRenderSampleCache ()
{
	destroyRenderSampleCache ();
	if (!isSampleAccessEnabled ())
		return;

	const auto channelCount = static_cast<size_t> (getChannelCount ());
	const auto sampleCount = static_cast<size_t> (getSampleCount ());
	if (channelCount == 0 || sampleCount == 0 ||
	    channelCount > static_cast<size_t> (kMaxRenderChannels))
		return;
	if (sampleCount > (static_cast<size_t> (-1) / 4) / channelCount)
		return; // 尺寸溢出：宁可不出声也不做巨型分配

	try
	{
		_sampleCache.resize (channelCount * sampleCount);
	}
	catch (const std::bad_alloc&)
	{
		return;
	}

	ARA::PlugIn::HostAudioReader audioReader {this};
	void* dataPointers[kMaxRenderChannels] {};
	for (size_t c = 0; c < channelCount; ++c)
		dataPointers[c] = _sampleCache.data () + c * sampleCount;

	const bool ok = audioReader.readAudioSamples (
	    0, static_cast<ARA::ARASampleCount> (sampleCount), dataPointers);
	if (!ok)
	{
		// 宿主读失败时必须清空缓冲；这里再兜一层，绝不把未定义内容送进渲染。
		std::memset (_sampleCache.data (), 0, _sampleCache.size () * sizeof (float));
	}

	_cachedChannelCount = static_cast<ARA::ARAChannelCount> (channelCount);
	_cachedSampleCount = static_cast<ARA::ARASampleCount> (sampleCount);
}

void StemDeckAudioSource::destroyRenderSampleCache ()
{
	_sampleCache.clear ();
	_sampleCache.shrink_to_fit ();
	_cachedChannelCount = 0;
	_cachedSampleCount = 0;
}

const float* StemDeckAudioSource::getRenderSampleCacheForChannel (
    ARA::ARAChannelCount channel) const noexcept
{
	if (channel < 0 || channel >= _cachedChannelCount || _cachedSampleCount <= 0)
		return nullptr;
	return _sampleCache.data () + static_cast<size_t> (channel) *
	                                  static_cast<size_t> (_cachedSampleCount);
}

void StemDeckAudioSource::replaceStemSnapshot (
    std::shared_ptr<const StemSnapshot> snapshot) noexcept
{
	_stems = std::move (snapshot);
}

//------------------------------------------------------------------------
// StemDeckDocumentController
//------------------------------------------------------------------------
const ARA::ARAFactory* StemDeckDocumentController::getARAFactory () noexcept
{
	return ARA::PlugIn::PlugInEntry::getPlugInEntry<StemDeckFactoryConfig,
	                                                StemDeckDocumentController> ()
	    ->getFactory ();
}

bool StemDeckDocumentController::rendererWillAccessModelGraph () noexcept
{
	++_countOfRenderersCurrentlyAccessingModelGraph;
	return _renderersCanAccessModelGraph.load ();
}

void StemDeckDocumentController::rendererDidAccessModelGraph () noexcept
{
	--_countOfRenderersCurrentlyAccessingModelGraph;
}

void StemDeckDocumentController::disableRendererModelGraphAccess () noexcept
{
	_renderersCanAccessModelGraph = false;
	while (_countOfRenderersCurrentlyAccessingModelGraph.load () != 0)
	{
	} // 等当前音频回调退出；ARA 宿主保证不会在渲染线程里改模型
}

void StemDeckDocumentController::enableRendererModelGraphAccess () noexcept
{
	_renderersCanAccessModelGraph = true;
}

void StemDeckDocumentController::lockModelGraphForMessageThread () noexcept
{
	disableRendererModelGraphAccess ();
}

void StemDeckDocumentController::unlockModelGraphForMessageThread () noexcept
{
	// 宿主正在编辑时，闸门由 didEndEditing() 打开；这里不能提前放行。
	if (!isHostEditingDocument ())
		enableRendererModelGraphAccess ();
}

void StemDeckDocumentController::willBeginEditing () noexcept
{
	disableRendererModelGraphAccess ();
}

void StemDeckDocumentController::didEndEditing () noexcept
{
	enableRendererModelGraphAccess ();
}

//------------------------------------------------------------------------
bool StemDeckDocumentController::doRestoreObjectsFromArchive (
    ARA::PlugIn::HostArchiveReader* /*archiveReader*/,
    const ARA::PlugIn::RestoreObjectsFilter* /*filter*/) noexcept
{
	// 没有插件自有数据：文档里的一切（音频源、修改、区域）都由宿主恢复。
	return true;
}

bool StemDeckDocumentController::doStoreObjectsToArchive (
    ARA::PlugIn::HostArchiveWriter* archiveWriter,
    const ARA::PlugIn::StoreObjectsFilter* /*filter*/) noexcept
{
	// 同上：没有要写的字节，但要把进度报完整，宿主才知道归档结束。
	if (archiveWriter)
		archiveWriter->notifyDocumentArchivingProgress (1.0f);
	return true;
}

void StemDeckDocumentController::doUpdateAudioSourceContent (
    ARA::PlugIn::AudioSource* /*audioSource*/,
    const ARA::ARAContentTimeRange* /*range*/,
    ARA::ContentUpdateScopes /*scopeFlags*/) noexcept
{
	// 不消费 ARA 分析内容。
}

void StemDeckDocumentController::doUpdateMusicalContextContent (
    ARA::PlugIn::MusicalContext* /*musicalContext*/,
    const ARA::ARAContentTimeRange* /*range*/,
    ARA::ContentUpdateScopes /*scopeFlags*/) noexcept
{
	// 不消费 ARA 分析内容。
}

ARA::PlugIn::AudioSource* StemDeckDocumentController::doCreateAudioSource (
    ARA::PlugIn::Document* document, ARA::ARAAudioSourceHostRef hostRef) noexcept
{
	return new StemDeckAudioSource (document, hostRef);
}

void StemDeckDocumentController::willEnableAudioSourceSamplesAccess (
    ARA::PlugIn::AudioSource* /*audioSource*/, bool /*enable*/) noexcept
{
	// 样本访问状态要变：先停渲染线程；若宿主正处在编辑状态，渲染本来就已经停了。
	if (!isHostEditingDocument ())
		disableRendererModelGraphAccess ();
}

void StemDeckDocumentController::didEnableAudioSourceSamplesAccess (
    ARA::PlugIn::AudioSource* audioSource, bool enable) noexcept
{
	if (auto* source = static_cast<StemDeckAudioSource*> (audioSource))
	{
		if (enable)
			source->updateRenderSampleCache ();
	}

	if (!isHostEditingDocument ())
		enableRendererModelGraphAccess ();
}

void StemDeckDocumentController::didDeactivateAudioSourceForUndoHistory (
    ARA::PlugIn::AudioSource* audioSource, bool deactivate) noexcept
{
	auto* source = static_cast<StemDeckAudioSource*> (audioSource);
	if (!source)
		return;

	if (!isHostEditingDocument ())
		disableRendererModelGraphAccess ();

	if (deactivate)
		source->destroyRenderSampleCache ();
	else if (source->isSampleAccessEnabled ())
		source->updateRenderSampleCache ();

	if (!isHostEditingDocument ())
		enableRendererModelGraphAccess ();
}

ARA::PlugIn::PlaybackRenderer* StemDeckDocumentController::doCreatePlaybackRenderer () noexcept
{
	return new StemDeckPlaybackRenderer (this);
}

ARA::PlugIn::EditorView* StemDeckDocumentController::doCreateEditorView () noexcept
{
	return new StemDeckEditorView (this);
}

//------------------------------------------------------------------------
// StemDeckPlaybackRenderer
//------------------------------------------------------------------------
void StemDeckPlaybackRenderer::enableRendering (ARA::ARASampleRate sampleRate,
                                                ARA::ARAChannelCount channelCount,
                                                ARA::ARASampleCount /*maxSamplesToRender*/,
                                                bool apiSupportsToggleRendering) noexcept
{
	_sampleRate = sampleRate;
	_channelCount = channelCount > 0 ? channelCount : 2;
	_renderingEnabled = true;
	_apiSupportsToggleRendering = apiSupportsToggleRendering;
}

void StemDeckPlaybackRenderer::disableRendering () noexcept
{
	_renderingEnabled = false;
}

void StemDeckPlaybackRenderer::renderPlaybackRegions (float* const* ppOutput,
                                                      int outputChannelCount,
                                                      ARA::ARASamplePosition samplePosition,
                                                      ARA::ARASampleCount samplesToRender,
                                                      bool isPlayingBack)
{
	if (!ppOutput || outputChannelCount <= 0 || _channelCount <= 0 ||
	    _channelCount > kMaxRenderChannels || samplesToRender <= 0)
		return;

	// 宿主给的缓冲数才是硬上限；总线声道数只用于决定渲染几路。
	const int renderChannels = std::min (_channelCount, outputChannelCount);
	for (int c = 0; c < renderChannels; ++c)
		std::memset (ppOutput[c], 0, sizeof (float) * static_cast<size_t> (samplesToRender));

	if (!isPlayingBack || !_renderingEnabled || !(_sampleRate > 0.0))
		return;

	const uint32_t audibleMask = _audibleMask.load (std::memory_order_relaxed);
	const uint32_t soloMask = _soloMask.load (std::memory_order_relaxed);

	auto* docController = getDocumentController<StemDeckDocumentController> ();
	if (!docController)
		return;
	if (!docController->rendererWillAccessModelGraph ())
	{
		// 模型图正在被改：保持静音，但计数必须退回，否则写线程会死等。
		docController->rendererDidAccessModelGraph ();
		return;
	}

	for (const auto* playbackRegion : getPlaybackRegions ())
	{
		if (!playbackRegion)
			continue;
		const auto* audioModification = playbackRegion->getAudioModification ();
		if (!audioModification)
			continue;
		const auto* audioSource =
		    audioModification->getAudioSource<const StemDeckAudioSource> ();
		if (!audioSource || audioSource->isDeactivatedForUndoHistory ())
			continue;

		const auto stems = audioSource->getStemSnapshot ();
		const bool hasStems =
		    stems && !stems->layers.empty () && stems->sampleRate > 0.0;
		// 有分离结果时不再依赖宿主样本访问；否则必须有源缓存。
		if (!hasStems && !audioSource->isSampleAccessEnabled ())
			continue;

		const int64_t regionStartSong =
		    playbackRegion->getStartInPlaybackSamples (_sampleRate);
		const int64_t regionEndSong = playbackRegion->getEndInPlaybackSamples (_sampleRate);
		const int64_t bufferEnd = samplePosition + samplesToRender;
		if (bufferEnd <= regionStartSong || regionEndSong <= samplePosition)
			continue;

		PlaybackRegionTiming timing;
		timing.playbackStartTime = playbackRegion->getStartInPlaybackTime ();
		timing.playbackDuration = playbackRegion->getDurationInPlaybackTime ();
		timing.modificationStartTime =
		    playbackRegion->getStartInAudioModificationTime ();
		timing.modificationDuration =
		    playbackRegion->getDurationInAudioModificationTime ();
		timing.playbackSampleRate = _sampleRate;
		timing.sourceSampleRate = audioSource->getSampleRate ();
		if (!(timing.playbackDuration > 0.0) || !(timing.sourceSampleRate > 0.0))
			continue;

		if (hasStems)
		{
			for (const auto& layer : stems->layers)
			{
				if (!isLayerAudible (layer.trackMask, audibleMask, soloMask))
					continue;
				const int layerChannels = static_cast<int> (layer.channels.size ());
				if (layerChannels <= 0 || layerChannels > kMaxRenderChannels)
					continue;
				const int64_t layerSamples =
				    static_cast<int64_t> (layer.channels[0].size ());
				if (layerSamples <= 0)
					continue;
				const float* layerPointers[kMaxRenderChannels] {};
				bool valid = true;
				for (int c = 0; c < layerChannels; ++c)
				{
					if (static_cast<int64_t> (layer.channels[c].size ()) != layerSamples)
					{
						valid = false;
						break;
					}
					layerPointers[c] = layer.channels[c].data ();
				}
				if (!valid)
					continue;

				PlaybackRegionTiming layerTiming = timing;
				// 图层采样率可能和服务输入不同（服务按引擎率重采样过）：
				// 源采样位置 = 修改时间 × 图层采样率。
				layerTiming.sourceSampleRate = stems->sampleRate;
				mixRegionIntoOutput (ppOutput, renderChannels, samplePosition, samplesToRender,
				                     regionStartSong, regionEndSong, layerTiming,
				                     layerPointers, layerChannels, layerSamples);
			}
		}
		else if (audioSource->hasRenderSampleCache ())
		{
			const int sourceChannels =
			    static_cast<int> (audioSource->getCachedChannelCount ());
			if (sourceChannels <= 0 || sourceChannels > kMaxRenderChannels)
				continue;
			const float* sourcePointers[kMaxRenderChannels] {};
			for (int c = 0; c < sourceChannels; ++c)
				sourcePointers[c] = audioSource->getRenderSampleCacheForChannel (c);
			mixRegionIntoOutput (ppOutput, renderChannels, samplePosition, samplesToRender,
			                     regionStartSong, regionEndSong, timing, sourcePointers,
			                     sourceChannels, audioSource->getCachedSampleCount ());
		}
	}

	docController->rendererDidAccessModelGraph ();
}

bool StemDeckPlaybackRenderer::capturePrimaryClipAudio (ClipAudioSnapshot& out,
                                                        std::string& error)
{
	out = ClipAudioSnapshot {};
	error.clear ();

	auto* docController = getDocumentController<StemDeckDocumentController> ();
	if (!docController)
	{
		error = "ARA 文档控制器不可用";
		return false;
	}

	ModelGraphWriteGuard guard (docController);

	const StemDeckAudioSource* chosen = nullptr;
	bool sawSource = false;
	for (const auto* region : getPlaybackRegions ())
	{
		if (!region)
			continue;
		const auto* modification = region->getAudioModification ();
		if (!modification)
			continue;
		const auto* source = modification->getAudioSource<const StemDeckAudioSource> ();
		if (!source)
			continue;
		sawSource = true;
		if (source->isDeactivatedForUndoHistory ())
			continue;
		if (!source->isSampleAccessEnabled () || !source->hasRenderSampleCache ())
			continue;
		chosen = source;
		break;
	}

	if (!chosen)
	{
		error = sawSource ? "片段音频缓存尚未就绪：请等宿主完成片段加载后再运行"
		                  : "当前插件实例没有可处理的音频片段";
		return false;
	}

	const auto channelCount = static_cast<int> (chosen->getCachedChannelCount ());
	const int64_t sampleCount = chosen->getCachedSampleCount ();
	if (channelCount <= 0 || channelCount > kMaxRenderChannels || sampleCount <= 0)
	{
		error = "片段音频缓存尺寸不合法";
		return false;
	}

	try
	{
		out.channels.assign (static_cast<size_t> (channelCount),
		                     std::vector<float> (static_cast<size_t> (sampleCount)));
	}
	catch (const std::bad_alloc&)
	{
		error = "片段音频内存不足，无法发起任务";
		return false;
	}

	for (int c = 0; c < channelCount; ++c)
	{
		const float* data = chosen->getRenderSampleCacheForChannel (
		    static_cast<ARA::ARAChannelCount> (c));
		if (!data)
		{
			out = ClipAudioSnapshot {};
			error = "读取片段音频缓存失败";
			return false;
		}
		std::memcpy (out.channels[static_cast<size_t> (c)].data (), data,
		             sizeof (float) * static_cast<size_t> (sampleCount));
	}

	out.sourceToken = reinterpret_cast<uintptr_t> (chosen);
	out.persistentId = chosen->getPersistentID ();
	const char* name = chosen->getName ();
	out.name = name ? name : "";
	out.sampleRate = chosen->getSampleRate ();
	out.durationSeconds = chosen->getDuration ();
	return true;
}

bool StemDeckPlaybackRenderer::installStemSnapshot (
    uintptr_t sourceToken, const std::string& persistentId,
    std::shared_ptr<const StemSnapshot> snapshot, std::string& error)
{
	error.clear ();
	if (!snapshot || snapshot->layers.empty () || !(snapshot->sampleRate > 0.0))
	{
		error = "分离结果为空";
		return false;
	}
	if (sourceToken == 0 && persistentId.empty ())
	{
		error = "无法定位发起任务时的片段";
		return false;
	}

	auto* docController = getDocumentController<StemDeckDocumentController> ();
	if (!docController)
	{
		error = "ARA 文档控制器不可用";
		return false;
	}

	ModelGraphWriteGuard guard (docController);

	StemDeckAudioSource* target = nullptr;
	for (auto* region : getPlaybackRegions ())
	{
		if (!region)
			continue;
		auto* modification = region->getAudioModification ();
		if (!modification)
			continue;
		auto* source = modification->getAudioSource<StemDeckAudioSource> ();
		if (!source)
			continue;
		const bool samePointer =
		    sourceToken != 0 && reinterpret_cast<uintptr_t> (source) == sourceToken;
		const bool sameId = !persistentId.empty () && source->getPersistentID () == persistentId;
		if (samePointer || sameId)
		{
			target = source;
			break;
		}
	}

	if (!target)
	{
		error = "发起任务时的片段已被移除或替换，分离结果未安装";
		return false;
	}

	target->replaceStemSnapshot (std::move (snapshot));
	return true;
}

void StemDeckPlaybackRenderer::setLayerMasks (uint32_t audibleMask,
                                              uint32_t soloMask) noexcept
{
	_audibleMask.store (audibleMask, std::memory_order_relaxed);
	_soloMask.store (soloMask, std::memory_order_relaxed);
}

AraClipInfo StemDeckPlaybackRenderer::describeClip () const
{
	AraClipInfo info;
	const auto& regions = getPlaybackRegions ();
	info.regionCount = static_cast<int> (regions.size ());
	if (regions.empty ())
		return info;

	for (const auto* region : regions)
	{
		if (!region)
			continue;
		const auto* modification = region->getAudioModification ();
		if (!modification)
			continue;
		const auto* source = modification->getAudioSource<const StemDeckAudioSource> ();
		if (!source)
			continue;

		const char* name = source->getName ();
		info.name = name ? name : "";
		info.hasClip = true;
		info.durationSeconds = source->getDuration ();
		info.sampleRate = source->getSampleRate ();
		info.channelCount = source->getChannelCount ();
		info.sampleAccessEnabled = source->isSampleAccessEnabled ();
		info.sourceCacheReady = source->hasRenderSampleCache ();
		const auto stems = source->getStemSnapshot ();
		info.stemLayerCount =
		    (stems && stems->sampleRate > 0.0) ? static_cast<int> (stems->layers.size ()) : 0;
		info.sampleCacheReady = info.sourceCacheReady || info.stemLayerCount > 0;
		break;
	}
	return info;
}

} // namespace StemDeck
