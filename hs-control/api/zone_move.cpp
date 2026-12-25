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
// POST zones/{zone}/{instance}/move (cluster.manage; docs/server/zone-state.md 7, step5-plan.md 1.10, slice S5-17).
//
// Body {"target": HOST, "mode": "shadow"|"bytes", "budget_ms": N, "fault": "refuse_format"|"digest_mismatch",
// "inject": bool, "fidelity_strict": bool}. hs-control finds the host that runs the zone and the target's state link
// (its hello's local_address or address, and its resume port) in the zone hosts' links, and sends the source host
// zone.move. The source answers when the move committed (200, on "target") or aborted (502, on "source": the zone
// runs where it was), with the step timings. Audited zone.move.

#include "hs-control/cluster.h"
#include "hs-control/api/common.h"
#include "hs-control/host_links.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_zone_move.h"
#include "common/strings.h"

#include "fmt/format.h"

namespace hs::control::api {

namespace {

namespace zm    = hs::zone_move;
namespace proto = hs::control::protocol;
using http::Reply;
using http::Request;
using http::Response;

constexpr uint64_t kMoveWaitMs = 180000; // the prepare (a shadow's boot and its first load) and the freeze

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

} // namespace

void RegisterZoneMove(http::Router& router, Services& s)
{
	router.AddSession("POST", "zones/{zone}/{instance}/move", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginManual(s, reply)) return;
		const auto zone_it = req.params.find("zone");
		const auto inst_it = req.params.find("instance");
		const std::string zone = zone_it == req.params.end() ? std::string() : zone_it->second;
		uint32_t instance = 0;
		if (inst_it != req.params.end() && !inst_it->second.empty()) {
			if (!Strings::IsNumber(inst_it->second)) {
				reply(Response::Error(400, "invalid", "the instance is a number (0: the zone itself)"));
				return;
			}
			instance = static_cast<uint32_t>(Strings::ToUnsignedInt(inst_it->second));
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		const auto target = StringField(*body, "target");
		if (!target || target->empty()) {
			reply(Response::Error(400, "invalid", "target: the zone host to move the zone to"));
			return;
		}
		if (!s.hosts) {
			reply(Response::Error(409, "unreachable", "no zone host links on this hs-control"));
			return;
		}
		// the target as the other host commands take it (H5-7): a host's name or its hs-node process (zonehost-2)
		std::string target_host = *target;
		if (s.cluster) {
			if (auto r = s.cluster->ResolveHost(*target); !r.empty()) {
				target_host = r;
			}
		}
		zm::MovePlan plan;
		int          status = 409;
		std::string  error;
		if (!zm::PlanFromHosts(s.hosts->Json()["hosts"], zone, instance, target_host, plan, status, error)) {
			reply(Response::Error(status, status == 404 ? "not_found" : "conflict", error));
			return;
		}
		json fields = *body;
		fields["zone"]       = zone;
		fields["instance"]   = instance;
		fields["target"]     = target_host;
		fields["address"]    = plan.address;
		fields["state_port"] = plan.state_port;
		// C5-5: the target's resume endpoint as its clients reach it (the state link may go over loopback)
		fields["client_address"]       = plan.client_address;
		fields["client_local_address"] = plan.client_local_address;
		zm::MoveRequest check;
		if (!zm::ParseMoveRequest(fields, check, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}

		hs::audit::Entry e;
		e.source      = req.caller->AuditSource();
		e.admin_id    = req.caller->admin_id;
		e.admin_name  = req.caller->name;
		e.role        = auth::RoleName(req.caller->role);
		e.request_id  = req.request_id;
		e.action      = "zone.move";
		e.target_type = "zone";
		e.target_key  = instance ? fmt::format("{}@{}", zone, instance) : zone;
		e.message     = fmt::format("{} -> {} ({}, mode {}{})", plan.source, target_host, plan.address + ":" +
			std::to_string(plan.state_port), zm::ModeName(check.mode),
			check.fault != zm::Fault::None ? std::string(", fault ") + zm::FaultName(check.fault) : std::string());
		LogInfo("[zone.move] by [{}]: {} {}", e.admin_name, e.target_key, e.message);

		fields.erase("op");
		s.hosts->Request(plan.source, zm::op::kZoneMove, fields, [&s, e, reply](HostLinks::Result r) mutable {
			json out = r.body.is_object() ? r.body : json::object();
			out.erase("op");
			if (!r.answered) {
				e.result  = "failed";
				e.message += "; not answered: " + r.error;
				Audit(s, e);
				reply(Response::Error(504, "unanswered", "the source host did not answer: " + r.error));
				return;
			}
			const bool ok = r.status == proto::Status::Ok && out.value("ok", false);
			e.message += ok ? fmt::format("; committed at epoch {}, frozen {} ms", out.value("epoch", uint64_t{0}),
				out.value("freeze_ms", uint64_t{0})) : "; " + out.value("reason", std::string("refused"));
			if (!ok) {
				e.result = "failed";
			}
			Audit(s, e);
			reply(Ok(out, ok ? 200 : (r.status == proto::Status::Refused ? 409 : 502)));
		}, kMoveWaitMs);
	});
}

} // namespace hs::control::api
