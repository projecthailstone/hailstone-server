#include "hs-control/crash_alert_watcher.h"

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <atomic>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

static std::atomic<bool> fail_next_spawn{false};

extern "C" int __real_posix_spawnp(pid_t*, const char*, const posix_spawn_file_actions_t*,
	const posix_spawnattr_t*, char* const[], char* const[]);

extern "C" int __wrap_posix_spawnp(pid_t* pid, const char* file, const posix_spawn_file_actions_t* actions,
	const posix_spawnattr_t* attributes, char* const argv[], char* const envp[])
{
	if (fail_next_spawn.exchange(false)) return ENOENT;
	return __real_posix_spawnp(pid, file, actions, attributes, argv, envp);
}

static void Check(bool ok, const char* message)
{
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		throw std::runtime_error(message);
	}
}

static bool WaitForFile(const std::filesystem::path& path)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	while (std::chrono::steady_clock::now() < deadline) {
		if (std::filesystem::is_regular_file(path)) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return false;
}

static bool WaitForPid(const std::filesystem::path& path, pid_t& pid)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
	while (std::chrono::steady_clock::now() < deadline) {
		std::ifstream in(path);
		pid_t candidate = -1;
		if (in >> candidate && candidate > 0) {
			pid = candidate;
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	return false;
}

static bool WaitForCount(const std::filesystem::path& path, int expected)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
	while (std::chrono::steady_clock::now() < deadline) {
		std::ifstream in(path);
		int count = 0;
		if (in >> count && count >= expected) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	return false;
}

static void RunSpawnRetryTest(const std::filesystem::path& root)
{
	const auto dir = root / "spawn_retry";
	std::filesystem::create_directories(dir);
	const auto helper = dir / "helper.sh";
	const auto pid_file = dir / "pid";
	const auto crash_directory = dir / "crash";
	const auto receipt_database = dir / "receipts.db";
	const auto destination = dir / "destination";
	std::filesystem::create_directories(crash_directory);
	{
		std::ofstream script(helper);
		script << "trap 'exit 0' TERM INT\n"
		       << "printf '%s\\n' \"$$\" >> '" << pid_file.string() << "'\n"
		       << "while :; do /bin/sleep 0.1; done\n";
	}

	// Force exactly one failed spawn so the retry path is exercised deterministically.
	fail_next_spawn.store(true);
	hs::control::CrashAlertWatcher watcher({
		.python = "/bin/sh",
		.helper_script = helper.string(),
		.crash_directory = crash_directory.string(),
		.receipt_database = receipt_database.string(),
		.destination_file = destination.string(),
	});
	Check(watcher.Start(), "watcher starts with a missing interpreter");
	pid_t child_pid = -1;
	Check(WaitForPid(pid_file, child_pid), "watcher retries after a failed spawn and starts the helper");
	int status = 0;
	Check(::waitpid(child_pid, &status, WNOHANG) == 0, "retry child remains live under supervision");
	watcher.Stop();
	errno = 0;
	Check(::waitpid(child_pid, nullptr, WNOHANG) < 0 && errno == ECHILD, "watcher shutdown reaps retry child");
}

int main()
{
	try {
	char tmpl[] = "/tmp/hs_crash_watcher_XXXXXX";
	Check(::mkdtemp(tmpl) != nullptr, "mkdtemp");
	const std::filesystem::path root(tmpl);
	const auto helper = root / "helper.sh";
	const auto args_file = root / "args";
	const auto env_file = root / "env";
	const auto pid_file = root / "pid";
	const auto start_count_file = root / "starts";
	const auto crash_directory = root / "logs" / "crash";
	const auto receipt_database = root / "private" / "receipts.db";
	const auto destination = root / "private" / "destination";
	std::filesystem::create_directories(crash_directory);
	std::filesystem::create_directories(receipt_database.parent_path());
	{
		std::ofstream script(helper);
		script << "printf '%s\\n' \"$@\" > '" << args_file.string() << "'\n"
		       << "printf '%s' \"${HAILSTONE_TEST_SECRET-unset}\" > '" << env_file.string() << "'\n"
		       << "count=0; test ! -f '" << start_count_file.string() << "' || read count < '" << start_count_file.string() << "'\n"
		       << "count=$((count + 1)); printf '%s\\n' \"$$\" >> '" << pid_file.string() << "'\n"
		       << "printf '%s' \"$count\" > '" << start_count_file.string() << "'\n"
		       << "test \"$count\" -ne 1 || exit 17\n"
		       << "trap 'exit 0' TERM INT\n"
		       << "while :; do /bin/sleep 0.1; done\n";
	}
	Check(::setenv("HAILSTONE_TEST_SECRET", "private-sentinel", 1) == 0, "test environment setup");

	hs::control::CrashAlertWatcher watcher({
		.python = "/bin/sh",
		.helper_script = helper.string(),
		.crash_directory = crash_directory.string(),
		.receipt_database = receipt_database.string(),
		.destination_file = destination.string(),
	});
	Check(watcher.Start(), "watcher starts");
	Check(WaitForCount(start_count_file, 2), "watcher restarts an unexpectedly exited child");
	Check(WaitForFile(args_file) && WaitForFile(env_file) && WaitForFile(pid_file), "restarted child ran with arguments");
	{
		std::ifstream in(args_file);
		const std::string args((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(args.find(crash_directory.string()) != std::string::npos, "crash directory passed");
		Check(args.find(receipt_database.string()) != std::string::npos, "receipt database passed");
		Check(args.find("--deliver") != std::string::npos && args.find(destination.string()) != std::string::npos,
			"destination file passed without reading its contents");
		Check(args.find("--include-reports") != std::string::npos && args.find("--watch") != std::string::npos,
			"automatic full-report mode passed");
	}
	{
		std::ifstream in(env_file);
		std::string value;
		in >> value;
		Check(value == "unset", "database and operator environment variables are not inherited");
	}
	pid_t first_pid = -1;
	pid_t child_pid = -1;
	const auto pid_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
	while (std::chrono::steady_clock::now() < pid_deadline) {
		std::ifstream in(pid_file);
		if (in >> first_pid >> child_pid && first_pid > 0 && child_pid > 0) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	Check(first_pid > 0 && child_pid > 0, "both child pids recorded");
	errno = 0;
	Check(::waitpid(first_pid, nullptr, WNOHANG) < 0 && errno == ECHILD,
		"unexpectedly exited child was reaped before restart");
	Check(::kill(child_pid, 0) == 0, "replacement child remains supervised");
	watcher.Stop();
	errno = 0;
	Check(::waitpid(child_pid, nullptr, WNOHANG) < 0 && errno == ECHILD, "watcher shutdown reaps child");
	RunSpawnRetryTest(root);
	Check(::unsetenv("HAILSTONE_TEST_SECRET") == 0, "test environment cleanup");

	std::error_code ec;
	std::filesystem::remove_all(root, ec);
	Check(!ec, "temporary watcher fixture removed");
	} catch (const std::exception& error) {
		std::fprintf(stderr, "FAIL: %s\n", error.what());
		return 1;
	}
}
