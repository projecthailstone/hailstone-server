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

// zone tests:zone-thread-start (slice H5-4a, docs/server/zone-hosts.md 4.2 and 4.4): the zone part of main() runs on
// a zone thread the host part started, not on the process's main thread. A test command runs where the zone part
// runs it (after the zone's setup, before its loop), so this checks the real start path with the database:
//   - the thread: started by a Runner (hs::zone_thread::Self), not the main thread, marked, the one live zone thread,
//     an 8 MB stack;
//   - its connections: its own session, not the host's; the unit options follow Hailstorm:UnitMode on its session
//     (ApplyUnitOptions after its rules loaded: innodb_lock_wait_timeout 2 with units on, the host's value without);
//   - its rules: its own copy, the same rule set as the host's process copy;
//   - its content: the zone reads the registry version the host opened, through its own pin; the host thread keeps
//     none (it forgets its boot pin);
//   - Exec: a command another thread posts runs on this thread at its tick boundary.
// Exits 1 on a failure (RunTest).

#include "zone/zone_cli.h"

#include "common/content_registry.h"
#include "common/database.h"
#include "common/rulesys.h"
#include "zone/zone_db.h"
#include "zone/zone_thread.h"
#include "zone/zone_thread_runner.h"
#include "zone/zonedb.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

void RunTest(const std::string &test_name, const std::string &expected, const std::string &actual);
void RunTest(const std::string &test_name, bool expected, bool actual);
void RunTest(const std::string &test_name, int expected, int actual);

namespace {

std::string One(Database &db, const std::string &query)
{
	auto r = db.QueryDatabase(query);
	if (!r.Success() || r.RowCount() != 1) {
		return "?";
	}
	auto row = r.begin();
	return row[0] ? row[0] : "";
}

} // namespace

void ZoneCLI::TestZoneThreadStart(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "The zone runs on a zone thread the host part started (H5-4a)";
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	std::cout << "===========================================\n";
	std::cout << "> Running Zone Thread Start Tests (H5-4a)...\n";
	std::cout << "===========================================\n\n";

	using namespace hs::zone_thread;
	auto *self = Self();
	RunTest("Thread > started by the host part (a Runner)", true, self != nullptr);
#ifdef __linux__
	RunTest("Thread > not the process's main thread", true, syscall(SYS_gettid) != getpid());
	RunTest("Thread > an 8 MB stack", true, self && self->StackBytesSeen() >= kStackBytes);
#endif
	RunTest("Thread > a zone thread", true, IsZoneThread());
	RunTest("Thread > the one live zone thread", 1, LiveZoneThreads());

	// connections
	const std::string zone_session = One(database, "SELECT CONNECTION_ID()");
	const std::string host_session = One(hs::zone_db::Host(), "SELECT CONNECTION_ID()");
	RunTest("DB > the zone's own session", true, zone_session != "?" && !zone_session.empty());
	RunTest("DB > not the host's session", true, zone_session != host_session);
	const std::string zone_wait = One(database, "SELECT @@SESSION.innodb_lock_wait_timeout");
	const std::string host_wait = One(hs::zone_db::Host(), "SELECT @@SESSION.innodb_lock_wait_timeout");
	const int         unit_mode = RuleI(Hailstorm, UnitMode);
	std::cout << "   Hailstorm:UnitMode " << unit_mode << ", lock wait: zone " << zone_wait << " s, host " << host_wait
		<< " s\n";
	if (unit_mode >= 1) {
		RunTest("DB > units on: the zone session's lock wait is 2 s (ApplyUnitOptions)", std::string("2"), zone_wait);
	}
	else {
		RunTest("DB > units off: the zone session keeps the host's lock wait", host_wait, zone_wait);
	}

	// rules: this thread's copy and the process copy (what the host part loaded), on the same rule set
	const RuleManager *mine          = RuleManager::Instance();
	const RuleManager *process_rules = nullptr;
	std::string        process_set;
	std::thread([&] {
		process_rules = RuleManager::Instance();
		process_set   = RuleManager::Instance()->GetActiveRuleset();
	}).join();
	RunTest("Rules > the zone thread's own copy", true, mine != process_rules);
	RunTest("Rules > the host loaded the same rule set", mine->GetActiveRuleset(), process_set);

	// content
	const auto current = hs::content::Registry::Instance().Current();
	const auto &now    = hs::content::Now();
	RunTest("Content > a current version", true, current != nullptr && now.SetId() != 0);
	RunTest(
		"Content > the zone reads the version the host opened", true,
		current && now.SetId() == current->SetId() && now.Number() == current->Number()
	);
	// the host thread dropped its boot pin after it opened the registry: this zone thread is the only pin holder
	RunTest("Content > only the zone thread holds a pin (the host thread none)", 1, (int) hs::content::Registry::Instance().ThreadCount());

	// Exec from another thread: runs here, at the boundary
	if (self) {
		std::atomic<bool>     ran_here{false};
		std::atomic<bool>     ran{false};
		const std::thread::id me = std::this_thread::get_id();
		uint64_t              id = 0;
		std::thread([&] {
			id = self->Exec([&] {
				ran_here = std::this_thread::get_id() == me && IsZoneThread();
				ran      = true;
				return std::string("ok");
			});
		}).join();
		RunTest("Exec > queued", true, id != 0);
		RunTest("Exec > not run before the boundary", false, ran.load());
		const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!ran && std::chrono::steady_clock::now() < end) {
			RunInboxAtBoundary(); // the zone loop's phase 2
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		RunTest("Exec > ran at the boundary", true, ran.load());
		RunTest("Exec > on this zone thread", true, ran_here.load());
	}

	std::cout << "\n===========================================\n";
	std::cout << "Zone thread start tests passed\n";
	std::cout << "===========================================\n";
}
