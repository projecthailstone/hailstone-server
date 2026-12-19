#pragma once

// Slice D5-9 (docs/server/hot-patch-ops.md 12.2, 12.6, 5.5): the logs schema's grants (common/database/db_grants),
// the engine DDL's fallback for a refused CREATE, the keyless tables' migration, the sealer's credentials and config,
// and the tick p99's histogram. The grants are also checked live, as the restricted users themselves, by
// utils/db/d5_9_audit_grants.sh.

#include "common/database/database_update.h"
#include "common/database/db_grants.h"
#include "common/database/db_roles.h"
#include "common/database/engine_ddl.h"
#include "common/hs_audit.h"
#include "common/latency_histogram.h"
#include "common/version.h"
#include "cppunit/cpptest.h"
#include "hs-control/control_config.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class DbGrantsTest : public Test::Suite {
public:
	DbGrantsTest()
	{
		TEST_ADD(DbGrantsTest::EveryLogsTableHasGrantTest);
		TEST_ADD(DbGrantsTest::AuditOnlyInsertSelectTest);
		TEST_ADD(DbGrantsTest::NoSchemaTest);
		TEST_ADD(DbGrantsTest::AccountTest);
		TEST_ADD(DbGrantsTest::RestrictedUserTest);
		TEST_ADD(DbGrantsTest::CheckFindsHolesTest);
		TEST_ADD(DbGrantsTest::SealerCredentialsTest);
		TEST_ADD(DbGrantsTest::SealerConfigTest);
		TEST_ADD(DbGrantsTest::DeniedCreateChecksTest);
		TEST_ADD(DbGrantsTest::KeylessTablesMigrationTest);
		TEST_ADD(DbGrantsTest::HistogramTest);
		TEST_ADD(DbGrantsTest::AuditInsertColumnsTest);
		TEST_ADD(DbGrantsTest::SealInsertRefusedTest);
		TEST_ADD(DbGrantsTest::ReservedLogsTablesTest);
	}

private:
	static std::vector<std::string> Sql()
	{
		namespace g = hs::db::grants;
		return g::LogsGrantSql("peq_logs", {g::Account("eqemu", "%")}, g::Account(g::kSealerUser, "%"));
	}

	// "`at`, `source`, ...": the game user's INSERT column list on hs_audit_log
	static std::string InsertList()
	{
		std::string out;
		for (const auto& c : hs::db::grants::AuditInsertColumns()) {
			out += (out.empty() ? "`" : ", `") + c + "`";
		}
		return out;
	}

	static bool Has(const std::vector<std::string>& v, const std::string& line)
	{
		return std::find(v.begin(), v.end(), line) != v.end();
	}

	// A test that every kLogs table has a grant (hot-patch-ops.md 15, D5-9): each one but the audit log gets ALL
	// PRIVILEGES, table by table, so stock code and upstream migrations keep working on it after the REVOKE.
	void EveryLogsTableHasGrantTest()
	{
		const auto sql = Sql();
		size_t     n   = 0;
		for (const auto& t : hs::db::RoleTables(hs::db::Role::Logs)) {
			if (t == hs::audit::kTable) {
				continue;
			}
			++n;
			TEST_ASSERT(Has(sql, "GRANT ALL PRIVILEGES ON `peq_logs`.`" + t + "` TO 'eqemu'@'%';"));
		}
		TEST_ASSERT(n >= 18);
		size_t reserved = 0; // granted before they are in kLogs (step5-plan.md 1.6)
		for (const auto& t : hs::db::grants::ReservedLogsTables()) {
			const auto logs = hs::db::RoleTables(hs::db::Role::Logs);
			if (std::find(logs.begin(), logs.end(), t) == logs.end()) {
				++reserved;
			}
		}
		TEST_ASSERT_EQUALS(hs::db::grants::GameTables().size(), n + reserved);
		// the privileged creation comes first, qualified, from the registry's own statement
		TEST_ASSERT(sql.front().rfind("CREATE TABLE IF NOT EXISTS `peq_logs`.`hs_audit_log` (`id` BIGINT", 0) == 0);
		TEST_ASSERT(sql.front().find("`seal_seq` BIGINT UNSIGNED NULL") != std::string::npos);
	}

	// hs_audit_log: the game user ends with SELECT and INSERT on it and no schema-level grant but CREATE; the sealer
	// with SELECT and UPDATE of its two columns. A REVOKE never comes after the grant it would undo.
	void AuditOnlyInsertSelectTest()
	{
		const auto        sql   = Sql();
		const std::string audit = "`peq_logs`.`hs_audit_log`";
		for (const auto& s : sql) {
			if (s.find(".* TO") != std::string::npos) {
				TEST_ASSERT_EQUALS(s, std::string("GRANT CREATE ON `peq_logs`.* TO 'eqemu'@'%';"));
			}
			TEST_ASSERT(s.find("GRANT ALL PRIVILEGES ON " + audit) == std::string::npos);
		}
		auto pos = [&](const std::string& line) {
			return std::find(sql.begin(), sql.end(), line) - sql.begin();
		};
		const auto revoke_schema = pos("REVOKE ALL PRIVILEGES ON `peq_logs`.* FROM 'eqemu'@'%';");
		TEST_ASSERT(revoke_schema < (long) sql.size());
		TEST_ASSERT(pos("GRANT CREATE ON `peq_logs`.* TO 'eqemu'@'%';") < revoke_schema); // the REVOKE always finds one
		TEST_ASSERT_EQUALS(sql[revoke_schema + 1], std::string("GRANT CREATE ON `peq_logs`.* TO 'eqemu'@'%';"));
		const auto game_audit = pos("GRANT SELECT, INSERT (" + InsertList() + ") ON " + audit + " TO 'eqemu'@'%';");
		TEST_ASSERT(game_audit < (long) sql.size());
		TEST_ASSERT(InsertList().find("seal_seq") == std::string::npos && InsertList().find("hash") == std::string::npos);
		for (const auto& s : sql) {
			TEST_ASSERT(s.find("INSERT ON " + audit) == std::string::npos); // never a table-level INSERT on it
		}
		TEST_ASSERT(pos("REVOKE ALL PRIVILEGES ON " + audit + " FROM 'eqemu'@'%';") < game_audit);
		const auto sealer = pos("GRANT SELECT, UPDATE (`seal_seq`, `hash`) ON " + audit + " TO 'hs_sealer'@'%';");
		TEST_ASSERT(sealer < (long) sql.size());
		TEST_ASSERT(pos("REVOKE ALL PRIVILEGES ON " + audit + " FROM 'hs_sealer'@'%';") < sealer);
		TEST_ASSERT_EQUALS(sql.back(), sql[sealer]);
		for (const auto& s : sql) {
			TEST_ASSERT(s.back() == ';');
			TEST_ASSERT(s.find('\n') == std::string::npos); // one statement a line: utils/db/d5_9_grants.sh filters lines
		}
		// without a sealer, nothing for it
		const auto no_sealer = hs::db::grants::LogsGrantSql("peq_logs", {"'eqemu'@'%'"}, "");
		for (const auto& s : no_sealer) {
			TEST_ASSERT(s.find("hs_sealer") == std::string::npos);
		}
	}

	void NoSchemaTest()
	{
		TEST_ASSERT(hs::db::grants::LogsGrantSql("", {"'eqemu'@'%'"}, "'hs_sealer'@'%'").empty());
	}

	void AccountTest()
	{
		namespace g = hs::db::grants;
		TEST_ASSERT_EQUALS(g::Account("eqemu", "%"), std::string("'eqemu'@'%'"));
		TEST_ASSERT_EQUALS(g::Account("eqemu", ""), std::string("'eqemu'@'%'"));
		TEST_ASSERT_EQUALS(g::Account("o'brien", "h"), std::string("'o\\'brien'@'h'"));
		std::string u, h;
		TEST_ASSERT(g::ParseAccount("eqemu@%", &u, &h));
		TEST_ASSERT_EQUALS(u, std::string("eqemu"));
		TEST_ASSERT_EQUALS(h, std::string("%"));
		TEST_ASSERT(g::ParseAccount("eqemu", &u, &h));
		TEST_ASSERT_EQUALS(h, std::string("%"));
		TEST_ASSERT(g::ParseAccount("'eqemu'@'172.18.%'", &u, &h));
		TEST_ASSERT_EQUALS(u, std::string("eqemu"));
		TEST_ASSERT_EQUALS(h, std::string("172.18.%"));
		TEST_ASSERT(g::ParseAccount(" `hs_sealer`@`localhost` ", &u, &h));
		TEST_ASSERT_EQUALS(u, std::string("hs_sealer"));
		TEST_ASSERT_EQUALS(h, std::string("localhost"));
		TEST_ASSERT(!g::ParseAccount("", &u, &h));
		TEST_ASSERT(!g::ParseAccount("@%", &u, &h));
		TEST_ASSERT(!g::ParseAccount("'eqemu@%", &u, &h));
		TEST_ASSERT(!g::ParseAccount("a'b@%", &u, &h));
	}

	// The grant model: today's grant (ALL on the schema) plus the generated statements, applied the way MariaDB applies
	// GRANT and REVOKE ALL (grants add; REVOKE ALL removes that level's privileges, column ones included), gives each
	// user the privileges the checks expect. This is the restricted user as a model; the live run is
	// utils/db/d5_9_audit_grants.sh.
	struct Model {
		std::map<std::string, hs::db::grants::Privileges> users;

		static std::set<std::string> Expand(const std::string& privs)
		{
			if (privs == "ALL PRIVILEGES") {
				return {"SELECT", "INSERT", "UPDATE", "DELETE", "CREATE", "DROP", "REFERENCES", "INDEX", "ALTER",
					"CREATE VIEW", "SHOW VIEW", "TRIGGER", "DELETE HISTORY"};
			}
			std::set<std::string> out;
			size_t                start = 0;
			while (start < privs.size()) {
				auto end = privs.find(", ", start);
				if (end == std::string::npos) end = privs.size();
				out.insert(privs.substr(start, end - start));
				start = end + 2;
			}
			return out;
		}

		bool Apply(const std::string& s)
		{
			const bool grant  = s.rfind("GRANT ", 0) == 0;
			const bool revoke = s.rfind("REVOKE ALL PRIVILEGES ON ", 0) == 0;
			if (!grant && !revoke) {
				return s.rfind("CREATE TABLE IF NOT EXISTS ", 0) == 0;
			}
			const auto on    = s.find(" ON ");
			const auto to    = s.find(grant ? " TO " : " FROM ");
			if (on == std::string::npos || to == std::string::npos) {
				return false;
			}
			std::string privs = grant ? s.substr(6, on - 6) : "";
			std::string obj   = s.substr(on + 4, to - on - 4);
			std::string acct  = s.substr(to + (grant ? 4 : 6));
			acct.pop_back(); // ';'
			auto& p = users[acct];
			std::string column_list;
			if (auto paren = privs.find(" ("); paren != std::string::npos) { // UPDATE (`seal_seq`, `hash`)
				column_list = privs.substr(paren + 2, privs.find(')') - paren - 2);
				privs       = privs.substr(0, paren);
			}
			if (obj == "`peq_logs`.*") {
				if (grant) {
					for (auto& x : Expand(privs)) p.schema.insert(x);
				}
				else {
					p.schema.clear();
				}
				return true;
			}
			const std::string prefix = "`peq_logs`.`";
			if (obj.rfind(prefix, 0) != 0) {
				return false;
			}
			const std::string table = obj.substr(prefix.size(), obj.size() - prefix.size() - 1);
			if (!grant) {
				p.tables.erase(table);
				for (auto it = p.columns.begin(); it != p.columns.end();) {
					it = it->first.rfind(table + ".", 0) == 0 ? p.columns.erase(it) : std::next(it);
				}
				return true;
			}
			// "SELECT, UPDATE (`seal_seq`, `hash`)": the column list belongs to the last privilege
			auto set = Expand(privs);
			if (!column_list.empty()) {
				const auto last = privs.substr(privs.rfind(", ") == std::string::npos ? 0 : privs.rfind(", ") + 2);
				set.erase(last);
				size_t start = 0;
				while (start < column_list.size()) {
					auto end = column_list.find(", ", start);
					if (end == std::string::npos) end = column_list.size();
					auto col = column_list.substr(start, end - start);
					col      = col.substr(1, col.size() - 2); // backticks
					p.columns[table + "." + col].insert(last);
					start = end + 2;
				}
			}
			for (auto& x : set) p.tables[table].insert(x);
			return true;
		}
	};

	void RestrictedUserTest()
	{
		namespace g = hs::db::grants;
		Model m;
		// today: ALL on the logs schema (databases.md "Splitting a server"), and a hand-made wide grant on the audit log
		TEST_ASSERT(m.Apply("GRANT ALL PRIVILEGES ON `peq_logs`.* TO 'eqemu'@'%';"));
		TEST_ASSERT(m.Apply("GRANT ALL PRIVILEGES ON `peq_logs`.`hs_audit_log` TO 'eqemu'@'%';"));
		{
			auto before = m.users["'eqemu'@'%'"];
			before.existing = {"hs_audit_log", "player_event_logs"};
			TEST_ASSERT(!g::CheckGame(before).audit_protected);
		}
		for (const auto& s : Sql()) {
			TEST_ASSERT(m.Apply(s));
		}
		// a second run changes nothing
		const auto once = m.users;
		for (const auto& s : Sql()) {
			TEST_ASSERT(m.Apply(s));
		}
		TEST_ASSERT(once.at("'eqemu'@'%'").tables == m.users.at("'eqemu'@'%'").tables);

		auto game     = m.users["'eqemu'@'%'"];
		game.existing = {"hs_audit_log", "player_event_logs", "bugs"};
		const auto r  = g::CheckGame(game);
		TEST_ASSERT(r.audit_protected);
		TEST_ASSERT(r.problems.empty());
		// insert of the unsealed columns works; insert of the seal columns, update, delete, drop, alter refused
		const auto& audit = game.tables["hs_audit_log"];
		TEST_ASSERT(audit.count("SELECT") && !audit.count("INSERT"));
		for (const auto& c : hs::db::grants::AuditInsertColumns()) {
			TEST_ASSERT(game.columns["hs_audit_log." + c].count("INSERT"));
		}
		TEST_ASSERT(!game.columns.count("hs_audit_log.seal_seq"));
		TEST_ASSERT(!game.columns.count("hs_audit_log.hash"));
		TEST_ASSERT(!game.columns.count("hs_audit_log.id"));
		for (const char* refused : {"UPDATE", "DELETE", "DROP", "ALTER"}) {
			TEST_ASSERT(!audit.count(refused) && !game.schema.count(refused) && !game.global.count(refused));
		}

		auto sealer = m.users["'hs_sealer'@'%'"];
		const auto s = g::CheckSealer(sealer);
		TEST_ASSERT(s.audit_protected);
		TEST_ASSERT(s.problems.empty());
		TEST_ASSERT(sealer.columns["hs_audit_log.seal_seq"].count("UPDATE"));
		TEST_ASSERT(sealer.columns["hs_audit_log.hash"].count("UPDATE"));
		TEST_ASSERT(!sealer.columns.count("hs_audit_log.message"));
		TEST_ASSERT(!sealer.tables["hs_audit_log"].count("UPDATE"));
		TEST_ASSERT(!sealer.tables["hs_audit_log"].count("INSERT"));
	}

	void CheckFindsHolesTest()
	{
		namespace g = hs::db::grants;
		Model m;
		for (const auto& s : Sql()) {
			m.Apply(s);
		}
		const auto good = m.users["'eqemu'@'%'"];
		{
			auto p = good;
			p.schema.insert("UPDATE"); // a schema-level grant made by hand
			const auto r = g::CheckGame(p);
			TEST_ASSERT(!r.audit_protected);
			TEST_ASSERT(!r.problems.empty() && r.problems[0].find("UPDATE") != std::string::npos);
		}
		{
			auto p = good;
			p.global.insert("DELETE");
			TEST_ASSERT(!g::CheckGame(p).audit_protected);
		}
		{
			auto p = good;
			p.columns["hs_audit_log.message"].insert("UPDATE");
			const auto r = g::CheckGame(p);
			TEST_ASSERT(!r.audit_protected);
			TEST_ASSERT(r.problems[0].find("UPDATE (message)") != std::string::npos);
		}
		{
			auto p = good;
			p.tables.erase("player_event_logs"); // a kLogs table added in code, grants not run again
			const auto r = g::CheckGame(p);
			TEST_ASSERT(r.audit_protected);
			TEST_ASSERT_EQUALS(r.problems.size(), (size_t) 1);
			TEST_ASSERT(r.problems[0].find("player_event_logs (kLogs) lacks SELECT, INSERT, UPDATE, DELETE") == 0);
		}
		{
			auto p     = good;
			p.existing = {"stray_table"}; // made in the logs schema, not in kLogs
			const auto r = g::CheckGame(p);
			TEST_ASSERT_EQUALS(r.problems.size(), (size_t) 1);
			TEST_ASSERT(r.problems[0].find("stray_table (in the logs schema, not in kLogs)") == 0);
		}
		{
			auto p = good;
			p.schema.clear();
			const auto r = g::CheckGame(p);
			TEST_ASSERT_EQUALS(r.problems.size(), (size_t) 1);
			TEST_ASSERT(r.problems[0].find("no CREATE") == 0);
		}
		{
			auto p = good;
			p.columns.erase("hs_audit_log.message");
			const auto r = g::CheckGame(p);
			TEST_ASSERT(r.audit_protected);
			TEST_ASSERT_EQUALS(r.problems.size(), (size_t) 1);
			TEST_ASSERT_EQUALS(r.problems[0], std::string("hs_audit_log lacks INSERT (message)"));
		}
		{
			auto p = good;
			p.tables.erase("player_event_logs");
			const auto r = g::CheckGame(p);
			TEST_ASSERT_EQUALS(r.missing_tables.size(), (size_t) 1);
			TEST_ASSERT_EQUALS(r.missing_tables[0], std::string("player_event_logs"));
			TEST_ASSERT(g::CheckGame(good).missing_tables.empty());
		}
		const auto sealer = m.users["'hs_sealer'@'%'"];
		{
			auto p = sealer;
			p.tables["hs_audit_log"].insert("DELETE");
			TEST_ASSERT(!g::CheckSealer(p).audit_protected);
		}
		{
			auto p = sealer;
			p.columns.erase("hs_audit_log.hash");
			const auto r = g::CheckSealer(p);
			TEST_ASSERT(r.audit_protected);
			TEST_ASSERT_EQUALS(r.problems.size(), (size_t) 1);
			TEST_ASSERT(r.problems[0].find("UPDATE (hash)") != std::string::npos);
		}
	}

	void SealerCredentialsTest()
	{
		namespace g = hs::db::grants;
		g::SealerCredentials c;
		std::string          error;
		TEST_ASSERT(g::ParseSealerCredentials("{\"user\": \"hs_sealer\", \"password\": \"pw\"}", &c, &error));
		TEST_ASSERT_EQUALS(c.user, std::string("hs_sealer"));
		TEST_ASSERT_EQUALS(c.password, std::string("pw"));
		TEST_ASSERT(!g::ParseSealerCredentials("{\"user\": \"hs_sealer\"}", &c, &error));
		TEST_ASSERT(error.find("password") != std::string::npos);
		TEST_ASSERT(!g::ParseSealerCredentials("{\"user\": \"\", \"password\": \"x\"}", &c, &error));
		TEST_ASSERT(!g::ParseSealerCredentials("not json", &c, &error));
		TEST_ASSERT(!g::ParseSealerCredentials("[1]", &c, &error));
		// a missing file is not an error: the sealer uses the game user
		TEST_ASSERT(!g::LoadSealerCredentials("/nonexistent/hs-sealer-test.json", &c, &error));
		TEST_ASSERT(error.empty());
	}

	void SealerConfigTest()
	{
		using namespace hs::control;
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("", c, p);
			TEST_ASSERT_EQUALS(c.sealer_credentials_file, std::string("hs-control/sealer.json"));
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("{\"control\": {\"sealer_credentials_file\": \"/etc/hs/sealer.json\"}}", c, p);
			TEST_ASSERT(p.errors.empty() && p.warnings.empty());
			TEST_ASSERT_EQUALS(c.sealer_credentials_file, std::string("/etc/hs/sealer.json"));
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("{\"control\": {\"sealer_credentials_file\": \"\"}}", c, p);
			TEST_ASSERT_EQUALS(p.errors.size(), (size_t) 1);
		}
	}

	// The game user can no longer CREATE hs_audit_log (no CREATE on the schema, or the content user without it): the
	// registry statement is refused for lack of privilege and EnsureDdl checks the table instead.
	struct Reader : hs::db::SchemaReader {
		std::map<std::string, hs::db::TableState> tables;
		bool Read(const std::string& table, hs::db::TableState* out, std::string*) override
		{
			auto it = tables.find(table);
			*out    = it == tables.end() ? hs::db::TableState{} : it->second;
			return true;
		}
	};
	static bool Denied(void*, const std::string&, std::string* error)
	{
		*error = "CREATE command denied to user 'eqemu'@'172.18.0.3' for table `peq_logs`.`hs_audit_log`";
		return false;
	}
	static bool Broken(void*, const std::string&, std::string* error)
	{
		*error = "Table 'x' is read only";
		return false;
	}

	void DeniedCreateChecksTest()
	{
		using Mode = hs::db::DdlMode;
		TEST_ASSERT(hs::db::IsPrivilegeDenied("CREATE command denied to user 'a'@'b' for table `t`"));
		TEST_ASSERT(hs::db::IsPrivilegeDenied("Access denied for user 'a'@'%' to database 'peq_logs'"));
		TEST_ASSERT(!hs::db::IsPrivilegeDenied("Table 'x' is read only"));

		const auto& sql = hs::db::EngineDdlSql(hs::audit::kTable);
		hs::db::DdlShape shape;
		std::string      error;
		TEST_ASSERT(hs::db::ParseDdl(sql, &shape, &error));
		Reader present;
		hs::db::TableState st;
		st.exists = true;
		st.columns.insert(shape.columns.begin(), shape.columns.end());
		present.tables[hs::audit::kTable] = st;
		TEST_ASSERT(hs::db::EnsureDdlWith(Mode::Create, hs::audit::kTable, sql, present, &Denied, nullptr, &error));

		Reader missing;
		TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Create, hs::audit::kTable, sql, missing, &Denied, nullptr, &error));
		TEST_ASSERT(error.find("refused (CREATE command denied") != std::string::npos);
		TEST_ASSERT(error.find("table hs_audit_log") != std::string::npos);

		// another failure is still a failure, even with the table there
		TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Create, hs::audit::kTable, sql, present, &Broken, nullptr, &error));
		TEST_ASSERT(error.find("failed: Table 'x' is read only") != std::string::npos);
	}

	void KeylessTablesMigrationTest()
	{
		int top = 0;
		std::map<std::string, const ManifestEntry*> found;
		for (const auto& e : manifest_entries_custom) {
			top = std::max(top, e.version);
			if (e.description.find("keyless_tables_primary_key_") != std::string::npos) {
				found[e.description.substr(e.description.rfind("primary_key_") + 12)] = &e;
			}
		}
		TEST_ASSERT(top == CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT_EQUALS(found.size(), (size_t) 6);
		for (const char* t : {"trader_audit", "raid_leaders", "db_version", "eqtime", "profanity_list",
			"inventory_versions"}) {
			const auto it = found.find(t);
			TEST_ASSERT(it != found.end());
			if (it == found.end()) {
				continue;
			}
			const auto& e = *it->second;
			TEST_ASSERT(e.phase == MigrationPhase::Expand);
			TEST_ASSERT(!e.content_schema_update);
			TEST_ASSERT_EQUALS(e.condition, std::string("not_empty"));
			// one table per entry, its own check: a table already keyed, or gone, is skipped and fails nothing else
			const std::string line = std::string("ALTER TABLE IF EXISTS `") + t +
				"` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, "
				"LOCK=SHARED;";
			TEST_ASSERT(e.sql.find(line) != std::string::npos);
			TEST_ASSERT(e.sql.find("ALTER TABLE") == e.sql.rfind("ALTER TABLE"));
			TEST_ASSERT(e.sql.find("ALGORITHM") == std::string::npos); // a MyISAM table (stock eqtime) needs COPY
			TEST_ASSERT(e.check.find(std::string("TABLE_NAME = '") + t + "'") != std::string::npos);
			TEST_ASSERT(e.check.find("INDEX_NAME = 'PRIMARY'") != std::string::npos);
			TEST_ASSERT(e.check.find(" IN (") == std::string::npos);
			TEST_ASSERT(hs::db::TableRole(t) == hs::db::Role::Player);
		}
	}

	void HistogramTest()
	{
		LatencyHistogram h;
		TEST_ASSERT_EQUALS(h.Percentile(0.99), 0.0);
		for (uint64_t v = 0; v < 70000; ++v) {
			const auto i = LatencyHistogram::Index(v);
			TEST_ASSERT(i < LatencyHistogram::kBuckets);
			TEST_ASSERT(LatencyHistogram::UpperBound(i) >= v);
			TEST_ASSERT(v < 16 || LatencyHistogram::UpperBound(i) <= v + v / 16);
			if (v > 0) {
				TEST_ASSERT(i >= LatencyHistogram::Index(v - 1));
			}
		}
		TEST_ASSERT_EQUALS(LatencyHistogram::Index(uint64_t(1) << 50), LatencyHistogram::kBuckets - 1);
		// 990 ticks of 100 us, 10 of 5000 us: p99 is 100's bucket, p99.9 the slow ones
		for (int i = 0; i < 990; ++i) h.Add(100.4);
		for (int i = 0; i < 10; ++i) h.Add(5000);
		TEST_ASSERT_EQUALS(h.Count(), (uint64_t) 1000);
		TEST_ASSERT(h.Percentile(0.99) >= 100 && h.Percentile(0.99) <= 107);
		TEST_ASSERT(h.Percentile(0.999) >= 5000 && h.Percentile(0.999) <= 5000 * 17 / 16);
		TEST_ASSERT_EQUALS(h.Percentile(0.0), h.Percentile(0.5));
		h.Reset();
		TEST_ASSERT_EQUALS(h.Count(), (uint64_t) 0);
		h.Add(-3);
		TEST_ASSERT_EQUALS(h.Percentile(1.0), 0.0);
	}

	// The game user's INSERT columns are the registry's hs_audit_log columns but `id`, seal_seq and hash: a column
	// added to the table and not here could not be written; seal_seq or hash here would let it forge a seal.
	void AuditInsertColumnsTest()
	{
		const std::string ddl = hs::db::EngineDdlSql(hs::audit::kTable);
		std::vector<std::string> cols; // "(`name` TYPE" or ", `name` TYPE": a column definition, not a key's list
		for (size_t i = ddl.find('('); i != std::string::npos && i < ddl.size(); i = ddl.find(", `", i + 1)) {
			const size_t open = ddl.find('`', i);
			const size_t close = ddl.find('`', open + 1);
			if (open == std::string::npos || close == std::string::npos || close + 2 > ddl.size()) {
				break;
			}
			if (ddl[close + 1] == ' ' && std::isupper(static_cast<unsigned char>(ddl[close + 2]))) {
				cols.push_back(ddl.substr(open + 1, close - open - 1));
			}
		}
		TEST_ASSERT_EQUALS(cols.size(), (size_t) 18);
		std::vector<std::string> want = {"id"};
		for (const auto& c : hs::db::grants::AuditInsertColumns()) {
			want.push_back(c);
		}
		want.push_back("seal_seq");
		want.push_back("hash");
		TEST_ASSERT(cols == want);
	}

	// Finding of the D5-9 review: a table-level INSERT (or an INSERT of a seal column) lets the game user write its own
	// seal_seq and hash, so --check calls it not append-only; the sealer may not insert at all.
	void SealInsertRefusedTest()
	{
		namespace g = hs::db::grants;
		Model m;
		for (const auto& s : Sql()) {
			m.Apply(s);
		}
		const auto good = m.users["'eqemu'@'%'"];
		{
			auto p = good;
			p.tables["hs_audit_log"].insert("INSERT"); // the grant D5-9 first shipped
			const auto r = g::CheckGame(p);
			TEST_ASSERT(!r.audit_protected);
			TEST_ASSERT(r.problems[0].find("INSERT (every column, seal_seq and hash included)") != std::string::npos);
		}
		for (const char* col : {"seal_seq", "hash"}) {
			auto p = good;
			p.columns[std::string("hs_audit_log.") + col].insert("INSERT");
			const auto r = g::CheckGame(p);
			TEST_ASSERT(!r.audit_protected);
			TEST_ASSERT(r.problems[0].find(std::string("INSERT (") + col + ")") != std::string::npos);
		}
		{
			auto p = good;
			p.schema.insert("INSERT");
			TEST_ASSERT(!g::CheckGame(p).audit_protected);
		}
		const auto sealer = m.users["'hs_sealer'@'%'"];
		{
			auto p = sealer;
			p.tables["hs_audit_log"].insert("INSERT");
			TEST_ASSERT(!g::CheckSealer(p).audit_protected);
		}
		{
			auto p = sealer;
			p.columns["hs_audit_log.message"].insert("INSERT");
			const auto r = g::CheckSealer(p);
			TEST_ASSERT(!r.audit_protected);
			TEST_ASSERT(r.problems[0].find("INSERT (message)") != std::string::npos);
		}
	}

	// The logs tables later step 5 slices add (step5-plan.md 1.6) are granted before they exist, so the build that
	// adds one works before the grants are run again.
	void ReservedLogsTablesTest()
	{
		namespace g = hs::db::grants;
		const auto sql = Sql();
		TEST_ASSERT_EQUALS(g::ReservedLogsTables().size(), (size_t) 3);
		for (const auto& t : g::ReservedLogsTables()) {
			TEST_ASSERT(t != hs::audit::kTable);
			TEST_ASSERT(Has(sql, "GRANT ALL PRIVILEGES ON `peq_logs`.`" + t + "` TO 'eqemu'@'%';"));
			const auto game = g::GameTables();
			TEST_ASSERT(std::find(game.begin(), game.end(), t) != game.end());
			// no other role claims the name
			TEST_ASSERT(hs::db::TableRole(t) == hs::db::Role::Player || hs::db::TableRole(t) == hs::db::Role::Logs);
		}
	}
};
