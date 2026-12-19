#pragma once

// The Find window's quest NPCs, answered by the zone (docs/server/hailstone-native.md section 3), which
// hailstone.lua answered before. OP_HsQuestNpcsRequest 0x1436 {u32 'HSQN'; u16 version 1} is answered with
// OP_HsQuestNpcs 0x1437 {u32 magic; u16 version 1; u16 count; count x {u8 flags; u8 length; name}}: the zone's NPC
// type names whose quest script takes hand-ins (flag 1) or talks (flag 2). The zone side is
// zone/hailstone_quest_npcs.{h,cpp}; what it decides without a zone is here, so the tests link it.

#include "common/types.h"

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace hs::questnpcs {

constexpr uint32 kMagic   = 0x4e515348; // "HSQN" on the wire
constexpr uint16 kVersion = 1;

constexpr uint8 kFlagTrade = 1; // takes hand-ins (event_trade)
constexpr uint8 kFlagSay   = 2; // talks (event_say)

constexpr size_t kMaxNpcs    = 4000; // names in a reply, as the script (the count is a u16)
constexpr size_t kMaxNameLen = 64;   // a name is cut to this, as the script

constexpr uint32 kMaxRequests   = 3; // answered per character in a window, as the script
constexpr uint32 kWindowSeconds = 10;

struct Npc {
	std::string name;
	uint8       flags = 0;

	bool operator==(const Npc& o) const { return name == o.name && flags == o.flags; }
};

// A request the zone answers: at least 6 bytes, starting with the magic (the version is not checked, as the script).
bool ValidRequest(const uint8* data, size_t size);

// The list from (name, flags) pairs: names cut to kMaxNameLen, empty names and flags 0 dropped, flags of one name
// ORed, sorted by name (so a rebuild that finds the same NPCs gives the same bytes), at most kMaxNpcs names.
std::vector<Npc> Merge(const std::vector<std::pair<std::string, uint8>>& found);

// The 0x1437 bytes. Names longer than 255 bytes are cut (Merge already cuts them to 64).
std::vector<uint8> Encode(const std::vector<Npc>& npcs);

// The stems, below a quest folder and without extension, where the zone looks for an NPC type's own quest script,
// in QuestParserCollection::GetQIByNPCQuest's order without the three default scripts:
// zone/v<version>/<id>, .../<name>, .../<name>_<id>, then zone/..., then global/... . A '`' in the name is '-'.
std::vector<std::string> CandidateStems(const std::string& zone, uint32 version, uint32 npc_type_id, std::string name);

// The three default script stems GetQIByNPCQuest tries after an NPC's own ones in each quest folder:
// zone/v<version>/default, zone/default, global/default.
std::vector<std::string> DefaultStems(const std::string& zone, uint32 version);

// The handler flags of the script the zone runs for an NPC type, in GetQIByNPCQuest's order: for each quest folder
// (dirs) its own-script stems, then its defaults; `find(path)` gives the flags of the `.lua` script at a path,
// nullopt when there is none. An own script gives its flags. A default found first gives 0: the engine runs it
// for every NPC without a script of its own, so it does not mark one NPC (and an own script in a later folder is
// never run). The last folder's defaults are not looked up, since they would give 0 anyway.
uint8 ScriptFlags(
	const std::vector<std::string>&                                  dirs,
	const std::vector<std::string>&                                  stems,
	const std::vector<std::string>&                                  defaults,
	const std::function<std::optional<uint8>(const std::string&)>& find
);

// The script the zone runs as an NPC type's own (docs/server/quest-data.md 10, slice Q10): its handler mask from
// the static scan (ScriptStore::Handlers) and the quest data it names (ScriptStore::DataName, "" when none).
struct Script {
	uint8       handlers = 0;
	std::string data_name;
};

// ScriptFlags' walk, giving the script found: an own script in GetQIByNPCQuest's order, nullopt when there is none or
// a default is found first (the engine runs that one for every NPC without its own).
std::optional<Script> FindScript(
	const std::vector<std::string>&                                   dirs,
	const std::vector<std::string>&                                   stems,
	const std::vector<std::string>&                                   defaults,
	const std::function<std::optional<Script>(const std::string&)>& find
);

// The flags a published quest data row gives (hs_quest_published.has_trade, has_say): 1 hand-ins, 2 talks. A
// tombstone or a disabled quest has neither.
constexpr uint8 DataFlags(bool has_trade, bool has_say)
{
	return static_cast<uint8>((has_trade ? kFlagTrade : 0) | (has_say ? kFlagSay : 0));
}

// An NPC's flags: its script's handlers ORed with the DataFlags of the quest data the script names (`data`: by name,
// the published live rows; a name not in it, unpublished or deleted, gives nothing). hailstone-native.md section 3:
// flags = HandlersOf(key) | DataFlags(data_name).
uint8 Flags(const Script& script, const std::map<std::string, uint8>& data);

// The read of hs_quest_published's flags for quest data names (the zone runs it on the content database; the tests
// on a fake). Names go kPublishedBatch to a query; only live rows (deleted = 0) count.
constexpr size_t kPublishedBatch = 500;
struct PublishedFlagsRow {
	std::string name;
	bool        has_trade = false;
	bool        has_say   = false;
};
// The query for one batch, each name passed through `escape` (the database's).
std::string PublishedFlagsSql(
	const std::vector<std::string>& batch, const std::function<std::string(const std::string&)>& escape
);
// The DataFlags of each name with a live row, into `out` (a name without one is absent). `query` runs one batch's SQL
// and appends its rows; false (a failed query) stops the read: `out` keeps the batches read before it, and false is
// returned.
bool PublishedDataFlags(
	const std::vector<std::string>&                                                                    names,
	const std::function<std::string(const std::string&)>&                                              escape,
	const std::function<bool(const std::string& sql, std::vector<PublishedFlagsRow>& rows)>&          query,
	std::map<std::string, uint8>&                                                                      out
);

// Requests counted in a fixed window (hs::settings::RequestWindow's rule, three in 10 s).
class RequestWindow {
public:
	bool Allow(uint32 now_ms);
	bool FirstOver() const { return count_ == kMaxRequests + 1; }

private:
	bool   started_  = false;
	uint32 start_ms_ = 0;
	uint32 count_    = 0;
};

} // namespace hs::questnpcs
