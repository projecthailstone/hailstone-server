#pragma once
// Slice H5-3a (docs/server/zone-hosts.md 4.1): the per-zone globals are thread_local, a zone thread marks itself,
// pointer globals are ZonePtr, and touching per-zone state on a thread that is not a zone thread is reported. The
// zone's own globals (entity_list, zone, ...) live in the zone program, which the tests do not link: these cases use
// stand-ins declared the same way (thread_local objects with a checking constructor, thread_local constinit
// ZonePtr). Run under TSan by utils/scripts/hs_tsan_tests.sh.
// Slice H5-4a (zone-hosts.md 4.4): the inbox (hs::Inbox) keeps posting order and refuses a post when full; a zone
// thread started by hs::zone_thread::Runner has an 8 MB stack, runs Exec commands only at its tick boundary, in order,
// and reports each back (a throw too); commands still queued when it ends are answered "not run" and later ones are
// refused; a zone that ends before it reported started is a boot failure.

#include "cppunit/cpptest.h"
#include "common/hs_inbox.h"
#include "zone/zone_thread.h"
#include "zone/zone_thread_runner.h"
#include "zone/zone_paused_queue.h"
#include "common/timer.h"

#include <atomic>
#ifdef __linux__
#include <pthread.h>
#include <csignal>
#include <cstdio>
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define HS_ZT_TEST_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define HS_ZT_TEST_SANITIZED 1
#endif
#endif
#ifdef __linux__
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#endif
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <cstring>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace zone_thread_test {

struct Widget {
	int value = 0;
};

// a stand-in for entity_list: built lazily by the thread that first uses it, and its constructor checks the thread
struct PerZoneObject {
	PerZoneObject() { hs::zone_thread::Check("PerZoneObject"); }
	int count = 0;
};

inline thread_local PerZoneObject t_object;

// a stand-in for `zone`, with the checks forced on whatever the build type
inline thread_local constinit BasicZonePtr<Widget, true> t_checked;
// as the zone program declares them (checks only in debug and TSan builds)
inline thread_local constinit ZonePtr<Widget> t_plain;

inline std::atomic<int> g_reported{0};
inline std::string      g_last_what; // written only by the reporting thread, read after join

inline void Record(const char *what)
{
	g_last_what = what ? what : "";
	++g_reported;
}

} // namespace zone_thread_test

class ZoneThreadTest : public Test::Suite {
public:
	ZoneThreadTest()
	{
		TEST_ADD(ZoneThreadTest::ZonePtrIsAPointerTest);
		TEST_ADD(ZoneThreadTest::PerThreadCopiesTest);
		TEST_ADD(ZoneThreadTest::CheckedZonePtrOffThreadTest);
		TEST_ADD(ZoneThreadTest::ConstructorCheckTest);
		TEST_ADD(ZoneThreadTest::ZonePortPerThreadTest);
		TEST_ADD(ZoneThreadTest::InboxOrderTest);
		TEST_ADD(ZoneThreadTest::InboxFullRefusesTest);
		TEST_ADD(ZoneThreadTest::ExecAtBoundaryTest);
		TEST_ADD(ZoneThreadTest::FullZoneInboxBusyTest);
		TEST_ADD(ZoneThreadTest::EndAnswersQueuedTest);
		TEST_ADD(ZoneThreadTest::SelfPostAtStartTest);
		TEST_ADD(ZoneThreadTest::BodyThrowTerminatesTest);
		TEST_ADD(ZoneThreadTest::PausedQueueTest);
		TEST_ADD(ZoneThreadTest::ThawCurrentTimeTest);
		TEST_ADD(ZoneThreadTest::PausedWorldMessagesInOrderTest);
		TEST_ADD(ZoneThreadTest::PauseDeadlineOwnEpochResumesTest);
		TEST_ADD(ZoneThreadTest::PauseDeadlineEpochTakenHoldsTest);
		TEST_ADD(ZoneThreadTest::PauseOwnerUnreadableWaitsTest);
		TEST_ADD(ZoneThreadTest::HoldEndsOnlyWithStopOrAbortTest);
		TEST_ADD(ZoneThreadTest::AbortOfPauseResumesTest);
		TEST_ADD(ZoneThreadTest::TimerFrozenDuringPauseTest);
		TEST_ADD(ZoneThreadTest::HostModeEndsAfterShutdownTest);
		TEST_ADD(ZoneThreadTest::HostModeNoZoneEndsTest);
		TEST_ADD(ZoneThreadTest::TeardownPolicyTest);
		TEST_ADD(ZoneThreadTest::AbandonedHoldHandsOffTest);
		TEST_ADD(ZoneThreadTest::SignalWhileFrozenTest);
		TEST_ADD(ZoneThreadTest::PausedQueueBoundTest);
	}

private:
	template <typename F>
	static void OnThread(F f)
	{
		std::thread t(f);
		t.join();
	}

	// zone->X, *zone, if (zone), zone == nullptr, zone = new, delete zone and Foo(zone) compile and work unchanged
	void ZonePtrIsAPointerTest()
	{
		using namespace zone_thread_test;
		static_assert(std::is_trivially_destructible_v<ZonePtr<Widget>>);
		static_assert(sizeof(ZonePtr<Widget>) == sizeof(Widget *));
		bool ok = false;
		OnThread([&] {
			hs::zone_thread::Mark();
			bool good = t_plain == nullptr && !t_plain;
			t_plain = new Widget;
			t_plain->value = 7;
			good = good && t_plain != nullptr && (*t_plain).value == 7;
			auto take = [](Widget *w) { return w ? w->value : -1; };
			good = good && take(t_plain) == 7;
			Widget *raw = t_plain;
			good = good && raw == t_plain.unchecked();
			if (t_plain) {
				delete t_plain;
				t_plain = nullptr;
			}
			good = good && t_plain == nullptr;
			ok = good;
			hs::zone_thread::Mark(false);
		});
		TEST_ASSERT(ok);
	}

	// each zone thread has its own copy of a thread_local object and pointer, as each zone process had its own
	void PerThreadCopiesTest()
	{
		using namespace zone_thread_test;
		constexpr int                 kThreads = 4;
		std::vector<const void *>     objects(kThreads, nullptr);
		std::vector<int>              seen(kThreads, -1);
		std::atomic<int>              ready{0};
		std::vector<std::thread>      threads;
		std::vector<Widget>           widgets(kThreads);
		for (int i = 0; i < kThreads; ++i) {
			threads.emplace_back([&, i] {
				hs::zone_thread::Mark();
				t_object.count += i + 1;
				widgets[i].value = 100 + i;
				t_plain = &widgets[i];
				++ready;
				while (ready.load() < kThreads) {
					std::this_thread::yield();
				}
				// every thread wrote its own before any reads: each still sees its own
				objects[i] = &t_object;
				seen[i]    = t_object.count * 1000 + t_plain->value;
				t_plain    = nullptr;
				hs::zone_thread::Mark(false);
			});
		}
		for (auto &t : threads) {
			t.join();
		}
		for (int i = 0; i < kThreads; ++i) {
			TEST_ASSERT_EQUALS(seen[i], (i + 1) * 1000 + 100 + i);
			for (int j = 0; j < i; ++j) {
				TEST_ASSERT(objects[i] != objects[j]);
			}
		}
	}

	// a read of a per-zone pointer on a thread that is not a zone thread is reported, naming the type
	void CheckedZonePtrOffThreadTest()
	{
		using namespace zone_thread_test;
		auto before   = hs::zone_thread::SetViolationHandler(&Record);
		g_reported    = 0;
		auto counted  = hs::zone_thread::Violations();
		Widget *got   = reinterpret_cast<Widget *>(1);
		OnThread([&] {
			got = t_checked; // not marked: a worker
		});
		TEST_ASSERT_EQUALS(g_reported.load(), 1);
		TEST_ASSERT(got == nullptr); // its own copy: null, as `zone` on a libuv pool thread
		TEST_ASSERT(g_last_what.find("Widget") != std::string::npos);
		TEST_ASSERT_EQUALS(hs::zone_thread::Violations(), counted + 1);

		OnThread([&] {
			hs::zone_thread::Mark();
			got = t_checked;
			t_checked = nullptr;
			hs::zone_thread::Mark(false);
		});
		TEST_ASSERT_EQUALS(g_reported.load(), 1); // a zone thread: nothing reported
		hs::zone_thread::SetViolationHandler(before);
	}

	// an object with a constructor is built by the first thread that uses it; on a worker (debug and TSan builds)
	// its constructor reports the violation
	void ConstructorCheckTest()
	{
		using namespace zone_thread_test;
		auto before = hs::zone_thread::SetViolationHandler(&Record);
		g_reported  = 0;
		OnThread([&] { t_object.count = 1; });
		TEST_ASSERT_EQUALS(g_reported.load(), hs::zone_thread::kChecks ? 1 : 0);
		if (hs::zone_thread::kChecks) {
			TEST_ASSERT(g_last_what == "PerZoneObject");
		}
		g_reported = 0;
		OnThread([&] {
			hs::zone_thread::Mark();
			t_object.count = 1;
			hs::zone_thread::Mark(false);
		});
		TEST_ASSERT_EQUALS(g_reported.load(), 0);
		hs::zone_thread::SetViolationHandler(before);
	}

	// the zone's port is per zone thread (it was ZoneConfig::ZonePort, one per process)
	void ZonePortPerThreadTest()
	{
		uint16_t a = 0;
		uint16_t b = 0;
		std::thread ta([&] {
			hs::zone_thread::Mark();
			hs::zone_thread::SetPort(7001);
			std::this_thread::yield();
			a = hs::zone_thread::Port();
			hs::zone_thread::Mark(false);
		});
		std::thread tb([&] {
			hs::zone_thread::Mark();
			hs::zone_thread::SetPort(7002);
			std::this_thread::yield();
			b = hs::zone_thread::Port();
			hs::zone_thread::Mark(false);
		});
		ta.join();
		tb.join();
		TEST_ASSERT_EQUALS(a, 7001);
		TEST_ASSERT_EQUALS(b, 7002);
		uint16_t fresh = 1;
		OnThread([&] {
			hs::zone_thread::Mark();
			fresh = hs::zone_thread::Port();
			hs::zone_thread::Mark(false);
		});
		TEST_ASSERT_EQUALS(fresh, 0);
	}

	// ---- H5-4a: the inbox and Exec ----

	// one producer's posts come out in its order; with four producers each one's own order holds
	void InboxOrderTest()
	{
		hs::Inbox<int> inbox(64);
		for (int i = 0; i < 64; i++) {
			TEST_ASSERT(inbox.Post(i));
		}
		std::vector<int> got;
		TEST_ASSERT_EQUALS((int) inbox.Drain([&](int &v) { got.push_back(v); }), 64);
		bool in_order = got.size() == 64;
		for (int i = 0; in_order && i < 64; i++) {
			in_order = got[i] == i;
		}
		TEST_ASSERT(in_order);

		// four producers, 1,000 posts each, drained while they post: per producer, strictly increasing
		hs::Inbox<int> shared(64);
		std::atomic<int> done{0};
		std::vector<std::thread> producers;
		for (int p = 0; p < 4; p++) {
			producers.emplace_back([&, p] {
				for (int i = 0; i < 1000;) {
					if (shared.Post(p * 100000 + i)) {
						++i;
					}
					else {
						std::this_thread::yield(); // full: the consumer catches up
					}
				}
				++done;
			});
		}
		int  last[4] = {-1, -1, -1, -1};
		int  taken   = 0;
		bool ordered = true;
		while (taken < 4000) {
			taken += (int) shared.Drain([&](int &v) {
				const int p = v / 100000, i = v % 100000;
				ordered = ordered && i == last[p] + 1;
				last[p] = i;
			});
			std::this_thread::yield();
		}
		for (auto &t : producers) {
			t.join();
		}
		TEST_ASSERT(ordered);
		TEST_ASSERT_EQUALS(done.load(), 4);
		TEST_ASSERT_EQUALS((int) shared.Posted(), 4000);
	}

	// a full inbox refuses (busy) until drained; a forced post is taken; a closed one refuses everything and hands
	// back what was queued; the wake hook runs once per accepted post
	void InboxFullRefusesTest()
	{
		hs::Inbox<int> inbox(hs::zone_thread::kInboxCapacity);
		int woken = 0;
		inbox.SetWake([&] { ++woken; });
		for (int i = 0; i < (int) hs::zone_thread::kInboxCapacity; i++) {
			TEST_ASSERT(inbox.Post(i));
		}
		TEST_ASSERT(!inbox.Post(999));
		TEST_ASSERT_EQUALS((int) inbox.Refused(), 1);
		TEST_ASSERT_EQUALS((int) inbox.Size(), 64);
		TEST_ASSERT(inbox.Post(1000, true)); // forced: a report the host must not lose
		TEST_ASSERT_EQUALS(woken, 65);
		int last = -1;
		inbox.Drain([&](int &v) { last = v; });
		TEST_ASSERT_EQUALS(last, 1000);
		TEST_ASSERT(inbox.Post(1));
		TEST_ASSERT(inbox.Post(2));
		auto left = inbox.Close();
		TEST_ASSERT_EQUALS((int) left.size(), 2);
		TEST_ASSERT(!inbox.Post(3));
		TEST_ASSERT(!inbox.Post(4, true));
		TEST_ASSERT(inbox.Closed());
		TEST_ASSERT_EQUALS(woken, 67);
		int out = 0;
		TEST_ASSERT(!inbox.WaitPop(out, std::chrono::milliseconds(10)));
	}

	// Waits for a report of the given kind (the others are kept in order in seen)
	static bool WaitReport(
		hs::zone_thread::Runner &runner, hs::zone_thread::ReportKind kind, hs::zone_thread::Report &out,
		std::vector<hs::zone_thread::Report> *seen = nullptr
	)
	{
		const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < end) {
			hs::zone_thread::Report r;
			if (!runner.Reports().WaitPop(r, std::chrono::milliseconds(100))) {
				continue;
			}
			if (r.kind == kind) {
				out = std::move(r);
				return true;
			}
			if (seen) {
				seen->push_back(std::move(r));
			}
		}
		return false;
	}

	// Exec runs on the zone thread, at its tick boundary (never inside a tick), in posting order, and each result
	// comes back with its id; a throw is reported, not fatal. The thread has an 8 MB stack and is a zone thread.
	void ExecAtBoundaryTest()
	{
		using namespace hs::zone_thread;
		Runner                  runner("boundary");
		std::atomic<bool>       stop{false};
		std::atomic<bool>       in_tick{false};
		std::atomic<int>        ticks{0};
		std::thread::id         zone_tid;
		std::atomic<bool>       up{false};
		std::string             thread_name; // written by the zone thread before its started report
		TEST_ASSERT(Self() == nullptr);
		TEST_ASSERT(runner.Exec([] { return std::string(); }) == 0); // not started yet
		const bool started = runner.Start([&] {
			Mark();
			zone_tid = std::this_thread::get_id();
#ifdef __linux__
			char name[16] = {};
			pthread_getname_np(pthread_self(), name, sizeof(name));
			thread_name = name;
#endif
			Self()->ReportStarted(7123, "boundary");
			up = true;
			while (!stop) {
				in_tick = true; // a tick: the zone's own work
				std::this_thread::sleep_for(std::chrono::microseconds(200));
				in_tick = false;
				++ticks;
				RunInboxAtBoundary();
				std::this_thread::sleep_for(std::chrono::microseconds(300));
			}
			return 7;
		});
		TEST_ASSERT(started);
		Report r;
		TEST_ASSERT(WaitReport(runner, ReportKind::Started, r));
		TEST_ASSERT_EQUALS((int) r.port, 7123);
		TEST_ASSERT_EQUALS(r.text, std::string("boundary"));
#ifdef __linux__
		TEST_ASSERT_EQUALS(thread_name, std::string("z:boundary"));
#endif

		std::atomic<bool> wrong_place{false};
		std::vector<uint64_t> ids;
		for (int i = 0; i < 10; i++) {
			const uint64_t id = runner.Exec([&, i] {
				if (in_tick || !IsZoneThread() || Self() != &runner || std::this_thread::get_id() != zone_tid) {
					wrong_place = true;
				}
				return std::to_string(i);
			});
			TEST_ASSERT(id != 0);
			ids.push_back(id);
		}
		const uint64_t throws = runner.Exec([]() -> std::string { throw std::runtime_error("no such state"); });
		TEST_ASSERT(throws != 0);
		bool in_order = true;
		for (int i = 0; i < 10; i++) {
			TEST_ASSERT(WaitReport(runner, ReportKind::ExecDone, r));
			in_order = in_order && r.id == ids[i] && r.code == kExecRan && r.text == std::to_string(i);
		}
		TEST_ASSERT(in_order);
		TEST_ASSERT(!wrong_place.load());
		TEST_ASSERT(WaitReport(runner, ReportKind::ExecDone, r));
		TEST_ASSERT(r.id == throws);
		TEST_ASSERT_EQUALS(r.code, kExecThrew);
		TEST_ASSERT_EQUALS(r.text, std::string("no such state"));

		stop = true;
		TEST_ASSERT(WaitReport(runner, ReportKind::Stopped, r));
		TEST_ASSERT_EQUALS(r.code, 7);
		TEST_ASSERT_EQUALS(runner.Join(), 7);
		TEST_ASSERT(runner.Ended());
		TEST_ASSERT(runner.Exec([] { return std::string(); }) == 0); // ended: refused
#ifdef __linux__
		TEST_ASSERT(runner.StackBytesSeen() >= kStackBytes);
#endif
		TEST_ASSERT(Self() == nullptr);
	}

	// while the zone thread is busy (no boundary yet) its inbox takes 64 commands and refuses the 65th; all 64 then
	// run, in order
	void FullZoneInboxBusyTest()
	{
		using namespace hs::zone_thread;
		Runner            runner("busy");
		std::atomic<bool> release{false};
		std::atomic<bool> stop{false};
		TEST_ASSERT(runner.Start([&] {
			Mark();
			Self()->ReportStarted(0, "busy");
			while (!release) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1)); // a long tick
			}
			while (!stop) {
				RunInboxAtBoundary();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return 0;
		}));
		Report r;
		TEST_ASSERT(WaitReport(runner, ReportKind::Started, r));
		std::vector<int> ran; // only the zone thread appends; read after its reports
		for (int i = 0; i < (int) kInboxCapacity; i++) {
			TEST_ASSERT(runner.Exec([&ran, i] { ran.push_back(i); return std::string(); }) != 0);
		}
		TEST_ASSERT(runner.Exec([] { return std::string(); }) == 0); // busy
		TEST_ASSERT_EQUALS((int) runner.Commands().Refused(), 1);
		release = true;
		for (int i = 0; i < (int) kInboxCapacity; i++) {
			TEST_ASSERT(WaitReport(runner, ReportKind::ExecDone, r));
		}
		stop = true;
		TEST_ASSERT(WaitReport(runner, ReportKind::Stopped, r));
		TEST_ASSERT_EQUALS(runner.Join(), 0);
		bool in_order = ran.size() == kInboxCapacity;
		for (int i = 0; in_order && i < (int) kInboxCapacity; i++) {
			in_order = ran[i] == i;
		}
		TEST_ASSERT(in_order);
	}

	// a zone that ends before it reported started is a boot failure with its code; commands it never reached are
	// answered "not run"
	void EndAnswersQueuedTest()
	{
		using namespace hs::zone_thread;
		Runner            runner("fails");
		std::atomic<bool> posted{false};
		std::atomic<bool> ran{false};
		TEST_ASSERT(runner.Start([&] {
			Mark();
			while (!posted) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return 3; // as main's zone part returning 1 on a failed load
		}));
		uint64_t a = runner.Exec([&] { ran = true; return std::string(); });
		uint64_t b = runner.Exec([&] { ran = true; return std::string(); });
		TEST_ASSERT(a != 0 && b != 0);
		posted = true;
		std::vector<Report> seen;
		Report r;
		TEST_ASSERT(WaitReport(runner, ReportKind::BootFailed, r, &seen));
		TEST_ASSERT_EQUALS(r.code, 3);
		TEST_ASSERT_EQUALS(runner.Join(), 3);
		TEST_ASSERT_EQUALS((int) seen.size(), 2);
		TEST_ASSERT(seen.size() == 2 && seen[0].id == a && seen[1].id == b);
		TEST_ASSERT(seen.size() == 2 && seen[0].code == kExecNotRun && seen[1].code == kExecNotRun);
		TEST_ASSERT(!ran.load());
	}

	// a zone thread (or a thread it starts) may post to its own runner as its first act: never refused, whether or not
	// the host's Start has returned yet (Start marks the runner started before the thread exists)
	void SelfPostAtStartTest()
	{
		using namespace hs::zone_thread;
		for (int round = 0; round < 50; round++) {
			Runner                runner("selfpost");
			std::atomic<uint64_t> from_zone{0};
			std::atomic<uint64_t> from_helper{0};
			TEST_ASSERT(runner.Start([&] {
				Mark();
				Runner *self = Self();
				from_zone    = self->Exec([] { return std::string("zone"); });
				std::thread([&] { from_helper = self->Exec([] { return std::string("helper"); }); }).join();
				RunInboxAtBoundary();
				return 0;
			}));
			TEST_ASSERT_EQUALS(runner.Join(), 0);
			TEST_ASSERT(from_zone.load() != 0);
			TEST_ASSERT(from_helper.load() != 0);
		}
	}

	// an exception that escapes the zone part is not swallowed: std::terminate at the throw site (SIGABRT, the crash
	// handler on the zone thread), not exit code 1. In a child process; skipped under TSan (it dies after a
	// multi-threaded fork when the child starts threads)
	void BodyThrowTerminatesTest()
	{
#if defined(__linux__) && !defined(HS_ZT_TEST_SANITIZED)
		using namespace hs::zone_thread;
		const pid_t pid = fork();
		TEST_ASSERT(pid >= 0);
		if (pid == 0) {
			struct rlimit no_core = {0, 0};
			setrlimit(RLIMIT_CORE, &no_core);
			std::signal(SIGABRT, SIG_DFL);
			if (FILE *quiet = std::freopen("/dev/null", "w", stderr); !quiet) {
				_exit(13);
			} // the default terminate handler's line is expected here
			Runner runner("throws");
			if (!runner.Start([]() -> int {
				Mark();
				throw std::out_of_range("a tick's .at()");
			})) {
				_exit(10);
			}
			_exit(runner.Join() == 1 ? 11 : 12); // reached only when the throw was caught
		}
		int status = 0;
		TEST_ASSERT(waitpid(pid, &status, 0) == pid);
		TEST_ASSERT(WIFSIGNALED(status));
		TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
#endif
	}
	// ---- H5-4b: pause, hold and stop (zone-hosts.md 4.3, 4.4) ----

	// A fake zone for the freeze tests: its loop is the zone loop's shape (BeginTick, then the game only when it runs,
	// the held world messages replayed first). A world message "arrives" on the zone thread through Deliver (an Exec:
	// on the zone's own event loop, as a world link callback), and is held while frozen.
	struct FakeZone {
		hs::zone_thread::Runner                     runner;
		hs::zone_thread::PausedQueue<int>           world;   // zone thread only
		std::vector<int>                            handled; // zone thread only; read after the thread ended
		std::atomic<bool>                           quit{false};
		std::atomic<int64_t>                        fake_now{0};
		std::atomic<bool>                           saves_at_end{true};
		std::atomic<bool>                           handed_off_at_end{false};
		std::atomic<int>                            end_kind{0};
		std::function<void()>                       game;    // the game's work in a tick that runs (zone thread)

		explicit FakeZone(const char *name, bool fake_clock = false) : runner(name)
		{
			if (fake_clock) {
				runner.SetClock([this] { return fake_now.load(); });
			}
		}

		bool Start(uint16_t port = 7001)
		{
			return runner.Start([this, port] {
				using namespace hs::zone_thread;
				Mark();
				Self()->ReportStarted(port, "fake");
				while (!quit) {
					const bool runs = BeginTick();
					if (EndingWith() != StopKind::None) {
						break;
					}
					if (runs) {
						world.Replay([this](int &m) { handled.push_back(m); }, [] { return Frozen(); });
						if (game) {
							game();
						}
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				saves_at_end      = SavesOnTeardown();
				handed_off_at_end = Teardown().handed_off;
				end_kind     = static_cast<int>(EndingWith());
				return 0;
			});
		}

		// a world message arriving now (on the zone thread, at its next boundary)
		uint64_t Deliver(int m)
		{
			return runner.Exec([this, m] {
				if (world.ShouldHold(hs::zone_thread::Frozen())) {
					world.Push(m);
					return std::string("held");
				}
				handled.push_back(m);
				return std::string("handled");
			});
		}
	};

	// the done report of a command (other reports kept in seen)
	static bool WaitDone(
		hs::zone_thread::Runner &runner, uint64_t id, hs::zone_thread::Report &out,
		std::vector<hs::zone_thread::Report> *seen = nullptr
	)
	{
		const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < end) {
			hs::zone_thread::Report r;
			if (!runner.Reports().WaitPop(r, std::chrono::milliseconds(100))) {
				continue;
			}
			if ((r.kind == hs::zone_thread::ReportKind::Done || r.kind == hs::zone_thread::ReportKind::ExecDone) &&
			    r.id == id) {
				out = std::move(r);
				return true;
			}
			if (seen) {
				seen->push_back(std::move(r));
			}
		}
		return false;
	}

	static bool WaitFor(const std::function<bool()> &cond, int ms = 5000)
	{
		const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (std::chrono::steady_clock::now() < end) {
			if (cond()) {
				return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		return cond();
	}

	// the queue itself: held while frozen, and behind anything held even after the resume; replay in order, stopped by
	// a new freeze; Take hands everything over
	void PausedQueueTest()
	{
		hs::zone_thread::PausedQueue<int> q;
		std::vector<int>                  out;
		TEST_ASSERT(!q.ShouldHold(false));
		TEST_ASSERT(q.ShouldHold(true));
		q.Push(1);
		q.Push(2);
		TEST_ASSERT(q.ShouldHold(false)); // something held: a new arrival goes behind it
		q.Push(3);
		bool frozen = false;
		TEST_ASSERT_EQUALS((int) q.Replay([&](int &v) { out.push_back(v); frozen = v == 2; }, [&] { return frozen; }), 2);
		TEST_ASSERT(out == (std::vector<int>{1, 2}));
		TEST_ASSERT_EQUALS((int) q.Size(), 1);
		frozen = false;
		q.Replay([&](int &v) {
			TEST_ASSERT(!q.ShouldHold(false)); // the replayed message's own handler is not held again
			out.push_back(v);
		}, [&] { return frozen; });
		TEST_ASSERT(out == (std::vector<int>{1, 2, 3}));
		TEST_ASSERT(q.Empty());
		q.Push(7);
		q.Push(8);
		auto taken = q.Take();
		TEST_ASSERT_EQUALS((int) taken.size(), 2);
		TEST_ASSERT(taken.front() == 7 && taken.back() == 8);
		TEST_ASSERT(q.Empty());
		TEST_ASSERT_EQUALS((int) q.Replayed(), 3);
	}

	// Timer::ThawCurrentTime: the time since the last SetCurrentTime never reaches the thread's Timers
	void ThawCurrentTimeTest()
	{
		bool ok = false;
		OnThread([&] {
			Timer::SetCurrentTime();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			Timer::SetCurrentTime();
			Timer t(200);
			const uint32 before = Timer::GetCurrentTime();
			std::this_thread::sleep_for(std::chrono::milliseconds(400)); // "paused": no SetCurrentTime
			const uint32 skipped = Timer::ThawCurrentTime();
			Timer::SetCurrentTime();
			ok = skipped >= 390 && Timer::GetCurrentTime() - before < 50 && !t.Check() && t.GetRemainingTime() > 140;
		});
		TEST_ASSERT(ok);
	}

	// world messages that arrive while paused are handled after the resume, in order, behind nothing new; no game tick
	// runs while paused
	void PausedWorldMessagesInOrderTest()
	{
		using namespace hs::zone_thread;
		FakeZone z("pausemsg");
		TEST_ASSERT(z.Start());
		Report r;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
		TEST_ASSERT(WaitDone(z.runner, z.Deliver(1), r));
		TEST_ASSERT_EQUALS(r.text, std::string("handled"));
		const uint64_t pause = z.runner.Send(Command::MakePause(60000));
		TEST_ASSERT(pause != 0);
		TEST_ASSERT(WaitDone(z.runner, pause, r));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(z.runner.State() == FreezeState::Paused);
		const uint64_t ticks = z.runner.GameTicks();
		for (int m = 2; m <= 5; m++) {
			TEST_ASSERT(WaitDone(z.runner, z.Deliver(m), r));
			TEST_ASSERT_EQUALS(r.text, std::string("held"));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		TEST_ASSERT_EQUALS(z.runner.GameTicks(), ticks); // frozen: no game tick
		// the resume and a message right behind it in the same boundary: it goes behind the held ones
		const uint64_t resume = z.runner.Send(Command::MakeResume());
		const uint64_t six    = z.Deliver(6);
		std::vector<Report> seen;
		TEST_ASSERT(WaitDone(z.runner, resume, r, &seen));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(WaitDone(z.runner, six, r, &seen));
		TEST_ASSERT_EQUALS(r.text, std::string("held"));
		bool resumed = false;
		for (auto &s : seen) {
			resumed = resumed || (s.kind == ReportKind::Resumed && s.text == "command");
		}
		TEST_ASSERT(resumed);
		TEST_ASSERT(WaitFor([&] { return z.runner.GameTicks() > ticks + 3; }));
		TEST_ASSERT(WaitDone(z.runner, z.Deliver(7), r));
		TEST_ASSERT_EQUALS(r.text, std::string("handled"));
		z.quit = true;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Stopped, r));
		z.runner.Join();
		TEST_ASSERT(z.handled == (std::vector<int>{1, 2, 3, 4, 5, 6, 7}));
	}

	// a pause past its deadline whose epoch is still its own resumes by itself (resumed{timeout}); so does one with no
	// owner check (no owner table before S5-13)
	void PauseDeadlineOwnEpochResumesTest()
	{
		using namespace hs::zone_thread;
		for (int with_check = 0; with_check < 2; with_check++) {
			FakeZone          z("deadline", true);
			std::atomic<int>  reads{0};
			z.runner.SetEpoch(5);
			if (with_check) {
				z.runner.SetOwnerCheck([&](uint64_t &owner) {
					++reads;
					owner = 5;
					return true;
				});
			}
			TEST_ASSERT(z.Start());
			Report r;
			TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
			const uint64_t pause = z.runner.Send(Command::MakePause(80));
			TEST_ASSERT(pause != 0);
			TEST_ASSERT(WaitDone(z.runner, pause, r));
			TEST_ASSERT_EQUALS(r.code, kExecRan);
			// Use the runner's millisecond clock. Two successive inbox turns
			// ensure a deadline check has run at 79 ms before we examine state.
			z.fake_now = 79;
			TEST_ASSERT(WaitDone(z.runner, z.Deliver(1), r));
			TEST_ASSERT(WaitDone(z.runner, z.Deliver(2), r));
			TEST_ASSERT_EQUALS(r.text, std::string("held"));
			TEST_ASSERT(z.runner.State() == FreezeState::Paused);
			TEST_ASSERT_EQUALS(reads.load(), 0);
			z.fake_now = 80;
			TEST_ASSERT(WaitReport(z.runner, ReportKind::Resumed, r));
			TEST_ASSERT_EQUALS(r.text, std::string("timeout"));
			TEST_ASSERT_EQUALS(r.code, 80);
			TEST_ASSERT_EQUALS(reads.load(), with_check ? 1 : 0);
			const uint64_t ticks = z.runner.GameTicks();
			TEST_ASSERT(WaitFor([&] { return z.runner.GameTicks() > ticks + 3; }));
			TEST_ASSERT(z.runner.State() == FreezeState::Running);
			z.quit = true;
			TEST_ASSERT_EQUALS(z.runner.Join(), 0);
		}
	}

	// a pause past its deadline after an epoch take (another host owns the zone: the commit message was lost) turns
	// into a hold and the zone never ticks again: the tick counter is unchanged 15 s later. Resume, Pause and a saving
	// stop are refused; Stop{moved_out} ends it with no save.
	void PauseDeadlineEpochTakenHoldsTest()
	{
		using namespace hs::zone_thread;
		FakeZone z("taken", true);
		z.runner.SetEpoch(5);
		z.runner.SetOwnerCheck([](uint64_t &owner) {
			owner = 6; // a test epoch take
			return true;
		});
		TEST_ASSERT(z.Start(7044));
		Report r;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
		const uint64_t pause = z.runner.Send(Command::MakePause(750));
		TEST_ASSERT(WaitDone(z.runner, pause, r));
		const uint64_t ticks = z.runner.GameTicks();
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		TEST_ASSERT(z.runner.State() == FreezeState::Paused); // the fake clock has not reached the deadline
		z.fake_now = 760;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Held, r));
		TEST_ASSERT_EQUALS((int) r.epoch, 6);
		TEST_ASSERT_EQUALS(r.text, std::string("deadline"));
		TEST_ASSERT(z.runner.State() == FreezeState::Held);
		for (int s = 1; s <= 15; s++) { // 15 s on the zone's clock, the loop spinning all along
			z.fake_now = 760 + s * 1000;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		TEST_ASSERT_EQUALS(z.runner.GameTicks(), ticks);
		TEST_ASSERT(z.runner.State() == FreezeState::Held);
		for (auto c : {Command::MakeResume(), Command::MakePause(10), Command::MakeStop(StopKind::Shutdown),
		               Command::MakeStop(StopKind::Idle)}) {
			const uint64_t id = z.runner.Send(c);
			TEST_ASSERT(WaitDone(z.runner, id, r));
			TEST_ASSERT_EQUALS(r.code, kCommandRefused);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		TEST_ASSERT_EQUALS(z.runner.GameTicks(), ticks);
		TEST_ASSERT(z.runner.State() == FreezeState::Held);
		const uint64_t stop = z.runner.Send(Command::MakeStop(StopKind::MovedOut));
		TEST_ASSERT(WaitDone(z.runner, stop, r));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Stopped, r));
		TEST_ASSERT(r.stop == StopKind::MovedOut);
		TEST_ASSERT_EQUALS((int) r.port, 7044);
		TEST_ASSERT_EQUALS(z.runner.Join(), 0);
		TEST_ASSERT(!z.saves_at_end.load());
		TEST_ASSERT(z.handed_off_at_end.load());
		TEST_ASSERT_EQUALS(z.runner.GameTicks(), ticks);
	}

	// an owner row that cannot be read at the deadline keeps the zone paused (reported once), and it reads again
	void PauseOwnerUnreadableWaitsTest()
	{
		using namespace hs::zone_thread;
		FakeZone          z("unread", true);
		std::atomic<bool> readable{false};
		std::atomic<int>  reads{0};
		z.runner.SetEpoch(2);
		z.runner.SetOwnerCheck([&](uint64_t &owner) {
			++reads;
			owner = 2;
			return readable.load();
		});
		TEST_ASSERT(z.Start());
		Report r;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakePause(100)), r));
		z.fake_now = 200;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::PauseWait, r));
		TEST_ASSERT_EQUALS(reads.load(), 1);
		z.fake_now = 900; // before the retry
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		TEST_ASSERT_EQUALS(reads.load(), 1);
		TEST_ASSERT(z.runner.State() == FreezeState::Paused);
		z.fake_now = 1300; // past it, still unreadable: no second wait report
		TEST_ASSERT(WaitFor([&] { return reads.load() == 2; }));
		readable  = true;
		z.fake_now = 2400;
		std::vector<Report> seen;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Resumed, r, &seen));
		TEST_ASSERT_EQUALS(r.text, std::string("timeout"));
		for (auto &s : seen) {
			TEST_ASSERT(s.kind != ReportKind::PauseWait);
		}
		z.quit = true;
		z.runner.Join();
	}

	// a hold (by command) ignores Resume and ends only with Stop{moved_out} or Abort; an Abort naming another epoch is
	// stale; the matching Abort ends in Stop{abandon}, never in running on
	void HoldEndsOnlyWithStopOrAbortTest()
	{
		using namespace hs::zone_thread;
		FakeZone z("hold");
		TEST_ASSERT(z.Start());
		Report r;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
		// moved_out needs a hold
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeStop(StopKind::MovedOut)), r));
		TEST_ASSERT_EQUALS(r.code, kCommandRefused);
		const uint64_t hold = z.runner.Send(Command::MakeHold(7));
		std::vector<Report> seen;
		TEST_ASSERT(WaitDone(z.runner, hold, r, &seen));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(seen.size() == 1 && seen[0].kind == ReportKind::Held && seen[0].epoch == 7 && seen[0].text == "command");
		const uint64_t ticks = z.runner.GameTicks();
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeResume()), r));
		TEST_ASSERT_EQUALS(r.code, kCommandRefused);
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeAbort(3)), r));
		TEST_ASSERT_EQUALS(r.code, kCommandRefused);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		TEST_ASSERT_EQUALS(z.runner.GameTicks(), ticks);
		TEST_ASSERT(z.runner.State() == FreezeState::Held);
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeAbort(7)), r));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT_EQUALS(r.text, std::string("abandon"));
		seen.clear();
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Stopped, r, &seen));
		TEST_ASSERT(r.stop == StopKind::Abandon);
		for (auto &s : seen) {
			TEST_ASSERT(s.kind != ReportKind::Resumed); // never ran on
		}
		z.runner.Join();
		TEST_ASSERT_EQUALS(z.runner.GameTicks(), ticks);
		TEST_ASSERT(!z.saves_at_end.load());
		TEST_ASSERT(z.handed_off_at_end.load()); // an aborted hold: the players are the new owner's
		TEST_ASSERT(z.end_kind.load() == (int) StopKind::Abandon);
	}

	// Abort of a pause (the move aborted before its commit point): the zone resumes and runs on; a stop that saves is
	// taken while paused (the zone still owns its players)
	void AbortOfPauseResumesTest()
	{
		using namespace hs::zone_thread;
		FakeZone z("abortpause");
		TEST_ASSERT(z.Start());
		Report r;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakePause(60000)), r));
		std::vector<Report> seen; // the resumed report comes before the abort's done
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeAbort(0)), r, &seen));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(seen.size() == 1 && seen[0].kind == ReportKind::Resumed && seen[0].text == "abort");
		const uint64_t ticks = z.runner.GameTicks();
		TEST_ASSERT(WaitFor([&] { return z.runner.GameTicks() > ticks + 3; }));
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakePause(60000)), r));
		TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeStop(StopKind::Shutdown)), r));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Stopped, r));
		TEST_ASSERT(r.stop == StopKind::Shutdown);
		z.runner.Join();
		TEST_ASSERT(z.saves_at_end.load());
		TEST_ASSERT(!z.handed_off_at_end.load());
	}

	// a 1 s Timer started before a 2 s pause fires 1 s after the resume, not at once
	void TimerFrozenDuringPauseTest()
	{
		using namespace hs::zone_thread;
		using clock = std::chrono::steady_clock;
		FakeZone                z("frozentimer");
		std::unique_ptr<Timer>  timer;                // zone thread only
		std::atomic<int64_t>    resumed_at{0}, fired_at{0}, started_at{0};
		auto ms = [] {
			return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now().time_since_epoch()).count();
		};
		z.game = [&] {
			if (timer && fired_at == 0 && timer->Check()) {
				fired_at = ms();
			}
		};
		TEST_ASSERT(z.Start());
		Report r;
		TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
		// in one boundary: the timer starts, then the pause takes the zone
		TEST_ASSERT(z.runner.Exec([&] {
			Self()->SetResumeHook([&](ResumeReason, uint64_t) { resumed_at = ms(); });
			timer      = std::make_unique<Timer>(1000);
			started_at = ms();
			return std::string();
		}) != 0);
		// Sending only queues the command. Measure two seconds from the zone
		// thread's acknowledgement so scheduling delay cannot shorten the pause.
		const auto pause = z.runner.Send(Command::MakePause(60000));
		TEST_ASSERT(pause != 0);
		TEST_ASSERT(WaitDone(z.runner, pause, r));
		TEST_ASSERT_EQUALS(r.code, kExecRan);
		TEST_ASSERT(z.runner.State() == FreezeState::Paused);
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		TEST_ASSERT_EQUALS(fired_at.load(), (int64_t) 0);
		TEST_ASSERT(z.runner.Send(Command::MakeResume()) != 0);
		TEST_ASSERT(WaitFor([&] { return fired_at.load() != 0; }, 5000));
		const int64_t after_resume = fired_at - resumed_at;
		TEST_ASSERT(resumed_at - started_at >= 1990);
		TEST_ASSERT(after_resume >= 900 && after_resume <= 1300);
		TEST_ASSERT(z.runner.FrozenMsTotal() >= 1990);
		z.quit = true;
		z.runner.Join();
	}

	void HostModeEndsAfterShutdownTest()
	{
		using namespace hs::zone_thread;
		TEST_ASSERT(!HostMode());
		for (int host = 0; host < 2; host++) {
			SetHostMode(host == 1);
			Runner runner("emptytimer");
			TEST_ASSERT(runner.Start([] {
				Mark();
				Self()->ReportStarted(0, "emptytimer");
				Self()->NotePort(7061);
				NoteEndKind(StopKind::Idle);
				return 0;
			}));
			Report r;
			TEST_ASSERT(WaitReport(runner, ReportKind::Stopped, r));
			TEST_ASSERT(r.stop == StopKind::Idle);
			TEST_ASSERT_EQUALS((int) r.port, 7061);
			TEST_ASSERT_EQUALS(runner.Join(), 0);
		}
		SetDefaultMaxPauseMs(0);
		TEST_ASSERT_EQUALS(DefaultMaxPauseMs(), kDefaultMaxPauseMs);
		SetHostMode(false);
	}

	void HostModeNoZoneEndsTest()
	{
		using namespace hs::zone_thread;
		TEST_ASSERT(!HostMode());
		for (bool host : {false, true}) {
			SetHostMode(host);
			Runner runner("nosuchzone");
			TEST_ASSERT(runner.Start([] {
				Mark();
				return 1; // failed_start before reporting started
			}));
			Report r;
			TEST_ASSERT(WaitReport(runner, ReportKind::BootFailed, r));
			TEST_ASSERT_EQUALS(r.code, 1);
			TEST_ASSERT_EQUALS(runner.Join(), 1);
		}
		SetHostMode(false);
	}

	// what a teardown does with the players (~Client, Zone::Shutdown): only moved_out and an abandoned hold hand them
	// off (nothing tells world they left, no lease release); abandon and moved_out save nothing
	void TeardownPolicyTest()
	{
		using namespace hs::zone_thread;
		struct Row {
			FreezeState state;
			StopKind    stop;
			bool        saves;
			bool        handed_off;
		};
		const Row rows[] = {
			{FreezeState::Running, StopKind::None, true, false},
			{FreezeState::Running, StopKind::Idle, true, false},
			{FreezeState::Running, StopKind::Shutdown, true, false},
			{FreezeState::Paused, StopKind::Shutdown, true, false},
			{FreezeState::Running, StopKind::Abandon, false, false},
			{FreezeState::Paused, StopKind::Abandon, false, false},
			{FreezeState::Held, StopKind::Abandon, false, true},
			{FreezeState::Held, StopKind::MovedOut, false, true},
			{FreezeState::Running, StopKind::MovedOut, false, true}, // never reached (moved_out needs a hold), still quiet
		};
		for (const auto &row : rows) {
			const auto p = TeardownPolicyFor(row.state, row.stop);
			TEST_ASSERT_EQUALS(p.saves, row.saves);
			TEST_ASSERT_EQUALS(p.handed_off, row.handed_off);
		}
		// a thread no Runner started: today's teardown
		bool ok = false;
		OnThread([&] { ok = Teardown().saves && !Teardown().handed_off && SavesOnTeardown(); });
		TEST_ASSERT(ok);
	}

	// the zone thread's own teardown: a hold that ends by Abort, by a signal (StopSelf abandon) or by Stop{abandon} hands
	// its players off; a pause or a running zone that ends abandon only skips the save
	void AbandonedHoldHandsOffTest()
	{
		using namespace hs::zone_thread;
		enum Way { AbortHold, SignalHold, StopAbandonHold, StopAbandonPaused, StopAbandonRunning };
		for (int way = AbortHold; way <= StopAbandonRunning; way++) {
			FakeZone z("handoff");
			TEST_ASSERT(z.Start());
			Report r;
			TEST_ASSERT(WaitReport(z.runner, ReportKind::Started, r));
			if (way <= StopAbandonHold) {
				TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeHold(9)), r));
			}
			else if (way == StopAbandonPaused) {
				TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakePause(60000)), r));
			}
			switch (way) {
				case AbortHold: TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeAbort(9)), r)); break;
				case SignalHold: // a signal while held: main's loop ends the zone abandon itself (EndZoneThread's StopSelf)
					TEST_ASSERT(WaitDone(z.runner, z.runner.Exec([] {
						Self()->StopSelf(StopKind::Abandon);
						return std::string();
					}), r));
					break;
				default: TEST_ASSERT(WaitDone(z.runner, z.runner.Send(Command::MakeStop(StopKind::Abandon)), r)); break;
			}
			TEST_ASSERT_EQUALS(r.code, kExecRan);
			TEST_ASSERT(WaitReport(z.runner, ReportKind::Stopped, r));
			TEST_ASSERT(r.stop == StopKind::Abandon);
			z.runner.Join();
			TEST_ASSERT(!z.saves_at_end.load());
			TEST_ASSERT_EQUALS(z.handed_off_at_end.load(), way <= StopAbandonHold);
		}
	}

	// a signal reaching a frozen zone (SettleFrozenForSignal): the commands already queued run first (a Hold makes it
	// held, a Resume makes it run), and a pause reads its owner: a higher epoch holds (held{signal}), its own epoch or
	// no check leaves it its own owner, an unreadable owner says so; a running zone is not frozen
	void SignalWhileFrozenTest()
	{
		using namespace hs::zone_thread;
		enum Case { Running, QueuedHold, QueuedResume, OwnerTaken, OwnerSame, NoCheck, OwnerUnreadable };
		for (int k = Running; k <= OwnerUnreadable; k++) {
			Runner                    runner("signal");
			std::atomic<bool>         frozen_seen{false}, go{false};
			std::atomic<int>          settled{-1};
			std::atomic<bool>         handed_off{false};
			std::atomic<int>          reads{0};
			runner.SetEpoch(4);
			if (k == OwnerTaken || k == OwnerSame || k == OwnerUnreadable || k == QueuedHold || k == QueuedResume) {
				runner.SetOwnerCheck([&reads, k](uint64_t &owner) {
					++reads;
					owner = k == OwnerTaken ? 5 : 4;
					return k != OwnerUnreadable;
				});
			}
			TEST_ASSERT(runner.Start([&] {
				Mark();
				Self()->ReportStarted(7100, "signal");
				// tick until the pause is in (the running case: one tick)
				do {
					BeginTick();
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				} while (k != Running && !Frozen());
				frozen_seen = true;
				while (!go) { // no tick: what the host posts now stays in the inbox
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				// the signal (main's loop_fn)
				const FrozenSignal s = SettleFrozenForSignal();
				settled              = static_cast<int>(s);
				if (s == FrozenSignal::Held) {
					Self()->StopSelf(StopKind::Abandon);
				}
				else {
					NoteEndKind(StopKind::Shutdown);
				}
				handed_off = Teardown().handed_off;
				return 0;
			}));
			Report r;
			TEST_ASSERT(WaitReport(runner, ReportKind::Started, r));
			if (k != Running) {
				TEST_ASSERT(runner.Send(Command::MakePause(60000)) != 0);
			}
			TEST_ASSERT(WaitFor([&] { return frozen_seen.load(); }));
			if (k == QueuedHold) {
				TEST_ASSERT(runner.Send(Command::MakeHold(5)) != 0);
			}
			if (k == QueuedResume) {
				TEST_ASSERT(runner.Send(Command::MakeResume()) != 0);
			}
			go = true;
			std::vector<Report> seen;
			TEST_ASSERT(WaitReport(runner, ReportKind::Stopped, r, &seen));
			TEST_ASSERT_EQUALS(runner.Join(), 0);
			FrozenSignal want = FrozenSignal::StillOwner;
			switch (k) {
				case Running: want = FrozenSignal::NotFrozen; break;
				case QueuedHold: want = FrozenSignal::Held; break;
				case QueuedResume: want = FrozenSignal::NotFrozen; break;
				case OwnerTaken: want = FrozenSignal::Held; break;
				case OwnerUnreadable: want = FrozenSignal::OwnerUnread; break;
				default: break;
			}
			TEST_ASSERT_EQUALS(std::string(FrozenSignalName(static_cast<FrozenSignal>(settled.load()))),
			                   std::string(FrozenSignalName(want)));
			TEST_ASSERT_EQUALS(handed_off.load(), want == FrozenSignal::Held);
			TEST_ASSERT(r.stop == (want == FrozenSignal::Held ? StopKind::Abandon : StopKind::Shutdown));
			// the owner is read only for a pause still paused after the inbox
			TEST_ASSERT_EQUALS(reads.load(), (k == OwnerTaken || k == OwnerSame || k == OwnerUnreadable) ? 1 : 0);
			bool held_by_signal = false;
			for (auto &s : seen) {
				held_by_signal = held_by_signal || (s.kind == ReportKind::Held && s.text == "signal" && s.epoch == 5);
			}
			TEST_ASSERT_EQUALS(held_by_signal, k == OwnerTaken);
		}
	}

	// the paused queue is bounded by count and by bytes: beyond either an input is dropped (counted), and what it kept
	// still replays in order; replay and Take give the room back
	void PausedQueueBoundTest()
	{
		hs::zone_thread::PausedQueue<int> q(3, 100);
		TEST_ASSERT(q.Push(1, 10));
		TEST_ASSERT(q.Push(2, 10));
		TEST_ASSERT(!q.Push(99, 81)); // 101 bytes
		TEST_ASSERT(q.Push(3, 80));
		TEST_ASSERT(!q.Push(4, 0)); // 3 items
		TEST_ASSERT_EQUALS((int) q.Dropped(), 2);
		TEST_ASSERT_EQUALS((int) q.Bytes(), 100);
		std::vector<int> out;
		q.Replay([&](int &v) { out.push_back(v); }, [] { return false; });
		TEST_ASSERT(out == (std::vector<int>{1, 2, 3}));
		TEST_ASSERT_EQUALS((int) q.Bytes(), 0);
		TEST_ASSERT(q.Push(5, 100));
		q.Take();
		TEST_ASSERT_EQUALS((int) q.Bytes(), 0);
		TEST_ASSERT(q.Push(6, 100));
		// the world link's queue has its bounds
		TEST_ASSERT(hs::zone_thread::kMaxPausedWorldMessages > 0 && hs::zone_thread::kMaxPausedWorldBytes > 0);
	}
};
