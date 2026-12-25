#include "world/world_server_cli.h"

#include "common/database.h"
#include "common/database/content_reads.h"
#include "common/database/db_grants.h"
#include "common/eqemu_config.h"
#include "common/path_manager.h"
#include "world/worlddb.h"

#include <filesystem>
#include <iostream>

// world database:content-reader [--account user@host]
//   prints the administrator's SQL for the content reader (hot-patch-ops.md 12.7, slice D5-13): SELECT on each
//   content table (hs::db::content_reads::ReaderTables()) that exists in the content schema, and nothing else. Nothing
//   runs: utils/db/d5_13_content_user.sh pipes it into mariadb as root. Default account hs_content_ro@%.
// world database:content-reader --check [--credentials FILE]
//   connects as the content reader (default: hailstorm.json database.content_reads.credentials_file, else
//   content-reads.json under the server folder) and checks that it reads a content table and is refused a player
//   table. Exits 1 on a problem, 2 when it cannot check.
void WorldserverCLI::DatabaseContentReader(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	namespace cr = hs::db::content_reads;
	namespace g  = hs::db::grants;

	description = "Prints the content reader's grants (content tables only), or --check checks the user (hot-patch-ops.md 12.7)";

	std::vector<std::string> options = {"--account", "--check", "--credentials"};
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto        c      = EQEmuConfig::get();
	const bool        own    = !c->ContentDbHost.empty();
	const std::string schema = own ? c->ContentDbName : c->DatabaseDB;

	if (cmd[{"--check"}]) {
		std::string file = cmd("--credentials").str();
		if (file.empty()) {
			cr::Settings             s;
			std::vector<std::string> problems;
			cr::ParseSettings(c->HailstormContentReads, s, problems);
			std::filesystem::path p(s.credentials_file);
			if (p.is_relative()) {
				p = std::filesystem::path(PathManager::Instance()->GetServerPath()) / p;
			}
			file = p.string();
		}
		cr::Credentials creds;
		std::string     error;
		if (!cr::LoadCredentials(file, creds, error)) {
			std::cerr << "database:content-reader: " << (error.empty() ? "[" + file + "] does not exist" : error) << std::endl;
			std::exit(2);
		}
		const std::string host = creds.host.empty() ? (own ? c->ContentDbHost : c->DatabaseHost) : creds.host;
		const uint32      port = creds.port ? creds.port : (own ? c->ContentDbPort : c->DatabasePort);
		const std::string db   = creds.database.empty() ? schema : creds.database;
		Database          reader;
		if (!reader.Connect(host, creds.user, creds.password, db, port, "content-reader-check")) {
			std::cerr << "database:content-reader: cannot connect as [" << creds.user << "] to " << host << ":" << port
			          << std::endl;
			std::exit(2);
		}
		int  rc    = 0;
		auto check = [&](const std::string& sql, bool want_ok) {
			auto       r  = reader.QueryDatabase(sql);
			const bool ok = r.Success();
			const bool refused = !ok && cr::IsRefusal(r.ErrorNumber());
			const bool pass = want_ok ? ok : refused;
			std::cout << (pass ? "PASS " : "FAIL ") << sql << ": "
			          << (ok ? "read" : (refused ? "refused" : "error " + std::string(r.ErrorMessage()))) << std::endl;
			if (!pass) {
				rc = 1;
			}
		};
		check("SELECT 1 FROM `zone` LIMIT 1", true);
		check("SELECT 1 FROM `npc_types` LIMIT 1", true);
		// An unqualified probe on a split installation would only test for a missing table.
		std::string player = c->DatabaseDB;
		for (size_t pos = 0; (pos = player.find('`', pos)) != std::string::npos; pos += 2) {
			player.insert(pos, 1, '`');
		}
		check("SELECT 1 FROM `" + player + "`.`account` LIMIT 1", false);
		check("SELECT 1 FROM `" + player + "`.`character_data` LIMIT 1", false);
		check("SELECT @@global.read_only", true); // a replica should say 1; the primary 0 (informational)
		std::cout << "content reader " << creds.user << "@" << host << ":" << port << "/" << db << ": "
		          << (rc ? "problems" : "ok") << std::endl;
		std::exit(rc);
	}

	std::string user = "hs_content_ro", host = "%";
	if (const std::string a = cmd("--account").str(); !a.empty() && !g::ParseAccount(a, &user, &host)) {
		std::cerr << "database:content-reader: [" << a << "] is not an account (user@host)" << std::endl;
		std::exit(2);
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = '{}'", database.Escape(schema)
	));
	if (!r.Success()) {
		std::cerr << "database:content-reader: cannot list the tables of [" << schema << "]: " << r.ErrorMessage() << std::endl;
		std::exit(2);
	}
	std::vector<std::string> existing;
	for (auto row : r) {
		if (row[0]) {
			existing.emplace_back(row[0]);
		}
	}
	std::cout << "-- world database:content-reader (hot-patch-ops.md 12.7): run as a database administrator" << std::endl;
	for (const auto& line : cr::ReaderGrantSql(g::Account(user, host), schema, existing)) {
		std::cout << line << std::endl;
	}
}
