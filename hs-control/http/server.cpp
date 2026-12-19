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
#include "hs-control/http/server.h"

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"

#include "fmt/format.h"
#include "uv.h"
#include "websocketpp/config/core.hpp"
#include "websocketpp/server.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstring>
#include <optional>

namespace hs::control::http {

namespace {

using WsServer     = websocketpp::server<websocketpp::config::core>;
using WsConnection = WsServer::connection_type;

std::string Lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
	return s;
}

bool IsApiPath(const std::string& path)
{
	return path == "/api" || path.rfind("/api/", 0) == 0;
}

// A client-supplied string made safe for one log line: control characters and bytes over 0x7e as \xNN, cut at `max`.
std::string LogSafe(const std::string& in, size_t max = 256)
{
	std::string out;
	for (unsigned char c : in) {
		if (out.size() >= max) {
			out += "...";
			break;
		}
		if (c < 0x20 || c > 0x7e || c == '\\') {
			out += fmt::format("\\x{:02x}", c);
		}
		else {
			out += static_cast<char>(c);
		}
	}
	return out;
}

Request RequestFrom(const websocketpp::http::parser::request& http, const std::string& remote_ip)
{
	Request req;
	req.method    = http.get_method();
	req.remote_ip = remote_ip;
	req.body      = http.get_body();
	for (const auto& [name, value] : http.get_headers()) {
		req.headers[Lower(name)] = value;
	}
	const std::string& target = http.get_uri();
	const auto         q      = target.find('?');
	req.path                  = target.substr(0, q);
	req.query                 = q == std::string::npos ? std::string() : target.substr(q + 1);
	return req;
}

// One connection's HTTP side: a websocketpp connection over the caller's byte callbacks.
class WsStream : public HttpServer::Stream, public std::enable_shared_from_this<WsStream> {
public:
	WsStream(HttpServer& server, WsServer& endpoint, std::string remote_ip, HttpServer::WriteFn write,
	         HttpServer::CloseFn close)
		: m_server(server), m_remote_ip(std::move(remote_ip)), m_write(std::move(write)), m_close(std::move(close))
	{
		m_con = endpoint.get_connection();
	}

	void Start()
	{
		std::weak_ptr<WsStream> weak = shared_from_this();
		m_con->set_write_handler([weak](websocketpp::connection_hdl, char const* data, size_t len) {
			if (auto self = weak.lock()) {
				if (self->m_write) {
					self->m_write(data, len);
				}
			}
			return websocketpp::lib::error_code();
		});
		m_con->set_shutdown_handler([weak](websocketpp::connection_hdl) {
			if (auto self = weak.lock()) {
				self->CloseTransport();
			}
			return websocketpp::lib::error_code();
		});
		m_con->set_http_handler([weak](websocketpp::connection_hdl) {
			if (auto self = weak.lock()) {
				self->HandleHttp();
			}
		});
		// The WebSocket (slice M7): GET /api/v1/ws with a ticket.
		m_con->set_validate_handler([weak](websocketpp::connection_hdl) {
			auto self = weak.lock();
			return self ? self->ValidateUpgrade() : false;
		});
		m_con->set_open_handler([weak](websocketpp::connection_hdl) {
			if (auto self = weak.lock()) {
				self->m_upgraded = true;
			}
		});
		m_con->set_message_handler([weak](websocketpp::connection_hdl, WsServer::message_ptr msg) {
			auto self = weak.lock();
			if (!self || !self->m_ws_id) {
				return;
			}
			auto* handler = self->m_server.GetWebSocketHandler();
			if (msg->get_opcode() != websocketpp::frame::opcode::text) {
				websocketpp::lib::error_code ec;
				self->m_con->close(websocketpp::close::status::unsupported_data, "text messages only", ec);
				return;
			}
			if (handler) {
				handler->OnText(self->m_ws_id, msg->get_payload());
			}
		});
		m_con->set_close_handler([weak](websocketpp::connection_hdl) {
			if (auto self = weak.lock()) {
				self->WsEnded();
			}
		});
		m_con->set_fail_handler([weak](websocketpp::connection_hdl) {
			if (auto self = weak.lock()) {
				self->WsEnded();
			}
		});
		m_con->start();
	}

	~WsStream() override { WsEnded(); }

	bool Persistent() const override { return m_upgraded; }

	bool KeepAlive(std::chrono::steady_clock::time_point now, const HttpServer::Options& o) override
	{
		if (!m_upgraded || !m_con) {
			return true;
		}
		const auto st = m_con->get_state();
		if (st == websocketpp::session::state::closing || st == websocketpp::session::state::closed) {
			// our close frame is out (the hub closed it, or a bad frame): the peer has this long to answer
			if (!m_closing_since) {
				m_closing_since = now;
			}
			return now - *m_closing_since < std::chrono::milliseconds(o.ws_close_timeout_ms);
		}
		const auto quiet = now - m_last_heard;
		if (quiet >= std::chrono::milliseconds(o.ws_idle_timeout_ms)) {
			return false; // gone without a FIN (a sleeping laptop, a half-dropped tunnel)
		}
		if (quiet >= std::chrono::milliseconds(o.ws_ping_interval_ms) &&
		    now - m_last_ping >= std::chrono::milliseconds(o.ws_ping_interval_ms)) {
			websocketpp::lib::error_code ec;
			m_con->ping("", ec); // the pong (or anything else) counts as heard
			m_last_ping = now;
		}
		return true;
	}

	void Feed(const char* data, size_t len) override
	{
		m_last_heard = std::chrono::steady_clock::now();
		if (!m_headers_done) {
			// The blank line that ends the headers, possibly split across reads.
			m_tail.append(data, len);
			if (m_tail.find("\r\n\r\n") != std::string::npos) {
				m_headers_done = true;
				m_tail.clear();
			}
			else if (m_tail.size() > 3) {
				m_tail.erase(0, m_tail.size() - 3);
			}
		}
		if (m_con && !m_closed) {
			m_con->read_all(data, len);
		}
	}

	bool HeadersReceived() const override { return m_headers_done; }

	void PeerClosed() override
	{
		m_write = nullptr;
		m_close = nullptr;
		if (m_con && !m_closed) {
			m_closed = true;
			m_con->eof();
		}
		WsEnded();
	}

private:
	bool ValidateUpgrade()
	{
		auto req = RequestFrom(m_con->get_request(), m_remote_ip);
		std::weak_ptr<WsConnection> weak_con = m_con;
		WebSocketHandler::Peer      peer;
		peer.send = [weak_con](const std::string& text) {
			if (auto con = weak_con.lock()) {
				con->send(text, websocketpp::frame::opcode::text); // an error (closing) only drops the message
			}
		};
		peer.close = [weak_con](uint16_t code, const std::string& why) {
			if (auto con = weak_con.lock()) {
				websocketpp::lib::error_code ec;
				con->close(code, why, ec);
			}
		};
		Response refusal;
		m_ws_id = m_server.AcceptUpgrade(req, std::move(peer), refusal);
		if (m_ws_id) {
			return true;
		}
		websocketpp::lib::error_code ec;
		m_con->set_status(static_cast<websocketpp::http::status_code::value>(refusal.status), ec);
		for (const auto& [name, value] : refusal.headers) {
			m_con->replace_header(name, value);
		}
		m_con->set_body(refusal.body);
		return false;
	}

	// The handler hears of an accepted connection's end once.
	void WsEnded()
	{
		if (!m_ws_id) {
			return;
		}
		const auto id = m_ws_id;
		m_ws_id       = 0;
		if (auto* handler = m_server.GetWebSocketHandler()) {
			handler->OnClosed(id);
		}
	}

	void CloseTransport()
	{
		m_closed = true;
		if (auto close = std::move(m_close)) {
			m_close = nullptr;
			close();
		}
	}

	void HandleHttp()
	{
		auto req = RequestFrom(m_con->get_request(), m_remote_ip);

		struct ReplyState {
			bool done     = false;
			bool deferred = false;
		};
		auto state = std::make_shared<ReplyState>();
		std::weak_ptr<WsConnection> weak_con = m_con;
		m_server.Process(req, [state, weak_con](Response r) {
			if (state->done) {
				return;
			}
			state->done = true;
			auto con    = weak_con.lock();
			if (!con) {
				return;
			}
			websocketpp::lib::error_code ec;
			con->set_status(static_cast<websocketpp::http::status_code::value>(r.status), ec);
			for (const auto& [name, value] : r.headers) {
				con->replace_header(name, value);
			}
			con->replace_header("Connection", "close");
			con->set_body(std::move(r.body));
			if (state->deferred) {
				con->send_http_response(ec);
			}
		});
		if (!state->done) {
			state->deferred = true;
			m_con->defer_http_response();
		}
	}

	HttpServer&                   m_server;
	std::string                   m_remote_ip;
	HttpServer::WriteFn           m_write;
	HttpServer::CloseFn           m_close;
	std::shared_ptr<WsConnection> m_con;
	bool                          m_closed       = false;
	bool                          m_headers_done = false;
	bool                          m_upgraded     = false;
	uint64_t                      m_ws_id        = 0; // the handler's id once the upgrade was accepted
	std::chrono::steady_clock::time_point m_last_heard = std::chrono::steady_clock::now(); // bytes from the peer
	std::chrono::steady_clock::time_point m_last_ping{};
	std::optional<std::chrono::steady_clock::time_point> m_closing_since;
	std::string                   m_tail; // the last bytes read, while looking for the end of the headers
};

struct WriteReq {
	uv_write_t  req{};
	std::string data;
	std::shared_ptr<size_t> pending; // the link's count of unsent bytes (outlives the link)
};

} // namespace

struct HttpServer::Impl {
	// A libuv TCP connection carrying one Stream.
	struct TcpLink {
		uv_tcp_t                              handle{};
		Impl*                                 server = nullptr;
		std::string                           remote_ip; // counted in per_address (ws_per_address) while non-empty
		bool                                  ws = false; // upgraded: counted in ws_per_address
		std::shared_ptr<HttpServer::Stream>   stream;
		std::chrono::steady_clock::time_point opened;
		bool                                  shutting = false; // uv_shutdown pending (flushing the answer)
		bool                                  closing  = false; // uv_close called
		std::shared_ptr<size_t>               pending = std::make_shared<size_t>(0); // bytes written, not yet sent
	};

	HttpServer&                                          self;
	Router&                                              router;
	const StaticFiles&                                   statics;
	Options                                              options;
	WsServer                                             endpoint;
	uv_tcp_t*                                            listener = nullptr;
	std::unordered_map<TcpLink*, std::unique_ptr<TcpLink>> links;
	std::unordered_map<std::string, size_t>              per_address;
	std::unordered_map<std::string, size_t>              ws_per_address;
	std::unique_ptr<EQ::Timer>                           sweep;
	AccessLogFn                                          access_log = &HttpServer::DefaultAccessLog;
	WebSocketHandler*                                    ws_handler = nullptr;

	Impl(HttpServer& s, Router& r, const StaticFiles& f, Options o)
		: self(s), router(r), statics(f), options(o)
	{
		endpoint.clear_access_channels(websocketpp::log::alevel::all);
		endpoint.clear_error_channels(websocketpp::log::elevel::all);
		endpoint.set_max_http_body_size(options.max_body_bytes);
		endpoint.set_max_message_size(options.max_ws_message_bytes);
		endpoint.set_user_agent("hs-control");
	}

	static void OnLinkClosed(uv_handle_t* h)
	{
		auto* l = static_cast<TcpLink*>(h->data);
		if (l->stream) {
			l->stream->PeerClosed();
		}
		if (l->server) {
			l->server->Uncount(l);
			l->server->links.erase(l); // deletes l
		}
		else {
			delete l;
		}
	}

	// `flush`: shut down first, so the queued answer is sent (a plain close cancels queued writes). Without it, or
	// on a link already flushing (the sweep's timeout), close now.
	void CloseLink(TcpLink* link, bool flush)
	{
		if (link->closing || (flush && link->shutting)) {
			return;
		}
		if (flush) {
			auto* req = new uv_shutdown_t;
			req->data = link;
			const int rc = uv_shutdown(req, reinterpret_cast<uv_stream_t*>(&link->handle), [](uv_shutdown_t* r, int) {
				auto* l = static_cast<TcpLink*>(r->data);
				delete r;
				if (!l->closing) {
					l->closing = true;
					uv_close(reinterpret_cast<uv_handle_t*>(&l->handle), OnLinkClosed);
				}
			});
			if (rc == 0) {
				link->shutting = true;
				return;
			}
			delete req;
		}
		link->closing = true;
		uv_close(reinterpret_cast<uv_handle_t*>(&link->handle), OnLinkClosed);
	}

	void Uncount(TcpLink* link)
	{
		if (link->remote_ip.empty()) {
			return;
		}
		auto& counts = link->ws ? ws_per_address : per_address;
		auto  it     = counts.find(link->remote_ip);
		if (it != counts.end() && --it->second == 0) {
			counts.erase(it);
		}
		link->remote_ip.clear();
	}

	// A link that just became a WebSocket moves from the HTTP count to the WebSocket count of its address.
	void CountAsWebSocket(TcpLink* link)
	{
		if (link->ws || link->closing) {
			return;
		}
		const auto ip = link->remote_ip;
		Uncount(link);
		link->ws = true;
		if (ip.empty()) {
			return;
		}
		link->remote_ip = ip;
		if (++ws_per_address[ip] > options.max_ws_per_address) {
			CloseLink(link, false);
		}
	}

	void Accept(uv_stream_t* server_handle)
	{
		auto  owned = std::make_unique<TcpLink>();
		auto* link  = owned.get();
		uv_tcp_init(EQ::EventLoop::Get().Handle(), &link->handle);
		link->handle.data = link;
		link->server      = this;
		link->opened      = std::chrono::steady_clock::now();
		if (uv_accept(server_handle, reinterpret_cast<uv_stream_t*>(&link->handle)) != 0) {
			link->server = nullptr;
			owned.release();
			CloseLink(link, false);
			return;
		}
		links.emplace(link, std::move(owned));
		if (links.size() > options.max_connections) {
			CloseLink(link, false);
			return;
		}

		std::string     remote_ip;
		sockaddr_storage addr{};
		int              len = sizeof(addr);
		if (uv_tcp_getpeername(&link->handle, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
			char name[64] = {};
			if (addr.ss_family == AF_INET6) {
				uv_ip6_name(reinterpret_cast<sockaddr_in6*>(&addr), name, sizeof(name));
			}
			else {
				uv_ip4_name(reinterpret_cast<sockaddr_in*>(&addr), name, sizeof(name));
			}
			remote_ip = name;
		}
		if (!remote_ip.empty()) {
			link->remote_ip = remote_ip;
			if (++per_address[remote_ip] > options.max_connections_per_address) {
				CloseLink(link, false);
				return;
			}
		}

		link->stream = self.Open(
			remote_ip,
			[this, link](const char* data, size_t n) {
				if (link->closing || link->shutting) {
					return;
				}
				// a WebSocket client that stops reading is dropped before its unsent events grow without bound
				if (link->stream && link->stream->Persistent() && *link->pending + n > options.max_ws_pending_bytes) {
					CloseLink(link, false);
					return;
				}
				auto* w = new WriteReq;
				w->data.assign(data, n);
				w->req.data = w;
				w->pending  = link->pending;
				*w->pending += n;
				uv_buf_t buf = uv_buf_init(w->data.data(), static_cast<unsigned int>(w->data.size()));
				if (uv_write(&w->req, reinterpret_cast<uv_stream_t*>(&link->handle), &buf, 1, [](uv_write_t* r, int) {
					auto* req = static_cast<WriteReq*>(r->data);
					*req->pending -= std::min(*req->pending, req->data.size());
					delete req;
				}) != 0) {
					*w->pending -= std::min(*w->pending, n);
					delete w;
					CloseLink(link, false);
				}
			},
			[this, link]() { CloseLink(link, true); }
		);

		uv_read_start(
			reinterpret_cast<uv_stream_t*>(&link->handle),
			[](uv_handle_t*, size_t, uv_buf_t* buf) {
				static thread_local char storage[65536];
				*buf = uv_buf_init(storage, sizeof(storage));
			},
			[](uv_stream_t* s, ssize_t nread, const uv_buf_t* buf) {
				auto* l = static_cast<TcpLink*>(s->data);
				if (nread > 0) {
					if (l->stream && !l->closing && !l->shutting) {
						// Keep the stream alive through the call: it may close the link.
						auto stream = l->stream;
						stream->Feed(buf->base, static_cast<size_t>(nread));
						if (l->server && !l->ws && stream->Persistent()) {
							l->server->CountAsWebSocket(l);
						}
					}
				}
				else if (nread < 0) {
					if (l->server && !l->shutting) {
						l->server->CloseLink(l, false);
					}
				}
			}
		);
	}

	void Sweep()
	{
		const auto now = std::chrono::steady_clock::now();
		std::vector<TcpLink*> old;
		for (auto& [ptr, link] : links) {
			if (link->closing) {
				continue;
			}
			if (link->stream && link->stream->Persistent()) {
				// a WebSocket lives as long as its session (the hub closes it) and its peer answers
				if (!link->stream->KeepAlive(now, options)) {
					old.push_back(ptr);
				}
				continue;
			}
			const auto age = now - link->opened;
			if (age > std::chrono::milliseconds(options.request_timeout_ms) ||
			    (age > std::chrono::milliseconds(options.header_timeout_ms) && link->stream &&
			     !link->stream->HeadersReceived())) {
				old.push_back(ptr);
			}
		}
		for (auto* l : old) {
			CloseLink(l, false);
		}
	}
};

HttpServer::HttpServer(Router& router, const StaticFiles& statics, Options options)
	: m_impl(std::make_unique<Impl>(*this, router, statics, options))
{
}

HttpServer::~HttpServer()
{
	Close();
}

std::shared_ptr<HttpServer::Stream> HttpServer::Open(const std::string& remote_ip, WriteFn write, CloseFn close)
{
	auto stream = std::make_shared<WsStream>(*this, m_impl->endpoint, remote_ip, std::move(write), std::move(close));
	stream->Start();
	return stream;
}

bool HttpServer::Listen(const std::string& address, int port, std::string& error)
{
	if (m_impl->listener) {
		error = "already listening";
		return false;
	}
	sockaddr_storage addr{};
	int rc = address.find(':') != std::string::npos
		? uv_ip6_addr(address.c_str(), port, reinterpret_cast<sockaddr_in6*>(&addr))
		: uv_ip4_addr(address.c_str(), port, reinterpret_cast<sockaddr_in*>(&addr));
	if (rc != 0) {
		error = fmt::format("'{}' is not an IP address: {}", address, uv_strerror(rc));
		return false;
	}

#ifndef _WIN32
	std::signal(SIGPIPE, SIG_IGN);
#endif

	auto* listener = new uv_tcp_t;
	uv_tcp_init(EQ::EventLoop::Get().Handle(), listener);
	listener->data = m_impl.get();
	rc             = uv_tcp_bind(listener, reinterpret_cast<sockaddr*>(&addr), 0);
	if (rc == 0) {
		rc = uv_listen(reinterpret_cast<uv_stream_t*>(listener), 128, [](uv_stream_t* s, int status) {
			if (status == 0) {
				static_cast<Impl*>(s->data)->Accept(s);
			}
		});
	}
	if (rc != 0) {
		error = fmt::format("cannot listen on {}:{}: {}", address, port, uv_strerror(rc));
		uv_close(reinterpret_cast<uv_handle_t*>(listener), [](uv_handle_t* h) { delete reinterpret_cast<uv_tcp_t*>(h); });
		return false;
	}
	m_impl->listener = listener;
	m_impl->sweep    = std::make_unique<EQ::Timer>(
		std::max(10, m_impl->options.sweep_interval_ms), true, [this](EQ::Timer*) { m_impl->Sweep(); }
	);
	return true;
}

void HttpServer::Close()
{
	if (!m_impl) {
		return;
	}
	m_impl->ws_handler = nullptr; // sockets closed from here on are not reported (the handler may be going too)
	m_impl->sweep.reset();
	if (m_impl->listener) {
		uv_close(reinterpret_cast<uv_handle_t*>(m_impl->listener), [](uv_handle_t* h) {
			delete reinterpret_cast<uv_tcp_t*>(h);
		});
		m_impl->listener = nullptr;
	}
	// Links close on the loop's next turn; they must not reach back into a server that is gone.
	for (auto& [ptr, link] : m_impl->links) {
		m_impl->Uncount(ptr);
		link->server = nullptr;
		if (!link->closing) {
			m_impl->CloseLink(ptr, false);
		}
		link.release();
	}
	m_impl->links.clear();
}

int HttpServer::BoundPort() const
{
	if (!m_impl->listener) {
		return 0;
	}
	sockaddr_storage addr{};
	int              len = sizeof(addr);
	if (uv_tcp_getsockname(m_impl->listener, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
		return 0;
	}
	if (addr.ss_family == AF_INET6) {
		return ntohs(reinterpret_cast<sockaddr_in6*>(&addr)->sin6_port);
	}
	return ntohs(reinterpret_cast<sockaddr_in*>(&addr)->sin_port);
}

size_t HttpServer::ConnectionCount() const
{
	return m_impl->links.size();
}

void HttpServer::SetAccessLog(AccessLogFn fn)
{
	m_impl->access_log = std::move(fn);
}

void HttpServer::SetWebSocketHandler(WebSocketHandler* handler)
{
	m_impl->ws_handler = handler;
}

WebSocketHandler* HttpServer::GetWebSocketHandler() const
{
	return m_impl->ws_handler;
}

uint64_t HttpServer::AcceptUpgrade(Request& request, WebSocketHandler::Peer peer, Response& refusal)
{
	if (request.request_id.empty()) {
		request.request_id = NewRequestId();
	}
	uint64_t id     = 0;
	const auto host = request.Header("host");
	if (!host || !HostAllowed(*host)) {
		refusal = Response::Error(
			403, "host_refused", "hs-control answers only Host 127.0.0.1, localhost or [::1] (use an SSH tunnel)"
		);
	}
	else if (!OriginAllowed(request.Header("origin"), *host)) {
		refusal = Response::Error(403, "origin_refused", "this page's origin may not call hs-control");
	}
	else if (request.path != kWebSocketPath || !m_impl->ws_handler) {
		refusal = Response::Error(404, "not_found", "the WebSocket is GET /api/v1/ws?ticket=...");
	}
	else {
		int         status = 401;
		std::string code   = "not_logged_in";
		id = m_impl->ws_handler->Accept(request, std::move(peer), status, code);
		if (!id) {
			refusal = Response::Error(
				status, code, "a WebSocket needs a ticket from POST /api/v1/auth/ws-ticket (valid 30 s, used once)"
			);
		}
	}
	if (!id) {
		AddSecurityHeaders(refusal, true);
		refusal.SetHeader("X-Request-Id", request.request_id);
	}
	if (m_impl->access_log) {
		AccessRecord record;
		record.request_id = request.request_id;
		record.remote_ip  = request.remote_ip;
		record.method     = "GET";
		record.path       = LogSafe(request.path) + " (WebSocket)";
		record.status     = id ? 101 : refusal.status;
		record.error_code = id ? std::string() : refusal.error_code;
		m_impl->access_log(record);
	}
	return id;
}

void HttpServer::DefaultAccessLog(const AccessRecord& r)
{
	const auto line = fmt::format(
		"[{}] {} {} {} -> {}{}", r.request_id, r.remote_ip.empty() ? "-" : r.remote_ip, r.method, r.path, r.status,
		r.error_code.empty() ? "" : fmt::format(" {}", r.error_code)
	);
	if (r.error_code == "host_refused" || r.error_code == "origin_refused") {
		LogWarning("Refused request {}", line);
	}
	else {
		LogInfo("Request {}", line);
	}
}

void HttpServer::Process(Request& request, Reply reply)
{
	if (request.request_id.empty()) {
		request.request_id = NewRequestId();
	}
	const bool api        = IsApiPath(request.path);
	auto       request_id = request.request_id;
	AccessRecord record;
	record.request_id = request_id;
	record.remote_ip  = request.remote_ip;
	record.method     = LogSafe(request.method, 16);
	record.path       = LogSafe(request.path);
	auto finish = [reply = std::move(reply), api, request_id, record = std::move(record),
	               log = m_impl->access_log](Response r) mutable {
		AddSecurityHeaders(r, api);
		r.SetHeader("X-Request-Id", request_id);
		if (log) {
			record.status     = r.status;
			record.error_code = r.error_code;
			log(record);
		}
		reply(std::move(r));
	};

	const auto host = request.Header("host");
	if (!host || !HostAllowed(*host)) {
		finish(Response::Error(
			403, "host_refused", "hs-control answers only Host 127.0.0.1, localhost or [::1] (use an SSH tunnel)"
		));
		return;
	}
	if (!OriginAllowed(request.Header("origin"), *host)) {
		finish(Response::Error(403, "origin_refused", "this page's origin may not call hs-control"));
		return;
	}
	if (auto te = request.Header("transfer-encoding"); te && !te->empty()) {
		finish(Response::Error(411, "length_required", "send a Content-Length body; chunked bodies are not accepted"));
		return;
	}
	if (request.path.empty() || request.path.front() != '/') {
		finish(Response::Error(400, "invalid", "the request target must be a path"));
		return;
	}

	if (api) {
		m_impl->router.Dispatch(request, std::move(finish));
		return;
	}
	if (request.method != "GET") {
		auto r = Response::Error(405, "method_not_allowed", "the GUI's files are read with GET");
		r.SetHeader("Allow", "GET");
		finish(std::move(r));
		return;
	}
	finish(m_impl->statics.Serve(request.path));
}

} // namespace hs::control::http
