#pragma once

// The four databases' table roles and the SQL qualifier (common/database/db_roles.h).

#include "common/database/db_roles.h"
#include "cppunit/cpptest.h"

#include <string>

class DbRolesTest : public Test::Suite {
public:
	DbRolesTest()
	{
		TEST_ADD(DbRolesTest::RolesTest);
		TEST_ADD(DbRolesTest::NotSplitTest);
		TEST_ADD(DbRolesTest::QualifyTest);
		TEST_ADD(DbRolesTest::LeftAloneTest);
	}

	~DbRolesTest() override { hs::db::Configure("", ""); }

private:
	static std::string Q(const std::string& sql)
	{
		std::string out;
		return hs::db::QualifyTables(sql, out) ? out : sql;
	}

	void RolesTest()
	{
		TEST_ASSERT(hs::db::TableRole("respawn_times") == hs::db::Role::Runtime);
		TEST_ASSERT(hs::db::TableRole("instance_list_player") == hs::db::Role::Runtime);
		TEST_ASSERT(hs::db::TableRole("player_event_logs") == hs::db::Role::Logs);
		TEST_ASSERT(hs::db::TableRole("petitions") == hs::db::Role::Logs);
		TEST_ASSERT(hs::db::TableRole("hs_event_summaries") == hs::db::Role::Logs); // D5-14 (step5-plan.md 1.6)
		TEST_ASSERT(hs::db::TableRole("hs_process_events") == hs::db::Role::Logs); // H5-6 (step5-plan.md 1.6)
		TEST_ASSERT(hs::db::TableRole("hs_zone_incidents") == hs::db::Role::Logs);
		TEST_ASSERT(hs::db::TableRole("hs_zone_hosts") == hs::db::Role::Runtime); // H5-7 (step5-plan.md 1.6)
		TEST_ASSERT(hs::db::TableRole("hs_zone_placement") == hs::db::Role::Runtime); // H5-7
		TEST_ASSERT(hs::db::TableRole("hs_reload_generations") == hs::db::Role::Runtime); // D5-8 (step5-plan.md 1.6)
		// Items, money and progress stay with the player.
		TEST_ASSERT(hs::db::TableRole("character_data") == hs::db::Role::Player);
		TEST_ASSERT(hs::db::TableRole("object_contents") == hs::db::Role::Player);
		TEST_ASSERT(hs::db::TableRole("zone_flags") == hs::db::Role::Player);
		TEST_ASSERT(hs::db::TableRole("trader") == hs::db::Role::Player);
	}

	void NotSplitTest()
	{
		hs::db::Configure("", "");
		std::string out;
		TEST_ASSERT(!hs::db::Split());
		TEST_ASSERT(!hs::db::QualifyTables("SELECT * FROM respawn_times", out));
		TEST_ASSERT_EQUALS(hs::db::Table("respawn_times"), std::string("respawn_times"));
	}

	void QualifyTest()
	{
		hs::db::Configure("peq_runtime", "peq_logs");
		TEST_ASSERT_EQUALS(hs::db::Table("respawn_times"), std::string("`peq_runtime`.`respawn_times`"));
		TEST_ASSERT_EQUALS(hs::db::Table("character_data"), std::string("character_data"));
		TEST_ASSERT_EQUALS(Q("SELECT start, duration FROM respawn_times WHERE id = 5"),
		                   std::string("SELECT start, duration FROM `peq_runtime`.`respawn_times` WHERE id = 5"));
		TEST_ASSERT_EQUALS(Q("INSERT INTO `player_event_logs` (a) VALUES (1)"),
		                   std::string("INSERT INTO `peq_logs`.`player_event_logs` (a) VALUES (1)"));
		// A comma list, a join with a player table, and column references by the table's own name.
		TEST_ASSERT_EQUALS(
			Q("SELECT instance_list.id FROM instance_list, instance_list_player, character_data WHERE "
			  "instance_list.id = instance_list_player.id"),
			std::string("SELECT instance_list.id FROM `peq_runtime`.`instance_list`, `peq_runtime`.`instance_list_player`, "
			            "character_data WHERE instance_list.id = instance_list_player.id"));
		// Multi-table delete: the target names the table too.
		TEST_ASSERT_EQUALS(Q("DELETE dynamic_zone_members FROM dynamic_zone_members INNER JOIN dynamic_zones ON "
		                     "dynamic_zone_members.dynamic_zone_id = dynamic_zones.id"),
		                   std::string("DELETE `peq_runtime`.`dynamic_zone_members` FROM `peq_runtime`.`dynamic_zone_members` "
		                               "INNER JOIN `peq_runtime`.`dynamic_zones` ON "
		                               "dynamic_zone_members.dynamic_zone_id = dynamic_zones.id"));
		// A subquery's alias or an AS alias with a table's name is not the table.
		TEST_ASSERT_EQUALS(Q("SELECT 1 FROM dynamic_zones LEFT JOIN (SELECT dynamic_zone_id FROM dynamic_zone_members) "
		                     "dynamic_zone_members ON dynamic_zone_members.dynamic_zone_id = dynamic_zones.id"),
		                   std::string("SELECT 1 FROM `peq_runtime`.`dynamic_zones` LEFT JOIN (SELECT dynamic_zone_id FROM "
		                               "`peq_runtime`.`dynamic_zone_members`) dynamic_zone_members ON "
		                               "dynamic_zone_members.dynamic_zone_id = dynamic_zones.id"));
		TEST_ASSERT_EQUALS(Q("SELECT COUNT(*) AS reports FROM character_data"),
		                   std::string("SELECT COUNT(*) AS reports FROM character_data"));
		// Upper case is still the table.
		TEST_ASSERT_EQUALS(Q("UPDATE PETITIONS SET x = 1"), std::string("UPDATE `peq_logs`.`petitions` SET x = 1"));
	}

	void LeftAloneTest()
	{
		hs::db::Configure("peq_runtime", "");
		std::string out;
		// Names inside string literals and comments, already-qualified names, and longer words.
		TEST_ASSERT(!hs::db::QualifyTables("SHOW TABLES LIKE 'respawn_times'", out));
		TEST_ASSERT(!hs::db::QualifyTables("SELECT 1 FROM `peq_runtime`.`respawn_times`", out));
		TEST_ASSERT(!hs::db::QualifyTables("SELECT 1 FROM peq.respawn_times_old", out));
		TEST_ASSERT(!hs::db::QualifyTables("SELECT 1 -- respawn_times\nFROM character_data", out));
		TEST_ASSERT(!hs::db::QualifyTables("SELECT \"it's respawn_times\" FROM character_data", out));
		// A logs table with no logs schema stays bare.
		TEST_ASSERT(!hs::db::QualifyTables("SELECT * FROM petitions", out));
		hs::db::Configure("", "");
	}
};
