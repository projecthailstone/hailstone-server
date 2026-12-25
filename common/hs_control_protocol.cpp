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
#include "common/hs_control_protocol.h"

#include "common/database/gtid_pos.h"
#include "common/hs_content_invalidate.h"

#include "fmt/format.h"

#include <algorithm>
#include <set>

namespace hs::control::protocol {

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

std::string Cut(const std::string& s, size_t n)
{
	return s.size() <= n ? s : s.substr(0, n);
}

} // namespace

const char* StatusName(Status s)
{
	switch (s) {
	case Status::Ok: return "ok";
	case Status::Refused: return "refused";
	case Status::Failed: return "failed";
	case Status::UnknownOp: return "unknown op";
	}
	return "unknown status";
}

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

bool Decode(const void* data, size_t size, Envelope& out, nlohmann::json& body, std::string& op, std::string& error)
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

	body = nlohmann::json::parse(out.json, nullptr, false);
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

std::string Dump(const nlohmann::json& j)
{
	return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool ValidShortName(std::string_view name)
{
	if (name.empty() || name.size() > 32) {
		return false;
	}
	for (char c : name) {
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
			return false;
		}
	}
	return true;
}

bool ParseZoneStartRequest(const nlohmann::json& body, ZoneStartRequest& out, std::string& error)
{
	out = {};
	if (!body.is_object() || (body.size() != 4 && body.size() != 9)) {
		error = "zone.start must contain op, zone, instance and confirm, with optional actor fields";
		return false;
	}
	const auto op = body.find("op");
	const auto zone = body.find("zone");
	const auto instance = body.find("instance");
	const auto confirm = body.find("confirm");
	if (op == body.end() || !op->is_string() || op->get<std::string>() != hs::control::protocol::op::kZoneStart ||
	    zone == body.end() || !zone->is_string() || !ValidShortName(zone->get<std::string>()) ||
	    instance == body.end() || confirm == body.end() || !confirm->is_boolean() || !confirm->get<bool>()) {
		error = "zone.start has invalid operation, zone, instance, or confirmation";
		return false;
	}
	if (!instance->is_number_integer()) {
		error = "zone.start instance must be an integer";
		return false;
	}
	const bool zero = instance->is_number_unsigned()
		? instance->get<uint64_t>() == 0
		: instance->is_number_integer() && instance->get<int64_t>() == 0;
	if (!zero) {
		error = "zone.start only accepts base instance 0";
		return false;
	}
	if (body.size() == 9) {
		for (const auto* field : {"admin", "admin_id", "role", "source", "request_id"}) {
			if (!body.contains(field)) {
				error = "zone.start actor fields are incomplete";
				return false;
			}
		}
		if (!ParseActor(body, out.actor, error)) return false;
		if (out.actor.role.empty() || out.actor.request_id.empty()) {
			error = "zone.start actor role and request_id are required";
			return false;
		}
	}
	out.zone = zone->get<std::string>();
	return true;
}

bool ParseQuestReload(const nlohmann::json& body, QuestReload& out, std::string& error)
{
	out = {};
	if (auto it = body.find("reset_timers"); it != body.end() && !it->is_null()) {
		if (!it->is_boolean()) {
			error = "reset_timers must be true or false";
			return false;
		}
		out.reset_timers = it->get<bool>();
	}
	auto it = body.find("zones");
	if (it == body.end() || it->is_null()) {
		error = "zones is \"*\" or a list of zone short names";
		return false;
	}
	if (it->is_string()) {
		if (it->get<std::string>() != "*") {
			error = "zones is \"*\" or a list of zone short names";
			return false;
		}
		out.all = true;
		return true;
	}
	if (!it->is_array() || it->empty()) {
		error = "zones is \"*\" or a list of zone short names";
		return false;
	}
	if (it->size() > 512) {
		error = "at most 512 zones";
		return false;
	}
	std::set<std::string> seen;
	for (const auto& z : *it) {
		if (!z.is_string() || !ValidShortName(z.get<std::string>())) {
			error = "a zone short name is 1 to 32 of a-z, 0-9 and _";
			return false;
		}
		if (seen.insert(z.get<std::string>()).second) {
			out.zones.push_back(z.get<std::string>());
		}
	}
	return true;
}

nlohmann::json ActorJson(const Actor& a)
{
	nlohmann::json j{
		{"admin", a.name},
		{"role", a.role},
		{"source", a.source},
		{"request_id", a.request_id},
	};
	j["admin_id"] = a.admin_id ? nlohmann::json(*a.admin_id) : nlohmann::json(nullptr);
	return j;
}

bool ParseActor(const nlohmann::json& body, Actor& out, std::string& error)
{
	out = {};
	const auto text = [&](const char* name, std::string& to, size_t max) {
		auto it = body.find(name);
		if (it == body.end() || it->is_null()) {
			return true;
		}
		if (!it->is_string()) {
			error = fmt::format("{} must be a string", name);
			return false;
		}
		to = Cut(it->get<std::string>(), max);
		return true;
	};
	if (!text("admin", out.name, 64) || !text("role", out.role, 32) || !text("source", out.source, 16) ||
		!text("request_id", out.request_id, 16)) {
		return false;
	}
	if (out.name.empty()) {
		error = "admin is missing";
		return false;
	}
	if (out.source != "web" && out.source != "cli" && out.source != "cli-local") {
		error = "source is web, cli or cli-local";
		return false;
	}
	if (auto it = body.find("admin_id"); it != body.end() && !it->is_null()) {
		if (!it->is_number_unsigned() || it->get<uint64_t>() > 0xffffffffull) {
			error = "admin_id must be a whole number";
			return false;
		}
		out.admin_id = static_cast<uint32_t>(it->get<uint64_t>());
	}
	return true;
}

namespace {

// An optional list of whole numbers that fit in 32 bits, at most `max` distinct.
bool IdList(const nlohmann::json& body, const char* name, size_t max, std::set<uint32_t>& out, std::string& error)
{
	auto it = body.find(name);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_array()) {
		error = fmt::format("{} must be a list of ids", name);
		return false;
	}
	for (const auto& v : *it) {
		if (!v.is_number_unsigned() || v.get<uint64_t>() > 0xffffffffull) {
			error = fmt::format("{} must be a list of whole numbers below 2^32", name);
			return false;
		}
		out.insert(static_cast<uint32_t>(v.get<uint64_t>()));
	}
	if (out.size() > max) {
		error = fmt::format("{} holds {} ids, over the {} limit", name, out.size(), max);
		return false;
	}
	return true;
}

bool Bool(const nlohmann::json& body, const char* name, bool& out, std::string& error)
{
	auto it = body.find(name);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_boolean()) {
		error = fmt::format("{} must be true or false", name);
		return false;
	}
	out = it->get<bool>();
	return true;
}

// Cut to `max` bytes ending in "...", not inside a UTF-8 sequence.
std::string CutSummary(std::string s, size_t max)
{
	if (s.size() <= max) {
		return s;
	}
	size_t n = max - 3;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80) {
		--n;
	}
	s.resize(n);
	return s + "...";
}

// The summary as one line: control characters become spaces.
std::string OneLine(std::string s)
{
	for (auto& c : s) {
		if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
			c = ' ';
		}
	}
	return s;
}

} // namespace

bool ParsePublished(const nlohmann::json& body, Published& out, std::string& error)
{
	out = {};
	if (!body.is_object()) {
		error = "the request is not an object";
		return false;
	}
	if (!IdList(body, "changesets", kMaxChangeSets, out.changesets, error) ||
		!IdList(body, "npc_types", kMaxPublishIds, out.npc_types, error) ||
		!IdList(body, "spawn_groups", kMaxPublishIds, out.spawn_groups, error) ||
		!Bool(body, "quests", out.quests, error) || !Bool(body, "reset_quest_timers", out.reset_quest_timers, error)) {
		return false;
	}
	if (out.reset_quest_timers) {
		out.quests = true;
	}
	if (auto it = body.find("version"); it != body.end() && !it->is_null()) {
		if (!it->is_number_unsigned() || it->get<uint64_t>() > 0xffffffffull) {
			error = "version must be a whole number below 2^32";
			return false;
		}
		out.version = static_cast<uint32_t>(it->get<uint64_t>());
	}
	if (auto it = body.find("reloads"); it != body.end() && !it->is_null()) {
		if (!it->is_array() || it->size() > kMaxReloads) {
			error = fmt::format("reloads must be a list of at most {} reload type names", kMaxReloads);
			return false;
		}
		for (const auto& v : *it) {
			const auto type = v.is_string() ? hs::content::invalidate::ReloadTypeByName(v.get<std::string>())
			                                : std::nullopt;
			if (!type) {
				std::string names;
				for (int t = 1; t < 64; ++t) {
					if (hs::content::invalidate::ReloadAllowed(t)) {
						names += names.empty() ? "" : ", ";
						names += hs::content::invalidate::ReloadName(t);
					}
				}
				error = fmt::format(
					"reloads: {} is not a content reload type (one of {})",
					v.is_string() ? "\"" + v.get<std::string>() + "\"" : Dump(v),
					names
				);
				return false;
			}
			out.reload_mask |= 1ull << *type;
		}
	}
	std::string spawns = "next_boot";
	if (auto it = body.find("spawns"); it != body.end() && !it->is_null()) {
		if (!it->is_string() || (it->get<std::string>() != "next_boot" && it->get<std::string>() != "repop")) {
			error = "spawns is \"next_boot\" or \"repop\"";
			return false;
		}
		spawns = it->get<std::string>();
	}
	if (auto it = body.find("spawn_zones"); it != body.end() && !it->is_null()) {
		if (!it->is_array()) {
			error = "spawn_zones must be a list of zone short names";
			return false;
		}
		std::set<std::string> seen;
		std::vector<std::string> zones;
		for (const auto& z : *it) {
			if (!z.is_string() || !ValidShortName(z.get<std::string>())) {
				error = "a zone short name is 1 to 32 of a-z, 0-9 and _";
				return false;
			}
			if (seen.insert(z.get<std::string>()).second) {
				zones.push_back(z.get<std::string>());
			}
		}
		if (zones.size() > kMaxZones) {
			error = fmt::format("at most {} spawn zones", kMaxZones);
			return false;
		}
		if (spawns == "repop") {
			out.repop_zones = std::move(zones);
		}
	}
	if (auto it = body.find("summary"); it != body.end() && !it->is_null()) {
		if (!it->is_string()) {
			error = "summary must be text";
			return false;
		}
		out.summary = CutSummary(OneLine(it->get<std::string>()), kMaxSummary);
	}
	if (auto it = body.find("gtid"); it != body.end() && !it->is_null()) {
		if (!it->is_string() || !hs::db::gtid::Valid(it->get<std::string>())) {
			error = "gtid must be a GTID position (\"0-1-4711\", comma separated per domain)";
			return false;
		}
		out.gtid = hs::db::gtid::Merge("", it->get<std::string>());
	}
	return true;
}

nlohmann::json PublishedJson(const Published& in)
{
	nlohmann::json reloads = nlohmann::json::array();
	for (const auto t : hs::content::invalidate::ReloadTypes(in.reload_mask)) {
		reloads.push_back(hs::content::invalidate::ReloadName(t));
	}
	nlohmann::json j{
		{"op", op::kContentPublished},
		{"changesets", in.changesets},
		{"version", in.version},
		{"reloads", reloads},
		{"npc_types", in.npc_types},
		{"spawn_groups", in.spawn_groups},
		{"spawn_zones", in.repop_zones},
		{"spawns", in.repop_zones.empty() ? "next_boot" : "repop"},
		{"quests", in.quests},
		{"reset_quest_timers", in.reset_quest_timers},
		{"summary", in.summary},
	};
	if (!in.gtid.empty()) {
		j["gtid"] = in.gtid;
	}
	return j;
}

bool MergePublished(Published& into, const Published& from)
{
	Published m = into;
	m.changesets.insert(from.changesets.begin(), from.changesets.end());
	m.npc_types.insert(from.npc_types.begin(), from.npc_types.end());
	m.spawn_groups.insert(from.spawn_groups.begin(), from.spawn_groups.end());
	for (const auto& z : from.repop_zones) {
		if (std::find(m.repop_zones.begin(), m.repop_zones.end(), z) == m.repop_zones.end()) {
			m.repop_zones.push_back(z);
		}
	}
	if (m.changesets.size() > kMaxChangeSets || m.npc_types.size() > kMaxPublishIds ||
		m.spawn_groups.size() > kMaxPublishIds || m.repop_zones.size() > kMaxZones) {
		return false;
	}
	m.version            = std::max(m.version, from.version);
	m.reload_mask       |= from.reload_mask;
	m.quests             = m.quests || from.quests;
	m.reset_quest_timers = m.reset_quest_timers || from.reset_quest_timers;
	m.gtid               = hs::db::gtid::Merge(m.gtid, from.gtid);
	// a summary already among the joined ones (a re-sent publish) is not added twice
	const auto has_summary = [&m](const std::string& s) {
		size_t at = 0;
		while (true) {
			const auto end = m.summary.find("; ", at);
			if (m.summary.compare(at, end == std::string::npos ? std::string::npos : end - at, s) == 0) {
				return true;
			}
			if (end == std::string::npos) {
				return false;
			}
			at = end + 2;
		}
	};
	if (!from.summary.empty() && !has_summary(from.summary)) {
		m.summary = CutSummary(m.summary.empty() ? from.summary : m.summary + "; " + from.summary, kMaxSummary);
	}
	if (!PublishedFits(m)) {
		return false;
	}
	into = std::move(m);
	return true;
}

bool PublishedFits(const Published& in)
{
	return Dump(PublishedJson(in)).size() <= kMaxJson;
}

std::string PublishedSummary(const Published& in, uint32_t served_version)
{
	std::string line = fmt::format("Content version {} live", std::max(in.version, served_version));
	if (!in.changesets.empty()) {
		std::string ids;
		size_t      shown = 0;
		for (const auto id : in.changesets) {
			if (shown++ == 8) {
				ids += fmt::format(" and {} more", in.changesets.size() - 8);
				break;
			}
			ids += fmt::format("{}#{}", ids.empty() ? "" : ", ", id);
		}
		line += fmt::format(": change set{} {}", in.changesets.size() == 1 ? "" : "s", ids);
	}
	std::vector<std::string> what;
	if (in.reload_mask) {
		what.push_back(hs::content::invalidate::ReloadNames(in.reload_mask));
	}
	if (!in.npc_types.empty()) {
		what.push_back(fmt::format("{} NPC type{}", in.npc_types.size(), in.npc_types.size() == 1 ? "" : "s"));
	}
	if (!in.spawn_groups.empty()) {
		what.push_back(fmt::format("{} spawn group{}", in.spawn_groups.size(), in.spawn_groups.size() == 1 ? "" : "s"));
	}
	if (in.quests) {
		what.push_back(in.reset_quest_timers ? "quests, timers reset" : "quests");
	}
	if (!in.repop_zones.empty()) {
		what.push_back(fmt::format("repop of {} zone{}", in.repop_zones.size(), in.repop_zones.size() == 1 ? "" : "s"));
	}
	if (!what.empty()) {
		std::string joined;
		for (const auto& w : what) {
			joined += joined.empty() ? w : ", " + w;
		}
		line += " (" + joined + ")";
	}
	return CutSummary(line, kMaxSummary);
}

uint32_t PendingRequests::Add(uint64_t now_ms, uint64_t timeout_ms, Done done)
{
	uint32_t id = m_next++;
	if (id == 0 || m_pending.count(id)) {
		// wrapped: 0 is the events' id; skip any id still waiting (four billion requests later)
		do {
			id = m_next++;
		} while (id == 0 || m_pending.count(id));
	}
	m_pending[id] = Entry{now_ms + timeout_ms, std::move(done)};
	return id;
}

bool PendingRequests::Resolve(uint32_t id, Status status, nlohmann::json body)
{
	auto it = m_pending.find(id);
	if (it == m_pending.end()) {
		return false;
	}
	auto done = std::move(it->second.done);
	m_pending.erase(it); // before the call: it may send another request
	Result r;
	r.answered = true;
	r.status   = status;
	r.body     = std::move(body);
	if (done) {
		done(std::move(r));
	}
	return true;
}

size_t PendingRequests::Expire(uint64_t now_ms)
{
	std::vector<Done> expired;
	for (auto it = m_pending.begin(); it != m_pending.end();) {
		if (it->second.deadline_ms <= now_ms) {
			expired.push_back(std::move(it->second.done));
			it = m_pending.erase(it);
		}
		else {
			++it;
		}
	}
	for (auto& done : expired) {
		Result r;
		r.error = "world did not answer in time";
		if (done) {
			done(std::move(r));
		}
	}
	return expired.size();
}

size_t PendingRequests::FailAll(const std::string& why)
{
	std::vector<Done> all;
	for (auto& [id, e] : m_pending) {
		all.push_back(std::move(e.done));
	}
	m_pending.clear();
	for (auto& done : all) {
		Result r;
		r.error = why;
		if (done) {
			done(std::move(r));
		}
	}
	return all.size();
}

void PendingRequests::Forget(uint32_t id)
{
	m_pending.erase(id);
}

} // namespace hs::control::protocol
