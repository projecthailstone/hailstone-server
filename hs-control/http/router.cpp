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
#include "hs-control/http/router.h"

#include "common/json/json.hpp"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <random>

namespace hs::control::http {

namespace {

std::string Lower(std::string_view s)
{
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
	return out;
}

int HexValue(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

bool AllDigits(std::string_view s)
{
	return !s.empty() && s.size() <= 5 &&
		std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

} // namespace

std::optional<std::string> Request::Header(const std::string& name) const
{
	auto it = headers.find(name);
	if (it == headers.end()) {
		return std::nullopt;
	}
	return it->second;
}

std::optional<std::string> Request::QueryParam(const std::string& name) const
{
	std::string_view q = query;
	while (!q.empty()) {
		auto amp  = q.find('&');
		auto part = q.substr(0, amp);
		q         = amp == std::string_view::npos ? std::string_view{} : q.substr(amp + 1);
		auto eq   = part.find('=');
		auto key  = PercentDecode(part.substr(0, eq), true);
		if (key && *key == name) {
			if (eq == std::string_view::npos) {
				return std::string();
			}
			return PercentDecode(part.substr(eq + 1), true);
		}
	}
	return std::nullopt;
}

void Response::SetHeader(const std::string& name, const std::string& value)
{
	const auto lname = Lower(name);
	for (auto& h : headers) {
		if (Lower(h.first) == lname) {
			h.second = value;
			return;
		}
	}
	headers.emplace_back(name, value);
}

const std::string* Response::FindHeader(const std::string& name) const
{
	const auto lname = Lower(name);
	for (auto& h : headers) {
		if (Lower(h.first) == lname) {
			return &h.second;
		}
	}
	return nullptr;
}

Response Response::Json(int status, std::string json_text)
{
	Response r;
	r.status = status;
	r.body   = std::move(json_text);
	r.SetHeader("Content-Type", "application/json; charset=utf-8");
	return r;
}

Response Response::Error(int status, std::string_view code, std::string_view message)
{
	nlohmann::json j;
	j["error"]["code"]    = std::string(code);
	j["error"]["message"] = std::string(message);
	auto r       = Json(status, j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
	r.error_code = std::string(code);
	return r;
}

std::optional<std::string> PercentDecode(std::string_view in, bool plus_is_space)
{
	std::string out;
	out.reserve(in.size());
	for (size_t i = 0; i < in.size(); ++i) {
		char c = in[i];
		if (c == '%') {
			if (i + 2 >= in.size()) {
				return std::nullopt;
			}
			int hi = HexValue(in[i + 1]);
			int lo = HexValue(in[i + 2]);
			if (hi < 0 || lo < 0) {
				return std::nullopt;
			}
			c = static_cast<char>(hi * 16 + lo);
			i += 2;
		}
		else if (c == '+' && plus_is_space) {
			c = ' ';
		}
		if (c == '\0') {
			return std::nullopt;
		}
		out.push_back(c);
	}
	return out;
}

bool HostAllowed(std::string_view host)
{
	if (host.empty() || host.size() > 64) {
		return false;
	}
	std::string_view name = host;
	std::string_view port;
	if (host.front() == '[') {
		auto close = host.find(']');
		if (close == std::string_view::npos) {
			return false;
		}
		name      = host.substr(0, close + 1);
		auto rest = host.substr(close + 1);
		if (!rest.empty()) {
			if (rest.front() != ':') {
				return false;
			}
			port = rest.substr(1);
			if (!AllDigits(port)) {
				return false;
			}
		}
	}
	else {
		auto colon = host.find(':');
		if (colon != std::string_view::npos) {
			name = host.substr(0, colon);
			port = host.substr(colon + 1);
			if (!AllDigits(port)) {
				return false;
			}
		}
	}
	const auto lname = Lower(name);
	return lname == "127.0.0.1" || lname == "localhost" || lname == "[::1]";
}

bool OriginAllowed(const std::optional<std::string>& origin, std::string_view host)
{
	if (!origin) {
		return true;
	}
	return *origin == fmt::format("http://{}", host);
}

void AddSecurityHeaders(Response& response, bool api)
{
	response.SetHeader(
		"Content-Security-Policy",
		"default-src 'self'; script-src 'self'; connect-src 'self'; media-src 'self' blob:; frame-ancestors 'none'"
	);
	response.SetHeader("X-Content-Type-Options", "nosniff");
	response.SetHeader("Referrer-Policy", "no-referrer");
	if (api) {
		response.SetHeader("Cache-Control", "no-store");
	}
}

OpenRateLimiter::OpenRateLimiter(double per_address, double total, Clock clock)
	: m_per_address(per_address), m_total(total), m_clock(std::move(clock))
{
	if (!m_clock) {
		m_clock = [] { return std::chrono::steady_clock::now(); };
	}
	m_all.tokens = m_total;
	m_all.last   = m_clock();
}

bool OpenRateLimiter::Take(Bucket& b, double rate, std::chrono::steady_clock::time_point now)
{
	const double elapsed = std::chrono::duration<double>(now - b.last).count();
	b.tokens             = std::min(rate, b.tokens + elapsed * rate);
	b.last               = now;
	if (b.tokens < 1.0) {
		return false;
	}
	b.tokens -= 1.0;
	return true;
}

bool OpenRateLimiter::Allow(const std::string& address)
{
	const auto now = m_clock();
	if (m_by_address.size() > 4096) {
		// Forget addresses whose bucket has refilled; they would start full anyway.
		for (auto it = m_by_address.begin(); it != m_by_address.end();) {
			const double idle = std::chrono::duration<double>(now - it->second.last).count();
			it = idle >= 1.0 ? m_by_address.erase(it) : std::next(it);
		}
	}
	auto [it, added] = m_by_address.try_emplace(address);
	if (added) {
		it->second.tokens = m_per_address;
		it->second.last   = now;
	}
	// Check both before taking from either, so a refused request costs nothing.
	Bucket per = it->second;
	Bucket all = m_all;
	if (!Take(per, m_per_address, now) || !Take(all, m_total, now)) {
		return false;
	}
	it->second = per;
	m_all      = all;
	return true;
}

std::vector<std::string_view> SplitPath(std::string_view path)
{
	std::vector<std::string_view> out;
	size_t start = 0;
	while (true) {
		auto slash = path.find('/', start);
		if (slash == std::string_view::npos) {
			out.push_back(path.substr(start));
			break;
		}
		out.push_back(path.substr(start, slash - start));
		start = slash + 1;
	}
	return out;
}

void Router::Add(std::string method, std::string pattern, Access access, Handler handler)
{
	Route r;
	r.method  = std::move(method);
	r.pattern = std::move(pattern);
	r.access  = access;
	r.handler = std::move(handler);
	m_routes.push_back(std::move(r));
}

void Router::AddSession(
	std::string method, std::string pattern, auth::Permissions need, Handler handler, bool while_must_change
)
{
	Route r;
	r.method            = std::move(method);
	r.pattern           = std::move(pattern);
	r.access            = Access::Session;
	r.handler           = std::move(handler);
	r.need              = need;
	r.while_must_change = while_must_change;
	m_routes.push_back(std::move(r));
}

Router::Match Router::Find(std::string_view method, std::string_view path) const
{
	Match match;
	if (path.substr(0, kApiPrefix.size()) != kApiPrefix) {
		return match;
	}
	const auto segments = SplitPath(path.substr(kApiPrefix.size()));
	std::vector<std::optional<std::string>> decoded;
	decoded.reserve(segments.size());
	for (auto s : segments) {
		decoded.push_back(PercentDecode(s));
	}

	for (const auto& route : m_routes) {
		const auto pattern = SplitPath(route.pattern);
		if (pattern.size() != segments.size()) {
			continue;
		}
		std::map<std::string, std::string> params;
		bool ok = true;
		for (size_t i = 0; i < pattern.size() && ok; ++i) {
			const auto p = pattern[i];
			if (!decoded[i] || decoded[i]->empty()) {
				ok = false;
			}
			else if (p.size() > 2 && p.front() == '{' && p.back() == '}') {
				params[std::string(p.substr(1, p.size() - 2))] = *decoded[i];
			}
			else if (*decoded[i] != p || segments[i] != p) {
				// A literal must match as written: "health" is not "%68ealth".
				ok = false;
			}
		}
		if (!ok) {
			continue;
		}
		if (route.method != method) {
			if (std::find(match.allowed_methods.begin(), match.allowed_methods.end(), route.method) ==
			    match.allowed_methods.end()) {
				match.allowed_methods.push_back(route.method);
			}
			continue;
		}
		if (!match.route) {
			match.route  = &route;
			match.params = std::move(params);
		}
	}
	return match;
}

void Router::Dispatch(Request& request, Reply reply)
{
	auto match = Find(request.method, request.path);
	if (!match.route) {
		if (!match.allowed_methods.empty()) {
			std::string allow;
			for (auto& m : match.allowed_methods) {
				allow += (allow.empty() ? "" : ", ") + m;
			}
			auto r = Response::Error(405, "method_not_allowed", fmt::format("use {}", allow));
			r.SetHeader("Allow", allow);
			reply(std::move(r));
			return;
		}
		reply(Response::Error(404, "not_found", "no such API path"));
		return;
	}
	if (match.route->access == Access::Open) {
		if (m_open_limiter && !m_open_limiter->Allow(request.remote_ip)) {
			auto r = Response::Error(429, "rate_limited", "too many requests; try again in a second");
			r.SetHeader("Retry-After", "1");
			reply(std::move(r));
			return;
		}
	}
	else {
		const auto bearer = BearerToken(request);
		if (bearer.empty() || !m_authenticator) {
			reply(Response::Error(401, "not_logged_in", "log in first (Authorization: Bearer <token>)"));
			return;
		}
		// The handler runs later (the token is checked on a worker): keep a copy of the request.
		auto held    = std::make_shared<Request>(request);
		held->params = std::move(match.params);
		const Route* route = match.route;
		m_authenticator(bearer, [this, held, route, reply = std::move(reply)](std::optional<auth::Caller> caller) mutable {
			if (!caller) {
				reply(Response::Error(401, "not_logged_in", "the session or token is unknown, expired or revoked"));
				return;
			}
			RunSessionRoute(*route, *held, *caller, std::move(reply));
		});
		return;
	}
	request.params = std::move(match.params);
	match.route->handler(request, std::move(reply));
}

void Router::RunSessionRoute(const Route& route, const Request& request, const auth::Caller& caller, Reply reply)
{
	if (m_session_limiter && !m_session_limiter->Allow(caller.Key())) {
		auto r = Response::Error(429, "rate_limited", "too many requests; try again in a second");
		r.SetHeader("Retry-After", "1");
		reply(std::move(r));
		return;
	}
	if (caller.must_change_password && !route.while_must_change) {
		reply(Response::Error(
			403, "password_change_required", "change the temporary password first (hsctl login, or POST auth/password)"
		));
		return;
	}
	if ((route.need & ~caller.perms) != 0) {
		std::string missing;
		for (const auto& name : auth::PermissionNames(route.need & ~caller.perms)) {
			missing += (missing.empty() ? "" : ", ") + name;
		}
		reply(Response::Error(403, "forbidden", fmt::format("your role ({}) lacks {}", auth::RoleName(caller.role), missing)));
		return;
	}
	Request req = request;
	req.caller  = caller;
	route.handler(req, std::move(reply));
}

KeyedRateLimiter::KeyedRateLimiter(double rate, double burst, Clock clock)
	: m_rate(rate), m_burst(burst), m_clock(std::move(clock))
{
	if (!m_clock) {
		m_clock = [] { return std::chrono::steady_clock::now(); };
	}
}

bool KeyedRateLimiter::Allow(const std::string& key)
{
	const auto now = m_clock();
	if (m_buckets.size() > 4096) {
		for (auto it = m_buckets.begin(); it != m_buckets.end();) {
			const double idle = std::chrono::duration<double>(now - it->second.last).count();
			it = idle * m_rate >= m_burst ? m_buckets.erase(it) : std::next(it);
		}
	}
	auto [it, added] = m_buckets.try_emplace(key);
	auto& b          = it->second;
	if (added) {
		b.tokens = m_burst;
		b.last   = now;
	}
	const double elapsed = std::chrono::duration<double>(now - b.last).count();
	b.tokens             = std::min(m_burst, b.tokens + elapsed * m_rate);
	b.last               = now;
	if (b.tokens < 1.0) {
		return false;
	}
	b.tokens -= 1.0;
	return true;
}

std::string BearerToken(const Request& request)
{
	auto h = request.Header("authorization");
	if (!h || h->size() < 8) {
		return {};
	}
	std::string scheme = h->substr(0, 7);
	std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return std::tolower(c); });
	if (scheme != "bearer ") {
		return {};
	}
	auto token = h->substr(7);
	while (!token.empty() && token.front() == ' ') {
		token.erase(0, 1);
	}
	while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) {
		token.pop_back();
	}
	return token;
}

std::string NewRequestId()
{
	static thread_local std::mt19937_64 rng{std::random_device{}()};
	return fmt::format("{:016x}", rng());
}

} // namespace hs::control::http
