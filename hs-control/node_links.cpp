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
#include "hs-control/node_links.h"

#include "hs-control/control_config.h"
#include "hs-control/world_link.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/hs_node_protocol.h"
#include "common/hs_node_system.h"
#include "common/net/servertalk_server.h"
#include "common/servertalk.h"

#include "fmt/format.h"

namespace hs::control {

using nlohmann::json;
namespace proto  = protocol;
namespace nproto = hs::node::protocol;

// --- ControlListener ---

ControlListener::ControlListener() = default;
ControlListener::~ControlListener() = default;

bool ControlListener::Listen(const std::string& address, int port, const std::string& shared_key, bool allow_non_loopback,
                             std::string& error)
{
	if (port <= 0) {
		error = "control.host_port is 0";
		return false;
	}
	if (auto why = CheckListenAddress(address, allow_non_loopback); !why.empty()) {
		error = fmt::format("control.host_listen: {}", why);
		return false;
	}
	if (shared_key.empty()) {
		error = "eqemu_config.json has no shared key: the node listener would take anyone";
		return false;
	}
	EQ::Net::ServertalkServerOptions opts;
	opts.port        = port;
	opts.ipv6        = IsIpv6Literal(address);
	opts.address     = address;
	opts.credentials = shared_key;
	m_server         = std::make_unique<EQ::Net::ServertalkServer>();
	m_server->Listen(opts);
	m_listening = true;
	m_address   = address;
	m_port      = port;
	return true;
}

void ControlListener::OnIdentity(const std::string& identity, ConnFn connected, ConnFn removed)
{
	if (!m_server) {
		return;
	}
	m_server->OnConnectionIdentified(identity, std::move(connected));
	m_server->OnConnectionRemoved(identity, std::move(removed));
}

void ControlListener::RemoveIdentity(const std::string& identity)
{
	if (m_server) {
		m_server->RemoveConnectionHandlers(identity);
	}
}

// --- NodeLinks ---

struct NodeLinks::Link {
	std::weak_ptr<EQ::Net::ServertalkServerConnection> conn;
	std::string                                        uuid;
	std::string                                        node; // "" until its hello
	proto::PendingRequests                             pending;
};

NodeLinks::NodeLinks(ControlListener& listener, uint64_t request_timeout_ms)
	: m_listener(listener), m_timeout_ms(request_timeout_ms)
{
	m_listener.OnIdentity(
		nproto::kIdentity, [this](ControlListener::Connection c) { Connected(std::move(c)); },
		[this](ControlListener::Connection c) { Removed(std::move(c)); }
	);
	m_timer = std::make_unique<EQ::Timer>(250, true, [this](EQ::Timer*) { Tick(); });
}

NodeLinks::~NodeLinks()
{
	m_timer.reset();
	m_listener.RemoveIdentity(nproto::kIdentity);
}

void NodeLinks::Connected(std::shared_ptr<EQ::Net::ServertalkServerConnection> c)
{
	auto link  = std::make_unique<Link>();
	link->conn = c;
	link->uuid = c->GetUUID();
	const auto uuid = link->uuid;
	m_links[uuid]   = std::move(link);
	c->OnMessage([this, uuid](uint16_t opcode, EQ::Net::Packet& p) { OnMessage(uuid, opcode, p); });
	LogInfo("Node listener: an [{}] connected ([{}]); waiting for its hello", nproto::kIdentity, uuid);
}

void NodeLinks::Removed(std::shared_ptr<EQ::Net::ServertalkServerConnection> c)
{
	const auto it = m_links.find(c->GetUUID());
	if (it == m_links.end()) {
		return;
	}
	auto link = std::move(it->second);
	m_links.erase(it);
	const auto failed = link->pending.FailAll("the node link dropped");
	if (!link->node.empty()) {
		auto n = m_nodes.find(link->node);
		if (n != m_nodes.end() && n->second.conn_uuid == link->uuid) {
			n->second.connected = false;
			n->second.since     = UnixNow();
			n->second.conn_uuid.clear();
			LogWarning("Node link: node [{}] disconnected ({} requests failed)", link->node, failed);
			if (m_on_event) {
				m_on_event(json{{"op", "node.lost"}, {"node", link->node}});
			}
		}
	}
}

void NodeLinks::Tick()
{
	for (auto& [uuid, link] : m_links) {
		if (const auto n = link->pending.Expire(SteadyMs())) {
			LogWarning("Node link: [{}] requests to node [{}] timed out", n, link->node);
		}
	}
}

static json SystemSummary(const json& report, bool metrics = false)
{
	const auto it = report.find("system");
	if (it == report.end() || !it->is_object() || !it->contains("os") || it->at("os") != "Linux") return nullptr;
	const auto text = [&](const char* key) -> std::string_view {
		const auto field = it->find(key);
		if (field == it->end() || !field->is_string()) return {};
		return field->get_ref<const std::string&>();
	};
	const auto number = [&](const char* key, int64_t maximum) -> int64_t {
		const auto field = it->find(key);
		if (field == it->end() || !field->is_number_integer()) return -1;
		const auto n = field->get<int64_t>();
		return n >= 0 && n <= maximum ? n : -1;
	};
	auto system = hs::node::LinuxSystem(text("kernel"), text("arch"), number("uptime_s", 1LL << 40),
	                                    number("cpu_count", 1 << 20), text("platform"), text("platform_version"),
	                                    number("process_count", 1 << 20));
	if (!metrics) return system;

	// These are optional samples, never carried forward from a previous report.
	const auto percent = [](const json& value) {
		if (!value.is_number()) return false;
		const double n = value.get<double>();
		return n >= 0 && n <= 100;
	};
	for (const auto* key : {"cpu_pct", "memory_pct"}) {
		const auto field = it->find(key);
		if (field != it->end() && percent(*field)) system[key] = *field;
	}
	for (const auto* key : {"disk_read_bps", "disk_write_bps", "net_rx_bps", "net_tx_bps"}) {
		const auto rate = number(key, (1LL << 53) - 1);
		if (rate >= 0) system[key] = rate;
	}
	const auto cores = it->find("cpu_cores");
	if (cores != it->end() && cores->is_array() && !cores->empty() && cores->size() <= 1024) {
		auto& samples = system["cpu_cores"] = json::array();
		for (const auto& core : *cores) samples.push_back(percent(core) ? core : json(nullptr));
	}
	return system;
}

void NodeLinks::ApplyHello(Node& node, const json& hello, int64_t now)
{
	node.system        = SystemSummary(hello);
	node.metrics_at    = 0;
	node.machine       = hello.value("machine", std::string());
	node.build         = hello.value("build", std::string());
	node.node_protocol = hello.contains("node_protocol") && hello["node_protocol"].is_number_integer() ? hello["node_protocol"].get<int>() : 0;
	node.pid           = hello.contains("pid") && hello["pid"].is_number_integer() ? hello["pid"].get<int>() : 0;
	node.releases      = hello.contains("releases") && hello["releases"].is_array() ? hello["releases"] : json::array();
	node.port_pool     = hello.contains("port_pool") && hello["port_pool"].is_object() ? hello["port_pool"] : json::object();
	node.processes     = hello.contains("processes") && hello["processes"].is_array() ? hello["processes"] : json::array();
	node.connected     = true;
	node.since         = now;
}

// Keep configuration and exit history. A proc.started event's "at" is the
// time of emission, not the started_at run identity used by restart commands.
static void ClearProcessSample(json& p)
{
	p["memory"]     = nullptr;
	p["started_at"] = nullptr;
	p["uptime_s"]   = 0;
	p["ready"]      = false;
	p["host_ready"] = false;
	p["detail"]     = "";
	if (p.contains("watchdog") && p["watchdog"] == "armed") {
		p["watchdog"] = "waiting";
	}
}

void NodeLinks::ApplyStarted(Node& node, const json& started)
{
	const auto name = started.value("name", std::string());
	for (auto& p : node.processes) {
		if (p.is_object() && !name.empty() && p.value("name", std::string()) == name) {
			ClearProcessSample(p);
			p["pid"]   = started.value("pid", 0);
			p["state"] = "running";
			if (started.contains("ports")) {
				p["ports"] = started["ports"];
			}
			if (started.contains("restarts")) {
				p["restarts"] = started["restarts"];
			}
			return;
		}
	}
}

void NodeLinks::ApplyExit(Node& node, const json& exit_event)
{
	// the pool as the exit left it (slice D5-6a: the deploy plan reads free blocks now); not kept on the exit list
	json exit = exit_event;
	if (exit.contains("port_pool")) {
		if (exit["port_pool"].is_object()) {
			node.port_pool = exit["port_pool"];
		}
		exit.erase("port_pool");
	}
	node.exits.push_front(exit);
	while (node.exits.size() > kExitsKept) {
		node.exits.pop_back();
	}
	const auto name = exit.value("name", std::string());
	for (auto& p : node.processes) {
		if (p.is_object() && p.value("name", std::string()) == name) {
			ClearProcessSample(p);
			p["state"]     = exit.value("state", std::string("stopped"));
			p["pid"]       = 0;
			p["last_exit"] = exit;
			if (p["state"] != "backoff") {
				p["ports"] = nullptr; // hs-node gave the block back (a backoff keeps it for the next attempt)
			}
			if (exit.value("counted", false)) {
				p["in_window"] = exit.value("in_window", 0);
			}
			if (exit.contains("restart_in_ms") && !exit["restart_in_ms"].is_null()) {
				p["restarts"] = p.value("restarts", 0) + 1;
			}
			return;
		}
	}
}

void NodeLinks::ApplyMetrics(Node& node, const json& metrics, int64_t now)
{
	if (metrics.contains("processes") && metrics["processes"].is_array()) {
		node.processes = metrics["processes"];
	}
	if (metrics.contains("port_pool") && metrics["port_pool"].is_object()) {
		node.port_pool = metrics["port_pool"]; // free blocks now, not at the hello (slice D5-6a)
	}
	if (metrics.contains("releases") && metrics["releases"].is_array()) {
		node.releases = metrics["releases"]; // a release staged after the hello (H5-8's roll looks for it here)
	}
	node.system = SystemSummary(metrics, true);
	node.metrics_at = now;
}

bool NodeLinks::Compatible(const Node& node)
{
	return node.node_protocol == nproto::kNodeProtocol;
}

json NodeLinks::NodeJson(const Node& n)
{
	return json{
		{"node", n.id},
		{"machine", n.machine},
		{"connected", n.connected},
		{"since", n.since},
		{"node_protocol", n.node_protocol},
		{"compatible", Compatible(n)},
		{"build", n.build},
		{"pid", n.pid},
		{"releases", n.releases},
		{"port_pool", n.port_pool},
		{"system", n.system},
		{"processes", n.processes},
		{"exits", json(std::vector<json>(n.exits.begin(), n.exits.end()))},
		{"metrics_at", n.metrics_at ? json(n.metrics_at) : json(nullptr)},
	};
}

json NodeLinks::Json() const
{
	json nodes = json::array();
	for (const auto& [id, n] : m_nodes) {
		nodes.push_back(NodeJson(n));
	}
	return json{
		{"listener", json{
			{"listening", m_listener.Listening()},
			{"address", m_listener.Address()},
			{"port", m_listener.Port()},
		}},
		{"node_protocol", nproto::kNodeProtocol},
		{"nodes", nodes},
	};
}

std::vector<std::string> NodeLinks::NodesWith(const std::string& process) const
{
	std::vector<std::string> out;
	for (const auto& [id, n] : m_nodes) {
		for (const auto& p : n.processes) {
			if (p.is_object() && p.value("name", std::string()) == process) {
				out.push_back(id);
				break;
			}
		}
	}
	return out;
}

std::vector<std::string> NodeLinks::CommandableNodes() const
{
	std::vector<std::string> out;
	for (const auto& [id, n] : m_nodes) {
		if (n.connected && Compatible(n)) {
			out.push_back(id);
		}
	}
	return out;
}

std::string NodeLinks::Refusal(const std::string& node) const
{
	const auto it = m_nodes.find(node);
	if (it == m_nodes.end()) {
		return fmt::format("no node {}", node);
	}
	if (!it->second.connected) {
		return fmt::format("node {} is not connected", node);
	}
	if (!Compatible(it->second)) {
		return fmt::format(
			"node {} speaks node protocol {}; this hs-control knows {}", node, it->second.node_protocol,
			nproto::kNodeProtocol
		);
	}
	return "";
}

void NodeLinks::Request(const std::string& node, const std::string& op, json fields, Done done, uint64_t timeout_ms)
{
	auto fail = [&](std::string why, bool incompatible_protocol = false) {
		Result r;
		r.error = std::move(why);
		r.incompatible_protocol = incompatible_protocol;
		if (done) {
			done(std::move(r));
		}
	};
	if (auto why = Refusal(node); !why.empty()) {
		const auto it = m_nodes.find(node);
		const bool incompatible = it != m_nodes.end() && it->second.connected && !Compatible(it->second);
		fail(why, incompatible);
		return;
	}
	const auto& n    = m_nodes.at(node);
	const auto  link = m_links.find(n.conn_uuid);
	auto        conn = link != m_links.end() ? link->second->conn.lock() : nullptr;
	if (!conn) {
		fail(fmt::format("node {} is not connected", node));
		return;
	}
	if (!fields.is_object()) {
		fields = json::object();
	}
	fields["op"] = op;
	proto::Envelope e;
	e.json       = proto::Dump(fields);
	auto sent = std::make_shared<bool>(false);
	const auto id = link->second->pending.Add(SteadyMs(), timeout_ms ? timeout_ms : m_timeout_ms,
		[done = std::move(done), sent](proto::PendingRequests::Result result) mutable {
			result.request_sent = *sent;
			if (done) done(std::move(result));
		});
	e.request_id  = id;
	std::string bytes, error;
	if (!proto::Encode(e, bytes, &error)) {
		link->second->pending.Forget(id);
		fail(fmt::format("could not encode request: {}", error));
		return;
	}
	EQ::Net::DynamicPacket p;
	p.PutData(0, bytes.data(), bytes.size());
	*sent = true;
	conn->Send(ServerOP_HsControlRequest, p);
}

void NodeLinks::OnMessage(const std::string& uuid, uint16_t opcode, EQ::Net::Packet& p)
{
	const auto lit = m_links.find(uuid);
	if (lit == m_links.end()) {
		return;
	}
	auto& link = *lit->second;
	if (opcode != ServerOP_HsControlReply && opcode != ServerOP_HsControlEvent) {
		if (opcode != ServerOP_KeepAlive) {
			LogDebug("Node link: opcode [{:#06x}] from [{}] ignored", opcode, link.node.empty() ? uuid : link.node);
		}
		return;
	}
	proto::Envelope e;
	json            body;
	std::string     op, error;
	if (!proto::Decode(p.Data(), p.Length(), e, body, op, error)) {
		LogWarning("Node link: packet from [{}] dropped: {}", link.node.empty() ? uuid : link.node, error);
		return;
	}
	if (opcode == ServerOP_HsControlReply) {
		if (!link.pending.Resolve(e.request_id, static_cast<proto::Status>(e.status), std::move(body))) {
			LogInfo("Node link: a late reply to request [{}] ([{}]) from [{}] was dropped", e.request_id, op, link.node);
		}
		return;
	}
	if (op == nproto::op::kHello) {
		const auto id = body.value("node", std::string());
		if (id.empty() || id.size() > 64) {
			LogWarning("Node link: a hello without a node id from [{}] ignored", uuid);
			return;
		}
		if (!link.node.empty() && link.node != id) {
			LogWarning("Node link: [{}] said it is [{}], then [{}]: ignored", uuid, link.node, id);
			return;
		}
		auto& n = m_nodes[id];
		const bool again = n.connected && n.conn_uuid == uuid;
		if (n.connected && n.conn_uuid != uuid) {
			// the same node on a new connection before the old one's drop was seen
			if (auto old = m_links.find(n.conn_uuid); old != m_links.end()) {
				old->second->node.clear();
				old->second->pending.FailAll("node reconnected");
			}
		}
		n.id        = id;
		n.conn_uuid = uuid;
		link.node   = id;
		ApplyHello(n, body, UnixNow());
		if (!again) {
			if (Compatible(n)) {
				LogInfo(
					"Node link: node [{}] (machine [{}], build [{}], pid [{}]): [{}] processes, [{}] releases", id,
					n.machine, n.build, n.pid, n.processes.size(), n.releases.size()
				);
			}
			else {
				LogError(
					"Node link: node [{}] speaks node protocol [{}]; this hs-control knows [{}]: shown, never commanded", id,
					n.node_protocol, nproto::kNodeProtocol
				);
			}
		}
		if (m_on_event) {
			m_on_event(json{{"op", nproto::op::kHello}, {"node", id}, {"compatible", Compatible(n)}});
		}
		return;
	}
	if (link.node.empty()) {
		LogWarning("Node link: [{}] from [{}] before its hello: dropped", op, uuid);
		return;
	}
	auto& n = m_nodes[link.node];
	if (op == nproto::op::kExit) {
		ApplyExit(n, body);
		const auto reason = body.value("reason", std::string());
		if (body.value("crash_loop", false)) {
			LogError(
				"Node [{}]: [{}] stopped after a crash loop ({} abnormal exits); start it by hand once fixed", n.id,
				body.value("name", std::string()), body.value("in_window", 0)
			);
		}
		else if (reason != nproto::reason::kStop) {
			LogInfo(
				"Node [{}]: [{}] pid [{}] ended ({}{})", n.id, body.value("name", std::string()), body.value("pid", 0),
				reason, body.value("counted", false) ? ", counted" : ""
			);
		}
		if (m_on_event) {
			m_on_event(body);
		}
	}
	else if (op == nproto::op::kMetrics) {
		ApplyMetrics(n, body, UnixNow());
	}
	else if (op == nproto::op::kStarted) {
		ApplyStarted(n, body);
		if (m_on_event) {
			m_on_event(body);
		}
	}
	else {
		LogInfo("Node link: event [{}] from [{}] ignored", op, n.id);
	}
}

} // namespace hs::control
