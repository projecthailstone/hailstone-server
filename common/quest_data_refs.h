#pragma once

// Reference checks of compiled quest data (docs/server/quest-data.md section 6): the items, factions, spells, tasks
// and NPC types a quest names exist; a trade rule whose non-stackable items need more than 4 slots is warned; a quest
// that no script names is warned. The lookups are behind RefLookup so the checks run against the database
// (DbRefLookup), against the next state of an apply (slice Q5 supplies its own), or against a fake in tests.

#include "common/quest_data_compile.h"

#include <map>
#include <set>
#include <string>
#include <vector>

class Database;

namespace hs::quests::data {

class RefLookup {
public:
	virtual ~RefLookup() = default;
	// Of `ids`, those that exist as `ref`. For reward use (`reward`), an item or spell the registry has retired
	// counts as missing (content-registry.md 6.5; DbRefLookup has no retirement until the registry slices land).
	virtual bool Existing(kinds::Ref ref, bool reward, const std::set<uint32>& ids, std::set<uint32>& out,
		std::string& error) = 0;
	// items.stacksize of the given ids that exist
	virtual bool StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string& error) = 0;
	// Quest names some script calls quest.data() with (quest_scripts.data_name). `known` false when that is not
	// recorded (no column, or scripts not scanned since they changed): then no quest is warned as unreferenced.
	virtual bool ReferencedNames(std::set<std::string>& out, bool& known, std::string& error) = 0;
};

// Lookups in the content database: items, faction_list, spells_new, tasks, npc_types, quest_scripts.
class DbRefLookup : public RefLookup {
public:
	explicit DbRefLookup(Database& db) : db_(db) {}
	bool Existing(kinds::Ref ref, bool reward, const std::set<uint32>& ids, std::set<uint32>& out,
		std::string& error) override;
	bool StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string& error) override;
	bool ReferencedNames(std::set<std::string>& out, bool& known, std::string& error) override;

private:
	Database& db_;
};

// Adds reference errors and warnings to every result (one batch of lookups for all of them). False only when a
// lookup fails (`error`); quests with compile errors are checked too. A result that has an error afterwards has no
// body and hash 0, as after Compile.
bool CheckReferences(std::vector<CompileResult>& results, RefLookup& lookup, std::string& error);

} // namespace hs::quests::data
