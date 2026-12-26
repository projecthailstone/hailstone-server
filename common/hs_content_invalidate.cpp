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
#include "common/hs_content_invalidate.h"

#include "common/database/gtid_pos.h"
#include "common/server_reload_types.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>

namespace hs::content::invalidate {

static_assert(ServerReload::Type::Max <= 64, "reload_mask holds one bit per ServerReload::Type");

namespace {

struct Allowed {
	int         type;
	const char* name; // the enum identifier
};

constexpr Allowed kAllowed[] = {
	{ServerReload::Type::Achievements, "Achievements"},
	{ServerReload::Type::AlternateCurrencies, "AlternateCurrencies"},
	{ServerReload::Type::BlockedSpells, "BlockedSpells"},
	{ServerReload::Type::Doors, "Doors"},
	{ServerReload::Type::DzTemplates, "DzTemplates"},
	{ServerReload::Type::Factions, "Factions"},
	{ServerReload::Type::GroundSpawns, "GroundSpawns"},
	{ServerReload::Type::LevelEXPMods, "LevelEXPMods"},
	{ServerReload::Type::Loot, "Loot"},
	{ServerReload::Type::Merchants, "Merchants"},
	{ServerReload::Type::NPCEmotes, "NPCEmotes"},
	{ServerReload::Type::NPCSpells, "NPCSpells"},
	{ServerReload::Type::Objects, "Objects"},
	{ServerReload::Type::StaticZoneData, "StaticZoneData"},
	{ServerReload::Type::Tasks, "Tasks"},
	{ServerReload::Type::Titles, "Titles"},
	{ServerReload::Type::Traps, "Traps"},
	{ServerReload::Type::VeteranRewards, "VeteranRewards"},
	{ServerReload::Type::ZonePoints, "ZonePoints"},
};

uint64_t AllowedMask()
{
	uint64_t m = 0;
	for (const auto& a : kAllowed) {
		m |= 1ull << a.type;
	}
	return m;
}

// lower case, spaces and underscores dropped
std::string Folded(std::string_view s)
{
	std::string out;
	for (char c : s) {
		if (c == ' ' || c == '_') {
			continue;
		}
		out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return out;
}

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

void PutU64(std::string& out, size_t at, uint64_t v)
{
	for (int i = 0; i < 8; ++i) {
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

uint64_t GetU64(const unsigned char* p)
{
	return static_cast<uint64_t>(GetU32(p)) | (static_cast<uint64_t>(GetU32(p + 4)) << 32);
}

std::string Plural(size_t n, const char* one, const char* many)
{
	return fmt::format("{} {}", n, n == 1 ? one : many);
}

} // namespace

bool Invalidate::Empty() const
{
	return flags == 0 && reload_mask == 0 && npc_types.empty() && spawn_groups.empty();
}

void Invalidate::Merge(const Invalidate& other)
{
	flags |= other.flags;
	reload_mask |= other.reload_mask;
	version = std::max(version, other.version);
	if (!other.gtid.empty()) {
		gtid = hs::db::gtid::Merge(gtid, other.gtid);
	}
	gtid_incomplete = gtid_incomplete || other.gtid_incomplete || other.gtid.empty();
	npc_types.insert(other.npc_types.begin(), other.npc_types.end());
	spawn_groups.insert(other.spawn_groups.begin(), other.spawn_groups.end());
}

bool Encode(const Invalidate& in, std::string& out, std::string* error)
{
	const auto fail = [&](std::string why) {
		if (error) {
			*error = std::move(why);
		}
		return false;
	};
	if (in.npc_types.size() > kMaxIds || in.spawn_groups.size() > kMaxIds) {
		return fail(fmt::format("at most {} NPC type and {} spawn group ids", kMaxIds, kMaxIds));
	}
	if (in.reload_mask & ~AllowedMask()) {
		return fail(fmt::format("reload mask {:#x} holds a type a publish may not ask for", in.reload_mask & ~AllowedMask()));
	}
	if (in.flags & ~kKnownFlags) {
		return fail(fmt::format("unknown flags {:#x}", in.flags & ~kKnownFlags));
	}
	if (in.gtid.size() > hs::db::gtid::kMaxText || !hs::db::gtid::Valid(in.gtid)) {
		return fail(fmt::format("the GTID position [{}] does not parse", in.gtid.substr(0, 80)));
	}
	out.assign(kHeaderSize, '\0');
	PutU32(out, 0, kMagic);
	PutU16(out, 4, in.gtid.empty() ? kFormat : kFormatGtid);
	PutU16(out, 6, in.flags);
	PutU32(out, 8, in.version);
	PutU64(out, 12, in.reload_mask);
	PutU32(out, 20, static_cast<uint32_t>(in.npc_types.size()));
	PutU32(out, 24, static_cast<uint32_t>(in.spawn_groups.size()));
	out.reserve(kHeaderSize + 4 * (in.npc_types.size() + in.spawn_groups.size()));
	std::string id(4, '\0');
	for (const auto* list : {&in.npc_types, &in.spawn_groups}) {
		for (const auto v : *list) {
			PutU32(id, 0, v);
			out += id;
		}
	}
	if (!in.gtid.empty()) {
		std::string len(2, '\0');
		PutU16(len, 0, static_cast<uint16_t>(in.gtid.size()));
		out += len;
		out += in.gtid;
	}
	return true;
}

bool Decode(const void* data, size_t size, Invalidate& out, std::string& error)
{
	out       = {};
	const auto* p = static_cast<const unsigned char*>(data);
	if (!p || size < kHeaderSize) {
		error = fmt::format("{} bytes, shorter than the {}-byte header", size, kHeaderSize);
		return false;
	}
	if (GetU32(p) != kMagic) {
		error = fmt::format("bad magic {:#010x}", GetU32(p));
		return false;
	}
	const uint16_t format = GetU16(p + 4);
	if (format < kFormat) {
		error = fmt::format("format {} (this build reads {} and later)", format, kFormat);
		return false;
	}
	const uint32_t npcs   = GetU32(p + 20);
	const uint32_t groups = GetU32(p + 24);
	if (npcs > kMaxIds || groups > kMaxIds) {
		error = fmt::format("{} NPC types and {} spawn groups, over the {} limit", npcs, groups, kMaxIds);
		return false;
	}
	const size_t want = kHeaderSize + 4 * (static_cast<size_t>(npcs) + groups);
	std::string  gtid;
	if (format == kFormat) {
		if (size != want) {
			error = fmt::format("{} bytes, but the counts say {}", size, want);
			return false;
		}
	}
	else {
		// format 2 and later: the position after the ids; a later format's bytes after it are not ours to read
		if (size < want + 2) {
			error = fmt::format("format {}: {} bytes, but the counts and the GTID length need {}", format, size, want + 2);
			return false;
		}
		const uint16_t len = GetU16(p + want);
		if (size < want + 2 + len) {
			error = fmt::format("format {}: {} bytes, but the GTID position needs {}", format, size, want + 2 + len);
			return false;
		}
		gtid.assign(reinterpret_cast<const char*>(p + want + 2), len);
		if (!hs::db::gtid::Valid(gtid)) {
			gtid.clear(); // the zone reads the primary's position instead
		}
	}
	out.flags       = GetU16(p + 6) & kKnownFlags;
	out.version     = GetU32(p + 8);
	out.reload_mask = GetU64(p + 12) & AllowedMask();
	out.gtid        = std::move(gtid);
	const unsigned char* at = p + kHeaderSize;
	for (uint32_t i = 0; i < npcs; ++i, at += 4) {
		out.npc_types.insert(GetU32(at));
	}
	for (uint32_t i = 0; i < groups; ++i, at += 4) {
		out.spawn_groups.insert(GetU32(at));
	}
	return true;
}

bool ReloadAllowed(int type)
{
	return type > 0 && type < 64 && (AllowedMask() & (1ull << type));
}

std::optional<int> ReloadTypeByName(std::string_view name)
{
	const auto want = Folded(name);
	if (want.empty()) {
		return std::nullopt;
	}
	for (const auto& a : kAllowed) {
		if (Folded(a.name) == want || Folded(ServerReload::GetName(a.type)) == want) {
			return a.type;
		}
	}
	return std::nullopt;
}

std::string ReloadName(int type)
{
	for (const auto& a : kAllowed) {
		if (a.type == type) {
			return a.name;
		}
	}
	return {};
}

std::vector<int> ReloadTypes(uint64_t mask)
{
	std::vector<int> out;
	for (int t = 0; t < 64; ++t) {
		if (mask & (1ull << t)) {
			out.push_back(t);
		}
	}
	return out;
}

std::vector<int> RunTypes(uint64_t mask)
{
	constexpr uint64_t kStatic = (1ull << ServerReload::Type::StaticZoneData) | (1ull << ServerReload::Type::Doors) |
		(1ull << ServerReload::Type::GroundSpawns) | (1ull << ServerReload::Type::Objects);
	mask &= AllowedMask();
	if (mask & kStatic) {
		mask = (mask & ~kStatic) | (1ull << ServerReload::Type::StaticZoneData);
	}
	return ReloadTypes(mask);
}

std::string SpawnEntriesQuery(uint32_t spawn_group_id, std::string_view content_filter)
{
	return fmt::format(
		"SELECT DISTINCT spawnentry.spawngroupID, spawnentry.npcid, spawnentry.chance, "
		"spawnentry.condition_value_filter, npc_types.spawn_limit AS sl, spawnentry.min_time, spawnentry.max_time "
		"FROM spawnentry, npc_types WHERE spawnentry.npcID = npc_types.id AND spawnentry.spawngroupID = {} {}",
		spawn_group_id,
		content_filter
	);
}

std::string ReloadNames(uint64_t mask)
{
	std::string out;
	for (const auto t : ReloadTypes(mask)) {
		auto name = ReloadName(t);
		if (name.empty()) {
			name = fmt::format("type {}", t);
		}
		out += out.empty() ? name : ", " + name;
	}
	return out.empty() ? "none" : out;
}

std::string Describe(const Invalidate& in)
{
	std::string out = fmt::format("version {}", in.version);
	if (in.reload_mask) {
		out += fmt::format(", reloads [{}]", ReloadNames(in.reload_mask));
	}
	if (!in.npc_types.empty()) {
		out += ", " + Plural(in.npc_types.size(), "NPC type", "NPC types");
	}
	if (!in.spawn_groups.empty()) {
		out += ", " + Plural(in.spawn_groups.size(), "spawn group", "spawn groups");
	}
	if (in.flags & kFlagQuests) {
		out += (in.flags & kFlagResetTimers) ? ", quests (timers reset)" : ", quests";
	}
	if (in.flags & kFlagRepop) {
		out += ", repop";
	}
	if (in.Empty()) {
		out += ", nothing to reload";
	}
	if (!in.gtid.empty()) {
		out += ", gtid " + in.gtid;
	}
	return out;
}

} // namespace hs::content::invalidate
