//-----------------------------------------------------------------------------
// StemDeck VST3 壳——分轨台服务客户端实现（Winsock2）。
//-----------------------------------------------------------------------------
#include "stemdeckclient.h"

#include "stemdeckserveinfo.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace StemDeck {

namespace {

#if defined(_WIN32)
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
int lastSocketError ()
{
	return WSAGetLastError ();
}
constexpr int kWouldBlock = WSAEWOULDBLOCK;
constexpr int kInProgress = WSAEWOULDBLOCK;
void closeSocket (SocketHandle s)
{
	closesocket (s);
}
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
int lastSocketError ()
{
	return errno;
}
constexpr int kWouldBlock = EWOULDBLOCK;
constexpr int kInProgress = EINPROGRESS;
void closeSocket (SocketHandle s)
{
	::close (s);
}
#endif

// select 的第一个参数：Windows 忽略，POSIX 要「最大 fd + 1」。
int selectNfds (SocketHandle s)
{
#if defined(_WIN32)
	(void)s;
	return 0;
#else
	return static_cast<int> (s) + 1;
#endif
}

// WSAStartup 只做一次，而且故意不清理：进程退出时别的线程可能还在用 socket，
// WSACleanup 会把它们全废掉。
void ensureWinsock ()
{
#if defined(_WIN32)
	struct Initializer
	{
		Initializer ()
		{
			WSADATA data {};
			WSAStartup (MAKEWORD (2, 2), &data);
		}
	};
	static Initializer* initializer = new Initializer;
	(void)initializer;
#endif
}

double nowSeconds ()
{
	using clock = std::chrono::steady_clock;
	return std::chrono::duration<double> (clock::now ().time_since_epoch ()).count ();
}

std::string randomHex (int bytes)
{
	static std::mt19937_64 engine (std::random_device {} ());
	std::string out;
	out.reserve (static_cast<size_t> (bytes) * 2);
	for (int i = 0; i < bytes; ++i)
	{
		char buf[4] = {};
		std::snprintf (buf, sizeof (buf), "%02x", static_cast<unsigned> (engine () & 0xFFu));
		out += buf;
	}
	return out;
}

std::string errorText (int code)
{
#if defined(_WIN32)
	char* text = nullptr;
	const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
	                    FORMAT_MESSAGE_IGNORE_INSERTS;
	const DWORD got = FormatMessageA (flags, nullptr, static_cast<DWORD> (code),
	                                  MAKELANGID (LANG_NEUTRAL, SUBLANG_DEFAULT),
	                                  reinterpret_cast<char*> (&text), 0, nullptr);
	std::string out = got && text ? std::string (text, got) : std::string ();
	if (text)
		LocalFree (text);
	while (!out.empty () && (out.back () == '\r' || out.back () == '\n' || out.back () == ' '))
		out.pop_back ();
	if (out.empty ())
		out = "WSA 错误 " + std::to_string (code);
	return out;
#else
	return std::strerror (code);
#endif
}

} // namespace

//------------------------------------------------------------------------
ClientError::ClientError (ClientStatus status, std::string code, std::string message,
                          std::string hint)
: status_ (status)
, code_ (std::move (code))
, message_ (std::move (message))
, hint_ (std::move (hint))
{
	text_ = message_ + "［" + code_ + "］";
	if (!hint_.empty ())
		text_ += "\n" + hint_;
}

//------------------------------------------------------------------------
Client::Client (ClientOptions options) : options_ (std::move (options))
{
}

//------------------------------------------------------------------------
Client::~Client ()
{
	close ();
}

//------------------------------------------------------------------------
void Client::setEventCallback (EventCallback callback)
{
	onEvent_ = std::move (callback);
}

//------------------------------------------------------------------------
std::string Client::diagnostics () const
{
	return "诊断：先看 " + serveFilePath () +
	       " 是否存在；再运行 `python -m stemdeck.cli status`；"
	       "服务未启动时用 `python -m stemdeck.cli serve` 起服务。";
}

//------------------------------------------------------------------------
void Client::close ()
{
	if (sock_ != 0)
	{
		closeSocket (static_cast<SocketHandle> (sock_));
		sock_ = 0;
	}
	buffer_.clear ();
	session_.clear ();
	pendingToken_.clear ();
}

//------------------------------------------------------------------------
void Client::throwAndClose (ClientStatus status, const std::string& code,
                            const std::string& message, const std::string& hint)
{
	close ();
	throw ClientError (status, code, message, hint);
}

//------------------------------------------------------------------------
void Client::connect ()
{
	ServeInfo info;
	std::string note;
	const ServeInfoStatus status = readServeInfo (info, note);
	if (status != ServeInfoStatus::Ok)
	{
		throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable", note, diagnostics ());
	}
	connectTo (info.host, info.port, info.token);
}

//------------------------------------------------------------------------
void Client::connectTo (const std::string& host, int port, const std::string& token)
{
	close ();
	ensureWinsock ();

	const SocketHandle sock = ::socket (AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (sock == kInvalidSocket)
	{
		throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable",
		                   "创建 socket 失败：" + errorText (lastSocketError ()), diagnostics ());
	}

	sockaddr_in addr {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons (static_cast<unsigned short> (port));
	if (::inet_pton (AF_INET, host.c_str (), &addr.sin_addr) != 1)
	{
		closeSocket (sock);
		throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable",
		                   "serve.json 里的 host 不是合法 IPv4 地址：" + host, diagnostics ());
	}

	// 非阻塞连接：连不上要在 connectTimeout 内给出明确错误，不能让插件卡住。
#if defined(_WIN32)
	u_long nonBlocking = 1;
	::ioctlsocket (sock, FIONBIO, &nonBlocking);
#else
	int flags = ::fcntl (sock, F_GETFL, 0);
	::fcntl (sock, F_SETFL, flags | O_NONBLOCK);
#endif

	if (::connect (sock, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)) != 0)
	{
		const int err = lastSocketError ();
		if (err != kInProgress)
		{
			closeSocket (sock);
			throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable",
			                   "连不上分轨台服务 " + host + ":" + std::to_string (port) + "（" +
			                       errorText (err) + "）",
			                   diagnostics ());
		}
		fd_set writable;
		FD_ZERO (&writable);
		FD_SET (sock, &writable);
		const double limit = options_.connectTimeout > 0.0 ? options_.connectTimeout : 5.0;
		timeval tv {};
		tv.tv_sec = static_cast<long> (limit);
		tv.tv_usec = static_cast<long> ((limit - static_cast<double> (tv.tv_sec)) * 1e6);
		const int ready = ::select (selectNfds (sock), nullptr, &writable, nullptr, &tv);
		if (ready <= 0)
		{
			closeSocket (sock);
			throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable",
			                   "连接分轨台服务 " + host + ":" + std::to_string (port) + " 超时（" +
			                       std::to_string (static_cast<int> (limit)) + " s）",
			                   diagnostics ());
		}
		int soError = 0;
#if defined(_WIN32)
		int len = sizeof (soError);
#else
		socklen_t len = sizeof (soError);
#endif
		if (::getsockopt (sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*> (&soError), &len) != 0 ||
		    soError != 0)
		{
			closeSocket (sock);
			throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable",
			                   "连不上分轨台服务 " + host + ":" + std::to_string (port) + "（" +
			                       errorText (soError) + "）",
			                   diagnostics ());
		}
	}

	// 行协议一来一回，Nagle 会把应答攒着；关掉。
	int nodelay = 1;
	::setsockopt (sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*> (&nodelay),
	              sizeof (nodelay));

	sock_ = static_cast<std::intptr_t> (sock);
	buffer_.clear ();

	// 握手：第一条必须是 hello，带令牌；通过后才有会话号。
	JsonValue params = JsonValue::makeObject ();
	params.set ("client", JsonValue::makeString (options_.clientName));
	pendingToken_ = token;
	JsonValue result;
	try
	{
		result = request ("hello", params, options_.connectTimeout);
	}
	catch (...)
	{
		close ();
		throw;
	}
	pendingToken_.clear ();

	session_ = result.stringOr ("session");
	serverInfo_ = result;
	if (session_.empty ())
	{
		throwAndClose (ClientStatus::Protocol, "bad_handshake", "握手应答里没有 session，无法继续",
		               diagnostics ());
	}
}

//------------------------------------------------------------------------
std::string Client::nextId ()
{
	++seq_;
	return "c" + std::to_string (seq_) + "-" + randomHex (6);
}

//------------------------------------------------------------------------
void Client::sendAll (const std::string& data)
{
	if (sock_ == 0)
		throw ClientError (ClientStatus::ServeUnavailable, "serve_unavailable", "尚未连接服务",
		                   diagnostics ());

	const SocketHandle sock = static_cast<SocketHandle> (sock_);
	const double deadline = nowSeconds () + (options_.timeout > 0.0 ? options_.timeout : 30.0);
	size_t sent = 0;
	while (sent < data.size ())
	{
		const int chunk = static_cast<int> (data.size () - sent > 65536 ? 65536
		                                                                  : data.size () - sent);
		const int written = ::send (sock, data.data () + sent, chunk, 0);
		if (written > 0)
		{
			sent += static_cast<size_t> (written);
			continue;
		}
		const int err = lastSocketError ();
		if (err == kWouldBlock)
		{
			const double left = deadline - nowSeconds ();
			if (left <= 0.0)
				throwAndClose (ClientStatus::Timeout, "timeout", "发送请求超时（服务不收数据）",
				                diagnostics ());
			fd_set writable;
			FD_ZERO (&writable);
			FD_SET (sock, &writable);
			timeval tv {};
			tv.tv_sec = static_cast<long> (left);
			tv.tv_usec = static_cast<long> ((left - static_cast<double> (tv.tv_sec)) * 1e6);
			if (::select (selectNfds (sock), nullptr, &writable, nullptr, &tv) <= 0)
				throwAndClose (ClientStatus::Timeout, "timeout", "发送请求超时（服务不收数据）",
				                diagnostics ());
			continue;
		}
		throwAndClose (ClientStatus::ConnectionLost, "connection_lost",
		               "发送失败，服务连接已断：" + errorText (err),
		               "服务可能被杀或崩溃；不做静默重试。确认服务状态后重新提交任务。\n" +
		                   diagnostics ());
	}
}

//------------------------------------------------------------------------
Client::ReadResult Client::readLine (double deadline, std::string& out)
{
	const SocketHandle sock = static_cast<SocketHandle> (sock_);
	for (;;)
	{
		const size_t newline = buffer_.find ('\n');
		if (newline != std::string::npos)
		{
			out = buffer_.substr (0, newline);
			buffer_.erase (0, newline + 1);
			return ReadResult::Line;
		}
		// 与 Python 客户端同口径：缓冲超过两倍单行上限还没有换行，就判协议错误。
		if (buffer_.size () > options_.maxLine * 2)
		{
			throwAndClose (ClientStatus::Protocol, "bad_request",
			               "服务发来的单行超过上限（" + std::to_string (options_.maxLine) + " 字节）",
			               "服务可能版本不匹配或被别的东西占用；不做静默重试。\n" + diagnostics ());
		}

		const double now = nowSeconds ();
		if (now > deadline)
			return ReadResult::NoData;
		double wait = deadline - now;
		if (wait > 1.0)
			wait = 1.0;
		if (wait < 0.05)
			wait = 0.05;

		fd_set readable;
		FD_ZERO (&readable);
		FD_SET (sock, &readable);
		timeval tv {};
		tv.tv_sec = static_cast<long> (wait);
		tv.tv_usec = static_cast<long> ((wait - static_cast<double> (tv.tv_sec)) * 1e6);
		if (::select (selectNfds (sock), &readable, nullptr, nullptr, &tv) <= 0)
			return ReadResult::NoData;

		char chunk[65536];
		const int got = ::recv (sock, chunk, sizeof (chunk), 0);
		if (got > 0)
		{
			buffer_.append (chunk, static_cast<size_t> (got));
			continue;
		}
		if (got == 0)
		{
			throwAndClose (ClientStatus::ConnectionLost, "connection_lost",
			               "服务已断开连接（进程可能被杀掉或崩溃）",
			               "服务可能被杀或崩溃；不做静默重试。确认服务状态后重新提交任务。\n" +
			                   diagnostics ());
		}
		const int err = lastSocketError ();
		if (err == kWouldBlock)
			continue;
		throwAndClose (ClientStatus::ConnectionLost, "connection_lost",
		               "读服务应答失败：" + errorText (err),
		               "服务可能被杀或崩溃；不做静默重试。确认服务状态后重新提交任务。\n" +
		                   diagnostics ());
	}
}

//------------------------------------------------------------------------
void Client::emitEvent (const JsonValue& message)
{
	const std::string event = message.stringOr ("event");
	const std::string jobId = message.stringOr ("job_id");
	const JsonValue* data = message.find ("data");
	static const JsonValue empty;
	const JsonValue& payload = data ? *data : empty;

	if (event == "warning")
	{
		// 技术防线：warning 必须留痕（例如「请求 cuda 实际跑 cpu」），不能悄悄吞掉。
		const std::string text = payload.stringOr ("message");
		if (!text.empty ())
			warnings_.push_back (text);
	}

	if (!onEvent_)
		return;
	try
	{
		onEvent_ (event, jobId, payload);
	}
	catch (const std::exception& exc)
	{
		lastCallbackError_ = exc.what ();
	}
	catch (...)
	{
		lastCallbackError_ = "未知异常";
	}
}

//------------------------------------------------------------------------
JsonValue Client::request (const std::string& op, const JsonValue& params, double timeoutSeconds)
{
	if (sock_ == 0)
		connect ();

	const std::string reqId = nextId ();
	JsonValue message = JsonValue::makeObject ();
	message.set ("v", JsonValue::makeInt (1));
	message.set ("id", JsonValue::makeString (reqId));
	message.set ("op", JsonValue::makeString (op));
	message.set ("params", params);
	if (!session_.empty ())
		message.set ("session", JsonValue::makeString (session_));
	if (!pendingToken_.empty ())
		message.set ("token", JsonValue::makeString (pendingToken_));

	std::string line = toJsonString (message);
	line.push_back ('\n');
	sendAll (line);

	const double limit = timeoutSeconds > 0.0 ? timeoutSeconds : options_.timeout;
	const double deadline = nowSeconds () + limit + options_.grace;
	double lastIo = nowSeconds ();
	double heartbeatSentAt = 0.0;

	for (;;)
	{
		std::string raw;
		const ReadResult result = readLine (deadline, raw);
		if (result == ReadResult::NoData)
		{
			const double now = nowSeconds ();
			if (now > deadline)
			{
				// 超时即关连接：服务端可能还在往里写，留着会把迟到的旧应答当成新应答。
				throwAndClose (ClientStatus::Timeout, "timeout",
				               "等待服务应答超时（" + std::to_string (static_cast<int> (limit)) +
				                   " s + " + std::to_string (static_cast<int> (options_.grace)) +
				                   " s 宽限）：" + op,
				               diagnostics ());
			}
			const double idle = now - lastIo;
			if (options_.heartbeat > 0.0 && idle >= options_.heartbeat && op != "hello" &&
			    !session_.empty ())
			{
				if (heartbeatSentAt == 0.0)
				{
					JsonValue ping = JsonValue::makeObject ();
					ping.set ("v", JsonValue::makeInt (1));
					ping.set ("id", JsonValue::makeString (nextId ()));
					ping.set ("op", JsonValue::makeString ("ping"));
					ping.set ("params", JsonValue::makeObject ());
					ping.set ("session", JsonValue::makeString (session_));
					std::string pingLine = toJsonString (ping);
					pingLine.push_back ('\n');
					sendAll (pingLine);
					++heartbeatsSent_;
					heartbeatSentAt = now;
				}
				else if (now - heartbeatSentAt > options_.heartbeat * 2 + options_.grace)
				{
					throwAndClose (ClientStatus::ConnectionLost, "connection_lost",
					               "服务无响应（心跳超时 " +
					                   std::to_string (static_cast<int> (now - heartbeatSentAt)) +
					                   " s）",
					               "服务可能被杀或崩溃；不做静默重试。确认服务状态后重新提交任务。\n" +
					                   diagnostics ());
				}
			}
			continue;
		}

		lastIo = nowSeconds ();
		heartbeatSentAt = 0.0;

		JsonValue reply;
		std::string error;
		if (!parseJson (raw, reply, error) || !reply.isObject ())
		{
			++skippedLines_; // 与 Python 客户端一致：解不开的行跳过，但计数
			continue;
		}

		if (reply.find ("event"))
		{
			emitEvent (reply);
			continue;
		}

		if (const JsonValue* version = reply.find ("v"))
		{
			if (!version->isNumber () || version->asNumber () != 1.0)
			{
				throwAndClose (ClientStatus::Protocol, "unsupported_version",
				               "服务应答的协议版本不是 1：" + toJsonString (*version),
				               "升级到与服务端同版本的 stemdeck 客户端／服务");
			}
		}

		const JsonValue* idValue = reply.find ("id");
		const bool hasStringId = idValue && idValue->isString ();
		const std::string replyId = hasStringId ? idValue->asString () : std::string ();

		if (reply.boolOr ("ok", false))
		{
			if (!hasStringId || replyId != reqId)
				continue; // 迟到／无法归属的成功应答：不是这个请求的
			const JsonValue* payload = reply.find ("result");
			return payload ? *payload : JsonValue::makeObject ();
		}

		if (hasStringId && replyId != reqId)
			continue; // 别的请求的错误（比如心跳 ping），不归我们管

		// id 为 null／缺失：错误是服务端在「请求还没解析出来」时回的连接级错误
		// （单行超上限、JSON 解析失败、协议版本不匹配、握手超时）。不能当没看见——
		// 这个请求永远等不到应答。直接关连接并把错误抛出去。
		const JsonValue* err = reply.find ("error");
		const std::string code = err ? err->stringOr ("code", "error") : std::string ("error");
		const std::string text =
		    err ? err->stringOr ("message", "服务返回未知错误") : std::string ("服务返回未知错误");
		const std::string hint = err ? err->stringOr ("hint") : std::string ();
		throwAndClose (ClientStatus::ServerError, code, text, hint);
	}
}

//------------------------------------------------------------------------
bool Client::ping ()
{
	const JsonValue result = request ("ping", JsonValue::makeObject ());
	return result.boolOr ("pong", false);
}

//------------------------------------------------------------------------
JsonValue Client::models ()
{
	return request ("models", JsonValue::makeObject ());
}

//------------------------------------------------------------------------
JsonValue Client::submit (const JsonValue& params)
{
	return request ("submit", params);
}

//------------------------------------------------------------------------
JsonValue Client::status (const std::string& jobId)
{
	JsonValue params = JsonValue::makeObject ();
	if (!jobId.empty ())
		params.set ("job_id", JsonValue::makeString (jobId));
	return request ("status", params);
}

//------------------------------------------------------------------------
JsonValue Client::wait (const std::string& jobId, double timeoutSeconds)
{
	JsonValue params = JsonValue::makeObject ();
	params.set ("job_id", JsonValue::makeString (jobId));
	params.set ("timeout", JsonValue::makeNumber (timeoutSeconds));
	// 服务端按 timeout 登记等待到期，客户端再多一个 grace：服务端先回包，
	// 客户端不会把「刚好压在边界上的回包」误判成超时。
	return request ("wait", params, timeoutSeconds);
}

//------------------------------------------------------------------------
JsonValue Client::cancel (const std::string& jobId)
{
	JsonValue params = JsonValue::makeObject ();
	params.set ("job_id", JsonValue::makeString (jobId));
	return request ("cancel", params);
}

} // namespace StemDeck
