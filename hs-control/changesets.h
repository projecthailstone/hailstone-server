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

// Change sets in the content database (docs/server/management.md "Change sets" and "Publishing", slice M4b).
// Everything here runs on a worker, on the worker's content connection, and answers with an HTTP status and a JSON
// body for the API (hs-control/api/changesets.cpp, api/quests.cpp). The review rule and the pure parts are
// common/content_changes; the Lua and header checks hs-control/quests/lua_check.

#include "common/content_changes.h"
#include "common/json/json.hpp"
#include "hs-control/quests/git.h"
#include "hs-control/quests/lua_check.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

class Database;

namespace hs::control::changesets {

using json = nlohmann::json;
namespace cc = hs::content::changes;

// Who acts, for the review rule and the audit.
struct Actor {
	uint32_t    id = 0;
	std::string name;
	std::string role;
	std::string source = "web"; // web or cli
	std::string request_id;
	cc::Who     who;
};

// An API answer: status 2xx with `body`, or an error code and message (and details).
struct Answer {
	int         status = 200;
	std::string code;
	std::string message;
	json        body    = json::object();
	json        details = json::array();

	bool ok() const { return status >= 200 && status < 300; }
	static Answer Error(int status, std::string code, std::string message, json details = json::array());
};

// The tables this needs, made when missing (DDL: never inside a transaction). At start and before a publish.
bool EnsureAll(Database& db, std::string& error);

Answer List(Database& db, const std::string& state, uint32_t limit, uint64_t after);
Answer Create(Database& db, const Actor& a, const std::string& title, const std::string& description);
Answer Show(Database& db, uint64_t id);

struct PutRequest {
	std::string                table;
	cc::RowValues              key;
	std::optional<cc::Op>      op;        // none: insert when the row does not exist, else update
	std::optional<std::string> base_hash; // hex; none: the row as it is now
	cc::RowValues              row;       // whole row (insert, update); a document descriptor's: {"document": "..."}
	bool                       partial = false; // row holds some columns: the rest from the row now (update) or the defaults (insert)
	bool                       rebase  = false; // move a drafted update or delete onto base_hash, the row now (slice M8)
};
bool LootRestorable(Database& db, const cc::TableInfo& table, const cc::RowValues& row, bool lock);
bool MerchantRestorable(Database& db, const cc::TableInfo& table, const cc::RowValues& row, bool lock);
// Supply the worker-owned Player connection for split schemas. The default is single-schema.
Answer PutRow(Database& db, uint64_t id, const Actor& a, const PutRequest& req, Database* player = nullptr);
Answer DeleteRow(Database& db, uint64_t id, const Actor& a, const std::string& table, const cc::RowValues& key);

// submit, approve, reject, abandon (`note`: the reviewer's reason, kept in review_note and the audit).
Answer Transition(Database& db, uint64_t id, const Actor& a, cc::Action action, const std::string& note, Database* player = nullptr);
// A new draft holding the published change set's before values.
Answer Revert(Database& db, uint64_t id, const Actor& a);

struct PublishOptions {
	bool validate_only      = false; // POST validate: steps 1 to 7, then a rollback
	bool repop              = false; // spawns: "repop": the zones of the change set's spawn rows repop (slice M6)
	bool reset_quest_timers = false;
	bool offline_maintenance = false; // standalone process option only, never from the request
};
// The publish (management.md "Publishing"): the publish lock (10 s), the checks, one transaction with the rows,
// RunApply kind publish (force_bump), the server-maintained script columns, the change set's state and effects and
// the audit rows; any failure rolls back and marks the change set failed. A caller who may only submit gets it
// submitted instead (202).
Answer Publish(Database& db, uint64_t id, const Actor& a, const PublishOptions& o, Database* player = nullptr);

// ---- Quests ----

Answer QuestList(Database& db, const std::string& q, const std::string& prefix, uint32_t limit, const std::string& after);
Answer QuestFile(Database& db, const std::string& path);
// The checks of one script as if it alone changed (POST quests/check).
Answer QuestCheck(Database& db, const std::string& path, const std::string& body);

// Every stored script but modules, for the header check (bodies read for rows whose attach is stale).
bool LoadStored(Database& db, std::vector<quests::Stored>& out, std::string& error);

// "Restore this version" (slice M4c): the script at commit `sha` as a draft row, in `changeset` or in a new change
// set ("restore <path> to <sha>"), based on the script as it is now. Needs changes.edit and quests.edit; publishing
// it goes through review like any change set.
Answer QuestRestore(Database& db, quests::git::Repo& repo, const Actor& a, const std::string& path,
	const std::string& sha, std::optional<uint64_t> changeset);

// ---- Quest tests (slice M5) ----

struct TestScripts {
	std::map<std::string, std::optional<std::string>> draft;     // the change set's scripts; nullopt: deleted
	std::map<std::string, std::string>                published; // asked-for paths the draft does not hold
	std::map<std::string, std::optional<std::string>> data;      // the change set's quest data drafts (slice M9)
};
// What a quest test runs (POST quests/tests): the change set's script rows (404 when there is no such set; 403 when
// it holds scripts and the caller lacks quests.edit: testing them runs unpublished code) and the published body of
// every asked-for path the set does not hold (404 when one is not stored). The rules are quests::tests::DraftScripts
// and PublishedScripts (unit tested).
Answer PrepareTest(Database& db, const Actor& a, std::optional<uint64_t> changeset, const std::vector<std::string>& paths,
	TestScripts& out);
// The quests.test audit row of job `job`, written once the job has its place in the runner's queue and before it is
// submitted: an error (500) means the test is not started.
Answer AuditTest(Database& db, const Actor& a, std::optional<uint64_t> changeset, const std::vector<std::string>& paths,
	size_t draft_scripts, uint64_t job);

// ---- Delivery ----

// GET policy?changeset= (management.md "Client policy", slice M6b): the schema (known sections and keys with their
// checks), the policy as hs_client_policy holds it, and with a change set the policy after its rows; each judged by
// hs::policy::Validate (errors and warnings) and rendered (the client form, content domain 6, with its size; the
// server form, domain 24).
Answer Policy(Database& db, std::optional<uint64_t> changeset);

// Change sets with live_state pending, oldest first.
bool PendingSets(Database& db, std::vector<cc::Pending>& out, std::string& error);
// Marks them live (only those still pending).
bool MarkLive(Database& db, const std::vector<uint64_t>& ids, std::string& error);

// JSON helpers (tests and the API).
json ProblemsJson(const std::vector<quests::Problem>& problems);
json RowValuesJson(const cc::RowValues& row);
// A JSON object of strings and nulls (numbers and booleans are taken as their text) into row values.
bool RowValuesFrom(const json& j, cc::RowValues& out, std::string& error);

} // namespace hs::control::changesets
