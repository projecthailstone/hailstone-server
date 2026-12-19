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
#include "hs-control/deploy_run.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>

namespace hs::control::deploy {

namespace {

using json = nlohmann::json;

std::string Str(const json& j, const char* key)
{
	const auto it = j.is_object() ? j.find(key) : j.end();
	return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int64_t I64(const json& j, const char* key)
{
	const auto it = j.is_object() ? j.find(key) : j.end();
	return it != j.end() && it->is_number_integer() ? it->get<int64_t>() : 0;
}

uint32_t U32(const json& j, const char* key)
{
	const auto it = j.is_object() ? j.find(key) : j.end();
	return it != j.end() && it->is_number_integer() && it->get<int64_t>() >= 0 ? it->get<uint32_t>() : 0u;
}

std::string ZoneKey(const std::string& zone, uint32_t instance_id)
{
	return instance_id == 0 ? zone : fmt::format("{}:{}", zone, instance_id);
}

bool Running(const std::string& state)
{
	return state == "running" || state == "stopping" || state == "waiting" || state == "backoff";
}

std::string Short(const std::string& release)
{
	return release.substr(0, 12);
}

} // namespace

// --- RunSpec ---

json RunSpec::Json() const
{
	return json{
		{"id", id},
		{"from", from},
		{"to", to},
		{"canary_zone", canary_zone},
		{"canary_instance", canary_instance},
		{"canary_process", canary_process},
		{"hold", hold},
		{"layouts_differ", layouts_differ},
		{"data_entries", data_entries},
		{"canary_minutes", canary_minutes}, {"full_roll", full_roll}, {"zones_only", zones_only},
		{"cold_ok", cold_ok}, {"rollback_minutes", rollback_minutes}, {"parallel_moves", parallel_moves},
		{"mode", mode},
		{"by", by},
		{"source", source},
	};
}

bool RunSpec::Parse(const json& j, RunSpec& out, std::string& error)
{
	out = RunSpec{};
	if (!j.is_object() || !j.contains("id") || !j["id"].is_number_integer() || Str(j, "from").empty() ||
	    Str(j, "to").empty()) {
		error = "the plan step holds no run (id, from, to): not a deploy D5-6b started";
		return false;
	}
	out.id              = j["id"].get<uint64_t>();
	out.from            = Str(j, "from");
	out.to              = Str(j, "to");
	out.canary_zone     = Str(j, "canary_zone");
	out.canary_instance = U32(j, "canary_instance");
	out.canary_process  = Str(j, "canary_process");
	out.full_roll = j.value("full_roll", false);
	out.zones_only = j.value("zones_only", false);
	out.cold_ok = j.value("cold_ok", false);
	out.rollback_minutes = j.value("rollback_minutes", 30);
	out.parallel_moves = j.value("parallel_moves", 2);
	out.hold            = j.value("hold", false);
	out.layouts_differ  = j.value("layouts_differ", false);
	out.data_entries    = j.value("data_entries", false);
	out.canary_minutes  = static_cast<int>(I64(j, "canary_minutes"));
	out.mode            = Str(j, "mode").empty() ? std::string("shadow") : Str(j, "mode");
	out.by              = Str(j, "by");
	out.source          = Str(j, "source");
	return true;
}

RunSpec SpecOf(uint64_t id, const Plan& plan, const json& t_manifest, const Settings& settings, const std::string& by,
               const std::string& source)
{
	(void) t_manifest;
	RunSpec s;
	s.id   = id;
	s.from = plan.from;
	s.to   = plan.to;
	s.full_roll = true;
	s.zones_only = plan.options.zones_only;
	s.cold_ok = plan.options.cold_ok;
	s.rollback_minutes = settings.rollback_minutes;
	s.parallel_moves = settings.parallel_moves;
	if (plan.canary) {
		s.canary_zone     = plan.canary->short_name;
		s.canary_instance = plan.canary->instance;
		s.canary_process  = plan.canary_host;
	}
	const Row* layout = plan.Find("content_layout");
	const bool hashes_differ = layout && layout->data.is_object() && Str(layout->data, "r") != Str(layout->data, "t");
	s.layouts_differ = plan.publishes_held && hashes_differ;
	s.hold           = plan.publishes_held || plan.options.hold_publishes;
	s.data_entries   = plan.migrations.is_object() && plan.migrations.contains("data") &&
	                   plan.migrations["data"].is_array() && !plan.migrations["data"].empty();
	s.canary_minutes = plan.options.canary_minutes >= 0 ? plan.options.canary_minutes : settings.canary_minutes;
	s.mode           = plan.options.mode.empty() ? std::string("shadow") : plan.options.mode;
	s.by             = by;
	s.source         = source;
	return s;
}

// --- Run: records ---

Run::Run(Io io, RunSpec spec) : m_io(std::move(io)), m_spec(std::move(spec))
{
	BuildTasks();
}

Run::Run(Io io, RunSpec spec, int next_seq, int64_t now_ms) : Run(std::move(io), std::move(spec))
{
	m_next_seq   = std::max(1, next_seq);
	m_now_ms     = now_ms;
	m_started_ms = now_ms;
	Note(false, fmt::format("Deploy {}: {} -> {} started by {} (canary {}, {} min{}{})", m_spec.id, Short(m_spec.from),
	                        Short(m_spec.to), m_spec.by, m_spec.canary_zone.empty() ? std::string("none") :
	                        ZoneKey(m_spec.canary_zone, m_spec.canary_instance), m_spec.canary_minutes,
	                        m_spec.hold ? ", publishes held" : "", m_spec.layouts_differ ? ", T's segments built" : ""));
}

void Run::BuildTasks()
{
	m_tasks.clear();
	for (const auto& [phase, target] : std::vector<std::pair<const char*, const char*>>{
	         {"expand", ""}, {"control", ""}, {"segments", "hold"}, {"segments", "build"}, {"canary", "start"},
	         {"canary", "move"}, {"canary", "watch"}, {"roll", ""}}) {
		Task t;
		t.phase  = phase;
		t.target = target;
		m_tasks.push_back(std::move(t));
	}
	if (m_spec.full_roll) {
		m_tasks.push_back(Task{"world", ""});
		m_tasks.push_back(Task{"observe", ""});
		for (const auto* target : {"switch", "data", "contract", "retire", "hold"}) {
			m_tasks.push_back(Task{"commit", target});
		}
	}
	m_rollback_from = m_tasks.size();
	if (m_spec.full_roll) {
		m_tasks.push_back(Task{"rollback", "world"});
		m_tasks.push_back(Task{"rollback", "hosts"});
	}
	for (const auto* target : {"move-back", "stop", "retire", "hold"}) {
		Task t;
		t.phase  = "rollback";
		t.target = target;
		m_tasks.push_back(std::move(t));
	}
}

std::unique_ptr<Run> Run::Resume(Io io, const json& deploy, int64_t now_ms, std::string& error)
{
	if (!deploy.is_object() || !deploy.contains("steps") || !deploy["steps"].is_array()) {
		error = "no deploy record";
		return nullptr;
	}
	json spec_j;
	int  max_seq = 0;
	for (const auto& st : deploy["steps"]) {
		max_seq = std::max<int>(max_seq, static_cast<int>(I64(st, "seq")));
		if (Str(st, "phase") == "plan" && st.contains("detail") && st["detail"].is_object() && st["detail"].contains("run")) {
			spec_j = st["detail"]["run"];
		}
	}
	RunSpec spec;
	if (!RunSpec::Parse(spec_j, spec, error)) {
		return nullptr;
	}
	std::unique_ptr<Run> run(new Run(std::move(io), std::move(spec)));
	run->m_next_seq   = max_seq + 1;
	run->m_now_ms     = now_ms;
	run->m_started_ms = deploy.contains("started_at") && deploy["started_at"].is_number()
		? static_cast<int64_t>(deploy["started_at"].get<double>() * 1000) : now_ms;
	// the latest row of each (phase, target)
	for (const auto& st : deploy["steps"]) {
		auto* t = run->Find(Str(st, "phase"), Str(st, "target"));
		if (!t || I64(st, "seq") < t->seq) {
			continue;
		}
		t->seq        = static_cast<int>(I64(st, "seq"));
		t->state      = Str(st, "state").empty() ? std::string("pending") : Str(st, "state");
		t->detail     = st.contains("detail") && st["detail"].is_object() ? st["detail"] : json::object();
		t->started_ms = st.contains("started_at") && st["started_at"].is_number()
			? static_cast<int64_t>(st["started_at"].get<double>() * 1000) : now_ms;
		t->ended_ms   = st.contains("ended_at") && st["ended_at"].is_number()
			? static_cast<int64_t>(st["ended_at"].get<double>() * 1000) : 0;
	}
	const auto state = Str(deploy, "state");
	run->m_rolling   = state == "rolling_back";
	for (size_t i = run->m_rollback_from; i < run->m_tasks.size(); ++i) {
		if (run->m_tasks[i].state != "pending") {
			run->m_rolling = true; // a rollback had begun
		}
	}
	if (run->m_rolling) {
		if (auto* r = run->Find("rollback", "move-back"); r && r->detail.contains("reason")) {
			run->m_rollback_reason = Str(r->detail, "reason");
		}
	}
	// a forward step failed and the rollback had not been recorded yet (hs-control stopped between the two): it begins
	if (!run->m_rolling && (!run->m_spec.full_roll || run->Find("commit", "switch")->state != "done")) {
		for (size_t i = 0; i < run->m_rollback_from; ++i) {
			const auto& t = run->m_tasks[i];
			if (t.state == "failed") {
				run->m_tasks[i].asked = false;
				run->Note(true, fmt::format("Deploy {}: {} {} had failed: the rollback begins", run->m_spec.id, t.phase,
				                            t.target));
				run->StartRollback(fmt::format("{}{}{}: {}", t.phase, t.target.empty() ? "" : " ", t.target,
				                               Str(t.detail, "message")), true, now_ms);
				break;
			}
		}
	}
	const auto* roll = run->Find("roll", "");
	run->m_waiting   = !run->m_spec.full_roll && !run->m_rolling && roll && roll->state == "running";
	run->m_paused    = state == "paused" && !run->m_waiting;
	run->m_state     = run->m_rolling ? "rolling_back" : (state == "paused" ? "paused" : "running");
	// a failed rollback step is run again only when asked (POST rollback)
	for (size_t i = run->m_rollback_from; i < run->m_tasks.size(); ++i) {
		if (run->m_tasks[i].state == "failed") {
			run->m_paused = true;
			run->m_state  = "paused";
		}
	}
	run->Note(true, fmt::format("Deploy {}: hs-control restarted; the deploy goes on ({}{})", run->m_spec.id,
	                            run->m_state, run->Current() ? fmt::format(", at {} {}", run->Current()->phase,
	                            run->Current()->target) : std::string()));
	return run;
}

Run::Task* Run::Find(const std::string& phase, const std::string& target)
{
	for (auto& t : m_tasks) {
		if (t.phase == phase && t.target == target) {
			return &t;
		}
	}
	return nullptr;
}

Run::Task* Run::Current()
{
	const size_t from = m_rolling ? m_rollback_from : 0;
	const size_t to   = m_rolling ? m_tasks.size() : m_rollback_from;
	for (size_t i = from; i < to; ++i) {
		auto& t = m_tasks[i];
		if (t.state == "pending" || t.state == "running" || t.state == "failed") {
			return &t;
		}
	}
	return nullptr;
}

void Run::Write(Task& t)
{
	if (t.seq == 0) {
		t.seq = m_next_seq++;
	}
	if (m_io.save_step) {
		StepRecord r;
		r.phase      = t.phase;
		r.target     = t.target;
		r.state      = t.state;
		r.started_ms = t.started_ms;
		r.ended_ms   = t.ended_ms;
		r.detail     = t.detail;
		m_io.save_step(m_spec.id, t.seq, r);
	}
}

void Run::SaveRow(int64_t now_ms, const json& extra)
{
	if (!m_io.save_row) {
		return;
	}
	json row = extra;
	row["state"]  = m_state;
	row["active"] = Active();
	if (!Active()) {
		row["ended_ms"] = now_ms;
	}
	m_io.save_row(m_spec.id, row);
}

void Run::Begin(Task& t, int64_t now_ms)
{
	t.state      = "running";
	t.started_ms = now_ms;
	t.ended_ms   = 0;
	t.asked      = false;
	t.next_ms    = 0;
	Write(t);
	Note(false, fmt::format("Deploy {}: {}{}{}", m_spec.id, t.phase, t.target.empty() ? "" : " ", t.target));
	Publish(now_ms);
}

void Run::End(Task& t, const std::string& state, int64_t now_ms, const std::string& message)
{
	t.state    = state;
	t.ended_ms = now_ms;
	t.asked    = false;
	if (!message.empty()) {
		t.detail["message"] = message;
	}
	if (t.started_ms == 0) {
		t.started_ms = now_ms;
	}
	Write(t);
	Note(state == "failed", fmt::format("Deploy {}: {}{}{} {}{}", m_spec.id, t.phase, t.target.empty() ? "" : " ",
	                                    t.target, state, message.empty() ? std::string() : ": " + message));
	Publish(now_ms);
}

void Run::Note(bool warning, const std::string& line) const
{
	if (m_io.log) {
		m_io.log(warning, line);
	}
}

void Run::Publish(int64_t now_ms) const
{
	if (m_io.publish) {
		m_io.publish(m_spec.id, Json(now_ms));
	}
}

void Run::Audit(const std::string& action, const std::string& result, const std::string& message) const
{
	if (m_io.audit) {
		m_io.audit(action, result, message);
	}
}

json Run::Json(int64_t now_ms) const
{
	json steps = json::array();
	for (const auto& t : m_tasks) {
		if (t.state == "pending" && t.seq == 0) {
			continue;
		}
		steps.push_back(json{{"seq", t.seq}, {"phase", t.phase}, {"target", t.target}, {"state", t.state},
		                     {"detail", t.detail}});
	}
	json current = nullptr;
	for (const auto& t : m_tasks) {
		if (&t == const_cast<Run*>(this)->Current()) {
			current = json{{"phase", t.phase}, {"target", t.target}, {"state", t.state}};
		}
	}
	json out{
		{"id", m_spec.id},
		{"from", m_spec.from},
		{"to", m_spec.to},
		{"state", m_state},
		{"active", Active()},
		{"paused", m_paused},
		{"waiting", m_waiting ? json("roll") : json(nullptr)},
		{"rolling_back", m_rolling && Active()},
		{"message", m_message},
		{"current", current},
		{"run", m_spec.Json()},
		{"steps", steps},
		{"t_host", THost()},
		{"elapsed_s", m_started_ms ? (now_ms - m_started_ms) / 1000 : 0},
	};
	if (const auto* w = const_cast<Run*>(this)->Find("canary", "watch"); w && w->state == "running" &&
	    w->detail.contains("from_ms")) {
		const int64_t left = I64(w->detail, "from_ms") + static_cast<int64_t>(m_spec.canary_minutes) * 60000 - now_ms;
		out["canary_left_s"] = std::max<int64_t>(0, left / 1000);
	}
	if (!m_rollback_reason.empty()) {
		out["rollback_reason"] = m_rollback_reason;
	}
	return out;
}

// --- Run: the loop ---

void Run::Tick(int64_t now_ms)
{
	m_now_ms = now_ms;
	if (!Active()) {
		return;
	}
	// a canary that fails rolls back even while the deploy is paused (hot-patch-ops.md 7.4: automatic, 4.34)
	if (!m_rolling) {
		if (auto* w = Find("canary", "watch"); w && w->state == "running") {
			m_watched_ms = now_ms;
			StepWatch(*w, now_ms);
			if (m_rolling || !Active()) {
				return;
			}
		}
	}
	for (int guard = 0; guard < 32; ++guard) {
		auto* t = Current();
		if (!t) {
			if (m_rolling) {
				Finish("rolled_back", now_ms);
			} else if (m_spec.full_roll) {
				m_message = "committed " + m_spec.to;
				Finish("committed", now_ms);
			}
			return;
		}
		if (t->state == "failed") {
			return; // a failed rollback step waits for POST rollback
		}
		if (t->state == "pending") {
			if (m_paused) {
				return; // no new step starts while paused (7.4)
			}
			Begin(*t, now_ms);
		}
		const auto before_state = t->state;
		const auto before_index = t - m_tasks.data();
		const bool was_rolling  = m_rolling;
		if (t->phase == "expand") {
			StepExpand(*t, now_ms);
		}
		else if (t->phase == "control") {
			End(*t, "skipped", now_ms, "T's control_api and node_protocol are this hs-control's: it stays on R until "
			                           "commit (7.3)");
		}
		else if (t->phase == "segments" && t->target == "hold") {
			StepHold(*t, true, now_ms);
		}
		else if (t->phase == "segments" && t->target == "build") {
			if (!m_spec.layouts_differ) {
				End(*t, "skipped", now_ms, "the content layouts are the same: T reads R's segments");
			}
			else {
				StepShotTask(*t, "segments", {"content:build-segments"}, kSegmentsTimeoutS, now_ms);
			}
		}
		else if (t->phase == "canary" && t->target == "start") {
			StepStartT(*t, now_ms);
		}
		else if (t->phase == "canary" && t->target == "move") {
			StepMove(*t, now_ms);
		}
		else if (t->phase == "canary" && t->target == "watch") {
			if (m_watched_ms != now_ms) { // not run already by this tick's first pass
				StepWatch(*t, now_ms);
			}
		}
		else if (t->phase == "roll") {
			if (m_spec.full_roll) {
				StepRoll(*t, now_ms);
			} else {
				StepWait(*t, now_ms);
			}
		}
		else if (t->phase == "world" || t->target == "world") {
			StepWorld(*t, now_ms);
		}
		else if (t->target == "hosts") {
			StepRoll(*t, now_ms);
		}
		else if (t->phase == "observe") {
			StepObserve(*t, now_ms);
		}
		else if (t->phase == "commit") {
			if (t->target == "switch") {
				const auto error = m_io.commit ? m_io.commit(m_spec.from, m_spec.to) : "release switch unavailable";
				if (!error.empty()) {
					Fail(*t, error, now_ms);
				} else {
					End(*t, "done", now_ms, "current now names " + m_spec.to);
				}
			} else if (t->target == "hold") {
				StepHold(*t, false, now_ms);
			} else if (t->target == "retire") {
				if (m_spec.layouts_differ) {
					StepShotTask(*t, "retire-old", {"content:retire-layout", "own"}, kRetireTimeoutS, now_ms);
				} else {
					End(*t, "skipped", now_ms);
				}
			} else if (t->target == "data" && !m_spec.data_entries) {
				End(*t, "skipped", now_ms);
			} else {
				StepShotTask(*t, t->target, {"database:updates", "--phase", t->target}, kExpandTimeoutS, now_ms);
			}
		}
		else if (t->target == "move-back") {
			StepMoveBack(*t, now_ms);
		}
		else if (t->target == "stop") {
			StepStop(*t, now_ms);
		}
		else if (t->target == "retire") {
			StepRetire(*t, now_ms);
		}
		else if (t->phase == "rollback" && t->target == "hold") {
			StepHold(*t, false, now_ms);
		}
		if (!Active()) {
			return;
		}
		// go on at once only when the step ended (or a rollback began); a step still running waits for the next tick
		const bool ended = m_tasks[static_cast<size_t>(before_index)].state != before_state &&
		                   m_tasks[static_cast<size_t>(before_index)].state != "running";
		if (!(ended || was_rolling != m_rolling)) {
			return;
		}
	}
}

void Run::Fail(Task& t, const std::string& why, int64_t now_ms)
{
	End(t, "failed", now_ms, why);
	if (t.phase == "commit" && t.target != "switch") {
		// The pointer has changed. Never reverse a partially applied contract migration.
		m_message = "commit cleanup failed at " + t.target + ": " + why;
		m_paused = true;
		m_state = "paused";
		SaveRow(now_ms);
		Audit("deploy.commit", "failed", m_message);
		return;
	}
	if (t.phase == "rollback") {
		// the rollback stops here: still active (the hold stays), paused until POST rollback runs it again
		m_paused  = true;
		m_state   = "paused";
		m_message = fmt::format("rollback stopped at {}: {}; POST deploys/{}/rollback runs it again", t.target, why,
		                        m_spec.id);
		SaveRow(now_ms);
		Audit("deploy.rollback", "failed", m_message);
		Publish(now_ms);
		return;
	}
	StartRollback(fmt::format("{}{}{}: {}", t.phase, t.target.empty() ? "" : " ", t.target, why), true, now_ms);
}

void Run::StartRollback(const std::string& why, bool automatic, int64_t now_ms)
{
	++m_generation; // the forward steps' answers that come later are dropped
	// a forward one-shot still running is stopped (the retire step waits for it to end)
	for (size_t i = 0; i < m_rollback_from; ++i) {
		auto& t = m_tasks[i];
		if (t.state == "running") {
			for (json* d : {&t.detail, t.detail.contains("warmup") ? &t.detail["warmup"] : nullptr}) {
				if (d && !Str(*d, "process").empty() && m_io.stop_process) {
					const auto p = ProcOf(Str(*d, "node"), Str(*d, "process"));
					if (p.is_object() && Running(Str(p, "state"))) {
						m_io.stop_process(Str(*d, "node"), Str(*d, "process"), [](bool, const std::string&) {});
					}
				}
			}
			t.state    = "failed";
			t.ended_ms = now_ms;
			t.detail["message"] = "stopped by the rollback";
			Write(t);
		}
	}
	m_rolling         = true;
	m_waiting         = false;
	m_paused          = false;
	m_state           = "rolling_back";
	m_rollback_reason = why;
	m_message         = fmt::format("rolling back{}: {}", automatic ? " (automatic)" : "", why);
	if (auto* r = Find("rollback", "move-back")) {
		r->detail["reason"]    = why;
		r->detail["automatic"] = automatic;
	}
	if (m_io.reserve) {
		m_io.reserve({});
	}
	Note(true, fmt::format("Deploy {}: {}", m_spec.id, m_message));
	SaveRow(now_ms);
	Audit("deploy.rollback", "ok", m_message);
	Publish(now_ms);
}

void Run::Finish(const std::string& state, int64_t now_ms)
{
	m_state   = state;
	m_paused  = false;
	m_waiting = false;
	++m_generation;
	if (m_io.reserve) {
		m_io.reserve({});
	}
	if (state == "rolled_back") {
		m_message = fmt::format("rolled back: {}", m_rollback_reason);
	}
	SaveRow(now_ms);
	Note(state == "failed", fmt::format("Deploy {}: {} ({})", m_spec.id, state, m_message));
	Audit(state == "rolled_back" ? "deploy.rolled_back" : "deploy.end", state == "failed" ? "failed" : "ok",
	      m_message);
	Publish(now_ms);
}

// --- one-shot processes of T's world ---

std::string Run::NodeWithT() const
{
	const auto nodes = m_io.nodes ? m_io.nodes() : json::array();
	std::string first;
	for (const auto& n : nodes) {
		if (!n.value("connected", false) || !n.contains("releases") || !n["releases"].is_array()) {
			continue;
		}
		for (const auto& r : n["releases"]) {
			if (r.is_string() && r.get<std::string>() == m_spec.to) {
				if (first.empty()) {
					first = Str(n, "node");
				}
			}
		}
	}
	return first;
}

json Run::ProcOf(const std::string& node, const std::string& process) const
{
	const auto nodes = m_io.nodes ? m_io.nodes() : json::array();
	for (const auto& n : nodes) {
		if (Str(n, "node") != node || !n.contains("processes") || !n["processes"].is_array()) {
			continue;
		}
		for (const auto& p : n["processes"]) {
			if (Str(p, "name") == process) {
				return p;
			}
		}
	}
	return json();
}

json Run::ExitOf(const std::string& node, const std::string& process, int64_t pid) const
{
	if (pid <= 0) {
		return json();
	}
	const auto nodes = m_io.nodes ? m_io.nodes() : json::array();
	for (const auto& n : nodes) {
		if (Str(n, "node") != node) {
			continue;
		}
		// the process table's last exit (a process the table already lists), else the node's recent exits (a one-shot
		// that started and ended between two metrics events is not in the table yet)
		if (n.contains("processes") && n["processes"].is_array()) {
			for (const auto& p : n["processes"]) {
				if (Str(p, "name") == process && p.contains("last_exit") && I64(p["last_exit"], "pid") == pid) {
					return p["last_exit"];
				}
			}
		}
		if (n.contains("exits") && n["exits"].is_array()) {
			for (const auto& e : n["exits"]) {
				if (Str(e, "name") == process && I64(e, "pid") == pid) {
					return e;
				}
			}
		}
	}
	return json();
}

int64_t Run::LastExitPid(const std::string& node, const std::string& process) const
{
	const auto nodes = m_io.nodes ? m_io.nodes() : json::array();
	int64_t    pid   = 0;
	for (const auto& n : nodes) {
		if (Str(n, "node") != node) {
			continue;
		}
		if (n.contains("processes") && n["processes"].is_array()) {
			for (const auto& p : n["processes"]) {
				if (Str(p, "name") == process && !Running(Str(p, "state")) && p.contains("last_exit") &&
				    I64(p["last_exit"], "pid") > 0) {
					pid = I64(p["last_exit"], "pid");
				}
			}
		}
		if (pid == 0 && n.contains("exits") && n["exits"].is_array()) {
			for (const auto& e : n["exits"]) {
				if (Str(e, "name") == process && I64(e, "pid") > 0) {
					pid = I64(e, "pid"); // the newest wins (the list is oldest first)
				}
			}
		}
	}
	return pid;
}

bool Run::AnyShotRunning() const
{
	const auto prefix = fmt::format("deploy-{}-", m_spec.id);
	const auto nodes  = m_io.nodes ? m_io.nodes() : json::array();
	for (const auto& n : nodes) {
		if (!n.contains("processes") || !n["processes"].is_array()) {
			continue;
		}
		for (const auto& p : n["processes"]) {
			if (Str(p, "name").rfind(prefix, 0) == 0 && Running(Str(p, "state")) && I64(p, "pid") > 0 &&
			    Str(p, "name") != prefix + "retire") {
				return true;
			}
		}
	}
	return false;
}

Run::Shot Run::OneShot(Task& t, json& d, const std::string& what, const std::vector<std::string>& args,
                       int64_t timeout_s, int64_t now_ms, std::string& message)
{
	if (Str(d, "process").empty()) {
		const auto node = NodeWithT();
		if (node.empty()) {
			message = fmt::format("no connected node has release {} (stage it: hsctl release verify)", Short(m_spec.to));
			return Shot::Failed;
		}
		d["node"]    = node;
		d["process"] = fmt::format("deploy-{}-{}", m_spec.id, what);
		d["args"]    = args;
		Write(t);
	}
	const auto node    = Str(d, "node");
	const auto process = Str(d, "process");
	const auto pid     = I64(d, "pid");
	if (pid > 0) {
		const auto exit = ExitOf(node, process, pid);
		if (exit.is_object()) {
			const bool ok = exit.contains("status") && exit["status"].is_number_integer() && exit["status"].get<int>() == 0;
			d["status"] = exit.contains("status") ? exit["status"] : json(nullptr);
			d["reason"] = Str(exit, "reason");
			if (ok) {
				message = fmt::format("{} {} ended with status 0", process, fmt::join(args, " "));
				return Shot::Ok;
			}
			message = fmt::format("{} ({}) ended: {}{} (its log is under logs/ on node {})", process, fmt::join(args, " "),
			                      exit.contains("status") && !exit["status"].is_null() ? fmt::format("exit {}", exit["status"].dump())
			                                                                             : Str(exit, "signal_name"),
			                      Str(exit, "reason").empty() ? std::string() : ", " + Str(exit, "reason"), node);
			return Shot::Failed;
		}
		const auto p = ProcOf(node, process);
		if (now_ms - I64(d, "started_ms") > timeout_s * 1000) {
			if (m_io.stop_process) {
				m_io.stop_process(node, process, [](bool, const std::string&) {});
			}
			message = fmt::format("{} did not end within {} s: stopped", process, timeout_s);
			return Shot::Failed;
		}
		if (p.is_object() && !Running(Str(p, "state")) && I64(d, "seen_running") > 0 &&
		    now_ms - I64(d, "seen_running") > 30000) {
			// it ran, it is gone, and no exit of it reached us (a lost event): run it again, once
			if (I64(d, "reruns") >= 1) {
				message = fmt::format("{} ended without an exit status reaching hs-control", process);
				return Shot::Failed;
			}
			d["reruns"] = I64(d, "reruns") + 1;
			d.erase("pid");
			Write(t);
			return Shot::Pending;
		}
		if (p.is_object() && Running(Str(p, "state")) && I64(d, "seen_running") == 0) {
			d["seen_running"] = now_ms;
		}
		return Shot::Pending;
	}
	if (t.asked || now_ms < t.next_ms) {
		return Shot::Pending;
	}
	if (I64(d, "start_tries") >= 3) {
		message = fmt::format("{} could not be started: {}", process, Str(d, "start_error"));
		return Shot::Failed;
	}
	// running already (an hs-control restart between proc.start and its answer): wait for it
	if (const auto p = ProcOf(node, process); p.is_object() && Running(Str(p, "state")) && I64(p, "pid") > 0) {
		d["pid"]        = I64(p, "pid");
		d["started_ms"] = now_ms;
		Write(t);
		return Shot::Pending;
	}
	// ended already (the same restart, and the one-shot finished since): its exit is the answer. The name is this
	// deploy's and this step's alone, so an exit under it is this one-shot's; not after a rerun (its first run's exit
	// was never seen, so none is there to take)
	if (I64(d, "reruns") == 0 && I64(d, "start_tries") == 0) {
		if (const auto pid = LastExitPid(node, process); pid > 0) {
			d["pid"]        = pid;
			d["started_ms"] = now_ms;
			Write(t);
			return Shot::Pending; // ExitOf reads it at the next pass
		}
	}
	if (!m_io.start) {
		message = "no node link";
		return Shot::Failed;
	}
	json spec{
		{"name", process},
		{"bin", "world"},
		{"release", what == "retire-old" ? m_spec.from : m_spec.to},
		{"kind", "deploy"},
		{"args", args},
		{"restart", "never"},
		{"watchdog", false},
		{"stop_timeout_s", 30},
	};
	t.asked         = true;
	const auto gen  = m_generation;
	const auto idx  = static_cast<size_t>(&t - m_tasks.data());
	const bool warm = &d != &t.detail;
	m_io.start(node, spec, [this, gen, idx, warm, process](bool ok, const std::string& msg, const json& proc) {
		if (gen != m_generation || idx >= m_tasks.size()) {
			return;
		}
		auto& tt = m_tasks[idx];
		auto& dd = warm ? tt.detail["warmup"] : tt.detail;
		tt.asked = false;
		if (!ok) {
			if (msg.find("is running") != std::string::npos) {
				tt.next_ms = m_now_ms + 1000; // picked up from the table at the next tick
				return;
			}
			dd["start_error"] = msg;
			tt.next_ms        = m_now_ms + kRetryS * 1000;
			dd["start_tries"] = I64(dd, "start_tries") + 1;
			Note(true, fmt::format("Deploy {}: {} not started: {}", m_spec.id, process, msg));
			Write(tt);
			return;
		}
		dd["pid"]        = I64(proc, "pid");
		dd["started_ms"] = m_now_ms;
		Write(tt);
	});
	return Shot::Pending;
}

void Run::StepShotTask(Task& t, const std::string& what, const std::vector<std::string>& args, int64_t timeout_s,
                       int64_t now_ms)
{
	std::string message;
	switch (OneShot(t, t.detail, what, args, timeout_s, now_ms, message)) {
		case Shot::Pending: return;
		case Shot::Ok: End(t, "done", now_ms, message); return;
		case Shot::Failed: Fail(t, message, now_ms); return;
	}
}

// --- the forward steps ---

void Run::StepExpand(Task& t, int64_t now_ms)
{
	// the GTID before, then the runner, then the GTID after (hs_deploys.gtid_before_expand / gtid_after_expand)
	if (!t.detail.contains("gtid_before")) {
		if (t.asked) {
			return;
		}
		if (!m_io.gtid) {
			t.detail["gtid_before"] = "";
			Write(t);
		}
		else {
			t.asked        = true;
			const auto gen = m_generation;
			const auto idx = static_cast<size_t>(&t - m_tasks.data());
			m_io.gtid([this, gen, idx](const std::string& gtid) {
				if (gen != m_generation || idx >= m_tasks.size()) {
					return;
				}
				auto& tt = m_tasks[idx];
				tt.asked = false;
				tt.detail["gtid_before"] = gtid;
				Write(tt);
				SaveRow(m_now_ms, json{{"gtid_before_expand", gtid}});
			});
			return;
		}
	}
	if (!t.detail.value("ran", false)) {
		std::string message;
		switch (OneShot(t, t.detail, "expand", {"database:updates", "--phase", "expand"}, kExpandTimeoutS, now_ms, message)) {
			case Shot::Pending: return;
			case Shot::Failed: Fail(t, message, now_ms); return;
			case Shot::Ok:
				t.detail["ran"]     = true;
				t.detail["message"] = message;
				Write(t);
				break;
		}
	}
	if (t.asked) {
		return;
	}
	if (!m_io.gtid) {
		End(t, "done", now_ms, Str(t.detail, "message"));
		return;
	}
	t.asked        = true;
	const auto gen = m_generation;
	const auto idx = static_cast<size_t>(&t - m_tasks.data());
	m_io.gtid([this, gen, idx](const std::string& gtid) {
		if (gen != m_generation || idx >= m_tasks.size()) {
			return;
		}
		auto& tt = m_tasks[idx];
		tt.detail["gtid_after"] = gtid;
		SaveRow(m_now_ms, json{{"gtid_after_expand", gtid}});
		End(tt, "done", m_now_ms, Str(tt.detail, "message"));
	});
}

void Run::StepHold(Task& t, bool take, int64_t now_ms)
{
	if (take && !m_spec.hold) {
		End(t, "skipped", now_ms, "the content layouts are the same: publishes are not held (4.5)");
		return;
	}
	if (!take) {
		const auto* h = Find("segments", "hold");
		if (!h || h->state == "pending" || h->state == "skipped") {
			End(t, "skipped", now_ms, "no publish hold was taken");
			return;
		}
	}
	if (t.asked || now_ms < t.next_ms) {
		return;
	}
	if (!m_io.content_hold) {
		End(t, "done", now_ms, "no content database here");
		return;
	}
	t.asked        = true;
	const auto gen = m_generation;
	const auto idx = static_cast<size_t>(&t - m_tasks.data());
	const auto reason = fmt::format("deploy {} -> {}", Short(m_spec.from), Short(m_spec.to));
	m_io.content_hold(take, m_spec.id, reason, [this, gen, idx, take](HoldResult r, const std::string& message) {
		if (gen != m_generation || idx >= m_tasks.size()) {
			return;
		}
		auto& tt = m_tasks[idx];
		tt.asked = false;
		if (r == HoldResult::Busy) {
			tt.next_ms              = m_now_ms + kHoldRetryS * 1000;
			tt.detail["busy_tries"] = I64(tt.detail, "busy_tries") + 1;
			return; // a publish is running: again in a moment
		}
		if (r == HoldResult::Failed) {
			Fail(tt, take ? "the publish hold could not be taken: " + message : "the publish hold could not be deleted: " + message,
			     m_now_ms);
			return;
		}
		End(tt, "done", m_now_ms, take ? fmt::format("content publishes held by deploy {}", m_spec.id)
		                               : "the publish hold is deleted: content publishes go on");
	});
}

json Run::HostOf(const json& hosts, const std::string& name) const
{
	for (const auto& h : hosts) {
		if (Str(h, "host") == name) {
			return h;
		}
	}
	return json();
}

std::string Run::THost() const
{
	for (const auto& t : m_tasks) {
		if (t.phase == "canary" && t.target == "start") {
			return Str(t.detail, "t_host");
		}
	}
	return "";
}

std::string Run::RHost() const
{
	for (const auto& t : m_tasks) {
		if (t.phase == "canary" && t.target == "start") {
			return Str(t.detail, "r_host");
		}
	}
	return "";
}

void Run::StepStartT(Task& t, int64_t now_ms)
{
	if (m_spec.canary_zone.empty()) {
		End(t, "skipped", now_ms, "no zone runs on a host of R: no canary");
		if (auto* m = Find("canary", "move")) {
			End(*m, "skipped", now_ms, "no canary");
		}
		if (auto* w = Find("canary", "watch")) {
			End(*w, "skipped", now_ms, "no canary");
		}
		return;
	}
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	if (Str(t.detail, "t_host").empty()) {
		// the canary's R host by its hs-node process (the plan's name), else by its host name
		json r;
		for (const auto& h : hosts) {
			if (Str(h, "process") == m_spec.canary_process || Str(h, "host") == m_spec.canary_process) {
				r = h;
			}
		}
		if (!r.is_object() || !r.value("connected", false)) {
			Fail(t, fmt::format("the canary's host {} is not connected", m_spec.canary_process), now_ms);
			return;
		}
		const auto r_host = Str(r, "host");
		const auto base   = HostRoll::BaseOf(r_host);
		if (base.size() > HostRoll::kMaxBaseLength || Str(r, "node").empty()) {
			Fail(t, Str(r, "node").empty() ? fmt::format("zone host {} does not run under hs-node", r_host)
			                               : fmt::format("zone host {}: a host replaced needs a name of at most {} "
			                                             "characters (H5-8)", r_host, HostRoll::kMaxBaseLength),
			     now_ms);
			return;
		}
		// A colliding name must never become a rollback target. Check before persisting it.
		const auto candidate = HostRoll::THostName(r_host, m_spec.to);
		const auto existing = HostOf(hosts, candidate);
		const auto process = ProcOf(Str(r, "node"), "zonehost-" + candidate);
		if (candidate == r_host ||
		    (existing.is_object() && existing.value("connected", false) &&
		     (Str(existing, "release") != m_spec.to || Str(existing, "node") != Str(r, "node"))) ||
		    (process.is_object() && Running(Str(process, "state")) && Str(process, "release") != m_spec.to)) {
			Fail(t, fmt::format("canary host name {} is already in use", candidate), now_ms);
			return;
		}
		t.detail["r_host"]    = r_host;
		t.detail["base"]      = base;
		t.detail["node"]      = Str(r, "node");
		t.detail["t_host"]    = candidate;
		t.detail["t_process"] = "zonehost-" + candidate;
		Write(t);
		if (m_io.reserve) {
			m_io.reserve({{Str(t.detail, "t_host"), 1u}}); // one slot for the canary zone
		}
	}
	const auto t_host = Str(t.detail, "t_host");
	const auto node   = Str(t.detail, "node");
	const auto th     = HostOf(hosts, t_host);
	if (th.is_object() && th.value("connected", false)) {
		if (Str(th, "release") != m_spec.to || Str(th, "node") != node) {
			Fail(t, fmt::format("zone host {} is connected already and does not run release {} on node {}", t_host,
			                    Short(m_spec.to), node), now_ms);
			return;
		}
		if (th.value("accepting", true)) {
			const auto p = ProcOf(node, Str(t.detail, "t_process"));
			if (p.is_object()) {
				t.detail["t_pid"] = I64(p, "pid");
			}
			End(t, "done", now_ms, fmt::format("{} up on node {} (release {}){}", t_host, node, Short(m_spec.to),
			                                   t.detail.value("adopted", false) ? ", adopted" : ""));
			return;
		}
	}
	const auto p = ProcOf(node, Str(t.detail, "t_process"));
	if (!t.detail.value("started", false)) {
		if (p.is_object() && Running(Str(p, "state")) && Str(p, "release") == m_spec.to) {
			t.detail["started"] = true; // up from before (a roll or a resumed deploy): waited for
			t.detail["adopted"] = true;
			t.detail["start_ms"] = now_ms;
			Write(t);
			return;
		}
		if (t.asked) {
			return;
		}
		if (!t.detail.contains("start_ms")) {
			t.detail["start_ms"] = now_ms;
		}
		// a free block on the node (the spare)
		int free = 0;
		for (const auto& n : m_io.nodes ? m_io.nodes() : json::array()) {
			if (Str(n, "node") == node && n.contains("port_pool") && n["port_pool"].is_object()) {
				free = n["port_pool"].value("free", 0);
			}
		}
		if (free < 1) {
			if (now_ms - I64(t.detail, "start_ms") > kStartTimeoutS * 1000) {
				Fail(t, fmt::format("node {} has no free port block for {}", node, t_host), now_ms);
			}
			return;
		}
		t.asked        = true;
		const auto gen = m_generation;
		const auto idx = static_cast<size_t>(&t - m_tasks.data());
		m_io.start(node, HostRoll::TSpec(t_host, Str(t.detail, "base"), m_spec.to),
		           [this, gen, idx](bool ok, const std::string& message, const json& proc) {
			if (gen != m_generation || idx >= m_tasks.size()) {
				return;
			}
			auto& tt = m_tasks[idx];
			tt.asked = false;
			if (!ok) {
				Fail(tt, fmt::format("{} not started on node {}: {}", Str(tt.detail, "t_process"), Str(tt.detail, "node"),
				                     message), m_now_ms);
				return;
			}
			tt.detail["started"]  = true;
			tt.detail["start_ms"] = m_now_ms;
			tt.detail["t_pid"]    = I64(proc, "pid");
			Write(tt);
		});
		return;
	}
	if (now_ms - I64(t.detail, "start_ms") > kStartTimeoutS * 1000) {
		Fail(t, fmt::format("{} did not say hello to hs-control within {} s", t_host, kStartTimeoutS), now_ms);
	}
}

void Run::StepMove(Task& t, int64_t now_ms)
{
	const auto t_host = THost();
	const auto hosts  = m_io.hosts ? m_io.hosts() : json::array();
	const auto th     = HostOf(hosts, t_host);
	if (!th.is_object() || !th.value("connected", false)) {
		Fail(t, fmt::format("{} is gone (its link to hs-control is down)", t_host), now_ms);
		return;
	}
	// where the canary runs now
	std::string on;
	for (const auto& h : hosts) {
		if (!h.value("connected", false)) {
			continue;
		}
		for (const auto& z : h.value("zones", json::array())) {
			if (Str(z, "zone") == m_spec.canary_zone && U32(z, "instance_id") == m_spec.canary_instance &&
			    Str(z, "state") != "stopping") {
				on = Str(h, "host");
			}
		}
	}
	if (on == t_host) {
		if (m_io.reserve) {
			m_io.reserve({});
		}
		End(t, "done", now_ms, fmt::format("{} runs on {} (release {}){}", ZoneKey(m_spec.canary_zone, m_spec.canary_instance),
		                                   t_host, Short(m_spec.to), t.detail.contains("freeze_ms")
		                                   ? fmt::format(", frozen {} ms", t.detail["freeze_ms"].dump()) : std::string()));
		return;
	}
	if (t.asked) {
		return;
	}
	if (t.detail.value("moved", false)) {
		// the move answered ok: done once the host list shows the zone on T
		if (now_ms - I64(t.detail, "moved_ms") > 60000) {
			Fail(t, "the move answered ok but the zone does not show on the T host within 60 s", now_ms);
		}
		return;
	}
	if (now_ms < t.next_ms) {
		return;
	}
	if (on.empty()) {
		Fail(t, fmt::format("the canary zone {} does not run on any host", ZoneKey(m_spec.canary_zone, m_spec.canary_instance)),
		     now_ms);
		return;
	}
	if (U32(t.detail, "tries") >= kMoveTries) {
		Fail(t, fmt::format("{} could not be moved to {} ({} tries): {}", ZoneKey(m_spec.canary_zone, m_spec.canary_instance),
		                    t_host, kMoveTries, Str(t.detail, "error")), now_ms);
		return;
	}
	if (U32(t.detail, "refusals") >= kMaxRefusals) {
		Fail(t, fmt::format("the move of {} was refused {} times: {}", m_spec.canary_zone, kMaxRefusals,
		                    Str(t.detail, "error")), now_ms);
		return;
	}
	t.detail["from_host"] = on;
	t.asked               = true;
	const auto gen = m_generation;
	const auto idx = static_cast<size_t>(&t - m_tasks.data());
	Note(false, fmt::format("Deploy {}: the canary {} moves {} -> {}", m_spec.id,
	                        ZoneKey(m_spec.canary_zone, m_spec.canary_instance), on, t_host));
	m_io.move(m_spec.canary_zone, m_spec.canary_instance, t_host, m_spec.mode, [this, gen, idx](HostRoll::MoveResult r) {
		if (gen != m_generation || idx >= m_tasks.size()) {
			return;
		}
		auto& tt = m_tasks[idx];
		tt.asked = false;
		if (r.ok) {
			tt.detail["freeze_ms"] = r.body.contains("freeze_ms") ? r.body["freeze_ms"] : json(nullptr);
			tt.detail["moved"]     = true;
			tt.detail["moved_ms"]  = m_now_ms;
			Write(tt);
			return; // done once the host list shows it on T
		}
		tt.detail["error"] = r.reason;
		if (r.sent) {
			tt.detail["tries"] = U32(tt.detail, "tries") + 1;
		}
		else {
			tt.detail["refusals"] = U32(tt.detail, "refusals") + 1;
		}
		tt.next_ms = m_now_ms + kRetryS * 1000;
		Write(tt);
		Note(true, fmt::format("Deploy {}: the canary's move failed{}: {}", m_spec.id, r.sent ? "" : " (refused before it "
		                       "reached the host)", r.reason));
	});
}

void Run::StepWatch(Task& t, int64_t now_ms)
{
	if (t.state != "running") {
		return;
	}
	const auto t_host    = THost();
	const auto* start    = Find("canary", "start");
	const auto node      = start ? Str(start->detail, "node") : std::string();
	const auto t_process = start ? Str(start->detail, "t_process") : std::string();
	const auto p         = ProcOf(node, t_process);
	if (!t.detail.contains("from_ms")) {
		t.detail["from_ms"] = now_ms;
		t.detail["t_pid"]   = p.is_object() && I64(p, "pid") > 0 ? I64(p, "pid") : (start ? I64(start->detail, "t_pid") : 0);
		Write(t);
	}
	if (I64(t.detail, "t_pid") == 0 && p.is_object() && I64(p, "pid") > 0) {
		t.detail["t_pid"] = I64(p, "pid"); // the process table caught up (metrics every 10 s)
		Write(t);
	}
	// the T host exited, or was restarted (another pid), or its link is down
	const int64_t t_pid = I64(t.detail, "t_pid");
	std::string   why;
	if (const auto exit = ExitOf(node, t_process, t_pid); exit.is_object()) {
		why = fmt::format("{} exited ({}{})", t_host, Str(exit, "reason"),
		                  !Str(exit, "signal_name").empty() ? ", " + Str(exit, "signal_name")
		                  : exit.contains("status") && !exit["status"].is_null() ? ", exit " + exit["status"].dump() : "");
	}
	else if (p.is_object() && I64(p, "pid") > 0 && t_pid > 0 && I64(p, "pid") != t_pid) {
		why = fmt::format("{} was restarted (pid {} -> {})", t_host, t_pid, I64(p, "pid"));
	}
	else if (p.is_object() && !Running(Str(p, "state"))) {
		why = fmt::format("{} is {} on node {}", t_host, Str(p, "state"), node);
	}
	const auto th = HostOf(m_io.hosts ? m_io.hosts() : json::array(), t_host);
	if (why.empty()) {
		if (!th.is_object() || !th.value("connected", false)) {
			if (!t.detail.contains("lost_ms")) {
				t.detail["lost_ms"] = now_ms;
			}
			else if (now_ms - I64(t.detail, "lost_ms") > kLinkLostS * 1000) {
				why = fmt::format("{}'s link to hs-control has been down for {} s", t_host, kLinkLostS);
			}
		}
		else {
			t.detail.erase("lost_ms");
		}
	}
	if (!why.empty()) {
		t.detail["failure"] = why;
		Fail(t, "the canary failed: " + why, now_ms);
		return;
	}

	// T's data entries: their first pass in the background (5.1 rule 2: a warm-up, recorded nowhere)
	bool warm_done = true;
	if (m_spec.data_entries) {
		auto& w = t.detail["warmup"];
		if (!w.is_object()) {
			w = json::object();
		}
		if (!w.value("ended", false)) {
			std::string message;
			switch (OneShot(t, w, "data-warmup", {"database:updates", "--phase", "data", "--data-warmup"}, kWarmupTimeoutS,
			                now_ms, message)) {
				case Shot::Pending: warm_done = false; break;
				case Shot::Ok:
					w["ended"] = true;
					w["ok"]    = true;
					w["message"] = message;
					Write(t);
					break;
				case Shot::Failed:
					// a warning: the commit's full pass (D5-6c) is the one that counts; the operator sees it here
					w["ended"]   = true;
					w["ok"]      = false;
					w["message"] = message;
					Write(t);
					Note(true, fmt::format("Deploy {}: T's data entries' warm-up failed: {}", m_spec.id, message));
					break;
			}
		}
	}
	if (now_ms - I64(t.detail, "from_ms") < static_cast<int64_t>(m_spec.canary_minutes) * 60000 || !warm_done || m_paused) {
		return;
	}
	End(t, "done", now_ms, fmt::format("the canary {} ran {} min on {} without a failure", ZoneKey(m_spec.canary_zone,
	                                   m_spec.canary_instance), m_spec.canary_minutes, t_host));
}

void Run::StepRoll(Task& t, int64_t now_ms)
{
	auto* forward = Find("roll", "");
	if (m_rolling && !forward->detail.contains("roll_id")) {
		End(t, "skipped", now_ms, "canary only");
		return;
	}
	auto* roll = m_io.roll;
	if (!roll) {
		Fail(t, "host roll unavailable", now_ms);
		return;
	}
	if (roll->Recovering()) {
		return;
	}
	const auto status = roll->Json(now_ms);
	const auto& target = m_rolling ? m_spec.from : m_spec.to;
	const auto& source = m_rolling ? m_spec.to : m_spec.from;
	const auto tag = fmt::format("deploy-{}-{}", m_spec.id, m_rolling ? "back" : "forward");
	if (roll->Running()) {
		if (m_rolling && Str(status, "by") == fmt::format("deploy-{}-forward", m_spec.id)) {
			std::string error;
			roll->Abort(m_spec.by, now_ms, error);
		}
		return;
	}
	if (t.detail.contains("roll_id") && Str(status, "by") == tag &&
	    I64(status, "id") == I64(t.detail, "roll_id")) {
		t.detail["result"] = status;
		if (Str(status, "state") != "done") {
			Fail(t, Str(status, "message"), now_ms);
			return;
		}
	}
	HostRoll::Options o;
	o.release = target;
	o.mode = m_spec.mode;
	o.parallel_moves = m_spec.parallel_moves;
	o.cold_ok = !m_rolling && m_spec.cold_ok;
	json targets = json::array();
	for (const auto& h : m_io.hosts()) {
		if (!h.value("connected", false) || h.value("isolation", false)) {
			continue;
		}
		if (Str(h, "release") == source) {
			if (!m_rolling && Str(h, "process") == m_spec.canary_process) {
				o.hosts.insert(o.hosts.begin(), Str(h, "host"));
			} else {
				o.hosts.push_back(Str(h, "host"));
			}
		} else if (Str(h, "release") == target) {
			targets.push_back({{"host", Str(h, "host")}, {"pid", I64(h, "pid")}, {"node", Str(h, "node")}});
		} else {
			Fail(t, "unexpected third release in the cluster", now_ms);
			return;
		}
	}
	if (o.hosts.empty() && !targets.empty()) {
		t.detail["targets"] = targets;
		End(t, "done", now_ms, "hosts on " + target);
		return;
	}
	if (o.hosts.empty()) {
		if (now_ms - t.started_ms > kStartTimeoutS * 1000) {
			Fail(t, "no connected zone hosts", now_ms);
		}
		return;
	}
	int code = 0;
	std::string error;
	if (!roll->Start(o, tag, {}, now_ms, code, error)) {
		Fail(t, error, now_ms);
		return;
	}
	t.detail["roll_id"] = roll->Json(now_ms)["id"];
	Write(t);
}

void Run::StepWorld(Task& t, int64_t now_ms)
{
	if (m_spec.zones_only || (m_rolling && !Find("world", "")->detail.value("requested", false))) {
		End(t, "skipped", now_ms);
		return;
	}
	if (t.asked) {
		return;
	}
	if (!m_io.handover) {
		Fail(t, "handover unavailable", now_ms);
		return;
	}
	t.asked = true;
	t.detail["requested"] = true;
	Write(t);
	const auto gen = m_generation;
	m_io.handover(m_rolling ? m_spec.from : m_spec.to, m_spec.by, [this, gen, &t](bool ok, const std::string& why) {
		if (gen != m_generation) {
			return;
		}
		t.asked = false;
		if (ok) {
			End(t, "done", m_now_ms, why);
		} else {
			Fail(t, why, m_now_ms);
		}
	});
}

void Run::StepObserve(Task& t, int64_t now_ms)
{
	const auto hosts = m_io.hosts();
	for (const auto& target : Find("roll", "")->detail.at("targets")) {
		const auto h = HostOf(hosts, Str(target, "host"));
		if (!h.is_object() || !h.value("connected", false)) {
			if (!t.next_ms) {
				t.next_ms = now_ms + kLinkLostS * 1000;
			} else if (now_ms >= t.next_ms) {
				Fail(t, "lost host " + Str(target, "host"), now_ms);
			}
			return;
		}
		if (Str(h, "release") != m_spec.to || I64(h, "pid") != I64(target, "pid") ||
		    Str(h, "node") != Str(target, "node")) {
			Fail(t, "host restarted during observation: " + Str(target, "host"), now_ms);
			return;
		}
	}
	t.next_ms = 0;
	if (t.detail.value("commit", false) || now_ms - t.started_ms >= m_spec.rollback_minutes * 60000LL) {
		End(t, "done", now_ms);
	}
}

bool Run::Commit(int64_t now_ms, int& status, std::string& error)
{
	auto* t = Current();
	if (!Active() || m_paused || !t || t->phase != "observe" || t->state != "running") {
		status = 409;
		error = "only an active observation can be committed early";
		return false;
	}
	t->detail["commit"] = true;
	Write(*t);
	Tick(now_ms);
	status = 200;
	return true;
}

void Run::StepWait(Task& t, int64_t now_ms)
{
	if (m_waiting) {
		return;
	}
	m_waiting = true;
	m_state   = "paused";
	m_message = fmt::format("the canary passed: the roll, world handover, observe and commit come with D5-6c; roll back "
	                        "with POST deploys/{}/rollback (hsctl deploy rollback {})", m_spec.id, m_spec.id);
	t.detail["message"] = m_message;
	Write(t);
	SaveRow(now_ms);
	Audit("deploy.canary", "ok", m_message);
	Note(false, fmt::format("Deploy {}: {}", m_spec.id, m_message));
	Publish(now_ms);
}

// --- the rollback steps ---

void Run::StepMoveBack(Task& t, int64_t now_ms)
{
	const auto t_host = THost();
	if (t_host.empty()) {
		End(t, "skipped", now_ms, "no T host was started");
		return;
	}
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	const auto th    = HostOf(hosts, t_host);
	// A disconnected host can still have stale zone rows. Only move live zones.
	std::vector<std::pair<std::string, uint32_t>> zones;
	if (th.is_object() && th.value("connected", false)) {
		for (const auto& z : th.value("zones", json::array())) {
			if (Str(z, "state") != "stopping" && !Str(z, "zone").empty()) {
				zones.emplace_back(Str(z, "zone"), U32(z, "instance_id"));
			}
		}
	}
	if (zones.empty()) {
		// A crash can precede the first backup. Keep the hold until placement confirms
		// recovery, including when the replacement T process has already reconnected.
		const auto* move = Find("canary", "move");
		if (move && (move->state == "done" || move->detail.value("moved", false))) {
			for (const auto& h : hosts) {
				if (!h.value("connected", false) || Str(h, "release") != m_spec.from) {
					continue;
				}
				for (const auto& z : h.value("zones", json::array())) {
					if (Str(z, "zone") == m_spec.canary_zone && U32(z, "instance_id") == m_spec.canary_instance &&
					    Str(z, "state") == "running") {
						End(t, "done", now_ms, fmt::format("{} back on {}", ZoneKey(m_spec.canary_zone,
							m_spec.canary_instance), Str(h, "host")));
						return;
					}
				}
			}
			if (now_ms - t.started_ms >= 60000) {
				Fail(t, fmt::format("{} missing on release {}. Verify recovery before retrying rollback",
					ZoneKey(m_spec.canary_zone, m_spec.canary_instance), Short(m_spec.from)), now_ms);
			}
			return;
		}
		End(t, "done", now_ms, fmt::format("no zone runs on {}", t_host));
		return;
	}
	if (t.asked || now_ms < t.next_ms) {
		return;
	}
	// the target: the canary's R host, else another R host that takes zones
	std::string target;
	const auto  r_host = RHost();
	if (const auto rh = HostOf(hosts, r_host); rh.is_object() && rh.value("connected", false) && rh.value("accepting", true)) {
		target = r_host;
	}
	for (const auto& h : hosts) {
		if (target.empty() && h.value("connected", false) && h.value("accepting", true) && Str(h, "release") == m_spec.from &&
		    !h.value("isolation", false)) {
			target = Str(h, "host");
		}
	}
	if (target.empty()) {
		Fail(t, fmt::format("no host of release {} takes zones: {} cannot be moved back", Short(m_spec.from),
		                    ZoneKey(zones.front().first, zones.front().second)), now_ms);
		return;
	}
	const auto [zone, instance] = zones.front();
	const auto key   = ZoneKey(zone, instance);
	auto&      z     = t.detail["zones"][key];
	if (!z.is_object()) {
		z = json::object();
	}
	if (z.value("moved", false)) {
		// the move answered ok: wait for the host list to show the zone gone from T
		if (now_ms - I64(z, "moved_ms") > 60000) {
			z["moved"] = false;
			z["error"] = "the move answered ok but the zone still shows on the T host";
			z["tries"] = U32(z, "tries") + 1;
			Write(t);
		}
		return;
	}
	if (U32(z, "tries") >= kMoveTries || U32(z, "refusals") >= kMaxRefusals) {
		Fail(t, fmt::format("{} could not be moved back to {}: {}", key, target, Str(z, "error")), now_ms);
		return;
	}
	t.asked        = true;
	const auto gen = m_generation;
	const auto idx = static_cast<size_t>(&t - m_tasks.data());
	Note(false, fmt::format("Deploy {}: {} moves back {} -> {}", m_spec.id, key, t_host, target));
	m_io.move(zone, instance, target, m_spec.mode, [this, gen, idx, key](HostRoll::MoveResult r) {
		if (gen != m_generation || idx >= m_tasks.size()) {
			return;
		}
		auto& tt = m_tasks[idx];
		auto& zz = tt.detail["zones"][key];
		tt.asked = false;
		if (r.ok) {
			zz["moved"]    = true;
			zz["moved_ms"] = m_now_ms;
			Write(tt);
			return; // gone from T at a later host list
		}
		zz["error"] = r.reason;
		zz[r.sent ? "tries" : "refusals"] = U32(zz, r.sent ? "tries" : "refusals") + 1;
		tt.next_ms = m_now_ms + kRetryS * 1000;
		Write(tt);
	});
}

void Run::StepStop(Task& t, int64_t now_ms)
{
	const auto* start = Find("canary", "start");
	const auto t_host = THost();
	if (t_host.empty() || !start) {
		End(t, "skipped", now_ms, "no T host was started");
		return;
	}
	const auto node      = Str(start->detail, "node");
	const auto t_process = Str(start->detail, "t_process");
	const auto th        = HostOf(m_io.hosts ? m_io.hosts() : json::array(), t_host);
	const auto p         = ProcOf(node, t_process);
	// zones came to T after move-back looked (a move that was in flight): back to move-back before stopping it
	if (th.is_object() && th.value("connected", false)) {
		bool zones = false;
		for (const auto& z : th.value("zones", json::array())) {
			zones = zones || Str(z, "state") != "stopping";
		}
		if (zones && !t.asked) {
			if (++m_back_loops > kMaxBackLoops) {
				Fail(t, fmt::format("{} still holds zones after {} passes of move-back", t_host, kMaxBackLoops), now_ms);
				return;
			}
			auto* mb = Find("rollback", "move-back");
			mb->state = "pending";
			mb->asked = false;
			t.state   = "pending";
			t.asked   = false;
			return;
		}
	}
	if (!p.is_object() || (!Running(Str(p, "state")) && I64(p, "pid") == 0)) {
		End(t, "done", now_ms, fmt::format("{} is stopped", t_process));
		return;
	}
	if (!t.detail.contains("stop_ms")) {
		t.detail["stop_ms"] = now_ms;
		Write(t);
	}
	if (now_ms - I64(t.detail, "stop_ms") > kStopTimeoutS * 1000) {
		Fail(t, fmt::format("{} did not stop within {} s", t_process, kStopTimeoutS), now_ms);
		return;
	}
	if (t.asked || now_ms < t.next_ms) {
		return;
	}
	t.asked        = true;
	const auto gen = m_generation;
	const auto idx = static_cast<size_t>(&t - m_tasks.data());
	auto done = [this, gen, idx](bool ok, const std::string& message) {
		if (gen != m_generation || idx >= m_tasks.size()) {
			return;
		}
		auto& tt = m_tasks[idx];
		tt.asked   = false;
		tt.next_ms = m_now_ms + kRetryS * 1000; // the process table shows it stopped, or we ask again
		if (!ok) {
			tt.detail["error"] = message;
			Note(true, fmt::format("Deploy {}: the T host's stop: {}", m_spec.id, message));
		}
	};
	if (th.is_object() && th.value("connected", false) && m_io.stop_host) {
		m_io.stop_host(t_host, done);
	}
	else if (m_io.stop_process) {
		m_io.stop_process(node, t_process, done);
	}
	else {
		t.asked = false;
	}
}

void Run::StepRetire(Task& t, int64_t now_ms)
{
	const auto* build = Find("segments", "build");
	if (!m_spec.layouts_differ || !build || build->state == "pending" || build->state == "skipped") {
		End(t, "skipped", now_ms, "T's segments were not built: no layout to retire");
		return;
	}
	if (Str(t.detail, "process").empty() && AnyShotRunning()) {
		return; // T's build-segments (or another one-shot of this deploy) still running: wait for its end
	}
	StepShotTask(t, "retire", {"content:retire-layout", "own"}, kRetireTimeoutS, now_ms);
}

// --- control ---

bool Run::Pause(const std::string& by, int64_t now_ms, int& status, std::string& error)
{
	if (!Active()) {
		status = 409;
		error  = fmt::format("deploy {} has ended ({})", m_spec.id, m_state);
		return false;
	}
	if (m_paused || m_waiting) {
		status = 409;
		error  = fmt::format("deploy {} is paused already", m_spec.id);
		return false;
	}
	m_paused  = true;
	m_state   = "paused";
	m_message = "paused by " + by;
	SaveRow(now_ms);
	Audit("deploy.pause", "ok", m_message);
	Note(false, fmt::format("Deploy {}: {}", m_spec.id, m_message));
	Publish(now_ms);
	return true;
}

bool Run::Continue(const std::string& by, int64_t now_ms, int& status, std::string& error)
{
	if (!Active()) {
		status = 409;
		error  = fmt::format("deploy {} has ended ({})", m_spec.id, m_state);
		return false;
	}
	if (m_waiting) {
		status = 501;
		error  = "the canary passed; the roll (and world, observe, commit) comes with D5-6c: roll back, or wait for it";
		return false;
	}
	if (!m_paused) {
		status = 409;
		error  = fmt::format("deploy {} is not paused", m_spec.id);
		return false;
	}
	for (size_t i = m_rollback_from; i < m_tasks.size(); ++i) {
		if (m_tasks[i].state == "failed") {
			status = 409;
			error  = "the rollback stopped at a failed step: POST rollback runs it again";
			return false;
		}
	}
	m_paused  = false;
	m_state   = m_rolling ? "rolling_back" : "running";
	if (auto* t = Current(); t && t->phase == "commit" && t->state == "failed") {
		t->state = "pending";
		t->detail = json::object();
		Write(*t);
	}
	m_message = "resumed by " + by;
	SaveRow(now_ms);
	Audit("deploy.resume", "ok", m_message);
	Note(false, fmt::format("Deploy {}: {}", m_spec.id, m_message));
	Tick(now_ms);
	return true;
}

bool Run::Rollback(const std::string& by, const std::string& why, int64_t now_ms, int& status, std::string& error)
{
	if (!Active()) {
		status = 409;
		error  = fmt::format("deploy {} has ended ({})", m_spec.id, m_state);
		return false;
	}
	if (m_spec.full_roll && Find("commit", "switch")->state == "done") {
		status = 409;
		error = "release committed, start a new deployment";
		return false;
	}
	if (m_rolling) {
		bool again = false;
		for (size_t i = m_rollback_from; i < m_tasks.size(); ++i) {
			auto& t = m_tasks[i];
			if (t.state == "failed") {
				// the step that stopped the rollback, again (its detail kept: a move's tries start over)
				t.state = "pending";
				t.asked = false;
				t.next_ms = 0;
				if (t.target == "move-back") {
					t.detail.erase("zones");
				}
				if (t.target == "stop") {
					t.detail.erase("stop_ms");
					m_back_loops = 0;
				}
				if (t.target == "retire") {
					for (const auto* k : {"process", "pid", "started_ms", "status", "reason", "seen_running", "reruns",
					                      "start_tries", "start_error"}) {
						t.detail.erase(k);
					}
				}
				again = true;
			}
		}
		if (!again) {
			status = 409;
			error  = fmt::format("deploy {} is rolling back already", m_spec.id);
			return false;
		}
		m_paused  = false;
		m_state   = "rolling_back";
		m_message = "rollback run again by " + by;
		SaveRow(now_ms);
		Audit("deploy.rollback", "ok", m_message);
		Tick(now_ms);
		return true;
	}
	StartRollback(why.empty() ? "asked by " + by : why + " (" + by + ")", false, now_ms);
	Tick(now_ms);
	return true;
}

bool Run::Abort(const std::string& by, int64_t now_ms, int& status, std::string& error)
{
	if (!Active()) {
		status = 409;
		error  = fmt::format("deploy {} has ended ({})", m_spec.id, m_state);
		return false;
	}
	// the last resort: the record ends, the hold goes; hosts and zones stay where they are
	const auto t_host = THost();
	m_message = fmt::format("aborted by {}: nothing more is undone{}", by,
	                        t_host.empty() ? std::string() : fmt::format(" ({} keeps running with its zones)", t_host));
	const auto* h = Find("segments", "hold");
	if (h && h->state != "pending" && h->state != "skipped" && m_io.content_hold) {
		const auto id = m_spec.id;
		auto       log = m_io.log;
		m_io.content_hold(false, id, "", [id, log](HoldResult r, const std::string& message) {
			if (r != HoldResult::Ok && log) {
				log(true, fmt::format("Deploy {}: the publish hold could not be deleted after the abort: {} (delete the "
				                      "row by hand: DELETE FROM hs_content_holds WHERE deploy_id = {})", id, message, id));
			}
		});
	}
	Finish("failed", now_ms);
	Audit("deploy.abort", "ok", m_message);
	return true;
}

// --- Engine ---

void Engine::Begin(RunSpec spec, int next_seq, int64_t now_ms)
{
	m_starting = false;
	m_run      = std::make_unique<Run>(m_io, std::move(spec), next_seq, now_ms);
	m_run->Tick(now_ms);
}

bool Engine::ResumeFrom(const nlohmann::json& deploy, int64_t now_ms, std::string& error)
{
	auto run = Run::Resume(m_io, deploy, now_ms, error);
	if (!run) {
		return false;
	}
	m_run = std::move(run);
	m_run->Tick(now_ms);
	return true;
}

void Engine::Tick(int64_t now_ms)
{
	if (m_run && m_run->Active()) {
		m_run->Tick(now_ms);
	}
}

} // namespace hs::control::deploy
