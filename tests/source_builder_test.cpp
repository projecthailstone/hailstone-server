// tests/source_builder_test.cpp
#include "hs-control/source_builder.h"
#include "hs-control/jobs.h"
#include "hs-control/quests/git.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <sys/types.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
namespace git = hs::control::quests::git;
using namespace hs::control;

static bool WaitForJob(Jobs& jobs, uint64_t id,
    std::chrono::steady_clock::time_point deadline)
{
	while (std::chrono::steady_clock::now() < deadline) {
		auto v = jobs.Get(id);
		if (v && (v->state == JobState::Passed || v->state == JobState::Error ||
		          v->state == JobState::Failed))
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	return false;
}

struct Fixture {
	fs::path root, source_dir, server_dir, script_path;

	Fixture() : root(fs::temp_directory_path() /
	    ("hs_sb_" + std::to_string(std::random_device{}()))),
	    source_dir(root / "src"), server_dir(root / "srv"),
	    script_path(root / "stub.sh")
	{
		std::error_code ec;
		fs::create_directories(source_dir, ec);
		fs::create_directories(server_dir / "releases", ec);
	}

	~Fixture() { std::error_code ignored; fs::remove_all(root, ignored); }

	void InitRepo()
	{
		git::Repo repo(source_dir.string());
		std::string err;
		if (!repo.Init(err)) throw std::runtime_error("Init: " + err);
		hs::quests::ScriptStore::Folder folder;
		folder.scripts["global/player.lua"] = "-- fixture\n";
		auto r = repo.CommitFolder(folder, git::CommitFor({git::SetRef{1, "init", 1}}));
		if (!r.ok) throw std::runtime_error("Commit: " + r.error);
	}

	std::string HeadSha() { return git::Repo(source_dir.string()).WorkingTree().sha; }

	void WriteScript(const std::string& body)
	{
		std::ofstream f(script_path);
		f << "#!/bin/sh\n" << body;
		fs::permissions(script_path,
		    fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
	}

	SourceBuilderConfig Config() const
	{
		return {source_dir.string(), server_dir.string(), script_path.string()};
	}
};

// RAII guard: sets CANARY before success, unsets on all returns.
struct CanaryGuard {
	CanaryGuard()  { ::setenv("CANARY", "1", 1); }
	~CanaryGuard() { ::unsetenv("CANARY"); }
	CanaryGuard(const CanaryGuard&) = delete;
	CanaryGuard& operator=(const CanaryGuard&) = delete;
};

// Test 1: Successful stub exit 3 writes valid JSON, job passes.
static bool TestSuccess()
{
	Fixture fx;
	fx.InitRepo();
	const std::string sha = fx.HeadSha();

	fx.WriteScript(
		"if [ -n \"$CANARY\" ]; then exit 1; fi\n"
		"mkdir -p \"$HS_RELEASES/$1.partial\"\n"
		"printf '{\"sha\":\"%s\",\"awaiting_signing\":true}' \"$1\" "
		"> \"$HS_RELEASES/$1.partial/release.json\"\n"
		"exit 3\n");

	CanaryGuard canary;

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string err;
	uint64_t id = builder.Start(1, "test", sha, err);
	if (id == 0) { std::cerr << "T1 start: " << err << "\n"; return false; }

	auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	if (!WaitForJob(jobs, id, deadline)) { std::cerr << "T1 timeout\n"; return false; }

	auto view = jobs.Get(id);
	if (!view || view->state != JobState::Passed) {
		std::cerr << "T1 state wrong\n"; return false;
	}

	const auto j = view->Json();
	if (!j.contains("result")) { std::cerr << "T1 no result\n"; return false; }
	const auto& res = j["result"];
	if (res.value("sha", "") != sha) { std::cerr << "T1 sha mismatch\n"; return false; }
	if (!res.value("awaiting_signing", false)) { std::cerr << "T1 awaiting_signing\n"; return false; }

	std::cout << "test 1 passed\n";
	return true;
}

// Test 2: Dirty source and existing release each yield Error without stub.
static bool TestErrors()
{
	Fixture fx;
	fx.InitRepo();
	const std::string sha = fx.HeadSha();

	// Marker script that should never be called.
	fx.WriteScript(
		"touch \"$(dirname \"$0\")/should_not_exist\"\nexit 3\n");

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string err;

	// Case A: dirty working tree.
	{
		std::ofstream(fx.source_dir / "global/player.lua", std::ios::app) << "-- dirty\n";
		uint64_t id = builder.Start(1, "t2a", sha, err);
		if (id == 0) { std::cerr << "T2a start: " << err << "\n"; return false; }
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		if (!WaitForJob(jobs, id, dl)) { std::cerr << "T2a timeout\n"; return false; }
		auto v = jobs.Get(id);
		if (!v || v->state != JobState::Error) { std::cerr << "T2a not Error\n"; return false; }
	}

	// Restore clean tree via checkout only.
	auto checkout = git::Run(fx.source_dir.string(), {"checkout", "--", "."});
	if (!checkout.ok()) { std::cerr << "T2 restore: " << checkout.What() << "\n"; return false; }

	// Case B: existing final release directory.
	{
		fs::create_directories(fx.server_dir / "releases" / sha);
		uint64_t id = builder.Start(1, "t2b", sha, err);
		if (id == 0) { std::cerr << "T2b start: " << err << "\n"; return false; }
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		if (!WaitForJob(jobs, id, dl)) { std::cerr << "T2b timeout\n"; return false; }
		auto v = jobs.Get(id);
		if (!v || v->state != JobState::Error) { std::cerr << "T2b not Error\n"; return false; }
	}

	if (fs::exists(fx.root / "should_not_exist")) {
		std::cerr << "T2 stub was executed\n"; return false;
	}

	std::cout << "test 2 passed\n";
	return true;
}

static bool TestBranchSelection()
{
	Fixture fx;
	fx.InitRepo();
	if (!git::Run(fx.source_dir.string(), {"branch", "feature/source-test"}).ok()) {
		std::cerr << "T4 create branch failed\n";
		return false;
	}
	if (!git::Run(fx.source_dir.string(), {"tag", "feature/source-test"}).ok()) {
		std::cerr << "T4 create colliding tag failed\n";
		return false;
	}
	if (!git::Run(fx.source_dir.string(), {"update-ref", "refs/heads/-option/source-test", fx.HeadSha()}).ok()) {
		std::cerr << "T4 create option-like branch failed\n";
		return false;
	}
	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	auto branches = builder.Branches();
	if (!branches.configured || !branches.available || branches.dirty || branches.busy ||
		branches.branch != "main" || branches.branches.size() != 3 ||
		std::find(branches.branches.begin(), branches.branches.end(), "feature/source-test") == branches.branches.end() ||
		std::find(branches.branches.begin(), branches.branches.end(), "-option/source-test") == branches.branches.end()) {
		std::cerr << "T4 local branches not discovered safely\n";
		return false;
	}
	std::string error;
	std::string previous;
	bool failed = true;
	if (!builder.SelectBranch("feature/source-test", error, &previous, &failed) ||
		previous != "main" || failed) {
		std::cerr << "T4 select local branch failed: " << error << "\n";
		return false;
	}
	if (!builder.SelectBranch("-option/source-test", error)) {
		std::cerr << "T4 option-like branch did not select safely: " << error << "\n";
		return false;
	}
	auto selected = builder.Branches();
	if (selected.dirty || selected.detached || selected.branch != "-option/source-test") {
		std::cerr << "T4 selected branch state mismatch\n";
		return false;
	}
	if (builder.SelectBranch("missing/local-branch", error) ||
		error != "the requested local branch does not exist" || builder.Branches().branch != "-option/source-test") {
		std::cerr << "T4 missing branch was not refused without mutation\n";
		return false;
	}
	std::ofstream(fx.source_dir / "untracked.lua") << "-- preserve this file\n";
	if (builder.SelectBranch("main", error) || error != "the source checkout has uncommitted changes" ||
		!fs::exists(fx.source_dir / "untracked.lua") || builder.Branches().branch != "-option/source-test") {
		std::cerr << "T4 dirty checkout was not preserved\n";
		return false;
	}
	std::cout << "test 4 passed\n";
	return true;
}

// Test 3: Cancellation - wrong owner fails, correct owner succeeds.
static bool TestCancellation()
{
	Fixture fx;
	fx.InitRepo();
	if (!git::Run(fx.source_dir.string(), {"branch", "other/source-test"}).ok()) {
		std::cerr << "T3 create branch failed\n";
		return false;
	}

	// Stub writes sleep child PID to a file in its own directory via dirname $0.
	fx.WriteScript(
		"PIDFILE=\"$(dirname \"$0\")/child_pid\"\n"
		"sleep 30 &\n"
		"CHILD=$!\n"
		"echo $CHILD > \"$PIDFILE\"\n"
		"wait $CHILD\n");

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string err;
	const std::string sha = fx.HeadSha();
	uint64_t id = builder.Start(1, "owner1", sha, err);
	if (id == 0) { std::cerr << "T3 start: " << err << "\n"; return false; }

	// Wait for stub to write PID file.
	auto pid_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	fs::path pid_file = fx.root / "child_pid";
	while (!fs::exists(pid_file) && std::chrono::steady_clock::now() < pid_deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	if (!fs::exists(pid_file)) { std::cerr << "T3 no pid file\n"; return false; }
	std::string branch_error;
	if (builder.SelectBranch("other/source-test", branch_error) ||
		branch_error != "a source build is active" || git::Repo(fx.source_dir.string()).WorkingTree().branch != "main") {
		std::cerr << "T3 branch selection was not serialized with the build\n";
		return false;
	}

	std::ifstream pf(pid_file);
	int child_pid = 0;
	pf >> child_pid;
	if (child_pid <= 0) { std::cerr << "T3 bad pid\n"; return false; }

	// Wrong owner cancellation must fail.
	if (builder.Cancel(id, 999)) { std::cerr << "T3 wrong owner cancel succeeded\n"; return false; }

	// Correct owner cancellation.
	if (!builder.Cancel(id, 1)) { std::cerr << "T3 owner cancel failed\n"; return false; }

	auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	if (!WaitForJob(jobs, id, dl)) { std::cerr << "T3 timeout\n"; return false; }

	auto view = jobs.Get(id);
	if (!view || view->state != JobState::Error) { std::cerr << "T3 not Error\n"; return false; }

	const auto j = view->Json();
	if (!j.contains("result")) { std::cerr << "T3 no result\n"; return false; }
	const auto& res = j["result"];
	if (!res.value("cancelled", false)) { std::cerr << "T3 not cancelled\n"; return false; }

	// Verify child process is gone.
	auto kill_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (std::chrono::steady_clock::now() < kill_deadline) {
		if (::kill(child_pid, 0) != 0) break; // ESRCH = gone
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	if (::kill(child_pid, 0) == 0) { std::cerr << "T3 child still alive\n"; return false; }

	std::cout << "test 3 passed\n";
	return true;
}

static bool TestStaleSha()
{
	Fixture fx;
	fx.InitRepo();
	const std::string stale_sha = fx.HeadSha();

	if (!git::Run(fx.source_dir.string(),
		{"commit", "--allow-empty", "-q", "--no-verify", "--author=Test <test@localhost>", "-m", "advance"}).ok()) {
		std::cerr << "T5 advance HEAD failed\n";
		return false;
	}
	if (fx.HeadSha() == stale_sha) {
		std::cerr << "T5 HEAD did not change\n";
		return false;
	}

	fx.WriteScript("touch \"$(dirname \"$0\")/should_not_exist\"\nexit 3\n");

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string err;
	if (builder.Start(1, "stale", "not-a-sha", err) != 0) {
		std::cerr << "T5 malformed sha accepted\n";
		return false;
	}

	uint64_t id = builder.Start(1, "stale", stale_sha, err);
	if (id == 0) { std::cerr << "T5 start: " << err << "\n"; return false; }

	auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	if (!WaitForJob(jobs, id, dl)) { std::cerr << "T5 timeout\n"; return false; }

	auto v = jobs.Get(id);
	if (!v || v->state != JobState::Error) {
		std::cerr << "T5 expected Error for stale sha\n";
		return false;
	}
	const auto j = v->Json();
	if (!j.contains("result") || j["result"].value("error", "") != "HEAD does not match the requested commit") {
		std::cerr << "T5 unexpected error message\n";
		return false;
	}
	if (fs::exists(fx.root / "should_not_exist")) {
		std::cerr << "T5 stub ran for stale sha\n";
		return false;
	}

	std::cout << "test 5 passed\n";
	return true;
}

static bool TestIgnoredFilePreserved()
{
	Fixture fx;
	fx.InitRepo();
	std::ofstream(fx.source_dir / ".gitignore") << "local.cfg\n";
	if (!git::Run(fx.source_dir.string(), {"add", ".gitignore"}).ok() ||
		!git::Run(fx.source_dir.string(),
			{"commit", "-q", "--no-verify", "--author=Test <test@localhost>", "-m", "ignore local.cfg"}).ok()) {
		std::cerr << "T6 commit .gitignore failed\n";
		return false;
	}
	if (!git::Run(fx.source_dir.string(), {"switch", "-c", "tracks-ignored"}).ok()) {
		std::cerr << "T6 create branch failed\n";
		return false;
	}
	std::ofstream(fx.source_dir / "local.cfg") << "from-branch\n";
	if (!git::Run(fx.source_dir.string(), {"add", "-f", "local.cfg"}).ok() ||
		!git::Run(fx.source_dir.string(),
			{"commit", "-q", "--no-verify", "--author=Test <test@localhost>", "-m", "track ignored"}).ok() ||
		!git::Run(fx.source_dir.string(), {"switch", "main"}).ok()) {
		std::cerr << "T6 setup tracked ignored file failed\n";
		return false;
	}

	const fs::path ignored_file = fx.source_dir / "local.cfg";
	std::ofstream(ignored_file) << "local-secret\n";
	if (git::Repo(fx.source_dir.string()).WorkingTree().dirty) {
		std::cerr << "T6 ignored file unexpectedly marked tree dirty\n";
		return false;
	}

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string error;
	if (builder.SelectBranch("tracks-ignored", error)) {
		std::cerr << "T6 branch switch overwrote ignored file\n";
		return false;
	}
	if (git::Repo(fx.source_dir.string()).WorkingTree().branch != "main") {
		std::cerr << "T6 branch changed despite refusal\n";
		return false;
	}
	std::ifstream in(ignored_file);
	std::string content;
	std::getline(in, content);
	if (content != "local-secret") {
		std::cerr << "T6 ignored file content was modified\n";
		return false;
	}

	std::cout << "test 6 passed\n";
	return true;
}

static bool TestDetachedUnreferencedRefused()
{
	Fixture fx;
	fx.InitRepo();
	if (!git::Run(fx.source_dir.string(), {"branch", "other/source-test"}).ok() ||
		!git::Run(fx.source_dir.string(), {"checkout", "--detach", "HEAD"}).ok() ||
		!git::Run(fx.source_dir.string(),
			{"commit", "--allow-empty", "-q", "--no-verify", "--author=Test <test@localhost>", "-m", "orphan"}).ok()) {
		std::cerr << "T7 setup detached unreferenced commit failed\n";
		return false;
	}
	const std::string orphan_sha = fx.HeadSha();

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string error;
	if (builder.SelectBranch("other/source-test", error) ||
		error != "detached HEAD is at a commit not contained by any local branch") {
		std::cerr << "T7 unreferenced detached HEAD was not refused: " << error << "\n";
		return false;
	}
	const auto after = git::Repo(fx.source_dir.string()).WorkingTree();
	if (!after.available || !after.detached || after.sha != orphan_sha) {
		std::cerr << "T7 detached HEAD state changed\n";
		return false;
	}

	// Detached at a commit contained by main should still be allowed to reattach.
	if (!git::Run(fx.source_dir.string(), {"checkout", "--detach", "main"}).ok()) {
		std::cerr << "T7 detach at main failed\n";
		return false;
	}
	if (!builder.SelectBranch("other/source-test", error)) {
		std::cerr << "T7 contained detached HEAD was unexpectedly refused: " << error << "\n";
		return false;
	}

	std::cout << "test 7 passed\n";
	return true;
}

static bool TestInProgressMergeRefused()
{
	Fixture fx;
	fx.InitRepo();
	if (!git::Run(fx.source_dir.string(), {"branch", "other/source-test"}).ok() ||
		!git::Run(fx.source_dir.string(), {"switch", "-c", "merge-src"}).ok() ||
		!git::Run(fx.source_dir.string(),
			{"commit", "--allow-empty", "-q", "--no-verify", "--author=Test <test@localhost>", "-m", "empty"}).ok() ||
		!git::Run(fx.source_dir.string(), {"switch", "main"}).ok() ||
		!git::Run(fx.source_dir.string(), {"merge", "--no-ff", "--no-commit", "merge-src"}).ok()) {
		std::cerr << "T8 setup clean in-progress merge failed\n";
		return false;
	}
	if (git::Repo(fx.source_dir.string()).WorkingTree().dirty) {
		std::cerr << "T8 expected clean tree during empty no-commit merge\n";
		return false;
	}
	const auto merge_head_res = git::Run(fx.source_dir.string(), {"rev-parse", "--git-path", "MERGE_HEAD"});
	if (!merge_head_res.ok()) {
		std::cerr << "T8 rev-parse MERGE_HEAD failed\n";
		return false;
	}
	std::string merge_head_str = merge_head_res.out;
	while (!merge_head_str.empty() && (merge_head_str.back() == '\n' || merge_head_str.back() == '\r'))
		merge_head_str.pop_back();
	fs::path merge_head(merge_head_str);
	if (merge_head.is_relative()) merge_head = fx.source_dir / merge_head;
	if (!fs::exists(merge_head)) {
		std::cerr << "T8 MERGE_HEAD missing before test\n";
		return false;
	}

	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	std::string error;
	if (builder.SelectBranch("other/source-test", error) ||
		error != "a git operation is in progress in the source checkout") {
		std::cerr << "T8 in-progress merge was not refused: " << error << "\n";
		return false;
	}
	if (git::Repo(fx.source_dir.string()).WorkingTree().branch != "main" || !fs::exists(merge_head)) {
		std::cerr << "T8 in-progress merge state was mutated\n";
		return false;
	}

	std::cout << "test 8 passed\n";
	return true;
}

static bool TestInvalidBranchName()
{
	Fixture fx;
	fx.InitRepo();
	Jobs jobs;
	SourceBuilder builder(jobs, fx.Config());
	const std::vector<std::string> invalid = {
		"",
		"bad\nbranch",
		std::string("bad\0branch", 10),
		"bad..branch",
		"bad branch",
		"../escape",
		"bad.lock",
		"@",
		"foo@{1}",
		std::string(256, 'a'),
	};
	for (const auto& name : invalid) {
		std::string error;
		if (builder.SelectBranch(name, error) || error != "the branch name is invalid") {
			std::cerr << "T9 invalid branch name not rejected with invalid error: " << error << "\n";
			return false;
		}
	}
	if (git::Repo(fx.source_dir.string()).WorkingTree().branch != "main") {
		std::cerr << "T9 branch changed on invalid name\n";
		return false;
	}

	std::cout << "test 9 passed\n";
	return true;
}

static bool TestBuildOptions()
{
	// JSON validation (the POST source/build route replies 400 when this fails).
	{
		SourceBuildOptions parsed;
		std::string error;
		auto parse = [&parsed, &error](const char* text) {
			return ParseSourceBuildOptions(nlohmann::json::parse(text), parsed, error);
		};
		if (!parse("{}") || parsed.jobs || parsed.clean ||
			parsed.EffectiveJobs() != kDefaultSourceBuildJobs) {
			std::cerr << "T10 empty options not defaulted\n"; return false;
		}
		if (!parse(R"({"jobs":1,"clean":true})") || parsed.jobs != 1 || !parsed.clean) {
			std::cerr << "T10 jobs 1/clean true not accepted\n"; return false;
		}
		if (!parse(R"({"jobs":64})") || parsed.jobs != 64 || parsed.clean) {
			std::cerr << "T10 jobs 64 not accepted\n"; return false;
		}
		const std::vector<const char*> invalid = {
			R"({"jobs":0})", R"({"jobs":65})", R"({"jobs":-1})", R"({"jobs":"4"})",
			R"({"jobs":4.5})", R"({"jobs":4.0})", R"({"jobs":true})", R"({"jobs":null})",
			R"({"clean":"true"})", R"({"clean":1})", R"({"clean":null})",
		};
		for (const char* text : invalid) {
			if (parse(text) || error.empty()) {
				std::cerr << "T10 invalid options accepted: " << text << "\n"; return false;
			}
		}
	}

	const std::string record_stub =
		"printf '%s\\n' \"$@\" > \"$(dirname \"$0\")/argv.txt\"\n"
		"printf 'BUILD_JOBS=%s\\nHS_RELEASE_CLEAN_CACHE=%s\\nCCACHE_DISABLE=%s\\n' "
		"\"${BUILD_JOBS:-}\" \"${HS_RELEASE_CLEAN_CACHE:-}\" \"${CCACHE_DISABLE:-}\" "
		"> \"$(dirname \"$0\")/env.txt\"\n"
		"mkdir -p \"$HS_RELEASES/$1.partial\"\n"
		"printf '{\"sha\":\"%s\"}' \"$1\" > \"$HS_RELEASES/$1.partial/release.json\"\n"
		"exit 3\n";
	auto read_lines = [](const fs::path& p) {
		std::vector<std::string> lines;
		std::ifstream in(p);
		for (std::string line; std::getline(in, line);) lines.push_back(line);
		return lines;
	};
	auto read_all = [](const fs::path& p) {
		std::ifstream in(p);
		std::stringstream ss;
		ss << in.rdbuf();
		return ss.str();
	};

	// Default options: argv and environment are exactly as before (BUILD_JOBS=2).
	{
		Fixture fx;
		fx.InitRepo();
		const std::string sha = fx.HeadSha();
		fx.WriteScript(record_stub);
		Jobs jobs;
		SourceBuilder builder(jobs, fx.Config());
		std::string err;
		uint64_t id = builder.Start(1, "t10-default", sha, err);
		if (id == 0) { std::cerr << "T10 default start: " << err << "\n"; return false; }
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		if (!WaitForJob(jobs, id, dl)) { std::cerr << "T10 default timeout\n"; return false; }
		auto view = jobs.Get(id);
		if (!view || view->state != JobState::Passed) { std::cerr << "T10 default not Passed\n"; return false; }
		if (read_lines(fx.root / "argv.txt") != std::vector<std::string>{sha}) {
			std::cerr << "T10 default argv changed\n"; return false;
		}
		const std::string env = read_all(fx.root / "env.txt");
		if (env.find("BUILD_JOBS=2\n") == std::string::npos ||
			env.find("HS_RELEASE_CLEAN_CACHE=\n") == std::string::npos ||
			env.find("CCACHE_DISABLE=\n") == std::string::npos) {
			std::cerr << "T10 default env changed: " << env << "\n"; return false;
		}
		if (view->request.contains("jobs") || view->request.contains("clean")) {
			std::cerr << "T10 default request recorded options\n"; return false;
		}
	}

	// Explicit jobs/clean: jobs by env, clean by argument and env, both recorded in the job request.
	{
		Fixture fx;
		fx.InitRepo();
		const std::string sha = fx.HeadSha();
		fx.WriteScript(record_stub);
		Jobs jobs;
		SourceBuilder builder(jobs, fx.Config());
		SourceBuildOptions options;
		options.jobs = 7;
		options.clean = true;
		std::string err;
		uint64_t id = builder.Start(1, "t10-explicit", sha, options, err);
		if (id == 0) { std::cerr << "T10 explicit start: " << err << "\n"; return false; }
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		if (!WaitForJob(jobs, id, dl)) { std::cerr << "T10 explicit timeout\n"; return false; }
		auto view = jobs.Get(id);
		if (!view || view->state != JobState::Passed) { std::cerr << "T10 explicit not Passed\n"; return false; }
		if (read_lines(fx.root / "argv.txt") !=
			std::vector<std::string>{sha, "--clean-cache"}) {
			std::cerr << "T10 explicit argv wrong\n"; return false;
		}
		const std::string env = read_all(fx.root / "env.txt");
		if (env.find("BUILD_JOBS=7\n") == std::string::npos ||
			env.find("HS_RELEASE_CLEAN_CACHE=1\n") == std::string::npos ||
			env.find("CCACHE_DISABLE=1\n") == std::string::npos) {
			std::cerr << "T10 explicit env wrong: " << env << "\n"; return false;
		}
		if (view->request.value("jobs", 0) != 7 || !view->request.value("clean", false)) {
			std::cerr << "T10 explicit request not recorded\n"; return false;
		}
	}

	// Invalid jobs are refused before any job exists; clean never deletes an existing release.
	{
		Fixture fx;
		fx.InitRepo();
		const std::string sha = fx.HeadSha();
		fx.WriteScript("touch \"$(dirname \"$0\")/should_not_exist\"\nexit 3\n");
		Jobs jobs;
		SourceBuilder builder(jobs, fx.Config());
		for (int bad_jobs : {0, 65, -1}) {
			SourceBuildOptions options;
			options.jobs = bad_jobs;
			std::string err;
			if (builder.Start(1, "t10-invalid", sha, options, err) != 0 ||
				err.find("jobs") == std::string::npos) {
				std::cerr << "T10 invalid jobs " << bad_jobs << " not refused\n"; return false;
			}
		}
		fs::create_directories(fx.server_dir / "releases" / sha);
		SourceBuildOptions options;
		options.jobs = 3;
		options.clean = true;
		std::string err;
		uint64_t id = builder.Start(1, "t10-existing", sha, options, err);
		if (id == 0) { std::cerr << "T10 existing-output start: " << err << "\n"; return false; }
		auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		if (!WaitForJob(jobs, id, dl)) { std::cerr << "T10 existing-output timeout\n"; return false; }
		auto view = jobs.Get(id);
		if (!view || view->state != JobState::Error) {
			std::cerr << "T10 existing output not refused with clean\n"; return false;
		}
		if (!fs::exists(fx.server_dir / "releases" / sha) || fs::exists(fx.root / "should_not_exist")) {
			std::cerr << "T10 clean mutated existing output or ran the script\n"; return false;
		}
	}

	std::cout << "test 10 passed\n";
	return true;
}

int main()
{
	if (!TestSuccess()) return 1;
	if (!TestErrors()) return 1;
	if (!TestBranchSelection()) return 1;
	if (!TestCancellation()) return 1;
	if (!TestStaleSha()) return 1;
	if (!TestIgnoredFilePreserved()) return 1;
	if (!TestDetachedUnreferencedRefused()) return 1;
	if (!TestInProgressMergeRefused()) return 1;
	if (!TestInvalidBranchName()) return 1;
	if (!TestBuildOptions()) return 1;
	std::cout << "all source_builder tests passed\n";
	return 0;
}
