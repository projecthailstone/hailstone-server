#pragma once

// Slice H5-3c (docs/server/zone-hosts.md 4.6; world-ha.md's former W5-5a): DB connections per thread.
//
// DbcoreThreadTest (no database; every run, also under TSan with utils/scripts/hs_tsan_tests.sh):
//   LibraryInitTest        hs::db::LibraryInit runs mysql_library_init once and answers true every time
//   ThreadInitTest         ThreadInit on a fresh thread runs mysql_thread_init once (a second call does nothing),
//                          and mysql_thread_end runs when that thread ends; a DBcore made on a thread inits it too
//   ConcurrentConstructTest  100 rounds: two threads construct a connection object at the same moment (mysql_init
//                          on both at once), each its own handle; one round with 8 threads
//   ThreadLocalTest        a thread_local connection object is one per thread (two threads alive at once), and it
//                          is destroyed before its thread's mysql_thread_end
//   MainThreadTest         the main thread's guard never runs mysql_thread_end (connections with static storage
//                          close after the main thread's thread_locals); every other thread's does
//
// DbcoreThreadLiveTest (HS_TEST_DB=1 only; utils/hosts/smoke/h5_3c_db_threads.sh): connects with eqemu_config.json's
// host, port, user and password and no default schema, reads and writes no table.
//   ConcurrentConnectTest  100 rounds: two threads construct and connect a connection at the same moment and run
//                          SELECT CONNECTION_ID() on it: both succeed and the ids differ
//   ThreadLocalConnectionTest  two threads alive at once, each with a thread_local connection: their ids differ
//                          from each other's and the main thread's; a second object sharing a thread's handle
//                          (SetMySQL, as content_db does) is on that thread's session; after both threads end, the
//                          main thread's connection still answers

#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "cppunit/cpptest.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

extern const EQEmuConfig* Config;

namespace dbcore_thread_test {

// A DBcore that can connect (Open is protected) and answer one value
struct Conn : DBcore {
	bool Connect()
	{
		return Open(Config->DatabaseHost.c_str(), Config->DatabaseUsername.c_str(), Config->DatabasePassword.c_str(),
		            "", Config->DatabasePort);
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

// Releases its threads together: each calls Arrive and waits until all have
inline void Arrive(std::atomic<int>& count, int of)
{
	++count;
	while (count.load() < of) {
		std::this_thread::yield();
	}
}

// What a thread_local connection's destructor saw (ThreadLocalTest)
inline std::atomic<uint64> g_ends_at_destroy{0};
inline std::atomic<bool>   g_destroyed{false};

struct Probe : DBcore {
	~Probe()
	{
		g_ends_at_destroy = hs::db::LibraryThreads().ends;
		g_destroyed       = true;
	}
};

inline Probe& ThreadProbe()
{
	static thread_local Probe p;
	return p;
}

inline thread_local std::unique_ptr<Conn> t_conn; // ThreadLocalConnectionTest: made and connected on its thread

} // namespace dbcore_thread_test

class DbcoreThreadTest : public Test::Suite {
public:
	DbcoreThreadTest()
	{
		TEST_ADD(DbcoreThreadTest::LibraryInitTest);
		TEST_ADD(DbcoreThreadTest::ThreadInitTest);
		TEST_ADD(DbcoreThreadTest::ConcurrentConstructTest);
		TEST_ADD(DbcoreThreadTest::ThreadLocalTest);
		TEST_ADD(DbcoreThreadTest::MainThreadTest);
	}

private:
	void LibraryInitTest()
	{
		TEST_ASSERT(hs::db::LibraryInit());
		TEST_ASSERT(hs::db::LibraryInit()); // once: the second call only answers
	}

	void ThreadInitTest()
	{
		const auto before = hs::db::LibraryThreads();
		bool       fresh  = true;
		bool       inited = false;
		std::thread t([&] {
			fresh = !hs::db::ThreadInitedHere();
			hs::db::ThreadInit();
			hs::db::ThreadInit(); // a second call on the same thread does nothing
			inited = hs::db::ThreadInitedHere();
		});
		t.join();
		const auto after = hs::db::LibraryThreads();
		TEST_ASSERT(fresh);
		TEST_ASSERT(inited);
		TEST_ASSERT_EQUALS(after.inits - before.inits, static_cast<uint64>(1));
		TEST_ASSERT_EQUALS(after.ends - before.ends, static_cast<uint64>(1));

		// a connection object made on a thread inits that thread too
		bool by_dbcore = false;
		std::thread u([&] {
			DBcore db;
			by_dbcore = hs::db::ThreadInitedHere();
		});
		u.join();
		const auto last = hs::db::LibraryThreads();
		TEST_ASSERT(by_dbcore);
		TEST_ASSERT_EQUALS(last.inits - after.inits, static_cast<uint64>(1));
		TEST_ASSERT_EQUALS(last.ends - after.ends, static_cast<uint64>(1));
	}

	// Runs n threads that each construct a connection object at the same moment; true when every handle differs
	static bool ConstructTogether(int n)
	{
		std::atomic<int>          go{0};
		std::vector<const void*>  handles(n, nullptr);
		std::vector<std::thread>  threads;
		std::atomic<int>          alive{0};
		for (int i = 0; i < n; ++i) {
			threads.emplace_back([&, i] {
				dbcore_thread_test::Arrive(go, n);
				DBcore db; // mysql_init on every thread at once
				handles[i] = db.GetHandle();
				dbcore_thread_test::Arrive(alive, n); // all alive at once: no handle is reused while compared
			});
		}
		for (auto& t : threads) {
			t.join();
		}
		std::set<const void*> distinct(handles.begin(), handles.end());
		return static_cast<int>(distinct.size()) == n && !distinct.count(nullptr);
	}

	void ConcurrentConstructTest()
	{
		int ok = 0;
		for (int round = 0; round < 100; ++round) {
			ok += ConstructTogether(2) ? 1 : 0;
		}
		TEST_ASSERT_EQUALS(ok, 100);
		TEST_ASSERT(ConstructTogether(8));
	}

	void ThreadLocalTest()
	{
		using namespace dbcore_thread_test;
		std::atomic<int> alive{0};
		const void*      mine[2] = {nullptr, nullptr};
		auto body = [&](int i) {
			mine[i] = &ThreadProbe();
			Arrive(alive, 2);
		};
		std::thread a(body, 0);
		std::thread b(body, 1);
		a.join();
		b.join();
		TEST_ASSERT(mine[0] && mine[1] && mine[0] != mine[1]);

		// one thread alone, so nothing else ends a thread meanwhile: its probe is destroyed before its thread end
		g_destroyed = false;
		uint64 ends_seen_inside = 0;
		std::thread c([&] {
			ThreadProbe();
			ends_seen_inside = hs::db::LibraryThreads().ends;
		});
		c.join();
		TEST_ASSERT(g_destroyed.load());
		TEST_ASSERT_EQUALS(g_ends_at_destroy.load(), ends_seen_inside); // not yet ended when the probe went
		TEST_ASSERT_EQUALS(hs::db::LibraryThreads().ends, ends_seen_inside + 1); // and ended right after
	}

	// The tests run on the process's main thread: its guard leaves mysql_thread_end out, so the statics' connections
	// (destroyed after it) never close after their thread's end. Any other thread ends normally.
	void MainThreadTest()
	{
		hs::db::ThreadInit();
		TEST_ASSERT(hs::db::ThreadInitedHere());
		TEST_ASSERT(!hs::db::ThreadEndsAtExit());
		bool other = false;
		std::thread t([&] { other = hs::db::ThreadEndsAtExit(); });
		t.join();
		TEST_ASSERT(other);
	}
};

class DbcoreThreadLiveTest : public Test::Suite {
public:
	// HS_TEST_DB=1 and a loaded config. tests/main.cpp adds the suite only then.
	static bool Enabled()
	{
		const char* v = std::getenv("HS_TEST_DB");
		if (!v || std::string(v) != "1" || !Config) {
			std::printf("DbcoreThreadLiveTest: skipped (set HS_TEST_DB=1 to run it against eqemu_config.json's DB "
			            "server; utils/hosts/smoke/h5_3c_db_threads.sh)\n");
			return false;
		}
		return true;
	}

	DbcoreThreadLiveTest()
	{
		TEST_ADD(DbcoreThreadLiveTest::ConcurrentConnectTest);
		TEST_ADD(DbcoreThreadLiveTest::ThreadLocalConnectionTest);
	}

private:
	void ConcurrentConnectTest()
	{
		using namespace dbcore_thread_test;
		int  ok      = 0;
		bool printed = false;
		for (int round = 0; round < 100; ++round) {
			std::atomic<int> go{0};
			std::atomic<int> alive{0};
			std::string      id[2];
			auto body = [&](int i) {
				Arrive(go, 2);
				Conn c; // constructed and connected on both threads at once
				id[i] = c.Connect() ? c.One("SELECT CONNECTION_ID()") : "<no connection>";
				Arrive(alive, 2); // both sessions open while their ids are taken
			};
			std::thread a(body, 0);
			std::thread b(body, 1);
			a.join();
			b.join();
			if (id[0] != id[1] && id[0].front() != '<' && id[1].front() != '<') {
				++ok;
			}
			else if (!printed) { // the first failure only
				printed = true;
				std::printf("DbcoreThreadLiveTest: round %d: ids [%s] [%s]\n", round, id[0].c_str(), id[1].c_str());
			}
		}
		TEST_ASSERT_EQUALS(ok, 100);
	}

	void ThreadLocalConnectionTest()
	{
		using namespace dbcore_thread_test;
		Conn main_conn;
		TEST_ASSERT(main_conn.Connect());
		const auto main_id = main_conn.One("SELECT CONNECTION_ID()");

		std::atomic<int> alive{0};
		std::string      id[2];
		std::string      shared_id[2];
		auto body = [&](int i) {
			t_conn = std::make_unique<Conn>();
			if (t_conn->Connect()) {
				id[i] = t_conn->One("SELECT CONNECTION_ID()");
				Conn shared; // content_db's way: the same session as this thread's connection
				shared.SetMySQL(*t_conn);
				shared_id[i] = shared.One("SELECT CONNECTION_ID()");
			}
			Arrive(alive, 2);
		};
		std::thread a(body, 0);
		std::thread b(body, 1);
		a.join();
		b.join();
		TEST_ASSERT(main_id.front() != '<');
		TEST_ASSERT(id[0].front() != '<' && id[1].front() != '<');
		TEST_ASSERT(id[0] != id[1]);
		TEST_ASSERT(id[0] != main_id && id[1] != main_id);
		TEST_ASSERT_EQUALS(shared_id[0], id[0]);
		TEST_ASSERT_EQUALS(shared_id[1], id[1]);
		TEST_ASSERT_EQUALS(main_conn.One("SELECT CONNECTION_ID()"), main_id); // untouched by the threads
	}
};
