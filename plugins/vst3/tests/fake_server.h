//-----------------------------------------------------------------------------
// StemDeck VST3 壳——单测用的进程内假服务（回环 TCP + JSON 行）。
//
// 只在测试里用：不起 Python、不碰用户的服务、不读用户的 serve.json。
// 行为由 handler 决定：收到一行请求 → 返回要发的若干行（不含换行）；
// 返回空数组表示「直接断开连接」。
//-----------------------------------------------------------------------------
#pragma once

#include "stemdeckjson.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace StemDeckTest {

class FakeServer
{
public:
	using Handler = std::function<std::vector<std::string> (const StemDeck::JsonValue& request)>;

	FakeServer () = default;
	~FakeServer ()
	{
		stop ();
	}

	FakeServer (const FakeServer&) = delete;
	FakeServer& operator= (const FakeServer&) = delete;

	int port () const { return port_; }

	// 监听 127.0.0.1 的随机端口并起后台线程。失败返回 false。
	bool start (Handler handler)
	{
		handler_ = std::move (handler);
		if (!listen ())
			return false;
		stopping_ = false;
		thread_ = std::thread ([this] { run (); });
		return true;
	}

	void stop ()
	{
		stopping_ = true;
		if (thread_.joinable ())
			thread_.join ();
		closeListen ();
	}

	std::vector<StemDeck::JsonValue> received () const
	{
		std::lock_guard<std::mutex> lock (mutex_);
		return received_;
	}

	bool sawOp (const std::string& op) const
	{
		std::lock_guard<std::mutex> lock (mutex_);
		for (const auto& request : received_)
		{
			if (request.stringOr ("op") == op)
				return true;
		}
		return false;
	}

	// 收到的请求里，指定 op 的第一次出现。
	bool firstOp (const std::string& op, StemDeck::JsonValue& out) const
	{
		std::lock_guard<std::mutex> lock (mutex_);
		for (const auto& request : received_)
		{
			if (request.stringOr ("op") == op)
			{
				out = request;
				return true;
			}
		}
		return false;
	}

private:
	bool listen ();
	void closeListen ();
	void run ();

	Handler handler_;
	std::thread thread_;
	std::atomic<bool> stopping_ {false};
	int port_ {0};
	std::intptr_t listen_ {0};
	mutable std::mutex mutex_;
	std::vector<StemDeck::JsonValue> received_;
};

} // namespace StemDeckTest
