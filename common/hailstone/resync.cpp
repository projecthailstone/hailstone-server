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
#include "common/hailstone/resync.h"

#include "common/hailstone/resume.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <unordered_set>

namespace hs::resume {

namespace {

struct ScopeName {
	uint32      bit;
	const char* name;
};

constexpr ScopeName kScopeNames[] = {
	{HAILSTONE_RESYNC_SCOPE_SPAWNS, "spawns"},
	{HAILSTONE_RESYNC_SCOPE_DOORS, "doors"},
	{HAILSTONE_RESYNC_SCOPE_OBJECTS, "objects"},
	{HAILSTONE_RESYNC_SCOPE_VITALS, "vitals"},
	{HAILSTONE_RESYNC_SCOPE_INVENTORY, "inventory"},
	{HAILSTONE_RESYNC_SCOPE_TIME, "time"},
	{HAILSTONE_RESYNC_SCOPE_XTARGET, "xtarget"},
	{HAILSTONE_RESYNC_SCOPE_GROUP, "group"},
	{HAILSTONE_RESYNC_SCOPE_TASKS, "tasks"},
	{HAILSTONE_RESYNC_SCOPE_PET, "pet"},
};

constexpr uint32 kSameSession =
	HAILSTONE_RESYNC_SCOPE_SPAWNS | HAILSTONE_RESYNC_SCOPE_OBJECTS | HAILSTONE_RESYNC_SCOPE_XTARGET;

constexpr uint32 kPlannedMove = HAILSTONE_RESYNC_SCOPE_SPAWNS | HAILSTONE_RESYNC_SCOPE_DOORS |
								HAILSTONE_RESYNC_SCOPE_OBJECTS | HAILSTONE_RESYNC_SCOPE_VITALS |
								HAILSTONE_RESYNC_SCOPE_TIME | HAILSTONE_RESYNC_SCOPE_XTARGET;

std::string Lower(std::string_view s)
{
	std::string out(s);
	for (auto& c : out) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return out;
}

} // namespace

uint32 ResyncScopeFor(uint32 reason, bool buffer_overflowed)
{
	switch (reason) {
		case HAILSTONE_RESYNC_REASON_MOVE:
			return buffer_overflowed ? HAILSTONE_RESYNC_SCOPE_ALL : kPlannedMove;
		case HAILSTONE_RESYNC_REASON_FAILOVER:
		case HAILSTONE_RESYNC_REASON_RECONNECT:
		case HAILSTONE_RESYNC_REASON_GM:
			return HAILSTONE_RESYNC_SCOPE_ALL;
		case HAILSTONE_RESYNC_REASON_AFK:
		case HAILSTONE_RESYNC_REASON_CLIENT:
			return kSameSession;
		default:
			return 0;
	}
}

const char* ResyncReasonName(uint32 reason)
{
	switch (reason) {
		case HAILSTONE_RESYNC_REASON_MOVE: return "planned move";
		case HAILSTONE_RESYNC_REASON_FAILOVER: return "failover";
		case HAILSTONE_RESYNC_REASON_RECONNECT: return "same-host reconnect";
		case HAILSTONE_RESYNC_REASON_AFK: return "AFK return";
		case HAILSTONE_RESYNC_REASON_CLIENT: return "client asked";
		case HAILSTONE_RESYNC_REASON_GM: return "GM";
		default: return "unknown";
	}
}

std::string ResyncScopeText(uint32 scope)
{
	if (scope == 0) {
		return "none";
	}
	std::string out;
	for (const auto& n : kScopeNames) {
		if (scope & n.bit) {
			if (!out.empty()) {
				out += ',';
			}
			out += n.name;
		}
	}
	const uint32 rest = scope & ~HAILSTONE_RESYNC_SCOPE_ALL;
	if (rest) {
		char buf[16];
		auto r = std::to_chars(buf, buf + sizeof(buf), rest, 16);
		out += (out.empty() ? "0x" : ",0x") + std::string(buf, r.ptr);
	}
	return out;
}

bool ParseResyncScope(std::string_view text, uint32& scope)
{
	const std::string t = Lower(text);
	if (t.empty()) {
		return false;
	}
	if (t == "all") {
		scope = HAILSTONE_RESYNC_SCOPE_ALL;
		return true;
	}
	if (t == "same-session" || t == "afk") {
		scope = kSameSession;
		return true;
	}
	if (std::isdigit(static_cast<unsigned char>(t[0]))) {
		uint32      v    = 0;
		const bool  hex  = t.size() > 2 && t[0] == '0' && t[1] == 'x';
		const char* from = t.data() + (hex ? 2 : 0);
		const char* to   = t.data() + t.size();
		auto        r    = std::from_chars(from, to, v, hex ? 16 : 10);
		if (r.ec != std::errc() || r.ptr != to || v == 0 || (v & ~HAILSTONE_RESYNC_SCOPE_ALL) != 0) {
			return false;
		}
		scope = v;
		return true;
	}
	uint32 v     = 0;
	size_t start = 0;
	while (start <= t.size()) {
		size_t end = t.find(',', start);
		if (end == std::string::npos) {
			end = t.size();
		}
		const std::string word = t.substr(start, end - start);
		bool              found = false;
		for (const auto& n : kScopeNames) {
			if (word == n.name) {
				v |= n.bit;
				found = true;
				break;
			}
		}
		if (!found) {
			return false;
		}
		start = end + 1;
	}
	if (v == 0) {
		return false;
	}
	scope = v;
	return true;
}

ResyncRefusal CheckResync(bool has_resume_cap, bool connected, bool real_stream, uint32 scope)
{
	if (!has_resume_cap) {
		return ResyncRefusal::NoCapability;
	}
	if (!connected) {
		return ResyncRefusal::NotConnected;
	}
	if (!real_stream) {
		return ResyncRefusal::NoStream;
	}
	if ((scope & HAILSTONE_RESYNC_SCOPE_ALL) == 0) {
		return ResyncRefusal::EmptyScope;
	}
	return ResyncRefusal::None;
}

const char* ResyncRefusalName(ResyncRefusal refusal)
{
	switch (refusal) {
		case ResyncRefusal::None: return "none";
		case ResyncRefusal::NoCapability: return "no resume capability (bit 3)";
		case ResyncRefusal::NotConnected: return "not connected";
		case ResyncRefusal::NoStream: return "no stream attached (a placeholder or a held client)";
		case ResyncRefusal::EmptyScope: return "empty scope";
	}
	return "unknown";
}

bool IsKnownAskReason(uint32 ask_reason)
{
	return ask_reason == HAILSTONE_RESUME_ASK_MINIMIZED || ask_reason == HAILSTONE_RESUME_ASK_STALLED ||
		   ask_reason == HAILSTONE_RESUME_ASK_INCONSISTENT;
}

const char* ResyncAskReasonName(uint32 ask_reason)
{
	switch (ask_reason) {
		case HAILSTONE_RESUME_ASK_MINIMIZED: return "window back from minimized";
		case HAILSTONE_RESUME_ASK_STALLED: return "frame stalled";
		case HAILSTONE_RESUME_ASK_INCONSISTENT: return "inconsistency found";
		default: return "unknown";
	}
}

bool AskEndsIdle(uint32 ask_reason)
{
	return ask_reason == HAILSTONE_RESUME_ASK_MINIMIZED || ask_reason == HAILSTONE_RESUME_ASK_STALLED;
}

uint32 ResyncAskFor(uint64 minimized_ms, uint64 frame_ms)
{
	if (minimized_ms >= HAILSTONE_RESUME_ASK_MINIMIZED_MS) {
		return HAILSTONE_RESUME_ASK_MINIMIZED;
	}
	if (frame_ms >= HAILSTONE_RESUME_ASK_STALL_MS) {
		return HAILSTONE_RESUME_ASK_STALLED;
	}
	return 0;
}

bool ResyncRequestLimiter::Allow(uint64 now_ms, uint32 min_interval_s)
{
	if (WaitLeftSeconds(now_ms, min_interval_s) > 0) {
		++m_dropped;
		++m_dropped_since;
		return false;
	}
	m_any           = true;
	m_last_ms       = now_ms;
	m_dropped_since = 0;
	return true;
}

uint32 ResyncRequestLimiter::WaitLeftSeconds(uint64 now_ms, uint32 min_interval_s) const
{
	if (!m_any) {
		return 0;
	}
	const uint64 interval_ms = static_cast<uint64>(min_interval_s) * 1000;
	// A clock that went back (a new steady clock) is no reason to refuse: only time since the last one counts.
	if (now_ms < m_last_ms || now_ms - m_last_ms >= interval_ms) {
		return 0;
	}
	const uint64 left_ms = interval_ms - (now_ms - m_last_ms);
	return static_cast<uint32>((left_ms + 999) / 1000);
}

bool ResyncSendsAlone(float distance_sq, bool player_illusion)
{
	return player_illusion || distance_sq > kResyncBulkDistance * kResyncBulkDistance;
}

void OrderResyncSpawns(std::vector<ResyncSpawn>& spawns, uint32 own_id)
{
	std::unordered_set<uint32> seen;
	std::vector<ResyncSpawn>   kept;
	kept.reserve(spawns.size());
	for (const auto& s : spawns) {
		if (s.id == 0 || s.id == own_id || !seen.insert(s.id).second) {
			continue;
		}
		kept.push_back(s);
	}
	std::stable_sort(kept.begin(), kept.end(), [](const ResyncSpawn& a, const ResyncSpawn& b) {
		if (a.distance_sq != b.distance_sq) {
			return a.distance_sq < b.distance_sq;
		}
		return a.id < b.id;
	});
	spawns.swap(kept);
}

std::vector<uint8> ResyncBracket::Begin(uint32 spawn_count)
{
	if (m_begun) {
		return {};
	}
	m_begun = true;
	HailstoneResumeResyncBegin b{};
	b.resync_id   = m_id;
	b.scope       = m_scope;
	b.reason      = m_reason;
	b.spawn_count = spawn_count;
	return EncodeResyncBegin(b);
}

bool ResyncCarriesOwnSpawn(uint32 accepted_flags, uint32 scope)
{
	return (scope & HAILSTONE_RESYNC_SCOPE_SPAWNS) != 0 &&
		(accepted_flags & (HAILSTONE_RESUME_ACCEPTED_FRESH | HAILSTONE_RESUME_ACCEPTED_PLACED)) != 0;
}

void ResyncBracket::Record(uint32 spawn_id)
{
	if (!Open()) {
		return;
	}
	++m_sent;
	m_ids.push_back(spawn_id);
}

std::vector<uint8> ResyncBracket::End(uint32 own_id)
{
	if (!Open()) {
		return {};
	}
	m_ended = true;
	std::vector<uint32> ids = m_ids;
	if (own_id != 0) {
		ids.push_back(own_id);
	}
	std::sort(ids.begin(), ids.end());
	ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
	m_hash = SpawnIdHash(std::move(ids));
	HailstoneResumeResyncEnd e{};
	e.resync_id   = m_id;
	e.spawns_sent = m_sent;
	e.id_hash     = m_hash;
	return EncodeResyncEnd(e);
}

} // namespace hs::resume
