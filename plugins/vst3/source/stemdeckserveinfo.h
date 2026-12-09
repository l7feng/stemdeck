//-----------------------------------------------------------------------------
// StemDeck VST3 壳——运行期发现文件（serve.json）。纯 C++，不引 SDK。
//
// 口径与 src/stemdeck/proto.py 完全一致：
//   * 目录：环境变量 STEMDECK_RUNTIME_DIR 优先，否则 %LOCALAPPDATA%\StemDeck；
//   * 文件：serve.json，内容是一行 JSON：{version, host, port, pid, token, started, runtime_dir}；
//   * 令牌每次起服务都会重生成——旧文件靠 pid 判「服务还在不在」（proto.is_pid_alive）。
//
// 插件绝不自己起服务、绝不改 serve.json：只读。服务没起就把可复制的诊断命令给用户。
//-----------------------------------------------------------------------------
#pragma once

#include <string>

namespace StemDeck {

enum class ServeInfoStatus
{
	Ok,       // 读到了，而且 pid 还活着
	NotFound, // 没有 serve.json：服务没起过（或已被正常关掉）
	Corrupt,  // 有文件但读不懂／字段不合法：可能是别的程序写的或被截断
	StalePid, // 有文件但那个进程已经不在了：服务被杀／崩溃后留下的旧文件
};

struct ServeInfo
{
	std::string host; // 一般是 127.0.0.1
	int port {0};
	std::string token;
	long long pid {0}; // 0＝文件里没写 pid，那就不做存活判断
};

// 运行期目录（UTF-8）。
std::string runtimeDir ();

// serve.json 的完整路径（UTF-8）。
std::string serveFilePath ();

// 读 serve.json。失败时 note 里给原因（可直接显示给用户）。
ServeInfoStatus readServeInfo (ServeInfo& out, std::string& note);

// 进程是否还活着。只查询、不发信号——Windows 上 os.kill(pid, 0) 会真的杀进程，
// proto.is_pid_alive 因此用 OpenProcess + GetExitCodeProcess==STILL_ACTIVE。
bool isProcessAlive (long long pid);

// 状态的中文说明（界面与诊断用）。
const char* serveInfoStatusText (ServeInfoStatus status);

} // namespace StemDeck
