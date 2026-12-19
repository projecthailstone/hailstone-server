#pragma once

// DDL run by code (docs/server/hot-patch-ops.md 5.4, slice D5-3b): the registry holds every engine statement once,
// each one parses, an ALTER comes after its table's CREATE; EnsureDdl in check mode runs nothing and fails, naming
// them, on a missing table, column or index (a process with database.migrate_at_boot false refuses to boot); in
// create mode it runs the statement; hailstorm.json's database.migrate_at_boot sets the mode.

#include "common/database/db_roles.h"
#include "common/database/engine_ddl.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"
#include "common/quest_data_domain.h"
#include "cppunit/cpptest.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

class EngineDdlTest : public Test::Suite {
public:
	EngineDdlTest()
	{
		TEST_ADD(EngineDdlTest::RegistryTest);
		TEST_ADD(EngineDdlTest::ParseCreateTest);
		TEST_ADD(EngineDdlTest::ParseAlterTest);
		TEST_ADD(EngineDdlTest::ParseRefusedTest);
		TEST_ADD(EngineDdlTest::CheckMissingColumnTest);
		TEST_ADD(EngineDdlTest::CheckMissingTableAndIndexTest);
		TEST_ADD(EngineDdlTest::CheckPassesTest);
		TEST_ADD(EngineDdlTest::CreateRunsTest);
		TEST_ADD(EngineDdlTest::FollowUpTest);
		TEST_ADD(EngineDdlTest::ModeFromConfigTest);
	}

private:
	using Mode = hs::db::DdlMode;

	struct FakeReader : hs::db::SchemaReader {
		std::map<std::string, hs::db::TableState> tables;
		bool                                      fail = false;
		int                                       reads = 0;

		bool Read(const std::string& table, hs::db::TableState* out, std::string* error) override
		{
			++reads;
			if (fail) {
				*error = "no connection";
				return false;
			}
			auto it = tables.find(table);
			*out    = it == tables.end() ? hs::db::TableState{} : it->second;
			return true;
		}
	};

	struct Runs {
		std::vector<std::string> sql;
		bool                     ok = true;
	};
	static bool Run(void* ctx, const std::string& sql, std::string* error)
	{
		auto* r = static_cast<Runs*>(ctx);
		r->sql.push_back(sql);
		if (!r->ok) {
			*error = "Table 'x' is read only";
		}
		return r->ok;
	}

	// statements in `sql`: semicolons outside quotes, plus one for text after the last
	static int Statements(const std::string& sql)
	{
		int  n = 0;
		char quote = 0;
		bool text  = false;
		for (char c : sql) {
			if (quote) {
				quote = c == quote ? 0 : quote;
			}
			else if (c == '\'' || c == '"' || c == '`') {
				quote = c;
				text  = true;
			}
			else if (c == ';') {
				n += text ? 1 : 0;
				text = false;
			}
			else if (c != ' ' && c != '\n') {
				text = true;
			}
		}
		return n + (text ? 1 : 0);
	}

	static hs::db::TableState State(std::set<std::string> columns, std::set<std::string> indexes = {})
	{
		hs::db::TableState s;
		s.exists  = true;
		s.columns = std::move(columns);
		s.indexes = std::move(indexes);
		return s;
	}

	void RegistryTest()
	{
		TEST_ASSERT_EQUALS(Statements("CREATE TABLE a (b int COMMENT 'x;y'); CREATE TABLE c (d int);"), 2);
		const auto& list = hs::db::EngineDdlList();
		// the 33 statements of step 4 (25 CREATE TABLE IF NOT EXISTS, 8 ADD COLUMN IF NOT EXISTS) less the 2 that
		// custom migration 14 runs (hailstone::fellowship::kSeedSql), plus eqemu_logsys's 2 stock tables: 25 CREATE
		// TABLE entries and 3 ALTER entries holding the 8 columns
		TEST_ASSERT_EQUALS(list.size(), (size_t) 28);
		std::set<std::string> names;
		std::set<std::string> created;
		size_t                creates = 0, alter_columns = 0;
		for (const auto& e : list) {
			TEST_ASSERT(names.insert(e.name).second);
			TEST_ASSERT(Statements(e.sql) == 1); // one statement each
			hs::db::DdlShape shape;
			std::string      error;
			TEST_ASSERT_MSG(hs::db::ParseDdl(e.sql, &shape, &error), (e.name + ": " + error).c_str());
			if (shape.create) {
				++creates;
				TEST_ASSERT_EQUALS(shape.table, e.name); // a CREATE is named after its table
				TEST_ASSERT(e.sql.find("IF NOT EXISTS") != std::string::npos);
				created.insert(shape.table);
			}
			else {
				alter_columns += shape.columns.size();
				TEST_ASSERT(e.name.rfind(shape.table + ".", 0) == 0); // table.what
				TEST_ASSERT(created.count(shape.table)); // after its CREATE
			}
			TEST_ASSERT(hs::db::FindEngineDdl(e.name) == &e);
			TEST_ASSERT_EQUALS(hs::db::EngineDdlSql(e.name), e.sql);
		}
		TEST_ASSERT_EQUALS(creates, (size_t) 25);
		TEST_ASSERT_EQUALS(alter_columns, (size_t) 8);
		TEST_ASSERT(hs::db::FindEngineDdl("no_such_table") == nullptr);
		TEST_ASSERT(hs::db::EngineDdlSql("no_such_table").empty());

		// the tables that move to other schemas are where the callers put them; the constants are filled in
		TEST_ASSERT(hs::db::FindEngineDdl(hs::audit::kTable)->target == hs::db::DdlTarget::Content);
		TEST_ASSERT(hs::audit::CreateTableSql().find("CREATE TABLE IF NOT EXISTS `hs_audit_log`") == 0);
		const auto& published = hs::db::EngineDdlSql(hs::quests::data::kPublishedTable);
		TEST_ASSERT(published.find("hooks VARCHAR(1024)") != std::string::npos);
		TEST_ASSERT(hs::db::FindEngineDdl("runtime_data_buckets")->target == hs::db::DdlTarget::Player);
		TEST_ASSERT(hs::db::FindEngineDdl("hailstone_addon_state")->target == hs::db::DdlTarget::Player);
		TEST_ASSERT(hs::db::FindEngineDdl("quest_scripts.columns")->target == hs::db::DdlTarget::Content);
	}

	void ParseCreateTest()
	{
		hs::db::DdlShape s;
		std::string      error;
		TEST_ASSERT(hs::db::ParseDdl(
			"CREATE TABLE IF NOT EXISTS `db`.`T1` (`Id` INT NOT NULL, name VARCHAR(64) NOT NULL DEFAULT 'a,b', "
			"args TEXT NOT NULL CHECK (JSON_VALID(args)), amount DECIMAL(10, 2) NULL, "
			"PRIMARY KEY (`Id`), UNIQUE KEY name (name), KEY `x` (amount, name), "
			"CONSTRAINT c FOREIGN KEY (id) REFERENCES other (id) ON DELETE CASCADE, CHECK (amount > 0)"
			") ENGINE=InnoDB",
			&s, &error
		));
		TEST_ASSERT(s.create);
		TEST_ASSERT_EQUALS(s.table, std::string("t1"));
		TEST_ASSERT(s.columns == (std::vector<std::string>{"id", "name", "args", "amount"}));
		TEST_ASSERT(s.indexes.empty());

		// a column with an inline key, and a stock CREATE without IF NOT EXISTS
		TEST_ASSERT(hs::db::ParseDdl("CREATE TABLE p (addon VARCHAR(32) NOT NULL PRIMARY KEY, n INT)", &s, &error));
		TEST_ASSERT(s.columns == (std::vector<std::string>{"addon", "n"}));
	}

	void ParseAlterTest()
	{
		hs::db::DdlShape s;
		std::string      error;
		TEST_ASSERT(hs::db::ParseDdl(
			"ALTER TABLE quest_scripts ADD COLUMN IF NOT EXISTS attach VARCHAR(255) NULL, "
			"ADD COLUMN IF NOT EXISTS `Attach_Sum` CHAR(32) NULL, ADD handlers TINYINT NULL, "
			"ADD KEY IF NOT EXISTS data_name (data_name), ADD INDEX `By_X` (x)",
			&s, &error
		));
		TEST_ASSERT(!s.create);
		TEST_ASSERT_EQUALS(s.table, std::string("quest_scripts"));
		TEST_ASSERT(s.columns == (std::vector<std::string>{"attach", "attach_sum", "handlers"}));
		TEST_ASSERT(s.indexes == (std::vector<std::string>{"data_name", "by_x"}));
	}

	void ParseRefusedTest()
	{
		hs::db::DdlShape s;
		std::string      error;
		for (const char* sql : {
			"DROP TABLE x",
			"ALTER TABLE x DROP COLUMN y",
			"ALTER TABLE x ADD UNIQUE KEY k (a)",
			"ALTER TABLE x MODIFY a INT",
			"CREATE TABLE x",
			"CREATE TABLE x (PRIMARY KEY (a))",
			"INSERT INTO x VALUES (1)",
			"",
		}) {
			error.clear();
			TEST_ASSERT_MSG(!hs::db::ParseDdl(sql, &s, &error), sql);
			TEST_ASSERT(!error.empty());
		}
	}

	// The slice's unit test: in check mode a missing column fails, nothing runs, and the reason names it. A process
	// with database.migrate_at_boot false stops on that (its caller's "could not be created" path).
	void CheckMissingColumnTest()
	{
		FakeReader r;
		r.tables["hs_content_meta"] = State({"id", "set_id", "version", "applied_at", "applied_by", "build_hash"});
		Runs        runs;
		std::string error;
		TEST_ASSERT(!hs::db::EnsureDdlWith(
			Mode::Check, "hs_content_meta.registry", hs::db::EngineDdlSql("hs_content_meta.registry"), r, &Run,
			&runs, &error
		));
		TEST_ASSERT(runs.sql.empty());
		TEST_ASSERT(error.find("column hs_content_meta.registry_version") != std::string::npos);
		TEST_ASSERT(error.find("applied_by") == std::string::npos);
		TEST_ASSERT(error.find("world database:updates --phase expand") != std::string::npos);
		// the CREATE of the same table only needs its own columns
		TEST_ASSERT(hs::db::EnsureDdlWith(
			Mode::Check, "hs_content_meta", hs::db::EngineDdlSql("hs_content_meta"), r, &Run, &runs, &error
		));
		TEST_ASSERT(runs.sql.empty());
	}

	void CheckMissingTableAndIndexTest()
	{
		FakeReader  r;
		Runs        runs;
		std::string error;
		TEST_ASSERT(!hs::db::EnsureDdlWith(
			Mode::Check, "hs_quest", hs::db::EngineDdlSql("hs_quest"), r, &Run, &runs, &error
		));
		TEST_ASSERT(error.find("table hs_quest ") != std::string::npos);

		r.tables["quest_scripts"] = State({"path", "body", "checksum", "attach", "attach_sum", "handlers", "data_name"});
		TEST_ASSERT(!hs::db::EnsureDdlWith(
			Mode::Check, "quest_scripts.columns", hs::db::EngineDdlSql("quest_scripts.columns"), r, &Run, &runs, &error
		));
		TEST_ASSERT(error.find("index quest_scripts.data_name") != std::string::npos);
		TEST_ASSERT(runs.sql.empty());

		r.fail = true;
		TEST_ASSERT(!hs::db::EnsureDdlWith(
			Mode::Check, "quest_scripts.columns", hs::db::EngineDdlSql("quest_scripts.columns"), r, &Run, &runs, &error
		));
		TEST_ASSERT(error.find("cannot be checked: no connection") != std::string::npos);

		// a statement EnsureDdl cannot read fails in check mode rather than pass unchecked
		r.fail = false;
		TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Check, "odd", "DROP TABLE x", r, &Run, &runs, &error));
		TEST_ASSERT(error.find("cannot be checked") != std::string::npos);
	}

	void CheckPassesTest()
	{
		FakeReader r;
		r.tables["quest_scripts"] =
			State({"path", "body", "checksum", "updated_at", "updated_by", "attach", "attach_sum", "handlers", "data_name",
				"extra"}, {"primary", "data_name"});
		Runs        runs;
		std::string error;
		TEST_ASSERT(hs::db::EnsureDdlWith(
			Mode::Check, "quest_scripts.columns", hs::db::EngineDdlSql("quest_scripts.columns"), r, &Run, &runs, &error
		));
		TEST_ASSERT(hs::db::EnsureDdlWith(
			Mode::Check, "quest_scripts", hs::db::EngineDdlSql("quest_scripts"), r, &Run, &runs, &error
		));
		TEST_ASSERT(runs.sql.empty());
		TEST_ASSERT_EQUALS(r.reads, 2);
	}

	void CreateRunsTest()
	{
		FakeReader  r;
		Runs        runs;
		std::string error;
		const auto& sql = hs::db::EngineDdlSql("hs_change_sets");
		TEST_ASSERT(hs::db::EnsureDdlWith(Mode::Create, "hs_change_sets", sql, r, &Run, &runs, &error));
		TEST_ASSERT_EQUALS(runs.sql.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(runs.sql[0], sql);
		TEST_ASSERT_EQUALS(r.reads, 0); // create mode reads nothing

		runs.ok = false;
		TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Create, "hs_change_sets", sql, r, &Run, &runs, &error));
		TEST_ASSERT(error.find("[hs_change_sets] failed: Table 'x' is read only") != std::string::npos);
	}

	// quest_scripts.columns adds data_name to a table an older build made: in create mode (a stand-alone boot, or
	// world database:updates --phase expand, which runs the registry with each entry's follow-up) it also NULLs every
	// handlers, so each script is scanned again; never when the column was already there or the table is new.
	void FollowUpTest()
	{
		const auto* e = hs::db::FindEngineDdl("quest_scripts.columns");
		TEST_ASSERT(e != nullptr);
		TEST_ASSERT_EQUALS(e->follow_up.column, std::string("data_name"));
		TEST_ASSERT(e->follow_up.sql.find("SET handlers = NULL") != std::string::npos);
		std::string error;
		{
			FakeReader r; // before slice Q6: no data_name
			r.tables["quest_scripts"] =
				State({"path", "body", "checksum", "updated_at", "updated_by", "attach", "attach_sum", "handlers"});
			Runs runs;
			TEST_ASSERT(hs::db::EnsureDdlWith(Mode::Create, e->name, e->sql, r, &Run, &runs, &error, e->follow_up));
			TEST_ASSERT_EQUALS(runs.sql.size(), (size_t) 2);
			TEST_ASSERT_EQUALS(runs.sql[0], e->sql);
			TEST_ASSERT_EQUALS(runs.sql[1], e->follow_up.sql);
			TEST_ASSERT_EQUALS(r.reads, 1);
		}
		{
			FakeReader r; // data_name already there: nothing to rescan
			r.tables["quest_scripts"] = State({"path", "handlers", "data_name"});
			Runs runs;
			TEST_ASSERT(hs::db::EnsureDdlWith(Mode::Create, e->name, e->sql, r, &Run, &runs, &error, e->follow_up));
			TEST_ASSERT_EQUALS(runs.sql.size(), (size_t) 1);
		}
		{
			FakeReader r; // no table yet: no rows to rescan
			Runs       runs;
			TEST_ASSERT(hs::db::EnsureDdlWith(Mode::Create, e->name, e->sql, r, &Run, &runs, &error, e->follow_up));
			TEST_ASSERT_EQUALS(runs.sql.size(), (size_t) 1);
		}
		{
			FakeReader r; // the ALTER fails: no follow-up, and the next run still sees data_name missing
			r.tables["quest_scripts"] = State({"path", "handlers"});
			Runs runs;
			runs.ok = false;
			TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Create, e->name, e->sql, r, &Run, &runs, &error, e->follow_up));
			TEST_ASSERT_EQUALS(runs.sql.size(), (size_t) 1);
		}
		{
			FakeReader r; // the schema cannot be read: nothing runs
			r.fail = true;
			Runs runs;
			TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Create, e->name, e->sql, r, &Run, &runs, &error, e->follow_up));
			TEST_ASSERT(runs.sql.empty());
			TEST_ASSERT(error.find("cannot be read before it runs") != std::string::npos);
		}
		{
			FakeReader r; // check mode never runs it
			r.tables["quest_scripts"] = State({"path", "handlers"});
			Runs runs;
			TEST_ASSERT(!hs::db::EnsureDdlWith(Mode::Check, e->name, e->sql, r, &Run, &runs, &error, e->follow_up));
			TEST_ASSERT(runs.sql.empty());
		}
		// the other entries have none
		for (const auto& d : hs::db::EngineDdlList()) {
			TEST_ASSERT(d.name == e->name || d.follow_up.column.empty());
		}
	}

	struct Config : EQEmuConfig {
		Config() { auto_database_updates = true; }
		void Parse(const std::string& dir) { parse_hailstorm_config(dir); }
	};

	void ModeFromConfigTest()
	{
		namespace fs = std::filesystem;
		const auto        before  = hs::db::GetDdlMode();
		const std::string runtime = hs::db::Schema(hs::db::Role::Runtime); // hailstorm.json also sets the schemas
		const std::string logs    = hs::db::Schema(hs::db::Role::Logs);
		const auto dir    = fs::temp_directory_path() /
			fmt::format("hs_engine_ddl_test_{}", std::chrono::steady_clock::now().time_since_epoch().count());
		fs::create_directories(dir);
		auto write = [&](const std::string& json) {
			std::ofstream f(dir / "hailstorm.json", std::ios::trunc);
			f << json;
		};
		TEST_ASSERT(hs::db::DdlModeFor(true) == Mode::Create);
		TEST_ASSERT(hs::db::DdlModeFor(false) == Mode::Check);
		{
			Config c; // no file: auto_database_updates true, as a stand-alone server today
			c.Parse(dir.string());
			TEST_ASSERT(hs::db::GetDdlMode() == Mode::Create);
		}
		{
			write(R"({"database": {"migrate_at_boot": false}})");
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(hs::db::GetDdlMode() == Mode::Check);
		}
		{
			Config c; // no file, auto_database_updates false: check
			c.auto_database_updates = false;
			fs::remove(dir / "hailstorm.json");
			c.Parse(dir.string());
			TEST_ASSERT(hs::db::GetDdlMode() == Mode::Check);
		}
		{
			write(R"({"database": {"migrate_at_boot": true}})");
			Config c;
			c.auto_database_updates = false;
			c.Parse(dir.string());
			TEST_ASSERT(hs::db::GetDdlMode() == Mode::Create);
		}
		TEST_ASSERT_EQUALS(std::string(hs::db::DdlModeName(Mode::Check)), std::string("check"));
		hs::db::SetDdlMode(before);
		hs::db::Configure(runtime, logs);
		std::error_code ec;
		fs::remove_all(dir, ec);
	}
};
