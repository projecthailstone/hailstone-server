/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

// hs-control's HTTP server (docs/server/management.md, "HTTP and WebSocket library"): websocketpp's HTTP side
// (config::core, an iostream transport) on a libuv TCP listener in the one event loop. One request per connection,
// no keep-alive, no chunked bodies (411), bodies up to 8 MiB (413). The one WebSocket is GET /api/v1/ws (slice
// M7): the upgrade passes the Host and Origin checks, then a WebSocketHandler takes or refuses it; an upgraded
// connection is not closed by the request time limit.
//
// The transport is separate from the HTTP handling: Open() gives a Stream that takes bytes in and writes bytes out
// through callbacks. Listen() wires real sockets to it; the unit tests feed it raw requests.

#include "hs-control/http/router.h"
#include "hs-control/http/static_files.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace hs::control::http {

constexpr std::string_view kWebSocketPath = "/api/v1/ws";

// The other side of the WebSocket (hs-control/main.cpp wires it to the ws::Hub). Called on the event loop.
class WebSocketHandler {
public:
	struct Peer {
		std::function<void(const std::string&)>                    send;  // one text message
		std::function<void(uint16_t code, const std::string& why)> close; // a close frame, then the connection ends
	};
	virtual ~WebSocketHandler() = default;
	// At the upgrade of GET /api/v1/ws, after the Host and Origin checks. Returns the connection's id (not 0), or 0
	// to refuse it with `status` and `error_code` (the answer is a JSON error). `peer` must not be used before
	// Accept returns.
	virtual uint64_t Accept(const Request& request, Peer peer, int& status, std::string& error_code) = 0;
	virtual void     OnText(uint64_t id, const std::string& text) = 0;
	// Once per accepted connection, whichever side closed it.
	virtual void     OnClosed(uint64_t id) = 0;
};

class HttpServer {
public:
	struct Options {
		size_t max_body_bytes              = 8u * 1024u * 1024u;
		size_t max_connections             = 256;
		size_t max_connections_per_address = 32;    // so one client cannot take every slot
		int    header_timeout_ms           = 10000; // the request line and headers must arrive this soon after the open
		int    request_timeout_ms          = 60000; // a connection is closed this long after it opened
		int    sweep_interval_ms           = 1000;  // how often the timeouts are checked
		size_t max_ws_message_bytes        = 64u * 1024u;        // a client's WebSocket message
		size_t max_ws_pending_bytes        = 8u * 1024u * 1024u; // unsent bytes to a WebSocket client before it is dropped
		// An upgraded WebSocket is counted apart from HTTP connections (its own per-address cap: every GUI user
		// comes through an SSH tunnel, so all of them are 127.0.0.1), and kept alive by the sweep: a ping after
		// ws_ping_interval_ms with nothing heard from the peer, dropped after ws_idle_timeout_ms with nothing heard
		// (a browser answers pings by itself), and a close handshake not finished within ws_close_timeout_ms ends
		// the TCP connection anyway.
		size_t max_ws_per_address          = 32;
		int    ws_ping_interval_ms         = 30000;
		int    ws_idle_timeout_ms          = 75000;
		int    ws_close_timeout_ms         = 5000;
	};

	// One line per answered request (management.md, API > Conventions: every X-Request-Id is logged). The default
	// writes it to the hs_control log: refusals by Host or Origin as warnings, everything else as info.
	struct AccessRecord {
		std::string request_id;
		std::string remote_ip;
		std::string method;
		std::string path;       // as sent (control characters escaped, cut at 256 bytes)
		int         status = 0;
		std::string error_code; // the JSON error's code ("host_refused", ...); empty on success
	};
	using AccessLogFn = std::function<void(const AccessRecord&)>;
	void SetAccessLog(AccessLogFn fn);
	static void DefaultAccessLog(const AccessRecord& record);

	HttpServer(Router& router, const StaticFiles& statics, Options options);
	HttpServer(Router& router, const StaticFiles& statics) : HttpServer(router, statics, Options()) {}
	~HttpServer();

	HttpServer(const HttpServer&)            = delete;
	HttpServer& operator=(const HttpServer&) = delete;

	// --- Transport side ---
	using WriteFn = std::function<void(const char*, size_t)>;
	using CloseFn = std::function<void()>; // websocketpp is done with the connection: flush and close it

	class Stream {
	public:
		virtual ~Stream()                               = default;
		virtual void Feed(const char* data, size_t len) = 0; // bytes read from the peer
		virtual void PeerClosed()                       = 0; // the peer went away
		virtual bool HeadersReceived() const            = 0; // the request line and headers have arrived
		virtual bool Persistent() const { return false; }  // an upgraded WebSocket: no request time limit
		// An upgraded WebSocket's timers, from the sweep (see Options): may send a ping; false when the link is to be
		// dropped (the peer silent too long, or a close handshake unanswered).
		virtual bool KeepAlive(std::chrono::steady_clock::time_point now, const Options& options)
		{
			(void) now;
			(void) options;
			return true;
		}
	};
	std::shared_ptr<Stream> Open(const std::string& remote_ip, WriteFn write, CloseFn close);

	// Binds and listens on one address (IPv4 or IPv6 literal). False with `error` set when it cannot.
	// Also sets SIGPIPE to ignored for the process: libuv writes with write(2), and a write to a socket the peer has
	// reset would otherwise kill the process.
	bool Listen(const std::string& address, int port, std::string& error);
	void Close();
	int    BoundPort() const; // the port Listen bound (port 0 picks one); 0 when not listening
	size_t ConnectionCount() const;

	// The WebSocket's handler; without one every upgrade is refused (404). Not owned.
	void SetWebSocketHandler(WebSocketHandler* handler);

	// --- The request pipeline, after HTTP parsing ---
	// Host, Origin and Transfer-Encoding checks, then the API router (paths under /api/) or the GUI's files, and
	// the security headers and X-Request-Id on whatever answers. `reply` is called exactly once.
	void Process(Request& request, Reply reply);

	// The upgrade's checks (Host, Origin, the path, the handler's Accept). Returns the handler's id, or 0 with the
	// refusal in `refusal`. Used by the transport; public for the tests.
	uint64_t AcceptUpgrade(Request& request, WebSocketHandler::Peer peer, Response& refusal);
	WebSocketHandler* GetWebSocketHandler() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace hs::control::http
