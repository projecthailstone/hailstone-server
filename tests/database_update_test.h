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

// The migration runner's phases (docs/server/hot-patch-ops.md 5.1-5.2, slice D5-3a): a pass runs only the asked
// phases and skips the others (a pending contract entry doesn't block a later expand entry); a contract entry is
// refused before its release; a release whose newest entry is a contract boots on a database where only its expand
// entries ran; data entries never block boot, their warm-up pass is not recorded and a stale one runs again; needs;
// the applied set over db_version's integer; upstream and bots entries are offline unless marked expand (owner
// answer 4.36); the real manifests pass the lint; release.json's phases; hailstorm.json's database.migrate_at_boot.

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/database/migration_runner.h"
#include "common/eqemu_config.h"
#include "common/hs_named_lock.h"
#include "common/hs_release.h"
#include "common/version.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

class DatabaseUpdateTest : public Test::Suite {
public:
	DatabaseUpdateTest()
	{
		TEST_ADD(DatabaseUpdateTest::PhaseNamesTest);
		TEST_ADD(DatabaseUpdateTest::UpstreamOfflineTest);
		TEST_ADD(DatabaseUpdateTest::RealManifestsTest);
		TEST_ADD(DatabaseUpdateTest::OnlyAskedPhasesTest);
		TEST_ADD(DatabaseUpdateTest::ContractRefusedBeforeReleaseTest);
		TEST_ADD(DatabaseUpdateTest::ContractRunsAfterReleaseTest);
		TEST_ADD(DatabaseUpdateTest::ContractRollbackNewerTest);
		TEST_ADD(DatabaseUpdateTest::NewestContractBootsTest);
		TEST_ADD(DatabaseUpdateTest::DataNeverBlocksBootTest);
		TEST_ADD(DatabaseUpdateTest::DataWarmupAndStaleTest);
		TEST_ADD(DatabaseUpdateTest::NeedsTest);
		TEST_ADD(DatabaseUpdateTest::CheckSaysAppliedTest);
		TEST_ADD(DatabaseUpdateTest::FailureStopsTest);
		TEST_ADD(DatabaseUpdateTest::NoPhaseRefusedTest);
		TEST_ADD(DatabaseUpdateTest::AppliedSetTest);
		TEST_ADD(DatabaseUpdateTest::BootUpstreamTest);
		TEST_ADD(DatabaseUpdateTest::LinearTrackTest);
		TEST_ADD(DatabaseUpdateTest::LintTest);
		TEST_ADD(DatabaseUpdateTest::BatchTest);
		TEST_ADD(DatabaseUpdateTest::ReleaseStateTest);
		TEST_ADD(DatabaseUpdateTest::AppliedTableTest);
		TEST_ADD(DatabaseUpdateTest::ReleaseManifestTest);
		TEST_ADD(DatabaseUpdateTest::MigrateAtBootConfigTest);
	}

private:
	using Phase = MigrationPhase;
	using Outcome = hs::migrations::Outcome;

	static constexpr const char* kShaS = "1111111111111111111111111111111111111111";
	static constexpr const char* kShaT = "2222222222222222222222222222222222222222";
	static constexpr const char* kShaR = "3333333333333333333333333333333333333333";

	static ManifestEntry Entry(int version, Phase phase, std::string after = {}, std::vector<int> needs = {})
	{
		ManifestEntry e{};
		e.version       = version;
		e.description   = "entry_" + std::to_string(version);
		e.check         = "SHOW TABLES LIKE 'x'";
		e.condition     = "empty";
		e.sql           = "SQL " + std::to_string(version);
		e.phase         = phase;
		e.after_release = std::move(after);
		e.needs         = std::move(needs);
		return e;
	}

	// a database in memory: which entries' checks say "still to run", what ran, what was recorded
	struct MemoryStore : hs::migrations::Store {
		std::set<int>    done_by_hand; // their check says there is nothing to do
		std::set<int>    fail;         // their SQL fails
		std::set<int>    fail_record;
		std::vector<int> ran;
		std::vector<int> recorded;
		int              backups = 0;

		bool NeedsRun(const ManifestEntry& e) override { return !done_by_hand.contains(e.version); }
		bool Apply(const ManifestEntry& e, std::string* error) override
		{
			if (fail.contains(e.version)) {
				*error = "(#1064) syntax";
				return false;
			}
			ran.push_back(e.version);
			return true;
		}
		bool Record(const ManifestEntry& e, Phase, std::string* error) override
		{
			if (fail_record.contains(e.version)) {
				*error = "record failed";
				return false;
			}
			recorded.push_back(e.version);
			return true;
		}
		void BeforeFirstApply() override { ++backups; }
	};

	static hs::migrations::RunOptions Options(hs::migrations::PhaseSet phases, int high = 100)
	{
		hs::migrations::RunOptions o;
		o.phases      = phases;
		o.binary_high = high;
		return o;
	}

	static const hs::migrations::Step* StepOf(const hs::migrations::Report& r, int version)
	{
		for (const auto& s : r.steps) {
			if (s.version == version) {
				return &s;
			}
		}
		return nullptr;
	}

	static hs::migrations::ReleaseState Cluster(std::string committed, std::string rollback = {})
	{
		hs::migrations::ReleaseState s;
		s.cluster   = true;
		s.committed = std::move(committed);
		s.rollback  = std::move(rollback);
		return s;
	}

	void PhaseNamesTest()
	{
		using namespace hs::migrations;
		for (auto p : {Phase::Expand, Phase::Data, Phase::Contract, Phase::Offline}) {
			TEST_ASSERT(ParsePhase(PhaseName(p)) == p);
		}
		TEST_ASSERT(!ParsePhase("unset").has_value());
		TEST_ASSERT(!ParsePhase("Expand").has_value());
		PhaseSet    set = 0;
		std::string error;
		TEST_ASSERT(ParsePhaseList("expand", &set, &error));
		TEST_ASSERT_EQUALS(set, Bit(Phase::Expand));
		TEST_ASSERT(ParsePhaseList("expand,data", &set, &error));
		TEST_ASSERT_EQUALS(set, PhaseSet(Bit(Phase::Expand) | Bit(Phase::Data)));
		TEST_ASSERT_EQUALS(PhaseListName(set), std::string("expand,data"));
		TEST_ASSERT(ParsePhaseList("all", &set, &error));
		TEST_ASSERT_EQUALS(set, kAllPhases);
		TEST_ASSERT_EQUALS(PhaseListName(set), std::string("all"));
		set = 7;
		TEST_ASSERT(!ParsePhaseList("expand,bogus", &set, &error));
		TEST_ASSERT(error.find("bogus") != std::string::npos);
		TEST_ASSERT_EQUALS(set, PhaseSet(7)); // unchanged on a refusal
		TEST_ASSERT(!ParsePhaseList("", &set, &error));
		TEST_ASSERT(!ParsePhaseList("expand,", &set, &error));
	}

	// owner answer 4.36: upstream (9xxx) and bots entries count as offline unless reviewed and marked expand
	void UpstreamOfflineTest()
	{
		using namespace hs::migrations;
		ManifestEntry e{};
		e.version = 9400;
		TEST_ASSERT(EffectivePhase(Track::Server, e) == Phase::Offline);
		TEST_ASSERT(EffectivePhase(Track::Bots, e) == Phase::Offline);
		TEST_ASSERT(EffectivePhase(Track::Custom, e) == Phase::Unset);
		e.phase = Phase::Expand;
		TEST_ASSERT(EffectivePhase(Track::Server, e) == Phase::Expand);
		int offline = 0;
		for (const auto& u : DatabaseUpdate::ServerEntries()) {
			offline += EffectivePhase(Track::Server, u) == Phase::Offline;
		}
		// none is reviewed yet: every upstream entry is offline
		TEST_ASSERT_EQUALS(offline, int(DatabaseUpdate::ServerEntries().size()));
		TEST_ASSERT(!DatabaseUpdate::ServerEntries().empty());
		for (const auto& b : DatabaseUpdate::BotsEntries()) {
			TEST_ASSERT(EffectivePhase(Track::Bots, b) == Phase::Offline);
		}
	}

	// the manifests this build carries: every custom entry has a phase (all expand when D5-3a landed), the lint passes,
	// CUSTOM_REQUIRED_EXPAND names an expand entry
	void RealManifestsTest()
	{
		using namespace hs::migrations;
		for (const auto& p : LintEntries(Track::Custom, DatabaseUpdate::CustomEntries())) {
			fprintf(stderr, "lint: %s\n", p.c_str());
			TEST_ASSERT(false);
		}
		TEST_ASSERT(LintEntries(Track::Server, DatabaseUpdate::ServerEntries()).empty());
		TEST_ASSERT(LintEntries(Track::Bots, DatabaseUpdate::BotsEntries()).empty());
		for (const auto& e : DatabaseUpdate::CustomEntries()) {
			TEST_ASSERT(e.phase != Phase::Unset);
			if (e.version <= 17) { // merged before D5-3a: all expand (step5-plan.md 1.6)
				TEST_ASSERT(e.phase == Phase::Expand);
			}
		}
		const int required = RequiredExpandVersion(DatabaseUpdate::CustomEntries(), CUSTOM_REQUIRED_EXPAND);
		TEST_ASSERT(required > 0);
		TEST_ASSERT(required <= CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(CUSTOM_REQUIRED_EXPAND <= CUSTOM_BINARY_DATABASE_VERSION);
	}

	// --phase expand runs the pending expand entries and skips the rest: the pending contract entry 2 does not block 3
	void OnlyAskedPhasesTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {
			Entry(1, Phase::Expand), Entry(2, Phase::Contract, kShaS), Entry(3, Phase::Expand), Entry(4, Phase::Data),
			Entry(5, Phase::Offline), Entry(6, Phase::Expand),
		};
		Applied applied;
		applied.high_water = 1;
		MemoryStore store;
		auto        r = RunCustom(entries, applied, Options(Bit(Phase::Expand)), store);
		TEST_ASSERT(!r.failed);
		TEST_ASSERT(r.Ok());
		TEST_ASSERT(store.ran == std::vector<int>({3, 6}));
		TEST_ASSERT(store.recorded == std::vector<int>({3, 6}));
		TEST_ASSERT_EQUALS(store.backups, 1);
		TEST_ASSERT(StepOf(r, 1) == nullptr); // applied: not listed
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::SkippedPhase);
		TEST_ASSERT(StepOf(r, 3)->outcome == Outcome::Applied);
		TEST_ASSERT(StepOf(r, 4)->outcome == Outcome::SkippedPhase);
		TEST_ASSERT(StepOf(r, 5)->outcome == Outcome::SkippedPhase);
		TEST_ASSERT(applied.Has(3) && applied.Has(6) && !applied.Has(2) && !applied.Has(4));
		// the integer stops below the pending contract entry
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, applied), 1);

		// a second expand pass has nothing to do, and takes no backup
		MemoryStore again;
		r = RunCustom(entries, applied, Options(Bit(Phase::Expand)), again);
		TEST_ASSERT(again.ran.empty());
		TEST_ASSERT_EQUALS(again.backups, 0);

		// offline in a maintenance window: only 5
		MemoryStore window;
		r = RunCustom(entries, applied, Options(Bit(Phase::Offline)), window);
		TEST_ASSERT(window.ran == std::vector<int>({5}));

		// entries above the binary's version are not this build's
		Applied fresh;
		MemoryStore low;
		RunCustom(entries, fresh, Options(kAllPhases, 3), low);
		TEST_ASSERT(low.ran == std::vector<int>({1, 2, 3}));
	}

	void ContractRefusedBeforeReleaseTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), Entry(2, Phase::Contract, kShaS)};
		Applied applied;
		applied.high_water = 1;

		// committed is R, older than S, and nothing says which is newer: refused
		auto o    = Options(Bit(Phase::Contract));
		o.release = Cluster(kShaR);
		MemoryStore store;
		auto        r = RunCustom(entries, applied, o, store);
		TEST_ASSERT(store.ran.empty());
		TEST_ASSERT(!r.Ok());
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Refused);
		TEST_ASSERT(StepOf(r, 2)->detail.find(kShaS) != std::string::npos);

		// no committed release at all
		o.release = Cluster("");
		TEST_ASSERT(!ContractRefusal(entries[1], o.release).empty());

		// S is committed but the rollback release is R (older): R still reads what the entry drops
		o.release = Cluster(kShaS, kShaR);
		r         = RunCustom(entries, applied, o, store);
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Refused);
		TEST_ASSERT(StepOf(r, 2)->detail.find("rollback") != std::string::npos);

		// the history says the rollback release is older
		o.release.at_or_after = [](std::string_view, std::string_view) -> std::optional<bool> { return false; };
		TEST_ASSERT(ContractRefusal(entries[1], o.release).find("older") != std::string::npos);

		// a contract entry without after_release never runs in the release layout
		auto bare = Entry(3, Phase::Contract);
		TEST_ASSERT(!ContractRefusal(bare, Cluster(kShaS)).empty());
		TEST_ASSERT(store.ran.empty());
		TEST_ASSERT(!applied.Has(2));
	}

	void ContractRunsAfterReleaseTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), Entry(2, Phase::Contract, "1111111")};
		// S committed, no rollback release: allowed (short sha)
		TEST_ASSERT(ContractRefusal(entries[1], Cluster(kShaS)).empty());
		// S committed and S the rollback release too
		TEST_ASSERT(ContractRefusal(entries[1], Cluster(kShaS, kShaS)).empty());
		// T committed, S the rollback release: without a history T is not known to be S or later
		TEST_ASSERT(ContractRefusal(entries[1], Cluster(kShaT, kShaS)).find("committed") != std::string::npos);
		// the history says T is after S: both are S or later
		auto history = [](std::string_view release, std::string_view after) -> std::optional<bool> {
			return (release == kShaT || release == kShaR) && after == "1111111";
		};
		auto s0        = Cluster(kShaT, kShaS);
		s0.at_or_after = history;
		TEST_ASSERT(ContractRefusal(entries[1], s0).empty());
		// T committed, rollback R which the history says is after S
		auto s        = Cluster(kShaT, kShaR);
		s.at_or_after = history;
		TEST_ASSERT(ContractRefusal(entries[1], s).empty());
		// a stand-alone server (one build at a time): allowed, even without after_release
		hs::migrations::ReleaseState alone;
		TEST_ASSERT(ContractRefusal(entries[1], alone).empty());
		TEST_ASSERT(ContractRefusal(Entry(3, Phase::Contract), alone).empty());

		Applied applied;
		applied.high_water = 1;
		auto o             = Options(Bit(Phase::Contract));
		o.release          = s0;
		MemoryStore store;
		auto        r = RunCustom(entries, applied, o, store);
		TEST_ASSERT(r.Ok());
		TEST_ASSERT(store.ran == std::vector<int>({2}));
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, applied), 2);
	}

	// after a rollback deploy (hot-patch-ops.md 7.6) current names the older release and previous-release the newer:
	// the gate checks both, not just the rollback one
	void ContractRollbackNewerTest()
	{
		using namespace hs::migrations;
		// U's contract entry: nothing after T reads the column
		const auto entry = Entry(2, Phase::Contract, kShaT);
		// T was committed, then rolled back by a deploy to R: current -> R (older), previous-release -> T
		auto state        = Cluster(kShaR, kShaT);
		auto history_none = state;
		TEST_ASSERT(!ContractRefusal(entry, history_none).empty());
		TEST_ASSERT(ContractRefusal(entry, history_none).find("committed") != std::string::npos);
		TEST_ASSERT(ContractRefusal(entry, history_none).find(kShaR) != std::string::npos);
		// with a history that knows R is older than T
		state.at_or_after = [](std::string_view release, std::string_view after) -> std::optional<bool> {
			return release == kShaT && after == kShaT;
		};
		TEST_ASSERT(ContractRefusal(entry, state).find("older") != std::string::npos);

		Applied applied;
		applied.high_water = 1;
		auto o             = Options(Bit(Phase::Contract));
		o.release          = state;
		MemoryStore store;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), entry};
		auto r = RunCustom(entries, applied, o, store);
		TEST_ASSERT(store.ran.empty());
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Refused);
		TEST_ASSERT(!applied.Has(2));
	}

	// a release whose newest entry is a contract boots on a database where only its expand entries ran
	void NewestContractBootsTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {
			Entry(1, Phase::Expand), Entry(2, Phase::Expand), Entry(3, Phase::Expand), Entry(4, Phase::Contract, kShaS),
		};
		const int required = RequiredExpandVersion(entries, 4); // CUSTOM_REQUIRED_EXPAND follows the newest entry
		TEST_ASSERT_EQUALS(required, 3);

		Applied applied;
		applied.high_water = 1;
		MemoryStore store;
		RunCustom(entries, applied, Options(Bit(Phase::Expand)), store);
		TEST_ASSERT(store.ran == std::vector<int>({2, 3}));

		BootInputs in;
		in.required = 4;
		TEST_ASSERT(CheckBoot(entries, applied, in).empty());

		// one expand entry behind: refused, and the line names the entry
		Applied behind;
		behind.high_water = 2;
		const auto missing = CheckBoot(entries, behind, in);
		TEST_ASSERT_EQUALS(missing.size(), size_t(1));
		TEST_ASSERT(missing[0].find("[3]") != std::string::npos);
		TEST_ASSERT(missing[0].find("entry_3") != std::string::npos);
		TEST_ASSERT(missing[0].find("expand") != std::string::npos);

		// a build that needs only up to 2 boots there
		in.required = 2;
		TEST_ASSERT(CheckBoot(entries, behind, in).empty());
	}

	void DataNeverBlocksBootTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {
			Entry(1, Phase::Expand), Entry(2, Phase::Data), Entry(3, Phase::Expand), Entry(4, Phase::Offline),
		};
		Applied applied;
		applied.rows[1] = {Phase::Expand, false};
		applied.rows[3] = {Phase::Expand, false};
		BootInputs in;
		in.required = 4;
		TEST_ASSERT(CheckBoot(entries, applied, in).empty());
		// a stale data entry doesn't either
		applied.rows[2] = {Phase::Data, true};
		TEST_ASSERT(CheckBoot(entries, applied, in).empty());
		// an entry without a phase is taken as needed
		entries.push_back(Entry(5, Phase::Unset));
		in.required = 5;
		TEST_ASSERT_EQUALS(CheckBoot(entries, applied, in).size(), size_t(1));
	}

	void DataWarmupAndStaleTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), Entry(2, Phase::Data)};
		Applied applied;
		applied.high_water = 1;

		// the warm-up pass runs the entry and does not record it
		auto o        = Options(Bit(Phase::Data));
		o.data_warmup = true;
		MemoryStore store;
		auto        r = RunCustom(entries, applied, o, store);
		TEST_ASSERT(r.Ok());
		TEST_ASSERT(store.ran == std::vector<int>({2}));
		TEST_ASSERT(store.recorded.empty());
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Warmed);
		TEST_ASSERT(!applied.Has(2));
		// its check saying "done" during a warm-up doesn't record it either
		store.done_by_hand.insert(2);
		r = RunCustom(entries, applied, o, store);
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Warmed);
		TEST_ASSERT(store.recorded.empty());

		// the commit's pass runs it again in full and records it, even though its check says there is nothing to do:
		// the old build may have changed rows after their warm-up batch (stale, not NULL), which no check can see
		o.data_warmup = false;
		r             = RunCustom(entries, applied, o, store);
		TEST_ASSERT(store.ran == std::vector<int>({2, 2}));
		TEST_ASSERT(store.recorded == std::vector<int>({2}));
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Applied);
		TEST_ASSERT(applied.Has(2));
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, applied), 2);

		// a rollback marks it stale: it counts as pending, and the next forward commit runs it again in full, check
		// or no check
		applied.rows[2].stale = true;
		TEST_ASSERT(!applied.Has(2));
		applied.high_water = 2; // the integer is never lowered, the row wins
		TEST_ASSERT(!applied.Has(2));
		r = RunCustom(entries, applied, o, store);
		TEST_ASSERT(store.ran == std::vector<int>({2, 2, 2}));
		TEST_ASSERT(store.recorded == std::vector<int>({2, 2}));
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Applied);
		TEST_ASSERT(applied.Has(2));

		// an expand entry still trusts its check (made by hand: recorded without running)
		std::vector<ManifestEntry> more = {Entry(1, Phase::Expand), Entry(2, Phase::Data), Entry(3, Phase::Expand)};
		store.done_by_hand.insert(3);
		o.phases = kAllPhases;
		r        = RunCustom(more, applied, o, store);
		TEST_ASSERT(StepOf(r, 3)->outcome == Outcome::AlreadyApplied);
		TEST_ASSERT(store.ran == std::vector<int>({2, 2, 2}));
	}

	void NeedsTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {
			Entry(1, Phase::Expand), Entry(2, Phase::Data), Entry(3, Phase::Expand, {}, {2}), Entry(4, Phase::Expand, {}, {1}),
		};
		Applied applied;
		MemoryStore store;
		auto        r = RunCustom(entries, applied, Options(Bit(Phase::Expand)), store);
		TEST_ASSERT(store.ran == std::vector<int>({1, 4})); // 4 needs 1, applied earlier in the same pass
		TEST_ASSERT(StepOf(r, 3)->outcome == Outcome::Refused);
		TEST_ASSERT(StepOf(r, 3)->detail.find("[2]") != std::string::npos);
		TEST_ASSERT(!r.Ok());
		TEST_ASSERT(!r.failed);
		// all phases in order: 2 then 3
		MemoryStore all;
		r = RunCustom(entries, applied, Options(kAllPhases), all);
		TEST_ASSERT(all.ran == std::vector<int>({2, 3}));
		TEST_ASSERT(r.Ok());
	}

	// the entry's own check says it is applied (made by hand, or by step 4's code): recorded without running
	void CheckSaysAppliedTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), Entry(2, Phase::Expand)};
		Applied applied;
		MemoryStore store;
		store.done_by_hand = {1, 2};
		auto r             = RunCustom(entries, applied, Options(kAllPhases), store);
		TEST_ASSERT(store.ran.empty());
		TEST_ASSERT(store.recorded == std::vector<int>({1, 2}));
		TEST_ASSERT_EQUALS(store.backups, 0); // nothing ran: no dump
		TEST_ASSERT(StepOf(r, 1)->outcome == Outcome::AlreadyApplied);
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, applied), 2);
	}

	void FailureStopsTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), Entry(2, Phase::Expand), Entry(3, Phase::Expand)};
		Applied applied;
		MemoryStore store;
		store.fail = {2};
		auto r     = RunCustom(entries, applied, Options(kAllPhases), store);
		TEST_ASSERT(r.failed);
		TEST_ASSERT(store.ran == std::vector<int>({1}));
		TEST_ASSERT(StepOf(r, 2)->outcome == Outcome::Failed);
		TEST_ASSERT(StepOf(r, 3) == nullptr);
		TEST_ASSERT(!applied.Has(2));
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, applied), 1);
		// recording fails after the SQL ran: the run stops, and the entry is not counted
		MemoryStore rec;
		rec.fail_record = {2};
		Applied a2;
		r = RunCustom(entries, a2, Options(kAllPhases), rec);
		TEST_ASSERT(r.failed);
		TEST_ASSERT(rec.ran == std::vector<int>({1, 2}));
		TEST_ASSERT(!a2.Has(2));
	}

	void NoPhaseRefusedTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Unset), Entry(2, Phase::Expand)};
		Applied applied;
		MemoryStore store;
		auto        r = RunCustom(entries, applied, Options(kAllPhases), store);
		TEST_ASSERT(StepOf(r, 1)->outcome == Outcome::Refused);
		TEST_ASSERT(store.ran == std::vector<int>({2}));
		TEST_ASSERT(!r.Ok());
	}

	void AppliedSetTest()
	{
		using namespace hs::migrations;
		std::vector<ManifestEntry> entries = {Entry(1, Phase::Expand), Entry(2, Phase::Expand), Entry(4, Phase::Expand)};
		Applied a;
		a.high_water = 2;
		TEST_ASSERT(a.Has(1) && a.Has(2) && !a.Has(3) && !a.Has(4));
		a.rows[4] = {Phase::Expand, false};
		TEST_ASSERT(a.Has(4));
		// 3 is missing from this build: the integer stays at 2
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, a), 2);
		// a database ahead of the build keeps its integer
		a.high_water = 9;
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, a), 9);
		Applied empty;
		TEST_ASSERT_EQUALS(ContiguousHigh(entries, empty), 0);
	}

	void BootUpstreamTest()
	{
		using namespace hs::migrations;
		BootInputs in;
		in.db_server     = 9329;
		in.binary_server = 9330;
		in.db_bots       = 1;
		in.binary_bots   = 0; // bots off: not checked
		auto missing     = CheckBoot({}, Applied{}, in);
		TEST_ASSERT_EQUALS(missing.size(), size_t(1));
		TEST_ASSERT(missing[0].find("9330") != std::string::npos);
		TEST_ASSERT(missing[0].find("offline") != std::string::npos);
		in.db_server   = 9330;
		in.binary_bots = 9057;
		in.db_bots     = 9056;
		missing        = CheckBoot({}, Applied{}, in);
		TEST_ASSERT_EQUALS(missing.size(), size_t(1));
		TEST_ASSERT(missing[0].find("bots") != std::string::npos);
		in.db_bots = 9058; // ahead is fine
		TEST_ASSERT(CheckBoot({}, Applied{}, in).empty());
	}

	// upstream and bots: one integer, so an offline entry stops a pass that doesn't run offline
	void LinearTrackTest()
	{
		using namespace hs::migrations;
		ManifestEntry a{}, b{}, c{};
		a.version = 9331;
		a.phase   = Phase::Expand; // reviewed
		b.version = 9332;          // not reviewed: offline
		c.version = 9333;
		c.phase   = Phase::Expand;
		std::vector<ManifestEntry> v = {c, a, b};
		TEST_ASSERT_EQUALS(FirstBlockedVersion(Track::Server, v, 9330, 9333, Bit(Phase::Expand)), 9332);
		TEST_ASSERT_EQUALS(FirstBlockedVersion(Track::Server, v, 9332, 9333, Bit(Phase::Expand)), 0);
		TEST_ASSERT_EQUALS(FirstBlockedVersion(Track::Server, v, 9330, 9333, kAllPhases), 0);
		TEST_ASSERT_EQUALS(FirstBlockedVersion(Track::Server, v, 9330, 9331, Bit(Phase::Expand)), 0);
		TEST_ASSERT_EQUALS(FirstBlockedVersion(Track::Bots, v, 9330, 9333, Bit(Phase::Offline)), 9331);
	}

	void LintTest()
	{
		using namespace hs::migrations;
		auto has = [](const std::vector<std::string>& v, const char* what) {
			for (const auto& s : v) {
				if (s.find(what) != std::string::npos) {
					return true;
				}
			}
			return false;
		};
		std::vector<ManifestEntry> ok = {
			Entry(1, Phase::Expand), Entry(2, Phase::Contract, "abcdef1"), Entry(3, Phase::Data, {}, {1}),
		};
		TEST_ASSERT(LintEntries(Track::Custom, ok).empty());
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Unset)}), "no phase"));
		TEST_ASSERT(LintEntries(Track::Server, {Entry(1, Phase::Unset)}).empty()); // offline by default
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Contract)}), "after_release"));
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Contract, "ABCDEF1")}), "after_release"));
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Contract, "abc")}), "after_release"));
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Expand, "abcdef1")}), "contract entries only"));
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Expand, {}, {2}), Entry(2, Phase::Expand)}), "needs"));
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(2, Phase::Expand, {}, {1})}), "needs"));
		TEST_ASSERT(has(LintEntries(Track::Custom, {Entry(1, Phase::Expand), Entry(1, Phase::Expand)}), "twice"));
		auto batched = Entry(1, Phase::Expand);
		batched.sql  = "UPDATE t SET a = 1 WHERE a = 0 LIMIT {batch_rows}";
		TEST_ASSERT(has(LintEntries(Track::Custom, {batched}), "data entries only"));
		batched.phase = Phase::Data;
		TEST_ASSERT(LintEntries(Track::Custom, {batched}).empty());
	}

	void BatchTest()
	{
		using namespace hs::migrations;
		auto e = Entry(1, Phase::Data);
		TEST_ASSERT(!IsBatched(e));
		e.sql = "UPDATE t SET a = b WHERE a IS NULL LIMIT {batch_rows}; -- {batch_rows}";
		TEST_ASSERT(IsBatched(e));
		TEST_ASSERT_EQUALS(BatchSql(e.sql, 5000), std::string("UPDATE t SET a = b WHERE a IS NULL LIMIT 5000; -- 5000"));
		TEST_ASSERT_EQUALS(BatchSql("LIMIT {batch_rows}", 0), std::string("LIMIT 1"));

		// a statement that excludes what it converted: 12,001 rows in batches of 5,000, then a pass matching none
		uint64_t left  = 12001;
		int      calls = 0;
		auto     res   = RunBatches(
			[&](uint64_t* n, std::string*) {
				++calls;
				*n = std::min<uint64_t>(left, 5000);
				left -= *n;
				return true;
			},
			5000
		);
		TEST_ASSERT(res.ok);
		TEST_ASSERT_EQUALS(res.rows, uint64_t(12001));
		TEST_ASSERT_EQUALS(res.passes, 4);
		TEST_ASSERT_EQUALS(calls, 4);

		// a statement whose WHERE doesn't exclude converted rows matches a full batch every time (CLIENT_FOUND_ROWS):
		// it stops, failed, after MaxBatchPasses
		TEST_ASSERT_EQUALS(MaxBatchPasses(5000), 10001);
		TEST_ASSERT_EQUALS(MaxBatchPasses(0), static_cast<int>(kMaxBatchedRows) + 1);
		calls = 0;
		res   = RunBatches(
			[&](uint64_t* n, std::string*) {
				++calls;
				*n = 5000;
				return true;
			},
			5000
		);
		TEST_ASSERT(!res.ok);
		TEST_ASSERT_EQUALS(calls, MaxBatchPasses(5000));
		TEST_ASSERT(res.error.find("exclude") != std::string::npos);

		// a failing pass stops at once with its reason
		res = RunBatches(
			[&](uint64_t*, std::string* err) {
				*err = "(#1205) lock wait timeout";
				return false;
			},
			5000
		);
		TEST_ASSERT(!res.ok);
		TEST_ASSERT_EQUALS(res.error, std::string("(#1205) lock wait timeout"));

		// the runner's lock name is a valid GET_LOCK literal
		TEST_ASSERT(hs::db::ValidLockName(kRunnerLock));
	}

	void ReleaseStateTest()
	{
		namespace fs = std::filesystem;
		using namespace hs::migrations;
		TEST_ASSERT(SameRelease(kShaS, "1111111"));
		TEST_ASSERT(SameRelease("1111111", kShaS));
		TEST_ASSERT(!SameRelease(kShaS, "111111"));
		TEST_ASSERT(!SameRelease(kShaS, kShaT));
		TEST_ASSERT(!SameRelease("", ""));

		const auto root = fs::temp_directory_path() /
			fmt::format("hs_database_update_test_{}", std::chrono::steady_clock::now().time_since_epoch().count());
		fs::create_directories(root / "releases" / kShaT);
		fs::create_directories(root / "releases" / (std::string(kShaS) + "-dev-20261213T100000Z") / "bin");
		fs::create_directories(root / "state");
		auto none = LoadReleaseState(root, true);
		TEST_ASSERT(none.cluster);
		TEST_ASSERT(none.committed.empty() && none.rollback.empty());

		fs::create_directory_symlink(root / "releases" / kShaT, root / "current");
		{
			std::ofstream f(root / "state" / "previous-release");
			f << (root / "releases" / (std::string(kShaS) + "-dev-20261213T100000Z") / "bin").string() << "\n";
		}
		auto s = LoadReleaseState(root, false);
		TEST_ASSERT(!s.cluster);
		TEST_ASSERT_EQUALS(s.committed, std::string(kShaT));
		TEST_ASSERT_EQUALS(s.rollback, std::string(kShaS));

		// a release.json names its own commit, whatever the folder is called
		fs::remove(root / "current");
		fs::create_directories(root / "current");
		{
			std::ofstream f(root / "current" / "release.json");
			f << fmt::format(R"({{"format": 1, "sha": "{}"}})", kShaR);
		}
		TEST_ASSERT_EQUALS(LoadReleaseState(root, true).committed, std::string(kShaR));
		std::error_code ec;
		fs::remove_all(root, ec);
	}

	void AppliedTableTest()
	{
		const auto& sql = hs::migrations::AppliedTableSql();
		for (const char* col : {"`set`", "`version`", "`phase`", "`state`", "`applied_at`", "`release`", "`gtid_after`"}) {
			TEST_ASSERT(sql.find(col) != std::string::npos);
		}
		TEST_ASSERT(sql.find("CREATE TABLE IF NOT EXISTS `hs_migrations_applied`") != std::string::npos);
		TEST_ASSERT(sql.find("PRIMARY KEY (`set`,`version`)") != std::string::npos);
		TEST_ASSERT(sql.find("enum('applied','stale')") != std::string::npos);
		// player DB (step5-plan.md 1.6): not a runtime or logs table
		TEST_ASSERT(hs::db::TableRole("hs_migrations_applied") == hs::db::Role::Player);
		// it is made by the runner, never by a manifest entry
		for (const auto& e : DatabaseUpdate::CustomEntries()) {
			TEST_ASSERT(e.sql.find("hs_migrations_applied") == std::string::npos);
		}
	}

	// release.json carries each entry's phase, the required expand number, and upstream entries as offline
	void ReleaseManifestTest()
	{
		const auto c = hs::release::ConstantFields();
		TEST_ASSERT_EQUALS(
			c["db"]["custom_required_expand"].get<int>(),
			hs::migrations::RequiredExpandVersion(DatabaseUpdate::CustomEntries(), CUSTOM_REQUIRED_EXPAND)
		);
		hs::release::ManifestInputs in;
		in.sha      = kShaS;
		in.built_at = "2026-12-13T10:00:00Z";
		auto m      = hs::release::BuildManifest(in);
		for (const auto& e : m["migrations"]) {
			TEST_ASSERT_EQUALS(e["set"].get<std::string>(), std::string("custom"));
		}
		in.since_server = CURRENT_BINARY_DATABASE_VERSION - 2;
		in.since_bots   = CURRENT_BINARY_BOTS_DATABASE_VERSION - 1;
		in.since_custom = CUSTOM_BINARY_DATABASE_VERSION;
		m               = hs::release::BuildManifest(in);
		int server = 0, bots = 0;
		for (const auto& e : m["migrations"]) {
			const auto set = e["set"].get<std::string>();
			server += set == "server";
			bots += set == "bots";
			TEST_ASSERT_EQUALS(e["phase"].get<std::string>(), std::string("offline"));
			TEST_ASSERT(set != "custom");
		}
		TEST_ASSERT(server >= 1 && server <= 2); // upstream versions may have holes
		TEST_ASSERT(bots <= 1);
		std::string error;
		TEST_ASSERT(hs::release::CheckManifest(m, &error));
	}

	struct Config : EQEmuConfig {
		Config() { auto_database_updates = true; }
		void Parse(const std::string& dir) { parse_hailstorm_config(dir); }
	};

	void MigrateAtBootConfigTest()
	{
		namespace fs = std::filesystem;
		const std::string runtime = hs::db::Schema(hs::db::Role::Runtime);
		const std::string logs    = hs::db::Schema(hs::db::Role::Logs);
		const auto dir = fs::temp_directory_path() /
			fmt::format("hs_migrate_at_boot_test_{}", std::chrono::steady_clock::now().time_since_epoch().count());
		fs::create_directories(dir);
		auto write = [&](const std::string& json) {
			std::ofstream f(dir / "hailstorm.json", std::ios::trunc);
			f << json;
		};
		{
			Config c; // no file: auto_database_updates decides
			c.Parse(dir.string());
			TEST_ASSERT(c.MigrateAtBoot());
			TEST_ASSERT_EQUALS(c.DeployMigrationBatchRows, 5000);
			c.auto_database_updates = false;
			TEST_ASSERT(!c.MigrateAtBoot());
		}
		{
			write(R"({"database": {"migrate_at_boot": false}, "deploy": {"migration_batch_rows": 200}})");
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(!c.MigrateAtBoot()); // wins over auto_database_updates true
			TEST_ASSERT_EQUALS(c.DeployMigrationBatchRows, 200);
		}
		{
			write(R"({"database": {"migrate_at_boot": true}})");
			Config c;
			c.auto_database_updates = false;
			c.Parse(dir.string());
			TEST_ASSERT(c.MigrateAtBoot());
		}
		{
			write(R"({"database": {"migrate_at_boot": "false"}, "deploy": {"migration_batch_rows": 0}})");
			Config c; // not a bool: ignored; 0 rows: ignored
			c.Parse(dir.string());
			TEST_ASSERT(c.MigrateAtBoot());
			TEST_ASSERT_EQUALS(c.DeployMigrationBatchRows, 5000);
		}
		hs::db::Configure(runtime, logs);
		std::error_code ec;
		fs::remove_all(dir, ec);
	}
};
