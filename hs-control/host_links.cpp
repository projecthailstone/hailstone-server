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
#include "hs-control/host_links.h"

#include "hs-control/world_link.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/hs_host_protocol.h"
#include "common/hs_zone_copy.h"
#include "common/net/servertalk_server.h"
#include "common/servertalk.h"

#include "fmt/format.h"

namespace hs::control {

using nlohmann::json;
namespace proto = protocol;
namespace hh    = hs::hosts;

struct HostLinks::Link {
	uint64_t last_beat_ms = 0;
	std::weak_ptr<EQ::Net::ServertalkServerConnection> conn;
	std::string                                        uuid;
	std::string                                        host; // "" until its hello
	proto::PendingRequests                             pending;
};

HostLinks::HostLinks(ControlListener& listener, uint64_t request_timeout_ms)
	: m_listener(listener), m_timeout_ms(request_timeout_ms)
{
	m_listener.OnIdentity(
		hh::kIdentity, [this](ControlListener::Connection c) { Connected(std::move(c)); },
		[this](ControlListener::Connection c) { Removed(std::move(c)); }
	);
	m_timer = std::make_unique<EQ::Timer>(250, true, [this](EQ::Timer*) { Tick(); });
}

HostLinks::~HostLinks()
{
	m_timer.reset();
	m_on_event = {};
	m_ready = {};
	m_listener.RemoveIdentity(hh::kIdentity);
}

// --- pure parts ---

bool HostLinks::ApplyHello(Host& host, const json& hello, int64_t now, std::string& error)
{
	hh::HostHello h;
	if (!hh::ParseHello(hello, h, error)) {
		return false;
	}
	host.name      = h.host;
	host.hello     = hello;
	host.connected = true;
	host.since     = now;
	host.zones     = hello.contains("zones") && hello["zones"].is_array() ? hello["zones"] : json::array();
	if (static_cast<int>(h.pid) != host.ready_pid) {
		host.ready.clear(); // a new run of the host: hs-node is told again
		host.ready_pid = 0;
	}
	return true;
}

void HostLinks::ApplyMetrics(Host& host, const json& metrics, int64_t now)
{
	host.metrics    = metrics;
	host.metrics_at = now;
	if (metrics.contains("zones") && metrics["zones"].is_array()) {
		host.zones = metrics["zones"];
	}
	if (metrics.contains("accepting") && metrics["accepting"].is_boolean() && host.hello.is_object()) {
		host.hello["accepting"] = metrics["accepting"];
	}
}

void HostLinks::ApplyZoneEvent(Host& host, const json& event, int64_t now)
{
	json e  = event;
	e["at"] = now;
	host.events.push_front(e);
	while (host.events.size() > kEventsKept) {
		host.events.pop_back();
	}
	const auto op       = event.value("op", std::string());
	const auto zone     = event.value("zone", std::string());
	const auto instance = event.contains("instance_id") && event["instance_id"].is_number_unsigned()
	                      ? event["instance_id"].get<uint32_t>() : 0u;
	const auto same = [&](const json& z) {
		return z.is_object() && z.value("zone", std::string()) == zone &&
		       (z.contains("instance_id") && z["instance_id"].is_number_unsigned() ? z["instance_id"].get<uint32_t>() : 0u) == instance;
	};
	if (zone.empty() || !host.zones.is_array()) {
		return;
	}
	if (op == hh::op::kZoneStarted) {
		json z{{"zone", zone}, {"zone_id", event.value("zone_id", 0)}, {"instance_id", instance},
		       {"port", event.value("port", 0)}, {"state", "running"}};
		for (auto& old : host.zones) {
			if (same(old)) {
				old = z;
				return;
			}
		}
		host.zones.push_back(z);
	}
	else if (op == hh::op::kZoneStopped || op == hh::op::kZoneBootFailed) {
		json kept = json::array();
		for (const auto& old : host.zones) {
			if (!same(old)) {
				kept.push_back(old);
			}
		}
		host.zones = kept;
	}
}

json HostLinks::HostJson(const Host& h)
{
	const auto& hello = h.hello;
	json        out{
		{"host", h.name},
		{"connected", h.connected},
		{"since", h.since},
		{"node", hello.value("node", std::string())},
		{"process", hello.value("process", std::string())},
		{"pid", hello.value("pid", 0)},
		{"build", hello.value("build", std::string())},
		{"machine", hello.value("machine", std::string())},
		{"state_address", hello.value("state_address", std::string())},
		{"address", hello.value("address", std::string())},
		{"local_address", hello.value("local_address", std::string())},
		{"ports", hello.contains("ports") ? hello["ports"] : json(nullptr)},
		{"resume_port", hello.value("resume_port", 0)},
		{"max_zones", hello.value("max_zones", 0)},
		{"max_busy_zones", hello.value("max_busy_zones", 0)},
		{"accepting", hello.value("accepting", true)},
		{"zones", h.zones},
		{"metrics_at", h.metrics_at ? json(h.metrics_at) : json(nullptr)},
		{"rss_kb", h.metrics.is_object() ? h.metrics.value("rss_kb", 0) : 0},
		{"private_kb", h.metrics.is_object() ? h.metrics.value("private_kb", 0) : 0},
		{"threads", h.metrics.is_object() ? h.metrics.value("threads", 0) : 0},
		{"node_ready", h.ready},
		{"isolation", hello.value("isolation", false)},
		{"release", hello.value("release", std::string())}, // H5-8: "" a host run from a build folder
		// H5-7: the drain's deadline, as the host last said (metrics every 5 s)
		{"drain_left_s", h.metrics.is_object() && h.metrics.contains("drain_left_s") ? h.metrics.value("drain_left_s", 0)
		                                                                              : hello.value("drain_left_s", 0)},
		{"metrics", h.metrics.is_object() ? h.metrics : json(nullptr)},
		{"events", json(std::vector<json>(h.events.begin(), h.events.end()))},
	};
	return out;
}

bool HostLinks::NeedsReady(const Host& h)
{
	if (!h.connected || !h.ready.empty()) {
		return false;
	}
	return !h.hello.value("node", std::string()).empty() && !h.hello.value("process", std::string()).empty() &&
	       h.hello.value("pid", 0) > 0;
}

// --- links ---

json HostLinks::Json() const
{
	json hosts = json::array();
	for (const auto& [name, h] : m_hosts) {
		hosts.push_back(HostJson(h));
	}
	return json{{"hosts", hosts}};
}

std::string HostLinks::HostOf(const std::string& node, const std::string& process) const
{
	for (const auto& [name, h] : m_hosts) {
		if (h.hello.value("node", std::string()) == node && h.hello.value("process", std::string()) == process) {
			return name;
		}
	}
	return "";
}

bool HostLinks::Connected(const std::string& host) const
{
	const auto it = m_hosts.find(host);
	return it != m_hosts.end() && it->second.connected;
}

int HostLinks::Pid(const std::string& host) const
{
	const auto it = m_hosts.find(host);
	if (it == m_hosts.end() || !it->second.hello.contains("pid") || !it->second.hello["pid"].is_number_integer()) {
		return 0;
	}
	return it->second.hello["pid"].get<int>();
}

void HostLinks::Connected(std::shared_ptr<EQ::Net::ServertalkServerConnection> c)
{
	auto link  = std::make_unique<Link>();
	link->conn = c;
	link->uuid = c->GetUUID();
	const auto uuid = link->uuid;
	m_links[uuid]   = std::move(link);
	c->OnMessage([this, uuid](uint16_t opcode, EQ::Net::Packet& p) { OnMessage(uuid, opcode, p); });
	LogInfo("Host listener: a [{}] connected ([{}]); waiting for its hello", hh::kIdentity, uuid);
}

void HostLinks::Removed(std::shared_ptr<EQ::Net::ServertalkServerConnection> c)
{
	const auto it = m_links.find(c->GetUUID());
	if (it == m_links.end()) {
		return;
	}
	auto link = std::move(it->second);
	m_links.erase(it);
	const auto failed = link->pending.FailAll("the host link dropped");
	if (link->host.empty()) {
		return;
	}
	auto h = m_hosts.find(link->host);
	if (h == m_hosts.end() || h->second.conn_uuid != link->uuid) {
		return;
	}
	h->second.connected = false;
	h->second.since     = UnixNow();
	h->second.conn_uuid.clear();
	LogWarning("Host link: zone host [{}] disconnected ({} requests failed)", link->host, failed);
	if (m_on_event) {
		m_on_event(json{{"op", "host.lost"}, {"host", link->host}});
	}
}

void HostLinks::Tick()
{
	// A missed heartbeat only triggers the normal loss path. A takeover
	// still needs a confirmed process exit or an expired owner lease.
	const auto now = SteadyMs();
	std::vector<std::shared_ptr<EQ::Net::ServertalkServerConnection>> stale;
	for (auto& [uuid, link] : m_links) {
		if (link->last_beat_ms && now >= link->last_beat_ms + 1250) {
			if (auto conn = link->conn.lock()) {
				stale.push_back(conn);
			}
			link->last_beat_ms = 0;
		}
	}
	for (auto& conn : stale) {
		conn->Handle()->Disconnect();
	}
	for (auto& [uuid, link] : m_links) {
		if (const auto n = link->pending.Expire(SteadyMs())) {
			LogWarning("Host link: [{}] requests to zone host [{}] timed out", n, link->host);
		}
	}
	for (auto& [name, h] : m_hosts) {
		if (NeedsReady(h)) {
			AskReady(h);
		}
	}
}

void HostLinks::AskReady(Host& h)
{
	if (!m_ready) {
		return;
	}
	const auto node    = h.hello.value("node", std::string());
	const auto process = h.hello.value("process", std::string());
	const int  pid     = h.hello.value("pid", 0);
	h.ready            = "asking";
	h.ready_pid        = pid;
	const auto name    = h.name;
	m_ready(node, process, pid, [this, name, node, process, pid](bool answered, bool ok, const std::string& message) {
		auto it = m_hosts.find(name);
		if (it == m_hosts.end() || it->second.ready_pid != pid) {
			return; // a newer run said hello meanwhile
		}
		auto& h = it->second;
		if (!answered) {
			h.ready.clear(); // the node is away: asked again at the next tick
			return;
		}
		h.ready = ok ? "ok" : "refused: " + message;
		if (ok) {
			LogInfo("Host link: node [{}] knows zone host [{}] ([{}] pid [{}]) said hello", node, name, process, pid);
		}
		else {
			LogWarning("Host link: node [{}] refused proc.ready for [{}] pid [{}]: {}", node, process, pid, message);
		}
	});
}

void HostLinks::Request(const std::string& host, const std::string& op, json fields, Done done, uint64_t timeout_ms)
{
	auto fail = [&](std::string why) {
		Result r;
		r.error = std::move(why);
		if (done) {
			done(std::move(r));
		}
	};
	const auto h = m_hosts.find(host);
	if (h == m_hosts.end() || !h->second.connected) {
		fail(fmt::format("zone host {} is not connected", host));
		return;
	}
	const auto link = m_links.find(h->second.conn_uuid);
	auto       conn = link != m_links.end() ? link->second->conn.lock() : nullptr;
	if (!conn) {
		fail(fmt::format("zone host {} is not connected", host));
		return;
	}
	if (!fields.is_object()) {
		fields = json::object();
	}
	fields["op"] = op;
	proto::Envelope e;
	e.json        = proto::Dump(fields);
	const auto id = link->second->pending.Add(SteadyMs(), timeout_ms ? timeout_ms : m_timeout_ms, std::move(done));
	e.request_id  = id;
	std::string bytes, error;
	if (!proto::Encode(e, bytes, &error)) {
		link->second->pending.Resolve(id, proto::Status::Failed, json{{"op", op}, {"message", error}});
		return;
	}
	EQ::Net::DynamicPacket p;
	p.PutData(0, bytes.data(), bytes.size());
	conn->Send(ServerOP_HsControlRequest, p);
}

void HostLinks::OnMessage(const std::string& uuid, uint16_t opcode, EQ::Net::Packet& p)
{
	const auto lit = m_links.find(uuid);
	if (lit == m_links.end()) {
		return;
	}
	auto& link = *lit->second;
	if (opcode != ServerOP_HsControlReply && opcode != ServerOP_HsControlEvent) {
		if (opcode != ServerOP_KeepAlive) {
			LogDebug("Host link: opcode [{:#06x}] from [{}] ignored", opcode, link.host.empty() ? uuid : link.host);
		}
		return;
	}
	proto::Envelope e;
	json            body;
	std::string     op, error;
	if (!proto::Decode(p.Data(), p.Length(), e, body, op, error)) {
		LogWarning("Host link: packet from [{}] dropped: {}", link.host.empty() ? uuid : link.host, error);
		return;
	}
	if (opcode == ServerOP_HsControlReply) {
		if (!link.pending.Resolve(e.request_id, static_cast<proto::Status>(e.status), std::move(body))) {
			LogInfo("Host link: a late reply to request [{}] ([{}]) from [{}] was dropped", e.request_id, op, link.host);
		}
		return;
	}
	const auto now = UnixNow();
	if (op == hh::op::kHello) {
		Host        parsed;
		std::string why;
		if (!ApplyHello(parsed, body, now, why)) {
			LogWarning("Host link: a hello from [{}] dropped: {}", uuid, why);
			return;
		}
		if (!link.host.empty() && link.host != parsed.name) {
			LogWarning("Host link: [{}] said it is [{}], then [{}]: ignored", uuid, link.host, parsed.name);
			return;
		}
		auto& h = m_hosts[parsed.name];
		if (h.connected && h.conn_uuid != uuid) {
			// the same host on a new connection before the old one's drop was seen
			if (auto old = m_links.find(h.conn_uuid); old != m_links.end()) {
				old->second->host.clear();
				old->second->pending.FailAll("zone host reconnected");
			}
		}
		std::string ignored;
		ApplyHello(h, body, now, ignored);
		h.conn_uuid = uuid;
		link.host   = h.name;
		LogInfo(
			"Host link: zone host [{}] (process [{}] on node [{}], pid [{}], build [{}]): ports [{}-{}], [{}] zones, max "
			"[{}]", h.name, body.value("process", std::string()), body.value("node", std::string()), body.value("pid", 0),
			body.value("build", std::string()), body.contains("ports") ? body["ports"].value("low", 0) : 0,
			body.contains("ports") ? body["ports"].value("high", 0) : 0, h.zones.size(), body.value("max_zones", 0)
		);
		if (NeedsReady(h)) {
			AskReady(h);
		}
		if (m_on_event) {
			m_on_event(json{{"op", "host.hello"}, {"host", h.name}, {"zones", h.zones.size()}});
		}
		return;
	}
	if (link.host.empty()) {
		LogWarning("Host link: [{}] from [{}] before its hello: dropped", op, uuid);
		return;
	}
	if (op == "host.beat") {
		link.last_beat_ms = SteadyMs();
		return;
	}
	auto& h = m_hosts[link.host];
	if (op == hh::op::kMetrics) {
		ApplyMetrics(h, body, now);
		return;
	}
	if (hh::IsZoneEvent(op)) {
		ApplyZoneEvent(h, body, now);
		const auto zone = body.value("zone", std::string());
		if (op == hh::op::kZoneStuck || op == hh::op::kZoneDbStall) {
			LogWarning("Zone host [{}]: [{}] zone [{}]: {}", h.name, op, zone, body.value("reason", std::string()));
		}
		else if (op == hh::op::kZoneBootFailed) {
			LogWarning("Zone host [{}]: zone [{}] failed to boot: {}", h.name, zone, body.value("reason", std::string()));
		}
		else {
			LogInfo("Zone host [{}]: [{}] zone [{}]", h.name, op, zone);
		}
		if (m_on_event) {
			json ev    = body;
			ev["host"] = h.name;
			m_on_event(ev);
		}
		return;
	}
	if (op == hs::zone_copy::op::kStale || op == hs::zone_copy::op::kFresh) {
		// S5-19 (zone-state.md 9.3): a zone without a live backup copy (the alert), or its copy live again
		const bool stale = op == hs::zone_copy::op::kStale;
		const auto line  = fmt::format(
			"Zone host [{}]: zone [{}@{}] {} (side [{}], primary [{}], backup [{}]){}", h.name,
			hs::zone_copy::JsonStr(body, "zone"), hs::zone_copy::JsonU64(body, "instance_id"),
			stale ? "has no live backup copy" : "has a live backup copy again", hs::zone_copy::JsonStr(body, "side"),
			hs::zone_copy::JsonStr(body, "primary"), hs::zone_copy::JsonStr(body, "backup"),
			stale ? ": " + hs::zone_copy::JsonStr(body, "reason") : std::string());
		if (stale) {
			LogWarning("{}", line);
		}
		else {
			LogInfo("{}", line);
		}
		if (m_on_event && body.is_object()) {
			json ev    = body;
			ev["host"] = h.name;
			m_on_event(ev);
		}
		return;
	}
	LogInfo("Host link: event [{}] from [{}] ignored", op, h.name);
}

} // namespace hs::control
