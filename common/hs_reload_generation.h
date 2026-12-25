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

// Reload generations (docs/server/hot-patch-ops.md 9.2, slice D5-8). Pure: no socket, clock, DB or log here, so
// tests/reload_generation_test.h drives every rule.
//
// A reload sent while a zone moves could reach the old host after the zone left and the new host before the zone
// arrived (a move's shadow drops what world sends it), and be lost. So:
//
//   world   numbers every reload it fans out (one generation per reload; the counter continues from the runtime table
//           hs_reload_generations, so a new world leader goes on from the last one), writes the row first and then
//           sends ServerOP_HsReloadGeneration to every zone it addresses whose link speaks servertalk kServertalk or
//           later; an older peer gets the stock message. Numbered are: a reload for every zone; a reload for one zone
//           server (a zone's own #reload, hsctl quests reload ZONE), whose row names the zone and instance; and a
//           content publish's invalidation (ServerOP_HsContentInvalidate), whose row keeps the packet's bytes and the
//           zones it repops (kind kContentInvalidate, format 2 of the op). Rows older than the newest `reload.history`
//           (default 256) are pruned.
//   zone    a Tracker per zone thread: the generation the zone's data was read at (its boot), the generation its
//           entities have applied (its floor) and the generations above it they also hold (done), both carried by
//           the zone state (zone tags 34 and 35), and the numbered reloads queued. A zone that loads a state (a move's
//           target, a load in place), a zone whose world link is new (world.hello) and a zone that sees a gap in the
//           numbers reads the rows above its generation from the runtime DB and queues what it missed (rows named for
//           another zone are not its own), collapsed to one reload per type (CatchUp), in the ticks after.
//
// Two kinds of reload: an *action* (a repop, a quest timer reset, the static data rebuild of doors, objects, ground
// spawns and traps) changes what the zone state carries, so a state that already holds it must not get it again: it is
// applied only when the state does not hold it. Every other reload re-reads data and is idempotent: it is applied
// above the lower of the two generations (the target's data may be older than the source's state: a shadow drops
// reloads). An action the state holds is replaced by the data it also re-read: a repop or a timer reset by a quests
// reload, the static data rebuild by the reloads of the data it reads besides the entities (zone points, NPC emotes,
// alternate currencies, veteran rewards, content flags). Opcode reloads are not caught up because rewriting the
// host's opcode tables requires a sole zone thread. Log settings are host-shared and are caught up through the shared
// reload handler.

#include "common/server_reload_types.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::content::invalidate {
struct Invalidate;
}

namespace hs::reload_gen {

// ServerOP_HsReloadGeneration's payload formats, and the servertalk version from which a zone reads them (world sends
// the stock message on a link negotiated below it). SERVERTALK_VERSION 3 came with both.
constexpr uint8_t kFormat           = 1; // a ServerReload::Request
constexpr uint8_t kFormatInvalidate = 2; // a ServerOP_HsContentInvalidate packet
constexpr int     kServertalk       = 3;
// Logs receipts need a newer zone build than numbered reload generations: older peers process Logs but do not report it.
constexpr int     kLogsReceiptServertalk = 4;

inline bool ReportsReceipt(ServerReload::Type type, int peer_version)
{
	if (type == ServerReload::Type::Rules) return peer_version >= kServertalk;
	if (type == ServerReload::Type::Logs) return peer_version >= kLogsReceiptServertalk;
	return false;
}

// The kind a content publish's invalidation is numbered as (outside ServerReload::Type).
constexpr int kContentInvalidate = 1000;

constexpr int kDefaultHistory = 256; // hailstorm.json reload.history
constexpr int kMinHistory     = 16;
constexpr int kMaxHistory     = 100000;

// "reload.history" from hailstorm.json: kDefaultHistory for a missing or out-of-range value.
int HistoryOrDefault(long long value, bool present);

// ---------------------------------------------------------------------------------------------------------------------
// Wire: u8 format, u64 generation (LE), u32 length (LE), then the body. Format 1: the stock ServerReload::Request's
// bytes (the struct only grows at the end; a shorter one is read with defaults, a longer one cut). Format 2: a
// ServerOP_HsContentInvalidate packet (common/hs_content_invalidate.h), decoded by the caller.

struct Numbered {
	uint64_t              generation = 0;
	int                   kind       = 0; // the request's type, or kContentInvalidate
	ServerReload::Request request;        // format 1
	std::string           invalidate;     // format 2: the invalidation's bytes
};

std::string Encode(uint64_t generation, const ServerReload::Request &request);
std::string EncodeInvalidate(uint64_t generation, std::string_view invalidate);
bool        Decode(const void *data, size_t size, Numbered &out, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Kinds

std::string KindName(int kind);
// An action: its effect is in the zone state (see above).
bool IsAction(int type);
// What a catch-up applies for a reload of `type` that the zone state holds (`held`) or does not; empty: nothing.
std::vector<int> CatchUpTypes(int type, bool held);
// True when processing `ran` also covers a queued reload of `queued` (a repop and a timer reset reload quests; the
// static data rebuild covers its four types and the data it re-reads).
bool Covers(int ran, int queued);
// A content invalidation for the catch-up: what the state holds loses its actions (the repop, the timer reset becomes
// a quests reload, the static data rebuild becomes the data it re-reads, traps go); one the state does not hold repops
// the zone when the row's repop list names it. False when the bytes do not decode.
bool InvalidateForCatchUp(std::string_view bytes, bool held, bool repop, hs::content::invalidate::Invalidate &out,
                          std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// The history table (runtime DB; kRuntime in common/database/db_roles.cpp names it)

struct Row {
	uint64_t    generation = 0;
	int         type       = 0;  // ServerReload::Type, or kContentInvalidate
	int32_t     opt_param  = 0;
	std::string by;
	std::string zone;            // a reload for one zone server: its zone's short name; "" for every zone
	uint32_t    instance   = 0;  // and its instance
	std::string repop_zones;     // kContentInvalidate: the zones it repops, comma-separated
	std::string payload;         // kContentInvalidate: the invalidation's bytes
	bool operator==(const Row &) const = default;
};

extern const char *const kCreateSql;
inline constexpr const char *kMigrationCheck = "SHOW CREATE TABLE `hs_reload_generations`";
inline constexpr const char *kSelectMaxSql   = "SELECT COALESCE(MAX(`generation`), 0) FROM `hs_reload_generations`";

// Who asked, as kept in `sent_by`: printable ASCII without quotes or backslashes, at most 64 characters.
std::string CleanBy(std::string_view by);
std::string InsertSql(const Row &row);
// Removes every row more than `keep` below `newest` (nothing while newest <= keep).
std::string PruneSql(uint64_t newest, int keep);
// The rows above `after`, oldest first, at most `limit`. Columns: generation, kind, opt_param, sent_by, zone,
// instance_id, repop_zones, HEX(payload).
std::string SelectSinceSql(uint64_t after, int limit);
// HEX() back to bytes; false on an odd length or a character that is not a hex digit.
bool FromHex(std::string_view hex, std::string &out);
// True when the row is this zone's: a row for every zone, or one named for this zone and instance.
bool Mine(const Row &row, std::string_view zone, uint32_t instance);
// True when the comma-separated list names the zone.
bool Lists(std::string_view list, std::string_view zone);

// ---------------------------------------------------------------------------------------------------------------------
// World: the counter

class Book {
public:
	// The next generation: one above the higher of the last one this world numbered and the table's MAX (another
	// world leader may have numbered reloads since).
	uint64_t Next(uint64_t table_max) const { return (table_max > last_ ? table_max : last_) + 1; }
	void     Numbered(uint64_t generation) { if (generation > last_) last_ = generation; }
	uint64_t Last() const { return last_; }

private:
	uint64_t last_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------------
// Zone: the tracker

struct CatchUp {
	std::vector<Row> apply;            // one per type (the newest row's opt_param), by generation; queue in this order
	std::vector<Row> invalidate;       // content invalidations to run, oldest first (type: kContentInvalidate)
	std::vector<bool> invalidate_held; // per invalidation: the state holds it (only its data runs)
	uint64_t         newest    = 0;    // the newest generation the rows covered
	size_t           rows      = 0;
	size_t           skipped   = 0;    // what the zone holds, and reloads queued or run live
	size_t           others    = 0;    // rows named for another zone
	size_t           missing   = 0;    // generations in the range with no row (pruned: the history was too short)
	bool             learned   = false; // the zone did not know its generation: it learned the newest, applied nothing
};

class Tracker {
public:
	// The zone booted: its data and entities are as of `newest` (the table's MAX, read before the zone loaded).
	void Boot(uint64_t newest);
	// The boot could not read the table: the next catch-up learns the newest and applies nothing.
	void BootUnknown();
	bool Known() const { return known_; }

	// A numbered reload arrived (live, forwarded by a move's source, or held by a move's gate). True: queue it. False:
	// a duplicate (already applied, queued, or held in the state).
	bool Accept(uint64_t generation, int kind);
	// ProcessReload ran for `kind` (numbered or not; kContentInvalidate: a content invalidation ran): return every
	// numbered generation whose queued `kind` this run covered. The generation can still have another queued kind.
	// A failed run returns the exact covered IDs but keeps them pending so a later successful run can settle them.
	std::vector<uint64_t> Processed(int kind, bool succeeded = true);
	// A state was loaded into this zone (a move's target, a load in place): its entities are as of `generation` and
	// also hold `done` (the generations above it the source had processed).
	void Landed(uint64_t generation, const std::vector<uint64_t> &done = {});

	// The table went back below what this zone holds (a runtime schema restored, the table emptied): world numbers
	// below this zone's generations again, and every reload would be dropped as already applied. `table_max` is the
	// table's MAX now.
	bool Regressed(uint64_t table_max) const;
	// Starts over at `newest` (after Regressed): what is queued still runs; nothing is caught up below it.
	void Rebase(uint64_t newest);

	void RequestCatchUp() { due_ = true; }
	bool CatchUpDue() const { return due_; }
	// The catch-up reads the rows above this.
	uint64_t CatchUpFrom() const;
	// Plans the catch-up from the rows above CatchUpFrom() (oldest first) and marks what it queues and what it skips.
	// `table_max` is the table's MAX at the read (the range's end when no row is above the floor); `zone` and
	// `instance` say which named rows are this zone's.
	CatchUp Plan(const std::vector<Row> &rows, uint64_t table_max, std::string_view zone = {}, uint32_t instance = 0);

	// What a zone state carries: every reload at or below it is in the zone. nullopt while unknown.
	std::optional<uint64_t> StateGeneration() const;
	// And the generations above it the zone has also processed (ascending).
	std::vector<uint64_t> StateDone() const;

	uint64_t Floor() const { return floor_; }
	uint64_t Data() const { return data_; }
	uint64_t Seen() const { return seen_; }
	size_t   PendingCount() const { return pending_.size(); }
	std::string Describe() const;

private:
	void     Advance();
	void     Settle(uint64_t newest);
	uint64_t Highest() const;

	bool                              known_ = false;
	bool                              due_   = false;
	uint64_t                          floor_ = 0; // every reload at or below is in the zone's entities and data
	uint64_t                          data_  = 0; // every reload at or below is in the zone's data (its boot, or later)
	uint64_t                          seen_  = 0; // the highest generation accepted or covered
	std::map<uint64_t, std::set<int>> pending_;   // queued, not processed yet: generation -> the kinds queued for it
	std::set<uint64_t>                done_;      // processed above the floor (a lower one is still pending)
	std::set<uint64_t>                held_;      // above the floor, held by the last state loaded (not in the data)
};

} // namespace hs::reload_gen
