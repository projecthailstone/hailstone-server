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
#include "hs-control/quests/git.h"

#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "common/strings.h"

#include "fmt/format.h"
#include "common/json/json.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string_view>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace hs::control::quests::git {

namespace fs = std::filesystem;

namespace {

std::string Trim(std::string s)
{
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
		s.pop_back();
	}
	return s;
}

// One line of text: control characters become spaces.
std::string OneLine(const std::string& s, size_t max)
{
	std::string out;
	for (char c : s) {
		const auto u = static_cast<unsigned char>(c);
		out += (u < 0x20 || u == 0x7f) ? ' ' : c;
	}
	if (out.size() > max) {
		out.resize(max);
	}
	return Trim(out);
}

bool IsHex(const std::string& s)
{
	return !s.empty() && s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

fs::path Normal(const std::string& p)
{
	std::error_code ec;
	auto abs = fs::absolute(fs::path(p), ec);
	if (ec) {
		abs = fs::path(p);
	}
	auto canon = fs::weakly_canonical(abs, ec);
	auto out   = (ec ? abs : canon).lexically_normal();
	if (!out.has_filename() && out.has_parent_path() && out != out.root_path()) {
		out = out.parent_path(); // "a/b/" -> "a/b"
	}
	return out;
}

// Whether `inner` is `outer` or below it, by path components.
bool Within(const fs::path& inner, const fs::path& outer)
{
	auto i = inner.begin();
	for (auto o = outer.begin(); o != outer.end(); ++o, ++i) {
		if (o->empty()) {
			continue;
		}
		if (i == inner.end() || *i != *o) {
			return false;
		}
	}
	return true;
}

std::string SetLine(const SetRef& s)
{
	return fmt::format("change set #{}: {} (content version {})", s.id, OneLine(s.title, 200), s.version);
}

} // namespace

std::string RunResult::What() const
{
	if (!spawn_error.empty()) {
		return "git could not be started: " + spawn_error;
	}
	if (timed_out) {
		return "git took too long and was stopped";
	}
	if (truncated) {
		return "git's output was too large";
	}
	auto e = Trim(err);
	if (e.size() > 400) {
		e = e.substr(0, 400) + "...";
	}
	return fmt::format("git exited with {}{}{}", exit, e.empty() ? "" : ": ", e);
}

RunResult Run(const std::string& dir, const std::vector<std::string>& args, int timeout_ms, size_t max_output)
{
	RunResult r;
#ifdef _WIN32
	r.spawn_error = "not supported on Windows";
	return r;
#else
	// hooks off, no signing, no pager or colour, paths as they are; the folder given with -C
	std::vector<std::string> argv_s{
		"git", "-C", dir, "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgsign=false", "-c", "core.quotepath=false",
		"-c", "color.ui=false", "-c", "core.pager=cat",
	};
	argv_s.insert(argv_s.end(), args.begin(), args.end());
	std::vector<char*> argv;
	for (auto& a : argv_s) {
		argv.push_back(a.data());
	}
	argv.push_back(nullptr);

	// the environment without inherited GIT_* (GIT_DIR, GIT_WORK_TREE... would point git elsewhere), plus ours
	std::vector<std::string> env_s;
	for (char** e = environ; e && *e; ++e) {
		const std::string v = *e;
		if (v.rfind("GIT_", 0) == 0 || v.rfind("LC_ALL=", 0) == 0) {
			continue;
		}
		env_s.push_back(v);
	}
	env_s.emplace_back("GIT_TERMINAL_PROMPT=0");
	env_s.emplace_back("GIT_OPTIONAL_LOCKS=0");
	env_s.emplace_back(std::string("GIT_COMMITTER_NAME=") + kCommitterName);
	env_s.emplace_back(std::string("GIT_COMMITTER_EMAIL=") + kCommitterEmail);
	env_s.emplace_back("LC_ALL=C");
	std::vector<char*> envp;
	for (auto& e : env_s) {
		envp.push_back(e.data());
	}
	envp.push_back(nullptr);

	int out_pipe[2] = {-1, -1};
	int err_pipe[2] = {-1, -1};
	if (pipe2(out_pipe, O_CLOEXEC) != 0 || pipe2(err_pipe, O_CLOEXEC) != 0) {
		r.spawn_error = std::strerror(errno);
		for (int fd : {out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) {
			if (fd >= 0) {
				close(fd);
			}
		}
		return r;
	}
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&fa, out_pipe[1], 1);
	posix_spawn_file_actions_adddup2(&fa, err_pipe[1], 2);
	pid_t      pid = 0;
	const int  rc  = posix_spawnp(&pid, "git", &fa, nullptr, argv.data(), envp.data());
	posix_spawn_file_actions_destroy(&fa);
	close(out_pipe[1]);
	close(err_pipe[1]);
	if (rc != 0) {
		r.spawn_error = std::strerror(rc);
		close(out_pipe[0]);
		close(err_pipe[0]);
		return r;
	}

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	pollfd     fds[2]   = {{out_pipe[0], POLLIN, 0}, {err_pipe[0], POLLIN, 0}};
	int        open_fds = 2;
	bool       killed   = false;
	char       buf[65536];
	while (open_fds > 0) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		if (left <= 0) {
			r.timed_out = true;
			break;
		}
		const int n = poll(fds, 2, static_cast<int>(std::min<long long>(left, 1000)));
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		for (int i = 0; i < 2; ++i) {
			if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) {
				continue;
			}
			const auto got = read(fds[i].fd, buf, sizeof(buf));
			if (got <= 0) {
				if (got < 0 && errno == EINTR) {
					continue;
				}
				close(fds[i].fd);
				fds[i].fd = -1;
				--open_fds;
				continue;
			}
			auto& sink = i == 0 ? r.out : r.err;
			if (sink.size() + static_cast<size_t>(got) > (i == 0 ? max_output : size_t(65536))) {
				if (i == 0) {
					r.truncated = true;
				}
				continue; // drop the rest (stderr is only for messages)
			}
			sink.append(buf, static_cast<size_t>(got));
		}
		if (r.truncated) {
			break;
		}
	}
	if (r.timed_out || r.truncated) {
		kill(pid, SIGKILL);
		killed = true;
	}
	for (auto& f : fds) {
		if (f.fd >= 0) {
			close(f.fd);
		}
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	r.exit = !killed && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	return r;
#endif
}

// ---- Pure parts ----

std::string Author(const std::string& name, uint32_t id)
{
	std::string clean;
	for (char c : name) {
		const auto u = static_cast<unsigned char>(c);
		if (u < 0x20 || u == 0x7f || c == '<' || c == '>') {
			continue;
		}
		clean += c;
	}
	clean = Trim(clean);
	while (!clean.empty() && clean.front() == ' ') {
		clean.erase(clean.begin());
	}
	if (clean.empty()) {
		clean = fmt::format("admin-{}", id);
	}
	return fmt::format("{} <admin-{}@hs-control>", clean, id);
}

CommitInfo CommitFor(const std::vector<SetRef>& sets)
{
	CommitInfo c;
	if (sets.empty()) {
		c.author  = fmt::format("{} <{}>", kCommitterName, kCommitterEmail);
		c.message = "import: quest_scripts changed outside hs-control publishes\n\n"
		            "The export of the content database differed from the last commit (a quests:import, or the table\n"
		            "edited by hand).";
		return c;
	}
	const auto& s = sets.back();
	c.author      = Author(s.created_by, s.created_by_id);
	c.message     = fmt::format("change set #{}: {}\n\nContent version {}", s.id, OneLine(s.title, 200), s.version);
	if (!s.published_by.empty()) {
		c.message += fmt::format("\nPublished by {}", OneLine(s.published_by, 64));
		if (!s.reviewed_by.empty()) {
			c.message += fmt::format(", approved by {}", OneLine(s.reviewed_by, 64));
		}
	}
	if (sets.size() > 1) {
		c.message += "\n\nAlso in this commit (published earlier, not committed until now):";
		const size_t shown = std::min<size_t>(sets.size() - 1, 50);
		for (size_t i = 0; i < shown; ++i) {
			c.message += "\n" + SetLine(sets[i]);
		}
		if (sets.size() - 1 > shown) {
			c.message += fmt::format("\n... and {} more", sets.size() - 1 - shown);
		}
	}
	return c;
}

CommitInfo InitialCommit(size_t sets)
{
	CommitInfo c;
	c.author  = fmt::format("{} <{}>", kCommitterName, kCommitterEmail);
	c.message = "Initial export of quest_scripts";
	if (sets) {
		c.message += fmt::format("\n\nIt holds the scripts of {} change set{} published before the repository.", sets,
			sets == 1 ? "" : "s");
	}
	return c;
}

CommitInfo AdoptCommit(size_t sets)
{
	CommitInfo c;
	c.author  = fmt::format("{} <{}>", kCommitterName, kCommitterEmail);
	c.message = "hs-control adopts this repository: export of quest_scripts\n\n"
	            "From here on hs-control commits the quests export after each publish holding scripts.";
	if (sets) {
		c.message += fmt::format("\nIt holds the scripts of {} change set{} published before the adoption.", sets,
			sets == 1 ? "" : "s");
	}
	return c;
}

namespace {
std::string IdList(const std::vector<uint64_t>& ids)
{
	std::string in;
	for (auto id : ids) {
		in += (in.empty() ? "" : ",") + std::to_string(id);
	}
	return in.empty() ? "0" : in;
}
} // namespace

std::string WaitingSetsQuery()
{
	return "SELECT s.id, s.title, IFNULL(s.content_version, 0), s.created_by, s.created_by_id, IFNULL(s.published_by, ''), "
	       "IFNULL(s.reviewed_by, '') FROM hs_change_sets s WHERE s.state = 'published' AND s.git_commit IS NULL AND "
	       "EXISTS (SELECT 1 FROM hs_change_set_rows r WHERE r.changeset_id = s.id AND r.table_name = 'quest_scripts') "
	       "ORDER BY s.id";
}

std::string SetPathsQuery(const std::vector<uint64_t>& ids)
{
	return fmt::format(
		"SELECT DISTINCT row_key FROM hs_change_set_rows WHERE table_name = 'quest_scripts' AND changeset_id IN ({})",
		IdList(ids)
	);
}

std::string RecordQuery(const std::vector<uint64_t>& ids, const std::string& sha)
{
	// sha is 40 hex digits (checked by the caller): no quoting needed
	return fmt::format(
		"UPDATE hs_change_sets SET git_commit = '{}' WHERE git_commit IS NULL AND id IN ({})", sha, IdList(ids)
	);
}

std::optional<std::string> PathOfRowKey(const std::string& row_key)
{
	const auto j = nlohmann::json::parse(row_key, nullptr, false);
	if (j.is_discarded() || !j.is_object() || j.size() != 1 || !j.contains("path") || !j["path"].is_string()) {
		return std::nullopt;
	}
	auto p = j["path"].get<std::string>();
	if (!ValidPath(p)) {
		return std::nullopt;
	}
	return p;
}

std::vector<std::string> LogFormatArgs()
{
	return {"log", "--no-color", "--format=%H%x00%an%x00%aI%x00%s"};
}

std::vector<LogEntry> ParseLog(const std::string& out)
{
	std::vector<LogEntry> entries;
	size_t                start = 0;
	while (start < out.size()) {
		auto end = out.find('\n', start);
		if (end == std::string::npos) {
			end = out.size();
		}
		const std::string line = out.substr(start, end - start);
		start                  = end + 1;
		std::vector<std::string> f;
		size_t                   p = 0;
		while (f.size() < 3) {
			const auto z = line.find('\0', p);
			if (z == std::string::npos) {
				break;
			}
			f.push_back(line.substr(p, z - p));
			p = z + 1;
		}
		if (f.size() != 3 || f[0].size() != 40 || !IsHex(f[0])) {
			continue;
		}
		LogEntry e;
		e.sha     = f[0];
		e.author  = f[1];
		e.date    = f[2];
		e.subject = line.substr(p);
		static const std::string kPrefix = "change set #";
		if (e.subject.rfind(kPrefix, 0) == 0) {
			const auto digits_end = e.subject.find_first_not_of("0123456789", kPrefix.size());
			if (digits_end != std::string::npos && digits_end > kPrefix.size() && digits_end - kPrefix.size() <= 19 &&
				e.subject[digits_end] == ':') {
				e.changeset = Strings::ToUnsignedBigInt(e.subject.substr(kPrefix.size(), digits_end - kPrefix.size()));
			}
		}
		entries.push_back(std::move(e));
	}
	return entries;
}

bool ValidSha(const std::string& sha)
{
	return sha.size() >= 4 && sha.size() <= 40 && IsHex(sha);
}

bool ValidPath(const std::string& path)
{
	return path.size() <= 255 && !path.empty() && path[0] != '-' && hs::quests::ScriptStore::SafeKey(path);
}

std::string LayoutProblem(const std::string& quests_dir, const std::string& content_dir)
{
	if (content_dir.empty()) {
		return "";
	}
	const auto q = Normal(quests_dir);
	const auto c = Normal(content_dir);
	if (q == c) {
		return fmt::format("the content export folder [{}] is the quests folder: they must be two repositories", c.string());
	}
	if (Within(c, q)) {
		return fmt::format(
			"the content export folder [{}] is inside the quests folder [{}]: the quests export would delete it; "
			"put it beside the quests folder (content.export_dir in hailstorm.json)", c.string(), q.string()
		);
	}
	if (Within(q, c)) {
		return fmt::format(
			"the quests folder [{}] is inside the content export folder [{}]: they must be two repositories side by side",
			q.string(), c.string()
		);
	}
	return "";
}

std::string DefaultContentDir(const std::string& quests_dir)
{
	auto q = fs::path(quests_dir).lexically_normal();
	if (!q.has_filename() && q.has_parent_path()) {
		q = q.parent_path();
	}
	return (q.parent_path() / "content").string();
}

// ---- The repository ----

Repo::Repo(std::string dir, std::string disabled_reason) : m_dir(std::move(dir)), m_disabled(std::move(disabled_reason)) {}

bool Repo::IsRepository() const
{
	std::error_code ec;
	if (!fs::is_directory(m_dir, ec)) {
		return false;
	}
	// the folder itself must be the top of a work tree: never commit into an enclosing repository
	const auto r = Run(m_dir, {"rev-parse", "--show-toplevel"}, 15000, 4096);
	if (!r.ok()) {
		return false;
	}
	return Normal(Trim(r.out)) == Normal(m_dir);
}

bool Repo::Adopted() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return AdoptedLocked();
}

bool Repo::AdoptedLocked() const
{
	if (!IsRepository()) {
		return false;
	}
	const auto r = Run(m_dir, {"config", "--local", "--get", kAdoptKey}, 15000, 4096);
	return r.ok() && Trim(r.out) == "true";
}

bool Repo::Init(std::string& error)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return InitLocked(error);
}

bool Repo::InitLocked(std::string& error)
{
	if (!m_disabled.empty()) {
		error = m_disabled;
		return false;
	}
	if (IsRepository()) {
		return true;
	}
	std::error_code ec;
	fs::create_directories(m_dir, ec);
	const auto r = Run(m_dir, {"init", "-q", "-b", "main"});
	if (!r.ok()) {
		error = r.What();
		return false;
	}
	return IsRepository();
}

std::string Repo::Head() const
{
	const auto r = Run(m_dir, {"rev-parse", "--verify", "-q", "HEAD"}, 15000, 4096);
	return r.ok() ? Trim(r.out) : std::string();
}

WorkingTreeStatus Repo::WorkingTree() const
{
	WorkingTreeStatus status;
	if (!IsRepository()) return status;

	const auto head = Run(m_dir, {"rev-parse", "--verify", "HEAD"}, 5000, 128);
	if (!head.ok()) return status;
	const auto sha = Trim(head.out);
	if (sha.size() != 40 || sha.find_first_not_of("0123456789abcdef") != std::string::npos) return status;

	const auto branch = Run(m_dir, {"symbolic-ref", "--quiet", "HEAD"}, 5000, 512);
	if (branch.ok()) {
		const auto ref = Trim(branch.out);
		constexpr std::string_view prefix = "refs/heads/";
		if (ref.rfind(prefix, 0) != 0) return status;
		status.branch = ref.substr(prefix.size());
		if (status.branch.empty() || status.branch.size() > 255 ||
		    status.branch.find_first_of("\r\n\0", 0, 3) != std::string::npos) return {};
	} else if (branch.exit == 1 && branch.spawn_error.empty() && !branch.timed_out && !branch.truncated) {
		status.detached = true;
	} else {
		return status;
	}

	const auto dirty = Run(m_dir, {"-c", "core.fsmonitor=false", "status", "--porcelain=v1", "--untracked-files=normal"},
	                       10000, 1u << 20);
	if (!dirty.ok()) return {};
	status.sha = sha;
	status.dirty = !dirty.out.empty();
	status.available = true;
	return status;
}

CommitResult Repo::CommitLocked(const CommitInfo& info, bool allow_empty)
{
	CommitResult c;
	const auto   r = Run(m_dir, {"add", "-A", "--", "."});
	if (!r.ok()) {
		c.error = "git add: " + r.What();
		return c;
	}
	return CommitStaged(info, allow_empty);
}

// Commits the index as it is.
CommitResult Repo::CommitStaged(const CommitInfo& info, bool allow_empty)
{
	CommitResult c;
	auto         r = Run(m_dir, {"diff", "--cached", "--quiet"});
	if (r.exit != 0 && r.exit != 1) {
		c.error = "git diff: " + r.What();
		return c;
	}
	if (r.exit == 0 && !allow_empty) {
		c.ok      = true;
		c.nothing = true;
		c.sha     = Head();
		return c;
	}
	std::vector<std::string> args{"commit", "-q", "--no-verify", "--author=" + info.author, "-m", info.message};
	if (allow_empty) {
		args.insert(args.begin() + 1, "--allow-empty");
	}
	r = Run(m_dir, args);
	if (!r.ok()) {
		c.error = "git commit: " + r.What();
		return c;
	}
	c.sha = Head();
	c.ok  = !c.sha.empty();
	if (!c.ok) {
		c.error = "the commit made no HEAD";
	}
	return c;
}

CommitResult Repo::CommitFolder(const hs::quests::ScriptStore::Folder& folder, const CommitInfo& info)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	CommitResult                c;
	if (!m_disabled.empty()) {
		c.error = m_disabled;
		return c;
	}
	if (!IsRepository()) {
		c.error = fmt::format("[{}] is not a git repository (hs-control quests:git-init makes one)", m_dir);
		return c;
	}
	hs::quests::ScriptStore::Report report;
	if (!hs::quests::ScriptStore::WriteFolder(m_dir, folder, report, c.error)) {
		return c;
	}
	return CommitLocked(info, false);
}

ExportCommits Repo::CommitExport(const hs::quests::ScriptStore::Folder& folder, const std::set<std::string>& set_paths,
	const CommitInfo& import_info, const CommitInfo& sets_info, ExportMode mode)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	ExportCommits               e;
	if (!m_disabled.empty()) {
		e.error = m_disabled;
		return e;
	}
	if (mode == ExportMode::Initial && !InitLocked(e.error)) {
		e.error = "git init: " + e.error;
		return e;
	}
	if (!IsRepository()) {
		e.error = fmt::format("[{}] is not a git repository (hs-control quests:git-init makes one)", m_dir);
		return e;
	}
	if (mode == ExportMode::Normal && !AdoptedLocked()) {
		e.error = fmt::format(
			"[{}] is a git repository hs-control did not make: not written (hs-control quests:git-init --adopt lets it)",
			m_dir
		);
		return e;
	}
	if (mode != ExportMode::Normal) {
		const auto r = Run(m_dir, {"config", "--local", kAdoptKey, "true"});
		if (!r.ok()) {
			e.error = "git config: " + r.What();
			return e;
		}
	}

	hs::quests::ScriptStore::Report report;
	if (!hs::quests::ScriptStore::WriteFolder(m_dir, folder, report, e.error)) {
		e.error = "the export failed: " + e.error;
		return e;
	}
	if (mode != ExportMode::Normal) {
		e.sets = CommitLocked(sets_info, Head().empty()); // a new repository gets its first commit even if empty
		e.ok   = e.sets.ok;
		e.error = e.sets.error;
		return e;
	}

	// 1. what changed outside the waiting change sets: everything staged except their paths (back to HEAD's)
	const auto before = Head();
	auto       r      = Run(m_dir, {"add", "-A", "--", "."});
	if (!r.ok()) {
		e.error = "git add: " + r.What();
		return e;
	}
	if (!set_paths.empty()) {
		std::vector<std::string> chunk;
		auto unstage = [&]() {
			std::vector<std::string> args{"--literal-pathspecs", "reset", "-q", "--"};
			args.insert(args.end(), chunk.begin(), chunk.end());
			chunk.clear();
			return Run(m_dir, args);
		};
		for (const auto& p : set_paths) {
			chunk.push_back(p);
			if (chunk.size() == 200) {
				r = unstage();
				if (!r.ok()) {
					e.error = "git reset: " + r.What();
					return e;
				}
			}
		}
		if (!chunk.empty()) {
			r = unstage();
			if (!r.ok()) {
				e.error = "git reset: " + r.What();
				return e;
			}
		}
	}
	const auto imported = CommitStaged(import_info, false);
	if (!imported.ok) {
		e.error = imported.error;
		return e;
	}
	if (!imported.nothing) {
		e.import_sha = imported.sha;
	}
	// 2. the change sets' paths (and anything left)
	e.sets = CommitLocked(sets_info, false);
	if (e.sets.ok && e.sets.nothing && !e.import_sha.empty() && !set_paths.empty()) {
		e.sets.sha = before; // their paths were already committed: the commit before the import holds them as they are
	}
	e.ok    = e.sets.ok;
	e.error = e.sets.error;
	return e;
}

History Repo::HistoryOf(const std::string& path, uint32_t limit) const
{
	History h;
	if (!ValidPath(path)) {
		h.reason = "not a script path";
		return h;
	}
	if (!IsRepository()) {
		h.reason = fmt::format("the quests folder is not a git repository (hs-control quests:git-init makes one)");
		return h;
	}
	h.repository = true;
	auto args    = LogFormatArgs();
	args.push_back(fmt::format("--max-count={}", std::clamp<uint32_t>(limit ? limit : 100, 1, 1000)));
	args.emplace_back("--");
	args.push_back(path);
	const auto r = Run(m_dir, args);
	if (!r.ok()) {
		// an empty repository has no HEAD: no history yet
		if (Head().empty()) {
			return h;
		}
		h.reason = r.What();
		return h;
	}
	h.entries = ParseLog(r.out);
	return h;
}

Version Repo::At(const std::string& sha, const std::string& path) const
{
	Version v;
	if (!ValidSha(sha) || !ValidPath(path)) {
		v.error = "a commit id (hex) and a script path are needed";
		return v;
	}
	if (!IsRepository()) {
		v.error = "the quests folder is not a git repository";
		return v;
	}
	auto args = LogFormatArgs();
	args.emplace_back("--max-count=1");
	args.push_back(sha + "^{commit}");
	args.emplace_back("--");
	auto r = Run(m_dir, args, 15000, 1 << 16);
	auto e = r.ok() ? ParseLog(r.out) : std::vector<LogEntry>();
	if (e.empty()) {
		v.error = fmt::format("no commit {}", sha);
		return v;
	}
	v.found = true;
	v.entry = e.front();
	r       = Run(m_dir, {"show", "--no-color", v.entry.sha + ":" + path}, 30000, 8u << 20);
	if (r.ok()) {
		v.body = std::move(r.out);
	}
	r = Run(m_dir, {"show", "--no-color", "--format=", "--patch", v.entry.sha, "--", path}, 30000, 16u << 20);
	if (!r.ok()) {
		v.error = r.What();
		return v;
	}
	v.diff = std::move(r.out);
	return v;
}

// ---- With the content database ----

bool WaitingSets(Database& db, std::vector<SetRef>& out, std::string& error)
{
	out.clear();
	auto r = db.QueryDatabase(WaitingSetsQuery(), false);
	if (!r.Success()) {
		error = "hs_change_sets could not be read: " + r.ErrorMessage();
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		SetRef s;
		s.id            = Strings::ToUnsignedBigInt(row[0]);
		s.title         = row[1] ? row[1] : "";
		s.version       = Strings::ToUnsignedInt(row[2]);
		s.created_by    = row[3] ? row[3] : "";
		s.created_by_id = Strings::ToUnsignedInt(row[4] ? row[4] : "0");
		s.published_by  = row[5] ? row[5] : "";
		s.reviewed_by   = row[6] ? row[6] : "";
		out.push_back(std::move(s));
	}
	return true;
}

namespace {

bool SetPaths(Database& db, const std::vector<SetRef>& sets, std::set<std::string>& out, std::string& error)
{
	out.clear();
	if (sets.empty()) {
		return true;
	}
	std::vector<uint64_t> ids;
	for (const auto& s : sets) {
		ids.push_back(s.id);
	}
	auto r = db.QueryDatabase(SetPathsQuery(ids), false);
	if (!r.Success()) {
		error = "hs_change_set_rows could not be read: " + r.ErrorMessage();
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (auto p = PathOfRowKey(row[0] ? row[0] : "")) {
			out.insert(std::move(*p));
		}
	}
	return true;
}

} // namespace

ExportOutcome ExportWith(Repo& repo, const ExportSource& source, ExportMode mode)
{
	ExportOutcome o;
	if (!repo.Disabled().empty()) {
		o.skipped = true;
		o.message = repo.Disabled();
		return o;
	}
	if (mode == ExportMode::Normal && !repo.Adopted()) {
		o.skipped = true;
		o.message = repo.IsRepository()
			? fmt::format("[{}] is a git repository hs-control did not make: not exported (hs-control quests:git-init --adopt)",
				repo.Dir())
			: fmt::format("[{}] is not a git repository: not exported (hs-control quests:git-init makes one)", repo.Dir());
		return o;
	}
	if (mode == ExportMode::Adopt && !repo.IsRepository()) {
		o.message = fmt::format("[{}] is not a git repository: nothing to adopt", repo.Dir());
		return o;
	}

	Snapshot    snap;
	std::string error;
	if (!source.read(snap, error)) {
		o.message = "the export could not read the content database: " + error;
		return o;
	}
	const CommitInfo sets_info = mode == ExportMode::Initial ? InitialCommit(snap.sets.size())
	                           : mode == ExportMode::Adopt   ? AdoptCommit(snap.sets.size())
	                                                         : CommitFor(snap.sets);
	const auto c = repo.CommitExport(snap.folder, snap.set_paths, CommitFor({}), sets_info, mode);
	o.import_sha = c.import_sha;
	if (!c.ok) {
		o.message = c.error;
		if (!c.import_sha.empty()) {
			o.message += fmt::format(" (after the import commit {})", c.import_sha.substr(0, 12));
		}
		return o;
	}
	o.ok        = true;
	o.sha       = c.sets.sha;
	o.committed = !c.sets.nothing || !c.import_sha.empty();
	if (!snap.sets.empty() && c.sets.sha.size() == 40 && IsHex(c.sets.sha)) {
		std::vector<uint64_t> ids;
		for (const auto& s : snap.sets) {
			ids.push_back(s.id);
		}
		if (!source.record(ids, c.sets.sha, error)) {
			o.ok      = false;
			o.message = fmt::format("committed {} but git_commit could not be recorded: {}", c.sets.sha, error);
			return o;
		}
		o.sets = std::move(ids);
	}
	if (snap.sets.empty() && !c.import_sha.empty()) {
		o.message = fmt::format("committed {} as an import (changes made outside publishes)", c.import_sha.substr(0, 12));
		return o;
	}
	o.message = c.sets.nothing ? fmt::format("nothing to commit (HEAD {})", c.sets.sha.substr(0, 12))
	                           : fmt::format("committed {}", c.sets.sha.substr(0, 12));
	if (!snap.sets.empty()) {
		o.message += fmt::format(" for {} change set{}", snap.sets.size(), snap.sets.size() == 1 ? "" : "s");
	}
	if (!c.import_sha.empty()) {
		o.message += fmt::format(", after an import commit {} (changes made outside publishes)", c.import_sha.substr(0, 12));
	}
	return o;
}

ExportOutcome ExportWaiting(Database& db, Repo& repo, ExportMode mode)
{
	ExportOutcome o;
	if (!repo.Disabled().empty()) {
		o.skipped = true;
		o.message = repo.Disabled();
		return o;
	}
	auto lr = db.QueryDatabase(fmt::format("SELECT GET_LOCK('{}', 30)", kGitLock), false);
	if (!lr.Success() || lr.RowCount() != 1 || !lr.begin()[0] || Strings::ToInt(lr.begin()[0]) != 1) {
		o.message = "another export of the quests repository is running (lock hs_quests_git): not exported now";
		return o;
	}
	struct Release {
		Database& db;
		~Release() { db.QueryDatabase(fmt::format("SELECT RELEASE_LOCK('{}')", kGitLock), false); }
	} release{db};

	ExportSource source;
	// one snapshot: a publish commits its scripts and its state together, so it is in all three reads or in none
	source.read = [&db](Snapshot& snap, std::string& error) {
		return hs::quests::ScriptStore::ReadTable(db, snap.folder, error, [&](std::string& e) {
			return WaitingSets(db, snap.sets, e) && SetPaths(db, snap.sets, snap.set_paths, e);
		});
	};
	source.record = [&db](const std::vector<uint64_t>& ids, const std::string& sha, std::string& error) {
		auto u = db.QueryDatabase(RecordQuery(ids, sha), false);
		if (!u.Success()) {
			error = u.ErrorMessage();
			return false;
		}
		return true;
	};
	return ExportWith(repo, source, mode);
}

} // namespace hs::control::quests::git
