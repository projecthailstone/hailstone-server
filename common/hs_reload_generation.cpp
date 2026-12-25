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
#include "common/hs_reload_generation.h"

#include "common/hs_content_invalidate.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstring>

namespace hs::reload_gen {

int HistoryOrDefault(long long value, bool present)
{
	if (!present || value < kMinHistory || value > kMaxHistory) {
		return kDefaultHistory;
	}
	return static_cast<int>(value);
}

// ---------------------------------------------------------------------------------------------------------------------
// Wire

namespace {

void PutLE(std::string &out, uint64_t v, int bytes)
{
	for (int i = 0; i < bytes; ++i) {
		out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
	}
}

uint64_t GetLE(const uint8_t *p, int bytes)
{
	uint64_t v = 0;
	for (int i = 0; i < bytes; ++i) {
		v |= static_cast<uint64_t>(p[i]) << (8 * i);
	}
	return v;
}

constexpr size_t kHeader = 1 + 8 + 4;

std::string Frame(uint8_t format, uint64_t generation, std::string_view body)
{
	std::string out;
	out.reserve(kHeader + body.size());
	out.push_back(static_cast<char>(format));
	PutLE(out, generation, 8);
	PutLE(out, body.size(), 4);
	out.append(body.data(), body.size());
	return out;
}

} // namespace

std::string Encode(uint64_t generation, const ServerReload::Request &request)
{
	return Frame(kFormat, generation,
		std::string_view(reinterpret_cast<const char *>(&request), sizeof(request)));
}

std::string EncodeInvalidate(uint64_t generation, std::string_view invalidate)
{
	return Frame(kFormatInvalidate, generation, invalidate);
}

bool Decode(const void *data, size_t size, Numbered &out, std::string &error)
{
	const auto *p = static_cast<const uint8_t *>(data);
	if (!p || size < kHeader) {
		error = fmt::format("{} bytes, shorter than the {}-byte header", size, kHeader);
		return false;
	}
	if (p[0] != kFormat && p[0] != kFormatInvalidate) {
		error = fmt::format("format {} (this build reads {} and {})", p[0], kFormat, kFormatInvalidate);
		return false;
	}
	const uint64_t generation = GetLE(p + 1, 8);
	const uint64_t len        = GetLE(p + 9, 4);
	if (len != size - kHeader) {
		error = fmt::format("the body says {} bytes, {} follow", len, size - kHeader);
		return false;
	}
	if (generation == 0) {
		error = "generation 0";
		return false;
	}
	out            = Numbered{};
	out.generation = generation;
	if (p[0] == kFormatInvalidate) {
		out.kind = kContentInvalidate;
		out.invalidate.assign(reinterpret_cast<const char *>(p + kHeader), len);
		return true;
	}
	std::memcpy(&out.request, p + kHeader, std::min<size_t>(len, sizeof(out.request)));
	out.request.gm_name[sizeof(out.request.gm_name) - 1] = 0;
	out.kind = out.request.type;
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Kinds

std::string KindName(int kind)
{
	return kind == kContentInvalidate ? std::string("Content Invalidation") : ServerReload::GetName(kind);
}

bool IsAction(int type)
{
	switch (type) {
		case ServerReload::Type::WorldRepop:
		case ServerReload::Type::WorldWithRespawn:
		case ServerReload::Type::QuestsTimerReset:
		case ServerReload::Type::StaticZoneData:
		case ServerReload::Type::Doors:
		case ServerReload::Type::GroundSpawns:
		case ServerReload::Type::Objects:
		case ServerReload::Type::Traps:
			return true;
		default:
			return false;
	}
}

namespace {

bool ReloadsQuests(int type)
{
	return type == ServerReload::Type::Quests || type == ServerReload::Type::QuestsTimerReset ||
	       type == ServerReload::Type::WorldRepop || type == ServerReload::Type::WorldWithRespawn;
}

// Zone::ReloadStaticData: the doors, objects, ground spawns and traps it rebuilds (held in the zone state), and the
// data it re-reads besides them (not held)
bool IsStaticData(int type)
{
	return type == ServerReload::Type::StaticZoneData || type == ServerReload::Type::Doors ||
	       type == ServerReload::Type::GroundSpawns || type == ServerReload::Type::Objects;
}

const std::vector<int> &StaticDataOnly()
{
	static const std::vector<int> types = {
		ServerReload::Type::AlternateCurrencies,
		ServerReload::Type::ContentFlags,
		ServerReload::Type::NPCEmotes,
		ServerReload::Type::VeteranRewards,
		ServerReload::Type::ZonePoints,
	};
	return types;
}

} // namespace

std::vector<int> CatchUpTypes(int type, bool held)
{
	if (type == kContentInvalidate) {
		return {kContentInvalidate};
	}
	// Opcode tables require exclusive host ownership. Log settings use the host-shared reload handler, so a gap
	// catch-up must queue them too (otherwise its floor can pass a live Logs generation before the packet arrives).
	if (type <= ServerReload::Type::ReloadTypeNone || type >= ServerReload::Type::Max ||
	    type == ServerReload::Type::Opcodes) {
		return {};
	}
	if (!IsAction(type) || !held) {
		return {type};
	}
	// held in the state; only its data part may be missing from this zone's data
	if (ReloadsQuests(type)) {
		return {ServerReload::Type::Quests};
	}
	if (IsStaticData(type)) {
		return StaticDataOnly();
	}
	return {}; // traps
}

bool Covers(int ran, int queued)
{
	if (ran == queued) {
		return true;
	}
	if (queued == ServerReload::Type::Quests) {
		return ReloadsQuests(ran);
	}
	if (IsStaticData(ran)) {
		// ProcessReload runs ReloadStaticData for all four, which re-reads the data-only types too
		return IsStaticData(queued) ||
		       std::find(StaticDataOnly().begin(), StaticDataOnly().end(), queued) != StaticDataOnly().end();
	}
	return false;
}

bool InvalidateForCatchUp(std::string_view bytes, bool held, bool repop, hs::content::invalidate::Invalidate &out,
                          std::string &error)
{
	namespace inv = hs::content::invalidate;
	if (!inv::Decode(bytes.data(), bytes.size(), out, error)) {
		return false;
	}
	out.flags &= static_cast<uint16_t>(~inv::kFlagRepop);
	if (!held) {
		if (repop) {
			out.flags |= inv::kFlagRepop;
		}
		return true;
	}
	if (out.flags & inv::kFlagResetTimers) {
		out.flags = static_cast<uint16_t>((out.flags & ~inv::kFlagResetTimers) | inv::kFlagQuests);
	}
	uint64_t mask = 0;
	for (int t : inv::ReloadTypes(out.reload_mask)) {
		for (int c : CatchUpTypes(t, true)) {
			if (inv::ReloadAllowed(c)) {
				mask |= 1ull << c;
			}
		}
	}
	out.reload_mask = mask;
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The table

const char *const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_reload_generations` (
  `generation` bigint unsigned NOT NULL COMMENT 'world numbers every reload it fans out (hot-patch-ops.md 9.2)',
  `kind` int unsigned NOT NULL COMMENT 'ServerReload::Type; 1000: a content invalidation',
  `kind_name` varchar(64) NOT NULL DEFAULT '',
  `opt_param` int NOT NULL DEFAULT 0,
  `sent_at` datetime(3) NULL DEFAULT NULL,
  `sent_by` varchar(64) NOT NULL DEFAULT '' COMMENT 'the GM, or world',
  `zone` varchar(64) NOT NULL DEFAULT '' COMMENT 'a reload for one zone server: its zone; empty: every zone',
  `instance_id` int unsigned NOT NULL DEFAULT 0,
  `repop_zones` text NULL COMMENT 'a content invalidation: the zones it repops, comma-separated',
  `payload` mediumblob NULL COMMENT 'a content invalidation: its ServerOP_HsContentInvalidate bytes',
  PRIMARY KEY (`generation`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

namespace {

std::string Clean(std::string_view in, size_t max, bool comma)
{
	std::string out;
	for (char c : in) {
		if (out.size() >= max) {
			break;
		}
		const auto u = static_cast<unsigned char>(c);
		if (u < 0x20 || u > 0x7e || c == '\'' || c == '"' || c == '\\' || c == '`' || (!comma && c == ',')) {
			continue;
		}
		out.push_back(c);
	}
	return out;
}

std::string Hex(std::string_view bytes)
{
	static const char *digits = "0123456789ABCDEF";
	std::string        out;
	out.reserve(bytes.size() * 2);
	for (char c : bytes) {
		const auto u = static_cast<unsigned char>(c);
		out.push_back(digits[u >> 4]);
		out.push_back(digits[u & 0xf]);
	}
	return out;
}

int HexDigit(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

} // namespace

std::string CleanBy(std::string_view by)
{
	return Clean(by, 64, true);
}

std::string InsertSql(const Row &row)
{
	return fmt::format(
		"INSERT INTO `hs_reload_generations` (`generation`, `kind`, `kind_name`, `opt_param`, `sent_at`, `sent_by`, "
		"`zone`, `instance_id`, `repop_zones`, `payload`) VALUES ({}, {}, '{}', {}, NOW(3), '{}', '{}', {}, {}, {})",
		row.generation, row.type < 0 ? 0 : row.type, CleanBy(KindName(row.type)), row.opt_param, CleanBy(row.by),
		Clean(row.zone, 64, false), row.instance,
		row.repop_zones.empty() ? std::string("NULL") : fmt::format("'{}'", Clean(row.repop_zones, 65535, true)),
		row.payload.empty() ? std::string("NULL") : fmt::format("X'{}'", Hex(row.payload))
	);
}

std::string PruneSql(uint64_t newest, int keep)
{
	const uint64_t k = keep < 1 ? 1 : static_cast<uint64_t>(keep);
	if (newest <= k) {
		return {};
	}
	return fmt::format("DELETE FROM `hs_reload_generations` WHERE `generation` <= {}", newest - k);
}

std::string SelectSinceSql(uint64_t after, int limit)
{
	return fmt::format(
		"SELECT `generation`, `kind`, `opt_param`, `sent_by`, `zone`, `instance_id`, `repop_zones`, HEX(`payload`) "
		"FROM `hs_reload_generations` WHERE `generation` > {} ORDER BY `generation` LIMIT {}",
		after, limit < 1 ? 1 : limit
	);
}

bool FromHex(std::string_view hex, std::string &out)
{
	out.clear();
	if (hex.size() % 2) {
		return false;
	}
	out.reserve(hex.size() / 2);
	for (size_t i = 0; i < hex.size(); i += 2) {
		const int hi = HexDigit(hex[i]);
		const int lo = HexDigit(hex[i + 1]);
		if (hi < 0 || lo < 0) {
			out.clear();
			return false;
		}
		out.push_back(static_cast<char>((hi << 4) | lo));
	}
	return true;
}

bool Mine(const Row &row, std::string_view zone, uint32_t instance)
{
	return row.zone.empty() || (row.zone == zone && row.instance == instance);
}

bool Lists(std::string_view list, std::string_view zone)
{
	if (zone.empty()) {
		return false;
	}
	while (!list.empty()) {
		const auto comma = list.find(',');
		if (list.substr(0, comma) == zone) {
			return true;
		}
		if (comma == std::string_view::npos) {
			break;
		}
		list.remove_prefix(comma + 1);
	}
	return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// The tracker

void Tracker::Boot(uint64_t newest)
{
	*this  = Tracker{};
	known_ = true;
	floor_ = data_ = seen_ = newest;
}

void Tracker::BootUnknown()
{
	*this = Tracker{};
}

bool Tracker::Accept(uint64_t generation, int kind)
{
	if (pending_.count(generation) || done_.count(generation)) {
		return false;
	}
	if (!known_) {
		// nothing to compare with: run it (the first catch-up learns the newest and keeps it pending until it ran)
		seen_ = std::max(seen_, generation);
		pending_[generation].insert(kind);
		return true;
	}
	if (generation <= floor_) {
		return false;
	}
	if (generation > seen_ + 1) {
		due_ = true; // a gap: the reloads between were missed (a world link that was down, a move, a named reload)
	}
	seen_ = std::max(seen_, generation);
	pending_[generation].insert(kind);
	return true;
}

std::vector<uint64_t> Tracker::Processed(int kind, bool succeeded)
{
	std::vector<uint64_t> covered;
	for (auto it = pending_.begin(); it != pending_.end();) {
		auto &kinds = it->second;
		const bool ran = std::any_of(kinds.begin(), kinds.end(), [kind](int queued) { return Covers(kind, queued); });
		if (ran) {
			covered.push_back(it->first);
		}
		if (succeeded) {
			for (auto k = kinds.begin(); k != kinds.end();) {
				k = Covers(kind, *k) ? kinds.erase(k) : std::next(k);
			}
		}
		if (succeeded && kinds.empty()) {
			done_.insert(it->first);
			it = pending_.erase(it);
		}
		else {
			++it;
		}
	}
	Advance();
	return covered;
}

void Tracker::Advance()
{
	if (!known_) {
		return; // the first catch-up settles it
	}
	// a zone whose data is behind its entities (a state loaded, not caught up yet) keeps its data generation
	const bool data_current = data_ >= floor_;
	while (!done_.empty() && *done_.begin() <= floor_ + 1) {
		floor_ = std::max(floor_, *done_.begin());
		done_.erase(done_.begin());
	}
	if (data_current) {
		data_ = std::max(data_, floor_);
	}
	seen_ = std::max(seen_, floor_);
}

void Tracker::Landed(uint64_t generation, const std::vector<uint64_t> &done)
{
	if (!known_) {
		// the data's generation is unknown (the boot could not read it): every idempotent reload in the history is
		// applied again
		known_ = true;
		data_  = 0;
	}
	floor_ = generation;
	done_.clear(); // processed on entities the load replaced
	held_.clear();
	for (uint64_t g : done) {
		if (g > generation) {
			done_.insert(g);
			held_.insert(g);
			seen_ = std::max(seen_, g);
		}
	}
	pending_.erase(pending_.begin(), pending_.upper_bound(generation));
	for (uint64_t g : held_) {
		pending_.erase(g);
	}
	seen_ = std::max(seen_, generation);
	due_  = true;
}

uint64_t Tracker::Highest() const
{
	uint64_t h = std::max(floor_, data_);
	if (!done_.empty()) {
		h = std::max(h, *done_.rbegin());
	}
	if (!pending_.empty()) {
		h = std::max(h, pending_.rbegin()->first);
	}
	return h;
}

bool Tracker::Regressed(uint64_t table_max) const
{
	// every generation this zone knows came from the table, and pruning never removes its MAX
	return known_ && table_max < Highest();
}

void Tracker::Rebase(uint64_t newest)
{
	Boot(newest);
}

uint64_t Tracker::CatchUpFrom() const
{
	return known_ ? std::min(floor_, data_) : 0;
}

void Tracker::Settle(uint64_t newest)
{
	if (newest <= floor_) {
		return;
	}
	if (pending_.empty() || pending_.begin()->first > newest) {
		floor_ = newest;
		done_.erase(done_.begin(), done_.upper_bound(newest));
		Advance();
		return;
	}
	const uint64_t low = pending_.begin()->first;
	floor_             = std::max(floor_, low - 1);
	for (uint64_t g = low + 1; g <= newest; ++g) {
		if (!pending_.count(g)) {
			done_.insert(g);
		}
	}
	Advance();
}

CatchUp Tracker::Plan(const std::vector<Row> &rows, uint64_t table_max, std::string_view zone, uint32_t instance)
{
	CatchUp c;
	c.rows          = rows.size();
	uint64_t newest = table_max;
	for (const auto &r : rows) {
		newest = std::max(newest, r.generation);
	}
	if (!known_) {
		// learn the newest; what was accepted meanwhile and has not run yet stays queued (a state gathered before it
		// runs must not claim it)
		auto pending = std::move(pending_);
		auto done    = std::move(done_);
		*this        = Tracker{};
		known_       = true;
		data_        = newest;
		seen_        = newest;
		pending_     = std::move(pending);
		for (auto it = pending_.begin(); it != pending_.end();) {
			it = it->first > newest ? pending_.erase(it) : std::next(it);
		}
		(void) done;
		Settle(newest);
		c.newest  = newest;
		c.learned = true;
		return c;
	}
	const uint64_t lo = CatchUpFrom();
	newest            = std::max(newest, lo);

	std::map<int, Row>                   by_type;
	std::map<int, std::vector<uint64_t>> gens;
	uint64_t                             expected = lo + 1;
	for (const auto &r : rows) {
		if (r.generation <= lo || r.generation > newest || r.generation < expected) {
			continue; // outside the range, or a repeated row
		}
		c.missing += r.generation - expected;
		expected = r.generation + 1;
		if (!Mine(r, zone, instance)) {
			++c.others; // another zone's: nothing to run here, and nothing missing
			continue;
		}
		const bool held = r.generation <= floor_ || held_.count(r.generation);
		if (held && r.generation <= data_) {
			++c.skipped; // in the entities and in the data
			continue;
		}
		if (!held && (pending_.count(r.generation) || done_.count(r.generation))) {
			++c.skipped; // queued or run here
			continue;
		}
		const auto types = CatchUpTypes(r.type, held);
		if (types.empty()) {
			++c.skipped;
			continue;
		}
		for (int type : types) {
			if (type == kContentInvalidate) {
				hs::content::invalidate::Invalidate probe;
				std::string                         error;
				if (!hs::content::invalidate::Decode(r.payload.data(), r.payload.size(), probe, error)) {
					++c.skipped; // nothing this zone can run (the row's bytes are bad): not queued
					continue;
				}
				c.invalidate.push_back(r);
				c.invalidate_held.push_back(held);
				if (!held) {
					pending_[r.generation].insert(type);
				}
				continue;
			}
			Row q  = r;
			q.type = type;
			by_type[type] = q;
			if (!held) {
				gens[type].push_back(r.generation);
			}
		}
	}
	if (newest >= expected) {
		c.missing += newest - expected + 1;
	}
	for (const auto &[type, r] : by_type) {
		c.apply.push_back(r);
		for (uint64_t g : gens[type]) {
			pending_[g].insert(type);
		}
	}
	std::sort(c.apply.begin(), c.apply.end(), [](const Row &a, const Row &b) { return a.generation < b.generation; });
	held_.erase(held_.begin(), held_.upper_bound(newest));
	Settle(newest);
	data_    = std::max(data_, newest);
	seen_    = std::max(seen_, newest);
	due_     = false;
	c.newest = newest;
	return c;
}

std::optional<uint64_t> Tracker::StateGeneration() const
{
	if (!known_) {
		return std::nullopt;
	}
	return floor_;
}

std::vector<uint64_t> Tracker::StateDone() const
{
	if (!known_) {
		return {};
	}
	return {done_.begin(), done_.end()};
}

std::string Tracker::Describe() const
{
	std::string pending;
	for (const auto &[g, kinds] : pending_) {
		std::string names;
		for (int k : kinds) {
			names += fmt::format("{}{}", names.empty() ? "" : "+", KindName(k));
		}
		pending += fmt::format("{}{}:{}", pending.empty() ? "" : " ", g, names);
	}
	if (!known_) {
		return fmt::format("unknown (seen {}, {} queued){}", seen_, pending_.size(), due_ ? ", catch-up due" : "");
	}
	return fmt::format("floor {} data {} seen {}, {} queued{}{}{}", floor_, data_, seen_, pending_.size(),
		pending.empty() ? "" : " (" + pending + ")", done_.empty() ? "" : fmt::format(", {} done above the floor",
		done_.size()), due_ ? ", catch-up due" : "");
}

} // namespace hs::reload_gen
