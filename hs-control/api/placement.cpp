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
//   POST zones/{zone}/start {confirm:true}           start an offline base zone through World's placement
//   POST zones/{zone}/{instance}/isolate {stop?}   the zone boots only on an isolation host from now on; with stop it
//                                                  stops where it runs now (S5-21 calls the same for a crash)
//   POST zones/{zone}/{instance}/clear             isolation off
//
// {name} is a host's name or its hs-node process name (zonehost-1); {zone} a short name or a zone id. Every change is
// audited (host.drain, host.undrain, host.shutdown, host.log_level, zone.start, zone.stop, zone.isolate, zone.clear).

#include "hs-control/api/common.h"
#include "hs-control/api/api.h"
#include "hs-control/ws_hub.h"
#include "hs-control/cluster.h"
#include "hs-control/host_links.h"
#include "hs-control/node_links.h"
#include "hs-control/takeover.h"
#include "hs-control/world_link.h"

#include <chrono>

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/hs_audit.h"
#include "common/hs_host_protocol.h"
#include "common/hs_control_protocol.h"
#include "common/hs_live_ops.h"

#include "fmt/format.h"

#include <ctime>
#include <limits>
#include <optional>
#include <optional>
#include "uv.h"

namespace hs::control::api {

namespace {

namespace proto = hs::control::protocol;
namespace hh    = hs::hosts;
hs::live::ZoneOperationLimits g_zone_operation_limits;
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
		const bool partial = a.body.is_object() && a.body.value("previous_stopped", false);
		e.result  = a.status < 300 && !partial ? "ok" : a.status == 404 || a.status == 400 ? "refused" : "failed";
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

bool ValidBootToken(const std::string& token)
{
	if (token.size() != 36 || token[8] != '-' || token[13] != '-' || token[18] != '-' || token[23] != '-') return false;
	bool nonzero = false;
	for (size_t i = 0; i < token.size(); ++i) {
		if (i == 8 || i == 13 || i == 18 || i == 23) continue;
		const char c = token[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
		nonzero = nonzero || c != '0';
	}
	return nonzero;
}

bool IsRunningDynamicBase(Cluster& cluster, const std::string& zone)
{
	const auto state = cluster.Json(Now());
	if (!state.is_object() || !state.contains("hosts") || !state["hosts"].is_array()) return false;
	for (const auto& host : state["hosts"]) {
		if (!host.is_object() || !host.contains("zones") || !host["zones"].is_array()) continue;
		for (const auto& z : host["zones"]) {
			if (!z.is_object() || z.value("instance_id", std::numeric_limits<uint32_t>::max()) != 0) continue;
			const auto name = z.value("zone", std::string());
			const auto id = z.value("zone_id", 0u);
			if ((name == zone || (id != 0 && std::to_string(id) == zone)) && z.contains("static") &&
			    z["static"].is_boolean() && !z["static"].get<bool>()) return true;
		}
	}
	return false;
}

std::optional<uint32_t> WorldPlayerCount(const json& reply, const std::string& zone)
{
	if (!reply.is_object() || reply.value("op", std::string()) != proto::op::kZonesList ||
	    !reply.contains("zones") || !reply["zones"].is_array()) return std::nullopt;
	std::optional<uint32_t> players;
	for (const auto& row : reply["zones"]) {
		if (!row.is_object() || !row.contains("short_name") || !row["short_name"].is_string() ||
		    !row.contains("zone_id") || !row["zone_id"].is_number_unsigned() ||
		    !row.contains("instance") || !row["instance"].is_number_unsigned()) return std::nullopt;
		const auto name = row["short_name"].get<std::string>();
		const auto id = row["zone_id"].get<uint32_t>();
		if ((name != zone && (id == 0 || std::to_string(id) != zone)) || row["instance"].get<uint32_t>() != 0) continue;
		if (players || !row.contains("players") || !row["players"].is_number_unsigned() || !row.contains("booting") ||
		    !row["booting"].is_boolean() || row["booting"].get<bool>()) return std::nullopt;
		players = row["players"].get<uint32_t>();
	}
	return players;
}

struct WorldBaseState {
	bool present = false;
	uint32_t players = 0;
	uint32_t port = 0;
};

std::optional<WorldBaseState> WorldBase(const json& reply, const std::string& zone)
{
	if (!reply.is_object() || reply.value("op", std::string()) != proto::op::kZonesList ||
	    !reply.contains("zones") || !reply["zones"].is_array()) return std::nullopt;
	WorldBaseState out;
	for (const auto& row : reply["zones"]) {
		if (!row.is_object() || !row.contains("short_name") || !row["short_name"].is_string() ||
		    !row.contains("zone_id") || !row["zone_id"].is_number_unsigned() ||
		    !row.contains("instance") || !row["instance"].is_number_unsigned() ||
		    !row.contains("players") || !row["players"].is_number_unsigned() ||
		    !row.contains("port") || !row["port"].is_number_unsigned() ||
		    !row.contains("booting") || !row["booting"].is_boolean()) return std::nullopt;
		if (row["short_name"] != zone || row["instance"] != 0) continue;
		if (out.present || row["booting"].get<bool>()) return std::nullopt;
		out.present = true;
		out.players = row["players"].get<uint32_t>();
		out.port = row["port"].get<uint32_t>();
	}
	return out;
}

class RestartWait final : public std::enable_shared_from_this<RestartWait> {
public:
	RestartWait(Services& services, std::string zone, uint32_t old_port, Cluster::Reply finish,
	            std::shared_ptr<hs::live::ZoneOperationLimits::Lease> limit)
		: s(services), m_zone(std::move(zone)), m_old_port(old_port), m_finish(std::move(finish)), m_limit(std::move(limit)) {}

	void Begin()
	{
		m_keep_alive = shared_from_this();
		if (uv_timer_init(EQ::EventLoop::Get().Handle(), &m_timer) != 0) {
			Complete(Partial("unavailable", "Could not monitor the old World reservation."));
			return;
		}
		m_timer.data = this;
		m_timer_ready = true;
		m_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
		Poll();
	}

private:
	static constexpr uint64_t kPollMs = 100;
	static constexpr uint64_t kRequestTimeoutMs = 750;

	Cluster::Answer Partial(const std::string& status, const std::string& message) const
	{
		return Cluster::Answer{202, "", "", json{{"zone", m_zone}, {"status", status},
			{"previous_stopped", true}, {"message", message}}};
	}

	void Schedule()
	{
		if (m_done) return;
		if (std::chrono::steady_clock::now() >= m_deadline) {
			Complete(Partial("unavailable", "The old reservation did not clear; inspect zone status before retrying."));
			return;
		}
		uv_timer_start(&m_timer, [](uv_timer_t* timer) {
			static_cast<RestartWait*>(timer->data)->Poll();
		}, kPollMs, 0);
	}

	void Poll()
	{
		if (m_done) return;
		if (!s.world || !s.world->Connected()) {
			Complete(Partial("unknown", "World disconnected after the old zone stopped; inspect status before retrying."));
			return;
		}
		const auto now = std::chrono::steady_clock::now();
		if (now >= m_deadline) {
			Complete(Partial("unavailable", "The old reservation did not clear; inspect zone status before retrying."));
			return;
		}
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(m_deadline - now).count();
		const auto timeout = std::min<uint64_t>(kRequestTimeoutMs, static_cast<uint64_t>(std::max<int64_t>(1, remaining)));
		auto self = shared_from_this();
		s.world->Request(proto::op::kZonesList, json::object(), [self](WorldLink::Result result) {
			if (self->m_done) return;
			if (!result.answered || result.status != proto::Status::Ok) {
				self->Schedule(); // only the read-only reservation check may be polled again
				return;
			}
			const auto base = WorldBase(result.body, self->m_zone);
			if (!base) {
				self->Schedule();
				return;
			}
			if (base->present && base->port != self->m_old_port) {
				self->Complete(self->Partial("stale", "A different base-zone reservation appeared; no replacement start was sent."));
				return;
			}
			if (base->present) {
				self->Schedule();
				return;
			}
			self->StartReplacement();
		}, timeout);
	}

	void StartReplacement()
	{
		if (m_done || m_start_sent) return;
		if (!s.world || !s.world->Connected()) {
			Complete(Partial("unavailable", "World disconnected after the old zone stopped; no start was sent."));
			return;
		}
		m_start_sent = true;
		auto self = shared_from_this();
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(m_deadline - std::chrono::steady_clock::now()).count();
		if (remaining <= 0) {
			Complete(Partial("unavailable", "The restart deadline expired after the old zone stopped; no start was sent."));
			return;
		}
		s.world->Request(proto::op::kZoneStart, json{{"zone", m_zone}, {"instance", 0}, {"confirm", true}},
			[self](WorldLink::Result result) {
				if (!result.answered || result.status != proto::Status::Ok || !result.body.is_object() ||
				    !result.body.contains("status") || !result.body["status"].is_string()) {
					self->Complete(self->Partial("unknown", "The old zone stopped but replacement boot was not confirmed; inspect status before retrying."));
					return;
				}
				const auto status = result.body["status"].get<std::string>();
				if (status != "starting" && status != "running") {
					self->Complete(self->Partial("unavailable", "The old zone stopped but World did not confirm a replacement boot."));
					return;
				}
				self->Complete(Cluster::Answer{202, "", "", json{{"zone", self->m_zone}, {"status", status}}});
			}, static_cast<uint64_t>(remaining));
	}

	void Complete(Cluster::Answer answer)
	{
		if (m_done) return;
		m_done = true;
		m_finish(std::move(answer));
		if (m_timer_ready) {
			uv_timer_stop(&m_timer);
			uv_close(reinterpret_cast<uv_handle_t*>(&m_timer), [](uv_handle_t* handle) {
				auto* self = static_cast<RestartWait*>(handle->data);
				self->m_keep_alive.reset();
			});
		}
		else {
			m_keep_alive.reset();
		}
	}

	Services& s;
	std::string m_zone;
	uint32_t m_old_port;
	Cluster::Reply m_finish;
	std::shared_ptr<hs::live::ZoneOperationLimits::Lease> m_limit;
	uv_timer_t m_timer{};
	std::shared_ptr<RestartWait> m_keep_alive;
	std::chrono::steady_clock::time_point m_deadline{};
	bool m_timer_ready = false;
	bool m_start_sent = false;
	bool m_done = false;
};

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
	router.AddSession("GET", "zones/control/status", auth::kClusterRead, [&s](Request& req, Reply reply) {
		const auto host = req.QueryParam("host").value_or("");
		const auto zone = req.QueryParam("zone").value_or("");
		const auto instance = req.QueryParam("instance");
		if (host.empty() || host.size() > hh::kMaxName || !ValidZone(zone) || (instance && *instance != "0")) {
			reply(Response::Error(400, "invalid", "host, base zone short name, or instance is invalid"));
			return;
		}
		if (!s.hosts) {
			reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
			return;
		}
		const bool may_control = req.caller && (req.caller->perms & auth::kClusterManage);
		s.hosts->Request(host, hh::op::kZoneControlStatus,
			json{{"zone", zone}, {"instance_id", 0}},
			[reply = std::move(reply), may_control](protocol::PendingRequests::Result result) mutable {
				if (!result.answered) {
					reply(Response::Error(504, "host_timeout", result.error.empty() ? "zone host did not answer" : result.error));
					return;
				}
				if (result.status != protocol::Status::Ok) {
					const auto it = result.body.find("message");
					const auto message = it != result.body.end() && it->is_string()
						? it->get<std::string>() : "zone host refused control status";
					reply(Response::Error(result.status == protocol::Status::Refused ? 409 : 502, "zone_status_failed", message));
					return;
				}
				const auto data = result.body.find("data");
				bool valid = data != result.body.end() && data->is_object() && data->contains("status") &&
					data->at("status").is_string();
				if (valid) {
					const auto status = data->at("status").get<std::string>();
					if (status == "active") {
						const bool has_retention = data->contains("retained") || data->contains("remaining_ms");
						valid = (has_retention ? (data->size() == 5 || data->size() == 6) : (data->size() == 3 || data->size() == 4)) &&
							data->contains("occupied") && data->at("occupied").is_boolean() &&
							data->contains("static") && data->at("static").is_boolean();
						if (valid && has_retention) {
						valid = data->contains("retained") && data->at("retained").is_boolean() &&
							data->contains("remaining_ms") && data->at("remaining_ms").is_number_unsigned() &&
							data->at("retained").get<bool>() == (data->at("remaining_ms").get<uint32_t>() != 0);
						}
					}
					else if (status == "starting") {
						valid = (data->size() == 2 || data->size() == 3) && data->contains("static") && data->at("static").is_boolean();
					}
					else if (status == "stopping") {
						valid = data->size() == 1;
					}
					else {
						valid = status == "inactive" && data->size() == 1;
					}
					if (valid && data->contains("token")) {
						const auto& token = data->at("token");
						valid = token.is_string() && ValidBootToken(token.get_ref<const std::string&>());
					}
				}
				if (!valid) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned invalid control status"));
					return;
				}
				auto response = *data;
				if (response.at("status") == "active") {
					response["status"] = "ok";
					response["active"] = true;
				}
				// The boot token is a control capability. Cluster readers can inspect zone state,
				// but only managers may use the token for stop, keep, or Play lease operations.
				if (!may_control) response.erase("token");
				reply(Ok(response));
			}, 8000);
	});
	router.AddSession("POST", "zones/control/keep", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginZoneControl(s, reply)) return;
		auto body = OptionalBody(req, reply);
		if (!body) return;
		if (body->size() != 3 || !body->contains("host") || !body->at("host").is_string() ||
		    !body->contains("zone") || !body->at("zone").is_string() || !body->contains("token") ||
		    !body->at("token").is_string()) {
			reply(Response::Error(400, "invalid", "keep requires host, zone and boot token"));
			return;
		}
		const auto host = body->at("host").get<std::string>();
		const auto zone = body->at("zone").get<std::string>();
		const auto token = body->at("token").get<std::string>();
		if (host.empty() || host.size() > hh::kMaxName || !ValidZone(zone) || !ValidBootToken(token)) {
			reply(Response::Error(400, "invalid", "keep requires host, zone and boot token"));
			return;
		}
		if (!s.hosts) {
			reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener must be connected before keeping a zone active"));
			return;
		}
		s.hosts->Request(host, hh::op::kZoneControlKeep,
			json{{"zone", zone}, {"instance_id", 0}, {"token", token}},
			[reply](HostLinks::Result result) mutable {
				if (!result.answered) {
					reply(Response::Error(504, "unknown", "The keep outcome is unknown; inspect zone status before retrying"));
					return;
				}
			if (result.status != proto::Status::Ok || !result.body.contains("data") || !result.body["data"].is_object()) {
				reply(Response::Error(409, result.body.value("reason", std::string("refused")), Message(result.body)));
				return;
			}
			const auto& data = result.body["data"];
			if (data.value("status", std::string()) != "active" || !data.contains("retained") ||
			    !data["retained"].is_boolean() || !data["retained"].get<bool>() || !data.contains("remaining_ms") ||
			    !data["remaining_ms"].is_number_unsigned() || data["remaining_ms"].get<uint32_t>() == 0) {
				reply(Response::Error(502, "invalid_host_reply", "zone host did not confirm an active retention lease"));
				return;
			}
			reply(Ok(json{{"status", "ok"}, {"retained", true}, {"remaining_ms", data["remaining_ms"]}}));
			}, 10000);
	});
	router.AddSession("POST", "zones/control/stop", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginZoneControl(s, reply)) return;
		auto body = OptionalBody(req, reply);
		if (!body) return;
		if (body->size() != 4 || !body->contains("host") || !body->at("host").is_string() ||
		    !body->contains("zone") || !body->at("zone").is_string() || !body->contains("token") ||
		    !body->at("token").is_string() || !body->contains("confirm") || !body->at("confirm").is_boolean() ||
		    !body->at("confirm").get<bool>()) {
			reply(Response::Error(400, "invalid", "dynamic-zone stop requires host, zone, boot token, and confirm:true"));
			return;
		}
		const auto host = body->at("host").get<std::string>();
		const auto zone = body->at("zone").get<std::string>();
		const auto token = body->at("token").get<std::string>();
		if (host.empty() || host.size() > hh::kMaxName || !ValidZone(zone) || !ValidBootToken(token)) {
			reply(Response::Error(400, "invalid", "dynamic-zone stop requires host, zone, boot token, and confirm:true"));
			return;
		}
		if (!s.hosts || !s.world || !s.world->Connected()) {
			reply(Response::Error(503, "world_or_host_unavailable", "World and the zone-host listener must be connected before a dynamic-zone stop"));
			return;
		}
		const auto target = hs::placement::ZoneText(zone, 0);
		const auto actor = EntryOf(req, "zone.control.stop", "zone", target);
		s.workers.Then<bool>(s.loop, [actor](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(actor);
		}, [&s, host, zone, token, actor, reply = std::move(reply)](bool audited) mutable {
			if (!audited) {
				reply(Response::Error(503, "audit_unavailable", "The zone stop was not sent because its audit intent could not be recorded"));
				return;
			}
			if (!s.hosts || !s.world || !s.world->Connected()) {
				Finish(s, actor, reply)(Cluster::Answer{503, "world_or_host_unavailable", "World or the zone-host listener disconnected; no stop was sent"});
				return;
			}
			s.world->Request(proto::op::kZonesList, json::object(), [&s, host, zone, token, actor, reply](WorldLink::Result world) mutable {
				if (!world.answered || world.status != proto::Status::Ok) {
					Finish(s, actor, reply)(Cluster::Answer{503, "zone_status_unavailable", "World did not provide a current zone list; no stop was sent"});
					return;
				}
				const auto players = WorldPlayerCount(world.body, zone);
				if (!players) {
					Finish(s, actor, reply)(Cluster::Answer{409, "zone_status_unavailable", "World cannot confirm the zone is empty yet, as happens for a few seconds after a start or move. Try again shortly; no stop was sent"});
					return;
				}
				if (*players != 0) {
					Finish(s, actor, reply)(Cluster::Answer{409, "occupied", "World reports players in this zone; no stop was sent"});
					return;
				}
				if (!s.hosts) {
					Finish(s, actor, reply)(Cluster::Answer{503, "host_listener_unavailable", "the zone-host listener disconnected; no stop was sent"});
					return;
				}
				s.hosts->Request(host, hh::op::kZoneControlStop,
					json{{"zone", zone}, {"instance_id", 0}, {"token", token}, {"confirm", true}},
					[&s, actor, reply](HostLinks::Result result) mutable {
						Cluster::Answer answer;
						if (!result.answered) {
							answer = Cluster::Answer{504, "unknown", "The stop outcome is unknown; inspect zone status before retrying"};
						}
						else if (result.status == proto::Status::Failed && result.body.value("reason", std::string()) == "timeout") {
							answer = Cluster::Answer{504, "unknown", "The stop outcome is unknown; inspect zone status before retrying"};
						}
						else if (result.status != proto::Status::Ok || !result.body.contains("data") ||
						         !result.body["data"].is_object() || result.body["data"].value("status", std::string()) != "stopped") {
							answer = Cluster::Answer{409, "refused", Message(result.body)};
						}
						else {
							answer.body = json{{"zone", actor.target_key}, {"status", "stopped"}};
						}
						Finish(s, actor, reply)(answer);
					}, 12000);
			});
		});
	});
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
			if (!BeginManual(s, reply)) return;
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
	router.AddSession("POST", "zones/{zone}/start", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginZoneControl(s, reply)) return;
		auto body = OptionalBody(req, reply);
		if (!body) return;
		const auto zone = Param(req, "zone");
		if (!ValidZone(zone) || body->size() != 1 || !body->contains("confirm") || !body->at("confirm").is_boolean() ||
		    !body->at("confirm").get<bool>()) {
			reply(Response::Error(400, "invalid", "zone start requires a short name and {confirm:true}"));
			return;
		}
		auto zone_limit = g_zone_operation_limits.Acquire(req.caller->admin_id, hs::live::ZoneOperationLimits::Kind::Start);
		if (!zone_limit) {
			reply(Response::Error(429, "busy", "A zone start or restart is already running, or the beta-aligned start limit was reached."));
			return;
		}
		if (!s.world || !s.world->Connected()) {
			reply(Response::Error(503, "world_unavailable", "World is not connected"));
			return;
		}
		auto actor = EntryOf(req, "zone.start", "zone", zone);
		actor.result = "requested";
		s.workers.Then<bool>(s.loop, [actor](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(actor);
		}, [&s, actor, world = s.world, zone, zone_limit, reply = std::move(reply)](bool audited) mutable {
			if (!audited) {
				reply(Response::Error(503, "audit_unavailable", "The zone start was not sent because its audit intent could not be recorded"));
				return;
			}
			if (!world || !world->Connected()) {
				reply(Response::Error(503, "world_unavailable", "World is not connected; no zone start was sent"));
				return;
			}
			hs::control::protocol::Actor world_actor;
			world_actor.source = actor.source;
			world_actor.admin_id = actor.admin_id;
			world_actor.name = actor.admin_name;
			world_actor.role = actor.role;
			world_actor.request_id = actor.request_id;
			auto fields = json{{"zone", zone}, {"instance", 0}, {"confirm", true}};
			fields.update(hs::control::protocol::ActorJson(world_actor));
			world->Request(hs::control::protocol::op::kZoneStart,
				std::move(fields),
				[&s, actor, zone_limit, reply = std::move(reply)](hs::control::WorldLink::Result result) mutable {
					auto finish = Finish(s, actor, reply);
					if (!result.answered) {
						finish(Cluster::Answer{503, "unknown", "World did not confirm the zone start; check cluster status before retrying"});
						return;
					}
					if (result.status != hs::control::protocol::Status::Ok) {
						const auto message = Message(result.body);
						finish(Cluster::Answer{409, "refused", message.empty() ? "World refused the zone start" : message});
						return;
					}
					finish(Cluster::Answer{200, "ok", "", result.body});
				}, 10000);
		});
	});
	router.AddSession("POST", "zones/control/restart", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginZoneControl(s, reply)) return;
		auto body = OptionalBody(req, reply);
		if (!body) return;
		if (body->size() != 4 || !body->contains("zone") || !body->at("zone").is_string() ||
		    !body->contains("host") || !body->at("host").is_string() || !body->contains("token") || !body->at("token").is_string() ||
		    !body->contains("confirm") ||
		    !body->at("confirm").is_boolean() || !body->at("confirm").get<bool>() ||
		    !ValidZone(body->at("zone").get<std::string>()) || !ValidBootToken(body->at("token").get<std::string>()) ||
		    body->at("host").get<std::string>().empty() || body->at("host").get<std::string>().size() > hh::kMaxName) {
			reply(Response::Error(400, "invalid", "restart requires {host,zone,token,confirm:true}"));
			return;
		}
		const auto zone = body->at("zone").get<std::string>();
		const auto host = body->at("host").get<std::string>();
		const auto token = body->at("token").get<std::string>();
		if (!s.hosts || !s.world || !s.world->Connected() || !s.hosts->Connected(host)) {
			reply(Response::Error(503, "unavailable", "World and the selected zone host must be connected"));
			return;
		}
		auto lease = g_zone_operation_limits.Acquire(req.caller->admin_id, hs::live::ZoneOperationLimits::Kind::Control);
		if (!lease) {
			reply(Response::Error(429, "busy", "A zone control operation is already running, or the beta-aligned control limit was reached."));
			return;
		}
		const auto actor = EntryOf(req, "zone.control.restart", "zone", zone);
		const auto play_topic = "live/play/" + host + "/" + zone + "/" + token;
		s.workers.Then<bool>(s.loop, [actor](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(actor);
		}, [&s, actor, host, zone, token, play_topic, lease, reply = std::move(reply)](bool audited) mutable {
			if (!audited) {
				reply(Response::Error(503, "audit_unavailable", "Restart was not sent because its audit intent could not be recorded"));
				return;
			}
			if (!s.world || !s.world->Connected() || !s.hosts || !s.hosts->Connected(host)) {
				reply(Response::Error(503, "unavailable", "World or the selected zone host disconnected; no stop was sent"));
				return;
			}
			auto stop_once = [&s, actor, host, zone, token, play_topic, lease, reply](const WorldLink::Result& world_result) mutable {
				if (!world_result.answered || world_result.status != proto::Status::Ok) {
					Finish(s, actor, reply)(Cluster::Answer{503, "unknown", "World state could not be verified; no stop was sent"});
					return;
				}
				const auto base = WorldBase(world_result.body, zone);
				if (!base || !base->present || base->port == 0 || base->players != 0) {
					Finish(s, actor, reply)(Cluster::Answer{409, "occupied", "Restart requires one verified empty base-zone reservation"});
					return;
				}
				s.hosts->Request(host, hh::op::kZoneControlStop,
					json{{"zone", zone}, {"instance_id", 0}, {"token", token}, {"confirm", true}},
					[&s, actor, host, zone, token, play_topic, old_port = base->port, lease, reply](HostLinks::Result stopped) mutable {
						if (!stopped.answered) {
							Finish(s, actor, reply)(Cluster::Answer{503, "unknown", "Stop result is unknown; inspect zone status before retrying"});
							return;
						}
						if (stopped.status != proto::Status::Ok) {
							Finish(s, actor, reply)(Cluster::Answer{409, "refused", Message(stopped.body)});
							return;
						}
						if (s.hub) s.hub->RetireLivePlayTopic(play_topic);
						auto wait = std::make_shared<RestartWait>(s, zone, old_port,
							[&s, actor, reply](Cluster::Answer answer) mutable { Finish(s, actor, reply)(std::move(answer)); }, lease);
						wait->Begin();
					}, 5000);
			};
			s.world->Request(proto::op::kZonesList, json::object(), std::move(stop_once), 1500);
		});
	});
	for (const std::string action : {"stop", "isolate", "clear", "pin", "unpin"}) {
		router.AddSession("POST", "zones/{zone}/{instance}/" + action, auth::kClusterManage, [&s, action](Request& req, Reply reply) {
			if (!BeginManual(s, reply)) return;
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
				if (instance == 0 && IsRunningDynamicBase(*s.cluster, zone)) {
					reply(Response::Error(409, "token_required",
					                     "running dynamic base zones require a fresh token-bound control stop"));
					return;
				}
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
