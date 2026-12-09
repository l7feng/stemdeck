//-----------------------------------------------------------------------------
// StemDeck VST3 壳——进程内假服务实现（Windows；其它平台只留一个空 main）。
//-----------------------------------------------------------------------------
#include "fake_server.h"

#if !defined(_WIN32)

namespace StemDeckTest {
bool FakeServer::listen ()
{
	return false;
}
void FakeServer::closeListen ()
{
}
void FakeServer::run ()
{
}
} // namespace StemDeckTest

#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstring>

namespace StemDeckTest {

namespace {

void ensureWinsock ()
{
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
}

bool sendAll (SOCKET sock, const std::string& data)
{
	size_t sent = 0;
	while (sent < data.size ())
	{
		const int chunk =
		    static_cast<int> (data.size () - sent > 65536 ? 65536 : data.size () - sent);
		const int written = ::send (sock, data.data () + sent, chunk, 0);
		if (written <= 0)
			return false;
		sent += static_cast<size_t> (written);
	}
	return true;
}

} // namespace

bool FakeServer::listen ()
{
	ensureWinsock ();
	const SOCKET sock = ::socket (AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (sock == INVALID_SOCKET)
		return false;

	sockaddr_in addr {};
	addr.sin_family = AF_INET;
	addr.sin_port = 0; // 让系统挑空闲端口
	addr.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
	if (::bind (sock, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)) != 0 ||
	    ::listen (sock, 4) != 0)
	{
		::closesocket (sock);
		return false;
	}

	sockaddr_in bound {};
	int len = sizeof (bound);
	if (::getsockname (sock, reinterpret_cast<sockaddr*> (&bound), &len) != 0)
	{
		::closesocket (sock);
		return false;
	}
	port_ = ntohs (bound.sin_port);
	listen_ = static_cast<std::intptr_t> (sock);
	return true;
}

void FakeServer::closeListen ()
{
	if (listen_ != 0)
	{
		::closesocket (static_cast<SOCKET> (listen_));
		listen_ = 0;
	}
}

void FakeServer::run ()
{
	const SOCKET listenSock = static_cast<SOCKET> (listen_);
	SOCKET client = INVALID_SOCKET;

	// 等一条连接；用 select 轮询，stop () 时能及时退出。
	while (!stopping_.load () && client == INVALID_SOCKET)
	{
		fd_set readable;
		FD_ZERO (&readable);
		FD_SET (listenSock, &readable);
		timeval tv {};
		tv.tv_sec = 0;
		tv.tv_usec = 100000;
		if (::select (0, &readable, nullptr, nullptr, &tv) <= 0)
			continue;
		client = ::accept (listenSock, nullptr, nullptr);
	}
	closeListen ();
	if (client == INVALID_SOCKET)
		return;

	std::string buffer;
	char chunk[8192];
	bool alive = true;
	while (alive && !stopping_.load ())
	{
		size_t newline = buffer.find ('\n');
		// 注意：内层等换行时也必须看 stopping_，否则 stop () 的 join 会永远等下去
		// （客户端还连着、又不发数据时，recv 循环不会自己退出）。
		while (newline == std::string::npos && alive && !stopping_.load ())
		{
			fd_set readable;
			FD_ZERO (&readable);
			FD_SET (client, &readable);
			timeval tv {};
			tv.tv_sec = 0;
			tv.tv_usec = 100000;
			if (::select (0, &readable, nullptr, nullptr, &tv) <= 0)
				continue;
			const int got = ::recv (client, chunk, sizeof (chunk), 0);
			if (got <= 0)
			{
				alive = false;
				break;
			}
			buffer.append (chunk, static_cast<size_t> (got));
			newline = buffer.find ('\n');
		}
		if (!alive || stopping_.load () || newline == std::string::npos)
			break;

		const std::string line = buffer.substr (0, newline);
		buffer.erase (0, newline + 1);

		StemDeck::JsonValue request;
		std::string error;
		if (!StemDeck::parseJson (line, request, error))
			request = StemDeck::JsonValue::makeObject (); // 记一条空请求，测试里能看到
		{
			std::lock_guard<std::mutex> lock (mutex_);
			received_.push_back (request);
		}

		const std::vector<std::string> replies = handler_ (request);
		if (replies.empty ())
			break; // 空数组＝直接断开
		for (const std::string& reply : replies)
		{
			std::string wire;
			if (reply.rfind ("@raw:", 0) == 0)
			{
				wire = reply.substr (5); // 原样发，不补换行（测「单行超上限」用）
			}
			else
			{
				wire = reply;
				wire.push_back ('\n');
			}
			if (!sendAll (client, wire))
			{
				alive = false;
				break;
			}
		}
	}

	::closesocket (client);
}

} // namespace StemDeckTest

#endif // _WIN32
