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

// RuleBAnyThread (H5-3b review): in the zone program a thread that is not a zone thread reads the process copy of the
// rules, which zone never loads. The crash handler and the logger run on whatever thread hits them, so they read the
// bool rules last loaded or set on any thread instead.

#include "common/rulesys.h"
#include "common/zone_thread_flag.h"
#include "cppunit/cpptest.h"

#include <string>
#include <barrier>
#include <functional>
#include <thread>

class RulesAnyThreadTest : public Test::Suite {
	typedef void (RulesAnyThreadTest::*TestFunction)(void);
public:
	RulesAnyThreadTest()
	{
		TEST_ADD(RulesAnyThreadTest::ZoneThreadSetIsSeenOffThread);
		TEST_ADD(RulesAnyThreadTest::ZoneThreadsKeepIndependentRuleValues);
		TEST_ADD(RulesAnyThreadTest::ProcessSetIsSeenToo);
		TEST_ADD(RulesAnyThreadTest::ReloadResetRestoresDefaultsAndWorldRules);
	}

private:
	static std::string Text(bool v) { return v ? "true" : "false"; }

	void ZoneThreadsKeepIndependentRuleValues()
	{
		std::barrier rendezvous(2);
		int first = 0;
		int second = 0;
		bool first_ok = false;
		bool second_ok = false;
		auto load = [&](int value, int& observed, bool& ok) {
			hs::zone_thread::t_zone_thread = true;
			auto* rules = RuleManager::Instance();
			ok = rules->SetRule("Character:MaxLevel", std::to_string(value));
			rendezvous.arrive_and_wait();
			observed = RuleI(Character, MaxLevel);
		};
		std::thread a(load, 61, std::ref(first), std::ref(first_ok));
		std::thread b(load, 72, std::ref(second), std::ref(second_ok));
		a.join();
		b.join();
		TEST_ASSERT(first_ok && second_ok);
		TEST_ASSERT_EQUALS(first, 61);
		TEST_ASSERT_EQUALS(second, 72);
	}

	// a zone thread sets a bool rule on its own copy: RuleB on this (unmarked) thread keeps the process copy, but
	// RuleBAnyThread sees the zone thread's value
	void ZoneThreadSetIsSeenOffThread()
	{
		const bool crash_before = RuleB(Analytics, CrashReporting);
		const bool print_before = RuleB(Logging, PrintFileFunctionAndLine);

		RuleManager *zone_rules = nullptr;
		bool         set_ok     = false;
		std::thread  t([&] {
			hs::zone_thread::t_zone_thread = true;
			zone_rules = RuleManager::Instance();
			set_ok     = zone_rules->SetRule("Analytics:CrashReporting", Text(!crash_before)) &&
				zone_rules->SetRule("Logging:PrintFileFunctionAndLine", Text(!print_before));
		});
		t.join();

		TEST_ASSERT(set_ok);
		TEST_ASSERT(zone_rules != RuleManager::Instance());
		TEST_ASSERT_EQUALS(RuleB(Analytics, CrashReporting), crash_before);
		TEST_ASSERT_EQUALS(RuleB(Logging, PrintFileFunctionAndLine), print_before);
		TEST_ASSERT_EQUALS(RuleBAnyThread(Analytics, CrashReporting), !crash_before);
		TEST_ASSERT_EQUALS(RuleBAnyThread(Logging, PrintFileFunctionAndLine), !print_before);

		// and another plain thread (a lease worker, a libuv pool thread) sees it as well
		bool worker_crash = crash_before;
		std::thread w([&] { worker_crash = RuleBAnyThread(Analytics, CrashReporting); });
		w.join();
		TEST_ASSERT_EQUALS(worker_crash, !crash_before);

		// put the published values back
		RuleManager::Instance()->SetRule("Analytics:CrashReporting", Text(crash_before));
		RuleManager::Instance()->SetRule("Logging:PrintFileFunctionAndLine", Text(print_before));
	}

	// a set on the process copy (world, UCS, the other programs) is published the same way
	void ProcessSetIsSeenToo()
	{
		const bool before = RuleB(Analytics, CrashReporting);
		TEST_ASSERT(RuleManager::Instance()->SetRule("Analytics:CrashReporting", Text(!before)));
		TEST_ASSERT_EQUALS(RuleBAnyThread(Analytics, CrashReporting), !before);
		TEST_ASSERT(RuleManager::Instance()->SetRule("Analytics:CrashReporting", Text(before)));
		TEST_ASSERT_EQUALS(RuleBAnyThread(Analytics, CrashReporting), before);
	}

	void ReloadResetRestoresDefaultsAndWorldRules()
	{
		std::string before_level;
		std::string after_level;
		std::string after_expansion;
		bool ok = false;
		std::thread t([&] {
			hs::zone_thread::t_zone_thread = true;
			auto* rules = RuleManager::Instance();
			ok = rules->GetRule("Character:MaxLevel", before_level) &&
				rules->SetRule("Character:MaxLevel", "999") &&
				rules->SetRule("World:ExpansionSettings", "12345");
			rules->ResetRules(true);
			ok = ok && rules->GetRule("Character:MaxLevel", after_level) &&
				rules->GetRule("World:ExpansionSettings", after_expansion);
		});
		t.join();
		TEST_ASSERT(ok);
		TEST_ASSERT_EQUALS(after_level, before_level);
		TEST_ASSERT_EQUALS(after_expansion, std::string("12345"));
	}
};
