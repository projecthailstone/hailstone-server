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
#include "zone/zone_host_cluster.h"
#include <cstdlib>

#include "common/hs_placement.h"

#include <algorithm>
#include <utility>

namespace hs::zonehost {

namespace hh = hs::hosts;
using nlohmann::json;
using zone_thread::ReportKind;
using zone_thread::StopKind;

const char *PeerName(Peer p)
{
	return p == Peer::Control ? "hs-control" : "World";
}

ClusterOps::ClusterOps(Driver &driver, ClusterIdentity identity, SendFn send, hs::cluster::EpochRecord &epochs)
	: m_driver(driver), m_id(std::move(identity)), m_epochs(epochs)
{
	State(Peer::World).send = std::move(send);
}

void ClusterOps::SetControlSend(SendFn fn)
{
	State(Peer::Control).send = std::move(fn);
}

void ClusterOps::Note(bool warning, const std::string &line)
{
	if (m_log) {
		m_log(warning, line);
	}
}

void ClusterOps::Send(Peer peer, const json &body, uint32_t request_id, hh::Status status)
{
	auto &p = State(peer);
	if (p.send && p.connected) {
		p.send(body, request_id, status);
	}
}

void ClusterOps::Event(const json &body)
{
	for (size_t i = 0; i < kPeers; ++i) {
		if (m_peers[i].accepted) {
			Send(static_cast<Peer>(i), body);
		}
	}
}

void ClusterOps::Answer(
	const Waiting &w, hh::Status status, const std::string &reason, const std::string &message, const ZoneSpec *spec,
	uint16_t port
)
{
	Answer(w.peer, w.op, w.request_id, status, reason, message, spec, port);
}

void ClusterOps::Answer(
	Peer peer, const std::string &op, uint32_t request_id, hh::Status status, const std::string &reason,
	const std::string &message, const ZoneSpec *spec, uint16_t port
)
{
	hh::Reply r;
	r.op      = op;
	r.status  = status;
	r.reason  = reason;
	r.message = message;
	r.port    = port;
	if (spec) {
		r.zone        = spec->name;
		r.instance_id = spec->instance;
		r.zone_id     = ZoneIdOf(*spec);
	}
	if (status != hh::Status::Ok) {
		Note(true, std::string(PeerName(peer)) + "'s [" + op + "] " + hh::StatusName(status) + " (" + reason + "): " +
		           message);
	}
	Send(peer, hh::ReplyJson(r), request_id, status);
}

void ClusterOps::Connected(Peer peer)
{
	auto &p     = State(peer);
	p.connected = true;
	p.accepted  = false;
	if (peer == Peer::Control) {
		// hs-control checks no epoch: it takes the host at once (H5-6); metrics from the next Tick
		p.accepted        = true;
		p.next_metrics_ms = 0;
		Note(false, "hs-control link up: hello sent");
		auto hello = hh::HelloJson(Hello());
		if (const char *address = std::getenv("HS_STATE_ADDRESS"); address && *address) {
			hello["state_address"] = address;
		}
		Send(peer, hello);
	}
}

void ClusterOps::Disconnected(Peer peer)
{
	auto &p     = State(peer);
	p.connected = false;
	p.accepted  = false;
	const auto mine = [peer](const auto &kv) { return kv.second.peer == peer; };
	std::erase_if(m_starts, mine);
	std::erase_if(m_stops, mine);
	std::erase_if(m_commands, mine);
}

uint32_t ClusterOps::ZoneIdOf(const ZoneSpec &spec) const
{
	auto it = m_zone_ids.find(spec.Text());
	return it == m_zone_ids.end() ? 0 : it->second;
}

hh::HostZone ClusterOps::ZoneOf(const ZoneInfo &z) const
{
	hh::HostZone h;
	h.zone        = z.spec.name;
	h.zone_id     = ZoneIdOf(z.spec);
	h.instance_id = z.spec.instance;
	h.port        = z.port;
	h.state       = ZoneStateName(z.state);
	h.is_static   = z.spec.is_static;
	return h;
}

bool ClusterOps::Resolve(const std::string &zone, uint32_t zone_id, uint32_t instance_id, ZoneSpec &out) const
{
	for (const auto &z : m_driver.Zones()) {
		if (z.spec.instance != instance_id) {
			continue;
		}
		if ((!zone.empty() && z.spec.name == zone) || (zone_id != 0 && ZoneIdOf(z.spec) == zone_id)) {
			out = z.spec;
			return true;
		}
	}
	return false;
}

hh::HostHello ClusterOps::Hello() const
{
	hh::HostHello h;
	h.host           = m_id.host;
	h.machine        = m_id.machine;
	h.build          = m_id.build;
	h.pid            = m_id.pid;
	h.address        = m_id.address;
	h.local_address  = m_id.local_address;
	h.port_low       = m_driver.Ports().ResumePort();
	h.port_high      = static_cast<uint16_t>(m_driver.Ports().ResumePort() + m_driver.Ports().ZonePorts());
	h.resume_port    = m_driver.Ports().ResumePort();
	h.max_zones      = m_driver.MaxZones();
	h.max_busy_zones = m_id.max_busy_zones;
	h.accepting      = m_accepting && !m_driver.RefusesStarts();
	h.node           = m_id.node;
	h.process        = m_id.process;
	h.isolation      = m_id.isolation;
	h.drain_left_s   = DrainLeftS(m_now_ms);
	h.release        = m_id.release;
	for (const auto &z : m_driver.Zones()) {
		h.zones.push_back(ZoneOf(z));
	}
	return h;
}

hh::HostMetrics ClusterOps::Metrics() const
{
	hh::HostMetrics m;
	m.host      = m_id.host;
	m.accepting = m_accepting && !m_driver.RefusesStarts();
	m.max_zones = m_driver.MaxZones();
	m.drain_left_s = DrainLeftS(m_now_ms);
	for (const auto &z : m_driver.Zones()) {
		m.zones.push_back(ZoneOf(z));
	}
	if (m_stats) {
		m_stats(m);
	}
	return m;
}

uint32_t ClusterOps::DrainLeftS(uint64_t now_ms) const
{
	if (m_accepting || m_drain_deadline_ms == 0 || m_drain_deadline_done || now_ms >= m_drain_deadline_ms) {
		return 0;
	}
	return static_cast<uint32_t>((m_drain_deadline_ms - now_ms + 999) / 1000);
}

void ClusterOps::DrainTick(uint64_t now_ms)
{
	if (m_accepting || m_shutdown_asked) {
		return;
	}
	uint32_t   left = 0;
	const auto step = hs::placement::NextDrainStep(m_drain_deadline_ms, now_ms, m_drain_warned, m_drain_deadline_done, left);
	if (step == hs::placement::DrainStep::Warn) {
		const auto text = hs::placement::DrainWarning(left);
		Note(false, "Drain: [" + std::to_string(left) + "] s to the deadline: warning the players of [" +
		           std::to_string(m_driver.Count()) + "] zones");
		if (m_warn) {
			for (const auto &z : m_driver.Zones()) {
				m_warn(z.spec, text);
			}
		}
		return;
	}
	if (step != hs::placement::DrainStep::Deadline) {
		return;
	}
	// zone-hosts.md 6.3 way 3: every zone still here stops with Stop{shutdown}: each player is saved and kicked to
	// world, sees a loading screen and zones back in on another host (this one takes no new zones)
	const auto zones = m_driver.Zones();
	Note(zones.empty() ? false : true, "Drain: the deadline has passed: stopping the [" + std::to_string(zones.size()) +
	                                   "] zones still here (shutdown)");
	for (const auto &z : zones) {
		std::string why;
		if (!m_driver.Stop(z.spec, StopKind::Shutdown, &why)) {
			Note(true, "Drain: zone [" + z.spec.Text() + "] not stopped at the deadline: " + why);
		}
	}
	for (auto &p : m_peers) {
		p.next_metrics_ms = 0; // hs-control and world see the drain's end at once
	}
}

void ClusterOps::Tick(uint64_t now_ms)
{
	m_now_ms = now_ms;
	DrainTick(now_ms);
	// A paused container still has an open TCP link. Keep a lightweight
	// liveness signal independent of the five-second metrics collection.
	auto &control = State(Peer::Control);
	if (control.accepted && now_ms >= control.next_beat_ms) {
		control.next_beat_ms = now_ms + 250;
		Send(Peer::Control, json{{"op", "host.beat"}});
	}
	json metrics; // made once for both peers
	for (size_t i = 0; i < kPeers; ++i) {
		auto &p = m_peers[i];
		if (!p.accepted || now_ms < p.next_metrics_ms) {
			continue;
		}
		p.next_metrics_ms = now_ms + kMetricsEveryMs;
		if (metrics.is_null()) {
			metrics = hh::MetricsJson(Metrics());
			if (m_extra_metrics) {
				m_extra_metrics(metrics);
			}
		}
		Send(static_cast<Peer>(i), metrics);
	}
}

void ClusterOps::OnMessage(const std::string &op, const json &body, uint32_t request_id, uint64_t now_ms, Peer peer)
{
	m_now_ms = now_ms;
	if (op == hs::cluster::op::kWorldHello) {
		if (peer != Peer::World) {
			Note(true, std::string(PeerName(peer)) + " sent [" + op + "]: only world's link takes it, dropped");
			return;
		}
		OnWorldHello(body);
		State(Peer::World).next_metrics_ms = now_ms + kMetricsEveryMs;
		return;
	}
	if (op == hs::cluster::op::kResyncDone || op == hs::cluster::op::kWorldHandover) {
		return; // the zones' own links act on these; nothing is world-bound on the host's link but answers
	}
	const bool request = op == hh::op::kZoneStart || op == hh::op::kZoneStop || op == hh::op::kZonePause ||
		op == hh::op::kZoneHold || op == hh::op::kZoneResume || op == hh::op::kZoneAbort || op == hh::op::kZoneExec ||
		op == hh::op::kHostDrain || op == hh::op::kHostUndrain || op == hh::op::kHostShutdown ||
		op == hh::op::kHostLogLevel;
	if (!request) {
		Note(true, std::string(PeerName(peer)) + " sent [" + op + "]: not an op of the host's link, dropped");
		return;
	}
	if (!State(peer).accepted) {
		Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalNotAccepted, "no accepted world.hello on this link");
		return;
	}
	if (op == hh::op::kZoneStart) {
		OnZoneStart(peer, body, request_id);
	}
	else if (op == hh::op::kZoneStop) {
		OnZoneStop(peer, body, request_id);
	}
	else if (op == hh::op::kZoneExec) {
		Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "zone.exec carries a function: the move designs add their own ops");
	}
	else if (op == hh::op::kZonePause || op == hh::op::kZoneHold || op == hh::op::kZoneResume ||
	         op == hh::op::kZoneAbort) {
		OnZoneFreeze(peer, op, body, request_id);
	}
	else {
		OnHostCommand(peer, op, body, request_id);
	}
}

void ClusterOps::OnWorldHello(const json &body)
{
	hs::cluster::WorldHello h;
	std::string             error;
	if (!hs::cluster::ParseHello(body, h, error)) {
		Note(true, "World's world.hello dropped: " + error);
		return;
	}
	const auto verdict = m_epochs.Offer(h.world_epoch);
	if (!verdict.accept) {
		State(Peer::World).accepted = false;
		Note(true, "World [" + h.holder_id + "] at epoch [" + std::to_string(h.world_epoch) + "] refused: " +
		          verdict.reason + " (the host's link waits for a newer world)");
		return;
	}
	State(Peer::World).accepted = true;
	m_world_epoch               = h.world_epoch;
	Note(false, "World [" + h.holder_id + "] accepted at epoch [" + std::to_string(h.world_epoch) + "], build [" +
	           h.build + "]: hello sent");
	Send(Peer::World, hh::HelloJson(Hello()));
}

void ClusterOps::OnZoneStart(Peer peer, const json &body, uint32_t request_id)
{
	hh::ZoneStart s;
	std::string   error;
	if (!hh::ParseZoneStart(body, s, error)) {
		Answer(peer, hh::op::kZoneStart, request_id, hh::Status::Refused, hh::kRefusalBadRequest, error);
		return;
	}
	ZoneSpec spec;
	spec.name      = s.zone;
	spec.instance  = s.instance_id;
	spec.is_static = s.is_static;
	if (!s.start_from.is_null()) {
		Answer(peer, hh::op::kZoneStart, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "start_from: loading a zone from state is the move designs' (S5-17, S5-20)", &spec);
		return;
	}
	hh::StartCheck check;
	check.shutting_down = m_shutdown_asked || m_driver.RefusesStarts();
	check.draining      = !m_accepting;
	check.exists        = m_driver.Find(spec) != nullptr || m_starts.count(spec.Text()) != 0;
	check.zones         = static_cast<uint32_t>(m_driver.Count());
	check.max_zones     = m_driver.MaxZones();
	const size_t ports  = m_driver.Ports().ZonePorts();
	const size_t used   = m_driver.Ports().InUse();
	check.free_ports    = ports > used ? static_cast<uint32_t>(ports - used) : 0;
	if (const auto refusal = hh::DecideStart(check); !refusal.empty()) {
		Answer(peer, hh::op::kZoneStart, request_id, hh::Status::Refused, refusal,
		       spec.Text() + ": " + refusal + " (" + std::to_string(check.zones) + " of " +
		       std::to_string(check.max_zones) + " zones)", &spec);
		return;
	}
	if (s.zone_id) {
		m_zone_ids[spec.Text()] = s.zone_id;
	}
	std::string why;
	if (!m_driver.Start(spec, &why)) {
		Answer(peer, hh::op::kZoneStart, request_id, hh::Status::Failed, hh::kFailureBootFailed, why, &spec);
		m_zone_ids.erase(spec.Text());
		return;
	}
	m_starts[spec.Text()] = Waiting{request_id, hh::op::kZoneStart, spec, peer};
	Note(false, std::string(PeerName(peer)) + ": starting zone [" + spec.Text() + "] (" + hh::StartReasonName(s.reason) +
	           (s.is_static ? ", static" : ", dynamic") + (s.admin.empty() ? "" : ", asked by " + s.admin) + ")");
}

void ClusterOps::OnZoneStop(Peer peer, const json &body, uint32_t request_id)
{
	hh::ZoneCommand c;
	std::string     error;
	if (!hh::ParseZoneCommand(body, c, error)) {
		Answer(peer, hh::op::kZoneStop, request_id, hh::Status::Refused, hh::kRefusalBadRequest, error);
		return;
	}
	ZoneSpec spec;
	if (!Resolve(c.zone, c.zone_id, c.instance_id, spec)) {
		Answer(peer, hh::op::kZoneStop, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host runs no " + (c.zone.empty() ? "zone " + std::to_string(c.zone_id) : c.zone));
		return;
	}
	StopKind kind = StopKind::Shutdown;
	zone_thread::ParseStopKind(c.kind, kind);
	std::string why;
	uint64_t    id = 0;
	if (!m_driver.Stop(spec, kind, &why, &id)) {
		Answer(peer, hh::op::kZoneStop, request_id, hh::Status::Refused, hh::kRefusalBusy, why, &spec);
		return;
	}
	m_stops[spec.Text()] = Waiting{request_id, hh::op::kZoneStop, spec, peer};
	m_commands[id]       = Waiting{request_id, hh::op::kZoneStop, spec, peer};
	Note(false, std::string(PeerName(peer)) + ": stopping zone [" + spec.Text() + "] (" + zone_thread::StopKindName(kind) + ")");
}

void ClusterOps::OnZoneFreeze(Peer peer, const std::string &op, const json &body, uint32_t request_id)
{
	hh::ZoneCommand c;
	std::string     error;
	if (!hh::ParseZoneCommand(body, c, error)) {
		Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalBadRequest, error);
		return;
	}
	ZoneSpec spec;
	zone_thread::Runner *runner = nullptr;
	if (Resolve(c.zone, c.zone_id, c.instance_id, spec)) {
		runner = m_driver.Find(spec);
	}
	if (!runner) {
		Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host runs no " + (c.zone.empty() ? "zone " + std::to_string(c.zone_id) : c.zone));
		return;
	}
	zone_thread::Command cmd;
	if (op == hh::op::kZonePause) {
		cmd = zone_thread::Command::MakePause(c.deadline_ms);
	}
	else if (op == hh::op::kZoneHold) {
		cmd = zone_thread::Command::MakeHold(c.epoch);
	}
	else if (op == hh::op::kZoneResume) {
		cmd = zone_thread::Command::MakeResume();
	}
	else {
		cmd = zone_thread::Command::MakeAbort(c.epoch);
	}
	const uint64_t id = runner->Send(std::move(cmd));
	if (id == 0) {
		Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalBusy, spec.Text() + ": its inbox refused " + op, &spec);
		return;
	}
	m_commands[id] = Waiting{request_id, op, spec, peer};
}

void ClusterOps::OnHostCommand(Peer peer, const std::string &op, const json &body, uint32_t request_id)
{
	hh::HostCommand c;
	std::string     error;
	if (!hh::ParseHostCommand(op, body, c, error)) {
		Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalBadRequest, error);
		return;
	}
	if (op == hh::op::kHostDrain) {
		// H5-7: the deadline (zone_host.defaults.drain_deadline_seconds when none is given); a second drain sets a new
		// deadline and its warnings start again
		const uint32_t deadline = c.deadline_s ? std::min(c.deadline_s, hs::placement::kDrainDeadlineMaxS)
		                                       : m_id.drain_deadline_s;
		m_accepting           = false;
		m_drain_deadline_s    = deadline;
		m_drain_deadline_ms   = m_now_ms + static_cast<uint64_t>(deadline) * 1000;
		m_drain_warned        = 0;
		m_drain_deadline_done = false;
		Note(false, std::string(PeerName(peer)) + ": drain (deadline [" + std::to_string(deadline) +
		           "] s): no new zones; the empty ones end on their timers, the rest stop at the deadline");
		Answer(peer, op, request_id, hh::Status::Ok, "", "");
		for (auto &p : m_peers) {
			p.next_metrics_ms = 0; // world and hs-control see `accepting` false at the next tick, not in 5 s
		}
		DrainTick(m_now_ms); // a drain shorter than a warning point warns at once
		return;
	}
	if (op == hh::op::kHostUndrain) {
		m_accepting           = true;
		m_drain_deadline_s    = 0;
		m_drain_deadline_ms   = 0;
		m_drain_warned        = 0;
		m_drain_deadline_done = false;
		Note(false, std::string(PeerName(peer)) + ": undrain: the host takes zones again");
		Answer(peer, op, request_id, hh::Status::Ok, "", "");
		for (auto &p : m_peers) {
			p.next_metrics_ms = 0;
		}
		return;
	}
	if (op == hh::op::kHostLogLevel) {
		std::string why = "the host sets no log levels";
		if (!m_log_level || !m_log_level(c.category, c.level, why)) {
			Answer(peer, op, request_id, hh::Status::Refused, hh::kRefusalUnsupported, why);
			return;
		}
		Answer(peer, op, request_id, hh::Status::Ok, "", "");
		return;
	}
	// host.shutdown
	StopKind kind = StopKind::Shutdown;
	zone_thread::ParseStopKind(c.kind, kind);
	m_shutdown_asked = true;
	m_accepting      = false;
	Note(false, std::string(PeerName(peer)) + ": host shutdown (" + std::string(zone_thread::StopKindName(kind)) + "): [" +
	           std::to_string(m_driver.Count()) + "] zones end, then the host exits");
	Answer(peer, op, request_id, hh::Status::Ok, "", "");
	if (m_shutdown_fn) {
		m_shutdown_fn(kind);
		return;
	}
	m_driver.RefuseStarts();
	for (const auto &z : m_driver.Zones()) {
		std::string why;
		if (!m_driver.Stop(z.spec, kind, &why)) {
			Note(true, "Host shutdown: zone [" + z.spec.Text() + "] not stopped: " + why);
		}
	}
}

void ClusterOps::OnReport(const ZoneReport &z)
{
	const auto &r   = z.report;
	const auto  key = z.spec.Text();
	hh::ZoneEvent e;
	e.zone        = z.spec.name;
	e.zone_id     = ZoneIdOf(z.spec);
	e.instance_id = z.spec.instance;
	e.port        = z.port;
	switch (r.kind) {
		case ReportKind::Started: {
			if (auto it = m_starts.find(key); it != m_starts.end()) {
				Answer(it->second, hh::Status::Ok, "", "", &z.spec, z.port);
				m_starts.erase(it);
			}
			e.op = hh::op::kZoneStarted;
			Event(hh::ZoneEventJson(e));
			break;
		}
		case ReportKind::BootFailed: {
			if (auto it = m_starts.find(key); it != m_starts.end()) {
				Answer(it->second, hh::Status::Failed, hh::kFailureBootFailed, r.text, &z.spec);
				m_starts.erase(it);
			}
			e.op     = hh::op::kZoneBootFailed;
			e.reason = r.text;
			e.code   = r.code;
			Event(hh::ZoneEventJson(e));
			m_zone_ids.erase(key);
			break;
		}
		case ReportKind::Stopped: {
			if (auto it = m_stops.find(key); it != m_stops.end()) {
				Answer(it->second, hh::Status::Ok, "", "", &z.spec, z.port);
				m_stops.erase(it);
			}
			m_starts.erase(key);
			e.op   = hh::op::kZoneStopped;
			e.kind = zone_thread::StopKindName(r.stop);
			e.code = r.code;
			Event(hh::ZoneEventJson(e));
			m_zone_ids.erase(key);
			break;
		}
		case ReportKind::Done: {
			auto it = m_commands.find(r.id);
			if (it == m_commands.end()) {
				break;
			}
			const Waiting w = it->second;
			m_commands.erase(it);
			if (r.code != zone_thread::kExecRan) {
				Answer(w, hh::Status::Refused, hh::kRefusalByZone, r.text.empty() ? "the zone thread refused it" : r.text,
				       &w.spec);
				if (w.op == hh::op::kZoneStop) {
					m_stops.erase(key);
				}
			}
			else if (w.op != hh::op::kZoneStop) {
				Answer(w, hh::Status::Ok, "", "", &w.spec, z.port);
			}
			// an accepted stop is answered when the thread has ended (Stopped)
			break;
		}
		case ReportKind::Held:
			e.op    = hh::op::kZoneHeld;
			e.kind  = r.text;
			e.epoch = r.epoch;
			Event(hh::ZoneEventJson(e));
			break;
		case ReportKind::Resumed:
			e.op   = hh::op::kZoneUnpaused;
			e.kind = r.text;
			e.code = r.code;
			Event(hh::ZoneEventJson(e));
			break;
		case ReportKind::ExecDone:
		case ReportKind::PauseWait:
			break;
	}
}

void ClusterOps::OnWatchdog(const hs::watchdog::Event &w)
{
	using hs::watchdog::EventKind;
	if (w.kind != EventKind::Stuck && w.kind != EventKind::DbStall) {
		return;
	}
	hh::ZoneEvent e;
	e.op          = w.kind == EventKind::Stuck ? hh::op::kZoneStuck : hh::op::kZoneDbStall;
	e.zone        = w.zone;
	e.zone_id     = w.zone_id;
	e.instance_id = w.instance_id;
	e.reason      = w.Describe();
	e.code        = static_cast<int>(std::min<uint64_t>(w.stuck_ms, 0x7fffffff));
	if (e.zone.empty() && e.zone_id == 0) {
		return; // a zone thread that holds no zone yet: the host's log has it
	}
	Event(hh::ZoneEventJson(e));
}

} // namespace hs::zonehost
