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
#include "hs-control/world_restart.h"

#include "common/hs_cluster.h"
#include "common/hs_node_protocol.h"
#include "common/hs_world_leader.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace hs::control::world_restart {

namespace nproto = hs::node::protocol;

namespace {

std::string BinName(const json& proc)
{
	const auto bin = proc.is_object() ? proc.value("bin", std::string()) : std::string();
	const auto at  = bin.find_last_of("/\\");
	return at == std::string::npos ? bin : bin.substr(at + 1);
}

bool GetBool(const json& body, const char* key, bool& out, std::string& error)
{
	if (!body.contains(key)) {
		return true;
	}
	if (!body[key].is_boolean()) {
		error = fmt::format("{} is a boolean", key);
		return false;
	}
	out = body[key].get<bool>();
	return true;
}

bool GetString(const json& body, const char* key, std::string& out, std::string& error)
{
	if (!body.contains(key) || body[key].is_null()) {
		return true;
	}
	if (!body[key].is_string()) {
		error = fmt::format("{} is a string", key);
		return false;
	}
	out = body[key].get<std::string>();
	return true;
}

bool GetSeconds(const json& body, const char* key, uint64_t& out_ms, std::string& error)
{
	if (!body.contains(key)) {
		return true;
	}
	if (!body[key].is_number_integer() || body[key].get<int64_t>() < 1 || body[key].get<int64_t>() > 600) {
		error = fmt::format("{} is a whole number of seconds, 1 to 600", key);
		return false;
	}
	out_ms = static_cast<uint64_t>(body[key].get<int64_t>()) * 1000;
	return true;
}

bool ValidName(const std::string& s)
{
	return !s.empty() && s.size() <= 64 && std::isalnum(static_cast<unsigned char>(s[0])) &&
		s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") == std::string::npos;
}

bool ValidRelease(const std::string& s)
{
	return !s.empty() && s.size() <= 128 && s != "." && s != ".." &&
		s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == std::string::npos;
}

bool IsHex40(const std::string& s)
{
	return s.size() == 40 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

} // namespace

std::string Env::Answer::Why() const
{
	if (!answered) {
		return error.empty() ? std::string("no answer") : error;
	}
	return body.is_object() ? body.value("message", std::string(ok ? "ok" : "refused")) : std::string("refused");
}

std::string WorldRowsSql()
{
	return fmt::format(
		"SELECT `holder_id`, `role`, TIMESTAMPDIFF(MICROSECOND, `heartbeat_at`, NOW(3)) DIV 1000, `machine`, `pid`, "
		"`build`, `epoch` FROM `hs_holders` WHERE `kind` = {} ORDER BY `holder_id`",
		hs::world_leader::kKindWorld
	);
}

bool ParseOptions(const json& body, Options& out, std::string& error)
{
	out = Options{};
	if (!body.is_object()) {
		error = "the body is a JSON object";
		return false;
	}
	static const std::set<std::string> known{
		"force", "standby", "node", "release", "any_build", "restart_ucs", "restart_login", "standby_wait_s", "leader_wait_s",
		"serving_wait_s",
	};
	for (const auto& [k, v] : body.items()) {
		if (!known.count(k)) {
			error = "unknown field " + k;
			return false;
		}
	}
	if (!GetBool(body, "force", out.force, error) || !GetString(body, "standby", out.standby, error) ||
		!GetString(body, "node", out.node, error) || !GetString(body, "release", out.release, error) ||
		!GetBool(body, "any_build", out.any_build, error) || !GetBool(body, "restart_ucs", out.restart_ucs, error) || !GetBool(body, "restart_login", out.restart_login, error) ||
		!GetSeconds(body, "standby_wait_s", out.standby_wait_ms, error) ||
		!GetSeconds(body, "leader_wait_s", out.leader_wait_ms, error) ||
		!GetSeconds(body, "serving_wait_s", out.serving_wait_ms, error)) {
		return false;
	}
	if (!out.standby.empty() && !ValidName(out.standby)) {
		error = "standby is a process name (a-z 0-9 _ . -)";
		return false;
	}
	if (!out.release.empty() && !ValidRelease(out.release)) {
		error = "release is a release folder's name";
		return false;
	}
	if (!out.release.empty() && !out.standby.empty()) {
		error = "give release or standby, not both: a release's standby is world-<sha7>";
		return false;
	}
	if (!out.release.empty() && out.force) {
		error = "force hands over with no standby; with release the standby on that release is the new leader";
		return false;
	}
	return true;
}

std::string ReleaseStandbyName(const std::string& release)
{
	if (!ValidRelease(release)) {
		return {};
	}
	std::string tail = IsHex40(release) ? release.substr(0, 7) : release.substr(0, 32);
	for (auto& c : tail) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return "world-" + tail;
}

json ReleaseStandbySpec(const std::string& release)
{
	return json{
		{"name", ReleaseStandbyName(release)},
		{"release", release},
		{"bin", "world"},
		{"restart", "always"},
		{"stop_timeout_s", 30},
	};
}

static std::vector<Proc> ProcsWhere(const json& nodes, bool commandable_only, const std::function<bool(const json&)>& want)
{
	std::vector<Proc> out;
	if (!nodes.is_object() || !nodes.contains("nodes") || !nodes["nodes"].is_array()) {
		return out;
	}
	for (const auto& n : nodes["nodes"]) {
		if (!n.is_object() || !n.contains("processes") || !n["processes"].is_array()) {
			continue;
		}
		if (commandable_only && (!n.value("connected", false) || !n.value("compatible", true))) {
			continue;
		}
		for (const auto& p : n["processes"]) {
			if (p.is_object() && want(p)) {
				out.push_back({n.value("node", std::string()), n.value("machine", std::string()), p});
			}
		}
	}
	return out;
}

std::vector<Proc> WorldProcs(const json& nodes, bool commandable_only)
{
	return ProcsWhere(nodes, commandable_only, [](const json& p) { return BinName(p) == "world"; });
}

std::vector<Proc> ProcsByBin(const json& nodes, const std::string& bin)
{
	return ProcsWhere(nodes, true, [&bin](const json& p) { return BinName(p) == bin; });
}

std::optional<Proc> ProcOfRow(const json& nodes, const WorldRow& row)
{
	if (row.pid == 0) {
		return std::nullopt;
	}
	const auto procs = WorldProcs(nodes, false);
	for (auto& p : procs) {
		if ((p.machine.empty() || row.machine.empty() || p.machine == row.machine) &&
			p.proc.value("pid", 0) == static_cast<int>(row.pid)) {
			return p;
		}
	}
	// world's row names the machine by its host name, hs-node by node.machine (the test server: "bad449cb5424" and
	// "hst"; wave 14 live run). When every world process is on one machine and none of them carries the row's name, the
	// name is only spelled differently: the single process with that pid is the row's. With more machines a pid alone
	// says nothing.
	if (procs.empty()) {
		return std::nullopt;
	}
	for (auto& p : procs) {
		if (p.machine == row.machine || p.machine != procs.front().machine) {
			return std::nullopt;
		}
	}
	for (auto& p : procs) {
		if (p.proc.value("pid", 0) == static_cast<int>(row.pid)) {
			return p;
		}
	}
	return std::nullopt;
}

json Result::ToJson() const
{
	auto ms = [](int64_t v) { return v < 0 ? json(nullptr) : json(v); };
	return json{
		{"result", result},
		{"stage", stage},
		{"message", message},
		{"old_leader", old_leader},
		{"new_leader", new_leader.empty() ? json(nullptr) : json(new_leader)},
		{"new_build", new_build.empty() ? json(nullptr) : json(new_build)},
		{"standby_started", standby_started.empty() ? json(nullptr) : json(standby_started)},
		{"standbys_stopped", standbys_stopped},
		{"standby_ready_ms", ms(standby_ready_ms)},
		{"handover_reply_ms", ms(handover_reply_ms)},
		{"leader_ms", ms(leader_ms)},
		{"serving_ms", ms(serving_ms)},
		{"target_ms", kTargetMs},
		{"within_target", leader_ms >= 0 && leader_ms < static_cast<int64_t>(kTargetMs)},
		{"hosts", hosts < 0 ? json(nullptr) : json(hosts)},
		{"restarted", restarted},
		{"errors", errors},
		{"steps", steps},
	};
}

// ---- the run ----

namespace {

struct State : std::enable_shared_from_this<State> {
	Env&                         env;
	Options                      o;
	std::function<void(Result)>  done;
	Result                       r;
	uint64_t                     t_start      = 0;
	uint64_t                     t_standby    = 0; // the standby's start was asked
	uint64_t                     t_handover   = 0;
	uint64_t                     deadline     = 0;
	std::string                  target_entry;     // node/name of the standby this run started (with release: the leader to be)
	std::string                  target_node, target_name;
	int                          target_pid   = 0;
	std::string                  target_holder;    // the started standby's row, once seen
	WorldRow                     leader_row;
	bool                         link_seen_down = false;
	bool                         finished       = false;

	State(Env& e, Options opts, std::function<void(Result)> d) : env(e), o(std::move(opts)), done(std::move(d)) {}

	uint64_t Since(uint64_t t) { return env.NowMs() - t; }

	void Step(const std::string& what)
	{
		r.steps.push_back(fmt::format("{} {}", Since(t_start), what));
		env.Note(fmt::format("[world.handover] {}", what));
	}

	void Finish(const std::string& result, const std::string& stage, const std::string& message)
	{
		if (finished) {
			return;
		}
		finished  = true;
		r.result  = result;
		r.stage   = stage;
		r.message = message;
		Step(fmt::format("{} at {}: {}", result, stage, message));
		auto d = std::move(done);
		d(r);
	}

	// ---- 1. read ----
	void Start()
	{
		t_start = env.NowMs();
		Step(fmt::format("start{}{}{}", o.release.empty() ? "" : " (release " + o.release + ")",
			o.force ? " (forced)" : "", o.standby.empty() ? "" : " (standby entry " + o.standby + ")"));
		auto self = shared_from_this();
		env.ReadWorlds([self](std::optional<std::vector<WorldRow>> rows) { self->Read(rows); });
	}

	static const WorldRow* Leader(const std::vector<WorldRow>& rows)
	{
		for (const auto& w : rows) {
			if (w.role == hs::world_leader::kRoleLeader && w.Alive()) {
				return &w;
			}
		}
		return nullptr;
	}

	// a row of another build than the leader's (both known)
	bool OtherBuild(const WorldRow& w) const
	{
		return !w.build.empty() && !leader_row.build.empty() && w.build != leader_row.build;
	}

	// the leader row is not the old leader's process: another holder id, or the same id in a new process (a forced
	// handover's entry, restarted by hs-node, comes back with the old id)
	bool NewLeader(const WorldRow& w) const
	{
		if (w.holder_id != leader_row.holder_id) {
			return true;
		}
		return (w.epoch != 0 && leader_row.epoch != 0 && w.epoch != leader_row.epoch) ||
			(w.pid != 0 && leader_row.pid != 0 && w.pid != leader_row.pid);
	}

	bool Targeted() const { return !o.release.empty() || !o.standby.empty(); }

	static std::vector<WorldRow> Standbys(const std::vector<WorldRow>& rows, const std::string& leader)
	{
		std::vector<WorldRow> out;
		for (const auto& w : rows) {
			if (w.role == hs::world_leader::kRoleStandby && w.Alive() && w.holder_id != leader) {
				out.push_back(w);
			}
		}
		return out;
	}

	void Read(const std::optional<std::vector<WorldRow>>& rows)
	{
		if (!rows) {
			Finish("failed", "read", "cannot read the world rows of hs_holders");
			return;
		}
		const auto* leader = Leader(*rows);
		if (!leader) {
			Finish("refused", "read", "no world leads (no hs_holders world row with role 1 heartbeated within 5 s)");
			return;
		}
		r.old_leader     = leader->holder_id;
		leader_row       = *leader;
		const auto ready = Standbys(*rows, leader->holder_id);
		Step(fmt::format("leader {} (build {}), {} standby ready", leader->holder_id, leader->build, ready.size()));

		if (!o.standby.empty()) {
			// a named entry must exist, and must not be the leader's own, whether or not it is needed
			const auto nodes       = env.Nodes();
			const auto leader_proc = ProcOfRow(nodes, leader_row);
			bool       found       = false;
			for (auto& p : WorldProcs(nodes)) {
				if (p.proc.value("name", std::string()) != o.standby || (!o.node.empty() && p.node != o.node)) {
					continue;
				}
				if (leader_proc && leader_proc->node == p.node &&
					leader_proc->proc.value("name", std::string()) == o.standby) {
					Finish("refused", "standby", fmt::format("{} is the leading world, not a standby", o.standby));
					return;
				}
				found = true;
			}
			if (!found) {
				Finish("refused", "standby", fmt::format("no world entry {} on a connected node", o.standby));
				return;
			}
		}
		if (!o.release.empty()) {
			StartReleaseStandby();
			return;
		}
		if (!o.standby.empty()) {
			// the named entry leads next: started if needed, then every other standby stopped (StopOtherStandbys)
			StartStandby();
			return;
		}
		if (!o.any_build) {
			// any ready standby may take the lock: each must run the leader's build
			std::vector<std::string> other;
			for (const auto& w : ready) {
				if (OtherBuild(w)) {
					other.push_back(fmt::format("{} (build {})", w.holder_id, w.build));
				}
			}
			if (!other.empty()) {
				Finish("refused", "standby", fmt::format("the leader runs build {}, but standby {} runs another: a "
					"world of another build leads only with \"release\", or with \"any_build\" (stop that standby to "
					"keep this build)", leader_row.build, fmt::join(other, ", ")));
				return;
			}
		}
		if (!ready.empty() || o.force) {
			r.standby_ready_ms = 0;
			SendHandover();
			return;
		}
		StartStandby();
	}

	// ---- 2. standby ----
	void StartReleaseStandby()
	{
		const auto nodes = env.Nodes();
		std::string node = o.node;
		if (node.empty()) {
			// the node that runs the leader's process, else the only commandable node
			std::set<std::string> with_world;
			for (const auto& p : WorldProcs(nodes)) {
				with_world.insert(p.node);
			}
			if (with_world.size() == 1) {
				node = *with_world.begin();
			}
		}
		if (node.empty()) {
			Finish("refused", "standby", "no node (or more than one) runs world: name one with \"node\"");
			return;
		}
		auto spec   = ReleaseStandbySpec(o.release);
		target_node = node;
		target_name = spec.value("name", std::string());
		StartEntry(spec);
	}

	void StartStandby()
	{
		const auto nodes = env.Nodes();
		const auto        leader_proc = ProcOfRow(nodes, leader_row);
		auto is_leader = [&leader_proc](const Proc& p) {
			return leader_proc && leader_proc->node == p.node &&
				leader_proc->proc.value("name", std::string()) == p.proc.value("name", std::string());
		};
		std::vector<Proc> candidates;
		for (auto& p : WorldProcs(nodes)) {
			if (!o.node.empty() && p.node != o.node) {
				continue;
			}
			const auto name = p.proc.value("name", std::string());
			if (is_leader(p)) {
				if (name == o.standby) {
					Finish("refused", "standby", fmt::format("{} is the leading world, not a standby", name));
					return;
				}
				continue;
			}
			if (!o.standby.empty() ? name == o.standby : p.proc.value("state", std::string()) != "running") {
				candidates.push_back(p);
			}
		}
		if (candidates.empty()) {
			if (!o.standby.empty()) {
				Finish("refused", "standby", fmt::format("no world entry {} on a connected node", o.standby));
				return;
			}
			// a world entry that runs but has no row yet (a standby starting) is waited for
			bool starting = false;
			for (auto& p : WorldProcs(nodes)) {
				starting = starting || (!is_leader(p) && p.proc.value("uptime_s", 0) < 30);
			}
			if (!starting) {
				Finish("refused", "standby", "no standby world is ready and hs-node has no world entry to start: add a "
					"second world entry (world-b) to node.processes, or send \"release\" or \"force\"");
				return;
			}
			Step("a world entry started less than 30 s ago: waiting for its standby row");
			t_standby = env.NowMs();
			deadline  = t_standby + o.standby_wait_ms;
			PollStandby();
			return;
		}
		if (candidates.size() > 1 && o.standby.empty()) {
			std::sort(candidates.begin(), candidates.end(), [](const Proc& a, const Proc& b) {
				return a.proc.value("name", std::string()) < b.proc.value("name", std::string());
			});
		}
		const auto& c = candidates.front();
		target_node   = c.node;
		target_name   = c.proc.value("name", std::string());
		if (c.proc.value("state", std::string()) == "running") {
			// named and running already: wait for it to show as a standby
			target_pid   = c.proc.value("pid", 0);
			target_entry = target_node + "/" + target_name;
			Step(fmt::format("standby entry {} runs (pid {}): waiting for its standby row", target_entry, target_pid));
			t_standby = env.NowMs();
			deadline  = t_standby + o.standby_wait_ms;
			PollStandby();
			return;
		}
		StartEntry(json{{"name", target_name}});
	}

	void StartEntry(json fields)
	{
		target_entry = target_node + "/" + target_name;
		Step(fmt::format("start {} on node {}", target_name, target_node));
		t_standby = env.NowMs();
		auto self = shared_from_this();
		env.NodeRequest(target_node, nproto::op::kStart, std::move(fields), [self](Env::Answer a) {
			if (self->finished) {
				return;
			}
			if (!a.ok) {
				// "running" already (a start of a running entry) is fine: its pid is in the table
				const auto why = a.Why();
				if (!(a.answered && why.find("running") != std::string::npos)) {
					self->Finish("failed", "standby", fmt::format("hs-node did not start {}: {}", self->target_entry, why));
					return;
				}
			}
			self->r.standby_started = self->target_entry;
			self->target_pid        = a.body.is_object() ? a.body.value("pid", 0) : 0;
			self->Step(fmt::format("{} started (pid {})", self->target_entry, self->target_pid));
			self->deadline = self->t_standby + self->o.standby_wait_ms;
			self->PollStandby();
		}, 30000);
	}

	// the row of the standby this run started (by node machine and pid); any live standby when none was started
	std::optional<WorldRow> TargetRow(const std::vector<WorldRow>& rows, const std::string& leader)
	{
		const auto nodes = env.Nodes();
		for (const auto& w : Standbys(rows, leader)) {
			if (target_entry.empty()) {
				return w;
			}
			auto p = ProcOfRow(nodes, w);
			if (p && p->node == target_node && p->proc.value("name", std::string()) == target_name) {
				return w;
			}
			if (target_pid > 0 && w.pid == static_cast<uint32_t>(target_pid)) {
				return w;
			}
		}
		return std::nullopt;
	}

	void PollStandby()
	{
		auto self = shared_from_this();
		env.ReadWorlds([self](std::optional<std::vector<WorldRow>> rows) {
			if (self->finished) {
				return;
			}
			if (rows) {
				const auto* leader = Leader(*rows);
				if (!leader) {
					self->Finish("failed", "standby", "the leader's row stopped heartbeating while the standby started");
					return;
				}
				if (leader->holder_id != self->r.old_leader) {
					self->Finish("failed", "standby", fmt::format("another world ({}) leads now; nothing was handed over",
						leader->holder_id));
					return;
				}
				if (auto t = self->TargetRow(*rows, leader->holder_id)) {
					self->target_holder      = t->holder_id;
					self->r.standby_ready_ms = static_cast<int64_t>(self->Since(self->t_standby));
					self->Step(fmt::format("standby {} ready after {} ms (build {})", t->holder_id,
						self->r.standby_ready_ms, t->build));
					if (self->o.release.empty() && !self->o.any_build && self->OtherBuild(*t)) {
						self->Finish("refused", "standby", fmt::format("standby {} runs build {}, the leader {}: a world "
							"of another build leads only with \"release\", or with \"any_build\"; {} still runs as a "
							"standby", t->holder_id, t->build, self->leader_row.build,
							self->target_entry.empty() ? t->holder_id : self->target_entry));
						return;
					}
					if (self->Targeted()) {
						self->StopOtherStandbys(*rows, leader->holder_id);
					}
					else {
						self->SendHandover();
					}
					return;
				}
			}
			if (self->env.NowMs() >= self->deadline) {
				self->Finish("failed", "standby", fmt::format("no standby row{} within {} s", self->target_entry.empty() ? ""
					: " for " + self->target_entry, self->o.standby_wait_ms / 1000));
				return;
			}
			self->env.After(self->o.poll_ms, [self] { self->PollStandby(); });
		});
	}

	// with a target (release or standby): no other standby (an old-build one, or just another) may take the lock first
	void StopOtherStandbys(const std::vector<WorldRow>& rows, const std::string& leader)
	{
		const auto nodes = env.Nodes();
		std::vector<Proc> stop;
		for (const auto& w : Standbys(rows, leader)) {
			if (w.holder_id == target_holder) {
				continue;
			}
			auto p = ProcOfRow(nodes, w);
			if (!p) {
				Finish("refused", "standby", fmt::format("standby {} (machine {}, pid {}) is no process of a connected "
					"node, so it cannot be stopped and may take the lead before {}", w.holder_id, w.machine, w.pid,
					target_holder));
				return;
			}
			stop.push_back(*p);
		}
		if (stop.empty()) {
			SendHandover();
			return;
		}
		auto self    = shared_from_this();
		auto pending = std::make_shared<size_t>(stop.size());
		for (const auto& p : stop) {
			const auto entry = p.node + "/" + p.proc.value("name", std::string());
			Step("stop standby " + entry + " (only " + target_holder + " may take the lead)");
			env.NodeRequest(p.node, nproto::op::kStop, json{{"name", p.proc.value("name", std::string())}},
				[self, entry, pending](Env::Answer a) {
					if (self->finished) {
						return;
					}
					if (a.ok) {
						self->r.standbys_stopped.push_back(entry);
					}
					else {
						self->r.errors.push_back(fmt::format("stop {}: {}", entry, a.Why()));
					}
					if (--*pending == 0) {
						if (!self->r.errors.empty()) {
							self->Finish("failed", "standby", "another standby could not be stopped");
							return;
						}
						self->SendHandover();
					}
				}, 60000);
		}
	}

	// ---- 3. handover ----
	void SendHandover()
	{
		if (!env.WorldConnected()) {
			// nothing can be sent: waiting for the leader rows would only time out (wave 14 live run: a handover right
			// after a restart, before hs-control's link to world was up, failed at leader after 30 s)
			Finish("refused", "handover", "hs-control's link to world is not up: nothing was sent; try again once it is");
			return;
		}
		json body{{"op", hs::cluster::op::kWorldHandover}};
		if (o.force) {
			body["force"] = true;
		}
		if (!o.admin.empty()) {
			body["admin"] = o.admin;
		}
		if (!o.source.empty()) {
			body["source"] = o.source;
		}
		Step("world.handover sent to " + r.old_leader);
		t_handover     = env.NowMs();
		link_seen_down = !env.WorldConnected();
		auto self      = shared_from_this();
		env.Handover(body, [self](Env::Answer a) {
			if (self->finished) {
				return;
			}
			self->r.handover_reply_ms = static_cast<int64_t>(self->Since(self->t_handover));
			if (a.answered && !a.ok) {
				self->Finish("refused", "handover", "world refused: " + a.Why());
				return;
			}
			if (a.answered) {
				self->r.hosts = a.body.is_object() ? a.body.value("hosts", int64_t(-1)) : -1;
				self->Step(fmt::format("world answered done after {} ms ({} zone servers told)",
					self->r.handover_reply_ms, self->r.hosts));
			}
			else {
				// it may have run: the rows say
				self->r.errors.push_back("world.handover unanswered: " + a.Why());
				self->Step("world.handover unanswered (" + a.Why() + "): the leader rows decide");
			}
			self->deadline = self->t_handover + self->o.leader_wait_ms;
			self->PollLeader();
		}, o.handover_wait_ms);
	}

	// ---- 4. leader ----
	void PollLeader()
	{
		NoteLink();
		auto self = shared_from_this();
		env.ReadWorlds([self](std::optional<std::vector<WorldRow>> rows) {
			if (self->finished) {
				return;
			}
			if (rows) {
				const auto* leader = Leader(*rows);
				if (leader && self->NewLeader(*leader)) {
					self->r.leader_ms  = static_cast<int64_t>(self->Since(self->t_handover));
					self->r.new_leader = leader->holder_id;
					self->r.new_build  = leader->build;
					self->Step(fmt::format("{} leads after {} ms (build {}){}", leader->holder_id, self->r.leader_ms,
						leader->build, self->r.leader_ms < static_cast<int64_t>(kTargetMs) ? "" : ": over the 5 s target"));
					if (self->Targeted() && !self->target_holder.empty() && leader->holder_id != self->target_holder) {
						self->Finish("failed", "leader", fmt::format("{} leads, not the {} standby {}", leader->holder_id,
							self->o.release.empty() ? "named" : "release's", self->target_holder));
						return;
					}
					if (self->o.release.empty() && !self->o.any_build && self->OtherBuild(*leader)) {
						self->r.errors.push_back(fmt::format("the new leader runs build {}, the old leader ran {}",
							leader->build, self->leader_row.build));
					}
					self->deadline = self->t_handover + self->o.serving_wait_ms;
					self->PollServing();
					return;
				}
			}
			if (self->env.NowMs() >= self->deadline) {
				self->Finish("failed", "leader", fmt::format("no other world led within {} s of the handover",
					self->o.leader_wait_ms / 1000));
				return;
			}
			self->env.After(self->o.poll_ms, [self] { self->PollLeader(); });
		});
	}

	// ---- 5. serving ----
	void NoteLink()
	{
		if (!env.WorldConnected()) {
			link_seen_down = true;
		}
	}

	void PollServing()
	{
		NoteLink();
		if (link_seen_down && env.WorldConnected()) {
			r.serving_ms = static_cast<int64_t>(Since(t_handover));
			Step(fmt::format("hs-control's link to world is up again after {} ms", r.serving_ms));
			Restarts();
			return;
		}
		if (env.NowMs() >= deadline) {
			// the handover itself is done: the new leader leads; it is still booting
			r.errors.push_back(fmt::format("the new leader did not take hs-control's link within {} s",
				o.serving_wait_ms / 1000));
			Step("the new leader is not serving yet");
			Restarts();
			return;
		}
		auto self = shared_from_this();
		env.After(o.poll_ms, [self] { self->PollServing(); });
	}

	// ---- 6. restart ----
	void Restarts()
	{
		const auto nodes = env.Nodes();
		std::vector<Proc> list;
		if (o.restart_ucs) {
			for (auto& p : ProcsByBin(nodes, "ucs")) {
				list.push_back(p);
			}
		}
		if (o.restart_login) {
			for (auto& p : ProcsByBin(nodes, "loginserver")) {
				list.push_back(p);
			}
		}
		if (list.empty()) {
			if (o.restart_ucs || o.restart_login) {
				r.errors.push_back("no ucs or loginserver entry on a connected node to restart");
			}
			Done();
			return;
		}
		auto self    = shared_from_this();
		auto pending = std::make_shared<size_t>(list.size());
		for (const auto& p : list) {
			const auto entry = p.node + "/" + p.proc.value("name", std::string());
			Step("restart " + entry);
			json request{{"name", p.proc.value("name", std::string())}};
			const auto release = o.source == "deploy" ? o.release : std::string();
			if (!release.empty()) {
				request["service_release"] = release;
			}
			env.NodeRequest(p.node, nproto::op::kRestart, request,
				[self, entry, pending, release](Env::Answer a) {
					if (self->finished) {
						return;
					}
					if (a.ok && !release.empty() && a.body.value("release", std::string()) != release) {
						self->r.errors.push_back(entry + " did not switch to " + release);
					}
					else if (a.ok) {
						self->r.restarted.push_back(entry);
					}
					else {
						self->r.errors.push_back(fmt::format("restart {}: {}", entry, a.Why()));
					}
					if (--*pending == 0) {
						self->Done();
					}
				}, 60000);
		}
	}

	void Done()
	{
		Finish("done", "done", fmt::format("{} handed over to {} in {} ms{}", r.old_leader, r.new_leader, r.leader_ms,
			r.errors.empty() ? "" : fmt::format(" ({} warnings)", r.errors.size())));
	}
};

} // namespace

void Run(Env& env, Options options, std::function<void(Result)> done)
{
	auto s = std::make_shared<State>(env, std::move(options), std::move(done));
	s->Start();
}

} // namespace hs::control::world_restart
