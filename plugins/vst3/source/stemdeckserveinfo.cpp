//-----------------------------------------------------------------------------
// StemDeck VST3 壳——运行期发现文件实现。
//-----------------------------------------------------------------------------
#include "stemdeckserveinfo.h"

#include "stemdeckjson.h"
#include "stemdecktext.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace StemDeck {

namespace {

// serve.json 只有一行、几百字节；给个上限，免得被换成一个巨大的文件把内存吃掉。
constexpr std::size_t kMaxServeFileBytes = 64 * 1024;

std::string wideToUtf8 (const std::wstring& wide)
{
	if (wide.empty ())
		return {};
#if defined(_WIN32)
	const int needed = WideCharToMultiByte (CP_UTF8, 0, wide.data (), static_cast<int> (wide.size ()),
	                                        nullptr, 0, nullptr, nullptr);
	if (needed <= 0)
		return {};
	std::string utf8 (static_cast<size_t> (needed), '\0');
	WideCharToMultiByte (CP_UTF8, 0, wide.data (), static_cast<int> (wide.size ()), utf8.data (),
	                     needed, nullptr, nullptr);
	return utf8;
#else
	return std::string (wide.begin (), wide.end ());
#endif
}

std::wstring utf8ToWide (const std::string& utf8)
{
	if (utf8.empty ())
		return {};
#if defined(_WIN32)
	const int needed = MultiByteToWideChar (CP_UTF8, 0, utf8.data (), static_cast<int> (utf8.size ()),
	                                        nullptr, 0);
	if (needed <= 0)
		return {};
	std::wstring wide (static_cast<size_t> (needed), L'\0');
	MultiByteToWideChar (CP_UTF8, 0, utf8.data (), static_cast<int> (utf8.size ()), wide.data (),
	                     needed);
	return wide;
#else
	return std::wstring (utf8.begin (), utf8.end ());
#endif
}

std::string envUtf8 (const wchar_t* name)
{
#if defined(_WIN32)
	std::vector<wchar_t> buffer (512);
	for (;;)
	{
		const DWORD got = GetEnvironmentVariableW (name, buffer.data (),
		                                          static_cast<DWORD> (buffer.size ()));
		if (got == 0)
			return {};
		if (got < buffer.size ())
			return wideToUtf8 (std::wstring (buffer.data (), got));
		buffer.resize (static_cast<size_t> (got) + 1);
	}
#else
	(void)name;
	return {};
#endif
}

} // namespace

//------------------------------------------------------------------------
std::string runtimeDir ()
{
	std::string dir = envUtf8 (L"STEMDECK_RUNTIME_DIR");
	if (!dir.empty ())
		return dir;

	dir = envUtf8 (L"LOCALAPPDATA");
	if (!dir.empty ())
		return dir + "\\StemDeck";

	dir = envUtf8 (L"USERPROFILE");
	if (!dir.empty ())
		return dir + "\\StemDeck";

	return ".";
}

//------------------------------------------------------------------------
std::string serveFilePath ()
{
	return runtimeDir () + "\\serve.json";
}

//------------------------------------------------------------------------
bool isProcessAlive (long long pid)
{
	if (pid <= 0)
		return false;
#if defined(_WIN32)
	const HANDLE handle = OpenProcess (0x1000 /* PROCESS_QUERY_LIMITED_INFORMATION */, FALSE,
	                                   static_cast<DWORD> (pid));
	if (!handle)
		return false;
	DWORD code = 0;
	const BOOL ok = GetExitCodeProcess (handle, &code);
	CloseHandle (handle);
	if (!ok)
		return false;
	return code == 259; // STILL_ACTIVE
#else
	if (::kill (static_cast<pid_t> (pid), 0) == 0)
		return true;
	return errno == EPERM;
#endif
}

//------------------------------------------------------------------------
const char* serveInfoStatusText (ServeInfoStatus status)
{
	switch (status)
	{
		case ServeInfoStatus::Ok:
			return "已找到运行中的分轨台服务";
		case ServeInfoStatus::NotFound:
			return "没有找到 serve.json：分轨台服务没在运行";
		case ServeInfoStatus::Corrupt:
			return "serve.json 读不懂（内容不是合法 JSON 或缺字段）";
		case ServeInfoStatus::StalePid:
			return "serve.json 是旧的：它记的服务进程已经不在了";
	}
	return "未知状态";
}

//------------------------------------------------------------------------
ServeInfoStatus readServeInfo (ServeInfo& out, std::string& note)
{
	out = ServeInfo {};
	note.clear ();

	const std::string path = serveFilePath ();
	std::error_code ec;
	std::filesystem::path fsPath;
#if defined(_WIN32)
	fsPath = std::filesystem::path (utf8ToWide (path));
#else
	fsPath = std::filesystem::path (path);
#endif
	if (!std::filesystem::is_regular_file (fsPath, ec) || ec)
	{
		note = std::string (serveInfoStatusText (ServeInfoStatus::NotFound)) + "（" + path + "）";
		return ServeInfoStatus::NotFound;
	}

	const std::uintmax_t size = std::filesystem::file_size (fsPath, ec);
	if (ec || size > kMaxServeFileBytes)
	{
		note = "serve.json 大小异常（" + std::to_string (static_cast<long long> (size)) +
		       " 字节），判为损坏";
		return ServeInfoStatus::Corrupt;
	}

	std::ifstream file (fsPath, std::ios::binary);
	if (!file)
	{
		note = "serve.json 打不开（" + path + "）";
		return ServeInfoStatus::Corrupt;
	}
	std::string text (static_cast<size_t> (size), '\0');
	file.read (text.data (), static_cast<std::streamsize> (size));
	text.resize (static_cast<size_t> (file.gcount ()));

	JsonValue root;
	std::string error;
	if (!parseJson (text, root, error))
	{
		note = "serve.json 不是合法 JSON：" + error;
		return ServeInfoStatus::Corrupt;
	}
	if (!root.isObject ())
	{
		note = "serve.json 顶层不是对象";
		return ServeInfoStatus::Corrupt;
	}

	const JsonValue* host = root.find ("host");
	const JsonValue* port = root.find ("port");
	const JsonValue* token = root.find ("token");
	const JsonValue* pid = root.find ("pid");
	if (!host || !host->isString () || host->asString ().empty ())
	{
		note = "serve.json 缺 host（或不是非空字符串）";
		return ServeInfoStatus::Corrupt;
	}
	if (!port || !port->isNumber ())
	{
		note = "serve.json 缺 port（或不是数字）";
		return ServeInfoStatus::Corrupt;
	}
	const double portValue = port->asNumber ();
	if (!(portValue >= 1.0 && portValue <= 65535.0))
	{
		note = "serve.json 里的 port 越界：" + std::to_string (static_cast<long long> (portValue));
		return ServeInfoStatus::Corrupt;
	}
	if (!token || !token->isString () || token->asString ().empty ())
	{
		note = "serve.json 缺 token（或不是非空字符串）";
		return ServeInfoStatus::Corrupt;
	}

	out.host = host->asString ();
	out.port = static_cast<int> (portValue);
	out.token = token->asString ();
	if (pid && pid->isNumber ())
		out.pid = static_cast<long long> (pid->asInt (0));

	if (out.pid > 0 && !isProcessAlive (out.pid))
	{
		note = std::string (serveInfoStatusText (ServeInfoStatus::StalePid)) + "（pid " +
		       std::to_string (out.pid) + "）";
		return ServeInfoStatus::StalePid;
	}

	return ServeInfoStatus::Ok;
}

} // namespace StemDeck
