#pragma once
// Slice H5-2 (docs/server/zone-hosts.md 3.5, 3.8, 3.10, 4.8): the parts of common that several zone threads of one
// host use at once. Each case runs threads against the shared object; built with EQEMU_SANITIZE=thread
// (docs/server/zone-hosts.md H5-2, "TSan unit runs") a race fails the run with a ThreadSanitizer report.

#include "common/database/script_store.h"
#include "common/eqemu_logsys.h"
#include "common/events/player_event_logs.h"
#include "common/hs_snapshot.h"
#include "common/net/reliable_stream_pooling.h"
#include "common/net/tcp_connection_pooling.h"
#include "common/reentrant.h"
#include "common/relaxed_atomic.h"
#include "common/timer.h"
#include "cppunit/cpptest.h"

#include <atomic>
#include <cstring>
#include <ctime>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

class ThreadSafetyTest : public Test::Suite {
public:
	ThreadSafetyTest()
	{
		TEST_ADD(ThreadSafetyTest::SendBufferPoolPerThreadTest);
		TEST_ADD(ThreadSafetyTest::SendBufferPoolGrowTest);
		TEST_ADD(ThreadSafetyTest::WriteReqPoolPerThreadTest);
		TEST_ADD(ThreadSafetyTest::TimerPerThreadTest);
		TEST_ADD(ThreadSafetyTest::ReentrantTest);
		TEST_ADD(ThreadSafetyTest::SnapshotTest);
		TEST_ADD(ThreadSafetyTest::PlayerEventSettingsTest);
		TEST_ADD(ThreadSafetyTest::LogSettingsTest);
		TEST_ADD(ThreadSafetyTest::ConsoleHookPerThreadTest);
		TEST_ADD(ThreadSafetyTest::ScriptStoreSnapshotTest);
	}

	~ThreadSafetyTest() override { hs::quests::ScriptStore::Instance().SetForTest({}, {}); }

private:
	static constexpr int kThreads = 8;

	template <typename F>
	static void RunThreads(int n, F f)
	{
		std::vector<std::thread> threads;
		threads.reserve(n);
		for (int i = 0; i < n; ++i) {
			threads.emplace_back([&f, i] { f(i); });
		}
		for (auto& t : threads) {
			t.join();
		}
	}

	// Each thread has its own pool (the old process-wide one raced in grow()), and every send it acquires is
	// released to the pool it came from.
	void SendBufferPoolPerThreadTest()
	{
		std::vector<const SendBufferPool*> pools(kThreads, nullptr);
		std::atomic<int>                   bad{0};
		RunThreads(kThreads, [&](int t) {
			auto& pool = SendBufferPool::ForThisThread();
			if (&pool != &SendBufferPool::ForThisThread()) {
				++bad;
			}
			pools[t] = &pool;
			// hold up to 100 at a time, past the default 64, so this thread's pool grows
			std::mt19937                     rng(1234u + static_cast<unsigned>(t));
			std::vector<EmbeddedContext*>    held;
			for (int i = 0; i < 100000; ++i) {
				if (held.size() < 100 && (held.empty() || rng() % 2 == 0)) {
					auto got = pool.acquire();
					if (!got) {
						++bad;
						continue;
					}
					auto [req, data, ctx] = *got;
					if (ctx->pool != &pool) {
						++bad;
					}
					data[0] = static_cast<char>(i);
					held.push_back(ctx);
				}
				else {
					const size_t at = rng() % held.size();
					pool.release(held[at]);
					held[at] = held.back();
					held.pop_back();
				}
			}
			for (auto* ctx : held) {
				pool.release(ctx);
			}
			if (pool.FreeCount() != pool.Capacity() || pool.Capacity() < 100) {
				++bad;
			}
		});
		TEST_ASSERT(bad == 0);
		std::set<const SendBufferPool*> distinct(pools.begin(), pools.end());
		TEST_ASSERT(distinct.size() == static_cast<size_t>(kThreads));
	}

	// The design's case: capacity 1, so grows happen all the time; 8 threads, 100,000 acquire/release each, each on
	// its own pool; no slot leaked (every slot free at the end).
	void SendBufferPoolGrowTest()
	{
		std::atomic<int> bad{0};
		RunThreads(kThreads, [&](int t) {
			SendBufferPool               pool(1);
			std::mt19937                 rng(99u + static_cast<unsigned>(t));
			std::vector<EmbeddedContext*> held;
			for (int i = 0; i < 100000; ++i) {
				if (held.size() < 40 && (held.empty() || rng() % 3 != 0)) {
					auto got = pool.acquire();
					if (!got) {
						++bad;
						continue;
					}
					held.push_back(std::get<2>(*got));
				}
				else {
					const size_t at = rng() % held.size();
					pool.release(held[at]);
					held[at] = held.back();
					held.pop_back();
				}
			}
			for (auto* ctx : held) {
				pool.release(ctx);
			}
			if (pool.FreeCount() != pool.Capacity() || pool.Capacity() < 32) {
				++bad;
			}
		});
		TEST_ASSERT(bad == 0);
	}

	void WriteReqPoolPerThreadTest()
	{
		std::vector<const WriteReqPool*> pools(4, nullptr);
		std::atomic<int>                 bad{0};
		RunThreads(4, [&](int t) {
			auto& pool = WriteReqPool::ForThisThread();
			pools[t]   = &pool;
			std::vector<TCPWriteReq*> held;
			for (int i = 0; i < 2000; ++i) {
				auto got = pool.acquire();
				if (!got || (*got)->pool != &pool) {
					++bad;
					continue;
				}
				held.push_back(*got);
				if (held.size() > 600) { // past the initial 512: grows
					for (auto* r : held) {
						r->pool->release(r);
					}
					held.clear();
				}
			}
			for (auto* r : held) {
				r->pool->release(r);
			}
		});
		TEST_ASSERT(bad == 0);
		std::set<const WriteReqPool*> distinct(pools.begin(), pools.end());
		TEST_ASSERT(distinct.size() == 4u);
	}

	// current_time is per thread: a thread that never ticks reads 0, whatever another thread's clock says.
	void TimerPerThreadTest()
	{
		Timer::SetCurrentTime();
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		Timer::SetCurrentTime();
		const uint32 mine = Timer::GetCurrentTime();
		TEST_ASSERT(mine >= 4);

		uint32 other_before = 1, other_after = 0;
		std::thread([&] {
			other_before = Timer::GetCurrentTime();
			Timer::SetCurrentTime(); // the first tick of a thread starts its clock at 0
			std::this_thread::sleep_for(std::chrono::milliseconds(3));
			Timer::SetCurrentTime();
			other_after = Timer::GetCurrentTime();
		}).join();
		TEST_ASSERT(other_before == 0);
		TEST_ASSERT(other_after >= 2 && other_after < mine + 1000);
		TEST_ASSERT(Timer::GetCurrentTime() == mine);
	}

	void ReentrantTest()
	{
		const std::time_t t = 86400 * 365; // 1971-01-01 00:00:00 UTC
		const std::tm     u = hs::UtcTime(t);
		TEST_ASSERT(u.tm_year == 71 && u.tm_mon == 0 && u.tm_mday == 1 && u.tm_hour == 0);
		const std::tm l = hs::LocalTime(t);
		TEST_ASSERT(l.tm_year == 70 || l.tm_year == 71);

		// two scans interleaved, as two zone threads would: each keeps its own place
		char a[] = "one^two^three";
		char b[] = "x^y";
		char* sa = nullptr;
		char* sb = nullptr;
		std::string got;
		for (char *p = hs::StrTok(a, "^", &sa), *q = hs::StrTok(b, "^", &sb); p || q;
			 p = p ? hs::StrTok(nullptr, "^", &sa) : nullptr, q = q ? hs::StrTok(nullptr, "^", &sb) : nullptr) {
			got += std::string(p ? p : "-") + "/" + (q ? q : "-") + ";";
		}
		TEST_ASSERT_EQUALS(got, std::string("one/x;two/y;three/-;"));

		// UtcTime from many threads at once
		std::atomic<int> bad{0};
		RunThreads(kThreads, [&](int i) {
			for (int n = 0; n < 2000; ++n) {
				const std::time_t when = static_cast<std::time_t>(i) * 86400 + n * 60;
				const std::tm     tm   = hs::UtcTime(when);
				if (tm.tm_mday != 1 + i + (n * 60) / 86400 || tm.tm_hour != (n * 60) / 3600 % 24) {
					++bad;
				}
			}
		});
		TEST_ASSERT(bad == 0);
	}

	void SnapshotTest()
	{
		hs::Snapshot<std::vector<int>> snap;
		TEST_ASSERT(snap.Get() == nullptr);
		snap.Publish(std::vector<int>{1, 2, 3});
		auto held = snap.Get();
		snap.Publish(std::vector<int>{4});
		TEST_ASSERT(held->size() == 3 && (*held)[2] == 3); // a holder keeps its value
		TEST_ASSERT(snap.Get()->size() == 1);

		// a reader always sees a whole value: every element equals the size
		snap.Publish(std::vector<int>{1});
		std::atomic<bool> done{false};
		std::atomic<int>  bad{0};
		std::thread       reader([&] {
			while (!done.load()) {
				auto v = snap.Get();
				for (int x : *v) {
					if (x != static_cast<int>(v->size())) {
						++bad;
					}
				}
			}
		});
		for (int i = 1; i <= 1000; ++i) {
			snap.Publish(std::vector<int>(static_cast<size_t>(i % 50 + 1), i % 50 + 1));
		}
		done = true;
		reader.join();
		TEST_ASSERT(bad == 0);
	}

	// The design's settings snapshot case: a reader calls IsEventEnabled while another thread reloads 1,000 times.
	void PlayerEventSettingsTest()
	{
		PlayerEventLogs logs;
		auto            rows = [](bool on) {
			std::vector<PlayerEventLogSettingsRepository::PlayerEventLogSettings> r;
			for (int id : {static_cast<int>(PlayerEvent::LOOT_ITEM), static_cast<int>(PlayerEvent::TRADE)}) {
				auto e          = PlayerEventLogSettingsRepository::NewEntity();
				e.id            = id;
				e.event_enabled = on ? 1 : 0;
				r.push_back(e);
			}
			return r;
		};
		logs.ApplySettingsForTest(rows(true));
		TEST_ASSERT(logs.IsEventEnabled(PlayerEvent::LOOT_ITEM) && logs.IsEventEnabled(PlayerEvent::TRADE));
		auto held = logs.GetSettings();
		logs.ApplySettingsForTest(rows(false));
		TEST_ASSERT(!logs.IsEventEnabled(PlayerEvent::LOOT_ITEM));
		TEST_ASSERT((*held)[PlayerEvent::LOOT_ITEM].event_enabled == 1); // the snapshot taken before is unchanged
		TEST_ASSERT(!logs.IsEventEnabled(static_cast<PlayerEvent::EventType>(PlayerEvent::MAX)));

		std::atomic<bool> done{false};
		std::atomic<int>  bad{0};
		std::atomic<long> reads{0};
		std::thread       reader([&] {
			while (!done.load()) {
				// both rows change together in each reload, so one snapshot never has them differ
				auto s = logs.GetSettings();
				if ((*s)[PlayerEvent::LOOT_ITEM].event_enabled != (*s)[PlayerEvent::TRADE].event_enabled) {
					++bad;
				}
				logs.IsEventEnabled(PlayerEvent::LOOT_ITEM);
				++reads;
			}
		});
		for (int i = 0; i < 1000; ++i) {
			// A busy runner may schedule the entire writer loop before any reader.
			// Keep publishing after at least one snapshot has actually been checked.
			if (i == 500) {
				while (reads.load() == 0) {
					std::this_thread::yield();
				}
			}
			logs.ApplySettingsForTest(rows(i % 2 == 0));
		}
		done = true;
		reader.join();
		TEST_ASSERT(bad == 0);
		TEST_ASSERT(reads > 0);
	}

	// Log levels are relaxed atomics: one thread rewrites them (a Logs reload, the API) while others log.
	void LogSettingsTest()
	{
		auto* log       = EQEmuLogSys::Instance();
		auto  saved     = log->SaveSettings();
		std::atomic<bool> done{false};
		std::atomic<int>  bad{0};
		std::vector<std::thread> readers;
		for (int r = 0; r < 4; ++r) {
			readers.emplace_back([&] {
				while (!done.load()) {
					const uint8 v = log->log_settings[Logs::Loot].log_to_gmsay;
					if (v > 3) {
						++bad;
					}
					log->IsLogEnabled(Logs::General, Logs::Loot);
				}
			});
		}
		for (int i = 0; i < 1000; ++i) {
			log->log_settings[Logs::Loot].log_to_gmsay        = static_cast<uint8>(i % 4);
			log->log_settings[Logs::Loot].is_category_enabled = static_cast<uint8>(i % 2);
			auto copy = log->SaveSettings(); // whole-array copies, as SilenceConsoleLogging makes
			(void) copy;
		}
		done = true;
		for (auto& t : readers) {
			t.join();
		}
		log->RestoreSettings(saved);
		TEST_ASSERT(bad == 0);

		hs::Relaxed<int> r = 5;
		r = r + 1;
		hs::Relaxed<int> c = r;
		TEST_ASSERT(c == 6 && r.load() == 6);
	}

	// The console hook is per thread: each zone thread's API sees its own lines only.
	void ConsoleHookPerThreadTest()
	{
		auto* log   = EQEmuLogSys::Instance();
		auto  saved = log->SaveSettings();
		log->log_settings[Logs::Info].log_to_console      = static_cast<uint8>(Logs::General);
		log->log_settings[Logs::Info].is_category_enabled = 1;

		std::vector<int> seen(3, 0);
		std::vector<int> foreign(3, 0);
		RunThreads(3, [&](int t) {
			const std::string mark = "hook-thread-" + std::to_string(t);
			log->SetConsoleHandler([&, t, mark](uint16, const std::string& line) {
				if (line.find(mark) != std::string::npos) {
					seen[t]++;
				}
				else if (line.find("hook-thread-") != std::string::npos) {
					foreign[t]++;
				}
			});
			for (int i = 0; i < 5; ++i) {
				LogInfo("{} line {}", mark, i);
			}
			log->SetConsoleHandler(nullptr);
		});
		log->RestoreSettings(saved);
		for (int t = 0; t < 3; ++t) {
			TEST_ASSERT(seen[t] == 5);
			TEST_ASSERT(foreign[t] == 0);
		}
	}

	// ScriptStore is an immutable snapshot: readers on other threads while a thread reloads it.
	void ScriptStoreSnapshotTest()
	{
		auto& store = hs::quests::ScriptStore::Instance();
		auto  load  = [&](bool a) {
			store.SetForTest(
				{{"quests", ""}, {"quests/lua_modules", "lua_modules/"}},
				a ? std::vector<std::string>{"qeynos2/a.lua", "qeynos2/b.lua"}
				  : std::vector<std::string>{"qeynos2/c.lua", "qeynos2/d.lua"},
				{},
				a ? std::vector<std::pair<std::string, uint8_t>>{{"qeynos2/a.lua", 1}, {"qeynos2/b.lua", 1}}
				  : std::vector<std::pair<std::string, uint8_t>>{{"qeynos2/c.lua", 2}, {"qeynos2/d.lua", 2}}
			);
		};
		load(true);
		TEST_ASSERT(store.Exists("quests/qeynos2/a.lua") && store.HandlersOf("qeynos2/a.lua") == 1);

		std::atomic<bool> done{false};
		std::atomic<int>  bad{0};
		std::vector<std::thread> readers;
		for (int r = 0; r < 3; ++r) {
			readers.emplace_back([&] {
				while (!done.load()) {
					const auto keys = store.List("qeynos2/");
					// a whole load: two keys, of one set
					if (keys.size() != 2 || (keys[0] == "qeynos2/a.lua") != (keys[1] == "qeynos2/b.lua")) {
						++bad;
					}
					store.Exists("quests/qeynos2/c.lua");
					store.Key("quests/lua_modules/x.lua");
					store.HandlersOf("qeynos2/d.lua");
				}
			});
		}
		for (int i = 0; i < 1000; ++i) {
			load(i % 2 == 0);
		}
		done = true;
		for (auto& t : readers) {
			t.join();
		}
		TEST_ASSERT(bad == 0);
		store.SetForTest({}, {});
	}
};
