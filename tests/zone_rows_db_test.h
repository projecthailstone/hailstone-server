// Included by definitions_db_test.cpp after its helpers (Check, the fixture database).
// Database checks for hs::content::changes::CheckZoneRows.
#pragma once

#include "common/content_changes.h"

inline void TestZoneRows(DBcore& db)
{
	using namespace hs::content::changes;
	const auto sql = [&](const std::string& statement) {
		Check(db.QueryDatabase(statement).Success(), "zone rows fixture statement");
	};
	// temporary tables shadow the fixture's own zone and spawn2 for this connection only
	sql("CREATE TEMPORARY TABLE zone(id INT PRIMARY KEY, zoneidnumber INT, short_name VARCHAR(32), version INT)");
	sql("CREATE TEMPORARY TABLE spawn2(id INT PRIMARY KEY, zone VARCHAR(32), version INT)");
	sql("INSERT INTO zone VALUES(1,10,'alpha',0),(2,10,'alpha',1),(3,20,'beta',0)");
	sql("INSERT INTO spawn2 VALUES(1,'alpha',1)");

	const auto row = [](const char* zone, const char* name, const char* version) {
		return std::string("{\"short_name\":\"") + name + "\",\"version\":\"" + version + "\",\"zoneidnumber\":\"" + zone +
		       "\"}";
	};
	const auto check = [&](const char* id, Op op, std::optional<std::string> before, std::optional<std::string> after) {
		RowChange c;
		c.table    = "zone";
		c.key      = std::string("{\"id\":\"") + id + "\"}";
		c.op       = op;
		c.base_row = std::move(before);
		c.new_row  = std::move(after);
		return CheckZoneRows(db, {c});
	};
	const auto added = [&](const char* values, const char* id) {
		sql(std::string("INSERT INTO zone VALUES(") + values + ")");
		auto result = check(id, Op::Insert, std::nullopt, std::string("{}"));
		sql(std::string("DELETE FROM zone WHERE id=") + id);
		return result;
	};

	Check(added("4,10,'alpha',2", "4").errors.empty(), "a new version of a zone is accepted");
	Check(added("4,10,'alpha',1", "4").errors.size() == 1, "a version the zone already has is refused");
	Check(added("4,30,'gamma',1", "4").errors.size() == 1, "a version without version 0 is refused");
	Check(added("4,30,'alpha',2", "4").errors.size() == 1, "another zone number for a short name is refused");
	Check(added("4,10,'gamma',2", "4").errors.size() == 1, "another short name for a zone number is refused");
	const auto fresh = added("4,30,'gamma',0", "4");
	Check(fresh.errors.empty() && fresh.warnings.size() == 1, "a new zone is accepted with a warning");

	Check(check("1", Op::Update, row("10", "alpha", "0"), row("10", "alpha", "0")).errors.empty(), "other edits pass");
	Check(check("1", Op::Update, row("10", "alpha", "0"), row("11", "gamma", "3")).errors.size() == 3,
		"number, name and version cannot change");
	Check(check("1", Op::Delete, row("10", "alpha", "0"), std::nullopt).errors.size() == 1, "version 0 stays");
	Check(check("2", Op::Delete, row("10", "alpha", "1"), std::nullopt).errors.size() == 1,
		"a version with spawn points stays");
	sql("DELETE FROM spawn2");
	Check(check("2", Op::Delete, row("10", "alpha", "1"), std::nullopt).errors.empty(), "an unused version can go");

	sql("DROP TEMPORARY TABLE zone");
	sql("DROP TEMPORARY TABLE spawn2");
}
