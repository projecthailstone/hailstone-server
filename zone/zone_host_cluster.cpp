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
#include <cmath>

#include "common/hs_live_ops.h"
#include "common/hs_placement.h"
#include "common/util/uuid.h"

#include <algorithm>
#include <utility>

namespace hs::zonehost {

namespace hh = hs::hosts;
using nlohmann::json;
using zone_thread::ReportKind;
using zone_thread::StopKind;

namespace {
constexpr uint64_t kLivePositionsTimeoutMs = 8000;
constexpr uint64_t kControlStopTimeoutMs = 10000;

bool ValidControlZoneName(const std::string &name)
{
	return !name.empty() && name.size() <= 32 &&
		name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
}
}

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
	uint16_t port, json data
)
{
	Answer(w.peer, w.op, w.request_id, status, reason, message, spec, port, std::move(data));
}

void ClusterOps::Answer(
	Peer peer, const std::string &op, uint32_t request_id, hh::Status status, const std::string &reason,
	const std::string &message, const ZoneSpec *spec, uint16_t port, json data
)
{
	hh::Reply r;
	r.op      = op;
	r.status  = status;
	r.reason  = reason;
	r.message = message;
	r.port    = port;
	r.data    = std::move(data);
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
	for (auto &[key, live] : m_live_pending) {
		if (live.waiting.peer == peer) {
			live.cancelled->store(true, std::memory_order_release);
			live.replied = true; // no response can be delivered on a disconnected link
		}
	}
	auto &p     = State(peer);
	p.connected = false;
	p.accepted  = false;
	for (auto &[key, control] : m_control_pending) {
		if (control.waiting.peer == peer) {
			control.cancelled->store(true, std::memory_order_release);
			control.replied = true; // no response can be delivered on a disconnected link
		}
	}
	for (auto action = m_control_stop_execs.begin(); action != m_control_stop_execs.end();) {
		if (action->second.peer != peer) {
			++action;
			continue;
		}
		m_control_stop_uncertain.insert(action->first.first);
		m_control_stop_deadlines.erase(action->first.first);
		++action; // retain the execution identity so its owner-thread result clears uncertainty without replying
	}
	for (auto stop = m_control_stops.begin(); stop != m_control_stops.end();) {
		if (stop->second.peer != peer) {
			++stop;
			continue;
		}
		m_control_stop_uncertain.insert(stop->first);
		m_control_stop_deadlines.erase(stop->first);
		stop = m_control_stops.erase(stop);
	}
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
	LivePositionsTick(now_ms);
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

void ClusterOps::LivePositionsTick(uint64_t now_ms)
{
	for (auto &[key, live] : m_live_pending) {
		if (live.replied || now_ms < live.deadline_ms) {
			continue;
		}
		live.cancelled->store(true, std::memory_order_release);
		live.replied = true;
		Answer(live.waiting, hh::Status::Failed, "timeout", "live-position capture timed out", &live.waiting.spec);
	}
	for (auto &[key, control] : m_control_pending) {
		if (control.replied || now_ms < control.deadline_ms) {
			continue;
		}
		control.cancelled->store(true, std::memory_order_release);
		control.replied = true;
		const bool retention = control.waiting.op == hh::op::kZoneControlKeep || control.waiting.op == hh::op::kZoneControlPlay;
		Answer(control.waiting, hh::Status::Failed, retention ? "outcome_unknown" : "timeout",
		       retention ? "zone retention outcome is unknown; inspect the zone before retrying" : "zone-control status timed out",
		       &control.waiting.spec);
	}
	for (auto it = m_control_stop_deadlines.begin(); it != m_control_stop_deadlines.end();) {
		if (now_ms < it->second) {
			++it;
			continue;
		}
		const auto key = it->first;
		if (auto waiting = m_control_stops.find(key); waiting != m_control_stops.end()) {
			Answer(waiting->second, hh::Status::Failed, "timeout",
			       "zone stop outcome is unknown; inspect the zone before retrying", &waiting->second.spec);
			m_control_stops.erase(waiting);
		}
		m_control_stop_uncertain.insert(key);
		it = m_control_stop_deadlines.erase(it);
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
		op == hh::op::kZoneLivePositions || op == hh::op::kZoneLiveMapGeometry || op == hh::op::kZoneLiveMapPick || op == hh::op::kZoneLiveInspect || op == hh::op::kZoneLiveAction ||
		op == hh::op::kZoneLiveLootEdit ||
		op == hh::op::kZoneControlStatus || op == hh::op::kZoneControlKeep ||
		op == hh::op::kZoneControlPlay ||
		op == hh::op::kZoneControlStop ||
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
	else if (op == hh::op::kZoneLivePositions) {
		OnZoneLivePositions(peer, body, request_id);
	}
	else if (op == hh::op::kZoneLiveMapGeometry) {
		OnZoneLiveMapGeometry(peer, body, request_id);
	}
	else if (op == hh::op::kZoneLiveMapPick) {
		OnZoneLiveMapPick(peer, body, request_id);
	}
	else if (op == hh::op::kZoneLiveInspect) {
		OnZoneLiveInspect(peer, body, request_id);
	}
	else if (op == hh::op::kZoneLiveAction) {
		OnZoneLiveAction(peer, body, request_id);
	}
	else if (op == hh::op::kZoneLiveLootEdit) {
		OnZoneLiveLootEdit(peer, body, request_id);
	}
	else if (op == hh::op::kZoneControlStatus) {
		OnZoneControlStatus(peer, body, request_id);
	}
	else if (op == hh::op::kZoneControlKeep) {
		OnZoneControlKeep(peer, body, request_id, false);
	}
	else if (op == hh::op::kZoneControlPlay) {
		OnZoneControlKeep(peer, body, request_id, true);
	}
	else if (op == hh::op::kZoneControlStop) {
		OnZoneControlStop(peer, body, request_id);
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
	if (!s.boot_token.empty()) {
		m_boot_tokens[spec.Text()] = s.boot_token;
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

void ClusterOps::OnZoneLivePositions(Peer peer, const json &body, uint32_t request_id)
{
	if (peer != Peer::Control) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "live positions are requested through hs-control");
		return;
	}
	if (!m_live_positions_fn) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "the host has no live-position collector");
		return;
	}

	hh::ZoneCommand command;
	std::string error;
	if (!hh::ParseZoneCommand(body, command, error)) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBadRequest, error);
		return;
	}
	bool include_combat = false;
	if (const auto it = body.find("combat"); it != body.end()) {
		if (!it->is_boolean()) {
			Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBadRequest,
			       "combat must be a boolean");
			return;
		}
		include_combat = it->get<bool>();
	}
	bool include_health = false;
	if (const auto it = body.find("health"); it != body.end()) {
		if (!it->is_boolean()) {
			Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBadRequest,
			       "health must be a boolean");
			return;
		}
		include_health = it->get<bool>();
	}
	std::optional<uint32_t> since;
	if (const auto it = body.find("since"); it != body.end()) {
		uint64_t raw_since = 0;
		bool valid_since = it->is_number_integer();
		if (valid_since && it->is_number_unsigned()) raw_since = it->get<uint64_t>();
		else if (valid_since) {
			const auto signed_since = it->get<int64_t>();
			valid_since = signed_since >= 0;
			if (valid_since) raw_since = static_cast<uint64_t>(signed_since);
		}
		if (!valid_since || raw_since > UINT32_MAX) {
			Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBadRequest,
			       "since must be an unsigned 32-bit sequence");
			return;
		}
		since = static_cast<uint32_t>(raw_since);
	}

	ZoneSpec spec;
	if (!Resolve(command.zone, command.zone_id, command.instance_id, spec)) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host runs no " + (command.zone.empty() ? "zone " + std::to_string(command.zone_id) : command.zone));
		return;
	}
	const auto zones = m_driver.Zones();
	const auto running = std::find_if(zones.begin(), zones.end(), [&spec](const ZoneInfo &info) {
		return info.spec == spec && info.state == ZoneState::Running;
	});
	auto *runner = m_driver.Find(spec);
	if (running == zones.end() || !runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "zone [" + spec.Text() + "] is not running");
		return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "a live-position request is already pending for zone [" + spec.Text() + "]");
		return;
	}

	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto capture   = m_live_positions_fn;
	const uint64_t exec_id = runner->Exec([cancelled, capture = std::move(capture), include_combat, include_health, since]() {
		if (cancelled->load(std::memory_order_acquire)) {
			return std::string(R"({"status":"cancelled"})");
		}
		return capture(include_combat, include_health, since);
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneLivePositions, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "zone [" + spec.Text() + "] refused the live-position request");
		return;
	}

	const auto live_key = std::make_pair(spec.Text(), exec_id);
	m_live_pending.emplace(live_key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneLivePositions, spec, peer}, m_now_ms + kLivePositionsTimeoutMs,
		cancelled, false
	});
	m_live_by_zone.emplace(spec.Text(), live_key);
}

void ClusterOps::OnZoneLiveMapGeometry(Peer peer, const json &body, uint32_t request_id)
{
	const auto refuse = [this, peer, request_id](const std::string &why) {
		Answer(peer, hh::op::kZoneLiveMapGeometry, request_id, hh::Status::Refused, hh::kRefusalBadRequest, why);
	};
	if (peer != Peer::Control || !m_live_map_geometry_fn) {
		Answer(peer, hh::op::kZoneLiveMapGeometry, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "live map geometry is requested through hs-control");
		return;
	}
	hh::ZoneCommand command;
	std::string error;
	if (!hh::ParseZoneCommand(body, command, error)) { refuse(error); return; }
	for (auto it = body.begin(); it != body.end(); ++it) {
		if (it.key() != "op" && it.key() != "zone" && it.key() != "zone_id" && it.key() != "instance_id" &&
		    it.key() != "offset" && it.key() != "count") { refuse("request contains an unknown field"); return; }
	}
	const auto read_u32 = [&body](const char *key, uint32_t &out) {
		const auto it = body.find(key);
		if (it == body.end() || !it->is_number_integer()) return false;
		if (it->is_number_unsigned()) {
			const auto raw = it->get<uint64_t>();
			if (raw > UINT32_MAX) return false;
			out = static_cast<uint32_t>(raw);
			return true;
		}
		const auto raw = it->get<int64_t>();
		if (raw < 0 || static_cast<uint64_t>(raw) > UINT32_MAX) return false;
		out = static_cast<uint32_t>(raw);
		return true;
	};
	uint32_t offset = 0, count = 0;
	if (!read_u32("offset", offset) || !read_u32("count", count) || count == 0 || count > 3000) {
		refuse("offset and count must be unsigned and count must be 1 to 3000");
		return;
	}
	ZoneSpec spec;
	if (!Resolve(command.zone, command.zone_id, command.instance_id, spec)) {
		Answer(peer, hh::op::kZoneLiveMapGeometry, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host does not run the requested zone");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto running = std::find_if(zones.begin(), zones.end(), [&spec](const ZoneInfo &info) {
		return info.spec == spec && info.state == ZoneState::Running;
	});
	auto *runner = m_driver.Find(spec);
	if (running == zones.end() || !runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneLiveMapGeometry, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone is not running", &spec);
		return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneLiveMapGeometry, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "another zone-thread request is already pending", &spec);
		return;
	}
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto geometry_fn = m_live_map_geometry_fn;
	const uint64_t exec_id = runner->Exec([cancelled, geometry_fn = std::move(geometry_fn), offset, count]() {
		if (cancelled->load(std::memory_order_acquire)) return std::string(R"({"status":"cancelled"})");
		return geometry_fn(offset, count);
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneLiveMapGeometry, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone refused the geometry request", &spec);
		return;
	}
	const auto live_key = std::make_pair(spec.Text(), exec_id);
	m_live_pending.emplace(live_key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneLiveMapGeometry, spec, peer}, m_now_ms + kLivePositionsTimeoutMs, cancelled, false
	});
	m_live_by_zone.emplace(spec.Text(), live_key);
}

void ClusterOps::OnZoneLiveMapPick(Peer peer, const json &body, uint32_t request_id)
{
	const auto refuse = [this, peer, request_id](const std::string &why) {
		Answer(peer, hh::op::kZoneLiveMapPick, request_id, hh::Status::Refused, hh::kRefusalBadRequest, why);
	};
	if (peer != Peer::Control || !m_live_map_pick_fn) {
		Answer(peer, hh::op::kZoneLiveMapPick, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "live map picking is requested through hs-control");
		return;
	}
	hh::ZoneCommand command;
	std::string error;
	if (!hh::ParseZoneCommand(body, command, error)) { refuse(error); return; }
	for (auto it = body.begin(); it != body.end(); ++it) {
		if (it.key() != "op" && it.key() != "zone" && it.key() != "zone_id" && it.key() != "instance_id" &&
		    it.key() != "from" && it.key() != "to") { refuse("request contains an unknown field"); return; }
	}
	const auto read_point = [&body](const char *key, glm::vec3 &point) {
		const auto it = body.find(key);
		if (it == body.end() || !it->is_array() || it->size() != 3) return false;
		float values[3];
		for (size_t i = 0; i < 3; ++i) {
			if (!(*it)[i].is_number()) return false;
			const auto value = (*it)[i].get<double>();
			if (!std::isfinite(value) || std::abs(value) > 2000000.0) return false;
			values[i] = static_cast<float>(value);
		}
		point = {values[0], values[1], values[2]};
		return true;
	};
	glm::vec3 from, to;
	if (!read_point("from", from) || !read_point("to", to) || glm::length(to - from) < 0.01f) {
		refuse("from and to must be finite, distinct 3D points within the map bounds");
		return;
	}
	ZoneSpec spec;
	if (!Resolve(command.zone, command.zone_id, command.instance_id, spec)) {
		Answer(peer, hh::op::kZoneLiveMapPick, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host does not run the requested zone");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto running = std::find_if(zones.begin(), zones.end(), [&spec](const ZoneInfo &info) {
		return info.spec == spec && info.state == ZoneState::Running;
	});
	auto *runner = m_driver.Find(spec);
	if (running == zones.end() || !runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneLiveMapPick, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone is not running", &spec);
		return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneLiveMapPick, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "another zone-thread request is already pending", &spec);
		return;
	}
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto pick_fn = m_live_map_pick_fn;
	const auto exec_id = runner->Exec([cancelled, pick_fn = std::move(pick_fn), from, to]() {
		if (cancelled->load(std::memory_order_acquire)) return std::string(R"({"status":"cancelled"})");
		return pick_fn(from, to);
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneLiveMapPick, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone refused the map-pick request", &spec);
		return;
	}
	const auto live_key = std::make_pair(spec.Text(), exec_id);
	m_live_pending.emplace(live_key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneLiveMapPick, spec, peer}, m_now_ms + kLivePositionsTimeoutMs, cancelled, false
	});
	m_live_by_zone.emplace(spec.Text(), live_key);
}

void ClusterOps::OnZoneLiveInspect(Peer peer, const json &body, uint32_t request_id)
{
	const auto refuse = [this, peer, request_id](const std::string &why) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalBadRequest, why);
	};
	if (peer != Peer::Control) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "live loot inspection is requested through hs-control");
		return;
	}
	if (!m_live_inspect_fn) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "the host has no live inspection collector");
		return;
	}
	if (!body.is_object()) {
		refuse("request must be an object");
		return;
	}
	const auto op_it = body.find("op");
	if (op_it == body.end() || !op_it->is_string() || op_it->get<std::string>() != hh::op::kZoneLiveInspect) {
		refuse("request operation is invalid");
		return;
	}
	for (auto it = body.begin(); it != body.end(); ++it) {
		if (it.key() != "op" && it.key() != "zone" && it.key() != "instance_id" && it.key() != "id" &&
		    it.key() != "actor_kind" && it.key() != "token" && it.key() != "name") {
			refuse("request contains an unknown field");
			return;
		}
	}
	hh::ZoneCommand command;
	std::string error;
	if (!hh::ParseZoneCommand(body, command, error)) {
		refuse(error);
		return;
	}
	const auto read_u32 = [&body](const char *key, uint32_t &out) {
		const auto it = body.find(key);
		if (it == body.end() || !it->is_number_integer()) return false;
		if (it->is_number_unsigned()) {
			const auto raw = it->get<uint64_t>();
			if (raw == 0 || raw > UINT32_MAX) return false;
			out = static_cast<uint32_t>(raw);
			return true;
		}
		const auto raw = it->get<int64_t>();
		if (raw <= 0 || static_cast<uint64_t>(raw) > UINT32_MAX) return false;
		out = static_cast<uint32_t>(raw);
		return true;
	};
	uint32_t id = 0, token = 0;
	if (!read_u32("id", id) || !read_u32("token", token)) {
		refuse("id and token must be positive 32-bit integers");
		return;
	}
	const auto kind_it = body.find("actor_kind");
	if (kind_it == body.end() || !kind_it->is_number_integer()) {
		refuse("actor_kind must identify an NPC, pet, or NPC corpse");
		return;
	}
	int64_t raw_kind = 0;
	if (kind_it->is_number_unsigned()) {
		const auto raw = kind_it->get<uint64_t>();
		if (raw > UINT8_MAX) { refuse("actor_kind is invalid"); return; }
		raw_kind = static_cast<int64_t>(raw);
	}
	else raw_kind = kind_it->get<int64_t>();
	if (raw_kind != 1 && raw_kind != 2 && raw_kind != 3) {
		refuse("actor_kind must identify an NPC, pet, or NPC corpse");
		return;
	}
	const auto name_it = body.find("name");
	if (name_it == body.end() || !name_it->is_string()) {
		refuse("name must be a string");
		return;
	}
	const auto name = name_it->get<std::string>();
	if (!hs::live::ValidLiveActorName(name)) {
		refuse("name must contain 1 to 189 bytes without control characters");
		return;
	}
	if (!hs::live::ValidLiveNpcAction(id, 1, token, name, "heal")) {
		refuse("NPC action selection is invalid");
		return;
	}
	ZoneSpec spec;
	if (!Resolve(command.zone, command.zone_id, command.instance_id, spec)) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host does not run the requested zone");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto running = std::find_if(zones.begin(), zones.end(), [&spec](const ZoneInfo &info) {
		return info.spec == spec && info.state == ZoneState::Running;
	});
	auto *runner = m_driver.Find(spec);
	if (running == zones.end() || !runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone is not running", &spec);
		return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "another zone-thread request is already pending", &spec);
		return;
	}
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto inspect = m_live_inspect_fn;
	const auto actor_kind = static_cast<uint8_t>(raw_kind);
	const uint64_t exec_id = runner->Exec([cancelled, inspect = std::move(inspect), id, actor_kind, token, name]() {
		if (cancelled->load(std::memory_order_acquire)) return std::string(R"({"status":"cancelled"})");
		return inspect(id, actor_kind, token, name);
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneLiveInspect, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone refused the live inspection request", &spec);
		return;
	}
	const auto live_key = std::make_pair(spec.Text(), exec_id);
	m_live_pending.emplace(live_key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneLiveInspect, spec, peer}, m_now_ms + kLivePositionsTimeoutMs, cancelled, false
	});
	m_live_by_zone.emplace(spec.Text(), live_key);
}

void ClusterOps::OnZoneLiveAction(Peer peer, const json &body, uint32_t request_id)
{
	const auto refuse = [this, peer, request_id](const std::string &why) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalBadRequest, why);
	};
	if (peer != Peer::Control) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "live actor actions are requested through hs-control");
		return;
	}
	if (!m_live_action_fn) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "the host has no live action handler");
		return;
	}
	if (!body.is_object()) {
		refuse("request must be an object");
		return;
	}
	const auto op_it = body.find("op");
	if (op_it == body.end() || !op_it->is_string() || op_it->get<std::string>() != hh::op::kZoneLiveAction) {
		refuse("request operation is invalid");
		return;
	}
	for (auto it = body.begin(); it != body.end(); ++it) {
		if (it.key() != "op" && it.key() != "zone" && it.key() != "instance_id" &&
		    it.key() != "id" && it.key() != "actor_kind" && it.key() != "token" && it.key() != "name" && it.key() != "action" && it.key() != "position") {
			refuse("request contains an unknown field");
			return;
		}
	}
	hh::ZoneCommand command;
	std::string error;
	if (!hh::ParseZoneCommand(body, command, error)) {
		refuse(error);
		return;
	}
	const auto read_u32 = [&body](const char *key, uint32_t &out) {
		const auto it = body.find(key);
		if (it == body.end() || !it->is_number_integer()) return false;
		if (it->is_number_unsigned()) {
			const auto raw = it->get<uint64_t>();
			if (raw == 0 || raw > UINT32_MAX) return false;
			out = static_cast<uint32_t>(raw);
			return true;
		}
		const auto raw = it->get<int64_t>();
		if (raw <= 0 || static_cast<uint64_t>(raw) > UINT32_MAX) return false;
		out = static_cast<uint32_t>(raw);
		return true;
	};
	uint32_t id = 0, token = 0;
	if (!read_u32("id", id) || !read_u32("token", token)) {
		refuse("id and token must be positive 32-bit integers");
		return;
	}
	const auto kind_it = body.find("actor_kind");
	uint8_t actor_kind = 0;
	if (kind_it != body.end() && kind_it->is_number_integer()) {
		const auto raw = kind_it->is_number_unsigned() ? kind_it->get<uint64_t>() : static_cast<uint64_t>(kind_it->get<int64_t>());
		if (raw <= UINT8_MAX) actor_kind = static_cast<uint8_t>(raw);
	}
	if ((actor_kind != 1 && actor_kind != 2 && actor_kind != 3) || !body.contains("action") || !body.at("action").is_string()) {
		refuse("a live NPC, pet or NPC corpse action is required");
		return;
	}
	const auto action = body.at("action").get<std::string>();
	if (!hs::live::ValidLiveNpcAction(id, actor_kind, token, "actor", action)) {
		refuse("the live NPC, pet or NPC corpse action is unsupported");
		return;
	}
	glm::vec3 position(0.0f);
	if (action == "move") {
		const auto pos = body.find("position");
		if (pos == body.end() || !pos->is_object() || pos->size() != 3 || !pos->contains("x") || !pos->contains("y") || !pos->contains("z") ||
		    !pos->at("x").is_number() || !pos->at("y").is_number() || !pos->at("z").is_number()) {
			refuse("move requires numeric x, y and z position components");
			return;
		}
		position = glm::vec3(pos->at("x").get<float>(), pos->at("y").get<float>(), pos->at("z").get<float>());
		if (!hs::live::FinitePositionComponent(position.x) || !hs::live::FinitePositionComponent(position.y) || !hs::live::FinitePositionComponent(position.z)) {
			refuse("move position is not finite or exceeds supported bounds");
			return;
		}
	} else if (body.contains("position")) {
		refuse("position is only valid for a move action");
		return;
	}
	const auto name_it = body.find("name");
	if (name_it == body.end() || !name_it->is_string()) {
		refuse("name must be a string");
		return;
	}
	const auto name = name_it->get<std::string>();
	if (!hs::live::ValidLiveActorName(name)) {
		refuse("name must contain 1 to 189 bytes without control characters");
		return;
	}
	ZoneSpec spec;
	if (!Resolve(command.zone, command.zone_id, command.instance_id, spec)) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host does not run the requested zone");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto running = std::find_if(zones.begin(), zones.end(), [&spec](const ZoneInfo &info) {
		return info.spec == spec && info.state == ZoneState::Running;
	});
	auto *runner = m_driver.Find(spec);
	if (running == zones.end() || !runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone is not running", &spec);
		return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "another zone-thread request is already pending", &spec);
		return;
	}
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto action_fn = m_live_action_fn;
	const uint64_t exec_id = runner->Exec([cancelled, action_fn = std::move(action_fn), id, actor_kind, token, name, action, position]() {
		if (cancelled->load(std::memory_order_acquire)) return std::string(R"({"status":"cancelled"})");
		// a zone frozen for a move (paused, held or a shadow) takes no outside change (zone-hosts.md 4.3)
		if (zone_thread::Frozen()) return std::string(R"({"status":"unavailable"})");
		return action_fn(id, actor_kind, token, name, action, position);
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneLiveAction, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone refused the live action", &spec);
		return;
	}
	const auto live_key = std::make_pair(spec.Text(), exec_id);
	m_live_pending.emplace(live_key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneLiveAction, spec, peer}, m_now_ms + kLivePositionsTimeoutMs, cancelled, false
	});
	m_live_by_zone.emplace(spec.Text(), live_key);
}

void ClusterOps::OnZoneLiveLootEdit(Peer peer, const json &body, uint32_t request_id)
{
	const auto refuse = [this, peer, request_id](const std::string &why) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalBadRequest, why);
	};
	if (peer != Peer::Control) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "live loot edits are requested through hs-control");
		return;
	}
	if (!m_live_loot_edit_fn) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "the host has no live loot edit handler");
		return;
	}
	if (!body.is_object()) { refuse("request must be an object"); return; }
	for (auto it = body.begin(); it != body.end(); ++it) {
		if (it.key() != "op" && it.key() != "zone" && it.key() != "instance_id" && it.key() != "id" &&
		    it.key() != "actor_kind" && it.key() != "token" && it.key() != "name" && it.key() != "edit") {
			refuse("request contains an unknown field"); return;
		}
	}
	const auto op_it = body.find("op");
	if (op_it == body.end() || !op_it->is_string() || op_it->get<std::string>() != hh::op::kZoneLiveLootEdit ||
	    !body.contains("edit") || !body.at("edit").is_object() || body.at("edit").dump().size() > 4096) {
		refuse("request operation or edit payload is invalid"); return;
	}
	hh::ZoneCommand command;
	std::string error;
	if (!hh::ParseZoneCommand(body, command, error)) { refuse(error); return; }
	const auto read_u32 = [&body](const char *key, uint32_t &out) {
		const auto it = body.find(key);
		if (it == body.end() || !it->is_number_integer()) return false;
		if (it->is_number_unsigned()) {
			const auto raw = it->get<uint64_t>();
			if (raw == 0 || raw > UINT32_MAX) return false;
			out = static_cast<uint32_t>(raw); return true;
		}
		const auto raw = it->get<int64_t>();
		if (raw <= 0 || static_cast<uint64_t>(raw) > UINT32_MAX) return false;
		out = static_cast<uint32_t>(raw); return true;
	};
	uint32_t id = 0, token = 0;
	if (!read_u32("id", id) || id > UINT16_MAX || !read_u32("token", token)) {
		refuse("id and token must be valid positive actor identifiers"); return;
	}
	const auto kind = body.find("actor_kind");
	if (kind == body.end() || !kind->is_number_integer() ||
	    !(kind->is_number_unsigned() ? (kind->get<uint64_t>() == 1 || kind->get<uint64_t>() == 3)
	                                 : (kind->get<int64_t>() == 1 || kind->get<int64_t>() == 3))) {
		refuse("actor_kind must identify an NPC or NPC corpse"); return;
	}
	const auto name_it = body.find("name");
	if (name_it == body.end() || !name_it->is_string() || !hs::live::ValidLiveActorName(name_it->get_ref<const std::string &>())) {
		refuse("name is invalid"); return;
	}
	ZoneSpec spec;
	if (!Resolve(command.zone, command.zone_id, command.instance_id, spec)) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalUnknownZone,
		       "this host does not run the requested zone"); return;
	}
	const auto zones = m_driver.Zones();
	const auto running = std::find_if(zones.begin(), zones.end(), [&spec](const ZoneInfo &info) {
		return info.spec == spec && info.state == ZoneState::Running;
	});
	auto *runner = m_driver.Find(spec);
	if (running == zones.end() || !runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone is not running", &spec); return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "another zone-thread request is already pending", &spec); return;
	}
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto edit = m_live_loot_edit_fn;
	const auto actor_kind = static_cast<uint8_t>(kind->get<uint64_t>());
	const auto name = name_it->get<std::string>();
	const auto edit_json = body.at("edit").dump();
	const uint64_t exec_id = runner->Exec([cancelled, edit = std::move(edit), id, actor_kind, token, name, edit_json]() {
		if (cancelled->load(std::memory_order_acquire)) return std::string(R"({"status":"cancelled"})");
		// a zone frozen for a move (paused, held or a shadow) takes no outside change (zone-hosts.md 4.3)
		if (zone_thread::Frozen()) return std::string(R"({"status":"unavailable"})");
		return edit(id, actor_kind, token, name, edit_json);
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneLiveLootEdit, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "the selected zone refused the live loot edit", &spec); return;
	}
	const auto live_key = std::make_pair(spec.Text(), exec_id);
	m_live_pending.emplace(live_key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneLiveLootEdit, spec, peer}, m_now_ms + kLivePositionsTimeoutMs, cancelled, false
	});
	m_live_by_zone.emplace(spec.Text(), live_key);
}

void ClusterOps::OnZoneControlStatus(Peer peer, const json &body, uint32_t request_id)
{
	const auto refuse = [this, peer, request_id](const std::string &why) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Refused, hh::kRefusalBadRequest, why);
	};
	if (peer != Peer::Control) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "zone control status is requested through hs-control");
		return;
	}
	if (!body.is_object() || body.size() != 3 || !body.contains("op") || body.at("op") != hh::op::kZoneControlStatus ||
	    !body.contains("zone") || !body.at("zone").is_string() || !body.contains("instance_id") ||
	    !body.at("instance_id").is_number_integer() || body.at("instance_id") != 0) {
		refuse("request requires only op, a zone short name, and base instance_id 0");
		return;
	}
	const std::string zone = body.at("zone").get<std::string>();
	if (!ValidControlZoneName(zone)) {
		refuse("zone must be a lowercase short name");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto found = std::find_if(zones.begin(), zones.end(), [&zone](const ZoneInfo &info) {
		return info.spec.name == zone && info.spec.instance == 0;
	});
	ZoneSpec spec{zone, 0, false};
	if (found == zones.end()) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Ok, "", "", &spec, 0,
		       json{{"status", "inactive"}});
		return;
	}
	spec = found->spec;
	if (found->state == ZoneState::Stopping) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Ok, "", "", &spec, found->port,
		       json{{"status", "stopping"}});
		return;
	}
	if (found->state == ZoneState::Starting) {
		json data{{"status", "starting"}, {"static", spec.is_static}};
		if (const auto token = m_boot_tokens.find(spec.Text()); token != m_boot_tokens.end()) data["token"] = token->second;
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Ok, "", "", &spec, found->port, std::move(data));
		return;
	}
	if (!m_zone_occupied_fn) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Refused, hh::kRefusalUnsupported,
		       "the host has no owner-thread occupancy reader", &spec);
		return;
	}
	if (m_live_by_zone.count(spec.Text()) != 0 || m_control_by_zone.count(spec.Text()) != 0) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "a zone-thread request is already pending for " + spec.Text(), &spec);
		return;
	}
	auto *runner = m_driver.Find(spec);
	if (!runner || runner->Ended()) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Ok, "", "", &spec, found->port,
		       json{{"status", "inactive"}});
		return;
	}
	const bool is_static = spec.is_static;
	// A zone moved or taken over to this host started without World's token: give this Runner one, so it can be
	// kept or stopped from here.
	if (!m_boot_tokens.count(spec.Text())) {
		m_boot_tokens[spec.Text()] = EQ::Util::UUID::Generate().ToString();
	}
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	auto occupied = m_zone_occupied_fn;
	auto retention_remaining = m_zone_retention_remaining_fn;
	const uint64_t exec_id = runner->Exec([cancelled, occupied = std::move(occupied), retention_remaining = std::move(retention_remaining), is_static]() {
		if (cancelled->load(std::memory_order_acquire)) {
			return std::string(R"({"status":"cancelled"})");
		}
		const uint32_t remaining = retention_remaining ? retention_remaining() : 0;
		return json{{"status", "active"}, {"occupied", occupied()}, {"static", is_static},
		            {"retained", remaining != 0}, {"remaining_ms", remaining}}.dump();
	});
	if (exec_id == 0) {
		Answer(peer, hh::op::kZoneControlStatus, request_id, hh::Status::Refused, hh::kRefusalBusy,
		       "zone [" + spec.Text() + "] refused the status request", &spec);
		return;
	}
	const auto key = std::make_pair(spec.Text(), exec_id);
	m_control_pending.emplace(key, LiveWaiting{
		Waiting{request_id, hh::op::kZoneControlStatus, spec, peer}, m_now_ms + kLivePositionsTimeoutMs,
		cancelled, false
	});
	m_control_by_zone.emplace(spec.Text(), key);
}

void ClusterOps::OnZoneControlKeep(Peer peer, const json &body, uint32_t request_id, bool play)
{
	const auto op = play ? hh::op::kZoneControlPlay : hh::op::kZoneControlKeep;
	const uint32_t duration_ms = play ? 13'000 : 20'000;
	const auto reject = [this, peer, request_id, op](const std::string &reason, const std::string &message) {
		Answer(peer, op, request_id, hh::Status::Refused, reason, message);
	};
	if (peer != Peer::Control) {
		reject(hh::kRefusalUnsupported, "dynamic-zone control is requested through hs-control");
		return;
	}
	if (!body.is_object() || body.size() != 4 || body.value("op", std::string()) != op ||
	    !body.contains("zone") || !body["zone"].is_string() || !body.contains("instance_id") ||
	    !body["instance_id"].is_number_integer() || body["instance_id"] != 0 || !body.contains("token") ||
	    !body["token"].is_string() || body["token"].get<std::string>().empty()) {
		reject(hh::kRefusalBadRequest, "keep requires a base zone and matching boot token");
		return;
	}
	const std::string zone = body["zone"].get<std::string>();
	if (!ValidControlZoneName(zone)) {
		reject(hh::kRefusalBadRequest, "zone must be a lowercase short name");
		return;
	}
	const std::string key = ZoneSpec{zone, 0, false}.Text();
	const auto token = m_boot_tokens.find(key);
	if (token == m_boot_tokens.end() || token->second != body["token"].get<std::string>()) {
		reject("stale", "zone boot token is missing or no longer current");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto found = std::find_if(zones.begin(), zones.end(), [&zone](const ZoneInfo &info) {
		return info.spec.name == zone && info.spec.instance == 0;
	});
	if (found == zones.end() || found->state != ZoneState::Running) {
		reject("inactive", "base zone is not running");
		return;
	}
	if (found->spec.is_static) {
		reject("static", "static zones cannot be kept active by dynamic-zone control");
		return;
	}
	if (!m_zone_retention_keep_fn || !m_zone_retention_remaining_fn) {
		reject(hh::kRefusalUnsupported, "the host has no owner-thread retention handler");
		return;
	}
	if (m_control_stops.count(key) || m_control_stop_uncertain.count(key)) {
		reject(hh::kRefusalBusy, "a stop request is pending or has an unknown outcome for " + key);
		return;
	}
	auto *runner = m_driver.Find(found->spec);
	if (!runner || runner->Ended()) {
		reject("inactive", "base zone is not running");
		return;
	}
	const bool is_static = found->spec.is_static;
	auto occupied = m_zone_occupied_fn;
	auto keep = m_zone_retention_keep_fn;
	auto remaining = m_zone_retention_remaining_fn;
	auto cancelled = std::make_shared<std::atomic_bool>(false);
	const uint64_t exec_id = runner->Exec([cancelled, occupied = std::move(occupied), keep = std::move(keep),
	                                      remaining = std::move(remaining), is_static, duration_ms]() {
		if (cancelled->load(std::memory_order_acquire)) return std::string(R"({"status":"cancelled"})");
		// a zone frozen for a move (paused, held or a shadow) takes no outside change (zone-hosts.md 4.3)
		if (zone_thread::Frozen()) return std::string(R"({"status":"unavailable"})");
		if (!keep(duration_ms)) return std::string(R"({"status":"unavailable"})");
		const uint32_t duration = remaining();
		return json{{"status", "active"}, {"occupied", occupied ? occupied() : false}, {"static", is_static},
		            {"retained", duration != 0}, {"remaining_ms", duration}}.dump();
	});
	if (exec_id == 0) {
		reject(hh::kRefusalBusy, "zone refused the owner-thread retention request");
		return;
	}
	const auto pending_key = std::make_pair(key, exec_id);
	m_control_pending.emplace(pending_key, LiveWaiting{
		Waiting{request_id, op, found->spec, peer}, m_now_ms + kLivePositionsTimeoutMs,
		cancelled, false
	});
}

void ClusterOps::OnZoneControlStop(Peer peer, const json &body, uint32_t request_id)
{
	const auto reject = [this, peer, request_id](const std::string &reason, const std::string &message) {
		Answer(peer, hh::op::kZoneControlStop, request_id, hh::Status::Refused, reason, message);
	};
	if (peer != Peer::Control) {
		reject(hh::kRefusalUnsupported, "dynamic-zone control is requested through hs-control");
		return;
	}
	if (!body.is_object() || body.size() != 5 || body.value("op", std::string()) != hh::op::kZoneControlStop ||
	    !body.contains("zone") || !body["zone"].is_string() || !body.contains("instance_id") ||
	    !body["instance_id"].is_number_integer() || body["instance_id"] != 0 || !body.contains("token") ||
	    !body["token"].is_string() || body["token"].get<std::string>().empty() || !body.contains("confirm") ||
	    !body["confirm"].is_boolean() || !body["confirm"].get<bool>()) {
		reject(hh::kRefusalBadRequest, "stop requires a base zone, matching boot token, and confirm:true");
		return;
	}
	const std::string zone = body["zone"].get<std::string>();
	if (!ValidControlZoneName(zone)) {
		reject(hh::kRefusalBadRequest, "zone must be a lowercase short name");
		return;
	}
	const std::string key = ZoneSpec{zone, 0, false}.Text();
	const auto token = m_boot_tokens.find(key);
	if (token == m_boot_tokens.end() || token->second != body["token"].get<std::string>()) {
		reject("stale", "zone boot token is missing or no longer current");
		return;
	}
	const auto zones = m_driver.Zones();
	const auto found = std::find_if(zones.begin(), zones.end(), [&zone](const ZoneInfo &info) {
		return info.spec.name == zone && info.spec.instance == 0;
	});
	if (found == zones.end() || found->state != ZoneState::Running) {
		reject("inactive", "base zone is not running");
		return;
	}
	if (found->spec.is_static) {
		reject("static", "static zones cannot be stopped by dynamic-zone control");
		return;
	}
	if (!m_zone_occupied_fn) {
		reject(hh::kRefusalUnsupported, "the host has no owner-thread occupancy reader");
		return;
	}
	if (m_control_stops.count(key) || m_control_stop_uncertain.count(key) ||
	    m_control_by_zone.count(key) || m_live_by_zone.count(key)) {
		reject(hh::kRefusalBusy, "a control request is already pending for " + key);
		return;
	}
	auto *runner = m_driver.Find(found->spec);
	if (!runner || runner->Ended()) {
		reject("inactive", "base zone is not running");
		return;
	}
	auto occupied = m_zone_occupied_fn;
	const uint64_t exec_id = runner->Exec([occupied = std::move(occupied)]() {
		// a zone frozen for a move (paused, held or a shadow) takes no outside change (zone-hosts.md 4.3)
		if (zone_thread::Frozen()) return std::string("frozen");
		if (occupied()) return std::string("occupied");
		auto *self = zone_thread::Self();
		if (!self) return std::string("unavailable");
		self->StopSelf(zone_thread::StopKind::Shutdown);
		return std::string("stopping");
	});
	if (exec_id == 0) {
		reject(hh::kRefusalBusy, "zone refused the owner-thread stop check");
		return;
	}
	Waiting waiting{request_id, hh::op::kZoneControlStop, found->spec, peer};
	m_control_stop_execs.emplace(std::make_pair(key, exec_id), waiting);
	m_control_stops.emplace(key, std::move(waiting));
	m_control_stop_deadlines[key] = m_now_ms + kControlStopTimeoutMs;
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
			m_boot_tokens.erase(key);
			break;
		}
		case ReportKind::Stopped: {
			if (auto it = m_control_stops.find(key); it != m_control_stops.end()) {
				Answer(it->second, hh::Status::Ok, "", "", &z.spec, z.port, json{{"status", "stopped"}});
				m_control_stops.erase(it);
				m_control_stop_deadlines.erase(key);
			}
			for (auto exec = m_control_stop_execs.begin(); exec != m_control_stop_execs.end();) {
				if (exec->first.first == key) exec = m_control_stop_execs.erase(exec);
				else ++exec;
			}
			m_control_stop_uncertain.erase(key);
			if (auto active = m_live_by_zone.find(key); active != m_live_by_zone.end()) {
				if (auto live = m_live_pending.find(active->second); live != m_live_pending.end()) {
					live->second.cancelled->store(true, std::memory_order_release);
					if (!live->second.replied) {
						Answer(live->second.waiting, hh::Status::Failed, "zone_stopped",
						       "zone stopped before live positions were available", &z.spec);
					}
					m_live_pending.erase(live);
				}
				m_live_by_zone.erase(active);
			}
			if (auto active = m_control_by_zone.find(key); active != m_control_by_zone.end()) {
				if (auto control = m_control_pending.find(active->second); control != m_control_pending.end()) {
					control->second.cancelled->store(true, std::memory_order_release);
					if (!control->second.replied) {
						Answer(control->second.waiting, hh::Status::Failed, "zone_stopped",
						       "zone stopped before its control status was available", &z.spec);
					}
					m_control_pending.erase(control);
				}
				m_control_by_zone.erase(active);
			}
			for (auto control = m_control_pending.begin(); control != m_control_pending.end();) {
				if (control->first.first != key) {
					++control;
					continue;
				}
				control->second.cancelled->store(true, std::memory_order_release);
				if (!control->second.replied) {
					Answer(control->second.waiting, hh::Status::Failed, "zone_stopped",
					       "zone stopped before its control request completed", &z.spec);
				}
				control = m_control_pending.erase(control);
			}
			m_control_by_zone.erase(key);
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
			m_boot_tokens.erase(key);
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
		case ReportKind::ExecDone: {
			if (auto action = m_control_stop_execs.find(std::make_pair(key, r.id)); action != m_control_stop_execs.end()) {
				const Waiting waiting = action->second;
				m_control_stop_execs.erase(action);
				if (r.code != zone_thread::kExecRan || r.text != "stopping") {
					if (!m_control_stop_uncertain.count(key)) {
						const auto reason = r.text == "occupied" ? "occupied" : "stop_failed";
						Answer(waiting, hh::Status::Refused, reason,
						       r.text == "occupied" ? "zone has players and was left running" : "zone did not accept the stop",
						       &waiting.spec);
					}
					m_control_stops.erase(key);
					m_control_stop_deadlines.erase(key);
					m_control_stop_uncertain.erase(key);
				}
				break;
			}
			const auto live_key = std::make_pair(key, r.id);
			auto live = m_live_pending.find(live_key);
			if (live != m_live_pending.end()) {
				auto &request = live->second;
				if (!request.replied) {
					if (r.code != zone_thread::kExecRan) {
						Answer(request.waiting, hh::Status::Failed, "exec_failed",
						       r.text.empty() ? "zone did not complete the live-position request" : r.text,
						       &request.waiting.spec);
					}
					else {
						json data = json::parse(r.text, nullptr, false);
						if (!data.is_object() || !data.contains("status") || !data["status"].is_string()) {
							Answer(request.waiting, hh::Status::Failed, "invalid_result",
							       "zone returned an invalid live-position result", &request.waiting.spec);
						}
						else if (data["status"] == "ok") {
							Answer(request.waiting, hh::Status::Ok, "", "", &request.waiting.spec, z.port,
							       std::move(data));
						}
						else if ((request.waiting.op == hh::op::kZoneLiveInspect || request.waiting.op == hh::op::kZoneLiveAction ||
						          request.waiting.op == hh::op::kZoneLiveLootEdit || request.waiting.op == hh::op::kZoneLiveMapGeometry ||
						          request.waiting.op == hh::op::kZoneLiveMapPick) &&
						         (data["status"] == "stale" || data["status"] == "refused" || data["status"] == "too_large" ||
						          data["status"] == "disabled" || data["status"] == "invalid_selection" ||
				          data["status"] == "unsafe_position" || data["status"] == "invalid_loot" || data["status"] == "invalid_operation" ||
						          data["status"] == "invalid_item" || data["status"] == "outcome_unknown" ||
						          ((request.waiting.op == hh::op::kZoneLiveMapGeometry || request.waiting.op == hh::op::kZoneLiveMapPick) &&
						           (data["status"] == "unavailable" || data["status"] == "invalid_range" ||
						            data["status"] == "invalid_geometry" || data["status"] == "invalid_ray" || data["status"] == "no_hit")))) {
							Answer(request.waiting, hh::Status::Ok, "", "", &request.waiting.spec, z.port,
							       std::move(data));
						}
						else {
							const auto status = data["status"].get<std::string>();
							const auto reply_status = status == "disabled" || status == "unavailable"
								? hh::Status::Refused : hh::Status::Failed;
							Answer(request.waiting, reply_status, status, "zone live-position capture did not complete",
							       &request.waiting.spec);
						}
					}
				}
				m_live_pending.erase(live);
				if (auto active = m_live_by_zone.find(key);
				    active != m_live_by_zone.end() && active->second == live_key) {
					m_live_by_zone.erase(active);
				}
			}
			auto control = m_control_pending.find(live_key);
			if (control != m_control_pending.end()) {
				if (!control->second.replied) {
					if (r.code != zone_thread::kExecRan) {
						Answer(control->second.waiting, hh::Status::Failed, "exec_failed",
						       r.text.empty() ? "zone did not complete the control status request" : r.text,
						       &control->second.waiting.spec);
					}
					else if (const auto zones = m_driver.Zones(); std::none_of(zones.begin(), zones.end(),
					             [&control](const ZoneInfo &info) {
						             return info.spec == control->second.waiting.spec && info.state == ZoneState::Running;
					             })) {
						Answer(control->second.waiting, hh::Status::Failed, "zone_stopped",
						       "zone stopped before its control status was delivered", &control->second.waiting.spec);
					}
					else {
						json data = json::parse(r.text, nullptr, false);
						if (data.is_object() && data.size() == 1 && data.value("status", std::string()) == "unavailable") {
							Answer(control->second.waiting, hh::Status::Refused, "unavailable",
							       "zone could not renew dynamic-zone retention", &control->second.waiting.spec);
						}
						else if (!data.is_object() || data.size() != 5 || data.value("status", std::string()) != "active" ||
						    !data.contains("occupied") || !data["occupied"].is_boolean() ||
						    !data.contains("static") || !data["static"].is_boolean() ||
						    !data.contains("retained") || !data["retained"].is_boolean() ||
						    !data.contains("remaining_ms") || !data["remaining_ms"].is_number_unsigned() ||
						    data["retained"].get<bool>() != (data["remaining_ms"].get<uint32_t>() != 0)) {
							Answer(control->second.waiting, hh::Status::Failed, "invalid_result",
							       "zone returned an invalid control status", &control->second.waiting.spec);
						}
						else {
							if (const auto token = m_boot_tokens.find(key); token != m_boot_tokens.end()) {
								data["token"] = token->second;
							}
							Answer(control->second.waiting, hh::Status::Ok, "", "", &control->second.waiting.spec,
							       z.port, std::move(data));
						}
					}
				}
				m_control_pending.erase(control);
				if (auto active = m_control_by_zone.find(key);
				    active != m_control_by_zone.end() && active->second == live_key) {
					m_control_by_zone.erase(active);
				}
			}
			break;
		}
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
