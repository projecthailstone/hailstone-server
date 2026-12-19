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
#include "world/world_server_cli.h"

#include "common/hs_audit.h"
#include "common/quest_data_compile.h"
#include "common/quest_data_edit.h"
#include "common/quest_data_kinds.h"
#include "common/quest_data_refs.h"
#include "common/quest_data_store.h"
#include "world/worlddb.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

// world quest-data:check/show/get/schema/put/delete (docs/server/quest-data.md sections 6 and 9).
//
// A quest is named by NAME (its draft), by a .json file, or, with --dir=QUESTS, by NAME in QUESTS/quest_data/
// (a quests export folder). Without --dir, NAME is the content database's draft (common/quest_data_store).

namespace {

namespace fs = std::filesystem;
namespace qd = hs::quests::data;

struct Draft {
	std::string name;   // as asked for ("" for a file)
	std::string origin; // file path or "database"
	std::string json;
	std::string problem; // why it cannot be compiled (a bad file name, an unreadable file): an error for this quest
};

bool ReadFile(const fs::path& path, std::string& out)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	std::ostringstream s;
	s << in.rdbuf();
	out = s.str();
	return true;
}

// Drafts from the content database as canonical JSON (quest_data_store). Every name when `names` is empty.
bool DraftsFromDatabase(const std::vector<std::string>& names, std::vector<Draft>& out, std::string& error)
{
	auto& db = content_db;
	// one read-only snapshot of the six draft tables (quest_data_store.h: ReadDrafts and GetDraft read in a
	// transaction)
	db.QueryDatabase(std::string("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY"));
	if (!db.TransactionBeginStrict().Success()) {
		error = "reading drafts from the content database: the transaction could not start";
		return false;
	}
	struct EndSnapshot {
		Database& db;
		~EndSnapshot() { db.TransactionRollbackStrict(); }
	} end_snapshot{db};

	std::string why;
	if (names.empty()) {
		std::map<std::string, std::string> drafts;
		if (!qd::ReadDrafts(db, drafts, why)) {
			error = "reading drafts from the content database: " + why;
			return false;
		}
		for (auto& [name, json] : drafts) {
			out.push_back(Draft{name, "database", std::move(json), ""});
		}
		return true;
	}
	for (const auto& name : names) {
		Draft d{name, "database", "", ""};
		bool found = false;
		std::string broken;
		if (!qd::GetDraft(db, name, d.json, found, why, false, &broken)) {
			error = "reading draft " + name + " from the content database: " + why;
			return false;
		}
		if (!broken.empty()) {
			// the editor contract can still replace or remove it, based on this hash (quest_data_edit.h)
			const auto hash = qd::BaseHash(qd::BrokenDocument(name, broken));
			d.problem = fmt::format(
				"the draft rows make no document ({}); base_hash {}: replace it with quest-data:put FILE --base={} "
				"or remove it with quest-data:delete {} --base={}",
				broken, hash, hash, name, hash
			);
			d.json.clear();
		}
		else if (!found) {
			d.problem = "no draft named " + name + " in the content database";
		}
		out.push_back(std::move(d));
	}
	return true;
}

// positional arguments after the command; an unregistered option given a value by argh ("--no-refs NAME") gives
// its value back as a positional
std::vector<std::string> Positionals(argh::parser& cmd, std::initializer_list<const char*> flags)
{
	std::vector<std::string> out;
	const auto& pos = cmd.pos_args();
	for (size_t i = 2; i < pos.size(); ++i) {
		out.push_back(pos[i]);
	}
	for (const char* f : flags) {
		const auto v = cmd(f).str();
		if (!v.empty()) {
			out.push_back(v);
		}
	}
	return out;
}

bool Flag(argh::parser& cmd, const char* name) { return cmd[{name}] || !cmd(name).str().empty(); }

bool IsFile(const std::string& arg)
{
	std::error_code ec;
	return arg.size() > 5 && arg.compare(arg.size() - 5, 5, ".json") == 0 && fs::is_regular_file(arg, ec);
}

bool Collect(argh::parser& cmd, const std::vector<std::string>& args, bool all_when_empty, std::vector<Draft>& out,
	std::string& error)
{
	const auto dir = cmd("--dir").str();
	std::vector<std::string> names;
	for (const auto& a : args) {
		if (IsFile(a)) {
			Draft d{"", a, "", ""};
			if (!ReadFile(a, d.json)) {
				d.problem = "cannot read " + a;
			}
			out.push_back(std::move(d));
		}
		else {
			names.push_back(a);
		}
	}
	if (!args.empty() && names.empty()) {
		return true;
	}
	if (names.empty() && !all_when_empty) {
		error = "name a quest";
		return false;
	}
	if (dir.empty()) {
		return DraftsFromDatabase(names, out, error);
	}
	const fs::path root = fs::path(dir) / "quest_data";
	if (names.empty()) {
		std::error_code ec;
		if (!fs::is_directory(root, ec)) {
			error = root.string() + " is not a folder";
			return false;
		}
		for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
			it.increment(ec)) {
			if (it->is_regular_file() && it->path().extension() == ".json") {
				auto rel = fs::relative(it->path(), root).generic_string();
				names.push_back(rel.substr(0, rel.size() - 5));
			}
		}
		std::sort(names.begin(), names.end());
	}
	// a bad name or an unreadable file is that quest's error; the others are still checked
	for (const auto& n : names) {
		Draft d{n, (root / (n + ".json")).string(), "", qd::NameProblem(n)};
		if (d.problem.empty() && !ReadFile(d.origin, d.json)) {
			d.problem = "cannot read " + d.origin;
		}
		out.push_back(std::move(d));
	}
	return true;
}

qd::CompileResult CompileDraft(const Draft& d)
{
	if (!d.problem.empty()) {
		qd::CompileResult r;
		r.name = d.name;
		r.errors.push_back("quest " + (d.name.empty() ? d.origin : d.name) + ": " + d.problem);
		return r;
	}
	auto r = qd::Compile(d.json);
	if (!d.name.empty() && r.name != d.name && !r.name.empty()) {
		r.errors.push_back("quest " + d.name + ": " + d.origin + " says its name is " + r.name);
		r.body.clear(); // an error refuses the quest: no compiled form
		r.hash = 0;
	}
	if (r.name.empty()) {
		r.name = d.name;
	}
	return r;
}

void Usage(std::string& description, const char* text) { description = text; }

} // namespace

// quest-data:check [NAME|FILE ...] [--dir=QUESTS] [--no-refs]: compile and validate quests, print errors and
// warnings; exit status 1 when any quest has an error. No NAME: every quest.
void WorldserverCLI::QuestDataCheck(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	Usage(description, "Checks quest data: [NAME|FILE.json ...] [--dir=QUESTS] [--no-refs]");
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	std::vector<Draft> drafts;
	std::string error;
	if (!Collect(cmd, Positionals(cmd, {"--no-refs"}), true, drafts, error)) {
		std::cerr << error << "\n";
		std::exit(1);
	}
	std::vector<qd::CompileResult> results;
	results.reserve(drafts.size());
	for (const auto& d : drafts) {
		results.push_back(CompileDraft(d));
	}
	if (!Flag(cmd, "--no-refs")) {
		qd::DbRefLookup lookup(content_db);
		if (!qd::CheckReferences(results, lookup, error)) {
			std::cerr << "reference check failed: " << error << "\n";
			std::exit(1);
		}
	}
	size_t errors = 0;
	size_t warnings = 0;
	size_t bad = 0;
	for (const auto& r : results) {
		for (const auto& e : r.errors) {
			std::cout << "error: " << e << "\n";
		}
		for (const auto& w : r.warnings) {
			std::cout << "warning: " << w << "\n";
		}
		errors += r.errors.size();
		warnings += r.warnings.size();
		bad += r.ok() ? 0 : 1;
	}
	std::cout << results.size() << " quests checked, " << bad << " with errors, " << errors << " errors, " << warnings
		<< " warnings\n";
	std::cout.flush();
	std::exit(errors ? 1 : 0);
}

// quest-data:show NAME|FILE [--dir=QUESTS]: the compiled form zones run.
void WorldserverCLI::QuestDataShow(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	Usage(description, "Prints a quest's compiled form: NAME|FILE.json [--dir=QUESTS]");
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	std::vector<Draft> drafts;
	std::string error;
	const auto args = Positionals(cmd, {});
	if (args.size() != 1 || !Collect(cmd, args, false, drafts, error) || drafts.size() != 1) {
		std::cerr << (error.empty() ? "name one quest" : error) << "\n";
		std::exit(1);
	}
	const auto r = CompileDraft(drafts.front());
	if (!r.ok()) {
		for (const auto& e : r.errors) {
			std::cerr << "error: " << e << "\n";
		}
		std::exit(1);
	}
	std::cout << r.body << "\n";
	std::cout.flush();
	std::exit(0);
}

// quest-data:get NAME|FILE [--dir=QUESTS]: first line "base_hash <SHA-256 of the JSON>", then the JSON as stored.
void WorldserverCLI::QuestDataGet(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	Usage(description, "Prints a quest's JSON with its base_hash: NAME|FILE.json [--dir=QUESTS]");
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	std::vector<Draft> drafts;
	std::string error;
	const auto args = Positionals(cmd, {});
	if (args.size() != 1 || !Collect(cmd, args, false, drafts, error) || drafts.size() != 1) {
		std::cerr << (error.empty() ? "name one quest" : error) << "\n";
		std::exit(1);
	}
	const auto& d = drafts.front();
	if (!d.problem.empty()) {
		std::cerr << "quest " << (d.name.empty() ? d.origin : d.name) << ": " << d.problem << "\n";
		std::exit(1);
	}
	std::cout << "base_hash " << qd::BaseHash(d.json) << "\n" << d.json;
	if (!d.json.empty() && d.json.back() != '\n') {
		std::cout << "\n";
	}
	std::cout.flush();
	std::exit(0);
}

// quest-data:schema: the kind registry as JSON Schema.
void WorldserverCLI::QuestDataSchema(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	Usage(description, "Prints the quest data JSON Schema (the kind registry)");
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	std::cout << qd::kinds::SchemaJson();
	std::cout.flush();
	std::exit(0);
}

namespace {

// The FILE of quest-data:put: the first positional, or "-" (the standard input) anywhere in argv (argh takes a bare
// "-" for an option, never a positional).
std::string PutFile(int argc, char** argv, argh::parser& cmd)
{
	for (int i = 2; i < argc; ++i) {
		if (std::string(argv[i]) == "-") {
			return "-";
		}
	}
	const auto args = Positionals(cmd, {});
	return args.size() == 1 ? args.front() : std::string();
}

std::string EditBy(argh::parser& cmd, const char* what)
{
	const auto by = cmd("--by").str();
	if (!by.empty()) {
		return by;
	}
	const char* user = std::getenv("USER");
	return fmt::format("{} ({})", what, user && *user ? user : "cli");
}

// Runs one edit with the tables made first (their CREATE TABLE would commit the edit's transaction), prints the
// outcome and exits: 0 written or unchanged, 1 refused or failed, 3 a stale base (conflict).
[[noreturn]] void RunEdit(const qd::EditRequest& req)
{
	std::string error;
	if (!hs::audit::EnsureTable(content_db, &error) || !qd::EnsureTables(content_db, error)) {
		std::cerr << "the draft or audit tables could not be made, nothing written: " << error << "\n";
		std::exit(1);
	}
	const auto r = qd::Edit(content_db, req);
	switch (r.status) {
	case qd::EditStatus::Written:
	case qd::EditStatus::Unchanged:
		std::cout << qd::EditStatusName(r.status) << " " << r.message << "\n";
		if (r.after) {
			std::cout << "base_hash " << r.after_hash << "\n";
		}
		if (r.status == qd::EditStatus::Written) {
			std::cout << "a draft: players get it after #content apply (or an hs-control publish)\n";
		}
		std::cout.flush();
		std::exit(0);
	case qd::EditStatus::Conflict:
		std::cerr << "conflict: " << r.message << "\n";
		std::exit(3);
	default:
		std::cerr << qd::EditStatusName(r.status) << ": " << r.message << "\n";
		std::exit(1);
	}
}

} // namespace

// quest-data:put FILE|- --base=HASH|new [--by=NAME]: writes a draft from a quest document (its structure checked,
// canonicalized), refused when the draft's base_hash is not HASH ("new": no quest of that name may exist), with its
// audit row in the same transaction, under the publish lock. Not live until #content apply.
void WorldserverCLI::QuestDataPut(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	Usage(description, "Writes a quest data draft: FILE.json|- --base=HASH|new [--by=NAME] (exit 3: changed since read)");
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	const auto file = PutFile(argc, argv, cmd);
	const auto base = cmd("--base").str();
	if (file.empty() || base.empty()) {
		std::cerr << "Usage: world quest-data:put FILE.json|- --base=HASH|new [--by=NAME]\n";
		std::exit(2);
	}
	qd::EditRequest req;
	req.kind = qd::EditKind::Put;
	std::string error;
	if (!qd::ParseBase(base, req.base, error)) {
		std::cerr << error << "\n";
		std::exit(2);
	}
	if (file == "-") {
		std::ostringstream s;
		s << std::cin.rdbuf();
		req.document = s.str();
	}
	else if (!ReadFile(file, req.document)) {
		std::cerr << "cannot read " << file << "\n";
		std::exit(1);
	}
	req.by = EditBy(cmd, "quest-data:put");
	RunEdit(req);
}

// quest-data:delete NAME --base=HASH [--by=NAME]: removes a draft, refused when its base_hash is not HASH; audited
// in the same transaction, under the publish lock. Not live until #content apply.
void WorldserverCLI::QuestDataDelete(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	Usage(description, "Removes a quest data draft: NAME --base=HASH [--by=NAME] (exit 3: changed since read)");
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	const auto args = Positionals(cmd, {});
	const auto base = cmd("--base").str();
	if (args.size() != 1 || base.empty()) {
		std::cerr << "Usage: world quest-data:delete NAME --base=HASH [--by=NAME]\n";
		std::exit(2);
	}
	qd::EditRequest req;
	req.kind = qd::EditKind::Delete;
	req.name = args.front();
	std::string error;
	if (!qd::ParseBase(base, req.base, error)) {
		std::cerr << error << "\n";
		std::exit(2);
	}
	req.by = EditBy(cmd, "quest-data:delete");
	RunEdit(req);
}
