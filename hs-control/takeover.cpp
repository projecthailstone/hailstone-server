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
#include "hs-control/takeover.h"

#include "common/hs_host_protocol.h"
#include "common/hs_crash_ladder.h"
#include <ctime>

#include "fmt/format.h"

#include <algorithm>

namespace hs::control {

namespace zt = hs::zone_takeover;
using nlohmann::json;

namespace {

std::string Str(const json& j, const char* key)
{
	return hs::zone_copy::JsonStr(j, key);
}

} // namespace

uint64_t Takeovers::Now() const
{
	return m_io.clock ? std::max(m_now, m_io.clock()) : m_now;
}

void Takeovers::Note(bool warning, const std::string& line)
{
	if (m_io.log) {
		m_io.log(warning, line);
	}
}

void Takeovers::Publish(json event)
{
	if (m_io.publish) {
		event["op"] = zt::op::kZoneTakeover;
		m_io.publish(event);
	}
}

void Takeovers::Observe(uint64_t now_ms)
{
	m_decider.Observe(m_io.hosts ? m_io.hosts() : json::array(),
		m_io.sent ? m_io.sent() : std::vector<hs::zone_copy::Assignment>{}, now_ms);
}

void Takeovers::OnHostEvent(const json& event, int pid, uint64_t now_ms)
{
	m_now = std::max(m_now, now_ms);
	const auto op   = Str(event, "op");
	const auto host = Str(event, "host");
	if (host.empty()) {
		return;
	}
	if (op == "host.lost") {
		// what the host ran is known from the last tick (its zones' backups are still as Cluster sent them): the lost
		// host's zones become candidates; the lease or hs-node's exit report decides
		const size_t before = m_decider.Candidates();
		m_decider.HostLost(host, now_ms);
		if (m_decider.Candidates() != before) {
			Note(true, fmt::format("Takeover: zone host [{}] lost: [{}] zone(s) wait for its exit or their owner "
				"lease", host, m_decider.Candidates() - before));
		}
	}
	else if (op == "host.hello") {
		m_decider.HostHello(host, pid, now_ms);
	}
	else if (op == hs::hosts::op::kZoneStopped) {
		const auto zone = Str(event, "zone");
		const auto kind = Str(event, "kind");
		const auto inst = static_cast<uint32_t>(hs::zone_copy::JsonU64(event, "instance_id"));
		const bool was  = m_decider.IsCandidate(zt::Decider::Key(zone, inst));
		m_decider.ZoneStopped(host, zone, inst, kind, now_ms);
		if (!was && m_decider.IsCandidate(zt::Decider::Key(zone, inst))) {
			Note(true, fmt::format("Takeover: zone [{}@{}] stopped itself on [{}] ({}): it is taken over once its "
				"owner lease has expired", zone, inst, host, kind));
		}
	}
	else {
		return;
	}
	Tick(now_ms);
}

void Takeovers::Restore(json rows)
{
	if (rows.is_array()) {
		for (auto& row : rows) {
			if (std::find(m_history.begin(), m_history.end(), row) == m_history.end()) {
				m_history.push_back(std::move(row));
			}
		}
	}
}

void Takeovers::Record(const zt::Request& r, const std::string& host, const std::string& kind,
	uint64_t seq, const std::string& note)
{
	json row{{"zone_id", r.zone_id}, {"instance_id", r.instance_id}, {"host", host}, {"kind", kind},
		{"at_ms", uint64_t(std::time(nullptr)) * 1000}, {"seq", seq}, {"note", note}};
	m_history.push_back(row);
	if (m_io.record) {
		m_io.record(row);
	}
	Publish(json{{"stage", "incident"}, {"incident", row}});
}

void Takeovers::OnProcExit(const json& exit, const std::string& host, uint64_t now_ms)
{
	m_now = std::max(m_now, now_ms);
	if (host.empty()) {
		return;
	}
	const std::string reason = Str(exit, "reason");
	if (reason == "stop") {
		return; // asked for (proc.stop, a rolling restart): the zones were stopped or moved first
	}
	int pid = 0;
	if (auto it = exit.find("pid"); it != exit.end() && it->is_number_integer()) {
		pid = it->get<int>();
	}
	const size_t before = m_decider.Candidates();
	if (m_io.hosts) {
		if (auto f = crash_ladder::Attribute(exit, m_io.hosts())) {
			const auto& i = f->incident;
			m_failures[{host, i.zone.id, i.zone.instance}] = now_ms;
			m_history.push_back(json{{"zone_id", i.zone.id}, {"instance_id", i.zone.instance}, {"host", i.host},
				{"at_ms", i.at_ms}, {"seq", 0}, {"kind", i.kind == crash_ladder::Kind::Stuck ? "stuck" : "crash"},
				{"signal", f->signal}, {"thread", f->thread}, {"build", f->build}, {"note", f->reason}});
		}
	}
	m_decider.ProcExit(host, pid, reason, now_ms);
	if (m_decider.Candidates() != before) {
		Note(true, fmt::format("Takeover: zone host [{}] (pid {}) exited ({}): its zones are taken over by their "
			"backups", host, pid, reason));
	}
	Tick(now_ms);
}

void Takeovers::Tick(uint64_t now_ms)
{
	m_now = std::max(m_now, now_ms);
	Observe(now_ms);
	if (!m_promotions.empty()) {
		const auto hosts = m_io.hosts();
		for (auto it = m_promotions.begin(); it != m_promotions.end();) {
			const auto& p = it->second;
			const bool ready = std::any_of(hosts.begin(), hosts.end(), [&](const auto& h) {
				return Str(h, "host") == p.host && Str(h, "node") == p.node && h.value("connected", false) &&
				       h.value("isolation", false) && h.value("max_zones", 0) == 1;
			});
			if (ready || now_ms >= p.until) {
				auto key = it->first;
				auto item = std::move(it->second);
				it = m_promotions.erase(it);
				if (ready) {
					Dispatch(key, std::move(item));
				} else {
					m_decider.Answered(key, {}, false, "isolation host unavailable", now_ms);
				}
			} else {
				++it;
			}
		}
	}
	for (auto& a : m_decider.Tick(now_ms, 100)) {
		switch (a.kind) {
			case zt::Decider::Action::Kind::ReadLease: {
				if (!m_io.owner) {
					zt::OwnerRow none;
					m_decider.LeaseRead(a.key, none, now_ms);
					break;
				}
				const std::string key = a.key;
				m_io.owner(a.request.zone_id, a.request.instance_id, [this, key](zt::OwnerRow row) {
					const uint64_t now = Now();
					m_decider.LeaseRead(key, row, now);
					Tick(now); // a decision the row allows goes out now, not at the next tick
				});
				break;
			}
			case zt::Decider::Action::Kind::Takeover: {
				const auto r = a.request;
				Note(true, fmt::format("Takeover: [{}] from [{}] to [{}] at epoch [{}] ({}; decided [{}] ms after the "
					"first sign)", a.key, r.from_host, a.backup, r.epoch, a.note, r.detected_ms));
				Publish(json{{"stage", "asked"}, {"zone", a.key}, {"from", r.from_host}, {"to", a.backup},
					{"cause", zt::CauseName(r.cause)}, {"epoch", r.epoch}, {"detected_ms", r.detected_ms}});
				if (!m_io.host) {
					m_decider.Answered(a.key, zt::Result{}, false, "no host link", now_ms);
					break;
				}
				const std::string key    = a.key;
				auto body = zt::RequestJson(r);
				json history = json::array();
				const auto match = m_failures.find({r.from_host, r.zone_id, r.instance_id});
				const bool attributed = match != m_failures.end() && match->second + 30000 >= now_ms;
				if (match != m_failures.end()) {
					m_failures.erase(match);
				}
				const auto wall = static_cast<uint64_t>(std::time(nullptr)) * 1000;
				for (const auto& row : m_history) {
					if (row["zone_id"] != r.zone_id || row["instance_id"] != r.instance_id ||
					    hs::zone_copy::JsonU64(row, "at_ms") + 1800000 <= wall) {
						continue;
					}
					history.push_back(row);
				}
				if (!attributed || !m_io.isolate) {
					Dispatch(key, Promotion{r, a.backup, {}, body, 0});
					break;
				}
				std::string node;
				for (const auto& h : m_io.hosts()) {
					if (Str(h, "host") == a.backup) {
						node = Str(h, "node");
					}
				}
				body["history"] = history;
				body["prepare"] = true;
				m_io.host(a.backup, zt::op::kZoneTakeover, body, [this, r, key, node, backup = a.backup](Result res) {
					const auto mode = Str(res.body, "load");
					const auto seq = hs::zone_copy::JsonU64(res.body, "seq");
					if (!res.answered || res.status != protocol::Status::Ok || mode.empty() || node.empty()) {
						const auto why = res.answered ? Str(res.body, "reason") : res.error;
						Note(true, fmt::format("Isolation of {} failed on {}: {}", key, backup, why));
						m_decider.Answered(key, {}, false, "failed to stage isolated copy: " + why, Now());
						return;
					}
					const auto host = m_io.isolate(r, backup, mode == "down");
					if (mode == "down" || host.empty()) {
						Record(r, backup, "down", seq, mode == "down" ? "crash limit reached" : "no isolation host");
						m_decider.Answered(key, {}, false, "zone down", Now());
						return;
					}
					Record(r, host, "isolated", seq, Str(res.body, "note"));
					auto request = zt::RequestJson(r);
					request["load"] = mode;
					request["redirect_from"] = backup;
					request["seq"] = seq;
					m_promotions[key] = Promotion{r, host, node, request, Now() + 20000};
				}, 5000);
				break;
			}
			case zt::Decider::Action::Kind::GaveUp:
				Note(true, fmt::format("Takeover: [{}]: {}", a.key, a.note));
				Publish(json{{"stage", "given_up"}, {"zone", a.key}, {"to", a.backup}, {"reason", a.note}});
				break;
		}
	}
}

void Takeovers::Dispatch(const std::string& key, Promotion p)
{
	const auto r = p.request;
	const auto backup = p.host;
	const auto asked = Now();
	m_io.host(backup, zt::op::kZoneTakeover, p.body,
	[this, key, backup, asked, r, redirect = Str(p.body, "redirect_from"), mode = Str(p.body, "load"), seq = hs::zone_copy::JsonU64(p.body, "seq")](Result res) {
		zt::Result result;
		if (res.answered) {
			zt::ParseResult(res.body, result);
			if (res.status != protocol::Status::Ok) {
				result.ok = false;
				if (result.reason.empty()) {
					result.reason = Str(res.body, "message");
				}
			}
		}
		if (result.ok && !redirect.empty()) {
			// Clients still know only the dead primary and its former backup.
			// The isolation process has a third endpoint on that backup's node.
			for (const auto& h : m_io.hosts()) {
				if (Str(h, "host") == backup && h.value("connected", false)) {
					auto notice = zt::RequestJson(r);
					notice["redirect"] = Str(h, "address");
					notice["redirect_port"] = hs::zone_copy::JsonU64(h, "resume_port");
					m_io.host(redirect, zt::op::kZoneTakeover, notice, [this, key](Result answer) {
						if (!answer.answered || answer.status != protocol::Status::Ok) {
							Note(true, "Failed to redirect clients to isolated owner of " + key);
						}
					}, 3000);
					break;
				}
			}
		}
		if (!mode.empty()) {
			Record(r, backup, result.ok ? mode : "load-failed", seq, result.reason);
		}
		m_decider.Answered(key, result, res.answered, res.error, std::max(Now(), asked));
		if (res.answered && result.ok) {
			Note(false, fmt::format("Takeover: [{}] runs on [{}] at epoch [{}]: decided in [{}] ms, "
				"loaded in [{}] ms (boot [{}], take [{}], load [{}]); copy seq [{}], [{}] player(s), "
				"[{}] lease(s) moved, [{}] effect note(s), [{}] credit(s)", key, backup, result.epoch,
				r.detected_ms, result.total_ms, result.boot_ms, result.take_ms, result.load_ms,
				result.seq, result.players, result.leases_moved, result.effects, result.credits));
		}
		else {
			Note(true, fmt::format("Takeover: [{}] on [{}] failed: {}", key, backup,
				res.answered ? result.reason : "no answer: " + res.error));
		}
		Publish(json{{"stage", "done"}, {"zone", key}, {"to", backup}, {"ok", res.answered && result.ok},
			{"reason", res.answered ? result.reason : res.error}, {"result", res.body},
			{"detected_ms", r.detected_ms}});
	},
	zt::Decider::kAnswerWaitMs);
}

} // namespace hs::control
