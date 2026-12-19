/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

// `hs-node leader-check world` (docs/server/world-ha.md 11.1, slice W5-10): its arguments, its query, the exit codes
// it derives from the hs_holders world rows (role, heartbeat age, /proc), and the real binary's answers without a DB
// (usage, no eqemu_config.json, a DB that does not answer).

#include "hs-node/leader_check.h"

#include "common/hs_world_leader.h"

#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <uv.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

class LeaderCheckTest : public Test::Suite {
public:
	LeaderCheckTest()
	{
		TEST_ADD(LeaderCheckTest::ExitCodesTest);
		TEST_ADD(LeaderCheckTest::ParseArgsTest);
		TEST_ADD(LeaderCheckTest::SqlTest);
		TEST_ADD(LeaderCheckTest::LeaderTest);
		TEST_ADD(LeaderCheckTest::HeartbeatAgeTest);
		TEST_ADD(LeaderCheckTest::NotLeaderAndNoRowTest);
		TEST_ADD(LeaderCheckTest::ProcTest);
		TEST_ADD(LeaderCheckTest::TakeoverRowsTest);
		TEST_ADD(LeaderCheckTest::HolderFilterTest);
		TEST_ADD(LeaderCheckTest::BinaryTest);
	}

	~LeaderCheckTest() override
	{
		for (const auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using HolderRow = hs::world_leader::HolderRow;
	std::vector<std::filesystem::path> m_dirs;

	struct FakeProcs : hs::world_leader::Processes {
		std::map<uint32_t, hs::world_leader::ProcStat> stats;
		int                                            stat_calls = 0;
		std::optional<hs::world_leader::ProcStat> Stat(uint32_t pid) override
		{
			++stat_calls;
			auto it = stats.find(pid);
			if (it == stats.end()) {
				return std::nullopt;
			}
			return it->second;
		}
		bool Kill(uint32_t, uint64_t) override { return false; } // leader-check never kills
		void SleepMs(uint32_t) override {}
	};

	static HolderRow Row(const std::string& id, int role, const std::string& machine, uint32_t pid, uint64_t start,
		int64_t age_ms)
	{
		HolderRow r;
		r.holder_id  = id;
		r.role       = role;
		r.machine    = machine;
		r.pid        = pid;
		r.proc_start = start;
		r.age_ms     = age_ms;
		return r;
	}

	static hs::node::leader_check::Options Opts(const std::string& machine = "ctl-a")
	{
		hs::node::leader_check::Options o;
		o.machine = machine;
		return o;
	}

	static bool Contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

	void ExitCodesTest()
	{
		using namespace hs::node::leader_check;
		// step5-plan.md 1.10 and the runbook name these numbers; keepalived only tells 0 from the rest
		TEST_ASSERT_EQUALS(0, kLeader);
		TEST_ASSERT_EQUALS(1, kNotLeader);
		TEST_ASSERT_EQUALS(2, kUsage);
		TEST_ASSERT_EQUALS(3, kStale);
		TEST_ASSERT_EQUALS(4, kNoLocalWorld);
		TEST_ASSERT_EQUALS(5, kCannotCheck);
	}

	void ParseArgsTest()
	{
		using namespace hs::node::leader_check;
		Options     o;
		std::string e;
		TEST_ASSERT(ParseArgs({"world"}, o, e));
		TEST_ASSERT(o.holders.empty() && o.machine.empty() && !o.machine_given && o.max_age_ms == 3000);
		TEST_ASSERT(o.proc == ProcMode::Auto && o.server_dir.empty() && o.db_host.empty() && o.db_port == 0 && !o.quiet);

		TEST_ASSERT(ParseArgs({"world", "--holder", "world-a", "--holder", "world-b", "--machine", "ctl-a.lan",
			"--max-age-ms", "2500", "--proc", "on", "--server", "/server", "--db", "10.77.0.20:3307", "--quiet"}, o, e));
		TEST_ASSERT(o.holders == (std::vector<std::string>{"world-a", "world-b"}));
		TEST_ASSERT(o.machine == "ctl-a.lan" && o.machine_given && o.max_age_ms == 2500 && o.proc == ProcMode::On);
		TEST_ASSERT(o.server_dir == "/server" && o.db_host == "10.77.0.20" && o.db_port == 3307 && o.quiet);

		TEST_ASSERT(ParseArgs({"world", "--db", "db-main", "--proc", "off"}, o, e));
		TEST_ASSERT(o.db_host == "db-main" && o.db_port == 0 && o.proc == ProcMode::Off);

		// a parse starts from the defaults again
		TEST_ASSERT(ParseArgs({"world"}, o, e));
		TEST_ASSERT(o.db_host.empty() && o.proc == ProcMode::Auto);

		const std::vector<std::vector<std::string>> bad = {
			{},
			{"zone"},
			{"world", "--holder"},
			{"world", "--holder", "world a"},
			{"world", "--holder", "w'; DROP TABLE hs_holders; --"},
			{"world", "--holder", std::string(65, 'a')},
			{"world", "--machine", ""},
			{"world", "--machine", "a/b"},
			{"world", "--max-age-ms", "99"},
			{"world", "--max-age-ms", "60001"},
			{"world", "--max-age-ms", "3s"},
			{"world", "--max-age-ms", "-1"},
			{"world", "--proc", "yes"},
			{"world", "--server", ""},
			{"world", "--db", "host:0"},
			{"world", "--db", "host:65536"},
			{"world", "--db", "host:"},
			{"world", "--db", "fd00::1"},
			{"world", "--db", ":3306"},
			{"world", "--bogus"},
			{"world", "world"},
		};
		for (const auto& args : bad) {
			e.clear();
			TEST_ASSERT(!ParseArgs(args, o, e));
			TEST_ASSERT(!e.empty());
		}
	}

	void SqlTest()
	{
		const auto sql = hs::node::leader_check::WorldRowsSql();
		TEST_ASSERT(Contains(sql, "FROM hs_holders WHERE kind = 1"));
		TEST_ASSERT(Contains(sql, "TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000")); // the DB clock only
		TEST_ASSERT(Contains(sql, "SELECT holder_id, role, machine, pid, proc_start,"));
		TEST_ASSERT(!Contains(sql, "?") && !Contains(sql, "{"));
	}

	void LeaderTest()
	{
		using namespace hs::node::leader_check;
		using hs::world_leader::kRoleLeader;
		using hs::world_leader::kRoleStandby;
		FakeProcs procs;
		procs.stats[100] = {'S', 5000};
		procs.stats[200] = {'S', 6000};
		const std::vector<HolderRow> rows = {
			Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 400),
			Row("world-b", kRoleStandby, "ctl-a", 200, 6000, 300),
		};
		auto a = Decide(rows, Opts(), "ctl-a", procs);
		TEST_ASSERT_EQUALS(kLeader, a.code);
		TEST_ASSERT_EQUALS(std::string("world-a"), a.holder_id);
		TEST_ASSERT(Contains(a.line, "leader: world-a on ctl-a (pid 100, heartbeat 400 ms ago)"));

		// the other machine of a pair: its worlds are standbys, or it has none
		const std::vector<HolderRow> pair = {
			Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 400),
			Row("world-b", kRoleStandby, "ctl-b", 300, 7000, 500),
		};
		TEST_ASSERT_EQUALS(kLeader, Decide(pair, Opts("ctl-a"), "ctl-a", procs).code);
		TEST_ASSERT_EQUALS(kNotLeader, Decide(pair, Opts("ctl-b"), "ctl-b", procs).code);
		TEST_ASSERT_EQUALS(kNoLocalWorld, Decide(pair, Opts("ctl-c"), "ctl-c", procs).code);
	}

	void HeartbeatAgeTest()
	{
		using namespace hs::node::leader_check;
		using hs::world_leader::kRoleLeader;
		FakeProcs procs;
		procs.stats[100] = {'S', 5000};
		auto at = [&](int64_t age, uint32_t limit = 3000) {
			auto o       = Opts();
			o.max_age_ms = limit;
			return Decide({Row("world-a", kRoleLeader, "ctl-a", 100, 5000, age)}, o, "ctl-a", procs);
		};
		TEST_ASSERT_EQUALS(kLeader, at(0).code);
		TEST_ASSERT_EQUALS(kLeader, at(2999).code); // "under 3 s old" (world-ha.md 11.1)
		TEST_ASSERT_EQUALS(kStale, at(3000).code);
		TEST_ASSERT_EQUALS(kStale, at(60000).code);
		TEST_ASSERT_EQUALS(kStale, at(INT64_MAX).code); // a NULL age reads as very old
		TEST_ASSERT(Contains(at(4100).line, "heartbeat is 4100 ms old (limit 3000 ms)"));
		TEST_ASSERT_EQUALS(kLeader, at(-5).code); // a DB clock step backwards is not stale
		TEST_ASSERT_EQUALS(kStale, at(1500, 1500).code);
		TEST_ASSERT_EQUALS(kLeader, at(1499, 1500).code);
	}

	void NotLeaderAndNoRowTest()
	{
		using namespace hs::node::leader_check;
		using hs::world_leader::kRoleNone;
		using hs::world_leader::kRoleStandby;
		FakeProcs procs;
		const std::vector<HolderRow> rows = {
			Row("world-a", kRoleNone, "ctl-a", 100, 5000, 90000), // demoted after a crash
			Row("world-b", kRoleStandby, "ctl-a", 200, 6000, 300),
		};
		auto a = Decide(rows, Opts(), "ctl-a", procs);
		TEST_ASSERT_EQUALS(kNotLeader, a.code);
		TEST_ASSERT(Contains(a.line, "world-a none") && Contains(a.line, "world-b standby"));
		TEST_ASSERT(a.holder_id.empty());
		TEST_ASSERT_EQUALS(0, procs.stat_calls); // only a leader row is probed

		auto none = Decide({}, Opts(), "ctl-a", procs);
		TEST_ASSERT_EQUALS(kNoLocalWorld, none.code);
		TEST_ASSERT(Contains(none.line, "machine ctl-a"));
		TEST_ASSERT_EQUALS(kNoLocalWorld, Decide(rows, Opts("CTL-A"), "ctl-a", procs).code); // names match exactly
	}

	void ProcTest()
	{
		using namespace hs::node::leader_check;
		using hs::world_leader::kRoleLeader;
		const auto row = Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 400);
		auto run = [&](FakeProcs& procs, ProcMode mode, const std::string& own, const HolderRow& r) {
			auto o = Opts();
			o.proc = mode;
			return Decide({r}, o, own, procs).code;
		};
		{
			FakeProcs gone; // no such pid: a leader killed -9 whose heartbeat is still fresh
			TEST_ASSERT_EQUALS(kStale, run(gone, ProcMode::Auto, "ctl-a", row));
			TEST_ASSERT_EQUALS(1, gone.stat_calls);
			TEST_ASSERT_EQUALS(kLeader, run(gone, ProcMode::Off, "ctl-a", row));
			// auto: /proc is this host's, the row another host's (keepalived on the host network) -> not probed
			TEST_ASSERT_EQUALS(kLeader, run(gone, ProcMode::Auto, "dockerhost", row));
			TEST_ASSERT_EQUALS(1, gone.stat_calls);
			// on: a shared pid namespace, so the row's pid is probed whatever the host name
			TEST_ASSERT_EQUALS(kStale, run(gone, ProcMode::On, "dockerhost", row));
			auto o = Opts();
			TEST_ASSERT(Contains(Decide({row}, o, "ctl-a", gone).line, "its process (pid 100) is gone"));
		}
		{
			FakeProcs reused; // the pid runs, but it is another process
			reused.stats[100] = {'S', 9999};
			TEST_ASSERT_EQUALS(kStale, run(reused, ProcMode::Auto, "ctl-a", row));
			FakeProcs zombie;
			zombie.stats[100] = {'Z', 5000};
			TEST_ASSERT_EQUALS(kStale, run(zombie, ProcMode::Auto, "ctl-a", row));
			FakeProcs stopped; // kill -STOP: alive by /proc; the heartbeat age catches it 3 s later
			stopped.stats[100] = {'T', 5000};
			TEST_ASSERT_EQUALS(kLeader, run(stopped, ProcMode::Auto, "ctl-a", row));
			auto old = row;
			old.age_ms = 3200;
			TEST_ASSERT_EQUALS(kStale, run(stopped, ProcMode::Auto, "ctl-a", old));
		}
		{
			FakeProcs alive;
			alive.stats[100] = {'R', 7};
			auto no_start      = row;
			no_start.proc_start = 0; // nothing to compare: alive is enough
			TEST_ASSERT_EQUALS(kLeader, run(alive, ProcMode::Auto, "ctl-a", no_start));
			auto pid1 = row;
			pid1.pid  = 1;
			TEST_ASSERT_EQUALS(kStale, run(alive, ProcMode::Auto, "ctl-a", pid1));
		}
	}

	void TakeoverRowsTest()
	{
		using namespace hs::node::leader_check;
		using hs::world_leader::kRoleLeader;
		using hs::world_leader::kRoleStandby;
		FakeProcs procs;
		procs.stats[200] = {'S', 6000};
		// the moment after a same-machine takeover: the old row still says leader (not yet demoted), the new one leads
		const std::vector<HolderRow> rows = {
			Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 9000),
			Row("world-b", kRoleLeader, "ctl-a", 200, 6000, 200),
		};
		auto a = Decide(rows, Opts(), "ctl-a", procs);
		TEST_ASSERT_EQUALS(kLeader, a.code);
		TEST_ASSERT_EQUALS(std::string("world-b"), a.holder_id);

		// before the standby leads: stale, naming the old leader
		const std::vector<HolderRow> before = {
			Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 9000),
			Row("world-b", kRoleStandby, "ctl-a", 200, 6000, 200),
		};
		auto b = Decide(before, Opts(), "ctl-a", procs);
		TEST_ASSERT_EQUALS(kStale, b.code);
		TEST_ASSERT_EQUALS(std::string("world-a"), b.holder_id);

		// across machines: the leader moved to ctl-b; ctl-a's frozen old leader row is stale here, ctl-b leads
		const std::vector<HolderRow> moved = {
			Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 8500),
			Row("world-b", kRoleLeader, "ctl-b", 300, 7000, 100),
		};
		TEST_ASSERT_EQUALS(kStale, Decide(moved, Opts("ctl-a"), "ctl-a", procs).code);
		TEST_ASSERT_EQUALS(kLeader, Decide(moved, Opts("ctl-b"), "ctl-a", procs).code); // auto: ctl-b's pid not probed
	}

	void HolderFilterTest()
	{
		using namespace hs::node::leader_check;
		using hs::world_leader::kRoleLeader;
		using hs::world_leader::kRoleStandby;
		FakeProcs procs;
		procs.stats[100] = {'S', 5000};
		procs.stats[200] = {'S', 6000};
		const std::vector<HolderRow> rows = {
			Row("world-a", kRoleLeader, "ctl-a", 100, 5000, 400),
			Row("world-b", kRoleStandby, "ctl-a", 200, 6000, 300),
		};
		auto o    = Opts("dockerhost"); // --holder alone: the machine is not compared
		o.holders = {"world-b"};
		auto b    = Decide(rows, o, "dockerhost", procs);
		TEST_ASSERT_EQUALS(kNotLeader, b.code);
		TEST_ASSERT(Contains(b.line, "holder world-b"));
		o.holders = {"world-a"};
		TEST_ASSERT_EQUALS(kLeader, Decide(rows, o, "dockerhost", procs).code);
		o.holders = {"world-a", "world-b"};
		TEST_ASSERT_EQUALS(kLeader, Decide(rows, o, "dockerhost", procs).code);
		o.holders = {"world-c"};
		TEST_ASSERT_EQUALS(kNoLocalWorld, Decide(rows, o, "dockerhost", procs).code);
		// --holder and --machine: both must match
		o.holders       = {"world-a"};
		o.machine       = "ctl-b";
		o.machine_given = true;
		TEST_ASSERT_EQUALS(kNoLocalWorld, Decide(rows, o, "dockerhost", procs).code);
		o.machine = "ctl-a";
		TEST_ASSERT_EQUALS(kLeader, Decide(rows, o, "dockerhost", procs).code);
	}

	// ---- the real binary, without a DB ----

	std::filesystem::path TempDir()
	{
		static std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("leader_check_test_{:x}", rng());
		std::filesystem::create_directories(dir);
		m_dirs.push_back(dir);
		return dir;
	}

	static std::string ReadText(const std::filesystem::path& p)
	{
		std::ifstream     f(p, std::ios::binary);
		std::stringstream ss;
		ss << f.rdbuf();
		return ss.str();
	}

	struct Ran {
		int         code = -1;
		std::string out;
		std::string err;
		int64_t     ms   = 0;
	};

	static std::filesystem::path NodePath()
	{
		char path[4096]{};
		size_t len = sizeof(path);
		if (uv_exepath(path, &len) != 0) return {};
#ifdef _WIN32
		return std::filesystem::path(path).parent_path() / "hs-node.exe";
#else
		return std::filesystem::path(path).parent_path() / "hs-node";
#endif
	}

	Ran RunCheck(const std::filesystem::path& dir, const std::string& args)
	{
		std::error_code ec;
		const auto      bin = NodePath();
		Ran             r;
		auto            cmd = fmt::format("'{}' leader-check {} > '{}/out' 2> '{}/err'", bin.string(), args,
			dir.string(), dir.string());
#ifdef _WIN32
		std::replace(cmd.begin(), cmd.end(), static_cast<char>(39), '"');
		cmd = "\"" + cmd + "\"";
#endif
		const auto t0 = std::chrono::steady_clock::now();
		const int  rc = std::system(cmd.c_str());
		r.ms   = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
#ifdef _WIN32
		r.code = rc;
#else
		r.code = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
		r.out  = ReadText(dir / "out");
		r.err  = ReadText(dir / "err");
		return r;
	}

	void BinaryTest()
	{
		using namespace hs::node::leader_check;
		std::error_code ec;
		if (!std::filesystem::exists(NodePath())) {
			std::fprintf(stderr, "leader_check_test: hs-node is not built\n");
			TEST_ASSERT(false);
			return;
		}
		const auto dir = TempDir();

		auto usage = RunCheck(dir, "");
		TEST_ASSERT_EQUALS(kUsage, usage.code);
		TEST_ASSERT(Contains(usage.err, "usage: hs-node leader-check world"));
		TEST_ASSERT(usage.out.empty());
		TEST_ASSERT_EQUALS(kUsage, RunCheck(dir, "db").code);
		TEST_ASSERT_EQUALS(kUsage, RunCheck(dir, "world --proc maybe").code);

		const auto empty = dir / "empty";
		std::filesystem::create_directories(empty);
		auto no_config = RunCheck(dir, fmt::format("world --server '{}'", empty.string()));
		TEST_ASSERT_EQUALS(kCannotCheck, no_config.code);
		TEST_ASSERT(Contains(no_config.out, "cannot check: no ") && Contains(no_config.out, "eqemu_config.json"));
		TEST_ASSERT(no_config.err.empty());
		TEST_ASSERT_EQUALS(kCannotCheck, RunCheck(dir, fmt::format("world --quiet --server '{}'", empty.string())).code);
		TEST_ASSERT(ReadText(dir / "out").empty());

		// a DB that refuses: port 1 on loopback; the password must never reach the output
		const auto srv = dir / "srv";
		std::filesystem::create_directories(srv);
		std::ofstream(srv / "eqemu_config.json") << R"({"server": {"database": {"host": "127.0.0.1", "port": "1",
			"username": "<test-user>", "password": "<redaction-sentinel>", "db": "lc_db"}}})";
		auto refused = RunCheck(dir, fmt::format("world --server '{}'", srv.string()));
		TEST_ASSERT_EQUALS(kCannotCheck, refused.code);
		TEST_ASSERT(Contains(refused.out, "no connection to the player DB at 127.0.0.1:1"));
		TEST_ASSERT(!Contains(refused.out + refused.err, "<redaction-sentinel>"));
		TEST_ASSERT(refused.ms < 5000);
		// exactly one line: the DB layer's own log lines stay off
		TEST_ASSERT_EQUALS(1, static_cast<int>(std::count(refused.out.begin(), refused.out.end(), '\n')));

		// --db overrides the configured host and port
		auto over = RunCheck(dir, fmt::format("world --server '{}' --db 127.0.0.1:2", srv.string()));
		TEST_ASSERT_EQUALS(kCannotCheck, over.code);
		TEST_ASSERT(Contains(over.out, "127.0.0.1:2"));
	}
};
