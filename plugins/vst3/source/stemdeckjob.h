//-----------------------------------------------------------------------------
// StemDeck VST3 壳——任务桥（提交／进度／取消／取结果）。纯 C++，不引 SDK。
//
// 两个壳（95 独立版与 96 插件）共用这一层：壳只负责「取音频」与「交回音频」，
// 发起、进度、取消、取文件全部走这里，不各自实现一遍。
//
// 纪律：
//   * 插件进程绝不加载 torch——这里只做 socket 客户端 + 传文件路径；
//   * 失败显式化：参数不合法、服务不可用、任务失败都带可复制的诊断，绝不静默降级；
//   * 不动 S1 的协议契约：submit 的字段就是 proto.normalize_job 现在认的那几个，
//     没有的字段（质量档位）宁可报错也不发出去让服务端悄悄忽略。
//-----------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "stemdeckclient.h"
#include "stemdeckjson.h"
#include "stemdeckstate.h"

namespace StemDeck {

struct JobRequest
{
	std::string inputPath;            // 输入音频（UTF-8 绝对路径）
	std::string outDir;               // 空＝按服务约定落在输入文件旁的 stemdeck_out
	std::string engine;               // bandit / mdx23c / demucs
	std::string modelId;              // catalog.DEFAULT_MODEL[engine]
	std::vector<std::string> tracks;  // 内部 key，全小写
	std::string device;               // cuda / cpu
	bool overwrite {false};
	std::string client {"vst3"};
	std::string projectId;
	std::string label;
};

struct JobOutput
{
	std::string key;
	std::string name;
	std::string path;
	double seconds {0.0};
	double peak {0.0};
	std::string sha256; // 整文件哈希；PEAK 头带时间戳，跨次不稳定，别拿它比对样本
};

enum class JobOutcome
{
	Done,       // 服务端终态 done
	Failed,     // 服务端终态 failed（error 里有 code／message／hint）
	Cancelled,  // 服务端终态 cancelled
	LocalError, // 没走到终态：本地参数不合法／服务不可用／连接断了／等待超时
};

struct JobResult
{
	JobOutcome outcome {JobOutcome::LocalError};
	std::string jobId;
	std::string state;                  // 服务端最后报的状态字符串
	std::vector<JobOutput> outputs;
	std::vector<std::string> warnings;  // 服务端 warning（技术防线：必须留痕）
	std::string errorCode;
	std::string errorMessage;
	std::string errorHint;
	std::string note;                   // 服务端 note（取消原因等）
	double elapsedSeconds {0.0};

	bool ok () const { return outcome == JobOutcome::Done; }
};

struct JobCallbacks
{
	std::function<void (double percent, double done, double total)> onProgress;
	std::function<void (const std::string& state)> onState;
	std::function<void (const std::string& message)> onWarning;
	std::function<void (const std::string& message)> onNote;
};

// 把插件参数翻译成提交参数。不合法返回 false，error 里给能直接显示给用户的原因。
// 质量档位非 Standard 时在这里显式报错——服务契约没有质量字段。
bool buildJobRequest (const State& state, const std::string& inputPath, JobRequest& out,
                      std::string& error);

// ARA 路径：输入是插件写出的临时片段 WAV，输出目录也是临时目录；
// 其它参数（引擎/轨道/设备/质量校验）与 buildJobRequest 完全同口径。
bool buildAraJobRequest (const State& state, const std::string& clipWavPath,
                         const std::string& outDir, JobRequest& out, std::string& error);

// 用服务的 `models` 应答复核插件里的静态引擎／轨道表（stemdecktracks.h）。
// 不一致返回 false 并说明差在哪：宁可报错，也不按其中一边静默提交。
bool verifyModelTable (const JsonValue& modelsResult, std::string& error);

// 提交并等终态。cancelFlag 置位后，下一次轮询前发 cancel——
// 取消与等待都在同一个线程里走，不做跨线程 shutdown。
// maxSeconds 是总等待上限：服务一直回 pending 也不会让插件无限挂着。
JobResult runJob (Client& client, const JobRequest& request, const std::atomic<bool>& cancelFlag,
                  const JobCallbacks& callbacks, double pollSeconds = 1.0,
                  double maxSeconds = 3600.0);

// 一句话结果说明（界面状态行用）。
std::string describeResult (const JobResult& result);

} // namespace StemDeck
