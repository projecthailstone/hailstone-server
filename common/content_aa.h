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

// AAs live (docs/server/content-registry.md 6.4 and 9.3, slice R5). The four AA tables are server-only domains
// 18-21, hashed in SQL like items: aa_ability and aa_ranks by id, aa_rank_effects and aa_rank_prereqs by rank_id (all
// the rank's rows, as one key). A version that changed any of them writes a new AA file (the registry's, whole) built
// from the rows that version holds; zones rebuild their AA maps from it and resend the changed abilities only.
//
// Pure functions over what RunApply read in its snapshot (common/content_apply.cpp calls them), apart from
// ReadAaHashes; the unit tests drive every rule.

#include "common/content_feed.h"
#include "common/content_registry.h"
#include "common/content_validate.h"
#include "common/types.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

class Database;

namespace hs::content {

constexpr int32  kMaxAaRankId     = 49998; // the client's AA window walks rank ids 0 to 49,998 (alt_adv.h)
constexpr int32  kMaxAaTimer      = 99;    // the client keeps 100 recast timers
constexpr int32  kAaClassBits     = 0xFFFF; // aa_ability.classes: bit c - 1 for classes 1 to 16 (the zone shifts it)
// db_str types of a rank's strings (dbstr_us.txt)
constexpr int32  kAaStrTitle       = 1;
constexpr int32  kAaStrUpperHotkey = 2;
constexpr int32  kAaStrLowerHotkey = 3;
constexpr int32  kAaStrDesc        = 4;

constexpr bool AaDomain(uint8 domain) { return domain >= kDomainAaAbility && domain <= kDomainAaRankPrereq; }
constexpr uint32 kAaDomains = DomainBit(kDomainAaAbility) | DomainBit(kDomainAaRank) | DomainBit(kDomainAaRankEffect) |
	DomainBit(kDomainAaRankPrereq);

// ---- Hashing (5) -----------------------------------------------------------------------------------------------

// SELECT key, hash FROM the domain's table: one row per id (18, 19) or per rank_id over all its rows, in slot (20) or
// aa_id (21) order (GROUP_CONCAT of each row's MD5). Empty for another domain.
std::string AaHashSql(uint8 domain);
// The same hash as an expression over one row of the domain's table (a correlated subquery for 20 and 21), for a
// query of whole rows (content history reads the rows with the journal's hash of their key).
std::string AaHashExpr(uint8 domain);
// AaHashSql over one key (a WHERE on the key column, before any GROUP BY): the query ReadAaKeyHash runs. Empty for
// another domain or a key that is not an integer.
std::string AaKeyHashSql(uint8 domain, const std::string& key);
// One journal key's hash as ReadAaHashes reads it (nullopt: the table has no row of that key), for hs-control's
// publish (management.md slice M6b: a grouped key's source checked against the journal before its writes).
bool ReadAaKeyHash(Database& db, uint8 domain, const std::string& key, std::optional<uint64>& hash, std::string& error);
// Domains 18-21 as hashed rows, appended; on a failure `rows` is as it was.
bool ReadAaHashes(Database& db, Rows& rows, std::string& error);

// ---- The rows a version holds ------------------------------------------------------------------------------------

// Whether any row of 18-21 is in the state (AAs were journaled by it).
bool AaJournaled(const State& state);
// Whether a row of 18-21 changed after version v (tombstones included).
bool AaChangedAfter(const State& state, uint32 v);

// The AA rows `target` holds: the tables' rows of its live keys, and for a held key (its table holds another edit:
// selective apply, boot or adopt with withheld rows) the row history has (`held`: domain and key to history JSON;
// a held key replaces every table row of that key). A table row whose key the target does not hold (new, not in the
// selection) is left out. When the target holds no AA rows at all (a journal from before slice R5) the tables are
// taken as they are. False with why when a held row does not parse.
bool AaForState(
	const AaData& tables, const State& target, const std::map<RowKey, std::string>& held, AaData& out,
	std::string& error);

// One AA history row (JSON, content_history.h) appended to out: an ability, a rank, a rank's effects or prerequisites.
bool HistoryAa(uint8 domain, const std::string& json, AaData& out, std::string& error);

// ---- Validation (6.4) ------------------------------------------------------------------------------------------

struct AaCheckContext {
	// The class of a key in the next state (nullopt: not a live row there).
	std::function<std::optional<RowClass>(uint8 domain, const std::string& key)> class_of;
	bool                              check_all = false;      // unchanged rows too, as warnings
	// The change touches AA rows already journaled (not the baseline): an AA state zones cannot build maps from (no
	// enabled ability, no ranks, no effects or no prerequisites, while any AA row is left) is an error, else a warning.
	bool                              touched   = false;
	const std::unordered_set<uint32>* spells    = nullptr;    // live spells in the next state (null: not checked)
	// db_str rows live in the next state as (type, id) (null: not checked). A rank's strings are checked against their
	// own type: title_sid 1, upper_hotkey_sid 2, lower_hotkey_sid 3, desc_sid 4 (dbstr_us.txt; the client reads the
	// title as type 1 and the description as type 4, hailstone-client src/game/alt_adv.h).
	const std::set<std::pair<int32, int32>>* strings = nullptr;
};

// The rules of 6.4 on the AA rows the next state holds. A rule is judged at the strictness of the rows it is about
// (a chain at the strictest of its ability and the ranks on it); unchanged rows are skipped unless check_all. Missing
// strings are warnings only. AA rows zones build no maps from (AA::BuildAlternateAdvancement refuses them: no enabled
// ability, ranks, effects or prerequisites while any AA row is left) are refused when the change touched AA rows
// (key "(all)"). Returns the number of errors added.
size_t CheckAa(const AaData& next, const AaCheckContext& ctx, Findings& out);

// An ability or rank the journal holds live and the next state deletes: refused ("disable it (enabled = 0)").
size_t CheckAaDeletes(const State& journal, const State& next, const Changes& changes, Findings& out);

// ---- Zones (9.3) -----------------------------------------------------------------------------------------------

// The abilities whose row changed, or that own a rank (on their chain from first_rank_id, in either version) whose
// row, effects or prerequisites changed, ascending. An ability only in one of the two counts as changed.
std::vector<uint32> AaChangedAbilities(const AaData& before, const AaData& after);

// Whether a client's AA window must be cleared and sent again in full (OP_HailstoneContent kind 5, slice R5b): a row
// the client may hold can no longer be replaced by a resend, because the zone sends nothing for it now. True when an
// enabled ability is gone or disabled, its first rank moved, a rank left its chain, or a change may hide it from
// someone who saw it: a bit taken from classes, races, deities or drakkin_heritage, status raised, category changed
// (shroud abilities are hidden outside a shroud), or a rank's expansion changed. Additions and edits that keep every
// row visible are resent ability by ability (AaChangedAbilities).
bool AaNeedsTableReset(const AaData& before, const AaData& after);

// Whether a zone builds the ability (AA::BuildAlternateAdvancement, the old query's `enabled` = 1). Validation refuses
// any other value than 0 or 1 on a row it judges (CheckAa), and every check here reads `enabled` through this.
inline bool AaEnabled(const AaData::Ability& a) { return a.enabled == 1; }

// At zone-in (slice R5b): whether a client with HAILSTONE_CAP_LIVE_TABLES that zoned here must have its AA table reset
// and sent again in full. It kept the table of the zone it left, and asks for none; if it was between zones when a
// change that needs a reset (AaNeedsTableReset) was swapped in, no zone sent it the reset. Its world hello named the
// content version its cache held (`client`, 0 = none): the table may be stale when that is below `floor` (the content
// version at which this zone last reset AA tables, or the first one it played by: it does not know what changed
// before), or above `now` (another content set). A login from character select (`zoning` false) asks for its table
// in full, and a zone without the feed (`now` 0) never resets.
inline bool AaZoneInNeedsReset(bool zoning, uint32 client, uint32 floor, uint32 now)
{
	return zoning && now != 0 && (client < floor || client > now);
}

} // namespace hs::content
