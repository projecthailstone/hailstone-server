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
#include "common/hs_cluster.h"
#include "common/server_reload_types.h"

#include "common/hs_control_protocol.h"
#include "common/hs_world_leader.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <limits>

namespace hs::cluster {

using nlohmann::json;

namespace {

void PutU16(std::string& out, size_t at, uint16_t v)
{
	out[at]     = static_cast<char>(v & 0xff);
	out[at + 1] = static_cast<char>((v >> 8) & 0xff);
}

void PutU32(std::string& out, size_t at, uint32_t v)
{
	for (int i = 0; i < 4; ++i) {
		out[at + i] = static_cast<char>((v >> (8 * i)) & 0xff);
	}
}

uint16_t GetU16(const unsigned char* p)
{
	return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t GetU32(const unsigned char* p)
{
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
		(static_cast<uint32_t>(p[3]) << 24);
}

// An unsigned integer field. Missing: `required` decides; present but not an unsigned integer within `max`: an error.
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

bool GetString(const json& body, const char* key, size_t max, std::string& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_string()) {
		error = fmt::format("\"{}\" is not a string", key);
		return false;
	}
	out = it->get<std::string>();
	if (out.size() > max) {
		out.resize(max);
	}
	return true;
}

json ClockJson(const EqClock& c)
{
	return json{
		{"hour", c.hour}, {"minute", c.minute}, {"day", c.day}, {"month", c.month}, {"year", c.year},
		{"start_realtime", c.realtime},
	};
}

bool ParseClock(const json& j, EqClock& out, std::string& error)
{
	if (!j.is_object()) {
		error = "\"eq_clock\" is not an object";
		return false;
	}
	if (!GetU(j, "hour", true, out.hour, error) || !GetU(j, "minute", true, out.minute, error) ||
		!GetU(j, "day", true, out.day, error) || !GetU(j, "month", true, out.month, error) ||
		!GetU(j, "year", true, out.year, error)) {
		error = "eq_clock: " + error;
		return false;
	}
	auto it = j.find("start_realtime");
	if (it == j.end() || !it->is_number_integer()) {
		error = "eq_clock: \"start_realtime\" is not an integer";
		return false;
	}
	out.realtime = it->get<int64_t>();
	return true;
}

json PartiesJson(const std::vector<ResyncParty>& parties)
{
	json a = json::array();
	for (const auto& p : parties) {
		a.push_back(json{
			{"id", p.id}, {"leader_char_id", p.leader_char_id}, {"leader_name", p.leader_name}, {"members", p.members},
		});
	}
	return a;
}

bool ParseParties(const json& body, const char* key, size_t max_members, std::vector<ResyncParty>& out,
	std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_array()) {
		error = fmt::format("\"{}\" is not an array", key);
		return false;
	}
	if (it->size() > kMaxResyncParties) {
		error = fmt::format("\"{}\" has {} entries, over {}", key, it->size(), kMaxResyncParties);
		return false;
	}
	for (const auto& e : *it) {
		if (!e.is_object()) {
			error = fmt::format("an entry of \"{}\" is not an object", key);
			return false;
		}
		ResyncParty p;
		if (!GetU(e, "id", true, p.id, error) || !GetU(e, "leader_char_id", false, p.leader_char_id, error) ||
			!GetString(e, "leader_name", 64, p.leader_name, error)) {
			error = fmt::format("{}: {}", key, error);
			return false;
		}
		if (p.id == 0) {
			error = fmt::format("{}: an id of 0", key);
			return false;
		}
		auto m = e.find("members");
		if (m != e.end() && !m->is_null()) {
			if (!m->is_array() || m->size() > max_members) {
				error = fmt::format("{} {}: \"members\" is not an array of at most {}", key, p.id, max_members);
				return false;
			}
			for (const auto& id : *m) {
				if (!id.is_number_integer() || id.get<int64_t>() < 0 ||
					id.get<uint64_t>() > std::numeric_limits<uint32_t>::max()) {
					error = fmt::format("{} {}: a member that is not a character id", key, p.id);
					return false;
				}
				p.members.push_back(id.get<uint32_t>());
			}
		}
		out.push_back(std::move(p));
	}
	return true;
}

} // namespace

// --- The envelope ---

bool Encode(const Envelope& e, std::string& out, std::string* error)
{
	if (e.json.size() > kMaxJson) {
		if (error) {
			*error = fmt::format("the JSON is {} bytes, over the {} limit", e.json.size(), kMaxJson);
		}
		return false;
	}
	out.assign(kHeaderSize, '\0');
	PutU32(out, 0, kMagic);
	PutU16(out, 4, kFormat);
	PutU16(out, 6, e.status);
	PutU32(out, 8, e.request_id);
	PutU32(out, 12, static_cast<uint32_t>(e.json.size()));
	out += e.json;
	return true;
}

bool EncodeBody(const json& body, std::string& out, std::string* error)
{
	Envelope e;
	e.json = hs::control::protocol::Dump(body);
	return Encode(e, out, error);
}

bool Decode(const void* data, size_t size, Envelope& out, json& body, std::string& op, std::string& error)
{
	const auto* p = static_cast<const unsigned char*>(data);
	if (!p || size < kHeaderSize) {
		error = fmt::format("{} bytes, shorter than the {}-byte header", size, kHeaderSize);
		return false;
	}
	if (GetU32(p) != kMagic) {
		error = fmt::format("bad magic {:#010x}", GetU32(p));
		return false;
	}
	if (GetU16(p + 4) != kFormat) {
		error = fmt::format("format {} (this build reads {})", GetU16(p + 4), kFormat);
		return false;
	}
	const uint32_t len = GetU32(p + 12);
	if (len > kMaxJson) {
		error = fmt::format("JSON of {} bytes, over the {} limit", len, kMaxJson);
		return false;
	}
	if (size != kHeaderSize + len) {
		error = fmt::format("{} bytes, but the header says {}", size, kHeaderSize + len);
		return false;
	}
	out.status     = GetU16(p + 6);
	out.request_id = GetU32(p + 8);
	out.json.assign(reinterpret_cast<const char*>(p + kHeaderSize), len);

	body = json::parse(out.json, nullptr, false);
	if (body.is_discarded()) {
		error = "the JSON does not parse";
		return false;
	}
	if (!body.is_object()) {
		error = "the JSON is not an object";
		return false;
	}
	auto it = body.find("op");
	if (it == body.end() || !it->is_string() || it->get<std::string>().empty()) {
		error = "the object has no \"op\" string";
		return false;
	}
	op = it->get<std::string>();
	return true;
}

// --- world.hello ---

json HelloJson(const WorldHello& h)
{
	return json{
		{"op", op::kWorldHello},
		{"world_epoch", h.world_epoch},
		{"holder_id", h.holder_id},
		{"build", h.build},
		{"warm", h.warm},
		{"zone_server_id", h.zone_server_id},
		{"resume_metrics", h.resume_metrics},
		{"logs_reload_receipts", h.logs_reload_receipts},
	};
}

bool ParseHello(const json& body, WorldHello& out, std::string& error)
{
	out = WorldHello{};
	return GetU(body, "world_epoch", true, out.world_epoch, error) &&
		GetString(body, "holder_id", 64, out.holder_id, error) && GetString(body, "build", 64, out.build, error) &&
		GetBool(body, "warm", out.warm, error) && GetU(body, "zone_server_id", false, out.zone_server_id, error) &&
		GetBool(body, "resume_metrics", out.resume_metrics, error) &&
		GetBool(body, "logs_reload_receipts", out.logs_reload_receipts, error);
}

json ReloadResultJson(const ReloadResult& result)
{
	return json{{"op", op::kReloadResult}, {"world_epoch", result.world_epoch},
	            {"zone_server_id", result.zone_server_id}, {"type", result.type},
	            {"succeeded", result.succeeded}, {"generations", result.generations}};
}

bool ParseReloadResult(const json& body, uint64_t expected_epoch, uint32_t expected_zone_server_id,
	                   ReloadResult& out, std::string& error)
{
	out = ReloadResult{};
	if (!body.is_object() || body.size() != 6 || !body.contains("op") || !body.contains("succeeded") ||
	    body.at("op") != op::kReloadResult || expected_epoch == 0 || expected_zone_server_id == 0 ||
	    !GetU(body, "world_epoch", true, out.world_epoch, error) ||
	    !GetU(body, "zone_server_id", true, out.zone_server_id, error) ||
	    !GetU(body, "type", true, out.type, error) || !GetBool(body, "succeeded", out.succeeded, error)) {
		if (error.empty()) error = "reload result fields are invalid";
		return false;
	}
	if (out.world_epoch != expected_epoch || out.zone_server_id != expected_zone_server_id ||
	    out.type == 0 || out.type >= 64) {
		error = "reload result does not match this world epoch, zone server, or reload type";
		return false;
	}
	const auto it = body.find("generations");
	if (it == body.end() || !it->is_array() || it->empty() || it->size() > 4096) {
		error = "reload result generations are invalid";
		return false;
	}
	uint64_t previous = 0;
	for (const auto& generation : *it) {
		if (!generation.is_number_unsigned() || generation.get<uint64_t>() == 0 || generation.get<uint64_t>() <= previous) {
			error = "reload result generations must be strictly increasing positive integers";
			return false;
		}
		previous = generation.get<uint64_t>();
		out.generations.push_back(previous);
	}
	return true;
}

const char* ReloadStateName(ReloadState state)
{
	switch (state) {
		case ReloadState::Pending:   return "pending";
		case ReloadState::Succeeded: return "succeeded";
		case ReloadState::Failed:    return "failed";
		case ReloadState::Unknown:   return "unknown";
	}
	return "unknown";
}

bool ReloadBook::Begin(uint64_t world_epoch, uint64_t generation, uint32_t type, bool world_succeeded,
	                   const std::vector<uint32_t>& reporting_peers, const std::vector<uint32_t>& untracked_peers,
	                   uint64_t now_ms)
{
	if (!world_epoch || !generation || !type || entries_.contains(generation)) return false;
	ReloadStatus status;
	status.world_epoch = world_epoch;
	status.generation = generation;
	status.type = type;
	status.world_succeeded = world_succeeded;
	status.started_ms = now_ms;
	status.timeout_ms = kReceiptTimeoutMs +
		((reporting_peers.size() + untracked_peers.size() + 9) / 10) * 1000;
	for (const auto id : reporting_peers) {
		if (!id || status.zones.contains(id)) return false;
		status.zones.emplace(id, ReloadZoneStatus{id, ReloadState::Pending});
	}
	for (const auto id : untracked_peers) {
		if (!id || status.zones.contains(id)) return false;
		status.zones.emplace(id, ReloadZoneStatus{id, ReloadState::Unknown});
	}
	entries_.emplace(generation, std::move(status));
	while (entries_.size() > kMaxEntries) entries_.erase(entries_.begin());
	return true;
}

bool ReloadBook::Report(uint64_t world_epoch, uint32_t zone_server_id, uint32_t type, uint64_t generation, bool succeeded)
{
	auto it = entries_.find(generation);
	if (it == entries_.end() || it->second.world_epoch != world_epoch || it->second.type != type) return false;
	auto zone = it->second.zones.find(zone_server_id);
	if (zone == it->second.zones.end() || zone->second.state != ReloadState::Pending) return false;
	zone->second.state = succeeded ? ReloadState::Succeeded : ReloadState::Failed;
	return true;
}

void ReloadBook::Gone(uint32_t zone_server_id)
{
	for (auto& [generation, status] : entries_) {
		auto it = status.zones.find(zone_server_id);
		if (it != status.zones.end() && it->second.state == ReloadState::Pending) {
			it->second.state = ReloadState::Unknown;
		}
	}
}

std::optional<ReloadStatus> ReloadBook::Status(uint64_t generation, uint64_t now_ms)
{
	auto it = entries_.find(generation);
	if (it == entries_.end()) return std::nullopt;
	auto status = it->second;
	if (now_ms >= status.started_ms && now_ms - status.started_ms >= status.timeout_ms) {
		for (auto& [id, zone] : status.zones) {
			if (zone.state == ReloadState::Pending) zone.state = ReloadState::Unknown;
		}
	}
	return status;
}

nlohmann::json ReloadBook::StatusJson(uint64_t generation, uint64_t now_ms)
{
	const auto status = Status(generation, now_ms);
	if (!status) return json{{"found", false}, {"generation", generation}, {"outcome", "unknown"}};
	bool failed = !status->world_succeeded;
	bool pending = false;
	bool unknown = false;
	json zones = json::array();
	for (const auto& [id, zone] : status->zones) {
		failed |= zone.state == ReloadState::Failed;
		pending |= zone.state == ReloadState::Pending;
		unknown |= zone.state == ReloadState::Unknown;
		zones.push_back({{"zone_server_id", id}, {"outcome", ReloadStateName(zone.state)}});
	}
	const auto outcome = failed ? "failed" : pending ? "pending" : unknown ? "unknown" : "succeeded";
	json result{{"found", true}, {"world_epoch", status->world_epoch}, {"generation", status->generation},
	            {"type", status->type}, {"world_outcome", status->world_succeeded ? "succeeded" : "failed"},
	            {"outcome", outcome}, {"settled", !pending}, {"timeout_ms", status->timeout_ms}, {"zones", zones}};
	if (status->type == static_cast<uint32_t>(ServerReload::Type::Logs)) {
		// The legacy log loaders return void; a receipt proves handler completion, not successful DB reads.
		result["verification"] = "handler_returned";
	}
	return result;
}

void EpochRecord::Seed(uint64_t epoch)
{
	auto cur = m_highest.load();
	while (epoch > cur && !m_highest.compare_exchange_weak(cur, epoch)) {
	}
}

EpochRecord::Verdict EpochRecord::Offer(uint64_t epoch)
{
	Verdict v;
	auto    cur = m_highest.load();
	for (;;) {
		if (epoch == 0) {
			v.accept  = cur == 0;
			v.highest = cur;
			if (!v.accept) {
				v.reason = fmt::format("the world has no epoch yet, and this host has seen world_epoch {}", cur);
			}
			return v;
		}
		if (epoch < cur) {
			v.highest = cur;
			v.reason  = fmt::format("world_epoch {} is lower than {}, the highest this host has seen", epoch, cur);
			return v;
		}
		if (epoch == cur || m_highest.compare_exchange_weak(cur, epoch)) {
			v.accept  = true;
			v.raised  = epoch != cur;
			v.highest = epoch;
			return v;
		}
	}
}

EpochRecord& ProcessEpochRecord()
{
	static EpochRecord record; // one per process: every zone's world link of a host shares it
	return record;
}

std::string ReadWorldEpochSql()
{
	return "SELECT `value` FROM `hs_counters` WHERE `name` = 'world_epoch'";
}

// --- The handover hold ---

void HandoverHold::Begin(uint64_t now_ms, uint64_t hold_ms)
{
	if (hold_ms == 0 || hold_ms > kHandoverHoldMs) {
		hold_ms = kHandoverHoldMs;
	}
	if (!m_holding) {
		m_held.clear();
		m_bytes   = 0;
		m_dropped = 0;
	}
	m_holding  = true;
	m_deadline = now_ms + hold_ms;
}

HandoverHold::Add HandoverHold::Hold(uint16_t opcode, const void* data, size_t size)
{
	if (!m_holding) {
		return Add::NotHolding;
	}
	if (m_bytes + size > kHoldMaxBytes) {
		++m_dropped;
		return Add::Full;
	}
	Held h;
	h.opcode = opcode;
	if (data && size) {
		h.data.assign(static_cast<const char*>(data), size);
	}
	m_bytes += size;
	m_held.push_back(std::move(h));
	return Add::Held;
}

std::vector<HandoverHold::Held> HandoverHold::Release()
{
	std::vector<Held> out;
	out.swap(m_held);
	m_holding = false;
	m_bytes   = 0;
	return out;
}

size_t HandoverHold::Expire(uint64_t now_ms)
{
	if (!m_holding || now_ms < m_deadline) {
		return 0;
	}
	const auto n = m_held.size();
	m_held.clear();
	m_bytes   = 0;
	m_holding = false;
	return n;
}

json HandoverJson(uint64_t world_epoch, const std::string& holder_id, uint64_t hold_ms)
{
	return json{
		{"op", op::kWorldHandover}, {"world_epoch", world_epoch}, {"holder_id", holder_id}, {"hold_ms", hold_ms},
	};
}

uint64_t HandoverHoldMs(const json& body)
{
	uint64_t    v = kHandoverHoldMs;
	std::string error;
	if (!GetUnsigned(body, "hold_ms", kHandoverHoldMs, false, v, error) || v == 0) {
		return kHandoverHoldMs;
	}
	return v;
}

// --- zone.resync ---

json ResyncJson(const ZoneResync& r)
{
	json players = json::array();
	for (const auto& p : r.players) {
		players.push_back(json{
			{"char_id", p.char_id}, {"account_id", p.account_id}, {"lsid", p.lsid}, {"group_id", p.group_id},
			{"raid_id", p.raid_id}, {"guild_id", p.guild_id}, {"trader", p.trader}, {"buyer", p.buyer},
			{"lfp", p.lfp}, {"afk", p.afk},
		});
	}
	json j{
		{"op", op::kZoneResync},
		{"zone_id", r.zone_id},
		{"instance_id", r.instance_id},
		{"holder_id", r.holder_id},
		{"holder_epoch", r.holder_epoch},
		{"world_epoch", r.world_epoch},
		{"zone_server_id", r.zone_server_id},
		{"players", players},
		{"groups", PartiesJson(r.groups)},
		{"raids", PartiesJson(r.raids)},
		{"group_id_range", json{{"next", r.group_id_next}, {"last", r.group_id_last}}},
	};
	if (r.eq_clock) {
		j["eq_clock"] = ClockJson(*r.eq_clock);
	}
	if (!r.takes.empty()) {
		j["takes"] = r.takes;
	}
	return j;
}

bool ParseResync(const json& body, ZoneResync& out, std::string& error)
{
	out = ZoneResync{};
	if (!GetU(body, "zone_id", true, out.zone_id, error) || !GetU(body, "instance_id", false, out.instance_id, error) ||
		!GetString(body, "holder_id", 64, out.holder_id, error) ||
		!GetU(body, "holder_epoch", false, out.holder_epoch, error) ||
		!GetU(body, "world_epoch", false, out.world_epoch, error) ||
		!GetU(body, "zone_server_id", false, out.zone_server_id, error)) {
		return false;
	}
	if (out.zone_id == 0) {
		error = "\"zone_id\" is 0";
		return false;
	}
	auto c = body.find("eq_clock");
	if (c != body.end() && !c->is_null()) {
		EqClock clock;
		if (!ParseClock(*c, clock, error)) {
			return false;
		}
		out.eq_clock = clock;
	}
	auto ps = body.find("players");
	if (ps != body.end() && !ps->is_null()) {
		if (!ps->is_array()) {
			error = "\"players\" is not an array";
			return false;
		}
		if (ps->size() > kMaxResyncPlayers) {
			error = fmt::format("\"players\" has {} entries, over {}", ps->size(), kMaxResyncPlayers);
			return false;
		}
		for (const auto& e : *ps) {
			if (!e.is_object()) {
				error = "an entry of \"players\" is not an object";
				return false;
			}
			ResyncPlayer p;
			if (!GetU(e, "char_id", true, p.char_id, error) || !GetU(e, "account_id", false, p.account_id, error) ||
				!GetU(e, "lsid", false, p.lsid, error) || !GetU(e, "group_id", false, p.group_id, error) ||
				!GetU(e, "raid_id", false, p.raid_id, error) || !GetU(e, "guild_id", false, p.guild_id, error) ||
				!GetBool(e, "trader", p.trader, error) || !GetBool(e, "buyer", p.buyer, error) ||
				!GetBool(e, "lfp", p.lfp, error) || !GetU(e, "afk", false, p.afk, error)) {
				error = "players: " + error;
				return false;
			}
			if (p.char_id == 0) {
				error = "players: a char_id of 0";
				return false;
			}
			out.players.push_back(p);
		}
	}
	if (!ParseParties(body, "groups", kMaxGroupMembers, out.groups, error) ||
		!ParseParties(body, "raids", kMaxRaidMembers, out.raids, error)) {
		return false;
	}
	auto g = body.find("group_id_range");
	if (g != body.end() && g->is_object()) {
		if (!GetU(*g, "next", false, out.group_id_next, error) || !GetU(*g, "last", false, out.group_id_last, error)) {
			error = "group_id_range: " + error;
			return false;
		}
	}
	auto t = body.find("takes");
	if (t != body.end() && !t->is_null()) {
		if (!t->is_array() || t->size() > kMaxResyncTakes) {
			error = "\"takes\" is not an array of at most 32 op names";
			return false;
		}
		for (const auto& e : *t) {
			if (!e.is_string() || e.get_ref<const std::string&>().empty() || e.get_ref<const std::string&>().size() > 64) {
				error = "\"takes\" has an entry that is not an op name";
				return false;
			}
			out.takes.push_back(e.get<std::string>());
		}
	}
	return true;
}

json ResyncDoneJson(const ResyncDone& d)
{
	return json{
		{"op", op::kResyncDone},
		{"world_epoch", d.world_epoch},
		{"zone_server_id", d.zone_server_id},
		{"clock_adopted", d.clock_adopted},
	};
}

bool ParseResyncDone(const json& body, ResyncDone& out, std::string& error)
{
	out = ResyncDone{};
	return GetU(body, "world_epoch", false, out.world_epoch, error) &&
		GetU(body, "zone_server_id", false, out.zone_server_id, error) &&
		GetBool(body, "clock_adopted", out.clock_adopted, error);
}

// --- The resync wait ---

void ResyncWait::Start(uint64_t now_ms)
{
	if (m_started) {
		return;
	}
	m_started = true;
	m_start   = now_ms;
}

void ResyncWait::Resynced(uint32_t zone_server_id)
{
	m_resynced.insert(zone_server_id);
}

void ResyncWait::Gone(uint32_t zone_server_id)
{
	m_resynced.erase(zone_server_id);
}

std::vector<uint32_t> ResyncWait::Missing(const std::vector<uint32_t>& expected) const
{
	std::vector<uint32_t> out;
	for (auto id : expected) {
		if (!m_resynced.count(id)) {
			out.push_back(id);
		}
	}
	return out;
}

bool ResyncWait::Due(uint64_t now_ms, const std::vector<uint32_t>& expected) const
{
	if (!m_started || m_over) {
		return false;
	}
	const auto elapsed = now_ms >= m_start ? now_ms - m_start : 0;
	if (elapsed >= m_timing.max_ms) {
		return true;
	}
	return elapsed >= m_timing.min_ms && Missing(expected).empty();
}

bool ClockVote::Add(uint64_t key, const EqClock& clock)
{
	if (!m_keys.insert(key).second) {
		return false;
	}
	++m_votes;
	for (auto& [c, n] : m_counts) {
		if (c == clock) {
			++n;
			return true;
		}
	}
	m_counts.emplace_back(clock, 1);
	return true;
}

std::optional<EqClock> ClockVote::Winner() const
{
	const std::pair<EqClock, size_t>* best = nullptr;
	for (const auto& e : m_counts) {
		if (!best || e.second > best->second) {
			best = &e;
		}
	}
	if (!best) {
		return std::nullopt;
	}
	return best->first;
}

std::vector<uint32_t> GuildOnlineIds(const std::vector<ZoneResync>& resyncs)
{
	std::set<uint32_t> ids;
	for (const auto& r : resyncs) {
		for (const auto& p : r.players) {
			if (p.guild_id != 0 && p.char_id != 0) {
				ids.insert(p.char_id);
			}
		}
	}
	return {ids.begin(), ids.end()};
}

std::string GuildOnlineSql(const std::vector<uint32_t>& char_ids)
{
	if (char_ids.empty()) {
		return {};
	}
	return fmt::format(
		"UPDATE `guild_members` SET `online` = 1 WHERE `online` = 0 AND `char_id` IN ({})", fmt::join(char_ids, ", "));
}

// --- world.handover ---

std::string StandbySql(const std::string& self)
{
	std::string escaped;
	for (char c : self) { // holder ids are checked by world (letters, digits, - _ .); quotes are doubled all the same
		escaped += c;
		if (c == '\'') {
			escaped += c;
		}
		if (c == '\\') {
			escaped += c;
		}
	}
	return fmt::format(
		"SELECT `holder_id`, TIMESTAMPDIFF(MICROSECOND, `heartbeat_at`, NOW(3)) DIV 1000 FROM `hs_holders` "
		"WHERE `kind` = {} AND `role` = {} AND `holder_id` <> '{}'",
		hs::world_leader::kKindWorld, hs::world_leader::kRoleStandby, escaped);
}

bool ParseHandoverRequest(const json& body, HandoverRequest& out, std::string& error)
{
	out = HandoverRequest{};
	if (!GetBool(body, "force", out.force, error) || !GetString(body, "source", 16, out.source, error)) {
		return false;
	}
	// hs-control's actor fields (common/hs_control_protocol.h ActorJson), when sent
	auto a = body.find("admin");
	if (a != body.end() && a->is_string()) {
		out.admin = a->get<std::string>().substr(0, 64);
	}
	return true;
}

HandoverDecision DecideHandover(
	bool leader,
	bool already,
	const std::optional<std::vector<StandbyRow>>& standbys,
	const HandoverRequest& request
)
{
	HandoverDecision d;
	if (!leader) {
		d.reason = "this world does not lead";
		return d;
	}
	if (already) {
		d.reason = "a handover is already running";
		return d;
	}
	if (standbys) {
		for (const auto& s : *standbys) {
			if (s.age_ms >= 0 && s.age_ms <= kStandbyFreshMs) {
				d.standby = s.holder_id;
				break;
			}
		}
	}
	if (d.standby.empty() && !request.force) {
		d.reason = standbys ? fmt::format("no standby world is ready (none heartbeated within {} ms)", kStandbyFreshMs)
		                    : std::string("the standby check failed (hs_holders)");
		return d;
	}
	d.ok = true;
	return d;
}

void RunHandover(HandoverSteps& steps, const HandoverDecision& decision, const json& host_message)
{
	if (!decision.ok) {
		steps.Refuse(decision.reason);
		return;
	}
	// the hosts first: until they read it they still send to this world, which must still take it (R-W4)
	const auto hosts = steps.SendToHosts(host_message);
	steps.After(kHandoverFlushMs, [&steps, hosts] {
		steps.StopProcessing();
		steps.SaveState();
		steps.ReleaseLock();
		steps.ReplyDone(hosts);
		steps.After(kReplyFlushMs, [&steps] { steps.Exit(0); });
	});
}

} // namespace hs::cluster
