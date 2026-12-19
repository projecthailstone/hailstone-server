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
#include "hs-node/node_core.h"

#include "common/hs_node_protocol.h"

#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <set>
#include <sstream>

namespace hs::node {

using nlohmann::json;
namespace fs = std::filesystem;

// --- Configuration ---

const char* RestartModeName(RestartMode mode)
{
	switch (mode) {
		case RestartMode::Always:    return "always";
		case RestartMode::OnFailure: return "on-failure";
		case RestartMode::Never:     return "never";
	}
	return "always";
}

std::optional<RestartMode> ParseRestartMode(std::string_view name)
{
	if (name == "always") {
		return RestartMode::Always;
	}
	if (name == "on-failure") {
		return RestartMode::OnFailure;
	}
	if (name == "never") {
		return RestartMode::Never;
	}
	return std::nullopt;
}

bool ValidProcessName(std::string_view name)
{
	if (name.empty() || name.size() > 64) {
		return false;
	}
	for (size_t i = 0; i < name.size(); ++i) {
		const char c = name[i];
		const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
		if (!alnum && (i == 0 || (c != '_' && c != '-' && c != '.'))) {
			return false;
		}
	}
	return true;
}

json SpecJson(const ProcessSpec& s)
{
	return json{
		{"name", s.name},
		{"bin", s.bin},
		{"release", s.release},
		{"args", s.args},
		{"restart", RestartModeName(s.restart)},
		{"after", s.after},
		{"ready_tcp", s.ready_tcp},
		{"ports", s.ports},
		{"watchdog", s.watchdog},
		{"kind", s.kind},
		{"env", s.env},
		{"cwd", s.cwd},
		{"stop_timeout_s", s.stop_timeout_s},
		{"autostart", s.autostart},
	};
}

namespace {

bool GetString(const json& j, const char* key, std::string& out, std::string& error)
{
	if (!j.contains(key)) {
		return true;
	}
	if (!j[key].is_string()) {
		error = fmt::format("{} must be a string", key);
		return false;
	}
	out = j[key].get<std::string>();
	return true;
}

bool GetStrings(const json& j, const char* key, std::vector<std::string>& out, std::string& error)
{
	if (!j.contains(key)) {
		return true;
	}
	if (!j[key].is_array()) {
		error = fmt::format("{} must be a list of strings", key);
		return false;
	}
	out.clear();
	for (const auto& v : j[key]) {
		if (!v.is_string()) {
			error = fmt::format("{} must be a list of strings", key);
			return false;
		}
		out.push_back(v.get<std::string>());
	}
	return true;
}

bool GetBool(const json& j, const char* key, bool& out, std::string& error)
{
	if (!j.contains(key)) {
		return true;
	}
	if (!j[key].is_boolean()) {
		error = fmt::format("{} must be true or false", key);
		return false;
	}
	out = j[key].get<bool>();
	return true;
}

bool GetInt(const json& j, const char* key, int min, int max, int& out, std::string& error)
{
	if (!j.contains(key)) {
		return true;
	}
	if (!j[key].is_number_integer()) {
		error = fmt::format("{} must be a whole number", key);
		return false;
	}
	const auto v = j[key].get<long long>();
	if (v < min || v > max) {
		error = fmt::format("{} must be between {} and {} (it is {})", key, min, max, v);
		return false;
	}
	out = static_cast<int>(v);
	return true;
}

} // namespace

bool ParseLinkSpec(const json& j, ProcessSpec& out, std::string& error)
{
	if (j.is_object()) {
		for (const auto* k : {"env", "cwd", "autostart"}) {
			if (j.contains(k)) {
				error = fmt::format("{} is set in hailstorm.json only, not over the node link", k);
				return false;
			}
		}
	}
	if (!ParseSpec(j, out, error)) {
		return false;
	}
	if (out.release.empty()) {
		error = "a process started over the node link runs a release's binary: release is missing";
		return false;
	}
	if (out.bin.find('/') != std::string::npos || out.bin == "." || out.bin == "..") {
		error = "with release, bin is a binary's name in the release's bin/ folder";
		return false;
	}
	return true;
}

bool ParseSpec(const json& j, ProcessSpec& out, std::string& error)
{
	if (!j.is_object()) {
		error = "a process entry must be an object";
		return false;
	}
	if (!GetString(j, "name", out.name, error)) {
		return false;
	}
	if (!ValidProcessName(out.name)) {
		error = fmt::format("name '{}' must be 1-64 of a-z 0-9 _ . - (starting with a letter or digit)", out.name);
		return false;
	}
	std::string restart = RestartModeName(out.restart);
	if (!GetString(j, "bin", out.bin, error) || !GetString(j, "release", out.release, error) ||
		!GetStrings(j, "args", out.args, error) || !GetString(j, "restart", restart, error) ||
		!GetStrings(j, "after", out.after, error) || !GetString(j, "ready_tcp", out.ready_tcp, error) ||
		!GetString(j, "ports", out.ports, error) || !GetBool(j, "watchdog", out.watchdog, error) ||
		!GetString(j, "kind", out.kind, error) || !GetString(j, "cwd", out.cwd, error) ||
		!GetInt(j, "stop_timeout_s", 1, 3600, out.stop_timeout_s, error) ||
		!GetBool(j, "autostart", out.autostart, error)) {
		return false;
	}
	const auto mode = ParseRestartMode(restart);
	if (!mode) {
		error = fmt::format("restart '{}' must be always, on-failure or never", restart);
		return false;
	}
	out.restart = *mode;
	if (j.contains("env")) {
		if (!j["env"].is_object()) {
			error = "env must be an object of strings";
			return false;
		}
		out.env.clear();
		for (auto it = j["env"].begin(); it != j["env"].end(); ++it) {
			if (!it.value().is_string() || it.key().empty() || it.key().find('=') != std::string::npos) {
				error = "env must be an object of strings";
				return false;
			}
			out.env[it.key()] = it.value().get<std::string>();
		}
	}
	if (out.bin.empty()) {
		error = "bin is missing";
		return false;
	}
	if (!out.release.empty() && out.bin.find('/') != std::string::npos) {
		error = "with release, bin is a binary's name in the release's bin/ folder";
		return false;
	}
	if (!out.ports.empty() && out.ports != "block" && out.ports != "spare") {
		error = fmt::format("ports '{}' must be \"block\" or \"spare\"", out.ports);
		return false;
	}
	if (!out.ready_tcp.empty()) {
		std::string host;
		int         port = 0;
		if (!ParseHostPort(out.ready_tcp, host, port)) {
			error = fmt::format("ready_tcp '{}' must be host:port", out.ready_tcp);
			return false;
		}
	}
	for (const auto& a : out.after) {
		if (!ValidProcessName(a) || a == out.name) {
			error = fmt::format("after names '{}', not another process", a);
			return false;
		}
	}
	static const std::set<std::string> known = {
		"name", "bin", "release", "args", "restart", "after", "ready_tcp", "ports", "watchdog", "kind", "env", "cwd",
		"stop_timeout_s", "autostart",
	};
	for (auto it = j.begin(); it != j.end(); ++it) {
		if (!known.count(it.key())) {
			error = fmt::format("{} is not a process setting", it.key());
			return false;
		}
	}
	return true;
}

bool ParsePortRange(std::string_view text, int& low, int& high)
{
	const auto dash = text.find('-');
	if (dash == std::string_view::npos) {
		return false;
	}
	auto num = [](std::string_view s, int& v) {
		const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
		return r.ec == std::errc() && r.ptr == s.data() + s.size();
	};
	int l = 0, h = 0;
	if (!num(text.substr(0, dash), l) || !num(text.substr(dash + 1), h) || l < 1 || h > 65535 || l > h) {
		return false;
	}
	low  = l;
	high = h;
	return true;
}

bool ParseHostPort(std::string_view text, std::string& host, int& port)
{
	std::string_view h, p;
	if (!text.empty() && text.front() == '[') {
		const auto close = text.find(']');
		if (close == std::string_view::npos || close + 1 >= text.size() || text[close + 1] != ':') {
			return false;
		}
		h = text.substr(1, close - 1);
		p = text.substr(close + 2);
	}
	else {
		const auto colon = text.rfind(':');
		if (colon == std::string_view::npos || text.find(':') != colon) {
			return false;
		}
		h = text.substr(0, colon);
		p = text.substr(colon + 1);
	}
	int        v = 0;
	const auto r = std::from_chars(p.data(), p.data() + p.size(), v);
	if (h.empty() || p.empty() || r.ec != std::errc() || r.ptr != p.data() + p.size() || v < 1 || v > 65535) {
		return false;
	}
	host = std::string(h);
	port = v;
	return true;
}

void ParseNodeConfig(const std::string& text, NodeConfig& out, std::vector<std::string>& errors,
                     std::vector<std::string>& warnings)
{
	if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
		return;
	}
	const json root = json::parse(text, nullptr, false);
	if (root.is_discarded() || !root.is_object()) {
		errors.push_back("hailstorm.json is not a JSON object");
		return;
	}
	std::string error;
	if (root.contains("zone_host") && root["zone_host"].is_object() && root["zone_host"].contains("defaults") &&
		root["zone_host"]["defaults"].is_object()) {
		if (!GetInt(root["zone_host"]["defaults"], "stuck_abort_seconds", 1, 3600, out.stuck_abort_s, error)) {
			errors.push_back("zone_host.defaults." + error);
		}
	}
	if (root.contains("deploy") && root["deploy"].is_object()) {
		error.clear();
		if (!GetString(root["deploy"], "release_key", out.release_key, error)) {
			errors.push_back("deploy." + error);
		}
	}
	if (!root.contains("node")) {
		return;
	}
	const auto& n = root["node"];
	if (!n.is_object()) {
		errors.push_back("node must be an object");
		return;
	}
	auto check = [&](bool ok) {
		if (!ok) {
			errors.push_back("node." + error);
		}
		error.clear();
	};
	check(GetString(n, "id", out.id, error));
	check(GetString(n, "machine", out.machine, error));
	if (n.contains("control") && n["control"].is_string()) {
		out.control = {n["control"].get<std::string>()};
	}
	else {
		check(GetStrings(n, "control", out.control, error));
	}
	for (const auto& c : out.control) {
		std::string host;
		int         port = 0;
		if (!ParseHostPort(c, host, port)) {
			errors.push_back(fmt::format("node.control '{}' must be host:port", c));
		}
	}
	check(GetString(n, "ports", out.ports, error));
	if (!out.ports.empty() && !ParsePortRange(out.ports, out.port_low, out.port_high)) {
		errors.push_back(fmt::format("node.ports '{}' must be LOW-HIGH", out.ports));
	}
	check(GetInt(n, "block", 1, 1000, out.block, error));
	check(GetInt(n, "spare_blocks", 0, 100, out.spare_blocks, error));
	check(GetInt(n, "hang_kill_ms", 500, 600000, out.hang_kill_ms, error));
	check(GetInt(n, "crash_limit", 1, 100, out.crash_limit, error));
	check(GetInt(n, "crash_window_s", 10, 86400, out.crash_window_s, error));
	check(GetInt(n, "log_days", 1, 3650, out.log_days, error));
	if (n.contains("processes")) {
		if (!n["processes"].is_array()) {
			errors.push_back("node.processes must be a list");
		}
		else {
			std::set<std::string> names;
			for (const auto& p : n["processes"]) {
				ProcessSpec spec;
				if (!ParseSpec(p, spec, error)) {
					errors.push_back(fmt::format("node.processes[{}]: {}", out.processes.size(), error));
					error.clear();
					continue;
				}
				if (!names.insert(spec.name).second) {
					errors.push_back(fmt::format("node.processes: '{}' is named twice", spec.name));
					continue;
				}
				out.processes.push_back(std::move(spec));
			}
			for (const auto& p : out.processes) {
				for (const auto& a : p.after) {
					if (!names.count(a)) {
						errors.push_back(fmt::format("node.processes: '{}' waits for '{}', which is not in the table", p.name, a));
					}
				}
			}
		}
	}
	static const std::set<std::string> known = {
		"id", "machine", "control", "ports", "block", "spare_blocks", "hang_kill_ms", "crash_limit", "crash_window_s",
		"log_days", "processes",
	};
	for (auto it = n.begin(); it != n.end(); ++it) {
		if (!known.count(it.key())) {
			warnings.push_back(fmt::format("node.{} is not a known setting: ignored", it.key()));
		}
	}
}

// --- Exits and the restart policy ---

ExitClass Classify(const ExitInfo& e)
{
	if (e.stop) {
		return ExitClass::Stopped;
	}
	if (e.hang) {
		return ExitClass::Abnormal;
	}
	if (e.exited) {
		if (e.status == 0) {
			return ExitClass::Clean;
		}
		if (e.status == protocol::kExitWorldFenced || e.status == protocol::kExitZoneHostFenced) {
			return ExitClass::Fenced;
		}
	}
	return ExitClass::Abnormal;
}

const char* ReasonName(const ExitInfo& e)
{
	switch (Classify(e)) {
		case ExitClass::Stopped: return protocol::reason::kStop;
		case ExitClass::Fenced:  return protocol::reason::kFenced;
		case ExitClass::Clean:   return protocol::reason::kExit;
		case ExitClass::Abnormal:
			if (e.hang) {
				return protocol::reason::kHang;
			}
			return e.exited ? protocol::reason::kExit : protocol::reason::kCrash;
	}
	return protocol::reason::kExit;
}

void RestartPolicy::Prune(uint64_t now_ms)
{
	while (!m_window.empty() && now_ms >= m_window.front() && now_ms - m_window.front() >= m_window_ms) {
		m_window.pop_front();
	}
}

int RestartPolicy::InWindow(uint64_t now_ms)
{
	Prune(now_ms);
	return static_cast<int>(m_window.size());
}

RestartPolicy::Decision RestartPolicy::OnExit(ExitClass c, bool by_zone, RestartMode mode, uint64_t now_ms, uint64_t ran_ms)
{
	Decision d;
	Prune(now_ms);
	if (ran_ms >= kStableRunMs) {
		m_backoff = kBackoffFirstMs;
	}
	auto next_delay = [this]() {
		const auto delay = m_backoff;
		m_backoff        = std::min(m_backoff * 2, kBackoffMaxMs);
		return delay;
	};
	switch (c) {
		case ExitClass::Stopped:
			break;
		case ExitClass::Fenced:
			d.restart  = mode != RestartMode::Never;
			d.delay_ms = kBackoffFirstMs;
			break;
		case ExitClass::Clean:
			if (mode == RestartMode::Always) {
				d.restart  = true;
				d.delay_ms = next_delay();
			}
			break;
		case ExitClass::Abnormal:
			if (!by_zone) {
				m_window.push_back(now_ms);
				d.counted = true;
			}
			d.in_window = static_cast<int>(m_window.size());
			if (d.counted && d.in_window >= m_limit) {
				d.crash_loop = true;
				break;
			}
			if (mode != RestartMode::Never) {
				d.restart  = true;
				// a zone host whose crash S counts against a zone restarts empty at once (hot-patch-ops.md 6.2)
				d.delay_ms = by_zone ? kBackoffFirstMs : next_delay();
			}
			break;
	}
	if (!d.in_window) {
		d.in_window = static_cast<int>(m_window.size());
	}
	return d;
}

void RestartPolicy::Reset()
{
	m_window.clear();
	m_backoff = kBackoffFirstMs;
}

json RestartPolicy::Json() const
{
	return json{{"backoff_ms", m_backoff}, {"window", std::vector<uint64_t>(m_window.begin(), m_window.end())}};
}

void RestartPolicy::Load(const json& j)
{
	if (!j.is_object()) {
		return;
	}
	m_backoff = std::clamp<uint64_t>(j.value("backoff_ms", kBackoffFirstMs), kBackoffFirstMs, kBackoffMaxMs);
	m_window.clear();
	if (j.contains("window") && j["window"].is_array()) {
		for (const auto& v : j["window"]) {
			if (v.is_number_unsigned()) {
				m_window.push_back(v.get<uint64_t>());
			}
		}
	}
}

// --- Port blocks ---

PortPool::PortPool(int low, int high, int block, int spare) : m_low(low), m_block(block), m_spare(spare)
{
	if (block > 0 && high >= low) {
		m_owner.assign(static_cast<size_t>((high - low + 1) / block), std::string());
	}
}

int PortPool::Free() const
{
	return static_cast<int>(std::count(m_owner.begin(), m_owner.end(), std::string()));
}

std::optional<PortPool::Lease> PortPool::Held(const std::string& owner) const
{
	for (size_t i = 0; i < m_owner.size(); ++i) {
		if (m_owner[i] == owner) {
			const int low = m_low + static_cast<int>(i) * m_block;
			return Lease{low, low + m_block - 1};
		}
	}
	return std::nullopt;
}

std::optional<PortPool::Lease> PortPool::Take(const std::string& owner, bool may_take_spare)
{
	if (owner.empty()) {
		return std::nullopt;
	}
	if (auto held = Held(owner)) {
		return held;
	}
	if (Free() <= (may_take_spare ? 0 : m_spare)) {
		return std::nullopt;
	}
	for (size_t i = 0; i < m_owner.size(); ++i) {
		if (m_owner[i].empty()) {
			m_owner[i]    = owner;
			const int low = m_low + static_cast<int>(i) * m_block;
			return Lease{low, low + m_block - 1};
		}
	}
	return std::nullopt;
}

bool PortPool::Restore(const std::string& owner, int low)
{
	if (m_block <= 0 || low < m_low || (low - m_low) % m_block != 0) {
		return false;
	}
	const auto i = static_cast<size_t>((low - m_low) / m_block);
	if (i >= m_owner.size() || (!m_owner[i].empty() && m_owner[i] != owner)) {
		return false;
	}
	Give(owner);
	m_owner[i] = owner;
	return true;
}

void PortPool::Give(const std::string& owner)
{
	for (auto& o : m_owner) {
		if (o == owner) {
			o.clear();
		}
	}
}

json PortPool::Json() const
{
	json blocks = json::array();
	for (size_t i = 0; i < m_owner.size(); ++i) {
		const int low = m_low + static_cast<int>(i) * m_block;
		blocks.push_back(json{{"low", low}, {"high", low + m_block - 1}, {"owner", m_owner[i]}});
	}
	return json{
		{"low", m_low},
		{"high", m_owner.empty() ? m_low - 1 : m_low + static_cast<int>(m_owner.size()) * m_block - 1},
		{"block", m_block},
		{"spare", m_spare},
		{"free", Free()},
		{"blocks", blocks},
	};
}

// --- Watchdog ---

void Watchdog::Reset()
{
	m_armed    = false;
	m_last     = 0;
	m_abort_at = 0;
	m_killed   = false;
}

void Watchdog::OnByte(uint64_t now_ms)
{
	m_armed = true;
	m_last  = now_ms;
}

Watchdog::Action Watchdog::Tick(uint64_t now_ms)
{
	if (!m_armed || m_killed) {
		return Action::None;
	}
	if (m_abort_at) {
		if (now_ms >= m_abort_at && now_ms - m_abort_at >= m_kill_after_ms) {
			m_killed = true;
			return Action::Kill;
		}
		return Action::None;
	}
	if (now_ms >= m_last && now_ms - m_last >= m_hang_ms) {
		m_abort_at = now_ms;
		return Action::Abort;
	}
	return Action::None;
}

// --- The crash record ---

std::optional<CrashRecord> ParseCrashRecord(std::string_view text)
{
	std::optional<CrashRecord> last;
	size_t                     pos = 0;
	while (pos < text.size()) {
		auto end = text.find('\n', pos);
		if (end == std::string_view::npos) {
			end = text.size();
		}
		auto line = text.substr(pos, end - pos);
		pos       = end + 1;
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
			line.remove_suffix(1);
		}
		if (line.empty()) {
			continue;
		}
		const json j = json::parse(line, nullptr, false);
		if (j.is_discarded() || !j.is_object() || !j.contains("pid") || !j["pid"].is_number_unsigned()) {
			continue;
		}
		CrashRecord r;
		r.pid         = j["pid"].get<uint32_t>();
		r.host        = j.value("host", std::string());
		r.signal      = j.contains("signal") && j["signal"].is_number_integer() ? j["signal"].get<int>() : 0;
		r.thread_kind = j.value("thread_kind", std::string());
		r.zone        = j.contains("zone") && j["zone"].is_string() ? j["zone"].get<std::string>() : std::string();
		r.instance    = j.contains("instance") && j["instance"].is_number_unsigned() ? j["instance"].get<uint32_t>() : 0;
		r.reason      = j.value("reason", std::string());
		r.time        = j.contains("time") && j["time"].is_number_integer() ? j["time"].get<int64_t>() : 0;
		r.line        = std::string(line);
		last          = std::move(r);
	}
	return last;
}

std::optional<CrashRecord> FindCrashRecord(const fs::path& dir, uint32_t pid, int64_t not_before)
{
	std::error_code ec;
	if (!fs::is_directory(dir, ec)) {
		return std::nullopt;
	}
	const auto suffix = fmt::format("-{}.rec", pid);
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
			continue;
		}
		const auto mtime = fs::last_write_time(it->path(), ec);
		if (ec) {
			continue;
		}
		const auto unix_mtime = std::chrono::duration_cast<std::chrono::seconds>(
#ifdef _MSC_VER
			std::chrono::clock_cast<std::chrono::system_clock>(mtime).time_since_epoch()
#else
			std::chrono::file_clock::to_sys(mtime).time_since_epoch()
#endif
		).count();
		if (unix_mtime < not_before) {
			continue;
		}
		std::ifstream     f(it->path(), std::ios::binary);
		std::stringstream ss;
		ss << f.rdbuf();
		auto r = ParseCrashRecord(ss.str());
		if (r && r->pid == pid) {
			return r;
		}
	}
	return std::nullopt;
}

bool AttributedToZone(const CrashRecord& r)
{
	return !r.zone.empty() && (r.thread_kind == "zone" || r.thread_kind == "job") && r.reason != "watchdog:db";
}

// --- Arguments, /proc and logs ---

std::vector<std::string> ExpandArgs(const std::vector<std::string>& args, const std::map<std::string, std::string>& vars)
{
	std::vector<std::string> out;
	out.reserve(args.size());
	for (const auto& a : args) {
		std::string s;
		size_t      i = 0;
		while (i < a.size()) {
			if (a[i] == '{') {
				const auto close = a.find('}', i + 1);
				if (close != std::string::npos) {
					const auto it = vars.find(a.substr(i + 1, close - i - 1));
					if (it != vars.end()) {
						s += it->second;
						i = close + 1;
						continue;
					}
				}
			}
			s += a[i++];
		}
		out.push_back(std::move(s));
	}
	return out;
}

Memory ParseSmapsRollup(std::string_view text)
{
	Memory m;
	size_t pos = 0;
	while (pos < text.size()) {
		auto end = text.find('\n', pos);
		if (end == std::string_view::npos) {
			end = text.size();
		}
		const auto line  = text.substr(pos, end - pos);
		pos              = end + 1;
		const auto colon = line.find(':');
		if (colon == std::string_view::npos) {
			continue;
		}
		const auto key  = line.substr(0, colon);
		auto       rest = line.substr(colon + 1);
		while (!rest.empty() && rest.front() == ' ') {
			rest.remove_prefix(1);
		}
		uint64_t v = 0;
		if (std::from_chars(rest.data(), rest.data() + rest.size(), v).ec != std::errc()) {
			continue;
		}
		if (key == "Rss") {
			m.rss_kb = v;
		}
		else if (key == "Pss") {
			m.pss_kb = v;
		}
		else if (key == "Private_Clean" || key == "Private_Dirty") {
			m.private_kb += v;
		}
	}
	return m;
}

uint64_t ParseStatCpuTicks(std::string_view text)
{
	// pid (comm) state ppid ... field 14 utime, 15 stime; comm may hold spaces and parentheses, so count from the last ')'
	const auto close = text.rfind(')');
	if (close == std::string_view::npos) {
		return 0;
	}
	std::string_view rest = text.substr(close + 1);
	std::vector<std::string_view> fields;
	size_t                        i = 0;
	while (i < rest.size() && fields.size() < 13) {
		while (i < rest.size() && rest[i] == ' ') {
			++i;
		}
		const auto start = i;
		while (i < rest.size() && rest[i] != ' ' && rest[i] != '\n') {
			++i;
		}
		if (i > start) {
			fields.push_back(rest.substr(start, i - start));
		}
		else {
			break;
		}
	}
	// after ')': field 3 (state) is fields[0], so utime (14) is fields[11] and stime (15) fields[12]
	if (fields.size() < 13) {
		return 0;
	}
	uint64_t u = 0, s = 0;
	if (std::from_chars(fields[11].data(), fields[11].data() + fields[11].size(), u).ec != std::errc() ||
		std::from_chars(fields[12].data(), fields[12].data() + fields[12].size(), s).ec != std::errc()) {
		return 0;
	}
	return u + s;
}

int PruneLogs(const fs::path& dir, int days, fs::file_time_type now)
{
	std::error_code ec;
	if (days <= 0 || !fs::is_directory(dir, ec)) {
		return 0;
	}
	const auto cutoff  = now - std::chrono::hours(24) * days;
	int        removed = 0;
	auto       is_log  = [](const std::string& name) {
		auto ends = [&](std::string_view s) {
			return name.size() >= s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0;
		};
		return ends(".log") || ends(".rec") || name.find(".log.") != std::string::npos;
	};
	std::vector<fs::path> victims;
	for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
		 !ec && it != end; it.increment(ec)) {
		if (!it->is_regular_file(ec) || it->is_symlink(ec) || !is_log(it->path().filename().string())) {
			continue;
		}
		const auto t = it->last_write_time(ec);
		if (!ec && t < cutoff) {
			victims.push_back(it->path());
		}
	}
	for (const auto& p : victims) {
		if (fs::remove(p, ec)) {
			++removed;
		}
	}
	return removed;
}

bool RotateLogInPlace(const fs::path& path, uintmax_t max_bytes, const std::string& suffix, std::string& error)
{
	std::error_code ec;
	const auto      size = fs::file_size(path, ec);
	if (ec || size <= max_bytes) {
		return false;
	}
	const fs::path to = path.string() + "." + suffix;
	fs::copy_file(path, to, fs::copy_options::overwrite_existing, ec);
	if (ec) {
		error = fmt::format("cannot copy {} to {}: {}", path.string(), to.string(), ec.message());
		return false;
	}
	fs::resize_file(path, 0, ec);
	if (ec) {
		error = fmt::format("cannot truncate {}: {}", path.string(), ec.message());
		return false;
	}
	return true;
}

} // namespace hs::node
