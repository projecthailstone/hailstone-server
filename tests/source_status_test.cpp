#include "hs-control/quests/git.h"
#include "hs-control/control_config.h"
#include "hs-control/api/api.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>

int main()
{
	namespace fs = std::filesystem;
	namespace git = hs::control::quests::git;
	hs::control::ControlConfig config;
	hs::control::ConfigProblems problems;
	hs::control::ParseControlConfig(R"({"control":{"source_dir":"src/server"}})", config, problems);
	if (!problems.errors.empty() || config.source_dir != "src/server") return 1;
	hs::control::ControlConfig invalid;
	hs::control::ConfigProblems invalid_problems;
	hs::control::ParseControlConfig(R"({"control":{"source_dir":"bad\u0000path"}})", invalid, invalid_problems);
	if (invalid_problems.errors.empty()) return 1;
	bool route = false;
	bool branches_route = false;
	bool branch_select_route = false;
	bool build_route = false;
	bool cancel_route = false;
	for (const auto& row : hs::control::api::DumpRoutes()) {
		if (row.value("method", std::string()) == "GET" && row.value("path", std::string()) == "source/status") {
			route = row.value("access", std::string()) == "session" && row.value("permissions", nlohmann::json::array()) ==
			        nlohmann::json::array({"deploy.read"});
		}
		if (row.value("method", std::string()) == "GET" && row.value("path", std::string()) == "source/branches") {
			branches_route = row.value("access", std::string()) == "session" &&
			                 row.value("permissions", nlohmann::json::array()) == nlohmann::json::array({"deploy.read"});
		}
		if (row.value("method", std::string()) == "POST" && row.value("path", std::string()) == "source/branch") {
			branch_select_route = row.value("access", std::string()) == "session" &&
			                      row.value("permissions", nlohmann::json::array()) == nlohmann::json::array({"deploy.run"});
		}
		if (row.value("method", std::string()) == "POST" && row.value("path", std::string()) == "source/build") {
			build_route = row.value("access", std::string()) == "session" &&
			              row.value("permissions", nlohmann::json::array()) == nlohmann::json::array({"deploy.run"});
		}
		if (row.value("method", std::string()) == "POST" && row.value("path", std::string()) == "jobs/{id}/cancel") {
			cancel_route = row.value("access", std::string()) == "session" &&
			               row.value("permissions", nlohmann::json::array()) == nlohmann::json::array({"deploy.run"});
		}
	}
	if (!route || !branches_route || !branch_select_route || !build_route || !cancel_route) return 1;
	const auto root = fs::temp_directory_path() /
		("hs_source_status_" + std::to_string(std::random_device{}()));
	std::error_code ec;
	fs::create_directories(root, ec);
	if (ec) return 1;
	struct Cleanup {
		fs::path path;
		~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
	} cleanup{root};

	git::Repo repo(root.string());
	std::string error;
	if (!repo.Init(error) || repo.WorkingTree().available) return 1;
	hs::quests::ScriptStore::Folder folder;
	folder.scripts["global/global_player.lua"] = "-- source status fixture\n";
	if (!repo.CommitFolder(folder, git::CommitFor({git::SetRef{1, "source status", 1}})).ok) return 1;

	const auto clean = repo.WorkingTree();
	if (!clean.available || clean.detached || clean.dirty || clean.branch != "main" || clean.sha.size() != 40) return 1;
	const auto monitor = root / "fsmonitor-probe";
	const auto marker = root / "fsmonitor-ran";
	{
		std::ofstream script(monitor);
		script << "#!/bin/sh\ntouch '" << marker.string() << "'\n";
		if (!script) return 1;
	}
	fs::permissions(monitor, fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
	if (!git::Run(root.string(), {"config", "core.fsmonitor", monitor.string()}).ok() ||
	    !repo.WorkingTree().available || fs::exists(marker)) return 1;
	{
		std::ofstream tracked(root / "global/global_player.lua", std::ios::app);
		tracked << "-- modified\n";
		std::ofstream untracked(root / "untracked.lua");
		untracked << "-- untracked\n";
		if (!tracked || !untracked) return 1;
	}
	if (!repo.WorkingTree().dirty) return 1;
	if (!git::Run(root.string(), {"checkout", "--detach", "HEAD"}).ok()) return 1;
	const auto detached = repo.WorkingTree();
	if (!detached.available || !detached.detached || !detached.dirty || detached.sha != clean.sha) return 1;
	if (git::Repo((root / "missing").string()).WorkingTree().available) return 1;

	std::cout << "source status, read-only process config and deploy.read route checks passed\n";
	return 0;
}
