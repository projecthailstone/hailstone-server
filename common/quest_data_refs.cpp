#include "common/quest_data_refs.h"

#include "common/database.h"

#include <fmt/format.h>

#include <cstdlib>

namespace hs::quests::data {

namespace {

constexpr size_t kBatch = 1000;

const char* TableOf(kinds::Ref ref)
{
	switch (ref) {
	case kinds::Ref::Item: return "items";
	case kinds::Ref::Faction: return "faction_list";
	case kinds::Ref::Spell: return "spells_new";
	case kinds::Ref::Task: return "tasks";
	case kinds::Ref::NpcType: return "npc_types";
	case kinds::Ref::None: break;
	}
	return nullptr;
}

// runs `sql_prefix` + "(id,id,...)" in batches; `row` gets each result row
template <typename F>
bool InBatches(Database& db, const std::string& sql_prefix, const std::set<uint32>& ids, std::string& error, F row)
{
	auto it = ids.begin();
	while (it != ids.end()) {
		std::string list;
		for (size_t n = 0; n < kBatch && it != ids.end(); ++n, ++it) {
			list += (list.empty() ? "" : ",") + std::to_string(*it);
		}
		auto r = db.QueryDatabase(sql_prefix + "(" + list + ")");
		if (!r.Success()) {
			error = r.ErrorMessage();
			return false;
		}
		for (auto rr = r.begin(); rr != r.end(); ++rr) {
			row(rr);
		}
	}
	return true;
}

const char* RefNoun(kinds::Ref ref)
{
	switch (ref) {
	case kinds::Ref::NpcType: return "NPC type";
	default: return kinds::RefName(ref);
	}
}

} // namespace

bool DbRefLookup::Existing(kinds::Ref ref, bool reward, const std::set<uint32>& ids, std::set<uint32>& out,
	std::string& error)
{
	(void) reward; // retirement arrives with the content registry (R3b)
	const char* table = TableOf(ref);
	if (!table) {
		return true;
	}
	return InBatches(db_, fmt::format("SELECT id FROM {} WHERE id IN ", table), ids, error, [&](auto& row) {
		out.insert(static_cast<uint32>(std::strtoul((*row)[0], nullptr, 10)));
	});
}

bool DbRefLookup::StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string& error)
{
	return InBatches(db_, "SELECT id, stacksize FROM items WHERE id IN ", ids, error, [&](auto& row) {
		out[static_cast<uint32>(std::strtoul((*row)[0], nullptr, 10))] = (*row)[1] ? std::atoi((*row)[1]) : 0;
	});
}

bool DbRefLookup::ReferencedNames(std::set<std::string>& out, bool& known, std::string& error)
{
	known = false;
	auto c = db_.QueryDatabase(
		"SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() "
		"AND TABLE_NAME = 'quest_scripts' AND COLUMN_NAME = 'data_name'"
	);
	if (!c.Success()) {
		error = c.ErrorMessage();
		return false;
	}
	if (c.RowCount() == 0 || std::atoi(c.begin()[0]) == 0) {
		return true;
	}
	// scripts not scanned since they changed (or since data_name was added) have no data_name yet: the next zone
	// load fills them (common/database/script_store.h, IsStale). Until then nothing is warned as unreferenced.
	auto s = db_.QueryDatabase(
		"SELECT COUNT(*) FROM quest_scripts WHERE (handlers IS NULL OR attach_sum IS NULL OR attach_sum <> checksum) "
		"AND path NOT LIKE 'lua\\_modules/%' AND path NOT LIKE 'plugins/%' AND path NOT LIKE 'mods/%'"
	);
	if (!s.Success()) {
		error = s.ErrorMessage();
		return false;
	}
	if (s.RowCount() > 0 && s.begin()[0] && std::atoi(s.begin()[0]) > 0) {
		return true;
	}
	auto r = db_.QueryDatabase("SELECT DISTINCT data_name FROM quest_scripts WHERE data_name IS NOT NULL");
	if (!r.Success()) {
		error = r.ErrorMessage();
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		out.insert(row[0] ? row[0] : "");
	}
	known = true;
	return true;
}

bool CheckReferences(std::vector<CompileResult>& results, RefLookup& lookup, std::string& error)
{
	// every id per (kind, reward use), looked up once
	std::map<std::pair<kinds::Ref, bool>, std::set<uint32>> wanted;
	std::set<uint32> handin_items;
	for (const auto& r : results) {
		for (const auto& use : r.refs) {
			wanted[{use.ref, use.reward}].insert(use.id);
		}
		for (const auto& h : r.handins) {
			for (const auto& [id, count] : h.items) {
				handin_items.insert(id);
			}
		}
	}
	std::map<std::pair<kinds::Ref, bool>, std::set<uint32>> found;
	for (const auto& [key, ids] : wanted) {
		if (!lookup.Existing(key.first, key.second, ids, found[key], error)) {
			return false;
		}
	}
	std::map<uint32, int> stacks;
	if (!handin_items.empty() && !lookup.StackSizes(handin_items, stacks, error)) {
		return false;
	}
	std::set<std::string> referenced;
	bool known = false;
	if (!lookup.ReferencedNames(referenced, known, error)) {
		return false;
	}

	for (auto& r : results) {
		const std::string prefix = r.name.empty() ? std::string("quest") : "quest " + r.name;
		for (const auto& use : r.refs) {
			if (found[{use.ref, use.reward}].count(use.id)) {
				continue;
			}
			r.errors.push_back(fmt::format("{} {}: {} {} does not exist", prefix, use.where, RefNoun(use.ref), use.id));
		}
		for (const auto& h : r.handins) {
			// slots the hand-in needs: one per non-stackable item, one per stack of the others
			uint64 slots = 0;
			bool all_known = true;
			for (const auto& [id, count] : h.items) {
				auto it = stacks.find(id);
				if (it == stacks.end()) {
					all_known = false;
					break;
				}
				const uint64 per = it->second <= 1 ? 1 : static_cast<uint64>(it->second);
				slots += (count + per - 1) / per;
			}
			if (all_known && slots > kMaxHandinsPerRule) {
				r.warnings.push_back(fmt::format(
					"{} {}: the hand-in needs {} trade slots, more than the {} an NPC trade has; it can never fire",
					prefix, h.where, slots, kMaxHandinsPerRule
				));
			}
		}
		if (known && !r.name.empty() && !referenced.count(r.name)) {
			r.warnings.push_back(prefix + ": no script calls quest.data(\"" + r.name + "\")");
		}
		if (!r.errors.empty()) {
			r.body.clear(); // an error refuses the quest: no compiled form to publish
			r.hash = 0;
		}
	}
	return true;
}

} // namespace hs::quests::data
