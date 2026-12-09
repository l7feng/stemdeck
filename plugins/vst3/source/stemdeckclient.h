//-----------------------------------------------------------------------------
// StemDeck VST3 壳——分轨台服务客户端（回环 TCP + JSON 行）。纯 C++，不引 SDK。
//
// 与 src/stemdeck/client.py 同一套纪律，一条都不放松：
//   * 连不上／连接被断／服务无响应，一律抛 ClientError，带可复制的诊断命令；
//     绝不自动重连、绝不静默重试——重试会把「已经提交的任务」再提交一次。
//   * 等待期间发心跳：服务假死能及时发现，不会无限挂着。
//   * 超时即关连接：留一条「服务端可能还在往里写」的半死连接，
//     后续请求会把迟到的旧应答当成新应答。
//   * 握手必须带 serve.json 里的令牌，之后每个请求带会话号。
//
// 只在任务线程里用（socket 不是线程安全的）；取消靠「同一线程轮询 + 原子标志」，
// 不做跨线程 shutdown。
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <vector>

#include "stemdeckjson.h"

namespace StemDeck {

enum class ClientStatus
{
	ServeUnavailable, // 没有 serve.json／进程没了／连不上
	ConnectionLost,   // 连接被断／服务无响应（心跳超时）
	Timeout,          // 等应答超时（已关连接）
	Protocol,         // 服务发来的东西不合协议（单行超长、版本不对、应答缺 session）
	ServerError,      // 服务明确回了错误（带服务端的 code／message／hint）
};

class ClientError : public std::exception
{
public:
	ClientError (ClientStatus status, std::string code, std::string message, std::string hint = {});

	const char* what () const noexcept override { return text_.c_str (); }

	ClientStatus status () const { return status_; }
	const std::string& code () const { return code_; }
	const std::string& message () const { return message_; }
	const std::string& hint () const { return hint_; }

private:
	ClientStatus status_;
	std::string code_;
	std::string message_;
	std::string hint_;
	std::string text_;
};

struct ClientOptions
{
	double timeout {30.0};        // 单个请求的设计超时
	double grace {5.0};           // 判定余量：实测服务端常压在边界上回包
	double heartbeat {10.0};      // 空闲多久发一次 ping；0＝不发
	double connectTimeout {5.0};  // 建连 + 握手的超时
	std::size_t maxLine {1u << 20}; // 单行上限，与 proto.MAX_LINE 一致
	std::string clientName {"vst3"};
};

class Client
{
public:
	// 事件回调：event 名、job_id（可能为空）、data。回调里抛异常不会破坏协议循环，
	// 异常文本记在 lastCallbackError () 里——不能悄悄吞掉。
	using EventCallback =
	    std::function<void (const std::string& event, const std::string& jobId, const JsonValue& data)>;

	explicit Client (ClientOptions options = {});
	~Client ();
	Client (const Client&) = delete;
	Client& operator= (const Client&) = delete;

	// 读 serve.json → 连接 → 握手。失败抛 ClientError。
	void connect ();
	// 显式地址（单测用；也可以给「服务不在默认位置」的情况）。
	void connectTo (const std::string& host, int port, const std::string& token);

	void close ();
	bool connected () const { return sock_ != 0; }
	const std::string& session () const { return session_; }
	const JsonValue& serverInfo () const { return serverInfo_; }

	void setEventCallback (EventCallback callback);
	const EventCallback& eventCallback () const { return onEvent_; }

	// 发一个请求并等它的应答；期间收到的事件转给回调。
	// timeoutSeconds <= 0 表示用 options.timeout。
	JsonValue request (const std::string& op, const JsonValue& params, double timeoutSeconds = 0.0);

	//--- 业务接口（对应 proto 里的 op）---
	bool ping ();
	JsonValue models ();
	JsonValue submit (const JsonValue& params);
	JsonValue status (const std::string& jobId);
	JsonValue wait (const std::string& jobId, double timeoutSeconds);
	JsonValue cancel (const std::string& jobId);

	// 收到的 warning 事件原文（技术防线：不能悄悄吞掉）。
	const std::vector<std::string>& warnings () const { return warnings_; }
	// 解不开／不是对象的行数：跳过但计数，方便排查。
	std::size_t skippedLines () const { return skippedLines_; }
	// 已发出的心跳 ping 数（诊断用；假服务单线程阻塞时也能证明心跳确实发过）。
	std::size_t heartbeatsSent () const { return heartbeatsSent_; }
	const std::string& lastCallbackError () const { return lastCallbackError_; }

private:
	enum class ReadResult
	{
		Line,
		NoData
	};

	std::string nextId ();
	void sendAll (const std::string& data);
	ReadResult readLine (double deadline, std::string& out);
	void emitEvent (const JsonValue& message);
	void throwAndClose (ClientStatus status, const std::string& code, const std::string& message,
	                    const std::string& hint);
	std::string diagnostics () const;

	ClientOptions options_;
	std::intptr_t sock_ {0}; // SOCKET，但不把 winsock2.h 带进头文件
	std::string session_;
	std::string pendingToken_;
	JsonValue serverInfo_;
	std::string buffer_;
	EventCallback onEvent_;
	std::vector<std::string> warnings_;
	std::size_t skippedLines_ {0};
	std::size_t heartbeatsSent_ {0};
	std::string lastCallbackError_;
	std::uint64_t seq_ {0};
};

} // namespace StemDeck
