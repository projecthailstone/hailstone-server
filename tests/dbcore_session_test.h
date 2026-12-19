#pragma once

// Slice W5-1a (docs/server/world-ha.md 16): DBcore's options and hs::db::NamedLock against a real MariaDB.
//
// Off unless HS_TEST_DB=1: the unit run touches no database, and tests/main.cpp does not add the suite at all (it
// prints "DbcoreSessionTest: skipped", so a skipped run is never counted as passed). With it, the tests connect with
// eqemu_config.json's host, port, user and password (run from the server folder) but with no default schema: they
// read and write no table, so they need none and cannot touch the server's data. HS_TEST_DB_SCHEMA names a test
// schema to select instead. What they use: session variables, a named lock called hs_test_w5_1a_<pid> (named locks
// are server-wide, not per schema), and KILL of their own connections only (MariaDB lets a user kill its own).
//
//   SessionKillTest   KILL the connection, run a query: the init command ran again on the new session
//                     (@@innodb_lock_wait_timeout is still 2)
//   NoRetryTest       the lock connection preset: after a KILL the next query fails (no silent retry), the one after
//                     reconnects with wait_timeout 10
//   ReconnectTest     options set after the connect: the open session has none of them (SELECT SLEEP(5) answers,
//                     wait_timeout is the server's); Reconnect() gives a new session with them (wait_timeout 10, and
//                     SLEEP(5) fails at the 3 s read timeout); refused inside a strict transaction
//   LockLiveTest      taken; held elsewhere from a second connection; after a KILL and a reconnect, Lost with
//                     retake_when_free off (and the lock is still free), taken again with it on
//   PauseTest         added only with HS_TEST_DB_PAUSE_MARK=<file> (utils/cluster/smoke/w5_1a_db_pause.sh): touches the
//                     file, then queries every 200 ms while the DB container is paused. Every call returns within
//                     7 s (3 s read timeout, 3 s connect timeout), at least one fails during the pause, and the
//                     connection comes back afterwards with its init command

#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/hs_named_lock.h"
#include "cppunit/cpptest.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#ifndef _WIN32
#include <unistd.h>
#endif

extern const EQEmuConfig* Config;

class DbcoreSessionTest : public Test::Suite {
public:
	// HS_TEST_DB=1 and a loaded config. tests/main.cpp adds the suite only then.
	static bool Enabled()
	{
		const char* v = std::getenv("HS_TEST_DB");
		if (!v || std::string(v) != "1" || !Config) {
			std::printf("DbcoreSessionTest: skipped (set HS_TEST_DB=1 to run it against eqemu_config.json's DB server)\n");
			return false;
		}
		return true;
	}

	DbcoreSessionTest()
	{
		TEST_ADD(DbcoreSessionTest::SessionKillTest);
		TEST_ADD(DbcoreSessionTest::NoRetryTest);
		TEST_ADD(DbcoreSessionTest::ReconnectTest);
		TEST_ADD(DbcoreSessionTest::LockLiveTest);
		const char* mark = std::getenv("HS_TEST_DB_PAUSE_MARK");
		if (mark && *mark) { // only under w5_1a_db_pause.sh; not counted otherwise
			TEST_ADD(DbcoreSessionTest::PauseTest);
		}
		else {
			std::printf("DbcoreSessionTest: PauseTest skipped (run by utils/cluster/smoke/w5_1a_db_pause.sh)\n");
		}
	}

private:
	// A DBcore that connects (Open is protected).
	struct Conn : DBcore {
		bool Connect()
		{
			const char* schema = std::getenv("HS_TEST_DB_SCHEMA");
			const std::string db = schema && *schema ? schema : ""; // "": no default schema
			return Open(Config->DatabaseHost.c_str(), Config->DatabaseUsername.c_str(), Config->DatabasePassword.c_str(),
			            db.c_str(), Config->DatabasePort);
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

	static std::string LockName()
	{
#ifndef _WIN32
		return "hs_test_w5_1a_" + std::to_string(getpid());
#else
		return "hs_test_w5_1a";
#endif
	}

	static bool Kill(Conn& killer, const std::string& id)
	{
		return killer.QueryDatabase("KILL CONNECTION " + id).Success();
	}

	void SessionKillTest()
	{
		Conn a, killer;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(killer.Connect());
		TEST_ASSERT_EQUALS(a.One("SELECT @@innodb_lock_wait_timeout"), std::string("2"));
		const auto id = a.One("SELECT CONNECTION_ID()");
		TEST_ASSERT(Kill(killer, id));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));

		// DBcore's retry-once reopens on "gone away"; a "lost" answer fails once and the next query reopens. Either
		// way the new session ran the init command.
		auto v = a.One("SELECT @@innodb_lock_wait_timeout");
		if (v == "<failed>") {
			v = a.One("SELECT @@innodb_lock_wait_timeout");
		}
		TEST_ASSERT_EQUALS(v, std::string("2"));
		const auto id2 = a.One("SELECT CONNECTION_ID()");
		TEST_ASSERT(id2 != id && id2 != "<failed>");
	}

	void NoRetryTest()
	{
		Conn a, killer;
		a.SetOptions(DBcoreOptions::LockConnection());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(killer.Connect());
		TEST_ASSERT_EQUALS(a.One("SELECT @@session.wait_timeout"), std::string("10"));
		const auto id = a.One("SELECT CONNECTION_ID()");
		TEST_ASSERT(Kill(killer, id));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		TEST_ASSERT_EQUALS(a.One("SELECT 1"), std::string("<failed>")); // no retry hides the lost session
		TEST_ASSERT_EQUALS(a.One("SELECT @@session.wait_timeout"), std::string("10"));
		TEST_ASSERT(a.One("SELECT CONNECTION_ID()") != id);
	}

	void ReconnectTest()
	{
		Conn a;
		TEST_ASSERT(a.Connect());
		a.SetOptions(DBcoreOptions::LockConnection()); // after the connect: not on this session
		TEST_ASSERT(a.One("SELECT @@session.wait_timeout") != std::string("10"));
		TEST_ASSERT_EQUALS(a.One("SELECT SLEEP(5)"), std::string("0")); // no read timeout yet
		const auto id = a.One("SELECT CONNECTION_ID()");

		a.TransactionBeginStrict();
		TEST_ASSERT(!a.Reconnect()); // not inside a strict transaction
		a.TransactionRollbackStrict();
		TEST_ASSERT_EQUALS(a.One("SELECT CONNECTION_ID()"), id);

		TEST_ASSERT(a.Reconnect());
		TEST_ASSERT(a.One("SELECT CONNECTION_ID()") != id);
		TEST_ASSERT_EQUALS(a.One("SELECT @@session.wait_timeout"), std::string("10"));
		const auto t0 = std::chrono::steady_clock::now();
		TEST_ASSERT_EQUALS(a.One("SELECT SLEEP(5)"), std::string("<failed>")); // the 3 s read timeout, no retry
		TEST_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(4900));
	}

	void LockLiveTest()
	{
		using namespace hs::db;
		const auto name = LockName();
		Conn a, b, killer;
		a.SetOptions(DBcoreOptions::LockConnection());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(b.Connect());
		TEST_ASSERT(killer.Connect());

		NamedLock la(a, name, false);
		NamedLock lb(b, name, false);
		TEST_ASSERT(la.Take() == LockResult::Taken);
		TEST_ASSERT(std::to_string(la.ConnectionId()) == a.One("SELECT CONNECTION_ID()"));
		TEST_ASSERT(lb.Take() == LockResult::HeldElsewhere);
		TEST_ASSERT(lb.Check() == LockResult::HeldElsewhere);
		TEST_ASSERT(la.Check() == LockResult::Taken);

		// The session ends; DBcore reopens; the lock is free: Lost, and it stays free (not taken back).
		TEST_ASSERT(Kill(killer, std::to_string(la.ConnectionId())));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		auto r = la.Check();
		if (r == LockResult::Error) { // the killed session's own answer (retry off)
			r = la.Check();
		}
		TEST_ASSERT(r == LockResult::Lost);
		TEST_ASSERT(!la.Held());
		TEST_ASSERT(lb.Check() == LockResult::Free); // b never held it: free, not lost
		TEST_ASSERT_EQUALS(killer.One("SELECT IS_FREE_LOCK('" + name + "')"), std::string("1"));

		// hs-control's way: retake_when_free takes it back on the new session.
		NamedLock again(a, name, true);
		TEST_ASSERT(again.Take() == LockResult::Taken);
		TEST_ASSERT(Kill(killer, std::to_string(again.ConnectionId())));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		r = again.Check();
		if (r == LockResult::Error) {
			r = again.Check();
		}
		TEST_ASSERT(r == LockResult::Taken);
		TEST_ASSERT(std::to_string(again.ConnectionId()) == a.One("SELECT CONNECTION_ID()"));
		TEST_ASSERT(again.Release());
		TEST_ASSERT_EQUALS(killer.One("SELECT IS_FREE_LOCK('" + name + "')"), std::string("1"));
	}

	void PauseTest()
	{
		const char* mark = std::getenv("HS_TEST_DB_PAUSE_MARK");
		using clock = std::chrono::steady_clock;
		Conn a;
		a.SetOptions(DBcoreOptions::LockConnection());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT_EQUALS(a.One("SELECT @@session.wait_timeout"), std::string("10"));
		{
			std::ofstream(mark) << "ready\n";
		}
		std::printf("PauseTest: ready (%s); pause the DB now\n", mark);
		std::fflush(stdout);

		const auto  give_up   = clock::now() + std::chrono::seconds(120);
		double      worst_s   = 0;
		int         failures  = 0;
		bool        recovered = false;
		while (clock::now() < give_up) {
			const auto t0 = clock::now();
			const auto v  = a.One("SELECT @@session.wait_timeout");
			const auto s  = std::chrono::duration<double>(clock::now() - t0).count();
			worst_s       = std::max(worst_s, s);
			if (v == "<failed>") {
				if (failures == 0) {
					std::printf("PauseTest: first failed query after %.2f s\n", s);
				}
				++failures;
			}
			else if (failures > 0) {
				recovered = v == "10";
				std::printf("PauseTest: back (wait_timeout %s)\n", v.c_str());
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		}
		std::printf("PauseTest: %d failed queries, slowest call %.2f s\n", failures, worst_s);
		std::fflush(stdout);
		TEST_ASSERT(failures > 0);
		TEST_ASSERT(recovered);
		TEST_ASSERT(worst_s < 7.0);
	}
};
