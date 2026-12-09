//-----------------------------------------------------------------------------
// StemDeck VST3 壳——服务接入（发现文件／客户端／任务桥）的无界面单测。
//
// 用进程内假服务（tests/fake_server.*）跑：不起 Python、不碰用户的服务与 serve.json。
// 需要回环 socket，所以只在 Windows 上真正跑；其它平台留一个空 main。
//-----------------------------------------------------------------------------
#include "stemdeckclient.h"
#include "stemdeckjob.h"
#include "stemdeckjson.h"
#include "stemdeckserveinfo.h"
#include "stemdeckstate.h"
#include "stemdecktext.h"
#include "stemdecktracks.h"

#include "fake_server.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace StemDeck;
using StemDeckTest::FakeServer;

namespace {

int g_total = 0;
int g_failed = 0;

#define CHECK(cond)                                                                      \
	do                                                                                   \
	{                                                                                    \
		++g_total;                                                                       \
		if (!(cond))                                                                     \
		{                                                                                \
			++g_failed;                                                                  \
			std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                 \
		}                                                                                \
	} while (0)

//--- 造服务端应答用的行 -----------------------------------------------

std::string okReply (const std::string& id, const std::string& resultJson)
{
	return "{\"v\":1,\"id\":\"" + id + "\",\"ok\":true,\"result\":" + resultJson + "}";
}

std::string errReply (const std::string& id, const std::string& code, const std::string& message,
                      const std::string& hint = {})
{
	std::string text = "{\"v\":1,\"id\":";
	text += id.empty () ? "null" : ("\"" + id + "\"");
	text += ",\"ok\":false,\"error\":{\"code\":\"" + code + "\",\"message\":\"" + message + "\"";
	if (!hint.empty ())
		text += ",\"hint\":\"" + hint + "\"";
	text += "}}";
	return text;
}

std::string eventReply (const std::string& event, const std::string& jobId,
                        const std::string& dataJson)
{
	return "{\"v\":1,\"event\":\"" + event + "\",\"job_id\":\"" + jobId + "\",\"data\":" +
	       dataJson + "}";
}

// 与插件静态表一致的 models 应答。
std::string modelsResultJson ()
{
	JsonValue rows = JsonValue::makeArray ();
	for (size_t i = 0; i < kModelCount; ++i)
	{
		JsonValue row = JsonValue::makeObject ();
		row.set ("id", JsonValue::makeString (kModels[i].defaultModelId));
		row.set ("engine", JsonValue::makeString (kModels[i].key));
		JsonValue keys = JsonValue::makeArray ();
		for (size_t t = 0; t < kTrackCount; ++t)
		{
			if (kModels[i].tracksMask & kTracks[t].mask)
				keys.push (JsonValue::makeString (kTracks[t].key));
		}
		row.set ("keys", keys);
		rows.push (std::move (row));
	}
	JsonValue result = JsonValue::makeObject ();
	result.set ("models", std::move (rows));
	result.set ("device", JsonValue::makeString ("cuda"));
	return toJsonString (result);
}

ClientOptions fastOptions ()
{
	ClientOptions options;
	options.timeout = 2.0;
	options.grace = 0.5;
	options.heartbeat = 0.0; // 大多数用例不需要心跳，免得干扰超时判定
	options.connectTimeout = 2.0;
	options.clientName = "vst3-test";
	return options;
}

std::string idOf (const JsonValue& request)
{
	return request.stringOr ("id");
}

//------------------------------------------------------------------------
#if defined(_WIN32)

std::filesystem::path makeTempDir ()
{
	const std::filesystem::path dir =
	    std::filesystem::temp_directory_path () /
	    ("stemdeck_service_test_" + std::to_string (GetCurrentProcessId ()));
	std::error_code ec;
	std::filesystem::create_directories (dir, ec);
	return dir;
}

void setEnvWide (const wchar_t* name, const std::wstring& value)
{
	SetEnvironmentVariableW (name, value.c_str ());
}

void unsetEnv (const wchar_t* name)
{
	SetEnvironmentVariableW (name, nullptr);
}

std::wstring getEnvWide (const wchar_t* name)
{
	std::vector<wchar_t> buffer (1024);
	const DWORD got = GetEnvironmentVariableW (name, buffer.data (),
	                                          static_cast<DWORD> (buffer.size ()));
	if (got == 0 || got >= buffer.size ())
		return {};
	return std::wstring (buffer.data (), got);
}

void writeFile (const std::filesystem::path& path, const std::string& content)
{
	std::ofstream file (path, std::ios::binary | std::ios::trunc);
	file << content;
}

//------------------------------------------------------------------------
void testServeInfo (const std::filesystem::path& dir)
{
	const std::wstring saved = getEnvWide (L"STEMDECK_RUNTIME_DIR");
	setEnvWide (L"STEMDECK_RUNTIME_DIR", dir.wstring ());

	CHECK (runtimeDir () == dir.u8string ());
	CHECK (serveFilePath () == dir.u8string () + "\\serve.json");

	ServeInfo info;
	std::string note;

	// 没有文件
	std::error_code ec;
	std::filesystem::remove (dir / "serve.json", ec);
	CHECK (readServeInfo (info, note) == ServeInfoStatus::NotFound);
	CHECK (!note.empty ());

	// 正常：pid 是本进程
	const std::string good =
	    "{\"version\":1,\"host\":\"127.0.0.1\",\"port\":51234,\"pid\":" +
	    std::to_string (GetCurrentProcessId ()) +
	    ",\"token\":\"tok-abc\",\"started\":\"2026-12-09T00:00:00+08:00\"}";
	writeFile (dir / "serve.json", good + "\n");
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Ok);
	CHECK (info.host == "127.0.0.1");
	CHECK (info.port == 51234);
	CHECK (info.token == "tok-abc");
	CHECK (info.pid == static_cast<long long> (GetCurrentProcessId ()));

	// 旧文件：pid 已经不在了
	const std::string stale =
	    "{\"version\":1,\"host\":\"127.0.0.1\",\"port\":51234,\"pid\":2147483647,"
	    "\"token\":\"tok-abc\"}";
	writeFile (dir / "serve.json", stale + "\n");
	CHECK (readServeInfo (info, note) == ServeInfoStatus::StalePid);
	CHECK (!note.empty ());

	// 没有 pid 字段：不做存活判断
	writeFile (dir / "serve.json",
	           "{\"version\":1,\"host\":\"127.0.0.1\",\"port\":51234,\"token\":\"tok\"}\n");
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Ok);
	CHECK (info.pid == 0);

	// 损坏：不是 JSON／缺字段／字段越界
	writeFile (dir / "serve.json", "{\"host\":\n");
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Corrupt);

	writeFile (dir / "serve.json", "[1,2,3]\n");
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Corrupt);

	writeFile (dir / "serve.json",
	           "{\"host\":\"127.0.0.1\",\"port\":51234}\n"); // 缺 token
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Corrupt);

	writeFile (dir / "serve.json",
	           "{\"host\":\"\",\"port\":51234,\"token\":\"t\"}\n"); // host 空
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Corrupt);

	writeFile (dir / "serve.json",
	           "{\"host\":\"127.0.0.1\",\"port\":70000,\"token\":\"t\"}\n"); // 端口越界
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Corrupt);

	writeFile (dir / "serve.json",
	           "{\"host\":\"127.0.0.1\",\"port\":\"51234\",\"token\":\"t\"}\n"); // 端口是字符串
	CHECK (readServeInfo (info, note) == ServeInfoStatus::Corrupt);

	// 进程存活判断：只查询，不发信号
	CHECK (isProcessAlive (static_cast<long long> (GetCurrentProcessId ())));
	CHECK (!isProcessAlive (0));
	CHECK (!isProcessAlive (-1));
	CHECK (!isProcessAlive (2147483647));

	if (saved.empty ())
		unsetEnv (L"STEMDECK_RUNTIME_DIR");
	else
		setEnvWide (L"STEMDECK_RUNTIME_DIR", saved);
}

//------------------------------------------------------------------------
void testHandshake ()
{
	FakeServer server;
	CHECK (server.start ([] (const JsonValue& request) {
		if (request.stringOr ("op") != "hello")
			return std::vector<std::string> {errReply (idOf (request), "unknown_op", "先握手")};
		if (request.stringOr ("token") != "tok-ok")
			return std::vector<std::string> {errReply (idOf (request), "unauthorized",
			                                           "令牌不对，拒绝并断开")};
		return std::vector<std::string> {
		    okReply (idOf (request),
		             "{\"session\":\"sess-1\",\"protocol\":1,\"pid\":4242,\"device\":\"cuda\"}")};
	}));
	if (!server.port ())
		return;

	// 令牌对：握手成功，后续请求带会话号
	{
		Client client (fastOptions ());
		client.connectTo ("127.0.0.1", server.port (), "tok-ok");
		CHECK (client.connected ());
		CHECK (client.session () == "sess-1");
		CHECK (client.serverInfo ().stringOr ("device") == "cuda");
		server.stop ();
	}

	JsonValue hello;
	CHECK (server.firstOp ("hello", hello));
	CHECK (hello.stringOr ("token") == "tok-ok");
	// 客户端名在 params 里（与 S1 服务端 `params.get("client")` 同口径）。
	const JsonValue* helloParams = hello.find ("params");
	CHECK (helloParams != nullptr);
	CHECK (helloParams && helloParams->stringOr ("client") == "vst3-test");
	CHECK (hello.stringOr ("session").empty ()); // 握手时还没有会话号

	// 令牌错：显式失败，不重试
	{
		FakeServer bad;
		CHECK (bad.start ([] (const JsonValue& request) {
			return std::vector<std::string> {errReply (idOf (request), "unauthorized", "令牌不对")};
		}));
		if (!bad.port ())
			return;
		Client client (fastOptions ());
		bool threw = false;
		try
		{
			client.connectTo ("127.0.0.1", bad.port (), "tok-wrong");
		}
		catch (const ClientError& error)
		{
			threw = true;
			CHECK (error.status () == ClientStatus::ServerError);
			CHECK (error.code () == "unauthorized");
		}
		CHECK (threw);
		CHECK (!client.connected ()); // 握手失败必须已经关连接
		bad.stop ();
	}

	// 连不上：没有服务在监听
	{
		Client client (fastOptions ());
		bool threw = false;
		try
		{
			client.connectTo ("127.0.0.1", 1, "tok");
		}
		catch (const ClientError& error)
		{
			threw = true;
			CHECK (error.status () == ClientStatus::ServeUnavailable);
			CHECK (!error.hint ().empty ()); // 带可复制的诊断
		}
		CHECK (threw);
		CHECK (!client.connected ());
	}
}

//------------------------------------------------------------------------
void testRequestEventsAndIds ()
{
	std::vector<std::string> events;
	std::vector<std::string> states;

	FakeServer server;
	CHECK (server.start ([&] (const JsonValue& request) {
		const std::string op = request.stringOr ("op");
		if (op == "hello")
			return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
		if (op == "submit")
		{
			// 先推事件，再推一条「不属于这个请求」的成功应答，最后才是本请求的应答。
			return std::vector<std::string> {
			    eventReply ("state", "job-1", "{\"state\":\"queued\"}"),
			    eventReply ("progress", "job-1", "{\"done\":1,\"total\":4,\"percent\":25.0}"),
			    eventReply ("warning", "job-1", "{\"message\":\"请求 cuda 实际跑 cpu\"}"),
			    okReply ("c99-other", "{\"job_id\":\"别人的任务\"}"),
			    okReply (idOf (request), "{\"job_id\":\"job-1\",\"state\":\"queued\"}")};
		}
		if (op == "ping")
			return std::vector<std::string> {okReply (idOf (request), "{\"pong\":true}")};
		return std::vector<std::string> {errReply (idOf (request), "unknown_op", "不认得")};
	}));
	if (!server.port ())
		return;

	Client client (fastOptions ());
	client.setEventCallback ([&] (const std::string& event, const std::string& jobId,
	                              const JsonValue& data) {
		events.push_back (event + ":" + jobId);
		if (event == "state")
			states.push_back (data.stringOr ("state"));
	});
	client.connectTo ("127.0.0.1", server.port (), "tok");

	JsonValue params = JsonValue::makeObject ();
	params.set ("input", JsonValue::makeString ("D:/a.wav"));
	const JsonValue submitted = client.submit (params);
	CHECK (submitted.stringOr ("job_id") == "job-1"); // 不是那条「别的 id」的应答
	CHECK (events.size () == 3);
	CHECK (events[0] == "state:job-1");
	CHECK (events[1] == "progress:job-1");
	CHECK (events[2] == "warning:job-1");
	CHECK (states.size () == 1 && states[0] == "queued");
	CHECK (client.warnings ().size () == 1);
	CHECK (client.warnings ()[0] == "请求 cuda 实际跑 cpu");

	CHECK (client.ping ());

	// 服务端明确回错误（带本请求的 id）：抛错并关连接
	FakeServer failing;
	CHECK (failing.start ([] (const JsonValue& request) {
		if (request.stringOr ("op") == "hello")
			return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
		return std::vector<std::string> {
		    errReply (idOf (request), "queue_full", "排队已满", "稍后再提交")};
	}));
	if (failing.port ())
	{
		Client other (fastOptions ());
		other.connectTo ("127.0.0.1", failing.port (), "tok");
		bool threw = false;
		try
		{
			other.status ("job-1");
		}
		catch (const ClientError& error)
		{
			threw = true;
			CHECK (error.status () == ClientStatus::ServerError);
			CHECK (error.code () == "queue_full");
			CHECK (error.hint () == "稍后再提交");
		}
		CHECK (threw);
		CHECK (!other.connected ());
	}
	failing.stop ();
	server.stop ();
}

//------------------------------------------------------------------------
void testConnectionLevelErrors ()
{
	// id 为 null 的错误：服务端在「请求还没解析出来」时回的连接级错误。
	// 客户端必须关连接并抛错，不能一直挂到超时。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			return std::vector<std::string> {errReply ("", "bad_request", "单行超过上限")};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			bool threw = false;
			try
			{
				client.status ("job-1");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::ServerError);
				CHECK (error.code () == "bad_request");
			}
			CHECK (threw);
			CHECK (!client.connected ());
		}
		server.stop ();
	}

	// 解不开的行：跳过但计数；后面的正常应答照常返回。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			return std::vector<std::string> {"这不是 JSON", "{\"v\":1,\"id\":\"" + idOf (request) +
			                                             "\",\"ok\":true,\"result\":{\"pong\":true}}"};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			CHECK (client.ping ());
			CHECK (client.skippedLines () == 1);
		}
		server.stop ();
	}

	// 单行超上限（没有换行）：协议错误。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			return std::vector<std::string> {"@raw:" + std::string (4096, 'a')}; // 不带换行的巨行
		}));
		if (server.port ())
		{
			ClientOptions options = fastOptions ();
			options.maxLine = 1024;
			Client client (options);
			client.connectTo ("127.0.0.1", server.port (), "tok");
			bool threw = false;
			try
			{
				client.status ("job-1");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::Protocol);
			}
			CHECK (threw);
			CHECK (!client.connected ());
		}
		server.stop ();
	}

	// 服务直接断开：connection_lost，不静默重连。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			return std::vector<std::string> {}; // 空数组＝断开
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			bool threw = false;
			try
			{
				client.status ("job-1");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::ConnectionLost);
				CHECK (error.code () == "connection_lost");
			}
			CHECK (threw);
			CHECK (!client.connected ());
		}
		server.stop ();
	}

	// 服务不回包：超时并关连接。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			std::this_thread::sleep_for (std::chrono::milliseconds (1500));
			return std::vector<std::string> {okReply (idOf (request), "{\"pong\":true}")};
		}));
		if (server.port ())
		{
			ClientOptions options = fastOptions ();
			options.timeout = 0.2;
			options.grace = 0.2;
			Client client (options);
			client.connectTo ("127.0.0.1", server.port (), "tok");
			bool threw = false;
			try
			{
				client.status ("job-1");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::Timeout);
			}
			CHECK (threw);
			CHECK (!client.connected ());
		}
		server.stop ();
	}

	// 心跳：ping 发出去之后两个周期（外加宽限）都没数据 → 服务假死，connection_lost。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			std::this_thread::sleep_for (std::chrono::milliseconds (2500));
			return std::vector<std::string> {okReply (idOf (request), "{\"pong\":true}")};
		}));
		if (server.port ())
		{
			ClientOptions options = fastOptions ();
			options.timeout = 5.0;
			options.grace = 0.1;
			options.heartbeat = 0.2;
			Client client (options);
			client.connectTo ("127.0.0.1", server.port (), "tok");
			bool threw = false;
			try
			{
				client.status ("job-1");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::ConnectionLost);
			}
			CHECK (threw);
			CHECK (!client.connected ());
			// 假服务是单线程的，此刻正阻塞在 status 的 handler 里，读不到我们发的 ping，
			// 所以只能在客户端侧证明「心跳确实发出去了」。
			CHECK (client.heartbeatsSent () >= 1);
		}
		server.stop ();
	}

	// 应答的协议版本不是 1：显式拒绝，不猜。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			if (request.stringOr ("op") == "hello")
				return std::vector<std::string> {okReply (idOf (request), "{\"session\":\"s\"}")};
			return std::vector<std::string> {"{\"v\":2,\"id\":\"" + idOf (request) +
			                                 "\",\"ok\":true,\"result\":{}}"};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			bool threw = false;
			try
			{
				client.status ("job-1");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::Protocol);
				CHECK (error.code () == "unsupported_version");
			}
			CHECK (threw);
		}
		server.stop ();
	}

	// 握手应答里没有 session：不能继续。
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& request) {
			return std::vector<std::string> {okReply (idOf (request), "{\"protocol\":1}")};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			bool threw = false;
			try
			{
				client.connectTo ("127.0.0.1", server.port (), "tok");
			}
			catch (const ClientError& error)
			{
				threw = true;
				CHECK (error.status () == ClientStatus::Protocol);
			}
			CHECK (threw);
			CHECK (!client.connected ());
		}
		server.stop ();
	}
}

//------------------------------------------------------------------------
void testBuildJobRequest (const std::filesystem::path& inputFile)
{
	State state; // 默认：Bandit + 全轨道 + Standard + GPU + 不覆盖
	JobRequest request;
	std::string error;

	CHECK (buildJobRequest (state, inputFile.u8string (), request, error));
	CHECK (error.empty ());
	CHECK (request.engine == "bandit");
	CHECK (request.modelId == "bandit_multi");
	CHECK (request.device == "cuda");
	CHECK (request.overwrite == false);
	CHECK (request.client == "vst3");
	CHECK (request.tracks.size () == 3);
	CHECK (request.tracks[0] == "speech");
	CHECK (request.tracks[1] == "music");
	CHECK (request.tracks[2] == "sfx");
	CHECK (request.outDir.empty ());

	// 输出目录随状态走
	State withDir = state;
	withDir.outputDir = "D:/out";
	CHECK (buildJobRequest (withDir, inputFile.u8string (), request, error));
	CHECK (request.outDir == "D:/out");

	// 质量非标准档：显式报错，不发出去让服务端静默忽略
	State fine = state;
	fine.quality = 1;
	CHECK (!buildJobRequest (fine, inputFile.u8string (), request, error));
	CHECK (error.find ("标准") != std::string::npos);
	CHECK (error.find ("未接服务") != std::string::npos);

	// 当前引擎没有勾中的轨道
	State noTracks = state;
	noTracks.tracksMask = (1u << 3) | (1u << 5); // 人声 + 鼓，Bandit 出不了
	CHECK (!buildJobRequest (noTracks, inputFile.u8string (), request, error));
	CHECK (!error.empty ());

	// 换引擎后同一组轨道又能出
	State demucs = noTracks;
	demucs.modelIndex = 2;
	CHECK (buildJobRequest (demucs, inputFile.u8string (), request, error));
	CHECK (request.engine == "demucs");
	CHECK (request.modelId == "htdemucs_ft");
	CHECK (request.tracks.size () == 2);

	// 没有输入文件／文件不存在
	CHECK (!buildJobRequest (state, "", request, error));
	CHECK (!error.empty ());
	CHECK (!buildJobRequest (state, (inputFile.parent_path () / "nope.wav").u8string (), request,
	                        error));
	CHECK (error.find ("不存在") != std::string::npos);

	// 设备与覆盖跟着状态走
	State cpu = state;
	cpu.device = 1;
	cpu.overwrite = true;
	CHECK (buildJobRequest (cpu, inputFile.u8string (), request, error));
	CHECK (request.device == "cpu");
	CHECK (request.overwrite);

	// ARA 任务：临时输出目录必填，且优先于状态块里的输出目录。
	CHECK (!buildAraJobRequest (state, inputFile.u8string (), "", request, error));
	CHECK (error.find ("临时输出目录") != std::string::npos);
	CHECK (!buildAraJobRequest (state, inputFile.u8string (), "\xFF", request, error));
	CHECK (error.find ("UTF-8") != std::string::npos);

	State withStateDir = state;
	withStateDir.outputDir = "D:/state-out";
	CHECK (buildAraJobRequest (withStateDir, inputFile.u8string (), "D:/tmp/ara-out", request,
	                          error));
	CHECK (error.empty ());
	CHECK (request.inputPath == inputFile.u8string ());
	CHECK (request.outDir == "D:/tmp/ara-out");

	CHECK (!buildAraJobRequest (state, "", "D:/tmp/ara-out", request, error));
	CHECK (!error.empty ());
}

//------------------------------------------------------------------------
void testVerifyModelTable ()
{
	std::string error;
	JsonValue good;
	CHECK (parseJson (modelsResultJson (), good, error));
	CHECK (verifyModelTable (good, error));
	CHECK (error.empty ());

	// 应答里没有 models 数组
	JsonValue empty = JsonValue::makeObject ();
	CHECK (!verifyModelTable (empty, error));
	CHECK (!error.empty ());

	// 服务没登记某个引擎
	JsonValue missing;
	CHECK (parseJson ("{\"models\":[{\"id\":\"bandit_multi\",\"engine\":\"bandit\","
	                  "\"keys\":[\"speech\",\"music\",\"sfx\"]}]}",
	                  missing, error));
	CHECK (!verifyModelTable (missing, error));
	CHECK (error.find ("mdx23c") != std::string::npos);

	// 轨道两边不一致
	JsonValue mismatch;
	CHECK (parseJson ("{\"models\":[{\"id\":\"bandit_multi\",\"engine\":\"bandit\","
	                  "\"keys\":[\"speech\",\"music\"]},"
	                  "{\"id\":\"mdx23c_instvoc_hq\",\"engine\":\"mdx23c\","
	                  "\"keys\":[\"vocals\",\"instrumental\"]},"
	                  "{\"id\":\"htdemucs_ft\",\"engine\":\"demucs\","
	                  "\"keys\":[\"vocals\",\"drums\",\"bass\",\"other\"]}]}",
	                  mismatch, error));
	CHECK (!verifyModelTable (mismatch, error));
	CHECK (error.find ("sfx") != std::string::npos);

	// 默认模型 id 不一致
	JsonValue otherId;
	CHECK (parseJson ("{\"models\":[{\"id\":\"bandit_speech\",\"engine\":\"bandit\","
	                  "\"keys\":[\"speech\",\"music\",\"sfx\"]},"
	                  "{\"id\":\"mdx23c_instvoc_hq\",\"engine\":\"mdx23c\","
	                  "\"keys\":[\"vocals\",\"instrumental\"]},"
	                  "{\"id\":\"htdemucs_ft\",\"engine\":\"demucs\","
	                  "\"keys\":[\"vocals\",\"drums\",\"bass\",\"other\"]}]}",
	                  otherId, error));
	CHECK (!verifyModelTable (otherId, error));
	CHECK (!error.empty ());
}

//------------------------------------------------------------------------
void testRunJobHappyPath (const std::filesystem::path& inputFile)
{
	std::atomic<int> waits {0};
	std::vector<double> percents;
	std::vector<std::string> states;
	std::vector<std::string> notes;
	bool outerCallbackCalled = false;

	FakeServer server;
	CHECK (server.start ([&] (const JsonValue& request) {
		const std::string op = request.stringOr ("op");
		const std::string id = idOf (request);
		if (op == "hello")
			return std::vector<std::string> {okReply (id, "{\"session\":\"s\"}")};
		if (op == "models")
			return std::vector<std::string> {okReply (id, modelsResultJson ())};
		if (op == "submit")
			return std::vector<std::string> {
			    eventReply ("state", "job-1", "{\"state\":\"queued\"}"),
			    okReply (id, "{\"job_id\":\"job-1\",\"state\":\"queued\",\"position\":1}")};
		if (op == "wait")
		{
			if (waits.fetch_add (1) == 0)
			{
				return std::vector<std::string> {
				    eventReply ("progress", "job-1",
				                "{\"done\":1,\"total\":4,\"percent\":25.0,\"eta\":3.0}"),
				    okReply (id, "{\"job\":{\"id\":\"job-1\",\"state\":\"running\","
				                 "\"progress\":{\"done\":1,\"total\":4,\"percent\":25.0,"
				                 "\"eta\":3.0},\"outputs\":[],\"warnings\":[],\"error\":null,"
				                 "\"note\":\"\"},\"pending\":true}")};
			}
			return std::vector<std::string> {
			    okReply (id,
			             "{\"job\":{\"id\":\"job-1\",\"state\":\"done\",\"progress\":{\"done\":4,"
			             "\"total\":4,\"percent\":100.0,\"eta\":0.0},"
			             "\"outputs\":[{\"key\":\"speech\",\"name\":\"a_speech.wav\","
			             "\"path\":\"D:/out/a_speech.wav\",\"seconds\":12.5,\"peak\":0.9,"
			             "\"sha256\":\"abc\"},"
			             "{\"key\":\"music\",\"name\":\"a_music.wav\","
			             "\"path\":\"D:/out/a_music.wav\",\"seconds\":12.5,\"peak\":0.8,"
			             "\"sha256\":null}],"
			             "\"warnings\":[\"请求 cuda 实际跑 cpu\"],\"error\":null,"
			             "\"note\":\"\"},\"pending\":false}")};
		}
		return std::vector<std::string> {errReply (id, "unknown_op", "不认得 " + op)};
	}));
	if (!server.port ())
		return;

	State state;
	JobRequest request;
	std::string error;
	CHECK (buildJobRequest (state, inputFile.u8string (), request, error));

	Client client (fastOptions ());
	client.connectTo ("127.0.0.1", server.port (), "tok");
	client.setEventCallback ([&] (const std::string&, const std::string&, const JsonValue&) {
		outerCallbackCalled = true; // runJob 会换掉回调；跑完必须换回来
	});

	JobCallbacks callbacks;
	callbacks.onProgress = [&] (double percent, double, double) { percents.push_back (percent); };
	callbacks.onState = [&] (const std::string& s) { states.push_back (s); };
	callbacks.onNote = [&] (const std::string& n) { notes.push_back (n); };

	std::atomic<bool> cancelFlag {false};
	const JobResult result = runJob (client, request, cancelFlag, callbacks, 0.05);

	CHECK (result.outcome == JobOutcome::Done);
	CHECK (result.jobId == "job-1");
	CHECK (result.state == "done");
	CHECK (result.outputs.size () == 2);
	CHECK (result.outputs[0].key == "speech");
	CHECK (result.outputs[0].path == "D:/out/a_speech.wav");
	CHECK (result.outputs[0].seconds == 12.5);
	CHECK (result.outputs[0].peak == 0.9);
	CHECK (result.outputs[0].sha256 == "abc");
	CHECK (result.outputs[1].sha256.empty ()); // null → 空串
	CHECK (result.warnings.size () == 1);
	CHECK (result.warnings[0] == "请求 cuda 实际跑 cpu");
	CHECK (result.errorCode.empty ());
	CHECK (!percents.empty ());
	CHECK (percents.front () == 25.0);
	CHECK (!states.empty ());
	CHECK (states.front () == "queued");
	CHECK (states.back () == "done");
	CHECK (!outerCallbackCalled); // 事件没有漏到外层回调
	CHECK (static_cast<bool> (client.eventCallback ())); // 跑完换回来了

	// 提交参数口径：就是 proto.normalize_job 认的那几个字段
	JsonValue submit;
	CHECK (server.firstOp ("submit", submit));
	const JsonValue* params = submit.find ("params");
	CHECK (params != nullptr);
	CHECK (params->stringOr ("engine") == "bandit");
	CHECK (params->stringOr ("model_id") == "bandit_multi");
	CHECK (params->stringOr ("device") == "cuda");
	CHECK (params->stringOr ("client") == "vst3");
	CHECK (params->boolOr ("overwrite") == false);
	CHECK (params->find ("out_dir") == nullptr); // 空目录不传，让服务端按约定落
	const JsonValue* tracks = params->find ("tracks");
	CHECK (tracks != nullptr && tracks->isArray () && tracks->items ().size () == 3);
	CHECK (tracks->items ()[0].asString () == "speech");
	CHECK (params->find ("quality") == nullptr); // 服务契约没有质量字段，绝不发

	const std::string summary = describeResult (result);
	CHECK (summary.find ("完成") != std::string::npos);
	CHECK (summary.find ("speech") != std::string::npos);
	CHECK (summary.find ("警告") != std::string::npos);

	server.stop ();
}

//------------------------------------------------------------------------
void testRunJobCancel (const std::filesystem::path& inputFile)
{
	std::atomic<bool> cancelSeen {false};

	FakeServer server;
	CHECK (server.start ([&] (const JsonValue& request) {
		const std::string op = request.stringOr ("op");
		const std::string id = idOf (request);
		if (op == "hello")
			return std::vector<std::string> {okReply (id, "{\"session\":\"s\"}")};
		if (op == "models")
			return std::vector<std::string> {okReply (id, modelsResultJson ())};
		if (op == "submit")
			return std::vector<std::string> {
			    okReply (id, "{\"job_id\":\"job-2\",\"state\":\"queued\"}")};
		if (op == "cancel")
		{
			cancelSeen = true;
			return std::vector<std::string> {okReply (id, "{\"job\":{\"id\":\"job-2\","
			                                         "\"state\":\"queued\"},"
			                                         "\"already_finished\":false}")};
		}
		if (op == "wait")
		{
			if (!cancelSeen.load ())
			{
				return std::vector<std::string> {
				    okReply (id, "{\"job\":{\"id\":\"job-2\",\"state\":\"queued\",\"progress\":"
				                 "{\"done\":0,\"total\":0,\"percent\":0.0,\"eta\":null},"
				                 "\"outputs\":[],\"warnings\":[],\"error\":null,\"note\":\"\"},"
				                 "\"pending\":true}")};
			}
			return std::vector<std::string> {
			    okReply (id, "{\"job\":{\"id\":\"job-2\",\"state\":\"cancelled\",\"progress\":"
			                 "{\"done\":0,\"total\":0,\"percent\":0.0,\"eta\":null},"
			                 "\"outputs\":[],\"warnings\":[],\"error\":null,\"note\":\"已取消\"},"
			                 "\"pending\":false}")};
		}
		return std::vector<std::string> {errReply (id, "unknown_op", "不认得 " + op)};
	}));
	if (!server.port ())
		return;

	State state;
	JobRequest request;
	std::string error;
	CHECK (buildJobRequest (state, inputFile.u8string (), request, error));

	Client client (fastOptions ());
	client.connectTo ("127.0.0.1", server.port (), "tok");

	std::atomic<bool> cancelFlag {true}; // 一开始就要取消
	std::vector<std::string> notes;
	JobCallbacks callbacks;
	callbacks.onNote = [&] (const std::string& n) { notes.push_back (n); };

	const JobResult result = runJob (client, request, cancelFlag, callbacks, 0.05);
	CHECK (result.outcome == JobOutcome::Cancelled);
	CHECK (result.state == "cancelled");
	CHECK (result.note == "已取消");
	CHECK (cancelSeen.load ());
	CHECK (server.sawOp ("cancel"));
	CHECK (!notes.empty ());

	server.stop ();
}

//------------------------------------------------------------------------
void testRunJobFailures (const std::filesystem::path& inputFile)
{
	State state;
	JobRequest request;
	std::string error;
	CHECK (buildJobRequest (state, inputFile.u8string (), request, error));

	// 提交就被拒（排队已满）：本地错误，带服务端的 code／hint
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& req) {
			const std::string op = req.stringOr ("op");
			if (op == "hello")
				return std::vector<std::string> {okReply (idOf (req), "{\"session\":\"s\"}")};
			if (op == "models")
				return std::vector<std::string> {okReply (idOf (req), modelsResultJson ())};
			return std::vector<std::string> {
			    errReply (idOf (req), "queue_full", "排队已满（8 个），稍后再提交", "稍后再提交")};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			std::atomic<bool> cancelFlag {false};
			const JobResult result = runJob (client, request, cancelFlag, {}, 0.05);
			CHECK (result.outcome == JobOutcome::LocalError);
			CHECK (result.errorCode == "queue_full");
			CHECK (result.errorHint == "稍后再提交");
			CHECK (result.jobId.empty ());
		}
		server.stop ();
	}

	// 静态表与服务不一致：不提交，直接报错
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& req) {
			const std::string op = req.stringOr ("op");
			if (op == "hello")
				return std::vector<std::string> {okReply (idOf (req), "{\"session\":\"s\"}")};
			if (op == "models")
				return std::vector<std::string> {
				    okReply (idOf (req), "{\"models\":[{\"id\":\"bandit_multi\","
				                        "\"engine\":\"bandit\","
				                        "\"keys\":[\"speech\",\"music\",\"sfx\"]}]}")};
			return std::vector<std::string> {errReply (idOf (req), "unknown_op", "不该走到这里")};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			std::atomic<bool> cancelFlag {false};
			const JobResult result = runJob (client, request, cancelFlag, {}, 0.05);
			CHECK (result.outcome == JobOutcome::LocalError);
			CHECK (result.errorCode == "model_table_mismatch");
			CHECK (!server.sawOp ("submit")); // 不一致就不提交
		}
		server.stop ();
	}

	// 任务失败：终态 failed，error 里有 code／message／hint
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& req) {
			const std::string op = req.stringOr ("op");
			const std::string id = idOf (req);
			if (op == "hello")
				return std::vector<std::string> {okReply (id, "{\"session\":\"s\"}")};
			if (op == "models")
				return std::vector<std::string> {okReply (id, modelsResultJson ())};
			if (op == "submit")
				return std::vector<std::string> {
				    okReply (id, "{\"job_id\":\"job-3\",\"state\":\"queued\"}")};
			if (op == "wait")
				return std::vector<std::string> {
				    okReply (id, "{\"job\":{\"id\":\"job-3\",\"state\":\"failed\","
				                 "\"progress\":{\"done\":0,\"total\":0,\"percent\":0.0,"
				                 "\"eta\":null},\"outputs\":[],\"warnings\":[],"
				                 "\"error\":{\"code\":\"worker_died\",\"message\":\"推理子进程退出码 1\","
				                 "\"hint\":\"看服务日志\"},\"note\":\"\"},\"pending\":false}")};
			return std::vector<std::string> {errReply (id, "unknown_op", "不认得")};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			std::atomic<bool> cancelFlag {false};
			const JobResult result = runJob (client, request, cancelFlag, {}, 0.05);
			CHECK (result.outcome == JobOutcome::Failed);
			CHECK (result.errorCode == "worker_died");
			CHECK (result.errorMessage == "推理子进程退出码 1");
			CHECK (result.errorHint == "看服务日志");
			CHECK (describeResult (result).find ("失败") != std::string::npos);
		}
		server.stop ();
	}

	// 一直 pending：超过总上限就报错，不会无限挂着
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& req) {
			const std::string op = req.stringOr ("op");
			const std::string id = idOf (req);
			if (op == "hello")
				return std::vector<std::string> {okReply (id, "{\"session\":\"s\"}")};
			if (op == "models")
				return std::vector<std::string> {okReply (id, modelsResultJson ())};
			if (op == "submit")
				return std::vector<std::string> {
				    okReply (id, "{\"job_id\":\"job-4\",\"state\":\"queued\"}")};
			if (op == "wait")
				return std::vector<std::string> {
				    okReply (id, "{\"job\":{\"id\":\"job-4\",\"state\":\"running\","
				                 "\"progress\":{\"done\":0,\"total\":0,\"percent\":0.0,"
				                 "\"eta\":null},\"outputs\":[],\"warnings\":[],\"error\":null,"
				                 "\"note\":\"\"},\"pending\":true}")};
			return std::vector<std::string> {errReply (id, "unknown_op", "不认得")};
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			std::atomic<bool> cancelFlag {false};
			const JobResult result = runJob (client, request, cancelFlag, {}, 0.05, 0.2);
			CHECK (result.outcome == JobOutcome::LocalError);
			CHECK (result.errorCode == "timeout");
		}
		server.stop ();
	}

	// 服务中途被杀：connection_lost，不静默重试
	{
		FakeServer server;
		CHECK (server.start ([] (const JsonValue& req) {
			const std::string op = req.stringOr ("op");
			const std::string id = idOf (req);
			if (op == "hello")
				return std::vector<std::string> {okReply (id, "{\"session\":\"s\"}")};
			if (op == "models")
				return std::vector<std::string> {okReply (id, modelsResultJson ())};
			if (op == "submit")
				return std::vector<std::string> {
				    okReply (id, "{\"job_id\":\"job-5\",\"state\":\"queued\"}")};
			return std::vector<std::string> {}; // 断开
		}));
		if (server.port ())
		{
			Client client (fastOptions ());
			client.connectTo ("127.0.0.1", server.port (), "tok");
			std::atomic<bool> cancelFlag {false};
			const JobResult result = runJob (client, request, cancelFlag, {}, 0.05);
			CHECK (result.outcome == JobOutcome::LocalError);
			CHECK (result.errorCode == "connection_lost");
			CHECK (!result.errorHint.empty ());
		}
		server.stop ();
	}
}

#endif // _WIN32

} // namespace

//------------------------------------------------------------------------
int main ()
{
#if defined(_WIN32)
	// 无缓冲：测试卡住时也能从日志看出停在哪一步。
	std::setvbuf (stdout, nullptr, _IONBF, 0);

	const std::filesystem::path dir = makeTempDir ();
	const std::filesystem::path inputFile = dir / "input.wav";
	writeFile (inputFile, "RIFF....WAVEfmt ");

#define TRACE(name) std::printf ("-> " name "\n")

	TRACE ("testServeInfo");
	testServeInfo (dir);
	TRACE ("testHandshake");
	testHandshake ();
	TRACE ("testRequestEventsAndIds");
	testRequestEventsAndIds ();
	TRACE ("testConnectionLevelErrors");
	testConnectionLevelErrors ();
	TRACE ("testBuildJobRequest");
	testBuildJobRequest (inputFile);
	TRACE ("testVerifyModelTable");
	testVerifyModelTable ();
	TRACE ("testRunJobHappyPath");
	testRunJobHappyPath (inputFile);
	TRACE ("testRunJobCancel");
	testRunJobCancel (inputFile);
	TRACE ("testRunJobFailures");
	testRunJobFailures (inputFile);
#undef TRACE

	std::error_code ec;
	std::filesystem::remove_all (dir, ec);
#else
	std::printf ("stemdeck_service_test: 非 Windows 平台跳过（需要回环 socket）\n");
#endif

	std::printf ("stemdeck_service_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
