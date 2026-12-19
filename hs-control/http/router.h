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

// hs-control's HTTP requests, responses and routes, and the checks every request passes
// (docs/server/management.md, "The API (version 1)" and "Security on every request").
//
// Nothing here touches a socket: http/server.cpp turns websocketpp's parsed requests into a Request, and the unit
// tests (tests/hs_control_http_test.h) build them directly.

#include "hs-control/auth/service.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hs::control::http {

constexpr std::string_view kApiPrefix = "/api/v1/";

struct Request {
	std::string method;      // "GET", "POST", ...
	std::string path;        // raw path, no query: "/api/v1/health"
	std::string query;       // raw query, no '?'
	std::string body;
	std::string remote_ip;
	std::string request_id;  // made by the server, sent back as X-Request-Id
	std::map<std::string, std::string> headers; // names lower-case
	std::map<std::string, std::string> params;  // {name} segments of the matched route, decoded
	std::optional<auth::Caller>        caller;  // set for session routes, after the bearer token was checked

	// The header's value, or nullopt when the request has none. `name` lower-case.
	std::optional<std::string> Header(const std::string& name) const;
	// A query parameter (decoded, '+' as space); nullopt when absent.
	std::optional<std::string> QueryParam(const std::string& name) const;
};

struct Response {
	int                                              status = 200;
	std::vector<std::pair<std::string, std::string>> headers;
	std::string                                      body;
	std::string                                      error_code; // set by Error(); for the access log

	void SetHeader(const std::string& name, const std::string& value);
	const std::string* FindHeader(const std::string& name) const; // case-insensitive

	// application/json; body is the JSON text as given.
	static Response Json(int status, std::string json_text);
	// {"error": {"code": ..., "message": ...}} with the status (management.md, "Conventions").
	static Response Error(int status, std::string_view code, std::string_view message);
};

// Answers a request once. A handler may call it before it returns, or keep it and call it later from the event loop
// (a worker's result); the server then defers the HTTP response until it is called.
using Reply   = std::function<void(Response)>;
using Handler = std::function<void(Request&, Reply)>;

// %XX decoding. Returns nullopt on a bad escape or a decoded NUL. `plus_is_space` for query strings.
std::optional<std::string> PercentDecode(std::string_view in, bool plus_is_space = false);

// --- Host and Origin (DNS rebinding and cross-port requests) ---

// The Host header's name must be 127.0.0.1, localhost or [::1]; any port (the tunnel's local port varies), digits
// only. Anything else, including a missing or empty Host, a list, user info or a longer name, is refused.
bool HostAllowed(std::string_view host);

// Origin absent (hsctl, curl) is allowed. Present, it must equal "http://" + the Host header exactly: scheme, host
// and port. "null" and every other value are refused.
bool OriginAllowed(const std::optional<std::string>& origin, std::string_view host);

// The headers every answer carries (CSP, nosniff, no referrer); `api` adds Cache-Control: no-store.
void AddSecurityHeaders(Response& response, bool api);

// --- Rate limit for requests made before a session exists ---

// Token buckets: `per_address` a second for each client address, `total` a second for all of them, each with a burst
// of one second's worth. Clock injectable for tests.
class OpenRateLimiter {
public:
	using Clock = std::function<std::chrono::steady_clock::time_point()>;

	OpenRateLimiter(double per_address = 5.0, double total = 20.0, Clock clock = nullptr);

	bool Allow(const std::string& address);

private:
	struct Bucket {
		double                                tokens = 0;
		std::chrono::steady_clock::time_point last;
	};
	bool Take(Bucket& b, double rate, std::chrono::steady_clock::time_point now);

	double                                  m_per_address;
	double                                  m_total;
	Clock                                   m_clock;
	Bucket                                  m_all;
	std::unordered_map<std::string, Bucket> m_by_address;
};

// Token buckets per key (a session or API token): `rate` a second, a burst of `burst`. Clock injectable for tests.
class KeyedRateLimiter {
public:
	using Clock = OpenRateLimiter::Clock;
	KeyedRateLimiter(double rate = 20.0, double burst = 40.0, Clock clock = nullptr);
	bool Allow(const std::string& key);

private:
	struct Bucket {
		double                                tokens = 0;
		std::chrono::steady_clock::time_point last;
	};
	double                                  m_rate;
	double                                  m_burst;
	Clock                                   m_clock;
	std::unordered_map<std::string, Bucket> m_buckets;
};

// "Bearer <token>" (scheme case-insensitive); "" when the header is absent or another scheme.
std::string BearerToken(const Request& request);

// --- Routes ---

enum class Access {
	Open,    // no login: health, auth/login, auth/totp; rate limited by OpenRateLimiter
	Session, // a session or API token (Authorization: Bearer), and the route's permissions
};

struct Route {
	std::string       method;
	std::string       pattern; // under /api/v1/, e.g. "health", "changesets/{id}/rows"
	Access            access = Access::Session;
	Handler           handler;
	auth::Permissions need = 0;      // every bit needed (0: any logged-in caller)
	bool              while_must_change = false; // reachable before a temporary password is changed
};

// Checks a bearer token (on a worker) and answers on the event loop: the caller, or nullopt (401).
using AuthDone      = std::function<void(std::optional<auth::Caller>)>;
using Authenticator = std::function<void(const std::string& bearer, AuthDone done)>;

class Router {
public:
	void Add(std::string method, std::string pattern, Access access, Handler handler);
	// A session route needing `need` (0: any caller).
	void AddSession(
		std::string method, std::string pattern, auth::Permissions need, Handler handler, bool while_must_change = false
	);

	struct Match {
		const Route*                       route = nullptr;
		std::map<std::string, std::string> params;
		std::vector<std::string>           allowed_methods; // the path matched with another method (405)
	};
	// `path` is the raw path ("/api/v1/changesets/7/rows"). Segments are matched decoded; a segment that fails to
	// decode matches nothing.
	Match Find(std::string_view method, std::string_view path) const;

	// Every route, in the order added (hs-control routes:dump, the GUI's route-coverage test).
	const std::vector<Route>& Routes() const { return m_routes; }

	// Routes the request: 404 and 405 as JSON errors, the open-route rate limit (429); for session routes the
	// bearer token (401 not_logged_in), the per-session rate limit (429), a pending password change (403
	// password_change_required) and the route's permissions (403 forbidden); then the handler. A session route's
	// handler runs after the authenticator answers, with request.caller set, on a copy of the request.
	void Dispatch(Request& request, Reply reply);

	void SetOpenRateLimiter(std::shared_ptr<OpenRateLimiter> limiter) { m_open_limiter = std::move(limiter); }
	void SetSessionRateLimiter(std::shared_ptr<KeyedRateLimiter> limiter) { m_session_limiter = std::move(limiter); }
	void SetAuthenticator(Authenticator authenticator) { m_authenticator = std::move(authenticator); }

private:
	void RunSessionRoute(const Route& route, const Request& request, const auth::Caller& caller, Reply reply);

	std::vector<Route>                m_routes;
	std::shared_ptr<OpenRateLimiter>  m_open_limiter;
	std::shared_ptr<KeyedRateLimiter> m_session_limiter;
	Authenticator                     m_authenticator;
};

// Splits "a/b/c" on '/'. Empty segments are kept (so "a//b" does not match "a/b").
std::vector<std::string_view> SplitPath(std::string_view path);

// A random request id (16 hex characters).
std::string NewRequestId();

} // namespace hs::control::http
