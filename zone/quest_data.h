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

// Quest data in the zone (docs/server/quest-data.md 3.8, 4.3 and 4.4; slice Q6). The zone runs only what world
// published in hs_quest_published, never the drafts.
//
//   quest.data(name [, hooks])  an NPC script's say and trade are quest data `name` (the engine, zone/lua/
//                               hs_quest_data.lua, installs event_say / event_trade in the script's env). Only while
//                               an npc_<id> package loads, from its main chunk.
//   script load                 the first quest.data of a Lua state reads, in one query, every published quest the
//                               zone's scripts name (quest_scripts.data_name under <zone>/ or global/); a name not in
//                               that batch is read alone. A name that is not published attaches nothing until an
//                               apply publishes it.
//   Prepare / Swap / Drop       the prepare/swap pair at the registry's swap point (zone/zone_content_registry.h) for
//                               domain 22: Prepare reads what changed and loads every body (all or nothing, nothing
//                               swaps); Swap, at the tick boundary, puts them in and edits the attached envs; Drop
//                               forgets a prepare that another domain's failure undid.
//
// Everything runs on the zone thread. Nothing here reads zone globals: the zone wires the database, its short name and
// its content version in (zone/quest_data_zone.cpp), the unit tests their own (tests/quest_data_zone_test.h).

#include "common/types.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct lua_State;
class Database;

namespace hs::quests::data {

// One row of hs_quest_published as the zone reads it.
struct PublishedRow {
	std::string name;
	uint32      version = 0;
	uint64      hash    = 0; // FNV-1a of body
	bool        deleted = false;
	std::string body;
	bool        has_say   = false; // the compiled quest's say / trade rules (the Find window's flags, slice Q10)
	bool        has_trade = false;
};

// Where the zone reads published quest data. The real one is SQL on the content database.
class PublishedSource {
public:
	virtual ~PublishedSource() = default;
	// The live rows every script under <zone>/ or global/ names (quest_scripts.data_name).
	virtual bool ReadZone(const std::string& zone, std::vector<PublishedRow>& out, std::string& error) = 0;
	// These names' rows, tombstones included, written above version `since` (0: whatever their version).
	virtual bool ReadNames(
		const std::vector<std::string>& names, uint32 since, std::vector<PublishedRow>& out, std::string& error
	) = 0;
};
std::unique_ptr<PublishedSource> MakeSqlPublishedSource(Database& db);

class ZoneQuests {
public:
	static ZoneQuests& Instance();

	// --- wiring (zone boot, or a test) ---
	void SetSource(std::unique_ptr<PublishedSource> source) { m_source = std::move(source); }
	// The zone's short name, for the batch read ("" reads no batch).
	void SetZoneName(std::function<std::string()> zone) { m_zone = std::move(zone); }
	// The content set and version the zone plays by now (ZoneContentFeed::SetId, Version).
	void SetServed(std::function<std::pair<uint64, uint32>()> served) { m_served = std::move(served); }

	// --- the Lua state (zone/lua_parser.cpp) ---
	// A new quest state (boot, #reloadquests): everything loaded into the old one is forgotten, a pending prepare too.
	void OnNewState(lua_State* L);
	// LuaParser::LoadScript: the package whose main chunk runs now. Returns the one it replaces (EndLoad puts it back).
	std::string BeginLoad(const std::string& package);
	void        EndLoad(const std::string& previous);
	// After the package's chunk ran: every say or trade the data has rules for is still the data's (D.check). False
	// with why when the script defines one in Lua as well: the load fails.
	bool AfterLoad(const std::string& package, std::string& error);
	// quest.data, registered in the quest table (lua_register_quest_api_raw).
	static int LuaQuestData(lua_State* L);
	// Which quest data owns the function at `index` ("" when none, or the engine is not loaded): QuestRegister
	// refuses to overwrite one.
	static std::string OwnerOf(lua_State* L, int index);

	// --- the prepare/swap pair (domain 22) ---
	// reread_all: the version moved without naming its domains. A changed set, or a lower version, also rereads every
	// loaded name; otherwise only rows written above the version the tables are current at.
	bool Prepare(uint64 set_id, uint32 version, bool reread_all, std::string& error);
	void Swap();
	void Drop();
	// Called after each Swap that changed anything (the Find window's cache, slice Q10).
	void SetOnSwap(std::function<void()> f) { m_on_swap = std::move(f); }
	// S5-19: moves each time quest data was loaded or swapped into the Lua state (a continuous copy captures every
	// script again: the data lives in the packages' tables, changed without any of their handlers running)
	uint64 Changes() const { return m_changes; }

	// --- #questdata ---
	// D.trace: which rule fired or why none did. Null turns it off.
	using TraceSink = std::function<void(const std::string& name, const std::string& event, const std::string& text)>;
	void SetTrace(TraceSink sink);
	bool Tracing() const { return static_cast<bool>(m_trace); }
	void EmitTrace(const std::string& name, const std::string& event, const std::string& text);
	// The quest data names attached in a package's env (sorted); empty when its script uses none or is not loaded.
	std::vector<std::string> NamesOf(const std::string& package);
	// One line per fact about a quest: published version, rule counts, hooks, and whether the package's handlers are
	// the data's.
	std::vector<std::string> Describe(const std::string& name, const std::string& package);
	uint64 SetId() const { return m_set; }
	uint32 Seen() const { return m_seen; }
	size_t LoadedCount() const { return m_loaded.size(); }
	bool   IsLoaded(const std::string& name, uint32* version = nullptr) const;

	// --- the Find window (zone/hailstone_quest_npcs.cpp, slice Q10) ---
	// What this quest state plays for quest data `name`: true with the held version's has_say / has_trade, or with
	// both false for a name a script attached that is not held (unpublished, deleted, or a version the zone refused).
	// False when the state has not read the name (no script attached it, the batch did not load it): the script
	// loading later reads the published row, so the caller takes that row's flags.
	bool Running(const std::string& name, bool& has_say, bool& has_trade) const;

private:
	struct Held {
		uint32 version   = 0;
		uint64 hash      = 0;
		bool   has_say   = false;
		bool   has_trade = false;
	};

	bool   PushEngine(lua_State* L); // the engine table on top of L's stack (L: m_L or one of its threads)
	void   EnsureLoaded(lua_State* L, const std::string& name); // the batch at a state's first call, then the name alone
	size_t LoadRows(lua_State* L, const std::vector<PublishedRow>& rows);
	void   InstallTrace(lua_State* L);

	std::unique_ptr<PublishedSource>                m_source;
	std::function<std::string()>                    m_zone;
	std::function<std::pair<uint64, uint32>()>      m_served;
	std::function<void()>                           m_on_swap;
	TraceSink                                       m_trace;

	lua_State*                                      m_L = nullptr;
	uint64                                          m_changes = 0;
	bool                                            m_engine_ready = false;
	std::string                                     m_loading;          // the package loading now
	std::set<std::string>                           m_attached_packages; // packages that called quest.data
	bool                                            m_batch_done = false;
	std::set<std::string>                           m_known;  // every name a script attached (published or not)
	std::set<std::string>                           m_tried;  // names read alone
	std::set<std::string>                           m_unpublished_logged;
	std::map<std::string, Held>                     m_loaded; // what the engine holds
	uint64                                          m_set  = 0; // the content version the tables are current at
	uint32                                          m_seen = 0;

	bool                                            m_has_staged = false;
	uint64                                          m_pending_set = 0;
	uint32                                          m_pending_version = 0;
	std::map<std::string, std::optional<Held>>      m_staged; // nullopt: removed at the swap
};

// The zone's wiring (zone/quest_data_zone.cpp): the content database, the zone's short name and content version, and
// the prepare/swap pair for domain 22 at the registry's swap point. Call once at zone boot, before quests load.
void InitZone();

} // namespace hs::quests::data
