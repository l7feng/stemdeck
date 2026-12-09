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
    /* viewTitle */ "分轨台 · 服务接入",
    /* labelModel */ "模型",
    /* labelTracks */ "轨道",
    /* labelQuality */ "质量",
    /* labelDevice */ "设备",
    /* labelOverwrite */ "覆盖同名输出",
    /* labelOutputDir */ "输出目录",
    /* labelInput */ "输入音频",
    /* buttonBrowse */ "浏览…",
    /* buttonRun */ "运行",
    /* buttonCancel */ "取消",
    /* placeholderOutputDir */ "（未设置：按服务约定落在输入文件旁的 stemdeck_out）",
    /* placeholderInput */ "（未选择：先点「浏览…」选一个音频文件）",
    /* statusIdle */ "尚未提交任务",
    /* statusNoController */ "（无控制器）",
    /* statusUnreadable */ "（读不到）",
    /* statusSeparator */ "｜状态：",
    /* filterAudio */ "音频文件",
    /* filterAll */ "所有文件",

    /* sectionEngine */ "引擎",
    /* sectionTracks */ "轨道",
    /* sectionIo */ "输入与输出",
    /* stateUnavailable */ "不可用",
};

} // namespace

//------------------------------------------------------------------------
const UiText& uiText ()
{
	return kZhCN;
}

} // namespace StemDeck
