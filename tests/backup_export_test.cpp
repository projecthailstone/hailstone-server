#include "hs-control/backup_export.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace hs::control;

int main()
{
	const auto root = fs::temp_directory_path() / ("hs_backup_export_" + std::to_string(::getpid()));
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "server", ec);
	fs::create_directories(root / "server/quests/.git", ec);
	fs::create_directories(root / "server/maps", ec);
	std::ofstream(root / "server/quests/global.lua") << "-- synthetic quest fixture\n";
	std::ofstream(root / "server/quests/.git/config") << "private git fixture\n";
	std::ofstream(root / "server/maps/qeynos.txt") << "synthetic map fixture\n";
	const auto world = root / "world-fixture.sh";
	{
		std::ofstream script(world);
		script << "#!/bin/sh\n"
		       << "dir=\"${2#--dump-path=}\"\n"
		       << "if [ -f '" << (root / "slow-export").string() << "' ]; then touch child.started; sleep 20; fi\n"
		       << "if [ -f '" << (root / "record-arguments").string() << "' ]; then printf '%s' \"$*\" > \"$dir/export.tar.gz\"; "
		       << "else printf 'disposable backup fixture' > \"$dir/export.tar.gz\"; fi\n";
	}
	fs::permissions(world, fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);

	Jobs jobs;
	uint64_t id = 0;
	{
		BackupExport exports(jobs, (root / "server").string(), world.string());
		BackupExportRequest request;
		request.all_tables = true;
		std::string error;
		id = exports.Start(7, "fixture", request, error);
		if (!id) { std::cerr << "start failed: " << error << '\n'; return 1; }
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		std::optional<JobView> job;
		do {
			job = jobs.Get(id);
			if (job && JobFinished(job->state)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		} while (std::chrono::steady_clock::now() < deadline);
		if (!job || job->state != JobState::Passed) { std::cerr << "export job did not pass\n"; return 1; }
		if (exports.ReadChunk(id, 0, 8, false).status != 404) { std::cerr << "non-owner read allowed\n"; return 1; }
		auto chunk = exports.ReadChunk(id, 0, 7, false);
		if (!chunk.ok || chunk.body != "disposable backup fixture" || chunk.next != chunk.size) {
			std::cerr << "owner chunk mismatch\n"; return 1;
		}
		const auto mode = fs::status(root / "server/state/hs-control/backup-exports").permissions();
		if ((mode & fs::perms::group_all) != fs::perms::none || (mode & fs::perms::others_all) != fs::perms::none) {
			std::cerr << "export directory is not private\n"; return 1;
		}
		bool artifact_private = false;
		for (const auto& entry : fs::directory_iterator(root / "server/state/hs-control/backup-exports")) {
			for (const auto& file : fs::directory_iterator(entry.path())) {
				const auto file_mode = file.status().permissions();
				artifact_private = (file_mode & fs::perms::group_all) == fs::perms::none &&
				                   (file_mode & fs::perms::others_all) == fs::perms::none;
			}
		}
		if (!artifact_private) { std::cerr << "export artifact is not private\n"; return 1; }
	}
	{
		std::ofstream(root / "record-arguments") << "capture";
		BackupExport exports(jobs, (root / "server").string(), world.string());
		BackupExportRequest request;
		request.content = true;
		request.player = true;
		request.bots = true;
		request.state = true;
		request.system = true;
		request.login = true;
		request.compress = false;
		std::string error;
		const auto id = exports.Start(7, "fixture", request, error);
		if (!id) { std::cerr << "category export start failed\n"; return 1; }
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		std::optional<JobView> job;
		do {
			job = jobs.Get(id);
			if (job && JobFinished(job->state)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		} while (std::chrono::steady_clock::now() < deadline);
		if (!job || job->state != JobState::Passed) { std::cerr << "category export did not pass\n"; return 1; }
		const auto chunk = exports.ReadChunk(id, 0, 7, false);
		if (!chunk.ok) { std::cerr << "category command artifact unavailable\n"; return 1; }
		for (const auto* flag : {"--content-tables", "--player-tables", "--bot-tables", "--state-tables", "--system-tables", "--login-tables"}) {
			if (chunk.body.find(flag) == std::string::npos) { std::cerr << "missing export flag " << flag << '\n'; return 1; }
		}
		if (chunk.body.find("--all") != std::string::npos || chunk.body.find("--compress") != std::string::npos) {
			std::cerr << "category export included an unrequested shortcut\n"; return 1;
		}
	}
	{
		std::ofstream(root / "slow-export") << "slow";
		BackupExport exports(jobs, (root / "server").string(), world.string());
		BackupExportRequest request;
		request.player = true;
		std::string error;
		const auto id = exports.Start(7, "fixture", request, error);
		if (!id || exports.Cancel(id, 8)) { std::cerr << "incorrect cancellation ownership\n"; return 1; }
		// The worker starts quickly after Start. Wait for the child marker before
		// issuing cancellation so the fixture is guaranteed to exercise kill and wait.
		const auto child_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!fs::exists(root / "server/child.started") && std::chrono::steady_clock::now() < child_deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (!fs::exists(root / "server/child.started") || !exports.Cancel(id, 7)) {
			std::cerr << "owner cancellation failed\n"; return 1;
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		std::optional<JobView> job;
		do {
			job = jobs.Get(id);
			if (job && JobFinished(job->state)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		} while (std::chrono::steady_clock::now() < deadline);
		if (!job || job->state != JobState::Error || !job->result.value("cancelled", false)) {
			std::cerr << "cancelled export did not finish as cancelled\n"; return 1;
		}
		fs::remove(root / "slow-export", ec);
	}
	{
		const auto bad_server = root / "symlink-server";
		const auto outside = root / "outside";
		fs::create_directories(bad_server, ec);
		fs::create_directories(outside, ec);
		fs::create_directory_symlink(outside, bad_server / "state");
		Jobs symlink_jobs;
		BackupExport exports(symlink_jobs, bad_server.string(), world.string());
		BackupExportRequest request;
		request.all_tables = true;
		std::string error;
		const auto id = exports.Start(7, "fixture", request, error);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		std::optional<JobView> job;
		do {
			job = symlink_jobs.Get(id);
			if (job && JobFinished(job->state)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		} while (std::chrono::steady_clock::now() < deadline);
		if (!job || job->state != JobState::Failed || fs::exists(outside / "hs-control")) {
			std::cerr << "symlink export path was not rejected\n"; return 1;
		}
	}
	{
		BackupExport exports(jobs, (root / "server").string(), world.string());
		for (const auto& source : {std::string("quests"), std::string("maps")}) {
			std::string error;
			const auto id = exports.StartArchive(7, "fixture", source, error);
			if (!id) { std::cerr << "archive start failed: " << error << '\n'; return 1; }
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			std::optional<JobView> job;
			do {
				job = jobs.Get(id);
				if (job && JobFinished(job->state)) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			} while (std::chrono::steady_clock::now() < deadline);
			if (!job || job->state != JobState::Passed) { std::cerr << source << " archive failed\n"; return 1; }
			auto chunk = exports.ReadChunk(id, 0, 7, false);
			if (!chunk.ok || chunk.body.empty() || chunk.filename.find(source) == std::string::npos) {
				std::cerr << source << " archive chunk missing\n"; return 1;
			}
			const auto archive = root / (source + ".tar.gz");
			std::ofstream file(archive, std::ios::binary);
			file.write(chunk.body.data(), static_cast<std::streamsize>(chunk.body.size()));
			file.close();
			const std::string command = "tar -tzf \"" + archive.string() + "\"";
			FILE* pipe = ::popen(command.c_str(), "r");
			if (!pipe) { std::cerr << "could not inspect " << source << " archive\n"; return 1; }
			std::string listing;
			char line[256];
			while (std::fgets(line, sizeof(line), pipe)) listing += line;
			const int archive_status = ::pclose(pipe);
			if (archive_status != 0 || listing.find(source + "/") == std::string::npos ||
			    (source == "quests" && listing.find(".git") != std::string::npos)) {
				std::cerr << source << " archive contents mismatch\n"; return 1;
			}
		}
	}
	fs::remove_all(root, ec);
	std::cout << "backup export, archive, cancellation and path safety fixtures passed\n";
	return 0;
}
