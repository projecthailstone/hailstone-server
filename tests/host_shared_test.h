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

// Slice H5-3d (docs/server/zone-hosts.md 3.10): host-shared reloads and class V data per zone thread. No database;
// every run, also under TSan (utils/scripts/hs_tsan_tests.sh).
//
//   SharedReloadServesEveryCallerTest  8 threads x 200 requests at once: every call returns after a run that began
//                          after it was made; runs + coalesced = requests, and far fewer runs than requests
//   SharedReloadSingleCallerTest  one caller alone runs every time (nothing to coalesce with)
//   SharedReloadExceptionTest  a run that throws leaves its request uncovered: the next request runs
//   ProfanitySnapshotTest  readers redact and check messages on 4 threads while a writer publishes 1,000 lists; a
//                          reader's list never changes under it; the final list is the last one published
//   ProfanityRedactTest    redaction and the edit-free API on a test list (behaviour as before H5-3d)
//   ClassVPerZoneThreadTest  SkillCaps, EvolvingItemsManager, ZoneStore and the saylink cache: two zone threads (alive
//                          at once) have their own, neither the process's; two other threads share the process's
//   SaylinkDatabasePerZoneThreadTest  SayLinkEngine::SetDatabase on a zone thread is that thread's only
//   ScriptStorePinTest     a thread that pinned the quest store keeps its snapshot while another publishes a new one,
//                          sees the new one when it pins again; unpinned threads see the current one; SetForTest unpins
//   SoleZoneThreadRewriteTest  RunAsSoleZoneThread runs with one zone thread and holds off a second one's Mark() until
//                          it returns; refused (fn not run) while two zone threads are live

#include "common/database/script_store.h"
#include "common/evolving_items.h"
#include "common/hs_shared_reload.h"
#include "common/profanity_manager.h"
#include "common/say_link.h"
#include "common/skill_caps.h"
#include "common/zone_store.h"
#include "common/zone_thread_flag.h"
#include "cppunit/cpptest.h"
#include "zone/zone_thread.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

class HostSharedTest : public Test::Suite {
	typedef void (HostSharedTest::*TestFunction)(void);
public:
	HostSharedTest()
	{
		TEST_ADD(HostSharedTest::SharedReloadServesEveryCallerTest);
		TEST_ADD(HostSharedTest::SharedReloadSingleCallerTest);
		TEST_ADD(HostSharedTest::SharedReloadExceptionTest);
		TEST_ADD(HostSharedTest::ProfanitySnapshotTest);
		TEST_ADD(HostSharedTest::ProfanityRedactTest);
		TEST_ADD(HostSharedTest::ClassVPerZoneThreadTest);
		TEST_ADD(HostSharedTest::SaylinkDatabasePerZoneThreadTest);
		TEST_ADD(HostSharedTest::ScriptStorePinTest);
		TEST_ADD(HostSharedTest::SoleZoneThreadRewriteTest);
	}

private:
	// Releases its threads together
	struct Gate {
		explicit Gate(int n) : want(n) {}
		void Arrive()
		{
			++arrived;
			while (arrived.load() < want) {
				std::this_thread::yield();
			}
		}
		const int        want;
		std::atomic<int> arrived{0};
	};

	void SharedReloadServesEveryCallerTest()
	{
		constexpr int     kThreads  = 8;
		constexpr int     kRequests = 200;
		hs::SharedReload  reload;
		std::atomic<int>  begun{0};    // runs begun (a run's number is begun after its increment)
		std::atomic<int>  finished{0}; // the number of the last run that finished (runs are serialised)
		std::atomic<int>  stale{0};    // calls that returned without a run that began after they were made
		Gate              gate(kThreads);

		auto worker = [&] {
			gate.Arrive();
			for (int i = 0; i < kRequests; ++i) {
				const int before = begun.load(); // every run up to this number began before this call
				reload.Request([&] {
					const int me = ++begun;
					std::this_thread::sleep_for(std::chrono::microseconds(50));
					finished = me;
				});
				if (finished.load() <= before) {
					++stale;
				}
			}
		};
		std::vector<std::thread> threads;
		for (int t = 0; t < kThreads; ++t) {
			threads.emplace_back(worker);
		}
		for (auto &t : threads) {
			t.join();
		}

		const uint64_t total = uint64_t(kThreads) * kRequests;
		TEST_ASSERT_EQUALS(stale.load(), 0);
		TEST_ASSERT_EQUALS(reload.Runs() + reload.Coalesced(), total);
		TEST_ASSERT_EQUALS(reload.Runs(), uint64_t(begun.load()));
		TEST_ASSERT(reload.Coalesced() > 0);
		TEST_ASSERT(reload.Runs() < total);
	}

	void SharedReloadSingleCallerTest()
	{
		hs::SharedReload reload;
		int              runs = 0;
		for (int i = 0; i < 10; ++i) {
			TEST_ASSERT(reload.Request([&] { ++runs; }));
		}
		TEST_ASSERT_EQUALS(runs, 10);
		TEST_ASSERT_EQUALS(reload.Coalesced(), uint64_t(0));
	}

	void SharedReloadExceptionTest()
	{
		hs::SharedReload reload;
		bool             thrown = false;
		try {
			reload.Request([] { throw std::runtime_error("load failed"); });
		}
		catch (const std::runtime_error &) {
			thrown = true;
		}
		TEST_ASSERT(thrown);
		TEST_ASSERT_EQUALS(reload.Runs(), uint64_t(0));
		int runs = 0;
		TEST_ASSERT(reload.Request([&] { ++runs; }));
		TEST_ASSERT_EQUALS(runs, 1);
	}

	void ProfanitySnapshotTest()
	{
		using List = EQ::ProfanityManager::List;
		const auto saved = EQ::ProfanityManager::GetProfanityList();

		std::atomic<bool> stop{false};
		std::atomic<int>  torn{0};
		std::atomic<long> reads{0};
		auto reader = [&] {
			while (!stop.load()) {
				// a held list stays whole: its words all carry the same generation
				const auto list = EQ::ProfanityManager::GetProfanityList();
				if (!list->empty()) {
					const auto gen = list->front().substr(0, list->front().find('x'));
					for (const auto &w : *list) {
						if (w.compare(0, gen.size(), gen) != 0) {
							++torn;
						}
					}
				}
				std::string msg = "a message with gggxword in it";
				EQ::ProfanityManager::RedactMessage(msg);
				char buf[64];
				std::strcpy(buf, "another gggxword here");
				EQ::ProfanityManager::RedactMessage(buf);
				EQ::ProfanityManager::ContainsCensoredLanguage(msg);
				EQ::ProfanityManager::IsCensorshipActive();
				++reads;
			}
		};
		std::vector<std::thread> readers;
		for (int i = 0; i < 4; ++i) {
			readers.emplace_back(reader);
		}
		for (int i = 0; i < 1000; ++i) {
			// A busy runner may schedule the entire writer loop before any reader.
			// Keep publishing after at least one snapshot has actually been checked.
			if (i == 500) {
				while (reads.load() == 0) {
					std::this_thread::yield();
				}
			}
			const std::string gen = "g" + std::to_string(i);
			EQ::ProfanityManager::SetProfanityListForTest(List{gen + "xone", gen + "xtwo", gen + "xthree"});
		}
		stop = true;
		for (auto &t : readers) {
			t.join();
		}

		TEST_ASSERT_EQUALS(torn.load(), 0);
		TEST_ASSERT(reads.load() > 0);
		const auto last = EQ::ProfanityManager::GetProfanityList();
		TEST_ASSERT_EQUALS(last->size(), size_t(3));
		TEST_ASSERT_EQUALS(last->front(), std::string("g999xone"));

		EQ::ProfanityManager::SetProfanityListForTest(*saved);
	}

	void ProfanityRedactTest()
	{
		const auto saved = EQ::ProfanityManager::GetProfanityList();

		EQ::ProfanityManager::SetProfanityListForTest({});
		TEST_ASSERT(!EQ::ProfanityManager::IsCensorshipActive());

		EQ::ProfanityManager::SetProfanityListForTest({"darn"});
		TEST_ASSERT(EQ::ProfanityManager::IsCensorshipActive());
		std::string msg = "oh darn it, darnation";
		EQ::ProfanityManager::RedactMessage(msg);
		TEST_ASSERT_EQUALS(msg, std::string("oh **** it, darnation")); // a word, not a part of one
		char buf[32];
		std::strcpy(buf, "Darn!");
		EQ::ProfanityManager::RedactMessage(buf);
		TEST_ASSERT_EQUALS(std::string(buf), std::string("****!"));
		TEST_ASSERT(EQ::ProfanityManager::ContainsCensoredLanguage("what the darn"));
		TEST_ASSERT(!EQ::ProfanityManager::ContainsCensoredLanguage("all good"));

		// a list taken before a change is not changed by it
		const auto held = EQ::ProfanityManager::GetProfanityList();
		EQ::ProfanityManager::SetProfanityListForTest({"heck", "drat"});
		TEST_ASSERT_EQUALS(held->size(), size_t(1));
		TEST_ASSERT_EQUALS(EQ::ProfanityManager::GetProfanityList()->size(), size_t(2));

		EQ::ProfanityManager::SetProfanityListForTest(*saved);
	}

	struct VView {
		const void *skill_caps = nullptr;
		const void *evolving   = nullptr;
		const void *zones      = nullptr;
	};

	static VView Look()
	{
		VView v;
		v.skill_caps = SkillCaps::Instance();
		v.evolving   = EvolvingItemsManager::Instance();
		v.zones      = ZoneStore::Instance();
		return v;
	}

	static bool AllDistinct(const VView &a, const VView &b)
	{
		return a.skill_caps != b.skill_caps && a.evolving != b.evolving && a.zones != b.zones;
	}

	void ClassVPerZoneThreadTest()
	{
		const VView main_view = Look(); // the test runner is not a zone thread: the process's
		VView       zone_views[2];
		Gate        recorded(2);
		auto zone_thread = [&](VView &v) {
			hs::zone_thread::t_zone_thread = true;
			v = Look();
			recorded.Arrive(); // both alive while they look (a joined thread's TLS block is reused)
		};
		std::thread a(zone_thread, std::ref(zone_views[0]));
		std::thread b(zone_thread, std::ref(zone_views[1]));
		a.join();
		b.join();
		TEST_ASSERT(AllDistinct(zone_views[0], zone_views[1]));
		TEST_ASSERT(AllDistinct(zone_views[0], main_view));
		TEST_ASSERT(AllDistinct(zone_views[1], main_view));

		VView       plain_views[2];
		std::thread p([&] { plain_views[0] = Look(); });
		std::thread q([&] { plain_views[1] = Look(); });
		p.join();
		q.join();
		for (const auto &v : plain_views) {
			TEST_ASSERT(v.skill_caps == main_view.skill_caps);
			TEST_ASSERT(v.evolving == main_view.evolving);
			TEST_ASSERT(v.zones == main_view.zones);
		}
	}

	void SaylinkDatabasePerZoneThreadTest()
	{
		auto *const saved  = EQ::SayLinkEngine::GetDatabase();
		auto *const fake_a = reinterpret_cast<SharedDatabase *>(uintptr_t(0x1000));
		auto *const fake_b = reinterpret_cast<SharedDatabase *>(uintptr_t(0x2000));
		auto *const fake_p = reinterpret_cast<SharedDatabase *>(uintptr_t(0x3000));

		EQ::SayLinkEngine::SetDatabase(fake_p); // the process's (this thread is not a zone thread)

		SharedDatabase *seen[2]   = {nullptr, nullptr};
		SharedDatabase *before[2] = {fake_p, fake_p};
		size_t          cached[2] = {1, 1};
		Gate            set(2);
		auto zone_thread = [&](int i, SharedDatabase *mine) {
			hs::zone_thread::t_zone_thread = true;
			before[i] = EQ::SayLinkEngine::GetDatabase(); // a new zone thread has none
			cached[i] = EQ::SayLinkEngine::CachedSaylinkCount();
			EQ::SayLinkEngine::SetDatabase(mine);
			set.Arrive(); // both have set theirs before either reads
			seen[i] = EQ::SayLinkEngine::GetDatabase();
			EQ::SayLinkEngine::SetDatabase(nullptr); // nothing dangles past the test
		};
		std::thread a(zone_thread, 0, fake_a);
		std::thread b(zone_thread, 1, fake_b);
		a.join();
		b.join();

		TEST_ASSERT(before[0] == nullptr && before[1] == nullptr);
		TEST_ASSERT_EQUALS(cached[0] + cached[1], size_t(0));
		TEST_ASSERT(seen[0] == fake_a);
		TEST_ASSERT(seen[1] == fake_b);
		TEST_ASSERT(EQ::SayLinkEngine::GetDatabase() == fake_p);

		SharedDatabase *plain = nullptr;
		std::thread     w([&] { plain = EQ::SayLinkEngine::GetDatabase(); });
		w.join();
		TEST_ASSERT(plain == fake_p); // another thread that is not a zone thread shares the process's

		EQ::SayLinkEngine::SetDatabase(saved);
	}
	void ScriptStorePinTest()
	{
		auto &store = hs::quests::ScriptStore::Instance();
		store.SetForTest({{"quests", ""}}, {"qeynos2/a.lua"});

		std::atomic<int> step{0};
		bool pinned_old[2] = {false, false}; // a, b while pinned before the new publish
		bool repinned[2]   = {false, false}; // a, b after pinning again
		bool unpinned[2]   = {false, false}; // a, b after Unpin
		bool pinned_here   = false;
		std::thread zone([&] {
			store.Pin(); // its quest reload (QuestParserCollection::ReloadQuests)
			pinned_here = store.PinnedHere();
			step = 1;
			while (step.load() < 2) {
				std::this_thread::yield();
			}
			pinned_old[0] = store.Exists("quests/qeynos2/a.lua");
			pinned_old[1] = store.Exists("quests/qeynos2/b.lua");
			store.Pin(); // its next reload
			repinned[0] = store.Exists("quests/qeynos2/a.lua");
			repinned[1] = store.Exists("quests/qeynos2/b.lua");
			store.Unpin();
			unpinned[0] = store.Exists("quests/qeynos2/a.lua");
			unpinned[1] = store.Exists("quests/qeynos2/b.lua");
		});
		while (step.load() < 1) {
			std::this_thread::yield();
		}
		store.SetForTest({{"quests", ""}}, {"qeynos2/b.lua"}); // another zone's reload published a new index
		const bool main_sees_b = store.Exists("quests/qeynos2/b.lua") && !store.Exists("quests/qeynos2/a.lua");
		step = 2;
		zone.join();

		TEST_ASSERT(pinned_here);
		TEST_ASSERT(pinned_old[0] && !pinned_old[1]); // its own reload's view, not the other zone's
		TEST_ASSERT(!repinned[0] && repinned[1]);
		TEST_ASSERT(!unpinned[0] && unpinned[1]);
		TEST_ASSERT(main_sees_b);

		bool other_sees_b = false;
		std::thread other([&] { other_sees_b = store.Exists("quests/qeynos2/b.lua"); });
		other.join();
		TEST_ASSERT(other_sees_b);

		// SetForTest unpins the calling thread: the test reads what it set
		store.Pin();
		store.SetForTest({{"quests", ""}}, {"qeynos2/c.lua"});
		TEST_ASSERT(!store.PinnedHere());
		TEST_ASSERT(store.Exists("quests/qeynos2/c.lua"));

		store.SetForTest({}, {});
	}

	void SoleZoneThreadRewriteTest()
	{
		TEST_ASSERT_EQUALS(hs::zone_thread::LiveZoneThreads(), 0);

		std::atomic<bool> second_marked{false};
		std::atomic<bool> second_started{false};
		std::atomic<bool> second_release{false};
		bool              ran_alone        = false;
		bool              marked_during_fn = true;
		bool              refused          = false;
		bool              refused_ran      = false;
		int               live_refused     = 0;
		int               live_alone       = -1;
		bool              ran_after        = false;
		std::thread       second;

		std::thread first([&] {
			hs::zone_thread::Mark();
			ran_alone = hs::zone_thread::RunAsSoleZoneThread([&] {
				// a second zone thread starts while the tables are rewritten: its Mark() waits for this to end
				second = std::thread([&] {
					second_started = true;
					hs::zone_thread::Mark();
					second_marked = true;
					while (!second_release.load()) {
						std::this_thread::yield();
					}
					hs::zone_thread::Mark(false);
				});
				while (!second_started.load()) {
					std::this_thread::yield();
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
				marked_during_fn = second_marked.load();
			}, &live_alone);
			while (!second_marked.load()) {
				std::this_thread::yield();
			}
			refused = !hs::zone_thread::RunAsSoleZoneThread([&] { refused_ran = true; }, &live_refused);
			second_release = true;
			second.join();
			ran_after = hs::zone_thread::RunAsSoleZoneThread([] {});
			hs::zone_thread::Mark(false);
		});
		first.join();

		TEST_ASSERT(ran_alone);
		TEST_ASSERT_EQUALS(live_alone, 1);
		TEST_ASSERT(!marked_during_fn);
		TEST_ASSERT(refused);
		TEST_ASSERT(!refused_ran);
		TEST_ASSERT_EQUALS(live_refused, 2);
		TEST_ASSERT(ran_after);
		TEST_ASSERT_EQUALS(hs::zone_thread::LiveZoneThreads(), 0);
	}
};
