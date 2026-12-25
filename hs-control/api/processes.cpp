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
// GET processes (cluster.read) and POST processes/{name}/start|stop|restart (cluster.manage): hs-node's process
// tables, and commands to a node over the node link (docs/server/hot-patch-ops.md 6.3 and 13.4, step5-plan.md
// 1.10, slice D5-4a). Each command is audited (proc.start, proc.stop, proc.restart) with the node's answer.
//
// The body (optional): {"node": "m1-control"} picks the node when the name is on several or on none yet; a start may
// carry a process entry's fields (release and bin, a binary's name in that release, plus args, restart, ports,
// watchdog, kind, after, ready_tcp, stop_timeout_s; never env or cwd: hs-node refuses them) to add or replace an entry
// added that way, which needs the owner role and is audited with the whole entry; a stop or restart may carry "signal"
// (TERM, INT, KILL, HUP, QUIT) and "timeout_s". A restart is proc.restart: hs-node stops and starts the entry itself.
//
// This hs-control is an hs-node child too (HS_NODE_ID, HS_NODE_NAME): a stop of itself is refused (409 self) unless
// the body has "force": true, since nothing but hs-node's own CLI could start it again; a restart of itself is sent with
// delay_ms 1000 and answered 202 at once, so the reply and the audit row get out before it goes.
//
// 503 node_not_connected when no node can take it; 404 when no node has the name; 409 with the node's message when it
// refused (running already, unknown protocol, a crash-loop stop is cleared by a start); 502 when the node failed.
//
// Zone hosts (slice H5-6, zone-hosts.md 7.2): GET processes also lists the hosts' links ("hosts": each host's hello,
// zones, metrics and recent zone events), and each zonehost process of a node carries "host" (its link: connected,
// zones, metrics_at). A stop or restart of a zone host whose link is up, without a "signal" in the body, asks the host
// first: hs-node gets the stop with signal NONE, "ack" and the pid of the host's hello, and answers once it has marked
// that run stopping (it does not restart the host, and kills it only at the timeout, 120 s unless the body says); only
// then does the host get host.shutdown{kind: shutdown} on its link, so every zone saves its players and the host exits
// 0, and a second proc.stop (or proc.restart) NONE waits for the exit. When the host refuses or does not answer,
// hs-node's stop is sent again with TERM; when hs-node refuses the first stop (another run), the plain stop is sent.
// StopLinkedHost holds these steps.

#include "hs-control/api/common.h"
#include "hs-control/host_links.h"
#include "hs-control/node_links.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_host_protocol.h"
#include "common/hs_node_protocol.h"

#include "fmt/format.h"

#include <cstdlib>
#include <memory>

namespace hs::control::api {

namespace {

namespace proto  = hs::control::protocol;
namespace nproto = hs::node::protocol;
using http::Reply;
using http::Request;
using http::Response;

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

// The node's answer as an HTTP response.
Response FromNode(const NodeLinks::Result& r)
{
	if (!r.answered) {
		return Response::Error(503, "node_not_connected", r.error.empty() ? "the node did not answer" : r.error);
	}
	const auto message = r.body.value("message", std::string());
	switch (r.status) {
		case proto::Status::Ok:        return Ok(r.body);
		case proto::Status::Refused:   return Response::Error(409, "refused", message);
		case proto::Status::UnknownOp: return Response::Error(501, "unknown_op", message);
		case proto::Status::Failed:    break;
	}
	return Response::Error(502, "node_failed", message);
}

std::string Outcome(const NodeLinks::Result& r)
{
	if (!r.answered) {
		return "unanswered: " + r.error;
	}
	if (r.status == proto::Status::Ok) {
		return fmt::format("ok: state {}, pid {}", r.body.value("state", std::string("?")), r.body.value("pid", 0));
	}
	return fmt::format("{}: {}", proto::StatusName(r.status), r.body.value("message", std::string()));
}

// Whether node/name is this hs-control (hs-node gives its children HS_NODE_ID and HS_NODE_NAME).
bool IsSelf(const std::string& node, const std::string& name)
{
	static const std::string self_node = [] { const char* v = std::getenv("HS_NODE_ID"); return std::string(v ? v : ""); }();
	static const std::string self_name = [] { const char* v = std::getenv("HS_NODE_NAME"); return std::string(v ? v : ""); }();
	return !self_node.empty() && !self_name.empty() && node == self_node && name == self_name;
}

constexpr int kHostShutdownTimeoutS = 120; // a host's every zone saves its players (hot-patch-ops.md 6.2: 120 s)

constexpr uint64_t kStopWaitMs = 3600 * 1000 + 30000; // a stop answers when the process has gone

} // namespace

bool UsesHostShutdown(bool self, bool has_signal, bool host_connected)
{
	return !self && !has_signal && host_connected;
}

void StopLinkedHost(const HostStopIo& io, const std::string& action, const std::string& host, int pid, const json& stop,
	std::function<void(NodeLinks::Result, const std::string& prefix)> finish)
{
	const auto name = stop.value("name", std::string());
	const auto op   = action == "stop" ? nproto::op::kStop : nproto::op::kRestart;
	json       none = json{{"name", name}, {"signal", "NONE"}};
	none["timeout_s"] = stop.contains("timeout_s") ? stop["timeout_s"] : json(kHostShutdownTimeoutS);
	json ack = none;
	ack["ack"] = true;
	if (pid > 0) {
		ack["pid"] = pid;
	}
	// first hs-node marks the run stopping, so the host's own exit is not restarted; only then is the host asked
	io.node(nproto::op::kStop, ack, [io, op, action, host, name, stop, none, finish](NodeLinks::Result r) {
		if (!(r.answered && r.status == proto::Status::Ok)) {
			const auto why = r.answered ? r.body.value("message", std::string()) : r.error;
			LogWarning("Zone host [{}] ([{}]): hs-node did not take the stop without a signal ({}): a plain {}", host, name, why, action);
			io.node(op, stop, [finish, why](NodeLinks::Result r2) { finish(r2, "no host.shutdown (" + why + "); "); }, kStopWaitMs);
			return;
		}
		io.node(op, none, [finish](NodeLinks::Result r2) { finish(r2, "host.shutdown first; "); }, kStopWaitMs);
		hs::hosts::HostCommand c;
		c.kind = "shutdown";
		io.host(hs::hosts::op::kHostShutdown, hs::hosts::HostCommandJson(hs::hosts::op::kHostShutdown, c),
			[io, host, name](HostLinks::Result hr) {
				if (hr.answered && hr.status == proto::Status::Ok) {
					LogInfo("Zone host [{}] ([{}]): host.shutdown taken; hs-node waits for its exit", host, name);
					return;
				}
				LogWarning("Zone host [{}] ([{}]): host.shutdown {}: hs-node stops it with SIGTERM", host, name,
					hr.answered ? "refused: " + hr.body.value("message", std::string()) : "unanswered: " + hr.error);
				io.node(nproto::op::kStop, json{{"name", name}, {"signal", "TERM"}}, nullptr, 0);
			}, 10000);
	}, 10000);
}

json ProcessesJson(const NodeLinks* nodes, const HostLinks* hosts)
{
	return MergeHosts(
		nodes ? nodes->Json()
		      : json{{"listener", json{{"listening", false}}}, {"node_protocol", nproto::kNodeProtocol}, {"nodes", json::array()}},
		hosts ? hosts->Json()["hosts"] : json::array()
	);
}

json MergeHosts(json out, const json& host_list)
{
	out["hosts"] = host_list;
	for (auto& n : out["nodes"]) {
		if (!n.is_object() || !n.contains("processes") || !n["processes"].is_array()) {
			continue;
		}
		const auto node = n.value("node", std::string());
		for (auto& p : n["processes"]) {
			if (!p.is_object()) {
				continue;
			}
			const auto name = p.contains("spec") && p["spec"].is_object() ? p["spec"].value("name", std::string())
			                                                               : p.value("name", std::string());
			for (const auto& h : host_list) {
				if (h.value("node", std::string()) == node && h.value("process", std::string()) == name) {
					p["host"] = json{
						{"host", h.value("host", std::string())}, {"connected", h.value("connected", false)},
						{"zones", h.contains("zones") ? h["zones"].size() : 0}, {"metrics_at", h.value("metrics_at", json())},
						{"node_ready", h.value("node_ready", std::string())},
					};
				}
			}
		}
	}
	return out;
}

void RegisterProcesses(http::Router& router, Services& s)
{
	router.AddSession("GET", "processes", auth::kClusterRead, [&s](Request&, Reply reply) {
		reply(Ok(ProcessesJson(s.nodes, s.hosts)));
	});

	for (const std::string action : {"start", "stop", "restart"}) {
		router.AddSession("POST", "processes/{name}/" + action, auth::kClusterManage, [&s, action](Request& req, Reply reply) {
			if (!BeginManual(s, reply)) return;
			const auto name_it = req.params.find("name");
			const auto name    = name_it == req.params.end() ? std::string() : name_it->second;
			json body = json::object();
			if (req.body.find_first_not_of(" \t\r\n") != std::string::npos) {
				auto b = BodyObject(req, reply);
				if (!b) {
					return;
				}
				body = std::move(*b);
			}
			const auto node_field = StringField(body, "node");
			if (!node_field) {
				reply(Response::Error(400, "invalid", "node must be a string"));
				return;
			}
			bool force = false;
			if (body.contains("force")) {
				if (!body["force"].is_boolean() || action != "stop") {
					reply(Response::Error(400, "invalid", "force is a boolean, for a stop"));
					return;
				}
				force = body["force"].get<bool>();
				body.erase("force");
			}
			const bool ad_hoc = action == "start" && body.contains("bin");
			if (ad_hoc && req.caller->role != auth::Role::Owner) {
				reply(Response::Error(403, "forbidden", "starting a process entry given in the request needs the owner role"));
				return;
			}
			if (name.empty() || name.size() > 64 || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string::npos) {
				reply(Response::Error(400, "invalid", "not a process name"));
				return;
			}
			if (!s.nodes) {
				reply(Response::Error(503, "node_not_connected", "this hs-control has no node listener (control.host_port)"));
				return;
			}
			// the node: named in the body, else the one holding the process, else the only connected one (a start of a
			// new entry)
			std::string node = *node_field;
			if (node.empty()) {
				const auto holders = s.nodes->NodesWith(name);
				if (holders.size() > 1) {
					reply(Response::Error(409, "ambiguous", fmt::format("{} is on {} nodes: name one with \"node\"", name, holders.size())));
					return;
				}
				if (holders.size() == 1) {
					node = holders[0];
				}
				else if (action == "start" && body.contains("bin")) {
					const auto nodes = s.nodes->CommandableNodes();
					if (nodes.size() != 1) {
						reply(Response::Error(nodes.empty() ? 503 : 409, nodes.empty() ? "node_not_connected" : "ambiguous",
							nodes.empty() ? "no node is connected" : "several nodes are connected: name one with \"node\""));
						return;
					}
					node = nodes[0];
				}
				else {
					reply(Response::Error(404, "not_found", fmt::format("no node has a process {}", name)));
					return;
				}
			}
			if (auto why = s.nodes->Refusal(node); !why.empty()) {
				reply(Response::Error(why.rfind("no node", 0) == 0 ? 404 : 503, why.rfind("no node", 0) == 0 ? "not_found" : "node_not_connected", why));
				return;
			}
			const bool self = IsSelf(node, name);
			if (self && action == "stop" && !force) {
				reply(Response::Error(409, "self", fmt::format(
					"{} is this hs-control: stopped, nothing but hs-node's CLI (hs-node start {}) starts it again; restart it, or "
					"send \"force\": true", name, name)));
				return;
			}

			hs::audit::Entry e;
			e.source      = req.caller->AuditSource();
			e.admin_id    = req.caller->admin_id;
			e.admin_name  = req.caller->name;
			e.role        = auth::RoleName(req.caller->role);
			e.request_id  = req.request_id;
			e.action      = "proc." + action;
			e.target_type = "process";
			e.target_key  = node + "/" + name;

			json fields = body;
			fields.erase("node");
			fields["name"] = name;
			if (ad_hoc) {
				e.message = "entry " + fields.dump() + "; "; // the whole entry, before the node's answer
			}
			const uint64_t stop_wait_ms = kStopWaitMs;

			auto finish = [&s, e, reply](const NodeLinks::Result& r, const std::string& prefix) mutable {
				e.message += prefix + Outcome(r);
				if (!(r.answered && r.status == proto::Status::Ok)) {
					e.result = "failed";
				}
				LogInfo("[{}] by [{}] on [{}]: {}", e.action, e.admin_name, e.target_key, e.message);
				Audit(s, e);
				reply(FromNode(r));
			};

			if (action == "start") {
				s.nodes->Request(node, nproto::op::kStart, fields, [finish](NodeLinks::Result r) mutable { finish(r, ""); });
				return;
			}
			json stop = json{{"name", name}};
			for (const auto* k : {"signal", "timeout_s"}) {
				if (fields.contains(k)) {
					stop[k] = fields[k];
				}
			}
			if (action == "stop" && self) {
				// forced: audited now, since this hs-control is gone when the node answers
				e.message = "forced stop of this hs-control: sent";
				LogWarning("[{}] by [{}] on [{}]: {}", e.action, e.admin_name, e.target_key, e.message);
				Audit(s, e);
				e.message.clear();
			}
			// a zone host with its link up: its own shutdown first (every zone saves), hs-node waits for the exit
			const std::string host = s.hosts && !self ? s.hosts->HostOf(node, name) : "";
			if (!host.empty() && UsesHostShutdown(self, fields.contains("signal"), s.hosts->Connected(host))) {
				HostStopIo io;
				io.node = [&s, node](const std::string& op, json f, NodeLinks::Done d, uint64_t timeout_ms) {
					s.nodes->Request(node, op, std::move(f), std::move(d), timeout_ms);
				};
				io.host = [&s, host](const std::string& op, json b, HostLinks::Done d, uint64_t timeout_ms) {
					s.hosts->Request(host, op, std::move(b), std::move(d), timeout_ms);
				};
				StopLinkedHost(io, action, host, s.hosts->Pid(host), stop, [finish](NodeLinks::Result r, const std::string& prefix) mutable {
					finish(r, prefix);
				});
				return;
			}
			if (action == "stop") {
				s.nodes->Request(node, nproto::op::kStop, stop, [finish](NodeLinks::Result r) mutable { finish(r, ""); }, stop_wait_ms);
				return;
			}
			// restart: hs-node stops and starts it, so it also works on this hs-control
			if (self) {
				stop["delay_ms"] = 1000;
				s.nodes->Request(node, nproto::op::kRestart, stop, [&s, e, reply](NodeLinks::Result r) mutable {
					e.message = "this hs-control, in 1 s: " + Outcome(r);
					if (!(r.answered && r.status == proto::Status::Ok)) {
						e.result = "failed";
						Audit(s, e);
						reply(FromNode(r));
						return;
					}
					LogInfo("[{}] by [{}] on [{}]: {}", e.action, e.admin_name, e.target_key, e.message);
					Audit(s, e);
					auto body = r.body;
					body["self"] = true;
					reply(Ok(body, 202));
				});
				return;
			}
			s.nodes->Request(node, nproto::op::kRestart, stop, [finish](NodeLinks::Result r) mutable { finish(r, ""); }, stop_wait_ms);
		});
	}
}

} // namespace hs::control::api
