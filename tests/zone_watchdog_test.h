#pragma once
// Slice H5-4c (docs/server/zone-hosts.md 4.7, zone-state.md 9.1 and 11.1, step5-plan.md 4.3): the crash record's
// line (read back with hs-node's own parser), the thread kind and zone key per thread, the watchdog's override, a real
// fault's record from a child process; the watchdog's decisions on a fake zone stuck in game code (aborts at 60 s, the
// abort stubbed), in Lua, in a DB call (alert only until 300 s), recovery and the host-level DB stall; a real zone
// thread stuck in a tick (seconds, not minutes) and in a DBcore statement; the phase marker from DBcore and from Lua;
// the tick page mirror; hailstorm.json's zone_host.defaults; the shutdown signals blocked and taken on one thread.

#include "common/database.h"
#include "common/dbcore.h"
#include "common/hs_crash_record.h"
#include "common/hs_signals.h"
#include "common/hs_tick_page.h"
#include "common/hs_zone_watch.h"
#include "common/json/json.h"
#include "cppunit/cpptest.h"
#include "hs-node/node_core.h"
#include "zone/lua_phase.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef __linux__
#include <csignal>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define HS_WD_TEST_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define HS_WD_TEST_SANITIZED 1
#endif
#endif
#endif

class ZoneWatchdogTest : public Test::Suite {
	using TickPhase = hs::tickpage::TickPhase;

public:
	ZoneWatchdogTest()
	{
		TEST_ADD(ZoneWatchdogTest::RecordFormatTest);
		TEST_ADD(ZoneWatchdogTest::RecordPerThreadTest);
		TEST_ADD(ZoneWatchdogTest::RecordWriteOnceTest);
		TEST_ADD(ZoneWatchdogTest::RecordFromRealFaultTest);
		TEST_ADD(ZoneWatchdogTest::SettingsTest);
		TEST_ADD(ZoneWatchdogTest::StuckInGameAbortsTest);
		TEST_ADD(ZoneWatchdogTest::StuckInLuaAbortsTest);
		TEST_ADD(ZoneWatchdogTest::StuckInDbAlertsOnlyTest);
		TEST_ADD(ZoneWatchdogTest::DbWaitThenGameTest);
		TEST_ADD(ZoneWatchdogTest::ManySlowStatementsTest);
		TEST_ADD(ZoneWatchdogTest::GameLoopWithStatementsTest);
		TEST_ADD(ZoneWatchdogTest::TeardownTest);
		TEST_ADD(ZoneWatchdogTest::RecoveredTest);
		TEST_ADD(ZoneWatchdogTest::HostDbStallTest);
		TEST_ADD(ZoneWatchdogTest::NotArmedTest);
		TEST_ADD(ZoneWatchdogTest::PhaseScopeTest);
		TEST_ADD(ZoneWatchdogTest::DbcorePhaseTest);
		TEST_ADD(ZoneWatchdogTest::LuaPhaseTest);
		TEST_ADD(ZoneWatchdogTest::TickPageMirrorTest);
		TEST_ADD(ZoneWatchdogTest::RealThreadStuckTest);
		TEST_ADD(ZoneWatchdogTest::RealThreadDbStallTest);
		TEST_ADD(ZoneWatchdogTest::SignalsTest);
	}

private:
	static std::filesystem::path TempDir(const std::string& name)
	{
		auto d = std::filesystem::temp_directory_path() / ("hs_wd_test_" + name + "_" + std::to_string(::getpid()));
		std::filesystem::remove_all(d);
		std::filesystem::create_directories(d);
		return d;
	}

	static std::string ReadAll(const std::filesystem::path& p)
	{
		std::ifstream     f(p, std::ios::binary);
		std::stringstream ss;
		ss << f.rdbuf();
		return ss.str();
	}

	// --- The crash record ---

	void RecordFormatTest()
	{
		char                   buf[512];
		hs::crash::Fields      f;
		f.host        = "zonehost-1";
		f.pid         = 4242;
		f.signal      = 11;
		f.thread_kind = "zone";
		f.zone        = "qeynos2";
		f.instance    = 7;
		f.reason      = "signal";
		f.time        = 1765000000;
		const size_t n = hs::crash::Format(buf, sizeof(buf), f);
		TEST_ASSERT(n > 0 && buf[n - 1] == '\n');
		const std::string line(buf, n);
		TEST_ASSERT_EQUALS(std::string(
			R"({"host":"zonehost-1","pid":4242,"signal":11,"thread_kind":"zone","zone":"qeynos2","instance":7,)"
			R"("reason":"signal","time":1765000000})" "\n"), line);
		auto r = hs::node::ParseCrashRecord(line);
		TEST_ASSERT(r.has_value());
		TEST_ASSERT_EQUALS(4242u, r->pid);
		TEST_ASSERT_EQUALS(11, r->signal);
		TEST_ASSERT_EQUALS(std::string("zone"), r->thread_kind);
		TEST_ASSERT_EQUALS(std::string("qeynos2"), r->zone);
		TEST_ASSERT_EQUALS(7u, r->instance);
		TEST_ASSERT(hs::node::AttributedToZone(*r));

		// no zone: null, not counted against any zone; a quote and a control byte are escaped
		f.zone        = nullptr;
		f.host        = "a\"b\\c\n";
		f.thread_kind = "host";
		f.signal      = -1;
		const size_t m = hs::crash::Format(buf, sizeof(buf), f);
		r              = hs::node::ParseCrashRecord(std::string(buf, m));
		TEST_ASSERT(r.has_value());
		TEST_ASSERT(r->zone.empty());
		TEST_ASSERT_EQUALS(std::string("a\"b\\c\n"), r->host);
		TEST_ASSERT_EQUALS(-1, r->signal);
		TEST_ASSERT(!hs::node::AttributedToZone(*r));
		TEST_ASSERT(std::string(buf, m).find(R"("zone":null)") != std::string::npos);

		// watchdog:db names the zone but is never counted against it
		f.zone   = "qeynos2";
		f.reason = "watchdog:db";
		r        = hs::node::ParseCrashRecord(std::string(buf, hs::crash::Format(buf, sizeof(buf), f)));
		TEST_ASSERT(r.has_value() && r->zone == "qeynos2" && r->reason == "watchdog:db");
		TEST_ASSERT(!hs::node::AttributedToZone(*r));

		// too small: nothing rather than a cut line
		char small[40];
		TEST_ASSERT_EQUALS(size_t(0), hs::crash::Format(small, sizeof(small), f));
	}

	void RecordPerThreadTest()
	{
		hs::crash::ClearWatchdogOverride();
		std::string a, b;
		auto line_of = [](std::string& out, hs::crash::ThreadKind kind, const char* zone, uint32_t inst) {
			hs::crash::SetThreadKind(kind);
			if (zone) {
				hs::crash::SetZoneKey(zone, inst);
			}
			char buf[512];
			out = std::string(buf, hs::crash::FormatForThisThread(buf, sizeof(buf), SIGSEGV, 1));
		};
		std::thread t1([&] { line_of(a, hs::crash::ThreadKind::Zone, "qeynos2", 0); });
		std::thread t2([&] { line_of(b, hs::crash::ThreadKind::Job, nullptr, 0); });
		t1.join();
		t2.join();
		auto ra = hs::node::ParseCrashRecord(a);
		auto rb = hs::node::ParseCrashRecord(b);
		TEST_ASSERT(ra && rb);
		TEST_ASSERT_EQUALS(std::string("zone"), ra->thread_kind);
		TEST_ASSERT_EQUALS(std::string("qeynos2"), ra->zone);
		TEST_ASSERT_EQUALS(std::string("job"), rb->thread_kind);
		TEST_ASSERT(rb->zone.empty());
		TEST_ASSERT_EQUALS(std::string("signal"), ra->reason);

		// a long short name is cut to the key's size, never past it
		std::thread t3([&] {
			hs::crash::SetZoneKey(std::string(80, 'x'), 3);
			TEST_ASSERT_EQUALS(hs::crash::kZoneNameMax, hs::crash::ZoneKeyName().size());
			hs::crash::ClearZoneKey();
			TEST_ASSERT(hs::crash::ZoneKeyName().empty());
		});
		t3.join();

		// the watchdog's override: the stuck zone, kind zone, its reason, whichever thread writes
		hs::crash::SetWatchdogOverride("qcat", 2, "watchdog:lua");
		std::string c;
		std::thread t4([&] { line_of(c, hs::crash::ThreadKind::Host, nullptr, 0); });
		t4.join();
		hs::crash::ClearWatchdogOverride();
		auto rc = hs::node::ParseCrashRecord(c);
		TEST_ASSERT(rc.has_value());
		TEST_ASSERT_EQUALS(std::string("qcat"), rc->zone);
		TEST_ASSERT_EQUALS(2u, rc->instance);
		TEST_ASSERT_EQUALS(std::string("zone"), rc->thread_kind);
		TEST_ASSERT_EQUALS(std::string("watchdog:lua"), rc->reason);
		TEST_ASSERT(hs::node::AttributedToZone(*rc));
	}

	void RecordWriteOnceTest()
	{
#ifdef __linux__
		const auto dir = TempDir("rec");
		std::string error;
		TEST_ASSERT(hs::crash::Open((dir / "crash").string(), "testhost", &error));
		const auto path = std::filesystem::path(hs::crash::RecordPath());
		TEST_ASSERT_EQUALS(std::string("testhost-" + std::to_string(::getpid()) + ".rec"), path.filename().string());
		TEST_ASSERT(!std::filesystem::exists(path)); // made only when a record is written
		std::thread t([this] {
			hs::crash::SetThreadKind(hs::crash::ThreadKind::Zone);
			hs::crash::SetZoneKey("tutorialb", 0);
			TEST_ASSERT(hs::crash::WriteFromHandler(SIGFPE));
			TEST_ASSERT(!hs::crash::WriteFromHandler(SIGFPE)); // once per process
		});
		t.join();
		auto r = hs::node::FindCrashRecord(dir / "crash", static_cast<uint32_t>(::getpid()), 0);
		TEST_ASSERT(r.has_value());
		TEST_ASSERT_EQUALS(std::string("tutorialb"), r->zone);
		TEST_ASSERT_EQUALS(std::string("testhost"), r->host);
		TEST_ASSERT_EQUALS(int(SIGFPE), r->signal);
		hs::crash::CloseForTest();
		TEST_ASSERT(!hs::crash::WriteFromHandler(SIGFPE)); // no record open: nothing
		std::filesystem::remove_all(dir);
#endif
	}

	// A real SIGSEGV on a zone thread of a child process: its handler writes the record (as common/crash.cpp's does,
	// before its gdb dump), and hs-node's reader finds it naming the zone and thread kind zone.
	void RecordFromRealFaultTest()
	{
#if defined(__linux__) && !defined(HS_WD_TEST_SANITIZED)
		const auto dir = TempDir("fault");
		const pid_t pid = ::fork();
		if (pid == 0) {
			std::string error;
			if (!hs::crash::Open((dir / "crash").string(), "faulthost", &error)) {
				::_exit(20);
			}
			std::thread t([] {
				hs::crash::SetThreadKind(hs::crash::ThreadKind::Zone);
				hs::crash::SetZoneKey("qeynos2", 0);
				::signal(SIGSEGV, [](int sig) {
					hs::crash::WriteFromHandler(sig);
					::_exit(3);
				});
				volatile int* volatile p = nullptr;
				*p = 1;
			});
			t.join();
			::_exit(21);
		}
		TEST_ASSERT(pid > 0);
		int st = 0;
		::waitpid(pid, &st, 0);
		TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 3);
		auto r = hs::node::FindCrashRecord(dir / "crash", static_cast<uint32_t>(pid), 0);
		TEST_ASSERT(r.has_value());
		if (r) {
			TEST_ASSERT_EQUALS(int(SIGSEGV), r->signal);
			TEST_ASSERT_EQUALS(std::string("zone"), r->thread_kind);
			TEST_ASSERT_EQUALS(std::string("qeynos2"), r->zone);
			TEST_ASSERT_EQUALS(std::string("signal"), r->reason);
			TEST_ASSERT_EQUALS(std::string("faulthost"), r->host);
		}
		std::filesystem::remove_all(dir);
#endif
	}

	// --- The watchdog ---

	void SettingsTest()
	{
		auto s = hs::watchdog::ParseSettings(Json::Value());
		TEST_ASSERT(s.alert_s == 10 && s.abort_s == 60 && s.db_abort_s == 300);

		Json::Value v;
		v["stuck_alert_seconds"]    = 5;
		v["stuck_abort_seconds"]    = 15;
		v["stuck_db_abort_seconds"] = 120;
		std::vector<std::string> problems;
		s = hs::watchdog::ParseSettings(v, &problems);
		TEST_ASSERT(problems.empty());
		TEST_ASSERT(s.alert_s == 5 && s.abort_s == 15 && s.db_abort_s == 120);

		Json::Value bad;
		bad["stuck_alert_seconds"]    = 0;
		bad["stuck_abort_seconds"]    = "sixty";
		bad["stuck_db_abort_seconds"] = 999999;
		problems.clear();
		s = hs::watchdog::ParseSettings(bad, &problems);
		TEST_ASSERT_EQUALS(size_t(3), problems.size());
		TEST_ASSERT(s.alert_s == 10 && s.abort_s == 60 && s.db_abort_s == 300);

		Json::Value below;
		below["stuck_alert_seconds"] = 30;
		below["stuck_abort_seconds"] = 20;
		problems.clear();
		s = hs::watchdog::ParseSettings(below, &problems);
		TEST_ASSERT_EQUALS(size_t(1), problems.size());
		TEST_ASSERT(s.alert_s == 30 && s.abort_s == 60);

		Json::Value high_alert;
		high_alert["stuck_alert_seconds"] = 90; // the default abort (60) is raised to the alert
		s = hs::watchdog::ParseSettings(high_alert);
		TEST_ASSERT(s.alert_s == 90 && s.abort_s == 90 && s.db_abort_s == 300);
	}

	struct Harness {
		std::vector<hs::watchdog::Event> aborts;
		hs::watchdog::Watchdog           wd;
		explicit Harness(hs::watchdog::Settings s = {})
			: wd(s, nullptr, [this](const hs::watchdog::Event& e) { aborts.push_back(e); })
		{
		}
		static bool Has(const std::vector<hs::watchdog::Event>& ev, hs::watchdog::EventKind k)
		{
			for (const auto& e : ev) {
				if (e.kind == k) {
					return true;
				}
			}
			return false;
		}
	};

	// a zone that ticked once (armed) and then began a tick at `start` in `phase` that never ends
	static hs::watchdog::ZoneWatch* StuckZone(Harness& h, const char* name, TickPhase phase, uint64_t start)
	{
		auto* w = h.wd.Add();
		w->SetKey(2, 0, name);
		w->TickBegin(start - 32);
		w->TickEnd(start);
		w->TickBegin(start);
		w->SetPhase(phase, start);
		return w;
	}

	void StuckInGameAbortsTest()
	{
		Harness    h;
		const auto t0 = uint64_t(1000000);
		StuckZone(h, "qeynos2", TickPhase::Game, t0);
		TEST_ASSERT(h.wd.Check(t0 + 9999).empty());
		auto ev = h.wd.Check(t0 + 10000);
		TEST_ASSERT_EQUALS(size_t(1), ev.size());
		TEST_ASSERT(ev[0].kind == hs::watchdog::EventKind::Stuck);
		TEST_ASSERT_EQUALS(std::string("qeynos2"), ev[0].zone);
		TEST_ASSERT(ev[0].phase == TickPhase::Game);
		TEST_ASSERT(h.wd.Check(t0 + 30000).empty()); // alerted once per episode
		TEST_ASSERT(h.wd.Check(t0 + 59999).empty());
		TEST_ASSERT(h.aborts.empty());
		ev = h.wd.Check(t0 + 60000);
		TEST_ASSERT(Harness::Has(ev, hs::watchdog::EventKind::Abort));
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:game"), h.aborts[0].reason);
		TEST_ASSERT_EQUALS(std::string("qeynos2"), h.aborts[0].zone);
		TEST_ASSERT(h.aborts[0].stuck_ms >= 60000);
		TEST_ASSERT(h.wd.Check(t0 + 61000).empty()); // the abort function runs once
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());

		// code outside a tick (a world message handler) is game code all the same
		Harness h2;
		auto*   w = h2.wd.Add();
		w->SetKey(3, 0, "qcat");
		w->TickBegin(t0 - 32);
		w->TickEnd(t0);
		h2.wd.Check(t0 + 60000);
		TEST_ASSERT_EQUALS(size_t(1), h2.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:game"), h2.aborts[0].reason);
	}

	void StuckInLuaAbortsTest()
	{
		Harness    h;
		const auto t0 = uint64_t(5000);
		StuckZone(h, "qeynos", TickPhase::Lua, t0);
		auto ev = h.wd.Check(t0 + 10000);
		TEST_ASSERT(Harness::Has(ev, hs::watchdog::EventKind::Stuck));
		h.wd.Check(t0 + 60000);
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:lua"), h.aborts[0].reason);
	}

	void StuckInDbAlertsOnlyTest()
	{
		Harness    h;
		const auto t0 = uint64_t(5000);
		StuckZone(h, "qeynos2", TickPhase::Db, t0);
		auto ev = h.wd.Check(t0 + 10000);
		TEST_ASSERT_EQUALS(size_t(1), ev.size());
		TEST_ASSERT(ev[0].kind == hs::watchdog::EventKind::DbStall);
		TEST_ASSERT(h.wd.Check(t0 + 60000).empty()); // no abort at 60 s in a DB call
		TEST_ASSERT(h.wd.Check(t0 + 120000).empty());
		TEST_ASSERT(h.wd.Check(t0 + 299999).empty());
		TEST_ASSERT(h.aborts.empty());
		h.wd.Check(t0 + 300000);
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:db"), h.aborts[0].reason);
	}

	// review fix: a DB wait past the 60 s limit, then the rest of the tick in game code, is no game-code abort; the
	// zone's own code after it counts from the wait's end
	void DbWaitThenGameTest()
	{
		Harness    h;
		const auto t0 = uint64_t(1000000);
		auto*      w  = StuckZone(h, "qeynos2", TickPhase::Game, t0);
		w->SetPhase(TickPhase::Db, t0 + 10);
		TEST_ASSERT(Harness::Has(h.wd.Check(t0 + 10010), hs::watchdog::EventKind::DbStall));
		TEST_ASSERT(h.wd.Check(t0 + 60010).empty());
		w->SetPhase(TickPhase::Game, t0 + 70000); // the statement returned after 69.99 s
		auto ev = h.wd.Check(t0 + 70020);   // the check lands in the tick's tail
		TEST_ASSERT(!Harness::Has(ev, hs::watchdog::EventKind::Stuck));
		TEST_ASSERT(h.aborts.empty());
		TEST_ASSERT_EQUALS(uint64_t(69990), w->DbMs(t0 + 70020));
		// still in game code: 10 ms before the wait plus 9.99 s after it is the 10 s alert
		TEST_ASSERT(!Harness::Has(h.wd.Check(t0 + 79989), hs::watchdog::EventKind::Stuck));
		TEST_ASSERT(Harness::Has(h.wd.Check(t0 + 79990), hs::watchdog::EventKind::Stuck));
		TEST_ASSERT(h.wd.Check(t0 + 129989).empty());
		TEST_ASSERT(h.aborts.empty());
		h.wd.Check(t0 + 129990); // 60 s of the zone's own code
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:game"), h.aborts[0].reason);
		// and the tick ending after the wait clears it all
		Harness h2;
		auto*   q = StuckZone(h2, "qcat", TickPhase::Db, t0);
		q->SetPhase(TickPhase::Game, t0 + 70000);
		q->TickEnd(t0 + 70020);
		h2.wd.Check(t0 + 70500);
		TEST_ASSERT_EQUALS(uint64_t(0), q->DbMs(t0 + 70500));
		TEST_ASSERT(h2.aborts.empty());
	}

	// review fix: a tick of many slow statements, the checks landing between two of them, is a DB stall: no game-code
	// abort; at 300 s without a tick, watchdog:db (never counted)
	void ManySlowStatementsTest()
	{
		Harness    h;
		const auto t0 = uint64_t(1000000);
		auto*      w  = StuckZone(h, "qeynos2", TickPhase::Game, t0);
		uint64_t   t  = t0;
		for (int i = 0; i < 400 && h.aborts.empty(); ++i) {
			w->SetPhase(TickPhase::Db, t);
			w->SetPhase(TickPhase::Game, t + 999);
			t += 1000;
			const auto ev = h.wd.Check(t); // in game, between two statements
			TEST_ASSERT(!Harness::Has(ev, hs::watchdog::EventKind::Stuck));
			if (t - t0 < 300000) {
				TEST_ASSERT(h.aborts.empty());
			}
		}
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:db"), h.aborts[0].reason);
		TEST_ASSERT(h.aborts[0].stuck_ms >= 300000);
	}

	// a loop stuck in the zone's own code that runs a statement now and then is still counted: at 60 s of its own
	// code, even when the check lands in a statement (reported as game)
	void GameLoopWithStatementsTest()
	{
		Harness    h;
		const auto t0 = uint64_t(1000000);
		auto*      w  = StuckZone(h, "qeynos2", TickPhase::Game, t0);
		uint64_t   t  = t0;
		bool       stuck_alerted = false;
		while (h.aborts.empty() && t < t0 + 200000) {
			t += 500; // 500 ms of game code
			w->SetPhase(TickPhase::Db, t);
			t += 500; // 500 ms in a statement: the check lands in it
			stuck_alerted |= Harness::Has(h.wd.Check(t), hs::watchdog::EventKind::Stuck);
			w->SetPhase(TickPhase::Game, t);
		}
		TEST_ASSERT(stuck_alerted); // alerted at 10 s of its own code though every check landed in a statement
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		TEST_ASSERT_EQUALS(std::string("watchdog:game"), h.aborts[0].reason);
		TEST_ASSERT(t - t0 >= 120000 && t - t0 < 121000); // 60 s of game code out of 120 s
	}

	// review fix: the shutdown and the teardown are watched with db_abort_s only
	void TeardownTest()
	{
		const auto t0 = uint64_t(1000000);
		{ // a slow save of every player in the shutdown: no abort at 60 s, watchdog:db at 300 s
			Harness h;
			auto*   w = StuckZone(h, "qeynos2", TickPhase::Boundary, t0);
			w->BeginTeardown(t0 + 5);
			TEST_ASSERT(w->InTeardown());
			for (uint64_t t = t0 + 5; t < t0 + 5 + 299000; t += 1000) {
				w->SetPhase(TickPhase::Db, t);
				w->SetPhase(TickPhase::Boundary, t + 990);
				h.wd.Check(t + 995);
			}
			TEST_ASSERT(h.aborts.empty());
			w->SetPhase(TickPhase::Db, t0 + 5 + 299000);
			h.wd.Check(t0 + 5 + 300000);
			TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
			TEST_ASSERT_EQUALS(std::string("watchdog:db"), h.aborts[0].reason);
		}
		{ // a teardown hung in game code (no second signal coming): alert, then the abort at 300 s, its phase's reason
			Harness h;
			auto*   w = StuckZone(h, "qcat", TickPhase::Idle, t0);
			w->TickEnd(t0 + 10);
			w->BeginTeardown(t0 + 20);
			TEST_ASSERT(Harness::Has(h.wd.Check(t0 + 10020), hs::watchdog::EventKind::Stuck));
			TEST_ASSERT(h.wd.Check(t0 + 60020).empty());
			TEST_ASSERT(h.wd.Check(t0 + 300019).empty());
			h.wd.Check(t0 + 300020);
			TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
			TEST_ASSERT_EQUALS(std::string("watchdog:game"), h.aborts[0].reason);
			TEST_ASSERT_EQUALS(std::string("qcat"), h.aborts[0].zone);
		}
	}

	void RecoveredTest()
	{
		Harness    h;
		const auto t0 = uint64_t(5000);
		auto*      w  = StuckZone(h, "qeynos2", TickPhase::Game, t0);
		TEST_ASSERT(Harness::Has(h.wd.Check(t0 + 12000), hs::watchdog::EventKind::Stuck));
		w->TickEnd(t0 + 20000); // the tick ends after all
		auto ev = h.wd.Check(t0 + 21000);
		TEST_ASSERT_EQUALS(size_t(1), ev.size());
		TEST_ASSERT(ev[0].kind == hs::watchdog::EventKind::Recovered);
		// a new episode alerts again
		w->TickBegin(t0 + 20032);
		TEST_ASSERT(Harness::Has(h.wd.Check(t0 + 30000), hs::watchdog::EventKind::Stuck));
		TEST_ASSERT(h.aborts.empty());
		// quick ticks raise nothing
		Harness h2;
		auto*   q = h2.wd.Add();
		for (uint64_t t = 1000; t < 100000; t += 1000) {
			q->TickBegin(t);
			q->TickEnd(t + 5);
			TEST_ASSERT(h2.wd.Check(t + 500).empty());
		}
	}

	void HostDbStallTest()
	{
		Harness    h;
		const auto t0 = uint64_t(5000);
		StuckZone(h, "a", TickPhase::Db, t0);
		StuckZone(h, "b", TickPhase::Db, t0 + 1000);
		StuckZone(h, "c", TickPhase::Game, t0 + 500000); // ticking fine
		auto ev = h.wd.Check(t0 + 11000);
		int  zone_stalls = 0;
		for (const auto& e : ev) {
			zone_stalls += e.kind == hs::watchdog::EventKind::DbStall;
		}
		TEST_ASSERT_EQUALS(2, zone_stalls);
		TEST_ASSERT(Harness::Has(ev, hs::watchdog::EventKind::HostDbStall));
		TEST_ASSERT(!Harness::Has(h.wd.Check(t0 + 12000), hs::watchdog::EventKind::HostDbStall)); // once per episode
		TEST_ASSERT_EQUALS(size_t(3), h.wd.Count());
	}

	void NotArmedTest()
	{
		Harness h;
		auto*   w = h.wd.Add();
		w->TickBegin(1000); // the first tick never ended: still booting, not watched
		w->SetPhase(TickPhase::Game);
		TEST_ASSERT(h.wd.Check(1000000).empty());
		w->TickEnd(1000032);
		w->TickBegin(1000064);
		w->Disarm(); // not watched any more
		TEST_ASSERT(h.wd.Check(5000000).empty());
		TEST_ASSERT(h.aborts.empty());
		h.wd.Remove(w);
		TEST_ASSERT_EQUALS(size_t(0), h.wd.Count());
	}

	void PhaseScopeTest()
	{
		Harness h;
		auto*   w = h.wd.Add();
		std::thread t([&] {
			TEST_ASSERT(hs::watchdog::CurrentPhase() == TickPhase::Idle); // nothing bound
			{
				hs::watchdog::PhaseScope none(TickPhase::Db); // no watch: no effect, no crash
			}
			hs::watchdog::Bind(w);
			{
				hs::watchdog::TickScope tick;
				TEST_ASSERT(w->Phase() == TickPhase::Boundary);
				hs::watchdog::SetPhase(TickPhase::Game);
				{
					hs::watchdog::PhaseScope lua(TickPhase::Lua);
					TEST_ASSERT(w->Phase() == TickPhase::Lua);
					{
						hs::watchdog::PhaseScope db(TickPhase::Db);
						TEST_ASSERT(w->Phase() == TickPhase::Db);
					}
					TEST_ASSERT(w->Phase() == TickPhase::Lua);
				}
				TEST_ASSERT(w->Phase() == TickPhase::Game);
				TEST_ASSERT(w->TickStart() > w->TickEnd());
			}
			TEST_ASSERT(w->Phase() == TickPhase::Idle);
			TEST_ASSERT(w->Armed());
			TEST_ASSERT(w->TickEnd() >= w->TickStart());
			hs::watchdog::Bind(nullptr);
		});
		t.join();
	}

	struct PhaseDb : DBcore {
		std::vector<TickPhase> seen;
		PhaseDb()
		{
			SetStatementHookForTest([this](std::string_view) -> uint32 {
				seen.push_back(hs::watchdog::CurrentPhase());
				return 0;
			});
		}
	};

	void DbcorePhaseTest()
	{
		Harness h;
		auto*   w = h.wd.Add();
		std::thread t([&] {
			hs::watchdog::Bind(w);
			hs::watchdog::SetPhase(TickPhase::Game);
			PhaseDb db;
			db.QueryDatabase("SELECT 1");
			db.QueryDatabase("UPDATE t SET a = 1");
			TEST_ASSERT(!db.seen.empty());
			for (auto p : db.seen) {
				TEST_ASSERT(p == TickPhase::Db);
			}
			TEST_ASSERT(w->Phase() == TickPhase::Game); // restored after each statement
			hs::watchdog::Bind(nullptr);
		});
		t.join();
	}

	static int RecordPhase(lua_State* L)
	{
		lua_pushinteger(L, static_cast<lua_Integer>(hs::watchdog::CurrentPhase()));
		return 1;
	}

	void LuaPhaseTest()
	{
		Harness h;
		auto*   w = h.wd.Add();
		std::thread t([&] {
			hs::watchdog::Bind(w);
			hs::watchdog::SetPhase(TickPhase::Game);
			lua_State* L = luaL_newstate();
			lua_pushcfunction(L, &ZoneWatchdogTest::RecordPhase);
			TEST_ASSERT_EQUALS(0, hs_lua_pcall(L, 0, 1, 0));
			TEST_ASSERT_EQUALS(lua_Integer(TickPhase::Lua), lua_tointeger(L, -1));
			lua_close(L);
			TEST_ASSERT(w->Phase() == TickPhase::Game);
			hs::watchdog::Bind(nullptr);
		});
		t.join();
	}

	void TickPageMirrorTest()
	{
#ifdef __linux__
		const auto           dir  = TempDir("page");
		const auto           path = (dir / "testhost-1.page").string();
		hs::tickpage::Writer page;
		std::string          error;
		TEST_ASSERT(page.Open(path, "testhost", 2, &error));
		hs::watchdog::Watchdog wd({}, &page, [](const hs::watchdog::Event&) {});
		auto*                  w = wd.Add();
		std::thread t([&] {
			hs::watchdog::Bind(w);
			{
				hs::watchdog::TickScope tick;
			}
			hs::watchdog::SetZoneKey(2, 0, "qeynos2");
			TEST_ASSERT_EQUALS(std::string("qeynos2"), hs::crash::ZoneKeyName()); // the crash key too
			std::this_thread::sleep_for(std::chrono::milliseconds(3)); // the next tick starts after the last one ended
			hs::watchdog::TickScope tick; // a tick that has not ended when the page is read
			hs::watchdog::SetPhase(TickPhase::Lua);
			auto p = hs::tickpage::ReadFile(path, &error);
			TEST_ASSERT(p.has_value());
			if (p) {
				TEST_ASSERT_EQUALS(size_t(1), p->slots.size());
				const auto& s = p->slots[0];
				TEST_ASSERT_EQUALS(std::string("qeynos2"), s.short_name);
				TEST_ASSERT_EQUALS(2u, s.zone_id);
				TEST_ASSERT_EQUALS(uint32_t(TickPhase::Lua), s.phase);
				TEST_ASSERT(s.InTick());
				auto stuck = hs::tickpage::FindStuck(*p, s.tick_start + 60000, 60000);
				TEST_ASSERT(stuck.has_value() && stuck->short_name == "qeynos2");
			}
			hs::watchdog::ClearZoneKey(); // asleep: the slot is free again
			p = hs::tickpage::ReadFile(path, &error);
			TEST_ASSERT(p && p->slots.empty());
			TEST_ASSERT(hs::crash::ZoneKeyName().empty());
			hs::watchdog::Bind(nullptr);
		});
		t.join();
		wd.Remove(w);
		page.Close(true);
		std::filesystem::remove_all(dir);
#endif
	}

	// A real zone thread: ticks, then sticks inside a tick in game code; the host's checks (with real time and 1 s
	// limits) alert and then call the (stubbed) abort naming it. Then the same in a DBcore statement: alert only.
	void RealThreadStuckTest()
	{
		hs::watchdog::Settings s;
		s.alert_s    = 1;
		s.abort_s    = 2;
		s.db_abort_s = 30;
		Harness h(s);
		auto*   w = h.wd.Add();
		std::atomic<bool> release{false};
		std::thread t([&] {
			hs::watchdog::Bind(w);
			hs::watchdog::SetZoneKey(9, 0, "spinzone");
			for (int i = 0; i < 5; ++i) {
				hs::watchdog::TickScope tick;
				hs::watchdog::SetPhase(TickPhase::Game);
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			hs::watchdog::TickScope tick;
			hs::watchdog::SetPhase(TickPhase::Game);
			while (!release.load()) { // stuck in game code
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			hs::watchdog::Bind(nullptr);
		});
		bool alerted = false;
		for (int i = 0; i < 60 && h.aborts.empty(); ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			alerted |= Harness::Has(h.wd.Check(hs::tickpage::MonotonicMs()), hs::watchdog::EventKind::Stuck);
		}
		release.store(true);
		t.join();
		TEST_ASSERT(alerted);
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		if (!h.aborts.empty()) {
			TEST_ASSERT_EQUALS(std::string("spinzone"), h.aborts[0].zone);
			TEST_ASSERT_EQUALS(std::string("watchdog:game"), h.aborts[0].reason);
			TEST_ASSERT(h.aborts[0].stuck_ms >= 2000);
		}
	}

	void RealThreadDbStallTest()
	{
		hs::watchdog::Settings s;
		s.alert_s    = 1;
		s.abort_s    = 1;
		s.db_abort_s = 30;
		Harness h(s);
		auto*   w = h.wd.Add();
		std::atomic<bool> release{false};
		std::atomic<bool> after_db{false};
		std::atomic<bool> release_game{false};
		std::thread t([&] {
			hs::watchdog::Bind(w);
			hs::watchdog::SetZoneKey(9, 0, "dbzone");
			{
				hs::watchdog::TickScope tick;
			}
			struct SlowDb : DBcore {
				explicit SlowDb(std::atomic<bool>& r)
				{
					SetStatementHookForTest([&r](std::string_view) -> uint32 {
						while (!r.load()) {
							std::this_thread::sleep_for(std::chrono::milliseconds(5));
						}
						return 0;
					});
				}
			} db(release);
			hs::watchdog::TickScope tick;
			hs::watchdog::SetPhase(TickPhase::Game);
			db.QueryDatabase("SELECT SLEEP(75)");
			after_db.store(true);
			while (!release_game.load()) { // the rest of the tick, in game code, past the 1 s limit in all
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			hs::watchdog::Bind(nullptr);
		});
		bool db_alert = false;
		for (int i = 0; i < 25; ++i) { // 2.5 s: past the 1 s game abort, which must not fire in a DB call
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			db_alert |= Harness::Has(h.wd.Check(hs::tickpage::MonotonicMs()), hs::watchdog::EventKind::DbStall);
		}
		release.store(true);
		while (!after_db.load()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		// review fix: the tick's tail in game code after the wait is not a game-code abort...
		for (int i = 0; i < 6; ++i) {
			h.wd.Check(hs::tickpage::MonotonicMs());
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		const bool aborted_in_tail = !h.aborts.empty();
		// ...until the zone's own code passes the 1 s limit
		for (int i = 0; i < 40 && h.aborts.empty(); ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			h.wd.Check(hs::tickpage::MonotonicMs());
		}
		release_game.store(true);
		t.join();
		TEST_ASSERT(db_alert);
		TEST_ASSERT(!aborted_in_tail);
		TEST_ASSERT_EQUALS(size_t(1), h.aborts.size());
		if (!h.aborts.empty()) {
			TEST_ASSERT_EQUALS(std::string("watchdog:game"), h.aborts[0].reason);
		}
	}

	// --- Signals ---

	void SignalsTest()
	{
#ifdef __linux__
		std::thread t([this] {
			TEST_ASSERT(hs::signals::BlockShutdownSignals());
			TEST_ASSERT(hs::signals::Blocked(SIGTERM));
			TEST_ASSERT(hs::signals::Blocked(SIGINT));
			TEST_ASSERT(hs::signals::Blocked(SIGHUP));
			TEST_ASSERT(!hs::signals::Blocked(SIGSEGV));
			TEST_ASSERT(!hs::signals::Blocked(SIGALRM));
			TEST_ASSERT_EQUALS(0, hs::signals::TakePending());
			// a TERM to this thread waits, blocked, until the thread takes it
			pthread_kill(pthread_self(), SIGTERM);
			TEST_ASSERT_EQUALS(int(SIGTERM), hs::signals::TakePending());
			TEST_ASSERT_EQUALS(0, hs::signals::TakePending());
			// a thread it starts inherits the mask
			std::thread inner([this] { TEST_ASSERT(hs::signals::Blocked(SIGTERM)); });
			inner.join();
			TEST_ASSERT(!hs::signals::Blocked(SIGABRT));
			TEST_ASSERT(hs::signals::BlockAbortHere());
			TEST_ASSERT(hs::signals::Blocked(SIGABRT));
		});
		t.join();
		TEST_ASSERT(!hs::signals::Blocked(SIGTERM)); // the test process's own thread is untouched
#endif
	}
};
