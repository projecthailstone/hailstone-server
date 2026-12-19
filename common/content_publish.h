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

// The registry's versions (docs/server/content-registry.md 7.1, 7.4 and 8.1; slice R3c). Since R3c items (16),
// spell server data (17) and spells (2) are journaled with the other domains, and an apply writes the segments of
// the version it makes: a cumulative delta over the last published version, or a new base when the delta passes
// Content:RegistryCompactPercent of its base. A content version that changed none of those three domains makes no
// segments: it plays by the last published version (the "registry version", at or below the content version).
//
// Pure file work over what RunApply read in its snapshot (common/content_apply.cpp calls it); the unit tests drive
// it with records built in memory.

#include "common/content_feed.h"
#include "common/content_registry.h"
#include "common/item_data.h"
#include "common/spdat.h"
#include "common/types.h"

#include <chrono>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace hs::content {

// The domains whose rows the registry's segments are built from: spells, items, spell server data, and since slice R5
// the four AA domains (the AA file).
constexpr bool RegistryDomain(uint8 domain)
{
	return domain == kDomainSpells || domain == kDomainItems || domain == kDomainSpellServer ||
		(domain >= kDomainAaAbility && domain <= kDomainAaRankPrereq);
}
constexpr uint32 kRegistryDomains = DomainBit(kDomainSpells) | DomainBit(kDomainItems) | DomainBit(kDomainSpellServer) |
	DomainBit(kDomainAaAbility) | DomainBit(kDomainAaRank) | DomainBit(kDomainAaRankEffect) |
	DomainBit(kDomainAaRankPrereq);

// Whether a row of domains 2, 16, 17 or 18-21 in state changed after version v (tombstones included): segments
// published at v no longer match the state.
bool RegistryChangedAfter(const State& state, uint32 v);

// The live items (domain 16) of state that changed after version `since` (0: every live item), ascending: the item
// rows a version's segments are built from.
std::vector<uint32> RegistryItemIds(const State& state, uint32 since);

// What to write.
struct RegistrySegments {
	uint64 set_id          = 0;
	uint32 version         = 0;
	uint64 build_hash      = 0;
	uint32 compact_percent = 25; // Content:RegistryCompactPercent
	// The published version of the same set and build this one lies over (the last one, normally), older than
	// `version`. Null: a full build (new bases of everything).
	Pin prev;
	// The records of retired ids that prev does not hold, built from history (slice R6: the row each had when it was
	// retired). Null: none.
	const std::map<uint32, EQ::ItemData>*       retired_items  = nullptr;
	const std::map<uint32, SPDat_Spell_Struct>* retired_spells = nullptr;
};

struct RegistryWritten {
	Manifest                 manifest;              // not written yet: WriteManifest after the journal commits
	bool                     items_base  = false;   // a new items base at this version
	bool                     spells_base = false;
	uint32                   items       = 0;       // item records in the version (base and delta)
	uint32                   item_delta  = 0;       // records in the items delta
	uint32                   spells      = 0;       // spell ids (max id + 1)
	uint32                   spell_delta = 0;
	size_t                   changed_items  = 0;    // records this version changed or retired
	size_t                   changed_spells = 0;
	size_t                   lost_retired   = 0;    // retired ids whose record no segment had (a full build)
	std::vector<std::string> warnings;
};

// Writes the item, spell and AA segments of state.version under <root>/<set>/ (any file of that version and build
// left by an earlier attempt is removed first), but not its manifest: the caller writes that once the journal has
// committed (SegmentWriter::WriteManifest(out.manifest)), so a manifest only ever names a committed version.
//   items:   the built record of every live item that changed after prev (every live item without prev)
//   shields: damageshieldtypes (spell id, type), all of them
//   aa:      the AA rows the version holds (content_aa.h AaForState); null: prev's (no AA row changed since prev)
// A retired id (a tombstone in state) keeps prev's record, flagged; without one, the record history gave
// (retired_items, retired_spells); without either it is left out and counted.
bool WriteRegistrySegments(
	const std::string&                         root,
	const RegistrySegments&                    s,
	const State&                               state,
	const std::map<uint32, EQ::ItemData>&      items,
	const std::unordered_map<int32, uint8>&    shields,
	const AaData*                              aa,
	RegistryWritten&                           out,
	std::string&                               error
);

// The manifest of a published version (set, version, build) under root.
bool ReadPublishedManifest(
	const std::string& root, uint64 set, uint32 version, uint64 build, Manifest& out, std::string& error);

// Removes, under root, every segment file and manifest the `keep` manifest does not name and that was last written
// longer than keep_for ago (Content:SegmentKeepMinutes): files of other versions, builds and sets. Since slice D5-2b
// the files of every version a "current" names (any build's current.<build>, and the legacy name) are kept too. A
// process that still maps a removed file keeps it (Linux keeps the inode). Empty set folders go too. Returns the files
// removed.
size_t PruneSegments(
	const std::string& root, const Manifest& keep, std::chrono::seconds keep_for, std::vector<std::string>* warnings);

} // namespace hs::content
