#pragma once

// Slice W5-5b (docs/server/world-ha.md 6.3, 16): units, Hailstorm:UnitMode 1.
//
// DbUnitTest runs DBcore against a scripted connection (DBcore::SetStatementHookForTest): every statement is recorded
// and the script answers with an error number. It checks the lazy begin, nothing begun for read-only units, nested
// strict and non-strict begin/commit as no-ops (corpse creation's and the fellowship operations' patterns commit
// inside a unit), a rollback failing the unit, DDL refused in a begun unit, CALL and comment-prefixed writes, which
// errors fail a unit, the catch-all and the action units inside it, joining, Touch, an add-on stopped by its budget
// failing the unit, OutsideUnit, and quest time; and the review fixes: a locking read begins the unit, a quest
// reload (quest_scripts DDL) runs outside it, a unit opened inside OutsideUnit is its own, and a failure there does
// not fail the suspended unit.
//
// DbUnitLiveTest does the same against MariaDB, in a table of its own in a test schema. Off unless HS_TEST_DB=1 and
// HS_TEST_DB_SCHEMA name one (utils/cluster/smoke/w5_5b_db_unit.sh makes and drops it); tests/main.cpp adds it only
// then.

#include "common/database.h"
#include "common/database/engine_ddl.h"
#include "common/database/script_store.h"
#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/hs_db_unit.h"
#include "cppunit/cpptest.h"
#include "zone/addon_sandbox.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

extern const EQEmuConfig* Config;

class DbUnitTest : public Test::Suite {
public:
	DbUnitTest()
	{
		TEST_ADD(DbUnitTest::ClassifyTest);
		TEST_ADD(DbUnitTest::LazyBeginTest);
		TEST_ADD(DbUnitTest::ReadOnlyTest);
		TEST_ADD(DbUnitTest::DisabledTest);
		TEST_ADD(DbUnitTest::NestedStrictTest);
		TEST_ADD(DbUnitTest::CorpseAndFellowshipTest);
		TEST_ADD(DbUnitTest::RollbackFailsUnitTest);
		TEST_ADD(DbUnitTest::DdlTest);
		TEST_ADD(DbUnitTest::ErrorsTest);
		TEST_ADD(DbUnitTest::CatchAllTest);
		TEST_ADD(DbUnitTest::JoinTest);
		TEST_ADD(DbUnitTest::StrictOutsideUnitTest);
		TEST_ADD(DbUnitTest::AddonBudgetTest);
		TEST_ADD(DbUnitTest::OutsideUnitTest);
		TEST_ADD(DbUnitTest::QuestTimeTest);
		TEST_ADD(DbUnitTest::SharedHandleTest);
		TEST_ADD(DbUnitTest::LockingReadTest);
		TEST_ADD(DbUnitTest::ScriptStoreLoadTest);
		TEST_ADD(DbUnitTest::OwnUnitInsideOutsideTest);
		TEST_ADD(DbUnitTest::SuspendedFailTest);
	}

private:
	// Statements go to `sent`; one whose text starts with a key of `fail` gets that error number.
	template <class Base>
	struct FakeT : Base {
		std::vector<std::string>                    sent;
		std::vector<std::pair<std::string, uint32>> fail;
		FakeT()
		{
			this->SetStatementHookForTest([this](std::string_view q) -> uint32 {
				sent.emplace_back(q);
				for (const auto& [prefix, e] : fail) {
					if (q.substr(0, prefix.size()) == prefix) {
						return e;
					}
				}
				return 0;
			});
		}
		size_t Count(const std::string& s) const
		{
			size_t n = 0;
			for (const auto& q : sent) {
				n += q == s;
			}
			return n;
		}
		bool Has(const std::string& s) const { return Count(s) > 0; }
		size_t IndexOf(const std::string& prefix) const
		{
			for (size_t i = 0; i < sent.size(); ++i) {
				if (sent[i].compare(0, prefix.size(), prefix) == 0) {
					return i;
				}
			}
			return sent.size();
		}
	};
	using Fake   = FakeT<DBcore>;
	using FakeDb = FakeT<Database>; // for code that takes a Database (ScriptStore::Load)

	using Kind = hs::db::StatementKind;

	static void Reset() { hs::db::Stats() = hs::db::UnitStats{}; }

	void ClassifyTest()
	{
		using hs::db::ClassifyStatement;
		TEST_ASSERT(ClassifyStatement("INSERT INTO a VALUES (1)") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("  update a set b = 1") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("Delete FROM a") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("REPLACE INTO a VALUES (1)") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("CALL p()") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("-- a comment\n  INSERT INTO a VALUES (1)") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("/* hint */ CALL p()") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("# c\n/* d */ -- e\nDELETE FROM a") == Kind::Write);
		TEST_ASSERT(ClassifyStatement("SELECT * FROM a") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("(SELECT 1) UNION (SELECT 2)") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SHOW TABLES") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SET SESSION x = 1") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SELECT 'INSERT'") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("INSERTS") == Kind::Read); // a whole keyword only
		TEST_ASSERT(ClassifyStatement("") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("/* never closed") == Kind::Read);
		for (auto ddl : {"CREATE TABLE a (b INT)", "alter table a add c int", "DROP TABLE a", "TRUNCATE a",
		                 "RENAME TABLE a TO b", "LOCK TABLES a WRITE", "UNLOCK TABLES", "GRANT ALL ON a TO b",
		                 "REVOKE ALL ON a FROM b", "-- x\ncreate index i on a (b)"}) {
			TEST_ASSERT(ClassifyStatement(ddl) == Kind::Ddl);
		}
		TEST_ASSERT(hs::db::IsUnitFatalError(1213));
		TEST_ASSERT(hs::db::IsUnitFatalError(1205));
		TEST_ASSERT(hs::db::IsUnitFatalError(2013));
		TEST_ASSERT(hs::db::IsUnitFatalError(2006));
		// a locking read: FOR UPDATE, FOR SHARE, LOCK IN SHARE MODE, outside quotes and comments
		TEST_ASSERT(ClassifyStatement("SELECT `id` FROM `fellowship` WHERE `id` = 3 FOR UPDATE") == Kind::LockingRead);
		TEST_ASSERT(ClassifyStatement("select a from b for\n  update") == Kind::LockingRead);
		TEST_ASSERT(ClassifyStatement("SELECT a FROM b LOCK IN SHARE MODE") == Kind::LockingRead);
		TEST_ASSERT(ClassifyStatement("SELECT a FROM b FOR SHARE") == Kind::LockingRead);
		TEST_ASSERT(ClassifyStatement("/* x */ (SELECT a FROM b FOR UPDATE)") == Kind::LockingRead);
		TEST_ASSERT(ClassifyStatement("WITH c AS (SELECT 1) SELECT * FROM c FOR UPDATE") == Kind::LockingRead);
		TEST_ASSERT(ClassifyStatement("SELECT 'for update' FROM b") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SELECT `for`, `update` FROM b") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SELECT a FROM b WHERE c = 'it''s' -- for update\n") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SELECT a FROM b /* for update */") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SELECT a FROM b WHERE c = 'x\\' for update'") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("SELECT GET_LOCK('x', 0)") == Kind::Read);
		TEST_ASSERT(ClassifyStatement("UPDATE a SET b = 1") == Kind::Write); // not a locking read
		TEST_ASSERT(!hs::db::IsUnitFatalError(1062)); // a duplicate key undoes that statement only
		TEST_ASSERT(!hs::db::IsUnitFatalError(1064));
	}

	void LazyBeginTest()
	{
		Reset();
		Fake db;
		hs::db::UnitScope u(db, "OP_TradeAcceptClick", 7);
		TEST_ASSERT(u.Owner());
		TEST_ASSERT(hs::db::CurrentUnitDb() == &db);
		TEST_ASSERT(db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1); // reads before the first write run as today
		TEST_ASSERT(db.QueryDatabase("UPDATE inventory SET charges = 1").Success());
		TEST_ASSERT(db.QueryDatabase("DELETE FROM inventory WHERE slot_id = 1").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 4);
		TEST_ASSERT_EQUALS(db.sent[1], std::string("START TRANSACTION"));
		TEST_ASSERT(db.Unit().begun);
		auto o = u.Close();
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT(o.begun && o.committed && !o.failed);
		TEST_ASSERT_EQUALS(o.writes, (uint32) 2);
		TEST_ASSERT_EQUALS(o.participants.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(o.participants[0], (uint32) 7);
		TEST_ASSERT(!db.Unit().open);
		TEST_ASSERT(hs::db::CurrentUnitDb() == nullptr);
		TEST_ASSERT_EQUALS(hs::db::Stats().committed, (uint64) 1);

		// After the unit, statements autocommit as before
		db.sent.clear();
		db.QueryDatabase("INSERT INTO a VALUES (1)");
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1);
	}

	void ReadOnlyTest()
	{
		Reset();
		Fake db;
		{
			hs::db::UnitScope u(db, "OP_Consider", 7);
			db.QueryDatabase("SELECT 1");
			db.QueryDatabase("SHOW TABLES");
		}
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 2);
		TEST_ASSERT(!db.Has("START TRANSACTION"));
		TEST_ASSERT(!db.Has("COMMIT"));
		TEST_ASSERT_EQUALS(hs::db::Stats().opened, (uint64) 1);
		TEST_ASSERT_EQUALS(hs::db::Stats().begun, (uint64) 0);
	}

	void DisabledTest()
	{
		Fake db;
		{
			hs::db::UnitScope u(db, "OP_Trade", 7, hs::db::UnitKind::Action, false); // UnitMode 0
			TEST_ASSERT(!u.Owner());
			db.QueryDatabase("UPDATE a SET b = 1");
		}
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1);
		TEST_ASSERT(!db.Unit().open);
	}

	void NestedStrictTest()
	{
		Fake db;
		hs::db::UnitScope u(db, "OP_ShopPlayerBuy", 7);
		// A strict section before the unit wrote: no statement, success
		TEST_ASSERT(db.TransactionBeginStrict().Success());
		TEST_ASSERT(db.sent.empty());
		db.QueryDatabase("UPDATE character_currency SET platinum = 1");
		db.QueryDatabase("REPLACE INTO inventory VALUES (1)");
		TEST_ASSERT(!db.TransactionStrictFailed());
		TEST_ASSERT(db.TransactionCommitStrict().Success());
		TEST_ASSERT(!db.Has("COMMIT")); // the unit commits, not the section
		// A second section in the same unit
		TEST_ASSERT(db.TransactionBeginStrict().Success());
		db.QueryDatabase("UPDATE merchantlist_temp SET charges = 1");
		TEST_ASSERT(db.TransactionCommitStrict().Success());
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		auto o = u.Close();
		TEST_ASSERT(o.committed);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
		TEST_ASSERT_EQUALS(o.writes, (uint32) 3);
	}

	// zone/corpse.cpp:376-409 and zone/fellowship.cpp's three operations use the non-strict calls; inside a unit
	// they used to fail the strict transaction (world-ha.md 6.3). Now they commit with the unit.
	void CorpseAndFellowshipTest()
	{
		Fake db;
		{
			hs::db::UnitScope u(db, "corpse", 7);
			db.TransactionBegin();
			db.QueryDatabase("INSERT INTO character_corpses VALUES (1)");
			db.QueryDatabase("INSERT INTO character_corpse_items VALUES (1)");
			db.QueryDatabase("DELETE FROM inventory WHERE charid = 7");
			TEST_ASSERT(db.TransactionCommit().Success()); // corpse.cpp:409 inventory_committed
		}
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
		TEST_ASSERT(!db.Has("ROLLBACK"));

		for (int op = 0; op < 3; ++op) { // create, join, leave: begin, writes, commit (rollback if the commit failed)
			db.sent.clear();
			{
				hs::db::UnitScope u(db, "fellowship", 7);
				db.TransactionBegin();
				db.QueryDatabase("INSERT INTO fellowship_members VALUES (1)");
				if (!db.TransactionCommit().Success()) {
					db.TransactionRollback();
				}
			}
			TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
			TEST_ASSERT(!db.Has("ROLLBACK"));
		}
	}

	void RollbackFailsUnitTest()
	{
		Reset();
		Fake db;
		hs::db::UnitScope u(db, "OP_LootItem", 7);
		TEST_ASSERT(db.TransactionBeginStrict().Success());
		db.QueryDatabase("UPDATE inventory SET charges = 1");
		db.TransactionRollbackStrict(); // the code's own section failed: the whole unit goes
		TEST_ASSERT(db.TransactionStrictFailed());
		TEST_ASSERT(db.Unit().failed);
		const auto before = db.sent.size();
		auto r = db.QueryDatabase("INSERT INTO inventory VALUES (2)"); // refused, not sent
		TEST_ASSERT(!r.Success());
		TEST_ASSERT_EQUALS(db.sent.size(), before);
		TEST_ASSERT(db.QueryDatabase("SELECT 1").Success()); // reads still run
		TEST_ASSERT(!db.TransactionCommitStrict().Success());
		TEST_ASSERT(!db.TransactionCommit().Success());
		auto o = u.Close();
		TEST_ASSERT(o.failed && !o.committed);
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		TEST_ASSERT(!db.Has("COMMIT"));
		TEST_ASSERT_EQUALS(hs::db::Stats().failed, (uint64) 1);

		// The non-strict rollback fails it too, even before it began
		Fake db2;
		{
			hs::db::UnitScope u2(db2, "x", 7);
			db2.TransactionRollback();
			TEST_ASSERT(db2.Unit().failed);
			db2.QueryDatabase("INSERT INTO a VALUES (1)");
		}
		TEST_ASSERT(db2.sent.empty()); // nothing begun, nothing written, nothing to roll back
	}

	void DdlTest()
	{
		Reset();
		Fake db;
		{
			hs::db::UnitScope u(db, "OP_GMCommand", 7);
			TEST_ASSERT(db.QueryDatabase("CREATE TABLE IF NOT EXISTS t (a INT)").Success()); // not begun: as today
			TEST_ASSERT(!db.Unit().begun);
			db.QueryDatabase("/* addon */ INSERT INTO t VALUES (1)");
			TEST_ASSERT(db.Unit().begun);
			const auto before = db.sent.size();
			auto r = db.QueryDatabase("CREATE TABLE t2 (a INT)"); // would commit the unit: refused
			TEST_ASSERT(!r.Success());
			TEST_ASSERT_EQUALS(db.sent.size(), before);
			TEST_ASSERT(db.Unit().failed);
			TEST_ASSERT(!db.QueryDatabase("-- x\nDROP TABLE t").Success());
		}
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		TEST_ASSERT(!db.Has("CREATE TABLE t2 (a INT)"));
		TEST_ASSERT_EQUALS(hs::db::Stats().ddl_refused, (uint64) 1);

		// CALL and a comment-prefixed write begin the unit
		Fake db2;
		{
			hs::db::UnitScope u(db2, "x", 0);
			db2.QueryDatabase("-- note\nCALL p()");
			TEST_ASSERT(db2.Unit().begun);
		}
		TEST_ASSERT_EQUALS(db2.sent[0], std::string("START TRANSACTION"));
		TEST_ASSERT_EQUALS(db2.sent.back(), std::string("COMMIT"));
	}

	void ErrorsTest()
	{
		{ // a duplicate key undoes one statement; the unit commits
			Fake db;
			db.fail.push_back({"INSERT INTO dup", 1062});
			{
				hs::db::UnitScope u(db, "x", 7);
				db.QueryDatabase("UPDATE a SET b = 1");
				TEST_ASSERT(!db.QueryDatabase("INSERT INTO dup VALUES (1)").Success());
				TEST_ASSERT(!db.Unit().failed);
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		}
		{ // a deadlock fails it
			Fake db;
			db.fail.push_back({"UPDATE locked", 1213});
			{
				hs::db::UnitScope u(db, "x", 7);
				db.QueryDatabase("UPDATE locked SET b = 1");
				TEST_ASSERT(db.Unit().failed);
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		}
		{ // a lock wait timeout fails it
			Fake db;
			db.fail.push_back({"UPDATE slow", 1205});
			{
				hs::db::UnitScope u(db, "x", 7);
				db.QueryDatabase("INSERT INTO a VALUES (1)");
				db.QueryDatabase("UPDATE slow SET b = 1");
				TEST_ASSERT(db.Unit().failed);
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		}
		{ // inside a strict section any error fails it, as a strict transaction did
			Fake db;
			db.fail.push_back({"INSERT INTO dup", 1062});
			{
				hs::db::UnitScope u(db, "x", 7);
				db.TransactionBeginStrict();
				db.QueryDatabase("INSERT INTO dup VALUES (1)");
				TEST_ASSERT(db.TransactionStrictFailed());
				TEST_ASSERT(!db.TransactionCommitStrict().Success());
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		}
		{ // a lost connection in a begun unit: no retry on a new session, the unit fails
			Fake db;
			db.fail.push_back({"UPDATE gone", 2013});
			{
				hs::db::UnitScope u(db, "x", 7);
				db.QueryDatabase("UPDATE gone SET b = 1");
				TEST_ASSERT(db.Unit().failed);
			}
			TEST_ASSERT_EQUALS(db.Count("UPDATE gone SET b = 1"), (size_t) 1);
			TEST_ASSERT(!db.Has("COMMIT"));
		}
		{ // a failed begin fails the unit and the write is not sent
			Fake db;
			db.fail.push_back({"START TRANSACTION", 2006});
			{
				hs::db::UnitScope u(db, "x", 7);
				TEST_ASSERT(!db.QueryDatabase("UPDATE a SET b = 1").Success());
				TEST_ASSERT(db.Unit().failed);
			}
			TEST_ASSERT(!db.Has("UPDATE a SET b = 1"));
		}
		{ // a failed commit is a failed unit
			Fake db;
			db.fail.push_back({"COMMIT", 1180});
			hs::db::UnitScope u(db, "x", 7);
			db.QueryDatabase("UPDATE a SET b = 1");
			auto o = u.Close();
			TEST_ASSERT(o.failed && !o.committed);
		}
	}

	void CatchAllTest()
	{
		Reset();
		Fake db;
		hs::db::UnitScope tick(db, "tick", 0, hs::db::UnitKind::CatchAll);
		TEST_ASSERT(tick.Owner());
		db.QueryDatabase("UPDATE spawn2 SET x = 1"); // no character: the catch-all
		TEST_ASSERT(hs::db::Touch(9));               // a character write with only the catch-all open: counted
		TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_touches, (uint64) 1);
		{
			hs::db::UnitScope packet(db, "OP_MoveItem", 7); // commits the tick's writes first
			TEST_ASSERT(packet.Owner());
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
			TEST_ASSERT(db.Unit().kind == hs::db::UnitKind::Action);
			TEST_ASSERT(!db.Unit().begun);
			db.QueryDatabase("UPDATE inventory SET slot_id = 2");
			TEST_ASSERT(hs::db::Touch(8)); // a second character joins as a participant
			TEST_ASSERT_EQUALS(db.Unit().participants.size(), (size_t) 2);
		}
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		TEST_ASSERT(db.Unit().open);
		TEST_ASSERT(db.Unit().kind == hs::db::UnitKind::CatchAll); // the tick resumes
		TEST_ASSERT(!db.Unit().begun);
		TEST_ASSERT(hs::db::CurrentUnitDb() == &db);
		db.QueryDatabase("UPDATE spawn2 SET x = 2");
		{
			hs::db::UnitScope quiet(db, "OP_Consider", 7); // a read-only action between: commits the tick's write
			db.QueryDatabase("SELECT 1");
		}
		tick.Close();
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 3);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 3);
		TEST_ASSERT(!db.Unit().open);
		TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_begun, (uint64) 2);
		TEST_ASSERT_EQUALS(hs::db::Stats().committed, (uint64) 1);

		// A failed catch-all is rolled back and counted, nobody is poisoned
		Fake db2;
		db2.fail.push_back({"UPDATE locked", 1213});
		{
			hs::db::UnitScope t2(db2, "tick", 0, hs::db::UnitKind::CatchAll);
			db2.QueryDatabase("UPDATE locked SET x = 1");
		}
		TEST_ASSERT_EQUALS(db2.sent.back(), std::string("ROLLBACK"));
		TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_failed, (uint64) 1);

		// Without any unit, Touch lets the write through and logs nothing
		TEST_ASSERT(hs::db::Touch(9));
		TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_touches, (uint64) 1);

		auto line = hs::db::LogStatsSummary(60);
		TEST_ASSERT(line.find("[units] last 60s") != std::string::npos);
		TEST_ASSERT_EQUALS(hs::db::Stats().opened, (uint64) 0);
	}

	void JoinTest()
	{
		Fake db;
		hs::db::UnitScope outer(db, "OP_TradeAcceptClick", 1);
		db.QueryDatabase("UPDATE a SET b = 1");
		{
			hs::db::UnitScope inner(db, "player event", 2); // an event inside the packet joins its unit
			TEST_ASSERT(!inner.Owner());
			db.QueryDatabase("UPDATE a SET b = 2");
			hs::db::UnitScope again(db, "x", 1);
			TEST_ASSERT(!again.Owner());
		}
		TEST_ASSERT(!db.Has("COMMIT"));
		TEST_ASSERT_EQUALS(db.Unit().participants.size(), (size_t) 2);
		auto o = outer.Close();
		TEST_ASSERT(o.committed);
		TEST_ASSERT_EQUALS(o.writes, (uint32) 2);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);

		// A catch-all inside an action joins it too
		Fake db2;
		hs::db::UnitScope a(db2, "x", 1);
		hs::db::UnitScope t(db2, "tick", 0, hs::db::UnitKind::CatchAll);
		TEST_ASSERT(!t.Owner());
	}

	void StrictOutsideUnitTest()
	{
		Fake db;
		TEST_ASSERT(db.TransactionBeginStrict().Success()); // someone's own strict transaction, no unit
		{
			hs::db::UnitScope u(db, "x", 1);
			TEST_ASSERT(!u.Owner()); // left alone
			db.QueryDatabase("UPDATE a SET b = 1");
		}
		TEST_ASSERT(db.TransactionCommitStrict().Success());
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
	}

	// Addons:AddonCallBudgetMS (zone/addon_sandbox.cpp): a call stopped by its budget fails the unit, so what it
	// wrote before is rolled back.
	void AddonBudgetTest()
	{
		Fake db;
		hs::db::UnitScope u(db, "OP_ItemLinkClick", 7);
		db.QueryDatabase("INSERT INTO addon_table VALUES (1)");
		hs::SandboxLimits limits;
		limits.call_ms = 30;
		hs::AddonSandbox s("slow", std::filesystem::temp_directory_path().string(), limits);
		std::string error;
		TEST_ASSERT(!s.RunString("while true do end", "=test", 0, &error));
		TEST_ASSERT(db.Unit().failed);
		TEST_ASSERT(db.Unit().reason.find("add-on slow") != std::string::npos);
		auto o = u.Close();
		TEST_ASSERT(o.failed);
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
	}

	void OutsideUnitTest()
	{
		Fake db;
		hs::db::UnitScope u(db, "OP_GMCommand", 7);
		db.QueryDatabase("UPDATE a SET b = 1");
		{
			hs::db::OutsideUnit outside; // an add-on's on_load and migrations
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT")); // what the unit wrote commits first
			TEST_ASSERT(db.QueryDatabase("CREATE TABLE IF NOT EXISTS addon_t (a INT)").Success());
			db.QueryDatabase("INSERT INTO addon_t VALUES (1)"); // autocommit, as today
			TEST_ASSERT(!db.Unit().begun);
			hs::db::OutsideUnit nested; // nothing more to do
		}
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		db.QueryDatabase("UPDATE a SET b = 2"); // the unit carries on
		TEST_ASSERT(db.Unit().begun);
		u.Close();
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 2);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 2);
		TEST_ASSERT(db.Has("CREATE TABLE IF NOT EXISTS addon_t (a INT)"));
	}

	void QuestTimeTest()
	{
		Reset();
		Fake db;
		hs::db::UnitScope u(db, "OP_TradeAcceptClick", 7);
		db.QueryDatabase("UPDATE a SET b = 1");
		{
			hs::db::QuestTime q;
			hs::db::QuestTime nested; // only the outermost event counts
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		auto o = u.Close();
		TEST_ASSERT(o.quest_us >= 15000);
		TEST_ASSERT(o.quest_us < 2000000);
		TEST_ASSERT(hs::db::Stats().quest_us_begun >= 15000);
		TEST_ASSERT_EQUALS(hs::db::Stats().quest_us_max_label, std::string("OP_TradeAcceptClick"));

		{ // outside any unit: nothing to count, no harm
			hs::db::QuestTime q;
		}
	}

	// A locking read begins the unit's transaction (review of W5-5b): in autocommit its row lock would be released at
	// once, and two zones changing one fellowship (zone/fellowship.cpp LockFellowshipRow) or taking one shroud
	// monster template would both pass the check.
	void LockingReadTest()
	{
		Fake db;
		{
			hs::db::UnitScope u(db, "OP_FellowshipJoin", 7);
			db.TransactionBegin(); // a no-op in the unit
			TEST_ASSERT(db.QueryDatabase("SELECT `id` FROM `fellowship` WHERE `id` = 3 FOR UPDATE").Success());
			TEST_ASSERT(db.Unit().begun);
			TEST_ASSERT_EQUALS(db.sent[0], std::string("START TRANSACTION")); // before the lock is taken
			TEST_ASSERT_EQUALS(db.Unit().writes, (uint32) 0);                 // not a write
			db.QueryDatabase("DELETE FROM fellowship_members WHERE fellowship_id = 3");
			TEST_ASSERT(db.TransactionCommit().Success());
			TEST_ASSERT(!db.Has("COMMIT")); // the lock is held to the unit's end
		}
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);

		// After a failure a locking read still runs (reads do), and begins nothing
		Fake db2;
		{
			hs::db::UnitScope u(db2, "x", 7);
			db2.TransactionRollback();
			TEST_ASSERT(db2.QueryDatabase("SELECT a FROM b FOR UPDATE").Success());
			TEST_ASSERT(!db2.Unit().begun);
		}
		TEST_ASSERT_EQUALS(db2.sent.size(), (size_t) 1);
	}

	// A quest reload makes and alters quest_scripts (review of W5-5b): it runs outside the unit, so a zone boot's,
	// shutdown's or tick's unit that has written is not failed by the DDL, and its writes commit first.
	void ScriptStoreLoadTest()
	{
		Reset();
		// Create mode, as a zone with database.migrate_at_boot true runs (D5-3b): in check mode nothing is made, and the
		// mode is whatever the config the test process read says
		const auto mode_before = hs::db::GetDdlMode();
		hs::db::SetDdlMode(hs::db::DdlMode::Create);
		FakeDb db;
		{
			hs::db::UnitScope u(db, "world message", 0);
			db.QueryDatabase("DELETE FROM respawn_times WHERE expire_at < 1"); // Zone::Init, then ReloadQuests
			TEST_ASSERT(db.Unit().begun);
			hs::quests::ScriptStore::Instance().Load(db);
			TEST_ASSERT(!db.Unit().failed);
			TEST_ASSERT(db.Unit().open && !db.Unit().suspended);
			const auto create = db.IndexOf("CREATE TABLE IF NOT EXISTS quest_scripts");
			TEST_ASSERT(create < db.sent.size());   // sent, not refused
			TEST_ASSERT(db.IndexOf("COMMIT") < create); // the DELETE committed before the DDL
			db.QueryDatabase("UPDATE spawn2 SET x = 1"); // the unit carries on
			TEST_ASSERT(db.Unit().begun);
		}
		TEST_ASSERT_EQUALS(hs::db::Stats().ddl_refused, (uint64) 0);
		TEST_ASSERT_EQUALS(hs::db::Stats().failed, (uint64) 0);
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		hs::quests::ScriptStore::Instance().SetForTest({}, {}); // the published state named this connection
		hs::db::SetDdlMode(mode_before);
	}

	// Inside OutsideUnit a unit is its own (review of W5-5b): Zone::Shutdown gives each client's final save one, and
	// ~Client commits its final save before it posts the lease release. The suspended unit resumes after.
	void OwnUnitInsideOutsideTest()
	{
		Reset();
		Fake db;
		db.fail.push_back({"UPDATE character_data SET locked", 1205});
		hs::db::UnitScope outer(db, "world message", 0);
		db.QueryDatabase("UPDATE zone_state SET x = 1");
		{
			hs::db::OutsideUnit outside;
			for (uint32 id : {1u, 2u, 3u}) {
				hs::db::UnitScope save(db, "zone shutdown save", id);
				TEST_ASSERT(save.Owner());
				TEST_ASSERT(hs::db::CurrentUnitDb() == &db);
				db.QueryDatabase(id == 2 ? "UPDATE character_data SET locked = 1" : "UPDATE character_data SET a = 1");
				hs::db::Touch(id);
				auto o = save.Close();
				TEST_ASSERT_EQUALS(o.failed, id == 2); // one character's lock wait fails only its own save
				TEST_ASSERT_EQUALS(o.participants.size(), (size_t) 1);
				TEST_ASSERT(db.Unit().open && db.Unit().suspended); // the outer one is back, still suspended
				TEST_ASSERT_EQUALS(db.Unit().label, std::string("world message"));
			}
		}
		TEST_ASSERT(!db.Unit().suspended);
		TEST_ASSERT(!db.Unit().failed);
		db.QueryDatabase("UPDATE zone_state SET x = 2");
		auto o = outer.Close();
		TEST_ASSERT(o.committed);
		TEST_ASSERT_EQUALS(db.Count("ROLLBACK"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 4); // the outer's first segment, saves 1 and 3, its last
		TEST_ASSERT_EQUALS(hs::db::Stats().failed, (uint64) 1);
		TEST_ASSERT(!db.Unit().open);

		// The same inside the tick's catch-all, and with no unit at all
		Fake db2;
		{
			hs::db::UnitScope tick(db2, "tick", 0, hs::db::UnitKind::CatchAll);
			hs::db::OutsideUnit outside;
			{
				hs::db::UnitScope c(db2, "~Client", 9);
				TEST_ASSERT(c.Owner());
				db2.QueryDatabase("UPDATE character_data SET a = 1");
				c.Close();
				TEST_ASSERT_EQUALS(db2.sent.back(), std::string("COMMIT")); // committed before the lease is posted
			}
			TEST_ASSERT(db2.Unit().kind == hs::db::UnitKind::CatchAll);
		}
		TEST_ASSERT(!db2.Unit().open);
		Fake db3;
		{
			hs::db::OutsideUnit outside; // nothing to leave
			hs::db::UnitScope c(db3, "~Client", 9);
			TEST_ASSERT(c.Owner());
		}
		TEST_ASSERT(!db3.Unit().open);
	}

	// A call stopped by its budget inside OutsideUnit (an add-on's on_load on #addon reload) ran outside the unit:
	// it does not fail the suspended unit (review of W5-5b).
	void SuspendedFailTest()
	{
		Fake db;
		hs::db::UnitScope u(db, "OP_GMCommand", 7);
		db.QueryDatabase("UPDATE a SET b = 1");
		{
			hs::db::OutsideUnit outside;
			hs::db::FailCurrentUnit("add-on slow stopped by its budget");
			TEST_ASSERT(!db.Unit().failed);
		}
		TEST_ASSERT(db.QueryDatabase("UPDATE a SET b = 2").Success());
		auto o = u.Close();
		TEST_ASSERT(o.committed && !o.failed);
	}

	// content_db shares the player connection's handle on a one-server setup: it shares the unit too.
	void SharedHandleTest()
	{
		Fake a;
		DBcore b;
		b.SetMySQL(a);
		TEST_ASSERT(&a.Unit() == &b.Unit());
	}
};

class DbUnitLiveTest : public Test::Suite {
public:
	static bool Enabled()
	{
		const char* v      = std::getenv("HS_TEST_DB");
		const char* schema = std::getenv("HS_TEST_DB_SCHEMA");
		if (!v || std::string(v) != "1" || !schema || !*schema || !Config) {
			std::printf("DbUnitLiveTest: skipped (set HS_TEST_DB=1 and HS_TEST_DB_SCHEMA to a test schema; "
			            "utils/cluster/smoke/w5_5b_db_unit.sh does both)\n");
			return false;
		}
		return true;
	}

	DbUnitLiveTest()
	{
		TEST_ADD(DbUnitLiveTest::LiveTest);
		TEST_ADD(DbUnitLiveTest::LockWaitTest);
		TEST_ADD(DbUnitLiveTest::LockingReadLiveTest);
	}

private:
	struct Conn : DBcore {
		bool Connect()
		{
			return Open(Config->DatabaseHost.c_str(), Config->DatabaseUsername.c_str(),
			            Config->DatabasePassword.c_str(), std::getenv("HS_TEST_DB_SCHEMA"), Config->DatabasePort);
		}
		std::string One(const std::string& sql)
		{
			auto r = QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return "<failed>";
			}
			auto row = r.begin();
			return row[0] ? row[0] : "<null>";
		}
	};

	static std::string Table()
	{
#ifndef _WIN32
		return "hs_test_w5_5b_" + std::to_string(getpid());
#else
		return "hs_test_w5_5b";
#endif
	}

	void LiveTest()
	{
		Conn a;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		const auto t = Table();
		TEST_ASSERT(a.QueryDatabase("DROP TABLE IF EXISTS " + t).Success());
		TEST_ASSERT(a.QueryDatabase("CREATE TABLE " + t + " (id INT PRIMARY KEY, v INT) ENGINE=InnoDB").Success());

		{ // read-only: no transaction is open
			hs::db::UnitScope u(a, "read", 1);
			TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t), std::string("0"));
			TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("0"));
		}
		{ // a write begins it; a rollback inside fails the whole unit
			hs::db::UnitScope u(a, "rolled back", 1);
			TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (1, 1)").Success());
			TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("1"));
			a.TransactionBeginStrict();
			a.QueryDatabase("UPDATE " + t + " SET v = 2 WHERE id = 1");
			a.TransactionRollbackStrict();
		}
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t), std::string("0"));
		TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("0"));

		{ // a duplicate key does not fail it; nested strict and non-strict sections commit with it
			hs::db::UnitScope u(a, "committed", 1);
			a.TransactionBegin();
			TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (2, 1)").Success());
			TEST_ASSERT(!a.QueryDatabase("INSERT INTO " + t + " VALUES (2, 1)").Success());
			TEST_ASSERT(a.TransactionCommit().Success());
			TEST_ASSERT(a.TransactionBeginStrict().Success());
			TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (3, 1)").Success());
			TEST_ASSERT(a.TransactionCommitStrict().Success());
			auto o = u.Close();
			TEST_ASSERT(o.committed);
		}
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t), std::string("2"));

		{ // DDL in a begun unit is refused and the unit rolls back
			hs::db::UnitScope u(a, "ddl", 1);
			TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (4, 1)").Success());
			TEST_ASSERT(!a.QueryDatabase("CREATE TABLE " + t + "_x (a INT)").Success());
		}
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id = 4"), std::string("0"));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = DATABASE() AND "
		                         "table_name = '" + t + "_x'"), std::string("0"));

		TEST_ASSERT(a.QueryDatabase("DROP TABLE " + t).Success());
	}

	// The zone preset's 2 s lock wait: a row held by another session fails the unit in about 2 s, not 50.
	void LockWaitTest()
	{
		Conn a, b;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(b.Connect());
		const auto t = Table() + "_l";
		a.QueryDatabase("DROP TABLE IF EXISTS " + t);
		TEST_ASSERT(a.QueryDatabase("CREATE TABLE " + t + " (id INT PRIMARY KEY, v INT) ENGINE=InnoDB").Success());
		TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (1, 1)").Success());

		TEST_ASSERT(b.TransactionBeginStrict().Success());
		TEST_ASSERT(b.QueryDatabase("UPDATE " + t + " SET v = 9 WHERE id = 1").Success()); // b holds the row

		const auto start = std::chrono::steady_clock::now();
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(a, "blocked", 1);
			TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (2, 1)").Success());
			TEST_ASSERT(!a.QueryDatabase("UPDATE " + t + " SET v = 5 WHERE id = 1").Success());
			TEST_ASSERT(a.Unit().failed);
			o = u.Close();
		}
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
			.count();
		TEST_ASSERT(ms >= 1500 && ms < 10000);
		TEST_ASSERT(o.failed);
		b.TransactionRollbackStrict();
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t), std::string("1")); // row 2 rolled back with the unit
		TEST_ASSERT(a.QueryDatabase("DROP TABLE " + t).Success());
	}

	// A locking read in a unit that has not written holds its row lock until the unit ends (review of W5-5b).
	void LockingReadLiveTest()
	{
		Conn a, b;
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(b.Connect());
		const auto t = Table() + "_r";
		a.QueryDatabase("DROP TABLE IF EXISTS " + t);
		TEST_ASSERT(a.QueryDatabase("CREATE TABLE " + t + " (id INT PRIMARY KEY, v INT) ENGINE=InnoDB").Success());
		TEST_ASSERT(a.QueryDatabase("INSERT INTO " + t + " VALUES (1, 1)").Success());
		TEST_ASSERT(b.QueryDatabase("SET SESSION innodb_lock_wait_timeout = 1").Success());
		{
			hs::db::UnitScope u(a, "locking read", 1);
			TEST_ASSERT_EQUALS(a.One("SELECT v FROM " + t + " WHERE id = 1 FOR UPDATE"), std::string("1"));
			TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("1"));
			auto r = b.QueryDatabase("UPDATE " + t + " SET v = 9 WHERE id = 1"); // waits 1 s for a's lock
			TEST_ASSERT(!r.Success());
			TEST_ASSERT_EQUALS(r.ErrorNumber(), (uint32) 1205);
		}
		TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("0"));
		TEST_ASSERT(b.QueryDatabase("UPDATE " + t + " SET v = 9 WHERE id = 1").Success()); // released at the end
		TEST_ASSERT(a.QueryDatabase("DROP TABLE " + t).Success());
	}
};
