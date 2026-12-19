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
#include "hs-control/quests/test_runner.h"

#include "hs-control/quests/git.h"

#include "common/eqemu_logsys.h"
#include "common/quest_data_edit.h"
#include "common/quest_data_store.h"

#include "fmt/format.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#endif
extern char** environ;
#endif

namespace hs::control::quests::tests {

namespace fs = std::filesystem;

namespace {

bool EndsWith(const std::string& s, const std::string& suffix)
{
	return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string Tail(const std::string& s, size_t max)
{
	return s.size() <= max ? s : "..." + s.substr(s.size() - max);
}

std::string OneLine(std::string s)
{
	for (auto& c : s) {
		if (c == '\n' || c == '\r' || c == '\t') {
			c = ' ';
		}
	}
	return s;
}

json Field(const json& j, const char* name, json fallback)
{
	auto it = j.find(name);
	return it == j.end() || it->is_null() ? fallback : *it;
}

uint64_t Count(const json& j, const char* name)
{
	auto it = j.find(name);
	return it != j.end() && it->is_number_unsigned() ? it->get<uint64_t>()
		: (it != j.end() && it->is_number_integer() && it->get<int64_t>() > 0 ? static_cast<uint64_t>(it->get<int64_t>()) : 0);
}

} // namespace

// ---- Pure parts ----

bool TestablePath(const std::string& path)
{
	return git::ValidPath(path) && EndsWith(path, ".lua") && path.size() > 4;
}

std::string RecordedPath(const std::string& script)
{
	std::string base = script;
	if (EndsWith(base, ".lua")) {
		base.resize(base.size() - 4);
	}
	else if (EndsWith(base, ".pl")) {
		base.resize(base.size() - 3);
	}
	return ".tests/" + base + ".json";
}

Refusal DraftScripts(const std::vector<hs::content::changes::RowChange>& rows, uint64_t changeset, bool quests_edit,
	std::map<std::string, std::optional<std::string>>& draft)
{
	namespace cc = hs::content::changes;
	draft.clear();
	std::string no_body;
	bool        scripts = false;
	for (const auto& r : rows) {
		const auto* t = cc::FindTable(r.table);
		if (!t || !t->scripts) {
			continue;
		}
		scripts = true;
		cc::RowValues key;
		cc::ParseCanonical(r.key, key);
		const std::string path = key.count("path") && key["path"] ? *key["path"] : std::string();
		if (path.empty()) {
			continue;
		}
		if (r.op == cc::Op::Delete || !r.new_row) {
			draft[path] = std::nullopt;
			continue;
		}
		cc::RowValues row;
		if (!cc::ParseCanonical(*r.new_row, row) || !row.count("body") || !row["body"]) {
			if (no_body.empty()) {
				no_body = path;
			}
			continue;
		}
		draft[path] = *row["body"];
	}
	// checked before anything else about the rows: a caller who may not run them learns nothing more
	if (scripts && !quests_edit) {
		draft.clear();
		return Refusal{403, "forbidden",
			fmt::format("change set {} holds scripts: testing them runs their code, which needs quests.edit", changeset)};
	}
	if (!no_body.empty()) {
		draft.clear();
		return Refusal{422, "invalid", fmt::format("change set {}'s row for {} has no body", changeset, no_body)};
	}
	return Refusal{};
}

void DraftData(const std::vector<hs::content::changes::RowChange>& rows,
	std::map<std::string, std::optional<std::string>>& data)
{
	namespace cc = hs::content::changes;
	namespace qd = hs::quests::data;
	data.clear();
	for (const auto& r : rows) {
		if (r.table != qd::kQuestTable) {
			continue;
		}
		cc::RowValues key;
		cc::ParseCanonical(r.key, key);
		const std::string name = key.count("name") && key["name"] ? *key["name"] : std::string();
		if (!qd::ValidName(name)) {
			continue;
		}
		if (r.op == cc::Op::Delete || !r.new_row) {
			data[name] = std::nullopt;
			continue;
		}
		// a document row's new_row is the canonical document itself (PutRow stores it as it is, not wrapped in
		// {"document": ...})
		data[name] = *r.new_row;
	}
}

Refusal PublishedScripts(const std::vector<std::string>& paths, const std::map<std::string, std::optional<std::string>>& draft,
	std::optional<uint64_t> changeset, const ReadScript& read, std::map<std::string, std::string>& published)
{
	published.clear();
	for (const auto& path : paths) {
		if (draft.count(path) || published.count(path)) {
			continue;
		}
		std::optional<std::string> body;
		if (!read(path, body)) {
			return Refusal{500, "db_error", "quest_scripts could not be read"};
		}
		if (!body) {
			return Refusal{404, "not_found",
				changeset ? fmt::format("no script {} (stored or in change set {})", path, *changeset) : "no script " + path};
		}
		published[path] = std::move(*body);
	}
	return Refusal{};
}

Plan PlanRun(const Input& in, const std::function<bool(const std::string&)>& has_recorded)
{
	std::vector<std::string> targets = in.paths;
	if (targets.empty()) {
		for (const auto& [path, body] : in.draft) {
			if (body) {
				targets.push_back(path);
			}
		}
	}
	Plan                  plan;
	std::set<std::string> seen;
	for (const auto& t : targets) {
		if (!seen.insert(t).second) {
			continue;
		}
		if (!EndsWith(t, ".lua")) {
			plan.skipped.push_back(t + ": not a Lua script");
			continue;
		}
		const auto d = in.draft.find(t);
		if (d != in.draft.end() && !d->second) {
			plan.skipped.push_back(t + ": the change set deletes it");
			continue;
		}
		plan.smoke.push_back(t);
		if (has_recorded && has_recorded(t)) {
			plan.check.push_back(t);
		}
	}
	return plan;
}

std::vector<std::string> QtestArgs(const Settings& s, const std::string& mode, const std::string& root,
	const std::vector<std::string>& scripts)
{
	// -I: no PYTHON* variables, no user site, the script's folder not on the module path (qtest.py needs only the
	// standard library). -I ignores PYTHONUNBUFFERED and PYTHONDONTWRITEBYTECODE, hence -u (stdout is a pipe: without
	// it the output comes in blocks, and what is still buffered is lost when the time limit kills the group) and -B.
	std::vector<std::string> args{
		s.python, "-I", "-u", "-B", (fs::path(s.runner_dir) / "qtest.py").string(), mode, root, "--json"
	};
	args.insert(args.end(), scripts.begin(), scripts.end());
	return args;
}

Parsed ParseOutput(const std::string& output)
{
	Parsed p;
	size_t pos = 0;
	const std::string prefix(kResultPrefix);
	while (pos < output.size()) {
		auto end = output.find('\n', pos);
		if (end == std::string::npos) {
			end = output.size();
		}
		std::string line = output.substr(pos, end - pos);
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (line.rfind(prefix, 0) == 0) {
			auto j = json::parse(line.substr(prefix.size()), nullptr, false);
			if (j.is_discarded() || !j.is_object() || !j.contains("script") || !j["script"].is_string() ||
				!j.contains("mode") || !j["mode"].is_string()) {
				p.runner_error += (p.runner_error.empty() ? "" : "; ") +
					std::string("an unreadable result line: ") + Tail(line.substr(prefix.size()), 200);
			}
			else {
				p.results.push_back(std::move(j));
			}
		}
		else if (line.rfind("Traceback (most recent call last):", 0) == 0) {
			// Python stopped: everything from here is the traceback
			p.runner_error += (p.runner_error.empty() ? "" : "; ") + Tail(output.substr(pos), 4000);
			break;
		}
		pos = end + 1;
	}
	return p;
}

json Summarize(const Plan& plan, const std::vector<RunOutcome>& runs, int timeout_seconds)
{
	std::map<std::string, json> per;
	std::set<std::string>       recorded(plan.check.begin(), plan.check.end());
	std::set<std::string>       seen_check, seen_smoke;
	for (const auto& s : plan.smoke) {
		per[s] = json{
			{"script", s}, {"ok", false}, {"recorded", recorded.count(s) > 0}, {"cases", 0}, {"passed", 0},
			{"failed_count", 0}, {"failed", json::array()}, {"smoke_cases", 0}, {"error_count", 0},
			{"errors", json::array()}, {"problem", nullptr},
		};
	}
	std::string runner_error;
	bool        timed_out = false;
	bool        cancelled = false;
	auto        add_error = [&](const std::string& e) {
		if (!e.empty()) {
			runner_error += (runner_error.empty() ? "" : "; ") + e;
		}
	};
	for (const auto& run : runs) {
		timed_out = timed_out || run.timed_out;
		cancelled = cancelled || run.cancelled;
		if (!run.ran) {
			continue; // not started: the time was up (or hs-control stopping) before it
		}
		if (!run.spawn_error.empty()) {
			add_error(fmt::format("qtest.py {} could not start: {}", run.mode, run.spawn_error));
			continue;
		}
		const auto parsed = ParseOutput(run.output);
		add_error(parsed.runner_error);
		if (!run.timed_out && run.exit != 0 && run.exit != 1) {
			add_error(fmt::format("qtest.py {} ended with status {}", run.mode, run.exit));
		}
		for (const auto& r : parsed.results) {
			const auto script = r["script"].get<std::string>();
			const auto mode   = r["mode"].get<std::string>();
			auto       it     = per.find(script);
			if (it == per.end()) {
				continue;
			}
			auto&      s       = it->second;
			const auto problem = Field(r, "problem", nullptr);
			if (mode == "check" && run.mode == "check") {
				seen_check.insert(script);
				s["cases"]        = Count(r, "compared");
				s["passed"]       = Count(r, "passed");
				s["failed_count"] = Count(r, "failed_count");
				s["failed"]       = Field(r, "failed", json::array());
			}
			else if (mode == "smoke" && run.mode == "smoke") {
				seen_smoke.insert(script);
				s["smoke_cases"] = Count(r, "cases");
				s["error_count"] = Count(r, "error_count");
				s["errors"]      = Field(r, "errors", json::array());
			}
			else {
				continue;
			}
			if (problem.is_string() && s["problem"].is_null()) {
				s["problem"] = problem;
			}
		}
	}

	json scripts = json::array();
	size_t passed = 0, failed = 0;
	for (const auto& name : plan.smoke) {
		auto&      s       = per[name];
		const bool missing = (s["recorded"].get<bool>() && !seen_check.count(name)) || !seen_smoke.count(name);
		if (missing && s["problem"].is_null()) {
			s["problem"] = cancelled ? std::string("not finished: hs-control stopped during the test run")
				: timed_out ? fmt::format("not finished: the test run was stopped after {} s", timeout_seconds)
				: runner_error.empty() ? std::string("qtest.py did not report it")
				: std::string("the runner failed before reporting it");
		}
		const bool ok = s["problem"].is_null() && s["failed_count"].get<uint64_t>() == 0 &&
			s["error_count"].get<uint64_t>() == 0;
		s["ok"] = ok;
		(ok ? passed : failed)++;
		scripts.push_back(s);
	}
	return json{
		{"passed", !plan.smoke.empty() && failed == 0 && !timed_out && !cancelled && runner_error.empty()},
		{"timed_out", timed_out && !cancelled},
		{"cancelled", cancelled},
		{"runner_error", runner_error.empty() ? json(nullptr) : json(runner_error)},
		{"scripts", scripts},
		{"skipped", plan.skipped},
		{"totals", {{"scripts", plan.smoke.size()}, {"passed", passed}, {"failed", failed}}},
	};
}

std::string SummaryText(const json& summary)
{
	std::string out;
	for (const auto& s : summary.value("scripts", json::array())) {
		const auto script = s.value("script", "");
		const auto cases  = s.value("cases", 0ull);
		const auto smoke  = s.value("smoke_cases", 0ull);
		if (s.value("ok", false)) {
			out += s.value("recorded", false)
				? fmt::format("PASS {}: {} recorded case(s) match, {} smoke case(s) without Lua errors\n", script, cases, smoke)
				: fmt::format("PASS {}: no recorded cases; {} smoke case(s) without Lua errors\n", script, smoke);
			continue;
		}
		std::vector<std::string> why;
		if (s.contains("problem") && s["problem"].is_string()) {
			why.push_back(OneLine(s["problem"].get<std::string>()));
		}
		if (s.value("failed_count", 0ull)) {
			why.push_back(fmt::format("{} of {} recorded case(s) differ", s.value("failed_count", 0ull), cases));
		}
		if (s.value("error_count", 0ull)) {
			why.push_back(fmt::format("{} Lua error(s) in {} smoke case(s)", s.value("error_count", 0ull), smoke));
		}
		std::string joined;
		for (const auto& w : why) {
			joined += (joined.empty() ? "" : "; ") + w;
		}
		out += fmt::format("FAIL {}: {}\n", script, joined);
		size_t shown = 0;
		for (const auto& f : s.value("failed", json::array())) {
			if (shown++ == 3) {
				break;
			}
			out += "  case     " + Field(f, "case", nullptr).dump() + "\n";
			out += "  expected " + Field(f, "expected", nullptr).dump() + "\n";
			out += "  got      " + Field(f, "got", nullptr).dump() + "\n";
		}
		shown = 0;
		for (const auto& e : s.value("errors", json::array())) {
			if (shown++ == 3) {
				break;
			}
			out += "  case     " + Field(e, "case", nullptr).dump() + "\n";
			out += "  error    " + Field(e, "error", nullptr).dump() + "\n";
		}
	}
	for (const auto& k : summary.value("skipped", json::array())) {
		out += "skipped " + k.get<std::string>() + "\n";
	}
	if (summary.value("cancelled", false)) {
		out += "The test run was stopped because hs-control is stopping.\n";
	}
	else if (summary.value("timed_out", false)) {
		out += "The test run was stopped at its time limit.\n";
	}
	if (summary.contains("runner_error") && summary["runner_error"].is_string()) {
		out += "Runner: " + summary["runner_error"].get<std::string>() + "\n";
	}
	const auto totals = summary.value("totals", json::object());
	out += fmt::format("{} passed, {} failed\n", totals.value("passed", 0ull), totals.value("failed", 0ull));
	return out;
}

// ---- The overlay ----

namespace {

// A reflink (the file system shares the blocks until either side writes), else a copy.
bool CloneOrCopy(const fs::path& from, const fs::path& to, std::string& error)
{
#ifdef __linux__
	int src = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
	if (src >= 0) {
		struct stat st {};
		const mode_t mode = ::fstat(src, &st) == 0 ? (st.st_mode & 0777) : 0644;
		int          dst  = ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
		if (dst >= 0) {
			const bool cloned = ::ioctl(dst, FICLONE, src) == 0;
			::close(dst);
			::close(src);
			if (cloned) {
				return true;
			}
			std::error_code ec;
			fs::remove(to, ec);
		}
		else {
			::close(src);
		}
	}
#endif
	std::error_code ec;
	fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
	if (ec) {
		error = fmt::format("{}: {}", to.string(), ec.message());
		return false;
	}
	return true;
}

} // namespace

bool MakeOverlay(const std::string& from, const std::string& to, std::string& error)
{
	std::error_code ec;
	fs::create_directories(fs::path(to).parent_path(), ec);
	if (!fs::create_directory(to, ec)) {
		error = fmt::format("cannot make the overlay {}: {}", to, ec ? ec.message() : "it exists");
		return false;
	}
	if (!fs::is_directory(from, ec)) {
		return true; // no quests folder: the tested scripts alone
	}
	// the entries' places in the copy come from the iterator's own paths, never canonicalized: fs::relative would
	// follow a symlink entry to its target (and copy_symlink would then make the link outside the overlay)
	fs::path base = fs::path(from).lexically_normal();
	if (!base.has_filename()) {
		base = base.parent_path(); // "quests/" -> "quests"
	}
	const fs::path root = fs::path(to).lexically_normal();
	fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
	if (ec) {
		error = fmt::format("cannot read {}: {}", from, ec.message());
		return false;
	}
	for (; it != end; it.increment(ec)) {
		if (ec) {
			error = fmt::format("cannot read {}: {}", from, ec.message());
			return false;
		}
		const auto& entry = *it;
		const auto  name  = entry.path().filename().string();
		if (name == ".git") {
			if (entry.is_directory(ec)) {
				it.disable_recursion_pending();
			}
			continue;
		}
		const auto rel = entry.path().lexically_relative(base);
		if (rel.empty() || rel.is_absolute() || *rel.begin() == "..") {
			error = fmt::format("{} is not inside {}", entry.path().string(), base.string());
			return false;
		}
		const auto target = root / rel;
		if (entry.is_symlink(ec)) {
			fs::copy_symlink(entry.path(), target, ec);
			if (ec) {
				error = fmt::format("{}: {}", target.string(), ec.message());
				return false;
			}
		}
		else if (entry.is_directory(ec)) {
			fs::create_directory(target, ec);
			if (ec) {
				error = fmt::format("{}: {}", target.string(), ec.message());
				return false;
			}
		}
		else if (entry.is_regular_file(ec)) {
			if (!CloneOrCopy(entry.path(), target, error)) {
				return false;
			}
		}
	}
	return true;
}

bool PutFile(const std::string& root, const std::string& rel, const std::optional<std::string>& body, std::string& error)
{
	const fs::path r(rel);
	if (rel.empty() || r.has_root_path() || std::any_of(r.begin(), r.end(), [](const fs::path& p) { return p == ".."; })) {
		error = fmt::format("'{}' is not a path inside the quests folder", rel);
		return false;
	}
	const auto      full = fs::path(root) / r;
	std::error_code ec;
	fs::remove(full, ec); // a new file: never write through a shared one
	if (ec) {
		error = fmt::format("cannot remove {}: {}", full.string(), ec.message());
		return false;
	}
	if (!body) {
		return true;
	}
	fs::create_directories(full.parent_path(), ec);
	std::ofstream f(full, std::ios::binary | std::ios::trunc);
	f.write(body->data(), static_cast<std::streamsize>(body->size()));
	f.close();
	if (!f) {
		error = fmt::format("cannot write {}", full.string());
		return false;
	}
	return true;
}

void RemoveTree(const std::string& dir)
{
	std::error_code ec;
	fs::remove_all(dir, ec);
}

// ---- Running ----

RunOutcome RunQtest(const Settings& s, const std::string& mode, const std::string& root,
	const std::vector<std::string>& scripts, std::chrono::steady_clock::time_point deadline, const OutputFn& out,
	const std::atomic<bool>* cancel)
{
	RunOutcome r;
	r.mode    = mode;
	r.scripts = scripts;
#ifdef _WIN32
	r.spawn_error = "not supported on Windows";
	return r;
#else
	if (cancel && cancel->load()) {
		r.ran       = false;
		r.timed_out = true;
		r.cancelled = true;
		return r;
	}
	if (std::chrono::steady_clock::now() >= deadline) {
		r.ran       = false;
		r.timed_out = true;
		return r;
	}
	auto argv_s = QtestArgs(s, mode, root, scripts);
	std::vector<char*> argv;
	for (auto& a : argv_s) {
		argv.push_back(a.data());
	}
	argv.push_back(nullptr);

	std::vector<std::string> env_s;
	for (char** e = environ; e && *e; ++e) {
		const std::string v = *e;
		if (v.rfind("QUEST_RUNNER_LUA=", 0) == 0 || v.rfind("PYTHON", 0) == 0) {
			continue;
		}
		env_s.push_back(v);
	}
	env_s.push_back("QUEST_RUNNER_LUA=" + s.lua_host);
	std::vector<char*> envp;
	for (auto& e : env_s) {
		envp.push_back(e.data());
	}
	envp.push_back(nullptr);

	int fds[2] = {-1, -1};
	if (pipe2(fds, O_CLOEXEC) != 0) {
		r.spawn_error = std::strerror(errno);
		return r;
	}
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
	posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
	posix_spawnattr_t attr;
	posix_spawnattr_init(&attr);
	// its own process group: qtest.py starts a runner per case, and the time limit stops them all
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
	posix_spawnattr_setpgroup(&attr, 0);
	pid_t     pid = 0;
	const int rc  = posix_spawnp(&pid, argv[0], &fa, &attr, argv.data(), envp.data());
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&attr);
	close(fds[1]);
	if (rc != 0) {
		r.spawn_error = fmt::format("{}: {}", s.python, std::strerror(rc));
		close(fds[0]);
		return r;
	}

	constexpr size_t kMaxOutput = 16u << 20;
	std::string      partial;
	auto             line_done  = [&](std::string line) {
		if (r.output.size() + line.size() <= kMaxOutput) {
			r.output += line;
		}
		if (out && line.rfind(kResultPrefix, 0) != 0) {
			out(line);
		}
	};
	char buf[65536];
	pollfd p{fds[0], POLLIN, 0};
	while (true) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		if (cancel && cancel->load()) {
			r.timed_out = true;
			r.cancelled = true;
			break;
		}
		if (left <= 0) {
			r.timed_out = true;
			break;
		}
		const int n = poll(&p, 1, static_cast<int>(std::min<long long>(left, 1000)));
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		if (n == 0) {
			continue;
		}
		const auto got = read(fds[0], buf, sizeof(buf));
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got <= 0) {
			break;
		}
		partial.append(buf, static_cast<size_t>(got));
		size_t start = 0, nl;
		while ((nl = partial.find('\n', start)) != std::string::npos) {
			line_done(partial.substr(start, nl - start + 1));
			start = nl + 1;
		}
		partial.erase(0, start);
	}
	if (!partial.empty()) {
		line_done(partial + "\n");
	}
	close(fds[0]);
	if (r.timed_out) {
		kill(-pid, SIGKILL);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (r.timed_out) {
		r.exit = -1;
	}
	else if (WIFEXITED(status)) {
		r.exit = WEXITSTATUS(status);
	}
	else {
		r.exit = -1;
		kill(-pid, SIGKILL); // killed by a signal: take its runners with it
	}
	return r;
#endif
}

namespace {

json ErrorSummary(const std::string& message)
{
	return json{
		{"passed", false}, {"timed_out", false}, {"cancelled", false}, {"runner_error", message}, {"scripts", json::array()},
		{"skipped", json::array()}, {"totals", {{"scripts", 0}, {"passed", 0}, {"failed", 0}}},
	};
}

std::string MissingFiles(const Settings& s)
{
	std::error_code ec;
	// runner.lua requires constants.lua and the zone's modules in lua/: without them every case would fail with a
	// Lua error blamed on the script under test
	for (const char* f : {"qtest.py", "runner.lua", "mock_state.json", "constants.lua", "lua/hs_perl.lua",
		"lua/hs_quest_data.lua"}) {
		if (!fs::is_regular_file(fs::path(s.runner_dir) / f, ec)) {
			return fmt::format("the quest test runner is not installed: {} is missing (control.quest_runner)",
				(fs::path(s.runner_dir) / f).string());
		}
	}
#ifndef _WIN32
	if (::access(s.lua_host.c_str(), X_OK) != 0) {
		return fmt::format("the quest test runner is not installed: {} is missing", s.lua_host);
	}
#endif
	return "";
}

} // namespace

json RunJob(const Settings& s, const Input& in, const OutputFn& out, JobState& state, const std::atomic<bool>* cancel)
{
	state = JobState::Error;
	if (auto missing = MissingFiles(s); !missing.empty()) {
		out(missing + "\n");
		return ErrorSummary(missing);
	}
	const auto overlay = (fs::path(s.tmp_dir) / fmt::format("test-{}", in.job)).string();
	RemoveTree(overlay);
	std::string error;
	if (!MakeOverlay(s.quests_dir, overlay, error)) {
		RemoveTree(overlay);
		out("Overlay: " + error + "\n");
		return ErrorSummary("overlay: " + error);
	}
	for (const auto& [path, body] : in.draft) {
		if (!PutFile(overlay, path, body, error)) {
			RemoveTree(overlay);
			return ErrorSummary("overlay: " + error);
		}
	}
	for (const auto& [path, body] : in.published) {
		if (!PutFile(overlay, path, body, error)) {
			RemoveTree(overlay);
			return ErrorSummary("overlay: " + error);
		}
	}
	for (const auto& [name, document] : in.data) {
		if (!PutFile(overlay, hs::quests::data::FileKey(name), document, error)) {
			RemoveTree(overlay);
			return ErrorSummary("overlay: " + error);
		}
	}
	const auto plan = PlanRun(in, [&](const std::string& script) {
		std::error_code ec;
		return fs::is_regular_file(fs::path(overlay) / RecordedPath(script), ec);
	});
	out(fmt::format(
		"Testing {} script(s){}: {} with recorded cases (qtest.py check), all of them for Lua errors (qtest.py smoke)\n",
		plan.smoke.size(), in.changeset ? fmt::format(" with change set #{}", *in.changeset) : "", plan.check.size()
	));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(s.timeout_seconds);
	std::vector<RunOutcome> runs;
	if (!plan.check.empty()) {
		out("== qtest.py check\n");
		runs.push_back(RunQtest(s, "check", overlay, plan.check, deadline, out, cancel));
	}
	if (!plan.smoke.empty()) {
		out("== qtest.py smoke\n");
		runs.push_back(RunQtest(s, "smoke", overlay, plan.smoke, deadline, out, cancel));
	}
	auto summary = Summarize(plan, runs, s.timeout_seconds);
	out("== summary\n" + SummaryText(summary));
	RemoveTree(overlay);
	state = summary.value("passed", false) ? JobState::Passed : JobState::Failed;
	return summary;
}

Runner::Runner(Settings settings, Jobs& jobs) : m_settings(std::move(settings)), m_jobs(jobs)
{
	m_thread = std::thread([this] { Main(); });
}

Runner::~Runner()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = true;
	}
	m_cancel = true; // a running job's qtest.py is stopped within a second
	m_cv.notify_all();
	if (m_thread.joinable()) {
		m_thread.join();
	}
}

bool Runner::Reserve()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_stop || m_queue.size() + m_reserved >= kMaxQueued) {
		return false;
	}
	++m_reserved;
	return true;
}

void Runner::Release()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_reserved) {
		--m_reserved;
	}
}

bool Runner::Submit(Input in, bool reserved)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (reserved && m_reserved) {
			--m_reserved;
		}
		if (m_stop || (!reserved && m_queue.size() + m_reserved >= kMaxQueued)) {
			return false;
		}
		m_queue.push_back(std::move(in));
	}
	m_cv.notify_one();
	return true;
}

std::string Runner::Missing() const
{
	return MissingFiles(m_settings);
}

void Runner::Main()
{
	while (true) {
		Input in;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_cv.wait(lock, [this] { return m_stop || !m_queue.empty(); });
			if (m_stop) {
				for (const auto& q : m_queue) {
					m_jobs.Finish(q.job, JobState::Error, ErrorSummary("hs-control stopped"));
				}
				m_queue.clear();
				return;
			}
			in = std::move(m_queue.front());
			m_queue.pop_front();
		}
		m_jobs.Start(in.job);
		JobState state = JobState::Error;
		json     summary;
		try {
			summary = RunJob(
				m_settings, in, [this, id = in.job](std::string_view text) { m_jobs.Append(id, text); }, state, &m_cancel
			);
		}
		catch (const std::exception& e) {
			summary = ErrorSummary(std::string("the test job failed: ") + e.what());
			state   = JobState::Error;
		}
		LogInfo("Quest test job [{}]: {}", in.job, JobStateName(state));
		m_jobs.Finish(in.job, state, std::move(summary));
	}
}

} // namespace hs::control::quests::tests
