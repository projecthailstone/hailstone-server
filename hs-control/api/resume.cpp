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
// POST resume/rotate (cluster.manage; docs/server/client-resume.md 5.3, step5-plan.md 1.10, slice C5-1): a new
// current resume key, the old current becomes the previous one. Audited as `resume.rotate`. The keys themselves are
// never answered or logged, only their ids.
//
// GET cluster/resume[?zone=SHORT] (cluster.read; client-resume.md 18, step5-plan.md 1.10, slice C5-8): the resume
// metrics of every zone server world has a report from (world's resume.metrics), with their sum. Each zone counts from
// its boot (`since`), reports at most every 5 s after a change and at least every 30 s (`at`; `age_s` on world's
// clock). 400 for a bad zone, 503 when world is not connected or did not answer, 502 when world refused (a world
// built before C5-8).
// The answer is hs::resume::ClusterResume's (common/hailstone/resume_metrics.h).

#include "hs-control/api/common.h"

#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_metrics.h"
#include "common/hs_control_protocol.h"
#include "hs-control/world_link.h"
#include "common/hs_audit.h"

#include "fmt/format.h"

#include <ctime>

namespace hs::control::api {

namespace {

using http::Reply;
using http::Request;
using http::Response;

json RingJson(const hs::resume::KeyRing& ring)
{
	json out{{"key_id", nullptr}, {"created", nullptr}, {"previous_key_id", nullptr}};
	if (ring.current) {
		out["key_id"]  = ring.current->id;
		out["created"] = ring.current->created;
	}
	if (ring.previous) {
		out["previous_key_id"] = ring.previous->id;
	}
	return out;
}

} // namespace

bool RotateResumeKey(const std::string& path, uint32_t now, hs::resume::KeyRing& ring, std::string& error)
{
	hs::resume::KeyRing old;
	bool                missing = false;
	if (!hs::resume::LoadKeyRing(path, old, error, &missing) && !missing) {
		return false; // a broken file is never overwritten: fix or remove it by hand
	}
	auto next = hs::resume::Rotated(old, now);
	if (!hs::resume::SaveKeyRing(path, next, error)) {
		return false;
	}
	ring = next;
	return true;
}

void RotateResumeKeyIfDue(Services& s, uint32_t now)
{
	if (s.resume_key_file.empty()) {
		return;
	}
	hs::resume::KeyRing ring;
	std::string         error;
	if (!hs::resume::LoadKeyRing(s.resume_key_file, ring, error) || !hs::resume::RotationDue(ring, now)) {
		return;
	}
	const uint8_t old_id = ring.current ? ring.current->id : 0;

	hs::audit::Entry e; // source "system": no caller
	e.admin_name  = "hs-control";
	e.action      = "resume.rotate";
	e.target_type = "resume_key";
	if (RotateResumeKey(s.resume_key_file, now, ring, error)) {
		e.target_key = std::to_string(ring.current->id);
		e.message    = fmt::format(
			"automatic (key {} was {} days old): key {} current, {} previous",
			old_id,
			hs::resume::kKeyRotateSeconds / 86400,
			ring.current->id,
			ring.previous ? std::to_string(ring.previous->id) : "none"
		);
		LogInfo("Resume key rotated: {}", e.message);
	}
	else {
		e.result  = "failed";
		e.message = fmt::format("automatic: {}", error);
		LogError("Resume key rotation failed: {}", error);
	}
	s.workers.Run([e](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

void RegisterResume(http::Router& router, Services& s)
{
	router.AddSession("GET", "cluster/resume", auth::kClusterRead, [&s](Request& req, Reply reply) {
		// the status mapping is hs::resume::ClusterResumePrecheck / ClusterResumeReply (unit-tested)
		auto send = [](const Reply& reply, const hs::resume::ApiAnswer& a) {
			if (a.status == 200) {
				reply(Ok(a.body));
			}
			else {
				reply(Response::Error(a.status, a.code, a.message));
			}
		};
		const std::string zone = req.QueryParam("zone").value_or("");
		const auto        pre  = hs::resume::ClusterResumePrecheck(zone, s.world && s.world->Connected());
		if (pre.status != 0) {
			send(reply, pre);
			return;
		}
		s.world->Request(
			protocol::op::kResumeMetrics, json::object(),
			[reply, zone, send](WorldLink::Result r) {
				send(
					reply, hs::resume::ClusterResumeReply(
						r.answered, r.status == protocol::Status::Ok, protocol::StatusName(r.status), r.body, r.error,
						static_cast<int64_t>(std::time(nullptr)), zone
					)
				);
			},
			5000
		);
	});

	router.AddSession("POST", "resume/rotate", auth::kClusterManage, [&s](Request& req, Reply reply) {
		hs::audit::Entry e;
		e.source      = req.caller->AuditSource();
		e.admin_id    = req.caller->admin_id;
		e.admin_name  = req.caller->name;
		e.role        = auth::RoleName(req.caller->role);
		e.request_id  = req.request_id;
		e.action      = "resume.rotate";
		e.target_type = "resume_key";

		if (s.resume_key_file.empty()) {
			reply(Response::Error(503, "unavailable", "this hs-control has no resume key file"));
			return;
		}
		hs::resume::KeyRing ring;
		std::string         error;
		const bool          ok = RotateResumeKey(s.resume_key_file, static_cast<uint32_t>(std::time(nullptr)), ring, error);
		if (ok) {
			e.target_key = std::to_string(ring.current->id);
			e.message    = fmt::format(
				"key {} current, {} previous", ring.current->id, ring.previous ? std::to_string(ring.previous->id) : "none"
			);
			LogInfo("Resume key rotated by [{}]: {}", e.admin_name, e.message);
		}
		else {
			e.result  = "failed";
			e.message = error;
			LogError("Resume key rotation by [{}] failed: {}", e.admin_name, error);
		}
		s.workers.Run([e](WorkerContext& ctx) {
			if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
				LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
			}
		});
		if (!ok) {
			reply(Response::Error(500, "internal", "the resume key file could not be rotated (see hs-control's log)"));
			return;
		}
		reply(Ok(RingJson(ring)));
	});
}

} // namespace hs::control::api
