#pragma once

// Slice W5-1b (docs/server/world-ha.md 3, 11.2, 16): the world leader lock with a fake monotonic clock and an
// in-memory database that two worlds share. The gate closes at fence_ms (5 s); a standby kills a frozen leader's
// connections only after kill_after_ms (8 s, DB clock), by which time the old leader's gate has been closed for 3 s;
// the main-loop check fences before any processing; with world.leader.fence false the same cases log one
// "would fence" line and do not exit. Also: the configuration, the same-machine kill, /proc parsing, the bind retry,
// the fenced marker, the SQL and DBcore's write gate.

#include "common/dbcore.h"
#include "common/event/event_loop.h"
#include "common/hs_world_leader.h"
#include "common/json/json.h"
#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <uv.h>

class WorldLeaderTest : public Test::Suite {
public:
	WorldLeaderTest()
	{
		TEST_ADD(WorldLeaderTest::ConfigTest);
		TEST_ADD(WorldLeaderTest::HolderIdTest);
		TEST_ADD(WorldLeaderTest::DeadlineFenceOnTest);
		TEST_ADD(WorldLeaderTest::DeadlineFenceOffTest);
		TEST_ADD(WorldLeaderTest::StandbyTakesFreeLockTest);
		TEST_ADD(WorldLeaderTest::CrashedLeaderTest);
		TEST_ADD(WorldLeaderTest::FrozenLeaderTest);
		TEST_ADD(WorldLeaderTest::FrozenLeaderFenceOffTest);
		TEST_ADD(WorldLeaderTest::DbPauseFenceOffTest);
		TEST_ADD(WorldLeaderTest::DbPauseFenceOnTest);
		TEST_ADD(WorldLeaderTest::HeartbeatSessionTest);
		TEST_ADD(WorldLeaderTest::HeartbeatDeadlineTest);
		TEST_ADD(WorldLeaderTest::HolderRowTakenOverTest);
		TEST_ADD(WorldLeaderTest::MissingTablesTest);
		TEST_ADD(WorldLeaderTest::OldRowNotKilledTest);
		TEST_ADD(WorldLeaderTest::SameMachineKillTest);
		TEST_ADD(WorldLeaderTest::ProcStatTest);
		TEST_ADD(WorldLeaderTest::WaitForPortTest);
		TEST_ADD(WorldLeaderTest::FencedMarkerTest);
		TEST_ADD(WorldLeaderTest::SqlTest);
		TEST_ADD(WorldLeaderTest::WriteGateTest);
		TEST_ADD(WorldLeaderTest::ReleaseTest);
		TEST_ADD(WorldLeaderTest::LockSessionEndsSameMachineTest);
		TEST_ADD(WorldLeaderTest::LockSessionEndsOtherMachineTest);
		TEST_ADD(WorldLeaderTest::LockSessionEndsFenceOffTest);
		TEST_ADD(WorldLeaderTest::OtherMachineCrashTest);
		TEST_ADD(WorldLeaderTest::HolderIdClashTest);
		TEST_ADD(WorldLeaderTest::ProbeHolderProcessTest);
		TEST_ADD(WorldLeaderTest::DispatchGateTest);
	}

private:
	using Row = std::vector<std::optional<std::string>>;
	using HolderRow = hs::world_leader::HolderRow;

	struct FakeClock : hs::world_leader::Clock {
		int64_t now = 1000000;
		int64_t NowMs() const override { return now; }
	};

	struct FakeFencer : hs::world_leader::Fencer {
		std::vector<std::string> reasons;
		void Fence(const std::string& reason) override { reasons.push_back(reason); }
	};

	struct FakeReporter : hs::world_leader::Reporter {
		std::vector<std::string> info, errors;
		void Info(const std::string& line) override { info.push_back(line); }
		void Error(const std::string& line) override { errors.push_back(line); }
		int Count(const std::string& part) const
		{
			int n = 0;
			for (const auto& l : errors) {
				n += l.find(part) != std::string::npos ? 1 : 0;
			}
			return n;
		}
	};

	// One MariaDB server: sessions, named locks, hs_counters and hs_holders. Its clock is the shared fake clock
	// (the DB clock and the processes' monotonic clocks run at one rate, as 3.4 assumes).
	struct FakeServer {
		FakeClock&                          clock;
		uint64_t                            next_conn = 100;
		std::set<uint64_t>                  alive;
		std::map<std::string, uint64_t>     locks; // name -> session
		std::map<std::string, uint64_t>     counters{{"group_id", 1001}, {"world_epoch", 0}, {"holder_epoch", 0}};
		bool                                tables = true; // hs_counters and hs_holders exist
		struct Stored { HolderRow row; int64_t heartbeat = 0; };
		std::map<std::string, Stored>       holders;
		bool                                down = false; // paused: every query times out
		std::vector<std::pair<int64_t, uint64_t>> kills;  // (time, connection)

		explicit FakeServer(FakeClock& c) : clock(c) {}

		uint64_t Connect()
		{
			const uint64_t id = next_conn++;
			alive.insert(id);
			return id;
		}
		void EndSession(uint64_t id)
		{
			alive.erase(id);
			for (auto it = locks.begin(); it != locks.end();) {
				it = it->second == id ? locks.erase(it) : std::next(it);
			}
		}
	};

	// One world's lock connection, as DBcore with retry-once off behaves: a query on a killed session fails and the
	// next one reconnects (a new session id); a query that times out (the DB paused) ends the session on the client
	// side, and the server frees its locks.
	struct FakeStore : hs::world_leader::Store, hs::db::LockConnection {
		FakeServer& s;
		uint64_t    conn = 0;
		int         queries = 0;
		bool        fail_write = false;
		bool        release_during_write = false;

		explicit FakeStore(FakeServer& server) : s(server) { conn = s.Connect(); }

		bool Begin()
		{
			++queries;
			if (s.down) {
				if (conn) {
					s.EndSession(conn);
					conn = 0;
				}
				return false;
			}
			if (conn && !s.alive.count(conn)) {
				conn = 0; // lost: this query fails, the next reconnects
				return false;
			}
			if (!conn) {
				conn = s.Connect();
			}
			return true;
		}

		static std::string Name(const std::string& sql)
		{
			const auto a = sql.find('\'');
			const auto b = sql.find('\'', a + 1);
			return sql.substr(a + 1, b - a - 1);
		}

		bool QueryRow(const std::string& sql, Row& row) override
		{
			row.clear();
			if (!Begin()) {
				return false;
			}
			const std::string name = Name(sql);
			const std::string me   = std::to_string(conn);
			if (sql.rfind("SELECT GET_LOCK(", 0) == 0) {
				auto it = s.locks.find(name);
				if (it == s.locks.end() || it->second == conn) {
					s.locks[name] = conn;
					row = {std::string("1"), me};
				}
				else {
					row = {std::string("0"), me};
				}
				return true;
			}
			if (sql.rfind("SELECT IS_USED_LOCK(", 0) == 0) {
				auto it = s.locks.find(name);
				row = {it == s.locks.end() ? std::nullopt : std::optional<std::string>(std::to_string(it->second)), me};
				return true;
			}
			if (sql.rfind("SELECT RELEASE_LOCK(", 0) == 0) {
				auto it = s.locks.find(name);
				const bool ours = it != s.locks.end() && it->second == conn;
				if (ours) {
					s.locks.erase(it);
				}
				row = {std::string(ours ? "1" : "0")};
				return true;
			}
			return false;
		}

		hs::db::LockConnection& LockConn() override { return *this; }

		std::optional<uint64_t> NextCounter(std::string_view name) override
		{
			if (!Begin() || !s.tables) {
				return std::nullopt;
			}
			return ++s.counters[std::string(name)];
		}
		bool WriteHolder(const HolderRow& row) override
		{
			if (!Begin() || !s.tables) {
				return false;
			}
			s.holders[row.holder_id] = {row, s.clock.now};
			return true;
		}
		std::optional<uint64_t> Heartbeat(const std::string& id, uint64_t epoch, uint64_t main_conn_id) override
		{
			if (!Begin() || !s.tables) {
				return std::nullopt;
			}
			auto it = s.holders.find(id);
			if (it == s.holders.end() || it->second.row.epoch != epoch) {
				return 0;
			}
			if (fail_write) {
				return std::nullopt;
			}
			if (release_during_write) {
				s.locks.clear();
			}
			it->second.heartbeat         = s.clock.now;
			it->second.row.main_conn_id  = main_conn_id;
			return 1;
		}
		bool UpdateRole(const std::string& id, uint64_t epoch, int role, uint64_t lock_conn_id) override
		{
			if (!Begin() || !s.tables) {
				return false;
			}
			auto it = s.holders.find(id);
			if (it == s.holders.end() || it->second.row.epoch != epoch) {
				return false;
			}
			it->second.row.role         = role;
			it->second.row.lock_conn_id = lock_conn_id;
			it->second.heartbeat        = s.clock.now;
			return true;
		}
		std::optional<std::vector<HolderRow>> OtherLeaders(const std::string& self) override
		{
			if (!Begin() || !s.tables) {
				return std::nullopt;
			}
			std::vector<HolderRow> out;
			for (const auto& [id, st] : s.holders) {
				if (id != self && st.row.role == hs::world_leader::kRoleLeader) {
					HolderRow r = st.row;
					r.age_ms    = s.clock.now - st.heartbeat;
					out.push_back(r);
				}
			}
			return out;
		}
		std::optional<std::optional<HolderRow>> ReadHolder(const std::string& id) override
		{
			if (!Begin() || !s.tables) {
				return std::nullopt;
			}
			auto it = s.holders.find(id);
			if (it == s.holders.end()) {
				return std::optional<HolderRow>();
			}
			HolderRow r = it->second.row;
			r.age_ms    = s.clock.now - it->second.heartbeat;
			return std::optional<HolderRow>(r);
		}
		bool DemoteOthers(const std::string& self) override
		{
			if (!Begin() || !s.tables) {
				return false;
			}
			for (auto& [id, st] : s.holders) {
				if (id != self && st.row.role == hs::world_leader::kRoleLeader) {
					st.row.role = hs::world_leader::kRoleNone;
				}
			}
			return true;
		}
		std::optional<uint64_t> LockHolder(const std::string& lock_name) override
		{
			if (!Begin()) {
				return std::nullopt;
			}
			auto it = s.locks.find(lock_name);
			return it == s.locks.end() ? 0 : it->second;
		}
		bool KillConnection(uint64_t id) override
		{
			if (!Begin()) {
				return false;
			}
			s.kills.emplace_back(s.clock.now, id);
			s.EndSession(id);
			return true;
		}
	};

	struct FakeProcs : hs::world_leader::Processes {
		std::map<uint32_t, hs::world_leader::ProcStat> procs;
		std::vector<uint32_t> killed;
		bool                  ignore_kill = false;
		int                   sleeps      = 0;
		std::optional<hs::world_leader::ProcStat> Stat(uint32_t pid) override
		{
			auto it = procs.find(pid);
			if (it == procs.end()) {
				return std::nullopt;
			}
			return it->second;
		}
		bool Kill(uint32_t pid, uint64_t) override
		{
			killed.push_back(pid);
			if (!ignore_kill) {
				procs[pid].state = 'Z'; // a zombie until its parent reaps it: gone for this purpose
			}
			return true;
		}
		void SleepMs(uint32_t) override { ++sleeps; }
	};

	// One world process: its config, clock (shared), store, deadline and watchdog.
	struct World {
		hs::world_leader::Config   config;
		FakeFencer                 fencer;
		FakeReporter               reporter;
		FakeStore                  store;
		hs::world_leader::Deadline deadline;
		hs::world_leader::Watchdog watchdog;

		World(FakeServer& s, FakeClock& clock, FakeProcs& procs, const std::string& id, bool fence, uint32_t pid,
			const std::string& machine = "m1")
			: config(MakeConfig(fence))
			, store(s)
			, deadline(config, clock, fencer, reporter)
			, watchdog(config, MakeId(id, pid, machine), store, procs, clock, deadline, reporter)
		{
		}

		static hs::world_leader::Config MakeConfig(bool fence)
		{
			hs::world_leader::Config c;
			c.fence = fence;
			return c;
		}
		static hs::world_leader::Identity MakeId(const std::string& id, uint32_t pid, const std::string& machine)
		{
			hs::world_leader::Identity i;
			i.holder_id  = id;
			i.machine    = machine;
			i.pid        = pid;
			i.proc_start = 5000 + pid;
			i.build      = "test";
			return i;
		}
	};

	// Advances the clock in 100 ms steps up to `until`, stepping each running world's watchdog and running its
	// deadline thread's check, as the two threads do.
	static void Run(FakeClock& clock, int64_t until, std::initializer_list<World*> worlds)
	{
		while (clock.now < until) {
			clock.now += 100;
			for (auto* w : worlds) {
				w->watchdog.Step();
				w->deadline.Check("watchdog");
			}
		}
	}

	void ConfigTest()
	{
		using namespace hs::world_leader;
		std::vector<std::string> warnings;

		hs::world_leader::Config d = ParseConfig(Json::Value(), warnings);
		TEST_ASSERT(warnings.empty());
		TEST_ASSERT(!d.fence);
		TEST_ASSERT(d.ping_ms == 1000 && d.fence_ms == 5000 && d.kill_after_ms == 8000);
		TEST_ASSERT(d.lock_session_timeout_s == 10 && d.try_ms == 1000 && d.bind_retry_s == 30);

		Json::Value b(Json::objectValue);
		b["fence"]         = true;
		b["holder_id"]     = "world-b";
		b["ping_ms"]       = 500;
		b["fence_ms"]      = 4000;
		b["kill_after_ms"] = 7000;
		b["bind_retry_s"]  = 5;
		hs::world_leader::Config c = ParseConfig(b, warnings);
		TEST_ASSERT(warnings.empty());
		TEST_ASSERT(c.fence);
		TEST_ASSERT_EQUALS(c.holder_id, std::string("world-b"));
		TEST_ASSERT(c.ping_ms == 500 && c.fence_ms == 4000 && c.kill_after_ms == 7000 && c.bind_retry_s == 5);

		// wrong types and ranges keep their defaults, each with a warning
		Json::Value bad(Json::objectValue);
		bad["fence"]     = "yes";
		bad["ping_ms"]   = -1;
		bad["try_ms"]    = "1000";
		bad["holder_id"] = "world b";
		warnings.clear();
		hs::world_leader::Config e = ParseConfig(bad, warnings);
		TEST_ASSERT(!e.fence && e.ping_ms == 1000 && e.try_ms == 1000 && e.holder_id.empty());
		TEST_ASSERT(warnings.size() == 4);

		// the kill must come after the fence: otherwise the three timings keep their defaults
		Json::Value order(Json::objectValue);
		order["fence_ms"]      = 9000;
		order["kill_after_ms"] = 8000;
		warnings.clear();
		hs::world_leader::Config o = ParseConfig(order, warnings);
		TEST_ASSERT(o.fence_ms == 5000 && o.kill_after_ms == 8000 && o.lock_session_timeout_s == 10);
		TEST_ASSERT(warnings.size() == 1);

		Json::Value session(Json::objectValue);
		session["lock_session_timeout_s"] = 5; // 5 s is not above a 5 s fence
		warnings.clear();
		TEST_ASSERT(ParseConfig(session, warnings).lock_session_timeout_s == 10);
		TEST_ASSERT(warnings.size() == 1);

		// a huge unsigned value is refused, not thrown
		Json::Value huge(Json::objectValue);
		huge["ping_ms"] = Json::UInt64(18446744073709551615ULL);
		warnings.clear();
		TEST_ASSERT(ParseConfig(huge, warnings).ping_ms == 1000);
		TEST_ASSERT(warnings.size() == 1);

		warnings.clear();
		ParseConfig(Json::Value("x"), warnings);
		TEST_ASSERT(warnings.size() == 1);
	}

	void HolderIdTest()
	{
		using namespace hs::world_leader;
		TEST_ASSERT(ValidHolderId("world-a"));
		TEST_ASSERT(ValidHolderId("w.1_b-2"));
		TEST_ASSERT(!ValidHolderId(""));
		TEST_ASSERT(!ValidHolderId("a'b"));
		TEST_ASSERT(!ValidHolderId(std::string(65, 'a')));
		TEST_ASSERT_EQUALS(DefaultHolderId("box 1"), std::string("world-box_1"));
		TEST_ASSERT(DefaultHolderId(std::string(100, 'h')).size() == 64);

		hs::world_leader::Config c;
		std::string err;
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, nullptr, "m1", err), std::string("world-m1"));
		c.holder_id = "world-a";
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, "", "m1", err), std::string("world-a"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, "world-b", "m1", err), std::string("world-b")); // the env wins
		TEST_ASSERT(!ResolveHolderId(c, "bad id", "m1", err));
		TEST_ASSERT(err.find(kHolderIdEnv) != std::string::npos);

		// D5-5: a world entry other than "world" adds its name; the env still wins
		hs::world_leader::Config plain;
		TEST_ASSERT_EQUALS(*ResolveHolderId(plain, nullptr, "m1", err, "world"), std::string("world-m1"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(plain, nullptr, "m1", err, "world-b"), std::string("world-m1-world-b"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(plain, "world-x", "m1", err, "world-b"), std::string("world-x"));
		// two long names (dev releases' world-<name>) that share their first 25 characters stay apart
		const auto a = *ResolveHolderId(plain, nullptr, "m1", err, "world-feature-content-feed-test-a");
		const auto b = *ResolveHolderId(plain, nullptr, "m1", err, "world-feature-content-feed-test-b");
		TEST_ASSERT(a != b);
		TEST_ASSERT(ValidHolderId(a) && ValidHolderId(b));
		TEST_ASSERT_EQUALS(a.size(), std::string("world-m1").size() + kNodeSuffixMax);
		TEST_ASSERT_EQUALS(a.substr(0, 31), std::string("world-m1-world-feature-content-"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(plain, nullptr, "m1", err, "world-feature-content-feed-test-a"), a); // stable
		// a long machine name: the id is cut, the suffix (with its hash) kept
		const auto c1 = *ResolveHolderId(plain, nullptr, std::string(100, 'h'), err, "world-feature-content-feed-test-a");
		const auto c2 = *ResolveHolderId(plain, nullptr, std::string(100, 'h'), err, "world-feature-content-feed-test-b");
		TEST_ASSERT(c1.size() == 64 && c2.size() == 64 && c1 != c2);
	}

	void DeadlineFenceOnTest()
	{
		using namespace hs::world_leader;
		FakeClock clock;
		FakeFencer fencer;
		FakeReporter rep;
		hs::world_leader::Config cfg;
		cfg.fence = true;
		Deadline d(cfg, clock, fencer, rep);

		// not armed (a standby): never expired, whatever the time
		clock.now += 60000;
		TEST_ASSERT(!d.Expired(clock.now));
		TEST_ASSERT(d.Check("write gate"));

		d.Arm(clock.now);
		const int64_t t0 = clock.now;
		TEST_ASSERT(!d.Expired(t0 + 4999));
		TEST_ASSERT(d.Expired(t0 + 5000)); // the gate closes at 5 s

		// a ping sent at 1 s that succeeded moves the deadline to 6 s; an older one never moves it back
		d.PingOk(t0 + 1000);
		d.PingOk(t0 + 500);
		TEST_ASSERT(d.LastOk() == t0 + 1000);
		TEST_ASSERT(!d.Expired(t0 + 5999));
		TEST_ASSERT(d.Expired(t0 + 6000));

		clock.now = t0 + 5999;
		TEST_ASSERT(d.Check("main loop"));
		TEST_ASSERT(fencer.reasons.empty());
		clock.now = t0 + 6000;
		TEST_ASSERT(!d.Check("main loop"));
		TEST_ASSERT(fencer.reasons.size() == 1);
		TEST_ASSERT(fencer.reasons[0].find("main loop") != std::string::npos);
		TEST_ASSERT(d.Fenced());

		// once fenced, every check refuses and the fencer is not called again; a late ping does not reopen it
		d.PingOk(clock.now);
		TEST_ASSERT(!d.Check("write gate"));
		TEST_ASSERT(!d.Fail("anything"));
		TEST_ASSERT(fencer.reasons.size() == 1);
		TEST_ASSERT(d.WouldFenceCount() == 0);
	}

	void DeadlineFenceOffTest()
	{
		using namespace hs::world_leader;
		FakeClock clock;
		FakeFencer fencer;
		FakeReporter rep;
		hs::world_leader::Config cfg; // fence false
		Deadline d(cfg, clock, fencer, rep);
		d.Arm(clock.now);
		const int64_t t0 = clock.now;

		clock.now = t0 + 5000;
		TEST_ASSERT(d.Check("watchdog"));   // logs, does not exit
		TEST_ASSERT(d.Check("main loop"));  // same episode: no second line
		TEST_ASSERT(d.Check("write gate"));
		TEST_ASSERT(d.Fail("the leader lock is free"));
		TEST_ASSERT(fencer.reasons.empty());
		TEST_ASSERT(!d.Fenced());
		TEST_ASSERT(d.WouldFenceCount() == 1);
		TEST_ASSERT(rep.Count("would fence") == 1);

		// a successful ping ends the episode; the next stall logs again
		d.PingOk(clock.now);
		TEST_ASSERT(d.Check("watchdog"));
		TEST_ASSERT(d.WouldFenceCount() == 1);
		clock.now += 5000;
		TEST_ASSERT(d.Check("watchdog"));
		TEST_ASSERT(d.WouldFenceCount() == 2);
	}

	void StandbyTakesFreeLockTest()
	{
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);

		TEST_ASSERT(!a.watchdog.Leader());
		a.watchdog.Step();
		TEST_ASSERT(a.watchdog.Leader());
		TEST_ASSERT(a.watchdog.WorldEpoch() == 1);
		TEST_ASSERT(a.watchdog.HolderEpoch() == 1);
		TEST_ASSERT(a.deadline.Armed());
		TEST_ASSERT(s.locks["hs_world_leader"] == a.store.conn);

		const auto& row = s.holders["world-a"].row;
		TEST_ASSERT(row.role == hs::world_leader::kRoleLeader);
		TEST_ASSERT(row.lock_conn_id == a.store.conn);
		TEST_ASSERT(row.pid == 11 && row.proc_start == 5011 && row.machine == "m1" && row.build == "test");

		// the main connection id reaches the row with the next ping
		a.watchdog.SetMainConnId(777);
		Run(clock, clock.now + 1100, {&a});
		TEST_ASSERT(s.holders["world-a"].row.main_conn_id == 777);
		TEST_ASSERT(a.fencer.reasons.empty());
		TEST_ASSERT(a.reporter.errors.empty());

		// a minute of pings: still leader, never fenced, heartbeat fresh
		Run(clock, clock.now + 60000, {&a});
		TEST_ASSERT(a.watchdog.Leader());
		TEST_ASSERT(a.fencer.reasons.empty());
		TEST_ASSERT(clock.now - s.holders["world-a"].heartbeat <= 1000);
	}

	void CrashedLeaderTest()
	{
		// kill -9 of the leader: the kernel closes its socket and the DB frees the lock at once; the standby leads at
		// its next try (under try_ms) with world_epoch one higher
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		World b(s, clock, procs, "world-b", true, 12);
		procs.procs[11] = {'S', 5011};
		procs.procs[12] = {'S', 5012};

		a.watchdog.Step();
		TEST_ASSERT(a.watchdog.Leader());
		Run(clock, clock.now + 20000, {&a, &b});
		TEST_ASSERT(a.watchdog.Leader());
		TEST_ASSERT(!b.watchdog.Leader());
		TEST_ASSERT(s.holders["world-b"].row.role == hs::world_leader::kRoleStandby);
		TEST_ASSERT(s.kills.empty());

		s.EndSession(a.store.conn); // the crash
		procs.procs.erase(11);
		const int64_t crash = clock.now;
		while (!b.watchdog.Leader() && clock.now < crash + 5000) {
			Run(clock, clock.now + 100, {&b});
		}
		TEST_ASSERT(b.watchdog.Leader());
		TEST_ASSERT(clock.now - crash <= 1000);
		TEST_ASSERT(b.watchdog.WorldEpoch() == 2);
		TEST_ASSERT(s.holders["world-b"].row.role == hs::world_leader::kRoleLeader);
		TEST_ASSERT(s.holders["world-a"].row.role == hs::world_leader::kRoleNone); // demoted
		TEST_ASSERT(b.watchdog.Kills().size() == 1);
		TEST_ASSERT(b.watchdog.Kills()[0].second == hs::world_leader::KillOutcome::Gone);
		TEST_ASSERT(procs.killed.empty());
		TEST_ASSERT(s.kills.empty()); // a free lock needs no KILL CONNECTION
	}

	void FrozenLeaderTest()
	{
		// kill -STOP of the leader: its session stays and holds the lock. The standby kills its connections only once
		// its heartbeat is older than 8 s by the DB clock; by then the old leader's gate has been closed for 3 s. Then
		// the new leader SIGKILLs it (same machine, same start time). Had it lived, kill -CONT would fence it at the
		// top of its main loop before any processing.
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		World b(s, clock, procs, "world-b", true, 12);
		procs.procs[11] = {'S', 5011};
		procs.procs[12] = {'S', 5012};
		a.watchdog.SetMainConnId(555);

		a.watchdog.Step();
		Run(clock, clock.now + 3000, {&a, &b});
		const int64_t last_heartbeat = s.holders["world-a"].heartbeat;
		const int64_t a_last_ok      = a.deadline.LastOk();
		procs.procs[11].state        = 'T'; // stopped: a runs no thread from here on

		bool  b_leads_at_8s = true;
		int64_t took         = 0;
		while (!b.watchdog.Leader() && clock.now < last_heartbeat + 20000) {
			Run(clock, clock.now + 100, {&b});
			if (clock.now - last_heartbeat <= 8000 && b.watchdog.Leader()) {
				b_leads_at_8s = false;
			}
			if (b.watchdog.Leader()) {
				took = clock.now;
			}
		}
		TEST_ASSERT(b_leads_at_8s);
		TEST_ASSERT(b.watchdog.Leader());
		TEST_ASSERT(took - last_heartbeat > 8000);
		TEST_ASSERT(took - last_heartbeat <= 9100); // the next try after 8 s
		TEST_ASSERT(!s.kills.empty());
		for (const auto& [when, conn] : s.kills) {
			TEST_ASSERT(when - last_heartbeat > 8000); // never before 8 s
			// the old leader's gate closed at fence_ms, at least 3 s before the kill
			TEST_ASSERT(a.deadline.Expired(when - 3000));
			TEST_ASSERT(when - a_last_ok >= 8000);
		}
		TEST_ASSERT(s.kills.size() == 2); // the lock connection and the main connection
		TEST_ASSERT(s.kills[1].second == 555);
		TEST_ASSERT(b.watchdog.WorldEpoch() == 2);

		// 11.2: same machine, same start time: SIGKILL, and it went
		TEST_ASSERT(procs.killed.size() == 1 && procs.killed[0] == 11);
		TEST_ASSERT(b.watchdog.Kills().size() == 1);
		TEST_ASSERT(b.watchdog.Kills()[0].second == hs::world_leader::KillOutcome::Killed);

		// kill -CONT before the kill landed: the main loop checks first and fences before any processing
		TEST_ASSERT(!a.deadline.Check("main loop"));
		TEST_ASSERT(a.fencer.reasons.size() == 1);
		TEST_ASSERT(a.fencer.reasons[0].find("main loop") != std::string::npos);
		// its pinger does nothing more once fenced (no query reaches the DB)
		const int q = a.store.queries;
		a.watchdog.Step();
		TEST_ASSERT(a.store.queries == q);
		TEST_ASSERT(!a.deadline.Check("write gate"));
	}

	void FrozenLeaderFenceOffTest()
	{
		// the same freeze with the fence off on the old leader: when it wakes it logs "would fence" once and its
		// next ping finds the lock held by the new leader (another line in the same episode is not logged)
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", false, 11, "m-a"); // another machine: nobody SIGKILLs it
		World b(s, clock, procs, "world-b", true, 12, "m-b");
		a.watchdog.Step();
		Run(clock, clock.now + 2000, {&a, &b});
		const int64_t frozen = clock.now;
		while (!b.watchdog.Leader() && clock.now < frozen + 20000) {
			Run(clock, clock.now + 100, {&b});
		}
		TEST_ASSERT(b.watchdog.Leader());
		TEST_ASSERT(a.deadline.Check("main loop")); // logs only
		TEST_ASSERT(a.fencer.reasons.empty());
		TEST_ASSERT(a.deadline.WouldFenceCount() == 1);
		Run(clock, clock.now + 2000, {&a, &b});
		TEST_ASSERT(a.deadline.WouldFenceCount() == 1);
		TEST_ASSERT(a.fencer.reasons.empty());
		TEST_ASSERT(b.fencer.reasons.empty());
		TEST_ASSERT(s.locks["hs_world_leader"] == b.store.conn); // the old leader never takes it back from a holder
	}

	void DbPauseFenceOffTest()
	{
		// docker pause of the DB for 6 s with the fence off: the pings time out (the lock session ends with them), one
		// "would fence" line at 5 s, and the world runs on; when the DB is back the lock is taken again
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", false, 11);
		a.watchdog.Step();
		Run(clock, clock.now + 3000, {&a});
		const uint64_t old_conn = a.store.conn;

		s.down = true;
		Run(clock, clock.now + 6000, {&a});
		s.down = false;
		Run(clock, clock.now + 3000, {&a});

		TEST_ASSERT(a.fencer.reasons.empty());
		TEST_ASSERT(a.deadline.WouldFenceCount() == 1);
		TEST_ASSERT(a.reporter.Count("would fence") == 1);
		TEST_ASSERT(a.watchdog.Leader());
		TEST_ASSERT(s.locks["hs_world_leader"] == a.store.conn);
		TEST_ASSERT(a.store.conn != old_conn);
		TEST_ASSERT(s.holders["world-a"].row.lock_conn_id == a.store.conn);
		TEST_ASSERT(!a.deadline.Expired(clock.now));
	}

	void DbPauseFenceOnTest()
	{
		// the same pause with the fence on: fenced at 5 s after the last good ping, by the watchdog's own check
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		a.watchdog.Step();
		Run(clock, clock.now + 3000, {&a});
		const int64_t last_ok = a.deadline.LastOk();
		s.down = true;
		int64_t fenced_at = 0;
		while (clock.now < last_ok + 10000 && !fenced_at) {
			Run(clock, clock.now + 100, {&a});
			if (!a.fencer.reasons.empty()) {
				fenced_at = clock.now;
			}
		}
		TEST_ASSERT(a.fencer.reasons.size() == 1);
		TEST_ASSERT(fenced_at - last_ok >= 5000 && fenced_at - last_ok <= 5100);
		TEST_ASSERT(a.fencer.reasons[0].find("watchdog") != std::string::npos);
	}

	void HeartbeatDeadlineTest()
	{
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		a.watchdog.Step();
		Run(clock, clock.now + 2000, {&a});
		const auto last_ok = a.deadline.LastOk();
		a.store.fail_write = true;
		Run(clock, last_ok + 4900, {&a});
		TEST_ASSERT(!a.deadline.Fenced());
		TEST_ASSERT(a.deadline.LastOk() == last_ok);
		clock.now = last_ok + 5000;
		TEST_ASSERT(!a.deadline.Check("event loop"));
		TEST_ASSERT(a.fencer.reasons.size() == 1);
		TEST_ASSERT(!a.fencer.reasons.empty() && a.fencer.reasons.front().find("heartbeat failed") != std::string::npos);
	}

	void HeartbeatSessionTest()
	{
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		a.watchdog.Step();
		Run(clock, clock.now + 2000, {&a});
		const auto id = a.watchdog.LockConnId();
		const auto ok = a.deadline.LastOk();

		a.store.fail_write = true;
		Run(clock, clock.now + 1000, {&a});
		TEST_ASSERT(a.deadline.LastOk() == ok);
		a.store.fail_write = false;
		Run(clock, clock.now + 1000, {&a});
		TEST_ASSERT(a.watchdog.LockConnId() == id);
		TEST_ASSERT(a.deadline.LastOk() > ok);

		const auto recovered = a.deadline.LastOk();
		a.store.release_during_write = true;
		Run(clock, clock.now + 1000, {&a});
		TEST_ASSERT(a.deadline.Fenced());
		TEST_ASSERT(a.deadline.LastOk() == recovered);
	}

	void HolderRowTakenOverTest()
	{
		// another process started with this holder id (a new epoch in the row): the heartbeat matches nothing → fence
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		a.watchdog.Step();
		Run(clock, clock.now + 2000, {&a});
		s.holders["world-a"].row.epoch = 99;
		Run(clock, clock.now + 1100, {&a});
		TEST_ASSERT(a.fencer.reasons.size() == 1);
		TEST_ASSERT(a.fencer.reasons[0].find("taken over") != std::string::npos);
	}

	void MissingTablesTest()
	{
		// a first boot before this boot's migrations: the lock works, the row and the epoch come once the tables do
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		s.tables = false;
		World a(s, clock, procs, "world-a", true, 11);
		a.watchdog.Step();
		TEST_ASSERT(a.watchdog.Leader());
		TEST_ASSERT(a.watchdog.WorldEpoch() == 0);
		TEST_ASSERT(!a.watchdog.HolderRowWritten());
		Run(clock, clock.now + 10000, {&a});
		TEST_ASSERT(a.fencer.reasons.empty()); // the pings count without the row
		s.tables = true;
		Run(clock, clock.now + 1100, {&a});
		TEST_ASSERT(a.watchdog.HolderRowWritten());
		TEST_ASSERT(a.watchdog.WorldEpoch() == 1);
		TEST_ASSERT(s.holders["world-a"].row.role == hs::world_leader::kRoleLeader);
		TEST_ASSERT(a.fencer.reasons.empty());
	}

	void OldRowNotKilledTest()
	{
		// a stale leader row whose lock connection does not hold the lock (a leader long gone; the holder now is a
		// world whose row is not written yet) is never a reason to KILL anything
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		HolderRow ghost;
		ghost.holder_id    = "world-old";
		ghost.epoch        = 1;
		ghost.role         = hs::world_leader::kRoleLeader;
		ghost.lock_conn_id = 42;
		ghost.machine      = "m1";
		ghost.pid          = 9;
		s.holders["world-old"] = {ghost, clock.now - 600000};
		const uint64_t holder = s.Connect();
		s.locks["hs_world_leader"] = holder;

		World b(s, clock, procs, "world-b", true, 12);
		Run(clock, clock.now + 30000, {&b});
		TEST_ASSERT(!b.watchdog.Leader());
		TEST_ASSERT(s.kills.empty());
	}

	void SameMachineKillTest()
	{
		using namespace hs::world_leader;
		FakeProcs p;
		HolderRow old;
		old.machine    = "m1";
		old.pid        = 50;
		old.proc_start = 777;

		TEST_ASSERT(KillSameMachineLeader(old, "m2", 60, p, 3000) == KillOutcome::OtherMachine);
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 50, p, 3000) == KillOutcome::Self);
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 60, p, 3000) == KillOutcome::Gone); // no such pid

		p.procs[50] = {'S', 778}; // the pid now belongs to another process
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 60, p, 3000) == KillOutcome::OtherProcess);
		HolderRow no_start = old;
		no_start.proc_start = 0;
		TEST_ASSERT(KillSameMachineLeader(no_start, "m1", 60, p, 3000) == KillOutcome::OtherProcess);
		p.procs[50] = {'S', 0};
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 60, p, 3000) == KillOutcome::StillThere);
		TEST_ASSERT(KillSameMachineLeader(no_start, "m1", 60, p, 3000) == KillOutcome::OtherProcess);
		TEST_ASSERT(p.killed.empty());

		p.procs[50] = {'Z', 777};
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 60, p, 3000) == KillOutcome::Gone);
		TEST_ASSERT(p.killed.empty());

		p.procs[50] = {'T', 777}; // stopped (kill -STOP): SIGKILL still ends it
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 60, p, 3000) == KillOutcome::Killed);
		TEST_ASSERT(p.killed.size() == 1 && p.killed[0] == 50);

		p.procs[50]   = {'S', 777};
		p.ignore_kill = true;
		p.sleeps      = 0;
		TEST_ASSERT(KillSameMachineLeader(old, "m1", 60, p, 100) == KillOutcome::StillThere);
		TEST_ASSERT(p.sleeps == 5); // 20 ms steps up to the wait

		TEST_ASSERT_EQUALS(std::string(KillOutcomeName(KillOutcome::Killed)), std::string("killed"));
	}

	void ProcStatTest()
	{
		using namespace hs::world_leader;
		// fields 4..21 then 22 (start time) and more
		const std::string tail = " 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 987654321 23 24";
		auto st = ParseProcStat("1234 (world) S" + tail);
		TEST_ASSERT(st && st->state == 'S' && st->start_time == 987654321ULL);
		auto odd = ParseProcStat("1234 (a (b) c) d) T" + tail); // the name holds spaces and parentheses
		TEST_ASSERT(odd && odd->state == 'T' && odd->start_time == 987654321ULL);
		TEST_ASSERT(!ParseProcStat(""));
		TEST_ASSERT(!ParseProcStat("1234 (world) S 1 2 3"));
		TEST_ASSERT(!ParseProcStat("1234 (world) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 x9"));
		TEST_ASSERT(SelfProcStart() > 0); // the test process's own
		RealProcesses real;
		auto self = real.Stat(static_cast<uint32_t>(uv_os_getpid()));
		TEST_ASSERT(self && self->start_time == SelfProcStart());
	}

	void WaitForPortTest()
	{
		using namespace hs::world_leader;
		FakeClock clock;
		int       calls = 0;
		auto      sleep = [&](uint32_t ms) { clock.now += ms; };

		TEST_ASSERT(WaitForPort([&] { return ++calls <= 3; }, clock, sleep, 500, 30000));
		TEST_ASSERT(calls == 4);

		const int64_t start = clock.now;
		calls               = 0;
		TEST_ASSERT(!WaitForPort([&] { ++calls; return true; }, clock, sleep, 500, 30000));
		TEST_ASSERT(clock.now - start == 30000);
		TEST_ASSERT(calls == 61);

		calls = 0;
		TEST_ASSERT(!WaitForPort([&] { ++calls; return true; }, clock, sleep, 500, 0)); // bind_retry_s 0: one try
		TEST_ASSERT(calls == 1);
	}

	void FencedMarkerTest()
	{
		using namespace hs::world_leader;
		const auto line = FencedMarkerLine(42, 9001, 75, "no ping\nfor 5 s");
		TEST_ASSERT_EQUALS(line, std::string("pid=42 proc_start=9001 code=75 reason=no ping for 5 s\n"));

		const auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_world_leader_test_{}", uv_os_getpid());
		std::filesystem::remove_all(dir);
		const auto run = (dir / "run").string();
		std::filesystem::create_directories(dir);
		TEST_ASSERT(WriteFencedMarker(run, "world-a", line)); // makes run/
		std::ifstream f(run + "/world-a.fenced", std::ios::binary);
		std::string   back((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		f.close(); // release the Windows file handle before removing the test directory
		TEST_ASSERT_EQUALS(back, line);
		TEST_ASSERT(!WriteFencedMarker((dir / "missing" / "deeper").string(), "x", line));
		std::filesystem::remove_all(dir);
	}

	void SqlTest()
	{
		using namespace hs::world_leader;
		HolderRow r;
		r.holder_id    = "world-a";
		r.epoch        = 7;
		r.role         = kRoleLeader;
		r.lock_conn_id = 101;
		r.main_conn_id = 102;
		r.machine      = "o'box";
		r.pid          = 33;
		r.proc_start   = 44;
		r.build        = "abc";
		const auto sql = WriteHolderSql(r, [](const std::string& s) {
			std::string o;
			for (char c : s) {
				o += c == '\'' ? std::string("\\'") : std::string(1, c);
			}
			return o;
		});
		TEST_ASSERT(sql.find("INSERT INTO hs_holders") == 0);
		TEST_ASSERT(sql.find("VALUES ('world-a', 1, 7, 1, 101, 102, 'o\\'box', 33, 44, 'abc', NOW(3), NOW(3))") !=
			std::string::npos);
		TEST_ASSERT(sql.find("ON DUPLICATE KEY UPDATE kind = VALUES(kind), epoch = VALUES(epoch)") != std::string::npos);
		TEST_ASSERT_EQUALS(HeartbeatSql("world-a", 7, 102),
			std::string("UPDATE hs_holders SET heartbeat_at = NOW(3), main_conn_id = 102 WHERE holder_id = 'world-a' AND "
			            "epoch = 7"));
		TEST_ASSERT_EQUALS(UpdateRoleSql("world-a", 7, 2, 0),
			std::string("UPDATE hs_holders SET role = 2, lock_conn_id = 0, heartbeat_at = NOW(3) WHERE holder_id = "
			            "'world-a' AND epoch = 7"));
		TEST_ASSERT(OtherLeadersSql("world-a").find("WHERE kind = 1 AND role = 1 AND holder_id <> 'world-a'") !=
			std::string::npos);
		TEST_ASSERT(OtherLeadersSql("world-a").find("TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000") !=
			std::string::npos);
		TEST_ASSERT_EQUALS(DemoteOthersSql("world-a"),
			std::string("UPDATE hs_holders SET role = 0 WHERE kind = 1 AND role = 1 AND holder_id <> 'world-a'"));
	}

	static int  s_gate_calls;
	static bool s_gate_answer;
	static DBcore* s_gate_db;
	static bool Gate()
	{
		++s_gate_calls;
		if (s_gate_db) { // a query made by the gate itself (its log line) is not gated again
			DBcore* db = s_gate_db;
			s_gate_db  = nullptr;
			db->QueryDatabase("SELECT 1");
		}
		return s_gate_answer;
	}

	void WriteGateTest()
	{
		DBcore db; // never connected: every statement fails anyway; the gate is asked before each
		s_gate_calls  = 0;
		s_gate_answer = false;
		DBcore::SetQueryGate(&Gate);
		TEST_ASSERT(!DBcore::GateAllows());
		TEST_ASSERT(s_gate_calls == 1);
		auto r = db.QueryDatabase("UPDATE x SET y = 1");
		TEST_ASSERT(!r.Success());
		TEST_ASSERT(s_gate_calls == 2);

		s_gate_db = &db; // re-entry from inside the gate does not ask again
		db.QueryDatabase("SELECT 2");
		TEST_ASSERT(s_gate_calls == 3);

		DBcore::SetQueryGate(nullptr);
		TEST_ASSERT(DBcore::GateAllows());
		db.QueryDatabase("SELECT 3");
		TEST_ASSERT(s_gate_calls == 3);
	}

	void ReleaseTest()
	{
		// orderly shutdown: the lock is released and the row says not leader; a standby leads at its next try
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		World b(s, clock, procs, "world-b", true, 12);
		a.watchdog.Step();
		Run(clock, clock.now + 2000, {&a, &b});
		a.watchdog.Release();
		TEST_ASSERT(!a.watchdog.Leader());
		TEST_ASSERT(s.locks.find("hs_world_leader") == s.locks.end());
		TEST_ASSERT(s.holders["world-a"].row.role == hs::world_leader::kRoleNone);
		Run(clock, clock.now + 1100, {&b});
		TEST_ASSERT(b.watchdog.Leader());
		TEST_ASSERT(b.watchdog.WorldEpoch() == 2);
	}

	// The leader's lock session ends while it runs on (its lock connection's 1 s read timeout, a TCP reset, a DB
	// restart) and a standby is there. Steps until the standby leads, the old leader's fencer standing in for its
	// exit: once fenced, it runs no more and (same machine) its pid is gone. Returns when the standby led, or 0.
	static int64_t RunUntilStandbyLeads(FakeClock& clock, FakeProcs& procs, World& a, World& b, uint32_t a_pid,
		int64_t limit, bool& a_fenced_first, bool& a_gate_closed_first)
	{
		a_fenced_first      = true;
		a_gate_closed_first = true;
		const int64_t until = clock.now + limit;
		while (clock.now < until) {
			clock.now += 100;
			if (a.fencer.reasons.empty()) {
				a.watchdog.Step();
				a.deadline.Check("watchdog");
			}
			if (!a.fencer.reasons.empty()) {
				procs.procs.erase(a_pid); // _exit(75)
			}
			b.watchdog.Step();
			b.deadline.Check("watchdog");
			if (b.watchdog.Leader()) {
				if (a.fencer.reasons.empty()) {
					a_fenced_first = false;
				}
				if (!a.deadline.Fenced() && !a.deadline.Expired(clock.now)) {
					a_gate_closed_first = false;
				}
				return clock.now;
			}
		}
		return 0;
	}

	void LockSessionEndsSameMachineTest()
	{
		// fence on, one machine: the lock is free, but the leader still runs with its gate open, so the standby does
		// not take it; the leader's next pings find the lock lost and fence it; once its process is gone the standby
		// leads at its next try, without killing anything
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11);
		World b(s, clock, procs, "world-b", true, 12);
		procs.procs[11] = {'S', 5011};
		procs.procs[12] = {'S', 5012};
		a.watchdog.Step();
		Run(clock, clock.now + 5000, {&a, &b});
		TEST_ASSERT(a.watchdog.Leader() && !b.watchdog.Leader());

		s.EndSession(a.store.conn); // one ping timed out on the client side
		bool fenced_first = false, gate_closed_first = false;
		const int64_t ended = clock.now;
		const int64_t took  = RunUntilStandbyLeads(clock, procs, a, b, 11, 20000, fenced_first, gate_closed_first);
		TEST_ASSERT(took != 0);
		TEST_ASSERT(fenced_first);
		TEST_ASSERT(gate_closed_first);
		TEST_ASSERT(a.fencer.reasons.size() == 1);
		TEST_ASSERT(a.fencer.reasons[0].find("lock") != std::string::npos);
		TEST_ASSERT(took - ended <= 4000); // a's two pings (lost, then Lost) and b's next try
		TEST_ASSERT(procs.killed.empty());
		TEST_ASSERT(s.kills.empty());
		TEST_ASSERT(b.watchdog.WorldEpoch() == 2);
	}

	void LockSessionEndsOtherMachineTest()
	{
		// fence on, two machines, and the old leader does not fence itself (its pinger is the stuck part: it stops
		// stepping): the standby waits until the old leader's heartbeat is kill_after_ms old by the DB clock, by when
		// its gate has been closed for 3 s
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11, "m-a");
		World b(s, clock, procs, "world-b", true, 12, "m-b");
		a.watchdog.Step();
		Run(clock, clock.now + 5000, {&a, &b});
		const int64_t last_heartbeat = s.holders["world-a"].heartbeat;
		s.EndSession(a.store.conn);

		int64_t took = 0;
		while (!took && clock.now < last_heartbeat + 20000) {
			Run(clock, clock.now + 100, {&b});
			if (b.watchdog.Leader()) {
				took = clock.now;
			}
		}
		TEST_ASSERT(took != 0);
		TEST_ASSERT(took - last_heartbeat > 8000);
		TEST_ASSERT(took - last_heartbeat <= 9100);
		TEST_ASSERT(a.deadline.Expired(took - 3000));
		TEST_ASSERT(s.kills.empty()); // the lock was free: nothing to kill
		bool logged_wait = false;
		for (const auto& l : b.reporter.info) {
			logged_wait = logged_wait || l.find("lock is free but leader [world-a]") != std::string::npos;
		}
		TEST_ASSERT(logged_wait);
	}

	void LockSessionEndsFenceOffTest()
	{
		// the default (fence off), with a standby on the same machine: a one-off end of the leader's lock session is
		// only logged; the leader takes the lock back at its next ping and the standby never leads or kills it
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", false, 11);
		World b(s, clock, procs, "world-b", false, 12);
		procs.procs[11] = {'S', 5011};
		procs.procs[12] = {'S', 5012};
		a.watchdog.Step();
		Run(clock, clock.now + 5000, {&a, &b});
		s.EndSession(a.store.conn);
		Run(clock, clock.now + 30000, {&a, &b});
		TEST_ASSERT(a.watchdog.Leader());
		TEST_ASSERT(!b.watchdog.Leader());
		TEST_ASSERT(s.locks["hs_world_leader"] == a.store.conn);
		TEST_ASSERT(procs.killed.empty());
		TEST_ASSERT(s.kills.empty());
		TEST_ASSERT(a.deadline.WouldFenceCount() == 1);
		TEST_ASSERT(s.holders["world-a"].row.lock_conn_id == a.store.conn);
		TEST_ASSERT(clock.now - s.holders["world-a"].heartbeat <= 1000);
	}

	void OtherMachineCrashTest()
	{
		// kill -9 of a leader on another machine: /proc cannot tell, so the standby waits out kill_after_ms
		FakeClock clock;
		FakeServer s(clock);
		FakeProcs procs;
		World a(s, clock, procs, "world-a", true, 11, "m-a");
		World b(s, clock, procs, "world-b", true, 12, "m-b");
		a.watchdog.Step();
		Run(clock, clock.now + 3000, {&a, &b});
		const int64_t last_heartbeat = s.holders["world-a"].heartbeat;
		s.EndSession(a.store.conn);
		while (!b.watchdog.Leader() && clock.now < last_heartbeat + 20000) {
			Run(clock, clock.now + 100, {&b});
		}
		TEST_ASSERT(b.watchdog.Leader());
		TEST_ASSERT(clock.now - last_heartbeat > 8000 && clock.now - last_heartbeat <= 9100);
		TEST_ASSERT(s.holders["world-a"].row.role == hs::world_leader::kRoleNone);
	}

	void HolderIdClashTest()
	{
		// a second world with the same holder id on the same machine while the first runs: refused, the row untouched
		{
			FakeClock clock;
			FakeServer s(clock);
			FakeProcs procs;
			World a(s, clock, procs, "world-m1", true, 11);
			procs.procs[11] = {'S', 5011};
			procs.procs[12] = {'S', 5012};
			a.watchdog.Step();
			Run(clock, clock.now + 2000, {&a});
			const auto before = s.holders["world-m1"].row;

			World b(s, clock, procs, "world-m1", true, 12);
			Run(clock, clock.now + 5000, {&a, &b});
			TEST_ASSERT(b.watchdog.Refused());
			TEST_ASSERT(!b.watchdog.Leader());
			TEST_ASSERT(b.reporter.Count("in use by a running world") == 1);
			const auto& after = s.holders["world-m1"].row;
			TEST_ASSERT(after.epoch == before.epoch && after.role == hs::world_leader::kRoleLeader && after.pid == 11);
			TEST_ASSERT(a.watchdog.Leader());
			TEST_ASSERT(a.fencer.reasons.empty()); // the leader is not fenced by the clash
			const int q = b.store.queries;
			Run(clock, clock.now + 3000, {&b});
			TEST_ASSERT(b.store.queries == q); // a refused standby does nothing more
		}
		// the same id after the first world died (a restart): its row is taken over at once
		{
			FakeClock clock;
			FakeServer s(clock);
			FakeProcs procs;
			World a(s, clock, procs, "world-m1", true, 11);
			a.watchdog.Step();
			Run(clock, clock.now + 2000, {&a});
			s.EndSession(a.store.conn); // crashed; pid 11 not in procs
			World b(s, clock, procs, "world-m1", true, 12);
			Run(clock, clock.now + 1100, {&b});
			TEST_ASSERT(!b.watchdog.Refused());
			TEST_ASSERT(b.watchdog.Leader());
			TEST_ASSERT(s.holders["world-m1"].row.pid == 12);
		}
		// the same id from another machine with a fresh row: wait until it is kill_after_ms old, then go on
		{
			FakeClock clock;
			FakeServer s(clock);
			FakeProcs procs;
			World a(s, clock, procs, "world-x", true, 11, "m-a");
			a.watchdog.Step();
			Run(clock, clock.now + 2000, {&a});
			s.EndSession(a.store.conn);
			const int64_t last = s.holders["world-x"].heartbeat;
			World b(s, clock, procs, "world-x", true, 12, "m-b");
			while (!b.watchdog.Leader() && clock.now < last + 20000) {
				Run(clock, clock.now + 100, {&b});
				if (clock.now - last <= 8000) {
					TEST_ASSERT(s.holders["world-x"].row.pid == 11);
				}
			}
			TEST_ASSERT(!b.watchdog.Refused());
			TEST_ASSERT(b.watchdog.Leader());
			TEST_ASSERT(b.reporter.Count("fresh hs_holders row") == 1);
			TEST_ASSERT(s.holders["world-x"].row.pid == 12);
		}
	}

	void ProbeHolderProcessTest()
	{
		using namespace hs::world_leader;
		FakeProcs p;
		HolderRow r;
		r.machine    = "m1";
		r.pid        = 50;
		r.proc_start = 777;
		TEST_ASSERT(ProbeHolderProcess(r, "m2", p) == HolderProcess::OtherMachine);
		TEST_ASSERT(ProbeHolderProcess(r, "m1", p) == HolderProcess::Gone);
		p.procs[50] = {'S', 777};
		TEST_ASSERT(ProbeHolderProcess(r, "m1", p) == HolderProcess::Alive);
		p.procs[50] = {'T', 777};
		TEST_ASSERT(ProbeHolderProcess(r, "m1", p) == HolderProcess::Alive); // stopped still counts
		p.procs[50] = {'Z', 777};
		TEST_ASSERT(ProbeHolderProcess(r, "m1", p) == HolderProcess::Gone);
		p.procs[50] = {'S', 778};
		TEST_ASSERT(ProbeHolderProcess(r, "m1", p) == HolderProcess::Gone); // pid reused
		r.proc_start = 0;
		TEST_ASSERT(ProbeHolderProcess(r, "m1", p) == HolderProcess::Unknown);
		TEST_ASSERT(p.killed.empty());
	}

	static int  s_dispatch_calls;
	static bool s_dispatch_answer;
	static bool DispatchGateFn()
	{
		++s_dispatch_calls;
		return s_dispatch_answer;
	}

	void DispatchGateTest()
	{
		TEST_ASSERT(EQ::DispatchAllowed()); // unset: everything runs
		s_dispatch_calls  = 0;
		s_dispatch_answer = false;
		EQ::SetDispatchGate(&DispatchGateFn);
		TEST_ASSERT(!EQ::DispatchAllowed());
		s_dispatch_answer = true;
		TEST_ASSERT(EQ::DispatchAllowed());
		TEST_ASSERT(s_dispatch_calls == 2);
		EQ::SetDispatchGate(nullptr);
		TEST_ASSERT(EQ::DispatchAllowed());
		TEST_ASSERT(s_dispatch_calls == 2);
	}
};

inline int     WorldLeaderTest::s_dispatch_calls  = 0;
inline bool    WorldLeaderTest::s_dispatch_answer = true;

inline int     WorldLeaderTest::s_gate_calls  = 0;
inline bool    WorldLeaderTest::s_gate_answer = true;
inline DBcore* WorldLeaderTest::s_gate_db     = nullptr;
