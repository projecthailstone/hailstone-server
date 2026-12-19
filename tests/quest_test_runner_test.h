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

// Quest tests from hs-control (hs-control/quests/test_runner, hs-control/jobs; docs/server/management.md "Test
// runner", slice M5): the summary parser on recorded `qtest.py --json` output (tests/fixtures/quest_tests: a pass, a
// failed recorded case, a Lua error, a run stopped at the time limit, a Python traceback), the run plan, the overlay
// (a copy without .git, files written as new files so the quests folder is never written through), the process run
// (output streamed without the result lines, the time limit killing the process group), the job records and who may
// read them, and the control block's runner settings.

#include "cppunit/cpptest.h"
#include "hs-control/control_config.h"
#include "hs-control/jobs.h"
#include "hs-control/quests/test_runner.h"
#include "common/content_changes.h"

#include "fmt/format.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

class QuestTestRunnerTest : public Test::Suite {
public:
	QuestTestRunnerTest()
	{
		TEST_ADD(QuestTestRunnerTest::PathsTest);
		TEST_ADD(QuestTestRunnerTest::PlanTest);
		TEST_ADD(QuestTestRunnerTest::ArgsTest);
		TEST_ADD(QuestTestRunnerTest::ParsePassTest);
		TEST_ADD(QuestTestRunnerTest::ParseFailTest);
		TEST_ADD(QuestTestRunnerTest::ParseLuaErrorTest);
		TEST_ADD(QuestTestRunnerTest::ParseTimeoutTest);
		TEST_ADD(QuestTestRunnerTest::ParseTracebackTest);
		TEST_ADD(QuestTestRunnerTest::MissingResultTest);
		TEST_ADD(QuestTestRunnerTest::SummaryTextTest);
		TEST_ADD(QuestTestRunnerTest::OverlayTest);
		TEST_ADD(QuestTestRunnerTest::RunStreamsTest);
		TEST_ADD(QuestTestRunnerTest::RunTimeoutTest);
		TEST_ADD(QuestTestRunnerTest::RunJobTest);
		TEST_ADD(QuestTestRunnerTest::JobsTest);
		TEST_ADD(QuestTestRunnerTest::ConfigTest);
		TEST_ADD(QuestTestRunnerTest::OverlaySymlinkTest);
		TEST_ADD(QuestTestRunnerTest::NotStartedTest);
		TEST_ADD(QuestTestRunnerTest::MissingRunnerFilesTest);
		TEST_ADD(QuestTestRunnerTest::DraftRulesTest);
		TEST_ADD(QuestTestRunnerTest::ReserveTest);
	}

	~QuestTestRunnerTest() override
	{
		for (const auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using json     = nlohmann::json;
	using JobState = hs::control::JobState;
	std::vector<std::string> m_dirs;

	std::string TempDir()
	{
		static std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_quest_test_runner_{:x}", rng());
		std::filesystem::create_directories(dir);
		m_dirs.push_back(dir.string());
		return dir.string();
	}

	static void Write(const std::string& path, const std::string& text)
	{
		std::filesystem::create_directories(std::filesystem::path(path).parent_path());
		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		f << text;
	}

	static std::string Read(const std::string& path)
	{
		std::ifstream     f(path, std::ios::binary);
		std::stringstream ss;
		ss << f.rdbuf();
		return ss.str();
	}

	// A recorded qtest.py output (tests/fixtures/quest_tests).
	static std::string Recorded(const std::string& name)
	{
		return Read(std::string(HS_TEST_FIXTURES) + "/quest_tests/" + name);
	}

	static hs::control::quests::tests::RunOutcome Outcome(const std::string& mode, const std::string& output,
		int exit, std::vector<std::string> scripts, bool timed_out = false)
	{
		hs::control::quests::tests::RunOutcome r;
		r.mode      = mode;
		r.output    = output;
		r.exit      = exit;
		r.scripts   = std::move(scripts);
		r.timed_out = timed_out;
		return r;
	}

	static hs::control::quests::tests::Plan PlanOf(std::vector<std::string> check, std::vector<std::string> smoke)
	{
		hs::control::quests::tests::Plan p;
		p.check = std::move(check);
		p.smoke = std::move(smoke);
		return p;
	}

	static const json& ScriptOf(const json& summary, const std::string& script)
	{
		for (const auto& s : summary["scripts"]) {
			if (s["script"] == script) {
				return s;
			}
		}
		static const json none;
		return none;
	}

	void PathsTest()
	{
		namespace qt = hs::control::quests::tests;
		TEST_ASSERT(qt::TestablePath("qeynos2/Captain_Tillin.lua"));
		TEST_ASSERT(qt::TestablePath("global/global_player.lua"));
		TEST_ASSERT(!qt::TestablePath("mods/load_order.txt"));
		TEST_ASSERT(!qt::TestablePath(".lua"));
		TEST_ASSERT(!qt::TestablePath("../outside.lua"));
		TEST_ASSERT(!qt::TestablePath("/etc/passwd.lua"));
		TEST_ASSERT(!qt::TestablePath("-rf.lua"));
		TEST_ASSERT(!qt::TestablePath(""));
		TEST_ASSERT_EQUALS(qt::RecordedPath("qeynos2/Captain_Tillin.lua"), std::string(".tests/qeynos2/Captain_Tillin.json"));
		TEST_ASSERT_EQUALS(qt::RecordedPath("a/b.pl"), std::string(".tests/a/b.json"));
	}

	void PlanTest()
	{
		namespace qt = hs::control::quests::tests;
		qt::Input in;
		in.paths = {"z/A.lua", "z/B.lua", "z/A.lua", "z/Gone.lua"};
		in.draft["z/Gone.lua"] = std::nullopt;
		in.draft["z/B.lua"]    = "-- b";
		in.draft["mods/load_order.txt"] = "x";
		auto plan = qt::PlanRun(in, [](const std::string& s) { return s == "z/A.lua"; });
		TEST_ASSERT_EQUALS(plan.smoke.size(), size_t(2)); // A once, B; Gone is deleted by the draft
		TEST_ASSERT_EQUALS(plan.smoke[0], std::string("z/A.lua"));
		TEST_ASSERT_EQUALS(plan.smoke[1], std::string("z/B.lua"));
		TEST_ASSERT_EQUALS(plan.check.size(), size_t(1));
		TEST_ASSERT_EQUALS(plan.check[0], std::string("z/A.lua"));
		TEST_ASSERT_EQUALS(plan.skipped.size(), size_t(1));
		TEST_ASSERT(plan.skipped[0].find("z/Gone.lua") == 0);

		// no paths: every script the draft writes (not its deletes); a non-Lua file is skipped
		in.paths.clear();
		plan = qt::PlanRun(in, nullptr);
		TEST_ASSERT_EQUALS(plan.smoke.size(), size_t(1));
		TEST_ASSERT_EQUALS(plan.smoke[0], std::string("z/B.lua"));
		TEST_ASSERT(plan.check.empty());
		TEST_ASSERT_EQUALS(plan.skipped.size(), size_t(1));
		TEST_ASSERT(plan.skipped[0].find("mods/load_order.txt: not a Lua script") == 0);

		// a draft that only deletes: nothing to test
		qt::Input del;
		del.draft["z/Gone.lua"] = std::nullopt;
		TEST_ASSERT(qt::PlanRun(del, nullptr).smoke.empty());
	}

	void ArgsTest()
	{
		namespace qt = hs::control::quests::tests;
		qt::Settings s;
		s.python     = "python3";
		s.runner_dir = "/srv/tools/quest-runner";
		const auto a = qt::QtestArgs(s, "check", "/srv/hs-control/tmp/test-7", {"z/A.lua", "z/B.lua"});
		const std::vector<std::string> want{
			"python3", "-I", "-u", "-B", (std::filesystem::path(s.runner_dir) / "qtest.py").string(), "check", "/srv/hs-control/tmp/test-7", "--json", "z/A.lua",
			"z/B.lua",
		};
		TEST_ASSERT(a == want);
	}

	// qtest.py check and smoke on a script whose recorded cases all match
	void ParsePassTest()
	{
		namespace qt = hs::control::quests::tests;
		const auto check = Recorded("check_pass.txt");
		const auto smoke = Recorded("smoke_pass.txt");
		const auto parsed = qt::ParseOutput(check);
		TEST_ASSERT(parsed.runner_error.empty());
		TEST_ASSERT_EQUALS(parsed.results.size(), size_t(1));
		TEST_ASSERT_EQUALS(parsed.results[0]["mode"].get<std::string>(), std::string("check"));

		const auto sum = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}),
			{Outcome("check", check, 0, {"test/M5_Probe.lua"}), Outcome("smoke", smoke, 0, {"test/M5_Probe.lua"})}, 120);
		TEST_ASSERT(sum["passed"].get<bool>());
		TEST_ASSERT(!sum["timed_out"].get<bool>());
		TEST_ASSERT(sum["runner_error"].is_null());
		const auto& s = ScriptOf(sum, "test/M5_Probe.lua");
		TEST_ASSERT(s["ok"].get<bool>());
		TEST_ASSERT(s["recorded"].get<bool>());
		TEST_ASSERT(s["cases"].get<uint64_t>() >= 2);
		TEST_ASSERT_EQUALS(s["passed"].get<uint64_t>(), s["cases"].get<uint64_t>());
		TEST_ASSERT_EQUALS(s["failed_count"].get<uint64_t>(), uint64_t(0));
		TEST_ASSERT(s["smoke_cases"].get<uint64_t>() >= 2);
		TEST_ASSERT_EQUALS(s["error_count"].get<uint64_t>(), uint64_t(0));
		TEST_ASSERT_EQUALS(sum["totals"]["passed"].get<uint64_t>(), uint64_t(1));
	}

	// a draft that changed a say reply: the recorded "runner" case differs
	void ParseFailTest()
	{
		namespace qt = hs::control::quests::tests;
		const auto check = Recorded("check_fail.txt");
		const auto smoke = Recorded("smoke_pass.txt");
		const auto sum   = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}),
			{Outcome("check", check, 1, {"test/M5_Probe.lua"}), Outcome("smoke", smoke, 0, {"test/M5_Probe.lua"})}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(sum["runner_error"].is_null()); // exit 1 is qtest.py's "a case failed", not a runner failure
		const auto& s = ScriptOf(sum, "test/M5_Probe.lua");
		TEST_ASSERT(!s["ok"].get<bool>());
		TEST_ASSERT(s["problem"].is_null());
		TEST_ASSERT_EQUALS(s["failed_count"].get<uint64_t>(), uint64_t(1));
		TEST_ASSERT_EQUALS(s["passed"].get<uint64_t>() + 1, s["cases"].get<uint64_t>());
		const auto& f = s["failed"][0];
		TEST_ASSERT(f["case"].dump().find("runner") != std::string::npos);
		TEST_ASSERT(f["expected"].dump().find("The runner records what I say.") != std::string::npos);
		TEST_ASSERT(f["got"].dump().find("The runner hears something else now.") != std::string::npos);
		TEST_ASSERT_EQUALS(sum["totals"]["failed"].get<uint64_t>(), uint64_t(1));
	}

	// a Lua error: the recorded case's trace ends in an error, and smoke reports it
	void ParseLuaErrorTest()
	{
		namespace qt = hs::control::quests::tests;
		const auto check = Recorded("check_lua_error.txt");
		const auto smoke = Recorded("smoke_lua_error.txt");
		const auto sum   = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}),
			{Outcome("check", check, 1, {"test/M5_Probe.lua"}), Outcome("smoke", smoke, 1, {"test/M5_Probe.lua"})}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		const auto& s = ScriptOf(sum, "test/M5_Probe.lua");
		TEST_ASSERT(!s["ok"].get<bool>());
		TEST_ASSERT(s["error_count"].get<uint64_t>() >= 1);
		TEST_ASSERT(s["errors"][0]["error"][0] == "error");
		TEST_ASSERT(s["errors"][0]["case"].dump().find("runner") != std::string::npos);
		TEST_ASSERT(s["failed_count"].get<uint64_t>() >= 1);
		TEST_ASSERT(s["failed"][0]["got"].dump().find("error") != std::string::npos);
		// a script without recorded cases: smoke alone decides
		const auto alone = qt::Summarize(PlanOf({}, {"test/M5_Probe.lua"}), {Outcome("smoke", smoke, 1, {"test/M5_Probe.lua"})}, 120);
		TEST_ASSERT(!alone["passed"].get<bool>());
		TEST_ASSERT(!ScriptOf(alone, "test/M5_Probe.lua")["recorded"].get<bool>());
	}

	// the time limit: check finished one script, smoke never ran
	void ParseTimeoutTest()
	{
		namespace qt = hs::control::quests::tests;
		const auto check = Recorded("check_pass.txt");
		// what qtest.py had printed of a smoke run when it was killed: one script's line, not the other's
		const auto smoke   = Recorded("smoke_pass.txt");
		const auto partial = smoke.substr(0, smoke.find('\n') + 1);
		hs::control::quests::tests::RunOutcome never;
		never.mode = "smoke";
		never.ran  = false;
		auto sum = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua", "test/Other.lua"}),
			{Outcome("check", check, -1, {"test/M5_Probe.lua"}, true), never}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(sum["timed_out"].get<bool>());
		const auto& other = ScriptOf(sum, "test/Other.lua");
		TEST_ASSERT(!other["ok"].get<bool>());
		TEST_ASSERT_EQUALS(other["problem"].get<std::string>(), std::string("not finished: the test run was stopped after 120 s"));
		const auto& probe = ScriptOf(sum, "test/M5_Probe.lua");
		TEST_ASSERT(!probe["ok"].get<bool>()); // its smoke run never reported
		TEST_ASSERT_EQUALS(probe["failed_count"].get<uint64_t>(), uint64_t(0));

		sum = qt::Summarize(PlanOf({}, {"test/M5_Probe.lua", "test/Other.lua"}),
			{Outcome("smoke", partial, -1, {"test/M5_Probe.lua", "test/Other.lua"}, true)}, 60);
		TEST_ASSERT(sum["timed_out"].get<bool>());
		TEST_ASSERT(ScriptOf(sum, "test/M5_Probe.lua")["ok"].get<bool>() == (partial.find("M5_Probe") != std::string::npos));
		TEST_ASSERT_EQUALS(ScriptOf(sum, "test/Other.lua")["problem"].get<std::string>(),
			std::string("not finished: the test run was stopped after 60 s"));
	}

	// Python itself failed: a traceback is the runner's error, and the scripts it did not report fail
	void ParseTracebackTest()
	{
		namespace qt = hs::control::quests::tests;
		const auto out    = Recorded("traceback.txt");
		const auto parsed = qt::ParseOutput(out);
		TEST_ASSERT(parsed.results.empty());
		TEST_ASSERT(parsed.runner_error.find("Traceback (most recent call last):") == 0);
		TEST_ASSERT(parsed.runner_error.find("FileNotFoundError") != std::string::npos);
		const auto sum = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}),
			{Outcome("check", out, 1, {"test/M5_Probe.lua"})}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(sum["runner_error"].get<std::string>().find("FileNotFoundError") != std::string::npos);
		TEST_ASSERT_EQUALS(ScriptOf(sum, "test/M5_Probe.lua")["problem"].get<std::string>(),
			std::string("the runner failed before reporting it"));

		// a result line that is not JSON, and a run that could not start
		const auto bad = qt::ParseOutput("QTEST-RESULT {not json\nplain line\n");
		TEST_ASSERT(bad.results.empty());
		TEST_ASSERT(bad.runner_error.find("unreadable result line") != std::string::npos);
		auto none        = Outcome("smoke", "", -1, {"test/M5_Probe.lua"});
		none.spawn_error = "python3: No such file or directory";
		const auto s2    = qt::Summarize(PlanOf({}, {"test/M5_Probe.lua"}), {none}, 120);
		TEST_ASSERT(!s2["passed"].get<bool>());
		TEST_ASSERT(s2["runner_error"].get<std::string>().find("could not start") != std::string::npos);
	}

	// a result for a script nobody asked about is ignored; a script with no result fails; an odd exit status is the
	// runner's error; a problem qtest.py reports (no recorded cases readable) fails the script
	void MissingResultTest()
	{
		namespace qt = hs::control::quests::tests;
		const std::string out =
			"QTEST-RESULT {\"mode\": \"smoke\", \"script\": \"x/Other.lua\", \"cases\": 3, \"error_count\": 0, \"errors\": [], \"problem\": null}\n"
			"1 scripts, 0 with errors\n";
		auto sum = qt::Summarize(PlanOf({}, {"x/Mine.lua"}), {Outcome("smoke", out, 0, {"x/Mine.lua"})}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT_EQUALS(ScriptOf(sum, "x/Mine.lua")["problem"].get<std::string>(), std::string("qtest.py did not report it"));

		sum = qt::Summarize(PlanOf({}, {"x/Other.lua"}), {Outcome("smoke", out, 2, {"x/Other.lua"})}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(sum["runner_error"].get<std::string>().find("status 2") != std::string::npos);
		TEST_ASSERT(ScriptOf(sum, "x/Other.lua")["ok"].get<bool>()); // its own result was clean

		const std::string unread =
			"QTEST-RESULT {\"mode\": \"check\", \"script\": \"x/Other.lua\", \"cases\": 0, \"compared\": 0, \"passed\": 0, "
			"\"failed_count\": 0, \"failed\": [], \"problem\": \"no recorded cases: [Errno 2] No such file\"}\n";
		sum = qt::Summarize(PlanOf({"x/Other.lua"}, {"x/Other.lua"}),
			{Outcome("check", unread, 1, {"x/Other.lua"}), Outcome("smoke", out, 0, {"x/Other.lua"})}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(ScriptOf(sum, "x/Other.lua")["problem"].get<std::string>().find("no recorded cases") == 0);

		// nothing planned never passes
		TEST_ASSERT(!qt::Summarize(PlanOf({}, {}), {}, 120)["passed"].get<bool>());
	}

	void SummaryTextTest()
	{
		namespace qt = hs::control::quests::tests;
		auto sum = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}),
			{Outcome("check", Recorded("check_fail.txt"), 1, {}), Outcome("smoke", Recorded("smoke_pass.txt"), 0, {})}, 120);
		auto text = qt::SummaryText(sum);
		TEST_ASSERT(text.find("FAIL test/M5_Probe.lua: 1 of ") != std::string::npos);
		TEST_ASSERT(text.find("\n  case     ") != std::string::npos);
		TEST_ASSERT(text.find("\n  expected ") != std::string::npos);
		TEST_ASSERT(text.find("\n  got      ") != std::string::npos);
		TEST_ASSERT(text.find("0 passed, 1 failed\n") != std::string::npos);

		sum = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}),
			{Outcome("check", Recorded("check_pass.txt"), 0, {}), Outcome("smoke", Recorded("smoke_pass.txt"), 0, {})}, 120);
		text = qt::SummaryText(sum);
		TEST_ASSERT(text.find("PASS test/M5_Probe.lua: ") == 0);
		TEST_ASSERT(text.find("recorded case(s) match") != std::string::npos);
		TEST_ASSERT(text.find("1 passed, 0 failed\n") != std::string::npos);
	}

	void OverlayTest()
	{
		namespace qt  = hs::control::quests::tests;
		namespace fs  = std::filesystem;
		const auto src = TempDir();
		Write(src + "/qeynos2/A.lua", "-- a");
		Write(src + "/global/script_init.lua", "-- init");
		Write(src + "/.tests/qeynos2/A.json", "{}");
		Write(src + "/.git/HEAD", "ref: refs/heads/main\n");
		const auto to = TempDir() + "/test-1";
		std::string error;
		TEST_ASSERT(qt::MakeOverlay(src, to, error));
		TEST_ASSERT_EQUALS(Read(to + "/qeynos2/A.lua"), std::string("-- a"));
		TEST_ASSERT_EQUALS(Read(to + "/global/script_init.lua"), std::string("-- init"));
		TEST_ASSERT(fs::exists(to + "/.tests/qeynos2/A.json"));
		TEST_ASSERT(!fs::exists(to + "/.git"));
		// an overlay is made once
		TEST_ASSERT(!qt::MakeOverlay(src, to, error));

		// the draft's scripts are new files: the quests folder is never written through
		TEST_ASSERT(qt::PutFile(to, "qeynos2/A.lua", std::string("-- draft"), error));
		TEST_ASSERT(qt::PutFile(to, "new/B.lua", std::string("-- b"), error));
		TEST_ASSERT(qt::PutFile(to, "global/script_init.lua", std::nullopt, error));
		TEST_ASSERT_EQUALS(Read(to + "/qeynos2/A.lua"), std::string("-- draft"));
		TEST_ASSERT_EQUALS(Read(src + "/qeynos2/A.lua"), std::string("-- a"));
		TEST_ASSERT_EQUALS(Read(to + "/new/B.lua"), std::string("-- b"));
		TEST_ASSERT(!fs::exists(to + "/global/script_init.lua"));
		TEST_ASSERT(fs::exists(src + "/global/script_init.lua"));
		// a test script writing into a copied file changes only the overlay
		{
			std::ofstream f(to + "/.tests/qeynos2/A.json", std::ios::trunc);
			f << "changed";
		}
		TEST_ASSERT_EQUALS(Read(src + "/.tests/qeynos2/A.json"), std::string("{}"));
		TEST_ASSERT(!qt::PutFile(to, "../escape.lua", std::string("x"), error));
		TEST_ASSERT(!qt::PutFile(to, "/abs.lua", std::string("x"), error));
#ifdef _WIN32
		TEST_ASSERT(!qt::PutFile(to, "C:drive-relative.lua", std::string("x"), error));
#endif

		// no quests folder: an empty overlay
		const auto empty = TempDir() + "/test-2";
		TEST_ASSERT(qt::MakeOverlay(src + "/missing", empty, error));
		TEST_ASSERT(fs::is_directory(empty));
		qt::RemoveTree(to);
		TEST_ASSERT(!fs::exists(to));
	}

#ifndef _WIN32
	// A stand-in for python: a shell script (QtestArgs' -I and the rest are its arguments).
	std::string FakePython(const std::string& body)
	{
		const auto path = TempDir() + "/fake_python.sh";
		Write(path, "#!/bin/sh\n" + body);
		chmod(path.c_str(), 0755);
		return path;
	}
#endif

	void RunStreamsTest()
	{
#ifndef _WIN32
		namespace qt = hs::control::quests::tests;
		qt::Settings s;
		s.python     = FakePython(
			"echo \"args: $*\"\n"
			"echo 'QTEST-RESULT {\"mode\": \"smoke\", \"script\": \"z/A.lua\", \"cases\": 2, \"error_count\": 0, \"errors\": [], \"problem\": null}'\n"
			"echo 'to stderr' >&2\n"
			"printf 'no newline at the end'\n"
			"exit 0\n"
		);
		s.runner_dir = "/runner";
		std::string streamed;
		const auto  r = qt::RunQtest(s, "smoke", "/root", {"z/A.lua"},
			std::chrono::steady_clock::now() + std::chrono::seconds(20), [&](std::string_view t) { streamed += t; });
		TEST_ASSERT(r.ran);
		TEST_ASSERT(!r.timed_out);
		TEST_ASSERT_EQUALS(r.exit, 0);
		TEST_ASSERT(streamed.find("args: -I -u -B /runner/qtest.py smoke /root --json z/A.lua\n") == 0);
		TEST_ASSERT(streamed.find("to stderr\n") != std::string::npos);
		TEST_ASSERT(streamed.find("no newline at the end\n") != std::string::npos);
		TEST_ASSERT(streamed.find("QTEST-RESULT") == std::string::npos); // kept for the summary, not shown
		TEST_ASSERT(r.output.find("QTEST-RESULT") != std::string::npos);
		TEST_ASSERT_EQUALS(qt::ParseOutput(r.output).results.size(), size_t(1));

		s.python = TempDir() + "/no_such_python";
		const auto missing = qt::RunQtest(s, "smoke", "/root", {}, std::chrono::steady_clock::now() + std::chrono::seconds(5), nullptr);
		TEST_ASSERT(!missing.spawn_error.empty());
#endif
	}

	void RunTimeoutTest()
	{
#ifndef _WIN32
		namespace qt = hs::control::quests::tests;
		qt::Settings s;
		// a child of the process (as qtest.py's runners are) is stopped with it: the group is killed
		const auto marker = TempDir() + "/child_alive";
		s.python = FakePython(fmt::format("(sleep 3; touch '{}') &\necho started\nsleep 30\n", marker));
		s.runner_dir = "/runner";
		std::string streamed;
		const auto  start = std::chrono::steady_clock::now();
		const auto  r     = qt::RunQtest(s, "check", "/root", {"z/A.lua"}, start + std::chrono::milliseconds(800),
			[&](std::string_view t) { streamed += t; });
		const auto took = std::chrono::steady_clock::now() - start;
		TEST_ASSERT(r.timed_out);
		TEST_ASSERT_EQUALS(r.exit, -1);
		TEST_ASSERT(took < std::chrono::seconds(5));
		TEST_ASSERT_EQUALS(streamed, std::string("started\n"));
		std::this_thread::sleep_for(std::chrono::milliseconds(3500));
		TEST_ASSERT(!std::filesystem::exists(marker));

		// a deadline already past: not started
		const auto late = qt::RunQtest(s, "smoke", "/root", {}, std::chrono::steady_clock::now(), nullptr);
		TEST_ASSERT(!late.ran);

		// cancelled (hs-control stopping)
		std::atomic<bool> cancel{true};
		const auto c = qt::RunQtest(s, "smoke", "/root", {}, std::chrono::steady_clock::now() + std::chrono::seconds(30),
			nullptr, &cancel);
		TEST_ASSERT(c.timed_out);
#endif
	}

	// The whole job with the shipped runner (build/tools/quest-runner beside the tests' bin/ folder): the published
	// probe passes, a draft breaking its "runner" reply fails naming the case, the overlay is gone afterwards and the
	// quests folder is untouched. Skipped when the runner or python3 is not there.
	void RunJobTest()
	{
#ifndef _WIN32
		namespace qt = hs::control::quests::tests;
		namespace fs = std::filesystem;
		std::error_code ec;
		const auto      bin = fs::read_symlink("/proc/self/exe", ec).parent_path();
		qt::Settings    s;
		s.runner_dir = (bin.parent_path() / "tools" / "quest-runner").string();
		s.lua_host   = (bin / "quest_runner_lua").string();
		if (ec || !fs::exists(fs::path(s.runner_dir) / "qtest.py") || !fs::exists(s.lua_host) ||
			std::system("command -v python3 >/dev/null 2>&1") != 0) {
			std::fprintf(stderr, "RunJobTest skipped: no shipped runner beside %s or no python3\n", bin.c_str());
			return;
		}
		const std::string fixture = std::string(HS_TEST_FIXTURES) + "/quest_tests/quests";
		s.quests_dir      = fixture;
		s.tmp_dir         = TempDir();
		s.timeout_seconds = 60;
		const std::string path = "test/M5_Probe.lua";
		const auto        v1   = Read(fixture + "/" + path);

		qt::Input in;
		in.job             = 1;
		in.paths           = {path};
		in.published[path] = v1;
		std::string out;
		JobState    state = JobState::Error;
		auto        sum   = qt::RunJob(s, in, [&](std::string_view t) { out += t; }, state);
		TEST_ASSERT(state == JobState::Passed);
		TEST_ASSERT(sum["passed"].get<bool>());
		TEST_ASSERT_EQUALS(ScriptOf(sum, path)["cases"].get<uint64_t>(), uint64_t(4));
		TEST_ASSERT(out.find("PASS test/M5_Probe.lua: 4 recorded case(s) match") != std::string::npos);
		TEST_ASSERT(!fs::exists(s.tmp_dir + "/test-1"));

		qt::Input draft;
		draft.job         = 2;
		draft.changeset   = 9;
		auto broken       = v1;
		broken.replace(broken.find("The runner records what I say."), 30, "The runner hears something else");
		draft.draft[path] = broken;
		out.clear();
		sum = qt::RunJob(s, draft, [&](std::string_view t) { out += t; }, state);
		TEST_ASSERT(state == JobState::Failed);
		TEST_ASSERT_EQUALS(ScriptOf(sum, path)["failed_count"].get<uint64_t>(), uint64_t(1));
		TEST_ASSERT(out.find("with change set #9") != std::string::npos);
		TEST_ASSERT(out.find("FAIL test/M5_Probe.lua: 1 of 4 recorded case(s) differ") != std::string::npos);
		TEST_ASSERT(!fs::exists(s.tmp_dir + "/test-2"));
		TEST_ASSERT_EQUALS(Read(fixture + "/" + path), v1);

		// no runner: an error, before any overlay
		auto none       = s;
		none.runner_dir = TempDir();
		sum             = qt::RunJob(none, in, [&](std::string_view) {}, state);
		TEST_ASSERT(state == JobState::Error);
		TEST_ASSERT(sum["runner_error"].get<std::string>().find("not installed") != std::string::npos);
#endif
	}

	static int64_t FakeNow()
	{
		return s_now;
	}
	static inline int64_t s_now = 1000;

	void JobsTest()
	{
		hs::control::Jobs jobs(16, 2, 3600);
		jobs.SetClock(&FakeNow);
		const auto a = jobs.Create("quests.test", 7, "owner", json{{"paths", {"z/A.lua"}}});
		auto       v = jobs.Get(a);
		TEST_ASSERT(v);
		TEST_ASSERT(v->state == JobState::Queued);
		TEST_ASSERT(v->result.is_null());
		jobs.Start(a);
		jobs.Append(a, "0123456789");
		jobs.Append(a, "abcdefghij"); // past 16 bytes: cut
		v = jobs.Get(a, 4);
		TEST_ASSERT(v->state == JobState::Running);
		TEST_ASSERT_EQUALS(v->output, std::string("456789abcdef"));
		TEST_ASSERT_EQUALS(v->next, size_t(16));
		TEST_ASSERT(v->truncated);
		TEST_ASSERT_EQUALS(jobs.Get(a, 99)->output, std::string());
		jobs.Finish(a, JobState::Failed, json{{"passed", false}});
		v = jobs.Get(a);
		TEST_ASSERT(v->state == JobState::Failed);
		TEST_ASSERT(hs::control::JobFinished(v->state));
		TEST_ASSERT_EQUALS(v->result["passed"].get<bool>(), false);
		jobs.Finish(a, JobState::Passed, json{}); // a finished job stays as it ended
		TEST_ASSERT(jobs.Get(a)->state == JobState::Failed);
		const auto j = v->Json();
		TEST_ASSERT_EQUALS(j["state"].get<std::string>(), std::string("failed"));
		TEST_ASSERT(j["finished"].get<bool>());

		// who reads it: its owner, or audit.read
		TEST_ASSERT(hs::control::Jobs::MayRead(*v, 7, false));
		TEST_ASSERT(!hs::control::Jobs::MayRead(*v, 8, false));
		TEST_ASSERT(hs::control::Jobs::MayRead(*v, 8, true));
		TEST_ASSERT(!hs::control::Jobs::MayRead(*v, 0, false));

		// kept: the newest `keep` finished jobs, and for an hour
		const auto b = jobs.Create("quests.test", 7, "owner", json::object());
		jobs.Finish(b, JobState::Passed, json::object());
		const auto c = jobs.Create("quests.test", 7, "owner", json::object()); // a and b finished: a goes
		TEST_ASSERT(!jobs.Get(a));
		TEST_ASSERT(jobs.Get(b));
		TEST_ASSERT(jobs.Get(c)); // unfinished jobs are never dropped
		s_now += 3601;
		jobs.Create("quests.test", 7, "owner", json::object());
		TEST_ASSERT(!jobs.Get(b));
		TEST_ASSERT(jobs.Get(c));
		jobs.Drop(c);
		TEST_ASSERT(!jobs.Get(c));
	}

	void ConfigTest()
	{
		hs::control::ControlConfig c;
		hs::control::ConfigProblems p;
		hs::control::ParseControlConfig("{}", c, p);
		TEST_ASSERT(c.quest_runner.empty());
		TEST_ASSERT_EQUALS(c.python, std::string("python3"));
		TEST_ASSERT_EQUALS(c.test_timeout_seconds, 120);

		hs::control::ControlConfig  d;
		hs::control::ConfigProblems q;
		hs::control::ParseControlConfig(
			R"({"control": {"quest_runner": "tools/qr", "python": "/usr/bin/python3.12", "test_timeout_seconds": 300}})", d, q);
		TEST_ASSERT(q.errors.empty());
		TEST_ASSERT(q.warnings.empty());
		TEST_ASSERT_EQUALS(d.quest_runner, std::string("tools/qr"));
		TEST_ASSERT_EQUALS(d.python, std::string("/usr/bin/python3.12"));
		TEST_ASSERT_EQUALS(d.test_timeout_seconds, 300);

		hs::control::ControlConfig  e;
		hs::control::ConfigProblems r;
		hs::control::ParseControlConfig(R"({"control": {"python": "", "test_timeout_seconds": 5}})", e, r);
		TEST_ASSERT_EQUALS(r.errors.size(), size_t(2));
	}

	// A symlink in the quests folder is copied as itself, inside the overlay (never resolved to its target's place),
	// and a trailing slash on the folder changes nothing.
	void OverlaySymlinkTest()
	{
#ifndef _WIN32
		namespace qt = hs::control::quests::tests;
		namespace fs = std::filesystem;
		const auto top = TempDir();
		const auto src = top + "/quests";
		Write(top + "/shared_lua/mod.lua", "-- shared");
		Write(src + "/qeynos2/A.lua", "-- a");
		fs::create_directory_symlink("../shared_lua", src + "/lua_modules");
		fs::create_symlink("A.lua", src + "/qeynos2/B.lua");
		const auto tmp = TempDir();
		const auto to  = tmp + "/test-1";
		std::string error;
		TEST_ASSERT(qt::MakeOverlay(src + "/", to, error));
		TEST_ASSERT(fs::is_symlink(to + "/lua_modules"));
		TEST_ASSERT_EQUALS(fs::read_symlink(to + "/lua_modules").string(), std::string("../shared_lua"));
		TEST_ASSERT(fs::is_symlink(to + "/qeynos2/B.lua"));
		TEST_ASSERT_EQUALS(Read(to + "/qeynos2/A.lua"), std::string("-- a"));
		TEST_ASSERT(!fs::exists(to + "/lua_modules/mod.lua")); // not followed into: the link alone
		TEST_ASSERT(!fs::exists(fs::symlink_status(tmp + "/shared_lua"))); // nothing made outside the overlay
		TEST_ASSERT(!fs::exists(fs::symlink_status(tmp + "/lua_modules")));
		qt::RemoveTree(to);
		// a second overlay is made as well (no stray file left behind blocks it)
		TEST_ASSERT(qt::MakeOverlay(src, tmp + "/test-2", error));
		TEST_ASSERT(fs::is_symlink(tmp + "/test-2/lua_modules"));
		TEST_ASSERT_EQUALS(Read(top + "/shared_lua/mod.lua"), std::string("-- shared"));
#endif
	}

	// A run not started because the time was up counts as the time limit; hs-control stopping is told as such.
	void NotStartedTest()
	{
		namespace qt = hs::control::quests::tests;
		auto check   = Outcome("check", Recorded("check_pass.txt"), 0, {"test/M5_Probe.lua"});
		auto late    = Outcome("smoke", "", -1, {"test/M5_Probe.lua"}, true);
		late.ran     = false;
		auto sum     = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}), {check, late}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(sum["timed_out"].get<bool>());
		TEST_ASSERT(!sum["cancelled"].get<bool>());
		TEST_ASSERT_EQUALS(ScriptOf(sum, "test/M5_Probe.lua")["problem"].get<std::string>(),
			std::string("not finished: the test run was stopped after 120 s"));
		TEST_ASSERT(qt::SummaryText(sum).find("stopped at its time limit") != std::string::npos);

		auto stopped      = late;
		stopped.cancelled = true;
		sum = qt::Summarize(PlanOf({"test/M5_Probe.lua"}, {"test/M5_Probe.lua"}), {check, stopped}, 120);
		TEST_ASSERT(!sum["passed"].get<bool>());
		TEST_ASSERT(sum["cancelled"].get<bool>());
		TEST_ASSERT(!sum["timed_out"].get<bool>());
		TEST_ASSERT(ScriptOf(sum, "test/M5_Probe.lua")["problem"].get<std::string>().find("hs-control stopped") !=
			std::string::npos);
		const auto text = qt::SummaryText(sum);
		TEST_ASSERT(text.find("hs-control is stopping") != std::string::npos);
		TEST_ASSERT(text.find("time limit") == std::string::npos);

#ifndef _WIN32
		// RunQtest when hs-control is already stopping: not started, cancelled
		qt::Settings      s;
		std::atomic<bool> cancel{true};
		s.python     = FakePython("echo ran\n");
		s.runner_dir = "/runner";
		const auto c = qt::RunQtest(s, "smoke", "/root", {}, std::chrono::steady_clock::now() + std::chrono::seconds(30),
			nullptr, &cancel);
		TEST_ASSERT(!c.ran);
		TEST_ASSERT(c.cancelled);
#endif
	}

	// The runner's Lua files (constants.lua, lua/hs_perl.lua, lua/hs_quest_data.lua) are part of "installed".
	void MissingRunnerFilesTest()
	{
#ifndef _WIN32
		namespace qt = hs::control::quests::tests;
		qt::Settings s;
		s.runner_dir = TempDir();
		s.lua_host   = "/bin/sh"; // executable: only the runner folder is checked here
		s.tmp_dir    = TempDir();
		for (const char* f : {"qtest.py", "runner.lua", "mock_state.json"}) {
			Write(s.runner_dir + "/" + f, "x");
		}
		qt::Input in;
		in.job   = 1;
		in.paths = {"z/A.lua"};
		in.published["z/A.lua"] = "-- a";
		JobState state = JobState::Passed;
		auto     sum   = qt::RunJob(s, in, [](std::string_view) {}, state);
		TEST_ASSERT(state == JobState::Error);
		TEST_ASSERT(sum["runner_error"].get<std::string>().find("constants.lua is missing") != std::string::npos);
		Write(s.runner_dir + "/constants.lua", "x");
		sum = qt::RunJob(s, in, [](std::string_view) {}, state);
		TEST_ASSERT(sum["runner_error"].get<std::string>().find("hs_perl.lua is missing") != std::string::npos);
		Write(s.runner_dir + "/lua/hs_perl.lua", "x");
		sum = qt::RunJob(s, in, [](std::string_view) {}, state);
		TEST_ASSERT(sum["runner_error"].get<std::string>().find("hs_quest_data.lua is missing") != std::string::npos);
#endif
	}

	static hs::content::changes::RowChange ScriptRow(const std::string& path, std::optional<std::string> body,
		const std::string& table = "quest_scripts")
	{
		namespace cc = hs::content::changes;
		cc::RowChange r;
		r.table = table;
		r.key   = cc::CanonicalJson({{"path", path}});
		if (body) {
			r.op      = cc::Op::Update;
			r.new_row = cc::CanonicalJson({{"path", path}, {"body", *body}});
		}
		else {
			r.op = cc::Op::Delete;
		}
		return r;
	}

	// PrepareTest's rules (hs-control/changesets.cpp): a change set holding scripts needs quests.edit (a delete
	// counts), published scripts alone do not, and an asked-for path that is not stored is 404.
	void DraftRulesTest()
	{
		namespace qt = hs::control::quests::tests;
		namespace cc = hs::content::changes;
		TEST_ASSERT(cc::FindTable("quest_scripts") && cc::FindTable("quest_scripts")->scripts);
		std::map<std::string, std::optional<std::string>> draft;

		const std::vector<cc::RowChange> writes{ScriptRow("z/A.lua", std::string("-- a")), ScriptRow("z/Gone.lua", std::nullopt)};
		auto r = qt::DraftScripts(writes, 5, false, draft);
		TEST_ASSERT_EQUALS(r.status, 403);
		TEST_ASSERT_EQUALS(r.code, std::string("forbidden"));
		TEST_ASSERT(r.message.find("quests.edit") != std::string::npos);
		TEST_ASSERT(draft.empty());

		r = qt::DraftScripts({ScriptRow("z/Gone.lua", std::nullopt)}, 5, false, draft); // a delete alone
		TEST_ASSERT_EQUALS(r.status, 403);

		r = qt::DraftScripts(writes, 5, true, draft);
		TEST_ASSERT(r.ok());
		TEST_ASSERT_EQUALS(draft.size(), size_t(2));
		TEST_ASSERT_EQUALS(*draft["z/A.lua"], std::string("-- a"));
		TEST_ASSERT(!draft["z/Gone.lua"]);

		// no script rows: nothing to refuse
		r = qt::DraftScripts({}, 5, false, draft);
		TEST_ASSERT(r.ok());
		TEST_ASSERT(draft.empty());

		// a script row with no body: 422, but only to a caller who may run it
		auto bad    = ScriptRow("z/A.lua", std::string("x"));
		bad.new_row = cc::CanonicalJson({{"path", std::string("z/A.lua")}});
		TEST_ASSERT_EQUALS(qt::DraftScripts({bad}, 5, true, draft).status, 422);
		TEST_ASSERT_EQUALS(qt::DraftScripts({bad}, 5, false, draft).status, 403);

		// published scripts: read, 404 for one not stored, 500 on a read error; the draft's own are not read
		std::vector<std::string> reads;
		auto read = [&](const std::string& path, std::optional<std::string>& body) {
			reads.push_back(path);
			if (path == "z/Broken.lua") {
				return false;
			}
			if (path == "z/Stored.lua") {
				body = std::string("-- stored");
			}
			return true;
		};
		std::map<std::string, std::string> published;
		std::map<std::string, std::optional<std::string>> mine{{"z/A.lua", std::string("-- a")}};
		r = qt::PublishedScripts({"z/Stored.lua", "z/A.lua", "z/Stored.lua"}, mine, std::nullopt, read, published);
		TEST_ASSERT(r.ok());
		TEST_ASSERT_EQUALS(published.size(), size_t(1));
		TEST_ASSERT_EQUALS(published["z/Stored.lua"], std::string("-- stored"));
		TEST_ASSERT_EQUALS(reads.size(), size_t(1));

		r = qt::PublishedScripts({"z/Stored.lua", "z/Nope.lua"}, {}, 5, read, published);
		TEST_ASSERT_EQUALS(r.status, 404);
		TEST_ASSERT(r.message.find("z/Nope.lua") != std::string::npos);
		TEST_ASSERT(r.message.find("change set 5") != std::string::npos);
		TEST_ASSERT_EQUALS(qt::PublishedScripts({"z/Broken.lua"}, {}, std::nullopt, read, published).status, 500);
	}

	// A refused request takes no place: the queue's places are reserved before the audit row is written.
	void ReserveTest()
	{
		namespace qt = hs::control::quests::tests;
		hs::control::Jobs jobs;
		qt::Settings      s;
		s.runner_dir = TempDir(); // never used: nothing is submitted
		qt::Runner runner(s, jobs);
		for (size_t i = 0; i < qt::kMaxQueued; ++i) {
			TEST_ASSERT(runner.Reserve());
		}
		TEST_ASSERT(!runner.Reserve());
		qt::Input in;
		TEST_ASSERT(!runner.Submit(in)); // unreserved: the places are taken
		runner.Release();
		TEST_ASSERT(runner.Reserve());
		for (size_t i = 0; i < qt::kMaxQueued; ++i) {
			runner.Release();
		}
		runner.Release(); // more releases than places: harmless
		TEST_ASSERT(runner.Reserve());
		runner.Release();
	}
};
