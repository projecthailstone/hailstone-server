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

// hs-node (docs/server/hot-patch-ops.md 6, slice D5-4a): back-off, the crash window, exits 75/76 not counted,
// port leases with spare blocks, the watchdog's clock, crash record parsing, the tick page, the node block of
// hailstorm.json, hs-control's view of a node, and two runs of the real binary: a re-exec that keeps a child and
// reads its exit status in the new image, and a hung child killed by the watchdog with its crash record read.

#include "hs-control/control_config.h"
#include "hs-control/node_links.h"
#include "hs-node/node_core.h"
#include "hs-node/supervisor.h"

#include "common/hs_node_protocol.h"
#include "common/hs_node_watchdog.h"
#include "common/hs_tick_page.h"
#include "common/json/json.hpp"

#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <uv.h>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>


class HsNodeTest : public Test::Suite {
public:
	HsNodeTest()
	{
		TEST_ADD(HsNodeTest::ConfigTest);
		TEST_ADD(HsNodeTest::SpecTest);
		TEST_ADD(HsNodeTest::ClassifyTest);
		TEST_ADD(HsNodeTest::BackoffTest);
		TEST_ADD(HsNodeTest::CrashWindowTest);
		TEST_ADD(HsNodeTest::FencedTest);
		TEST_ADD(HsNodeTest::ModesAndZoneTest);
		TEST_ADD(HsNodeTest::PortPoolTest);
		TEST_ADD(HsNodeTest::WatchdogTest);
		TEST_ADD(HsNodeTest::CrashRecordTest);
		TEST_ADD(HsNodeTest::TickPageTest);
		TEST_ADD(HsNodeTest::HelpersTest);
		TEST_ADD(HsNodeTest::LinuxSystemTest);
		TEST_ADD(HsNodeTest::PruneLogsTest);
		TEST_ADD(HsNodeTest::ControlSideTest);
		TEST_ADD(HsNodeTest::WatchdogFeedRuleTest);
		TEST_ADD(HsNodeTest::LinkSpecTest);
		TEST_ADD(HsNodeTest::RotateLogInPlaceTest);
		TEST_ADD(HsNodeTest::FailedStartGivesBlockTest);
#ifndef _WIN32
		// These launch /bin/sh and verify Unix process groups, fd 3 and execve.
		// Windows exercises its native job and event handles in tests/portable/windows_child.cpp.
		TEST_ADD(HsNodeTest::ReexecKeepsChildrenTest);
		TEST_ADD(HsNodeTest::WatchdogKillTest);
		TEST_ADD(HsNodeTest::HostEntryTest);
		TEST_ADD(HsNodeTest::GroupLeftoversTest);
#endif
	}

	~HsNodeTest() override
	{
		for (const auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using json = nlohmann::json;
	std::vector<std::filesystem::path> m_dirs;

	std::filesystem::path TempDir()
	{
		static std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_node_test_{:x}", rng());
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

	// build/bin/hs-node, beside this tests binary
	static std::filesystem::path HsNodeBinary()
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

	void ConfigTest()
	{
		using namespace hs::node;
		NodeConfig               c;
		std::vector<std::string> errors, warnings;
		ParseNodeConfig(R"({"zone_host": {"defaults": {"stuck_abort_seconds": 45}},
			"deploy": {"release_key": "keys/release.pub"},
			"node": {"id": "m1-control", "control": ["127.0.0.1:3011"], "ports": "7000-7099", "block": 25,
			"spare_blocks": 1, "hang_kill_ms": 3000, "crash_limit": 3, "crash_window_s": 300, "log_days": 14,
			"mystery": 1,
			"processes": [
				{"name": "world", "bin": "bin/world", "ready_tcp": "127.0.0.1:9001"},
				{"name": "zonehost-1", "bin": "zone", "release": "0123456789abcdef0123456789abcdef01234567",
				 "args": ["--host", "1", "--ports", "{ports}"], "after": ["world"], "ports": "block", "watchdog": true,
				 "kind": "zonehost", "restart": "always"}
			]}})", c, errors, warnings);
		TEST_ASSERT(errors.empty());
		TEST_ASSERT_EQUALS(1u, warnings.size()); // node.mystery
		TEST_ASSERT_EQUALS(std::string("m1-control"), c.id);
		TEST_ASSERT_EQUALS(7000, c.port_low);
		TEST_ASSERT_EQUALS(7099, c.port_high);
		TEST_ASSERT_EQUALS(45, c.stuck_abort_s);
		TEST_ASSERT_EQUALS(std::string("keys/release.pub"), c.release_key);
		TEST_ASSERT_EQUALS(2u, c.processes.size());
		TEST_ASSERT(c.processes[1].watchdog);
		TEST_ASSERT_EQUALS(std::string("block"), c.processes[1].ports);
		TEST_ASSERT_EQUALS(std::string("world"), c.processes[1].after[0]);

		// defaults (step5-plan.md 1.8): block 25, spare 1, hang 3000 ms, 3 in 300 s, 14 days
		NodeConfig d;
		errors.clear();
		ParseNodeConfig("{}", d, errors, warnings);
		TEST_ASSERT(errors.empty());
		TEST_ASSERT_EQUALS(25, d.block);
		TEST_ASSERT_EQUALS(1, d.spare_blocks);
		TEST_ASSERT_EQUALS(3000, d.hang_kill_ms);
		TEST_ASSERT_EQUALS(3, d.crash_limit);
		TEST_ASSERT_EQUALS(300, d.crash_window_s);
		TEST_ASSERT_EQUALS(14, d.log_days);
		TEST_ASSERT_EQUALS(60, d.stuck_abort_s);

		auto bad = [](const std::string& text) {
			NodeConfig               x;
			std::vector<std::string> e, w;
			ParseNodeConfig(text, x, e, w);
			return !e.empty();
		};
		TEST_ASSERT(bad(R"({"node": {"ports": "7099-7000"}})"));
		TEST_ASSERT(bad(R"({"node": {"crash_limit": "3"}})"));
		TEST_ASSERT(bad(R"({"node": {"control": ["nohost"]}})"));
		TEST_ASSERT(bad(R"({"node": {"processes": [{"name": "a", "bin": "x"}, {"name": "a", "bin": "y"}]}})"));
		TEST_ASSERT(bad(R"({"node": {"processes": [{"name": "a", "bin": "x", "after": ["b"]}]}})"));
		TEST_ASSERT(bad("[1]"));
	}

	void SpecTest()
	{
		using namespace hs::node;
		ProcessSpec s;
		std::string error;
		TEST_ASSERT(ParseSpec(json{{"name", "hs-control"}, {"bin", "bin/hs-control"}}, s, error));
		TEST_ASSERT(s.restart == RestartMode::Always);
		TEST_ASSERT(s.autostart);
		TEST_ASSERT_EQUALS(10, s.stop_timeout_s);
		ProcessSpec back;
		TEST_ASSERT(ParseSpec(SpecJson(s), back, error)); // round trip (node.json)
		TEST_ASSERT_EQUALS(s.bin, back.bin);

		auto refused = [&](const json& j) {
			ProcessSpec x;
			std::string e;
			return !ParseSpec(j, x, e) && !e.empty();
		};
		TEST_ASSERT(refused(json{{"name", "World"}, {"bin", "x"}}));            // capitals
		TEST_ASSERT(refused(json{{"name", "-w"}, {"bin", "x"}}));
		TEST_ASSERT(refused(json{{"name", "w"}}));                                // no bin
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "x"}, {"restart", "sometimes"}}));
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "x"}, {"ports", "7000"}}));
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "bin/zone"}, {"release", "abc"}})); // a path with a release
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "x"}, {"ready_tcp", "9001"}}));
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "x"}, {"after", json::array({"w"})}}));
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "x"}, {"colour", "red"}}));
		TEST_ASSERT(refused(json{{"name", "w"}, {"bin", "x"}, {"env", {{"A", 1}}}}));
		TEST_ASSERT(ValidProcessName("zonehost-1"));
		TEST_ASSERT(!ValidProcessName(std::string(65, 'a')));
	}

	void ClassifyTest()
	{
		using namespace hs::node;
		ExitInfo e;
		e.exited = true;
		e.status = 0;
		TEST_ASSERT(Classify(e) == ExitClass::Clean);
		TEST_ASSERT_EQUALS(std::string("exit"), std::string(ReasonName(e)));
		e.status = 1;
		TEST_ASSERT(Classify(e) == ExitClass::Abnormal);
		e.status = 75;
		TEST_ASSERT(Classify(e) == ExitClass::Fenced);
		TEST_ASSERT_EQUALS(std::string("fenced"), std::string(ReasonName(e)));
		e.status = 76;
		TEST_ASSERT(Classify(e) == ExitClass::Fenced);
		ExitInfo sig;
		sig.signal = SIGSEGV;
		TEST_ASSERT(Classify(sig) == ExitClass::Abnormal);
		TEST_ASSERT_EQUALS(std::string("crash"), std::string(ReasonName(sig)));
		sig.hang = true;
		TEST_ASSERT_EQUALS(std::string("hang"), std::string(ReasonName(sig)));
		sig.stop = true; // asked to stop wins over everything
		TEST_ASSERT(Classify(sig) == ExitClass::Stopped);
		TEST_ASSERT_EQUALS(std::string("stop"), std::string(ReasonName(sig)));
	}

	void BackoffTest()
	{
		using namespace hs::node;
		RestartPolicy p(100, 300000); // a high limit: only the back-off here
		uint64_t      now = 1000000;
		const uint64_t want[] = {1000, 2000, 4000, 8000, 16000, 32000, 60000, 60000};
		for (auto w : want) {
			const auto d = p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, now, 500);
			TEST_ASSERT(d.restart);
			TEST_ASSERT_EQUALS(w, d.delay_ms);
			now += d.delay_ms + 500;
		}
		// a run of 60 s or more starts the back-off again at 1 s
		const auto stable = p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, now + 60000, 60000);
		TEST_ASSERT_EQUALS(uint64_t(1000), stable.delay_ms);
		// a start by hand clears it too
		p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, now + 61000, 10);
		p.Reset();
		TEST_ASSERT_EQUALS(uint64_t(1000), p.Backoff());
		TEST_ASSERT(p.Window().empty());
	}

	void CrashWindowTest()
	{
		using namespace hs::node;
		// 3 abnormal exits within 300 s stop the restarts (step5-plan.md 4.37)
		RestartPolicy p(3, 300000);
		auto          d1 = p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 10000, 100);
		auto          d2 = p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 20000, 100);
		TEST_ASSERT(d1.restart && d1.counted && d1.in_window == 1);
		TEST_ASSERT(d2.restart && d2.in_window == 2);
		auto d3 = p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 309000, 100); // 299 s after the first
		TEST_ASSERT(d3.crash_loop);
		TEST_ASSERT(!d3.restart);
		TEST_ASSERT_EQUALS(3, d3.in_window);

		// the same three spread over more than 300 s: the first has left the window
		RestartPolicy q(3, 300000);
		q.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 10000, 100);
		q.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 20000, 100);
		auto e3 = q.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 310000, 100);
		TEST_ASSERT(!e3.crash_loop);
		TEST_ASSERT(e3.restart);
		TEST_ASSERT_EQUALS(2, e3.in_window);

		// the window survives a re-exec (node.json)
		RestartPolicy r(3, 300000);
		r.Load(q.Json());
		TEST_ASSERT_EQUALS(q.Window().size(), r.Window().size());
		TEST_ASSERT_EQUALS(q.Backoff(), r.Backoff());
		TEST_ASSERT(r.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 311000, 100).crash_loop);
	}

	void FencedTest()
	{
		using namespace hs::node;
		// exits 75 and 76 are restarted after 1 s and never counted, however many
		RestartPolicy p(3, 300000);
		for (int i = 0; i < 10; ++i) {
			const auto d = p.OnExit(ExitClass::Fenced, false, RestartMode::Always, 1000 + i * 2000, 100);
			TEST_ASSERT(d.restart);
			TEST_ASSERT(!d.counted);
			TEST_ASSERT(!d.crash_loop);
			TEST_ASSERT_EQUALS(uint64_t(1000), d.delay_ms);
		}
		TEST_ASSERT(p.Window().empty());
		TEST_ASSERT_EQUALS(uint64_t(1000), p.Backoff());
		// and they do not hide real crashes: two crashes, fenced exits between, a third crash stops it
		p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 30000, 100);
		p.OnExit(ExitClass::Fenced, false, RestartMode::Always, 31000, 100);
		p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 32000, 100);
		p.OnExit(ExitClass::Fenced, false, RestartMode::OnFailure, 33000, 100);
		TEST_ASSERT(p.OnExit(ExitClass::Abnormal, false, RestartMode::Always, 34000, 100).crash_loop);
		// a fenced world under "never" stays down
		RestartPolicy n;
		TEST_ASSERT(!n.OnExit(ExitClass::Fenced, false, RestartMode::Never, 1000, 1).restart);
	}

	void ModesAndZoneTest()
	{
		using namespace hs::node;
		RestartPolicy p;
		TEST_ASSERT(p.OnExit(ExitClass::Clean, false, RestartMode::Always, 1000, 10).restart);
		TEST_ASSERT(!p.OnExit(ExitClass::Clean, false, RestartMode::OnFailure, 2000, 10).restart);
		TEST_ASSERT(!p.OnExit(ExitClass::Clean, false, RestartMode::Never, 3000, 10).restart);
		TEST_ASSERT(p.OnExit(ExitClass::Abnormal, false, RestartMode::OnFailure, 4000, 10).restart);
		const auto never = p.OnExit(ExitClass::Abnormal, false, RestartMode::Never, 5000, 10);
		TEST_ASSERT(!never.restart && never.counted);
		TEST_ASSERT(!p.OnExit(ExitClass::Stopped, false, RestartMode::Always, 6000, 10).restart);

		// a zone host crash the crash record pins on a zone: restarted empty at once, never counted (S counts it)
		RestartPolicy z(3, 300000);
		for (int i = 0; i < 5; ++i) {
			const auto d = z.OnExit(ExitClass::Abnormal, true, RestartMode::Always, 1000 + i * 1000, 10);
			TEST_ASSERT(d.restart && !d.counted && !d.crash_loop);
			TEST_ASSERT_EQUALS(uint64_t(1000), d.delay_ms);
		}
		TEST_ASSERT(z.Window().empty());
	}

	void PortPoolTest()
	{
		using namespace hs::node;
		// the test server after D5-4b: 7000-7099, blocks of 25, one spare (step5-plan.md 1.9)
		PortPool pool(7000, 7099, 25, 1);
		TEST_ASSERT_EQUALS(4, pool.Blocks());
		auto a = pool.Take("zonehost-1", false);
		auto b = pool.Take("zonehost-2", false);
		auto c = pool.Take("isolate-1", false);
		TEST_ASSERT(a && b && c);
		TEST_ASSERT_EQUALS(7000, a->low);
		TEST_ASSERT_EQUALS(7024, a->high);
		TEST_ASSERT_EQUALS(7025, b->low);
		TEST_ASSERT(!pool.Take("zonehost-3", false)); // only the spare is left
		auto t = pool.Take("t-host", true);           // a T host may take it
		TEST_ASSERT(t && t->low == 7075 && t->high == 7099);
		TEST_ASSERT(!pool.Take("another", true));     // nothing left at all
		TEST_ASSERT_EQUALS(7000, pool.Take("zonehost-1", false)->low); // the holder gets its own block again
		pool.Give("zonehost-2");
		TEST_ASSERT_EQUALS(1, pool.Free());
		TEST_ASSERT(!pool.Take("zonehost-3", false)); // the freed block is now the spare
		TEST_ASSERT(pool.Take("zonehost-3", true));
		// after a re-exec: the owner's block back, nobody else's
		PortPool again(7000, 7099, 25, 1);
		TEST_ASSERT(again.Restore("zonehost-1", 7000));
		TEST_ASSERT(!again.Restore("zonehost-2", 7000));
		TEST_ASSERT(!again.Restore("zonehost-2", 7010)); // not a block start
		TEST_ASSERT(!again.Restore("zonehost-2", 7100)); // outside
		TEST_ASSERT_EQUALS(7000, again.Held("zonehost-1")->low);
		const auto j = again.Json();
		TEST_ASSERT_EQUALS(3, j["free"].get<int>());
		TEST_ASSERT_EQUALS(std::string("zonehost-1"), j["blocks"][0]["owner"].get<std::string>());
		// a remainder is not a block; no pool, no lease
		TEST_ASSERT_EQUALS(2, PortPool(7000, 7059, 25, 0).Blocks());
		TEST_ASSERT(!PortPool().Take("x", true));
	}

	void WatchdogTest()
	{
		using namespace hs::node;
		Watchdog w(3000, 5000);
		TEST_ASSERT(w.Tick(100000) == Watchdog::Action::None); // never fed: never armed
		w.OnByte(1000);
		TEST_ASSERT(w.Armed());
		TEST_ASSERT(w.Tick(3999) == Watchdog::Action::None);
		w.OnByte(3500);
		TEST_ASSERT(w.Tick(6499) == Watchdog::Action::None);
		TEST_ASSERT(w.Tick(6500) == Watchdog::Action::Abort); // 3 s without a byte
		TEST_ASSERT(w.Fired());
		TEST_ASSERT(w.Tick(7000) == Watchdog::Action::None);   // once
		TEST_ASSERT(w.Tick(11499) == Watchdog::Action::None);
		TEST_ASSERT(w.Tick(11500) == Watchdog::Action::Kill);  // 5 s after the abort
		TEST_ASSERT(w.Tick(20000) == Watchdog::Action::None);  // once
		w.Reset();
		TEST_ASSERT(!w.Armed() && !w.Fired());
	}

	void CrashRecordTest()
	{
		using namespace hs::node;
		const auto r = ParseCrashRecord(
			"garbage\n"
			R"({"host":"zonehost-1","pid":4242,"signal":11,"thread_kind":"zone","zone":"qeynos2","instance":0,"reason":"signal","time":1765000000})"
			"\n{\"not\": \"a record\"}\n"
		);
		TEST_ASSERT(r.has_value());
		TEST_ASSERT_EQUALS(4242u, r->pid);
		TEST_ASSERT_EQUALS(11, r->signal);
		TEST_ASSERT_EQUALS(std::string("zone"), r->thread_kind);
		TEST_ASSERT_EQUALS(std::string("qeynos2"), r->zone);
		TEST_ASSERT(AttributedToZone(*r));
		TEST_ASSERT(!ParseCrashRecord("").has_value());
		TEST_ASSERT(!ParseCrashRecord("{\"pid\": -1}").has_value());

		auto tagged = *r;
		tagged.thread_kind = "network";
		TEST_ASSERT(!AttributedToZone(tagged));
		tagged.thread_kind = "job";
		TEST_ASSERT(AttributedToZone(tagged));
		auto db = *r;
		db.reason = "watchdog:db"; // a DB stall is never a zone's
		TEST_ASSERT(!AttributedToZone(db));
		auto host = *r;
		host.zone.clear(); // the host thread
		TEST_ASSERT(!AttributedToZone(host));
		const auto null_zone = ParseCrashRecord(R"({"pid":7,"zone":null,"reason":"signal"})");
		TEST_ASSERT(null_zone && null_zone->zone.empty());

		const auto dir = TempDir();
		std::ofstream(dir / "zonehost-1-4242.rec") << r->line << "\n";
		std::ofstream(dir / "zonehost-1-14242.rec") << R"({"pid":14242})" << "\n";
		const auto now   = static_cast<int64_t>(std::time(nullptr));
		const auto found = FindCrashRecord(dir, 4242, now - 60);
		TEST_ASSERT(found && found->zone == "qeynos2");
		TEST_ASSERT(!FindCrashRecord(dir, 4242, now + 3600)); // written before this process started: another's
		TEST_ASSERT(!FindCrashRecord(dir, 242, now - 60));
		TEST_ASSERT(!FindCrashRecord(dir / "missing", 4242, 0));
	}

	void TickPageTest()
	{
		namespace tp   = hs::tickpage;
		const auto dir = TempDir();
		const auto path = tp::PagePath(dir.string(), "zonehost-1", 77);
		TEST_ASSERT_EQUALS((dir / "tick" / "zonehost-1-77.page").string(), path);
		std::filesystem::create_directories(dir / "tick");
		{
			tp::Writer w;
			std::string error;
			TEST_ASSERT(w.Open(path, "zonehost-1", 4, &error));
			const int a = w.Claim(2, 0, "qeynos2");
			const int b = w.Claim(29, 3, "freportn");
			const int c = w.Claim(54, 0, "gfaydark");
			TEST_ASSERT(a == 0 && b == 1 && c == 2);
			w.Begin(a, 1000);
			w.End(a, 1040); // a finished tick
			w.Begin(b, 5000);
			w.SetPhase(b, tp::TickPhase::Lua); // stuck in Lua since 5000
			w.Begin(c, 9000);
			w.SetPhase(c, tp::TickPhase::Db); // in a query since 9000
			const int d = w.Claim(1, 0, "x");
			w.Free(d);
			// the writer dies without unmapping: the file stays
		}
		std::string error;
		const auto  page = tp::ReadFile(path, &error);
		TEST_ASSERT(page.has_value());
		TEST_ASSERT_EQUALS(std::string("zonehost-1"), page->host);
		TEST_ASSERT_EQUALS(4u, page->slot_count);
		TEST_ASSERT_EQUALS(3u, page->slots.size()); // the freed slot is not listed
		TEST_ASSERT(!page->slots[0].InTick());
		TEST_ASSERT(page->slots[1].InTick());
		TEST_ASSERT_EQUALS(std::string("lua"), std::string(tp::PhaseName(page->slots[1].phase)));

		// the oldest unfinished tick past stuck_abort is the cause
		const auto stuck = tp::FindStuck(*page, 70000, 60000);
		TEST_ASSERT(stuck && stuck->short_name == "freportn" && stuck->instance_id == 3);
		TEST_ASSERT(!tp::FindStuck(*page, 64000, 60000)); // nothing 60 s old yet: the hang is the host's
		const auto later = tp::FindStuck(*page, 70000, 1000);
		TEST_ASSERT(later && later->short_name == "freportn"); // the older of two

		// refused: wrong magic, a truncated page
		auto bytes = ReadText(path);
		TEST_ASSERT(!tp::Parse(bytes.substr(0, bytes.size() - 1), &error));
		bytes[0] = 'X';
		TEST_ASSERT(!tp::Parse(bytes, &error));
		TEST_ASSERT(!tp::Parse("short", &error));
	}

	void HelpersTest()
	{
		using namespace hs::node;
		const auto args = ExpandArgs({"--host", "{name}", "--ports", "{ports}", "{unknown}", "a{port_low}b", "{"},
			{{"name", "zonehost-1"}, {"ports", "7000-7024"}, {"port_low", "7000"}});
		TEST_ASSERT_EQUALS(std::string("zonehost-1"), args[1]);
		TEST_ASSERT_EQUALS(std::string("7000-7024"), args[3]);
		TEST_ASSERT_EQUALS(std::string("{unknown}"), args[4]);
		TEST_ASSERT_EQUALS(std::string("a7000b"), args[5]);
		TEST_ASSERT_EQUALS(std::string("{"), args[6]);

		const auto m = ParseSmapsRollup(
			"55d0a0000000-7ffd8a5ff000 ---p 00000000 00:00 0                          [rollup]\n"
			"Rss:              204800 kB\nPss:              150000 kB\nPss_Anon:         100000 kB\n"
			"Shared_Clean:      40000 kB\nPrivate_Clean:      1000 kB\nPrivate_Dirty:    120000 kB\n"
		);
		TEST_ASSERT_EQUALS(uint64_t(204800), m.rss_kb);
		TEST_ASSERT_EQUALS(uint64_t(150000), m.pss_kb);
		TEST_ASSERT_EQUALS(uint64_t(121000), m.private_kb);
		TEST_ASSERT_EQUALS(uint64_t(1234 + 567),
			ParseStatCpuTicks("4242 (zone (odd) name) S 1 4242 4242 0 -1 4194560 100 0 0 0 1234 567 0 0 20 0 9 0"));
		TEST_ASSERT_EQUALS(uint64_t(0), ParseStatCpuTicks("nonsense"));

		int low = 0, high = 0;
		TEST_ASSERT(ParsePortRange("7000-7099", low, high) && low == 7000 && high == 7099);
		TEST_ASSERT(!ParsePortRange("7000", low, high));
		TEST_ASSERT(!ParsePortRange("0-10", low, high));
		std::string host;
		int         port = 0;
		TEST_ASSERT(ParseHostPort("127.0.0.1:3011", host, port) && host == "127.0.0.1" && port == 3011);
		TEST_ASSERT(ParseHostPort("[::1]:3011", host, port) && host == "::1");
		TEST_ASSERT(!ParseHostPort("::1:3011", host, port));
		TEST_ASSERT(!ParseHostPort("host:70000", host, port));
	}

	void PruneLogsTest()
	{
		namespace fs   = std::filesystem;
		const auto dir = TempDir();
		fs::create_directories(dir / "node");
		fs::create_directories(dir / "crash");
		for (const auto* f : {"world.log", "node/zonehost-1.log", "node/zonehost-1.log.20261101-000000",
		                      "crash/zonehost-1-77.rec", "keep.txt", "node/new.log"}) {
			std::ofstream(dir / f) << "x";
		}
		const auto now = fs::file_time_type::clock::now();
		for (const auto* f : {"world.log", "node/zonehost-1.log", "node/zonehost-1.log.20261101-000000",
		                      "crash/zonehost-1-77.rec", "keep.txt"}) {
			fs::last_write_time(dir / f, now - std::chrono::hours(24 * 15));
		}
		TEST_ASSERT_EQUALS(4, hs::node::PruneLogs(dir, 14, now));
		TEST_ASSERT(fs::exists(dir / "keep.txt"));      // not a log
		TEST_ASSERT(fs::exists(dir / "node/new.log"));  // younger than 14 days
		TEST_ASSERT(!fs::exists(dir / "world.log"));
		TEST_ASSERT(!fs::exists(dir / "crash/zonehost-1-77.rec"));
	}

	void LinuxSystemTest()
	{
		using hs::node::LinuxSystem;
		const json expected{{"os", "Linux"}, {"kernel", "6.12.30"}, {"arch", "x86_64"},
		                    {"uptime_s", 0}, {"cpu_count", 16}};
		TEST_ASSERT(LinuxSystem("6.12.30-custom-build", "x86_64", 0, 16) == expected);
		const json detailed{{"os", "Linux"}, {"kernel", "6.12.30"}, {"arch", "x86_64"}, {"uptime_s", 42},
		                   {"cpu_count", 8}, {"platform", "ubuntu"}, {"platform_version", "24.04"},
		                   {"process_count", 38}};
		TEST_ASSERT(LinuxSystem("6.12.30", "x86_64", 42, 8, "ubuntu", "24.04", 38) == detailed);
		TEST_ASSERT(LinuxSystem("6.12.30", "x86_64", 42, 8, "Ubuntu Linux", "24.04 LTS", 1 << 21) ==
		            json({{"os", "Linux"}, {"kernel", "6.12.30"}, {"arch", "x86_64"}, {"uptime_s", 42}, {"cpu_count", 8}}));
		const json minimal{{"os", "Linux"}};
		TEST_ASSERT(LinuxSystem("custom", "unknown-machine", -1, 0) == minimal);
		TEST_ASSERT(LinuxSystem("999999.1.2", "", -1, -1) == minimal);
		TEST_ASSERT(LinuxSystem("6.10.4.9-suffix", "", 2, 1).at("kernel") == "6.10.4");
		TEST_ASSERT(LinuxSystem("6.13-rc2", "", 2, 1).at("kernel") == "6.13");
	}

	void ControlSideTest()
	{
		// hs-control's control block: the 3011 listener
		hs::control::ControlConfig  c;
		hs::control::ConfigProblems p;
		hs::control::ParseControlConfig("{}", c, p);
		TEST_ASSERT_EQUALS(3011, c.host_port);
		TEST_ASSERT_EQUALS(std::string("127.0.0.1"), c.host_listen);
		hs::control::ControlConfig  d;
		hs::control::ConfigProblems q;
		hs::control::ParseControlConfig(R"({"control": {"host_port": 0, "host_listen": "10.77.0.11"}})", d, q);
		TEST_ASSERT(q.errors.empty() && q.warnings.empty());
		TEST_ASSERT_EQUALS(0, d.host_port);
		hs::control::ConfigProblems r;
		hs::control::ParseControlConfig(R"({"control": {"host_port": 70000}})", d, r);
		TEST_ASSERT(!r.errors.empty());

		// a node's record: hello, exits, metrics; an unknown node protocol is shown, never commanded
		using Links = hs::control::NodeLinks;
		Links::Node n;
		n.id = "m1-control";
		Links::ApplyHello(n, json{
			{"node", "m1-control"}, {"machine", "m1"}, {"node_protocol", hs::node::protocol::kNodeProtocol},
			{"build", "abc"}, {"pid", 12}, {"releases", json::array({"r1"})},
			{"processes", json::array({json{{"name", "world"}, {"state", "running"}, {"pid", 100}, {"restarts", 0}}})},
			{"port_pool", json{{"free", 3}}},
		}, 1000);
		TEST_ASSERT(n.connected && Links::Compatible(n));
		TEST_ASSERT(Links::NodeJson(n).at("system").is_null());
		Links::ApplyMetrics(n, json{{"system", {{"os", "Linux"}, {"arch", "x86_64"}, {"hostname", "private"},
			{"kernel", "6.12.3-private"}, {"cpu_count", 4}, {"uptime_s", 600}}}}, 1001);
		const json system_summary{{"os", "Linux"}, {"arch", "x86_64"}, {"kernel", "6.12.3"}, {"cpu_count", 4}, {"uptime_s", 600}};
		TEST_ASSERT(Links::NodeJson(n).at("system") == system_summary);
		Links::ApplyMetrics(n, json{{"system", {{"os", "Linux"}, {"arch", "unknown"}, {"kernel", nullptr},
			{"cpu_count", -1}, {"uptime_s", "invalid"}}}}, 1002);
		TEST_ASSERT(Links::NodeJson(n).at("system") == json({{"os", "Linux"}}));
		const json sample{{"name", "world"}, {"state", "running"}, {"pid", 100}, {"restarts", 0},
			{"started_at", 800}, {"uptime_s", 200}, {"memory", {{"rss_kb", 1024}, {"cpu_pct", 12}}},
			{"ready", true}, {"host_ready", true}, {"watchdog", "armed"}, {"restart", "always"},
			{"ports", "7000-7009"}, {"detail", "prior run"}, {"bin", "world"}};
		Links::ApplyMetrics(n, json{{"processes", json::array({sample})}}, 1001);
		Links::ApplyExit(n, json{{"name", "world"}, {"pid", 100}, {"reason", "fenced"}, {"state", "backoff"},
			{"counted", false}, {"restart_in_ms", 1000}});
		TEST_ASSERT_EQUALS(std::string("backoff"), n.processes[0]["state"].get<std::string>());
		TEST_ASSERT_EQUALS(0, n.processes[0]["pid"].get<int>());
		TEST_ASSERT_EQUALS(1, n.processes[0]["restarts"].get<int>());
		TEST_ASSERT_EQUALS(1u, n.exits.size());
		const auto& ended = n.processes.at(0);
		TEST_ASSERT(ended.at("memory").is_null() && ended.at("started_at").is_null() && ended.at("uptime_s") == 0);
		TEST_ASSERT(ended.at("ready") == false && ended.at("host_ready") == false && ended.at("ports") == "7000-7009");
		const json start{{"name", "world"}, {"pid", 101}, {"at", 1010}, {"restart", true}, {"restarts", 1},
			{"ports", "7010-7019"}};
		Links::ApplyStarted(n, start);
		TEST_ASSERT(n.processes.at(0).at("last_exit").at("reason") == "fenced");
		// A start can also arrive without the prior exit. The old run's
		// sample and readiness must never be attributed to the new pid.
		Links::ApplyMetrics(n, json{{"processes", json::array({sample})}}, 1011);
		Links::ApplyStarted(n, start);
		const auto& fresh = n.processes.at(0);
		TEST_ASSERT(fresh.at("state") == "running" && fresh.at("pid") == 101 && fresh.at("detail") == "");
		TEST_ASSERT(fresh.at("memory").is_null() && fresh.at("started_at").is_null() && fresh.at("uptime_s") == 0);
		TEST_ASSERT(fresh.at("ready") == false && fresh.at("host_ready") == false && fresh.at("watchdog") == "waiting");
		TEST_ASSERT(fresh.at("restart") == "always" && fresh.at("bin") == "world" && fresh.at("restarts") == 1);
		TEST_ASSERT(fresh.at("ports") == "7010-7019");
		const auto before = n.processes;
		Links::ApplyStarted(n, json{{"name", "other"}, {"pid", 102}});
		TEST_ASSERT(n.processes == before);
		for (int i = 0; i < 60; ++i) {
			Links::ApplyExit(n, json{{"name", "other"}, {"reason", "exit"}});
		}
		TEST_ASSERT_EQUALS(Links::kExitsKept, n.exits.size());
		Links::ApplyMetrics(n, json{{"processes", json::array()}}, 2000);
		TEST_ASSERT(n.processes.empty());
		TEST_ASSERT_EQUALS(int64_t(2000), n.metrics_at);
		const auto j = Links::NodeJson(n);
		TEST_ASSERT(j["compatible"].get<bool>());
		n.node_protocol = hs::node::protocol::kNodeProtocol + 1;
		TEST_ASSERT(!Links::Compatible(n));
	}

	// the child's feeder writes while the main loop turned within the stall limit (a zone boot of seconds is no hang)
	void WatchdogFeedRuleTest()
	{
		using hs::node::WatchdogShouldFeed;
		TEST_ASSERT(!WatchdogShouldFeed(0, 5000, 120000));          // the loop never ran: not armed
		TEST_ASSERT(WatchdogShouldFeed(1000, 2000, 120000));
		TEST_ASSERT(WatchdogShouldFeed(1000, 1000 + 30000, 120000)); // a 30 s Zone::Bootup on the main loop
		TEST_ASSERT(WatchdogShouldFeed(1000, 1000 + 120000, 120000));
		TEST_ASSERT(!WatchdogShouldFeed(1000, 1000 + 120001, 120000));
		TEST_ASSERT(WatchdogShouldFeed(5000, 4000, 1000));           // a progress newer than "now" (another thread)
		TEST_ASSERT_EQUALS(hs::node::kDefaultWatchdogStallMs, hs::node::ParseWatchdogStallMs(nullptr));
		TEST_ASSERT_EQUALS(hs::node::kDefaultWatchdogStallMs, hs::node::ParseWatchdogStallMs(""));
		TEST_ASSERT_EQUALS(uint64_t(5000), hs::node::ParseWatchdogStallMs("5"));
		TEST_ASSERT_EQUALS(uint64_t(0), hs::node::ParseWatchdogStallMs("0"));
		TEST_ASSERT_EQUALS(uint64_t(0), hs::node::ParseWatchdogStallMs("3601"));
		TEST_ASSERT_EQUALS(uint64_t(0), hs::node::ParseWatchdogStallMs("2m"));
	}

	// proc.start over the link: a release's binary, never env, cwd or a path
	void LinkSpecTest()
	{
		hs::node::ProcessSpec s;
		std::string           e;
		TEST_ASSERT(hs::node::ParseLinkSpec(json{{"name", "zonehost-2"}, {"release", "r1"}, {"bin", "zone"},
			{"args", json::array({"--host"})}, {"ports", "spare"}, {"watchdog", true}}, s, e));
		TEST_ASSERT_EQUALS(std::string("zone"), s.bin);
		for (const auto& bad : {
			json{{"name", "x"}, {"bin", "/bin/sh"}, {"args", json::array({"-c", "id"})}},  // no release
			json{{"name", "x"}, {"bin", "bin/world"}},                                    // relative path, no release
			json{{"name", "x"}, {"release", "r1"}, {"bin", "../../../bin/sh"}},
			json{{"name", "x"}, {"release", "r1"}, {"bin", ".."}},
			json{{"name", "x"}, {"release", "r1"}, {"bin", "zone"}, {"env", json{{"LD_PRELOAD", "/tmp/x.so"}}}},
			json{{"name", "x"}, {"release", "r1"}, {"bin", "zone"}, {"cwd", "/tmp"}},
			json{{"name", "x"}, {"release", "r1"}, {"bin", "zone"}, {"autostart", false}},
		}) {
			e.clear();
			TEST_ASSERT(!hs::node::ParseLinkSpec(bad, s, e));
			TEST_ASSERT(!e.empty());
		}
		// hailstorm.json's own entries may still use env, cwd and paths
		hs::node::ProcessSpec local;
		TEST_ASSERT(hs::node::ParseSpec(json{{"name", "x"}, {"bin", "/bin/sh"}, {"env", json{{"A", "b"}}}, {"cwd", "/tmp"}}, local, e));
	}

	// a running child's log (held open with O_APPEND): copied and truncated in place; its next write starts the file
	void RotateLogInPlaceTest()
	{
		const auto  dir  = TempDir();
		const auto  path = dir / "world.log";
		std::ofstream log(path, std::ios::binary | std::ios::app);
		TEST_ASSERT(log.good());
		const std::string old_text(2000, 'a');
		log << old_text << std::flush;
		TEST_ASSERT(log.good());
		std::string e;
		TEST_ASSERT(!hs::node::RotateLogInPlace(path, 4096, "s1", e)); // not past the size
		TEST_ASSERT(e.empty());
		TEST_ASSERT(hs::node::RotateLogInPlace(path, 1024, "s1", e));
		TEST_ASSERT(e.empty());
		TEST_ASSERT_EQUALS(old_text, ReadText(dir / "world.log.s1"));
		TEST_ASSERT_EQUALS(uintmax_t(0), std::filesystem::file_size(path));
		log << "new\n";
		log.close();
		TEST_ASSERT(log.good());
		TEST_ASSERT_EQUALS(std::string("new\n"), ReadText(path)); // at the start, no hole before it
		TEST_ASSERT(!hs::node::RotateLogInPlace(dir / "missing.log", 1, "s1", e));
	}

	// a start that fails after taking a port block gives it back; an entry of hailstorm.json is not replaced over the
	// link
	void FailedStartGivesBlockTest()
	{
		namespace fs   = std::filesystem;
		const auto dir = TempDir();
		fs::create_directories(dir / "state");
		fs::create_directories(dir / "logs" / "node");
		hs::node::Supervisor::Options o;
		o.server_dir           = dir.string();
		o.state_dir            = (dir / "state").string();
		o.log_dir              = (dir / "logs").string();
		o.config.id            = "t";
		o.config.machine       = "t";
		o.config.ports         = "7000-7049";
		o.config.port_low      = 7000;
		o.config.port_high     = 7049;
		o.config.block         = 25;
		o.config.spare_blocks  = 1;
		o.release_key_override = "none";
		hs::node::ProcessSpec host;
		host.name  = "host1";
		host.bin   = HsNodeBinary().string();
		TEST_ASSERT(fs::is_regular_file(host.bin));
		host.args  = {"--help"};
		host.ports = "block";
		host.cwd   = (dir / "no-such-folder").string(); // chdir fails in the child, after the block was taken
		o.config.processes = {host};
		host.autostart = false;
		o.config.processes = {host};
		hs::node::Supervisor sup(o);
		std::string error;
		TEST_ASSERT(sup.Start(false, error)); // the table and the loop's handles; the loop is not run here
		const auto free_before = sup.TableJson()["port_pool"]["free"].get<int>();
		TEST_ASSERT_EQUALS(2, free_before); // 2 blocks, none taken
		auto r = sup.StartProcess(json{{"name", "host1"}});
		TEST_ASSERT(!r.ok && !r.refused);
		TEST_ASSERT(r.message.find("no-such-folder") != std::string::npos);
		TEST_ASSERT_EQUALS(free_before, sup.TableJson()["port_pool"]["free"].get<int>());
		r = sup.StartProcess(json{{"name", "host1"}}); // and again: still a block to take
		TEST_ASSERT(r.message.find("no free port block") == std::string::npos);
		TEST_ASSERT_EQUALS(free_before, sup.TableJson()["port_pool"]["free"].get<int>());

		// over the link: no arbitrary command, and a configured entry is never replaced
		auto bad = sup.StartProcess(json{{"name", "x"}, {"bin", "/bin/sh"}, {"args", json::array({"-c", "id"})}});
		TEST_ASSERT(!bad.ok && bad.refused);
		TEST_ASSERT_EQUALS(0, sup.Pid("x"));
		const std::string release(40, 'a');
		auto replace = sup.StartProcess(json{{"name", "host1"}, {"release", release}, {"bin", "zone"}});
		TEST_ASSERT(!replace.ok && replace.refused);
		TEST_ASSERT(replace.message.find("hailstorm.json") != std::string::npos);
		TEST_ASSERT_EQUALS(host.bin, sup.TableJson()["processes"][0]["bin"].get<std::string>());
	}

	// Runs `hs-node <mode> <dir>`; its result.json.
	json RunSelftest(const std::string& mode)
	{
		const auto bin = HsNodeBinary();
		if (!std::filesystem::exists(bin)) {
			std::fprintf(stderr, "hs_node_test: %s is not built\n", bin.c_str());
			return json{{"ok", false}, {"error", "hs-node is not built"}};
		}
		const auto dir = TempDir();
		const auto cmd = fmt::format("'{}' {} '{}' > '{}/out.log' 2>&1", bin.string(), mode, dir.string(), dir.string());
		const int  rc  = std::system(cmd.c_str());
		auto       res = json::parse(ReadText(dir / "result.json"), nullptr, false);
		if (rc != 0 || res.is_discarded()) {
			std::fprintf(stderr, "hs_node_test: %s exited %d\n%s\n%s\n", mode.c_str(), rc, ReadText(dir / "result.json").c_str(),
				ReadText(dir / "out.log").c_str());
		}
		return res.is_discarded() ? json{{"ok", false}} : res;
	}

	// re-exec keeps children and their exit statuses: the child started before the execve exits 7 after it, and the
	// new image (same pid) reads that status with waitpid
	void ReexecKeepsChildrenTest()
	{
		const auto r = RunSelftest("selftest-reexec");
		TEST_ASSERT(r.value("ok", false));
		TEST_ASSERT(r.contains("exit") && r["exit"].value("status", -1) == 7);
		TEST_ASSERT(r.value("node_pid_before", 0) == r.value("node_pid_after", -1));
		TEST_ASSERT(r.value("pid_after_resume", 0) == r.value("child_pid", -1)); // carried over, not restarted
		TEST_ASSERT(r.contains("exit") && r["exit"].value("crash_id", std::string()).size() == 32);
		TEST_ASSERT(r.contains("exit") && r["exit"].value("stack_key", std::string()) == std::string(64, 'b'));
	}

	// the watchdog for real: a child feeds fd 3, writes a crash record and stops feeding; SIGABRT after 500 ms, the
	// exit is a counted hang with the record as its breadcrumb
	void WatchdogKillTest()
	{
		const auto r = RunSelftest("selftest-watchdog");
		TEST_ASSERT(r.value("ok", false));
		if (r.contains("exit")) {
			TEST_ASSERT_EQUALS(std::string("hang"), r["exit"].value("reason", std::string()));
		}
	}

	// H5-6: a zone host entry for real (hs-node selftest-host-entry): proc.started (start, then restart), proc.ready
	// only for the running pid of a zonehost entry, a stop without a signal (the host's own shutdown) with "ack" (for
	// the running pid only, answered at once) that is not restarted, a later TERM after it, the crash-loop stop after 3
	// abnormal exits (plan 4.37), a start by hand in a back-off (not a restart), and hs-node's shutdown sending SIGTERM
	// to a process whose stop without a signal is waiting
	void HostEntryTest()
	{
		const auto r = RunSelftest("selftest-host-entry");
		TEST_ASSERT(r.value("ok", false));
		if (!r.value("ok", false)) {
			std::fprintf(stderr, "hs_node_test: selftest-host-entry: %s\n", r.value("failed", std::string("?")).c_str());
		}
	}

	// D5-4b: an entry killed with SIGKILL leaves a forked child in its process group (Spire's http:serve does);
	// hs-node SIGKILLs it when it reads the exit, so the restart finds the port free
	void GroupLeftoversTest()
	{
		const auto r = RunSelftest("selftest-group");
		TEST_ASSERT(r.value("ok", false));
	}
};
