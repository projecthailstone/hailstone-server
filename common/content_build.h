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

// Building the content registry's segments (docs/server/content-registry.md, section 7.4): the SegmentWriter
// (slice R1), and the item and spell record builders with world's boot build (slice R2).

#include "common/content_feed.h"
#include "common/content_layout_hash.h"
#include "common/content_registry.h"
#include "common/fixed_memory_hash_set.h"
#include "common/item_data.h"
#include "common/repositories/aa_ability_repository.h"
#include "common/repositories/aa_rank_effects_repository.h"
#include "common/repositories/aa_rank_prereqs_repository.h"
#include "common/repositories/aa_ranks_repository.h"
#include "common/repositories/items_repository.h"
#include "common/spdat.h"

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Database;

namespace hs::content {

// What a write produced: the file name (in the set folder) and its manifest line's hash.
struct WrittenSegment {
	std::string name;
	uint64      body_hash = 0;
	uint64      body_size = 0;
};

struct ItemDeltaRecord {
	uint32       id      = 0;
	uint32       version = 0; // the content version the record last changed at
	bool         retired = false;
	EQ::ItemData record{};
};

struct SpellDeltaRecord {
	uint32             id      = 0;
	uint32             version = 0;
	bool               retired = false;
	SPDat_Spell_Struct record{};
};

// Writes one set's segment files into <root>/<set id>/. Every file is written under a ".tmp" name, synced, read back
// and its body hash checked, then published under its name; a file is never written in place, and a published
// segment or manifest is never replaced (section 7.1): publishing a name that exists fails. world is the only writer.
//
// Slices 2 to 3b publish version 0 again at every boot. World then, before it builds anything (and before any zone
// it launches can start): RemoveCurrent, Unpublish(0), writes the segments and the manifest, and WriteCurrent last.
// A zone that read the old "current" or manifest meanwhile finds a file gone or a body hash that differs from the
// manifest, and Registry::OpenCurrent reads "current" again until world has written it. Processes that still map
// the old files keep the old inodes.
class SegmentWriter {
public:
	SegmentWriter(std::string root, uint64 set_id, uint64 build_hash);

	const std::string& Dir() const { return m_dir; }

	// The items base: the FixedMemoryHashSet<EQ::ItemData> image exactly as SharedDatabase::LoadItems(void*, ...)
	// builds it (item_count elements, keys up to max_id), filled by `fill`, then the retired ids.
	bool WriteItemsBase(
		uint32 version, uint32 item_count, uint32 max_id,
		const std::function<void(EQ::FixedMemoryHashSet<EQ::ItemData>&)>& fill, std::vector<uint32> retired,
		WrittenSegment& out, std::string& error);

	// The spells base: `count` records indexed by id, then the retired ids.
	bool WriteSpellsBase(
		uint32 version, const SPDat_Spell_Struct* records, uint32 count, std::vector<uint32> retired,
		WrittenSegment& out, std::string& error);

	// Cumulative deltas over the base at base_version: every record changed or retired since that base.
	bool WriteItemsDelta(
		uint32 version, uint32 base_version, std::vector<ItemDeltaRecord> records, WrittenSegment& out,
		std::string& error);
	bool WriteSpellsDelta(
		uint32 version, uint32 base_version, std::vector<SpellDeltaRecord> records, WrittenSegment& out,
		std::string& error);

	bool WriteAa(uint32 version, const AaData& aa, WrittenSegment& out, std::string& error);

	// v<v>.<b>.manifest in the set folder.
	bool WriteManifest(const Manifest& m, std::string& error);

	// <root>/current.<build> (slice D5-2b), replaced by rename; with `legacy`, then <root>/current too, the copy a zone
	// from before D5-2b reads (world's applies write it; `world content:build-segments` of another release does not).
	static bool WriteCurrent(const std::string& root, const CurrentLine& c, std::string& error, bool legacy = true);
	// Removes <root>/current (absent is fine), so a registry without a build (Registry::SetBuild) waits until the next
	// WriteCurrent.
	static bool RemoveCurrent(const std::string& root, std::string& error);
	// Removes <root>/current.<build>, and <root>/current when it names that build (or cannot be read): the build's
	// zones wait for its next WriteCurrent, and another build's "current" is left alone (slice D5-2b).
	static bool RemoveCurrent(const std::string& root, uint64 build, std::string& error);
	// Removes version's manifest, then its segment files for this writer's build (absent ones are fine), so the
	// version can be published again. Only for a version "current" does not name.
	bool Unpublish(uint32 version, std::string& error);

	// Tests: called with the temp file's path after it is written and before it is checked and renamed.
	std::function<void(const std::string& tmp_path)> after_write;

private:
	bool Publish(const SegmentHeader& header, const std::string& body, WrittenSegment& out, std::string& error);

	std::string m_root;
	std::string m_dir;
	uint64      m_set   = 0;
	uint64      m_build = 0;
};

// ---- Records (section 7.4, slice R2) -----------------------------------------------------------------------------------

// The rules an item record is built under: the Items:Disable* rules and the old `variables` flags (disablelore,
// disablenodrop, disablenorent, disablenotransfer). World reads them once at boot and keeps them for the life of the
// process; they are part of the build hash, so changing one takes effect at the next world restart.
struct ItemBuildRules {
	bool disable_attuneable          = false;
	bool disable_bard_focus_effects  = false;
	bool disable_lore                = false;
	bool disable_no_drop             = false;
	bool disable_no_pet              = false;
	bool disable_no_rent             = false;
	bool disable_no_transfer         = false;
	bool disable_potion_belt         = false;
	bool disable_spell_focus_effects = false;
};

// The rules as this process has them now (RuleManager), plus the variable flags from `variables` (null: none).
ItemBuildRules ItemBuildRulesFromServer(Database* variables);

// The content layout hash this binary was compiled with (common/content_layout_hash.h, generated by
// utils/scripts/struct_abi.py content-layout; docs/server/hot-patch-ops.md 4.5 item 1, slice D5-2b): the offset,
// size and type of every field of EQ::ItemData and SPDat_Spell_Struct.
constexpr uint64 kContentLayoutHash = HS_CONTENT_LAYOUT_HASH;

// For live tests only: HS_CONTENT_LAYOUT=<16 hex digits> makes a process say another layout hash, so one build can
// play a second release whose layout differs (its BuildHash, its "current", the segments it accepts), as
// HS_SERVERTALK_WINDOW does for the servertalk window. The segments it then builds and maps are still this binary's
// bytes, so the override is safe with itself; it must never name a real release's layout.
constexpr const char* kLayoutEnv = "HS_CONTENT_LAYOUT";
// kContentLayoutHash, or HS_CONTENT_LAYOUT when it is set and valid (read once per process). `note` (optional) gets a
// line to log when the variable is set: the override, or why it was ignored.
uint64 ContentLayoutHash(std::string* note = nullptr);
// 16 hex digits, with or without 0x, not 0.
bool   ParseLayoutHash(std::string_view text, uint64& out);

// FNV-1a of sizeof(EQ::ItemData), sizeof(SPDat_Spell_Struct), kSegmentFormat, the rules and (since D5-2b) the content
// layout hash. Two builds whose segments can be read by each other have equal hashes under equal rules.
uint64 BuildHash(const ItemBuildRules& rules);
// BuildHash(rules) is BuildHash(rules, ContentLayoutHash()). The same under another layout hash (tests, LayoutReads).
uint64 BuildHash(const ItemBuildRules& rules, uint64 layout);

// Whether a binary of this layout reads segments of `build`: true when build is BuildHash(r) for some item rules r
// (there are 2^9) with this binary's sizes, segment format and layout hash (ContentLayoutHash(); slice D5-2b). World builds under the rules
// it read at boot, which a zone started later may not have; the layout is what decides whether the bytes are safe.
bool LayoutReads(uint64 build);
bool LayoutReads(uint64 build, uint64 layout);

// Legacy: today's conversion, every row accepted (the loop SharedDatabase::LoadItems(void*, ...) had). Strict
// validation (section 6.2) comes with slice R3b.
enum class Strictness { kLegacy };

struct Problem {
	uint32      id = 0;
	std::string column;
	std::string message;
	bool        error = false; // false: a warning
};

// One items row into its record, exactly as the old shared_memory loop built it: bools from ints, fields cleared by
// the rules, resists and stats clamped to int8, CombatEffects parsed from its string, long strings cut. Always true
// with legacy strictness.
bool BuildItem(
	const ItemsRepository::Items& row, const ItemBuildRules& rules, Strictness strictness, EQ::ItemData& out,
	std::vector<Problem>& problems);

// One spells_new row, given as the content feed's payload fields (the repository's columns in order; a NULL column
// is ""), into its record. damage_shield_type comes from damageshieldtypes. False when the row has too few fields
// (SPELL_LOAD_FIELD_COUNT or fewer).
bool BuildSpell(const std::vector<const char*>& fields, int32 id, uint8 damage_shield_type, SPDat_Spell_Struct& out);

// Splits a feed spell payload ('^' between fields) in place: every '^' in `line` becomes a NUL and `fields` points
// into it. True when the line has exactly the repository's kSpellLineFields fields; false when it does not, which a
// line joined from spells_new only does when a text field holds '^' (the fields after it are then shifted, so the
// row must not be built). The feed refuses such a row too.
bool SplitSpellLine(std::string& line, std::vector<const char*>& fields);

// The base repositories' All() returns an empty list when the query fails. Given the number of rows such a read
// returned, true when that is the table's real content: rows were read, or the table is empty. False, with `error`,
// when the table has rows (or cannot be counted).
bool ReadSucceeded(Database& db, const std::string& table, size_t rows, std::string& error);

// ---- World's boot build (slices 2 to 3b) --------------------------------------------------------------------------------

// What world reads from the content database to build version 0.
struct BootSource {
	std::vector<ItemsRepository::Items>     items;
	std::vector<std::pair<int32, std::string>> spell_lines;    // (id, feed payload), SpellsNewRepository's columns
	std::vector<std::pair<int32, uint8>>       damage_shields; // damageshieldtypes (spell id, type)
	AaData                                     aa;
	// Domains 16 and 17 hashed in SQL in the same snapshot as items and damage_shields (slice R3b): the baseline of
	// #content check, so it matches what the registry builds from. False (server_rows_error says why) when they could
	// not be read in one snapshot: the build goes on, and the checks judge every row as legacy.
	bool                                       server_rows_read = false;
	Rows                                       server_rows;
	std::string                                server_rows_error;
};

// Reads items, spells_new, damageshieldtypes and the four AA tables (items and damageshieldtypes with their hashes).
bool ReadBootSource(Database& content_db, BootSource& out, std::string& error);

// The four AA tables, disabled abilities included (the registry's AA file).
bool ReadAaTables(Database& content_db, AaData& out, std::string& error);
// The rows as ReadAaTables reads them, in the order given.
AaData AaDataFromRows(
	const std::vector<AaAbilityRepository::AaAbility>&         abilities,
	const std::vector<AaRanksRepository::AaRanks>&             ranks,
	const std::vector<AaRankEffectsRepository::AaRankEffects>& effects,
	const std::vector<AaRankPrereqsRepository::AaRankPrereqs>& prereqs);

// Domains 16 and 17 as hashed rows (ItemHashSql, DamageShieldHashSql; defined in content_validate.cpp), and since slice
// R5 the AA domains 18-21 (ReadAaHashes, content_aa.h), appended; on a failure `rows` is as it was.
bool ReadServerHashes(Database& content_db, Rows& rows, std::string& error);

struct BootReport {
	uint64                   build_hash  = 0;
	uint32                   items       = 0; // records in the items base
	uint32                   max_item_id = 0;
	uint32                   spells      = 0; // spell rows built
	uint32                   spell_count = 0; // records in the spells base (max id + 1)
	std::vector<std::string> warnings;        // rows skipped, and why
};

// What world does first at boot, before anything else (section 7.1, "Republishing"): removes every "current" of a build
// `mine` accepts (world passes LayoutReads: its layout under any item rules, since it has not read its rules yet) and
// the legacy "current" when it names such a build (or cannot be read), and version 0's manifests of those builds in set
// 0, so a zone of this layout started from here on waits for this boot's build instead of mapping the last boot's.
// Another layout's "current" and manifests are left alone (slice D5-2b: two releases side by side). Absent files are
// fine.
bool WithdrawBootVersion(const std::string& root, const std::function<bool(uint64)>& mine, std::string& error);

// Retires a release's content layout (slice D5-2b; `world content:retire-layout`): WithdrawBootVersion for every build
// `layout` reads (LayoutReads(build, layout): any item rules), so its current.<h> files, the legacy "current" when it
// names one of them, and its version 0 manifests go, and PruneSegments no longer keeps that release's versions. Run
// once no world or zone of that layout runs, and only when the two releases' layouts differ: by D5-6's commit (the old
// release's layout) or rollback (the new one's), or by hand for a release that is gone. Refuses this process's own
// layout unless `own` (the retired release's own binary retiring itself: `content:retire-layout own`).
bool RetireLayout(const std::string& root, uint64 layout, bool own, std::string& error);

// Builds and publishes version 0 of set 0 under root (section 7.4, "Boot, slices 2 to 3b"; tests and tools since R3c):
// removes this build's "current" and the legacy one, then version 0's manifest and segments of this build, and any
// segment or manifest of another build in the set folder; writes the items base, the spells base and the AA file, the
// manifest, and "current" (both names) last. Nothing is reused.
bool PublishBootVersion(
	const std::string& root, const ItemBuildRules& rules, const BootSource& source, BootReport& report,
	std::string& error);

// Write `bytes` to path through a synced temp file. replace: rename over an existing file ("current"); otherwise
// fail when path exists (a published file is never replaced).
bool WriteFileAtomic(const std::string& path, const std::string& bytes, bool replace, std::string& error);

} // namespace hs::content
