#include "common/hs_crash_report.h"
#include "common/crash.h"
#include "common/eqemu_logsys.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <csignal>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void Check(bool ok, const char* message)
{
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		std::abort();
	}
}

static int WriterChild(const std::string& working)
{
	std::filesystem::current_path(working);
	auto* logger = EQEmuLogSys::Instance();
	if (std::getenv("HS_NODE_CRASH_ID") || std::getenv("HS_NODE_CRASH_DIR")) return 2;
	logger->LoadLogSettingsDefaults();
	logger->Out(Logs::General, Logs::Crash, "test", "CrashReportTest", 1, "synthetic private report");
	return 0;
}

static int LegacyCrashChild(const std::string& working)
{
	std::filesystem::current_path(working);
	if (::unsetenv("HS_NODE_CRASH_ID") != 0 || ::unsetenv("HS_NODE_CRASH_DIR") != 0 ||
		::setenv("PATH", "", 1) != 0) return 2;
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	set_exception_handler();
	std::raise(SIGABRT);
	return 3;
}

int main(int argc, char** argv)
{
	if (argc == 3 && std::string(argv[1]) == "writer") return WriterChild(argv[2]);
	if (argc == 3 && std::string(argv[1]) == "legacy-crasher") return LegacyCrashChild(argv[2]);
	char tmpl[] = "/tmp/hs_crash_report_XXXXXX";
	Check(::mkdtemp(tmpl) != nullptr, "mkdtemp");
	const std::string root = tmpl;
	const auto dir_path = std::filesystem::path(root) / "logs" / "crashes";
	std::filesystem::create_directories(dir_path);
	const std::string dir = dir_path.string();
	const std::string id(32, 'a');
	const auto path = std::filesystem::path(dir) / ("crash-" + id + ".log");
	{
		std::ofstream file(path, std::ios::binary);
		file << "synthetic report\nframe.cpp:42\n";
	}
	std::string text;
	bool truncated = true;
	Check(hs::crash::ReadCrashReport(root, id, text, truncated), "regular report read");
	Check(text == "synthetic report\nframe.cpp:42\n" && !truncated, "report contents and status");
	Check(!hs::crash::ReadCrashReport(root, "../" + id, text, truncated), "invalid ID rejected");
	Check(!hs::crash::ReadCrashReport(root, std::string(32, 'A'), text, truncated), "noncanonical ID rejected");
	Check(!hs::crash::ReadCrashReport(root, std::string(32, 'b'), text, truncated), "missing report rejected");

	const std::string link_id(32, 'c');
	const auto link = std::filesystem::path(dir) / ("crash-" + link_id + ".log");
	Check(::symlink(path.c_str(), link.c_str()) == 0, "symlink setup");
	Check(!hs::crash::ReadCrashReport(root, link_id, text, truncated), "symlink rejected");

	const std::string hardlink_id(32, 'f');
	const auto hardlink = std::filesystem::path(dir) / ("crash-" + hardlink_id + ".log");
	Check(::link(path.c_str(), hardlink.c_str()) == 0, "hardlink setup");
	Check(!hs::crash::ReadCrashReport(root, hardlink_id, text, truncated), "hardlink rejected");

	const std::string fifo_id(32, 'd');
	const auto fifo = std::filesystem::path(dir) / ("crash-" + fifo_id + ".log");
	Check(::mkfifo(fifo.c_str(), 0600) == 0, "fifo setup");
	Check(!hs::crash::ReadCrashReport(root, fifo_id, text, truncated), "fifo rejected without blocking");

	const std::string large_id(32, 'e');
	const auto large = std::filesystem::path(dir) / ("crash-" + large_id + ".log");
	{
		std::ofstream file(large, std::ios::binary);
		file << std::string(1024 * 1024 + 7, 'x');
	}
	Check(hs::crash::ReadCrashReport(root, large_id, text, truncated), "large report read");
	Check(text.size() == 1024 * 1024 && truncated, "report bounded and marked truncated");

	const std::string writer_id(32, '8');
	const auto writer_root = std::filesystem::path(root) / "writer-root";
	const auto writer_directory = writer_root / "logs" / "crashes";
	const auto working = std::filesystem::path(root) / "custom-cwd";
	std::filesystem::create_directories(working);
	const pid_t writer_pid = ::fork();
	Check(writer_pid >= 0, "writer fork");
	if (writer_pid == 0) {
		if (::setenv("HS_NODE_CRASH_ID", writer_id.c_str(), 1) != 0 ||
			::setenv("HS_NODE_CRASH_DIR", writer_directory.c_str(), 1) != 0) _exit(120);
		::execl(argv[0], argv[0], "writer", working.c_str(), static_cast<char*>(nullptr));
		_exit(121);
	}
	int writer_status = 0;
	Check(::waitpid(writer_pid, &writer_status, 0) == writer_pid && WIFEXITED(writer_status) &&
		WEXITSTATUS(writer_status) == 0, "logger consumes launch report environment before descendants");
	const auto written = writer_root / "logs" / "crashes" / ("crash-" + writer_id + ".log");
	struct stat writer_info{};
	Check(::stat(written.c_str(), &writer_info) == 0 && (writer_info.st_mode & 0777) == 0600,
		"supervised report uses absolute root and private file mode");
	Check(hs::crash::ReadCrashReport(writer_root.string(), writer_id, text, truncated) &&
		text.find("synthetic private report") != std::string::npos && !truncated,
		"supervised report writer and reader agree across custom working directory");

	const auto legacy_root = std::filesystem::path(root);
	const auto legacy_working = legacy_root;
	std::filesystem::create_directories(legacy_working);
	const pid_t legacy_pid = ::fork();
	Check(legacy_pid >= 0, "legacy crash fork");
	if (legacy_pid == 0) {
		::execl(argv[0], argv[0], "legacy-crasher", legacy_working.c_str(), static_cast<char*>(nullptr));
		_exit(122);
	}
	int legacy_status = 0;
	Check(::waitpid(legacy_pid, &legacy_status, 0) == legacy_pid && WIFEXITED(legacy_status) &&
		WEXITSTATUS(legacy_status) == 1, "legacy crash handler completes without GDB on PATH");
	const auto legacy_directory = legacy_root / "logs" / "crashes";
	const auto legacy_suffix = "_" + std::to_string(legacy_pid) + ".log";
	std::filesystem::path legacy_report;
	for (const auto& entry : std::filesystem::directory_iterator(legacy_directory)) {
		const auto name = entry.path().filename().string();
		if (name.starts_with("crash_") && name.ends_with(legacy_suffix)) legacy_report = entry.path();
	}
	Check(!legacy_report.empty(), "legacy report uses historical process and PID filename");
	struct stat legacy_info{};
	Check(::stat(legacy_report.c_str(), &legacy_info) == 0 && (legacy_info.st_mode & 0777) == 0600,
		"legacy report remains private");
	{
		std::ifstream report(legacy_report);
		const std::string contents((std::istreambuf_iterator<char>(report)), std::istreambuf_iterator<char>());
		Check(contents.find("Crash: signal") != std::string::npos &&
			contents.find(std::to_string(legacy_pid)) != std::string::npos,
			"legacy report identifies the synthetic crash and process");
		Check(contents.find("[HS] Crash report complete") != std::string::npos,
			"legacy crash report has a completion marker");
	}

	const auto link_root = std::filesystem::path(root) / "linked-root";
	const auto outside_logs = std::filesystem::path(root) / "outside" / "logs";
	std::filesystem::create_directories(outside_logs / "crashes");
	std::filesystem::create_directories(link_root);
	Check(::symlink(outside_logs.c_str(), (link_root / "logs").c_str()) == 0, "logs symlink setup");
	{
		std::ofstream report(outside_logs / "crashes" / ("crash-" + std::string(32, '9') + ".log"));
		report << "outside report";
	}
	Check(!hs::crash::ReadCrashReport(link_root.string(), std::string(32, '9'), text, truncated),
		"symlinked logs directory rejected");

	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}
