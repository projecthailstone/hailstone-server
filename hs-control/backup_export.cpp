#include "hs-control/backup_export.h"

#include <chrono>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#include <vector>

#ifndef _WINDOWS
#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace hs::control {
namespace {
namespace fs = std::filesystem;
constexpr size_t kChunkBytes = 1u << 20;

std::string RandomSuffix()
{
	std::random_device random;
	static constexpr char digits[] = "0123456789abcdef";
	std::string out(16, '0');
	for (auto& c : out) c = digits[random() & 15];
	return out;
}

std::string Extension(const fs::path& path)
{
	const auto name = path.filename().string();
	if (name.ends_with(".tar.gz")) return ".tar.gz";
	if (name.ends_with(".zip")) return ".zip";
	if (name.ends_with(".sql")) return ".sql";
	return {};
}

} // namespace

BackupExport::BackupExport(Jobs& jobs, std::string server_dir, std::string world_for_tests)
	: m_jobs(jobs), m_server_dir(std::move(server_dir)), m_world_for_tests(std::move(world_for_tests)),
	  m_worker([this] { WorkerLoop(); })
{
}

BackupExport::~BackupExport()
{
	{
		std::lock_guard lock(m_mutex);
		m_stopping = true;
		m_cancel = true;
	}
	m_cv.notify_one();
	m_worker.join();

	std::map<uint64_t, Artifact> artifacts;
	{
		std::lock_guard lock(m_mutex);
		artifacts.swap(m_artifacts);
	}
	for (const auto& [id, artifact] : artifacts) {
		(void) id;
		std::error_code ec;
		fs::remove_all(artifact.directory, ec);
	}
}

uint64_t BackupExport::Start(uint32_t owner_id, const std::string& owner_name,
	const BackupExportRequest& request, std::string& error)
{
	if (!owner_id || owner_name.empty()) {
		error = "an authenticated operator is required";
		return 0;
	}
	if (request.source != "database" && request.source != "quests" && request.source != "maps") {
		error = "source must be database, quests or maps";
		return 0;
	}
	if (request.source != "database" && (request.all_tables || request.content || request.player || request.bots ||
	    request.state || request.system || request.login)) {
		error = "table categories apply only to database exports";
		return 0;
	}
	if (request.source == "database" && !request.all_tables && !request.content && !request.player && !request.bots &&
	    !request.state && !request.system && !request.login) {
		error = "select all tables or at least one table category";
		return 0;
	}
	uint64_t id = 0;
	{
		std::lock_guard lock(m_mutex);
		if (m_stopping) {
			error = "export service is stopping";
			return 0;
		}
		if (m_job) {
			error = "another database export is running";
			return 0;
		}
		nlohmann::json body{{"source", request.source}, {"all_tables", request.all_tables}, {"content", request.content}, {"player", request.player},
			{"bots", request.bots}, {"state", request.state}, {"system", request.system}, {"login", request.login},
			{"compress", request.compress}};
		const auto kind = request.source == "database" ? "database_export" : request.source + "_archive";
		m_job = m_jobs.Create(kind, owner_id, owner_name, std::move(body));
		id = m_job;
		m_owner = owner_id;
		m_request = request;
		m_cancel = false;
	}
	m_cv.notify_one();
	return id;
}

uint64_t BackupExport::StartArchive(uint32_t owner_id, const std::string& owner_name, const std::string& source,
	std::string& error)
{
	BackupExportRequest request;
	request.source = source;
	return Start(owner_id, owner_name, request, error);
}

bool BackupExport::Cancel(uint64_t job_id, uint32_t owner_id)
{
	std::lock_guard lock(m_mutex);
	if (!m_job || m_job != job_id || m_owner != owner_id || m_stopping) return false;
	m_cancel = true;
	m_cv.notify_one();
	return true;
}

BackupExportChunk BackupExport::ReadChunk(uint64_t job_id, uint64_t offset, uint32_t caller_id, bool audit_read)
{
	BackupExportChunk out;
	const auto job = m_jobs.Get(job_id);
	if (!job || !Jobs::MayRead(*job, caller_id, audit_read)) return out;
	if (job->state != JobState::Passed) {
		out.status = 409;
		out.error = "database export is not ready";
		return out;
	}
	Artifact artifact;
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_artifacts.find(job_id);
		if (it == m_artifacts.end() || it->second.owner_id != job->owner_id) return out;
		artifact = it->second;
	}
	if (offset > artifact.size) {
		out.status = 416;
		out.error = "offset is past the end of the export";
		return out;
	}
	std::error_code ec;
	const auto status = fs::symlink_status(artifact.path, ec);
	const auto current_size = ec || !fs::is_regular_file(status) || fs::is_symlink(status) ? 0 : fs::file_size(artifact.path, ec);
	if (ec || current_size != artifact.size) {
		out.status = 410;
		out.error = "database export file is no longer available";
		return out;
	}
	std::ifstream file(artifact.path, std::ios::binary);
	if (!file) {
		out.status = 410;
		out.error = "database export file is no longer available";
		return out;
	}
	file.seekg(static_cast<std::streamoff>(offset));
	const auto amount = static_cast<size_t>(std::min<uint64_t>(kChunkBytes, artifact.size - offset));
	out.body.resize(amount);
	file.read(out.body.data(), static_cast<std::streamsize>(amount));
	if (static_cast<size_t>(file.gcount()) != amount) {
		out.status = 500;
		out.error = "database export read failed";
		out.body.clear();
		return out;
	}
	out.ok = true;
	out.status = 200;
	out.size = artifact.size;
	out.next = offset + amount;
	const auto label = artifact.source == "database" ? "database-export" : artifact.source + "-archive";
	out.filename = "hailstone-" + label + "-" + std::to_string(job_id) + artifact.extension;
	return out;
}

void BackupExport::WorkerLoop()
{
	for (;;) {
		uint64_t id = 0;
		uint32_t owner_id = 0;
		BackupExportRequest request;
		std::vector<std::string> expired;
		bool stopping = false;
		{
			std::unique_lock lock(m_mutex);
			m_cv.wait_for(lock, std::chrono::minutes(1), [this] { return m_stopping || m_job != 0; });
			const auto now = std::chrono::steady_clock::now();
			for (auto it = m_artifacts.begin(); it != m_artifacts.end();) {
				if (it->second.expires_at <= now) {
					expired.push_back(it->second.directory);
					it = m_artifacts.erase(it);
				}
				else ++it;
			}
			stopping = m_stopping && !m_job;
			if (stopping) {
				lock.unlock();
				for (const auto& path : expired) {
					std::error_code ec;
					fs::remove_all(path, ec);
				}
				break;
			}
			if (!m_job) {
				lock.unlock();
				for (const auto& path : expired) {
					std::error_code ec;
					fs::remove_all(path, ec);
				}
				continue;
			}
			id = m_job;
			owner_id = m_owner;
			request = m_request;
		}
		for (const auto& path : expired) {
			std::error_code ec;
			fs::remove_all(path, ec);
		}
		m_jobs.Start(id);
		try {
			Execute(id, owner_id, request);
		}
		catch (const std::exception&) {
			CancelChild();
			std::string directory;
			{
				std::lock_guard lock(m_mutex);
				if (auto it = m_artifacts.find(id); it != m_artifacts.end()) {
					directory = it->second.directory;
					m_artifacts.erase(it);
				}
			}
			if (!directory.empty()) {
				std::error_code ec;
				fs::remove_all(directory, ec);
			}
			m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "database export failed unexpectedly"}});
		}
		{
			std::lock_guard lock(m_mutex);
			m_job = 0;
			m_owner = 0;
			m_cancel = false;
			stopping = m_stopping;
		}
		if (stopping) break;
	}
}

void BackupExport::Execute(uint64_t id, uint32_t owner_id, BackupExportRequest request)
{
#ifdef _WINDOWS
	(void) owner_id;
	(void) request;
	m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "database exports are not supported on this platform"}});
#else
	namespace fs = std::filesystem;
	{
		std::lock_guard lock(m_mutex);
		if (m_cancel || m_stopping) {
			m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "database export cancelled"}, {"cancelled", true}});
			return;
		}
	}
	std::error_code ec;
	const fs::path server = fs::canonical(m_server_dir, ec);
	if (ec || !fs::is_directory(server)) {
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "server directory is unavailable"}});
		return;
	}
	const fs::path world = m_world_for_tests.empty() ? server / "bin" / "world" : fs::path(m_world_for_tests);
	const fs::path executable = request.source == "database" ? world : fs::path("/usr/bin/tar");
	if (!fs::is_regular_file(executable, ec) || ec) {
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", request.source == "database" ?
			"world executable is unavailable" : "archive utility is unavailable"}});
		return;
	}
	if (request.source != "database") {
		const fs::path source_path = server / request.source;
		const auto source_status = fs::symlink_status(source_path, ec);
		if (ec || !fs::is_directory(source_status) || fs::is_symlink(source_status)) {
			m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "requested archive directory is unavailable"}});
			return;
		}
	}
	const fs::path root = server / "state" / "hs-control" / "backup-exports";
	for (const auto& candidate : {server / "state", server / "state" / "hs-control", root}) {
		const auto status = fs::symlink_status(candidate, ec);
		if ((!ec && fs::is_symlink(status)) || (ec && ec != std::errc::no_such_file_or_directory)) {
			m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "export path contains a symbolic link"}});
			return;
		}
		ec.clear();
	}
	fs::create_directories(root, ec);
	if (ec) {
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "cannot create private export directory"}});
		return;
	}
	const fs::path canonical_root = fs::canonical(root, ec);
	const auto relative_root = canonical_root.lexically_relative(server);
	if (ec || relative_root.empty() || *relative_root.begin() == ".." ||
	    fs::is_symlink(fs::symlink_status(root, ec)) || ec) {
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "export directory resolves outside the server"}});
		return;
	}
	fs::permissions(root, fs::perms::owner_all, fs::perm_options::replace, ec);
	if (ec) {
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "cannot secure export directory"}});
		return;
	}
	const fs::path directory = root / (std::to_string(id) + "-" + RandomSuffix());
	if (!fs::create_directory(directory, ec) || ec) {
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "cannot create private export workspace"}});
		return;
	}
	fs::permissions(directory, fs::perms::owner_all, fs::perm_options::replace, ec);
	if (ec) {
		fs::remove(directory, ec);
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "cannot secure export workspace"}});
		return;
	}
	{
		std::lock_guard lock(m_mutex);
		m_artifacts[id] = Artifact{directory.string(), {}, {}, owner_id, 0, {}, request.source};
	}

	std::vector<std::string> args;
	if (request.source == "database") {
		args = {world.string(), "database:dump", "--dump-path=" + directory.string() + "/"};
		if (request.all_tables) args.emplace_back("--all");
		else {
			if (request.content) args.emplace_back("--content-tables");
			if (request.player) args.emplace_back("--player-tables");
			if (request.bots) args.emplace_back("--bot-tables");
			if (request.state) args.emplace_back("--state-tables");
			if (request.system) args.emplace_back("--system-tables");
			if (request.login) args.emplace_back("--login-tables");
		}
		if (request.compress) args.emplace_back("--compress");
	}
	else {
		const auto output = directory / (request.source + ".tar.gz");
		args = {executable.string(), "-czf", output.string()};
		if (request.source == "quests") args.emplace_back("--exclude=quests/.git");
		args.emplace_back("-C");
		args.push_back(server.string());
		args.push_back(request.source);
	}
	std::vector<char*> argv;
	argv.reserve(args.size() + 1);
	for (auto& arg : args) argv.push_back(arg.data());
	argv.push_back(nullptr);

	posix_spawn_file_actions_t actions;
	int rc = posix_spawn_file_actions_init(&actions);
	if (rc != 0) {
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "could not initialize the export process"}});
		return;
	}
	if (rc == 0) rc = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
	if (rc == 0) rc = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	if (rc == 0) rc = posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
#if defined(__GLIBC__)
	if (rc == 0) rc = posix_spawn_file_actions_addchdir_np(&actions, server.c_str());
#else
	if (rc == 0) rc = ENOTSUP;
#endif
	if (rc != 0) {
		posix_spawn_file_actions_destroy(&actions);
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "could not configure the export process"}});
		return;
	}
	posix_spawnattr_t attr;
	rc = posix_spawnattr_init(&attr);
	if (rc != 0) {
		posix_spawn_file_actions_destroy(&actions);
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "could not initialize the export process group"}});
		return;
	}
	if (rc == 0) rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
	if (rc == 0) rc = posix_spawnattr_setpgroup(&attr, 0);
	if (rc != 0) {
		posix_spawnattr_destroy(&attr);
		posix_spawn_file_actions_destroy(&actions);
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "could not configure the export process group"}});
		return;
	}
	pid_t pid = -1;
	rc = posix_spawn(&pid, executable.c_str(), &actions, &attr, argv.data(), environ);
	posix_spawnattr_destroy(&attr);
	posix_spawn_file_actions_destroy(&actions);
	if (rc != 0) {
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "could not start the world export command"}});
		return;
	}
	{
		std::lock_guard lock(m_mutex);
		m_child_pid = static_cast<int>(pid);
		m_child_pgid = static_cast<int>(pid);
	}
	int status = 0;
	bool cancelled = false;
	for (;;) {
		{
			std::lock_guard lock(m_mutex);
			cancelled = m_cancel || m_stopping;
		}
		if (cancelled) break;
		const auto waited = ::waitpid(pid, &status, WNOHANG);
		if (waited == pid) break;
		if (waited < 0 && errno != EINTR) {
			cancelled = true;
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	if (cancelled) {
		CancelChild();
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
			m_child_pid = -1;
			m_child_pgid = -1;
		}
		m_jobs.Finish(id, JobState::Error, nlohmann::json{{"error", "database export cancelled"}, {"cancelled", true}});
		return;
	}
	{
		std::lock_guard lock(m_mutex);
		m_child_pid = -1;
		m_child_pgid = -1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "database dump command failed"}});
		return;
	}
	fs::path artifact_path;
	std::error_code iter_error;
	for (const auto& entry : fs::directory_iterator(directory, iter_error)) {
		const auto entry_status = entry.symlink_status(iter_error);
		if (iter_error || !fs::is_regular_file(entry_status) || fs::is_symlink(entry_status) || !artifact_path.empty()) {
			iter_error = std::make_error_code(std::errc::invalid_argument);
			break;
		}
		artifact_path = entry.path();
	}
	const auto extension = Extension(artifact_path);
	const auto file_size = artifact_path.empty() || iter_error ? 0 : fs::file_size(artifact_path, iter_error);
	if (!iter_error) {
		fs::permissions(artifact_path, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, iter_error);
	}
	if (iter_error || extension.empty() || !file_size) {
		fs::remove_all(directory, ec);
		{
			std::lock_guard lock(m_mutex);
			m_artifacts.erase(id);
		}
		m_jobs.Finish(id, JobState::Failed, nlohmann::json{{"error", "database dump produced no usable artifact"}});
		return;
	}
	{
		std::lock_guard lock(m_mutex);
		m_artifacts[id] = Artifact{directory.string(), artifact_path.string(), extension, owner_id, file_size,
			std::chrono::steady_clock::now() + std::chrono::hours(1), request.source};
	}
	const auto label = request.source == "database" ? "database-export" : request.source + "-archive";
	m_jobs.Finish(id, JobState::Passed,
		nlohmann::json{{"ready", true}, {"filename", "hailstone-" + label + "-" + std::to_string(id) + extension}, {"bytes", file_size}});
#endif
}

void BackupExport::CancelChild()
{
#ifndef _WINDOWS
	int child_pid = -1, child_pgid = -1;
	{
		std::lock_guard lock(m_mutex);
		child_pid = m_child_pid;
		child_pgid = m_child_pgid;
	}
	if (child_pid <= 0 || child_pgid <= 0) return;
	::kill(-child_pgid, SIGTERM);
	int status = 0;
	bool reaped = false;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (std::chrono::steady_clock::now() < deadline) {
		if (!reaped) {
			const auto waited = ::waitpid(child_pid, &status, WNOHANG);
			if (waited == child_pid || (waited < 0 && errno == ECHILD)) reaped = true;
			else if (waited < 0 && errno != EINTR) break;
		}
		if (reaped && ::kill(-child_pgid, 0) != 0 && errno == ESRCH) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	if (::kill(-child_pgid, 0) == 0) ::kill(-child_pgid, SIGKILL);
	if (!reaped) while (::waitpid(child_pid, &status, 0) < 0 && errno == EINTR) {}
#endif
}

} // namespace hs::control
