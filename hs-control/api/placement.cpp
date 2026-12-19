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
// Placement and the zone hosts (docs/server/zone-hosts.md 6.3, 7.4; step5-plan.md 1.10; slice H5-7):
//
//   GET  cluster                                   (cluster.read) hosts, their zones, weights and backups, drains,
//                                                  placement rows, the rebalancer's advice, isolation hosts
//   POST hosts/{name}/drain {deadline_s?}          (cluster.manage) no new zones; the host warns its players at 5 and 1
//                                                  minutes and stops what is left at the deadline (900 s by default)
//   POST hosts/{name}/undrain
//   POST hosts/{name}/shutdown                     every zone saves, then the host exits 0; under hs-node it is not
//                                                  restarted (the same steps as POST processes/zonehost-<n>/stop)
//   POST hosts/{name}/log_level {category, level}  a log category's console level in the whole host
//   POST zones/{zone}/{instance}/stop {kind?}      zone.stop to the host that runs it (kind shutdown by default)
//   POST zones/{zone}/{instance}/isolate {stop?}   the zone boots only on an isolation host from now on; with stop it
//                                                  stops where it runs now (S5-21 calls the same for a crash)
//   POST zones/{zone}/{instance}/clear             isolation off
//
// {name} is a host's name or its hs-node process name (zonehost-1); {zone} a short name or a zone id. Every change is
// audited (host.drain, host.undrain, host.shutdown, host.log_level, zone.stop, zone.isolate, zone.clear).

#include "hs-control/api/common.h"
#include "hs-control/cluster.h"
#include "hs-control/host_links.h"
#include "hs-control/node_links.h"
#include "hs-control/takeover.h"

#include <chrono>

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_host_protocol.h"

#include "fmt/format.h"

#include <ctime>

namespace hs::control::api {

namespace {

namespace proto = hs::control::protocol;
namespace hh    = hs::hosts;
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

hs::audit::Entry EntryOf(const Request& req, const std::string& action, const std::string& type, const std::string& key)
{
	hs::audit::Entry e;
	e.source      = req.caller->AuditSource();
	e.admin_id    = req.caller->admin_id;
	e.admin_name  = req.caller->name;
	e.role        = auth::RoleName(req.caller->role);
	e.request_id  = req.request_id;
	e.action      = action;
	e.target_type = type;
	e.target_key  = key;
	return e;
}

std::string Param(const Request& req, const char* name)
{
	const auto it = req.params.find(name);
	return it == req.params.end() ? std::string() : it->second;
}

int64_t Now()
{
	return static_cast<int64_t>(std::time(nullptr));
}

// An optional body: empty is {}
std::optional<json> OptionalBody(Request& req, const Reply& reply)
{
	if (req.body.find_first_not_of(" \t\r\n") == std::string::npos) {
		return json::object();
	}
	return BodyObject(req, reply);
}

Cluster::Reply Finish(Services& s, hs::audit::Entry e, Reply reply)
{
	return [&s, e = std::move(e), reply](Cluster::Answer a) mutable {
		e.result  = a.status < 300 ? "ok" : a.status == 404 || a.status == 400 ? "refused" : "failed";
		e.message = a.status < 300 ? a.body.dump() : a.message;
		LogInfo("[{}] by [{}] on [{}]: {}", e.action, e.admin_name, e.target_key, e.message);
		Audit(s, e);
		if (a.status < 300) {
			reply(Ok(a.body, a.status));
		}
		else {
			reply(Response::Error(a.status, a.code, a.message));
		}
	};
}

// A host's answer's message ("" when it has none, or one that is not a string)
std::string Message(const json& body)
{
	const auto it = body.is_object() ? body.find("message") : body.end();
	return it != body.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool ValidZone(const std::string& z)
{
	return !z.empty() && z.size() <= 32 && z.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
}

bool ParseInstance(const std::string& text, uint32_t& out)
{
	if (text.empty() || text.size() > 10 || text.find_first_not_of("0123456789") != std::string::npos) {
		return false;
	}
	const auto v = std::stoull(text);
	if (v > 0xffffffffULL) {
		return false;
	}
	out = static_cast<uint32_t>(v);
	return true;
}

} // namespace

void RegisterPlacement(http::Router& router, Services& s)
{
	router.AddSession("GET", "cluster", auth::kClusterRead, [&s](Request&, Reply reply) {
		if (!s.cluster) {
			reply(Response::Error(503, "no_cluster", "this hs-control has no host listener (control.host_port)"));
			return;
		}
		auto body = s.cluster->Json(Now(), s.nodes ? s.nodes->Json() : json());
		if (s.takeovers) {
			// S5-20: zones waiting for a takeover decision, and the last takeovers
			body["takeovers"] = s.takeovers->Json(static_cast<uint64_t>(std::chrono::duration_cast<
				std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()));
		}
		reply(Ok(body));
	});

	// --- hosts ---
	for (const std::string action : {"drain", "undrain", "shutdown", "log_level"}) {
		router.AddSession("POST", "hosts/{name}/" + action, auth::kClusterManage, [&s, action](Request& req, Reply reply) {
			auto body = OptionalBody(req, reply);
			if (!body) {
				return;
			}
			const auto name = Param(req, "name");
			if (!s.cluster || !s.hosts) {
				reply(Response::Error(503, "no_cluster", "this hs-control has no host listener (control.host_port)"));
				return;
			}
			const auto host = s.cluster->ResolveHost(name);
			if (host.empty()) {
				reply(Response::Error(404, "not_found", fmt::format("no zone host {}", name)));
				return;
			}
			auto e = EntryOf(req, "host." + action, "zone_host", host);
			if (action == "drain") {
				uint32_t deadline = 0;
				if (body->contains("deadline_s")) {
					const auto& d = (*body)["deadline_s"];
					if (!d.is_number_unsigned() || d.get<uint64_t>() < 1 || d.get<uint64_t>() > hs::placement::kDrainDeadlineMaxS) {
						reply(Response::Error(400, "invalid", "deadline_s is a whole number of seconds from 1 to 86400"));
						return;
					}
					deadline = static_cast<uint32_t>(d.get<uint64_t>());
				}
				s.cluster->Drain(host, deadline, Now(), Finish(s, e, reply));
				return;
			}
			if (action == "undrain") {
				s.cluster->Undrain(host, Now(), Finish(s, e, reply));
				return;
			}
			if (action == "log_level") {
				hh::HostCommand c;
				const auto      category = StringField(*body, "category");
				if (!category) {
					reply(Response::Error(400, "invalid", "category is a string (a name or number)"));
					return;
				}
				c.category = *category;
				c.level    = body->contains("level") && (*body)["level"].is_number_integer() ? (*body)["level"].get<int>() : -1;
				std::string why;
				hh::HostCommand check;
				if (c.category.empty() || c.level < 0 || c.level > 3 ||
				    !hh::ParseHostCommand(hh::op::kHostLogLevel, hh::HostCommandJson(hh::op::kHostLogLevel, c), check, why)) {
					reply(Response::Error(400, "invalid", why.empty() ? "category (a name or number) and level 0-3" : why));
					return;
				}
				s.hosts->Request(host, hh::op::kHostLogLevel, hh::HostCommandJson(hh::op::kHostLogLevel, c),
					[&s, e, reply, c](HostLinks::Result r) mutable {
						Cluster::Answer a;
						if (!r.answered) {
							a = Cluster::Answer{503, "host_not_connected", r.error};
						}
						else if (r.status != proto::Status::Ok) {
							a = Cluster::Answer{409, "refused", Message(r.body)};
						}
						else {
							a.body = json{{"host", e.target_key}, {"category", c.category}, {"level", c.level}};
						}
						Finish(s, e, reply)(a);
					}, 10000);
				return;
			}
			// shutdown: under hs-node the steps of a linked host's stop (it is not restarted), else host.shutdown alone.
			// `kind` is checked first either way (a wrong type or value is a 400, never an exception)
			hh::HostCommand c;
			{
				const auto      kind = StringField(*body, "kind", "shutdown");
				hh::HostCommand check;
				std::string     why;
				if (kind) {
					c.kind = kind->empty() ? std::string("shutdown") : *kind;
				}
				if (!kind || !hh::ParseHostCommand(hh::op::kHostShutdown, hh::HostCommandJson(hh::op::kHostShutdown, c), check, why)) {
					reply(Response::Error(400, "invalid", why.empty() ? "kind is a string: shutdown (the default), idle or abandon" : why));
					return;
				}
			}
			const auto hosts   = s.hosts->Json()["hosts"];
			std::string node, process;
			for (const auto& h : hosts) {
				if (h.value("host", std::string()) == host) {
					node    = h.value("node", std::string());
					process = h.value("process", std::string());
				}
			}
			if (!s.hosts->Connected(host)) {
				reply(Response::Error(503, "host_not_connected", fmt::format("zone host {} is not connected", host)));
				return;
			}
			if (s.nodes && !node.empty() && !process.empty() && s.nodes->Refusal(node).empty()) {
				HostStopIo io;
				io.node = [&s, node](const std::string& op, json f, NodeLinks::Done d, uint64_t timeout_ms) {
					s.nodes->Request(node, op, std::move(f), std::move(d), timeout_ms);
				};
				io.host = [&s, host](const std::string& op, json b, HostLinks::Done d, uint64_t timeout_ms) {
					s.hosts->Request(host, op, std::move(b), std::move(d), timeout_ms);
				};
				StopLinkedHost(io, "stop", host, s.hosts->Pid(host), json{{"name", process}},
					[&s, e, reply](NodeLinks::Result r, const std::string& prefix) mutable {
						Cluster::Answer a;
						if (!r.answered) {
							a = Cluster::Answer{503, "node_not_connected", r.error};
						}
						else if (r.status != proto::Status::Ok) {
							a = Cluster::Answer{409, "refused", prefix + Message(r.body)};
						}
						else {
							a.body = json{{"host", e.target_key}, {"stopped", true}, {"how", prefix + "hs-node stopped it"}};
						}
						Finish(s, e, reply)(a);
					});
				return;
			}
			s.hosts->Request(host, hh::op::kHostShutdown, hh::HostCommandJson(hh::op::kHostShutdown, c),
				[&s, e, reply](HostLinks::Result r) mutable {
					Cluster::Answer a;
					if (!r.answered) {
						a = Cluster::Answer{503, "host_not_connected", r.error};
					}
					else if (r.status != proto::Status::Ok) {
						a = Cluster::Answer{409, "refused", Message(r.body)};
					}
					else {
						a.body = json{{"host", e.target_key}, {"stopped", true},
						              {"how", "host.shutdown (not under hs-node: nothing restarts it)"}};
					}
					Finish(s, e, reply)(a);
				}, 10000);
		});
	}

	// --- zones ---
	router.AddSession("GET", "cluster/incidents", auth::kClusterRead, [&s](Request&, Reply reply) {
		if (!s.takeovers) {
			reply(Response::Error(503, "no_cluster", "no takeover coordinator"));
			return;
		}
		reply(Ok(json{{"incidents", s.takeovers->Incidents()}}));
	});
	for (const std::string action : {"stop", "isolate", "clear", "pin", "unpin"}) {
		router.AddSession("POST", "zones/{zone}/{instance}/" + action, auth::kClusterManage, [&s, action](Request& req, Reply reply) {
			auto body = OptionalBody(req, reply);
			if (!body) {
				return;
			}
			const auto zone = Param(req, "zone");
			uint32_t   instance = 0;
			if (!ValidZone(zone) || !ParseInstance(Param(req, "instance"), instance)) {
				reply(Response::Error(400, "invalid", "zones/{zone}/{instance}: a short name or zone id, and an instance (0 the base zone)"));
				return;
			}
			if (!s.cluster) {
				reply(Response::Error(503, "no_cluster", "this hs-control has no host listener (control.host_port)"));
				return;
			}
			auto e = EntryOf(req, "zone." + action, "zone", hs::placement::ZoneText(zone, instance));
			if (action == "stop") {
				const auto kind_field = StringField(*body, "kind", "shutdown");
				const auto kind       = kind_field ? *kind_field : std::string(); // a wrong type: refused below
				if (kind != "shutdown" && kind != "idle" && kind != "abandon") {
					reply(Response::Error(400, "invalid", "kind is shutdown (the default), idle or abandon"));
					return;
				}
				s.cluster->StopZone(zone, instance, kind, Finish(s, e, reply));
				return;
			}
			if (action == "pin" || action == "unpin") {
				s.cluster->Pin(zone, instance, action == "pin", Now(), Finish(s, e, reply));
				return;
			}
			if (action == "isolate") {
				if (body->contains("stop") && !(*body)["stop"].is_boolean()) {
					reply(Response::Error(400, "invalid", "stop is a boolean"));
					return;
				}
				s.cluster->Isolate(zone, instance, body->value("stop", false), Now(), Finish(s, e, reply));
				return;
			}
			s.cluster->Clear(zone, instance, Now(), Finish(s, e, reply));
		});
	}
}

} // namespace hs::control::api
