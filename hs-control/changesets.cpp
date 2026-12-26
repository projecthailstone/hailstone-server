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
#include "hs-control/aura_sql.h"
#include "hs-control/changesets.h"
#include "hs-control/quests/test_runner.h"

#include "common/achievement_content.h"
#include "common/content_aa.h"
#include "common/content_apply.h"
#include "common/content_audit.h"
#include "common/content_feed.h"
#include "common/database.h"
#include "common/database/script_store.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/client_policy_changes.h"
#include "common/hailstone/client_policy_store.h"
#include "common/hs_audit.h"
#include "hs-control/maintenance.h"
#include "common/quest_data_domain.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

namespace hs::control::changesets {

namespace {

using hs::content::changes::Action;
using hs::content::changes::Op;
using hs::content::changes::RowChange;
using hs::content::changes::State;

std::string Dump(const json& j)
{
	return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

cc::Escape EscOf(Database& db)
{
	return [&db](const std::string& s) { return db.Escape(s); };
}

std::string Q(Database& db, const std::string& s)
{
	return "'" + db.Escape(s) + "'";
}

std::string QOpt(Database& db, const std::optional<std::string>& s)
{
	return s ? Q(db, *s) : std::string("NULL");
}

// A column read with LENGTH() before it: exact bytes.
std::optional<std::string> Exact(const char* len, const char* data)
{
	if (!data || !len) {
		return std::nullopt;
	}
	return std::string(data, std::strtoull(len, nullptr, 10));
}

json TimeOrNull(const char* v)
{
	if (!v || !*v) {
		return nullptr;
	}
	return std::strtoll(v, nullptr, 10);
}

json TextOrNull(const char* v)
{
	return v ? json(std::string(v)) : json(nullptr);
}

json ParsedOrNull(const char* v)
{
	if (!v) {
		return nullptr;
	}
	auto j = json::parse(v, nullptr, false);
	return j.is_discarded() ? json(std::string(v)) : j;
}

struct SetRow {
	uint64_t                   id = 0;
	std::string                title;
	State                      state = State::Draft;
	std::string                created_by;
	uint32_t                   created_by_id = 0;
	std::optional<uint32_t>    content_version;
	std::string                live_state;
	std::optional<std::string> effects;
	std::string                reviewed_by;
	std::optional<std::string> approved_direct_edits; // DirectEditsHash of what the approval's validation carried
	json                       j; // the whole row for the API
};

const char* kSetColumns =
	"id, title, description, state, created_by, created_by_id, UNIX_TIMESTAMP(created_at), UNIX_TIMESTAMP(updated_at), "
	"UNIX_TIMESTAMP(submitted_at), reviewed_by, reviewed_by_id, UNIX_TIMESTAMP(reviewed_at), review_note, "
	"published_by, UNIX_TIMESTAMP(published_at), content_version, live_state, UNIX_TIMESTAMP(live_at), effects, "
	"reverts_id, git_commit, validation, approved_direct_edits";

template <typename RowT>
SetRow SetFrom(RowT&& row)
{
	SetRow s;
	s.id            = std::strtoull(row[0], nullptr, 10);
	s.title         = row[1] ? row[1] : "";
	s.state         = cc::ParseState(row[3] ? row[3] : "").value_or(State::Draft);
	s.created_by    = row[4] ? row[4] : "";
	s.created_by_id = static_cast<uint32_t>(std::strtoul(row[5] ? row[5] : "0", nullptr, 10));
	if (row[15]) {
		s.content_version = static_cast<uint32_t>(std::strtoul(row[15], nullptr, 10));
	}
	s.live_state = row[16] ? row[16] : "none";
	if (row[18]) {
		s.effects = std::string(row[18]);
	}
	s.reviewed_by = row[9] ? row[9] : "";
	if (row[22]) {
		s.approved_direct_edits = std::string(row[22]);
	}
	s.j           = json{
		{"id", s.id},
		{"title", s.title},
		{"description", TextOrNull(row[2])},
		{"state", cc::StateName(s.state)},
		{"created_by", s.created_by},
		{"created_by_id", s.created_by_id},
		{"created_at", TimeOrNull(row[6])},
		{"updated_at", TimeOrNull(row[7])},
		{"submitted_at", TimeOrNull(row[8])},
		{"reviewed_by", TextOrNull(row[9])},
		{"reviewed_at", TimeOrNull(row[11])},
		{"review_note", TextOrNull(row[12])},
		{"published_by", TextOrNull(row[13])},
		{"published_at", TimeOrNull(row[14])},
		{"content_version", s.content_version ? json(*s.content_version) : json(nullptr)},
		{"live_state", s.live_state},
		{"live_at", TimeOrNull(row[17])},
		{"effects", ParsedOrNull(row[18])},
		{"reverts_id", row[19] ? json(std::strtoull(row[19], nullptr, 10)) : json(nullptr)},
		{"git_commit", TextOrNull(row[20])},
		{"validation", ParsedOrNull(row[21])},
		{"approved_direct_edits", TextOrNull(row[22])},
	};
	return s;
}

std::optional<SetRow> LoadSet(Database& db, uint64_t id, bool for_update, bool& ok)
{
	auto r = db.QueryDatabase(
		fmt::format("SELECT {} FROM hs_change_sets WHERE id = {}{}", kSetColumns, id, for_update ? " FOR UPDATE" : ""),
		false
	);
	ok = r.Success();
	if (!ok || r.RowCount() == 0) {
		return std::nullopt;
	}
	return SetFrom(r.begin());
}

// `lock`: a locking read (LOCK IN SHARE MODE), so it sees the latest committed rows whatever the transaction's
// snapshot.
bool LoadRows(Database& db, uint64_t id, std::vector<RowChange>& out, bool lock = false)
{
	out.clear();
	auto r = db.QueryDatabase(
		fmt::format(
			"SELECT table_name, row_key, op, base_hash IS NULL, HEX(base_hash), LENGTH(base_row), base_row, "
			"LENGTH(new_row), new_row, seq FROM hs_change_set_rows WHERE changeset_id = {} ORDER BY seq, table_name, "
			"row_key{}",
			id, lock ? " LOCK IN SHARE MODE" : ""
		),
		false
	);
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		RowChange c;
		c.table = row[0] ? row[0] : "";
		c.key   = row[1] ? row[1] : "";
		c.op    = cc::ParseOp(row[2] ? row[2] : "").value_or(Op::Update);
		if (row[3] && std::string(row[3]) == "0" && row[4]) {
			c.base_hash = cc::UnhexOf(row[4]);
		}
		c.base_row = Exact(row[5], row[6]);
		c.new_row  = Exact(row[7], row[8]);
		c.seq      = std::atoi(row[9] ? row[9] : "0");
		out.push_back(std::move(c));
	}
	return true;
}

bool HoldsScripts(const std::vector<RowChange>& rows)
{
	return std::any_of(rows.begin(), rows.end(), [](const RowChange& r) {
		const auto* t = cc::FindTable(r.table);
		return t && t->scripts;
	});
}

cc::SetInfo InfoOf(const SetRow& s, bool scripts)
{
	return cc::SetInfo{s.state, s.created_by_id, scripts};
}

Answer Refused(const cc::Decision& d)
{
	return Answer::Error(d.status ? d.status : 403, d.code.empty() ? "forbidden" : d.code, d.message);
}

hs::audit::Entry EntryOf(const Actor& a, const std::string& action, uint64_t set)
{
	hs::audit::Entry e;
	e.source       = a.source;
	e.admin_id     = a.id;
	e.admin_name   = a.name;
	e.role         = a.role;
	e.request_id   = a.request_id;
	e.action       = action;
	e.changeset_id = set;
	e.target_type  = "changeset";
	e.target_key   = fmt::format("{{\"id\":{}}}", set);
	return e;
}

bool Audit(Database& db, const hs::audit::Entry& e)
{
	std::string error;
	if (!hs::audit::Write(db, e, &error)) {
		LogError("Audit row [{}] for change set [{}] not written: {}", e.action, e.changeset_id.value_or(0), error);
		return false;
	}
	return true;
}

json RowJson(const RowChange& c)
{
	cc::RowValues key, before, after;
	cc::ParseCanonical(c.key, key);
	json out{
		{"table", c.table},
		{"key", RowValuesJson(key)},
		{"op", cc::OpName(c.op)},
		{"base_hash", c.base_hash ? json(cc::HexOf(*c.base_hash)) : json(nullptr)},
		{"before", nullptr},
		{"after", nullptr},
		{"seq", c.seq},
	};
	const auto* t = cc::FindTable(c.table);
	if (t && t->document) {
		// a document row: the document as it is
		if (c.base_row) {
			out["before"] = json{{cc::kDocumentColumn, *c.base_row}};
		}
		if (c.new_row) {
			out["after"] = json{{cc::kDocumentColumn, *c.new_row}};
		}
		return out;
	}
	if (c.base_row && cc::ParseCanonical(*c.base_row, before)) {
		out["before"] = RowValuesJson(before);
	}
	if (c.new_row && cc::ParseCanonical(*c.new_row, after)) {
		out["after"] = RowValuesJson(after);
	}
	return out;
}

using cc::Current;
Current ReadCurrent(Database& db, const cc::TableInfo& t, const cc::RowValues& key, bool for_update, bool& ok)
{
	std::string error;
	auto        c = cc::ReadCurrent(db, t, key, for_update, ok, error);
	if (!ok) {
		LogError("Change sets: {}", error);
	}
	return c;
}

// Existing standings must never silently attach to a reused ID. A content
// editor gets neither character identities nor counts. Avoid taking a lock
// across the Player table, whose primary key starts with character ID.
bool FactionIdFree(Database& player, const cc::RowValues& key)
{
	const auto id = key.find("id");
	if (id == key.end() || !id->second || *id->second == "0") return false;
	auto result = player.QueryDatabase("SELECT 1 FROM faction_values WHERE faction_id=" + Q(player, *id->second) +
	                                   " LIMIT 1", false);
	return result.Success() && !result.RowCount();
}

struct TaskEditPlan {
	std::set<std::string> touched, protected_ids;
	bool needs_drain = false;
};

std::string PlanTaskChanges(const std::vector<RowChange>& rows, TaskEditPlan& plan)
{
	auto& [touched, protected_ids, needs_drain] = plan;
	std::set<std::string> new_ids;
	for (const auto& c : rows) {
		const bool task = c.table == "tasks";
		if (!task && c.table != "task_activities") continue;
		cc::RowValues key, before, after;
		if (!cc::ParseCanonical(c.key, key) || (c.base_row && !cc::ParseCanonical(*c.base_row, before)) ||
		    (c.new_row && !cc::ParseCanonical(*c.new_row, after))) return "Unreadable task change.";
		const auto id = key[task ? "id" : "taskid"];
		if (!id || id->empty() || id->find_first_not_of("0123456789") != std::string::npos)
			return "Invalid task ID.";
		if (task && (before["reward_method"] == "3" || after["reward_method"] == "3"))
			return "Selectable rewards require their associated reward sets.";
		touched.insert(*id);
		if (task && c.op == Op::Insert) new_ids.insert(*id);
		if (task) {
			for (const auto* field : {"title", "description", "reward_text"}) {
				before.erase(field);
				after.erase(field);
			}
		} else {
			for (const auto* field : {"target_name", "item_list", "description_override", "list_group"}) {
				before.erase(field);
				after.erase(field);
			}
		}
		if (c.op != Op::Update || before != after) protected_ids.insert(*id);
	}
	needs_drain = std::any_of(protected_ids.begin(), protected_ids.end(), [&](const auto& id) {
		return !new_ids.contains(id);
	});
	return {};
}

// Check the projected graph, including all activity moves, inside the
// content transaction. Activity IDs index both the journal and saved counters.
std::string CheckTaskChanges(Database& content, Database& player, const TaskEditPlan& plan)
{
	const auto& touched = plan.touched;
	const auto& protected_ids = plan.protected_ids;
	for (const auto& id : touched) {
		auto task = content.QueryDatabase("SELECT enabled,lock_activity_id,reward_method FROM tasks WHERE id=" + id, false);
		if (!task.Success()) return "Cannot check the task definition.";
		if (!task.RowCount()) continue; // OrphansOf verifies the remaining links.
		if (!task.begin()[0] || !task.begin()[2]) return "Incomplete task definition.";
		if (std::atoi(task.begin()[2]) == 3) return "Selectable rewards require their associated reward sets.";
		const bool enabled = std::atoi(task.begin()[0]) != 0;
		const int lock = task.begin()[1] ? std::atoi(task.begin()[1]) : -1;
		auto activities = content.QueryDatabase("SELECT activityid,req_activity_id,optional FROM task_activities WHERE taskid=" +
		                                        id + " ORDER BY activityid LIMIT 21", false);
		if (!activities.Success()) return "Cannot check task activities.";
		const auto count = static_cast<int>(activities.RowCount());
		if (count > 20 || lock < -1 || lock >= count) return "Invalid task lock or activity count.";
		std::vector<int> requires_id;
		bool required = false;
		for (auto a = activities.begin(); a != activities.end(); ++a) {
			if (!a[0] || !a[1] || !a[2] || std::atoi(a[0]) != static_cast<int>(requires_id.size()))
				return "Number task activities consecutively from zero.";
			const auto prerequisite = std::atoi(a[1]);
			if (prerequisite < -1 || prerequisite >= count) return "Unknown task prerequisite.";
			requires_id.push_back(prerequisite);
			if (!std::atoi(a[2])) required = true;
		}
		if (enabled && !required) return "An enabled task needs a required activity.";
		for (int i = 0; i < count; ++i) {
			int cursor = i;
			for (int n = 0; cursor != -1; ++n) {
				if (n >= count) return "Task prerequisites form a cycle.";
				cursor = requires_id[cursor];
			}
		}
	}
	if (!protected_ids.empty()) {
		// Read only existence on the worker's Player connection, in one
		// statement. Do not send character identifiers or counts to editors.
		const auto ids = fmt::format("({})", fmt::join(protected_ids, ","));
		std::string sql = "SELECT 0";
		for (const auto* name : {"character_tasks", "character_activities", "character_enabledtasks", "completed_tasks",
		                         "character_task_timers", "character_task_reward_instances", "character_task_reward_selections",
		                         "shared_tasks", "completed_shared_tasks", "shroud_task_templates"}) {
			const std::string_view table = name;
			const bool legacy = table == "character_tasks" || table == "character_activities" ||
			                    table == "character_enabledtasks" || table == "completed_tasks";
			sql += fmt::format(" OR EXISTS(SELECT 1 FROM {} WHERE {} IN {})", name, legacy ? "taskid" : "task_id", ids);
		}
		auto used = player.QueryDatabase(sql, false);
		if (!used.Success() || !used.RowCount() || !used.begin()[0] || std::string_view(used.begin()[0]) != "0")
			return "Cannot verify that these task IDs are free of saved progress, rewards, timers and mission links.";
	}
	return {};
}

// Achievements load as one graph: a zone refuses all of it for one bad row, and a starting zone then has none.
// Run the zone's own loader (common/achievement_content.h) over the projected rows, inside the content
// transaction, whatever Achievements:EnableAchievements says. Saved progress is keyed by achievement ID, so an
// ID that characters hold cannot be deleted; disabling the achievement keeps it.
std::string CheckAchievementChanges(Database& content, Database& player, const std::vector<RowChange>& rows)
{
	bool touched = false;
	for (const auto& change : rows) {
		if (!change.table.starts_with("achievement")) continue;
		touched = true;
		if (change.table != "achievements" || change.op != Op::Delete) continue;
		cc::RowValues key;
		if (!cc::ParseCanonical(change.key, key) || !key["id"] || !Strings::IsNumber(*key["id"]))
			return "Invalid achievement key.";
		std::string sql = "SELECT 0";
		for (const auto* table : {"character_achievements", "character_achievement_progress",
		                         "character_achievement_rewards", "character_achievement_reward_selections",
		                         "character_achievement_pending_updates"}) {
			sql += fmt::format(" OR EXISTS(SELECT 1 FROM {} WHERE achievement_id={})", table, *key["id"]);
		}
		auto used = player.QueryDatabase(sql, false);
		if (!used.Success() || !used.RowCount() || !used.begin()[0])
			return "Cannot verify that this achievement is free of saved progress and rewards.";
		if (std::string_view(used.begin()[0]) != "0")
			return "Characters hold progress or rewards for this achievement. Disable it instead of deleting it.";
	}
	if (!touched) return {};
	AchievementContent achievements;
	if (!achievements.LoadContent(content)) {
		return "A zone could not load these achievements: " +
		       (achievements.Error().empty() ? "the achievement tables cannot be read." : achievements.Error());
	}
	return {};
}

// Global loot is loaded outside the change-set descriptors. Deleting its
// target would leave a dangling reference that CheckReferences cannot see.
bool GlobalLootFree(Database& db, const cc::RowValues& key, bool lock)
{
	const auto id = key.find("id");
	if (id == key.end() || !id->second) return false;
	auto result = db.QueryDatabase("SELECT 1 FROM global_loot WHERE loottable_id=" + Q(db,*id->second) +
	                               (lock ? " LIMIT 1 FOR UPDATE" : " LIMIT 1"),false);
	return result.Success() && !result.RowCount();
}

// The checks of a change set's script rows (limits, syntax, headers against what is stored).
std::vector<quests::Problem> CheckScripts(Database& db, const std::vector<RowChange>& rows, std::string& error, bool& ok)
{
	ok = true;
	std::vector<quests::Problem>                              problems;
	std::map<std::string, std::optional<std::string>>         changes;
	for (const auto& r : rows) {
		const auto* t = cc::FindTable(r.table);
		if (!t || !t->scripts) {
			continue;
		}
		cc::RowValues key;
		cc::ParseCanonical(r.key, key);
		const std::string path = key.count("path") && key["path"] ? *key["path"] : std::string();
		if (r.op == Op::Delete || !r.new_row) {
			changes[path] = std::nullopt;
			continue;
		}
		cc::RowValues row;
		if (!cc::ParseCanonical(*r.new_row, row) || !row.count("body") || !row["body"]) {
			problems.push_back(quests::Problem{path, 0, "limit", "the row has no body", true});
			continue;
		}
		auto p = quests::CheckScript(path, *row["body"]);
		problems.insert(problems.end(), p.begin(), p.end());
		changes[path] = *row["body"];
	}
	if (changes.empty()) {
		return problems;
	}
	std::vector<quests::Stored> stored;
	if (!LoadStored(db, stored, error)) {
		ok = false;
		return problems;
	}
	auto h = quests::CheckHeaders(changes, stored);
	problems.insert(problems.end(), h.begin(), h.end());
	return problems;
}

bool HasErrors(const std::vector<quests::Problem>& p)
{
	return std::any_of(p.begin(), p.end(), [](const quests::Problem& x) { return x.error; });
}

// Whether quest_scripts has quest-data.md Q6's data_name column: a publish then leaves the row's header for the zones
// to read again (attach_sum NULL), so data_name is filled by the code that knows it.
bool HasDataName(Database& db)
{
	auto r = db.QueryDatabase(std::string("SHOW COLUMNS FROM quest_scripts LIKE 'data_name'"), false);
	return r.Success() && r.RowCount() > 0;
}

// The server-maintained columns a publish writes for a script (management.md "Publishing", step 9).
// Whether a grouped journal key's source (hs_client_policy's forms, a rank's AA effects or prerequisites) is what the
// journal holds (slice M6b). Read inside the publish's transaction, before its writes: a key that differs carries
// edits made outside change sets, so the change set does not claim it and it counts as a direct edit.
bool GroupedKeyMatches(Database& db, const std::pair<uint8_t, std::string>& k, bool& matches, std::string& error)
{
	std::optional<uint64> source;
	const bool read = hs::content::AaDomain(k.first) ? hs::content::ReadAaKeyHash(db, k.first, k.second, source, error)
	                                                 : hs::policy::SourceHash(db, k.first, source, error);
	if (!read) {
		return false;
	}
	auto r = db.QueryDatabase(
		fmt::format("SELECT hash, deleted FROM hs_content_feed WHERE domain = {} AND row_key = '{}'", k.first, db.Escape(k.second)),
		false
	);
	if (!r.Success()) {
		error = fmt::format("hs_content_feed could not be read: {}", r.ErrorMessage());
		return false;
	}
	bool   present = false, deleted = false;
	uint64 hash    = 0;
	if (auto row = r.begin(); row != r.end()) {
		present = true;
		hash    = std::strtoull(row[0] ? row[0] : "0", nullptr, 10);
		deleted = std::strtoul(row[1] ? row[1] : "0", nullptr, 10) != 0;
	}
	matches = cc::SourceMatchesJournal(source, present, deleted, hash);
	return true;
}

std::map<std::string, std::string> ScriptColumns(Database& db, const std::string& path, const std::string& body,
	const Actor& a, bool data_name)
{
	const auto sum    = hs::quests::ScriptStore::Checksum(body);
	const bool module = quests::ModulePath(path);
	std::map<std::string, std::string> extra{
		{"checksum", Q(db, sum)},
		{"attach", Q(db, module ? std::string() : hs::quests::ScriptStore::AttachStem(body))},
		{"attach_sum", data_name ? std::string("NULL") : Q(db, sum)},
		{"handlers", module ? std::string("NULL") : std::to_string(hs::quests::ScriptStore::Handlers(body))},
		{"updated_by", Q(db, ("hs-control:" + a.name).substr(0, 64))},
	};
	return extra;
}

void MarkFailed(Database& db, uint64_t id, const json& validation)
{
	db.QueryDatabase(
		fmt::format(
			"UPDATE hs_change_sets SET state = 'failed', validation = {}, updated_at = NOW() WHERE id = {} AND state IN "
			"('draft','approved','rejected','failed')",
			Q(db, Dump(validation)), id
		),
		false
	);
}

void NoteValidation(Database& db, uint64_t id, const json& validation)
{
	db.QueryDatabase(
		fmt::format("UPDATE hs_change_sets SET validation = {} WHERE id = {}", Q(db, Dump(validation)), id), false
	);
}

// The publish lock, released on every path.
struct LockGuard {
	hs::content::SqlApplyStore& store;
	bool                        held = false;
	~LockGuard()
	{
		if (held) {
			store.Unlock();
		}
	}
};

} // namespace

// An undo inserts the original entry, so even a reference that was
// already missing would block restoration. Headers can stand alone.
bool LootRestorable(Database& db, const cc::TableInfo& table, const cc::RowValues& row, bool lock)
{
	if (!cc::CheckRow(table,row).empty()) return false;
	if (table.name == "loottable" || table.name == "lootdrop") return true;
	if (table.name == "global_loot") {
		// Reverting a global-loot entry restores its required table reference; lock that parent at publish time.
		const auto loottable = row.find("loottable_id");
		if (loottable == row.end() || !loottable->second) return false;
		auto found = db.QueryDatabase(fmt::format(
			"SELECT 1 FROM loottable WHERE id={}{}", Q(db, *loottable->second), lock ? " FOR UPDATE" : ""), false);
		return found.Success() && found.RowCount() == 1;
	}
	const bool item = table.name == "lootdrop_entries";
	if (!item && table.name != "loottable_entries") return false;
	const auto drop = row.find("lootdrop_id");
	const auto other = row.find(item ? "item_id" : "loottable_id");
	if (drop == row.end() || !drop->second || other == row.end() || !other->second) return false;
	auto found = db.QueryDatabase(fmt::format(
		"SELECT 1 FROM lootdrop d CROSS JOIN {} r WHERE d.id={} AND r.id={}{}",
		item ? "items" : "loottable", Q(db,*drop->second), Q(db,*other->second), lock ? " FOR UPDATE" : ""),false);
	return found.Success() && found.RowCount() == 1;
}

// Restoring a deleted or replaced merchant slot must pass both the
// descriptor checks and the item reference check. Lock that item again
// during publication, since the draft may have been open for some time.
bool MerchantRestorable(Database& db, const cc::TableInfo& table, const cc::RowValues& row, bool lock)
{
	const auto item = row.find("item");
	if (item == row.end() || !item->second || !cc::CheckRow(table, row).empty()) return false;
	auto found = db.QueryDatabase("SELECT 1 FROM items WHERE id=" + Q(db, *item->second) +
	                              (lock ? " FOR UPDATE" : ""), false);
	return found.Success() && found.RowCount() == 1;
}

Answer Answer::Error(int status, std::string code, std::string message, json details)
{
	Answer a;
	a.status  = status;
	a.code    = std::move(code);
	a.message = std::move(message);
	a.details = std::move(details);
	return a;
}

json ProblemsJson(const std::vector<quests::Problem>& problems)
{
	json out = json::array();
	for (const auto& p : problems) {
		out.push_back(json{
			{"path", p.path},
			{"line", p.line},
			{"kind", p.kind},
			{"message", p.message},
			{"error", p.error},
		});
	}
	return out;
}

json RowValuesJson(const cc::RowValues& row)
{
	json out = json::object();
	for (const auto& [k, v] : row) {
		out[k] = v ? json(*v) : json(nullptr);
	}
	return out;
}

bool RowValuesFrom(const json& j, cc::RowValues& out, std::string& error)
{
	out.clear();
	if (!j.is_object()) {
		error = "a row or key is a JSON object";
		return false;
	}
	for (auto it = j.begin(); it != j.end(); ++it) {
		if (it->is_null()) {
			out[it.key()] = std::nullopt;
		}
		else if (it->is_string()) {
			out[it.key()] = it->get<std::string>();
		}
		else if (it->is_number_integer() || it->is_number_unsigned()) {
			out[it.key()] = it->dump();
		}
		else if (it->is_boolean()) {
			out[it.key()] = it->get<bool>() ? "1" : "0";
		}
		else {
			error = fmt::format("{} must be text, a whole number or null", it.key());
			return false;
		}
	}
	return true;
}

bool EnsureAll(Database& db, std::string& error)
{
	hs::content::SqlApplyStore store(db);
	if (!store.EnsureTables(error)) {
		return false;
	}
	if (!hs::quests::ScriptStore::EnsureTable(db)) {
		error = "quest_scripts could not be created";
		return false;
	}
	if (!hs::audit::EnsureTable(db, &error) || !hs::quests::data::EnsureQuestDataTables(db, error)) {
		return false;
	}
	return cc::EnsureTables(db, error);
}

Answer List(Database& db, const std::string& state, uint32_t limit, uint64_t after)
{
	std::string where = "1";
	if (!state.empty()) {
		if (!cc::ParseState(state)) {
			return Answer::Error(400, "invalid", "state is draft, submitted, approved, rejected, published, abandoned or failed");
		}
		where += " AND state = " + Q(db, state);
	}
	if (after) {
		where += fmt::format(" AND id < {}", after);
	}
	limit   = std::clamp<uint32_t>(limit ? limit : 100, 1, 500);
	auto r  = db.QueryDatabase(
		fmt::format("SELECT {} FROM hs_change_sets WHERE {} ORDER BY id DESC LIMIT {}", kSetColumns, where, limit + 1),
		false
	);
	if (!r.Success()) {
		return Answer::Error(500, "db_error", "hs_change_sets could not be read");
	}
	Answer a;
	json   items = json::array();
	uint64_t last = 0;
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (items.size() == limit) {
			a.body["next"] = std::to_string(last);
			break;
		}
		auto s = SetFrom(row);
		s.j.erase("validation");
		last = s.id;
		items.push_back(std::move(s.j));
	}
	a.body["items"] = std::move(items);
	if (!a.body.contains("next")) {
		a.body["next"] = nullptr;
	}
	return a;
}

Answer Create(Database& db, const Actor& a, const std::string& title, const std::string& description)
{
	if (!a.who.edit) {
		return Answer::Error(403, "forbidden", "making change sets needs changes.edit");
	}
	if (title.empty() || title.size() > 200) {
		return Answer::Error(400, "invalid", "title is 1 to 200 bytes");
	}
	auto r = db.QueryDatabase(
		fmt::format(
			"INSERT INTO hs_change_sets (title, description, state, created_by, created_by_id, created_at, updated_at) "
			"VALUES ({}, {}, 'draft', {}, {}, NOW(), NOW())",
			Q(db, title), Q(db, description), Q(db, a.name.substr(0, 64)), a.id
		),
		false
	);
	if (!r.Success()) {
		return Answer::Error(500, "db_error", "the change set could not be made");
	}
	const uint64_t id = r.LastInsertedID();
	auto           e  = EntryOf(a, "changeset.create", id);
	e.message         = title;
	Audit(db, e);
	return Show(db, id);
}

Answer Show(Database& db, uint64_t id)
{
	bool ok  = false;
	auto set = LoadSet(db, id, false, ok);
	if (!ok) {
		return Answer::Error(500, "db_error", "hs_change_sets could not be read");
	}
	if (!set) {
		return Answer::Error(404, "not_found", fmt::format("no change set {}", id));
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, id, rows)) {
		return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
	}
	Answer a;
	a.body         = set->j;
	json list      = json::array();
	for (const auto& r : rows) {
		list.push_back(RowJson(r));
	}
	a.body["rows"] = std::move(list);
	return a;
}

Answer PutRow(Database& db, uint64_t id, const Actor& a, const PutRequest& req, Database* player)
{
	const auto* t = cc::FindTable(req.table);
	if (!t) {
		return Answer::Error(400, "invalid", fmt::format("{} is not a table change sets hold (GET content/tables lists them)", req.table));
	}
	if (!t->loaded) {
		return Answer::Error(409, "not_available", fmt::format("{} is not in the content database (or has no primary key)", t->name));
	}
	if (!t->editable) {
		return Answer::Error(403, "read_only", fmt::format("{} is read-only: {}", t->name, t->read_only_why));
	}
	std::string   error;
	cc::RowValues key, row;
	if (!cc::KeyValues(*t, req.key, key, error)) {
		return Answer::Error(400, "invalid", error);
	}
	const bool deleting = req.op && *req.op == Op::Delete;
	if (req.partial && !t->from_schema) {
		return Answer::Error(400, "invalid", fmt::format("{} rows are whole rows (partial is for content tables)", t->name));
	}
	std::optional<std::string> document; // a document descriptor's row, canonical
	if (!deleting && t->document) {
		const auto it = req.row.find(cc::kDocumentColumn);
		if (it == req.row.end() || !it->second) {
			return Answer::Error(400, "invalid", fmt::format("a {} row is {{\"document\": \"...\"}}", t->name));
		}
		std::string canonical;
		if (!t->document->canonical(key, *it->second, canonical, error)) {
			return Answer::Error(422, "invalid", fmt::format("{} {}: {}", t->name, cc::KeyJson(key), error));
		}
		document = std::move(canonical);
	}
	else if (!deleting && !req.partial && !cc::RowFromRequest(*t, key, req.row, row, error)) {
		return Answer::Error(400, "invalid", error);
	}
	auto key_json = cc::KeyJson(key);
	if (key_json.size() > 512) {
		return Answer::Error(400, "invalid", "the key is over 512 bytes");
	}
	// the permissions the review rule needs whatever the set, before any work on the row (Decide below, under the
	// set's lock, has the rest)
	if (!a.who.edit) {
		return Answer::Error(403, "forbidden", "editing change sets needs changes.edit");
	}
	if (t->scripts && !a.who.quests_edit) {
		return Answer::Error(403, "forbidden", "quest scripts need quests.edit (owner and admin until the Lua sandbox)");
	}

	std::vector<quests::Problem> problems;
	if (t->scripts && !deleting) {
		problems = quests::CheckScript(*key["path"], *row["body"]);
		if (std::any_of(problems.begin(), problems.end(), [](const quests::Problem& p) { return p.kind == "limit"; })) {
			return Answer::Error(422, "check_failed", "the script is over a limit", ProblemsJson(problems));
		}
	}

	if (!db.TransactionBeginStrict().Success()) {
		return Answer::Error(500, "db_error", "the transaction could not start");
	}
	const auto fail = [&](Answer ans) {
		db.TransactionRollbackStrict();
		return ans;
	};
	bool ok  = false;
	auto set = LoadSet(db, id, true, ok);
	if (!ok) {
		return fail(Answer::Error(500, "db_error", "hs_change_sets could not be read"));
	}
	if (!set) {
		return fail(Answer::Error(404, "not_found", fmt::format("no change set {}", id)));
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, id, rows, true)) {
		return fail(Answer::Error(500, "db_error", "hs_change_set_rows could not be read"));
	}
	const auto d = cc::Decide(Action::Edit, InfoOf(*set, HoldsScripts(rows) || t->scripts), a.who);
	if (!d.allowed) {
		return fail(Refused(d));
	}

	const auto cur = ReadCurrent(db, *t, key, false, ok);
	if (!ok) {
		return fail(Answer::Error(500, "db_error", fmt::format("{} could not be read", t->name)));
	}
	// the key as the row stores it ("03" and "3" name one row: one change set row), and the request's row with it
	const auto request_key = key;
	cc::NormalizeKey(*t, key, cur.row);
	key_json = cc::KeyJson(key);
	for (const auto& k : t->key) {
		if (row.count(k) && row[k] == request_key.at(k)) {
			row[k] = key.at(k);
		}
	}
	// the change set's row for this key already, if any: a put on it changes that draft (its op and base kept)
	const RowChange* prev = nullptr;
	for (const auto& r : rows) {
		if (r.table == t->name && r.key == key_json) {
			prev = &r;
		}
	}
	const bool drafted_insert = prev && prev->op == Op::Insert;
	Op op = req.op ? *req.op : (drafted_insert || !cur.row ? Op::Insert : Op::Update);
	if (drafted_insert && op == Op::Update && !req.rebase) {
		op = Op::Insert; // a row this change set inserts stays an insert, unless a rebase makes it an update of the row
		                 // that now has its key (cc::ChooseBase; the base_hash check below is against that row)
	}
	if (drafted_insert && op == Op::Delete) {
		return fail(Answer::Error(
			409, "conflict",
			fmt::format("{} {} is inserted by this change set: take it out of the draft instead (hsctl cs unset)", t->name, key_json)
		));
	}
	if (op == Op::Insert && cur.row) {
		return fail(Answer::Error(409, "conflict", fmt::format("{} {} already exists: update it", t->name, key_json)));
	}
	if (op != Op::Insert && !cur.row) {
		return fail(Answer::Error(409, "conflict", fmt::format("{} {} does not exist", t->name, key_json)));
	}
	if (t->name == "faction_list" && op != Op::Update && !FactionIdFree(player ? *player : db, key))
		return fail(Answer::Error(422, "invalid", "This faction ID cannot be safely allocated or retired."));
	if (t->section == "factions" && cur.row && !cc::CheckRow(*t, *cur.row).empty())
		return fail(Answer::Error(422, "invalid", "This legacy faction row cannot be safely restored."));
	if (t->section == "loot" && cur.row && !LootRestorable(db,*t,*cur.row,false))
		return fail(Answer::Error(422, "invalid", "This loot row cannot be safely restored."));
	if (t->name == "loottable" && op == Op::Delete && !GlobalLootFree(db,key,false))
		return fail(Answer::Error(422, "invalid", "Cannot verify that this table is unused by global loot."));
	// A revert would have to reinsert this before-image. Keep legacy rows
	// that cannot pass the merchant checks visible but read-only, even for deletes.
	if (t->name == "merchantlist" && cur.row && !MerchantRestorable(db, *t, *cur.row, false))
		return fail(Answer::Error(422, "invalid", "This legacy merchant slot cannot be safely restored."));
	if (op != Op::Delete && !t->zone_column.empty()) {
		// delivery names repop zones by short name (protocol::ValidShortName)
		const auto& given = req.partial ? req.row : row;
		const auto  z     = given.find(t->zone_column);
		const auto  now   = cur.row ? cur.row->find(t->zone_column) : given.end();
		const bool  kept  = cur.row && now != cur.row->end() && z != given.end() && now->second == z->second;
		if (z != given.end() && z->second && !kept && !protocol::ValidShortName(*z->second)) {
			return fail(Answer::Error(
				422, "invalid", fmt::format("{}.{}: '{}' is not a zone short name (a-z, 0-9 and _)", t->name, t->zone_column, *z->second)
			));
		}
	}
	std::optional<std::string> base_hash = op == Op::Insert ? std::nullopt : cur.hash;
	if (op != Op::Insert && req.base_hash) {
		auto given = cc::UnhexOf(*req.base_hash);
		if (!given || given->size() != 32) {
			return fail(Answer::Error(400, "invalid", "base_hash is 64 hex digits"));
		}
		if (*given != *cur.hash) {
			return fail(Answer::Error(
				409, "conflict", fmt::format("{} {} changed since it was read (base_hash differs)", t->name, key_json)
			));
		}
		base_hash = given;
	}
	// a row the change set already updates or deletes keeps the base it was drafted on: a change of the stored row
	// since then is still a conflict at publish, unless the put rebases it (cc::ChooseBase)
	std::optional<std::string> base_row = op == Op::Insert ? std::nullopt : cur.canonical;
	const auto choice = cc::ChooseBase(prev ? std::optional<Op>(prev->op) : std::nullopt, op, req.base_hash.has_value(), req.rebase);
	if (!choice.error.empty()) {
		return fail(Answer::Error(400, "invalid", choice.error));
	}
	if (choice.keep_drafted) {
		base_hash = prev->base_hash;
		base_row  = prev->base_row;
	}
	// a partial row (slice M6): the columns left out from the change set's draft of the row, else from the row now
	// (an update) or the columns' defaults (an insert); a rebase fills from the row now (cc::PartialFillFrom)
	if (op != Op::Delete && !t->document && req.partial) {
		std::optional<cc::RowValues> drafted;
		cc::RowValues                parsed;
		if (prev && prev->new_row && cc::ParseCanonical(*prev->new_row, parsed)) {
			drafted = std::move(parsed);
		}
		const auto from = cc::PartialFillFrom(drafted, cur.row, req.rebase);
		cc::RowValues given = req.row;
		for (const auto& k : t->key) {
			if (given.count(k) && given[k] == request_key.at(k)) {
				given[k] = key.at(k); // the key's value as the row stores it
			}
		}
		cc::RowValues whole;
		if (!cc::FillRow(*t, given, from, op == Op::Insert && !from, whole, error) ||
			!cc::RowFromRequest(*t, key, whole, row, error)) {
			return fail(Answer::Error(400, "invalid", error));
		}
	}
	if (op != Op::Delete && !t->document) {
		// the column checks (types, ranges, lengths, NOT NULL, enum members): refused at once
		const auto bad = cc::CheckRow(*t, row);
		if (!bad.empty()) {
			json details = json::array();
			for (const auto& b : bad) {
				details.push_back(json{{"path", ""}, {"line", 0}, {"kind", "column"}, {"message", b}, {"error", true}});
			}
			return fail(Answer::Error(422, "invalid", fmt::format("{} {}: {}", t->name, key_json, bad.front()), details));
		}
	}
	// the descriptor's own checks' warnings (hs_client_policy: a key Hailstone does not know is kept, and said)
	json row_warnings = json::array();
	if (op == Op::Insert && (t->name == "loottable" || t->name == "lootdrop")) {
		// An explicit ID can repair dangling references. It can also attach
		// unexpected loot to NPCs and prevent a later standalone deletion.
		const auto target = Q(db,*key.at("id"));
		const auto sql = t->name == "loottable" ?
			"SELECT EXISTS(SELECT 1 FROM npc_types WHERE loottable_id=" + target +
			") OR EXISTS(SELECT 1 FROM loottable_entries WHERE loottable_id=" + target +
			") OR EXISTS(SELECT 1 FROM global_loot WHERE loottable_id=" + target + ")" :
			"SELECT EXISTS(SELECT 1 FROM loottable_entries WHERE lootdrop_id=" + target +
			") OR EXISTS(SELECT 1 FROM lootdrop_entries WHERE lootdrop_id=" + target + ")";
		auto linked = db.QueryDatabase(sql,false);
		if (!linked.Success() || !linked.RowCount() || !linked.begin()[0])
			return fail(Answer::Error(503,"db_error","Cannot verify existing loot references."));
		if (*linked.begin()[0] == '1') {
			row_warnings.push_back({{"path",""},{"line",0},{"kind","reference"},{"error",false},
				{"message","Existing rows reference this ID. Creating it reconnects them and may prevent a later revert."}});
		}
	}
	if (op != Op::Delete && !t->document && t->check_row) {
		std::vector<std::string> errors, warnings;
		t->check_row(row, errors, warnings);
		for (const auto& w : warnings) {
			row_warnings.push_back(json{{"path", ""}, {"line", 0}, {"kind", "column"}, {"message", w}, {"error", false}});
		}
	}
	const auto new_row = op == Op::Delete ? std::optional<std::string>()
	                   : t->document      ? document
	                                      : std::optional<std::string>(cc::CanonicalJson(row, t->server_maintained));

	int seq = prev ? prev->seq : 1;
	if (!prev) {
		auto r = db.QueryDatabase(
			fmt::format("SELECT COALESCE(MAX(seq), 0) + 1 FROM hs_change_set_rows WHERE changeset_id = {}", id), false
		);
		if (r.Success() && r.RowCount() && r.begin()[0]) {
			seq = std::atoi(r.begin()[0]);
		}
	}
	db.QueryDatabase(
		fmt::format(
			"REPLACE INTO hs_change_set_rows (changeset_id, table_name, row_key, op, base_hash, base_row, new_row, seq) "
			"VALUES ({}, {}, {}, '{}', {}, {}, {}, {})",
			id, Q(db, t->name), Q(db, key_json), cc::OpName(op),
			base_hash ? fmt::format("UNHEX('{}')", cc::HexOf(*base_hash)) : std::string("NULL"),
			QOpt(db, base_row), QOpt(db, new_row), seq
		),
		false
	);
	db.QueryDatabase(
		fmt::format("UPDATE hs_change_sets SET state = 'draft', updated_at = NOW() WHERE id = {}", id), false
	);
	if (!db.TransactionCommitStrict().Success()) {
		db.TransactionRollbackStrict();
		return Answer::Error(500, "db_error", "the row could not be written");
	}
	Answer ans;
	ans.body = json{
		{"changeset", id},
		{"table", t->name},
		{"key", RowValuesJson(key)},
		{"op", cc::OpName(op)},
		{"base_hash", base_hash ? json(cc::HexOf(*base_hash)) : json(nullptr)},
		{"problems", ProblemsJson(problems)},
		{"warnings", row_warnings},
	};
	if (t->live == cc::Live::Spawn2) {
		ans.body["note"] = "spawn points go live at the zone's next boot, or at once when published with spawns: repop";
	}
	return ans;
}

Answer DeleteRow(Database& db, uint64_t id, const Actor& a, const std::string& table, const cc::RowValues& given)
{
	const auto* t = cc::FindTable(table);
	if (!t) {
		return Answer::Error(400, "invalid", fmt::format("{} is not a table change sets hold", table));
	}
	std::string   error;
	cc::RowValues key;
	if (!cc::KeyValues(*t, given, key, error)) {
		return Answer::Error(400, "invalid", error);
	}
	// under the set's lock, as PutRow and Publish take it
	if (!db.TransactionBeginStrict().Success()) {
		return Answer::Error(500, "db_error", "the transaction could not start");
	}
	const auto fail = [&](Answer ans) {
		db.TransactionRollbackStrict();
		return ans;
	};
	bool ok  = false;
	auto set = LoadSet(db, id, true, ok);
	if (!set) {
		return fail(
			ok ? Answer::Error(404, "not_found", fmt::format("no change set {}", id))
			   : Answer::Error(500, "db_error", "hs_change_sets could not be read")
		);
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, id, rows, true)) {
		return fail(Answer::Error(500, "db_error", "hs_change_set_rows could not be read"));
	}
	const auto d = cc::Decide(Action::Edit, InfoOf(*set, HoldsScripts(rows)), a.who);
	if (!d.allowed) {
		return fail(Refused(d));
	}
	// the key as PutRow stored it (NormalizeKey): as given, else in plain decimal, else as the row stores it
	const auto holds = [&](const cc::RowValues& k) {
		const auto text = cc::KeyJson(k);
		return std::any_of(rows.begin(), rows.end(), [&](const RowChange& c) { return c.table == t->name && c.key == text; });
	};
	if (!holds(key)) {
		auto plain = key;
		cc::NormalizeKey(*t, plain, std::nullopt);
		if (holds(plain)) {
			key = std::move(plain);
		}
		else if (t->loaded && !t->document) {
			const auto cur = ReadCurrent(db, *t, key, false, ok);
			if (ok && cur.row) {
				cc::NormalizeKey(*t, key, cur.row);
			}
		}
	}
	auto r = db.QueryDatabase(
		fmt::format(
			"DELETE hs_change_set_rows FROM hs_change_set_rows JOIN hs_change_sets ON hs_change_sets.id = changeset_id "
			"WHERE changeset_id = {} AND table_name = {} AND row_key = {} AND hs_change_sets.state IN "
			"('draft','failed','rejected')",
			id, Q(db, t->name), Q(db, cc::KeyJson(key))
		),
		false
	);
	if (!r.Success()) {
		return fail(Answer::Error(500, "db_error", "the row could not be removed"));
	}
	if (r.RowsAffected() == 0) {
		return fail(Answer::Error(404, "not_found", "the change set holds no such row (or is no longer a draft)"));
	}
	db.QueryDatabase(fmt::format("UPDATE hs_change_sets SET updated_at = NOW() WHERE id = {}", id), false);
	if (!db.TransactionCommitStrict().Success()) {
		db.TransactionRollbackStrict();
		return Answer::Error(500, "db_error", "the row could not be removed");
	}
	Answer ans;
	ans.body = json{{"changeset", id}, {"removed", true}};
	return ans;
}

Answer Transition(Database& db, uint64_t id, const Actor& a, Action action, const std::string& note, Database* player)
{
	if (action != Action::Submit && action != Action::Approve && action != Action::Reject && action != Action::Abandon) {
		return Answer::Error(400, "invalid", "not a state change");
	}
	if (note.size() > 2000) {
		return Answer::Error(400, "invalid", "a note is at most 2000 bytes");
	}
	// An approval validates first and records the rows edited outside change sets that would go live with it (the
	// stored validation lists them); the publish refuses when they differ then. A submitted set is frozen, so its own
	// rows cannot change in between.
	std::optional<std::string> direct_hash;
	if (action == Action::Approve) {
		bool ok  = false;
		auto set = LoadSet(db, id, false, ok);
		if (!set) {
			return ok ? Answer::Error(404, "not_found", fmt::format("no change set {}", id))
			          : Answer::Error(500, "db_error", "hs_change_sets could not be read");
		}
		std::vector<RowChange> rows;
		if (!LoadRows(db, id, rows)) {
			return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
		}
		const auto d = cc::Decide(action, InfoOf(*set, HoldsScripts(rows)), a.who);
		if (!d.allowed) {
			return Refused(d); // before the publish lock
		}
		PublishOptions o;
		o.validate_only = true;
		auto v          = Publish(db, id, a, o, player);
		if (!v.ok()) {
			v.message = "not approved: " + v.message;
			return v;
		}
		direct_hash = v.body.value("direct_edits_hash", std::string());
		if (direct_hash->empty()) {
			return Answer::Error(500, "internal", "the validation gave no direct edits hash");
		}
	}
	if (!db.TransactionBeginStrict().Success()) {
		return Answer::Error(500, "db_error", "the transaction could not start");
	}
	const auto fail = [&](Answer ans) {
		db.TransactionRollbackStrict();
		return ans;
	};
	bool ok  = false;
	auto set = LoadSet(db, id, true, ok);
	if (!ok) {
		return fail(Answer::Error(500, "db_error", "hs_change_sets could not be read"));
	}
	if (!set) {
		return fail(Answer::Error(404, "not_found", fmt::format("no change set {}", id)));
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, id, rows)) {
		return fail(Answer::Error(500, "db_error", "hs_change_set_rows could not be read"));
	}
	const auto d = cc::Decide(action, InfoOf(*set, HoldsScripts(rows)), a.who);
	if (!d.allowed) {
		return fail(Refused(d));
	}
	if (action == Action::Submit && rows.empty()) {
		// an empty change set publishes only the direct edits of the content tables: allowed, but said
		LogInfo("Change set [{}] submitted with no rows: its publish carries only direct edits", id);
	}
	std::string set_sql = fmt::format("state = '{}', updated_at = NOW()", cc::StateName(d.next));
	if (action == Action::Submit) {
		set_sql += ", submitted_at = NOW(), reviewed_by = NULL, reviewed_by_id = NULL, reviewed_at = NULL, review_note = NULL, "
		           "approved_direct_edits = NULL";
	}
	if (action == Action::Approve || action == Action::Reject) {
		set_sql += fmt::format(
			", reviewed_by = {}, reviewed_by_id = {}, reviewed_at = NOW(), review_note = {}, approved_direct_edits = {}",
			Q(db, a.name.substr(0, 64)), a.id, note.empty() ? std::string("NULL") : Q(db, note),
			direct_hash ? Q(db, *direct_hash) : std::string("NULL")
		);
	}
	db.QueryDatabase(fmt::format("UPDATE hs_change_sets SET {} WHERE id = {}", set_sql, id), false);
	// the approver (and every other step) in the audit log, in the same transaction (owner's answer 33)
	auto e    = EntryOf(a, std::string("changeset.") + cc::ActionName(action), id);
	e.message = fmt::format(
		"change set #{} '{}' by {}: {} -> {}{}", id, set->title, set->created_by, cc::StateName(set->state),
		cc::StateName(d.next), note.empty() ? "" : " (" + note + ")"
	);
	std::string error;
	if (!hs::audit::Write(db, e, &error)) {
		return fail(Answer::Error(500, "audit_failed", "the audit row could not be written: " + error));
	}
	if (!db.TransactionCommitStrict().Success()) {
		db.TransactionRollbackStrict();
		return Answer::Error(500, "db_error", "the change could not be committed");
	}
	return Show(db, id);
}

Answer Revert(Database& db, uint64_t id, const Actor& a)
{
	bool ok  = false;
	auto set = LoadSet(db, id, false, ok);
	if (!set) {
		return ok ? Answer::Error(404, "not_found", fmt::format("no change set {}", id))
		          : Answer::Error(500, "db_error", "hs_change_sets could not be read");
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, id, rows)) {
		return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
	}
	const auto d = cc::Decide(Action::Revert, InfoOf(*set, HoldsScripts(rows)), a.who);
	if (!d.allowed) {
		return Refused(d);
	}
	if (!db.TransactionBeginStrict().Success()) {
		return Answer::Error(500, "db_error", "the transaction could not start");
	}
	const auto title = fmt::format("revert of #{}: {}", id, set->title).substr(0, 200);
	auto       r     = db.QueryDatabase(
		fmt::format(
			"INSERT INTO hs_change_sets (title, description, state, created_by, created_by_id, created_at, updated_at, "
			"reverts_id) VALUES ({}, {}, 'draft', {}, {}, NOW(), NOW(), {})",
			Q(db, title), Q(db, fmt::format("Puts back what change set #{} changed", id)), Q(db, a.name.substr(0, 64)),
			a.id, id
		),
		false
	);
	const uint64_t rid = r.Success() ? r.LastInsertedID() : 0;
	int            seq = 0;
	bool written = rid != 0;
	for (const auto& published : rows) {
		// each row gets the published change set's before value; its base is the after value (cc::RevertOf)
		const auto c = cc::RevertOf(published);
		written      = written && db.QueryDatabase(
			fmt::format(
				"INSERT INTO hs_change_set_rows (changeset_id, table_name, row_key, op, base_hash, base_row, new_row, seq) "
				"VALUES ({}, {}, {}, '{}', {}, {}, {}, {})",
				rid, Q(db, c.table), Q(db, c.key), cc::OpName(c.op),
				c.base_hash ? fmt::format("UNHEX('{}')", cc::HexOf(*c.base_hash)) : std::string("NULL"),
				QOpt(db, c.base_row), QOpt(db, c.new_row), ++seq
			),
			false
		).Success();
	}
	auto e    = EntryOf(a, "changeset.revert", id);
	e.message = fmt::format("change set #{} made to revert #{} '{}'", rid, id, set->title);
	std::string error;
	if (!written || !hs::audit::Write(db, e, &error) || !db.TransactionCommitStrict().Success()) {
		db.TransactionRollbackStrict();
		return Answer::Error(500, "db_error", "the revert could not be made" + (error.empty() ? "" : ": " + error));
	}
	return Show(db, rid);
}

Answer Publish(Database& db, uint64_t id, const Actor& a, const PublishOptions& o, Database* player)
{
	namespace hc = hs::content;

	// 1. the publish lock, on this connection (the transaction below runs on it too)
	hc::SqlApplyStore store(db);
	std::string       error;
	LockGuard         guard{store};
	{
		const int got = store.Lock(10, error);
		if (got == 0) {
			return Answer::Error(409, "busy", hc::kBeingPublished);
		}
		if (got < 0) {
			return Answer::Error(500, "db_error", "the publish lock could not be taken: " + error);
		}
		guard.held = true;
	}
	// 2. DDL before the transaction
	if (!EnsureAll(db, error)) {
		return Answer::Error(500, "db_error", error);
	}

	bool ok  = false;
	auto set = LoadSet(db, id, false, ok);
	if (!set) {
		return ok ? Answer::Error(404, "not_found", fmt::format("no change set {}", id))
		          : Answer::Error(500, "db_error", "hs_change_sets could not be read");
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, id, rows)) {
		return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
	}
	const bool scripts = HoldsScripts(rows);
	cc::Decision d;
	if (o.validate_only && (set->state == State::Published || set->state == State::Abandoned)) {
		return Answer::Error(409, "conflict", fmt::format("a {} change set is not validated", cc::StateName(set->state)));
	}
	if (!o.validate_only) {
		d = cc::Decide(Action::Publish, InfoOf(*set, scripts), a.who);
		if (!d.allowed) {
			return Refused(d);
		}
		if (d.review) {
			// a content developer's publish is submitted for review (owner's answer 33)
			auto t = Transition(db, id, a, Action::Submit, "", player);
			if (t.ok()) {
				t.status          = 202;
				t.body["message"] = "submitted for review: an admin or owner approves and publishes it";
			}
			return t;
		}
	}
	const State expected = set->state;

	// every row's table must be editable here and now (a descriptor read-only, or a table this database lacks)
	for (const auto& r : rows) {
		const auto* t = cc::FindTable(r.table);
		if (!t || !t->loaded || !t->editable) {
			return Answer::Error(
				422, "invalid",
				fmt::format("{} cannot be published: {}", r.table, !t ? "no descriptor" : !t->loaded ? "not in the content database" : t->read_only_why)
			);
		}
	}
	// a repop needs spawn rows to name its zones
	if (o.repop && cc::SpawnZonesOf(rows).empty() && cc::SpawnGroupIdsOf(rows).empty()) {
		return Answer::Error(400, "invalid", "spawns: repop needs spawn rows (spawn2, spawngroup, spawnentry) in the change set");
	}

	// 3. the script checks: problems refuse the publish
	json validation{{"problems", json::array()}, {"warnings", json::array()}, {"conflicts", json::array()}};
	auto problems = CheckScripts(db, rows, error, ok);
	if (!ok) {
		return Answer::Error(500, "db_error", "quest_scripts could not be read: " + error);
	}
	for (const auto& p : ProblemsJson(problems)) {
		validation[p.value("error", true) ? "problems" : "warnings"].push_back(p);
	}
	const auto refuse = [&](int status, const std::string& code, const std::string& message) {
		validation["message"] = message;
		if (o.validate_only) {
			NoteValidation(db, id, validation);
		}
		else {
			MarkFailed(db, id, validation);
		}
		return Answer::Error(status, code, message, validation);
	};
	if (HasErrors(problems)) {
		return refuse(422, "check_failed", "the scripts do not pass their checks");
	}

	TaskEditPlan task_plan;
	if (auto issue = PlanTaskChanges(rows, task_plan); !issue.empty()) return refuse(422,"invalid",issue);
	const bool needs_drain = task_plan.needs_drain || std::any_of(rows.begin(),rows.end(),[](const auto& c) {
		return c.table == "tradeskill_recipe" && c.op == Op::Delete;
	});
	MaintenanceGuard maintenance{player ? *player : db};
	if (needs_drain && !o.validate_only &&
	    (!o.offline_maintenance || !maintenance.Acquire())) {
		return Answer::Error(409, "busy", "Stop world and all zones cleanly, inhibit restarts and run standalone hs-control --offline-maintenance.");
	}

	// 4. one transaction
	if (!store.Begin(error)) {
		return Answer::Error(500, "db_error", error);
	}
	bool       open     = true;
	const auto rollback = [&] {
		if (open) {
			store.Rollback();
			open = false;
		}
	};
	std::optional<std::string> approved_direct; // as the lock finds it
	{
		auto again = LoadSet(db, id, true, ok);
		if (again) {
			approved_direct = again->approved_direct_edits;
		}
		if (!again || again->state != expected) {
			rollback();
			return Answer::Error(409, "conflict", "the change set changed while it was being published: try again");
		}
		// rows edited between the checks above and this lock (PutRow and DeleteRow leave a draft a draft): what was
		// checked must be what is written and recorded
		std::vector<RowChange> locked;
		if (!LoadRows(db, id, locked, true)) {
			rollback();
			return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
		}
		if (!cc::SameRows(rows, locked)) {
			rollback();
			return Answer::Error(409, "conflict", "the change set's rows changed while it was being published: try again");
		}
	}

	// 5. every row's base, under FOR UPDATE
	const bool data_name = HasDataName(db);
	const auto order     = cc::WriteOrder(rows);
	std::map<const RowChange*, Current> current;
	for (const auto* c : order) {
		const auto*   t = cc::FindTable(c->table);
		cc::RowValues key;
		if (!t || !cc::ParseCanonical(c->key, key)) {
			rollback();
			return refuse(422, "invalid", fmt::format("row {} {} cannot be read back", c->table, c->key));
		}
		auto cur = ReadCurrent(db, *t, key, true, ok);
		if (!ok) {
			rollback();
			return Answer::Error(500, "db_error", fmt::format("{} could not be read", t->name));
		}
		if (t->section == "factions" && cur.row && !cc::CheckRow(*t, *cur.row).empty()) {
			rollback();
			return refuse(422, "invalid", "This legacy faction row cannot be safely restored.");
		}
		if (t->section == "loot" && cur.row && !LootRestorable(db,*t,*cur.row,true)) {
			rollback();
			return refuse(422, "invalid", "This loot row cannot be safely restored.");
		}
		if (t->name == "loottable" && c->op == Op::Delete && !GlobalLootFree(db,key,true)) {
			rollback();
			return refuse(422, "invalid", "Cannot verify that this table is unused by global loot.");
		}
		// Also guard drafts created before the merchant checks were introduced.
		if (t->name == "merchantlist" && cur.row && !MerchantRestorable(db, *t, *cur.row, true)) {
			rollback();
			return refuse(422, "invalid", "This legacy merchant slot cannot be safely restored.");
		}
		const auto conflict = cc::CheckBase(*c, cur.hash);
		if (conflict != cc::Conflict::None) {
			validation["conflicts"].push_back(json{
				{"table", c->table}, {"key", RowValuesJson(key)}, {"op", cc::OpName(c->op)}, {"why", cc::ConflictText(conflict)},
			});
		}
		current[c] = std::move(cur);
	}
	if (!validation["conflicts"].empty()) {
		rollback();
		return refuse(409, "conflict", "rows changed since they were drafted");
	}

	// the journal rows this change set's own rows move (slice M6): not direct edits. A grouped key (one journal row
	// over several table rows: the client policy's forms, a rank's AA effects or prerequisites) is the change set's
	// only when its source matched the journal before these writes (slice M6b); otherwise other rows of it were edited
	// outside change sets, and the key goes live as a direct edit the approval must see.
	cc::OwnKeys split;
	if (!cc::SplitOwnKeys(rows, [&](const auto& k, bool& matches) { return GroupedKeyMatches(db, k, matches, error); }, split)) {
		rollback();
		return Answer::Error(500, "db_error", error);
	}
	const auto& own = split.own;
	for (const auto& k : split.direct_grouped) {
		validation["warnings"].push_back(json{
			{"path", ""}, {"line", 0}, {"kind", "direct_edit"}, {"error", false},
			{"message", fmt::format(
				"content domain {} key {} holds rows edited outside change sets: they go live with this publish",
				k.first, k.second
			)},
		});
	}

	// PEQ also makes (merchantid, item) unique. Collect the final assignments
	// before writing so a slot swap cannot collide halfway through publication.
	using MerchantItem = std::pair<std::string, std::string>;
	std::map<MerchantItem, const RowChange*> assigned;
	// the column checks again, on what is written (the schema may have changed since the rows were drafted)
	for (const auto* c : order) {
		const auto*   t = cc::FindTable(c->table);
		cc::RowValues row;
		if (c->op == Op::Delete || t->document || !c->new_row) {
			continue;
		}
		if (!cc::ParseCanonical(*c->new_row, row)) {
			rollback();
			return refuse(422, "invalid", fmt::format("row {} {} cannot be read back", c->table, c->key));
		}
		if (t->name == "merchantlist" && row["merchantid"] && row["item"] &&
		    !assigned.emplace(MerchantItem{*row["merchantid"], *row["item"]}, c).second) {
			rollback();
			return refuse(422, "invalid", "A merchant cannot offer the same item in multiple slots.");
		}
		for (const auto& bad : cc::CheckRow(*t, row)) {
			validation["problems"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "column"}, {"message", bad}, {"error", true}});
		}
	}
	if (!validation["problems"].empty()) {
		rollback();
		return refuse(422, "invalid", "rows do not fit their columns");
	}

	// Release only keys another slot needs. All touched rows are locked and
	// checked above. Reinsert full rows in this same transaction, retaining
	// the original update in the audit, reference checks and revert.
	std::set<const RowChange*> reinsert;
	for (const auto* c : order) {
		if (c->table != "merchantlist" || c->op != Op::Update || !current.at(c).row) {
			continue;
		}
		const auto& before = *current.at(c).row;
		const auto target = assigned.find({*before.at("merchantid"), *before.at("item")});
		if (target == assigned.end() || target->second == c) {
			continue;
		}
		auto release = *c;
		release.op = Op::Delete;
		if (!cc::WriteChange(db, *cc::FindTable(c->table), release, {}, error)) {
			rollback();
			return refuse(500, "db_error", error);
		}
		reinsert.insert(c);
	}

	// 6. the rows, columns from the descriptor only (a document through its hooks); 9. the scripts'
	// server-maintained columns with them
	for (const auto* c : order) {
		const auto*   t = cc::FindTable(c->table);
		cc::RowValues key, row;
		cc::ParseCanonical(c->key, key);
		if (c->new_row && !t->document && !cc::ParseCanonical(*c->new_row, row)) {
			rollback();
			return refuse(422, "invalid", fmt::format("row {} {} cannot be read back", c->table, c->key));
		}
		std::map<std::string, std::string> extra;
		if (t->scripts && c->op != Op::Delete) {
			extra = ScriptColumns(db, *key["path"], row.count("body") && row["body"] ? *row["body"] : "", a, data_name);
		}
		if (!t->updated_by_column.empty() && c->op != Op::Delete) {
			extra[t->updated_by_column] = Q(db, ("hs-control:" + a.name).substr(0, 64));
		}
		std::optional<RowChange> insertion;
		if (reinsert.count(c)) {
			insertion = *c;
			insertion->op = Op::Insert;
		}
		if (!cc::WriteChange(db, *t, insertion ? *insertion : *c, extra, error)) {
			rollback();
			return refuse(500, "db_error", error);
		}
	}
	if (std::any_of(rows.begin(), rows.end(), [](const RowChange& c) { return c.table == "skill_caps"; })) {
		auto result = db.QueryDatabase(std::string("SELECT class_id, skill_id, level, cap, class_ FROM skill_caps"), false);
		if (!result.Success()) {
			rollback();
			return refuse(500, "db_error", "Could not verify the final skill-cap table.");
		}
		std::vector<hs::content::SkillCap> caps;
		caps.reserve(result.RowCount());
		for (auto row = result.begin(); row != result.end(); ++row) {
			if (!row[0] || !row[1] || !row[2] || !row[3] || !row[4] ||
			    std::strtoll(row[0], nullptr, 10) != std::strtoll(row[4], nullptr, 10)) {
				rollback();
				return refuse(422, "validation_failed", "Every skill-cap row needs class_ equal to class_id and non-null feed fields.");
			}
			caps.push_back({std::strtoll(row[0], nullptr, 10), std::strtoll(row[1], nullptr, 10),
				std::strtoll(row[2], nullptr, 10), std::strtoll(row[3], nullptr, 10)});
		}
		hs::content::Rows fed;
		if (!hs::content::SkillCapRows(caps, fed, error)) {
			rollback();
			return refuse(422, "validation_failed", error);
		}
	}

	// what each written row reads back as (the text protocol: a FLOAT written as 1.50 reads 1.5): the published
	// change set keeps it, so its audit row and a revert's base_hash match the stored row
	std::map<const RowChange*, std::optional<std::string>> published;
	for (const auto* c : order) {
		published[c] = c->new_row;
		if (c->op == Op::Delete) {
			continue;
		}
		const auto*   t = cc::FindTable(c->table);
		cc::RowValues key;
		cc::ParseCanonical(c->key, key);
		auto back = ReadCurrent(db, *t, key, false, ok);
		if (!ok || !back.canonical) {
			rollback();
			return refuse(500, "db_error", fmt::format("{} {} could not be read back after the write", c->table, c->key));
		}
		if (back.canonical != c->new_row) {
			published[c] = back.canonical;
		}
	}

	if (auto issue = CheckTaskChanges(db, player ? *player : db, task_plan); !issue.empty()) {
		rollback();
		return refuse(422, "invalid", issue);
	}

	if (auto issue = CheckAchievementChanges(db, player ? *player : db, rows); !issue.empty()) {
		rollback();
		return refuse(422, "invalid", issue);
	}

	// Learned recipe IDs and made counts belong to Player. Do not let
	// deletion or reuse attach them to a different recipe.
	std::set<uint32_t> recipe_keys;
	for (const auto& change : rows) {
		if (change.table != "tradeskill_recipe" || change.op == Op::Update) continue;
		cc::RowValues key;
		if (!cc::ParseCanonical(change.key, key) || !key["id"]) {
			rollback();
			return refuse(422, "invalid", "Invalid recipe key.");
		}
		recipe_keys.insert(static_cast<uint32_t>(std::strtoul(key["id"]->c_str(), nullptr, 10)));
	}
	if (!recipe_keys.empty()) {
		auto learned = (player ? *player : db).QueryDatabase(fmt::format(
			"SELECT 1 FROM char_recipe_list WHERE recipe_id IN ({}) LIMIT 1", fmt::join(recipe_keys, ",")), false);
		if (!learned.Success() || learned.RowCount()) {
			rollback();
			return refuse(422, "invalid", "Cannot confirm recipe IDs are free of learned recipes and combine counts.");
		}
	}

	if (needs_drain) {
		validation["warnings"].push_back(json{{"path",""},{"line",0},{"kind","maintenance"},{"error",false},
			{"message","Publication requires stopped worlds and zones, restarts inhibited and standalone hs-control --offline-maintenance."}});
	}
	if (needs_drain && o.validate_only) {
		auto online = (player ? *player : db).QueryDatabase(std::string("SELECT 1 FROM hs_character_online LIMIT 1"), false);
		if (!online.Success() || online.RowCount()) {
			rollback();
			return refuse(409, "busy", "Drain online and zoning characters before changing existing task objectives or rewards or deleting recipes.");
		}
	}

	// A task with zero amount awards the NPC template's standings. A
	// nonzero amount points to the player faction with the same numeric ID.
	// Check the proposed state, including task edits in this transaction.
	for (const auto* c : order) {
		if (c->op == Op::Update || (c->table != "faction_list" && c->table != "npc_faction")) continue;
		cc::RowValues key;
		cc::ParseCanonical(c->key, key);
		const bool faction = c->table == "faction_list";
		if (faction && !FactionIdFree(player ? *player : db, key)) {
			rollback();
			return refuse(422, "invalid", "This faction ID cannot be safely allocated or retired.");
		}
		if (c->op == Op::Delete) {
			auto tasks = db.QueryDatabase(fmt::format(
				"SELECT 1 FROM tasks WHERE faction_reward={} AND COALESCE(faction_amount,0){}0 LIMIT 1",
				Q(db, *key.at("id")), faction ? "<>" : "="), false);
			if (!tasks.Success() || tasks.RowCount()) {
				rollback();
				return refuse(422, "invalid", "Cannot verify that this faction is unused by task rewards.");
			}
		}
	}

	// references after the writes (rows this change set adds or removes count), and rows left naming a deleted one
	{
		const auto esc   = EscOf(db);
		const auto count = [&](const std::string& table, const std::string& column, const std::string& value,
		                       char list_separator) -> std::optional<uint64_t> {
			auto r = db.QueryDatabase(cc::CountSql(table, column, value, esc, list_separator), false);
			if (!r.Success() || !r.RowCount() || !r.begin()[0]) {
				return std::nullopt;
			}
			return std::strtoull(r.begin()[0], nullptr, 10);
		};
		const auto count_composite = [&](const std::string& table, const std::vector<std::string>& columns,
		                                 const std::vector<std::string>& values) -> std::optional<uint64_t> {
			const auto sql = cc::CountSql(table, columns, values, esc);
			if (sql.empty()) {
				return std::nullopt;
			}
			auto r = db.QueryDatabase(sql, false);
			if (!r.Success() || !r.RowCount() || !r.begin()[0]) {
				return std::nullopt;
			}
			return std::strtoull(r.begin()[0], nullptr, 10);
		};
		const auto refs        = cc::CheckReferences(rows, count, count_composite);
		const auto grid_spawns = cc::CheckGridSpawns(db, rows);
		const auto zone_rows   = cc::CheckZoneRows(db, rows);
		for (const auto* result : {&refs, &grid_spawns, &zone_rows}) {
			for (const auto& w : result->warnings) {
				validation["warnings"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "reference"}, {"message", w}, {"error", false}});
			}
			for (const auto& e : result->errors) {
				validation["problems"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "reference"}, {"message", e}, {"error", true}});
			}
		}
		if (!refs.errors.empty() || !grid_spawns.errors.empty() || !zone_rows.errors.empty()) {
			rollback();
			return refuse(422, "validation_failed", "references do not hold");
		}
	}

	// what the publish must reload beyond the rows' own ids: NPC types naming a changed tint, zones whose spawn
	// points use a changed spawn group
	cc::EffectOptions effect_options;
	effect_options.reset_quest_timers = o.reset_quest_timers;
	effect_options.repop              = o.repop;
	{
		const auto in_list = [](const std::set<uint32_t>& ids) {
			std::string out;
			for (const auto v : ids) {
				out += (out.empty() ? "" : ",") + std::to_string(v);
			}
			return out;
		};
		// Mob::MakeAura checks both spells, including player_1, on every cast.
		// Validate even unchanged links on edited definitions after all draft writes.
		std::set<uint32_t> aura_ids;
		for (const auto* c : order) {
			if (c->table != "auras" || c->op == Op::Delete) continue;
			cc::RowValues key;
			if (!cc::ParseCanonical(c->key, key) || !key.count("type") || !key.at("type")) {
				rollback();
				return refuse(422, "invalid", "An aura needs a casting spell key");
			}
			aura_ids.insert(static_cast<uint32_t>(std::strtoul(key.at("type")->c_str(), nullptr, 10)));
		}
		if (!aura_ids.empty()) {
			auto result = db.QueryDatabase(fmt::format(
				"SELECT a.type FROM auras a JOIN spells_new s ON s.id=a.type JOIN spells_new e ON e.id=a.spell_id "
				"JOIN npc_types n ON n.id=a.npc_type WHERE a.type IN ({}) "
				"AND ASCII(s.player_1)>0 AND ASCII(e.player_1)>0 AND {} AND NOT {}",
				in_list(aura_ids), HasPersistentEffect(AuraSpell::Cast), HasPersistentEffect(AuraSpell::Effect)), false);
			if (!result.Success()) {
				rollback();
				return refuse(500, "db_error", "Could not verify aura spells and NPCs");
			}
			for (auto row = result.begin(); row != result.end(); ++row)
				aura_ids.erase(static_cast<uint32_t>(std::strtoul(row[0], nullptr, 10)));
			if (!aura_ids.empty()) {
				validation["problems"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "reference"}, {"error", true},
					{"message", fmt::format("Aura {} needs an NPC template and valid spells with player_1. Only the casting spell must contain PersistentEffect (351)", *aura_ids.begin())}});
				rollback();
				return refuse(422, "validation_failed", "Invalid aura references");
			}
		}
		const auto evolution = cc::CheckEvolutionChains(db, rows);
		if (!evolution.ok) {
			rollback();
			return refuse(500, "db_error", "Could not verify evolution chains");
		}
		for (const auto& message : evolution.warnings)
			validation["warnings"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "evolution"}, {"error", false}, {"message", message}});
		if (!evolution.errors.empty()) {
			for (const auto& message : evolution.errors)
				validation["problems"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "evolution"}, {"error", true}, {"message", message}});
			rollback();
			return refuse(422, "validation_failed", "Check evolution chains");
		}
		// A draft can move or delete the last component. Check both recipes against the final
		// database state, including new items, while these writes can still be rolled back.
		const auto recipes = cc::RecipeIdsOf(rows);
		if (!recipes.empty()) {
			auto result = db.QueryDatabase(fmt::format(
				"SELECT r.id, r.enabled, r.quest, COALESCE(SUM(e.iscontainer = 1),0), "
				"COALESCE(SUM(e.componentcount),0), COALESCE(SUM(e.successcount),0), "
				"MIN(CASE WHEN e.id IS NOT NULL AND i.id IS NULL AND "
				"(e.iscontainer = 0 OR e.item_id > 255) THEN e.item_id END) "
				"FROM tradeskill_recipe r LEFT JOIN tradeskill_recipe_entries e ON e.recipe_id=r.id "
				"LEFT JOIN items i ON i.id=e.item_id WHERE r.id IN ({}) GROUP BY r.id,r.enabled,r.quest",
				in_list(recipes)), false);
			if (!result.Success()) {
				rollback();
				return refuse(500, "db_error", "could not check tradeskill recipes");
			}
			for (auto row = result.begin(); row != result.end(); ++row) {
				const auto number = [&](int i) { return row[i] ? std::strtoull(row[i], nullptr, 10) : 0ULL; };
				const auto problem = row[6] ? fmt::format("item {} does not exist", row[6]) :
					cc::RecipeProblem(number(1), number(2), number(3), number(4), number(5));
				if (!problem.empty()) {
					validation["problems"].push_back(json{
						{"path", ""}, {"line", 0}, {"kind", "recipe"}, {"error", true},
						{"message", fmt::format("Recipe {}: {}", row[0], problem)}
					});
				}
			}
			// Manual combines match a bag type OR item ID, then the
			// component multiset. Flags and skill do not disambiguate.
			// Ten slots bound a valid signature to under 150 bytes.
			auto collisions = db.QueryDatabase(fmt::format(
				"WITH inputs AS (SELECT e.recipe_id id,"
				" GROUP_CONCAT(CONCAT(e.item_id,':',e.componentcount) ORDER BY e.item_id) sig,"
				" COUNT(*) <> COUNT(DISTINCT e.item_id) repeated"
				" FROM tradeskill_recipe_entries e JOIN tradeskill_recipe r ON r.id=e.recipe_id"
				" WHERE r.enabled AND e.componentcount>0 GROUP BY e.recipe_id HAVING SUM(e.componentcount)<=10)"
				" SELECT a.id,b.id FROM inputs a JOIN inputs b ON b.sig=a.sig"
				" JOIN tradeskill_recipe_entries x ON x.recipe_id=a.id AND x.iscontainer=1"
				" JOIN tradeskill_recipe_entries y ON y.recipe_id=b.id AND y.iscontainer=1"
				" LEFT JOIN items i ON i.id=x.item_id LEFT JOIN items j ON j.id=y.item_id"
				" WHERE a.id IN ({}) AND (a.repeated OR (a.id<>b.id AND (x.item_id=y.item_id"
				" OR (x.item_id>255 AND i.bagtype=y.item_id) OR (y.item_id>255 AND j.bagtype=x.item_id)))) LIMIT 1",
				in_list(recipes)), false);
			if (!collisions.Success()) {
				rollback();
				return refuse(500, "db_error", "Could not compare tradeskill inputs.");
			}
			if (collisions.RowCount()) {
				auto match = collisions.begin();
				validation["problems"].push_back(json{
					{"path", ""}, {"line", 0}, {"kind", "recipe"}, {"error", true},
					{"message", std::string_view(match[0]) == match[1]
						? fmt::format("Recipe {}: combine duplicate component rows into one quantity", match[0])
						: fmt::format("Recipes {} and {} match the same manual combine. Change the inputs or disable one.", match[0],match[1])}
				});
			}
			if (!validation["problems"].empty()) {
				rollback();
				return refuse(422, "validation_failed", "check recipe entries");
			}
		}
		const auto tints = cc::TintIdsOf(rows);
		if (!tints.empty() && cc::FindTable("npc_types") && cc::FindTable("npc_types")->loaded) {
			auto r = db.QueryDatabase(
				fmt::format("SELECT id FROM npc_types WHERE armortint_id IN ({}) LIMIT {}", in_list(tints), protocol::kMaxPublishIds),
				false
			);
			for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
				effect_options.more_npc_types.insert(static_cast<uint32_t>(std::strtoul(row[0], nullptr, 10)));
			}
		}
		auto zones   = cc::SpawnZonesOf(rows);
		const auto groups = cc::SpawnGroupIdsOf(rows);
		if (!groups.empty() && cc::FindTable("spawn2") && cc::FindTable("spawn2")->loaded) {
			auto r = db.QueryDatabase(
				fmt::format("SELECT DISTINCT zone FROM spawn2 WHERE spawngroupID IN ({}) LIMIT {}", in_list(groups), protocol::kMaxZones + 1),
				false
			);
			if (!r.Success()) {
				rollback();
				return refuse(500, "db_error", "Could not resolve the zones affected by spawn group edits");
			}
			if (r.RowCount() > protocol::kMaxZones) {
				if (o.repop) {
					rollback();
					return refuse(422, "invalid", "Too many zones for a single repop. Split the change or publish for next boot.");
				}
				validation["warnings"].push_back(json{
					{"path", ""}, {"line", 0}, {"kind", "spawns"}, {"error", false},
					{"message", "The affected zone list is incomplete. More zones use these groups than one repop can target."},
				});
			}
			for (auto row = r.begin(); row != r.end(); ++row) {
				const std::string z = row[0] ? row[0] : "";
				if (!z.empty() && !protocol::ValidShortName(z)) {
					// a spawn point of a changed group in a zone no delivery can name (PEQ data): not repopped
					validation["warnings"].push_back(json{
						{"path", ""}, {"line", 0}, {"kind", "spawns"}, {"error", false},
						{"message", fmt::format("spawn2 names zone '{}', which is not a zone short name: it is not repopped", z)},
					});
					continue;
				}
				if (!z.empty() && std::find(zones.begin(), zones.end(), z) == zones.end()) {
					zones.push_back(z);
					effect_options.more_zones.push_back(z);
				}
			}
		}
		if (o.repop && zones.size() > protocol::kMaxZones) {
			rollback();
			return refuse(422, "invalid", "Too many zones for a single repop. Split the change or publish for next boot.");
		}
		validation["spawn_zones"] = zones;
		if (!zones.empty()) {
			std::string list;
			for (const auto& z : zones) {
				list += (list.empty() ? "" : ", ") + z;
			}
			validation["warnings"].push_back(json{
				{"path", ""}, {"line", 0}, {"kind", "spawns"}, {"error", false},
				{"message", o.repop
					? fmt::format("repop of {}: every NPC there despawns and respawns, and quest and zone timers there are cleared (running encounters break)", list)
					: fmt::format("spawn changes in {} go live at each zone's next boot (publish with spawns: repop to repop them now; a repop despawns every NPC there and clears quest and zone timers)", list)},
			});
		}
		if (o.repop && zones.empty()) {
			rollback();
			return refuse(422, "invalid", "spawns: repop: no zone uses the change set's spawn rows");
		}
	}

	// 7 and 8. validation on the new state and the journal at the next version: RunApply kind publish, in this
	// transaction
	hc::ApplyInput in;
	in.kind              = hc::ApplyKind::Publish;
	in.who               = ("hs-control:" + a.name).substr(0, 64);
	in.note              = fmt::format("change set #{}: {}", id, set->title).substr(0, 200);
	in.force_bump        = true;
	in.actor.source      = a.source;
	in.actor.admin_id    = a.id;
	in.actor.name        = a.name;
	in.actor.role        = a.role;
	in.actor.request_id  = a.request_id;
	auto out = hc::RunApply(store, in);
	for (const auto& w : out.warnings) {
		validation["warnings"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "content"}, {"message", w}, {"error", false}});
	}
	if (!out.ok && !out.held_by.empty()) {
		// a deploy holds publishes that would make a registry version (slice D5-6b, hot-patch-ops.md 4.5)
		rollback();
		return refuse(409, "held", out.held_by);
	}
	if (!out.ok) {
		rollback();
		for (const auto& p : out.problems) {
			validation["problems"].push_back(json{{"path", ""}, {"line", 0}, {"kind", "content"}, {"message", p}, {"error", true}});
		}
		return refuse(422, "validation_failed", out.error.empty() ? "the content does not validate" : out.error);
	}
	// rows the journal took that no change set row named: direct edits of the content tables (management.md
	// "Direct edits outside change sets"). The change set's own rows of journaled tables (spells_new, items, the
	// Fellowship kit tables) are journaled by this publish too, and are not direct edits.
	const auto direct_keys = cc::DirectKeysOf(out.changes.keys, own);
	validation["direct_edits"] = direct_keys.size();
	validation["version"]      = out.next.version;
	{
		std::vector<cc::DirectEdit> direct;
		json                        keys = json::array();
		for (const auto& k : direct_keys) {
			cc::DirectEdit e;
			e.domain      = k.first;
			e.key         = k.second;
			const auto it = out.next.rows.find(k);
			if (it != out.next.rows.end()) {
				e.hash    = it->second.hash;
				e.deleted = it->second.deleted;
			}
			if (keys.size() < hc::kAuditKeysMax) {
				keys.push_back(json::array({k.first, k.second}));
			}
			direct.push_back(std::move(e));
		}
		// what an approver sees and approves (Show gives the stored validation): the rows edited outside change
		// sets that go live with this one
		validation["direct_edit_keys"]  = std::move(keys);
		validation["direct_edits_hash"] = cc::DirectEditsHash(std::move(direct));
	}
	if (!o.validate_only && expected == State::Approved &&
		approved_direct.value_or("") != validation["direct_edits_hash"].get<std::string>()) {
		rollback();
		return refuse(
			409, "conflict",
			"the rows edited outside change sets that would go live with it differ from what was approved: submit it "
			"again for review"
		);
	}

	// what the publish stores must be what delivery reads back (PendingSets: ParsePublished, whose limits are the
	// wire's): refused here rather than delivered as a bare quests reload
	auto effects      = cc::EffectsOf(rows, effect_options);
	auto effects_json = protocol::PublishedJson(effects);
	effects_json.erase("op");
	{
		protocol::Published back;
		std::string         why;
		auto                check = effects_json;
		check.erase("changesets");
		check.erase("version");
		if (!protocol::ParsePublished(check, back, why)) {
			rollback();
			return refuse(
				422, "invalid",
				fmt::format("what this change set reloads does not fit one delivery ({}): split it into smaller change sets", why)
			);
		}
	}

	if (o.validate_only) {
		rollback();
		validation["ok"] = true;
		NoteValidation(db, id, validation);
		Answer ans;
		ans.body = validation;
		return ans;
	}

	// 10. the change set and its audit rows
	const uint32_t version = out.next.version;
	const auto     update  = db.QueryDatabase(
		fmt::format(
			"UPDATE hs_change_sets SET state = 'published', published_by = {}, published_at = NOW(), content_version = {}, "
			"live_state = 'pending', live_at = NULL, effects = {}, validation = {}, updated_at = NOW() WHERE id = {}",
			Q(db, a.name.substr(0, 64)), version, Q(db, Dump(effects_json)), Q(db, Dump(validation)), id
		),
		false
	);
	if (!update.Success()) {
		rollback();
		return refuse(500, "db_error", "the change set could not be marked published");
	}
	for (const auto* c : order) {
		if (published[c] == c->new_row) {
			continue;
		}
		const auto r = db.QueryDatabase(
			fmt::format(
				"UPDATE hs_change_set_rows SET new_row = {} WHERE changeset_id = {} AND table_name = {} AND row_key = {}",
				QOpt(db, published[c]), id, Q(db, c->table), Q(db, c->key)
			),
			false
		);
		if (!r.Success()) {
			rollback();
			return refuse(500, "db_error", "the published rows could not be recorded");
		}
	}
	for (const auto* c : order) {
		auto e            = EntryOf(a, "changeset.row", id);
		e.target_type     = c->table;
		e.target_key      = c->key;
		e.content_version = version;
		const auto& cur   = current[c];
		e.before          = cur.canonical;
		e.after           = published[c];
		e.message         = cc::OpName(c->op);
		if (!hs::audit::Write(db, e, &error)) {
			rollback();
			return refuse(500, "audit_failed", "the audit rows could not be written: " + error);
		}
	}
	{
		auto e            = hc::AuditEntryFor(out.audit);
		e.action          = "changeset.publish";
		e.changeset_id    = id;
		e.content_version = version;
		e.message         = fmt::format(
			"change set #{} '{}' by {}{}: {} rows; content version {}{}", id, set->title, set->created_by,
			expected == State::Approved ? ", approved by " + set->reviewed_by : std::string(), rows.size(), version,
			direct_keys.empty() ? std::string()
			                    : fmt::format("; {} rows edited outside change sets went live too", direct_keys.size())
		);
		if (!hs::audit::Write(db, e, &error)) {
			rollback();
			return refuse(500, "audit_failed", "the audit row could not be written: " + error);
		}
		if (!direct_keys.empty()) {
			auto de            = EntryOf(a, "content.direct_edit", id);
			de.target_type     = "content";
			de.content_version = version;
			json keys          = json::array();
			for (size_t i = 0; i < direct_keys.size() && i < hc::kAuditKeysMax; ++i) {
				keys.push_back(json::array({direct_keys[i].first, direct_keys[i].second}));
			}
			de.after   = Dump(json{{"keys", keys}, {"keys_total", direct_keys.size()}});
			de.message = fmt::format("{} rows edited outside change sets, journaled by this publish", direct_keys.size());
			if (!hs::audit::Write(db, de, &error)) {
				rollback();
				return refuse(500, "audit_failed", "the audit row could not be written: " + error);
			}
		}
	}

	// Recheck immediately before commit. A locking read sees arrivals since
	// validation. With separate schemas keep the Player read transaction
	// open just for this window, without making any player-side writes.
	Database* lease_db = player ? player : &db;
	const bool separate = needs_drain && lease_db != &db;
	if (separate && !lease_db->TransactionBeginStrict().Success()) {
		rollback();
		return refuse(503, "db_error", "Cannot check character leases for this content edit.");
	}
	if (needs_drain) {
		if (!maintenance.Drained(true)) {
			if (separate) lease_db->TransactionRollbackStrict();
			rollback();
			return refuse(409, "busy", "World or zone ownership changed during maintenance. Check the drain and retry.");
		}
	}

	// 11. commit
	const bool committed = store.Commit(error);
	if (separate) lease_db->TransactionRollbackStrict();
	if (!committed) {
		open = false;
		MarkFailed(db, id, json{{"problems", json::array({json{{"message", error}}})}});
		return Answer::Error(500, "db_error", "the publish could not be committed: " + error);
	}
	open = false;
	LogInfo(
		"Change set [{}] [{}] published by [{}]: content version [{}], [{}] rows", id, set->title, a.name, version,
		rows.size()
	);
	Answer ans;
	ans.body = json{
		{"id", id},
		{"state", "published"},
		{"live_state", "pending"},
		{"version", version},
		{"rows", rows.size()},
		{"direct_edits", direct_keys.size()},
		{"scripts", scripts}, // the quests git export follows (slice M4c)
		{"warnings", validation["warnings"]},
		{"message", out.message},
		{"spawn_zones", validation.value("spawn_zones", json::array())},
		{"spawns", effects.repop_zones.empty() ? "next_boot" : "repop"},
	};
	return ans;
}

// ---- Client policy (slice M6b) ----

namespace {

json PolicyJson(const hs::policy::Judged& j)
{
	json entries = json::array();
	for (const auto& e : j.entries) {
		entries.push_back(json{
			{"section", e.section}, {"name", e.name}, {"value", e.value},
			{"kind", std::string(hs::policy::KeyKind(e.section, e.name))}, {"server", hs::policy::ServerKey(e.section, e.name)},
		});
	}
	return json{
		{"entries", entries},
		{"ok", j.ok},
		{"errors", j.report.errors},
		{"warnings", j.report.warnings},
		{"client", j.client},
		{"client_bytes", j.client.size()},
		{"server", j.server},
	};
}

} // namespace

Answer Policy(Database& db, std::optional<uint64_t> changeset)
{
	const auto* t = cc::FindTable(hs::policy::kPolicyTable);
	if (!t || !t->loaded) {
		return Answer::Error(409, "not_available", "hs_client_policy is not in the content database (custom migration 15)");
	}
	std::vector<hs::policy::Entry> table;
	std::string                    error;
	if (!hs::policy::ReadTable(db, table, error)) {
		return Answer::Error(500, "db_error", error);
	}
	json sections = json::array();
	for (const auto section : hs::policy::KnownSections()) {
		json keys = json::array();
		for (const auto& [name, kind] : hs::policy::KnownKeys(section)) {
			keys.push_back(json{{"name", std::string(name)}, {"kind", std::string(kind)}, {"server", hs::policy::ServerKey(section, name)}});
		}
		sections.push_back(json{{"name", std::string(section)}, {"keys", keys}});
	}
	Answer a;
	a.body = json{
		{"schema", json{{"sections", sections}, {"max_client_bytes", hs::policy::kMaxClientBytes}, {"max_value_bytes", hs::policy::kMaxValueLength}}},
		{"current", PolicyJson(hs::policy::Judge(table))},
	};
	if (!changeset) {
		return a;
	}
	bool ok  = false;
	auto set = LoadSet(db, *changeset, false, ok);
	if (!ok) {
		return Answer::Error(500, "db_error", "hs_change_sets could not be read");
	}
	if (!set) {
		return Answer::Error(404, "not_found", fmt::format("no change set {}", *changeset));
	}
	std::vector<RowChange> rows;
	if (!LoadRows(db, *changeset, rows)) {
		return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
	}
	std::vector<hs::policy::Entry> after;
	if (!hs::policy::EntriesAfter(table, rows, after, error)) {
		return Answer::Error(422, "invalid", error);
	}
	json changed = json::array();
	for (const auto& r : rows) {
		if (r.table == hs::policy::kPolicyTable) {
			changed.push_back(RowJson(r));
		}
	}
	a.body["changeset"] = json{{"id", *changeset}, {"state", cc::StateName(set->state)}, {"rows", changed}};
	a.body["after"]     = PolicyJson(hs::policy::Judge(std::move(after)));
	return a;
}

// ---- Quests ----

bool LoadStored(Database& db, std::vector<quests::Stored>& out, std::string& error)
{
	out.clear();
	auto r = db.QueryDatabase(
		std::string("SELECT path, checksum, attach, attach_sum FROM quest_scripts WHERE path NOT LIKE 'lua\\_modules/%' AND path NOT "
		"LIKE 'plugins/%' AND path NOT LIKE 'mods/%'"),
		false
	);
	if (!r.Success()) {
		error = "quest_scripts could not be read";
		return false;
	}
	std::vector<std::string> stale;
	for (auto row = r.begin(); row != r.end(); ++row) {
		quests::Stored s;
		s.path     = row[0] ? row[0] : "";
		s.checksum = row[1] ? row[1] : "";
		if (row[2]) s.attach = std::string(row[2]);
		if (row[3]) s.attach_sum = std::string(row[3]);
		if (quests::StaleAttach(s)) {
			stale.push_back(s.path);
		}
		out.push_back(std::move(s));
	}
	if (stale.empty()) {
		return true;
	}
	std::map<std::string, std::string> bodies;
	for (size_t i = 0; i < stale.size(); i += 500) {
		std::string in;
		for (size_t j = i; j < std::min(stale.size(), i + 500); ++j) {
			in += (in.empty() ? "" : ",") + Q(db, stale[j]);
		}
		auto b = db.QueryDatabase(
			fmt::format("SELECT path, LENGTH(body), body FROM quest_scripts WHERE path IN ({})", in), false
		);
		if (!b.Success()) {
			error = "quest_scripts bodies could not be read";
			return false;
		}
		for (auto row = b.begin(); row != b.end(); ++row) {
			bodies[row[0]] = Exact(row[1], row[2]).value_or("");
		}
	}
	for (auto& s : out) {
		const auto it = bodies.find(s.path);
		if (it != bodies.end()) {
			s.body = it->second;
		}
	}
	return true;
}

Answer QuestList(Database& db, const std::string& q, const std::string& prefix, uint32_t limit, const std::string& after)
{
	const auto like = [&](const std::string& s) {
		std::string out;
		for (const char c : s) {
			if (c == '%' || c == '_' || c == '\\') {
				out += '\\';
			}
			out += c;
		}
		return db.Escape(out);
	};
	std::string where = "1";
	if (!prefix.empty()) {
		where += fmt::format(" AND path LIKE '{}%'", like(prefix));
	}
	if (!q.empty()) {
		where += fmt::format(" AND (path LIKE '%{0}%' OR body LIKE '%{0}%')", like(q));
	}
	if (!after.empty()) {
		where += " AND path > " + Q(db, after);
	}
	limit  = std::clamp<uint32_t>(limit ? limit : 500, 1, 5000);
	auto r = db.QueryDatabase(
		fmt::format(
			"SELECT path, checksum, attach, attach_sum, LENGTH(body), UNIX_TIMESTAMP(updated_at), updated_by FROM "
			"quest_scripts WHERE {} ORDER BY path LIMIT {}",
			where, limit + 1
		),
		false
	);
	if (!r.Success()) {
		return Answer::Error(500, "db_error", "quest_scripts could not be read");
	}
	Answer a;
	json   items = json::array();
	std::string last;
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (items.size() == limit) {
			a.body["next"] = last;
			break;
		}
		const std::string path = row[0] ? row[0] : "";
		const bool        current = row[2] && row[3] && row[1] && std::string(row[3]) == row[1];
		last = path;
		items.push_back(json{
			{"path", path},
			{"checksum", TextOrNull(row[1])},
			{"attach", current ? json(quests::PlaceOf(path, row[2])) : json(nullptr)},
			{"bytes", row[4] ? std::strtoull(row[4], nullptr, 10) : 0},
			{"updated_at", TimeOrNull(row[5])},
			{"updated_by", TextOrNull(row[6])},
		});
	}
	a.body["items"] = std::move(items);
	if (!a.body.contains("next")) {
		a.body["next"] = nullptr;
	}
	return a;
}

Answer QuestFile(Database& db, const std::string& path)
{
	const auto*   t = cc::FindTable("quest_scripts");
	cc::RowValues key{{"path", path}};
	bool          ok  = false;
	const auto    cur = ReadCurrent(db, *t, key, false, ok);
	if (!ok) {
		return Answer::Error(500, "db_error", "quest_scripts could not be read");
	}
	if (!cur.row) {
		return Answer::Error(404, "not_found", "no script " + path);
	}
	auto r = db.QueryDatabase(
		fmt::format(
			"SELECT checksum, attach, attach_sum, UNIX_TIMESTAMP(updated_at), updated_by FROM quest_scripts WHERE path = {}",
			Q(db, path)
		),
		false
	);
	Answer      a;
	const auto& body = *cur.row->at("body");
	a.body           = json{
		{"path", path},
		{"body", body},
		{"bytes", body.size()},
		{"base_hash", cc::HexOf(*cur.hash)},
		{"attach", quests::PlaceOf(path, hs::quests::ScriptStore::AttachStem(body))},
	};
	if (r.Success() && r.RowCount()) {
		auto row             = r.begin();
		a.body["checksum"]   = TextOrNull(row[0]);
		a.body["updated_at"] = TimeOrNull(row[3]);
		a.body["updated_by"] = TextOrNull(row[4]);
	}
	return a;
}

Answer QuestCheck(Database& db, const std::string& path, const std::string& body)
{
	auto problems = quests::CheckScript(path, body);
	if (!std::any_of(problems.begin(), problems.end(), [](const quests::Problem& p) { return p.kind == "limit"; })) {
		std::vector<quests::Stored> stored;
		std::string                 error;
		if (!LoadStored(db, stored, error)) {
			return Answer::Error(500, "db_error", error);
		}
		auto h = quests::CheckHeaders({{path, body}}, stored);
		problems.insert(problems.end(), h.begin(), h.end());
	}
	Answer a;
	a.body = json{
		{"path", path},
		{"ok", !HasErrors(problems)},
		{"attach", quests::PlaceOf(path, hs::quests::ScriptStore::AttachStem(body))},
		{"problems", ProblemsJson(problems)},
	};
	return a;
}

Answer QuestRestore(Database& db, quests::git::Repo& repo, const Actor& a, const std::string& path,
	const std::string& sha, std::optional<uint64_t> changeset)
{
	if (!a.who.edit || !a.who.quests_edit) {
		return Answer::Error(403, "forbidden", "restoring a script needs changes.edit and quests.edit");
	}
	if (!quests::git::ValidSha(sha) || !quests::git::ValidPath(path)) {
		return Answer::Error(400, "invalid", "sha is a commit id (hex) and path a script path");
	}
	const auto v = repo.At(sha, path);
	if (!v.found) {
		return Answer::Error(404, "not_found", v.error.empty() ? fmt::format("no commit {}", sha) : v.error);
	}
	if (!v.body) {
		return Answer::Error(404, "not_found", fmt::format("{} is not in commit {}", path, v.entry.sha.substr(0, 12)));
	}
	PutRequest put;
	put.table       = "quest_scripts";
	put.key["path"] = path;
	put.row["path"] = path;
	put.row["body"] = *v.body;
	uint64_t id     = changeset.value_or(0);
	bool     made   = false;
	if (!id) {
		auto c = Create(
			db, a, fmt::format("restore {} to {}", path, v.entry.sha.substr(0, 12)).substr(0, 200),
			fmt::format("{} as it was in commit {} ({}, {})", path, v.entry.sha, v.entry.subject, v.entry.date)
		);
		if (!c.ok()) {
			return c;
		}
		id   = c.body.value("id", uint64_t{0});
		made = true;
	}
	auto p = PutRow(db, id, a, put);
	if (!p.ok()) {
		if (made) {
			Transition(db, id, a, Action::Abandon, "the restore's row was refused");
		}
		return p;
	}
	auto ans = Show(db, id);
	if (ans.ok()) {
		ans.status            = made ? 201 : 200;
		ans.body["restored"]  = json{{"path", path}, {"sha", v.entry.sha}, {"subject", v.entry.subject}};
		ans.body["problems"]  = p.body.value("problems", json::array());
	}
	return ans;
}

// ---- Quest tests (slice M5) ----

Answer PrepareTest(Database& db, const Actor& a, std::optional<uint64_t> changeset, const std::vector<std::string>& paths,
	TestScripts& out)
{
	namespace qt = quests::tests;
	out = TestScripts{};
	if (changeset) {
		bool ok  = false;
		auto set = LoadSet(db, *changeset, false, ok);
		if (!ok) {
			return Answer::Error(500, "db_error", "hs_change_sets could not be read");
		}
		if (!set) {
			return Answer::Error(404, "not_found", fmt::format("no change set {}", *changeset));
		}
		std::vector<RowChange> rows;
		if (!LoadRows(db, *changeset, rows)) {
			return Answer::Error(500, "db_error", "hs_change_set_rows could not be read");
		}
		if (const auto r = qt::DraftScripts(rows, *changeset, a.who.quests_edit, out.draft); !r.ok()) {
			return Answer::Error(r.status, r.code, r.message);
		}
		qt::DraftData(rows, out.data);
	}
	const auto* t = cc::FindTable("quest_scripts");
	const auto  r = qt::PublishedScripts(paths, out.draft, changeset,
		[&](const std::string& path, std::optional<std::string>& body) {
			cc::RowValues key{{"path", path}};
			bool          ok  = false;
			const auto    cur = ReadCurrent(db, *t, key, false, ok);
			if (!ok) {
				return false;
			}
			if (cur.row && cur.row->count("body") && cur.row->at("body")) {
				body = *cur.row->at("body");
			}
			return true;
		}, out.published);
	if (!r.ok()) {
		return Answer::Error(r.status, r.code, r.message);
	}
	return Answer{};
}

Answer AuditTest(Database& db, const Actor& a, std::optional<uint64_t> changeset, const std::vector<std::string>& paths,
	size_t draft_scripts, uint64_t job)
{
	auto e         = EntryOf(a, "quests.test", changeset.value_or(0));
	e.changeset_id = changeset;
	e.target_type  = "quests";
	json listed    = json::array();
	for (const auto& p : paths) {
		listed.push_back(p);
	}
	e.target_key = json{{"job", job}, {"paths", listed}}.dump(-1, ' ', false, json::error_handler_t::replace);
	e.message    = changeset ? fmt::format("test job {}: {} script(s) with change set {} ({} draft script(s))", job,
		paths.size(), *changeset, draft_scripts) : fmt::format("test job {}: {} published script(s)", job, paths.size());
	if (!Audit(db, e)) {
		return Answer::Error(500, "db_error", "the audit row could not be written: the test is not started");
	}
	return Answer{};
}

// ---- Delivery ----

bool PendingSets(Database& db, std::vector<cc::Pending>& out, std::string& error)
{
	out.clear();
	auto r = db.QueryDatabase(
		std::string("SELECT id, content_version, effects FROM hs_change_sets WHERE live_state = 'pending' ORDER BY id"), false
	);
	if (!r.Success()) {
		error = "hs_change_sets could not be read";
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		cc::Pending p;
		p.id      = std::strtoull(row[0], nullptr, 10);
		p.version = row[1] ? static_cast<uint32_t>(std::strtoul(row[1], nullptr, 10)) : 0;
		if (row[2]) {
			auto j = json::parse(row[2], nullptr, false);
			std::string why;
			if (j.is_object()) {
				j.erase("changesets");
				j.erase("version");
				if (!protocol::ParsePublished(j, p.effects, why)) {
					LogWarning("Change set [{}]: its effects do not parse ({}): delivered with quests reloaded", p.id, why);
					p.effects        = protocol::Published{};
					p.effects.quests = true;
				}
			}
		}
		out.push_back(std::move(p));
	}
	return true;
}

bool MarkLive(Database& db, const std::vector<uint64_t>& ids, std::string& error)
{
	if (ids.empty()) {
		return true;
	}
	std::string in;
	for (const auto id : ids) {
		in += (in.empty() ? "" : ",") + std::to_string(id);
	}
	auto r = db.QueryDatabase(
		fmt::format(
			"UPDATE hs_change_sets SET live_state = 'live', live_at = NOW() WHERE live_state = 'pending' AND id IN ({})", in
		),
		false
	);
	if (!r.Success()) {
		error = "hs_change_sets could not be updated";
		return false;
	}
	return true;
}

} // namespace hs::control::changesets
