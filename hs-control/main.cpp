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
// hs-control: Hailstorm's control service (docs/server/management.md). Slice M1: the process, its config, the
// loopback listener, the single-instance lock, the router with the Host and Origin checks, the GUI's files and
// GET /api/v1/health. Slice M2: admin accounts, Argon2id on its own pool, TOTP, sessions, roles, API tokens, the
// audit log and its sealer. Slice M3: the world link (servertalk identity HsControl), GET status, POST content/apply
// and POST quests/reload. Slice M4b: change sets (drafts, review, publish, revert), merged delivery to world, and the
// Quests endpoints (list, file, check). The Content section arrives in slice M6.
//
//   hs-control [--listen ADDRESS] [--port PORT]     run (the arguments override hailstorm.json's control block)
//   hs-control --version                            print the build id
//   hs-control admin:create-owner NAME [--password-stdin]
//                                                   the first owner (only while none exists); prints the TOTP
//                                                   secret, its otpauth:// URI and the recovery codes
//   hs-control admin:token NAME [--role R] [--expires 1d] [--name TOKEN_NAME]
//                                                   an API token for NAME (scripts, live tests); printed once
//   hs-control admin:link NAME GAME_ACCOUNT|--none
//                                                   links admin NAME to a game account (its login name, or #ID), for
//                                                   the in-game Server Management window (slice N8c), or unlinks it
//   hs-control content:publish [--note TEXT]        publishes direct edits of the content tables as one hs-control
//                                                   publish (RunApply kind publish, its own transaction, the
//                                                   publish lock); world serves it at its next apply or boot, or
//                                                   when `hsctl content published` tells it (slice M4a)
//   hs-control quests:git-init [--adopt]            makes the quests folder a git repository (when it is not one)
//                                                   and commits the export of quest_scripts (slice M4c); an
//                                                   existing repository hs-control did not make needs --adopt
//                                                   (hs-control then commits into it after every publish)
//   hs-control routes:dump                          prints the API's route table as JSON (no config, no database;
//                                                   the GUI's route list is checked against it, slice M7)
// The subcommands run on the server (SSH access is the trust) and are audited with source cli-local.

#include <chrono>
#include <thread>
#include "hs-control/api/api.h"
#include "hs-control/api/restarts.h"
#include "hs-control/audit_sealer.h"
#include "hs-control/auth/crypto.h"
#include "hs-control/auth/password.h"
#include "hs-control/auth/service.h"
#include "hs-control/auth/store.h"
#include "hs-control/workers.h"
#include "hs-control/changesets.h"
#include "hs-control/control_config.h"
#include "common/hs_build_id.h"
#include "common/hs_release.h"
#include "hs-control/delivery.h"
#include "hs-control/http/router.h"
#include "hs-control/http/server.h"
#include "hs-control/http/static_files.h"
#include "hs-control/ingame.h"
#include "hs-control/jobs.h"
#include "hs-control/backup_export.h"
#include "hs-control/crash_alert_watcher.h"
#include "hs-control/source_builder.h"
#include "hs-control/host_links.h"
#include "hs-control/cluster.h"
#include "hs-control/takeover.h"
#include "common/hs_zone_owner.h"
#include "hs-control/deploy_run.h"
#include "hs-control/deploys.h"
#include "hs-control/host_roll.h"
#include "hs-control/node_links.h"
#include "hs-control/process_events.h"
#include "common/hs_node_protocol.h"
#include "hs-control/quests/git.h"
#include "hs-control/quests/test_runner.h"
#include "hs-control/world_link.h"
#include "hs-control/ws_hub.h"

#include "common/content_apply.h"
#include "common/content_audit.h"
#include "common/crash.h"
#include "common/fellowship_kit_domains.h"
#include "common/quest_data_domain.h"
#include "common/quest_data_edit.h"
#include "common/hailstone/client_policy_store.h"
#include "common/database.h"
#include "common/database/database_update.h"
#include "common/database/db_grants.h"
#include "common/database/db_roles.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_content_hold.h"
#include "common/hs_named_lock.h"
#include "common/hs_zone_move.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/path_manager.h"
#include "common/platform.h"
#include "common/rulesys.h"
#include "common/strings.h"

#include "fmt/format.h"

#include <csignal>
#include <ctime>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

#ifndef _WIN32
#include <termios.h>
#include <unistd.h>
#endif

namespace {

// A steady clock in ms (crash takeover's decision, S5-20)
uint64_t SteadyMs()
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

volatile std::sig_atomic_t g_stop = 0;

void CatchSignal(int)
{
	g_stop = 1;
}

void Usage()
{
	std::fprintf(
		stderr,
		"usage: hs-control [--listen ADDRESS] [--port PORT] [--offline-maintenance]\n"
		"  --offline-maintenance confirms all worlds and zones are stopped and restarts inhibited.\n"
		"       hs-control --version\n"
		"       hs-control admin:create-owner NAME [--password-stdin]\n"
		"       hs-control admin:token NAME [--role ROLE] [--expires 1d] [--name TOKEN_NAME]\n"
		"       hs-control admin:link NAME GAME_ACCOUNT|#ID|--none\n"
		"       hs-control content:publish [--note TEXT]\n"
		"       hs-control quests:git-init [--adopt]\n"
		"       hs-control routes:dump\n"
		"Settings come from the \"control\" block of hailstorm.json in the server folder.\n"
	);
}

// One line from the terminal without echo (or from stdin when it is not a terminal).
std::string ReadSecretLine(const char* prompt)
{
	std::fprintf(stderr, "%s", prompt);
	std::fflush(stderr);
	std::string line;
#ifndef _WIN32
	termios old{};
	const bool tty = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &old) == 0;
	if (tty) {
		termios quiet = old;
		quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
		tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
	}
	std::getline(std::cin, line);
	if (tty) {
		tcsetattr(STDIN_FILENO, TCSANOW, &old);
		std::fprintf(stderr, "\n");
	}
#else
	std::getline(std::cin, line);
#endif
	if (!line.empty() && line.back() == '\r') {
		line.pop_back();
	}
	return line;
}

struct Command {
	std::string              name; // "" = run the service
	std::string              account;
	bool                     password_stdin = false;
	std::string              role;
	std::string              expires = "1d";
	std::string              token_name;
	std::string              note;
	std::string              game_account; // admin:link: a login name, #ID, or "" with unlink
	bool                     unlink = false;
};

int CreateOwner(hs::control::auth::AuthService& service, hs::control::auth::AuthStore& store, const Command& cmd)
{
	std::string password;
	if (cmd.password_stdin) {
		std::getline(std::cin, password);
		if (!password.empty() && password.back() == '\r') {
			password.pop_back();
		}
	}
	else {
		password = ReadSecretLine("Password: ");
		if (ReadSecretLine("Again: ") != password) {
			std::fprintf(stderr, "The passwords differ\n");
			return 1;
		}
	}
	if (auto why = hs::control::auth::PasswordProblem(password); !why.empty()) {
		std::fprintf(stderr, "%s\n", why.c_str());
		return 1;
	}
	auto result = service.CreateOwner(store, cmd.account, hs::control::auth::HashPassword(password));
	if (!result.outcome.ok()) {
		std::fprintf(stderr, "Refused: %s\n", result.outcome.message.c_str());
		return 1;
	}
	std::printf("Owner %s created (id %u).\n", cmd.account.c_str(), result.id);
	std::printf("TOTP secret: %s\n", result.secret.c_str());
	std::printf("otpauth URI: %s\n", result.otpauth.c_str());
	std::printf("Recovery codes (each works once; keep them offline):\n");
	for (const auto& c : result.recovery_codes) {
		std::printf("  %s\n", c.c_str());
	}
	return 0;
}

int MakeToken(hs::control::auth::AuthService& service, hs::control::auth::AuthStore& store, const Command& cmd)
{
	using namespace hs::control::auth;
	auto account = store.AccountByName(cmd.account);
	if (!account) {
		std::fprintf(stderr, "No account named %s\n", cmd.account.c_str());
		return 1;
	}
	std::optional<Role> role;
	if (!cmd.role.empty()) {
		role = ParseRole(cmd.role);
		if (!role) {
			std::fprintf(stderr, "--role is owner, admin, gm, content_developer or read_only\n");
			return 2;
		}
	}
	auto seconds = ParseDuration(cmd.expires);
	if (!seconds) {
		std::fprintf(stderr, "--expires is like 1d, 12h or 30m\n");
		return 2;
	}
	RequestInfo info;
	info.source = "cli-local";
	auto caller = AuthService::CallerFor(*account, "cli");
	auto name   = cmd.token_name.empty() ? std::string("cli-local") : cmd.token_name;
	auto t      = service.CreateToken(store, caller, name, role, *seconds, info);
	if (!t.outcome.ok()) {
		std::fprintf(stderr, "Refused: %s\n", t.outcome.message.c_str());
		return 1;
	}
	std::printf("Token: %s\n", t.token.c_str());
	std::printf("id %u, role %s, expires in %s\n", t.row.id, RoleName(t.row.role), cmd.expires.c_str());
	return 0;
}

std::string LocalUser();

// admin:link (slice N8c): hs_admin_accounts.game_account_id, which the in-game Server Management window authorizes
// by (hs-control/ingame.h). One admin account per game account. Audited admin.link, source cli-local.
int LinkAccount(Database& db, hs::control::auth::AuthStore& store, const Command& cmd)
{
	auto account = store.AccountByName(cmd.account);
	if (!account) {
		std::fprintf(stderr, "No account named %s\n", cmd.account.c_str());
		return 1;
	}
	std::optional<uint32_t> game_id;
	std::string             game_name;
	if (!cmd.unlink) {
		std::string query;
		if (cmd.game_account.size() > 1 && cmd.game_account[0] == '#' &&
			cmd.game_account.find_first_not_of("0123456789", 1) == std::string::npos && cmd.game_account.size() <= 11) {
			query = fmt::format("SELECT `id`, `name` FROM `account` WHERE `id` = {}", std::stoull(cmd.game_account.substr(1)));
		}
		else {
			query = fmt::format("SELECT `id`, `name` FROM `account` WHERE `name` = '{}'", db.Escape(cmd.game_account));
		}
		auto r = db.QueryDatabase(query);
		if (!r.Success()) {
			std::fprintf(stderr, "The game accounts could not be read\n");
			return 1;
		}
		if (r.RowCount() != 1) {
			std::fprintf(stderr, "No game account %s\n", cmd.game_account.c_str());
			return 1;
		}
		auto row  = r.begin();
		game_id   = static_cast<uint32_t>(std::stoul(row[0]));
		game_name = row[1] ? row[1] : "";
		auto taken = db.QueryDatabase(fmt::format(
			"SELECT `name` FROM `hs_admin_accounts` WHERE `game_account_id` = {} AND `id` <> {}", *game_id, account->id
		));
		if (!taken.Success()) {
			std::fprintf(stderr, "The admin accounts could not be read\n");
			return 1;
		}
		if (taken.RowCount() > 0) {
			std::fprintf(stderr, "Game account %s is linked to admin %s already\n", game_name.c_str(), taken.begin()[0]);
			return 1;
		}
	}
	auto u = db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `game_account_id` = {} WHERE `id` = {}",
		game_id ? std::to_string(*game_id) : std::string("NULL"), account->id
	));
	if (!u.Success()) {
		std::fprintf(stderr, "The link could not be written\n");
		return 1;
	}
	hs::audit::Entry e;
	e.source      = "cli-local";
	e.admin_name  = LocalUser();
	e.action      = "admin.link";
	e.target_type = "hs_admin_accounts";
	e.target_key  = fmt::format("{{\"id\":{}}}", account->id);
	e.message     = game_id ? fmt::format("{} linked to game account {} [{}]", account->name, game_name, *game_id)
	                        : fmt::format("{} unlinked from its game account", account->name);
	if (!store.WriteAudit(e)) {
		std::fprintf(stderr, "Warning: the audit row was not written\n");
	}
	std::printf("%s\n", e.message.c_str());
	return 0;
}

std::string LocalUser()
{
	const char* user = std::getenv("USER");
	return user && *user ? user : "cli";
}

// content:publish: what hs-control's change set publish (M4b) does around its rows, with no rows of its own: one
// version holding the direct edits of the content tables, written by RunApply kind publish inside this process's
// transaction, under the publish lock, with its audit row in the same transaction. World is not told: this process
// has no world link (the running hs-control has it); `hsctl content published --version N` tells world (slice M4a),
// else it serves the version at its next apply ("Content unchanged since the journal's version N") or boot. The live test of a journal ahead of world (content-registry.md R3a) uses it.
int PublishContent(const Command& cmd, const EQEmuConfig* c)
{
	Database   db;
	const bool own_host = !c->ContentDbHost.empty();
	if (!db.Connect(
		own_host ? c->ContentDbHost : c->DatabaseHost,
		own_host ? c->ContentDbUsername : c->DatabaseUsername,
		own_host ? c->ContentDbPassword : c->DatabasePassword,
		own_host ? c->ContentDbName : c->DatabaseDB,
		own_host ? c->ContentDbPort : c->DatabasePort,
		"hs-control-publish"
	)) {
		LogError("Cannot connect to the content database");
		return 1;
	}
	// the same domains world journals (world/main.cpp registers them before its boot apply): a domain left out
	// would read as empty and be journaled as removed
	std::string error;
	if (!hs::content::RegisterFellowshipKitDomains(&error) || !hs::policy::RegisterDomains(&error) ||
		!hs::quests::data::RegisterQuestDataDomain(&error)) {
		LogError("Cannot register the content domains: {}", error);
		return 1;
	}
	hs::content::SqlApplyStore store(db);
	// DDL first: it would commit the publish's transaction
	if (!store.EnsureTables(error) || !hs::audit::EnsureTable(db, &error) ||
		!hs::quests::data::EnsureQuestDataTables(db, error)) {
		LogError("Cannot create the feed or audit tables: {}", error);
		return 1;
	}
	if (store.Lock(10, error) != 1) {
		LogError("Not published: {}", error.empty() ? hs::content::kBeingPublished : error);
		return 1;
	}
	struct Unlock {
		hs::content::SqlApplyStore& s;
		~Unlock() { s.Unlock(); }
	} unlock{store};

	const auto who = fmt::format("content:publish ({})", LocalUser());
	if (!store.Begin(error)) {
		LogError("Not published: {}", error);
		return 1;
	}
	hs::content::ApplyInput in;
	in.kind              = hs::content::ApplyKind::Publish;
	in.who               = who;
	in.note              = cmd.note;
	in.actor.source      = "cli-local";
	in.actor.name        = who;
	auto out = hs::content::RunApply(store, in);
	for (const auto& w : out.warnings) {
		LogWarning("{}", w);
	}
	if (!out.ok) {
		store.Rollback();
		for (const auto& p : out.problems) {
			LogError("{}", p);
		}
		LogError("Not published: {}", out.error);
		return 1;
	}
	// the publish's own audit row, in its transaction (the sink is not called for kind publish)
	if (!hs::audit::Write(db, hs::content::AuditEntryFor(out.audit), &error)) {
		store.Rollback();
		LogError("Not published: the audit row could not be written: {}", error);
		return 1;
	}
	if (!store.Commit(error)) {
		LogError("Not published: {}", error);
		return 1;
	}
	std::printf("%s\n", out.message.c_str());
	std::printf("World serves it at its next #content apply or boot (it is not told now).\n");
	return 0;
}

// The quest test runner's settings (slice M5): control.quest_runner, else tools/quest-runner beside hs-control's bin/
// folder, with quest_runner_lua in that bin/ folder; overlays in hs-control/tmp under the server folder.
hs::control::quests::tests::Settings TestRunnerSettings(const hs::control::ControlConfig& control,
	const std::string& server_path, const std::string& quests_dir)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	auto exe = fs::read_symlink("/proc/self/exe", ec);
	const fs::path bin = ec ? fs::path(server_path) / "bin" : exe.parent_path();
	hs::control::quests::tests::Settings s;
	s.python          = control.python;
	s.runner_dir      = control.quest_runner.empty() ? (bin.parent_path() / "tools" / "quest-runner").lexically_normal().string()
	                                                 : hs::control::ResolveUnder(server_path, control.quest_runner);
	s.lua_host        = (bin / "quest_runner_lua").string();
	s.quests_dir      = quests_dir;
	s.tmp_dir         = hs::control::ResolveUnder(server_path, "hs-control/tmp");
	s.timeout_seconds = control.test_timeout_seconds;
	// overlays left by a stop in the middle of a test
	for (fs::directory_iterator it(s.tmp_dir, ec), end; !ec && it != end; it.increment(ec)) {
		if (it->path().filename().string().rfind("test-", 0) == 0) {
			hs::control::quests::tests::RemoveTree(it->path().string());
		}
	}
	return s;
}

// The quests repository: control.quests_git, else the configured quests folder. Exports are refused (history still
// works) when the content export folder (content.export_dir, R8) is not beside it.
std::unique_ptr<hs::control::quests::git::Repo> MakeQuestsRepo(const hs::control::ControlConfig& control,
	const std::string& server_path)
{
	namespace g = hs::control::quests::git;
	std::string dir;
	if (!control.quests_git.empty()) {
		dir = hs::control::ResolveUnder(server_path, control.quests_git);
	}
	else {
		const auto paths = PathManager::Instance()->GetQuestPaths();
		dir = paths.empty() ? hs::control::ResolveUnder(server_path, "quests") : hs::control::ResolveUnder(server_path, paths.front());
	}
	const auto content = control.content_export_dir.empty()
		? g::DefaultContentDir(dir)
		: hs::control::ResolveUnder(server_path, control.content_export_dir);
	auto problem = g::LayoutProblem(dir, content);
	if (!problem.empty()) {
		LogError("Quests git export is off: {}", problem);
	}
	return std::make_unique<g::Repo>(dir, problem);
}

// quests:git-init: a repository in the quests folder (when there is none) and a commit of the export. An existing
// repository hs-control did not make (a clone of a quests repository, say) is only written with --adopt: from then on
// every publish holding scripts commits into it, and the export deletes files quest_scripts does not have.
int QuestsGitInit(const EQEmuConfig* c, hs::control::quests::git::Repo& repo, bool adopt)
{
	namespace g = hs::control::quests::git;
	if (!repo.Disabled().empty()) {
		std::fprintf(stderr, "Refused: %s\n", repo.Disabled().c_str());
		return 1;
	}
	const bool is_repo = repo.IsRepository();
	const bool adopted = is_repo && repo.Adopted();
	if (is_repo && !adopted && !adopt) {
		std::fprintf(
			stderr,
			"Refused: [%s] is already a git repository that hs-control did not make. With --adopt hs-control commits\n"
			"into it after every publish holding scripts, and its export deletes the files quest_scripts does not\n"
			"have. Or set control.quests_git in hailstorm.json to a folder of its own.\n",
			repo.Dir().c_str()
		);
		return 1;
	}
	Database   db;
	const bool own_host = !c->ContentDbHost.empty();
	if (!db.Connect(
		own_host ? c->ContentDbHost : c->DatabaseHost,
		own_host ? c->ContentDbUsername : c->DatabaseUsername,
		own_host ? c->ContentDbPassword : c->DatabasePassword,
		own_host ? c->ContentDbName : c->DatabaseDB,
		own_host ? c->ContentDbPort : c->DatabasePort,
		"hs-control-git-init"
	)) {
		LogError("Cannot connect to the content database");
		return 1;
	}
	std::string error;
	if (!hs::control::changesets::EnsureAll(db, error)) {
		LogError("Cannot prepare the content tables: {}", error);
		return 1;
	}
	const auto mode = !is_repo ? g::ExportMode::Initial : adopted ? g::ExportMode::Normal : g::ExportMode::Adopt;
	const auto o    = g::ExportWaiting(db, repo, mode);
	if (!o.ok) {
		std::fprintf(stderr, "Not committed: %s\n", o.message.c_str());
		return 1;
	}
	std::printf("%s [%s]: %s\n",
		mode == g::ExportMode::Initial ? "Made the repository"
		: mode == g::ExportMode::Adopt ? "Adopted the repository"
		                               : "The quests folder is already hs-control's repository",
		repo.Dir().c_str(), o.message.c_str());
	return 0;
}

} // namespace

int main(int argc, char** argv)
{
	bool offline_maintenance = false;
	std::string listen_override;
	int         port_override = 0;
	Command     cmd;
	bool        quests_adopt = false; // quests:git-init --adopt
	int         first = 1;
	if (argc == 2 && std::strcmp(argv[1], "routes:dump") == 0) {
		std::printf("%s\n", hs::control::api::DumpRoutes().dump(1, '\t').c_str());
		return 0;
	}
	if (argc >= 2 && (std::strcmp(argv[1], "admin:create-owner") == 0 || std::strcmp(argv[1], "admin:token") == 0)) {
		cmd.name = argv[1];
		if (argc < 3 || argv[2][0] == '-') {
			Usage();
			return 2;
		}
		cmd.account = argv[2];
		for (int i = 3; i < argc; ++i) {
			const std::string arg = argv[i];
			if (cmd.name == "admin:create-owner" && arg == "--password-stdin") {
				cmd.password_stdin = true;
			}
			else if (cmd.name == "admin:token" && arg == "--role" && i + 1 < argc) {
				cmd.role = argv[++i];
			}
			else if (cmd.name == "admin:token" && arg == "--expires" && i + 1 < argc) {
				cmd.expires = argv[++i];
			}
			else if (cmd.name == "admin:token" && arg == "--name" && i + 1 < argc) {
				cmd.token_name = argv[++i];
			}
			else {
				Usage();
				return 2;
			}
		}
		first = argc; // nothing left for the service's own arguments
	}
	else if (argc == 4 && std::strcmp(argv[1], "admin:link") == 0 && argv[2][0] != '-') {
		cmd.name    = argv[1];
		cmd.account = argv[2];
		cmd.unlink  = std::strcmp(argv[3], "--none") == 0;
		if (!cmd.unlink) {
			if (argv[3][0] == '-' || !argv[3][0]) {
				Usage();
				return 2;
			}
			cmd.game_account = argv[3];
		}
		first = argc;
	}
	else if ((argc == 2 || (argc == 3 && std::strcmp(argv[2], "--adopt") == 0)) &&
		std::strcmp(argv[1], "quests:git-init") == 0) {
		cmd.name = argv[1];
		quests_adopt = argc == 3;
		first    = argc;
	}
	else if (argc >= 2 && std::strcmp(argv[1], "content:publish") == 0) {
		cmd.name = argv[1];
		for (int i = 2; i < argc; ++i) {
			const std::string arg = argv[i];
			if (arg == "--note" && i + 1 < argc) {
				cmd.note = std::string(argv[++i]).substr(0, 200);
			}
			else {
				Usage();
				return 2;
			}
		}
		first = argc;
	}
	for (int i = first; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--version") {
			std::printf("%s\n", hs::BuildId());
			return 0;
		}
		if (arg == "--help" || arg == "-h") {
			Usage();
			return 0;
		}
		if (arg == "--offline-maintenance") {
			offline_maintenance = true;
			continue;
		}
		if (arg == "--listen" && i + 1 < argc) {
			listen_override = argv[++i];
			continue;
		}
		if (arg == "--port" && i + 1 < argc) {
			port_override = Strings::ToInt(argv[++i]);
			if (port_override < 1 || port_override > 65535) {
				std::fprintf(stderr, "--port must be 1 to 65535\n");
				return 2;
			}
			continue;
		}
		Usage();
		return 2;
	}

	RegisterExecutablePlatform(ExePlatformHsControl);
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	set_exception_handler();
	PathManager::Instance()->Init();

	LogInfo("Starting hs-control, build [{}]", hs::BuildId());

	if (!EQEmuConfig::LoadConfig()) {
		LogError("Loading the server configuration failed");
		return 1;
	}
	const auto* config      = EQEmuConfig::get();
	const auto& server_path = PathManager::Instance()->GetServerPath();

	hs::control::ControlConfig  control;
	hs::control::ConfigProblems problems;
	hs::control::LoadControlConfig(server_path, control, problems);
	for (const auto& w : problems.warnings) {
		LogWarning("hailstorm.json: {}", w);
	}
	if (!problems.errors.empty()) {
		for (const auto& e : problems.errors) {
			LogError("hailstorm.json: {}", e);
		}
		return 1;
	}
	if (!listen_override.empty()) {
		control.listen = listen_override;
	}
	if (port_override) {
		control.port = port_override;
	}
	if (auto why = hs::control::CheckListenAddress(control.listen, control.allow_non_loopback_listen); !why.empty()) {
		LogError("Refusing to start: {}", why);
		return 1;
	}

	hs::control::auth::SecretKey key{};
	{
		std::string key_error;
		if (!hs::control::auth::LoadOrCreateKey(
			hs::control::ResolveUnder(server_path, control.secret_key_file), key, key_error
		)) {
			LogError("Secret key: {}", key_error);
			return 1;
		}
	}
	// resume.key (docs/server/client-resume.md 5.3, slice C5-1): beside the secret key, made at the first start,
	// rotated every 7 days (the timer below) and by POST resume/rotate. Zones read it; a broken file stops hs-control
	// rather than being replaced.
	const auto resume_key_file = hs::resume::KeyFileBeside(
		hs::control::ResolveUnder(server_path, control.secret_key_file)
	);
	if (cmd.name.empty()) {
		hs::resume::KeyRing ring;
		std::string         key_error;
		bool                created = false;
		if (!hs::resume::LoadOrCreateKeyRing(
			resume_key_file, static_cast<uint32_t>(std::time(nullptr)), ring, key_error, &created
		)) {
			LogError("Resume key: {}", key_error);
			return 1;
		}
		LogInfo(
			"Resume key file [{}]: {}key {} current{}", resume_key_file, created ? "made, " : "", ring.current->id,
			ring.previous ? fmt::format(", {} previous", ring.previous->id) : std::string()
		);
	}

	hs::control::auth::AuthLimits limits;
	limits.session_idle_seconds = static_cast<int64_t>(control.session_idle_minutes) * 60;
	limits.session_max_seconds  = static_cast<int64_t>(control.session_max_hours) * 3600;
	hs::control::auth::AuthService auth_service(key, limits);

	if (cmd.name == "content:publish") {
		return PublishContent(cmd, config);
	}
	if (cmd.name == "quests:git-init") {
		auto repo = MakeQuestsRepo(control, server_path);
		return QuestsGitInit(config, *repo, quests_adopt);
	}
	if (!cmd.name.empty()) {
		Database db;
		if (!db.Connect(
			config->DatabaseHost, config->DatabaseUsername, config->DatabasePassword, config->DatabaseDB,
			config->DatabasePort, "hs-control-cli"
		)) {
			LogError("Cannot connect to the database");
			return 1;
		}
		std::string error;
		if (!hs::control::auth::SqlAuthStore::EnsureTables(db, error)) {
			LogError("Cannot create the account tables: {}", error);
			return 1;
		}
		hs::control::auth::SqlAuthStore store(db);
		if (cmd.name == "admin:link") {
			return LinkAccount(db, store, cmd);
		}
		return cmd.name == "admin:create-owner" ? CreateOwner(auth_service, store, cmd)
		                                        : MakeToken(auth_service, store, cmd);
	}

	// The lock's connection: kept open for the process's life (GET_LOCK belongs to the connection).
	Database lock_db;
	if (!lock_db.Connect(
		config->DatabaseHost, config->DatabaseUsername, config->DatabasePassword, config->DatabaseDB,
		config->DatabasePort, "hs-control-lock"
	)) {
		LogError("Cannot connect to the database");
		return 1;
	}
	EQEmuLogSys::Instance()->SetDatabase(&lock_db)
		->SetLogPath(PathManager::Instance()->GetLogPath())
		->LoadLogDatabaseSettings()
		->StartFileLogs();

	// hailstorm (docs/server/hot-patch-ops.md 5.2, slice D5-3a): never run on a database behind this build. The
	// rules first, as world does: the boot check reads Bots:Enabled to know whether the bots track counts.
	RuleManager::Instance()->LoadRules(&lock_db, "default", false);
	// Under hs-node, hs-control starts beside world, and world applies a new build's migrations at boot
	// (database.migrate_at_boot): a database behind this build is waited for up to 3 minutes, checked every 5 s, before
	// hs-control gives up. Exiting at once made three quick exits while world migrated, which hs-node stops as a crash
	// loop (wave 14 live run: migrations 35 and 36).
	{
		const auto behind_until = std::chrono::steady_clock::now() + std::chrono::minutes(3);
		while (DatabaseUpdate::RefuseWhenBehind(lock_db, "hs-control")) {
			if (std::chrono::steady_clock::now() >= behind_until) {
				EQEmuLogSys::Instance()->CloseFileLogs();
				return 1;
			}
			LogInfo("Waiting for the database to catch up with this build (world migrates at boot): checking again in 5 s");
			std::this_thread::sleep_for(std::chrono::seconds(5));
		}
	}

	// One hs-control at a time (management.md, "One instance"). A reconnect loses the lock; Check() takes it back
	// (retake_when_free) and reports another copy that holds it meanwhile.
	hs::db::NamedLock lock(lock_db, hs::db::kControlInstanceLock, true);
	switch (lock.Take()) {
		case hs::db::LockResult::Taken:
			break;
		case hs::db::LockResult::HeldElsewhere:
			LogError("Another hs-control is running (lock [{}] is held): exiting", hs::db::kControlInstanceLock);
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		case hs::db::LockResult::Lost:
		case hs::db::LockResult::Free: // Check() only
		case hs::db::LockResult::Error:
			LogError("Cannot take the instance lock [{}]: exiting", hs::db::kControlInstanceLock);
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
	}

	hs::control::http::StaticFiles statics;
	auto web_root = hs::control::ResolveUnder(server_path, control.web_root);
	// started from a release (D5-1), the GUI is the release's own web/, built with the same id
	if (const auto& release = hs::release::ThisRelease(); release && std::filesystem::is_directory(*release / "web")) {
		LogInfo("Release [{}]: the GUI from the release's web/; control.web_root [{}] ignored",
			release->filename().string(), web_root);
		web_root = (*release / "web").string();
	}
	statics.Load(web_root, hs::BuildId());
	if (statics.GetState() == hs::control::http::StaticFiles::State::Ok) {
		LogInfo("Serving the GUI from [{}]: {}", web_root, statics.Detail());
	}
	else {
		LogWarning("Not serving the GUI: {}", statics.Detail());
	}

	{
		std::string error;
		if (!hs::control::auth::SqlAuthStore::EnsureTables(lock_db, error)) {
			LogError("Cannot create the account and audit tables: {}", error);
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		}
	}

	// Change sets (slice M4b) publish through RunApply kind publish: the same domain handlers as world, or a domain
	// left out would read as empty and be journaled as removed.
	{
		std::string error;
		if (!hs::content::RegisterFellowshipKitDomains(&error) || !hs::policy::RegisterDomains(&error) ||
			!hs::quests::data::RegisterQuestDataDomain(&error)) {
			LogError("Cannot register the content domains: {}", error);
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		}
		// quests as change set rows: the hs_quest document descriptor (quest-data.md section 9, slice Q9)
		if (!hs::quests::data::RegisterQuestTable(error)) {
			LogError("Cannot register the hs_quest descriptor: {}", error);
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		}
	}
	// The content database: its own connection when eqemu_config.json names one (as world's content_db), else the
	// main one. Its tables (change sets, quest_scripts, the feed's, the audit's) are made now, before any request.
	const bool              content_own = !config->ContentDbHost.empty();
	hs::control::DbSettings content_settings;
	if (content_own) {
		content_settings = hs::control::DbSettings{
			config->ContentDbHost, config->ContentDbUsername, config->ContentDbPassword, config->ContentDbName,
			config->ContentDbPort
		};
	}
	{
		Database    content_db;
		std::string error;
		const bool  connected = content_own
			? content_db.Connect(
				content_settings.host, content_settings.user, content_settings.password, content_settings.database,
				content_settings.port, "hs-control-content")
			: content_db.Connect(
				config->DatabaseHost, config->DatabaseUsername, config->DatabasePassword, config->DatabaseDB,
				config->DatabasePort, "hs-control-content");
		if (!connected || !hs::control::changesets::EnsureAll(content_db, error)) {
			LogError("Cannot prepare the content tables: {}", connected ? error : "no connection");
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		}
		// the content tables' columns for change sets (slice M6), once, before any worker reads the descriptors
		if (!hs::content::changes::LoadColumns(content_db, error)) {
			LogError("Cannot read the content tables' columns: {}", error);
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		}
	}

	// The quests repository (slice M4c): exported and committed after publishes holding scripts, and at start (a
	// change set whose export failed before a restart, or a quests:import since). Made before the workers, whose
	// jobs use it, so it outlives them.
	auto quests_repo = MakeQuestsRepo(control, server_path);

	// Destroyed in reverse: the password pool and the workers stop (and join) before the loop queue they post to.
	hs::control::LoopQueue    loop_queue;
	hs::control::DbSettings   db_settings{
		config->DatabaseHost, config->DatabaseUsername, config->DatabasePassword, config->DatabaseDB,
		config->DatabasePort
	};
	hs::control::Workers            workers(static_cast<size_t>(control.workers), db_settings, content_settings);
	hs::control::auth::PasswordPool passwords(2, 8);
	passwords.Submit([] { hs::control::auth::DummyHash(); }); // made once, before the first unknown name

	// The link to world (slice M3): eqemu_config.json's world address, port and shared key, unless the control block
	// names another address or port.
	hs::control::WorldLink::Options world_options;
	world_options.address    = !control.world_address.empty() ? control.world_address
	                         : !config->WorldIP.empty()       ? config->WorldIP
	                                                          : std::string("127.0.0.1");
	world_options.port       = control.world_port ? control.world_port : config->WorldTCPPort;
	world_options.shared_key = config->SharedKey;
	if (world_options.shared_key.empty()) {
		LogWarning("World link: eqemu_config.json has no shared key; world will refuse the connection");
	}
	hs::control::WorldLink world_link(world_options);

	// Quest tests (slice M5): their own thread, so a test never holds the workers publishes use.
	hs::control::Jobs                  jobs;
	hs::control::quests::tests::Runner test_runner(TestRunnerSettings(control, server_path, quests_repo->Dir()), jobs);
	if (auto missing = test_runner.Missing(); !missing.empty()) {
		LogWarning("Quest tests: {}; POST quests/tests answers 503 until it is", missing);
	}
	else {
		LogInfo("Quest tests: runner [{}], quests [{}]", test_runner.Config().runner_dir, test_runner.Config().quests_dir);
	}

	hs::control::api::Services services{workers, loop_queue, auth_service, passwords, &world_link, hs::BuildId()};
	services.git   = quests_repo.get();
	services.jobs  = &jobs;
	services.tests = &test_runner;
	services.resume_key_file = resume_key_file;
	services.server_dir      = server_path; // releases/, current, state/ (slice D5-6a)
	services.crash_alert_destination_file = control.crash_alert_destination_file;
	services.live_position_hosts = control.live_position_hosts;

	auto restarts = hs::control::api::OpenRestarts(services, [&lock] { return lock.Check() == hs::db::LockResult::Taken; });
	services.restarts = restarts.get();

	// The servertalk listener on control.host_port (slice D5-4a, step5-plan.md 1.9): hs-node's node links (identity
	// HsNode) and the zone hosts' links (identity ZoneHost, slice H5-6) on the same listener.
	hs::control::ControlListener control_listener;
	std::unique_ptr<hs::control::NodeLinks> node_links;
	std::unique_ptr<hs::control::HostLinks> host_links;
	services.offline_maintenance = offline_maintenance;
	services.quest_source_helper = offline_maintenance ? std::string{} : control.quest_source_helper;
	services.source_dir = control.source_dir.empty() ? std::string{} : hs::control::ResolveUnder(server_path, control.source_dir);
	hs::control::SourceBuilder source_builder(
		jobs, hs::control::SourceBuilderConfig{services.source_dir, server_path, {}});
	services.source_builder = &source_builder;
	// The world beside this hs-control: releases/<sha>/bin in a release layout, <server>/bin otherwise.
	std::error_code exe_error;
	const auto exe = std::filesystem::read_symlink("/proc/self/exe", exe_error);
	hs::control::BackupExport backup_export(jobs, server_path,
		exe_error ? std::string{} : (exe.parent_path() / "world").string());
	services.backup_export = &backup_export;
	if (offline_maintenance) {
		LogWarning("Offline maintenance enabled. Keep world and all zones stopped. Node and host listener disabled.");
	}
	if (!offline_maintenance && control.host_port > 0) {
		std::string listener_error;
		if (control_listener.Listen(
			control.host_listen, control.host_port, config->SharedKey, control.allow_non_loopback_listen, listener_error
		)) {
			node_links = std::make_unique<hs::control::NodeLinks>(control_listener);
			services.nodes = node_links.get();
			host_links = std::make_unique<hs::control::HostLinks>(control_listener);
			services.hosts = host_links.get();
			// a host's hello tells its hs-node (proc.ready): from then on a crash its record puts on a zone is the
			// zone's, not the host's (hot-patch-ops.md 6.2)
			host_links->SetReady([nodes = node_links.get()](const std::string& node, const std::string& process, int pid,
			                                                 std::function<void(bool, bool, const std::string&)> done) {
				nodes->Request(node, hs::node::protocol::op::kReady, nlohmann::json{{"name", process}, {"pid", pid}},
					[done = std::move(done)](hs::control::NodeLinks::Result r) {
						done(r.answered, r.answered && r.status == hs::control::protocol::Status::Ok,
						     r.answered ? r.body.value("message", std::string()) : r.error);
					});
			});
			LogInfo("Node listener on [{}:{}] (servertalk, identities [HsNode] and [ZoneHost])", control.host_listen,
			        control.host_port);
		}
		else {
			LogWarning("No node listener: {}", listener_error);
		}
	}
	if (quests_repo->Disabled().empty()) {
		if (quests_repo->Adopted()) {
			LogInfo("Quests git repository [{}]", quests_repo->Dir());
		}
		else if (quests_repo->IsRepository()) {
			LogWarning(
				"[{}] is a git repository hs-control did not make: its history is read, nothing is exported or committed "
				"there (hs-control quests:git-init --adopt lets it, or set control.quests_git)",
				quests_repo->Dir()
			);
		}
		else {
			LogWarning(
				"[{}] is not a git repository: no quests history and no export (hs-control quests:git-init makes one)",
				quests_repo->Dir()
			);
		}
	}
	// Password jobs use `services`: the pool stops (queued jobs dropped, running ones joined) before it goes.
	struct StopPasswords {
		hs::control::auth::PasswordPool& pool;
		~StopPasswords() { pool.Stop(); }
	} stop_passwords{passwords};

	hs::control::http::Router router;
	router.SetOpenRateLimiter(std::make_shared<hs::control::http::OpenRateLimiter>());
	router.SetSessionRateLimiter(std::make_shared<hs::control::http::KeyedRateLimiter>(20.0, 40.0));
	router.SetAuthenticator(hs::control::api::MakeAuthenticator(services));
	hs::control::api::RegisterAll(router, services, config);

	// The WebSocket (slice M7): its subscribers, and the gate that takes tickets at the upgrade. Made before the
	// server, which tells the gate of every socket's end while it closes.
	hs::control::ws::Hub              hub(&jobs);
	hub.SetLivePositionHosts(control.live_position_hosts);
	services.hub = &hub;
	services.hub_alive = std::make_shared<std::atomic_bool>(true);
	struct StopHubPublications {
		hs::control::api::Services& services;
		~StopHubPublications()
		{
			services.hub_alive->store(false);
			services.hub = nullptr;
		}
	} stop_hub_publications{services};
	hs::control::api::WebSocketGate   ws_gate(services, hub);

	// Merged delivery of published change sets (slice M4b): at world's hello (this start, and every reconnect of
	// world), after each publish, and every minute while some wait.
	if (control.debug_hold_delivery) {
		LogWarning("control.debug_hold_delivery is on: published change sets are not sent to world (testing only)");
	}
	if (node_links) {
		node_links->OnEvent([&services](const nlohmann::json& event) {
			hs::control::RecordProcessEvent(services.workers, event, services.hosts); // proc.started, proc.exit (H5-6)
			hs::control::api::PublishEvent(services, "processes", event);
			if (services.cluster && services.hosts && event.value("op", std::string()) == hs::node::protocol::op::kExit) {
				const auto host =
					services.hosts->HostOf(event.value("node", std::string()), event.value("name", std::string()));
				// S5-20 (zone-state.md 9.1): a zone host's process exited: its zones are taken over by their backups
				if (services.takeovers) {
					services.takeovers->OnProcExit(event, host, SteadyMs());
				}
				// a zone host's crash-loop stop marks its hs_zone_hosts row failed (H5-7)
				services.cluster->OnProcExit(event, host, static_cast<int64_t>(std::time(nullptr)));
			}
		});
	}
	// Placement (slice H5-7, zone-hosts.md 6.3, 6.4): hs_zone_hosts and hs_zone_placement, the push to world, drains,
	// isolation; the WebSocket topic "cluster". Only with the host listener (the hosts' links).
	std::unique_ptr<hs::control::Cluster> cluster;
	std::unique_ptr<hs::control::HostRoll> roll;
	std::unique_ptr<hs::control::Takeovers> takeovers;
	std::unique_ptr<hs::control::deploy::Engine> deploy_engine;
	if (host_links) {
		std::string hailstorm_text;
		{
			std::ifstream f(server_path + "/hailstorm.json", std::ios::binary);
			std::stringstream ss;
			ss << f.rdbuf();
			hailstorm_text = ss.str();
		}
		auto isolation = hs::control::Cluster::IsolationEntries(hailstorm_text);
		for (const auto& e : isolation) {
			LogInfo("Placement: isolation host [{}] (hs-node process [{}], machine [{}])", e.host, e.process, e.machine);
		}
		hs::control::Cluster::Io io;
		io.host = [hl = host_links.get()](const std::string& host, const std::string& op, nlohmann::json body,
		                                  hs::control::Cluster::Done done, uint64_t timeout_ms) {
			hl->Request(host, op, std::move(body), std::move(done), timeout_ms);
		};
		io.hosts       = [hl = host_links.get()] { return hl->Json()["hosts"]; };
		io.world_zones = [&world_link] { return world_link.GetState().zones; };
		io.world       = [&world_link](nlohmann::json body, hs::control::Cluster::Done done) {
			if (!world_link.Connected()) {
				if (done) {
					hs::control::Cluster::Result r;
					r.error = "world is not connected";
					done(std::move(r));
				}
				return;
			}
			body.erase("op");
			world_link.Request(hs::placement::kOpPlacement, std::move(body), std::move(done), 10000);
		};
		// one ordered lane: a row's DELETE then INSERT (or a host's down then up) commit in that order
		auto placement_lane = std::make_shared<hs::control::SerialLane>(workers);
		io.db = [placement_lane](std::vector<hs::control::Cluster::Sql> statements) {
			placement_lane->Run([statements = std::move(statements)](hs::control::WorkerContext& ctx) {
				static std::atomic<int> failures{0};
				if (!ctx.connected) {
					return;
				}
				for (const auto& make : statements) {
					const auto sql = make([&ctx](const std::string& t) { return ctx.db.Escape(t); });
					auto       r   = ctx.db.QueryDatabase(sql);
					if (!r.Success()) {
						const int n = ++failures;
						if (n <= 5 || n % 100 == 0) {
							LogError("Placement: a write failed ({} so far; are custom migrations 35 and 36 applied?): {}",
							         n, r.ErrorMessage());
						}
					}
				}
			});
		};
		io.load = [&workers, &loop_queue](std::function<void(std::vector<hs::placement::Placement>, bool)> done) {
			using Rows = std::pair<std::vector<hs::placement::Placement>, bool>;
			workers.Then<Rows>(
				loop_queue,
				[](hs::control::WorkerContext& ctx) -> Rows {
					Rows out{{}, false};
					if (!ctx.connected) {
						return out;
					}
					auto r = ctx.db.QueryDatabase(hs::placement::kSelectPlacementSql);
					if (!r.Success()) {
						return out;
					}
					for (auto row = r.begin(); row != r.end(); ++row) {
						std::vector<std::string> cols;
						for (int i = 0; i < 11; ++i) {
							cols.emplace_back(row[i] ? row[i] : "");
						}
						out.first.push_back(hs::placement::PlacementFromRow(cols));
					}
					out.second = true;
					return out;
				},
				[done = std::move(done)](Rows rows) { done(std::move(rows.first), rows.second); }
			);
		};
		io.publish = [&services](const nlohmann::json& event) {
			hs::control::api::PublishEvent(services, "cluster", event);
		};
		io.start_process = [nodes = node_links.get()](const std::string& process,
		                                              std::function<void(bool, const std::string&)> done) {
			const auto holders = nodes ? nodes->NodesWith(process) : std::vector<std::string>{};
			if (holders.size() != 1) {
				done(false, holders.empty() ? "no node has the process " + process : process + " is on several nodes");
				return;
			}
			nodes->Request(holders[0], hs::node::protocol::op::kStart, nlohmann::json{{"name", process}},
				[done](hs::control::NodeLinks::Result r) {
					done(r.answered && r.status == hs::control::protocol::Status::Ok,
					     r.answered ? r.body.value("message", std::string()) : r.error);
				});
		};
		// a zone host stopped as hsctl proc stop does (host.shutdown first): the idle isolation host (H5-7) and a rolling
		// restart's emptied host (H5-8)
		std::function<void(const std::string&, std::function<void(bool, const std::string&)>)> stop_host =
			[nodes = node_links.get(), hl = host_links.get()](const std::string& host,
		                                                      std::function<void(bool, const std::string&)> done) {
			std::string node, process;
			// a copy: a range-for over Json()["hosts"] would read the temporary after its end (before C++23), which
			// made every idle stop say "the host names no hs-node process" (wave 14 live run)
			const auto hosts = hl->Json()["hosts"];
			for (const auto& h : hosts) {
				if (h.value("host", std::string()) == host) {
					node    = h.value("node", std::string());
					process = h.value("process", std::string());
				}
			}
			if (!nodes || node.empty() || process.empty()) {
				done(false, "the host names no hs-node process");
				return;
			}
			hs::control::api::HostStopIo stop_io;
			stop_io.node = [nodes, node](const std::string& op, nlohmann::json f, hs::control::NodeLinks::Done d, uint64_t t) {
				nodes->Request(node, op, std::move(f), std::move(d), t);
			};
			stop_io.host = [hl, host](const std::string& op, nlohmann::json b, hs::control::HostLinks::Done d, uint64_t t) {
				hl->Request(host, op, std::move(b), std::move(d), t);
			};
			hs::control::api::StopLinkedHost(stop_io, "stop", host, hl->Pid(host), nlohmann::json{{"name", process}},
				[done](hs::control::NodeLinks::Result r, const std::string& prefix) {
					done(r.answered && r.status == hs::control::protocol::Status::Ok,
					     prefix + (r.answered ? r.body.value("message", std::string()) : r.error));
				});
		};
		io.stop_host = stop_host;
		io.log = [](bool warning, const std::string& line) {
			if (warning) {
				LogWarning("{}", line);
			}
			else {
				LogInfo("{}", line);
			}
		};
		cluster          = std::make_unique<hs::control::Cluster>(std::move(io), std::move(isolation));
		services.cluster = cluster.get();

		// the rolling restart of zone hosts onto a release (slice H5-8, zone-hosts.md H5-8; hs-control/host_roll.h)
		hs::control::HostRoll::Io rio;
		rio.hosts = [c = cluster.get()] { return c->Json(static_cast<int64_t>(std::time(nullptr)))["hosts"]; };
		rio.nodes = [nodes = node_links.get()] { return nodes ? nodes->Json()["nodes"] : nlohmann::json::array(); };
		rio.start = [nodes = node_links.get()](const std::string& node, nlohmann::json spec,
		                                      hs::control::HostRoll::Done done) {
			if (!nodes) {
				done(false, "no node links");
				return;
			}
			LogInfo("Host roll: proc.start on node [{}]: {}", node, spec.dump());
			nodes->Request(node, hs::node::protocol::op::kStart, std::move(spec), [done](hs::control::NodeLinks::Result r) {
				done(r.answered && r.status == hs::control::protocol::Status::Ok,
				     r.answered ? r.body.value("message", std::string()) : r.error);
			}, 60000);
		};
		rio.drain = [c = cluster.get()](const std::string& host, uint32_t deadline_s, hs::control::HostRoll::Done done) {
			c->Drain(host, deadline_s, static_cast<int64_t>(std::time(nullptr)), [done](hs::control::Cluster::Answer a) {
				done(a.status < 300, a.message);
			});
		};
		rio.undrain = [c = cluster.get()](const std::string& host, hs::control::HostRoll::Done done) {
			c->Undrain(host, static_cast<int64_t>(std::time(nullptr)), [done](hs::control::Cluster::Answer a) {
				done(a.status < 300, a.message);
			});
		};
		// S5-17's planned move, for the host roll (H5-8) and the deploy's canary (D5-6b)
		std::function<void(const std::string&, uint32_t, const std::string&, const std::string&,
		                   std::function<void(hs::control::HostRoll::MoveResult)>)> move_zone =
			[hl = host_links.get()](const std::string& zone, uint32_t instance_id, const std::string& target,
		                                   const std::string& mode,
		                                   std::function<void(hs::control::HostRoll::MoveResult)> done) {
			// as POST zones/{zone}/{instance}/move does (hs-control/api/zone_move.cpp)
			hs::zone_move::MovePlan plan;
			int                     status = 409;
			std::string             error;
			if (!hs::zone_move::PlanFromHosts(hl->Json()["hosts"], zone, instance_id, target, plan, status, error)) {
				done(hs::control::HostRoll::MoveResult{false, false, error, nlohmann::json()}); // not sent: not a try
				return;
			}
			nlohmann::json fields{{"zone", zone}, {"instance", instance_id}, {"target", target}, {"address", plan.address},
			                      {"state_port", plan.state_port}, {"mode", mode}};
			hs::zone_move::MoveRequest check;
			if (!hs::zone_move::ParseMoveRequest(fields, check, error)) {
				done(hs::control::HostRoll::MoveResult{false, false, error, nlohmann::json()});
				return;
			}
			LogInfo("[zone.move] by the host roll: {}@{} {} -> {} ({}:{}, mode {})", zone, instance_id, plan.source, target,
			        plan.address, plan.state_port, mode);
			hl->Request(plan.source, hs::zone_move::op::kZoneMove, fields, [done](hs::control::HostLinks::Result r) {
				nlohmann::json out = r.body.is_object() ? r.body : nlohmann::json::object();
				hs::control::HostRoll::MoveResult m;
				m.body = out;
				m.ok   = r.answered && r.status == hs::control::protocol::Status::Ok && out.value("ok", false);
				if (!m.ok) {
					m.reason = !r.answered ? "the source host did not answer: " + r.error
					                       : out.value("reason", out.value("message", std::string("refused")));
				}
				done(std::move(m));
			}, 180000);
		};
		rio.move    = move_zone;
		rio.stop    = stop_host;
		rio.prefer  = [c = cluster.get()](const std::string& release) {
			c->SetPreferredRelease(release, static_cast<int64_t>(std::time(nullptr)));
		};
		rio.hold = [c = cluster.get()](const std::map<std::string, uint32_t>& hold) {
			c->SetRollHold(hold, static_cast<int64_t>(std::time(nullptr)));
		};
		// the R hosts a roll holds drained, for Recover after a restart (<server>/state/host-roll.json)
		const auto roll_state = (std::filesystem::path(server_path) / "state" / "host-roll.json").string();
		rio.save = [roll_state](const nlohmann::json& state) {
			namespace fs = std::filesystem;
			std::error_code ec;
			if (!state.contains("drained") || state["drained"].empty()) {
				fs::remove(roll_state, ec);
				return;
			}
			fs::create_directories(fs::path(roll_state).parent_path(), ec);
			const auto tmp = roll_state + ".tmp";
			{
				std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
				f << state.dump(1) << "\n";
				if (!f.good()) {
					LogWarning("Host roll: cannot write [{}]: an hs-control restart would not undrain [{}]", tmp,
					           state["drained"].dump());
					return;
				}
			}
			fs::rename(tmp, roll_state, ec);
			if (ec) {
				LogWarning("Host roll: cannot write [{}]: {}", roll_state, ec.message());
			}
		};
		rio.publish = [&services](const nlohmann::json& event) {
			hs::control::api::PublishEvent(services, "cluster", event);
		};
		rio.log = [](bool warning, const std::string& line) {
			if (warning) {
				LogWarning("{}", line);
			}
			else {
				LogInfo("{}", line);
			}
		};
		roll          = std::make_unique<hs::control::HostRoll>(std::move(rio));
		services.roll = roll.get();
		// a roll that was running when hs-control stopped: the R hosts it held drained are undrained (H5-8)
		if (std::ifstream f(roll_state, std::ios::binary); f) {
			const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			const auto        saved = nlohmann::json::parse(text, nullptr, false);
			if (saved.is_discarded()) {
				LogWarning("Host roll: [{}] is not JSON: ignored", roll_state);
			}
			else {
				roll->Recover(saved, std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::system_clock::now().time_since_epoch()).count());
			}
		}
		// crash takeover (slice S5-20, zone-state.md 9): hs-control decides, the backup host loads the zone from its copy
		hs::control::Takeovers::Io tio;
		tio.host = [hl = host_links.get()](const std::string& host, const std::string& op, nlohmann::json body,
		                                   hs::control::Takeovers::Done done, uint64_t timeout_ms) {
			hl->Request(host, op, std::move(body), std::move(done), timeout_ms);
		};
		tio.hosts = [hl = host_links.get()] { return hl->Json()["hosts"]; };
		tio.sent  = [c = cluster.get()] { return c->SentBackups(); };
		tio.owner = [&workers, &loop_queue](uint32_t zone_id, uint32_t instance_id,
		                                    std::function<void(hs::zone_takeover::OwnerRow)> done) {
			workers.Then<hs::zone_takeover::OwnerRow>(
				loop_queue,
				[zone_id, instance_id](hs::control::WorkerContext& ctx) {
					hs::zone_takeover::OwnerRow out;
					if (!ctx.connected) {
						return out;
					}
					hs::zone_owner::DbConnection c(ctx.db);
					hs::zone_owner::Row          row;
					std::string                  error;
					if (!hs::zone_owner::ReadRow(c, zone_id, instance_id, row, error)) {
						return out;
					}
					out.read  = true;
					out.found = row.found;
					out.epoch = row.epoch;
					out.host  = row.host;
					out.live  = row.live;
					return out;
				},
				std::move(done));
		};
		tio.publish = [&services](const nlohmann::json& event) {
			hs::control::api::PublishEvent(services, "cluster", event);
		};
		tio.log = [](bool warning, const std::string& line) {
			if (warning) {
				LogWarning("{}", line);
			}
			else {
				LogInfo("{}", line);
			}
		};
		tio.isolate = [c = cluster.get()](const hs::zone_takeover::Request& r, const std::string& backup, bool down) {
			return c->IsolateFailure(r.zone_id, r.instance_id, r.zone, backup, down);
		};
		tio.record = [&workers](nlohmann::json row) {
			workers.Run([row](hs::control::WorkerContext& ctx) {
				if (!ctx.connected) {
					LogError("No database for recovery outcome");
					return;
				}
				auto result = ctx.db.QueryDatabase(fmt::format(
					"INSERT INTO hs_zone_incidents (zone_id, instance_id, at, host, kind, seq, note) "
					"VALUES ({},{},FROM_UNIXTIME({}/1000),'{}','{}',{},'{}')",
					row.value("zone_id", 0u), row.value("instance_id", 0u), row.value("at_ms", 0ULL),
					ctx.db.Escape(row.value("host", std::string())), ctx.db.Escape(row.value("kind", std::string())),
					row.value("seq", 0ULL), ctx.db.Escape(row.value("note", std::string()))));
				if (!result.Success()) {
					LogError("Recovery outcome failed: {}", result.ErrorMessage());
				}
			});
		};
		tio.clock = [] { return SteadyMs(); };
		takeovers          = std::make_unique<hs::control::Takeovers>(std::move(tio));
		services.takeovers = takeovers.get();
		workers.Then<nlohmann::json>(loop_queue, [](hs::control::WorkerContext& ctx) {
			auto rows = nlohmann::json::array();
			if (!ctx.connected) {
				return rows;
			}
			auto r = ctx.db.QueryDatabase("SELECT zone_id,instance_id,host,kind,seq,UNIX_TIMESTAMP(at)*1000,note "
				"FROM hs_zone_incidents WHERE at >= NOW() - INTERVAL 30 MINUTE ORDER BY id");
			if (!r.Success()) {
				LogError("Incident history failed: {}", r.ErrorMessage());
				return rows;
			}
			for (auto row : r) {
				rows.push_back({{"zone_id", std::stoul(row[0])}, {"instance_id", std::stoul(row[1])}, {"host", row[2]},
					{"kind", row[3]}, {"seq", std::stoull(row[4])}, {"at_ms", std::stoull(row[5])}, {"note", row[6]}});
			}
			return rows;
		}, [t = takeovers.get(), c = cluster.get()](nlohmann::json rows) {
			c->RestoreIsolation(rows);
			t->Restore(std::move(rows));
		});

		// the deploy through the canary (slice D5-6b, hot-patch-ops.md 7.2; hs-control/deploy_run.h): with the node links
		if (node_links) {
			namespace dr = hs::control::deploy;
			dr::Run::Io dio;
			dio.roll = roll.get();
			dio.handover = [&services](const std::string& release, const std::string& by, dr::Run::Done done) {
				hs::control::api::DeployHandover(services, release, by, std::move(done));
			};
			dio.commit = [root = std::filesystem::path(server_path)](const std::string& from, const std::string& to) {
				return dr::SwitchRelease(root, from, to);
			};
			dio.hosts = [c = cluster.get()] { return c->Json(static_cast<int64_t>(std::time(nullptr)))["hosts"]; };
			dio.nodes = [nodes = node_links.get()] { return nodes->Json()["nodes"]; };
			dio.start = [nodes = node_links.get()](const std::string& node, nlohmann::json spec,
			                                       std::function<void(bool, const std::string&, const nlohmann::json&)> done) {
				LogInfo("Deploy: proc.start on node [{}]: {}", node, spec.dump());
				nodes->Request(node, hs::node::protocol::op::kStart, std::move(spec), [done](hs::control::NodeLinks::Result r) {
					const bool ok = r.answered && r.status == hs::control::protocol::Status::Ok;
					done(ok, r.answered ? r.body.value("message", std::string()) : r.error,
					     r.body.is_object() ? r.body : nlohmann::json::object());
				}, 60000);
			};
			dio.stop_process = [nodes = node_links.get()](const std::string& node, const std::string& process,
			                                              dr::Run::Done done) {
				nodes->Request(node, hs::node::protocol::op::kStop, nlohmann::json{{"name", process}},
					[done](hs::control::NodeLinks::Result r) {
						done(r.answered && r.status == hs::control::protocol::Status::Ok,
						     r.answered ? r.body.value("message", std::string()) : r.error);
					}, 60000);
			};
			dio.stop_host = stop_host;
			dio.move      = move_zone;
			dio.reserve   = [c = cluster.get()](const std::map<std::string, uint32_t>& reserve) {
				c->SetRollHold(reserve, static_cast<int64_t>(std::time(nullptr)));
			};
			dio.content_hold = [&services](bool take, uint64_t id, const std::string& reason,
			                               std::function<void(dr::Run::HoldResult, const std::string&)> done) {
				using R = std::pair<dr::Run::HoldResult, std::string>;
				services.workers.Then<R>(services.loop, [take, id, reason](hs::control::WorkerContext& ctx) -> R {
					if (!ctx.ContentReady()) {
						return {dr::Run::HoldResult::Failed, "no content database connection"};
					}
					std::string error;
					if (!take) {
						return hs::content_hold::Release(ctx.Content(), id, error) ? R{dr::Run::HoldResult::Ok, ""}
						                                                           : R{dr::Run::HoldResult::Failed, error};
					}
					switch (hs::content_hold::Take(ctx.Content(), id, reason, error)) {
						case hs::content_hold::TakeResult::Taken: return {dr::Run::HoldResult::Ok, ""};
						case hs::content_hold::TakeResult::Busy: return {dr::Run::HoldResult::Busy, error};
						default: return {dr::Run::HoldResult::Failed, error};
					}
				}, [done](R r) { done(r.first, r.second); });
			};
			dio.gtid = [&services](std::function<void(const std::string&)> done) {
				services.workers.Then<std::string>(services.loop, [](hs::control::WorkerContext& ctx) {
					return ctx.connected ? hs::control::deploy::GtidNow(ctx.db) : std::string();
				}, std::move(done));
			};
			auto deploy_lane = std::make_shared<hs::control::SerialLane>(workers);
			dio.save_row = [deploy_lane](uint64_t id, const nlohmann::json& row) {
				deploy_lane->Run([id, row](hs::control::WorkerContext& ctx) {
					std::string error;
					if (!ctx.connected || !hs::control::deploy::UpdateDeploy(ctx.db, id, row, error)) {
						LogError("Deploy [{}]: hs_deploys row not written ({}): {}", id, row.dump(),
						         ctx.connected ? error : std::string("no database connection"));
					}
				});
			};
			dio.save_step = [deploy_lane](uint64_t id, int seq, const dr::StepRecord& step) {
				deploy_lane->Run([id, seq, step](hs::control::WorkerContext& ctx) {
					std::string error;
					if (!ctx.connected || !hs::control::deploy::SaveStep(ctx.db, id, seq, step, error)) {
						LogError("Deploy [{}]: step {} ({} {}) not written: {}", id, seq, step.phase, step.target,
						         ctx.connected ? error : std::string("no database connection"));
					}
				});
			};
			dio.publish = [&services](uint64_t id, const nlohmann::json& event) {
				hs::control::api::PublishEvent(services, fmt::format("deploy/{}", id), event);
			};
			dio.log = [](bool warning, const std::string& line) {
				if (warning) {
					LogWarning("{}", line);
				}
				else {
					LogInfo("{}", line);
				}
			};
			dio.audit = [&services](const std::string& action, const std::string& result, const std::string& message) {
				hs::audit::Entry e;
				auto*            run = services.deploy ? services.deploy->Last() : nullptr;
				e.source      = "system";
				e.admin_name  = run ? run->Spec().by : std::string();
				e.action      = action;
				e.target_type = "deploy";
				e.target_key  = run ? std::to_string(run->Id()) : std::string();
				e.result      = result;
				e.message     = message.substr(0, 1000);
				services.workers.Run([e](hs::control::WorkerContext& ctx) {
					if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
						LogError("Audit row [{}] not written", e.action);
					}
				});
			};
			deploy_engine    = std::make_unique<dr::Engine>(std::move(dio));
			services.deploy  = deploy_engine.get();
			// a deploy that was running when hs-control stopped goes on from its recorded steps (D5-6b)
			deploy_engine->SetStarting(true);
			services.workers.Then<nlohmann::json>(services.loop, [](hs::control::WorkerContext& ctx) -> nlohmann::json {
				if (!ctx.connected) {
					return nlohmann::json{{"error", "no database connection"}};
				}
				std::string error;
				auto        d = hs::control::deploy::ActiveDeploy(ctx.db, error);
				return error.empty() ? nlohmann::json{{"deploy", d}} : nlohmann::json{{"error", error}};
			}, [e = deploy_engine.get()](nlohmann::json out) {
				e->SetStarting(false);
				if (out.contains("error")) {
					LogError("Deploy: the active deploy was not read ({}): POST deploys refuses until hs-control restarts",
					         out["error"].get<std::string>());
					e->SetStarting(true); // never start a second deploy over one we could not see
					return;
				}
				if (out["deploy"].is_null()) {
					return;
				}
				std::string error;
				const auto  now = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::system_clock::now().time_since_epoch()).count();
				if (!e->ResumeFrom(out["deploy"], now, error)) {
					LogError("Deploy [{}]: cannot go on after the restart: {}", out["deploy"].value("id", uint64_t(0)), error);
				}
			});
		}
		host_links->OnEvent([&services, c = cluster.get(), t = takeovers.get(), hl = host_links.get()](const nlohmann::json& event) {
			hs::control::api::PublishEvent(services, "processes", event); // host hello, loss, zone events (H5-6)
			// S5-20: before the placement forgets the lost host's backups
			t->OnHostEvent(event, hl->Pid(event.value("host", std::string())), SteadyMs());
			c->OnHostEvent(event, static_cast<int64_t>(std::time(nullptr))); // and "cluster" (H5-7)
		});
	}
	hs::control::Delivery delivery(services, control.debug_hold_delivery);
	services.delivery = &delivery;
	// World's own requests (slice N8c): the in-game Server Management window.
	world_link.OnRequest([&services](const std::string& op, const nlohmann::json& body, hs::control::WorldLink::ReplyFn reply) {
		if (op == hs::control::protocol::op::kDeployRequest) {
			hs::control::ingame::ServeDeploy(services, body, std::move(reply));
			return;
		}
		if (op == hs::control::protocol::op::kIngamePolicy) {
			hs::control::ingame::Serve(services, body, std::move(reply));
			return;
		}
		reply(hs::control::protocol::Status::UnknownOp, nlohmann::json{{"op", op}, {"message", "unknown op"}});
	});
	world_link.OnEvent([&delivery, &services, &world_link](const std::string& op, const nlohmann::json& body) {
		namespace op_ = hs::control::protocol::op;
		if (op == op_::kHello) {
			delivery.Kick();
			if (services.cluster) {
				services.cluster->OnWorldHello(); // placement to world (H5-7)
			}
			// what the running releases can all answer (slice D5-6a, hot-patch-ops.md 4.1 rule 3)
			hs::control::api::SendReleaseCaps(services);
		}
		// the WebSocket's world and content.version topics (slice M7)
		if (op == op_::kHello || op == op_::kZonesChanged || op == "disconnected") {
			hs::control::api::PublishEvent(services, "world", hs::control::api::WorldEventData(world_link));
		}
		if (op == op_::kHello || op == op_::kFeedVersion) {
			const auto& st = world_link.GetState();
			hs::control::api::PublishEvent(services, "content.version", nlohmann::json{
				{"set", st.feed_set}, {"version", st.feed_version}, {"on", st.feed_on},
				{"by", op == op_::kHello ? std::string("hello") : body.value("by", std::string())},
			});
		}
	});

	// The sealer's own user (slice D5-9, hot-patch-ops.md 12.6): the game user may only add audit rows once the logs
	// grants are in place. It connects to the logs schema, where its only privileges are.
	hs::control::DbSettings sealer_settings;
	{
		const auto                       file = hs::control::ResolveUnder(server_path, control.sealer_credentials_file);
		hs::db::grants::SealerCredentials creds;
		std::string                      error;
		const auto& logs  = hs::db::Schema(hs::db::Role::Logs);
		const bool  split = !logs.empty() && logs != config->DatabaseDB;
		const bool  found = hs::db::grants::LoadSealerCredentials(file, &creds, &error);
		if (found && !split) {
			// the sealer's grants are on the logs schema only (world database:grants refuses an unsplit server), so on
			// an unsplit server (one never split, or after `world database:split --undo`) it could not seal
			LogWarning("Audit sealer: [{}] ignored: the logs tables are in the player schema, where [{}] has no "
			           "privileges; sealing as the game user (remove the file, or split the server again)", file, creds.user);
		}
		else if (found) {
			sealer_settings = hs::control::DbSettings{
				config->DatabaseHost, creds.user, creds.password, logs, config->DatabasePort
			};
			LogInfo("Audit sealer: connects as [{}] ([{}])", creds.user, file);
		}
		else if (!error.empty()) {
			LogError("Audit sealer: {}; sealing as the game user instead", error);
		}
		else {
			LogWarning("Audit sealer: no [{}]; sealing as the game user, which stops working once hs_audit_log is "
			           "append-only for it (world database:grants, hot-patch-ops.md 12.6)", file);
		}
	}
	hs::control::AuditSealer sealer(workers, auth_service, sealer_settings);

	if (quests_repo->Disabled().empty() && quests_repo->Adopted()) {
		hs::control::api::KickGitExport(services);
	}

	hs::control::http::HttpServer server(router, statics);
	server.SetWebSocketHandler(&ws_gate);
	std::string                   listen_error;
	if (!server.Listen(control.listen, control.port, listen_error)) {
		LogError("{}", listen_error);
		EQEmuLogSys::Instance()->CloseFileLogs();
		return 1;
	}
	LogInfo("Listening on [{}:{}]", control.listen, control.port);

	std::unique_ptr<hs::control::CrashAlertWatcher> crash_alert_watcher;
#ifndef _WIN32
	if (!control.crash_alert_destination_file.empty()) {
		std::filesystem::path log_path(PathManager::Instance()->GetLogPath());
		if (log_path.empty()) log_path = "logs";
		std::filesystem::path log_directory = log_path;
		if (log_directory.is_relative()) log_directory = std::filesystem::path(server_path) / log_directory;
		log_directory = (log_directory / "crash").lexically_normal();
		std::filesystem::path helper_path = std::filesystem::path(server_path) / "utils" / "control" / "crash_alerts.py";
		const auto helper_exists = [](const std::filesystem::path& path) {
			std::error_code ec;
			return std::filesystem::is_regular_file(path, ec) && !ec;
		};
#ifdef HS_CONTROL_SOURCE_DIR
		if (!helper_exists(helper_path)) {
			helper_path = std::filesystem::path(HS_CONTROL_SOURCE_DIR) / "utils" / "control" / "crash_alerts.py";
		}
#endif
#ifdef HS_CONTROL_INSTALL_PREFIX
		if (!helper_exists(helper_path)) {
			helper_path = std::filesystem::path(HS_CONTROL_INSTALL_PREFIX) / "utils" / "control" / "crash_alerts.py";
		}
#endif
		hs::control::CrashAlertWatcherSettings watcher_settings{
			.python = control.python,
			.helper_script = helper_path.string(),
			.crash_directory = log_directory.string(),
			.receipt_database = control.crash_alert_destination_file + ".receipts.db",
			.destination_file = control.crash_alert_destination_file,
		};
		crash_alert_watcher = std::make_unique<hs::control::CrashAlertWatcher>(std::move(watcher_settings));
			if (crash_alert_watcher->Start()) LogInfo("Local crash alert poller supervision is active");
		else LogWarning("Local crash alert watcher could not start; check the helper installation and Python config");
	}
#endif

	std::signal(SIGINT, CatchSignal);
	std::signal(SIGTERM, CatchSignal);
#ifndef _WIN32
	std::signal(SIGPIPE, SIG_IGN); // as world and zone do (Listen sets it too): a peer's reset must not kill us
#endif

	int exit_code = 0;

	EQ::Timer restart_timer(1000, true, [&](EQ::Timer*) {
		if (!g_stop) restarts->Tick(std::time(nullptr));
	});

	EQ::Timer lock_timer(30000, true, [&](EQ::Timer*) {
		switch (lock.Check()) {
			case hs::db::LockResult::Taken:
				break;
			case hs::db::LockResult::Lost: // Lost and Free: not with retake_when_free; handled as held elsewhere to be safe
			case hs::db::LockResult::Free:
			case hs::db::LockResult::HeldElsewhere:
				LogError("The instance lock is held by another hs-control (the database connection was lost): exiting");
				exit_code = 1;
				g_stop    = 1;
				break;
			case hs::db::LockResult::Error:
				LogWarning("Cannot check the instance lock (database unreachable?); trying again in 30 s");
				break;
		}
	});

	// resume.key's 7-day rotation (client-resume.md 5.3): checked at start and every hour, audited.
	auto rotate_resume_key = [&services]() {
		hs::control::api::RotateResumeKeyIfDue(services, static_cast<uint32_t>(std::time(nullptr)));
	};
	rotate_resume_key();
	EQ::Timer resume_key_timer(3600 * 1000, true, [&](EQ::Timer*) { rotate_resume_key(); });

	// placement (H5-7): every 5 s; its own every-minute work inside
	EQ::Timer cluster_timer(5000, true, [&](EQ::Timer*) {
		if (services.cluster) {
			services.cluster->Tick(static_cast<int64_t>(std::time(nullptr)));
		}
	});
	if (services.cluster) {
		services.cluster->Load(static_cast<int64_t>(std::time(nullptr)));
	}
	// crash takeover (S5-20): the decision's lease reads and answers between the events, every 250 ms
	EQ::Timer takeover_timer(250, true, [&](EQ::Timer*) {
		if (services.takeovers) {
			services.takeovers->Tick(SteadyMs());
		}
	});
	// the rolling restart (H5-8): every second
	EQ::Timer roll_timer(1000, true, [&](EQ::Timer*) {
		if (services.roll && (services.roll->Running() || services.roll->Recovering())) {
			services.roll->Tick(std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::system_clock::now().time_since_epoch()).count());
		}
	});

	// the running deploy (D5-6b): every second
	EQ::Timer deploy_timer(1000, true, [&](EQ::Timer*) {
		if (services.deploy) {
			services.deploy->Tick(std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::system_clock::now().time_since_epoch()).count());
		}
	});

	EQ::Timer stop_timer(250, true, [&](EQ::Timer*) {
		if (g_stop) {
			server.Close();
			EQ::EventLoop::Get().Shutdown();
		}
	});

	EQ::EventLoop::Get().Run();

	if (crash_alert_watcher) crash_alert_watcher->Stop();
	LogInfo("hs-control stopped");
	EQEmuLogSys::Instance()->CloseFileLogs();
	return exit_code;
}
