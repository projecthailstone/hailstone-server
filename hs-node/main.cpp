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
// hs-node: the process parent in every Hailstorm container (docs/server/hot-patch-ops.md 6, slice D5-4a). It runs
// the process table of hailstorm.json's "node" block and whatever hs-control asks for over the node link, restarts by
// policy, watches for hangs, and upgrades itself by re-exec without stopping a child.
//
//   hs-node [--state DIR]               run, in the server folder (the folder of eqemu_config.json); the state folder
//                                       is DIR, else <server>/state
//   hs-node --version                   the build id
//   hs-node --node-protocol             the node protocol this build speaks (re-exec checks it)
//   hs-node reexec [BIN] [--state DIR]  asks the running hs-node to re-exec BIN (default: the binary it was started
//                                       from, as that path is now); its children keep running
//   hs-node status [--state DIR]        the process table as the running hs-node last wrote it (state/node.json)
//   hs-node start|stop|restart NAME [--state DIR]
//                                       asks the running hs-node to start, stop or restart an entry, without
//                                       hs-control (the way back after hs-control itself was stopped)
//   hs-node leader-check world [...]    keepalived's track_script: 0 only when a world of this machine leads
//                                       (hs-node/leader_check.h; world-ha.md 11.1, slice W5-10)
//
// Signals: SIGTERM or SIGINT stop every child (SIGTERM, then SIGKILL after its stop_timeout_s) and then hs-node;
// SIGUSR2 re-execs (the binary named in state/node.reexec, else its own path); SIGUSR1 runs the commands in
// state/cmd/*.json ({"op": "start"|"stop"|"restart", "name"}) and writes each answer to <file>.result. The self-tests tests/hs_node_test.h
// runs (selftest-reexec, selftest-watchdog, selftest-host-entry, selftest-group) are not for people.

#include "hs-node/leader_check.h"
#include "hs-node/node_core.h"
#include "hs-node/node_link.h"
#include "hs-node/supervisor.h"

#include "common/crash.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/hs_build_id.h"
#include "common/hs_stack_key.h"
#include "common/hs_node_protocol.h"
#include "common/hs_tick_page.h"
#include "common/path_manager.h"
#include "common/platform.h"

#include "fmt/format.h"
#include "uv.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include "hs-node/windows_child.h"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

int Usage()
{
	std::fprintf(
		stderr,
		"usage: hs-node [--state DIR]               run in the server folder\n"
		"       hs-node --version | --node-protocol\n"
		"       hs-node reexec [BIN] [--state DIR]  re-exec the running hs-node (children keep running)\n"
		"       hs-node status [--state DIR]        the process table (state/node.json)\n"
		"       hs-node start|stop|restart NAME [--state DIR]   a command to the running hs-node\n"
		"       hs-node leader-check world [--holder ID]... [--machine NAME] [--max-age-ms N] [--proc auto|on|off]\n"
		"                                  [--server DIR] [--db HOST[:PORT]] [--quiet]\n"
		"                                           0 only when a world of this machine leads (keepalived)\n"
	);
	return 2;
}

std::string ReadText(const fs::path& path)
{
	std::ifstream     f(path, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

std::string SelfPath()
{
	std::error_code ec;
	auto            p = fs::read_symlink("/proc/self/exe", ec).string();
	const std::string deleted = " (deleted)";
	if (p.size() > deleted.size() && p.compare(p.size() - deleted.size(), deleted.size(), deleted) == 0) {
		p.resize(p.size() - deleted.size()); // replaced on disk: the new file at the same path
	}
	return p;
}

std::string HostName()
{
	char buf[256] = {};
	size_t size = sizeof(buf);
	uv_os_gethostname(buf, &size);
	return buf[0] ? buf : "node";
}

bool WriteFileAtomic(const fs::path& path, const std::string& text)
{
	const auto tmp = path.string() + ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) {
			return false;
		}
		f << text;
	}
	std::error_code ec;
	fs::rename(tmp, path, ec);
	return !ec;
}

// SIGUSR1: the commands hs-node's CLI left in state/cmd/. Each file is taken (removed) before it runs, and its answer
// goes to <name>.result, which the CLI reads and removes.
void RunLocalCommands(hs::node::Supervisor& sup, const fs::path& state_dir)
{
	const auto      dir = state_dir / "cmd";
	std::error_code ec;
	std::vector<fs::path> files;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		if (it->path().extension() == ".json") {
			files.push_back(it->path());
		}
	}
	for (const auto& f : files) {
		const auto cmd = json::parse(ReadText(f), nullptr, false);
		fs::remove(f, ec);
		const auto result_path = fs::path(f.string().substr(0, f.string().size() - 5) + ".result");
		auto answer = [result_path](const hs::node::Supervisor::Result& r) {
			json out = r.body.is_object() ? r.body : json::object();
			out["ok"] = r.ok;
			if (!r.ok) {
				out["message"] = r.message;
			}
			WriteFileAtomic(result_path, out.dump() + "\n");
		};
		if (!cmd.is_object() || !cmd.contains("op") || !cmd["op"].is_string() || !cmd.contains("name") || !cmd["name"].is_string()) {
			hs::node::Supervisor::Result r;
			r.message = "not a command: {\"op\", \"name\"}";
			answer(r);
			continue;
		}
		const auto op   = cmd["op"].get<std::string>();
		const json body = json{{"name", cmd["name"]}};
		LogInfo("hs-node: local command [{}] [{}]", op, cmd["name"].get<std::string>());
		if (op == "start") {
			answer(sup.StartProcess(body));
		}
		else if (op == "stop") {
			sup.StopProcess(body, answer);
		}
		else if (op == "restart") {
			sup.RestartProcess(body, answer);
		}
		else {
			hs::node::Supervisor::Result r;
			r.message = "op must be start, stop or restart";
			answer(r);
		}
	}
}

// The CLI's side: write the command, SIGUSR1, wait for the answer.
int LocalCommand(const fs::path& state, int pid, const std::string& op, const std::string& name)
{
	std::error_code ec;
	fs::create_directories(state / "cmd", ec);
	const auto base   = state / "cmd" / fmt::format("{}-{}", uv_os_getpid(), std::time(nullptr));
	const auto result = fs::path(base.string() + ".result");
	if (!WriteFileAtomic(base.string() + ".json", json{{"op", op}, {"name", name}}.dump() + "\n")) {
		std::fprintf(stderr, "cannot write %s.json\n", base.string().c_str());
		return 1;
	}
#ifndef _WIN32
	if (::kill(pid, SIGUSR1) != 0) {
		std::fprintf(stderr, "cannot signal pid %d: %s\n", pid, std::strerror(errno));
		fs::remove(base.string() + ".json", ec);
		return 1;
	}
#endif
	const int wait_s = op == "start" ? 30 : 3700; // a stop answers when the process has gone (stop_timeout_s at most)
	for (int i = 0; i < wait_s * 10; ++i) {
		uv_sleep(100);
		if (fs::exists(result, ec)) {
			const auto text = ReadText(result);
			fs::remove(result, ec);
			const auto r = json::parse(text, nullptr, false);
			std::printf("%s", text.c_str());
			return r.is_object() && r.value("ok", false) ? 0 : 1;
		}
	}
	std::fprintf(stderr, "no answer after %d s (hs-node status shows the table)\n", wait_s);
	return 1;
}

// --- Self-tests (tests/hs_node_test.h) ---

#ifndef _WIN32
hs::node::Supervisor::Options SelftestOptions(const std::string& dir, hs::node::ProcessSpec child, int hang_kill_ms)
{
	hs::node::Supervisor::Options o;
	o.server_dir             = dir;
	o.state_dir              = dir + "/state";
	o.log_dir                = dir + "/logs";
	o.build                  = hs::BuildId();
	o.config.id              = "selftest";
	o.config.machine         = "selftest";
	o.config.hang_kill_ms    = hang_kill_ms;
	o.config.processes       = {std::move(child)};
	o.release_key_override   = "none";
	return o;
}

hs::node::ProcessSpec ReexecChild()
{
	hs::node::ProcessSpec s;
	s.name    = "child";
	s.bin     = "/bin/sh";
	s.args    = {"-c", "printf '%s' \"$HS_NODE_CRASH_ID\" > \"$HS_NODE_STATE/crash-id\"; "
	            "printf '%s' 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb' > \"$HS_NODE_STACK_PATH\"; "
	            "sleep 1; exit 7"};
	s.restart = hs::node::RestartMode::Never;
	return s;
}

void WriteResult(const std::string& dir, const json& j)
{
	std::ofstream(dir + "/result.json") << j.dump() << "\n";
}

// First image: start a child that exits 7 after 1 s, then re-exec into selftest-reexec-after.
int SelftestReexec(const std::string& dir)
{
	hs::node::Supervisor sup(SelftestOptions(dir, ReexecChild(), 3000));
	std::string          error;
	if (!sup.Start(false, error)) {
		WriteResult(dir, json{{"ok", false}, {"error", error}});
		return 1;
	}
	int       code = 0;
	EQ::Timer t(300, false, [&](EQ::Timer*) {
		const int child = sup.Pid("child");
		if (child <= 0) {
			WriteResult(dir, json{{"ok", false}, {"error", "the child did not start"}});
			code = 1;
			EQ::EventLoop::Get().Shutdown();
			return;
		}
		std::string e;
		sup.ReExec({SelfPath(), "selftest-reexec-after", dir, std::to_string(child), std::to_string(uv_os_getpid())}, e);
		WriteResult(dir, json{{"ok", false}, {"error", "re-exec failed: " + e}});
		code = 1;
		EQ::EventLoop::Get().Shutdown();
	});
	EQ::EventLoop::Get().Run();
	return code;
}

// Second image: the child must still be ours; its exit status must arrive here.
int SelftestReexecAfter(const std::string& dir, int child_pid, int node_pid)
{
	hs::node::Supervisor sup(SelftestOptions(dir, ReexecChild(), 3000));
	std::string          error;
	if (!sup.Start(true, error)) {
		WriteResult(dir, json{{"ok", false}, {"error", error}});
		return 1;
	}
	const int pid_after_resume = sup.Pid("child");
	int       code             = 3;
	int       waited           = 0;
	EQ::Timer t(100, true, [&](EQ::Timer*) {
		const auto last = sup.LastExit("child");
		if (last.is_object() && last.contains("pid")) {
			const auto report_id = ReadText(fs::path(dir) / "state" / "crash-id");
			const bool ok = last["pid"] == child_pid && last["status"] == 7 && node_pid == uv_os_getpid() &&
				last.value("crash_id", std::string()) == report_id && report_id.size() == 32 &&
				last.value("stack_key", std::string()) == std::string(64, 'b');
			WriteResult(dir, json{
				{"ok", ok}, {"child_pid", child_pid}, {"node_pid_before", node_pid}, {"node_pid_after", uv_os_getpid()},
				{"pid_after_resume", pid_after_resume}, {"exit", last},
			});
			code = ok ? 0 : 1;
			EQ::EventLoop::Get().Shutdown();
		}
		else if (++waited > 100) {
			WriteResult(dir, json{{"ok", false}, {"error", "no exit status after 10 s"}, {"pid_after_resume", pid_after_resume}});
			EQ::EventLoop::Get().Shutdown();
		}
	});
	EQ::EventLoop::Get().Run();
	return code;
}

// The watchdog end to end: a child that feeds fd 3 for 1 s, writes a crash record, then stops feeding.
int SelftestWatchdog(const std::string& dir)
{
	hs::node::ProcessSpec s;
	s.name     = "hang";
	s.bin      = SelfPath();
	s.args     = {"selftest-feeder", dir + "/logs/crash"};
	s.restart  = hs::node::RestartMode::Never;
	s.watchdog = true;
	hs::node::Supervisor sup(SelftestOptions(dir, s, 500));
	std::string          error;
	if (!sup.Start(false, error)) {
		WriteResult(dir, json{{"ok", false}, {"error", error}});
		return 1;
	}
	int       code   = 3;
	int       waited = 0;
	EQ::Timer t(100, true, [&](EQ::Timer*) {
		const auto last = sup.LastExit("hang");
		if (last.is_object() && last.contains("reason")) {
			const bool ok = last["reason"] == "hang" && last["signal"] == SIGABRT && last["counted"] == true &&
			                last["breadcrumb"].is_string();
			WriteResult(dir, json{{"ok", ok}, {"exit", last}});
			code = ok ? 0 : 1;
			EQ::EventLoop::Get().Shutdown();
		}
		else if (++waited > 100) {
			WriteResult(dir, json{{"ok", false}, {"error", "no exit after 10 s"}});
			EQ::EventLoop::Get().Shutdown();
		}
	});
	EQ::EventLoop::Get().Run();
	return code;
}

// D5-4b: an entry that forks a child (as Spire's http:serve does) is killed with SIGKILL; the child it left in its
// process group is SIGKILLed when hs-node reads the exit, so a restart finds its port free
// (tests/hs_node_test.h GroupLeftoversTest).
int SelftestGroup(const std::string& dir)
{
	hs::node::ProcessSpec s;
	s.name    = "forker";
	s.bin     = "/bin/sh";
	s.args    = {"-c", fmt::format("sleep 300 & echo $! > {}/leftover.pid; wait", dir)};
	s.restart = hs::node::RestartMode::Never;
	hs::node::Supervisor sup(SelftestOptions(dir, s, 3000));
	std::string          error;
	if (!sup.Start(false, error)) {
		WriteResult(dir, json{{"ok", false}, {"error", error}});
		return 1;
	}
	const auto gone = [](int pid) { // no such process, or a zombie waiting for its new parent
		std::ifstream f(fmt::format("/proc/{}/stat", pid));
		std::string   line;
		if (!std::getline(f, line)) {
			return true;
		}
		const auto rp = line.rfind(')');
		return rp != std::string::npos && rp + 2 < line.size() && line[rp + 2] == 'Z';
	};
	int       code     = 3;
	int       waited   = 0;
	int       leftover = 0;
	bool      killed   = false;
	EQ::Timer t(100, true, [&](EQ::Timer*) {
		++waited;
		if (!killed) {
			leftover = std::atoi(ReadText(dir + "/leftover.pid").c_str());
			if (leftover > 0 && sup.Pid("forker") > 0) {
				::kill(sup.Pid("forker"), SIGKILL);
				killed = true;
			}
		}
		else if (sup.LastExit("forker").is_object() && sup.LastExit("forker").contains("reason")) {
			// SIGKILL is delivered at once; allow the kernel a moment to tear the process down
			if (gone(leftover) || waited > 50) {
				const bool ok = gone(leftover);
				WriteResult(dir, json{{"ok", ok}, {"leftover", leftover}, {"exit", sup.LastExit("forker")}});
				if (!ok) {
					::kill(leftover, SIGKILL);
				}
				code = ok ? 0 : 1;
				EQ::EventLoop::Get().Shutdown();
				return;
			}
		}
		if (waited > 100) {
			WriteResult(dir, json{{"ok", false}, {"error", "no exit after 10 s"}, {"leftover", leftover}});
			if (leftover > 0) {
				::kill(leftover, SIGKILL);
			}
			EQ::EventLoop::Get().Shutdown();
		}
	});
	EQ::EventLoop::Get().Run();
	return code;
}

// H5-6: a zone host entry under hs-node, for real (tests/hs_node_test.h HostEntryTest):
//   proc.started for every start (restart false, then true for the policy's restarts);
//   proc.ready refused for another pid or an entry that is not a zone host, taken for the running pid;
//   proc.stop "NONE" with "ack": refused for another pid; for the running pid answered at once (state stopping), and a
//   second proc.stop "NONE" waits: no signal, the process ends by itself (its host.shutdown), reason stop, not restarted;
//   proc.stop "NONE" then TERM: the second stop sends the signal;
//   a zone host that exits 3 at once: restarted twice, the third exit within the window stops it (plan 4.37);
//   a start by hand during the policy's back-off: proc.started's restart is false;
//   hs-node's shutdown sends SIGTERM to a process whose stop without a signal is still waiting
int SelftestHostEntry(const std::string& dir)
{
	using hs::node::ProcessSpec;
	const auto host = [](const std::string& name, const std::string& script, bool autostart) {
		ProcessSpec s;
		s.name      = name;
		s.bin       = "/bin/sh";
		s.args      = {"-c", script};
		s.kind      = "zonehost";
		s.autostart = autostart;
		return s;
	};
	auto o = SelftestOptions(dir, host("selfstop", "sleep 1; exit 0", false), 3000);
	ProcessSpec plain;
	plain.name      = "plain";
	plain.bin       = "/bin/sh";
	plain.args      = {"-c", "sleep 30"};
	plain.autostart = false;
	o.config.processes.push_back(plain);
	o.config.processes.push_back(host("termed", "sleep 30", false));
	o.config.processes.push_back(host("crasher", fmt::format("printf '%s' \"$HS_NODE_CRASH_ID\" > {0}/crash-id; exit 3", dir), false));
	// exits 3 on its first run, then runs: a start by hand catches it in its back-off
	o.config.processes.push_back(host("backoffer", fmt::format("[ -e {0}/backoffer.ran ] && exec sleep 30; touch {0}/backoffer.ran; exit 3", dir), false));
	hs::node::Supervisor sup(o);
	json                 events = json::array();
	sup.OnEvent([&events](const std::string& op, const json& body) {
		auto e  = body;
		e["op"] = op;
		e.erase("port_pool");
		events.push_back(e);
	});
	std::string error;
	if (!sup.Start(false, error)) {
		WriteResult(dir, json{{"ok", false}, {"error", error}});
		return 1;
	}
	json        result{{"ok", false}};
	std::string failed;
	const auto  check = [&failed](bool ok, const std::string& what) {
		if (!ok && failed.empty()) {
			failed = what;
		}
	};
	const auto count = [&events](const std::string& op, const std::string& name, const char* key = nullptr, bool value = false) {
		int n = 0;
		for (const auto& e : events) {
			if (e.value("op", std::string()) == op && e.value("name", std::string()) == name &&
			    (!key || e.value(key, !value) == value)) {
				++n;
			}
		}
		return n;
	};

	// selfstop runs: proc.ready checks, then the stop without a signal
	const auto t0 = std::chrono::steady_clock::now();
	sup.StartProcess(json{{"name", "selfstop"}});
	const int pid = sup.Pid("selfstop");
	check(pid > 0, "selfstop not running");
	check(count("proc.started", "selfstop", "restart", false) == 1, "no proc.started for selfstop");
	check(!sup.MarkHostReady(json{{"name", "selfstop"}, {"pid", pid + 100000}}).ok, "proc.ready of another pid taken");
	check(sup.MarkHostReady(json{{"name", "plain"}, {"pid", 1}}).refused, "proc.ready of a plain entry taken");
	check(sup.MarkHostReady(json{{"name", "selfstop"}, {"pid", pid}}).ok, "proc.ready of the running pid refused");
	check(sup.TableJson()["processes"][0].value("host_ready", false), "host_ready not in the table");
	bool       selfstop_done = false;
	json       selfstop_answer;
	sup.StopProcess(json{{"name", "selfstop"}, {"signal", "NONE"}, {"ack", true}, {"pid", pid + 100000}}, [&](hs::node::Supervisor::Result r) {
		check(r.refused, "a stop for another pid taken");
	});
	check(sup.TableJson()["processes"][0].value("state", std::string()) == "running", "a refused stop marked selfstop");
	bool acked = false;
	sup.StopProcess(json{{"name", "selfstop"}, {"signal", "NONE"}, {"ack", true}, {"pid", pid}, {"timeout_s", 20}}, [&](hs::node::Supervisor::Result r) {
		acked = r.ok && r.body.value("ack", false) && r.body.value("state", std::string()) == "stopping";
	});
	check(acked, "the stop with ack was not answered at once with state stopping");
	sup.StopProcess(json{{"name", "selfstop"}, {"signal", "NONE"}, {"timeout_s", 20}}, [&](hs::node::Supervisor::Result r) {
		selfstop_done   = true;
		selfstop_answer = r.body;
	});

	int  step = 0, waited = 0, code = 1;
	bool termed_done = false;
	EQ::Timer t(100, true, [&](EQ::Timer*) {
		++waited;
		if (step == 0 && selfstop_done) {
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
			const auto& ex = selfstop_answer["exit"];
			check(ex.value("reason", std::string()) == "stop", "selfstop's reason is not stop");
			check(ex.value("signal", -1) == 0 && ex.value("status", -1) == 0, "selfstop was signalled");
			check(ms >= 800, "selfstop ended before its own exit (a signal was sent)");
			check(selfstop_answer.value("state", std::string()) == "stopped", "selfstop restarted after a stop");
			result["selfstop"] = ex;
			// termed: NONE, then TERM
			sup.StartProcess(json{{"name", "termed"}});
			sup.StopProcess(json{{"name", "termed"}, {"signal", "NONE"}, {"timeout_s", 20}}, [&](hs::node::Supervisor::Result r) {
				termed_done      = true;
				result["termed"] = r.body["exit"];
			});
			step = 1;
			waited = 0;
		}
		else if (step == 1 && waited == 5) {
			check(sup.Pid("termed") > 0, "termed ended without a signal");
			sup.StopProcess(json{{"name", "termed"}, {"signal", "TERM"}}, [](hs::node::Supervisor::Result) {});
		}
		else if (step == 1 && termed_done) {
			check(result["termed"].value("signal", 0) == SIGTERM, "termed did not end by SIGTERM");
			check(result["termed"].value("reason", std::string()) == "stop", "termed's reason is not stop");
			sup.StartProcess(json{{"name", "crasher"}});
			step   = 2;
			waited = 0;
		}
		else if (step == 2 && sup.TableJson()["processes"][3].value("state", std::string()) == "failed") {
			check(count("proc.started", "crasher") == 3, "crasher not started 3 times");
			check(count("proc.started", "crasher", "restart", true) == 2, "crasher's restarts not marked restart");
			check(count("proc.exit", "crasher", "crash_loop", true) == 1, "no crash-loop exit for crasher");
			result["crasher"] = sup.LastExit("crasher");
			const auto crash_id = result["crasher"].value("crash_id", std::string());
			const auto written_id = ReadText(fs::path(dir) / "crash-id");
			check(crash_id.size() == 32 && crash_id.find_first_not_of("0123456789abcdef") == std::string::npos &&
				crash_id == written_id, "crash report ID was not stable across child environment and exit event");
			sup.StartProcess(json{{"name", "backoffer"}});
			step   = 3;
			waited = 0;
		}
		else if (step == 3 && sup.TableJson()["processes"][4].value("state", std::string()) == "backoff") {
			check(sup.StartProcess(json{{"name", "backoffer"}}).ok, "backoffer not started by hand in its back-off");
			check(count("proc.started", "backoffer") == 2, "backoffer not started twice");
			check(count("proc.started", "backoffer", "restart", true) == 0, "a start by hand marked restart");
			// a stop without a signal that waits; hs-node's shutdown must still send SIGTERM
			sup.StopProcess(json{{"name", "backoffer"}, {"signal", "NONE"}, {"ack", true}, {"timeout_s", 60}}, [](hs::node::Supervisor::Result) {});
			step = 4;
		}
		if (step == 4 || (step < 4 && waited > 150)) {
			if (step != 4) {
				check(false, fmt::format("timed out at step {}", step));
			}
			step = 5;
			const auto t1 = std::chrono::steady_clock::now();
			sup.Shutdown([&, t1] {
				const auto ex = sup.LastExit("backoffer");
				const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
				check(ex.value("signal", 0) == SIGTERM, "hs-node's shutdown did not SIGTERM a process in a stop without a signal");
				check(ms < 10000, "hs-node's shutdown waited on a stop without a signal");
				result["backoffer"] = ex;
				result["ok"]        = failed.empty();
				result["failed"]    = failed;
				result["events"]    = events;
				WriteResult(dir, result);
				code = failed.empty() ? 0 : 1;
				EQ::EventLoop::Get().Shutdown();
			});
		}
	});
	EQ::EventLoop::Get().Run();
	return code;
}

int SelftestFeeder(const std::string& crash_dir)
{
	const char* env = std::getenv("HS_NODE_WATCHDOG_FD");
	if (!env) {
		return 9;
	}
	const int fd = std::atoi(env);
	for (int i = 0; i < 10; ++i) {
		const char b = 1;
		::send(fd, &b, 1, MSG_NOSIGNAL);
		uv_sleep(100);
	}
	std::ofstream(fmt::format("{}/selftest-{}.rec", crash_dir, uv_os_getpid()))
		<< fmt::format(R"({{"host":"selftest","pid":{},"signal":0,"thread_kind":"host","zone":null,"instance":0,"reason":"selftest","time":{}}})",
		               uv_os_getpid(), std::time(nullptr))
		<< "\n";
	for (;;) {
		::pause(); // hung: no more bytes; SIGABRT ends it
	}
}

#endif
} // namespace

int main(int argc, char** argv)
{
	std::vector<std::string> args(argv + 1, argv + argc);
	std::string              state_override;
	bool                     resume = false;

	if (args.size() == 1 && args[0] == "--version") {
		std::printf("%s\n", hs::BuildId());
		return 0;
	}
	if (args.size() == 1 && args[0] == "--node-protocol") {
		std::printf("%d\n", hs::node::protocol::kNodeProtocol);
		return 0;
	}
	if (!args.empty() && args[0] == "leader-check") {
		// no log settings loaded: the DB layer's log lines stay off, and the one answer line goes to stdout
		return hs::node::leader_check::Run(std::vector<std::string>(args.begin() + 1, args.end()));
	}
#ifndef _WIN32
	if (!args.empty() && args[0].rfind("selftest-", 0) == 0) {
		EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
		if (args[0] == "selftest-reexec" && args.size() == 2) {
			return SelftestReexec(args[1]);
		}
		if (args[0] == "selftest-reexec-after" && args.size() == 4) {
			return SelftestReexecAfter(args[1], std::atoi(args[2].c_str()), std::atoi(args[3].c_str()));
		}
		if (args[0] == "selftest-watchdog" && args.size() == 2) {
			return SelftestWatchdog(args[1]);
		}
		if (args[0] == "selftest-feeder" && args.size() == 2) {
			return SelftestFeeder(args[1]);
		}
		if (args[0] == "selftest-host-entry" && args.size() == 2) {
			return SelftestHostEntry(args[1]);
		}
		if (args[0] == "selftest-group" && args.size() == 2) {
			return SelftestGroup(args[1]);
		}
		return Usage();
	}

#endif
	std::string sub;
	std::string reexec_bin;
	std::string cmd_name;
	for (size_t i = 0; i < args.size(); ++i) {
		if (args[i] == "--state" && i + 1 < args.size()) {
			state_override = args[++i];
		}
		else if (args[i] == "--resume") {
			resume = true;
		}
		else if (i == 0 && (args[i] == "reexec" || args[i] == "status" || args[i] == "start" || args[i] == "stop" ||
		                    args[i] == "restart")) {
			sub = args[i];
		}
		else if ((sub == "start" || sub == "stop" || sub == "restart") && cmd_name.empty() && args[i][0] != '-') {
			cmd_name = args[i];
		}
		else if (sub == "reexec" && reexec_bin.empty() && args[i][0] != '-') {
			reexec_bin = args[i];
		}
		else {
			return Usage();
		}
	}

	if (!sub.empty()) {
		const fs::path state = state_override.empty() ? fs::current_path() / "state" : fs::path(state_override);
		if (sub == "status") {
			const auto text = ReadText(state / "node.json");
			if (text.empty()) {
				std::fprintf(stderr, "no %s\n", (state / "node.json").string().c_str());
				return 1;
			}
			std::printf("%s\n", text.c_str());
			return 0;
		}
		if ((sub == "start" || sub == "stop" || sub == "restart") && !hs::node::ValidProcessName(cmd_name)) {
			return Usage();
		}
		const int pid = std::atoi(ReadText(state / "node.pid").c_str());
#ifdef _WIN32
		hs::node::win::Handle running(OpenProcess(SYNCHRONIZE, FALSE, pid));
		if (!running || WaitForSingleObject(running.get(), 0) != WAIT_TIMEOUT) {
#else
		if (pid <= 1 || ::kill(pid, 0) != 0) {
#endif
			std::fprintf(stderr, "no running hs-node (%s)\n", (state / "node.pid").string().c_str());
			return 1;
		}
		if (sub != "reexec") {
			return LocalCommand(state, pid, sub, cmd_name);
		}
#ifdef _WIN32
		std::fprintf(stderr, "Windows requires a full node restart for supervisor updates.\n");
		return 1;
#else
		if (!reexec_bin.empty()) {
			std::error_code ec;
			const auto      abs = fs::absolute(reexec_bin, ec).lexically_normal();
			std::ofstream(state / "node.reexec") << abs.string() << "\n";
		}
		else {
			std::error_code ec;
			fs::remove(state / "node.reexec", ec);
		}
		if (::kill(pid, SIGUSR2) != 0) {
			std::fprintf(stderr, "cannot signal pid %d: %s\n", pid, std::strerror(errno));
			return 1;
		}
		std::printf("asked hs-node pid %d to re-exec%s%s (its log says how it went)\n", pid,
			reexec_bin.empty() ? "" : " ", reexec_bin.c_str());
		return 0;
#endif
	}

	// until the libuv handlers below are in place (a fresh start, or the new image of a re-exec), a CLI's SIGUSR1 or
	// SIGUSR2 must not end hs-node (their default action); the commands it left are run once the handler is in
#ifndef _WIN32
	std::signal(SIGUSR1, SIG_IGN);
	std::signal(SIGUSR2, SIG_IGN);
#endif
	RegisterExecutablePlatform(ExePlatformHsNode);
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	set_exception_handler();
	PathManager::Instance()->Init();
	LogInfo("Starting hs-node, build [{}], node protocol [{}]{}", hs::BuildId(), hs::node::protocol::kNodeProtocol,
		resume ? " (re-exec: resuming the process table)" : "");

	const auto  server_path = PathManager::Instance()->GetServerPath();
	std::string shared_key;
	if (EQEmuConfig::LoadConfig()) {
		shared_key = EQEmuConfig::get()->SharedKey;
	}
	else {
		LogWarning("No eqemu_config.json: no shared key, so no node link");
	}
	EQEmuLogSys::Instance()->SetLogPath(PathManager::Instance()->GetLogPath())->StartFileLogs();

	hs::node::Supervisor::Options opts;
	opts.server_dir = fs::absolute(server_path.empty() ? fs::current_path() : fs::path(server_path)).lexically_normal().string();
	opts.state_dir  = state_override.empty() ? (fs::path(opts.server_dir) / "state").string()
	                                         : fs::absolute(state_override).lexically_normal().string();
	opts.log_dir    = fs::absolute(fs::path(opts.server_dir) / PathManager::Instance()->GetLogPath()).lexically_normal().string();
	opts.build      = hs::BuildId();
	if (const char* k = std::getenv("HS_RELEASE_PUB"); k && *k) {
		opts.release_key_override = k;
	}
	{
		std::vector<std::string> errors, warnings;
		hs::node::ParseNodeConfig(ReadText(fs::path(opts.server_dir) / "hailstorm.json"), opts.config, errors, warnings);
		for (const auto& w : warnings) {
			LogWarning("hailstorm.json: {}", w);
		}
		if (!errors.empty()) {
			for (const auto& e : errors) {
				LogError("hailstorm.json: {}", e);
			}
			EQEmuLogSys::Instance()->CloseFileLogs();
			return 1;
		}
	}
	if (opts.config.id.empty()) {
		opts.config.id = HostName();
	}
	if (opts.config.machine.empty()) {
		opts.config.machine = opts.config.id;
	}

	std::error_code ec;
	fs::create_directories(opts.state_dir, ec);
	const auto lock_path = (fs::path(opts.state_dir) / "node.lock").string();
#ifdef _WIN32
	hs::node::win::Handle state_lock(CreateFileW(fs::path(lock_path).c_str(), GENERIC_READ | GENERIC_WRITE,
		0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
	if (state_lock.get() == INVALID_HANDLE_VALUE) {
#else
	const int  lock_fd   = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (lock_fd < 0 || ::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
#endif
		LogError("Another hs-node runs with the state folder [{}] ({} is locked): exiting", opts.state_dir, lock_path);
		EQEmuLogSys::Instance()->CloseFileLogs();
		return 1;
	}
	std::ofstream(fs::path(opts.state_dir) / "node.pid") << uv_os_getpid() << "\n";
	LogInfo("Node [{}] on machine [{}]: server [{}], state [{}], [{}] configured processes, port pool [{}]",
		opts.config.id, opts.config.machine, opts.server_dir, opts.state_dir, opts.config.processes.size(),
		opts.config.ports.empty() ? "none" : opts.config.ports);

	const auto           state_dir = opts.state_dir;
	hs::node::Supervisor sup(opts);
	std::unique_ptr<hs::node::NodeLink> link;
	if (!opts.config.control.empty() && !shared_key.empty()) {
		link = std::make_unique<hs::node::NodeLink>(sup, opts.config.control, shared_key);
	}
	else if (!opts.config.control.empty()) {
		LogWarning("node.control is set but eqemu_config.json has no shared key: no node link");
	}
	else {
		LogInfo("No node.control: running the table from hailstorm.json alone");
	}
	sup.OnEvent([&link](const std::string& op, const json& body) {
		if (link) {
			link->Event(op, body);
		}
	});

	std::string error;
	if (!sup.Start(resume, error)) {
		LogError("Cannot start: {}", error);
		EQEmuLogSys::Instance()->CloseFileLogs();
		return 1;
	}

#ifndef _WIN32
	std::signal(SIGPIPE, SIG_IGN);
#endif
	auto*       loop = EQ::EventLoop::Get().Handle();
	bool        stopping  = false;
	uv_signal_t sig_term, sig_int, sig_usr1, sig_usr2;
	struct Ctx {
		hs::node::Supervisor*          sup;
		bool*                          stopping;
		std::string                    state_dir;
		std::vector<std::string>       args;
	} ctx{&sup, &stopping, state_dir, args};
	for (auto* s : {&sig_term, &sig_int, &sig_usr1, &sig_usr2}) {
		uv_signal_init(loop, s);
		s->data = &ctx;
	}
	auto on_stop = [](uv_signal_t* h, int signum) {
		auto* c = static_cast<Ctx*>(h->data);
		if (*c->stopping) {
			return;
		}
		*c->stopping = true;
		LogInfo("hs-node: {} received; stopping every child", signum == SIGINT ? "SIGINT" : "SIGTERM");
		c->sup->Shutdown([]() { EQ::EventLoop::Get().Shutdown(); });
	};
#ifdef _WIN32
	uv_signal_start(&sig_term, on_stop, SIGBREAK);
#else
	uv_signal_start(&sig_term, on_stop, SIGTERM);
#endif
	uv_signal_start(&sig_int, on_stop, SIGINT);
#ifdef _WIN32
	// Windows local commands have no SIGUSR1 wakeup. Drain the same atomic request files on a timer.
	uv_timer_t commands{};
	uv_timer_init(loop, &commands);
	commands.data = &ctx;
	uv_timer_start(&commands, [](uv_timer_t* h) {
		auto* c = static_cast<Ctx*>(h->data);
		if (!*c->stopping) RunLocalCommands(*c->sup, c->state_dir);
	}, 250, 250);
#else
	uv_signal_start(&sig_usr1, [](uv_signal_t* h, int) {
		auto* c = static_cast<Ctx*>(h->data);
		RunLocalCommands(*c->sup, c->state_dir);
	}, SIGUSR1);
#endif
	{
		std::error_code cec;
		fs::create_directories(fs::path(state_dir) / "cmd", cec);
		RunLocalCommands(sup, state_dir); // commands left while no hs-node ran (or during a re-exec)
	}
#ifndef _WIN32
	uv_signal_start(&sig_usr2, [](uv_signal_t* h, int) {
		auto* c = static_cast<Ctx*>(h->data);
		if (*c->stopping) {
			LogWarning("hs-node: re-exec asked while stopping: ignored");
			return;
		}
		std::string bin = ReadText(fs::path(c->state_dir) / "node.reexec");
		while (!bin.empty() && (bin.back() == '\n' || bin.back() == '\r' || bin.back() == ' ')) {
			bin.pop_back();
		}
		std::error_code ec;
		fs::remove(fs::path(c->state_dir) / "node.reexec", ec);
		if (bin.empty()) {
			bin = SelfPath();
		}
		std::vector<std::string> argv{bin, "--resume"};
		for (const auto& a : c->args) {
			if (a != "--resume") {
				argv.push_back(a);
			}
		}
		LogInfo("hs-node: SIGUSR2: re-exec into [{}]", bin);
		// the node link's socket is close-on-exec (libuv): the new image connects again
		std::string error;
		c->sup->ReExec(argv, error);
		LogError("hs-node: re-exec into [{}] failed: {}; carrying on as before", bin, error);
	}, SIGUSR2);

#endif
	EQ::EventLoop::Get().Run();

	LogInfo("hs-node stopped");
	EQEmuLogSys::Instance()->CloseFileLogs();
	std::error_code ec2;
	fs::remove(fs::path(state_dir) / "node.pid", ec2);
	return 0;
}
