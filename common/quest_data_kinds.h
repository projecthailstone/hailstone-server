#pragma once

// The kind registry of quest data (docs/server/quest-data.md sections 3.4, 3.5 and 9): every condition and action
// kind, its arguments with their types, ranges and references, and its forms. The compiler validates with this table,
// `world quest-data:schema` prints it as JSON Schema, and the editors draw their forms from that schema. Adding a kind
// is one entry here plus its engine function (zone/lua/hs_quest_data.lua).
//
// No database and no logging: the quest test runner links this file.

#include <string>
#include <string_view>
#include <vector>

namespace hs::quests::data::kinds {

enum class ArgType {
	Int,     // a JSON integer in [min, max]
	Number,  // a JSON number in [min, max]
	Bool,
	String,  // UTF-8 text, length in bytes in [min, max]
	Name,    // an identifier: [A-Za-z_][A-Za-z0-9_]*, 1-64 bytes (hook names)
	Text,    // a reply template (3.6), at least min bytes
	Enum,    // one of `values`
	Scalar,  // a string (at most max bytes) or an integer
	IntList, // an array of integers in [min, max], between `count_min` and `count_max` of them
	Target,  // "self" or an integer in [min, max]
};

// What an id argument names; the reference check (quest_data_refs.cpp) looks it up in the content tables.
enum class Ref { None, Item, Faction, Spell, Task, NpcType };

struct ArgSpec {
	const char* name;
	ArgType type;
	bool required;
	double min;
	double max;
	Ref ref;
	const char* values;  // Enum: comma-separated values; else nullptr
	const char* forms;   // comma-separated forms this argument belongs to (required/allowed only there); nullptr = all
	const char* label;
	int count_min = 0;   // IntList
	int count_max = 0;
};

struct KindSpec {
	const char* name;
	bool condition;              // a condition (3.4) or an action (3.5)
	const char* label;
	const char* forms;           // comma-separated, the default first; nullptr when the kind has no form
	std::vector<ArgSpec> args;   // in the order the compiled form writes them; `form` and `not` are not listed here
};

const std::vector<KindSpec>& Conditions();
const std::vector<KindSpec>& Actions();
const KindSpec* FindCondition(std::string_view name);
const KindSpec* FindAction(std::string_view name);

// "item", "faction", "spell", "task", "npc_type"; "" for None
const char* RefName(Ref ref);

// Is `value` one of the comma-separated `list`?
bool InList(const char* list, std::string_view value);
std::vector<std::string> SplitList(const char* list);

// The quest document (3.2) with every kind, as JSON Schema (draft 2020-12), keys sorted, tab-indented. Extension
// keywords for the editors: "x-label" (a label), "x-ref" (what an id names), "x-forms" (the forms an argument belongs
// to), "x-template" (a reply template, 3.6).
std::string SchemaJson();

} // namespace hs::quests::data::kinds
