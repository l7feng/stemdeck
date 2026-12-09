//-----------------------------------------------------------------------------
// StemDeck VST3 壳——zh-CN 语言包（英文包后续按同形结构补）。
//-----------------------------------------------------------------------------
#include "stemdeckstrings.h"

#include "stemdecktracks.h"

namespace StemDeck {

namespace {

//--- zh-CN ---

const char* const kZhModels[] = {"Bandit", "MDX23C", "Demucs"};

const char* const kZhTracks[] = {"语音", "音乐", "音效", "人声", "伴奏", "鼓", "贝斯", "其他"};

const char* const kZhQualities[] = {"标准", "精细（未接服务）", "快速（未接服务）"};

const char* const kZhDevices[] = {"GPU", "CPU"};

static_assert (sizeof (kZhModels) / sizeof (kZhModels[0]) == kModelCount,
               "模型文案条数与 kModels 不一致");
static_assert (sizeof (kZhTracks) / sizeof (kZhTracks[0]) == kTrackCount,
               "轨道文案条数与 kTracks 不一致");
static_assert (sizeof (kZhQualities) / sizeof (kZhQualities[0]) == kQualityCount,
               "质量文案条数与 kQualities 不一致");
static_assert (sizeof (kZhDevices) / sizeof (kZhDevices[0]) == kDeviceCount,
               "设备文案条数与 kDevices 不一致");

const UiText kZhCN = {
    /* paramModel */ "模型",
    /* paramTracks */ "轨道",
    /* paramQuality */ "质量",
    /* paramDevice */ "设备",
    /* paramOverwrite */ "覆盖",
    /* paramProgress */ "进度",

    /* modelValues */ kZhModels,
    /* trackValues */ kZhTracks,
    /* qualityValues */ kZhQualities,
    /* deviceValues */ kZhDevices,
    /* overwriteOff */ "关",
    /* overwriteOn */ "开",

    /* windowTitle */ "StemDeck 分轨台",
    /* viewTitle */ "分轨台 · ARA 片段分离",
    /* labelModel */ "模型",
    /* labelTracks */ "轨道",
    /* labelQuality */ "质量",
    /* labelDevice */ "设备",
    /* labelOverwrite */ "覆盖输出",
    /* buttonRun */ "运行分离",
    /* buttonCancel */ "取消",
    /* statusIdle */ "就绪。选择轨道后运行分离。",
    /* statusNoController */ "处理器未连接：宿主尚未完成初始化。",
    /* statusUnreadable */ "状态块读不出来：参数保持默认值。",
    /* statusSeparator */ "｜",

    /* sectionEngine */ "引擎",
    /* sectionTracks */ "轨道",
    /* sectionClip */ "片段",
    /* stateUnavailable */ "不可用",
    /* stateSolo */ "独奏",
    /* hintTrackSolo */ "Shift+单击＝独奏",

    /* clipHintNoHost */ "在 Studio One / REAPER 中把本插件以 ARA 方式插到音频事件上，插件会自动读取片段。",
    /* clipHintNoClip */ "ARA 已连接，等待宿主把片段样本交给插件。",
    /* clipUntitled */ "（未命名片段）",
    /* clipCacheReady */ "片段音频已缓存",
    /* clipCachePending */ "等待宿主样本",
    /* clipNoStems */ "运行分离后，结果以图层混入宿主播放，不写输出目录。",
    /* clipStemsPrefix */ "分离结果：",
    /* clipStemsSuffix */ " 层 · 轨道卡开/关试听，Shift+单击独奏",

    /* statusAraNoHost */ "需要 ARA 宿主：请用 Studio One 或 REAPER 加载本插件。",
    /* statusAraNoClip */ "ARA 已连接：等待宿主提供音频片段。",
    /* statusAraSeparator */ "｜",
    /* unitSeconds */ "秒",
    /* unitKilohertz */ "kHz",
    /* unitChannels */ "声道",
    /* unitRegions */ "区域",
};

} // namespace

//------------------------------------------------------------------------
const UiText& uiText ()
{
	return kZhCN;
}

} // namespace StemDeck
