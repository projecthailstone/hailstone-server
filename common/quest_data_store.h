#pragma once

// Quest data drafts (docs/server/quest-data.md, sections 3.1 and 3.2): keyword conversations and turn-ins as
// data, kept in six content tables: hs_quest, hs_quest_rule, hs_quest_keyword, hs_quest_handin, hs_quest_cond and
// hs_quest_action (hs_quest_published, what zones run, is the publish code's, not this file's).
//
// One quest is one document: its canonical JSON. The same bytes are the git file quest_data/<name>.json, the
// journal's hashed value, the history row, the change set row and the editor's form model. Export then import then
// export is byte-identical.
//
// Nothing outside this file writes the draft tables. This file checks structure only (names, known enum values,
// types, sizes the columns can hold); the compiler and its kind registry (quest-data.md section 6) check kinds,
// arguments, limits and references.

#include "common/quest_data_format.h"
#include "common/types.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

class DBcore;

namespace hs::quests::data {

constexpr const char* kFolder = "quest_data/"; // in a quests folder; the script store does not store it as scripts
constexpr size_t      kMaxArgsBytes = 65535; // a condition's or action's canonical args, what the TEXT args column holds

struct Keyword {
	std::string match = "contains"; // contains, pattern, regex
	std::string text;
};

struct HandinItem {
	uint32 item  = 0;
	uint32 count = 1; // 1 to 65535
};

// A condition or an action: its kind and its arguments, a JSON object without "kind", in the canonical compact
// form (what the args column holds).
struct Step {
	std::string kind;
	std::string args = "{}";
};

struct Rule {
	bool        stop = true;
	std::string note;
	// say rules
	std::vector<Keyword> keywords;
	// trade rules
	std::vector<HandinItem> items; // sorted by item id, one entry per id
	uint32                  platinum        = 0;
	uint32                  gold            = 0;
	uint32                  silver          = 0;
	uint32                  copper          = 0;
	std::string             conditions_when = "before"; // before, after

	std::vector<Step> conditions;
	std::vector<Step> actions;
};

struct Quest {
	std::string       name;
	std::string       title;
	std::string       return_items = "rule"; // rule, always
	bool              enabled      = true;
	std::string       notes;
	std::vector<Rule> say;
	std::vector<Rule> trade;
};

// A quest name: 1 to 64 ASCII characters of [A-Za-z0-9_#./-], parts separated by single '/', no part empty or
// starting with '.' (so no "..", no leading '/', nothing the export would hide), and no part but the last ending
// in ".json" (the folder of "a.json/b" would be the file of quest "a").
bool ValidName(const std::string& name);

// "quest_data/<name>.json"; and back, false when a key is not a quest data file or names an invalid quest.
std::string FileKey(const std::string& name);
bool        NameOfFileKey(const std::string& key, std::string& name);

// Reads a document. Strict JSON (no duplicate keys, no comments, nothing after the document, valid UTF-8);
// unknown keys and wrong types are errors. Missing keys take their defaults except "format" and "name".
bool Parse(std::string_view json, Quest& out, std::string& error);

// The canonical JSON of a quest (section 3.2 of the design): keys in a fixed order, tab indent, '\n' line ends,
// rules, keywords, conditions and actions in their order, hand-in items by id, a rule's "note" only when set.
// Argument keys of a condition or an action follow one fixed list (ArgKeyOrder), then any other key by byte order.
std::string Canonical(const Quest& q);

// Parse then Canonical.
bool Canonicalize(std::string_view json, std::string& out, std::string& error);

// The argument keys in canonical order; keys not listed come after these, by byte order.
const std::vector<std::string>& ArgKeyOrder();

// The six tables as rows, so the mapping between a document and its rows is testable without a database.
// Ids are the tables' internal ids; seq numbers start at 1.
struct Tables {
	struct QuestRow {
		uint32      id = 0;
		std::string name;
		std::string title;
		std::string return_items = "rule";
		bool        enabled      = true;
		std::string notes;
	};
	struct RuleRow {
		uint32      id       = 0;
		uint32      quest_id = 0;
		std::string event; // say, trade
		uint32      seq  = 0;
		bool        stop = true;
		std::string cond_when = "before";
		uint32      platinum  = 0;
		uint32      gold      = 0;
		uint32      silver    = 0;
		uint32      copper    = 0;
		std::string note;
	};
	struct KeywordRow {
		uint32      rule_id = 0;
		uint32      seq     = 0;
		std::string match;
		std::string text;
	};
	struct HandinRow {
		uint32 rule_id = 0;
		uint32 item_id = 0;
		uint32 count   = 1;
	};
	struct StepRow {
		uint32      rule_id = 0;
		uint32      seq     = 0;
		std::string kind;
		std::string args;
	};

	std::vector<QuestRow>   quests;
	std::vector<RuleRow>    rules;
	std::vector<KeywordRow> keywords;
	std::vector<HandinRow>  handins;
	std::vector<StepRow>    conds;
	std::vector<StepRow>    actions;
};

// Appends a quest's rows; rule ids are next_rule_id, next_rule_id + 1, ... (advanced past the last one used).
void ToRows(const Quest& q, uint32 quest_id, uint32& next_rule_id, Tables& t);

// Builds every quest in the rows, whatever order the rows are in; children follow their seq. Fails on rows no
// document can hold (an orphan, a say rule with hand-ins, arguments that are not a JSON object, ...).
bool FromRows(const Tables& t, std::map<std::string, Quest>& out, std::string& error);

// --- database (the content database's connection) ---

// Creates the draft tables when missing. DDL commits: call it outside a transaction.
bool EnsureTables(DBcore& db, std::string& error);

// Every draft as canonical JSON, by name. It reads six tables: call it inside a transaction (the export's snapshot,
// the import's transaction) for a consistent read, since outside one a commit between the reads gives a mix.
bool ReadDrafts(DBcore& db, std::map<std::string, std::string>& out, std::string& error);

// ReadDrafts, quest by quest: a quest whose rows no document can hold (bad arguments, a repeated seq, an invalid
// name, ...) is put in `broken` with why, and the other quests still read. False only when a table cannot be read.
// The publish's read (quest_data_domain.h): content problems refuse the apply in its validate, never its read.
bool ReadDraftsEach(
	DBcore& db, std::map<std::string, std::string>& out, std::map<std::string, std::string>& broken, std::string& error
);

// One draft as canonical JSON; found is false (and the call true) when there is no such quest. for_update locks
// the quest's hs_quest row (SELECT ... FOR UPDATE) for the caller's transaction. Without for_update, call it
// inside a transaction for a consistent read (as ReadDrafts).
// With `broken`: a quest whose rows make no document (an older build, a hand edit) is found, json empty, and
// *broken says why (ReadDraftsEach's rule), so an editor can still replace or remove it; without it, that is an error.
bool GetDraft(
	DBcore& db, const std::string& name, std::string& json, bool& found, std::string& error, bool for_update = false,
	std::string* broken = nullptr
);

// Replace one quest's rows with a document (new internal ids for its rules). Runs in the caller's transaction
// and starts none: the caller (an import, a publish, a restore) commits or rolls back. by is updated_by. Keep it so:
// a START TRANSACTION or COMMIT here would commit the drafts a refused undo or rollback wrote back (quest-data.md
// 11.6). The unit tests run the restore over an in-memory store and cannot see that; data_live.sh step 6 does.
bool WriteDraft(DBcore& db, const Quest& q, const std::string& by, std::string& error);
bool WriteDraft(DBcore& db, std::string_view json, const std::string& by, std::string& error);

// Removes one quest and its rows; existed tells whether there was one. Same transaction rule as WriteDraft.
bool DeleteDraft(DBcore& db, const std::string& name, std::string& error, bool* existed = nullptr);

} // namespace hs::quests::data
