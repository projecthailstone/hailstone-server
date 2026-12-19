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
#include "common/hs_zone_takeover.h"

#include "common/hs_zone_copy.h"
#include "common/zone_state/format.h"

#include "fmt/format.h"

namespace hs::zone_takeover {

namespace {

using hs::zone_copy::JsonStr;
using hs::zone_copy::JsonU64;

bool JsonBool(const nlohmann::json &j, const char *key)
{
	if (!j.is_object()) {
		return false;
	}
	auto it = j.find(key);
	return it != j.end() && it->is_boolean() && it->get<bool>();
}

int JsonInt(const nlohmann::json &j, const char *key)
{
	if (!j.is_object()) {
		return 0;
	}
	auto it = j.find(key);
	return it != j.end() && it->is_number_integer() ? it->get<int>() : 0;
}

} // namespace

const char *CauseName(Cause c)
{
	switch (c) {
		case Cause::Lost: return "lost";
		case Cause::Exited: return "exited";
		case Cause::Abandoned: return "abandoned";
	}
	return "unknown";
}

bool ParseCause(const std::string &name, Cause &out)
{
	for (auto c : {Cause::Lost, Cause::Exited, Cause::Abandoned}) {
		if (name == CauseName(c)) {
			out = c;
			return true;
		}
	}
	return false;
}

// A kept map can predate a move or restart, even if the primary has the same name again.
bool MatchesCopy(const Request &r, const std::string &source, const hs::zone_state::Header &h)
{
	return !source.empty() && source == r.from_host && h.zone_id == r.zone_id &&
		h.instance_id == r.instance_id && h.epoch == r.epoch && r.epoch != 0;
}

nlohmann::json RequestJson(const Request &r)
{
	return nlohmann::json{
		{"op", op::kZoneTakeover},
		{"zone", r.zone},
		{"zone_id", r.zone_id},
		{"instance_id", r.instance_id},
		{"is_static", r.is_static},
		{"epoch", r.epoch},
		{"require_expired", r.require_expired},
		{"from_host", r.from_host},
		{"cause", CauseName(r.cause)},
		{"takeover_id", r.takeover_id},
		{"detected_ms", r.detected_ms},
	};
}

bool ParseRequest(const nlohmann::json &body, Request &out, std::string &error)
{
	out = Request{};
	if (!body.is_object()) {
		error = "the body is not an object";
		return false;
	}
	out.zone            = JsonStr(body, "zone");
	out.zone_id         = static_cast<uint32_t>(JsonU64(body, "zone_id"));
	out.instance_id     = static_cast<uint32_t>(JsonU64(body, "instance_id"));
	out.is_static       = JsonBool(body, "is_static");
	out.epoch           = JsonU64(body, "epoch");
	out.require_expired = JsonBool(body, "require_expired");
	out.from_host       = JsonStr(body, "from_host");
	out.takeover_id     = static_cast<uint32_t>(JsonU64(body, "takeover_id"));
	out.detected_ms     = JsonU64(body, "detected_ms");
	if (out.zone.empty() || out.zone.size() > 64) {
		error = "\"zone\" is missing or too long";
		return false;
	}
	if (out.zone_id == 0) {
		error = "\"zone_id\" is missing";
		return false;
	}
	if (out.from_host.empty()) {
		error = "missing primary host";
		return false;
	}
	if (out.epoch == 0) {
		error = "\"epoch\" is missing (the owner row's epoch the take starts from)";
		return false;
	}
	if (!ParseCause(JsonStr(body, "cause"), out.cause)) {
		error = "\"cause\" is not one of lost, exited, abandoned";
		return false;
	}
	return true;
}

nlohmann::json ResultJson(const Result &r)
{
	nlohmann::json j{
		{"op", op::kZoneTakeover},
		{"ok", r.ok},
		{"epoch", r.epoch},
		{"uid_era", r.uid_era},
		{"seq", r.seq},
		{"digest", r.digest},
		{"players", r.players},
		{"leases_moved", r.leases_moved},
		{"effects", r.effects},
		{"credits", r.credits},
		{"timings", {{"boot_ms", r.boot_ms}, {"take_ms", r.take_ms}, {"load_ms", r.load_ms}, {"total_ms", r.total_ms}}},
	};
	if (!r.ok) {
		j["reason"] = r.reason;
	}
	return j;
}

bool ParseResult(const nlohmann::json &body, Result &out)
{
	out = Result{};
	if (!body.is_object()) {
		out.reason = "the answer is not an object";
		return false;
	}
	out.ok           = JsonBool(body, "ok");
	out.reason       = JsonStr(body, "reason");
	out.epoch        = JsonU64(body, "epoch");
	out.uid_era      = static_cast<uint32_t>(JsonU64(body, "uid_era"));
	out.seq          = JsonU64(body, "seq");
	out.digest       = JsonU64(body, "digest");
	out.players      = static_cast<uint32_t>(JsonU64(body, "players"));
	out.leases_moved = static_cast<uint32_t>(JsonU64(body, "leases_moved"));
	out.effects      = static_cast<uint32_t>(JsonU64(body, "effects"));
	out.credits      = static_cast<uint32_t>(JsonU64(body, "credits"));
	if (auto t = body.find("timings"); t != body.end() && t->is_object()) {
		out.boot_ms  = JsonU64(*t, "boot_ms");
		out.take_ms  = JsonU64(*t, "take_ms");
		out.load_ms  = JsonU64(*t, "load_ms");
		out.total_ms = JsonU64(*t, "total_ms");
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decider

std::string Decider::Key(const std::string &zone, uint32_t instance_id)
{
	return zone + "@" + std::to_string(instance_id);
}

void Decider::Observe(const nlohmann::json &hosts, const std::vector<hs::zone_copy::Assignment> &sent,
	uint64_t now_ms)
{
	(void) now_ms;
	// what runs where, on the connected hosts
	m_connected.clear();
	std::map<std::string, std::set<std::string>> running; // zone@instance -> connected hosts running it
	std::map<std::string, bool>                  statics; // zone@instance -> is_static (as its host says)
	if (hosts.is_array()) {
		for (const auto &h : hosts) {
			const std::string name = JsonStr(h, "host");
			if (name.empty()) {
				continue;
			}
			if (!JsonBool(h, "connected")) {
				continue;
			}
			m_connected.insert(name);
			if (const int pid = JsonInt(h, "pid"); pid > 0) {
				m_pids[name] = pid;
			}
			auto zones = h.find("zones");
			if (zones == h.end() || !zones->is_array()) {
				continue;
			}
			for (const auto &z : *zones) {
				const std::string zone = JsonStr(z, "zone");
				if (zone.empty()) {
					continue;
				}
				const std::string key = Key(zone, static_cast<uint32_t>(JsonU64(z, "instance_id")));
				running[key].insert(name);
				if (auto s = z.find("is_static"); s != z.end() && s->is_boolean()) {
					statics[key] = s->get<bool>();
				}
				else if (auto st = z.find("static"); st != z.end() && st->is_boolean()) {
					statics[key] = st->get<bool>();
				}
			}
		}
	}
	// a candidate not asked yet whose zone runs again on a connected host (world booted it fresh there, or the
	// primary's link came back with its zones): no takeover
	for (auto it = m_cand.begin(); it != m_cand.end();) {
		auto r = running.find(it->first);
		const Candidate &c = it->second;
		if (r != running.end() && !c.asked) {
			Done(it->first, c, false, fmt::format("no takeover: the zone runs on [{}]", *r->second.begin()), now_ms);
			it = m_cand.erase(it);
			continue;
		}
		++it;
	}
	// the zones each connected primary runs with the backup hs-control named for them
	std::set<std::string> fresh;
	for (const auto &a : sent) {
		if (!m_connected.count(a.host)) {
			continue;
		}
		const std::string key = Key(a.zone, a.instance_id);
		auto r = running.find(key);
		if (r == running.end() || !r->second.count(a.host) || r->second.size() != 1) {
			continue; // not running there (yet), or on two hosts (a move)
		}
		if (m_cand.count(key)) {
			continue; // the decision runs on what was known when the primary went
		}
		Known k;
		k.zone        = a.zone;
		k.zone_id     = a.zone_id;
		k.instance_id = a.instance_id;
		k.is_static   = statics.count(key) ? statics[key] : false;
		k.primary     = a.host;
		k.primary_pid = m_pids.count(a.host) ? m_pids[a.host] : 0;
		k.backup      = a.backup;
		m_known[key]  = k;
		fresh.insert(key);
	}
	// a zone that no longer runs on its connected primary (stopped, moved) is forgotten: a later loss of that host
	// is not its takeover. Zones of hosts that are not connected stay (their loss is being decided).
	for (auto it = m_known.begin(); it != m_known.end();) {
		const Known &k = it->second;
		if (!fresh.count(it->first) && m_connected.count(k.primary) && !m_cand.count(it->first)) {
			auto r = running.find(it->first);
			if (r == running.end() || !r->second.count(k.primary)) {
				it = m_known.erase(it);
				continue;
			}
		}
		++it;
	}
}

void Decider::Candidate_(const Known &k, Cause cause, bool exited, uint64_t now_ms)
{
	const std::string key = Key(k.zone, k.instance_id);
	auto it = m_cand.find(key);
	if (it != m_cand.end()) {
		if (exited && !it->second.exited) {
			it->second.exited = true;
			it->second.cause  = Cause::Exited;
			it->second.next_read_ms = now_ms; // the decision can be taken at once
		}
		return;
	}
	Candidate c;
	c.k            = k;
	c.cause        = exited ? Cause::Exited : cause;
	c.exited       = exited;
	c.since_ms     = now_ms;
	c.next_read_ms = now_ms;
	c.id           = m_next_id++;
	m_cand.emplace(key, std::move(c));
}

void Decider::HostLost(const std::string &host, uint64_t now_ms)
{
	m_connected.erase(host);
	for (const auto &[key, k] : m_known) {
		if (k.primary == host) {
			Candidate_(k, Cause::Lost, false, now_ms);
		}
	}
}

void Decider::HostHello(const std::string &host, int pid, uint64_t now_ms)
{
	const auto prev = m_pids.find(host);
	const int  old  = prev != m_pids.end() ? prev->second : 0;
	if (pid > 0) {
		m_pids[host] = pid;
	}
	for (auto it = m_cand.begin(); it != m_cand.end();) {
		Candidate &c = it->second;
		if (c.k.primary != host) {
			++it;
			continue;
		}
		const int was = c.k.primary_pid ? c.k.primary_pid : old;
		if (pid > 0 && was > 0 && pid == was && !c.exited && !c.asked && c.cause == Cause::Lost) {
			// the same process: its link came back, its zones run on (its hello lists them)
			Done(it->first, c, false, "no takeover: the host's link came back (same process)", now_ms);
			it = m_cand.erase(it);
			continue;
		}
		if (pid > 0 && was > 0 && pid != was && !c.exited) {
			c.exited       = true; // hs-node started the host again: the process that ran the zone is gone
			c.cause        = Cause::Exited;
			c.next_read_ms = now_ms;
		}
		++it;
	}
	// a host that restarted with zones it ran before lost: they are candidates now (the hello came before the loss
	// was seen, or the link never dropped visibly)
	if (pid > 0 && old > 0 && pid != old) {
		for (const auto &[key, k] : m_known) {
			if (k.primary == host && (k.primary_pid == 0 || k.primary_pid == old)) {
				Candidate_(k, Cause::Exited, true, now_ms);
			}
		}
	}
}

void Decider::ProcExit(const std::string &host, int pid, const std::string &reason, uint64_t now_ms)
{
	(void) reason;
	for (const auto &[key, k] : m_known) {
		if (k.primary != host) {
			continue;
		}
		if (pid > 0 && k.primary_pid > 0 && pid != k.primary_pid) {
			continue; // an exit of another run of the host (not the one that ran the zone)
		}
		Candidate_(k, Cause::Exited, true, now_ms);
	}
}

void Decider::ZoneStopped(const std::string &host, const std::string &zone, uint32_t instance_id,
	const std::string &kind, uint64_t now_ms)
{
	const std::string key = Key(zone, instance_id);
	auto it = m_known.find(key);
	if (it == m_known.end() || it->second.primary != host) {
		return;
	}
	if (kind == "abandon") {
		Candidate_(it->second, Cause::Abandoned, false, now_ms);
		return;
	}
	if (!m_cand.count(key)) {
		m_known.erase(it); // stopped cleanly (saved) or moved out: nothing to take over
	}
}

void Decider::LeaseRead(const std::string &key, const OwnerRow &row, uint64_t now_ms)
{
	auto it = m_cand.find(key);
	if (it == m_cand.end()) {
		return;
	}
	Candidate &c = it->second;
	c.reading = false;
	if (!row.read) {
		c.next_read_ms = now_ms + kReadFastMs;
		return;
	}
	c.have_row = true;
	c.row      = row;
	if (row.found && !c.first_epoch_set) {
		c.first_epoch_set = true;
		c.first_epoch     = row.epoch;
	}
	const uint64_t age = now_ms - c.since_ms;
	c.next_read_ms     = now_ms + (age < kFastWindowMs ? kReadFastMs : kReadSlowMs);
}

void Decider::Answered(const std::string &key, const Result &result, bool answered, const std::string &error,
	uint64_t now_ms)
{
	auto it = m_cand.find(key);
	if (it == m_cand.end()) {
		return;
	}
	const Candidate c = it->second;
	m_cand.erase(it);
	if (answered && result.ok) {
		m_known.erase(key); // it runs on the backup now: learnt again from its new assignment
		Done(key, c, true, fmt::format("taken over by [{}] at epoch [{}] in [{}] ms (copy seq [{}], [{}] player(s), "
			"[{}] lease(s) moved)", c.k.backup, result.epoch, now_ms - c.since_ms, result.seq, result.players,
			result.leases_moved), now_ms);
		return;
	}
	m_known.erase(key); // the backup could not: world boots the zone fresh at the next zone-in
	Done(key, c, false, fmt::format("the takeover by [{}] failed: {}", c.k.backup,
		answered ? (result.reason.empty() ? std::string("refused") : result.reason) : "no answer: " + error), now_ms);
}

void Decider::Done(const std::string &key, const Candidate &c, bool ok, const std::string &what, uint64_t now_ms)
{
	m_history.push_front(nlohmann::json{
		{"zone", key},
		{"from", c.k.primary},
		{"to", c.k.backup},
		{"cause", CauseName(c.cause)},
		{"ok", ok},
		{"asked", c.asked},
		{"what", what},
		{"after_ms", now_ms - c.since_ms},
		{"id", c.id},
	});
	while (m_history.size() > kHistoryKept) {
		m_history.pop_back();
	}
}

std::vector<Decider::Action> Decider::Tick(uint64_t now_ms, uint64_t exit_grace_ms)
{
	std::vector<Action> out;
	for (auto it = m_cand.begin(); it != m_cand.end();) {
		const std::string &key = it->first;
		Candidate         &c   = it->second;
		const auto give_up = [&](const std::string &why) {
			Action a;
			a.kind   = Action::Kind::GaveUp;
			a.key    = key;
			a.backup = c.k.backup;
			a.note   = why;
			out.push_back(a);
			Done(key, c, false, why, now_ms);
			m_known.erase(key);
		};
		if (c.asked) {
			if (now_ms - c.asked_ms >= kAnswerWaitMs) {
				give_up(fmt::format("no takeover: [{}] did not answer in [{}] ms", c.k.backup, kAnswerWaitMs));
				it = m_cand.erase(it);
				continue;
			}
			++it;
			continue;
		}
		if (c.k.backup.empty() || c.k.backup == c.k.primary) {
			give_up("no takeover: the zone has no backup (world boots it fresh at the next zone-in)");
			it = m_cand.erase(it);
			continue;
		}
		if (!m_connected.count(c.k.backup)) {
			give_up(fmt::format("no takeover: its backup [{}] is not connected", c.k.backup));
			it = m_cand.erase(it);
			continue;
		}
		if (c.have_row) {
			if (!c.row.found) {
				give_up("no takeover: the zone has no owner row (it never took an epoch: Hailstorm:UnitMode)");
				it = m_cand.erase(it);
				continue;
			}
			if (c.row.epoch != c.first_epoch) {
				give_up(fmt::format("no takeover: the epoch moved from [{}] to [{}] (host [{}]): another owner took "
					"the zone", c.first_epoch, c.row.epoch, c.row.host));
				it = m_cand.erase(it);
				continue;
			}
			// A wedged zone may already have lost its lease when its host
			// aborts. Give the supervisor's separate exit event time to
			// identify that zone before asking for an ordinary takeover.
			if (!c.exited && c.cause == Cause::Lost && !c.row.live && now_ms < c.since_ms + exit_grace_ms) {
				++it;
				continue;
			}
			if (c.exited || !c.row.live) {
				Action a;
				a.kind                      = Action::Kind::Takeover;
				a.key                       = key;
				a.backup                    = c.k.backup;
				a.request.zone              = c.k.zone;
				a.request.zone_id           = c.k.zone_id;
				a.request.instance_id       = c.k.instance_id;
				a.request.is_static         = c.k.is_static;
				a.request.epoch             = c.row.epoch;
				a.request.require_expired   = !c.exited;
				a.request.from_host         = c.k.primary;
				a.request.cause             = c.cause;
				a.request.takeover_id       = c.id;
				a.request.detected_ms       = now_ms - c.since_ms;
				a.note = c.exited ? "the primary's process exited" : "the owner lease expired";
				out.push_back(a);
				c.asked    = true;
				c.asked_ms = now_ms;
				++it;
				continue;
			}
		}
		if (!c.reading && now_ms >= c.next_read_ms) {
			Action a;
			a.kind                = Action::Kind::ReadLease;
			a.key                 = key;
			a.backup              = c.k.backup;
			a.request.zone        = c.k.zone;
			a.request.zone_id     = c.k.zone_id;
			a.request.instance_id = c.k.instance_id;
			out.push_back(a);
			c.reading = true;
		}
		++it;
	}
	return out;
}

nlohmann::json Decider::Json(uint64_t now_ms) const
{
	nlohmann::json cands = nlohmann::json::array();
	for (const auto &[key, c] : m_cand) {
		cands.push_back({
			{"zone", key},
			{"from", c.k.primary},
			{"to", c.k.backup},
			{"cause", CauseName(c.cause)},
			{"exited", c.exited},
			{"since_ms", now_ms - c.since_ms},
			{"asked", c.asked},
			{"epoch", c.have_row ? c.row.epoch : 0},
			{"lease_live", c.have_row && c.row.live},
		});
	}
	nlohmann::json history = nlohmann::json::array();
	for (const auto &h : m_history) {
		history.push_back(h);
	}
	return nlohmann::json{{"candidates", cands}, {"recent", history}, {"known", m_known.size()}};
}

} // namespace hs::zone_takeover
