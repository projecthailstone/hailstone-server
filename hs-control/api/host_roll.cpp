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
// The rolling restart of zone hosts onto a release (docs/server/zone-hosts.md H5-8; hs-control/host_roll.h):
//
//   POST hosts/roll {release, hosts?, deadline_s?, parallel_moves?, mode?, start_timeout_s?}
//        (cluster.manage and deploy.run) 202 with the roll; 409 when one runs, a deploy runs (D5-6b) or the plan cannot start, 404 no such
//        release or host
//   GET  hosts/roll                (cluster.read) the running or last roll: its pairs, phases and zones
//   POST hosts/roll/abort          (cluster.manage) no new move or pair starts; an R host left with zones is undrained
//
// Audited: host.roll (started, and its end with the summary), host.roll.abort, and zone.move for each of its moves,
// all under the admin who started it (the abort under its own admin).

#include "hs-control/api/common.h"
#include "hs-control/deploy_run.h"
#include "hs-control/host_roll.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"

#include <chrono>

namespace hs::control::api {

namespace {

using http::Reply;
using http::Request;
using http::Response;

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
		.count();
}

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

hs::audit::Entry EntryOf(const Request& req)
{
	hs::audit::Entry e;
	e.source     = req.caller->AuditSource();
	e.admin_id   = req.caller->admin_id;
	e.admin_name = req.caller->name;
	e.role       = auth::RoleName(req.caller->role);
	e.request_id = req.request_id;
	return e;
}

} // namespace

void RegisterHostRoll(http::Router& router, Services& s)
{
	router.AddSession("POST", "hosts/roll", auth::kClusterManage | auth::kDeployRun, [&s](Request& req, Reply reply) {
		if (!BeginManual(s, reply)) return;
		if (!s.roll) {
			reply(Response::Error(503, "unavailable", "no zone host links on this hs-control (control.host_port)"));
			return;
		}
		if (s.deploy && (s.deploy->Current() || s.deploy->Starting())) {
			reply(Response::Error(409, "busy", "a deploy runs (deploys): a rolling restart waits for it to end"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		HostRoll::Options o;
		std::string       error;
		if (!HostRoll::ParseOptions(*body, o, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}
		const auto base  = EntryOf(req);
		const auto audit = [&s, base](const std::string& action, const std::string& target, const std::string& result,
		                              const std::string& message) {
			auto e        = base;
			e.action      = action;
			e.target_type = action == "zone.move" ? "zone" : "release";
			e.target_key  = target;
			e.result      = result;
			e.message     = message;
			Audit(s, e);
		};
		int status = 409;
		if (!s.roll->Start(o, req.caller->name, audit, NowMs(), status, error)) {
			auto e        = base;
			e.action      = "host.roll";
			e.target_type = "release";
			e.target_key  = o.release;
			e.result      = "refused";
			e.message     = error;
			Audit(s, e);
			reply(Response::Error(status, status == 404 ? "not_found" : "conflict", error));
			return;
		}
		reply(Ok(s.roll->Json(NowMs()), 202));
	});

	router.AddSession("GET", "hosts/roll", auth::kClusterRead, [&s](Request&, Reply reply) {
		if (!s.roll) {
			reply(Response::Error(503, "unavailable", "no zone host links on this hs-control (control.host_port)"));
			return;
		}
		reply(Ok(s.roll->Json(NowMs())));
	});

	router.AddSession("POST", "hosts/roll/abort", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!s.roll) {
			reply(Response::Error(503, "unavailable", "no zone host links on this hs-control (control.host_port)"));
			return;
		}
		std::string error;
		if (!s.roll->Abort(req.caller->name, NowMs(), error)) {
			reply(Response::Error(409, "conflict", error));
			return;
		}
		reply(Ok(s.roll->Json(NowMs())));
	});
}

} // namespace hs::control::api
