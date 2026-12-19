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
#include "hs-control/cluster.h"
#include <ctime>

#include "common/hs_host_protocol.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>

namespace hs::control {

using nlohmann::json;
namespace pl = hs::placement;
namespace hh = hs::hosts;

namespace {

std::string Str(const json& j, const char* key)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool IsNumber(const std::string& s)
{
	return !s.empty() && s.size() <= 10 && s.find_first_not_of("0123456789") == std::string::npos;
}

std::string Why(const Cluster::Result& r)
{
	return r.answered ? r.body.value("message", std::string(protocol::StatusName(r.status))) : r.error;
}

} // namespace

std::vector<Cluster::IsolationEntry> Cluster::IsolationEntries(const std::string& text)
{
	std::vector<IsolationEntry> out;
	const auto j = json::parse(text, nullptr, false);
	if (!j.is_object() || !j.contains("zone_host") || !j["zone_host"].is_object()) {
		return out;
	}
	const auto& zh = j["zone_host"];
	if (!zh.contains("hosts") || !zh["hosts"].is_object()) {
		return out;
	}
	for (const auto& [name, h] : zh["hosts"].items()) {
		if (!h.is_object() || !h.contains("isolation") || !h["isolation"].is_boolean() || !h["isolation"].get<bool>()) {
			continue;
		}
		out.push_back(IsolationEntry{name, "zonehost-" + name, Str(h, "machine")});
	}
	std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.host < b.host; });
	return out;
}

Cluster::Cluster(Io io, std::vector<IsolationEntry> isolation) : m_io(std::move(io)), m_isolation(std::move(isolation))
{
}

void Cluster::Note(bool warning, const std::string& line)
{
	if (m_io.log) {
		m_io.log(warning, line);
	}
}

void Cluster::Publish(const json& event)
{
	if (m_io.publish) {
		m_io.publish(event);
	}
}

// --- state ---

std::vector<pl::HostView> Cluster::Hosts()
{
	auto hosts = pl::HostsFrom(m_io.hosts ? m_io.hosts() : json::array(), m_io.world_zones ? m_io.world_zones() : json::array());
	return hosts;
}

void Cluster::Load(int64_t now)
{
	if (m_loaded || m_loading) {
		return;
	}
	if (!m_io.load) {
		m_loaded = true;
		Recompute(now);
		return;
	}
	m_loading = true;
	m_io.load([this, now](std::vector<pl::Placement> rows, bool ok) {
		m_loading = false;
		if (!ok) {
			Note(true, "Placement: hs_zone_placement could not be read (is custom migration 36 applied?): starting empty");
		}
		for (auto& r : rows) {
			if (r.zone_id) {
				m_rows[r.Key()] = std::move(r);
			}
		}
		m_loaded = true;
		Note(false, fmt::format("Placement: [{}] rows read", m_rows.size()));
		Recompute(now);
		Push(now);
	});
}

void Cluster::Write(const pl::Placement& p)
{
	if (m_io.db) {
		m_io.db({[p](const auto& escape) { return pl::UpsertPlacementSql(p, escape); }});
	}
}

void Cluster::Remove(const pl::Placement& p)
{
	if (m_io.db) {
		m_io.db({[p](const auto&) { return pl::DeletePlacementSql(p.zone_id, p.instance_id); }});
	}
}

void Cluster::HostRow(const json& hello, int64_t now)
{
	auto row = pl::HostRowFromHello(hello, now);
	if (row.name.empty()) {
		return;
	}
	if (m_io.db) {
		m_io.db({[row](const auto& escape) { return pl::UpsertHostSql(row, escape); }});
	}
}

void Cluster::HostState(const std::string& host, const std::string& st, int64_t deadline, int64_t now)
{
	if (m_io.db) {
		m_io.db({[host, st, deadline, now](const auto& escape) { return pl::HostStateSql(host, st, deadline, now, escape); }});
	}
}

void Cluster::Recompute(int64_t now)
{
	if (!m_loaded) {
		return;
	}
	auto hosts = Hosts();
	for (auto& h : hosts) {
		for (auto& z : h.zones) {
			m_weights.Add(z.Key(), now, z.weight);
			z.weight = m_weights.Average(z.Key(), now, z.weight);
		}
	}
	const auto out = pl::Recompute(hosts, m_rows, now);
	for (const auto& r : out.upsert) {
		Write(r);
	}
	for (const auto& r : out.remove) {
		Remove(r);
		m_weights.Forget(r.Key());
	}
	if (out.changed) {
		Push(now);
		Publish(json{{"op", "placement"}, {"changed", out.upsert.size()}, {"removed", out.remove.size()}});
	}
}

pl::Push Cluster::PushOf(int64_t now) const
{
	pl::Push p;
	p.at = now;
	for (const auto& [key, r] : m_rows) {
		p.zones.push_back(r);
	}
	std::set<std::string> iso;
	for (const auto& e : m_isolation) {
		iso.insert(e.host);
	}
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	for (const auto& h : hosts) {
		const auto name = Str(h, "host");
		if (name.empty()) {
			continue;
		}
		if (h.value("isolation", false)) {
			iso.insert(name);
		}
		if (h.value("connected", false) && !h.value("accepting", true)) {
			p.draining.push_back(name);
		}
		// H5-8: the connected hosts of the preferred release (a rolling restart's new release) take new zones first
		// (not a host a pair still moves zones to: the room is theirs)
		if (!m_prefer_release.empty() && h.value("connected", false) && Str(h, "release") == m_prefer_release &&
		    !m_roll_hold.count(name)) {
			p.prefer.push_back(name);
		}
	}
	p.isolation_hosts.assign(iso.begin(), iso.end());
	p.reserve = m_roll_hold;
	return p;
}

void Cluster::Push(int64_t now)
{
	if (!m_loaded || !m_io.world) {
		return;
	}
	m_io.world(pl::PushJson(PushOf(now)), [this](Result r) {
		if (!(r.answered && r.status == protocol::Status::Ok) && r.error.find("not connected") == std::string::npos) {
			Note(true, fmt::format("Placement: world did not take the placement: {}", Why(r)));
		}
	});
}

void Cluster::SetPreferredRelease(const std::string& release, int64_t now)
{
	if (release == m_prefer_release) {
		return;
	}
	m_prefer_release = release;
	Note(false, release.empty() ? std::string("Placement: no preferred release")
	                            : fmt::format("Placement: new zones go to the hosts of release [{}] first", release));
	Push(now);
}

void Cluster::SetRollHold(std::map<std::string, uint32_t> hold, int64_t now)
{
	if (hold == m_roll_hold) {
		return;
	}
	m_roll_hold = std::move(hold);
	Push(now);
}

void Cluster::OnWorldHello()
{
	Push(0);
}

void Cluster::Tick(int64_t now)
{
	if (!m_loaded) {
		Load(now);
		return;
	}
	for (auto it = m_auto_isolation.begin(); it != m_auto_isolation.end();) {
		if (now < it->second.second) {
			++it;
			continue;
		}
		auto row = m_rows.find(it->first);
		const auto host = it->second.first;
		it = m_auto_isolation.erase(it);
		if (row != m_rows.end() && row->second.isolated && row->second.primary == host) {
			const auto zone = row->second.zone;
			Clear(zone, row->second.instance_id, now, [](Answer) {});
		}
	}
	Recompute(now);
	Backups(now);
	KeepIsolationUp(Hosts(), now);
	for (auto it = m_pending_stops.begin(); it != m_pending_stops.end();) {
		if (now - it->second.asked >= kPendingStopS) {
			Note(true, fmt::format("Placement: {} not stopped for its isolation: host [{}] said no hello in {} s; it "
			                       "runs where it is (stop it with zone stop once the host is up)",
			                       pl::ZoneText(it->second.zone, it->second.instance_id), it->second.iso_host,
			                       now - it->second.asked));
			Publish(json{{"op", "zone.isolate.stop_dropped"}, {"zone", it->second.zone}, {"zone_id", it->second.zone_id},
			             {"instance_id", it->second.instance_id}, {"host", it->second.iso_host}});
			it = m_pending_stops.erase(it);
		}
		else {
			++it;
		}
	}
	if (now < m_next_minute) {
		return;
	}
	m_next_minute = now + pl::kRebalanceEveryS;
	const auto hosts_json = m_io.hosts ? m_io.hosts() : json::array();
	for (const auto& h : hosts_json) {
		if (h.value("connected", false)) {
			HostRow(h, now); // HostLinks' host JSON carries the hello's fields (state from accepting)
		}
	}
	auto hosts = Hosts();
	for (auto& h : hosts) {
		for (auto& z : h.zones) {
			z.weight = m_weights.Average(z.Key(), now, z.weight);
		}
	}
	Rebalance(hosts, now);
	StopIdleIsolation(hosts, now);
	Push(now);
}

void Cluster::Rebalance(const std::vector<pl::HostView>& hosts, int64_t now)
{
	std::vector<pl::Placement> rows;
	for (const auto& [k, r] : m_rows) {
		rows.push_back(r);
	}
	m_advice        = pl::Rebalance(hosts, rows, m_host_moved, now);
	const auto text = m_advice.any ? fmt::format("move {} from {} to {} ({}, weight {:.1f})",
	                                             pl::ZoneText(m_advice.zone, m_advice.instance_id), m_advice.from,
	                                             m_advice.to, m_advice.reason, m_advice.weight)
	                               : m_advice.note;
	if (text != m_advice_text) {
		m_advice_text = text;
		if (!text.empty()) {
			// planned moves come with S5-17: until then the advice only steers (world boots on the lowest load)
			Note(false, fmt::format("Placement: rebalance advice: {} (advice only until planned moves exist)", text));
		}
	}
}

void Cluster::StopIdleIsolation(const std::vector<pl::HostView>& hosts, int64_t now)
{
	std::set<std::string> named;
	for (const auto& [k, r] : m_rows) {
		if (r.isolated && !r.primary.empty()) {
			named.insert(r.primary);
		}
	}
	for (const auto& h : hosts) {
		if (!h.isolation || !h.connected) {
			m_idle_since.erase(h.name);
			if (!h.connected) {
				m_stopping.erase(h.name);
			}
			continue;
		}
		for (const auto& e : m_isolation) {
			if (e.host == h.name) {
				m_starting.erase(e.process); // it came up
			}
		}
		if (!h.zones.empty() || named.count(h.name)) {
			m_idle_since.erase(h.name);
			continue;
		}
		auto [it, fresh] = m_idle_since.try_emplace(h.name, now);
		if (fresh || now - it->second < kIdleIsolationStopS || m_stopping.count(h.name) || !m_io.stop_host) {
			continue;
		}
		m_stopping.insert(h.name);
		Note(false, fmt::format("Placement: isolation host [{}] idle for {} s with no isolated zone: stopping it", h.name,
		                       now - it->second));
		const auto name = h.name;
		m_io.stop_host(name, [this, name](bool ok, const std::string& message) {
			if (!ok) {
				m_stopping.erase(name);
				Note(true, fmt::format("Placement: isolation host [{}] not stopped: {}", name, message));
			}
		});
	}
}

void Cluster::OnHostEvent(const json& event, int64_t now)
{
	const auto op   = Str(event, "op");
	const auto host = Str(event, "host");
	if (op == hs::zone_copy::op::kStale || op == hs::zone_copy::op::kFresh) {
		Publish(event); // S5-19: a copy's alert (HostLinks logs it); the placement does not change
		return;
	}
	if (op == "host.hello") {
		m_stopping.erase(host);
		if (m_io.hosts) {
			for (const auto& h : m_io.hosts()) {
				if (Str(h, "host") == host) {
					HostRow(h, now);
				}
			}
		}
	}
	else if (op == "host.lost") {
		HostState(host, pl::state::kDown, 0, now);
		m_drain_at.erase(host);
		m_stopping.erase(host); // gone: a later start is a new run
	}
	Recompute(now);
	if (op == "host.hello" || op == "host.lost") {
		for (auto it = m_backups.begin(); it != m_backups.end();) {
			// a host that said hello again (it restarted) gets its zones' backups anew; a lost one keeps none
			it = it->second.first.host == host ? m_backups.erase(it) : std::next(it);
		}
	}
	if (op == "host.hello") {
		RunPendingStops(host);
	}
	if (!m_prefer_release.empty() && (op == "host.hello" || op == "host.lost")) {
		Push(now); // H5-8: the preferred hosts changed with the host list
	}
	Publish(event);
}

std::vector<hs::zone_copy::Assignment> Cluster::SentBackups() const
{
	std::vector<hs::zone_copy::Assignment> out;
	out.reserve(m_backups.size());
	for (const auto& [key, sent] : m_backups) {
		out.push_back(sent.first);
	}
	return out;
}

void Cluster::Backups(int64_t now)
{
	if (!m_loaded || !m_io.hosts || !m_io.host) {
		return;
	}
	std::vector<pl::Placement> rows;
	rows.reserve(m_rows.size());
	for (const auto& [key, r] : m_rows) {
		rows.push_back(r);
	}
	std::set<std::string> seen;
	for (const auto& a : hs::zone_copy::Assignments(m_io.hosts(), rows)) {
		const std::string key = a.Key();
		seen.insert(key);
		auto it = m_backups.find(key);
		if (it != m_backups.end() && it->second.first == a && now - it->second.second < hs::zone_copy::kReassertS) {
			continue;
		}
		const bool changed = it == m_backups.end() || it->second.first != a;
		m_backups[key] = {a, now};
		if (changed) {
			Note(false, fmt::format("Placement: {} on [{}]: backup [{}]", pl::ZoneText(a.zone, a.instance_id), a.host,
				a.backup.empty() ? std::string("none") : a.backup));
		}
		m_io.host(a.host, hs::zone_copy::op::kZoneBackup, hs::zone_copy::AssignmentJson(a),
			[this, a](Result r) {
				if (!(r.answered && r.status == protocol::Status::Ok)) {
					// asked again with the reassertion (a host of an older build does not know the op)
					Note(true, fmt::format("Placement: host [{}] did not take the backup of {}: {}", a.host,
						pl::ZoneText(a.zone, a.instance_id), Why(r)));
				}
			}, 10000);
	}
	for (auto it = m_backups.begin(); it != m_backups.end();) {
		it = seen.count(it->first) ? std::next(it) : m_backups.erase(it);
	}
}

bool Cluster::StartIsolation(const IsolationEntry& e, int64_t now)
{
	if (!m_io.start_process || m_starting.count(e.process) || m_stopping.count(e.host)) {
		return false; // asked already; or still shutting down (KeepIsolationUp starts it once it is gone)
	}
	if (const auto it = m_start_asked.find(e.process); it != m_start_asked.end() && now - it->second < kIsolationStartGapS) {
		return false;
	}
	m_start_asked[e.process] = now;
	m_starting.insert(e.process);
	const auto process = e.process;
	m_io.start_process(process, [this, process](bool ok, const std::string& message) {
		m_starting.erase(process);
		Note(!ok, fmt::format("Placement: isolation host process [{}] {}", process, ok ? "started" : "not started: " + message));
	});
	return true;
}

void Cluster::KeepIsolationUp(const std::vector<pl::HostView>& hosts, int64_t now)
{
	for (const auto& [key, r] : m_rows) {
		if (!r.isolated || r.primary.empty()) {
			continue;
		}
		const bool up = std::any_of(hosts.begin(), hosts.end(), [&](const pl::HostView& h) {
			return h.name == r.primary && h.connected;
		});
		if (up) {
			continue;
		}
		for (const auto& e : m_isolation) {
			if (e.host == r.primary && StartIsolation(e, now)) {
				Note(true, fmt::format("Placement: {} is isolated on host [{}], which is down: asked hs-node to start [{}]",
				                       pl::ZoneText(r.zone, r.instance_id), e.host, e.process));
			}
		}
	}
}

void Cluster::StopForIsolation(const ZoneRef& z, Done done)
{
	hh::ZoneCommand c;
	c.zone        = z.zone;
	c.zone_id     = z.zone_id;
	c.instance_id = z.instance_id;
	c.kind        = "shutdown";
	m_io.host(z.host, hh::op::kZoneStop, hh::ZoneCommandJson(hh::op::kZoneStop, c), std::move(done), 130000);
}

void Cluster::RunPendingStops(const std::string& host)
{
	std::vector<PendingStop> due;
	for (auto it = m_pending_stops.begin(); it != m_pending_stops.end();) {
		if (it->second.iso_host == host) {
			due.push_back(it->second);
			it = m_pending_stops.erase(it);
		}
		else {
			++it;
		}
	}
	if (due.empty() || !m_io.host) {
		return;
	}
	const auto hosts = Hosts();
	for (const auto& p : due) {
		const auto row = m_rows.find(p.key);
		if (row == m_rows.end() || !row->second.isolated || row->second.primary != host) {
			continue; // cleared, or isolated elsewhere since: nothing to do
		}
		ZoneRef z;
		if (!Find(p.zone_id ? std::to_string(p.zone_id) : p.zone, p.instance_id, hosts, z) || z.host.empty() ||
		    z.host == host) {
			continue; // stopped meanwhile, or it runs on the isolation host already
		}
		Note(false, fmt::format("Placement: isolation host [{}] is up: stopping {} on [{}] so it boots there",
		                       host, pl::ZoneText(p.zone, p.instance_id), z.host));
		const auto text = pl::ZoneText(p.zone, p.instance_id);
		StopForIsolation(z, [this, text, from = z.host, host](Result r) {
			const bool ok = r.answered && r.status == protocol::Status::Ok;
			Note(!ok, fmt::format("Placement: {} {} on [{}] for its isolation on [{}]{}", text, ok ? "stopped" : "not stopped",
			                      from, host, ok ? "" : ": " + Why(r)));
			Publish(json{{"op", "zone.isolate.stopped"}, {"zone", text}, {"from", from}, {"host", host}, {"stopped", ok}});
		});
	}
}

void Cluster::OnProcExit(const json& e, const std::string& host, int64_t now)
{
	if (host.empty() || !e.value("crash_loop", false)) {
		return;
	}
	Note(true, fmt::format("Placement: zone host [{}] stopped by hs-node's crash-loop limit: state failed", host));
	HostState(host, pl::state::kFailed, 0, now);
	Publish(json{{"op", "host.failed"}, {"host", host}});
}

// --- operations ---

std::string Cluster::ResolveHost(const std::string& name) const
{
	const auto hosts = m_io.hosts ? m_io.hosts() : json::array();
	for (const auto& h : hosts) {
		if (Str(h, "host") == name) {
			return name;
		}
	}
	for (const auto& h : hosts) {
		if (!name.empty() && Str(h, "process") == name) {
			return Str(h, "host");
		}
	}
	for (const auto& e : m_isolation) {
		if (e.host == name || e.process == name) {
			return e.host;
		}
	}
	return "";
}

bool Cluster::Find(const std::string& zone, uint32_t instance_id, const std::vector<pl::HostView>& hosts,
                   ZoneRef& out) const
{
	const bool     by_id = IsNumber(zone);
	const uint32_t id    = by_id ? static_cast<uint32_t>(std::stoul(zone)) : 0;
	const auto     match = [&](uint32_t zid, const std::string& name) {
		return by_id ? zid == id : (!name.empty() && name == zone);
	};
	for (const auto& h : hosts) {
		if (!h.connected) {
			continue;
		}
		for (const auto& z : h.zones) {
			if (z.instance_id == instance_id && match(z.zone_id, z.zone)) {
				out = ZoneRef{z.Key(), z.zone_id, z.instance_id, z.zone, h.name};
				if (out.zone_id) {
					return true;
				}
			}
		}
	}
	for (const auto& [key, r] : m_rows) {
		if (r.instance_id == instance_id && match(r.zone_id, r.zone)) {
			out = ZoneRef{key, r.zone_id, r.instance_id, r.zone, out.host};
			return true;
		}
	}
	if (by_id && id) {
		out = ZoneRef{pl::ZoneKey(id, instance_id), id, instance_id, "", ""};
		return true;
	}
	return false;
}

void Cluster::Drain(const std::string& name, uint32_t deadline_s, int64_t now, Reply reply)
{
	const auto host = ResolveHost(name);
	if (host.empty()) {
		reply(Answer{404, "not_found", fmt::format("no zone host {}", name)});
		return;
	}
	if (!m_io.host) {
		reply(Answer{503, "host_not_connected", "no host links here"});
		return;
	}
	const uint32_t deadline = deadline_s ? std::min(deadline_s, pl::kDrainDeadlineMaxS) : 0;
	json body = json::object();
	if (deadline) {
		body["deadline_s"] = deadline;
	}
	m_io.host(host, hh::op::kHostDrain, body, [this, host, deadline, now, reply](Result r) {
		if (!r.answered) {
			reply(Answer{503, "host_not_connected", r.error});
			return;
		}
		if (r.status != protocol::Status::Ok) {
			reply(Answer{409, "refused", Why(r)});
			return;
		}
		const uint32_t eff = deadline ? deadline : pl::kDrainDeadlineS; // the host's default when none was given
		m_drain_at[host]   = now + eff;
		HostState(host, pl::state::kDraining, now + eff, now);
		Note(false, fmt::format("Placement: zone host [{}] draining, deadline in {} s", host, eff));
		Push(now);
		Publish(json{{"op", "host.drain"}, {"host", host}, {"deadline_s", eff}});
		reply(Answer{200, "", "", json{{"host", host}, {"draining", true}, {"deadline_s", eff}, {"deadline_at", now + eff},
		                               {"default_deadline", deadline == 0}}});
	}, 10000);
}

void Cluster::Undrain(const std::string& name, int64_t now, Reply reply)
{
	const auto host = ResolveHost(name);
	if (host.empty()) {
		reply(Answer{404, "not_found", fmt::format("no zone host {}", name)});
		return;
	}
	if (!m_io.host) {
		reply(Answer{503, "host_not_connected", "no host links here"});
		return;
	}
	m_io.host(host, hh::op::kHostUndrain, json::object(), [this, host, now, reply](Result r) {
		if (!r.answered) {
			reply(Answer{503, "host_not_connected", r.error});
			return;
		}
		if (r.status != protocol::Status::Ok) {
			reply(Answer{409, "refused", Why(r)});
			return;
		}
		m_drain_at.erase(host);
		HostState(host, pl::state::kUp, 0, now);
		Push(now);
		Publish(json{{"op", "host.undrain"}, {"host", host}});
		reply(Answer{200, "", "", json{{"host", host}, {"draining", false}}});
	}, 10000);
}

void Cluster::Isolate(const std::string& zone, uint32_t instance_id, bool stop, int64_t now, Reply reply)
{
	if (!m_loaded) {
		reply(Answer{503, "not_ready", "placement is still being read from the database"});
		return;
	}
	const auto hosts = Hosts();
	ZoneRef    z;
	if (!Find(zone, instance_id, hosts, z)) {
		reply(Answer{404, "not_found", fmt::format("{} is not running and has no placement row: give its zone id",
		                                           pl::ZoneText(zone, instance_id))});
		return;
	}
	auto& row       = m_rows[z.key];
	row.zone_id     = z.zone_id;
	row.instance_id = z.instance_id;
	if (!z.zone.empty()) {
		row.zone = z.zone;
	}
	std::vector<pl::Placement> rows;
	for (const auto& [k, r] : m_rows) {
		rows.push_back(r);
	}
	// prefer the backup's machine (zone-hosts.md 6.3: the isolation host runs on the backup's machine)
	std::string prefer;
	for (const auto& h : hosts) {
		if (h.name == row.backup) {
			prefer = h.machine;
		}
	}
	// an isolation host being stopped as idle is about to exit: not a running choice (it is started again)
	auto avail = hosts;
	for (auto& h : avail) {
		if (m_stopping.count(h.name)) {
			h.connected = false;
		}
	}
	std::string host;
	bool        starting = false;
	if (const auto* iso = pl::ChooseIsolationHost(avail, rows, z.key, prefer)) {
		host = iso->name;
	}
	else {
		// a configured isolation host that is not running and no other isolated zone names
		std::set<std::string> taken;
		for (const auto& r : rows) {
			if (r.isolated && r.Key() != z.key) {
				taken.insert(r.primary);
			}
		}
		const IsolationEntry* pick = nullptr;
		for (const auto& e : m_isolation) {
			const bool connected = std::any_of(avail.begin(), avail.end(), [&](const pl::HostView& h) {
				return h.name == e.host && h.connected;
			});
			if (taken.count(e.host) || connected) {
				continue;
			}
			if (!pick || (!prefer.empty() && e.machine == prefer && pick->machine != prefer)) {
				pick = &e;
			}
		}
		if (!pick) {
			if (!row.isolated && row.primary.empty() && !row.pinned && !row.is_static && z.host.empty()) {
				m_rows.erase(z.key);
			}
			reply(Answer{409, "no_isolation_host", m_isolation.empty()
				? "no isolation host is configured: add zone_host.hosts.<n> with \"isolation\": true and its hs-node "
				  "process zonehost-<n> (autostart false) to hailstorm.json"
				: "every isolation host holds another isolated zone: clear one first"});
			return;
		}
		host     = pick->host;
		starting = true;
		m_start_asked.erase(pick->process); // the operator's ask: now, not after the retry gap
		StartIsolation(*pick, now);
		pl::HostRow hr;
		hr.name      = host;
		hr.machine   = pick->machine;
		hr.process   = pick->process;
		hr.isolation = true;
		hr.max_zones = pl::kIsolationMaxZones;
		hr.state     = pl::state::kStarting;
		hr.last_seen = now;
		if (m_io.db) {
			m_io.db({[hr](const auto& escape) { return pl::UpsertHostSql(hr, escape); }});
		}
	}
	row.isolated   = true;
	row.primary    = host;
	row.updated_at = now;
	if (row.backup == host) {
		row.backup.clear();
	}
	Write(row);
	Push(now);
	m_auto_isolation.erase(z.key);
	m_idle_since.erase(host);
	Note(false, fmt::format("Placement: {} isolated on host [{}]{}{}", pl::ZoneText(row.zone, row.instance_id), host,
	                       starting ? " (being started)" : "", z.host.empty() ? "" : fmt::format(", running on [{}]", z.host)));
	Publish(json{{"op", "zone.isolate"}, {"zone", row.zone}, {"zone_id", row.zone_id}, {"instance_id", row.instance_id},
	             {"host", host}});
	json body{{"zone", row.zone}, {"zone_id", row.zone_id}, {"instance_id", row.instance_id}, {"isolated", true},
	          {"host", host}, {"starting", starting}, {"running_on", z.host.empty() ? json(nullptr) : json(z.host)},
	          {"stopped", false}};
	const bool elsewhere = !z.host.empty() && z.host != host;
	if (!elsewhere || !stop) {
		m_pending_stops.erase(z.key);
	}
	if (stop && elsewhere && starting && m_io.host) {
		// world boots an isolated zone only on its isolation host: stopping it before that host says hello would
		// leave its players with "zone unavailable", so the stop waits for the hello
		m_pending_stops[z.key] = PendingStop{z.key, z.zone, z.zone_id, z.instance_id, host, now};
		body["stop_pending"]   = true;
		body["note"]           = fmt::format("it runs on {} until host {} is up (it is being started); then it stops "
		                                     "there and boots on {} (given up after {} s without the host)",
		                                     z.host, host, host, kPendingStopS);
		reply(Answer{200, "", "", body});
		return;
	}
	if (!stop || !elsewhere || !m_io.host) {
		body["note"] = elsewhere ? "it runs on " + z.host + " until it stops; its next boot is on " + host
		                         : z.host.empty() ? "its next boot is on " + host : "it runs there now";
		reply(Answer{200, "", "", body});
		return;
	}
	StopForIsolation(z, [body, host, reply](Result r) mutable {
		body["stopped"] = r.answered && r.status == protocol::Status::Ok;
		body["note"]    = body["stopped"].get<bool>() ? "stopped; its next boot is on " + host
		                                             : "not stopped (" + Why(r) + "); its next boot is on " + host;
		reply(Answer{200, "", "", body});
	});
}

void Cluster::RestoreIsolation(const json& rows)
{
	for (const auto& incident : rows) {
		if (Str(incident, "kind") != "isolated") {
			continue;
		}
		const auto key = pl::ZoneKey(incident.value("zone_id", 0u), incident.value("instance_id", 0u));
		const auto until = incident.value("at_ms", int64_t(0)) / 1000 + 1800;
		if (until > m_auto_isolation[key].second) {
			m_auto_isolation[key] = {Str(incident, "host"), until};
		}
	}
}

std::string Cluster::IsolateFailure(uint32_t id, uint32_t instance, const std::string& zone,
	const std::string& backup, bool down)
{
	const auto now = static_cast<int64_t>(std::time(nullptr));
	auto& row = m_rows[pl::ZoneKey(id, instance)];
	row.zone_id = id;
	row.instance_id = instance;
	row.zone = zone;
	row.isolated = true;
	row.updated_at = now;
	row.primary = "crash-limit-down"; // never a live isolation process
	row.backup = backup;
	if (!down) {
		std::string machine;
		const auto hosts = Hosts();
		for (const auto& h : hosts) {
			if (h.name == backup && h.connected) {
				machine = h.machine;
			}
		}
		for (const auto& e : m_isolation) {
			if (machine.empty() || machine != e.machine || m_stopping.count(e.host)) {
				continue;
			}
			const bool taken = std::any_of(m_rows.begin(), m_rows.end(), [&](const auto& other) {
				return other.second.isolated && other.second.primary == e.host;
			});
			if (taken) {
				continue;
			}
			bool up = false, busy = false;
			for (const auto& h : hosts) {
				if (h.name == e.host && h.connected) {
					up = true;
					busy = !h.isolation || !h.zones.empty();
				}
			}
			if (busy) {
				continue;
			}
			row.primary = e.host;
			if (!up) {
				m_start_asked.erase(e.process);
				StartIsolation(e, now);
			}
			break;
		}
	}
	if (row.primary != "crash-limit-down") {
		m_auto_isolation[row.Key()] = {row.primary, now + 1800};
	} else {
		m_auto_isolation.erase(row.Key());
	}
	Write(row);
	Push(now);
	Note(true, fmt::format("Crash recovery of {}@{}: {}", zone, instance, row.primary));
	return row.primary == "crash-limit-down" ? "" : row.primary;
}

void Cluster::Pin(const std::string& zone, uint32_t instance_id, bool pinned, int64_t now, Reply reply)
{
	if (!m_loaded) {
		reply(Answer{503, "not_ready", "placement is loading"});
		return;
	}
	ZoneRef z;
	if (!Find(zone, instance_id, Hosts(), z) || (!m_rows.count(z.key) && z.host.empty())) {
		reply(Answer{404, "not_found", "no placement or running zone"});
		return;
	}
	auto& row = m_rows[z.key];
	row.zone_id = z.zone_id;
	row.instance_id = instance_id;
	row.zone = z.zone;
	if (!row.isolated && !z.host.empty()) {
		row.primary = z.host;
	}
	row.pinned = pinned;
	row.updated_at = now;
	Write(row);
	Push(now);
	reply(Answer{200, "", "", json{{"zone", row.zone}, {"instance_id", instance_id},
		{"host", row.primary}, {"pinned", pinned}}});
}

void Cluster::Clear(const std::string& zone, uint32_t instance_id, int64_t now, Reply reply)
{
	if (!m_loaded) {
		reply(Answer{503, "not_ready", "placement is still being read from the database"});
		return;
	}
	const auto hosts = Hosts();
	ZoneRef    z;
	if (!Find(zone, instance_id, hosts, z) || !m_rows.count(z.key) || !m_rows[z.key].isolated) {
		reply(Answer{404, "not_found", fmt::format("{} is not isolated", pl::ZoneText(zone, instance_id))});
		return;
	}
	auto&      row  = m_rows[z.key];
	const auto from = row.primary;
	m_pending_stops.erase(z.key);
	m_auto_isolation.erase(z.key);
	row.isolated    = false;
	row.updated_at  = now;
	// where it runs now, unless that is the isolation host: "" until it boots again (world's own choice)
	const bool on_isolation = std::any_of(hosts.begin(), hosts.end(), [&](const pl::HostView& h) {
		return h.name == z.host && h.isolation;
	});
	row.primary = on_isolation ? std::string() : z.host;
	if (row.primary.empty() && !row.pinned && !row.is_static) {
		Remove(row);
		m_rows.erase(z.key);
	}
	else {
		Write(row);
	}
	Push(now);
	Note(false, fmt::format("Placement: {} no longer isolated (was on [{}]); it boots by the usual choice next time",
	                       pl::ZoneText(z.zone, instance_id), from));
	Publish(json{{"op", "zone.clear"}, {"zone", z.zone}, {"zone_id", z.zone_id}, {"instance_id", instance_id}});
	reply(Answer{200, "", "", json{{"zone", z.zone}, {"zone_id", z.zone_id}, {"instance_id", instance_id},
	                               {"isolated", false}, {"was_on", from},
	                               {"running_on", z.host.empty() ? json(nullptr) : json(z.host)},
	                               {"note", z.host == from && !from.empty()
	                                            ? "it runs on the isolation host until it stops; its next boot is "
	                                              "elsewhere"
	                                            : "its next boot is by the usual choice"}}});
}

void Cluster::StopZone(const std::string& zone, uint32_t instance_id, const std::string& kind, Reply reply)
{
	const auto hosts = Hosts();
	ZoneRef    z;
	if (!Find(zone, instance_id, hosts, z) || z.host.empty()) {
		reply(Answer{404, "not_found", fmt::format("{} runs on no zone host", pl::ZoneText(zone, instance_id))});
		return;
	}
	if (!m_io.host) {
		reply(Answer{503, "host_not_connected", "no host links here"});
		return;
	}
	hh::ZoneCommand c;
	c.zone        = z.zone;
	c.zone_id     = z.zone_id;
	c.instance_id = z.instance_id;
	c.kind        = kind.empty() ? "shutdown" : kind;
	m_io.host(z.host, hh::op::kZoneStop, hh::ZoneCommandJson(hh::op::kZoneStop, c), [z, c, reply](Result r) {
		if (!r.answered) {
			reply(Answer{503, "host_not_connected", r.error});
			return;
		}
		if (r.status != protocol::Status::Ok) {
			reply(Answer{409, "refused", Why(r)});
			return;
		}
		reply(Answer{200, "", "", json{{"zone", z.zone}, {"zone_id", z.zone_id}, {"instance_id", z.instance_id},
		                               {"host", z.host}, {"kind", c.kind}, {"stopped", true}}});
	}, 130000);
}

// --- GET cluster ---

json Cluster::Json(int64_t now, const json& processes) const
{
	const auto hosts_json = m_io.hosts ? m_io.hosts() : json::array();
	auto       views      = pl::HostsFrom(hosts_json, m_io.world_zones ? m_io.world_zones() : json::array());
	json       hosts      = json::array();
	for (auto& v : views) {
		json h;
		for (const auto& hj : hosts_json) {
			if (Str(hj, "host") == v.name) {
				h = hj;
			}
		}
		json zones = json::array();
		double load = 0;
		for (auto& z : v.zones) {
			const double w = m_weights.Average(z.Key(), now, z.weight);
			load += w;
			json zj{{"zone", z.zone}, {"zone_id", z.zone_id}, {"instance_id", z.instance_id}, {"players", z.players},
			        {"weight", std::round(w * 100.0) / 100.0}, {"busy", z.busy}, {"static", z.is_static}};
			if (const auto it = m_rows.find(z.Key()); it != m_rows.end()) {
				zj["backup"]   = it->second.backup;
				zj["pinned"]   = it->second.pinned;
				zj["isolated"] = it->second.isolated;
			}
			for (const auto& hz : h.value("zones", json::array())) {
				if (Str(hz, "zone") == z.zone && hz.value("instance_id", 0u) == z.instance_id) {
					zj["port"]  = hz.value("port", 0);
					zj["state"] = Str(hz, "state");
				}
			}
			zones.push_back(zj);
		}
		const auto left = h.value("drain_left_s", 0);
		std::string st  = !v.connected ? pl::state::kDown : v.accepting ? pl::state::kUp : pl::state::kDraining;
		json out{
			{"host", v.name},
			{"process", Str(h, "process")},
			{"node", Str(h, "node")},
			{"machine", v.machine},
			{"connected", v.connected},
			{"state", st},
			{"isolation", v.isolation},
			{"accepting", v.accepting},
			{"max_zones", v.max_zones},
			{"max_busy_zones", v.max_busy_zones},
			{"zones", zones},
			{"load", std::round(load * 100.0) / 100.0},
			{"free_slots", v.FreeSlots()},
			{"busy_zones", v.BusyZones()},
			{"drain_left_s", left},
			{"build", Str(h, "build")},
			{"release", Str(h, "release")},
			{"preferred", !m_prefer_release.empty() && Str(h, "release") == m_prefer_release && !m_roll_hold.count(v.name)},
			{"roll_reserve", m_roll_hold.count(v.name) ? json(m_roll_hold.at(v.name)) : json(nullptr)},
			{"pid", h.value("pid", 0)},
			{"ports", h.contains("ports") ? h["ports"] : json(nullptr)},
			{"resume_port", h.value("resume_port", 0)},
			{"rss_kb", h.value("rss_kb", 0)},
			{"threads", h.value("threads", 0)},
			{"metrics_at", h.contains("metrics_at") ? h["metrics_at"] : json(nullptr)},
			{"metrics_age_s", h.contains("metrics_at") && h["metrics_at"].is_number() ? json(now - h["metrics_at"].get<int64_t>())
			                                                                           : json(nullptr)},
			{"since", h.value("since", 0)},
		};
		if (const auto d = m_drain_at.find(v.name); d != m_drain_at.end() && !v.accepting) {
			out["drain_deadline_at"] = d->second;
		}
		// hs-node's state of the host's process (GET processes' table)
		if (processes.is_object() && processes.contains("nodes")) {
			for (const auto& n : processes["nodes"]) {
				if (Str(n, "node") != Str(h, "node") || !n.contains("processes")) {
					continue;
				}
				for (const auto& p : n["processes"]) {
					const auto pname = p.contains("spec") && p["spec"].is_object() ? Str(p["spec"], "name") : Str(p, "name");
					if (!pname.empty() && pname == Str(h, "process")) {
						out["process_state"] = Str(p, "state");
					}
				}
			}
		}
		hosts.push_back(out);
	}
	// configured isolation hosts not connected yet
	json isolation = json::array();
	for (const auto& e : m_isolation) {
		const bool connected = std::any_of(views.begin(), views.end(), [&](const auto& v) { return v.name == e.host && v.connected; });
		isolation.push_back(json{{"host", e.host}, {"process", e.process}, {"machine", e.machine}, {"connected", connected},
		                         {"starting", m_starting.count(e.process) > 0}});
	}
	json placement = json::array();
	for (const auto& [k, r] : m_rows) {
		placement.push_back(pl::PlacementJson(r));
	}
	return json{
		{"at", now},
		{"loaded", m_loaded},
		{"hosts", hosts},
		{"placement", placement},
		{"isolation_hosts", isolation},
		{"pending_stops", [this] {
			 json out = json::array();
			 for (const auto& [k, p] : m_pending_stops) {
				 out.push_back(json{{"zone", p.zone}, {"zone_id", p.zone_id}, {"instance_id", p.instance_id},
				                    {"host", p.iso_host}, {"asked_at", p.asked}});
			 }
			 return out;
		 }()},
		{"rebalance", pl::MoveAdviceJson(m_advice)},
		{"preferred_release", m_prefer_release},
		{"roll_hold", m_roll_hold},
		{"rules", json{{"rebalance_every_s", pl::kRebalanceEveryS}, {"ratio", pl::kRebalanceRatio},
		               {"host_move_gap_s", pl::kHostMoveGapS}, {"zone_move_gap_s", pl::kZoneMoveGapS},
		               {"busy_players", pl::kBusyPlayers}, {"busy_tick_p95_ms", pl::kBusyTickP95Ms},
		               {"moves", false}}},
	};
}

} // namespace hs::control
