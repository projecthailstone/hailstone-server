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

// The quest scripts' file-level state as records (docs/server/zone-state.md 3.9, 5.2 section 19; slice S5-8). The
// capture itself walks a lua_State (zone/zone_state_lua_capture.h); this file is plain data: the records, their
// encoding, and the byte format of one captured value, which it can check and describe without Lua.
//
// Section 19 holds one record per loaded script (Lua package), kind 1 (lua_script), uid = LuaScriptUids(): the package
// name, the file it was loaded from, the checksum of that file's bytes, and either
// - entries: the script's globals (kind 1, by name) and the upvalues of its functions (kind 2, by the function's path
//   and the upvalue's name; a shared upvalue once), each with its value; or
// - refused: why the script's state cannot be carried (one line per value the capture refused). A refused script is
//   reset at a load, as #reloadquests does.
//
// A value (lua_entry.value) is bytes, one tag byte then its body:
//   'n' nil   'f' false   't' true
//   'i' integer: zigzag varint            'd' float: 8 bytes, little-endian IEEE double
//   's' string: varint length, bytes
//   'T' table: varint count, then count (key, value) pairs, keys sorted (booleans, numbers, strings: rule 5)
//   'U' table with a metatable: as 'T', then the metatable as a value (a table, or a reference to one)
//   'R' a table written before in the same script: varint id. Tables are numbered 1, 2, ... in the order they are
//       first written, across all the entries of one script, so a table two names share and a cycle are written once.
//   'O' a quest object: varint class (LuaObjectClass), varint entity id, 8 bytes uid, varint character id (all zero
//       for the entity list)
//   'F' one of the script's own functions as its load made it: string path (LuaPath below)
//   'M' a module: string name (package.loaded[name])
//   'G' a value of the global table: string name ("" is the global table itself)
//   For 'M' and 'G' the name may go on into the tables they hold: segments separated by a zero byte, each a string
//   key ("raid_util\0registry" is package.loaded.raid_util.registry), so a table a script shares with a module or
//   the global table stays that table and is not copied.
//   'F' paths: "g:" then the global's name, then steps: .name (a string key that is an identifier), ["..."] (any other
//   string key, with \ and " escaped), [1] [2.5] [true] (number and boolean keys), <mt> (the metatable), ^name (an
//   upvalue). So two different places never give one path.
// A key is a boolean, a number (not NaN) or a string.
//
// Kind 2 (lua_encounter, S5-9; section 19 at 1.1) is one loaded encounter (eq.load_encounter): its name, the file and
// checksum of its script (package "encounter_<name>", whose own state is a kind 1 record like any script's), and its
// event registrations (eq.register_*_event) in the zone's dispatch order, each as the package it is registered on
// ("npc_<type id>", "player", "item_<id>", "spell_<id>"; -1: every one), the event id and the function as a value
// ('F' path, 'G' or 'M' name: LuaCapture::NameFunction). A registration whose function has no such name (a function
// made at runtime) cannot be carried: the record then holds `refused` instead (one line per registration) and the
// encounter is not carried at a load. On load the encounter's script is loaded without its event_encounter_load, its
// state put back and each function registered again by its name.

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::zone_state {

class StateBuilder;

enum class LuaObjectClass : uint8 {
	kMob    = 1,
	kClient = 2,
	kNpc    = 3,
	kCorpse = 4,
	kBot    = 5,
	kMerc   = 6,
	kEntityList = 7, // the zone's entity list (eq.get_entity_list()): no entity, always the zone's own
};
const char *LuaObjectClassName(LuaObjectClass c);

// A quest object as a value names it (rule 1: entity id plus uid; a player also by character id, as S5-7 pairs them).
// All zero: a null object of that class (e.g. e.other of an event without one).
struct LuaObjectRef {
	LuaObjectClass cls = LuaObjectClass::kMob;
	uint16         entity_id = 0;
	uint64         uid = 0;
	uint32         character_id = 0;
	bool operator==(const LuaObjectRef &) const = default;
};

enum class LuaEntryKind : uint8 {
	kGlobal  = 1, // name: the global's name in the script's environment
	kUpvalue = 2, // function: the path of the function that holds it; name: the upvalue's name
};

struct LuaEntry {
	LuaEntryKind kind = LuaEntryKind::kGlobal;
	std::string  function;
	std::string  name;
	std::string  value; // the value's bytes (format above)
	bool operator==(const LuaEntry &) const = default;
};

// Why a value cannot be carried. `cause` is one of the kLuaCause* names (the report counts by it); `where` names the
// value ("upvalue event_say^state.list[3]").
struct LuaRefusal {
	std::string cause;
	std::string where;
	bool operator==(const LuaRefusal &) const = default;
};

inline constexpr const char *kLuaCauseFunction    = "function";      // a function made at runtime
inline constexpr const char *kLuaCauseCoroutine   = "coroutine";
inline constexpr const char *kLuaCauseUserdata    = "userdata";      // not a quest object (cause "userdata:<class>")
inline constexpr const char *kLuaCauseLightUser   = "lightuserdata";
inline constexpr const char *kLuaCauseKey         = "key";           // a table key that is not boolean, number, string
inline constexpr const char *kLuaCauseTooDeep     = "too deep";
inline constexpr const char *kLuaCauseTooLarge    = "too large";
inline constexpr const char *kLuaCauseUpvalueName = "upvalue name";  // two upvalues of one function share a name
inline constexpr const char *kLuaCauseAmbiguous   = "ambiguous function"; // two of the script's functions, one path

struct LuaScriptRecord {
	std::string package;  // the Lua package ("npc_12345", "player", "encounter_omm", ...)
	std::string filename; // the file its load read
	uint64      checksum = 0; // LuaChecksum of that file's bytes
	std::vector<LuaEntry>   entries; // in capture order (table ids run across them)
	std::vector<LuaRefusal> refused; // not empty: nothing is carried, the script is reset at a load
	bool operator==(const LuaScriptRecord &) const = default;
};

// One event registration of an encounter (S5-9).
struct LuaRegistration {
	std::string target;    // the package the event is registered on: "npc_123", "player", "item_-1", ...
	uint32      event = 0; // QuestEventID
	std::string function;  // the function as a value ('F' / 'G' / 'M')
	uint32      position = 0; // its index in its target's list at the save: the dispatch order across encounters
	bool operator==(const LuaRegistration &) const = default;
};

struct LuaEncounterRecord {
	std::string name;         // the encounter's name (eq.load_encounter)
	std::string filename;     // the file of its script, empty when none loaded
	uint64      checksum = 0; // LuaChecksum of that file
	std::vector<LuaRegistration> registrations; // in dispatch order: targets in name order, each in its list's order
	std::vector<LuaRefusal>      refused;       // not empty: not carried (registrations then empty)
	bool operator==(const LuaEncounterRecord &) const = default;
};

struct LuaState {
	std::map<std::string, LuaScriptRecord>    scripts;    // by package
	std::map<std::string, LuaEncounterRecord> encounters; // by name (S5-9)
	bool operator==(const LuaState &) const = default;
};

// The package of an encounter's script.
inline std::string LuaEncounterPackage(const std::string &name) { return "encounter_" + name; }

// The checksum a record carries: FNV-1a 64 of the script file's bytes as read.
uint64 LuaChecksum(std::string_view bytes);

// Each package's record uid: ContentUid(kKindLuaScript, the low 32 bits of Fnv1a64(package)), the next free id on a
// collision, packages taken in name order (so the same set of packages always gets the same uids).
std::map<std::string, uint64> LuaScriptUids(const std::vector<std::string> &packages);

// Each encounter record's uid: as LuaScriptUids with kKindLuaEncounter and the encounter names.
std::map<std::string, uint64> LuaEncounterUids(const std::vector<std::string> &names);

// One record's fields. Exposed for tests.
Fields EncodeLuaScript(const LuaScriptRecord &r);
Fields EncodeLuaEncounter(const LuaEncounterRecord &r);

// Adds section 19 to `builder`: one record per script.
void AddLua(StateBuilder &builder, const LuaState &state);

// Reads section 19. A record kind this build does not know is skipped and named in `skipped`. False on a malformed
// record: a field of the wrong wire type, an entry of an unknown kind, an entry whose value does not read
// (CheckLuaValues), a script with both entries and refusals, a package twice, a uid that is not LuaScriptUids' for its
// package; an encounter with no name, twice, at another uid than LuaEncounterUids', with both registrations and
// refusals, or with a registration whose function is not an 'F', 'G' or 'M' value or has no target.
bool ReadLua(const Blob &blob, LuaState &out, std::vector<std::string> &skipped, std::string &error);

// What a load does with a script's record, given the checksum of the script as loaded here: put its state back, or
// reset the script because its file changed since the save (whatever the record holds) or its state was refused.
enum class LuaLoadAction : uint8 { kApply, kResetChanged, kResetRefused };
LuaLoadAction DecideLuaLoad(uint64 checksum_here, const LuaScriptRecord &r);
// The same for an encounter (S5-9): carried only when its script here is the one saved (`loaded_here`: the script
// loads here, with `checksum_here`) and nothing was refused, in its registrations or in its script's state (`script`:
// the script's kind 1 record, nullptr when it had nothing of its own). Its reason in `why` otherwise.
LuaLoadAction DecideEncounterLoad(bool loaded_here, uint64 checksum_here, const LuaEncounterRecord &r,
	const LuaScriptRecord *script, std::string &why);

// The dispatch order of one target's registration list after a load set up the encounters in `carried` (each puts
// its saved registrations at the end of their lists, in its record's order). `list`: each entry's encounter name, in
// the list's order now. Returns the indexes of `list` in the order to dispatch them: the entries of carried encounters
// take their saved positions (in saved order), and every other entry (an encounter kept as it is here) fills the
// positions left over, in the order they are in now. Saved positions count a kept encounter's entries too, so a list
// saved as [carried, kept] comes back as [carried, kept] although the load appended the carried entry after the kept
// one. So encounters that shared a target dispatch in their saved order again, whatever order the load set them up in.
std::vector<size_t> LoadedRegistrationOrder(const std::string &target, const std::vector<std::string> &list,
	const std::map<std::string, LuaEncounterRecord> &records, const std::set<std::string> &carried);

// What a load does with the script of an encounter that did not carry (no encounter entity here, or its Lua side
// refused) when the state has a record of that script's own state: kApply puts the saved state back (the encounter is
// live here and kept, so the script goes back to the saved state as every other script does); kReset loads the script
// again (the encounter is not live here: the next eq.load_encounter starts from a fresh script, not from mid-fight
// locals); kNone when the script is not loaded here (nothing to do).
enum class UncarriedScriptAction : uint8 { kNone, kApply, kReset };
UncarriedScriptAction DecideUncarriedEncounterScript(bool script_loaded_here, uint64 checksum_here,
	bool encounter_live_here, const LuaScriptRecord &r);

// The values of one script's entries, checked without Lua: every value reads to its end, back-references name a table
// already written, keys are booleans, numbers or strings, a metatable is a table. `tables`: how many tables the
// entries write.
bool CheckLuaValues(const LuaScriptRecord &r, std::string &error, size_t *tables = nullptr);

// A value as text for #zonestate lua and the tests: 'T' and 'U' as {k=v,...} (at most `max_items` items each, then
// "..."), 'R' as @id, 'O' as <NPC 123 uid 0x...>, 'F' as fn:path, 'M' as module:name, 'G' as _G.name. Empty on bytes
// that do not read.
std::string DescribeLuaValue(std::string_view bytes, size_t max_items = 8);
// Each entry's value as text, the table ids running across the entries as they are written (an entry may refer back to
// a table an earlier one wrote). An entry that does not read is empty, and so is every one after it.
std::vector<std::string> DescribeLuaEntries(const LuaScriptRecord &r, size_t max_items = 8);

// ---------------------------------------------------------------------------------------------------------------------
// The refusal report (zone-state.md 15, question 4.14): over many scripts, how many carry fully and how many are
// refused, by cause. A cause counts once per script however many of its values it refuses.

struct LuaRefusalReport {
	size_t scripts = 0;          // scripts captured
	size_t carried = 0;          // with nothing refused
	size_t refused = 0;          // with something refused
	size_t entries = 0;          // values carried (scripts that carry)
	std::map<std::string, size_t> scripts_by_cause; // cause (userdata causes with their class) -> scripts
	std::map<std::string, size_t> values_by_cause;  // cause -> refused values

	void Add(const LuaScriptRecord &r);
	// The report as lines: totals, then the causes by number of scripts, most first.
	std::vector<std::string> Lines() const;
};

} // namespace hs::zone_state
