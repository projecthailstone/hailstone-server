#pragma once

// Slice W5-1a (docs/server/world-ha.md 3.3, 16): hs::db::NamedLock against a scripted connection. Taken, held
// elsewhere, a failed query, and the case world depends on: after a reconnect the lock is free, which is Lost when
// retake_when_free is off (world) and is taken again when it is on (hs-control). Also the DBcore option presets
// (world-ha.md 13) and the hs_holders migration (custom manifest).

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/dbcore.h"
#include "common/hs_named_lock.h"
#include "common/version.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <deque>
#include <optional>
#include <string>
#include <vector>

// Defined in common/database/database_update.cpp (from database_update_manifest_custom.h, which defines it and so
// is included in one place only).
extern std::vector<ManifestEntry> manifest_entries_custom;

class HsNamedLockTest : public Test::Suite {
public:
	HsNamedLockTest()
	{
		TEST_ADD(HsNamedLockTest::InterpretTest);
		TEST_ADD(HsNamedLockTest::TakeTest);
		TEST_ADD(HsNamedLockTest::CheckRetakeOffTest);
		TEST_ADD(HsNamedLockTest::CheckRetakeOnTest);
		TEST_ADD(HsNamedLockTest::CheckNeverHeldTest);
		TEST_ADD(HsNamedLockTest::RetakeErrorTest);
		TEST_ADD(HsNamedLockTest::ReleaseAndNamesTest);
		TEST_ADD(HsNamedLockTest::OptionPresetsTest);
		TEST_ADD(HsNamedLockTest::HandleReconnectTest);
		TEST_ADD(HsNamedLockTest::HoldersMigrationTest);
	}

private:
	using Row = std::vector<std::optional<std::string>>;

	// Answers queued in order; every query is recorded. An empty queue (or a nullopt entry) is a failed query.
	struct FakeConn : hs::db::LockConnection {
		std::deque<std::optional<Row>> answers;
		std::vector<std::string>       queries;

		bool QueryRow(const std::string& sql, Row& row) override
		{
			queries.push_back(sql);
			row.clear();
			if (answers.empty()) {
				return false;
			}
			auto a = answers.front();
			answers.pop_front();
			if (!a) {
				return false;
			}
			row = *a;
			return true;
		}
	};

	static Row R(std::optional<std::string> a, std::optional<std::string> b = std::nullopt)
	{
		return Row{std::move(a), std::move(b)};
	}

	static bool Starts(const std::string& s, const std::string& prefix) { return s.rfind(prefix, 0) == 0; }

	void InterpretTest()
	{
		using namespace hs::db;
		TEST_ASSERT(InterpretGetLock("1") == LockResult::Taken);
		TEST_ASSERT(InterpretGetLock("0") == LockResult::HeldElsewhere);
		TEST_ASSERT(InterpretGetLock(nullptr) == LockResult::Error);
		TEST_ASSERT(InterpretGetLock("2") == LockResult::Error);
		TEST_ASSERT(InterpretLockOwner("17", "17") == LockOwner::Ours);
		TEST_ASSERT(InterpretLockOwner(nullptr, "17") == LockOwner::Free);
		TEST_ASSERT(InterpretLockOwner("18", "17") == LockOwner::Other);
		TEST_ASSERT(InterpretLockOwner("17", "") == LockOwner::Unknown);
		TEST_ASSERT_EQUALS(std::string(LockResultName(LockResult::Lost)), std::string("lost"));
		TEST_ASSERT_EQUALS(std::string(LockResultName(LockResult::Free)), std::string("free"));
	}

	void TakeTest()
	{
		using namespace hs::db;
		FakeConn c;
		NamedLock lock(c, kWorldLeaderLock, false);
		TEST_ASSERT(!lock.Held());
		TEST_ASSERT(lock.ConnectionId() == 0);

		// Held by another world: nothing recorded.
		c.answers.push_back(R("0", "41"));
		TEST_ASSERT(lock.Take() == LockResult::HeldElsewhere);
		TEST_ASSERT(!lock.Held());
		TEST_ASSERT(lock.ConnectionId() == 0);
		TEST_ASSERT_EQUALS(c.queries.back(), std::string("SELECT GET_LOCK('hs_world_leader', 0), CONNECTION_ID()"));

		// The query fails (DB down): an error, still not held.
		TEST_ASSERT(lock.Take() == LockResult::Error);
		TEST_ASSERT(!lock.Held());
		// GET_LOCK's NULL (an error inside the server) is an error too.
		c.answers.push_back(R(std::nullopt, "41"));
		TEST_ASSERT(lock.Take() == LockResult::Error);

		// Taken: the session id is kept for hs_holders.lock_conn_id.
		c.answers.push_back(R("1", "12345678901"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);
		TEST_ASSERT(lock.Held());
		TEST_ASSERT(lock.ConnectionId() == 12345678901ULL);
	}

	void CheckRetakeOffTest()
	{
		using namespace hs::db;
		FakeConn c;
		NamedLock lock(c, kWorldLeaderLock, false);
		c.answers.push_back(R("1", "7"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);

		// Ours.
		c.answers.push_back(R("7", "7"));
		TEST_ASSERT(lock.Check() == LockResult::Taken);
		TEST_ASSERT(lock.Held());
		TEST_ASSERT(Starts(c.queries.back(), "SELECT IS_USED_LOCK('hs_world_leader'), CONNECTION_ID()"));

		// A failed ping changes nothing: the caller's deadline decides.
		TEST_ASSERT(lock.Check() == LockResult::Error);
		TEST_ASSERT(lock.Held());

		// DBcore reconnected (new session 9) and the lock is free: Lost, and no GET_LOCK is sent.
		const auto before = c.queries.size();
		c.answers.push_back(R(std::nullopt, "9"));
		c.answers.push_back(R("1", "9")); // would be the retake's answer; must stay unused
		TEST_ASSERT(lock.Check() == LockResult::Lost);
		TEST_ASSERT(!lock.Held());
		TEST_ASSERT(c.queries.size() == before + 1);
		TEST_ASSERT(c.answers.size() == 1);
		TEST_ASSERT(std::count_if(c.queries.begin(), c.queries.end(), [](const std::string& q) {
			return Starts(q, "SELECT GET_LOCK");
		}) == 1); // only the first Take()
		// Still lost on the next check (the lock is still free), never taken again.
		c.answers.clear();
		c.answers.push_back(R(std::nullopt, "9"));
		TEST_ASSERT(lock.Check() == LockResult::Lost);

		// Another world leads now: held elsewhere.
		c.answers.push_back(R("11", "9"));
		NamedLock::Conflict conflict;
		TEST_ASSERT(lock.Check(&conflict) == LockResult::HeldElsewhere);
		TEST_ASSERT(!lock.Held());
		TEST_ASSERT(lock.ConnectionId() == 7 && conflict.observer == 9 && conflict.holder == 11);
		// No CONNECTION_ID(): an error, not a decision.
		c.answers.push_back(R("11", std::nullopt));
		TEST_ASSERT(lock.Check(&conflict) == LockResult::Error);
		TEST_ASSERT(conflict.holder == 0 && conflict.observer == 0);
	}

	void CheckRetakeOnTest()
	{
		using namespace hs::db;
		FakeConn c;
		NamedLock lock(c, kControlInstanceLock, true);
		c.answers.push_back(R("1", "7"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);

		// Free after a reconnect: taken again on the new session.
		c.answers.push_back(R(std::nullopt, "9"));
		c.answers.push_back(R("1", "9"));
		TEST_ASSERT(lock.Check() == LockResult::Taken);
		TEST_ASSERT(lock.Held());
		TEST_ASSERT(lock.ConnectionId() == 9);
		TEST_ASSERT_EQUALS(c.queries.back(), std::string("SELECT GET_LOCK('hs_control_instance', 0), CONNECTION_ID()"));

		// Free, but another copy takes it first: held elsewhere.
		c.answers.push_back(R(std::nullopt, "10"));
		c.answers.push_back(R("0", "10"));
		TEST_ASSERT(lock.Check() == LockResult::HeldElsewhere);
		TEST_ASSERT(!lock.Held());
	}

	// A lock this NamedLock never took (a standby's): free is Free, not Lost, and no GET_LOCK is sent. Lost needs a
	// Take() first; after Release() a free lock is Free again.
	void CheckNeverHeldTest()
	{
		using namespace hs::db;
		FakeConn c;
		NamedLock lock(c, kWorldLeaderLock, false);
		c.answers.push_back(R(std::nullopt, "5"));
		TEST_ASSERT(lock.Check() == LockResult::Free);
		TEST_ASSERT(!lock.Held());
		TEST_ASSERT(c.queries.size() == 1);

		// After an earlier HeldElsewhere (the leader had it, then died): still Free.
		c.answers.push_back(R("0", "5"));
		TEST_ASSERT(lock.Take() == LockResult::HeldElsewhere);
		c.answers.push_back(R("3", "5"));
		TEST_ASSERT(lock.Check() == LockResult::HeldElsewhere);
		c.answers.push_back(R(std::nullopt, "5"));
		TEST_ASSERT(lock.Check() == LockResult::Free);

		// The standby takes it; a later free lock is Lost.
		c.answers.push_back(R("1", "5"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);
		c.answers.push_back(R(std::nullopt, "6"));
		TEST_ASSERT(lock.Check() == LockResult::Lost);

		// Released on purpose: free is Free again.
		c.answers.push_back(R("1", "6"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);
		c.answers.push_back(Row{std::string("1")});
		TEST_ASSERT(lock.Release());
		c.answers.push_back(R(std::nullopt, "6"));
		TEST_ASSERT(lock.Check() == LockResult::Free);
		TEST_ASSERT(std::count_if(c.queries.begin(), c.queries.end(), [](const std::string& q) {
			return Starts(q, "SELECT GET_LOCK");
		}) == 3); // only the explicit Take() calls
	}

	// retake_when_free: the lock is free but the retake's GET_LOCK fails. Error, and Held() is unchanged.
	void RetakeErrorTest()
	{
		using namespace hs::db;
		FakeConn c;
		NamedLock lock(c, kControlInstanceLock, true);
		c.answers.push_back(R("1", "7"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);
		c.answers.push_back(R(std::nullopt, "9")); // free; the GET_LOCK that follows fails (empty queue)
		TEST_ASSERT(lock.Check() == LockResult::Error);
		TEST_ASSERT(lock.Held());
		TEST_ASSERT(lock.ConnectionId() == 7);
		TEST_ASSERT(Starts(c.queries.back(), "SELECT GET_LOCK"));
		// GET_LOCK's NULL is an Error too, and changes nothing.
		c.answers.push_back(R(std::nullopt, "9"));
		c.answers.push_back(R(std::nullopt, "9"));
		TEST_ASSERT(lock.Check() == LockResult::Error);
		TEST_ASSERT(lock.Held());
		// The next check retakes it.
		c.answers.push_back(R(std::nullopt, "9"));
		c.answers.push_back(R("1", "9"));
		TEST_ASSERT(lock.Check() == LockResult::Taken);
		TEST_ASSERT(lock.ConnectionId() == 9);
	}

	void ReleaseAndNamesTest()
	{
		using namespace hs::db;
		FakeConn c;
		NamedLock lock(c, kWorldLeaderLock, false);
		c.answers.push_back(R("1", "7"));
		TEST_ASSERT(lock.Take() == LockResult::Taken);
		c.answers.push_back(Row{std::string("1")});
		TEST_ASSERT(lock.Release());
		TEST_ASSERT(!lock.Held());
		TEST_ASSERT_EQUALS(c.queries.back(), std::string("SELECT RELEASE_LOCK('hs_world_leader')"));
		c.answers.push_back(Row{std::string("0")}); // not ours any more
		TEST_ASSERT(!lock.Release());

		TEST_ASSERT(ValidLockName("hs_world_leader"));
		TEST_ASSERT(!ValidLockName(""));
		TEST_ASSERT(!ValidLockName("a'b"));
		TEST_ASSERT(!ValidLockName("a b"));
		TEST_ASSERT(!ValidLockName(std::string(65, 'a')));
		// A bad name never reaches SQL.
		FakeConn bad;
		NamedLock quoted(bad, "x') OR ('1", false);
		bad.answers.push_back(R("1", "7"));
		TEST_ASSERT(quoted.Take() == LockResult::Error);
		TEST_ASSERT(quoted.Check() == LockResult::Error);
		TEST_ASSERT(!quoted.Release());
		TEST_ASSERT(bad.queries.empty());
	}

	void OptionPresetsTest()
	{
		// world-ha.md 13: the numbers the later slices rely on.
		DBcoreOptions d;
		TEST_ASSERT(d.connect_timeout_s == 0 && d.read_timeout_s == 0 && d.write_timeout_s == 0);
		TEST_ASSERT(d.init_command.empty());
		TEST_ASSERT(d.retry_once);

		const auto lock = DBcoreOptions::LockConnection();
		TEST_ASSERT(lock.connect_timeout_s == 3);
		TEST_ASSERT(lock.read_timeout_s == 3); // below fence_ms (5 s): a slow heartbeat commit keeps the session
		TEST_ASSERT(lock.write_timeout_s == 3);
		TEST_ASSERT_EQUALS(lock.init_command, std::string("SET SESSION wait_timeout = 10"));
		TEST_ASSERT(!lock.retry_once);

		const auto world = DBcoreOptions::WorldMain();
		TEST_ASSERT(world.read_timeout_s == 10 && world.write_timeout_s == 10);
		TEST_ASSERT(world.retry_once);

		const auto zone = DBcoreOptions::ZoneUnits();
		TEST_ASSERT_EQUALS(zone.init_command, std::string("SET SESSION innodb_lock_wait_timeout = 2"));
		TEST_ASSERT(zone.retry_once);

		// Set on a connection that never connects: kept, nothing sent.
		DBcore db;
		db.SetOptions(lock);
		TEST_ASSERT(!db.GetOptions().retry_once);
		TEST_ASSERT(db.GetOptions().read_timeout_s == 3);
	}

	// DBcore's reconnect after an error runs mysql_close then mysql_init on the same handle. The handle must be
	// DBcore's own memory (free_me 0), else mysql_close frees it and the re-init writes into freed memory. No DB:
	// the connects go to a closed local port and fail.
	void HandleReconnectTest()
	{
		struct Refused : DBcore {
			bool Connect() { return Open("127.0.0.1", "nobody", "x", "", 1); }
			bool Reopen() { return Open("127.0.0.1", "nobody", "x", "", 1); }
		};
		Refused db;
		db.SetOptions(DBcoreOptions::LockConnection()); // 3 s connect timeout, should the port not refuse at once
		const MYSQL* handle = db.GetHandle();
		TEST_ASSERT(handle != nullptr);
		TEST_ASSERT(handle->free_me == 0);
		TEST_ASSERT(!db.Connect());
		TEST_ASSERT(db.GetStatus() == DBcore::Error);
		for (int i = 0; i < 5; ++i) {
			// Error status: Open() closes and re-inits the handle before connecting.
			TEST_ASSERT(!db.Reopen());
			TEST_ASSERT(db.GetHandle() == handle);
			TEST_ASSERT(handle->free_me == 0);
			std::vector<std::string> churn(64, std::string(sizeof(MYSQL), 'x')); // would reuse a freed block
		}
		// A query on the failed connection reconnects through the same path.
		TEST_ASSERT(!db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT(db.GetHandle() == handle);
		TEST_ASSERT(handle->free_me == 0);
	}

	void HoldersMigrationTest()
	{
		const ManifestEntry* found = nullptr;
		int                  top   = 0;
		for (const auto& e : manifest_entries_custom) {
			top = std::max(top, e.version);
			if (e.description.find("hs_holders") != std::string::npos) {
				found = &e;
			}
		}
		TEST_ASSERT(found != nullptr);
		if (!found) {
			return;
		}
		TEST_ASSERT(top == CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(!found->content_schema_update); // player DB (world-ha.md 2.2)
		TEST_ASSERT_EQUALS(found->check, std::string("SHOW TABLES LIKE 'hs_holders'"));
		TEST_ASSERT_EQUALS(found->condition, std::string("empty"));
		for (const char* col : {"`holder_id`", "`kind`", "`epoch`", "`role`", "`lock_conn_id`", "`main_conn_id`",
		                        "`machine`", "`pid`", "`proc_start`", "`build`", "`started_at`", "`heartbeat_at`"}) {
			TEST_ASSERT(found->sql.find(col) != std::string::npos);
		}
		TEST_ASSERT(found->sql.find("PRIMARY KEY (`holder_id`)") != std::string::npos);
		TEST_ASSERT(found->sql.find("datetime(3)") != std::string::npos);
		// Not a runtime or logs table: it stays in the player schema of a split server.
		TEST_ASSERT(hs::db::TableRole("hs_holders") == hs::db::Role::Player);
	}
};
