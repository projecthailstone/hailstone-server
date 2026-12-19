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
#include "hs-control/host_roll.h"
#include "common/hs_release.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cctype>

namespace hs::control {

namespace {

using json = nlohmann::json;

std::string Str(const json& j, const char* key)
{
	const auto it = j.is_object() ? j.find(key) : j.end();
	return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

uint32_t U32(const json& j, const char* key)
{
	const auto it = j.is_object() ? j.find(key) : j.end();
	return it != j.end() && it->is_number_integer() && it->get<int64_t>() >= 0 ? it->get<uint32_t>() : 0u;
}

bool IsHex7Tail(const std::string& s)
{
	if (s.size() < 9 || s[s.size() - 8] != '-') {
		return false;
	}
	return std::all_of(s.end() - 7, s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string Lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

std::string ZoneKey(const std::string& zone, uint32_t instance_id)
{
	return fmt::format("{}@{}", zone, instance_id);
}

// An audit row's target_key for a zone, as POST zones/{zone}/{instance}/move writes it: the bare name for instance 0
std::string AuditKey(const std::string& zone, uint32_t instance_id)
{
	return instance_id == 0 ? zone : ZoneKey(zone, instance_id);
}

bool GetU(const json& body, const char* key, uint32_t min, uint32_t max, uint32_t& out, std::string& error)
{
	const auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_number_integer() || it->get<int64_t>() < static_cast<int64_t>(min) ||
	    it->get<int64_t>() > static_cast<int64_t>(max)) {
		error = fmt::format("{} must be a whole number from {} to {}", key, min, max);
		return false;
	}
	out = it->get<uint32_t>();
	return true;
}

// The releases (folder names) every connected node lists
std::set<std::string> ReleasesOn(const json& nodes, const std::string& node)
{
	std::set<std::string> out;
	for (const auto& n : nodes) {
		if (!node.empty() && Str(n, "node") != node) {
			continue;
		}
		if (!n.value("connected", false) || !n.contains("releases") || !n["releases"].is_array()) {
			continue;
		}
		for (const auto& r : n["releases"]) {
			if (r.is_string()) {
				out.insert(r.get<std::string>());
			}
		}
	}
	return out;
}

int FreeBlocks(const json& nodes, const std::string& node)
{
	for (const auto& n : nodes) {
		if (Str(n, "node") == node && n.contains("port_pool") && n["port_pool"].is_object()) {
			return n["port_pool"].value("free", 0);
		}
	}
	return 0;
}

} // namespace

// --- options and names ---

bool HostRoll::ParseOptions(const json& body, Options& out, std::string& error)
{
	out = Options{};
	if (!body.is_object()) {
		error = "the body must be a JSON object";
		return false;
	}
	const auto rel = body.find("release");
	if (rel == body.end() || !rel->is_string() || rel->get<std::string>().size() < 7 || rel->get<std::string>().size() > 64 ||
	    rel->get<std::string>().find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzT-") != std::string::npos) {
		error = "release: a release folder name, or 7 or more of its first characters";
		return false;
	}
	out.release = rel->get<std::string>();
	if (const auto h = body.find("hosts"); h != body.end() && !h->is_null()) {
		if (!h->is_array() || h->size() > 64) {
			error = "hosts: an array of zone host names (or hs-node process names)";
			return false;
		}
		for (const auto& n : *h) {
			if (!n.is_string() || n.get<std::string>().empty() || n.get<std::string>().size() > 64) {
				error = "hosts: an array of zone host names (or hs-node process names)";
				return false;
			}
			if (std::find(out.hosts.begin(), out.hosts.end(), n.get<std::string>()) != out.hosts.end()) {
				error = fmt::format("hosts names {} twice", n.get<std::string>());
				return false;
			}
			out.hosts.push_back(n.get<std::string>());
		}
	}
	if (!GetU(body, "deadline_s", 60, kMaxDeadlineS, out.deadline_s, error) ||
	    !GetU(body, "parallel_moves", 1, kMaxParallelMoves, out.parallel_moves, error) ||
	    !GetU(body, "start_timeout_s", 10, 3600, out.start_timeout_s, error)) {
		return false;
	}
	if (const auto m = body.find("mode"); m != body.end() && !m->is_null()) {
		if (!m->is_string() || (m->get<std::string>() != "shadow" && m->get<std::string>() != "bytes")) {
			error = "mode: shadow or bytes";
			return false;
		}
		out.mode = m->get<std::string>();
	}
	if (const auto c = body.find("cold_ok"); c != body.end() && !c->is_null()) {
		if (!c->is_boolean()) {
			error = "cold_ok: true or false";
			return false;
		}
		out.cold_ok = c->get<bool>();
	}
	return true;
}

std::string HostRoll::BaseOf(const std::string& r_host)
{
	return IsHex7Tail(r_host) ? r_host.substr(0, r_host.size() - 8) : r_host;
}

std::string HostRoll::THostName(const std::string& r_host, const std::string& release)
{
	// A dev release can share its entire commit with R. Keep the seven-hex suffix so BaseOf still
	// strips it on the next roll, but distinguish the timestamped release from its parent.
	auto suffix = "-" + Lower(release.substr(0, 7));
	if (release.find("-dev-") != std::string::npos || Lower(r_host) == Lower(BaseOf(r_host)) + suffix) {
		suffix = "-" + hs::release::Sha256Hex(release).substr(0, 7);
	}
	auto       base   = Lower(BaseOf(r_host));
	if (base.size() + suffix.size() > 24) {
		base.resize(24 - suffix.size());
	}
	return base + suffix;
}

json HostRoll::TSpec(const std::string& t_host, const std::string& base, const std::string& release)
{
	return json{
		{"name", "zonehost-" + t_host},
		{"bin", "zonehost"},
		{"release", release},
		{"kind", "zonehost"},
		{"args", json::array({"--host", t_host, "--like", base, "--ports", "{ports}"})},
		{"ports", "spare"},
		{"watchdog", true},
		{"restart", "always"},
		{"stop_timeout_s", 120},
	};
}

// --- start and abort ---

bool HostRoll::Start(const Options& options, const std::string& by, AuditFn audit, int64_t now_ms, int& status,
                     std::string& error)
{
	if (Running()) {
		status = 409;
		error  = fmt::format("rolling restart {} is running (onto {}): wait for it or abort it", m_id, m_release);
		return false;
	}
	if (Recovering()) {
		status = 409;
		error  = fmt::format("hs-control is still undraining {} host(s) a roll before its restart drained: try again "
		                     "shortly", m_orphans.size());
		return false;
	}
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	const auto nodes = m_io.nodes ? m_io.nodes() : json::array();

	// T: one release the nodes have, by its name or a prefix
	std::vector<std::string> found;
	for (const auto& r : ReleasesOn(nodes, "")) {
		if (r == options.release) {
			found = {r};
			break;
		}
		if (r.rfind(options.release, 0) == 0) {
			found.push_back(r);
		}
	}
	if (found.size() != 1) {
		status = found.empty() ? 404 : 409;
		error  = found.empty() ? fmt::format("no connected node has release {}", options.release)
		                       : fmt::format("{} names {} releases: give more of it", options.release, found.size());
		return false;
	}
	const auto release = found[0];

	// R: the hosts named, else every connected zone host under hs-node that is not an isolation host and not on T
	std::vector<json> chosen;
	if (!options.hosts.empty()) {
		for (const auto& name : options.hosts) {
			json match;
			for (const auto& h : hosts) {
				if (Str(h, "host") == name || (!Str(h, "process").empty() && Str(h, "process") == name)) {
					match = h;
				}
			}
			std::string why;
			if (match.is_null()) {
				why = "no zone host " + name;
			}
			else if (!match.value("connected", false)) {
				why = fmt::format("zone host {} is not connected", name);
			}
			else if (match.value("isolation", false)) {
				why = fmt::format("{} is an isolation host: it is started for one isolated zone and stopped when idle, "
				                  "not rolled", name);
			}
			else if (Str(match, "node").empty() || Str(match, "process").empty()) {
				why = fmt::format("zone host {} does not run under hs-node: nothing can start its replacement", name);
			}
			else if (Str(match, "release") == release) {
				why = fmt::format("zone host {} already runs release {}", name, release);
			}
			if (!why.empty()) {
				status = match.is_null() ? 404 : 409;
				error  = why;
				return false;
			}
			if (std::any_of(chosen.begin(), chosen.end(), [&](const json& c) { return Str(c, "host") == Str(match, "host"); })) {
				status = 400;
				error  = fmt::format("hosts names {} twice", Str(match, "host"));
				return false;
			}
			chosen.push_back(match);
		}
	}
	else {
		for (const auto& h : hosts) {
			if (h.value("connected", false) && !h.value("isolation", false) && !Str(h, "node").empty() &&
			    !Str(h, "process").empty() && Str(h, "release") != release) {
				chosen.push_back(h);
			}
		}
		// the quietest host first (hot-patch-ops.md 7.2.1: the hosts with the fewest players)
		const auto players = [](const json& h) {
			uint32_t n = 0;
			for (const auto& z : h.value("zones", json::array())) {
				n += U32(z, "players");
			}
			return n;
		};
		std::stable_sort(chosen.begin(), chosen.end(), [&](const json& a, const json& b) {
			const auto pa = players(a), pb = players(b);
			return pa != pb ? pa < pb : Str(a, "host") < Str(b, "host");
		});
	}
	if (chosen.empty()) {
		status = 409;
		error  = fmt::format("nothing to roll: every connected zone host under hs-node (isolation hosts aside) runs {}",
		                     release);
		return false;
	}

	std::vector<Pair> pairs;
	for (const auto& h : chosen) {
		Pair p;
		p.r_host    = Str(h, "host");
		p.r_process = Str(h, "process");
		p.node      = Str(h, "node");
		p.base      = BaseOf(p.r_host);
		if (p.base.size() > kMaxBaseLength) {
			// its T name would be cut to fit --host's 24 characters, and a later roll's --like would name no
			// zone_host.hosts entry (the host would lose its settings)
			status = 409;
			error  = fmt::format("zone host {}: a host rolled needs a name of at most {} characters (without an earlier "
			                     "roll's -<release> ending); {} has {}", p.r_host, kMaxBaseLength, p.base, p.base.size());
			return false;
		}
		p.t_host    = THostName(p.r_host, release);
		// A rollback can interrupt a drain while the original host still runs.
		// Reuse that sibling or two hosts with the same base survive the reversal.
		if (p.r_host != p.base) {
			for (const auto& other : hosts) {
				if (Str(other, "host") == p.base && other.value("connected", false) &&
				    !other.value("isolation", false) && Str(other, "node") == p.node &&
				    Str(other, "release") == release && !Str(other, "process").empty()) {
					p.t_host = p.base;
					break;
				}
			}
		}
		p.t_process = "zonehost-" + p.t_host;
		if (std::any_of(pairs.begin(), pairs.end(), [&](const Pair& q) { return q.t_host == p.t_host; })) {
			status = 409;
			error  = fmt::format("zone hosts {} and another host would both be replaced by {}", p.r_host, p.t_host);
			return false;
		}
		if (!ReleasesOn(nodes, p.node).count(release)) {
			status = 409;
			error  = fmt::format("node {} (zone host {}) does not have release {}: stage it first (hsctl release verify)",
			                     p.node, p.r_host, release);
			return false;
		}
		for (const auto& other : hosts) {
			if (Str(other, "host") != p.t_host || !other.value("connected", false)) {
				continue;
			}
			// a roll onto T that failed before left it up (it may run zones moved there): taken over, not started
			if (Str(other, "release") == release && !other.value("isolation", false) && Str(other, "node") == p.node) {
				p.adopt = true;
				continue;
			}
			status = 409;
			error  = fmt::format("zone host {} (the new host for {}) is connected already and does not run release {} "
			                     "on node {}", p.t_host, p.r_host, release, p.node);
			return false;
		}
		pairs.push_back(std::move(p));
	}

	m_options    = options;
	m_release    = release;
	m_by         = by;
	m_audit      = std::move(audit);
	m_state      = "running";
	m_message.clear();
	m_started_ms = now_ms;
	m_ended_ms   = 0;
	m_pairs      = std::move(pairs);
	m_current    = 0;
	m_generation = ++m_id;
	m_now_ms     = now_ms;
	std::vector<std::string> names;
	for (const auto& p : m_pairs) {
		names.push_back(p.r_host + " -> " + p.t_host + (p.adopt ? " (up already)" : ""));
	}
	const auto plan = fmt::format("rolling restart {} onto release {}: {} (deadline {} s, {} move(s) at a time, mode {}{})",
	                              m_id, m_release, fmt::join(names, ", "), options.deadline_s, options.parallel_moves,
	                              options.mode, options.cold_ok ? ", cold_ok: a zone that cannot move is kicked at the "
	                                                              "deadline" : "");
	Note(false, "Host roll: " + plan + " by " + by);
	if (m_audit) {
		m_audit("host.roll", m_release, "ok", "started: " + plan);
	}
	m_prefer_before = m_preferred;
	SetPrefer(m_release); // new zones go to the new release's hosts first (a pair's own T only once it is done)
	Tick(now_ms);
	return true;
}

bool HostRoll::Abort(const std::string& by, int64_t now_ms, std::string& error)
{
	if (!Running()) {
		error = "no rolling restart is running";
		return false;
	}
	if (m_state == "running") {
		m_state   = "aborting";
		m_message = "abort asked by " + by;
		Note(true, fmt::format("Host roll {}: abort asked by {}: no new move or pair starts", m_id, by));
		if (m_audit) {
			m_audit("host.roll.abort", m_release, "ok", fmt::format("rolling restart {} aborting", m_id));
		}
	}
	Tick(now_ms);
	return true;
}

// --- the steps ---

void HostRoll::Note(bool warning, const std::string& line) const
{
	if (m_io.log) {
		m_io.log(warning, line);
	}
}

void HostRoll::Publish(int64_t now_ms) const
{
	if (m_io.publish) {
		json e = Json(now_ms);
		e["op"] = "host.roll";
		m_io.publish(e);
	}
}

void HostRoll::SetPrefer(const std::string& release)
{
	m_preferred = release;
	if (m_io.prefer) {
		m_io.prefer(release);
	}
}

void HostRoll::UpdateHold()
{
	std::map<std::string, uint32_t> hold;
	if (Running() && m_current < m_pairs.size()) {
		const auto& p = m_pairs[m_current];
		if (p.phase == "start" || p.phase == "hello" || p.phase == "drain" || p.phase == "move" || p.phase == "empty") {
			// R's zones the pair has still to move to T (not moved, not given up, not on their way out)
			uint32_t   need = 0;
			const auto r    = HostOf(m_io.hosts ? m_io.hosts() : json::array(), p.r_host);
			for (const auto& z : r.is_object() ? r.value("zones", json::array()) : json::array()) {
				const auto it = p.zones.find(ZoneKey(Str(z, "zone"), U32(z, "instance_id")));
				if (Str(z, "state") == "stopping" || (it != p.zones.end() && (it->second.moved || it->second.left))) {
					continue;
				}
				++need;
			}
			hold[p.t_host] = need;
		}
	}
	if (m_hold_sent && hold == m_hold) {
		return;
	}
	m_hold      = std::move(hold);
	m_hold_sent = true;
	if (m_io.hold) {
		m_io.hold(m_hold);
	}
}

void HostRoll::Save()
{
	json drained = json::array();
	for (const auto& p : m_pairs) {
		if (p.drained && !p.undrained && p.phase != "done") {
			drained.push_back(json{{"host", p.r_host}, {"deadline_at_ms", p.deadline_at_ms ? p.deadline_at_ms
				: m_now_ms + static_cast<int64_t>(m_options.deadline_s) * 1000}});
		}
	}
	for (const auto& o : m_orphans) {
		drained.push_back(json{{"host", o.host}, {"deadline_at_ms", o.deadline_at_ms}});
	}
	const json state{{"roll", m_id}, {"release", m_release}, {"drained", drained}};
	auto       dump = state.dump();
	if (dump == m_saved) {
		return;
	}
	m_saved = std::move(dump);
	if (m_io.save) {
		m_io.save(state);
	}
}

void HostRoll::Recover(const json& saved, int64_t now_ms)
{
	m_now_ms = now_ms;
	if (!saved.is_object() || !saved.contains("drained") || !saved["drained"].is_array()) {
		return;
	}
	for (const auto& d : saved["drained"]) {
		const auto host = Str(d, "host");
		if (host.empty() || std::any_of(m_orphans.begin(), m_orphans.end(), [&](const Orphan& o) { return o.host == host; })) {
			continue;
		}
		Orphan o;
		o.host           = host;
		o.deadline_at_ms = d.contains("deadline_at_ms") && d["deadline_at_ms"].is_number_integer()
		                       ? d["deadline_at_ms"].get<int64_t>() : now_ms + static_cast<int64_t>(kDefaultDeadlineS) * 1000;
		m_orphans.push_back(o);
		Note(true, fmt::format("Host roll: hs-control restarted while rolling restart {} held {} drained: it is undrained "
		                       "once its link is up, so its drain deadline does not kick its players (run the roll again "
		                       "to go on)", saved.value("roll", json(0)).dump(), host));
	}
	Save();
}

void HostRoll::StepOrphans(int64_t now_ms)
{
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	for (size_t i = 0; i < m_orphans.size();) {
		auto&      o = m_orphans[i];
		const auto h = HostOf(hosts, o.host);
		if (h.is_object() && h.value("connected", false)) {
			if (h.value("accepting", true)) {
				Note(false, fmt::format("Host roll: {} takes zones again (undrained)", o.host));
				m_orphans.erase(m_orphans.begin() + static_cast<std::ptrdiff_t>(i));
				continue;
			}
			if (!o.asked && now_ms >= o.next_try_ms && m_io.undrain) {
				o.asked         = true;
				const auto host = o.host;
				m_io.undrain(host, [this, host](bool ok, const std::string& message) {
					const auto it = std::find_if(m_orphans.begin(), m_orphans.end(), [&](const Orphan& x) { return x.host == host; });
					if (it == m_orphans.end()) {
						return;
					}
					Note(!ok, fmt::format("Host roll: {} undrained after hs-control's restart: {}", host, ok ? "ok" : message));
					if (ok) {
						m_orphans.erase(it);
					}
					else {
						it->asked       = false;
						it->next_try_ms = m_now_ms + kOrphanRetryS * 1000;
					}
					Save();
				});
				// the answer may have come at once (and erased it)
				if (i < m_orphans.size() && m_orphans[i].host == host) {
					++i;
				}
				continue;
			}
		}
		else if (now_ms > o.deadline_at_ms + kEmptyGraceS * 1000) {
			Note(true, fmt::format("Host roll: {} did not come back before its drain deadline: nothing left to undrain", o.host));
			m_orphans.erase(m_orphans.begin() + static_cast<std::ptrdiff_t>(i));
			continue;
		}
		++i;
	}
	Save();
}

json HostRoll::HostOf(const json& hosts, const std::string& name) const
{
	for (const auto& h : hosts) {
		if (Str(h, "host") == name) {
			return h;
		}
	}
	return json();
}

size_t HostRoll::InFlight(const Pair& p) const
{
	return static_cast<size_t>(std::count_if(p.zones.begin(), p.zones.end(), [](const auto& kv) { return kv.second.in_flight; }));
}

void HostRoll::Phase(Pair& p, const std::string& phase, int64_t now_ms, const std::string& message)
{
	p.phase       = phase;
	p.phase_at_ms = now_ms;
	p.asked       = false;
	if (!message.empty()) {
		p.message = message;
	}
	Note(false, fmt::format("Host roll {}: {} -> {}: {}{}", m_id, p.r_host, p.t_host, phase,
	                        message.empty() ? std::string() : " (" + message + ")"));
	Publish(now_ms);
}

void HostRoll::Finish(const std::string& state, int64_t now_ms)
{
	m_state    = state;
	m_ended_ms = now_ms;
	++m_generation; // callbacks of this roll that come later are dropped
	if (state != "done") {
		SetPrefer(m_prefer_before); // a release that failed (or was aborted) does not draw new zones
	}
	UpdateHold(); // nothing held now
	Save();
	uint32_t moved = 0, left = 0, done = 0;
	for (const auto& p : m_pairs) {
		moved += p.moved;
		left += p.left;
		done += p.phase == "done" ? 1 : 0;
	}
	const auto summary = fmt::format("rolling restart {} onto {} {}: {} of {} host(s) replaced, {} zone(s) moved, {} could "
	                                 "not be moved{}", m_id, m_release, state, done, m_pairs.size(), moved, left,
	                                 m_message.empty() ? std::string() : "; " + m_message);
	Note(state != "done", "Host roll: " + summary);
	if (m_audit) {
		m_audit("host.roll", m_release, state == "done" ? "ok" : "failed", summary);
	}
	Publish(now_ms);
}

void HostRoll::Fail(Pair& p, const std::string& why, int64_t now_ms)
{
	p.phase   = m_state == "aborting" ? "aborted" : "failed";
	p.message = why;
	m_message = fmt::format("{} -> {}: {}", p.r_host, p.t_host, why);
	Note(true, fmt::format("Host roll {}: {}", m_id, m_message));
	if (p.drained && !p.undrained) {
		const auto r = HostOf(m_io.hosts ? m_io.hosts() : json::array(), p.r_host);
		if (r.is_object() && r.value("connected", false) && m_io.undrain) {
			// its zones stay where they are: without this its drain deadline would stop them and kick their players.
			// Also when the drain went unanswered (it may have been taken) or R holds no zone (harmless then)
			const auto host = p.r_host;
			const auto id   = m_id;
			const auto idx  = static_cast<size_t>(&p - m_pairs.data());
			m_io.undrain(host, [this, host, id, idx](bool ok, const std::string& message) {
				Note(!ok, fmt::format("Host roll: {} undrained after the roll ended: {}", host, ok ? "ok" : message));
				if (ok && id == m_id && idx < m_pairs.size()) {
					m_pairs[idx].undrained = true;
					Save();
				}
			});
		}
		else {
			p.undrained = true; // gone: a host that comes back starts undrained
		}
	}
	Finish(m_state == "aborting" ? "aborted" : "failed", now_ms);
}

void HostRoll::StepStart(Pair& p, int64_t now_ms)
{
	if (p.asked) {
		return; // proc.start is out
	}
	if (m_state == "aborting") {
		Finish("aborted", now_ms);
		return;
	}
	const auto nodes = m_io.nodes ? m_io.nodes() : json::array();
	if (FreeBlocks(nodes, p.node) < 1) {
		// the pair before gives its R host's block back when it stops (hs-node reports its pool with each exit)
		if (now_ms - p.phase_at_ms > static_cast<int64_t>(m_options.start_timeout_s) * 1000) {
			Fail(p, fmt::format("node {} has no free port block for {} (node.ports, node.spare_blocks)", p.node, p.t_host),
			     now_ms);
		}
		return;
	}
	p.asked        = true;
	const auto gen = m_generation;
	const auto idx = m_current;
	m_io.start(p.node, TSpec(p.t_host, p.base, m_release), [this, gen, idx](bool ok, const std::string& message) {
		if (gen != m_generation || idx >= m_pairs.size()) {
			return;
		}
		auto&      pp  = m_pairs[idx];
		const auto now = m_now_ms;
		if (!ok) {
			Fail(pp, fmt::format("{} not started on node {}: {}", pp.t_process, pp.node, message), now);
			return;
		}
		if (m_state == "aborting") {
			Finish("aborted", now); // the new host stays up; R keeps its zones
			return;
		}
		Phase(pp, "hello", now, fmt::format("{} started from release {}", pp.t_process, m_release));
	});
}

void HostRoll::StepHello(Pair& p, int64_t now_ms)
{
	if (m_state == "aborting") {
		Finish("aborted", now_ms);
		return;
	}
	const auto t = HostOf(m_io.hosts ? m_io.hosts() : json::array(), p.t_host);
	if (t.is_object() && t.value("connected", false) && t.value("accepting", true)) {
		Phase(p, "drain", now_ms, fmt::format("{} up (release {})", p.t_host, Str(t, "release")));
		return;
	}
	if (now_ms - p.phase_at_ms > static_cast<int64_t>(m_options.start_timeout_s) * 1000) {
		Fail(p, fmt::format("{} did not say hello to hs-control within {} s", p.t_host, m_options.start_timeout_s), now_ms);
	}
}

void HostRoll::StepMove(Pair& p, int64_t now_ms)
{
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	const auto r     = HostOf(hosts, p.r_host);
	const auto t     = HostOf(hosts, p.t_host);
	if (!t.is_object() || !t.value("connected", false)) {
		Fail(p, fmt::format("{} is gone (its link to hs-control is down)", p.t_host), now_ms);
		return;
	}
	const bool r_up = r.is_object() && r.value("connected", false);
	// the zones R runs now
	std::set<std::string> present;
	if (r_up) {
		for (const auto& z : r.value("zones", json::array())) {
			const auto zone = Str(z, "zone");
			if (zone.empty()) {
				continue;
			}
			const auto key = ZoneKey(zone, U32(z, "instance_id"));
			present.insert(key);
			auto& m = p.zones[key];
			if (m.zone.empty()) {
				m.zone        = zone;
				m.zone_id     = U32(z, "zone_id");
				m.instance_id = U32(z, "instance_id");
			}
		}
	}
	const bool aborting = m_state == "aborting";
	if (aborting || !p.pause.empty()) {
		if (InFlight(p) == 0) {
			// undrains R: its zones stay where they are
			Fail(p, aborting ? (m_message.empty() ? "aborted" : m_message) : p.pause, now_ms);
		}
		return;
	}
	// the zones R still has that the pair is not done with
	std::vector<std::pair<uint32_t, std::string>> movable; // the quietest first
	size_t                                        waiting = 0;
	for (const auto& z : r_up ? r.value("zones", json::array()) : json::array()) {
		const auto key = ZoneKey(Str(z, "zone"), U32(z, "instance_id"));
		auto       it  = p.zones.find(key);
		if (it == p.zones.end() || it->second.moved || it->second.left) {
			continue;
		}
		if (Str(z, "state") == "stopping") {
			continue; // on its way out by itself (an empty dynamic zone's timer, a stop)
		}
		++waiting;
		if (!it->second.in_flight && Str(z, "state") == "running" && now_ms >= it->second.retry_at_ms) {
			movable.emplace_back(U32(z, "players"), key);
		}
	}
	if (m_options.cold_ok) {
		if (now_ms > p.deadline_at_ms + kEmptyGraceS * 1000) {
			Fail(p, fmt::format("{} still has {} zone(s) {} s past its drain deadline", p.r_host, present.size(),
			                    kEmptyGraceS), now_ms);
			return;
		}
	}
	else if (waiting > 0) {
		// without cold_ok nothing is left to the deadline: stop short of it, so R is undrained and nobody is kicked
		const int64_t margin = std::min<int64_t>(kDeadlineMarginS, m_options.deadline_s / 4);
		if (now_ms >= p.deadline_at_ms - margin * 1000) {
			Fail(p, fmt::format("{} zone(s) on {} not moved {} s before its drain deadline: {} undrained, its players "
			                    "stay (cold_ok leaves them to the deadline)", waiting, p.r_host, margin, p.r_host), now_ms);
			return;
		}
	}
	std::sort(movable.begin(), movable.end());
	for (const auto& [players, key] : movable) {
		if (InFlight(p) >= m_options.parallel_moves || !p.pause.empty()) {
			break;
		}
		auto& m     = p.zones[key];
		m.in_flight = true;
		++m.tries;
		const auto gen = m_generation;
		const auto idx = m_current;
		Note(false, fmt::format("Host roll {}: moving {} ({} player(s)) from {} to {}, try {} of {}", m_id, key, players,
		                        p.r_host, p.t_host, m.tries, kMoveTries));
		m_io.move(m.zone, m.instance_id, p.t_host, m_options.mode, [this, gen, idx, key](MoveResult res) {
			if (gen != m_generation || idx >= m_pairs.size()) {
				return;
			}
			auto& pp = m_pairs[idx];
			auto  it = pp.zones.find(key);
			if (it == pp.zones.end()) {
				return;
			}
			auto&      mm    = it->second;
			const auto audit = AuditKey(mm.zone, mm.instance_id);
			mm.in_flight     = false;
			if (res.ok) {
				mm.moved     = true;
				mm.freeze_ms = res.body.is_object() ? res.body.value("freeze_ms", uint64_t{0}) : 0;
				++pp.moved;
				Note(false, fmt::format("Host roll {}: {} moved to {} (frozen {} ms)", m_id, key, pp.t_host, mm.freeze_ms));
				if (m_audit) {
					m_audit("zone.move", audit, "ok", fmt::format("rolling restart {}: {} -> {}, frozen {} ms", m_id,
					                                              pp.r_host, pp.t_host, mm.freeze_ms));
				}
				return;
			}
			mm.last_error  = res.reason;
			mm.retry_at_ms = m_now_ms + kRetryBackoffS * 1000; // the host lists catch up (metrics every 5 s)
			if (!res.sent) {
				// refused by its plan (hs-control's host list): the move never reached R, not a try
				--mm.tries;
				++mm.refusals;
				Note(true, fmt::format("Host roll {}: move of {} to {} not sent: {}; again in {} s", m_id, key, pp.t_host,
				                       res.reason, kRetryBackoffS));
				return;
			}
			const bool last = mm.tries >= kMoveTries;
			if (last) {
				mm.left = true;
				++pp.left;
				if (!m_options.cold_ok && pp.pause.empty()) {
					pp.pause = fmt::format("{} could not be moved to {} ({}): {} undrained, its players stay "
					                       "(hot-patch-ops.md 7.4; cold_ok leaves such a zone to the deadline)", key,
					                       pp.t_host, res.reason, pp.r_host);
				}
			}
			Note(true, fmt::format("Host roll {}: move of {} to {} failed (try {} of {}): {}{}", m_id, key, pp.t_host,
			                       mm.tries, kMoveTries, res.reason,
			                       !last                ? "; again in " + std::to_string(kRetryBackoffS) + " s"
			                       : m_options.cold_ok ? "; left on " + pp.r_host + " for its drain deadline"
			                                           : std::string("; the pair stops after the moves in flight")));
			if (m_audit) {
				m_audit("zone.move", audit, "failed", fmt::format("rolling restart {}: {} -> {}: {}", m_id, pp.r_host,
				                                                  pp.t_host, res.reason));
			}
		});
	}
	if (waiting == 0 && InFlight(p) == 0) {
		Phase(p, "empty", now_ms, fmt::format("{} zone(s) moved, {} left to the deadline", p.moved, p.left));
	}
}

void HostRoll::StepEmpty(Pair& p, int64_t now_ms)
{
	if (m_state == "aborting") {
		Fail(p, m_message.empty() ? "aborted" : m_message, now_ms); // undrains R: what it still holds stays there
		return;
	}
	const auto r = HostOf(m_io.hosts ? m_io.hosts() : json::array(), p.r_host);
	if (!r.is_object() || !r.value("connected", false) || r.value("zones", json::array()).empty()) {
		Phase(p, "stop", now_ms);
		return;
	}
	// a zone that is not done with (it came up after the drain began): back to the moves
	for (const auto& z : r.value("zones", json::array())) {
		const auto it = p.zones.find(ZoneKey(Str(z, "zone"), U32(z, "instance_id")));
		if ((it == p.zones.end() || (!it->second.moved && !it->second.left)) && Str(z, "state") != "stopping" &&
		    m_state == "running") {
			Phase(p, "move", now_ms, "a zone came up on " + p.r_host);
			return;
		}
	}
	if (now_ms > p.deadline_at_ms + kEmptyGraceS * 1000) {
		Fail(p, fmt::format("{} still has {} zone(s) {} s past its drain deadline", p.r_host,
		                    r.value("zones", json::array()).size(), kEmptyGraceS), now_ms);
	}
}

void HostRoll::Tick(int64_t now_ms)
{
	m_now_ms = now_ms;
	if (!m_orphans.empty()) {
		StepOrphans(now_ms);
	}
	if (!Running()) {
		return;
	}
	Step(now_ms);
	if (Running()) {
		UpdateHold();
		Save();
	}
}

void HostRoll::Step(int64_t now_ms)
{
	// a few steps in one tick when each finishes at once (a pair's stop answered: the next pair's start)
	for (int guard = 0; guard < 8 && Running(); ++guard) {
		if (m_current >= m_pairs.size()) {
			Finish(m_state == "aborting" ? "aborted" : "done", now_ms);
			return;
		}
		auto&      p      = m_pairs[m_current];
		const auto before = p.phase;
		if (p.phase == "pending") {
			if (m_state == "aborting") {
				Finish("aborted", now_ms);
				return;
			}
			if (p.adopt) {
				Phase(p, "hello", now_ms, fmt::format("{} runs release {} already: adopted", p.t_host, m_release));
				StepHello(p, now_ms);
			}
			else {
				Phase(p, "start", now_ms);
				StepStart(p, now_ms);
			}
		}
		else if (p.phase == "start") {
			StepStart(p, now_ms);
		}
		else if (p.phase == "hello") {
			StepHello(p, now_ms);
		}
		else if (p.phase == "drain") {
			if (m_state == "aborting") {
				if (!p.asked) {
					Finish("aborted", now_ms);
				}
				return;
			}
			if (!p.asked) {
				p.asked        = true;
				p.drained      = true; // from here on undone when the roll ends: an unanswered drain may have been taken
				const auto gen = m_generation;
				const auto idx = m_current;
				m_io.drain(p.r_host, m_options.deadline_s, [this, gen, idx](bool ok, const std::string& message) {
					if (gen != m_generation || idx >= m_pairs.size()) {
						return;
					}
					const auto now_ms = m_now_ms;
					auto&      pp     = m_pairs[idx];
					if (!ok) {
						Fail(pp, fmt::format("{} not drained: {}", pp.r_host, message), now_ms);
						return;
					}
					pp.deadline_at_ms = now_ms + static_cast<int64_t>(m_options.deadline_s) * 1000;
					Phase(pp, "move", now_ms, fmt::format("{} drained, deadline {} s", pp.r_host, m_options.deadline_s));
				});
			}
		}
		else if (p.phase == "move") {
			StepMove(p, now_ms);
		}
		else if (p.phase == "empty") {
			StepEmpty(p, now_ms);
		}
		else if (p.phase == "stop") {
			if (!p.asked) {
				p.asked        = true;
				const auto gen = m_generation;
				const auto idx = m_current;
				m_io.stop(p.r_host, [this, gen, idx](bool ok, const std::string& message) {
					if (gen != m_generation || idx >= m_pairs.size()) {
						return;
					}
					const auto now_ms = m_now_ms;
					auto&      pp     = m_pairs[idx];
					if (!ok) {
						Fail(pp, fmt::format("{} not stopped: {}", pp.r_host, message), now_ms);
						return;
					}
					Phase(pp, "done", now_ms, fmt::format("{} stopped; its block is the spare", pp.r_host));
				});
			}
		}
		else if (p.phase == "done") {
			++m_current;
			continue;
		}
		if (!Running() || p.phase == before) {
			return;
		}
	}
}

// --- GET hosts/roll ---

json HostRoll::PairJson(const Pair& p) const
{
	json zones = json::array();
	for (const auto& [key, z] : p.zones) {
		zones.push_back(json{{"zone", z.zone}, {"zone_id", z.zone_id}, {"instance_id", z.instance_id}, {"tries", z.tries},
		                     {"in_flight", z.in_flight}, {"moved", z.moved}, {"left", z.left},
		                     {"error", z.last_error}, {"freeze_ms", z.freeze_ms}, {"refusals", z.refusals}});
	}
	return json{
		{"r_host", p.r_host},
		{"r_process", p.r_process},
		{"node", p.node},
		{"t_host", p.t_host},
		{"t_process", p.t_process},
		{"phase", p.phase},
		{"message", p.message},
		{"moved", p.moved},
		{"left", p.left},
		{"adopted", p.adopt},
		{"pause", p.pause},
		{"deadline_at_ms", p.deadline_at_ms ? json(p.deadline_at_ms) : json(nullptr)},
		{"zones", zones},
	};
}

json HostRoll::Json(int64_t now_ms) const
{
	if (m_id == 0) {
		return json{{"state", "none"}};
	}
	json pairs = json::array();
	for (const auto& p : m_pairs) {
		pairs.push_back(PairJson(p));
	}
	return json{
		{"id", m_id},
		{"state", m_state},
		{"release", m_release},
		{"by", m_by},
		{"started_at_ms", m_started_ms},
		{"ended_at_ms", m_ended_ms ? json(m_ended_ms) : json(nullptr)},
		{"elapsed_s", ((m_ended_ms ? m_ended_ms : now_ms) - m_started_ms) / 1000},
		{"message", m_message},
		{"options", json{{"hosts", m_options.hosts}, {"deadline_s", m_options.deadline_s},
		                 {"parallel_moves", m_options.parallel_moves}, {"mode", m_options.mode},
		                 {"start_timeout_s", m_options.start_timeout_s}, {"cold_ok", m_options.cold_ok}}},
		{"recovering", m_orphans.size()},
		{"current", m_current < m_pairs.size() ? json(m_current) : json(nullptr)},
		{"pairs", pairs},
	};
}

} // namespace hs::control
