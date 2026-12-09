//-----------------------------------------------------------------------------
// StemDeck VST3 壳——状态块（保存／恢复的序列化）。纯 C++，不引 SDK，单测直接跑。
//
// 布局（全部小端，宿主给的是 IBStream，这里先落到字节再解析，解析与 SDK 无关）：
//
//   int32  major            当前 2
//   int32  minor            当前 0
//   int32  modelIndex       引擎下标（kModels）
//   uint32 tracksMask       轨道位（kTracks[i].mask 的或）
//   int32  quality          质量档位下标（kQualities）
//   int32  device           设备下标（kDevices）
//   int32  overwrite        0／1
//   uint32 outDirByteLen    输出目录 UTF-8 字节数（不含结尾 0）
//   uint8  outDir[...]      输出目录，UTF-8
//
// 版本策略：
//   * major 变了＝布局可能不兼容：读不回来就整块拒绝（UnsupportedMajor），
//     参数保持默认值，不做「能读多少算多少」的部分应用——那会把新工程的意图读错。
//   * minor 只增不改：同一 major 内只允许在尾部追加字段。读到更高的 minor 时
//     按已知布局解析并忽略尾部未知字节（Ok，note 里写明）。
//   * major＝1 是 M1 开发期的布局（int32 version + int32 model），只留一个兼容读分支，
//     写永远是 major 2。
//   * 枚举越界、未知轨道位按「钳到合法值并在 note 里说明」处理：工程文件可能来自
//     旧版本或被改过，静默丢弃会让用户丢设置，显式拒绝会让工程打不开。
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "stemdecktext.h"
#include "stemdecktracks.h"

namespace StemDeck {

constexpr int32_t kStateMajor = 2;
constexpr int32_t kStateMinor = 0;

// 输出目录上限：路径再长也到不了 4 KiB；超过就判状态块损坏，不做巨量分配。
constexpr uint32_t kMaxOutDirBytes = 4096;

// 整块上限：读状态时防止损坏流把内存吃光。
constexpr size_t kMaxStateBytes = 64 * 1024;

struct State
{
	int32_t modelIndex {0};
	uint32_t tracksMask {kTracksAllMask};
	int32_t quality {0};
	int32_t device {0};
	bool overwrite {false};
	std::string outputDir; // UTF-8，不带结尾 0；空＝按服务契约默认落在输入文件旁
};

enum class DecodeStatus
{
	Ok,              // 当前 major，解析成功
	OkLegacyV1,      // M1 开发期布局，只有引擎下标可信，其余用默认值
	UnsupportedMajor,// major 不认识：调用方必须整块拒绝
	Corrupt,         // 长度不够／字段越界／UTF-8 非法：调用方必须整块拒绝
};

// 写状态块。失败返回 false 并在 note 里给原因（输出目录超长或不是 UTF-8）。
bool encodeState (const State& state, std::vector<uint8_t>& out, std::string& note);

// 读状态块。Ok／OkLegacyV1 时 out 已被填好（越界值已钳制，note 里说明）。
DecodeStatus decodeState (const uint8_t* data, size_t size, State& out, std::string& note);

// UTF-8 合法性检查（拒绝过长编码与代理区）由 stemdecktext.h 提供，
// 状态块与 JSON 字符串共用同一套规则。

} // namespace StemDeck
