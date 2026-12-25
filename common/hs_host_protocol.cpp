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
#include "common/hs_host_protocol.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace hs::hosts {

using nlohmann::json;

namespace {

bool GetUnsigned(const json& body, const char* key, uint64_t max, bool required, uint64_t& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		if (required) {
			error = fmt::format("\"{}\" is missing", key);
			return false;
		}
		return true;
	}
	if (!it->is_number_unsigned() && !(it->is_number_integer() && it->get<int64_t>() >= 0)) {
		error = fmt::format("\"{}\" is not an unsigned integer", key);
		return false;
	}
	const auto v = it->get<uint64_t>();
	if (v > max) {
		error = fmt::format("\"{}\" is {}, over {}", key, v, max);
		return false;
	}
	out = v;
	return true;
}

template <typename T>
bool GetU(const json& body, const char* key, bool required, T& out, std::string& error)
{
	uint64_t v = out;
	if (!GetUnsigned(body, key, std::numeric_limits<T>::max(), required, v, error)) {
		return false;
	}
	out = static_cast<T>(v);
	return true;
}

bool GetInt(const json& body, const char* key, int& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_number_integer()) {
		error = fmt::format("\"{}\" is not an integer", key);
		return false;
	}
	const auto v = it->get<int64_t>();
	if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) {
		error = fmt::format("\"{}\" is out of range", key);
		return false;
	}
	out = static_cast<int>(v);
	return true;
}

bool GetBool(const json& body, const char* key, bool& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_boolean()) {
		error = fmt::format("\"{}\" is not a boolean", key);
		return false;
	}
	out = it->get<bool>();
	return true;
}

bool ValidBootToken(const std::string& token)
{
	if (token.size() != 36 || token[8] != '-' || token[13] != '-' || token[18] != '-' || token[23] != '-') {
		return false;
	}
	bool nonzero = false;
	for (size_t i = 0; i < token.size(); ++i) {
		if (i == 8 || i == 13 || i == 18 || i == 23) continue;
		const char c = token[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
		nonzero = nonzero || c != '0';
	}
	return nonzero;
}

bool GetString(const json& body, const char* key, size_t max, bool required, std::string& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		if (required) {
			error = fmt::format("\"{}\" is missing", key);
			return false;
		}
		return true;
	}
	if (!it->is_string()) {
		error = fmt::format("\"{}\" is not a string", key);
		return false;
	}
	out = it->get<std::string>();
	if (out.size() > max) {
		error = fmt::format("\"{}\" is longer than {} bytes", key, max);
		return false;
	}
	return true;
}

bool ValidZoneName(const std::string& s)
{
	if (s.empty() || s.size() > 32) {
		return false;
	}
	return std::all_of(s.begin(), s.end(), [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
	});
}

json ZoneJson(const HostZone& z)
{
	json j{{"zone", z.zone}, {"zone_id", z.zone_id}, {"instance_id", z.instance_id}, {"port", z.port}, {"state", z.state}};
	if (z.players) {
		j["players"] = z.players;
	}
	if (z.epoch) {
		j["epoch"] = z.epoch;
	}
	if (z.is_static) {
		j["static"] = true; // H5-7: a static zone's placement row stays when it stops
	}
	return j;
}

bool ParseZones(const json& body, std::vector<HostZone>& out, std::string& error)
{
	out.clear();
	auto it = body.find("zones");
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_array()) {
		error = "\"zones\" is not an array";
		return false;
	}
	if (it->size() > kMaxZonesListed) {
		error = fmt::format("\"zones\" lists {} zones, over {}", it->size(), kMaxZonesListed);
		return false;
	}
	for (const auto& e : *it) {
		if (!e.is_object()) {
			error = "a zone is not an object";
			return false;
		}
		HostZone z;
		if (!GetString(e, "zone", 32, true, z.zone, error) || !GetU(e, "zone_id", false, z.zone_id, error) ||
			!GetU(e, "instance_id", false, z.instance_id, error) || !GetU(e, "port", false, z.port, error) ||
			!GetString(e, "state", 16, false, z.state, error) || !GetU(e, "players", false, z.players, error) ||
			!GetU(e, "epoch", false, z.epoch, error) || !GetBool(e, "static", z.is_static, error)) {
			error = "zone: " + error;
			return false;
		}
		out.push_back(std::move(z));
	}
	return true;
}

// The zone of a command or event: a short name ("zone") or a zone id, both optional, but one must be there
bool ParseZoneKey(const json& body, std::string& zone, uint32_t& zone_id, uint32_t& instance_id, std::string& error)
{
	if (!GetString(body, "zone", 32, false, zone, error) || !GetU(body, "zone_id", false, zone_id, error) ||
		!GetU(body, "instance_id", false, instance_id, error)) {
		return false;
	}
	if (zone.empty() && zone_id == 0) {
		error = "neither \"zone\" nor \"zone_id\" is given";
		return false;
	}
	if (!zone.empty() && !ValidZoneName(zone)) {
		error = fmt::format("\"zone\" [{}] is not a zone short name", zone);
		return false;
	}
	return true;
}

} // namespace

bool IsZoneEvent(const std::string& o)
{
	return o == op::kZoneStarted || o == op::kZoneStopped || o == op::kZoneBootFailed || o == op::kZoneHeld ||
		o == op::kZoneUnpaused || o == op::kZoneStuck || o == op::kZoneDbStall || o == op::kZoneResumeHint;
}

const char* StatusName(Status s)
{
	switch (s) {
		case Status::Ok:
			return "ok";
		case Status::Refused:
			return "refused";
		case Status::Failed:
			return "failed";
	}
	return "?";
}

bool ParseStatus(const std::string& name, Status& out)
{
	for (auto s : {Status::Ok, Status::Refused, Status::Failed}) {
		if (name == StatusName(s)) {
			out = s;
			return true;
		}
	}
	return false;
}

// --- hello ---

json HelloJson(const HostHello& h)
{
	json zones = json::array();
	for (const auto& z : h.zones) {
		zones.push_back(ZoneJson(z));
	}
	return json{
		{"op", op::kHello},
		{"host", h.host},
		{"machine", h.machine},
		{"build", h.build},
		{"pid", h.pid},
		{"address", h.address},
		{"local_address", h.local_address},
		{"ports", json{{"low", h.port_low}, {"high", h.port_high}}},
		{"resume_port", h.resume_port},
		{"max_zones", h.max_zones},
		{"max_busy_zones", h.max_busy_zones},
		{"accepting", h.accepting},
		{"zones", std::move(zones)},
		{"node", h.node},
		{"process", h.process},
		{"isolation", h.isolation},
		{"drain_left_s", h.drain_left_s},
		{"release", h.release},
	};
}

bool ParseHello(const json& body, HostHello& out, std::string& error)
{
	out = HostHello{};
	if (!GetString(body, "host", kMaxName, true, out.host, error) ||
		!GetString(body, "machine", kMaxName, false, out.machine, error) ||
		!GetString(body, "build", kMaxName, false, out.build, error) || !GetU(body, "pid", false, out.pid, error) ||
		!GetString(body, "address", 256, false, out.address, error) ||
		!GetString(body, "local_address", 256, false, out.local_address, error) ||
		!GetU(body, "resume_port", false, out.resume_port, error) ||
		!GetU(body, "max_zones", true, out.max_zones, error) ||
		!GetU(body, "max_busy_zones", false, out.max_busy_zones, error) ||
		!GetBool(body, "accepting", out.accepting, error) || !ParseZones(body, out.zones, error) ||
		!GetString(body, "node", kMaxName, false, out.node, error) ||
		!GetString(body, "process", kMaxName, false, out.process, error) ||
		!GetBool(body, "isolation", out.isolation, error) || !GetU(body, "drain_left_s", false, out.drain_left_s, error) ||
		!GetString(body, "release", kMaxName, false, out.release, error)) {
		return false;
	}
	if (out.host.empty()) {
		error = "\"host\" is empty";
		return false;
	}
	auto ports = body.find("ports");
	if (ports == body.end() || !ports->is_object()) {
		error = "\"ports\" is missing or not an object";
		return false;
	}
	if (!GetU(*ports, "low", true, out.port_low, error) || !GetU(*ports, "high", true, out.port_high, error)) {
		error = "ports: " + error;
		return false;
	}
	if (out.port_low == 0 || out.port_high <= out.port_low) {
		error = fmt::format("ports [{}-{}] are not a block", out.port_low, out.port_high);
		return false;
	}
	return true;
}

// --- zone.start ---

const char* StartReasonName(StartReason r)
{
	switch (r) {
		case StartReason::Boot:
			return "boot";
		case StartReason::GmBoot:
			return "gm_boot";
		case StartReason::MoveIn:
			return "move_in";
		case StartReason::Takeover:
			return "takeover";
	}
	return "?";
}

bool ParseStartReason(const std::string& name, StartReason& out)
{
	for (auto r : {StartReason::Boot, StartReason::GmBoot, StartReason::MoveIn, StartReason::Takeover}) {
		if (name == StartReasonName(r)) {
			out = r;
			return true;
		}
	}
	return false;
}

json ZoneStartJson(const ZoneStart& s)
{
	json j{
		{"op", op::kZoneStart},
		{"zone", s.zone},
		{"zone_id", s.zone_id},
		{"instance_id", s.instance_id},
		{"is_static", s.is_static},
		{"reason", StartReasonName(s.reason)},
	};
	if (!s.start_from.is_null()) {
		j["start_from"] = s.start_from;
	}
	if (!s.admin.empty()) {
		j["admin"] = s.admin;
	}
	if (!s.boot_token.empty()) {
		j["boot_token"] = s.boot_token;
	}
	return j;
}

bool ParseZoneStart(const json& body, ZoneStart& out, std::string& error)
{
	out = ZoneStart{};
	std::string reason = "boot";
	if (!GetString(body, "zone", 32, true, out.zone, error) || !GetU(body, "zone_id", false, out.zone_id, error) ||
		!GetU(body, "instance_id", false, out.instance_id, error) ||
		!GetBool(body, "is_static", out.is_static, error) || !GetString(body, "reason", 16, false, reason, error) ||
		!GetString(body, "admin", kMaxName, false, out.admin, error) ||
		!GetString(body, "boot_token", 36, false, out.boot_token, error)) {
		return false;
	}
	if (!ValidZoneName(out.zone)) {
		error = fmt::format("\"zone\" [{}] is not a zone short name", out.zone);
		return false;
	}
	if (!ParseStartReason(reason, out.reason)) {
		error = fmt::format("\"reason\" [{}] is not one of boot, gm_boot, move_in, takeover", reason);
		return false;
	}
	if (!out.boot_token.empty() && !ValidBootToken(out.boot_token)) {
		error = "\"boot_token\" is not a UUID";
		return false;
	}
	if (auto it = body.find("start_from"); it != body.end()) {
		out.start_from = *it;
	}
	return true;
}

// --- replies ---

json ReplyJson(const Reply& r)
{
	json j{{"op", r.op}, {"result", StatusName(r.status)}};
	if (!r.reason.empty()) {
		j["reason"] = r.reason;
	}
	if (!r.message.empty()) {
		j["message"] = r.message;
	}
	if (!r.zone.empty()) {
		j["zone"] = r.zone;
	}
	if (r.zone_id) {
		j["zone_id"] = r.zone_id;
	}
	if (r.instance_id) {
		j["instance_id"] = r.instance_id;
	}
	if (r.port) {
		j["port"] = r.port;
	}
	if (!r.data.is_null()) {
		j["data"] = r.data;
	}
	return j;
}

bool ParseReply(const json& body, Reply& out, std::string& error)
{
	out = Reply{};
	std::string result;
	if (!GetString(body, "op", kMaxName, true, out.op, error) || !GetString(body, "result", 16, true, result, error) ||
		!GetString(body, "reason", kMaxName, false, out.reason, error) ||
		!GetString(body, "message", 1024, false, out.message, error) ||
		!GetString(body, "zone", 32, false, out.zone, error) || !GetU(body, "zone_id", false, out.zone_id, error) ||
		!GetU(body, "instance_id", false, out.instance_id, error) || !GetU(body, "port", false, out.port, error)) {
		return false;
	}
	if (!ParseStatus(result, out.status)) {
		error = fmt::format("\"result\" [{}] is not ok, refused or failed", result);
		return false;
	}
	if (out.status != Status::Ok && out.reason.empty()) {
		error = "a refusal or failure without a \"reason\"";
		return false;
	}
	if (auto it = body.find("data"); it != body.end()) {
		out.data = *it;
	}
	return true;
}

// --- zone commands ---

json ZoneCommandJson(const std::string& o, const ZoneCommand& c)
{
	json j{{"op", o}, {"zone", c.zone}, {"zone_id", c.zone_id}, {"instance_id", c.instance_id}};
	if (o == op::kZoneStop) {
		j["kind"] = c.kind.empty() ? "shutdown" : c.kind;
	}
	if (o == op::kZonePause && c.deadline_ms) {
		j["deadline_ms"] = c.deadline_ms;
	}
	if ((o == op::kZoneHold || o == op::kZoneAbort) && c.epoch) {
		j["epoch"] = c.epoch;
	}
	return j;
}

bool ParseZoneCommand(const json& body, ZoneCommand& out, std::string& error)
{
	out = ZoneCommand{};
	if (!ParseZoneKey(body, out.zone, out.zone_id, out.instance_id, error) ||
		!GetString(body, "kind", 16, false, out.kind, error) ||
		!GetU(body, "deadline_ms", false, out.deadline_ms, error) || !GetU(body, "epoch", false, out.epoch, error)) {
		return false;
	}
	if (out.kind.empty()) {
		out.kind = "shutdown";
	}
	if (out.kind != "shutdown" && out.kind != "idle" && out.kind != "moved_out" && out.kind != "abandon") {
		error = fmt::format("\"kind\" [{}] is not one of shutdown, idle, moved_out, abandon", out.kind);
		return false;
	}
	return true;
}

// --- host commands ---

json HostCommandJson(const std::string& o, const HostCommand& c)
{
	json j{{"op", o}};
	if (o == op::kHostShutdown) {
		j["kind"] = c.kind.empty() ? "shutdown" : c.kind;
	}
	else if (o == op::kHostDrain) {
		j["deadline_s"] = c.deadline_s;
	}
	else if (o == op::kHostLogLevel) {
		j["category"] = c.category;
		j["level"]    = c.level;
	}
	return j;
}

bool ParseHostCommand(const std::string& o, const json& body, HostCommand& out, std::string& error)
{
	out = HostCommand{};
	if (o == op::kHostShutdown) {
		if (!GetString(body, "kind", 16, false, out.kind, error)) {
			return false;
		}
		if (out.kind.empty()) {
			out.kind = "shutdown";
		}
		if (out.kind != "shutdown" && out.kind != "abandon" && out.kind != "moved_out" && out.kind != "idle") {
			error = fmt::format("\"kind\" [{}] is not one of shutdown, idle, moved_out, abandon", out.kind);
			return false;
		}
		return true;
	}
	if (o == op::kHostDrain) {
		return GetU(body, "deadline_s", false, out.deadline_s, error);
	}
	if (o == op::kHostUndrain) {
		return true;
	}
	if (o == op::kHostLogLevel) {
		auto it = body.find("category");
		if (it == body.end() || it->is_null()) {
			error = "\"category\" is missing";
			return false;
		}
		if (it->is_number_unsigned() || it->is_number_integer()) {
			out.category = std::to_string(it->get<int64_t>());
		}
		else if (!GetString(body, "category", kMaxName, true, out.category, error)) {
			return false;
		}
		if (!GetInt(body, "level", out.level, error)) {
			return false;
		}
		if (out.level < 0 || out.level > 3) {
			error = fmt::format("\"level\" {} is not 0-3", out.level);
			return false;
		}
		return true;
	}
	error = fmt::format("[{}] is not a host command", o);
	return false;
}

// --- metrics ---

json MetricsJson(const HostMetrics& m)
{
	json zones = json::array();
	for (const auto& z : m.zones) {
		zones.push_back(ZoneJson(z));
	}
	return json{
		{"op", op::kMetrics},
		{"host", m.host},
		{"accepting", m.accepting},
		{"max_zones", m.max_zones},
		{"rss_kb", m.rss_kb},
		{"private_kb", m.private_kb},
		{"threads", m.threads},
		{"zones", std::move(zones)},
		{"drain_left_s", m.drain_left_s},
	};
}

bool ParseMetrics(const json& body, HostMetrics& out, std::string& error)
{
	out = HostMetrics{};
	return GetString(body, "host", kMaxName, false, out.host, error) &&
		GetBool(body, "accepting", out.accepting, error) && GetU(body, "max_zones", false, out.max_zones, error) &&
		GetU(body, "rss_kb", false, out.rss_kb, error) && GetU(body, "private_kb", false, out.private_kb, error) &&
		GetU(body, "threads", false, out.threads, error) && ParseZones(body, out.zones, error) &&
		GetU(body, "drain_left_s", false, out.drain_left_s, error);
}

// --- zone events ---

json ZoneEventJson(const ZoneEvent& e)
{
	json j{{"op", e.op}, {"zone", e.zone}, {"zone_id", e.zone_id}, {"instance_id", e.instance_id}};
	if (e.port) {
		j["port"] = e.port;
	}
	if (!e.kind.empty()) {
		j["kind"] = e.kind;
	}
	if (!e.reason.empty()) {
		j["reason"] = e.reason;
	}
	if (e.code) {
		j["code"] = e.code;
	}
	if (e.epoch) {
		j["epoch"] = e.epoch;
	}
	return j;
}

bool ParseZoneEvent(const json& body, ZoneEvent& out, std::string& error)
{
	out = ZoneEvent{};
	if (!GetString(body, "op", kMaxName, true, out.op, error)) {
		return false;
	}
	if (!IsZoneEvent(out.op)) {
		error = fmt::format("[{}] is not a zone event", out.op);
		return false;
	}
	return ParseZoneKey(body, out.zone, out.zone_id, out.instance_id, error) &&
		GetU(body, "port", false, out.port, error) && GetString(body, "kind", 32, false, out.kind, error) &&
		GetString(body, "reason", 1024, false, out.reason, error) && GetInt(body, "code", out.code, error) &&
		GetU(body, "epoch", false, out.epoch, error);
}

// --- the host's start check ---

std::string DecideStart(const StartCheck& c)
{
	if (c.shutting_down || c.draining) {
		return kRefusalDraining;
	}
	if (c.exists) {
		return kRefusalExists;
	}
	if (c.zones >= c.max_zones) {
		return kRefusalFull;
	}
	if (c.free_ports == 0) {
		return kRefusalNoPort;
	}
	return "";
}

// --- world's host list ---

double ZoneWeight(uint32_t players, uint32_t npcs, double tick_p95_ms)
{
	return 1.0 + players / 10.0 + npcs / 200.0 + std::max(0.0, tick_p95_ms) / 5.0;
}

namespace {

bool SameZone(const HostZone& z, uint32_t zone_id, uint32_t instance_id, const std::string& zone)
{
	if (z.instance_id != instance_id) {
		return false;
	}
	if (zone_id != 0 && z.zone_id != 0) {
		return z.zone_id == zone_id;
	}
	return !zone.empty() && z.zone == zone;
}

} // namespace

HostEntry* HostList::FindConnMut(uint64_t conn)
{
	auto it = m_hosts.find(conn);
	return it == m_hosts.end() ? nullptr : &it->second;
}

const HostEntry* HostList::FindConn(uint64_t conn) const
{
	auto it = m_hosts.find(conn);
	return it == m_hosts.end() ? nullptr : &it->second;
}

const HostEntry* HostList::Find(const std::string& name) const
{
	for (const auto& [conn, h] : m_hosts) {
		if (h.hello.host == name) {
			return &h;
		}
	}
	return nullptr;
}

void HostList::Hello(uint64_t conn, const HostHello& hello, uint64_t now_ms, uint64_t* replaced)
{
	if (replaced) {
		*replaced = 0;
	}
	for (auto it = m_hosts.begin(); it != m_hosts.end();) {
		if (it->first != conn && it->second.hello.host == hello.host) {
			if (replaced) {
				*replaced = it->first;
			}
			it = m_hosts.erase(it);
		}
		else {
			++it;
		}
	}
	auto& h        = m_hosts[conn];
	h.conn         = conn;
	h.hello        = hello;
	h.zones        = hello.zones;
	h.accepting    = hello.accepting;
	h.last_seen_ms = now_ms;
}

std::vector<Boot> HostList::Gone(uint64_t conn)
{
	m_hosts.erase(conn);
	std::vector<Boot> failed;
	for (auto it = m_boots.begin(); it != m_boots.end();) {
		if (it->conn == conn) {
			failed.push_back(*it);
			it = m_boots.erase(it);
		}
		else {
			++it;
		}
	}
	return failed;
}

void HostList::Metrics(uint64_t conn, const HostMetrics& m, uint64_t now_ms)
{
	auto* h = FindConnMut(conn);
	if (!h) {
		return;
	}
	// world's player counts (SetPlayers) are kept across the refresh: the host does not count players
	std::vector<HostZone> zones = m.zones;
	for (auto& z : zones) {
		for (const auto& old : h->zones) {
			if (SameZone(old, z.zone_id, z.instance_id, z.zone) && z.players == 0) {
				z.players = old.players;
			}
		}
	}
	h->zones        = std::move(zones);
	h->accepting    = m.accepting;
	h->rss_kb       = m.rss_kb;
	h->private_kb   = m.private_kb;
	h->threads      = m.threads;
	h->last_seen_ms = now_ms;
	if (m.max_zones) {
		h->hello.max_zones = m.max_zones;
	}
}

void HostList::Event(uint64_t conn, const ZoneEvent& e, uint64_t now_ms)
{
	auto* h = FindConnMut(conn);
	if (!h) {
		return;
	}
	h->last_seen_ms = now_ms;
	auto it = std::find_if(h->zones.begin(), h->zones.end(), [&](const HostZone& z) {
		return SameZone(z, e.zone_id, e.instance_id, e.zone);
	});
	if (e.op == op::kZoneStarted) {
		if (it == h->zones.end()) {
			HostZone z;
			z.zone        = e.zone;
			z.zone_id     = e.zone_id;
			z.instance_id = e.instance_id;
			h->zones.push_back(z);
			it = std::prev(h->zones.end());
		}
		it->port  = e.port;
		it->state = "running";
		if (it->zone_id == 0) {
			it->zone_id = e.zone_id;
		}
	}
	else if ((e.op == op::kZoneStopped || e.op == op::kZoneBootFailed) && it != h->zones.end()) {
		h->zones.erase(it);
	}
}

void HostList::SetAccepting(uint64_t conn, bool accepting)
{
	if (auto* h = FindConnMut(conn)) {
		h->accepting = accepting;
	}
}

void HostList::SetPlayers(const std::string& host, uint32_t zone_id, uint32_t instance_id, uint32_t players)
{
	for (auto& [conn, h] : m_hosts) {
		if (h.hello.host != host) {
			continue;
		}
		for (auto& z : h.zones) {
			if (z.zone_id == zone_id && z.instance_id == instance_id) {
				z.players = players;
			}
		}
	}
}

uint32_t HostList::PendingOn(uint64_t conn) const
{
	uint32_t n = 0;
	for (const auto& b : m_boots) {
		if (b.conn != conn) {
			continue;
		}
		// an answered boot's zone is in the host's list once its zone.started came: not counted twice
		const auto* h = FindConn(conn);
		const bool listed = h && std::any_of(h->zones.begin(), h->zones.end(), [&](const HostZone& z) {
			return SameZone(z, b.zone_id, b.instance_id, b.zone);
		});
		if (!listed) {
			++n;
		}
	}
	return n;
}

uint32_t HostList::FreeSlots(const HostEntry& h) const
{
	const uint64_t used = h.zones.size() + PendingOn(h.conn);
	return used >= h.hello.max_zones ? 0 : static_cast<uint32_t>(h.hello.max_zones - used);
}

uint32_t HostList::FreePorts(const HostEntry& h) const
{
	// the block's first port is the resume endpoint's (zone-hosts.md 4.9)
	const uint32_t zone_ports = h.hello.port_high > h.hello.port_low ? h.hello.port_high - h.hello.port_low : 0;
	const uint64_t used       = h.zones.size() + PendingOn(h.conn);
	return used >= zone_ports ? 0 : static_cast<uint32_t>(zone_ports - used);
}

double HostList::Load(const HostEntry& h) const
{
	double load = 0;
	for (const auto& z : h.zones) {
		load += ZoneWeight(z.players, 0, 0);
	}
	return load + PendingOn(h.conn); // a zone on its way weighs 1
}

bool HostList::IsIsolation(const HostEntry& h) const
{
	return h.hello.isolation || std::find(m_isolation.begin(), m_isolation.end(), h.hello.host) != m_isolation.end();
}

bool HostList::IsPreferred(const HostEntry& h) const
{
	return std::find(m_preferred.begin(), m_preferred.end(), h.hello.host) != m_preferred.end();
}

uint32_t HostList::Reserved(const HostEntry& h) const
{
	const auto it = m_reserved.find(h.hello.host);
	return it == m_reserved.end() ? 0u : it->second;
}

const HostEntry* HostList::Choose(const std::string& preferred, const std::string& build, bool only_preferred) const
{
	const auto usable = [this](const HostEntry& h) {
		const uint32_t keep = Reserved(h); // H5-8: the room a rolling restart's moves need
		return h.accepting && FreeSlots(h) > keep && FreePorts(h) > keep;
	};
	if (!preferred.empty()) {
		// an isolation host only for the zone placement isolates there (only_preferred): never another zone's
		if (const auto* h = Find(preferred); h && usable(*h) && (only_preferred || !IsIsolation(*h))) {
			return h;
		}
	}
	if (only_preferred) {
		return nullptr;
	}
	const HostEntry* best = nullptr;
	for (const auto& [conn, h] : m_hosts) {
		if (!usable(h) || IsIsolation(h)) {
			continue;
		}
		if (!best) {
			best = &h;
			continue;
		}
		if (!build.empty() || !m_preferred.empty()) {
			// H5-8: without a build, the hosts of the preferred release (a rolling restart's new hosts) first
			const bool a = build.empty() ? IsPreferred(h) : h.hello.build == build;
			const bool b = build.empty() ? IsPreferred(*best) : best->hello.build == build;
			if (a != b) {
				if (a) {
					best = &h;
				}
				continue;
			}
		}
		const double la = Load(h), lb = Load(*best);
		if (la < lb - 1e-9) {
			best = &h;
			continue;
		}
		if (std::fabs(la - lb) <= 1e-9) {
			const uint32_t fa = FreeSlots(h), fb = FreeSlots(*best);
			if (fa > fb || (fa == fb && h.hello.host < best->hello.host)) {
				best = &h;
			}
		}
	}
	return best;
}

const Boot* HostList::Booting(uint32_t zone_id, uint32_t instance_id, uint64_t now_ms) const
{
	for (const auto& b : m_boots) {
		if (b.zone_id == zone_id && b.instance_id == instance_id && now_ms < b.started_ms + kBootKeepMs) {
			return &b;
		}
	}
	return nullptr;
}

const Boot* HostList::FindBoot(uint32_t boot_id) const
{
	for (const auto& b : m_boots) {
		if (b.id == boot_id) {
			return &b;
		}
	}
	return nullptr;
}

const Boot& HostList::StartBoot(const HostEntry& host, const ZoneStart& start, uint64_t now_ms)
{
	// a boot of the same zone that expired is replaced
	m_boots.erase(
		std::remove_if(m_boots.begin(), m_boots.end(), [&](const Boot& b) {
			return b.zone_id == start.zone_id && b.instance_id == start.instance_id;
		}),
		m_boots.end()
	);
	Boot b;
	b.id          = kBootIdBit | (m_next_boot++ & ~kBootIdBit);
	if (b.id == kBootIdBit) { // wrapped to 0
		b.id = kBootIdBit | (m_next_boot++ & ~kBootIdBit);
	}
	b.zone_id     = start.zone_id;
	b.instance_id = start.instance_id;
	b.zone        = start.zone;
	b.host        = host.hello.host;
	b.conn        = host.conn;
	b.request_id  = m_next_request++;
	if (m_next_request == 0) {
		m_next_request = 1;
	}
	b.started_ms  = now_ms;
	b.reason      = start.reason;
	b.admin       = start.admin;
	b.is_static   = start.is_static;
	b.boot_token  = start.boot_token;
	m_boots.push_back(b);
	return m_boots.back();
}

std::optional<Boot> HostList::Answer(uint64_t conn, uint32_t request_id, const Reply& reply)
{
	for (auto it = m_boots.begin(); it != m_boots.end(); ++it) {
		if (it->conn != conn || it->request_id != request_id) {
			continue;
		}
		if (reply.status == Status::Ok) {
			it->answered = true;
			it->exists   = false;
			return std::nullopt;
		}
		if (reply.reason == kRefusalExists) {
			it->answered = true;
			it->exists   = true;
			return std::nullopt;
		}
		Boot b = *it;
		m_boots.erase(it);
		return b;
	}
	return std::nullopt;
}

std::optional<Boot> HostList::ZoneEnded(
	uint64_t conn, uint32_t zone_id, uint32_t instance_id, const std::string& zone, uint64_t now_ms, bool& retry
)
{
	retry = false;
	for (auto it = m_boots.begin(); it != m_boots.end(); ++it) {
		if (it->conn != conn || it->instance_id != instance_id || !it->answered) {
			continue;
		}
		if (!((zone_id != 0 && it->zone_id == zone_id) || (!zone.empty() && it->zone == zone))) {
			continue;
		}
		if (it->exists && it->retries < kBootRetries) {
			it->answered   = false;
			it->exists     = false;
			it->started_ms = now_ms;
			it->request_id = m_next_request++;
			if (m_next_request == 0) {
				m_next_request = 1;
			}
			++it->retries;
			retry = true;
			return *it;
		}
		Boot b = *it;
		m_boots.erase(it);
		return b;
	}
	return std::nullopt;
}

std::optional<Boot> HostList::ZoneUp(uint32_t zone_id, uint32_t instance_id)
{
	for (auto it = m_boots.begin(); it != m_boots.end(); ++it) {
		if (it->zone_id == zone_id && it->instance_id == instance_id) {
			Boot b = *it;
			m_boots.erase(it);
			return b;
		}
	}
	return std::nullopt;
}

std::optional<Boot> HostList::BootFailed(uint64_t conn, uint32_t zone_id, uint32_t instance_id, const std::string& zone)
{
	for (auto it = m_boots.begin(); it != m_boots.end(); ++it) {
		if (it->conn != conn || it->instance_id != instance_id) {
			continue;
		}
		if ((zone_id != 0 && it->zone_id == zone_id) || (!zone.empty() && it->zone == zone)) {
			Boot b = *it;
			m_boots.erase(it);
			return b;
		}
	}
	return std::nullopt;
}

std::vector<Boot> HostList::Expire(uint64_t now_ms)
{
	std::vector<Boot> out;
	for (auto it = m_boots.begin(); it != m_boots.end();) {
		if (now_ms >= it->started_ms + kBootKeepMs) {
			out.push_back(*it);
			it = m_boots.erase(it);
		}
		else {
			++it;
		}
	}
	return out;
}

// --- routing ---

ZoneStart StartOf(const Boot& b)
{
	ZoneStart s;
	s.zone        = b.zone;
	s.zone_id     = b.zone_id;
	s.instance_id = b.instance_id;
	s.is_static   = b.is_static;
	s.reason      = b.reason;
	s.admin       = b.admin;
	s.boot_token  = b.boot_token;
	return s;
}

} // namespace hs::hosts
